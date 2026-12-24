//! Voxel data layout and processing for the NOVA Voxel Engine.
//!
//! This crate is pure, safe Rust with no FFI. The C ABI lives in `nova_ffi`, which wraps
//! the types here. Keeping the two apart means everything in this crate is testable with
//! plain `cargo test` and never has to reason about raw pointers.

/// Edge length of one voxel in meters: the engine's fixed default voxel size of 2.5 cm.
///
/// Must equal `nova::voxel::kDefaultVoxelSize` (Engine/Voxel/VoxelConstants.h); the C++ engine
/// verifies this through `nova_voxel_size_meters()` at startup.
pub const VOXEL_SIZE_METERS: f32 = 0.025;

pub mod loads;
pub mod structure;

/// Dimensions of a chunk, in voxels, along each axis.
///
/// Voxels inside a chunk are stored in **XZY order**: X varies fastest, then Z, then Y.
/// One horizontal slice (constant Y) is therefore contiguous in memory, which suits
/// heightmap-driven terrain generation and slice-by-slice greedy meshing.
///
/// `linear = x + size_x * (z + size_z * y)`
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct ChunkDims {
    x: u32,
    y: u32,
    z: u32,
}

impl ChunkDims {
    /// Creates chunk dimensions.
    ///
    /// Returns `None` when any axis is zero or when the total voxel count does not fit in a
    /// `u64`, so every value of this type has a valid, non-overflowing volume.
    pub fn new(x: u32, y: u32, z: u32) -> Option<Self> {
        if x == 0 || y == 0 || z == 0 {
            return None;
        }
        (x as u64).checked_mul(y as u64)?.checked_mul(z as u64)?;
        Some(Self { x, y, z })
    }

    /// Size along X.
    pub fn x(&self) -> u32 {
        self.x
    }

    /// Size along Y.
    pub fn y(&self) -> u32 {
        self.y
    }

    /// Size along Z.
    pub fn z(&self) -> u32 {
        self.z
    }

    /// Total number of voxels in the chunk.
    pub fn volume(&self) -> u64 {
        // Cannot overflow: checked in `new`.
        self.x as u64 * self.y as u64 * self.z as u64
    }

    /// Whether a local voxel coordinate lies inside the chunk.
    pub fn contains(&self, x: u32, y: u32, z: u32) -> bool {
        x < self.x && y < self.y && z < self.z
    }

    /// Linear storage index of a local voxel coordinate, or `None` if it is out of bounds.
    pub fn linear_index(&self, x: u32, y: u32, z: u32) -> Option<u64> {
        if !self.contains(x, y, z) {
            return None;
        }
        let (sx, sz) = (self.x as u64, self.z as u64);
        Some(x as u64 + sx * (z as u64 + sz * y as u64))
    }

    /// Inverse of [`ChunkDims::linear_index`]: returns `(x, y, z)`, or `None` if `index` is
    /// outside the chunk.
    pub fn delinearize(&self, index: u64) -> Option<(u32, u32, u32)> {
        if index >= self.volume() {
            return None;
        }
        let (sx, sz) = (self.x as u64, self.z as u64);
        let x = index % sx;
        let rest = index / sx;
        let z = rest % sz;
        let y = rest / sz;
        // Each component is below its u32 axis size, so the casts are lossless.
        Some((x as u32, y as u32, z as u32))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn rejects_zero_sized_axes() {
        assert!(ChunkDims::new(0, 16, 16).is_none());
        assert!(ChunkDims::new(16, 0, 16).is_none());
        assert!(ChunkDims::new(16, 16, 0).is_none());
    }

    #[test]
    fn rejects_volume_overflow() {
        assert!(ChunkDims::new(u32::MAX, u32::MAX, u32::MAX).is_none());
        // (2^32 - 1)^2 still fits in a u64; doubling it does not.
        assert!(ChunkDims::new(u32::MAX, u32::MAX, 1).is_some());
        assert!(ChunkDims::new(u32::MAX, u32::MAX, 2).is_none());
    }

    #[test]
    fn layout_is_x_then_z_then_y() {
        let d = ChunkDims::new(4, 3, 2).unwrap();
        assert_eq!(d.linear_index(0, 0, 0), Some(0));
        assert_eq!(d.linear_index(1, 0, 0), Some(1));
        assert_eq!(d.linear_index(0, 0, 1), Some(4));
        assert_eq!(d.linear_index(0, 1, 0), Some(8));
        assert_eq!(d.linear_index(3, 2, 1), Some(d.volume() - 1));
    }

    #[test]
    fn out_of_bounds_coordinates_are_rejected() {
        let d = ChunkDims::new(16, 16, 16).unwrap();
        assert_eq!(d.linear_index(16, 0, 0), None);
        assert_eq!(d.linear_index(0, 16, 0), None);
        assert_eq!(d.linear_index(0, 0, 16), None);
        assert_eq!(d.delinearize(d.volume()), None);
    }

    #[test]
    fn linearize_roundtrips_for_cubic_and_non_cubic_chunks() {
        for (sx, sy, sz) in [(16, 16, 16), (32, 8, 5), (1, 7, 3)] {
            let d = ChunkDims::new(sx, sy, sz).unwrap();
            let mut expected = 0u64;
            for y in 0..sy {
                for z in 0..sz {
                    for x in 0..sx {
                        let i = d.linear_index(x, y, z).unwrap();
                        assert_eq!(i, expected, "storage order must be dense and XZY");
                        assert_eq!(d.delinearize(i), Some((x, y, z)));
                        expected += 1;
                    }
                }
            }
            assert_eq!(expected, d.volume());
        }
    }
}
