//! 帧的压缩数据放在哪 — 开头的一部分留在内存，再多的由后台线程写进一个临时文件
//!
//! 写盘线程在第一次超出时才启动，文件由它创建、也由它最后关闭：硬盘卡住时，交数据的和丢掉
//! 整段录制的线程都不等。还没写完的数据仍从内存读。硬盘用不了时数据就都留在内存里，
//! 攒到 [`BACKLOG`] 就该停止录制，已有的帧都还在。

use std::fs::File;
use std::io::{self, Read, Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{Arc, Mutex, MutexGuard, OnceLock, PoisonError};
use std::thread;

use crossbeam_channel::{unbounded, Receiver, Sender};

/// 留在内存里的数据量
const MEMORY: u64 = 100 << 20;
/// 等着写盘的数据最多攒这么多。硬盘偶尔会卡住几秒，而 4K 整屏都在变时每秒约 31 MB，这里留出 8 秒。
const BACKLOG: u64 = 256 << 20;
/// 硬盘剩余空间低于它就不再写：再写下去系统和别的程序也会出错，录好的内容也没地方保存。
const FREE_SPACE: u64 = 1 << 30;

/// 数据写不进硬盘的原因
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Trouble {
    /// 剩余空间不足
    DiskFull,
    /// 文件建不了或写不进
    WriteFailed,
    /// 写得没有录得快
    TooSlow,
}

/// 放超出部分的地方。`write` 只由写盘线程调用，`read` 可以同时来自几个线程。
pub(crate) trait Disk: Send + Sync {
    /// 接在已写内容的后面
    fn write(&self, data: &[u8]) -> io::Result<()>;
    fn read(&self, at: u64, data: &mut [u8]) -> io::Result<()>;
}

type OpenDisk = Arc<dyn Fn() -> io::Result<Box<dyn Disk>> + Send + Sync>;

#[derive(Clone)]
enum Held {
    Memory(Arc<Vec<u8>>),
    Disk { at: u64, len: usize },
}

/// 一份压缩数据，画面相同的帧共用
pub(crate) struct Slot(Mutex<Held>);

impl Slot {
    fn lock(&self) -> MutexGuard<'_, Held> {
        self.0.lock().unwrap_or_else(PoisonError::into_inner)
    }

    fn held(&self) -> Held {
        self.lock().clone()
    }
}

#[derive(Default)]
struct Shared {
    disk: OnceLock<Box<dyn Disk>>,
    /// 等着写盘的字节数
    backlog: AtomicU64,
    /// 写盘停下的原因和系统给的说明
    failure: OnceLock<(Trouble, String)>,
}

impl Shared {
    fn fail(&self, error: &io::Error) {
        let trouble = if error.kind() == io::ErrorKind::StorageFull { Trouble::DiskFull } else { Trouble::WriteFailed };
        let _ = self.failure.set((trouble, error.to_string()));
    }
}

pub(crate) struct Spill {
    memory: u64,
    max_backlog: u64,
    open: OpenDisk,
    /// 留在内存里的字节数
    kept: AtomicU64,
    trouble: OnceLock<(Trouble, String)>,
    // 按顺序先放掉 `shared` 再关通道，写盘线程随后醒来，最后放掉文件的总是它
    shared: Arc<Shared>,
    queue: OnceLock<Sender<Arc<Slot>>>,
}

impl Default for Spill {
    fn default() -> Self {
        Self::new(MEMORY, BACKLOG, Arc::new(|| Ok(Box::new(TempFile::create(&std::env::temp_dir(), FREE_SPACE)?))))
    }
}

impl Spill {
    pub(crate) fn new(memory: u64, max_backlog: u64, open: OpenDisk) -> Self {
        Self { memory, max_backlog, open, kept: AtomicU64::new(0), trouble: OnceLock::new(), shared: Arc::default(), queue: OnceLock::new() }
    }

    pub(crate) fn watched(memory: u64, max_backlog: u64, keep_free: u64, before: BeforeAccess) -> Self {
        Self::new(memory, max_backlog, Arc::new(move || Ok(Box::new(Watched { file: TempFile::create(&std::env::temp_dir(), keep_free)?, before }))))
    }

    /// 收下一份数据，不等硬盘
    pub(crate) fn keep(&self, data: Vec<u8>) -> Arc<Slot> {
        let len = data.len() as u64;
        let slot = Arc::new(Slot(Mutex::new(Held::Memory(Arc::new(data)))));
        if self.kept.load(Ordering::Relaxed) + len <= self.memory {
            self.kept.fetch_add(len, Ordering::Relaxed);
            return slot;
        }
        let backlog = self.shared.backlog.fetch_add(len, Ordering::Relaxed) + len;
        let _ = self.queue.get_or_init(|| self.start_writer()).send(slot.clone());
        if backlog > self.max_backlog {
            let slow = || (Trouble::TooSlow, format!("{backlog} bytes are waiting to be written"));
            self.trouble.get_or_init(|| self.shared.failure.get().cloned().unwrap_or_else(slow));
        }
        slot
    }

    fn start_writer(&self) -> Sender<Arc<Slot>> {
        let (queue, incoming) = unbounded();
        let (shared, open) = (self.shared.clone(), self.open.clone());
        if let Err(error) = thread::Builder::new().spawn(move || write_all(&shared, &incoming, &open)) {
            self.shared.fail(&error);
        }
        queue
    }

    /// 取出一份数据，已经写到盘上的读回来
    pub(crate) fn load(&self, slot: &Slot) -> Result<Arc<Vec<u8>>, String> {
        let (at, len) = match slot.held() {
            Held::Memory(data) => return Ok(data),
            Held::Disk { at, len } => (at, len),
        };
        let disk = self.shared.disk.get().ok_or("no temporary file")?;
        let mut data = vec![0; len];
        disk.read(at, &mut data).map_err(|e| format!("read temporary file: {e}"))?;
        Ok(Arc::new(data))
    }

    /// 数据攒得太多、该停止录制的原因
    pub(crate) fn trouble(&self) -> Option<&(Trouble, String)> {
        self.trouble.get()
    }
}

/// 写盘线程。写不了以后也留到通道关闭，文件要由它来关。
fn write_all(shared: &Shared, incoming: &Receiver<Arc<Slot>>, open: &OpenDisk) {
    match open() {
        Ok(disk) => { let _ = shared.disk.set(disk); }
        Err(error) => shared.fail(&error),
    }
    let mut at = 0;
    for slot in incoming {
        // 只剩队列还拿着它时，这段录制已经不要了
        if shared.failure.get().is_some() || Arc::strong_count(&slot) == 1 {
            continue;
        }
        let (Some(disk), Held::Memory(data)) = (shared.disk.get(), slot.held()) else { continue };
        if let Err(error) = disk.write(&data) {
            shared.fail(&error);
            continue;
        }
        *slot.lock() = Held::Disk { at, len: data.len() };
        at += data.len() as u64;
        shared.backlog.fetch_sub(data.len() as u64, Ordering::Relaxed);
    }
}

/// 测试用：每次读写临时文件前先问一声，可以让它等着，或返回 false 让这次出错
pub type BeforeAccess = extern "C" fn(writing: bool) -> bool;

struct Watched {
    file: TempFile,
    before: BeforeAccess,
}

impl Watched {
    fn pass(&self, writing: bool) -> io::Result<()> {
        if (self.before)(writing) { Ok(()) } else { Err(io::ErrorKind::Other.into()) }
    }
}

impl Disk for Watched {
    fn write(&self, data: &[u8]) -> io::Result<()> {
        self.pass(true)?;
        self.file.write(data)
    }

    fn read(&self, at: u64, data: &mut [u8]) -> io::Result<()> {
        self.pass(false)?;
        self.file.read(at, data)
    }
}

/// 关闭即删除的临时文件，程序崩溃时系统也会删掉它
struct TempFile {
    folder: PathBuf,
    /// 硬盘上要给别人留下的空间
    keep_free: u64,
    writer: File,
    /// 读写各用一个句柄：同一个句柄上的读写会互相排队
    reader: Mutex<File>,
}

impl TempFile {
    fn create(folder: &Path, keep_free: u64) -> io::Result<Self> {
        static NEXT: AtomicU64 = AtomicU64::new(0);
        let mut options = File::options();
        options.write(true).create_new(true);
        #[cfg(windows)]
        std::os::windows::fs::OpenOptionsExt::custom_flags(&mut options, 0x0400_0000); // FILE_FLAG_DELETE_ON_CLOSE
        let (path, writer) = loop {
            let path = folder.join(format!("jietuba-gif-{}-{}.tmp", std::process::id(), NEXT.fetch_add(1, Ordering::Relaxed)));
            match options.open(&path) {
                Ok(file) => break (path, file),
                Err(e) if e.kind() == io::ErrorKind::AlreadyExists => continue,
                Err(e) => return Err(e),
            }
        };
        let reader = File::open(&path);
        #[cfg(not(windows))]
        std::fs::remove_file(&path)?;
        Ok(Self { folder: folder.into(), keep_free, writer, reader: Mutex::new(reader?) })
    }
}

impl Disk for TempFile {
    fn write(&self, data: &[u8]) -> io::Result<()> {
        if free_space(&self.folder).is_some_and(|free| free < self.keep_free) {
            return Err(io::ErrorKind::StorageFull.into());
        }
        (&self.writer).write_all(data)
    }

    fn read(&self, at: u64, data: &mut [u8]) -> io::Result<()> {
        let mut file = self.reader.lock().unwrap_or_else(PoisonError::into_inner);
        file.seek(SeekFrom::Start(at))?;
        file.read_exact(data)
    }
}

#[cfg(windows)]
fn free_space(folder: &Path) -> Option<u64> {
    use std::os::windows::ffi::OsStrExt;
    #[link(name = "kernel32")]
    extern "system" {
        fn GetDiskFreeSpaceExW(folder: *const u16, available: *mut u64, total: *mut u64, free: *mut u64) -> i32;
    }
    let path: Vec<u16> = folder.as_os_str().encode_wide().chain([0]).collect();
    let mut available = 0;
    // SAFETY: 路径以 0 结尾，不需要的两个结果可以为空
    let known = unsafe { GetDiskFreeSpaceExW(path.as_ptr(), &mut available, std::ptr::null_mut(), std::ptr::null_mut()) };
    (known != 0).then_some(available)
}

/// 查不到时等写满了再停
#[cfg(not(windows))]
fn free_space(_folder: &Path) -> Option<u64> {
    None
}

#[cfg(test)]
pub(crate) mod tests {
    use super::*;
    use std::sync::Condvar;
    use std::time::{Duration, Instant};

    const LIMIT: Duration = Duration::from_secs(60);

    /// 读写都可以卡住的硬盘
    #[derive(Default)]
    pub(crate) struct Gate {
        state: Mutex<GateState>,
        changed: Condvar,
    }

    #[derive(Default)]
    struct GateState {
        stuck: bool,
        /// 一直没人放开，只好自己放行：有人在等卡住的硬盘
        waited_for: bool,
        /// 卡在里面的读写
        waiting: usize,
        broken: Option<io::ErrorKind>,
        data: Vec<u8>,
        closed: bool,
    }

    impl Gate {
        fn pass(&self) -> MutexGuard<'_, GateState> {
            let mut state = self.state.lock().unwrap();
            state.waiting += 1;
            self.changed.notify_all();
            let (mut state, late) = self.changed.wait_timeout_while(state, LIMIT, |state| state.stuck).unwrap();
            if late.timed_out() {
                state.stuck = false;
                state.waited_for = true;
            }
            state.waiting -= 1;
            state
        }

        pub(crate) fn set_stuck(&self, stuck: bool) {
            let mut state = self.state.lock().unwrap();
            assert!(!state.waited_for, "卡住的硬盘被等了");
            state.stuck = stuck;
            self.changed.notify_all();
        }

        fn set_broken(&self, kind: impl Into<Option<io::ErrorKind>>) {
            self.state.lock().unwrap().broken = kind.into();
        }

        /// 等到有 `count` 个读写卡在里面
        pub(crate) fn wait_for_stuck(&self, count: usize) {
            self.wait(|state| state.waiting >= count);
        }

        pub(crate) fn written(&self) -> usize {
            self.state.lock().unwrap().data.len()
        }

        pub(crate) fn wait_for_close(&self) {
            self.wait(|state| state.closed);
        }

        fn wait(&self, done: impl Fn(&GateState) -> bool) {
            let state = self.state.lock().unwrap();
            let late = self.changed.wait_timeout_while(state, LIMIT, |state| !done(state)).unwrap().1;
            assert!(!late.timed_out());
        }
    }

    struct GatedDisk(Arc<Gate>);

    impl Disk for GatedDisk {
        fn write(&self, data: &[u8]) -> io::Result<()> {
            let mut state = self.0.pass();
            if let Some(kind) = state.broken {
                // 出错前可能已经写进去一部分
                state.data.extend_from_slice(&data[..data.len() / 2]);
                return Err(kind.into());
            }
            state.data.extend_from_slice(data);
            self.0.changed.notify_all();
            Ok(())
        }

        fn read(&self, at: u64, data: &mut [u8]) -> io::Result<()> {
            let state = self.0.pass();
            data.copy_from_slice(&state.data[at as usize..][..data.len()]);
            Ok(())
        }
    }

    impl Drop for GatedDisk {
        fn drop(&mut self) {
            self.0.pass().closed = true;
            self.0.changed.notify_all();
        }
    }

    /// 内存里留 `memory` 字节、最多攒 `max_backlog` 字节的存放处
    pub(crate) fn gated(memory: u64, max_backlog: u64) -> (Arc<Gate>, Spill) {
        let gate = Arc::new(Gate::default());
        let disk = gate.clone();
        (gate, Spill::new(memory, max_backlog, Arc::new(move || Ok(Box::new(GatedDisk(disk.clone()))))))
    }

    impl Spill {
        pub(crate) fn wait_until_written(&self) {
            wait_until(|| self.shared.backlog.load(Ordering::Relaxed) == 0);
        }
    }

    fn on_disk(slot: &Slot) -> bool {
        matches!(slot.held(), Held::Disk { .. })
    }

    fn wait_until(done: impl Fn() -> bool) {
        let start = Instant::now();
        while !done() {
            assert!(start.elapsed() < LIMIT);
            thread::sleep(Duration::from_millis(1));
        }
    }

    #[test]
    fn only_what_does_not_fit_in_memory_goes_to_the_disk() {
        let (gate, spill) = gated(250, 10_000);
        let early: Vec<_> = (0..2).map(|i| spill.keep(vec![i; 100])).collect();
        assert!(spill.queue.get().is_none());
        gate.set_stuck(true);
        let late: Vec<_> = (2..6).map(|i| spill.keep(vec![i; 100])).collect();
        gate.wait_for_stuck(1);
        // 还没写完的仍读得到
        for (i, slot) in early.iter().chain(&late).enumerate() {
            assert_eq!(*spill.load(slot).unwrap(), vec![i as u8; 100]);
        }
        gate.set_stuck(false);
        spill.wait_until_written();
        assert!(late.iter().all(|slot| on_disk(slot)));
        assert!(!early.iter().any(|slot| on_disk(slot)));
        for (i, slot) in early.iter().chain(&late).enumerate() {
            assert_eq!(*spill.load(slot).unwrap(), vec![i as u8; 100]);
        }
        assert!(spill.trouble().is_none());
    }

    #[test]
    fn a_slow_disk_stops_the_recording_and_keeps_every_frame() {
        let (gate, spill) = gated(0, 500);
        gate.set_stuck(true);
        let mut slots: Vec<_> = (0..5).map(|i| spill.keep(vec![i; 100])).collect();
        assert!(spill.trouble().is_none());
        slots.push(spill.keep(vec![5; 100]));
        assert_eq!(spill.trouble().unwrap().0, Trouble::TooSlow);
        gate.set_stuck(false);
        spill.wait_until_written();
        for (i, slot) in slots.iter().enumerate() {
            assert_eq!(*spill.load(slot).unwrap(), vec![i as u8; 100]);
        }
    }

    #[test]
    fn a_broken_disk_leaves_everything_in_memory_and_says_why() {
        for (kind, trouble) in [(io::ErrorKind::StorageFull, Trouble::DiskFull), (io::ErrorKind::PermissionDenied, Trouble::WriteFailed)] {
            let (gate, spill) = gated(0, 500);
            let first = spill.keep(vec![9; 100]);
            spill.wait_until_written();
            gate.set_broken(kind);
            let mut slots: Vec<_> = (0..4).map(|i| spill.keep(vec![i; 100])).collect();
            wait_until(|| spill.shared.failure.get().is_some());
            // 内存里还放得下时接着录
            slots.push(spill.keep(vec![4; 100]));
            assert!(spill.trouble().is_none());
            let last = spill.keep(vec![5; 100]);
            assert_eq!(spill.trouble().unwrap().0, trouble);
            assert_eq!(*spill.load(&first).unwrap(), vec![9; 100]);
            for (i, slot) in slots.iter().chain([&last]).enumerate() {
                assert!(!on_disk(slot));
                assert_eq!(*spill.load(slot).unwrap(), vec![i as u8; 100]);
            }

            let unopened = Spill::new(0, 500, Arc::new(move || Err(kind.into())));
            let slots: Vec<_> = (0..5).map(|i| unopened.keep(vec![i; 100])).collect();
            wait_until(|| unopened.shared.failure.get().is_some());
            unopened.keep(vec![5; 100]);
            assert_eq!(unopened.trouble().unwrap().0, trouble);
            assert!(slots.iter().enumerate().all(|(i, slot)| *unopened.load(slot).unwrap() == vec![i as u8; 100]));
        }
    }

    #[test]
    fn a_disk_that_failed_once_is_not_written_to_again() {
        let (gate, spill) = gated(0, 10_000);
        let mut slots = vec![spill.keep(vec![0; 100])];
        spill.wait_until_written();
        gate.set_broken(io::ErrorKind::Other);
        slots.push(spill.keep(vec![1; 100]));
        wait_until(|| spill.shared.failure.get().is_some());
        gate.set_broken(None);
        slots.extend((2..6).map(|i| spill.keep(vec![i; 100])));
        wait_until(|| spill.queue.get().unwrap().is_empty());
        thread::sleep(Duration::from_millis(20));
        for (i, slot) in slots.iter().enumerate() {
            assert_eq!(on_disk(slot), i == 0);
            assert_eq!(*spill.load(slot).unwrap(), vec![i as u8; 100]);
        }
    }

    #[test]
    fn dropping_a_recording_never_waits_for_a_stuck_disk() {
        let (gate, spill) = gated(0, u64::MAX);
        gate.set_stuck(true);
        let slots: Vec<_> = (0..50).map(|i| spill.keep(vec![i; 100])).collect();
        gate.wait_for_stuck(1);
        // 硬盘到最后才放开，等它就会停在这里
        drop(slots);
        drop(spill);
        gate.set_stuck(false);
        gate.wait_for_close();
        // 不要了的不再写
        assert_eq!(gate.written(), 100);
    }

    #[test]
    fn closing_the_file_is_left_to_the_writing_thread() {
        for failed in [false, true] {
            let (gate, spill) = gated(0, 1000);
            let mut slots = vec![spill.keep(vec![1; 100])];
            spill.wait_until_written();
            if failed {
                gate.set_broken(io::ErrorKind::Other);
                slots.push(spill.keep(vec![2; 100]));
                wait_until(|| spill.shared.failure.get().is_some());
                thread::sleep(Duration::from_millis(20));
            }
            gate.set_stuck(true);
            drop((slots, spill));
            gate.wait_for_stuck(1);
            gate.set_stuck(false);
            gate.wait_for_close();
        }
    }

    #[test]
    fn the_temporary_file_reads_back_and_disappears() {
        let folder = std::env::temp_dir().join(format!("jietuba_spill_{}", std::process::id()));
        std::fs::create_dir(&folder).unwrap();
        let files = || std::fs::read_dir(&folder).unwrap().count();
        let file = TempFile::create(&folder, 0).unwrap();
        assert_eq!(files(), usize::from(cfg!(windows)));
        file.write(&[1; 1000]).unwrap();
        file.write(&[2; 500]).unwrap();
        let mut data = [0; 600];
        file.read(900, &mut data).unwrap();
        assert_eq!((&data[..100], &data[100..]), (&[1; 100][..], &[2; 500][..]));
        assert!(file.read(1400, &mut data).is_err());
        drop(file);
        assert_eq!(files(), 0);
        std::fs::remove_dir(&folder).unwrap();
        assert!(TempFile::create(&folder, 0).is_err());
    }

    #[cfg(windows)]
    #[test]
    fn a_drive_that_is_almost_full_is_left_alone() {
        let file = TempFile::create(&std::env::temp_dir(), u64::MAX).unwrap();
        assert_eq!(file.write(&[1; 100]).unwrap_err().kind(), io::ErrorKind::StorageFull);
        assert_eq!(file.writer.metadata().unwrap().len(), 0);
    }

    #[cfg(windows)]
    #[test]
    fn free_space_is_that_of_the_drive() {
        assert!(free_space(&std::env::temp_dir()).unwrap() > 0);
        assert_eq!(free_space(Path::new("Z:\\no\\such\\folder")), None);
    }
}
