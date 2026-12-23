//! Synchronous, HDR-aware screen capture built on DXGI Desktop Duplication.

use std::time::{Duration, Instant};

use windows::Win32::Graphics::Direct3D11::{ID3D11Device, ID3D11DeviceContext, ID3D11Texture2D};
use windows::Win32::Graphics::Dxgi::Common::{
    DXGI_MODE_ROTATION_IDENTITY, DXGI_MODE_ROTATION_ROTATE90, DXGI_MODE_ROTATION_ROTATE270,
};

use super::display::{self, MonitorDescriptor, Rect};
use super::gpu::{self, GpuCompositor, GpuToneMapper};
use crate::d3d11::{create_d3d_device_for_monitor, create_video_device_for_monitor, device_drives_monitor};
use crate::dxgi_duplication_api::{DxgiDuplicationApi, DxgiDuplicationFormat, Error as DuplicationError};
use crate::monitor::Monitor as NativeMonitor;

const CAPTURE_FORMATS: [DxgiDuplicationFormat; 3] =
    [DxgiDuplicationFormat::Rgba16F, DxgiDuplicationFormat::Rgba8, DxgiDuplicationFormat::Bgra8];
const PERFORMANCE_SAMPLE_LIMIT: usize = 240;
/// How stale the display topology may get under [`Capture::region_texture`], which is called once
/// per video frame and cannot afford an enumeration each time.
const TOPOLOGY_CHECK_INTERVAL: Duration = Duration::from_secs(1);

/// A monitor exposed by [`Capture::monitors`].
///
/// Index zero describes the complete virtual desktop. Positive indexes correspond to the current
/// Windows `EnumDisplayMonitors` order and are valid inputs to [`Capture::grab`]. All coordinates
/// and dimensions are physical pixels.
#[derive(Clone, Debug, Eq, PartialEq)]
pub struct Monitor {
    /// Capture selector: zero for the virtual desktop, otherwise a one-based physical monitor.
    pub index: usize,
    /// Physical-pixel monitor bounds in the virtual desktop.
    pub rect: Rect,
    /// Whether this selector represents the combined virtual desktop.
    pub is_virtual_desktop: bool,
    /// GDI display device name, or `"VIRTUAL_DESKTOP"` for selector zero.
    pub device_name: String,
    /// Human-readable target name, when Windows provides one.
    pub friendly_name: String,
    /// Whether Windows currently has Advanced Color enabled on this physical output.
    pub hdr_enabled: bool,
    /// Whether this physical output reports Advanced Color support.
    pub hdr_supported: bool,
}

/// How FP16 HDR pixels are fitted into 8-bit sRGB output. SDR monitors are unaffected.
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub enum ToneMapping {
    /// SDR content passes through bit-exact and brighter pixels are scaled back to white.
    ///
    /// The result depends only on each pixel, so overlapping captures of the same content match,
    /// which is what scroll stitching and frame-to-frame recording rely on.
    #[default]
    Static,
    /// When a monitor shows enough HDR content, its whole image is darkened along the
    /// ST 2094-50 reference-white curve so highlights keep their gradation; otherwise identical to
    /// [`Self::Static`]. The curve follows the content, so the same pixel can map differently
    /// from one capture to the next.
    Adaptive,
}

/// Per-output provenance attached to a completed [`Frame`].
#[derive(Clone, Debug, PartialEq)]
pub struct FrameMonitorInfo {
    /// One-based physical monitor index.
    pub index: usize,
    /// Physical-pixel source rectangle in the virtual desktop.
    pub rect: Rect,
    /// Whether Advanced Color was enabled when this topology was inspected.
    pub hdr_enabled: bool,
    /// DXGI duplication source format, for example `"rgba16f"`.
    pub source_format: String,
    /// Windows DisplayConfig transport color encoding, if reported.
    pub source_color_space: Option<String>,
    /// The capture library's fixed output format, always `"bgra8"`.
    pub output_format: String,
    /// Peak, relative to desktop white, that adaptive tone mapping fitted into the output;
    /// `None` when the monitor was mapped statically.
    pub tone_map_peak: Option<f32>,
}

/// A tightly packed sRGB `BGRA8` screenshot.
#[derive(Clone, Debug, PartialEq)]
pub struct Frame {
    /// Tightly packed sRGB pixels in blue, green, red, alpha byte order.
    pub bgra: Vec<u8>,
    /// Output width in physical pixels.
    pub width: u32,
    /// Output height in physical pixels.
    pub height: u32,
    /// Diagnostic provenance for every physical monitor that contributed to this frame.
    pub monitor_info: Vec<FrameMonitorInfo>,
}

impl Frame {
    /// Returns the tightly packed sRGB BGRA8 bytes without making a copy.
    #[must_use]
    pub fn bgra(&self) -> &[u8] {
        &self.bgra
    }

    /// Returns a newly allocated, tightly packed sRGB BGR8 image.
    ///
    /// Alpha stripping is intentionally lazy so users who pass BGRA directly to Pillow or OpenCV
    /// do not pay for a second full-image copy.
    #[must_use]
    pub fn bgr(&self) -> Vec<u8> {
        let mut bgr = Vec::with_capacity(self.bgra.len() / 4 * 3);
        for pixel in self.bgra.chunks_exact(4) {
            bgr.extend_from_slice(&pixel[..3]);
        }
        bgr
    }
}

/// A region still on the GPU, as returned by [`Capture::region_texture`].
#[derive(Clone, Debug)]
pub struct RegionTexture {
    /// `BGRA8` UNORM texture holding sRGB bytes; it may be larger than the region.
    pub texture: ID3D11Texture2D,
    /// Horizontal position of the region inside `texture`.
    pub x: u32,
    /// Vertical position of the region inside `texture`.
    pub y: u32,
}

/// Rolling timing information gathered by [`Capture`].
#[derive(Clone, Debug, Default)]
pub struct CaptureStats {
    /// Number of successfully returned frames since construction or the last [`Capture::reset_stats`].
    pub frames: u64,
    /// Total wall-clock time spent inside successful [`Capture::grab`] calls.
    pub total_grab_time: Duration,
    /// Duration of the first successful capture, if one has completed.
    pub first_frame_time: Option<Duration>,
    /// Mean end-to-end `grab` duration over the retained rolling samples.
    pub average_grab_time: Option<Duration>,
    /// P95 end-to-end `grab` duration over the retained rolling samples.
    pub p95_grab_time: Option<Duration>,
    /// Mean final GPU-to-CPU readback duration over the retained rolling samples.
    pub average_readback_time: Option<Duration>,
}

/// Failures returned by the synchronous HDR capture API.
#[derive(thiserror::Error, Debug)]
pub enum Error {
    /// Display topology or Advanced Color inspection failed.
    #[error("failed to inspect Windows display topology: {0}")]
    Display(#[from] display::Error),
    /// A monitor could not be resolved from its Windows enumeration index.
    #[error("failed to resolve Windows monitor: {0}")]
    Monitor(#[from] crate::monitor::Error),
    /// DXGI Desktop Duplication failed.
    #[error("DXGI Desktop Duplication failed: {0}")]
    Duplication(#[from] DuplicationError),
    /// D3D11 color conversion or composition failed.
    #[error("GPU HDR conversion failed: {0}")]
    Gpu(String),
    /// A selected monitor does not exist in the current topology.
    #[error("monitor index {index} is not present in the current topology")]
    InvalidMonitorIndex {
        /// The invalid capture selector supplied by the caller.
        index: usize,
    },
    /// No active physical displays were found.
    #[error("Windows reported no active displays")]
    NoDisplays,
    /// A requested region is empty or reaches outside the virtual desktop.
    #[error("region {0:?} is empty or lies outside the virtual desktop")]
    InvalidRegion(Rect),
    /// A virtual-desktop rectangle could not fit in an addressable D3D11 texture.
    #[error("virtual desktop dimensions are invalid or exceed D3D11 limits")]
    InvalidVirtualDesktop,
    /// The selected monitor has not delivered an initial desktop-duplication frame before timeout.
    #[error("monitor {index} did not deliver an initial frame within {timeout_ms} ms")]
    InitialFrameTimeout {
        /// One-based physical monitor index that did not produce a frame.
        index: usize,
        /// Timeout used for the attempted `AcquireNextFrame` call.
        timeout_ms: u32,
    },
    /// DXGI invalidated a session because display state changed.
    #[error("DXGI duplication access was lost")]
    AccessLost,
    /// No duplication sessions exist because the last rebuild failed; the next capture retries it.
    #[error("no capture sessions are available after a failed rebuild")]
    SessionsUnavailable,
    /// The region spans monitors on different GPUs, so no single texture can hold it.
    #[error("region spans monitors on different GPUs")]
    CrossAdapterRegion,
    /// A monitor's DXGI frame dimensions no longer match its display-topology rectangle.
    #[error(
        "monitor {index} changed dimensions from {expected_width}x{expected_height} to {actual_width}x{actual_height}"
    )]
    DimensionsChanged {
        /// One-based physical monitor index.
        index: usize,
        /// Width recorded when the session was created.
        expected_width: u32,
        /// Height recorded when the session was created.
        expected_height: u32,
        /// Width returned by the acquired DXGI frame.
        actual_width: u32,
        /// Height returned by the acquired DXGI frame.
        actual_height: u32,
    },
}

/// A persistent, synchronous HDR-aware capture service.
///
/// Construction establishes one DXGI Desktop Duplication session per physical monitor. Sessions
/// are retained across calls to [`Self::grab`]; the implementation polls display topology before
/// each capture and atomically rebuilds the sessions when HDR state, display geometry, or monitor
/// membership changes. On `DXGI_ERROR_ACCESS_LOST`, the failed capture is retried once after a
/// rebuild.
pub struct Capture {
    timeout_ms: u32,
    monitors: Vec<Monitor>,
    displays: Vec<MonitorDescriptor>,
    virtual_rect: Rect,
    /// The recorded region of a [`Self::for_video`] capture; `None` for screenshots.
    video_region: Option<Rect>,
    topology_checked: Instant,
    shared_device: ID3D11Device,
    shared_context: ID3D11DeviceContext,
    sessions: Vec<MonitorSession>,
    compositor: Option<GpuCompositor>,
    stats: CaptureStats,
    grab_samples: Vec<Duration>,
    readback_samples: Vec<Duration>,
}

struct MonitorSession {
    display: MonitorDescriptor,
    duplication: DxgiDuplicationApi,
    converter: GpuToneMapper,
    shares_primary_device: bool,
    source_format: DxgiDuplicationFormat,
    has_frame: bool,
    /// Frame dimensions Desktop Duplication actually delivers, i.e. the panel's native
    /// pre-rotation orientation. Differs from `display.rect` (post-rotation) whenever the monitor
    /// is rotated a quarter turn; comparing acquired frames against this instead of `display.rect`
    /// is what makes an ordinary rotated frame distinguishable from a real display-mode change.
    native_width: u32,
    native_height: u32,
}

impl MonitorSession {
    fn new(
        display: MonitorDescriptor,
        shared_device: &ID3D11Device,
        shared_context: &ID3D11DeviceContext,
        video: bool,
    ) -> Result<Self, Error> {
        let monitor = NativeMonitor::from_index(display.index)?;
        let duplication = match DxgiDuplicationApi::new_with_device(
            monitor,
            shared_device.clone(),
            shared_context.clone(),
            &CAPTURE_FORMATS,
        ) {
            Ok(duplication) => (duplication, true),
            Err(DuplicationError::OutputNotFound) => {
                // This output is on another adapter. The individual session creates a device on
                // that adapter; capture remains correct, with CPU composition as the explicit
                // cross-GPU fallback.
                let duplication = if video {
                    let handle = windows::Win32::Graphics::Gdi::HMONITOR(monitor.as_raw_hmonitor());
                    let (device, context) =
                        create_video_device_for_monitor(handle).map_err(DuplicationError::DirectXError)?;
                    DxgiDuplicationApi::new_with_device(monitor, device, context, &CAPTURE_FORMATS)?
                } else {
                    DxgiDuplicationApi::new_options(monitor, &CAPTURE_FORMATS)?
                };
                (duplication, false)
            }
            Err(error) => return Err(Error::Duplication(error)),
        };
        let source_format = duplication.0.format();
        // `IDXGIOutputDuplication::GetDesc().ModeDesc` reports the desktop-space (post-rotation)
        // mode, matching `display.rect` exactly. The frame texture `AcquireNextFrame` actually
        // hands back is in the panel's native (pre-rotation) orientation, so on a rotated monitor
        // this is swapped relative to the real per-frame dimensions. A failed rotation query (for
        // example on an indirect display driver) is treated as unrotated.
        let rotation =
            unsafe { duplication.0.output().GetDesc() }.map_or(DXGI_MODE_ROTATION_IDENTITY, |desc| desc.Rotation);
        let quarter_turn = rotation.0 == DXGI_MODE_ROTATION_ROTATE90.0 || rotation.0 == DXGI_MODE_ROTATION_ROTATE270.0;
        let (native_width, native_height) = if quarter_turn {
            (duplication.0.height(), duplication.0.width())
        } else {
            (duplication.0.width(), duplication.0.height())
        };
        let converter =
            GpuToneMapper::new(duplication.0.device(), native_width, native_height, display.sdr_white_level, rotation)?;

        Ok(Self {
            display,
            duplication: duplication.0,
            converter,
            shares_primary_device: duplication.1,
            source_format,
            has_frame: false,
            native_width,
            native_height,
        })
    }

    /// Acquires the newest desktop frame, if any, and renders the monitor with `tone_mapping`.
    fn update(&mut self, timeout_ms: u32, tone_mapping: ToneMapping) -> Result<(), Error> {
        self.acquire(timeout_ms, tone_mapping)?;
        // A cached frame may last have been rendered for a caller that asked for other tone mapping.
        self.converter.render(self.duplication.device_context(), tone_mapping)?;
        Ok(())
    }

    fn acquire(&mut self, timeout_ms: u32, tone_mapping: ToneMapping) -> Result<(), Error> {
        let deadline = Instant::now() + Duration::from_millis(u64::from(timeout_ms));

        loop {
            // A duplication session's very first `AcquireNextFrame` reliably returns a frame that
            // Windows has not yet filled with desktop content, and an idle desktop can return
            // further such frames afterwards. `LastPresentTime == 0` is how DXGI reports that the
            // desktop image carries no new content: the texture is blank before the first real
            // present and merely stale after it, so it must never be converted as if it were a
            // capture.
            let converted = match self.duplication.acquire_next_frame(remaining_ms(deadline)) {
                Ok(frame) if frame.frame_info().LastPresentTime == 0 => false,
                Ok(frame) => {
                    // Compared against the panel's native (pre-rotation) dimensions, not
                    // `display.rect`: a rotated monitor's frames never match `display.rect`
                    // directly, and that mismatch is expected on every frame, not a mode change.
                    if frame.width() != self.native_width || frame.height() != self.native_height {
                        return Err(Error::DimensionsChanged {
                            index: self.display.index,
                            expected_width: self.native_width,
                            expected_height: self.native_height,
                            actual_width: frame.width(),
                            actual_height: frame.height(),
                        });
                    }
                    self.source_format = frame.format();
                    self.converter.convert(frame.device_context(), frame.texture(), self.source_format, tone_mapping)?;
                    self.has_frame = true;
                    true
                }
                Err(DuplicationError::Timeout) if self.has_frame => return Ok(()),
                Err(DuplicationError::Timeout) => {
                    return Err(Error::InitialFrameTimeout { index: self.display.index, timeout_ms });
                }
                Err(DuplicationError::AccessLost) => return Err(Error::AccessLost),
                Err(error) => return Err(Error::Duplication(error)),
            };

            // DWM cannot deliver newer desktop updates while a frame is held. Holding it until the
            // next `grab` makes a zero-budget grab release and immediately re-acquire before DWM
            // has caught up, so it returns the previous grab's image however long ago that was.
            self.duplication.release_frame().map_err(|error| match error {
                DuplicationError::AccessLost => Error::AccessLost,
                error => Error::Duplication(error),
            })?;

            // The retained converted frame is still the most recent desktop content.
            if converted || self.has_frame {
                return Ok(());
            }

            // Only a content-free frame reaches this point, and only before the first real one.
            if Instant::now() >= deadline {
                return Err(Error::InitialFrameTimeout { index: self.display.index, timeout_ms });
            }
        }
    }

    fn frame_info(&self) -> FrameMonitorInfo {
        FrameMonitorInfo {
            index: self.display.index,
            rect: self.display.rect,
            hdr_enabled: self.display.hdr_enabled,
            source_format: source_format_name(self.source_format).to_owned(),
            source_color_space: self.display.color_space.clone(),
            output_format: "bgra8".to_owned(),
            tone_map_peak: self.converter.tone_map_peak(),
        }
    }
}

impl Capture {
    /// Creates a capture service using a 100 ms wait budget for each physical output.
    ///
    /// A frame may be returned from the persistent cache when the desktop did not change during
    /// that interval. The first frame from every requested monitor still requires a present.
    pub fn new() -> Result<Self, Error> {
        Self::with_timeout(100)
    }

    /// Creates a capture service with a per-monitor DXGI wait budget in milliseconds.
    pub fn with_timeout(timeout_ms: u32) -> Result<Self, Error> {
        Self::from_displays(timeout_ms, display::enumerate_displays()?, None, None)
    }

    /// Creates a capture service for recording `region`, in virtual-desktop physical pixels.
    ///
    /// Only the monitors the region touches get a session, so only this region (or parts of it)
    /// can be captured. The wait budget is zero and the D3D11 devices can be shared with a video
    /// encoder.
    ///
    /// `device` is a video device already in use, kept if it drives the region's monitor.
    pub fn for_video(region: Rect, device: Option<(ID3D11Device, ID3D11DeviceContext)>) -> Result<Self, Error> {
        Self::from_displays(0, display::enumerate_displays()?, Some(region), device)
    }

    /// `previous` is the shared device to keep using if it still can.
    fn from_displays(
        timeout_ms: u32,
        displays: Vec<MonitorDescriptor>,
        video_region: Option<Rect>,
        previous: Option<(ID3D11Device, ID3D11DeviceContext)>,
    ) -> Result<Self, Error> {
        let virtual_rect = virtual_rect(&displays)?;
        let selected = session_displays(&displays, video_region);
        // Anchor the shared device on a real active output instead of relying on D3D11's default
        // adapter selection. This maximizes the number of outputs that can share the GPU-only
        // composition path on multi-adapter machines.
        let anchor = anchor_display(&selected, video_region)
            .ok_or_else(|| video_region.map_or(Error::NoDisplays, Error::InvalidRegion))?;
        let anchor = NativeMonitor::from_index(anchor.index)?;
        let anchor = windows::Win32::Graphics::Gdi::HMONITOR(anchor.as_raw_hmonitor());
        let reusable = previous.filter(|(device, _)| {
            unsafe { device.GetDeviceRemovedReason() }.is_ok() && device_drives_monitor(device, anchor)
        });
        let (shared_device, shared_context) = match reusable {
            Some(previous) => previous,
            None if video_region.is_some() => {
                create_video_device_for_monitor(anchor).map_err(DuplicationError::DirectXError)?
            }
            None => create_d3d_device_for_monitor(anchor).map_err(DuplicationError::DirectXError)?,
        };
        let mut sessions = Vec::with_capacity(selected.len());
        for display in &selected {
            sessions.push(MonitorSession::new(
                (*display).clone(),
                &shared_device,
                &shared_context,
                video_region.is_some(),
            )?);
        }

        let all_share_primary_device = sessions.iter().all(|session| session.shares_primary_device);
        let needs_composition =
            video_region.is_none_or(|region| !selected.iter().any(|display| display.rect.contains(region)));
        let compositor = (needs_composition && all_share_primary_device)
            .then(|| GpuCompositor::new(&shared_device, virtual_rect.width, virtual_rect.height))
            .transpose()?;
        let monitors = public_monitors(&displays, virtual_rect);

        Ok(Self {
            timeout_ms,
            monitors,
            displays,
            virtual_rect,
            video_region,
            topology_checked: Instant::now(),
            shared_device,
            shared_context,
            sessions,
            compositor,
            stats: CaptureStats::default(),
            grab_samples: Vec::new(),
            readback_samples: Vec::new(),
        })
    }

    /// The device and immediate context [`Self::region_texture`] renders `region` with.
    ///
    /// They change only if the previous device can no longer be used, so compare devices after
    /// each call to `region_texture`.
    pub fn video_device(&self, region: Rect) -> Result<(ID3D11Device, ID3D11DeviceContext), Error> {
        let session = self.sessions.iter().find(|session| session.display.rect.contains(region));
        Ok(session.map_or_else(
            || (self.shared_device.clone(), self.shared_context.clone()),
            |session| (session.duplication.device().clone(), session.duplication.device_context().clone()),
        ))
    }

    /// The newest picture of `region`, left on the GPU. The next capture overwrites the texture's
    /// content.
    ///
    /// Display topology is re-checked at most once a second rather than on every call.
    pub fn region_texture(
        &mut self,
        region: Rect,
        timeout_ms: u32,
        tone_mapping: ToneMapping,
    ) -> Result<RegionTexture, Error> {
        // No displays means the last rebuild failed, which must be retried at once.
        if self.displays.is_empty() || self.topology_checked.elapsed() >= TOPOLOGY_CHECK_INTERVAL {
            self.refresh_topology()?;
        }
        self.with_retry(|capture| capture.region_texture_once(region, timeout_ms, tone_mapping))
    }

    /// Returns virtual-desktop selector zero followed by all physical monitor selectors.
    #[must_use]
    pub fn monitors(&self) -> &[Monitor] {
        &self.monitors
    }

    /// Returns a snapshot of the latest rolling capture timings.
    #[must_use]
    pub const fn stats(&self) -> &CaptureStats {
        &self.stats
    }

    /// Clears all rolling timing samples without disturbing DXGI sessions or cached frames.
    pub fn reset_stats(&mut self) {
        self.stats = CaptureStats::default();
        self.grab_samples.clear();
        self.readback_samples.clear();
    }

    /// Captures selector zero (the full virtual desktop) or a one-based physical monitor index.
    ///
    /// HDR FP16 source pixels are tone-mapped to sRGB BGRA8 on the GPU before readback. Same-GPU
    /// virtual desktops are composed in a single GPU texture and read back once. Mixed-adapter
    /// desktops keep tone mapping on each GPU and use a correct CPU composition fallback because
    /// D3D11 resources cannot be copied directly between independent adapters.
    pub fn grab(&mut self, monitor_index: usize) -> Result<Frame, Error> {
        self.grab_with_timeout(monitor_index, self.timeout_ms)
    }

    /// The per-output DXGI wait budget [`Self::grab`] uses.
    #[must_use]
    pub const fn timeout_ms(&self) -> u32 {
        self.timeout_ms
    }

    /// Captures a monitor with a one-call DXGI wait budget that overrides the configured default.
    ///
    /// This is useful for polling applications that normally keep a longer default timeout but
    /// occasionally need a non-blocking or low-latency capture attempt. A cached frame is still
    /// returned when no new desktop present arrives within the supplied interval.
    pub fn grab_with_timeout(&mut self, monitor_index: usize, timeout_ms: u32) -> Result<Frame, Error> {
        self.grab_with_tone_mapping(monitor_index, timeout_ms, ToneMapping::Static)
    }

    /// Captures a monitor like [`Self::grab_with_timeout`], fitting HDR pixels with `tone_mapping`.
    pub fn grab_with_tone_mapping(
        &mut self,
        monitor_index: usize,
        timeout_ms: u32,
        tone_mapping: ToneMapping,
    ) -> Result<Frame, Error> {
        self.grab_with_retry(|capture| capture.grab_once(monitor_index, timeout_ms, tone_mapping))
    }

    /// Captures `region`, in virtual-desktop physical pixels, fitting HDR pixels with `tone_mapping`.
    ///
    /// A region inside one monitor is cropped on the GPU so only its pixels are read back; one that
    /// spans monitors is cropped from the composed virtual desktop.
    pub fn grab_region(&mut self, region: Rect, timeout_ms: u32, tone_mapping: ToneMapping) -> Result<Frame, Error> {
        self.grab_with_retry(|capture| capture.grab_region_once(region, timeout_ms, tone_mapping))
    }

    fn grab_with_retry(&mut self, grab: impl FnMut(&mut Self) -> Result<Frame, Error>) -> Result<Frame, Error> {
        let start = Instant::now();
        self.refresh_topology()?;

        let result = self.with_retry(grab);

        if result.is_ok() {
            self.record_timing(start.elapsed(), Duration::ZERO);
        }
        result
    }

    fn with_retry<T>(&mut self, mut capture: impl FnMut(&mut Self) -> Result<T, Error>) -> Result<T, Error> {
        capture(self).or_else(|error| {
            if !matches!(error, Error::AccessLost | Error::DimensionsChanged { .. }) && !self.device_lost() {
                return Err(error);
            }
            // A display mode change invalidates both the duplication object and often the HDR
            // format; a lost device fails every later call. Re-enumerate first, then retry exactly
            // once so persistent failures surface.
            self.rebuild(display::enumerate_displays()?)?;
            capture(self)
        })
    }

    /// Whether a session's D3D device was removed or reset, e.g. by a driver update, a TDR
    /// recovery, or a GPU switch. Errors from such a device are not tied to one HRESULT, so the
    /// device is asked directly.
    fn device_lost(&self) -> bool {
        self.sessions
            .iter()
            .any(|session| unsafe { session.duplication.device().GetDeviceRemovedReason() }.is_err())
    }

    fn refresh_topology(&mut self) -> Result<(), Error> {
        let current = display::enumerate_displays()?;
        if current != self.displays {
            self.rebuild(current)?;
        }
        self.topology_checked = Instant::now();
        Ok(())
    }

    fn rebuild(&mut self, displays: Vec<MonitorDescriptor>) -> Result<(), Error> {
        let stats = std::mem::take(&mut self.stats);
        let grab_samples = std::mem::take(&mut self.grab_samples);
        let readback_samples = std::mem::take(&mut self.readback_samples);
        // DXGI allows only one live IDXGIOutputDuplication per output, so the replacement sessions
        // must be built after the current ones are gone, not before: building `rebuilt` while
        // `self.sessions` is still alive fails DuplicateOutput1 with E_INVALIDARG for every output
        // that the old and new session sets have in common. Clearing `displays` as well makes a
        // failed `from_displays` look like a topology change, so the next `refresh_topology`
        // retries the rebuild instead of capturing with no sessions.
        self.sessions.clear();
        self.compositor = None;
        self.displays.clear();
        // An encoder stays bound to a video capture's device for the whole recording.
        let previous = self.video_region.map(|_| (self.shared_device.clone(), self.shared_context.clone()));
        let mut rebuilt = Self::from_displays(self.timeout_ms, displays, self.video_region, previous)?;
        rebuilt.stats = stats;
        rebuilt.grab_samples = grab_samples;
        rebuilt.readback_samples = readback_samples;
        *self = rebuilt;
        Ok(())
    }

    fn grab_once(&mut self, monitor_index: usize, timeout_ms: u32, tone_mapping: ToneMapping) -> Result<Frame, Error> {
        if monitor_index == 0 {
            self.grab_virtual_desktop(timeout_ms, tone_mapping)
        } else {
            self.grab_monitor(monitor_index, timeout_ms, tone_mapping)
        }
    }

    fn grab_monitor(&mut self, monitor_index: usize, timeout_ms: u32, tone_mapping: ToneMapping) -> Result<Frame, Error> {
        let readback_start = Instant::now();
        let (bgra, width, height, monitor_info) = {
            let session = self
                .sessions
                .iter_mut()
                .find(|session| session.display.index == monitor_index)
                .ok_or(Error::InvalidMonitorIndex { index: monitor_index })?;
            session.update(timeout_ms, tone_mapping)?;
            (
                session.converter.readback(session.duplication.device_context())?,
                session.display.rect.width,
                session.display.rect.height,
                session.frame_info(),
            )
        };
        self.record_readback_timing(readback_start.elapsed());
        Ok(Frame { bgra, width, height, monitor_info: vec![monitor_info] })
    }

    fn grab_region_once(&mut self, region: Rect, timeout_ms: u32, tone_mapping: ToneMapping) -> Result<Frame, Error> {
        self.check_region(region)?;
        let Some(session) = self.sessions.iter_mut().find(|session| session.display.rect.contains(region)) else {
            let desktop = self.grab_virtual_desktop(timeout_ms, tone_mapping)?;
            return Ok(crop_frame(desktop, self.virtual_rect, region));
        };

        session.update(timeout_ms, tone_mapping)?;
        let readback_start = Instant::now();
        // Containment was checked above, so both offsets are non-negative and fit the output.
        let offset = (
            (i64::from(region.x) - i64::from(session.display.rect.x)) as u32,
            (i64::from(region.y) - i64::from(session.display.rect.y)) as u32,
            region.width,
            region.height,
        );
        let bgra = session.converter.readback_region(
            session.duplication.device(),
            session.duplication.device_context(),
            offset,
        )?;
        let monitor_info = vec![session.frame_info()];
        self.record_readback_timing(readback_start.elapsed());
        Ok(Frame { bgra, width: region.width, height: region.height, monitor_info })
    }

    fn check_region(&self, region: Rect) -> Result<(), Error> {
        // A video capture has no sessions for the monitors outside its region.
        let covered = self
            .displays
            .iter()
            .filter(|display| intersects(display.rect, region))
            .all(|display| self.sessions.iter().any(|session| session.display.index == display.index));
        if region.width == 0 || region.height == 0 || !self.virtual_rect.contains(region) || !covered {
            return Err(Error::InvalidRegion(region));
        }
        Ok(())
    }

    fn region_texture_once(
        &mut self,
        region: Rect,
        timeout_ms: u32,
        tone_mapping: ToneMapping,
    ) -> Result<RegionTexture, Error> {
        self.check_region(region)?;
        if let Some(session) = self.sessions.iter_mut().find(|session| session.display.rect.contains(region)) {
            session.update(timeout_ms, tone_mapping)?;
            return Ok(RegionTexture {
                texture: session.converter.output().clone(),
                x: offset_from_virtual(region.x, session.display.rect.x)?,
                y: offset_from_virtual(region.y, session.display.rect.y)?,
            });
        }

        self.update_all(timeout_ms, tone_mapping)?;
        let Some(compositor) = &self.compositor else {
            return Err(Error::CrossAdapterRegion);
        };
        compose(compositor, &self.shared_context, &self.sessions, self.virtual_rect)?;
        Ok(RegionTexture {
            texture: compositor.texture().clone(),
            x: offset_from_virtual(region.x, self.virtual_rect.x)?,
            y: offset_from_virtual(region.y, self.virtual_rect.y)?,
        })
    }

    fn update_all(&mut self, timeout_ms: u32, tone_mapping: ToneMapping) -> Result<(), Error> {
        // With no sessions CPU composition would return an all-black desktop as success.
        if self.sessions.is_empty() {
            return Err(Error::SessionsUnavailable);
        }
        for session in &mut self.sessions {
            session.update(timeout_ms, tone_mapping)?;
        }
        Ok(())
    }

    fn grab_virtual_desktop(&mut self, timeout_ms: u32, tone_mapping: ToneMapping) -> Result<Frame, Error> {
        self.update_all(timeout_ms, tone_mapping)?;

        let readback_start = Instant::now();
        let bgra = if let Some(compositor) = &mut self.compositor {
            compose(compositor, &self.shared_context, &self.sessions, self.virtual_rect)?;
            compositor.readback(&self.shared_context)?
        } else {
            self.compose_cross_adapter_cpu()?
        };
        self.record_readback_timing(readback_start.elapsed());

        Ok(Frame {
            bgra,
            width: self.virtual_rect.width,
            height: self.virtual_rect.height,
            monitor_info: self.sessions.iter().map(MonitorSession::frame_info).collect(),
        })
    }

    fn compose_cross_adapter_cpu(&mut self) -> Result<Vec<u8>, Error> {
        let total_bytes = self
            .virtual_rect
            .width
            .checked_mul(self.virtual_rect.height)
            .and_then(|pixels| pixels.checked_mul(4))
            .and_then(|bytes| usize::try_from(bytes).ok())
            .ok_or(Error::InvalidVirtualDesktop)?;
        let mut destination = vec![0_u8; total_bytes];
        for pixel in destination.chunks_exact_mut(4) {
            pixel[3] = 255;
        }

        let virtual_width = self.virtual_rect.width as usize;
        for session in &mut self.sessions {
            let source = session.converter.readback(session.duplication.device_context())?;
            let source_width = session.display.rect.width as usize;
            let source_height = session.display.rect.height as usize;
            let destination_x = offset_from_virtual(session.display.rect.x, self.virtual_rect.x)? as usize;
            let destination_y = offset_from_virtual(session.display.rect.y, self.virtual_rect.y)? as usize;
            for row in 0..source_height {
                let source_start = row * source_width * 4;
                let destination_start = ((destination_y + row) * virtual_width + destination_x) * 4;
                destination[destination_start..destination_start + source_width * 4]
                    .copy_from_slice(&source[source_start..source_start + source_width * 4]);
            }
        }
        Ok(destination)
    }

    fn record_timing(&mut self, grab_time: Duration, readback_time: Duration) {
        self.stats.frames += 1;
        self.stats.total_grab_time += grab_time;
        if self.stats.first_frame_time.is_none() {
            self.stats.first_frame_time = Some(grab_time);
        }
        push_sample(&mut self.grab_samples, grab_time);
        if !readback_time.is_zero() {
            push_sample(&mut self.readback_samples, readback_time);
        }
        self.update_timing_stats();
    }

    fn record_readback_timing(&mut self, readback_time: Duration) {
        push_sample(&mut self.readback_samples, readback_time);
        self.update_timing_stats();
    }

    fn update_timing_stats(&mut self) {
        self.stats.average_grab_time = average_duration(&self.grab_samples);
        self.stats.p95_grab_time = percentile_95(&self.grab_samples);
        self.stats.average_readback_time = average_duration(&self.readback_samples);
    }
}

/// The monitors that need a duplication session: all of them, or those a video region touches.
fn session_displays(displays: &[MonitorDescriptor], video_region: Option<Rect>) -> Vec<&MonitorDescriptor> {
    displays.iter().filter(|display| video_region.is_none_or(|region| intersects(display.rect, region))).collect()
}

/// The monitor the shared device is created for: the one holding the whole video region if any,
/// otherwise the first selected one.
fn anchor_display<'a>(selected: &[&'a MonitorDescriptor], video_region: Option<Rect>) -> Option<&'a MonitorDescriptor> {
    video_region
        .and_then(|region| selected.iter().find(|display| display.rect.contains(region)))
        .or_else(|| selected.first())
        .copied()
}

/// Whether the two rectangles share at least one pixel.
fn intersects(a: Rect, b: Rect) -> bool {
    i64::from(a.x.max(b.x)) < a.right().min(b.right()) && i64::from(a.y.max(b.y)) < a.bottom().min(b.bottom())
}

/// Copies every session's converted monitor to its place in the virtual-desktop texture.
fn compose(
    compositor: &GpuCompositor,
    context: &ID3D11DeviceContext,
    sessions: &[MonitorSession],
    virtual_rect: Rect,
) -> Result<(), Error> {
    let mut sources: Vec<(&ID3D11Texture2D, u32, u32)> = Vec::with_capacity(sessions.len());
    for session in sessions {
        sources.push((
            session.converter.output(),
            offset_from_virtual(session.display.rect.x, virtual_rect.x)?,
            offset_from_virtual(session.display.rect.y, virtual_rect.y)?,
        ));
    }
    compositor.compose(context, &sources);
    Ok(())
}

/// Cuts `region` out of a composed virtual-desktop frame; the caller keeps it inside `desktop_rect`.
fn crop_frame(desktop: Frame, desktop_rect: Rect, region: Rect) -> Frame {
    let desktop_row = desktop.width as usize * 4;
    let region_row = region.width as usize * 4;
    let left = (i64::from(region.x) - i64::from(desktop_rect.x)) as usize * 4;
    let top = (i64::from(region.y) - i64::from(desktop_rect.y)) as usize;
    let mut bgra = Vec::with_capacity(region_row * region.height as usize);
    for row in desktop.bgra.chunks_exact(desktop_row).skip(top).take(region.height as usize) {
        bgra.extend_from_slice(&row[left..left + region_row]);
    }
    Frame { bgra, width: region.width, height: region.height, monitor_info: desktop.monitor_info }
}

impl From<gpu::Error> for Error {
    fn from(error: gpu::Error) -> Self {
        Self::Gpu(error.to_string())
    }
}

fn public_monitors(displays: &[MonitorDescriptor], virtual_rect: Rect) -> Vec<Monitor> {
    let mut monitors = Vec::with_capacity(displays.len() + 1);
    monitors.push(Monitor {
        index: 0,
        rect: virtual_rect,
        is_virtual_desktop: true,
        device_name: "VIRTUAL_DESKTOP".to_owned(),
        friendly_name: "Virtual desktop".to_owned(),
        hdr_enabled: displays.iter().any(|display| display.hdr_enabled),
        hdr_supported: displays.iter().any(|display| display.hdr_supported),
    });
    monitors.extend(displays.iter().map(|display| Monitor {
        index: display.index,
        rect: display.rect,
        is_virtual_desktop: false,
        device_name: display.device_name.clone(),
        friendly_name: display.friendly_name.clone(),
        hdr_enabled: display.hdr_enabled,
        hdr_supported: display.hdr_supported,
    }));
    monitors
}

/// Milliseconds left in a wait budget, saturating at zero.
///
/// A zero result still lets `AcquireNextFrame` report whether a frame is already queued, so an
/// exhausted budget polls once rather than blocking.
fn remaining_ms(deadline: Instant) -> u32 {
    u32::try_from(deadline.saturating_duration_since(Instant::now()).as_millis()).unwrap_or(u32::MAX)
}

fn virtual_rect(displays: &[MonitorDescriptor]) -> Result<Rect, Error> {
    let first = displays.first().ok_or(Error::NoDisplays)?;
    let mut left = i64::from(first.rect.x);
    let mut top = i64::from(first.rect.y);
    let mut right = first.rect.right();
    let mut bottom = first.rect.bottom();
    for display in &displays[1..] {
        left = left.min(i64::from(display.rect.x));
        top = top.min(i64::from(display.rect.y));
        right = right.max(display.rect.right());
        bottom = bottom.max(display.rect.bottom());
    }
    let width = right.checked_sub(left).ok_or(Error::InvalidVirtualDesktop)?;
    let height = bottom.checked_sub(top).ok_or(Error::InvalidVirtualDesktop)?;
    if width <= 0
        || height <= 0
        || width > i64::from(u32::MAX)
        || height > i64::from(u32::MAX)
        || left < i64::from(i32::MIN)
        || left > i64::from(i32::MAX)
        || top < i64::from(i32::MIN)
        || top > i64::from(i32::MAX)
    {
        return Err(Error::InvalidVirtualDesktop);
    }
    Ok(Rect::new(left as i32, top as i32, width as u32, height as u32))
}

fn offset_from_virtual(position: i32, virtual_origin: i32) -> Result<u32, Error> {
    let offset = i64::from(position) - i64::from(virtual_origin);
    u32::try_from(offset).map_err(|_| Error::InvalidVirtualDesktop)
}

const fn source_format_name(format: DxgiDuplicationFormat) -> &'static str {
    match format {
        DxgiDuplicationFormat::Rgba16F => "rgba16f",
        DxgiDuplicationFormat::Rgba8 => "rgba8",
        DxgiDuplicationFormat::Bgra8 => "bgra8",
    }
}

fn push_sample(samples: &mut Vec<Duration>, value: Duration) {
    if samples.len() == PERFORMANCE_SAMPLE_LIMIT {
        samples.remove(0);
    }
    samples.push(value);
}

fn average_duration(samples: &[Duration]) -> Option<Duration> {
    let total = samples.iter().map(Duration::as_nanos).sum::<u128>();
    (!samples.is_empty())
        .then(|| Duration::from_nanos((total / samples.len() as u128).min(u128::from(u64::MAX)) as u64))
}

fn percentile_95(samples: &[Duration]) -> Option<Duration> {
    if samples.is_empty() {
        return None;
    }
    let mut sorted = samples.to_vec();
    sorted.sort_unstable();
    let index = (sorted.len() * 95).div_ceil(100).saturating_sub(1);
    sorted.get(index).copied()
}

#[cfg(test)]
mod tests {
    use super::{anchor_display, average_duration, offset_from_virtual, percentile_95, session_displays, virtual_rect};
    use crate::hdr_capture::display::{MonitorDescriptor, Rect};
    use std::time::Duration;

    fn display(index: usize, rect: Rect) -> MonitorDescriptor {
        MonitorDescriptor {
            index,
            device_name: format!("\\\\.\\DISPLAY{index}"),
            friendly_name: format!("Display {index}"),
            rect,
            hdr_enabled: false,
            hdr_supported: false,
            bits_per_color: 8,
            color_space: Some("RGB".to_owned()),
            dxgi_output_color_space: Some("RGB_FULL_G22_NONE_P709".to_owned()),
            dxgi_bits_per_color: Some(8),
            sdr_white_level: 1.0,
        }
    }

    #[test]
    fn virtual_desktop_preserves_negative_coordinates_and_gaps() {
        let rect = virtual_rect(&[
            display(1, Rect::new(0, 0, 1_920, 1_080)),
            display(2, Rect::new(-1_280, -720, 1_280, 720)),
            display(3, Rect::new(1_920, 300, 1_024, 768)),
        ])
        .expect("valid layout");
        assert_eq!(rect, Rect::new(-1_280, -720, 4_224, 1_800));
        assert_eq!(offset_from_virtual(0, rect.x).unwrap(), 1_280);
        assert_eq!(offset_from_virtual(-720, rect.y).unwrap(), 0);
    }

    /// Indices of the monitors given a session, and of the anchor.
    fn video_plan(displays: &[MonitorDescriptor], region: Rect) -> (Vec<usize>, Option<usize>) {
        let selected = session_displays(displays, Some(region));
        let anchor = anchor_display(&selected, Some(region)).map(|display| display.index);
        (selected.iter().map(|display| display.index).collect(), anchor)
    }

    #[test]
    fn video_sessions_cover_only_the_monitors_the_region_touches() {
        let displays = [
            display(1, Rect::new(0, 0, 1_920, 1_080)),
            display(2, Rect::new(1_920, 0, 1_920, 1_080)),
            display(3, Rect::new(-1_280, 0, 1_280, 720)),
        ];
        let plan = |region| video_plan(&displays, region);

        assert_eq!(plan(Rect::new(0, 0, 1_920, 1_080)), (vec![1], Some(1)), "edges only touch neighbours");
        assert_eq!(plan(Rect::new(2_000, 10, 100, 100)), (vec![2], Some(2)));
        assert_eq!(plan(Rect::new(-500, 10, 100, 100)), (vec![3], Some(3)));
        assert_eq!(plan(Rect::new(1_900, 0, 40, 40)), (vec![1, 2], Some(1)));
        assert_eq!(plan(Rect::new(-20, 0, 40, 40)), (vec![1, 3], Some(1)));
        assert_eq!(plan(Rect::new(0, 5_000, 40, 40)), (vec![], None));
        assert_eq!(plan(Rect::new(10, 10, 0, 40)), (vec![], None), "an empty region touches nothing");
    }

    #[test]
    fn video_anchor_prefers_the_monitor_holding_the_whole_region() {
        // Overlapping rectangles: the second monitor is the first that holds the region.
        let displays = [display(1, Rect::new(0, 0, 800, 600)), display(2, Rect::new(0, 0, 1_920, 1_080))];
        assert_eq!(video_plan(&displays, Rect::new(700, 500, 200, 200)), (vec![1, 2], Some(2)));
    }

    #[test]
    fn screenshot_sessions_cover_every_monitor() {
        let displays = [display(1, Rect::new(0, 0, 800, 600)), display(2, Rect::new(800, 0, 800, 600))];
        let selected = session_displays(&displays, None);
        assert_eq!(selected.len(), 2);
        assert_eq!(anchor_display(&selected, None).map(|display| display.index), Some(1));
    }

    #[test]
    fn rolling_metrics_compute_mean_and_p95() {
        let samples = [1_u64, 2, 3, 4, 100].map(Duration::from_millis);
        assert_eq!(average_duration(&samples), Some(Duration::from_millis(22)));
        assert_eq!(percentile_95(&samples), Some(Duration::from_millis(100)));
    }
}

#[cfg(test)]
mod virtual_desktop_simulation {
    //! Exercises multi-monitor composition without multiple physical displays.
    //!
    //! Windows reports only physically attached monitors, so real captures on a single-display
    //! host cannot cover the virtual-desktop path. These tests substitute synthetic per-monitor
    //! textures for the DXGI frames and then run the real code: the same `GpuToneMapper` the
    //! capture path uses per output, the same `virtual_rect` / `offset_from_virtual` geometry, and
    //! the same `GpuCompositor`. Only the duplication source is simulated.

    use std::time::{Duration, Instant};

    use windows::Win32::Graphics::Direct3D11::{
        D3D11_BIND_SHADER_RESOURCE, D3D11_SUBRESOURCE_DATA, D3D11_TEXTURE2D_DESC, D3D11_USAGE_DEFAULT, ID3D11Device,
        ID3D11Texture2D,
    };
    use windows::Win32::Graphics::Dxgi::Common::{
        DXGI_FORMAT, DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_MODE_ROTATION_IDENTITY,
        DXGI_SAMPLE_DESC,
    };

    use super::gpu::{GpuCompositor, GpuToneMapper};
    use super::{Frame, ToneMapping, offset_from_virtual, virtual_rect};
    use crate::hdr_capture::color::{ReferenceWhiteCurve, srgb_encode};
    use crate::d3d11::create_d3d_device;
    use crate::dxgi_duplication_api::DxgiDuplicationFormat;
    use crate::hdr_capture::display::{MonitorDescriptor, Rect};

    /// A simulated monitor: where it sits on the virtual desktop and what it is showing.
    struct SimulatedMonitor {
        rect: Rect,
        hdr: bool,
        /// Where this monitor's desktop white sits on the scRGB scale, as Windows would report it.
        sdr_white_level: f32,
        /// The color the whole monitor displays: scRGB when HDR, otherwise 0-255 RGB.
        fill: [f32; 3],
    }

    fn descriptor(index: usize, monitor: &SimulatedMonitor) -> MonitorDescriptor {
        MonitorDescriptor {
            index,
            device_name: format!("DISPLAY{index}"),
            friendly_name: format!("Simulated {index}"),
            rect: monitor.rect,
            hdr_enabled: monitor.hdr,
            hdr_supported: monitor.hdr,
            bits_per_color: if monitor.hdr { 10 } else { 8 },
            color_space: Some("RGB".to_owned()),
            dxgi_output_color_space: None,
            dxgi_bits_per_color: None,
            sdr_white_level: monitor.sdr_white_level,
        }
    }

    /// Truncating `f32` to binary16, which is exact for the powers of two these tests use.
    fn f16_bits(value: f32) -> u16 {
        let bits = value.to_bits();
        let sign = ((bits >> 16) & 0x8000) as u16;
        let exponent = ((bits >> 23) & 0xff) as i32 - 127 + 15;
        if exponent <= 0 {
            return sign;
        }
        if exponent >= 0x1f {
            return sign | 0x7c00;
        }
        sign | ((exponent as u16) << 10) | ((bits >> 13) & 0x03ff) as u16
    }

    fn texture(device: &ID3D11Device, width: u32, height: u32, format: DXGI_FORMAT, row: &[u8]) -> ID3D11Texture2D {
        let pixels: Vec<u8> = row.repeat(width as usize * height as usize);
        let desc = D3D11_TEXTURE2D_DESC {
            Width: width,
            Height: height,
            MipLevels: 1,
            ArraySize: 1,
            Format: format,
            SampleDesc: DXGI_SAMPLE_DESC { Count: 1, Quality: 0 },
            Usage: D3D11_USAGE_DEFAULT,
            BindFlags: D3D11_BIND_SHADER_RESOURCE.0 as u32,
            ..Default::default()
        };
        let data = D3D11_SUBRESOURCE_DATA {
            pSysMem: pixels.as_ptr().cast(),
            SysMemPitch: width * row.len() as u32,
            ..Default::default()
        };
        let mut created = None;
        // SAFETY: `pixels` covers the whole surface described above and outlives this call.
        unsafe { device.CreateTexture2D(&desc, Some(&data), Some(&mut created)) }.expect("create source texture");
        created.expect("D3D11 returned no texture")
    }

    fn source_texture(device: &ID3D11Device, monitor: &SimulatedMonitor) -> (ID3D11Texture2D, DxgiDuplicationFormat) {
        let width = monitor.rect.width;
        let height = monitor.rect.height;
        if monitor.hdr {
            let mut row = Vec::new();
            for channel in monitor.fill {
                row.extend_from_slice(&f16_bits(channel).to_le_bytes());
            }
            row.extend_from_slice(&f16_bits(1.0).to_le_bytes());
            (texture(device, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, &row), DxgiDuplicationFormat::Rgba16F)
        } else {
            let row = [monitor.fill[2] as u8, monitor.fill[1] as u8, monitor.fill[0] as u8, 255];
            (texture(device, width, height, DXGI_FORMAT_B8G8R8A8_UNORM, &row), DxgiDuplicationFormat::Bgra8)
        }
    }

    /// Runs the real per-monitor conversion and virtual-desktop composition.
    fn compose(monitors: &[SimulatedMonitor]) -> (Vec<u8>, Rect) {
        let (device, context) = create_d3d_device().expect("this crate requires a D3D11 device");
        let displays: Vec<_> = monitors.iter().enumerate().map(|(i, m)| descriptor(i + 1, m)).collect();
        let desktop = virtual_rect(&displays).expect("a valid simulated layout");

        let mut converters = Vec::new();
        for monitor in monitors {
            let (source, format) = source_texture(&device, monitor);
            let mut converter =
                GpuToneMapper::new(
                    &device,
                    monitor.rect.width,
                    monitor.rect.height,
                    monitor.sdr_white_level,
                    DXGI_MODE_ROTATION_IDENTITY,
                )
                    .expect("tone mapper");
            converter.convert(&context, &source, format, ToneMapping::Static).expect("per-monitor conversion");
            converters.push(converter);
        }

        let mut compositor = GpuCompositor::new(&device, desktop.width, desktop.height).expect("compositor");
        let placements: Vec<_> = converters
            .iter()
            .zip(monitors)
            .map(|(converter, monitor)| {
                let left = offset_from_virtual(monitor.rect.x, desktop.x).expect("in-range x offset");
                let top = offset_from_virtual(monitor.rect.y, desktop.y).expect("in-range y offset");
                (converter.output(), left, top)
            })
            .collect();
        compositor.compose(&context, &placements);
        (compositor.readback(&context).expect("virtual desktop readback"), desktop)
    }

    fn pixel(frame: &[u8], desktop: Rect, x: u32, y: u32) -> [u8; 4] {
        let offset = (y as usize * desktop.width as usize + x as usize) * 4;
        frame[offset..offset + 4].try_into().expect("four channels")
    }

    /// Prints a coarse map of the composed desktop so `cargo test -- --nocapture` shows the layout.
    ///
    /// Each cell samples one pixel: `.` is cleared background, and every distinct color present
    /// gets its own digit, so a misplaced or dropped monitor is visible at a glance.
    fn print_map(frame: &[u8], desktop: Rect, label: &str) {
        const COLUMNS: u32 = 48;
        const ROWS: u32 = 18;

        let mut legend: Vec<[u8; 4]> = Vec::new();
        let mut rendered = String::new();
        for row in 0..ROWS {
            for column in 0..COLUMNS {
                let x = column * desktop.width / COLUMNS;
                let y = row * desktop.height / ROWS;
                let sample = pixel(frame, desktop, x, y);
                if sample == [0, 0, 0, 255] {
                    rendered.push('.');
                    continue;
                }
                let index = legend.iter().position(|known| *known == sample).unwrap_or_else(|| {
                    legend.push(sample);
                    legend.len() - 1
                });
                rendered.push(char::from_digit(index as u32 + 1, 10).unwrap_or('?'));
            }
            rendered.push('\n');
        }

        println!();
        println!("{label}: virtual desktop {}x{} at ({}, {})", desktop.width, desktop.height, desktop.x, desktop.y);
        print!("{rendered}");
        for (index, color) in legend.iter().enumerate() {
            println!("  {} = BGRA {:?}", index + 1, color);
        }
        println!("  . = cleared background");
    }

    fn assert_near(actual: [u8; 4], expected: [u8; 3], label: &str) {
        for (channel, (got, want)) in actual.iter().zip(expected).enumerate() {
            let difference = i32::from(*got) - i32::from(want);
            assert!(
                difference.abs() <= 1,
                "{label}: channel {channel} was {got}, expected {want} (GPU and CPU encoders may differ by one)"
            );
        }
    }

    #[test]
    fn mixed_hdr_and_sdr_monitors_compose_side_by_side() {
        // An HDR monitor whose desktop white sits at scRGB 4.0, beside a smaller SDR monitor
        // pushed downwards so the bounding box also contains a gap.
        let monitors = [
            SimulatedMonitor {
                rect: Rect::new(0, 0, 640, 480),
                hdr: true,
                sdr_white_level: 4.0,
                fill: [0.72, 0.72, 0.72],
            },
            SimulatedMonitor {
                rect: Rect::new(640, 120, 320, 240),
                hdr: false,
                sdr_white_level: 1.0,
                fill: [255.0, 255.0, 255.0],
            },
        ];
        let (frame, desktop) = compose(&monitors);
        print_map(&frame, desktop, "HDR left, SDR right with a gap");

        assert_eq!((desktop.x, desktop.y), (0, 0));
        assert_eq!((desktop.width, desktop.height), (960, 480));
        assert_eq!(frame.len(), 960 * 480 * 4);

        // scRGB 0.72 under a white level of 4.0 is the SDR grey 0.18, which encodes to 118; the raw
        // value would encode to about 220, so this only passes if the white level reached the
        // shader and was applied per monitor.
        assert_near(pixel(&frame, desktop, 320, 240), [118, 118, 118], "HDR monitor grey");

        // The SDR monitor beside it is copied through untouched, so its white stays exactly 255.
        assert_eq!(pixel(&frame, desktop, 800, 240), [255, 255, 255, 255], "SDR monitor white");

        // The gap above the shorter, lower monitor is cleared rather than left undefined.
        assert_eq!(pixel(&frame, desktop, 800, 40), [0, 0, 0, 255], "gap above the SDR monitor");
    }

    /// An HDR monitor whose top half shows `top` and bottom half `bottom`, both scRGB.
    fn split_hdr_texture(device: &ID3D11Device, width: u32, height: u32, top: f32, bottom: f32) -> ID3D11Texture2D {
        let pixel = |value: f32| {
            let mut bytes = Vec::with_capacity(8);
            for channel in [value, value, value, 1.0] {
                bytes.extend_from_slice(&f16_bits(channel).to_le_bytes());
            }
            bytes
        };
        let (top_pixel, bottom_pixel) = (pixel(top), pixel(bottom));
        let mut pixels = Vec::with_capacity((width * height * 8) as usize);
        for y in 0..height {
            let row_pixel = if y < height / 2 { &top_pixel } else { &bottom_pixel };
            for _ in 0..width {
                pixels.extend_from_slice(row_pixel);
            }
        }
        let desc = D3D11_TEXTURE2D_DESC {
            Width: width,
            Height: height,
            MipLevels: 1,
            ArraySize: 1,
            Format: DXGI_FORMAT_R16G16B16A16_FLOAT,
            SampleDesc: DXGI_SAMPLE_DESC { Count: 1, Quality: 0 },
            Usage: D3D11_USAGE_DEFAULT,
            BindFlags: D3D11_BIND_SHADER_RESOURCE.0 as u32,
            ..Default::default()
        };
        let data = D3D11_SUBRESOURCE_DATA { pSysMem: pixels.as_ptr().cast(), SysMemPitch: width * 8, ..Default::default() };
        let mut created = None;
        // SAFETY: `pixels` covers the whole surface described above and outlives this call.
        unsafe { device.CreateTexture2D(&desc, Some(&data), Some(&mut created)) }.expect("create split texture");
        created.expect("D3D11 returned no texture")
    }

    #[test]
    fn adaptive_tone_mapping_darkens_only_frames_with_hdr_content() {
        const WIDTH: u32 = 640;
        const HEIGHT: u32 = 480;
        let monitor = Rect::new(0, 0, WIDTH, HEIGHT);
        let (device, context) = create_d3d_device().expect("this crate requires a D3D11 device");
        let mut converter =
            GpuToneMapper::new(&device, WIDTH, HEIGHT, 4.0, DXGI_MODE_ROTATION_IDENTITY).expect("tone mapper");
        let grey = |frame: &[u8]| pixel(frame, monitor, 320, 100)[0];

        // scRGB 0.72 under a white level of 4.0 is the SDR grey 0.18 (code 118); 12.0 is 3x white.
        let mixed = split_hdr_texture(&device, WIDTH, HEIGHT, 0.72, 12.0);
        converter.convert(&context, &mixed, DxgiDuplicationFormat::Rgba16F, ToneMapping::Adaptive).expect("adaptive");
        let adaptive = converter.readback(&context).expect("adaptive readback");
        assert_eq!(converter.tone_map_peak(), Some(3.0));
        let curve = ReferenceWhiteCurve::new(3.0);
        let expected_grey = (srgb_encode(0.179_931_64 * curve.output_white()) * 255.0).round() as u8;
        assert!(grey(&adaptive).abs_diff(expected_grey) <= 1, "grey {} vs {expected_grey}", grey(&adaptive));
        assert!(grey(&adaptive) < 118, "SDR content is darkened to make room for the highlights");
        assert_eq!(pixel(&adaptive, monitor, 320, 400)[..3], [255, 255, 255], "the peak lands on white");

        // The same retained frame re-rendered for a static caller, without a new present.
        converter.render(&context, ToneMapping::Static).expect("static re-render");
        let static_frame = converter.readback(&context).expect("static readback");
        assert_eq!(converter.tone_map_peak(), None);
        assert!(grey(&static_frame).abs_diff(118) <= 1);

        // A frame without HDR content is left exactly as the static mapping produces it.
        let sdr_only = split_hdr_texture(&device, WIDTH, HEIGHT, 0.72, 0.72);
        converter.convert(&context, &sdr_only, DxgiDuplicationFormat::Rgba16F, ToneMapping::Adaptive).expect("sdr");
        assert_eq!(converter.tone_map_peak(), None);
        assert_eq!(converter.readback(&context).expect("sdr readback"), static_frame_for(&device, &context, &sdr_only));
    }

    #[test]
    fn region_readback_matches_the_same_crop_of_a_full_readback() {
        const WIDTH: u32 = 640;
        const HEIGHT: u32 = 480;
        let (device, context) = create_d3d_device().expect("this crate requires a D3D11 device");
        let mut converter =
            GpuToneMapper::new(&device, WIDTH, HEIGHT, 4.0, DXGI_MODE_ROTATION_IDENTITY).expect("tone mapper");
        let source = split_hdr_texture(&device, WIDTH, HEIGHT, 0.72, 12.0);
        converter.convert(&context, &source, DxgiDuplicationFormat::Rgba16F, ToneMapping::Static).expect("static");
        let full = converter.readback(&context).expect("full readback");

        // Straddles the split so both halves must land in the right rows; the second size forces
        // the region staging texture to be replaced.
        for (x, y, width, height) in [(100, 200, 300, 80), (7, 239, 33, 2), (0, 0, WIDTH, HEIGHT)] {
            let region = converter.readback_region(&device, &context, (x, y, width, height)).expect("region");
            let full_desktop = Frame { bgra: full.clone(), width: WIDTH, height: HEIGHT, monitor_info: Vec::new() };
            let expected = super::crop_frame(
                full_desktop,
                Rect::new(0, 0, WIDTH, HEIGHT),
                Rect::new(x as i32, y as i32, width, height),
            );
            assert_eq!(region, expected.bgra, "region {x},{y} {width}x{height}");
        }
    }

    fn static_frame_for(
        device: &ID3D11Device,
        context: &windows::Win32::Graphics::Direct3D11::ID3D11DeviceContext,
        source: &ID3D11Texture2D,
    ) -> Vec<u8> {
        let (width, height) = (640, 480);
        let mut converter =
            GpuToneMapper::new(device, width, height, 4.0, DXGI_MODE_ROTATION_IDENTITY).expect("tone mapper");
        converter.convert(context, source, DxgiDuplicationFormat::Rgba16F, ToneMapping::Static).expect("static");
        converter.readback(context).expect("static readback")
    }

    #[test]
    fn negative_coordinates_place_monitors_at_the_correct_offsets() {
        // A monitor above and to the left of the primary: the layout that makes naive
        // implementations write outside the target or drop a display.
        let monitors = [
            SimulatedMonitor {
                rect: Rect::new(0, 0, 640, 480),
                hdr: false,
                sdr_white_level: 1.0,
                fill: [255.0, 0.0, 0.0],
            },
            SimulatedMonitor {
                rect: Rect::new(-320, -240, 320, 240),
                hdr: false,
                sdr_white_level: 1.0,
                fill: [0.0, 255.0, 0.0],
            },
        ];
        let (frame, desktop) = compose(&monitors);
        print_map(&frame, desktop, "secondary above-left of the primary");

        assert_eq!((desktop.x, desktop.y), (-320, -240));
        assert_eq!((desktop.width, desktop.height), (960, 720));

        // The secondary lands at the origin of the virtual desktop, the primary below-right of it.
        assert_eq!(pixel(&frame, desktop, 160, 120), [0, 255, 0, 255], "monitor at negative coordinates");
        assert_eq!(pixel(&frame, desktop, 640, 480), [0, 0, 255, 255], "primary monitor");

        // The two rectangles do not tile the bounding box, and the remainder must be cleared.
        assert_eq!(pixel(&frame, desktop, 160, 480), [0, 0, 0, 255], "region below the secondary");
    }

    #[test]
    fn virtual_desktop_composition_bench_at_realistic_sizes() {
        // Not a correctness test: measures the steady-state cost of per-monitor tone mapping plus
        // virtual-desktop composition and single readback, using synthetic source textures so it
        // runs without multiple physical displays. Run with `--release --nocapture` to
        // see timings; debug-mode numbers are not representative of the real capture path.
        bench_layout(
            "dual 4K HDR side by side",
            &[
                SimulatedMonitor { rect: Rect::new(0, 0, 3_840, 2_160), hdr: true, sdr_white_level: 3.8, fill: [3.8; 3] },
                SimulatedMonitor {
                    rect: Rect::new(3_840, 0, 3_840, 2_160),
                    hdr: true,
                    sdr_white_level: 3.8,
                    fill: [3.8; 3],
                },
            ],
        );

        bench_layout(
            "triple mixed HDR/SDR, negative offset and gap",
            &[
                SimulatedMonitor { rect: Rect::new(0, 0, 3_840, 2_160), hdr: true, sdr_white_level: 3.8, fill: [3.8; 3] },
                SimulatedMonitor {
                    rect: Rect::new(-1_920, 300, 1_920, 1_080),
                    hdr: false,
                    sdr_white_level: 1.0,
                    fill: [255.0; 3],
                },
                SimulatedMonitor {
                    rect: Rect::new(3_840, -440, 2_560, 1_440),
                    hdr: true,
                    sdr_white_level: 4.5,
                    fill: [4.5; 3],
                },
            ],
        );

        bench_layout(
            "quad 1080p 2x2 grid, alternating HDR/SDR",
            &[
                SimulatedMonitor { rect: Rect::new(0, 0, 1_920, 1_080), hdr: true, sdr_white_level: 3.8, fill: [3.8; 3] },
                SimulatedMonitor {
                    rect: Rect::new(1_920, 0, 1_920, 1_080),
                    hdr: false,
                    sdr_white_level: 1.0,
                    fill: [200.0; 3],
                },
                SimulatedMonitor {
                    rect: Rect::new(0, 1_080, 1_920, 1_080),
                    hdr: false,
                    sdr_white_level: 1.0,
                    fill: [200.0; 3],
                },
                SimulatedMonitor {
                    rect: Rect::new(1_920, 1_080, 1_920, 1_080),
                    hdr: true,
                    sdr_white_level: 3.8,
                    fill: [3.8; 3],
                },
            ],
        );
    }

    /// Times steady-state `convert()` + `compose()` + `readback()` for a fixed synthetic layout.
    ///
    /// Source textures and converters are created once, the way the real capture path reuses its
    /// session across frames; only the per-frame GPU work is timed.
    fn bench_layout(label: &str, monitors: &[SimulatedMonitor]) {
        let (device, context) = create_d3d_device().expect("this crate requires a D3D11 device");
        let displays: Vec<_> = monitors.iter().enumerate().map(|(i, m)| descriptor(i + 1, m)).collect();
        let desktop = virtual_rect(&displays).expect("a valid simulated layout");

        let mut converters = Vec::new();
        let mut sources = Vec::new();
        for monitor in monitors {
            let (source, format) = source_texture(&device, monitor);
            let converter =
                GpuToneMapper::new(
                    &device,
                    monitor.rect.width,
                    monitor.rect.height,
                    monitor.sdr_white_level,
                    DXGI_MODE_ROTATION_IDENTITY,
                )
                    .expect("tone mapper");
            sources.push((source, format));
            converters.push(converter);
        }
        let mut compositor = GpuCompositor::new(&device, desktop.width, desktop.height).expect("compositor");
        let owned_placements: Vec<_> = converters
            .iter()
            .zip(monitors)
            .map(|(converter, monitor)| {
                let left = offset_from_virtual(monitor.rect.x, desktop.x).expect("in-range x offset");
                let top = offset_from_virtual(monitor.rect.y, desktop.y).expect("in-range y offset");
                (converter.output().clone(), left, top)
            })
            .collect();
        let placements: Vec<_> = owned_placements.iter().map(|(texture, left, top)| (texture, *left, *top)).collect();

        // Warm up: the first GPU dispatch on a device pays driver/shader compilation costs that a
        // long-lived capture session would already have absorbed before this loop matters.
        for (converter, (source, format)) in converters.iter_mut().zip(&sources) {
            converter.convert(&context, source, *format, ToneMapping::Static).expect("warmup conversion");
        }
        compositor.compose(&context, &placements);
        compositor.readback(&context).expect("warmup readback");

        const ITERATIONS: usize = 200;
        let mut samples = Vec::with_capacity(ITERATIONS);
        for _ in 0..ITERATIONS {
            let start = Instant::now();
            for (converter, (source, format)) in converters.iter_mut().zip(&sources) {
                converter.convert(&context, source, *format, ToneMapping::Static).expect("conversion");
            }
            compositor.compose(&context, &placements);
            compositor.readback(&context).expect("readback");
            samples.push(start.elapsed());
        }

        samples.sort();
        let total: Duration = samples.iter().sum();
        let average = total / ITERATIONS as u32;
        let p95 = samples[(ITERATIONS * 95 / 100).min(samples.len() - 1)];
        let min = samples[0];
        let max = samples[samples.len() - 1];
        println!(
            "{label}: {} monitor(s), desktop {}x{} at ({}, {}) -- avg={average:?} p95={p95:?} min={min:?} max={max:?}",
            monitors.len(),
            desktop.width,
            desktop.height,
            desktop.x,
            desktop.y
        );
    }
}

#[cfg(test)]
mod region_crop {
    use super::{Frame, Rect, crop_frame};

    #[test]
    fn crop_uses_desktop_relative_offsets_for_negative_origins() {
        // Each pixel stores its own desktop-relative (x, y) in blue and green.
        let desktop = Rect::new(-4, -2, 8, 5);
        let bgra = (0..desktop.height)
            .flat_map(|y| (0..desktop.width).flat_map(move |x| [x as u8, y as u8, 0, 255]))
            .collect();
        let frame = Frame { bgra, width: desktop.width, height: desktop.height, monitor_info: Vec::new() };

        let cropped = crop_frame(frame, desktop, Rect::new(-1, 0, 3, 2));

        assert_eq!((cropped.width, cropped.height), (3, 2));
        let origins: Vec<[u8; 2]> = cropped.bgra.chunks_exact(4).map(|p| [p[0], p[1]]).collect();
        assert_eq!(origins, [[3, 2], [4, 2], [5, 2], [3, 3], [4, 3], [5, 3]]);
    }
}

#[cfg(test)]
mod real_desktop {
    //! Needs an interactive desktop with Desktop Duplication, which CI runners lack.
    //! Run with `cargo test -p hdrcapture -- --ignored`. A process may hold only one duplication
    //! session per output, so every test holds `DESKTOP`.

    use std::sync::{Mutex, MutexGuard, PoisonError};
    use std::time::{Duration, Instant};

    use windows::Win32::Graphics::Direct3D10::ID3D10Multithread;
    use windows::Win32::Graphics::Direct3D11::{D3D11_BOX, D3D11_CREATE_DEVICE_VIDEO_SUPPORT};
    use windows::Win32::Graphics::Dxgi::Common::DXGI_FORMAT_B8G8R8A8_UNORM;
    use windows::core::Interface;

    use super::{Capture, Error, Rect, ToneMapping};
    use crate::d3d11::{MappedStagingTexture, StagingTexture};

    static DESKTOP: Mutex<()> = Mutex::new(());

    fn desktop() -> MutexGuard<'static, ()> {
        DESKTOP.lock().unwrap_or_else(PoisonError::into_inner)
    }

    #[test]
    #[ignore = "needs a real desktop"]
    fn a_failed_rebuild_errors_until_the_next_grab_rebuilds() {
        let _desktop = desktop();
        let mut capture = Capture::with_timeout(100).expect("capture session");
        assert!(capture.rebuild(Vec::new()).is_err());

        let result = capture.grab_virtual_desktop(0, ToneMapping::Static);
        assert!(matches!(result, Err(Error::SessionsUnavailable)), "a black desktop must not pass as a capture");

        let frame = capture.grab(0).expect("the next grab rebuilds the sessions");
        assert!(!capture.sessions.is_empty());
        assert_eq!((frame.width, frame.height), (capture.virtual_rect.width, capture.virtual_rect.height));
    }

    /// Retries while the desktop has not presented yet; `None` after about a second of that.
    fn first_frame<T>(mut capture: impl FnMut() -> Result<T, Error>) -> Option<T> {
        let start = Instant::now();
        loop {
            match capture() {
                Ok(value) => return Some(value),
                Err(Error::InitialFrameTimeout { .. }) if start.elapsed() < Duration::from_secs(1) => {}
                Err(Error::InitialFrameTimeout { .. }) => return None,
                Err(error) => panic!("capture failed: {error}"),
            }
        }
    }

    /// The 64x48 tile of the primary monitor with the most varied pixels, so that a capture taken
    /// from the wrong place cannot compare equal.
    fn busy_region() -> Option<Rect> {
        let mut capture = Capture::new().expect("capture session");
        let primary = capture.monitors().iter().find(|monitor| (monitor.rect.x, monitor.rect.y) == (0, 0));
        let primary = primary.expect("primary monitor").index;
        let frame = first_frame(|| capture.grab(primary))?;
        let width = frame.width as usize;
        let tiles =
            (0..frame.height - 48).step_by(48).flat_map(|y| (0..frame.width - 64).step_by(64).map(move |x| (x, y)));
        let (x, y) = tiles.max_by_key(|&(x, y)| {
            // Counts pixels that differ from their left neighbour.
            (y as usize..y as usize + 48)
                .map(|row| {
                    let start = (row * width + x as usize) * 4;
                    let row = &frame.bgra[start..start + 64 * 4];
                    row.chunks_exact(4).zip(row.chunks_exact(4).skip(1)).filter(|(a, b)| a != b).count()
                })
                .sum::<usize>()
        })?;
        Some(Rect::new(x as i32, y as i32, 64, 48))
    }

    #[test]
    #[ignore = "needs a real desktop"]
    fn region_texture_holds_the_pixels_grab_region_returns() {
        let _desktop = desktop();
        let Some(region) = busy_region() else {
            return println!("skipped: the desktop presented nothing");
        };
        let mut capture = Capture::for_video(region, None).expect("video capture");
        assert_eq!((capture.timeout_ms(), capture.sessions.len()), (0, 1));
        assert!(capture.compositor.is_none());

        for _ in 0..20 {
            let Some(picture) = first_frame(|| capture.region_texture(region, 16, ToneMapping::Static)) else {
                return println!("skipped: the desktop presented nothing");
            };
            let (device, context) = capture.video_device(region).expect("video device");
            let staging = StagingTexture::new(&device, region.width, region.height, DXGI_FORMAT_B8G8R8A8_UNORM)
                .expect("staging texture");
            let (x, y) = (picture.x, picture.y);
            let bounds =
                D3D11_BOX { left: x, top: y, front: 0, right: x + region.width, bottom: y + region.height, back: 1 };
            unsafe {
                context.CopySubresourceRegion(staging.texture(), 0, 0, 0, 0, &picture.texture, 0, Some(&bounds));
            }
            let mapped = MappedStagingTexture::map_owned(&context, staging).expect("map");
            let on_gpu: Vec<u8> = mapped
                .as_slice(region.height)
                .chunks_exact(mapped.row_pitch() as usize)
                .flat_map(|row| row[..region.width as usize * 4].iter().copied())
                .collect();
            drop(mapped);

            let frame = capture.grab_region(region, 16, ToneMapping::Static).expect("grab_region");
            if on_gpu == frame.bgra {
                return;
            }
        }
        panic!("region_texture never matched grab_region at {region:?}");
    }

    #[test]
    #[ignore = "needs a real desktop"]
    fn a_video_capture_keeps_its_device_across_rebuilds() {
        let _desktop = desktop();
        let region = Rect::new(0, 0, 64, 48);
        let mut capture = Capture::for_video(region, None).expect("video capture");
        let (device, _) = capture.video_device(region).expect("video device");
        assert_ne!(unsafe { device.GetCreationFlags() } & D3D11_CREATE_DEVICE_VIDEO_SUPPORT.0, 0);
        let multithread = device.cast::<ID3D10Multithread>().expect("multithread interface");
        assert!(unsafe { multithread.GetMultithreadProtected() }.as_bool());
        let same_device = |capture: &Capture| capture.video_device(region).expect("video device").0 == device;

        let displays = capture.displays.clone();
        capture.rebuild(displays).expect("rebuild");
        assert!(same_device(&capture));

        // A region no monitor shows fails the rebuild; the next call recovers with the same device.
        let mut moved = capture.displays.clone();
        for display in &mut moved {
            display.rect.x += 100_000;
        }
        assert!(matches!(capture.rebuild(moved), Err(Error::InvalidRegion(_))));
        assert!(capture.sessions.is_empty());
        let _ = first_frame(|| capture.region_texture(region, 16, ToneMapping::Static));
        assert_eq!(capture.sessions.len(), 1);
        assert!(same_device(&capture));

        let beyond = Rect::new(100_000, 0, 64, 48);
        let result = capture.region_texture(beyond, 0, ToneMapping::Static);
        assert!(matches!(result, Err(Error::InvalidRegion(_))));
    }

    #[test]
    #[ignore = "needs a real desktop"]
    fn screenshot_devices_have_no_video_support() {
        let _desktop = desktop();
        let capture = Capture::new().expect("capture session");
        assert_eq!(unsafe { capture.shared_device.GetCreationFlags() } & D3D11_CREATE_DEVICE_VIDEO_SUPPORT.0, 0);
    }
}
