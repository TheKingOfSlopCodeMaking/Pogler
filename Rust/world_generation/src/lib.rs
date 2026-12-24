//! Deterministic procedural terrain for the NOVA Voxel Engine.
//!
//! Terrain is a heightfield built from layered gradient noise, evaluated per chunk. Everything
//! is a pure function of (seed, coordinates), so chunks can be generated in any order and on
//! any thread: [`TerrainGenerator`] holds only immutable data and is `Send + Sync`.
//!
//! Units: coordinates and heights are in voxels; one voxel is
//! [`voxel_processing::VOXEL_SIZE_METERS`] (2.5 cm).

mod noise;

use voxel_processing::{ChunkDims, VOXEL_SIZE_METERS};

/// Material ids the generator writes. Supplied by the engine, which owns the material table;
/// this crate never hard-codes engine ids. 0 is always air.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct TerrainMaterials {
    /// Deep rock.
    pub stone: u16,
    /// Soil below the surface.
    pub dirt: u16,
    /// Surface layer at mid altitudes.
    pub grass: u16,
    /// Surface and soil at low altitudes.
    pub sand: u16,
    /// Surface layer at high altitudes.
    pub snow: u16,
}

/// Generator configuration.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct TerrainParams {
    /// World seed. The same seed always produces the same terrain.
    pub seed: u64,
    /// Material ids to use.
    pub materials: TerrainMaterials,
}

/// Reasons chunk generation can be rejected.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum GenerateError {
    /// The output buffer length does not equal the chunk volume.
    BufferSizeMismatch,
    /// Chunk coordinates times chunk size overflow the voxel coordinate range.
    CoordinateOverflow,
}

/// Surface heights in voxels are below this many voxels at sand level...
const SAND_BELOW: i32 = 12; // 30 cm
/// ...and snow-capped at or above this one.
const SNOW_FROM: i32 = 110; // 2.75 m
/// Soil depth below the surface voxel.
const DIRT_DEPTH: i32 = 7;

/// Immutable, thread-safe terrain generator.
#[derive(Clone, Debug)]
pub struct TerrainGenerator {
    params: TerrainParams,
}

impl TerrainGenerator {
    /// Creates a generator.
    pub fn new(params: TerrainParams) -> Self {
        Self { params }
    }

    /// The configuration this generator was created with.
    pub fn params(&self) -> &TerrainParams {
        &self.params
    }

    /// Terrain surface height at global voxel column (x, z): voxels with y < height are solid.
    pub fn surface_height(&self, x: i32, z: i32) -> i32 {
        let meters_per_voxel = f64::from(VOXEL_SIZE_METERS);
        let wx = f64::from(x) * meters_per_voxel;
        let wz = f64::from(z) * meters_per_voxel;
        let seed = self.params.seed;

        // Broad landforms (~24 m), hills (~6 m) and fine bumps (~1.5 m), in meters.
        let continental = noise::fbm(seed, wx / 24.0, wz / 24.0, 4);
        let hills = noise::fbm(seed ^ 0x51ED_270B_2726_3C5F, wx / 6.0, wz / 6.0, 4);
        let detail = noise::fbm(seed ^ 0x2545_F491_4F6C_DD1D, wx / 1.5, wz / 1.5, 2);
        let meters = 0.6 + 1.6 * continental + 0.7 * hills + 0.08 * detail;

        (meters / meters_per_voxel).floor() as i32
    }

    fn material_at(&self, y: i32, height: i32) -> u16 {
        let m = &self.params.materials;
        let depth = height - 1 - y; // 0 = surface voxel
        if height < SAND_BELOW {
            return if depth < DIRT_DEPTH + 1 { m.sand } else { m.stone };
        }
        if height >= SNOW_FROM && depth < 2 {
            return m.snow;
        }
        match depth {
            0 => m.grass,
            d if d < DIRT_DEPTH => m.dirt,
            _ => m.stone,
        }
    }

    /// Fills `out` (XZY order, `dims.volume()` entries) with the materials of chunk
    /// `chunk` and returns the number of solid voxels.
    pub fn generate_chunk(&self, dims: ChunkDims, chunk: [i32; 3], out: &mut [u16]) -> Result<u32, GenerateError> {
        if out.len() as u64 != dims.volume() {
            return Err(GenerateError::BufferSizeMismatch);
        }
        let origin = |c: i32, size: u32| -> Result<i32, GenerateError> {
            i32::try_from(i64::from(c) * i64::from(size)).map_err(|_| GenerateError::CoordinateOverflow)
        };
        let (ox, oy, oz) = (origin(chunk[0], dims.x())?, origin(chunk[1], dims.y())?, origin(chunk[2], dims.z())?);
        // The far corner must fit as well.
        origin(chunk[0] + 1, dims.x())?;
        origin(chunk[1] + 1, dims.y())?;
        origin(chunk[2] + 1, dims.z())?;

        let (sx, sy, sz) = (dims.x() as usize, dims.y() as usize, dims.z() as usize);
        let mut heights = vec![0i32; sx * sz];
        for lz in 0..sz {
            for lx in 0..sx {
                heights[lx + lz * sx] = self.surface_height(ox + lx as i32, oz + lz as i32);
            }
        }

        let mut solid = 0u32;
        for ly in 0..sy {
            let y = oy + ly as i32;
            let slice = &mut out[ly * sx * sz..(ly + 1) * sx * sz];
            for (column, value) in slice.iter_mut().enumerate() {
                let height = heights[column];
                *value = if y < height {
                    solid += 1;
                    self.material_at(y, height)
                } else {
                    0
                };
            }
        }
        Ok(solid)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const MATERIALS: TerrainMaterials = TerrainMaterials { stone: 1, dirt: 2, grass: 3, sand: 4, snow: 5 };

    fn generator(seed: u64) -> TerrainGenerator {
        TerrainGenerator::new(TerrainParams { seed, materials: MATERIALS })
    }

    fn dims() -> ChunkDims {
        ChunkDims::new(32, 32, 32).unwrap()
    }

    #[test]
    fn generator_is_send_and_sync() {
        fn assert_send_sync<T: Send + Sync>() {}
        assert_send_sync::<TerrainGenerator>();
    }

    #[test]
    fn heights_are_deterministic_and_seed_dependent() {
        let a = generator(7);
        let b = generator(7);
        let c = generator(8);
        let mut differs = false;
        for i in -50..50 {
            assert_eq!(a.surface_height(i * 37, i * -11), b.surface_height(i * 37, i * -11));
            differs |= a.surface_height(i * 37, i * -11) != c.surface_height(i * 37, i * -11);
        }
        assert!(differs);
    }

    #[test]
    fn heights_stay_in_the_expected_band() {
        let g = generator(1234);
        for i in -2000..2000 {
            let h = g.surface_height(i * 13, i * 7);
            assert!((-200..=300).contains(&h), "height {h} out of range");
        }
    }

    #[test]
    fn chunk_matches_heightfield_and_layering() {
        let g = generator(5);
        let d = dims();
        let mut out = vec![0u16; d.volume() as usize];
        // Pick the chunk containing the surface at column (10, 20).
        let h = g.surface_height(10, 20);
        let cy = (h - 1).div_euclid(32);
        let solid = g.generate_chunk(d, [0, cy, 0], &mut out).unwrap();
        assert!(solid > 0);
        assert_eq!(out.iter().filter(|&&m| m != 0).count() as u32, solid);

        let local_y = (h - 1 - cy * 32) as u32;
        let surface = out[d.linear_index(10, local_y, 20).unwrap() as usize];
        assert!([MATERIALS.grass, MATERIALS.sand, MATERIALS.snow].contains(&surface));
        if local_y + 1 < 32 {
            assert_eq!(out[d.linear_index(10, local_y + 1, 20).unwrap() as usize], 0);
        }
    }

    #[test]
    fn deep_and_high_chunks_are_uniform() {
        let g = generator(5);
        let d = dims();
        let mut out = vec![0u16; d.volume() as usize];
        assert_eq!(g.generate_chunk(d, [3, 40, -2], &mut out).unwrap(), 0);
        assert!(out.iter().all(|&m| m == 0));
        assert_eq!(g.generate_chunk(d, [3, -40, -2], &mut out).unwrap(), d.volume() as u32);
        assert!(out.iter().all(|&m| m == MATERIALS.stone));
    }

    #[test]
    fn rejects_bad_buffers_and_overflowing_coordinates() {
        let g = generator(5);
        let d = dims();
        let mut short = vec![0u16; 10];
        assert_eq!(g.generate_chunk(d, [0, 0, 0], &mut short), Err(GenerateError::BufferSizeMismatch));
        let mut out = vec![0u16; d.volume() as usize];
        assert_eq!(g.generate_chunk(d, [i32::MAX, 0, 0], &mut out), Err(GenerateError::CoordinateOverflow));
    }

    #[test]
    fn every_column_follows_the_global_heightfield() {
        // Columns are a function of global coordinates only, so chunk seams cannot tear.
        let g = generator(77);
        let d = dims();
        let mut out = vec![0u16; d.volume() as usize];
        let chunk = [-3, 0, 2];
        g.generate_chunk(d, chunk, &mut out).unwrap();
        for lz in 0..32u32 {
            for lx in 0..32u32 {
                let h = g.surface_height(chunk[0] * 32 + lx as i32, chunk[2] * 32 + lz as i32);
                for ly in 0..32u32 {
                    let solid = out[d.linear_index(lx, ly, lz).unwrap() as usize] != 0;
                    assert_eq!(solid, (ly as i32) < h, "column ({lx}, {lz}) at y {ly}, height {h}");
                }
            }
        }
    }
}
