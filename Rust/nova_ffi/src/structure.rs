//! C ABI for structural analysis (`voxel_processing::structure`). Added in ABI version 4.
//!
//! Ownership: `nova_structure_create` allocates an analyzer on the Rust heap; the caller owns it
//! and releases it with exactly one `nova_structure_destroy`. An analyzer is used by one thread
//! at a time (it may be handed between threads, e.g. to a worker job). `nova_structure_analyze`
//! only *reads* the caller's region memory during the call and keeps no pointer to it; results
//! stay in the analyzer until the next analysis or its destruction.

use std::time::Instant;

use voxel_processing::loads::LoadProperties;
use voxel_processing::structure::{Analyzer, Block, ClusterKind, Damage, Region, RegionError, Settings};

use crate::{NOVA_STATUS_INVALID_ARGUMENT, NOVA_STATUS_NULL_POINTER, NOVA_STATUS_OK, NOVA_STATUS_OUT_OF_BOUNDS, NovaStatus};

/// Region snapshot. Mirrors `NovaStructureRegion` in `nova_ffi.h`.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct NovaStructureRegion {
    /// World voxel coordinate of block (0,0,0)'s minimum corner.
    pub origin: [i32; 3],
    /// Region size in blocks.
    pub blocks: [u32; 3],
    /// Voxels per block edge: a power of two, 1..=256.
    pub block_edge: u32,
    /// Per block (X fastest, then Z, then Y): the class of a uniform block. Ignored where
    /// `block_data[i]` is non-null.
    pub block_uniform: *const u8,
    /// Per block: `block_edge^3` classes in XZY order, or null for a uniform block.
    pub block_data: *const *const u8,
    /// Face bits (+x, -x, +y, -y, +z, -z): outside the region is open air through these faces.
    pub open_faces: u8,
}

/// Analysis settings. Mirrors `NovaStructureSettings`.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct NovaStructureSettings {
    /// World voxel y below which everything is ground.
    pub ground_y: i32,
    /// Connected components larger than this are anchored.
    pub max_cluster_voxels: u64,
    /// Of a larger structure only this much around the damage is analysed.
    pub max_structure_voxels: u64,
    /// 256 entries: span limit (voxels) per class.
    pub class_max_span: *const u16,
    /// 256 entries: kg/m^3 per class; null (here or in `class_strength`) skips the load check.
    pub class_density: *const f32,
    /// 256 entries: stress in Pa at which a class breaks.
    pub class_strength: *const f32,
    /// Voxel edge length in meters (used by the load check only; must be positive then).
    pub voxel_size: f32,
}

/// A damaged spot. Mirrors `NovaStructureDamage`.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct NovaStructureDamage {
    /// Center in world voxel space.
    pub center: [f64; 3],
    /// Radius in voxels.
    pub radius: f64,
}

/// One result cluster. Mirrors `NovaStructureCluster`.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct NovaStructureCluster {
    /// Bounding box minimum, world voxel coordinates.
    pub min: [i32; 3],
    /// Bounding box size.
    pub size: [u32; 3],
    /// Number of voxels.
    pub voxel_count: u64,
    /// 0 = detached (cut loose), 1 = overstressed (reaches too far), 2 = overloaded (too heavy for
    /// what was left under it), 3 = crushed (thin layer under an overloaded part).
    pub kind: u32,
}

/// Counters of the last analysis. Mirrors `NovaStructureStats`.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct NovaStructureStats {
    /// Seeds (exposed solid voxels near the damage).
    pub seeds: u64,
    /// Voxels visited by the connectivity search.
    pub connectivity_voxels: u64,
    /// Voxels of the stress-analysed structure.
    pub structure_voxels: u64,
    /// Wall-clock time of the analysis.
    pub microseconds: u64,
}

/// Opaque analyzer handle.
pub struct NovaStructureAnalyzer {
    inner: Analyzer,
    last_stats: NovaStructureStats,
}

/// Creates an analyzer and stores an owning pointer in `*out_analyzer`.
///
/// # Safety
/// `out_analyzer` must be null or point to writable storage for one pointer.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn nova_structure_create(out_analyzer: *mut *mut NovaStructureAnalyzer) -> NovaStatus {
    if out_analyzer.is_null() {
        return NOVA_STATUS_NULL_POINTER;
    }
    let analyzer = Box::new(NovaStructureAnalyzer { inner: Analyzer::new(), last_stats: NovaStructureStats::default() });
    // SAFETY: non-null checked above.
    unsafe { out_analyzer.write(Box::into_raw(analyzer)) };
    NOVA_STATUS_OK
}

/// Destroys an analyzer. Null is ignored.
///
/// # Safety
/// `analyzer` must be null or a live pointer from `nova_structure_create`, not used elsewhere.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn nova_structure_destroy(analyzer: *mut NovaStructureAnalyzer) {
    if !analyzer.is_null() {
        // SAFETY: ownership returns to Rust (contract above).
        drop(unsafe { Box::from_raw(analyzer) });
    }
}

/// Analyses the region for parts that fall after damage at `damage[0..damage_count]`.
///
/// Returns `NOVA_STATUS_NULL_POINTER` for a null required pointer, `NOVA_STATUS_INVALID_ARGUMENT`
/// for a malformed region (zero sizes, absurd dimensions). On any error the previous results are
/// cleared. `out_stats` may be null.
///
/// # Safety
/// * `analyzer` must be a live analyzer used by no other thread during the call.
/// * `region.block_uniform` must point to `blocks.x*blocks.y*blocks.z` bytes and
///   `region.block_data` to as many pointers, each null or pointing to `block_edge^3` bytes.
/// * `settings.class_max_span` must point to 256 `u16`; `class_density` and `class_strength` must
///   each be null or point to 256 `f32`.
/// * `damage` must point to `damage_count` entries (may be null if `damage_count` is 0).
/// * All of it stays valid and unmodified for the duration of the call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn nova_structure_analyze(
    analyzer: *mut NovaStructureAnalyzer,
    region: *const NovaStructureRegion,
    settings: *const NovaStructureSettings,
    damage: *const NovaStructureDamage,
    damage_count: usize,
    out_stats: *mut NovaStructureStats,
) -> NovaStatus {
    if analyzer.is_null() || region.is_null() || settings.is_null() || (damage.is_null() && damage_count > 0) {
        return NOVA_STATUS_NULL_POINTER;
    }
    // SAFETY: non-null checked; exclusivity and validity are the caller's contract.
    let analyzer = unsafe { &mut *analyzer };
    let (region_desc, settings_desc) = unsafe { (*region, *settings) };
    if region_desc.block_uniform.is_null() || region_desc.block_data.is_null() || settings_desc.class_max_span.is_null()
    {
        return NOVA_STATUS_NULL_POINTER;
    }
    let count = region_desc.blocks.iter().try_fold(1usize, |acc, &b| acc.checked_mul(b as usize));
    let Some(count) = count.filter(|&c| c > 0 && c <= 1 << 20) else {
        return NOVA_STATUS_INVALID_ARGUMENT;
    };
    if !region_desc.block_edge.is_power_of_two() || region_desc.block_edge > 256 {
        return NOVA_STATUS_INVALID_ARGUMENT;
    }
    let volume = (region_desc.block_edge as usize).pow(3);

    // SAFETY: lengths documented in the contract above.
    let uniform = unsafe { std::slice::from_raw_parts(region_desc.block_uniform, count) };
    let data_ptrs = unsafe { std::slice::from_raw_parts(region_desc.block_data, count) };
    let blocks: Vec<Block<'_>> = (0..count)
        .map(|i| {
            if data_ptrs[i].is_null() {
                Block::Uniform(uniform[i])
            } else {
                // SAFETY: each non-null block pointer covers `volume` bytes (contract).
                Block::Dense(unsafe { std::slice::from_raw_parts(data_ptrs[i], volume) })
            }
        })
        .collect();
    let region = match Region::new(
        region_desc.origin,
        region_desc.blocks,
        region_desc.block_edge,
        blocks,
        region_desc.open_faces,
    ) {
        Ok(r) => r,
        Err(RegionError::InvalidSize | RegionError::WrongBlockCount | RegionError::WrongBlockLength) => {
            return NOVA_STATUS_INVALID_ARGUMENT;
        }
    };

    let mut max_span = [0u16; 256];
    // SAFETY: 256 entries (contract).
    max_span.copy_from_slice(unsafe { std::slice::from_raw_parts(settings_desc.class_max_span, 256) });
    let loads = if settings_desc.class_density.is_null() || settings_desc.class_strength.is_null() {
        None
    } else {
        if !(settings_desc.voxel_size > 0.0 && settings_desc.voxel_size.is_finite()) {
            return NOVA_STATUS_INVALID_ARGUMENT;
        }
        let mut density = [0f32; 256];
        let mut strength = [0f32; 256];
        // SAFETY: 256 entries each (contract).
        unsafe {
            density.copy_from_slice(std::slice::from_raw_parts(settings_desc.class_density, 256));
            strength.copy_from_slice(std::slice::from_raw_parts(settings_desc.class_strength, 256));
        }
        Some(Box::new(LoadProperties { voxel_size: settings_desc.voxel_size as f64, density, strength }))
    };
    let settings = Settings {
        ground_y: settings_desc.ground_y,
        max_cluster_voxels: settings_desc.max_cluster_voxels,
        max_structure_voxels: settings_desc.max_structure_voxels,
        max_span,
        loads,
    };
    let damage: Vec<Damage> = if damage_count == 0 {
        Vec::new()
    } else {
        // SAFETY: `damage_count` entries (contract).
        unsafe { std::slice::from_raw_parts(damage, damage_count) }
            .iter()
            .map(|d| Damage { center: d.center, radius: d.radius })
            .collect()
    };

    let start = Instant::now();
    analyzer.inner.analyze(&region, &settings, &damage);
    let stats = analyzer.inner.stats();
    analyzer.last_stats = NovaStructureStats {
        seeds: stats.seeds,
        connectivity_voxels: stats.connectivity_voxels,
        structure_voxels: stats.structure_voxels,
        microseconds: start.elapsed().as_micros() as u64,
    };
    if !out_stats.is_null() {
        // SAFETY: non-null; the caller provides writable storage.
        unsafe { out_stats.write(analyzer.last_stats) };
    }
    NOVA_STATUS_OK
}

/// Number of clusters found by the last analysis (0 for a null analyzer).
///
/// # Safety
/// `analyzer` must be null or a live analyzer not being modified concurrently.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn nova_structure_cluster_count(analyzer: *const NovaStructureAnalyzer) -> usize {
    if analyzer.is_null() {
        return 0;
    }
    // SAFETY: see contract.
    unsafe { &*analyzer }.inner.clusters().len()
}

/// Writes cluster `index`'s description to `*out_cluster`.
///
/// # Safety
/// `analyzer` as for `nova_structure_cluster_count`; `out_cluster` null or writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn nova_structure_cluster(
    analyzer: *const NovaStructureAnalyzer,
    index: usize,
    out_cluster: *mut NovaStructureCluster,
) -> NovaStatus {
    if analyzer.is_null() || out_cluster.is_null() {
        return NOVA_STATUS_NULL_POINTER;
    }
    // SAFETY: see contract.
    let Some(c) = unsafe { &*analyzer }.inner.clusters().get(index) else {
        return NOVA_STATUS_OUT_OF_BOUNDS;
    };
    let result = NovaStructureCluster {
        min: c.min,
        size: c.size,
        voxel_count: c.voxels.len() as u64,
        kind: match c.kind {
            ClusterKind::Detached => 0,
            ClusterKind::Overstressed => 1,
            ClusterKind::Overloaded => 2,
            ClusterKind::Crushed => 3,
        },
    };
    // SAFETY: non-null checked.
    unsafe { out_cluster.write(result) };
    NOVA_STATUS_OK
}

/// Copies cluster `index`'s voxels (world coordinates, x y z triplets) into `out_xyz`, which
/// must hold exactly `3 * voxel_count` values (`len`). Returns `NOVA_STATUS_INVALID_ARGUMENT`
/// for a wrong `len`.
///
/// # Safety
/// `analyzer` as above; `out_xyz` must point to `len` writable `i32`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn nova_structure_cluster_voxels(
    analyzer: *const NovaStructureAnalyzer,
    index: usize,
    out_xyz: *mut i32,
    len: usize,
) -> NovaStatus {
    if analyzer.is_null() || out_xyz.is_null() {
        return NOVA_STATUS_NULL_POINTER;
    }
    // SAFETY: see contract.
    let Some(c) = unsafe { &*analyzer }.inner.clusters().get(index) else {
        return NOVA_STATUS_OUT_OF_BOUNDS;
    };
    if len != c.voxels.len() * 3 {
        return NOVA_STATUS_INVALID_ARGUMENT;
    }
    // SAFETY: `len` writable i32 (contract), checked equal to the data length.
    let out = unsafe { std::slice::from_raw_parts_mut(out_xyz, len) };
    for (dst, v) in out.chunks_exact_mut(3).zip(&c.voxels) {
        dst.copy_from_slice(v);
    }
    NOVA_STATUS_OK
}


#[cfg(test)]
mod tests {
    use super::*;

    fn spans() -> [u16; 256] {
        let mut s = [0u16; 256];
        s[2] = 40;
        s
    }

    #[test]
    fn null_and_invalid_arguments_are_rejected() {
        let mut analyzer: *mut NovaStructureAnalyzer = std::ptr::null_mut();
        // SAFETY: valid out pointer; every pointer below is valid or deliberately null.
        unsafe {
            assert_eq!(nova_structure_create(&mut analyzer), NOVA_STATUS_OK);
            let uniform = [0u8; 1];
            let data = [std::ptr::null::<u8>(); 1];
            let span = spans();
            let mut region = NovaStructureRegion {
                origin: [0; 3],
                blocks: [1, 1, 1],
                block_edge: 16,
                block_uniform: uniform.as_ptr(),
                block_data: data.as_ptr(),
                open_faces: 0x3F,
            };
            let settings =
                NovaStructureSettings {
                ground_y: 0,
                max_cluster_voxels: 1000,
                max_structure_voxels: 1000,
                class_max_span: span.as_ptr(),
                class_density: std::ptr::null(),
                class_strength: std::ptr::null(),
                voxel_size: 0.0,
            };
            assert_eq!(
                nova_structure_analyze(analyzer, &region, &settings, std::ptr::null(), 1, std::ptr::null_mut()),
                NOVA_STATUS_NULL_POINTER
            );
            assert_eq!(
                nova_structure_analyze(analyzer, &region, &settings, std::ptr::null(), 0, std::ptr::null_mut()),
                NOVA_STATUS_OK
            );
            region.blocks = [0, 1, 1];
            assert_eq!(
                nova_structure_analyze(analyzer, &region, &settings, std::ptr::null(), 0, std::ptr::null_mut()),
                NOVA_STATUS_INVALID_ARGUMENT
            );
            let mut cluster = NovaStructureCluster::default();
            assert_eq!(nova_structure_cluster(analyzer, 0, &mut cluster), NOVA_STATUS_OUT_OF_BOUNDS);
            assert_eq!(nova_structure_cluster_count(std::ptr::null()), 0);
            nova_structure_destroy(analyzer);
            nova_structure_destroy(std::ptr::null_mut());
        }
    }

    #[test]
    fn floating_block_is_found_through_the_c_abi() {
        // One 16^3 block: a 2x2x2 brick cube floating in air, all faces open.
        let mut classes = vec![0u8; 16 * 16 * 16];
        for y in 6..8 {
            for z in 6..8 {
                for x in 6..8 {
                    classes[x + 16 * (z + 16 * y)] = 2;
                }
            }
        }
        let uniform = [0u8; 1];
        let data = [classes.as_ptr()];
        let span = spans();
        let region = NovaStructureRegion {
            origin: [100, 200, 300],
            blocks: [1, 1, 1],
            block_edge: 16,
            block_uniform: uniform.as_ptr(),
            block_data: data.as_ptr(),
            open_faces: 0x3F,
        };
        let settings =
            NovaStructureSettings {
                ground_y: -1000,
                max_cluster_voxels: 1000,
                max_structure_voxels: 1000,
                class_max_span: span.as_ptr(),
                class_density: std::ptr::null(),
                class_strength: std::ptr::null(),
                voxel_size: 0.0,
            };
        let damage = NovaStructureDamage { center: [107.0, 207.0, 307.0], radius: 4.0 };
        let mut analyzer: *mut NovaStructureAnalyzer = std::ptr::null_mut();
        let mut stats = NovaStructureStats::default();
        // SAFETY: all pointers valid for the documented lengths.
        unsafe {
            assert_eq!(nova_structure_create(&mut analyzer), NOVA_STATUS_OK);
            assert_eq!(nova_structure_analyze(analyzer, &region, &settings, &damage, 1, &mut stats), NOVA_STATUS_OK);
            assert_eq!(stats.seeds, 8);
            assert_eq!(nova_structure_cluster_count(analyzer), 1);
            let mut cluster = NovaStructureCluster::default();
            assert_eq!(nova_structure_cluster(analyzer, 0, &mut cluster), NOVA_STATUS_OK);
            assert_eq!(cluster.min, [106, 206, 306]);
            assert_eq!(cluster.size, [2, 2, 2]);
            assert_eq!(cluster.kind, 0);
            let mut xyz = vec![0i32; 24];
            assert_eq!(nova_structure_cluster_voxels(analyzer, 0, xyz.as_mut_ptr(), 23), NOVA_STATUS_INVALID_ARGUMENT);
            assert_eq!(nova_structure_cluster_voxels(analyzer, 0, xyz.as_mut_ptr(), 24), NOVA_STATUS_OK);
            assert!(xyz.chunks(3).all(|v| (106..108).contains(&v[0]) && (206..208).contains(&v[1])));
            nova_structure_destroy(analyzer);
        }
    }
}
