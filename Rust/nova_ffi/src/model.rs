//! C ABI for voxel models (`voxel_model`).
//!
//! `nova_model_load` (runs a `.rhai` script or reads a `.nvm` file) or `nova_model_create` (from
//! C++ data) -> `_info` / `_palette` / `_view` / `_voxels` / `_save` -> `_destroy`.
//!
//! Ownership: a handle is allocated by Rust and owned by the caller until passed to
//! `nova_model_destroy` exactly once. Different handles may be used on different threads at the
//! same time. Paths are NUL-terminated UTF-8.

use std::ffi::{CStr, c_char};
use std::path::Path;

use voxel_model::{Environment, Model, PaletteEntry, View};

use crate::{
    NOVA_STATUS_CORRUPT_DATA, NOVA_STATUS_INVALID_ARGUMENT, NOVA_STATUS_IO_ERROR, NOVA_STATUS_NULL_POINTER,
    NOVA_STATUS_OK, NOVA_STATUS_OUT_OF_BOUNDS, NovaStatus,
};

/// Bytes of a name field (NUL-terminated UTF-8, cut if longer).
pub const NAME_LEN: usize = 48;

/// Mirrors `NovaModelEnvironment` in `nova_ffi.h`.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct NovaModelEnvironment {
    /// Degrees above the horizon.
    pub sun_elevation: f32,
    /// Degrees.
    pub sun_azimuth: f32,
    /// Sun brightness.
    pub sun_intensity: f32,
    /// Sky brightness.
    pub sky_intensity: f32,
    /// Per meter.
    pub fog: f32,
    /// Camera exposure.
    pub exposure: f32,
    /// Bloom strength.
    pub bloom: f32,
    /// sRGB.
    pub horizon: [u8; 3],
    /// sRGB.
    pub zenith: [u8; 3],
    /// Padding.
    pub reserved: [u8; 2],
}

/// Mirrors `NovaModelInfo`.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct NovaModelInfo {
    /// Size in voxels.
    pub size: [u32; 3],
    /// Palette entries.
    pub palette_count: u32,
    /// Named views.
    pub view_count: u32,
    /// Lighting.
    pub environment: NovaModelEnvironment,
}

/// Mirrors `NovaModelColor`.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct NovaModelColor {
    /// Name.
    pub name: [u8; NAME_LEN],
    /// Engine material it behaves like.
    pub base: [u8; NAME_LEN],
    /// Glow.
    pub emissive: f32,
    /// Reflection.
    pub gloss: f32,
    /// Voxel to voxel variation.
    pub grain: f32,
    /// sRGB colour.
    pub rgb: [u8; 3],
    /// Padding.
    pub reserved: u8,
}

/// Mirrors `NovaModelView`.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct NovaModelView {
    /// Name.
    pub name: [u8; NAME_LEN],
    /// Camera, voxels.
    pub position: [f32; 3],
    /// Looked-at point, voxels.
    pub target: [f32; 3],
}

/// Opaque model handle.
pub struct NovaModel {
    inner: Result<Model, String>,
    message: String,
}

fn to_name(text: &str) -> [u8; NAME_LEN] {
    let mut end = text.len().min(NAME_LEN - 1);
    while !text.is_char_boundary(end) {
        end -= 1;
    }
    let mut out = [0; NAME_LEN];
    out[..end].copy_from_slice(&text.as_bytes()[..end]);
    out
}

fn from_name(bytes: &[u8; NAME_LEN]) -> String {
    let end = bytes.iter().position(|&b| b == 0).unwrap_or(NAME_LEN);
    String::from_utf8_lossy(&bytes[..end]).into_owned()
}

/// # Safety
/// `path` must be null or a valid NUL-terminated string.
unsafe fn path_from<'a>(path: *const c_char) -> Result<&'a Path, NovaStatus> {
    if path.is_null() {
        return Err(NOVA_STATUS_NULL_POINTER);
    }
    // SAFETY: non-null and NUL-terminated per the caller's contract; only used during the call.
    let text = unsafe { CStr::from_ptr(path) }.to_str().map_err(|_| NOVA_STATUS_INVALID_ARGUMENT)?;
    Ok(Path::new(text))
}

/// Loads a model. A handle is returned even when the model has a mistake
/// (`NOVA_STATUS_CORRUPT_DATA`): it then only holds the message for `nova_model_message`.
///
/// # Safety
/// `path` must be null or a valid NUL-terminated string; `out_model` must be null or writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn nova_model_load(path: *const c_char, out_model: *mut *mut NovaModel) -> NovaStatus {
    if out_model.is_null() {
        return NOVA_STATUS_NULL_POINTER;
    }
    // SAFETY: the caller's contract.
    let path = match unsafe { path_from(path) } {
        Ok(p) => p,
        Err(status) => return status,
    };
    let inner = voxel_model::load(path);
    let mut message = inner.as_ref().err().cloned().unwrap_or_default();
    message.push('\0');
    let status = if inner.is_ok() { NOVA_STATUS_OK } else { NOVA_STATUS_CORRUPT_DATA };
    // SAFETY: non-null checked; writability is the caller's contract.
    unsafe { *out_model = Box::into_raw(Box::new(NovaModel { inner, message })) };
    status
}

/// Copies a model from C++ data.
///
/// # Safety
/// Each pointer must be null or valid for its count (`info` gives the palette and view counts,
/// `voxels` holds size x * y * z bytes); `out_model` must be null or writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn nova_model_create(
    info: *const NovaModelInfo,
    palette: *const NovaModelColor,
    views: *const NovaModelView,
    voxels: *const u8,
    out_model: *mut *mut NovaModel,
) -> NovaStatus {
    if info.is_null() || voxels.is_null() || out_model.is_null() {
        return NOVA_STATUS_NULL_POINTER;
    }
    // SAFETY: non-null checked; validity is the caller's contract.
    let info = unsafe { *info };
    let (colors, view_count) = (info.palette_count as usize, info.view_count as usize);
    if (colors > 0 && palette.is_null()) || (view_count > 0 && views.is_null()) {
        return NOVA_STATUS_NULL_POINTER;
    }
    let Ok(volume) = voxel_model::check_size(info.size) else { return NOVA_STATUS_INVALID_ARGUMENT };
    if colors > 255 {
        return NOVA_STATUS_INVALID_ARGUMENT;
    }
    // SAFETY: non-null where the count is not zero, and long enough per the caller's contract.
    let (palette, views, voxels) = unsafe {
        (
            if colors > 0 { std::slice::from_raw_parts(palette, colors) } else { &[] },
            if view_count > 0 { std::slice::from_raw_parts(views, view_count) } else { &[] },
            std::slice::from_raw_parts(voxels, volume),
        )
    };
    let e = info.environment;
    let model = Model {
        size: info.size,
        palette: palette
            .iter()
            .map(|c| PaletteEntry {
                name: from_name(&c.name),
                rgb: c.rgb,
                emissive: c.emissive,
                gloss: c.gloss,
                grain: c.grain,
                base: from_name(&c.base),
            })
            .collect(),
        voxels: voxels.to_vec(),
        views: views.iter().map(|v| View { name: from_name(&v.name), position: v.position, target: v.target }).collect(),
        environment: Environment {
            sun_elevation: e.sun_elevation,
            sun_azimuth: e.sun_azimuth,
            sun_intensity: e.sun_intensity,
            horizon: e.horizon,
            zenith: e.zenith,
            sky_intensity: e.sky_intensity,
            fog: e.fog,
            exposure: e.exposure,
            bloom: e.bloom,
        },
    };
    // SAFETY: non-null checked; writability is the caller's contract.
    unsafe { *out_model = Box::into_raw(Box::new(NovaModel { inner: Ok(model), message: "\0".into() })) };
    NOVA_STATUS_OK
}

/// Frees a model. Null is ignored.
///
/// # Safety
/// `model` must be null or a live handle, which is invalid afterwards.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn nova_model_destroy(model: *mut NovaModel) {
    if !model.is_null() {
        // SAFETY: created by Box::into_raw above and not freed yet (caller's contract).
        drop(unsafe { Box::from_raw(model) });
    }
}

/// What is wrong with the model or why saving failed (NUL-terminated UTF-8, empty if nothing).
/// Valid until the next `nova_model_save` or `nova_model_destroy` on this handle.
///
/// # Safety
/// `model` must be null or a live handle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn nova_model_message(model: *const NovaModel) -> *const c_char {
    if model.is_null() {
        return c"no model".as_ptr();
    }
    // SAFETY: live handle per the caller's contract.
    unsafe { &*model }.message.as_ptr().cast()
}

/// # Safety
/// `model` must be null or a live handle.
unsafe fn loaded<'a>(model: *const NovaModel) -> Result<&'a Model, NovaStatus> {
    if model.is_null() {
        return Err(NOVA_STATUS_NULL_POINTER);
    }
    // SAFETY: live handle per the caller's contract; only used during the call.
    unsafe { &*model }.inner.as_ref().map_err(|_| NOVA_STATUS_CORRUPT_DATA)
}

/// Writes size, counts and lighting to `out_info`.
///
/// # Safety
/// `model` must be null or a live handle, `out_info` null or writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn nova_model_info(model: *const NovaModel, out_info: *mut NovaModelInfo) -> NovaStatus {
    // SAFETY: the caller's contract.
    let m = match unsafe { loaded(model) } {
        Ok(m) => m,
        Err(status) => return status,
    };
    if out_info.is_null() {
        return NOVA_STATUS_NULL_POINTER;
    }
    let e = m.environment;
    let info = NovaModelInfo {
        size: m.size,
        palette_count: m.palette.len() as u32,
        view_count: m.views.len() as u32,
        environment: NovaModelEnvironment {
            sun_elevation: e.sun_elevation,
            sun_azimuth: e.sun_azimuth,
            sun_intensity: e.sun_intensity,
            sky_intensity: e.sky_intensity,
            fog: e.fog,
            exposure: e.exposure,
            bloom: e.bloom,
            horizon: e.horizon,
            zenith: e.zenith,
            reserved: [0; 2],
        },
    };
    // SAFETY: non-null checked; writability is the caller's contract.
    unsafe { *out_info = info };
    NOVA_STATUS_OK
}

/// Writes palette entry `index` (voxel value `index + 1`) to `out_color`.
///
/// # Safety
/// `model` must be null or a live handle, `out_color` null or writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn nova_model_color(
    model: *const NovaModel,
    index: u32,
    out_color: *mut NovaModelColor,
) -> NovaStatus {
    // SAFETY: the caller's contract.
    let m = match unsafe { loaded(model) } {
        Ok(m) => m,
        Err(status) => return status,
    };
    let Some(p) = m.palette.get(index as usize) else { return NOVA_STATUS_OUT_OF_BOUNDS };
    if out_color.is_null() {
        return NOVA_STATUS_NULL_POINTER;
    }
    let color = NovaModelColor {
        name: to_name(&p.name),
        base: to_name(&p.base),
        emissive: p.emissive,
        gloss: p.gloss,
        grain: p.grain,
        rgb: p.rgb,
        reserved: 0,
    };
    // SAFETY: non-null checked; writability is the caller's contract.
    unsafe { *out_color = color };
    NOVA_STATUS_OK
}

/// Writes view `index` to `out_view`.
///
/// # Safety
/// `model` must be null or a live handle, `out_view` null or writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn nova_model_view(
    model: *const NovaModel,
    index: u32,
    out_view: *mut NovaModelView,
) -> NovaStatus {
    // SAFETY: the caller's contract.
    let m = match unsafe { loaded(model) } {
        Ok(m) => m,
        Err(status) => return status,
    };
    let Some(v) = m.views.get(index as usize) else { return NOVA_STATUS_OUT_OF_BOUNDS };
    if out_view.is_null() {
        return NOVA_STATUS_NULL_POINTER;
    }
    // SAFETY: non-null checked; writability is the caller's contract.
    unsafe { *out_view = NovaModelView { name: to_name(&v.name), position: v.position, target: v.target } };
    NOVA_STATUS_OK
}

/// The voxels (size x * y * z bytes, `x + size.x * (z + size.z * y)`; 0 = empty, else palette
/// index + 1), or null without a model. Valid until the model is destroyed.
///
/// # Safety
/// `model` must be null or a live handle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn nova_model_voxels(model: *const NovaModel) -> *const u8 {
    // SAFETY: the caller's contract.
    unsafe { loaded(model) }.map_or(std::ptr::null(), |m| m.voxels.as_ptr())
}

/// Writes the model to a `.nvm` file.
///
/// # Safety
/// `model` must be null or a live handle, `path` null or a valid NUL-terminated string.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn nova_model_save(model: *mut NovaModel, path: *const c_char) -> NovaStatus {
    // SAFETY: the caller's contract.
    let path = match unsafe { path_from(path) } {
        Ok(p) => p,
        Err(status) => return status,
    };
    if model.is_null() {
        return NOVA_STATUS_NULL_POINTER;
    }
    // SAFETY: live handle, used by one thread at a time (caller's contract).
    let handle = unsafe { &mut *model };
    let result = match &handle.inner {
        Ok(m) => voxel_model::file::write(path, m),
        Err(_) => return NOVA_STATUS_CORRUPT_DATA,
    };
    match result {
        Ok(()) => NOVA_STATUS_OK,
        Err(mut e) => {
            e.push('\0');
            handle.message = e;
            NOVA_STATUS_IO_ERROR
        }
    }
}
