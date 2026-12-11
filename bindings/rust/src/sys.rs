//! The C interface (include/j2k_fetch/j2k_fetch.h), as is.
#![allow(non_camel_case_types)]

use std::ffi::{c_char, c_int, c_void};

pub const J2KF_FORMAT_HTJ2K: u32 = 0;
pub const J2KF_FORMAT_JPH: u32 = 1;
pub const J2KF_FORMAT_PART1: u32 = 2;

pub const J2KF_PROGRESSION_INPUT: i32 = -1;
pub const J2KF_PROGRESSION_LRCP: i32 = 0;
pub const J2KF_PROGRESSION_RLCP: i32 = 1;

#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct j2kf_options {
    pub struct_size: u32,
    pub discard: u32,
    pub format: u32,
    pub keep_layers: u32,
    pub threads: u32,
    pub force_whole_file: u32,
    pub read_ahead: u64,
    pub first_read: u64,
    pub whole_file_below: u64,
    pub min_discard_for_walk: u32,
    pub max_walk_requests: u32,
    pub max_read_ahead: u64,
    pub adaptive: u32,
    pub progression: i32,
    pub unreduced_fallback: u32,
    pub use_layer_ladder: u32,
    pub max_layers: u32,
    pub approximate: u32,
}

#[repr(C)]
pub struct j2kf_result {
    _private: [u8; 0],
}

pub type j2kf_read_fn = unsafe extern "C" fn(
    user: *mut c_void,
    offset: u64,
    length: u64,
    out: *mut u8,
    total_size: *mut u64,
    err: *mut c_char,
    err_len: usize,
) -> i64;

extern "C" {
    pub fn j2kf_options_init(o: *mut j2kf_options);
    pub fn j2kf_fetch_url(url: *const c_char, o: *const j2kf_options, err: *mut c_char, err_len: usize)
        -> *mut j2kf_result;
    pub fn j2kf_fetch_file(path: *const c_char, o: *const j2kf_options, err: *mut c_char, err_len: usize)
        -> *mut j2kf_result;
    pub fn j2kf_fetch_memory(
        data: *const u8,
        size: usize,
        o: *const j2kf_options,
        err: *mut c_char,
        err_len: usize,
    ) -> *mut j2kf_result;
    pub fn j2kf_fetch_callback(
        read: j2kf_read_fn,
        user: *mut c_void,
        o: *const j2kf_options,
        err: *mut c_char,
        err_len: usize,
    ) -> *mut j2kf_result;
    pub fn j2kf_result_data(r: *const j2kf_result) -> *const u8;
    pub fn j2kf_result_size(r: *const j2kf_result) -> usize;
    pub fn j2kf_result_width(r: *const j2kf_result) -> u32;
    pub fn j2kf_result_height(r: *const j2kf_result) -> u32;
    pub fn j2kf_result_source_size(r: *const j2kf_result) -> u64;
    pub fn j2kf_result_bytes_read(r: *const j2kf_result) -> u64;
    pub fn j2kf_result_requests(r: *const j2kf_result) -> u32;
    pub fn j2kf_result_strategy(r: *const j2kf_result) -> *const c_char;
    pub fn j2kf_result_rtt_ms(r: *const j2kf_result) -> f64;
    pub fn j2kf_result_bandwidth(r: *const j2kf_result) -> f64;
    pub fn j2kf_result_read_ahead(r: *const j2kf_result) -> u64;
    pub fn j2kf_result_switch_reason(r: *const j2kf_result) -> *const c_char;
    pub fn j2kf_result_progression(r: *const j2kf_result) -> *const c_char;
    pub fn j2kf_result_layers(r: *const j2kf_result) -> u32;
    pub fn j2kf_result_levels_before(r: *const j2kf_result) -> u32;
    pub fn j2kf_result_levels_after(r: *const j2kf_result) -> u32;
    pub fn j2kf_result_reason(r: *const j2kf_result) -> *const c_char;
    pub fn j2kf_result_reduced(r: *const j2kf_result) -> c_int;
    pub fn j2kf_result_layers_kept(r: *const j2kf_result) -> u32;
    pub fn j2kf_result_layer_ladder(r: *const j2kf_result) -> c_int;
    pub fn j2kf_result_free(r: *mut j2kf_result);
    pub fn j2kf_has_http() -> c_int;
    pub fn j2kf_version() -> *const c_char;
}

#[cfg(test)]
mod tests {
    #[test]
    fn options_layout_matches_c() {
        // struct_size is set by j2kf_options_init to the C sizeof
        let mut o = std::mem::MaybeUninit::<super::j2kf_options>::zeroed();
        let o = unsafe {
            super::j2kf_options_init(o.as_mut_ptr());
            o.assume_init()
        };
        assert_eq!(o.struct_size as usize, std::mem::size_of::<super::j2kf_options>());
    }
}
