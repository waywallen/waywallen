use std::ffi::{c_char, c_float, c_int, c_void, CStr, CString};
use std::ptr::NonNull;

use super::window::{AudioPcmWindow, PcmWindowAssembler};

const ERROR_CAPACITY: usize = 512;

#[link(name = "waywallen_pulse_adapter", kind = "static")]
unsafe extern "C" {
    fn ww_pulse_capture_open(
        sink_name: *const c_char,
        error_code: *mut c_int,
        error: *mut c_char,
        error_capacity: usize,
    ) -> *mut c_void;
    fn ww_pulse_capture_close(capture: *mut c_void);
    fn ww_pulse_capture_read(
        capture: *mut c_void,
        samples: *mut c_float,
        frame_capacity: usize,
        generation: *mut u64,
    ) -> usize;
    fn ww_pulse_capture_failed(
        capture: *mut c_void,
        error: *mut c_char,
        error_capacity: usize,
    ) -> c_int;
    fn ww_pulse_playback_observer_open(
        error_code: *mut c_int,
        error: *mut c_char,
        error_capacity: usize,
    ) -> *mut c_void;
    fn ww_pulse_playback_observer_close(observer: *mut c_void);
    fn ww_pulse_playback_list_clear(list: *mut RawPlaybackList);
    fn ww_pulse_playback_observer_take_snapshot(
        observer: *mut c_void,
        streams: *mut RawPlaybackList,
    ) -> c_int;
    fn ww_pulse_playback_observer_failed(
        observer: *mut c_void,
        error: *mut c_char,
        error_capacity: usize,
    ) -> c_int;
    fn ww_pulse_list_sinks(
        sinks: *mut RawPulseSink,
        capacity: usize,
        total: *mut usize,
        error_code: *mut c_int,
        error: *mut c_char,
        error_capacity: usize,
    ) -> c_int;
    fn ww_pulse_list_playback_streams(
        streams: *mut RawPlaybackList,
        error_code: *mut c_int,
        error: *mut c_char,
        error_capacity: usize,
    ) -> c_int;
    fn ww_pulse_move_playback_streams(
        sink_name: *const c_char,
        indices: *const u32,
        count: usize,
        moved: *mut usize,
        error_code: *mut c_int,
        error: *mut c_char,
        error_capacity: usize,
    ) -> c_int;
}

const SINK_NAME_CAPACITY: usize = 256;

#[repr(C)]
struct RawPulseSink {
    name: [c_char; SINK_NAME_CAPACITY],
    description: [c_char; SINK_NAME_CAPACITY],
    is_default: c_int,
}

/// One output device (sink) offered by the sound server.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct PulseSink {
    pub name: String,
    pub description: String,
    pub is_default: bool,
}

#[repr(C)]
struct RawPlaybackStream {
    index: u32,
    process_id: i32,
    corked: c_int,
    muted: c_int,
    has_nonzero_volume: c_int,
    application_id: *const c_char,
    application_name: *const c_char,
    process_binary: *const c_char,
    node_name: *const c_char,
    media_name: *const c_char,
}

#[repr(C)]
#[derive(Default)]
struct RawPlaybackList {
    streams: *mut RawPlaybackStream,
    count: usize,
    capacity: usize,
}

impl Drop for RawPlaybackList {
    fn drop(&mut self) {
        unsafe { ww_pulse_playback_list_clear(self) };
    }
}

impl RawPlaybackList {
    fn into_streams(self) -> Vec<PulsePlaybackStream> {
        if self.count == 0 {
            return Vec::new();
        }
        // The adapter transfers the complete list and its NUL-terminated strings.
        let streams = unsafe { std::slice::from_raw_parts(self.streams, self.count) };
        let property = |value: *const c_char| {
            if value.is_null() {
                String::new()
            } else {
                unsafe { CStr::from_ptr(value) }
                    .to_str()
                    .unwrap_or_default()
                    .to_owned()
            }
        };
        streams
            .iter()
            .map(|stream| PulsePlaybackStream {
                index: stream.index,
                process_id: stream.process_id,
                corked: stream.corked,
                muted: stream.muted,
                has_nonzero_volume: stream.has_nonzero_volume,
                info: PlaybackStreamInfo {
                    application_id: property(stream.application_id),
                    application_name: property(stream.application_name),
                    process_binary: property(stream.process_binary),
                    node_name: property(stream.node_name),
                    media_name: property(stream.media_name),
                },
            })
            .collect()
    }
}

#[derive(Debug, Default, PartialEq, Eq)]
pub struct PlaybackStreamInfo {
    pub application_id: String,
    pub application_name: String,
    pub process_binary: String,
    pub node_name: String,
    pub media_name: String,
}

#[derive(Debug, Default, PartialEq, Eq)]
pub struct PulsePlaybackStream {
    pub index: u32,
    pub process_id: i32,
    pub corked: c_int,
    pub muted: c_int,
    pub has_nonzero_volume: c_int,
    pub info: PlaybackStreamInfo,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum CaptureErrorKind {
    LibraryUnavailable,
    MissingSymbol,
    ServerUnavailable,
    MonitorUnavailable,
    StreamFailed,
    OutOfMemory,
    Unknown,
}

#[derive(Debug)]
pub struct CaptureError {
    pub kind: CaptureErrorKind,
    pub message: String,
}

impl std::fmt::Display for CaptureError {
    fn fmt(&self, formatter: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(formatter, "{}", self.message)
    }
}

impl std::error::Error for CaptureError {}

pub trait AudioCaptureBackend: Send {
    fn snapshot(&mut self, captured_at_ns: u64) -> Result<Option<AudioPcmWindow>, CaptureError>;
    fn discard(&mut self);
}

pub struct PulseCapture {
    handle: NonNull<c_void>,
    assembler: PcmWindowAssembler,
    scratch: [f32; 2048],
}

// The opaque handle is created, polled, and destroyed by one audio worker.
unsafe impl Send for PulseCapture {}

impl PulseCapture {
    /// Records the monitor of `sink`, or of the default sink when `None`.
    /// A sink that no longer exists falls back to the default one.
    pub fn open(sink: Option<&str>) -> Result<Self, CaptureError> {
        let sink = sink
            .map(CString::new)
            .transpose()
            .map_err(|_| CaptureError {
                kind: CaptureErrorKind::Unknown,
                message: "audio output name contains a NUL byte".to_string(),
            })?;
        let mut code = 0;
        let mut error = [0 as c_char; ERROR_CAPACITY];
        let handle = unsafe {
            ww_pulse_capture_open(
                sink.as_ref().map_or(std::ptr::null(), |name| name.as_ptr()),
                &mut code,
                error.as_mut_ptr(),
                error.len(),
            )
        };
        let Some(handle) = NonNull::new(handle) else {
            return Err(CaptureError {
                kind: error_kind(code),
                message: c_message(&error),
            });
        };
        Ok(Self {
            handle,
            assembler: PcmWindowAssembler::default(),
            scratch: [0.0; 2048],
        })
    }

    fn status(&self) -> Result<(), CaptureError> {
        let mut error = [0 as c_char; ERROR_CAPACITY];
        let code = unsafe {
            ww_pulse_capture_failed(self.handle.as_ptr(), error.as_mut_ptr(), error.len())
        };
        if code == 0 {
            Ok(())
        } else {
            Err(CaptureError {
                kind: error_kind(code),
                message: c_message(&error),
            })
        }
    }
}

impl AudioCaptureBackend for PulseCapture {
    fn snapshot(&mut self, captured_at_ns: u64) -> Result<Option<AudioPcmWindow>, CaptureError> {
        self.status()?;
        let mut generation = 0;
        let frames = unsafe {
            ww_pulse_capture_read(
                self.handle.as_ptr(),
                self.scratch.as_mut_ptr(),
                self.scratch.len() / 2,
                &mut generation,
            )
        };
        self.assembler
            .ingest_interleaved(generation, &self.scratch[..frames * 2]);
        Ok(self.assembler.snapshot(captured_at_ns))
    }

    fn discard(&mut self) {
        loop {
            let mut generation = 0;
            let frames = unsafe {
                ww_pulse_capture_read(
                    self.handle.as_ptr(),
                    self.scratch.as_mut_ptr(),
                    self.scratch.len() / 2,
                    &mut generation,
                )
            };
            self.assembler.ingest_interleaved(generation, &[]);
            if frames == 0 {
                break;
            }
        }
        self.assembler.discard();
    }
}

impl Drop for PulseCapture {
    fn drop(&mut self) {
        unsafe { ww_pulse_capture_close(self.handle.as_ptr()) };
    }
}

pub struct PulsePlaybackObserver {
    handle: NonNull<c_void>,
    streams: Vec<PulsePlaybackStream>,
}

// The opaque handle is polled and destroyed by one audio worker. PulseAudio
// callbacks synchronize snapshots inside the adapter.
unsafe impl Send for PulsePlaybackObserver {}

impl PulsePlaybackObserver {
    pub fn open() -> Result<Self, CaptureError> {
        let mut code = 0;
        let mut error = [0 as c_char; ERROR_CAPACITY];
        let handle =
            unsafe { ww_pulse_playback_observer_open(&mut code, error.as_mut_ptr(), error.len()) };
        let Some(handle) = NonNull::new(handle) else {
            return Err(CaptureError {
                kind: error_kind(code),
                message: c_message(&error),
            });
        };
        Ok(Self {
            handle,
            streams: Vec::new(),
        })
    }

    pub fn snapshot(&mut self) -> Result<&[PulsePlaybackStream], CaptureError> {
        self.status()?;
        let mut list = RawPlaybackList::default();
        let updated =
            unsafe { ww_pulse_playback_observer_take_snapshot(self.handle.as_ptr(), &mut list) };
        if updated != 0 {
            self.streams = list.into_streams();
        }
        Ok(&self.streams)
    }

    fn status(&self) -> Result<(), CaptureError> {
        let mut error = [0 as c_char; ERROR_CAPACITY];
        let code = unsafe {
            ww_pulse_playback_observer_failed(self.handle.as_ptr(), error.as_mut_ptr(), error.len())
        };
        if code == 0 {
            Ok(())
        } else {
            Err(CaptureError {
                kind: error_kind(code),
                message: c_message(&error),
            })
        }
    }
}

impl Drop for PulsePlaybackObserver {
    fn drop(&mut self) {
        unsafe { ww_pulse_playback_observer_close(self.handle.as_ptr()) };
    }
}

/// Lists the output devices known to the sound server.
///
/// Opens a short-lived connection, so call it from a blocking context.
pub fn list_sinks() -> Result<Vec<PulseSink>, CaptureError> {
    let mut capacity = 16;
    loop {
        let mut raw: Vec<RawPulseSink> = Vec::with_capacity(capacity);
        let mut total = 0usize;
        let mut code = 0;
        let mut error = [0 as c_char; ERROR_CAPACITY];
        let rc = unsafe {
            ww_pulse_list_sinks(
                raw.as_mut_ptr(),
                capacity,
                &mut total,
                &mut code,
                error.as_mut_ptr(),
                error.len(),
            )
        };
        if rc != 0 {
            return Err(CaptureError {
                kind: error_kind(code),
                message: c_message(&error),
            });
        }
        if total > capacity {
            capacity = total;
            continue;
        }
        unsafe { raw.set_len(total) };
        return Ok(raw
            .iter()
            .map(|sink| PulseSink {
                name: c_message(&sink.name),
                description: c_message(&sink.description),
                is_default: sink.is_default != 0,
            })
            .collect());
    }
}

/// Lists every playback stream on the sound server.
///
/// Opens a short-lived connection, so call it from a blocking context.
pub fn list_playback_streams() -> Result<Vec<PulsePlaybackStream>, CaptureError> {
    let mut list = RawPlaybackList::default();
    let mut code = 0;
    let mut error = [0 as c_char; ERROR_CAPACITY];
    let rc = unsafe {
        ww_pulse_list_playback_streams(&mut list, &mut code, error.as_mut_ptr(), error.len())
    };
    if rc != 0 {
        return Err(CaptureError {
            kind: error_kind(code),
            message: c_message(&error),
        });
    }
    Ok(list.into_streams())
}

/// Moves playback streams (by index) to `sink`, or to the current default
/// sink when `None`. Returns how many streams the server moved.
///
/// Opens a short-lived connection, so call it from a blocking context.
pub fn move_playback_streams(sink: Option<&str>, indices: &[u32]) -> Result<usize, CaptureError> {
    if indices.is_empty() {
        return Ok(0);
    }
    let sink = sink
        .map(CString::new)
        .transpose()
        .map_err(|_| CaptureError {
            kind: CaptureErrorKind::Unknown,
            message: "audio output name contains a NUL byte".to_string(),
        })?;
    let mut moved = 0usize;
    let mut code = 0;
    let mut error = [0 as c_char; ERROR_CAPACITY];
    let rc = unsafe {
        ww_pulse_move_playback_streams(
            sink.as_ref().map_or(std::ptr::null(), |name| name.as_ptr()),
            indices.as_ptr(),
            indices.len(),
            &mut moved,
            &mut code,
            error.as_mut_ptr(),
            error.len(),
        )
    };
    if rc != 0 {
        return Err(CaptureError {
            kind: error_kind(code),
            message: c_message(&error),
        });
    }
    Ok(moved)
}

fn error_kind(code: i32) -> CaptureErrorKind {
    match code {
        1 => CaptureErrorKind::LibraryUnavailable,
        2 => CaptureErrorKind::MissingSymbol,
        3 => CaptureErrorKind::ServerUnavailable,
        4 => CaptureErrorKind::MonitorUnavailable,
        5 => CaptureErrorKind::StreamFailed,
        6 => CaptureErrorKind::OutOfMemory,
        _ => CaptureErrorKind::Unknown,
    }
}

fn c_message(buffer: &[c_char]) -> String {
    unsafe { CStr::from_ptr(buffer.as_ptr()) }
        .to_string_lossy()
        .into_owned()
}
