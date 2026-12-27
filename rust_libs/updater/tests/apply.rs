//! 用编出来的更新器走一遍 `apply`。更新器自己冒充主程序：不带参数运行时打印版本就退出。
#![cfg(windows)]
use jietuba_updater::{hash_file, random_id, transaction, write_json};
use serde_json::{json, Value};
use std::{
    fs,
    io::{BufRead, BufReader, Write},
    os::windows::io::AsRawHandle,
    path::{Path, PathBuf},
    process::{Command, Stdio},
    sync::{Mutex, MutexGuard, PoisonError},
    time::{Duration, Instant},
};
use windows_sys::Win32::Storage::FileSystem::LockFile;

const HELPER: &str = env!("CARGO_BIN_EXE_jietuba_updater");

/// 每条用例都启动同名的程序，同时跑会撞上别条正在退出的进程。
static ONE_AT_A_TIME: Mutex<()> = Mutex::new(());

struct Install {
    root: PathBuf,
    exe: PathBuf,
    _alone: MutexGuard<'static, ()>,
}
impl Drop for Install {
    fn drop(&mut self) {
        let _ = fs::remove_dir_all(&self.root);
    }
}
/// 尾部多几个字节的 PE 照样能运行，用来区分版本。
fn write_app(path: &Path, version: &str) {
    let mut bytes = fs::read(HELPER).unwrap();
    bytes.extend_from_slice(version.as_bytes());
    fs::write(path, bytes).unwrap();
}
/// 刚退出的进程可能还占着文件，等它放手。
fn rename(from: &Path, to: &Path) {
    let started = Instant::now();
    while let Err(error) = fs::rename(from, to) {
        assert!(started.elapsed() < Duration::from_secs(10), "{error}");
        std::thread::sleep(Duration::from_millis(50));
    }
}
impl Install {
    fn new(version: &str) -> Self {
        let alone = ONE_AT_A_TIME.lock().unwrap_or_else(PoisonError::into_inner);
        let root = std::env::temp_dir().join(random_id());
        fs::create_dir_all(root.join("app")).unwrap();
        let root = fs::canonicalize(root).unwrap();
        let exe = root.join("app").join("jietuba_lite.exe");
        write_app(&exe, version);
        Self { root, exe, _alone: alone }
    }
    fn journals(&self) -> Vec<PathBuf> {
        let folder = self.exe.parent().unwrap().join(".jietuba-update");
        fs::read_dir(folder)
            .into_iter()
            .flatten()
            .map(|entry| entry.unwrap().path())
            .filter(|path| path.is_dir())
            .collect()
    }
    fn is(&self, version: &str) -> bool {
        fs::read(&self.exe).unwrap().ends_with(version.as_bytes())
    }
    /// 返回失败的错误码；成功时等更新完全结束。
    fn update(&self, from: &str, to: &str) -> Result<(), String> {
        let cache = self.root.join("cache");
        let id = random_id();
        let stage = cache.join(&id);
        fs::create_dir_all(&stage).unwrap();
        write_app(&stage.join("app.exe"), to);
        let tag = format!("release-{to}");
        let arch = if cfg!(target_arch = "aarch64") { "arm64" } else { "x64" };
        write_json(
            &stage.join("prepared.json"),
            &json!({"executable": self.exe, "current_version": from, "staged_hash": hash_file(&stage.join("app.exe")).unwrap(),
                "release": {"tag_name": tag, "title": "", "notes": "", "url": "", "arch": arch,
                    "asset_name": format!("jietuba_lite-{tag}-{arch}.zip"), "artifact": {"urls": []}}}),
        )
        .unwrap();
        let mut child = Command::new(HELPER)
            .args(["apply", "--variant", "lite", "--current-version", from, "--transaction", &id])
            // 空的失败提示：失败时不弹框，否则用例会停着等人点「确定」。
            .args(["--failure-message", ""])
            .arg("--install-exe")
            .arg(&self.exe)
            .arg("--cache-dir")
            .arg(&cache)
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .spawn()
            .unwrap();
        let mut input = child.stdin.take().unwrap();
        let mut outcome = Err("no result".to_owned());
        let mut result = PathBuf::new();
        for line in BufReader::new(child.stdout.take().unwrap()).lines() {
            let event: Value = serde_json::from_str(&line.unwrap()).unwrap();
            match event["event"].as_str().unwrap() {
                "ready" => {
                    let go = json!({"protocol": 1, "transaction": id, "command": "go"});
                    writeln!(input, "{go}").unwrap();
                }
                "handed_off" => {
                    result = event["data"]["result"].as_str().unwrap().into();
                    outcome = Ok(());
                }
                "error" => outcome = Err(event["data"]["code"].as_str().unwrap().to_owned()),
                _ => {}
            }
        }
        child.wait().unwrap();
        outcome?;
        let started = Instant::now();
        while !result.exists() {
            assert!(started.elapsed() < Duration::from_secs(20), "更新没有结束");
            std::thread::sleep(Duration::from_millis(20));
        }
        let result: Value = serde_json::from_slice(&fs::read(result).unwrap()).unwrap();
        assert_eq!(result["event"], "complete", "{result}");
        Ok(())
    }
}

#[test]
fn updates_go_on_after_the_folder_moves_and_the_exe_is_renamed() {
    let mut app = Install::new("2.2.8");
    app.update("2.2.8", "2.2.9").unwrap();
    rename(&app.root.join("app"), &app.root.join("moved"));
    app.exe = app.root.join("moved").join("jietuba_lite.exe");
    app.update("2.2.9", "2.3.0").unwrap();
    let renamed = app.root.join("moved").join("shot.exe");
    rename(&app.exe, &renamed);
    app.exe = renamed;
    app.update("2.3.0", "2.4.0").unwrap();
    assert!(app.is("2.4.0"));
    // 只留最近一次的备份。
    assert_eq!(app.journals().len(), 1);
}

#[test]
fn a_moved_installation_can_still_go_back_to_its_backup() {
    let mut app = Install::new("2.2.8");
    app.update("2.2.8", "2.2.9").unwrap();
    rename(&app.root.join("app"), &app.root.join("moved"));
    app.exe = app.root.join("moved").join("jietuba_lite.exe");
    let id = app.journals()[0].file_name().unwrap().to_string_lossy().into_owned();
    transaction::recover(&app.exe, &id).unwrap();
    assert!(app.is("2.2.8"));
    assert!(!app.root.join("app").exists());
}

#[test]
fn an_interrupted_update_or_a_damaged_record_does_not_block_the_next_one() {
    let app = Install::new("2.2.8");
    let staged = app.root.join("staged.exe");
    write_app(&staged, "2.2.9");
    // 停在交接途中的更新，和写了一半的记录。
    transaction::prepare(&app.exe, &staged, &random_id()).unwrap();
    let damaged = app.exe.parent().unwrap().join(".jietuba-update").join(random_id());
    fs::create_dir(&damaged).unwrap();
    fs::write(damaged.join("journal.json"), b"").unwrap();
    app.update("2.2.8", "2.2.9").unwrap();
    assert!(app.is("2.2.9"));
    assert_eq!(app.journals().len(), 1);
}

#[test]
fn the_backup_of_another_edition_in_the_same_folder_is_kept() {
    let mut app = Install::new("2.2.8");
    app.update("2.2.8", "2.2.9").unwrap();
    let lite = app.journals().remove(0);
    app.exe = app.exe.with_file_name("jietuba_pp.exe");
    write_app(&app.exe, "2.2.8");
    app.update("2.2.8", "2.2.9").unwrap();
    assert!(lite.join("backup.exe").exists());
    assert_eq!(app.journals().len(), 2);
    let id = lite.file_name().unwrap().to_string_lossy();
    assert_eq!(transaction::recover(&app.exe, &id).unwrap_err().code, "path");
}

#[test]
fn a_failed_preparation_leaves_no_record() {
    let app = Install::new("2.2.8");
    let staged = app.root.join("staged.exe");
    write_app(&staged, "2.2.9");
    // 锁住文件中间的一个字节：文件头读得到，读完整个文件会失败。
    let file = fs::File::open(&staged).unwrap();
    assert_ne!(unsafe { LockFile(file.as_raw_handle(), 100_000, 0, 1, 0) }, 0);
    let error = transaction::prepare(&app.exe, &staged, &random_id()).unwrap_err();
    assert_eq!(error.code, "file_in_use");
    assert!(app.journals().is_empty());
}

#[test]
fn the_reason_the_worker_stopped_reaches_the_application() {
    let app = Install::new("2.2.8");
    let folder = app.exe.parent().unwrap().join(".jietuba-update");
    fs::create_dir(&folder).unwrap();
    let lock = folder.join("lock");
    fs::write(&lock, b"").unwrap();
    let mut permissions = fs::metadata(&lock).unwrap().permissions();
    permissions.set_readonly(true);
    fs::set_permissions(&lock, permissions.clone()).unwrap();
    assert_eq!(app.update("2.2.8", "2.2.9").unwrap_err(), "permission");
    #[allow(clippy::permissions_set_readonly_false)]
    permissions.set_readonly(false);
    fs::set_permissions(&lock, permissions).unwrap();
    assert!(app.is("2.2.8"));
}
