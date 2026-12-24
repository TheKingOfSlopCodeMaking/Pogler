//! C ABI for procedural terrain (`world_generation`).
//!
//! Ownership: `nova_terrain_create` allocates a generator on the Rust heap and returns an
//! opaque pointer; the caller owns it and must release it with exactly one call to
//! `nova_terrain_destroy`. The generator is immutable, so the generation and height functions
//! may be called from any number of threads at once.

use voxel_processing::ChunkDims;
use world_generation::{GenerateError, TerrainGenerator, TerrainMaterials, TerrainParams};

use crate::{
    NOVA_STATUS_INVALID_ARGUMENT, NOVA_STATUS_NULL_POINTER, NOVA_STATUS_OK, NOVA_STATUS_OUT_OF_BOUNDS, NovaChunkDims,
    NovaStatus,
};

/// Material ids written by the generator. Mirrors `NovaTerrainMaterials` in `nova_ffi.h`.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct NovaTerrainMaterials {
    /// Deep rock.
    pub stone: u16,
    /// Soil.
    pub dirt: u16,
    /// Mid-altitude surface.
    pub grass: u16,
    /// Low-altitude surface.
    pub sand: u16,
    /// High-altitude surface.
    pub snow: u16,
}

/// Generator configuration. Mirrors `NovaTerrainDesc` in `nova_ffi.h`.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct NovaTerrainDesc {
    /// World seed.
    pub seed: u64,
    /// Material ids to write.
    pub materials: NovaTerrainMaterials,
}

/// Opaque generator handle. C++ only ever sees a pointer to it.
pub struct NovaTerrainGenerator {
    inner: TerrainGenerator,
}

/// Creates a terrain generator and stores an owning pointer in `*out_generator`.
///
/// Returns `NOVA_STATUS_NULL_POINTER` if `desc` or `out_generator` is null; then nothing is
/// allocated and `*out_generator` is not written.
///
/// # Safety
/// `desc` must be null or point to a valid `NovaTerrainDesc`; `out_generator` must be null or
/// point to writable storage for one pointer.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn nova_terrain_create(
    desc: *const NovaTerrainDesc,
    out_generator: *mut *mut NovaTerrainGenerator,
) -> NovaStatus {
    if desc.is_null() || out_generator.is_null() {
        return NOVA_STATUS_NULL_POINTER;
    }
    // SAFETY: non-null checked; validity is the caller's documented contract.
    let desc = unsafe { *desc };
    let m = desc.materials;
    let generator = Box::new(NovaTerrainGenerator {
        inner: TerrainGenerator::new(TerrainParams {
            seed: desc.seed,
            materials: TerrainMaterials { stone: m.stone, dirt: m.dirt, grass: m.grass, sand: m.sand, snow: m.snow },
        }),
    });
    // SAFETY: non-null checked above.
    unsafe { out_generator.write(Box::into_raw(generator)) };
    NOVA_STATUS_OK
}

/// Destroys a generator created by `nova_terrain_create`. Null is ignored.
///
/// # Safety
/// `generator` must be null or a pointer returned by `nova_terrain_create` that has not been
/// destroyed yet, and no other thread may be using it.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn nova_terrain_destroy(generator: *mut NovaTerrainGenerator) {
    if !generator.is_null() {
        // SAFETY: ownership is transferred back from the caller (see contract above).
        drop(unsafe { Box::from_raw(generator) });
    }
}

/// Writes the terrain surface height (in voxels) of global column (x, z) to `*out_height`:
/// voxels with y < height are solid.
///
/// # Safety
/// `generator` must be null or a live generator; `out_height` must be null or writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn nova_terrain_surface_height(
    generator: *const NovaTerrainGenerator,
    x: i32,
    z: i32,
    out_height: *mut i32,
) -> NovaStatus {
    if generator.is_null() || out_height.is_null() {
        return NOVA_STATUS_NULL_POINTER;
    }
    // SAFETY: non-null checked; liveness is the caller's contract. Shared access is fine: the
    // generator is immutable.
    let height = unsafe { &*generator }.inner.surface_height(x, z);
    // SAFETY: non-null checked above.
    unsafe { out_height.write(height) };
    NOVA_STATUS_OK
}

/// Generates chunk (cx, cy, cz) of size `dims` into `out_materials` (XZY order,
/// `out_len` = dims.x * dims.y * dims.z entries) and writes the solid voxel count to
/// `*out_solid_count` (which may be null if not needed).
///
/// Returns `NOVA_STATUS_INVALID_ARGUMENT` for zero dimensions or a wrong `out_len`, and
/// `NOVA_STATUS_OUT_OF_BOUNDS` if the chunk lies outside the 32-bit voxel coordinate range.
/// Outputs are written only on success.
///
/// # Safety
/// `generator` must be null or a live generator; `out_materials` must be null or point to
/// `out_len` writable `uint16_t`s not accessed by anyone else during the call;
/// `out_solid_count` must be null or writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn nova_terrain_generate_chunk(
    generator: *const NovaTerrainGenerator,
    dims: NovaChunkDims,
    cx: i32,
    cy: i32,
    cz: i32,
    out_materials: *mut u16,
    out_len: usize,
    out_solid_count: *mut u32,
) -> NovaStatus {
    if generator.is_null() || out_materials.is_null() {
        return NOVA_STATUS_NULL_POINTER;
    }
    let Some(dims) = ChunkDims::new(dims.x, dims.y, dims.z) else {
        return NOVA_STATUS_INVALID_ARGUMENT;
    };
    // SAFETY: non-null checked; the buffer length and exclusivity are the caller's contract.
    let out = unsafe { std::slice::from_raw_parts_mut(out_materials, out_len) };
    // SAFETY: as in nova_terrain_surface_height.
    let generator = unsafe { &*generator };
    match generator.inner.generate_chunk(dims, [cx, cy, cz], out) {
        Ok(solid) => {
            if !out_solid_count.is_null() {
                // SAFETY: non-null checked.
                unsafe { out_solid_count.write(solid) };
            }
            NOVA_STATUS_OK
        }
        Err(GenerateError::BufferSizeMismatch) => NOVA_STATUS_INVALID_ARGUMENT,
        Err(GenerateError::CoordinateOverflow) => NOVA_STATUS_OUT_OF_BOUNDS,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn desc() -> NovaTerrainDesc {
        NovaTerrainDesc {
            seed: 99,
            materials: NovaTerrainMaterials { stone: 1, dirt: 2, grass: 3, sand: 4, snow: 5 },
        }
    }

    #[test]
    fn create_generate_destroy() {
        let mut generator: *mut NovaTerrainGenerator = std::ptr::null_mut();
        // SAFETY: valid pointers to locals.
        unsafe {
            assert_eq!(nova_terrain_create(&desc(), &mut generator), NOVA_STATUS_OK);
            assert!(!generator.is_null());

            let mut height = 0;
            assert_eq!(nova_terrain_surface_height(generator, 4, 5, &mut height), NOVA_STATUS_OK);

            let dims = NovaChunkDims { x: 32, y: 32, z: 32 };
            let mut buffer = vec![0u16; 32 * 32 * 32];
            let mut solid = u32::MAX;
            let status = nova_terrain_generate_chunk(
                generator,
                dims,
                0,
                (height - 1).div_euclid(32),
                0,
                buffer.as_mut_ptr(),
                buffer.len(),
                &mut solid,
            );
            assert_eq!(status, NOVA_STATUS_OK);
            assert!(solid > 0 && solid as usize <= buffer.len());

            assert_eq!(
                nova_terrain_generate_chunk(generator, dims, 0, 0, 0, buffer.as_mut_ptr(), 5, &mut solid),
                NOVA_STATUS_INVALID_ARGUMENT
            );
            nova_terrain_destroy(generator);
            nova_terrain_destroy(std::ptr::null_mut()); // ignored
        }
    }

    #[test]
    fn null_arguments_are_rejected() {
        let mut generator: *mut NovaTerrainGenerator = std::ptr::null_mut();
        // SAFETY: null pointers are explicitly allowed by the contracts.
        unsafe {
            assert_eq!(nova_terrain_create(std::ptr::null(), &mut generator), NOVA_STATUS_NULL_POINTER);
            assert!(generator.is_null());
            let mut h = 0;
            assert_eq!(nova_terrain_surface_height(std::ptr::null(), 0, 0, &mut h), NOVA_STATUS_NULL_POINTER);
        }
    }
}
