//! 帧存储 — 全部帧数据的唯一所有者
//!
//! 录制阶段：接收 BGRA bytes → JPEG 压缩 → 存入 Vec
//! 回放阶段：按索引 JPEG 解码 → resize → RGB24 返回
//! 导出阶段：批量解码 → 量化 → GIF 编码
//!
//! 压缩数据多了以后写进临时文件，见 [`crate::spill`]。

use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};

use crate::jpeg;
use crate::resize::resize_rgb;
use crate::spill::{Slot, Spill};

pub use crate::spill::{BeforeAccess, Trouble};

// ── 单帧数据 ──

/// 一帧压缩后的数据
pub(crate) struct JpegFrame {
    /// JPEG 压缩后的字节；画面没变的相邻帧共用一份
    data: Arc<Slot>,
    /// 距录制开始的毫秒数
    elapsed_ms: u32,
}

// ── 录制配置 ──

/// 录制配置
pub struct RecordConfig {
    /// JPEG 压缩质量 (1-100)
    pub jpeg_quality: i32,
}

impl Default for RecordConfig {
    fn default() -> Self {
        Self { jpeg_quality: 95 }
    }
}

// ── 录制状态 ──

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum RecordState {
    Idle,
    Recording,
    Paused,
    Stopped,
}

// ── FrameStore ──

pub struct FrameStore {
    /// 录制区域宽度
    width: u32,
    /// 录制区域高度
    height: u32,
    /// 帧率
    fps: u32,
    /// 配置
    config: RecordConfig,

    /// 帧数据（JPEG 压缩）
    frames: Mutex<Vec<JpegFrame>>,
    pub(crate) spill: Spill,

    /// 录制状态
    state: Mutex<RecordState>,
    /// 取消标志（用于 export_gif 中断）
    cancel_flag: AtomicBool,
}

impl FrameStore {
    /// 创建新的帧存储
    pub fn new(width: u32, height: u32, fps: u32, config: RecordConfig) -> Self {
        Self::with_spill(width, height, fps, config, Spill::default())
    }

    /// 测试用：内存里只留 `memory` 字节、最多攒 `max_backlog` 字节，硬盘剩余不到 `keep_free` 字节就不写，读写临时文件前先问 `before`
    pub fn for_test(width: u32, height: u32, fps: u32, memory: u64, max_backlog: u64, keep_free: u64, before: BeforeAccess) -> Self {
        Self::with_spill(width, height, fps, RecordConfig::default(), Spill::watched(memory, max_backlog, keep_free, before))
    }

    pub(crate) fn with_spill(width: u32, height: u32, fps: u32, config: RecordConfig, spill: Spill) -> Self {
        Self {
            width,
            height,
            fps,
            config,
            frames: Mutex::new(Vec::with_capacity(256)),
            spill,
            state: Mutex::new(RecordState::Idle),
            cancel_flag: AtomicBool::new(false),
        }
    }

    // ══════════════════════════════════════════════
    //  元信息接口
    // ══════════════════════════════════════════════

    pub fn width(&self) -> u32 {
        self.width
    }

    pub fn height(&self) -> u32 {
        self.height
    }

    pub fn fps(&self) -> u32 {
        self.fps
    }

    pub fn frame_count(&self) -> usize {
        self.frames.lock().unwrap().len()
    }

    /// 数据写不进硬盘、内存里也攒了太多时，录制该停下的原因和给日志看的说明
    pub fn trouble(&self) -> Option<&(Trouble, String)> {
        self.spill.trouble()
    }

    /// 获取指定帧的时间戳（毫秒）
    pub fn get_elapsed_ms(&self, index: usize) -> Option<u32> {
        let frames = self.frames.lock().unwrap();
        frames.get(index).map(|f| f.elapsed_ms)
    }

    /// 总录制时长（毫秒），基于最后一帧的时间戳
    pub fn total_duration_ms(&self) -> u32 {
        let frames = self.frames.lock().unwrap();
        frames.last().map(|f| f.elapsed_ms).unwrap_or(0)
    }

    /// 获取所有帧的时间戳列表
    pub fn frame_timestamps(&self) -> Vec<u32> {
        let frames = self.frames.lock().unwrap();
        frames.iter().map(|f| f.elapsed_ms).collect()
    }

    // ══════════════════════════════════════════════
    //  录制状态接口
    // ══════════════════════════════════════════════

    pub fn state(&self) -> RecordState {
        *self.state.lock().unwrap()
    }

    pub fn is_recording(&self) -> bool {
        *self.state.lock().unwrap() == RecordState::Recording
    }

    pub fn is_paused(&self) -> bool {
        *self.state.lock().unwrap() == RecordState::Paused
    }

    pub fn set_state(&self, state: RecordState) {
        *self.state.lock().unwrap() = state;
    }

    // ══════════════════════════════════════════════
    //  录制阶段：接收帧
    // ══════════════════════════════════════════════

    /// 按本次录制的画质压缩一帧 BGRA 画面，不存入
    pub(crate) fn encode(&self, bgra: &[u8]) -> Result<Vec<u8>, String> {
        jpeg::encode_bgra(bgra, self.width, self.height, self.config.jpeg_quality)
    }

    /// 压缩并存入一帧 BGRA 数据
    pub fn push_bgra(&self, bgra: &[u8], elapsed_ms: u32) -> Result<(), String> {
        self.push_jpeg(self.encode(bgra)?, elapsed_ms);
        Ok(())
    }

    /// 压缩并存入一帧 RGB24 数据
    pub fn push_rgb(&self, rgb: &[u8], elapsed_ms: u32) -> Result<(), String> {
        self.push_jpeg(jpeg::encode_rgb(rgb, self.width, self.height, self.config.jpeg_quality)?, elapsed_ms);
        Ok(())
    }

    /// 存入压缩好的一帧
    pub(crate) fn push_jpeg(&self, data: Vec<u8>, elapsed_ms: u32) {
        let data = self.spill.keep(data);
        self.frames.lock().unwrap().push(JpegFrame { data, elapsed_ms });
    }

    /// 画面与上一帧相同，只多记一个时间点；还没有帧时不做任何事
    pub(crate) fn push_repeat(&self, elapsed_ms: u32) {
        let mut frames = self.frames.lock().unwrap();
        if let Some(data) = frames.last().map(|frame| frame.data.clone()) {
            frames.push(JpegFrame { data, elapsed_ms });
        }
    }

    // ══════════════════════════════════════════════
    //  回放阶段：单帧解码
    // ══════════════════════════════════════════════

    /// 解码单帧为 RGB24（可选 resize 到 display 尺寸）
    ///
    /// 用于 seek 预览 / 首帧展示
    pub fn get_frame_rgb(
        &self,
        index: usize,
        display_w: u32,
        display_h: u32,
    ) -> Result<Vec<u8>, String> {
        let (data, _) = self.clone_jpeg(index)?;
        let decoded = jpeg::decode_to_rgb(&data)?;

        // 如果需要 resize
        if display_w > 0 && display_h > 0
            && (decoded.width != display_w || decoded.height != display_h)
        {
            resize_rgb(&decoded.rgb, decoded.width, decoded.height, display_w, display_h)
        } else {
            Ok(decoded.rgb)
        }
    }

    // ══════════════════════════════════════════════
    //  取消标志 (用于 GIF 导出中断)
    // ══════════════════════════════════════════════

    pub fn set_cancel(&self, cancel: bool) {
        self.cancel_flag.store(cancel, Ordering::Relaxed);
    }

    pub fn is_cancelled(&self) -> bool {
        self.cancel_flag.load(Ordering::Relaxed)
    }

    // ══════════════════════════════════════════════
    //  内部：访问原始 JPEG 数据 (供 decoder / gif_export 使用)
    // ══════════════════════════════════════════════

    /// 取单帧 JPEG 数据和时间戳；写到盘上的在放开锁以后读，硬盘慢时不挡住别的线程
    pub(crate) fn clone_jpeg(&self, index: usize) -> Result<(Arc<Vec<u8>>, u32), String> {
        let (data, elapsed_ms) = {
            let frames = self.frames.lock().unwrap();
            let frame = frames
                .get(index)
                .ok_or_else(|| format!("frame index {index} out of range (count={})", frames.len()))?;
            (frame.data.clone(), frame.elapsed_ms)
        };
        Ok((self.spill.load(&data)?, elapsed_ms))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::spill::tests::{gated, Gate};

    fn make_bgra(w: u32, h: u32) -> Vec<u8> {
        vec![128u8; (w * h * 4) as usize]
    }

    #[test]
    fn basic_push_and_get() {
        let store = FrameStore::new(64, 48, 15, RecordConfig::default());
        let bgra = make_bgra(64, 48);

        store.push_bgra(&bgra, 0).unwrap();
        store.push_bgra(&bgra, 67).unwrap();
        store.push_bgra(&bgra, 133).unwrap();

        assert_eq!(store.frame_count(), 3);
        assert_eq!(store.get_elapsed_ms(0), Some(0));
        assert_eq!(store.get_elapsed_ms(1), Some(67));
        assert_eq!(store.get_elapsed_ms(2), Some(133));
        assert_eq!(store.total_duration_ms(), 133);
        assert_eq!(store.frame_timestamps(), vec![0, 67, 133]);

        // 解码
        let rgb = store.get_frame_rgb(0, 0, 0).unwrap();
        assert_eq!(rgb.len(), (64 * 48 * 3) as usize);

        // resize 解码
        let rgb_small = store.get_frame_rgb(0, 32, 24).unwrap();
        assert_eq!(rgb_small.len(), (32 * 24 * 3) as usize);
    }

    /// 前几帧之后都写到盘上的一段录制，每帧一种灰度
    fn spilled_store(frames: u8) -> (Arc<Gate>, Arc<FrameStore>) {
        let (gate, spill) = gated(1500, u64::MAX);
        let store = Arc::new(FrameStore::with_spill(64, 48, 15, RecordConfig::default(), spill));
        for i in 0..frames {
            store.push_bgra(&vec![i * 10; 64 * 48 * 4], u32::from(i) * 100).unwrap();
        }
        (gate, store)
    }

    #[test]
    fn frames_read_the_same_from_memory_and_from_the_disk() {
        let (_, store) = spilled_store(20);
        let whole = FrameStore::new(64, 48, 15, RecordConfig::default());
        (0..20u8).for_each(|i| whole.push_bgra(&vec![i * 10; 64 * 48 * 4], 0).unwrap());
        store.spill.wait_until_written();
        for i in 0..20 {
            assert_eq!(store.get_frame_rgb(i, 0, 0).unwrap(), whole.get_frame_rgb(i, 0, 0).unwrap(), "{i}");
        }
        assert!(store.get_frame_rgb(20, 0, 0).is_err());
    }

    #[test]
    fn a_repeated_picture_is_written_once() {
        let (gate, store) = spilled_store(10);
        let last = store.get_frame_rgb(9, 0, 0).unwrap();
        store.spill.wait_until_written();
        (0..500).for_each(|i| store.push_repeat(1000 + i));
        store.push_bgra(&vec![200; 64 * 48 * 4], 2000).unwrap();
        assert_eq!(store.frame_count(), 511);
        assert_eq!(store.get_frame_rgb(400, 0, 0).unwrap(), last);
        assert!(gate.written() < 20_000);
    }

    #[test]
    fn a_stuck_read_does_not_hold_up_recording_or_other_frames() {
        let (gate, store) = spilled_store(10);
        store.spill.wait_until_written();
        gate.set_stuck(true);
        let reader = std::thread::spawn({
            let store = store.clone();
            move || store.get_frame_rgb(3, 0, 0)
        });
        gate.wait_for_stuck(1);
        store.push_bgra(&make_bgra(64, 48), 5000).unwrap();
        assert_eq!(store.total_duration_ms(), 5000);
        assert!(store.get_frame_rgb(0, 0, 0).is_ok());
        assert!(!reader.is_finished());
        gate.set_stuck(false);
        assert!(reader.join().unwrap().is_ok());
    }

    #[test]
    fn state_transitions() {
        let store = FrameStore::new(64, 48, 15, RecordConfig::default());
        assert_eq!(store.state(), RecordState::Idle);
        assert!(!store.is_recording());
        assert!(!store.is_paused());

        store.set_state(RecordState::Recording);
        assert!(store.is_recording());

        store.set_state(RecordState::Paused);
        assert!(store.is_paused());
        assert!(!store.is_recording());
    }

    #[test]
    fn bgra_size_mismatch() {
        let store = FrameStore::new(64, 48, 15, RecordConfig::default());
        let bad = vec![0u8; 100];
        assert!(store.push_bgra(&bad, 0).is_err());
    }
}
