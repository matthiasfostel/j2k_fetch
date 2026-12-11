//! Fetch a JPEG 2000 image at a discard level over HTTP Range requests,
//! reading only the bytes that level needs, and transcode it to HTJ2K.
//!
//! ```no_run
//! let image = j2k_fetch::fetch_url("http://cdn.example/texture?id=...", &j2k_fetch::Options::discard(2))?;
//! println!("{}x{}, {} bytes read in {} requests", image.width, image.height, image.bytes_read, image.requests);
//! std::fs::write("out.j2c", &image.data)?;
//! # Ok::<(), Box<dyn std::error::Error>>(())
//! ```
//!
//! The calls block while they download and transcode. In async code (Tauri
//! commands, tokio) run them with `spawn_blocking`; they are thread safe, so
//! several images can be fetched at once.

use std::ffi::{c_char, c_void, CStr, CString};
use std::fmt;
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::path::Path;

pub mod sys;

/// What [`Image::data`] holds.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Default)]
pub enum Format {
    /// An HTJ2K codestream (Part 15)
    #[default]
    Htj2k,
    /// An HTJ2K codestream in a JPH file
    Jph,
    /// The reduced Part 1 codestream, not transcoded
    Part1,
}

/// Progression order of the HTJ2K output.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Default)]
pub enum Progression {
    /// The order of the input
    #[default]
    Input,
    Lrcp,
    /// Resolutions first
    Rlcp,
}

/// Fetch options. `Options::default()` gives the library's defaults at
/// discard 0; [`Options::discard`] sets the level.
#[derive(Clone, Debug)]
pub struct Options {
    /// Resolution levels to discard: the image is 2^discard times smaller
    pub discard: u32,
    pub format: Format,
    /// Keep the quality layers in the HTJ2K output
    pub keep_layers: bool,
    /// Transcoder threads; 0 = all hardware threads
    pub threads: u32,
    /// Always download the whole file
    pub whole_file: bool,
    /// Size reads and switch strategy from measured timings
    pub adaptive: bool,
    /// Bytes read past each packet header (the starting value when adaptive)
    pub read_ahead: u64,
    pub max_read_ahead: u64,
    /// Size of the first read, for the main header
    pub first_read: u64,
    /// Download files up to this size whole
    pub whole_file_below: u64,
    /// Below this discard level, download the whole file
    pub min_discard_for_walk: u32,
    /// Fetch the rest of a tile after this many walk requests
    pub max_walk_requests: u32,
    /// HTJ2K: progression order of the output
    pub progression: Progression,
    /// When the reduction can't handle the file (tile-part COD/COC/POC/PPT, PPM, POC,
    /// an order other than LRCP / RLCP, ...), return it whole, at full size, instead of
    /// failing; [`Image::reduced`] is then false
    pub unreduced_fallback: bool,
    /// When the file's layers have the sizes the Second Life viewer gives them, read
    /// the layers below the last one in one request (default true; same output)
    pub use_layer_ladder: bool,
    /// Keep at most this many quality layers (0: all; fewer bytes, lower quality)
    pub max_layers: u32,
    /// For a file with the Second Life layer sizes, drop the top ceil(discard / 2)
    /// layers (fewer bytes, slightly lower quality than a full decode)
    pub approximate: bool,
}

impl Default for Options {
    fn default() -> Self {
        let mut o = std::mem::MaybeUninit::<sys::j2kf_options>::zeroed();
        // SAFETY: j2kf_options_init fills the whole struct
        let o = unsafe {
            sys::j2kf_options_init(o.as_mut_ptr());
            o.assume_init()
        };
        Options {
            discard: o.discard,
            format: Format::Htj2k,
            keep_layers: o.keep_layers != 0,
            threads: o.threads,
            whole_file: o.force_whole_file != 0,
            adaptive: o.adaptive != 0,
            read_ahead: o.read_ahead,
            max_read_ahead: o.max_read_ahead,
            first_read: o.first_read,
            whole_file_below: o.whole_file_below,
            min_discard_for_walk: o.min_discard_for_walk,
            max_walk_requests: o.max_walk_requests,
            progression: Progression::Input,
            unreduced_fallback: o.unreduced_fallback != 0,
            use_layer_ladder: o.use_layer_ladder != 0,
            max_layers: o.max_layers,
            approximate: o.approximate != 0,
        }
    }
}

impl Options {
    /// The defaults at a discard level
    pub fn discard(discard: u32) -> Self {
        Options { discard, ..Default::default() }
    }

    fn to_c(&self) -> sys::j2kf_options {
        let mut o = std::mem::MaybeUninit::<sys::j2kf_options>::zeroed();
        let mut o = unsafe {
            sys::j2kf_options_init(o.as_mut_ptr());
            o.assume_init()
        };
        o.discard = self.discard;
        o.format = match self.format {
            Format::Htj2k => sys::J2KF_FORMAT_HTJ2K,
            Format::Jph => sys::J2KF_FORMAT_JPH,
            Format::Part1 => sys::J2KF_FORMAT_PART1,
        };
        o.keep_layers = self.keep_layers as u32;
        o.threads = self.threads;
        o.force_whole_file = self.whole_file as u32;
        o.adaptive = self.adaptive as u32;
        o.read_ahead = self.read_ahead;
        o.max_read_ahead = self.max_read_ahead;
        o.first_read = self.first_read;
        o.whole_file_below = self.whole_file_below;
        o.min_discard_for_walk = self.min_discard_for_walk;
        o.max_walk_requests = self.max_walk_requests;
        o.progression = match self.progression {
            Progression::Input => sys::J2KF_PROGRESSION_INPUT,
            Progression::Lrcp => sys::J2KF_PROGRESSION_LRCP,
            Progression::Rlcp => sys::J2KF_PROGRESSION_RLCP,
        };
        o.unreduced_fallback = self.unreduced_fallback as u32;
        o.use_layer_ladder = self.use_layer_ladder as u32;
        o.max_layers = self.max_layers;
        o.approximate = self.approximate as u32;
        o
    }
}

/// A fetched image and what fetching it took.
#[derive(Clone, Debug)]
pub struct Image {
    /// The output file, in the requested [`Format`]
    pub data: Vec<u8>,
    pub width: u32,
    pub height: u32,
    /// Size of the source file
    pub source_size: u64,
    /// Bytes downloaded (or read)
    pub bytes_read: u64,
    pub requests: u32,
    /// "whole_file", "walk", "ladder", "walk+rest", "ladder+rest", or "whole_file_unreduced"
    /// (unreduced_fallback)
    pub strategy: String,
    /// False when [`Options::unreduced_fallback`] returned the whole file at full size
    /// (width, height and levels_after are then the full image's; reason says why)
    pub reduced: bool,
    /// The link the walk measured (0 when not measured)
    pub rtt_ms: f64,
    /// Bytes per second (0 when not measured)
    pub bandwidth: f64,
    /// The last read-ahead
    pub read_ahead: u64,
    /// Why the walk fetched the rest of a tile ("" if it did not)
    pub switch_reason: String,
    /// Progression order of the source: "LRCP" or "RLCP"
    pub progression: String,
    /// Quality layers in the source
    pub layers: u32,
    /// Decomposition levels in the source, and in the output
    pub levels_before: u32,
    pub levels_after: u32,
    /// Why the strategy was chosen
    pub reason: String,
    /// Quality layers in the output (fewer than `layers` when max_layers or
    /// approximate dropped some)
    pub layers_kept: u32,
    /// The source had the Second Life viewer's layer sizes
    pub layer_ladder: bool,
}

/// An error from the library: an HTTP or read failure, a file it cannot
/// read, or an unsupported progression order.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Error(String);

impl Error {
    pub fn message(&self) -> &str {
        &self.0
    }
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(&self.0)
    }
}

impl std::error::Error for Error {}

pub type Result<T> = std::result::Result<T, Error>;

const ERR_LEN: usize = 1024;

unsafe fn c_str(p: *const c_char) -> String {
    if p.is_null() {
        String::new()
    } else {
        CStr::from_ptr(p).to_string_lossy().into_owned()
    }
}

fn finish(r: *mut sys::j2kf_result, err: &[u8]) -> Result<Image> {
    if r.is_null() {
        let end = err.iter().position(|&b| b == 0).unwrap_or(err.len());
        let msg = String::from_utf8_lossy(&err[..end]).into_owned();
        return Err(Error(if msg.is_empty() { "j2k_fetch failed".into() } else { msg }));
    }
    // SAFETY: r is a live result until j2kf_result_free
    unsafe {
        let size = sys::j2kf_result_size(r);
        let data = sys::j2kf_result_data(r);
        let image = Image {
            data: if size == 0 { Vec::new() } else { std::slice::from_raw_parts(data, size).to_vec() },
            width: sys::j2kf_result_width(r),
            height: sys::j2kf_result_height(r),
            source_size: sys::j2kf_result_source_size(r),
            bytes_read: sys::j2kf_result_bytes_read(r),
            requests: sys::j2kf_result_requests(r),
            strategy: c_str(sys::j2kf_result_strategy(r)),
            reduced: sys::j2kf_result_reduced(r) != 0,
            rtt_ms: sys::j2kf_result_rtt_ms(r),
            bandwidth: sys::j2kf_result_bandwidth(r),
            read_ahead: sys::j2kf_result_read_ahead(r),
            switch_reason: c_str(sys::j2kf_result_switch_reason(r)),
            progression: c_str(sys::j2kf_result_progression(r)),
            layers: sys::j2kf_result_layers(r),
            levels_before: sys::j2kf_result_levels_before(r),
            levels_after: sys::j2kf_result_levels_after(r),
            reason: c_str(sys::j2kf_result_reason(r)),
            layers_kept: sys::j2kf_result_layers_kept(r),
            layer_ladder: sys::j2kf_result_layer_ladder(r) != 0,
        };
        sys::j2kf_result_free(r);
        Ok(image)
    }
}

fn c_string(s: &str, what: &str) -> Result<CString> {
    CString::new(s).map_err(|_| Error(format!("{} contains a NUL byte", what)))
}

/// Fetch an `http://` or `https://` URL with Range requests (libcurl).
pub fn fetch_url(url: &str, options: &Options) -> Result<Image> {
    let url = c_string(url, "the URL")?;
    let o = options.to_c();
    let mut err = [0u8; ERR_LEN];
    let r = unsafe { sys::j2kf_fetch_url(url.as_ptr(), &o, err.as_mut_ptr() as *mut c_char, ERR_LEN) };
    finish(r, &err)
}

/// Read a local file, only the parts the discard level needs.
pub fn fetch_file(path: impl AsRef<Path>, options: &Options) -> Result<Image> {
    let path = path.as_ref();
    let s = path.to_str().ok_or_else(|| Error(format!("{}: not a UTF-8 path", path.display())))?;
    let path = c_string(s, "the path")?;
    let o = options.to_c();
    let mut err = [0u8; ERR_LEN];
    let r = unsafe { sys::j2kf_fetch_file(path.as_ptr(), &o, err.as_mut_ptr() as *mut c_char, ERR_LEN) };
    finish(r, &err)
}

/// Reduce and transcode a file already in memory.
pub fn fetch_memory(bytes: &[u8], options: &Options) -> Result<Image> {
    let o = options.to_c();
    let mut err = [0u8; ERR_LEN];
    let r = unsafe {
        sys::j2kf_fetch_memory(bytes.as_ptr(), bytes.len(), &o, err.as_mut_ptr() as *mut c_char, ERR_LEN)
    };
    finish(r, &err)
}

/// A source of byte ranges, for [`fetch_with`]: your own HTTP client, a
/// cache, an archive.
pub trait RangeRead {
    /// Fill `buf` from `offset`; return how many bytes were copied (fewer
    /// only at the end of the resource, 0 past it).
    fn read_at(&mut self, offset: u64, buf: &mut [u8]) -> std::io::Result<usize>;

    /// The size of the resource, once known.
    fn size(&self) -> Option<u64> {
        None
    }
}

struct Callback<'a> {
    reader: &'a mut dyn RangeRead,
}

unsafe extern "C" fn read_trampoline(
    user: *mut c_void,
    offset: u64,
    length: u64,
    out: *mut u8,
    total_size: *mut u64,
    err: *mut c_char,
    err_len: usize,
) -> i64 {
    let cb = &mut *(user as *mut Callback);
    let buf = if length == 0 { &mut [][..] } else { std::slice::from_raw_parts_mut(out, length as usize) };
    let result = catch_unwind(AssertUnwindSafe(|| {
        let n = cb.reader.read_at(offset, buf)?;
        Ok::<_, std::io::Error>((n, cb.reader.size()))
    }));
    let message = match result {
        Ok(Ok((n, size))) => {
            if let Some(size) = size {
                *total_size = size;
            }
            return n.min(buf.len()) as i64;
        }
        Ok(Err(e)) => e.to_string(),
        Err(_) => "the reader panicked".to_string(),
    };
    if !err.is_null() && err_len > 0 {
        let bytes = message.as_bytes();
        let n = bytes.len().min(err_len - 1);
        std::ptr::copy_nonoverlapping(bytes.as_ptr(), err as *mut u8, n);
        *err.add(n) = 0;
    }
    -1
}

/// Fetch through your own reader; errors it returns end the fetch with
/// their message.
pub fn fetch_with(reader: &mut dyn RangeRead, options: &Options) -> Result<Image> {
    let o = options.to_c();
    let mut err = [0u8; ERR_LEN];
    let mut cb = Callback { reader };
    let r = unsafe {
        sys::j2kf_fetch_callback(
            read_trampoline,
            &mut cb as *mut Callback as *mut c_void,
            &o,
            err.as_mut_ptr() as *mut c_char,
            ERR_LEN,
        )
    };
    finish(r, &err)
}

/// Fetch a URL, a path or a `file://` URL.
pub fn fetch(source: &str, options: &Options) -> Result<Image> {
    let lower = source.get(..8).unwrap_or(source).to_ascii_lowercase();
    if lower.starts_with("http://") || lower.starts_with("https://") {
        fetch_url(source, options)
    } else if let Some(path) = source.strip_prefix("file://") {
        fetch_file(path, options)
    } else {
        fetch_file(source, options)
    }
}

/// Whether [`fetch_url`] is available (the library was built with libcurl)
pub fn has_http() -> bool {
    unsafe { sys::j2kf_has_http() != 0 }
}

/// The library's version
pub fn version() -> String {
    unsafe { c_str(sys::j2kf_version()) }
}
