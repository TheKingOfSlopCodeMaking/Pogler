//! C ABI boundary between the NOVA C++ engine and its Rust crates.
//!
//! This is the **only** crate C++ links against. Every exported item is mirrored by hand in
//! `include/nova_ffi.h`; keep the two in sync and bump [`NOVA_FFI_ABI_VERSION`] whenever a
//! signature, struct layout or constant changes.
//!
//! Rules for everything in this file (see Docs/Architecture.md, "C++ / Rust boundary"):
//! * Only `#[repr(C)]` plain data, integers, and raw pointers cross the boundary; never Rust
//!   references, `String`, `Vec`, or trait objects.
//! * Failures are reported as [`NovaStatus`] codes. Panics abort the process (see the
//!   workspace `panic = "abort"` profile) and never unwind into C++.
//! * Ownership is explicit per function. Memory Rust allocates is freed by Rust through a
//!   matching `*_destroy` function; static data (like [`nova_ffi_build_info`]) is never freed.

use std::ffi::c_char;

use voxel_processing::ChunkDims;

pub mod model;
pub mod structure;
pub mod terrain;
pub mod world;

/// Version of the C ABI described by `nova_ffi.h`. C++ refuses to start on a mismatch.
pub const NOVA_FFI_ABI_VERSION: u32 = 6;

/// Status code returned by fallible FFI functions. `NOVA_STATUS_OK` (0) means success.
///
/// A plain `i32` rather than a Rust enum: C++ can never hand Rust an out-of-range value
/// that would be undefined behaviour to read as an enum.
pub type NovaStatus = i32;

/// The call succeeded.
pub const NOVA_STATUS_OK: NovaStatus = 0;
/// A required pointer argument was null.
pub const NOVA_STATUS_NULL_POINTER: NovaStatus = 1;
/// A coordinate or index was outside the valid range.
pub const NOVA_STATUS_OUT_OF_BOUNDS: NovaStatus = 2;
/// An argument was invalid for a reason other than bounds (for example a zero-sized chunk).
pub const NOVA_STATUS_INVALID_ARGUMENT: NovaStatus = 3;
/// A file could not be read or written.
pub const NOVA_STATUS_IO_ERROR: NovaStatus = 4;
/// Data failed validation (bad magic, checksum mismatch, malformed structure).
pub const NOVA_STATUS_CORRUPT_DATA: NovaStatus = 5;
/// Data was written by an incompatible format version.
pub const NOVA_STATUS_UNSUPPORTED_VERSION: NovaStatus = 6;

/// Chunk dimensions in voxels. Mirrors `NovaChunkDims` in `nova_ffi.h`.
#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct NovaChunkDims {
    /// Size along X.
    pub x: u32,
    /// Size along Y.
    pub y: u32,
    /// Size along Z.
    pub z: u32,
}

#[cfg(debug_assertions)]
const BUILD_INFO: &str = concat!("nova_ffi ", env!("CARGO_PKG_VERSION"), " [debug]\0");
#[cfg(not(debug_assertions))]
const BUILD_INFO: &str = concat!("nova_ffi ", env!("CARGO_PKG_VERSION"), " [release]\0");

/// Returns [`NOVA_FFI_ABI_VERSION`].
#[unsafe(no_mangle)]
pub extern "C" fn nova_ffi_abi_version() -> u32 {
    NOVA_FFI_ABI_VERSION
}

/// Returns a NUL-terminated, UTF-8 description of this library build.
///
/// Ownership: the string is static and valid for the life of the process.
/// The caller must not free or modify it.
#[unsafe(no_mangle)]
pub extern "C" fn nova_ffi_build_info() -> *const c_char {
    BUILD_INFO.as_ptr().cast()
}

/// Returns a static, NUL-terminated name for a status code (for logging).
///
/// Unknown codes return `"NOVA_STATUS_UNKNOWN"`. The caller must not free the string.
#[unsafe(no_mangle)]
pub extern "C" fn nova_ffi_status_string(status: NovaStatus) -> *const c_char {
    let s: &'static str = match status {
        NOVA_STATUS_OK => "NOVA_STATUS_OK\0",
        NOVA_STATUS_NULL_POINTER => "NOVA_STATUS_NULL_POINTER\0",
        NOVA_STATUS_OUT_OF_BOUNDS => "NOVA_STATUS_OUT_OF_BOUNDS\0",
        NOVA_STATUS_INVALID_ARGUMENT => "NOVA_STATUS_INVALID_ARGUMENT\0",
        NOVA_STATUS_IO_ERROR => "NOVA_STATUS_IO_ERROR\0",
        NOVA_STATUS_CORRUPT_DATA => "NOVA_STATUS_CORRUPT_DATA\0",
        NOVA_STATUS_UNSUPPORTED_VERSION => "NOVA_STATUS_UNSUPPORTED_VERSION\0",
        _ => "NOVA_STATUS_UNKNOWN\0",
    };
    s.as_ptr().cast()
}

/// Returns the engine's voxel edge length in meters (fixed default: 0.025 = 2.5 cm).
#[unsafe(no_mangle)]
pub extern "C" fn nova_voxel_size_meters() -> f32 {
    voxel_processing::VOXEL_SIZE_METERS
}

/// Computes the linear storage index of voxel `(x, y, z)` in a chunk of size `dims`
/// (XZY order: `x + dims.x * (z + dims.z * y)`), writing it to `*out_index`.
///
/// Returns:
/// * `NOVA_STATUS_OK` on success,
/// * `NOVA_STATUS_NULL_POINTER` if `out_index` is null,
/// * `NOVA_STATUS_INVALID_ARGUMENT` if any dimension is zero or the volume overflows `u64`,
/// * `NOVA_STATUS_OUT_OF_BOUNDS` if the coordinate is outside the chunk.
///
/// `*out_index` is written only on success.
///
/// # Safety
/// `out_index` must be null or point to memory valid for writing one properly aligned `u64`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn nova_voxel_linear_index(
    dims: NovaChunkDims,
    x: u32,
    y: u32,
    z: u32,
    out_index: *mut u64,
) -> NovaStatus {
    if out_index.is_null() {
        return NOVA_STATUS_NULL_POINTER;
    }
    let Some(dims) = ChunkDims::new(dims.x, dims.y, dims.z) else {
        return NOVA_STATUS_INVALID_ARGUMENT;
    };
    match dims.linear_index(x, y, z) {
        Some(index) => {
            // SAFETY: non-null checked above; validity and alignment are the caller's
            // contract documented on this function.
            unsafe { out_index.write(index) };
            NOVA_STATUS_OK
        }
        None => NOVA_STATUS_OUT_OF_BOUNDS,
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::ffi::CStr;

    fn c_str(ptr: *const c_char) -> &'static str {
        assert!(!ptr.is_null());
        // SAFETY: every string this crate returns is a static, NUL-terminated literal.
        unsafe { CStr::from_ptr(ptr) }.to_str().unwrap()
    }

    #[test]
    fn abi_version_matches_constant() {
        assert_eq!(nova_ffi_abi_version(), NOVA_FFI_ABI_VERSION);
    }

    #[test]
    fn build_info_is_a_single_nul_terminated_string() {
        assert_eq!(BUILD_INFO.matches('\0').count(), 1);
        assert!(BUILD_INFO.ends_with('\0'));
        assert!(c_str(nova_ffi_build_info()).starts_with("nova_ffi "));
    }

    #[test]
    fn voxel_size_is_two_and_a_half_centimeters() {
        assert_eq!(nova_voxel_size_meters(), 0.025);
    }

    #[test]
    fn status_strings() {
        assert_eq!(c_str(nova_ffi_status_string(NOVA_STATUS_OK)), "NOVA_STATUS_OK");
        assert_eq!(
            c_str(nova_ffi_status_string(NOVA_STATUS_OUT_OF_BOUNDS)),
            "NOVA_STATUS_OUT_OF_BOUNDS"
        );
        assert_eq!(c_str(nova_ffi_status_string(-7)), "NOVA_STATUS_UNKNOWN");
    }

    #[test]
    fn linear_index_success_and_errors() {
        let dims = NovaChunkDims { x: 16, y: 16, z: 16 };
        let mut out = u64::MAX;

        // SAFETY: `out` is a valid, aligned u64 for every call below.
        unsafe {
            assert_eq!(nova_voxel_linear_index(dims, 1, 2, 3, &mut out), NOVA_STATUS_OK);
            assert_eq!(out, 1 + 16 * (3 + 16 * 2));

            out = 42;
            assert_eq!(
                nova_voxel_linear_index(dims, 16, 0, 0, &mut out),
                NOVA_STATUS_OUT_OF_BOUNDS
            );
            assert_eq!(out, 42, "output must be untouched on failure");

            let zero = NovaChunkDims { x: 0, y: 16, z: 16 };
            assert_eq!(
                nova_voxel_linear_index(zero, 0, 0, 0, &mut out),
                NOVA_STATUS_INVALID_ARGUMENT
            );

            assert_eq!(
                nova_voxel_linear_index(dims, 0, 0, 0, std::ptr::null_mut()),
                NOVA_STATUS_NULL_POINTER
            );
        }
    }
}
