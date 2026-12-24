//! C ABI for world files (`world_format`).
//!
//! Writer: `nova_world_writer_create` -> `_add_chunk` (any number of times) -> `_write`
//! -> `_destroy`. Reader: `nova_world_reader_open` (reads and validates the whole file) ->
//! `_header` / `_chunk_count` / `_chunk` -> `_destroy`.
//!
//! Ownership: both handles are allocated by Rust and owned by the caller until passed to their
//! `_destroy` function exactly once. Handles are not thread-safe: use one thread at a time.
//! Paths are NUL-terminated UTF-8.

use std::ffi::{CStr, c_char};
use std::path::Path;

use world_format::{ChunkRecord, FormatError, WorldHeader, WorldWriter, read_world};

use crate::{
    NOVA_STATUS_CORRUPT_DATA, NOVA_STATUS_INVALID_ARGUMENT, NOVA_STATUS_IO_ERROR, NOVA_STATUS_NULL_POINTER,
    NOVA_STATUS_OK, NOVA_STATUS_OUT_OF_BOUNDS, NOVA_STATUS_UNSUPPORTED_VERSION, NovaStatus,
};

/// Mirrors `NovaWorldHeader` in `nova_ffi.h`.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct NovaWorldHeader {
    /// Voxels per chunk edge.
    pub chunk_edge: u32,
    /// Voxel edge in micrometres (25000 = 2.5 cm).
    pub voxel_size_um: u32,
    /// World generator seed.
    pub seed: u64,
}

/// Opaque writer handle.
pub struct NovaWorldWriter {
    inner: WorldWriter,
}

/// Opaque reader handle holding the decoded file.
pub struct NovaWorldReader {
    header: WorldHeader,
    chunks: Vec<ChunkRecord>,
}

fn status_of(error: &FormatError) -> NovaStatus {
    match error {
        FormatError::Io(_) => NOVA_STATUS_IO_ERROR,
        FormatError::BadMagic | FormatError::Corrupt(_) => NOVA_STATUS_CORRUPT_DATA,
        FormatError::UnsupportedVersion(_) => NOVA_STATUS_UNSUPPORTED_VERSION,
        FormatError::InvalidHeader(_) | FormatError::InvalidArgument(_) => NOVA_STATUS_INVALID_ARGUMENT,
    }
}

/// # Safety
/// `path` must be null or a valid NUL-terminated string.
unsafe fn path_from<'a>(path: *const c_char) -> Result<&'a Path, NovaStatus> {
    if path.is_null() {
        return Err(NOVA_STATUS_NULL_POINTER);
    }
    // SAFETY: non-null and NUL-terminated per the caller's contract. The unbounded lifetime is
    // only used for the duration of the calling FFI function.
    let text = unsafe { CStr::from_ptr(path) }.to_str().map_err(|_| NOVA_STATUS_INVALID_ARGUMENT)?;
    Ok(Path::new(text))
}

/// Creates a writer. Returns `NOVA_STATUS_INVALID_ARGUMENT` for an unusable header.
///
/// # Safety
/// `header` must be null or valid; `out_writer` must be null or writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn nova_world_writer_create(
    header: *const NovaWorldHeader,
    out_writer: *mut *mut NovaWorldWriter,
) -> NovaStatus {
    if header.is_null() || out_writer.is_null() {
        return NOVA_STATUS_NULL_POINTER;
    }
    // SAFETY: non-null checked; validity is the caller's contract.
    let h = unsafe { *header };
    match WorldWriter::new(WorldHeader { chunk_edge: h.chunk_edge, voxel_size_um: h.voxel_size_um, seed: h.seed }) {
        Ok(inner) => {
            // SAFETY: non-null checked.
            unsafe { out_writer.write(Box::into_raw(Box::new(NovaWorldWriter { inner }))) };
            NOVA_STATUS_OK
        }
        Err(e) => status_of(&e),
    }
}

/// Encodes and appends one chunk (`len` must equal chunk_edge^3). Rust copies the data; the
/// caller keeps ownership of `materials`.
///
/// # Safety
/// `writer` must be null or live; `materials` must be null or point to `len` readable `u16`s.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn nova_world_writer_add_chunk(
    writer: *mut NovaWorldWriter,
    cx: i32,
    cy: i32,
    cz: i32,
    materials: *const u16,
    len: usize,
) -> NovaStatus {
    if writer.is_null() || materials.is_null() {
        return NOVA_STATUS_NULL_POINTER;
    }
    // SAFETY: per the contract above.
    let (writer, materials) = unsafe { (&mut *writer, std::slice::from_raw_parts(materials, len)) };
    match writer.inner.add_chunk([cx, cy, cz], materials) {
        Ok(()) => NOVA_STATUS_OK,
        Err(e) => status_of(&e),
    }
}

/// Writes all added chunks to `path` (atomically replacing an existing file).
///
/// # Safety
/// `writer` must be null or live; `path` must be null or a NUL-terminated string.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn nova_world_writer_write(writer: *const NovaWorldWriter, path: *const c_char) -> NovaStatus {
    if writer.is_null() {
        return NOVA_STATUS_NULL_POINTER;
    }
    // SAFETY: per the contract above.
    let path = match unsafe { path_from(path) } {
        Ok(p) => p,
        Err(status) => return status,
    };
    // SAFETY: non-null checked; liveness is the caller's contract.
    match unsafe { &*writer }.inner.write_to(path) {
        Ok(()) => NOVA_STATUS_OK,
        Err(e) => status_of(&e),
    }
}

/// Destroys a writer. Null is ignored.
///
/// # Safety
/// `writer` must be null or a live writer from `nova_world_writer_create`, destroyed once.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn nova_world_writer_destroy(writer: *mut NovaWorldWriter) {
    if !writer.is_null() {
        // SAFETY: ownership returns to Rust per the contract.
        drop(unsafe { Box::from_raw(writer) });
    }
}

/// Reads and validates a whole world file.
///
/// Returns `NOVA_STATUS_IO_ERROR` (missing/unreadable file), `NOVA_STATUS_CORRUPT_DATA`
/// (bad magic, checksum or structure), `NOVA_STATUS_UNSUPPORTED_VERSION`, or
/// `NOVA_STATUS_INVALID_ARGUMENT` (bad path encoding or header values).
///
/// # Safety
/// `path` must be null or NUL-terminated; `out_reader` must be null or writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn nova_world_reader_open(path: *const c_char, out_reader: *mut *mut NovaWorldReader) -> NovaStatus {
    if out_reader.is_null() {
        return NOVA_STATUS_NULL_POINTER;
    }
    // SAFETY: per the contract above.
    let path = match unsafe { path_from(path) } {
        Ok(p) => p,
        Err(status) => return status,
    };
    match read_world(path) {
        Ok((header, chunks)) => {
            // SAFETY: non-null checked.
            unsafe { out_reader.write(Box::into_raw(Box::new(NovaWorldReader { header, chunks }))) };
            NOVA_STATUS_OK
        }
        Err(e) => status_of(&e),
    }
}

/// Copies the file header to `*out_header`.
///
/// # Safety
/// `reader` must be null or live; `out_header` must be null or writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn nova_world_reader_header(
    reader: *const NovaWorldReader,
    out_header: *mut NovaWorldHeader,
) -> NovaStatus {
    if reader.is_null() || out_header.is_null() {
        return NOVA_STATUS_NULL_POINTER;
    }
    // SAFETY: per the contract above.
    let h = unsafe { &*reader }.header;
    // SAFETY: non-null checked.
    unsafe { out_header.write(NovaWorldHeader { chunk_edge: h.chunk_edge, voxel_size_um: h.voxel_size_um, seed: h.seed }) };
    NOVA_STATUS_OK
}

/// Number of chunks in the file (0 for a null reader).
///
/// # Safety
/// `reader` must be null or live.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn nova_world_reader_chunk_count(reader: *const NovaWorldReader) -> usize {
    if reader.is_null() {
        return 0;
    }
    // SAFETY: per the contract above.
    unsafe { &*reader }.chunks.len()
}

/// Copies chunk `index`: its coordinate to `*out_cx/cy/cz` and its materials (XZY,
/// `len` = chunk_edge^3) to `out_materials`. Outputs are written only on success.
///
/// # Safety
/// `reader` must be null or live; the out pointers must be null or writable, and
/// `out_materials` must have room for `len` `u16`s.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn nova_world_reader_chunk(
    reader: *const NovaWorldReader,
    index: usize,
    out_cx: *mut i32,
    out_cy: *mut i32,
    out_cz: *mut i32,
    out_materials: *mut u16,
    len: usize,
) -> NovaStatus {
    if reader.is_null() || out_cx.is_null() || out_cy.is_null() || out_cz.is_null() || out_materials.is_null() {
        return NOVA_STATUS_NULL_POINTER;
    }
    // SAFETY: per the contract above.
    let reader = unsafe { &*reader };
    let Some(chunk) = reader.chunks.get(index) else {
        return NOVA_STATUS_OUT_OF_BOUNDS;
    };
    if len != chunk.materials.len() {
        return NOVA_STATUS_INVALID_ARGUMENT;
    }
    // SAFETY: all pointers non-null and sized per the contract.
    unsafe {
        std::ptr::copy_nonoverlapping(chunk.materials.as_ptr(), out_materials, len);
        out_cx.write(chunk.coord[0]);
        out_cy.write(chunk.coord[1]);
        out_cz.write(chunk.coord[2]);
    }
    NOVA_STATUS_OK
}

/// Destroys a reader. Null is ignored.
///
/// # Safety
/// `reader` must be null or a live reader from `nova_world_reader_open`, destroyed once.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn nova_world_reader_destroy(reader: *mut NovaWorldReader) {
    if !reader.is_null() {
        // SAFETY: ownership returns to Rust per the contract.
        drop(unsafe { Box::from_raw(reader) });
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::ffi::CString;

    #[test]
    fn write_then_read_through_the_c_abi() {
        let path = std::env::temp_dir().join(format!("nova_ffi_world_{}.nova", std::process::id()));
        let c_path = CString::new(path.to_str().unwrap()).unwrap();
        let header = NovaWorldHeader { chunk_edge: 32, voxel_size_um: 25_000, seed: 9 };
        let materials: Vec<u16> = (0..32 * 32 * 32).map(|i| (i % 3) as u16).collect();

        // SAFETY: every pointer refers to live locals sized as documented.
        unsafe {
            let mut writer = std::ptr::null_mut();
            assert_eq!(nova_world_writer_create(&header, &mut writer), NOVA_STATUS_OK);
            assert_eq!(nova_world_writer_add_chunk(writer, 1, -2, 3, materials.as_ptr(), materials.len()), NOVA_STATUS_OK);
            assert_eq!(nova_world_writer_add_chunk(writer, 0, 0, 0, materials.as_ptr(), 7), NOVA_STATUS_INVALID_ARGUMENT);
            assert_eq!(nova_world_writer_write(writer, c_path.as_ptr()), NOVA_STATUS_OK);
            nova_world_writer_destroy(writer);

            let mut reader = std::ptr::null_mut();
            assert_eq!(nova_world_reader_open(c_path.as_ptr(), &mut reader), NOVA_STATUS_OK);
            let mut read_header = NovaWorldHeader { chunk_edge: 0, voxel_size_um: 0, seed: 0 };
            assert_eq!(nova_world_reader_header(reader, &mut read_header), NOVA_STATUS_OK);
            assert_eq!(read_header.seed, 9);
            assert_eq!(nova_world_reader_chunk_count(reader), 1);

            let (mut cx, mut cy, mut cz) = (0, 0, 0);
            let mut out = vec![0u16; materials.len()];
            assert_eq!(
                nova_world_reader_chunk(reader, 0, &mut cx, &mut cy, &mut cz, out.as_mut_ptr(), out.len()),
                NOVA_STATUS_OK
            );
            assert_eq!((cx, cy, cz), (1, -2, 3));
            assert_eq!(out, materials);
            assert_eq!(
                nova_world_reader_chunk(reader, 1, &mut cx, &mut cy, &mut cz, out.as_mut_ptr(), out.len()),
                NOVA_STATUS_OUT_OF_BOUNDS
            );
            nova_world_reader_destroy(reader);

            let missing = CString::new("Z:/missing/world.nova").unwrap();
            let mut none = std::ptr::null_mut();
            assert_eq!(nova_world_reader_open(missing.as_ptr(), &mut none), NOVA_STATUS_IO_ERROR);
            assert!(none.is_null());
        }
        std::fs::remove_file(path).unwrap();
    }
}
