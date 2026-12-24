//! Seeded 2D gradient (Perlin-style) noise and fractal Brownian motion.
//!
//! Self-contained so the output is stable across dependency upgrades: a world seed must
//! produce the same terrain forever, or saved worlds would no longer match their seed.

/// Mixes a seed and an integer lattice point into 64 well-distributed bits (SplitMix64 finalizer).
fn hash(seed: u64, x: i64, z: i64) -> u64 {
    let mut h = seed
        ^ (x as u64).wrapping_mul(0x9E37_79B9_7F4A_7C15)
        ^ (z as u64).wrapping_mul(0xC2B2_AE3D_27D4_EB4F);
    h = (h ^ (h >> 30)).wrapping_mul(0xBF58_476D_1CE4_E5B9);
    h = (h ^ (h >> 27)).wrapping_mul(0x94D0_49BB_1331_11EB);
    h ^ (h >> 31)
}

/// Unit gradient vector for a lattice point.
fn gradient(seed: u64, x: i64, z: i64) -> (f64, f64) {
    let angle = (hash(seed, x, z) >> 11) as f64 * (std::f64::consts::TAU / (1u64 << 53) as f64);
    (angle.cos(), angle.sin())
}

/// Quintic fade curve: zero first and second derivatives at 0 and 1 (no grid artifacts).
fn fade(t: f64) -> f64 {
    t * t * t * (t * (t * 6.0 - 15.0) + 10.0)
}

/// Gradient noise at (x, z). Output is roughly in [-0.7, 0.7] and exactly 0 on lattice points.
pub fn perlin(seed: u64, x: f64, z: f64) -> f64 {
    let x0 = x.floor();
    let z0 = z.floor();
    let (ix, iz) = (x0 as i64, z0 as i64);
    let (fx, fz) = (x - x0, z - z0);

    let dot = |cx: i64, cz: i64, dx: f64, dz: f64| {
        let (gx, gz) = gradient(seed, cx, cz);
        gx * dx + gz * dz
    };
    let n00 = dot(ix, iz, fx, fz);
    let n10 = dot(ix + 1, iz, fx - 1.0, fz);
    let n01 = dot(ix, iz + 1, fx, fz - 1.0);
    let n11 = dot(ix + 1, iz + 1, fx - 1.0, fz - 1.0);

    let (u, v) = (fade(fx), fade(fz));
    let nx0 = n00 + u * (n10 - n00);
    let nx1 = n01 + u * (n11 - n01);
    nx0 + v * (nx1 - nx0)
}

/// Fractal Brownian motion: `octaves` layers of noise, each at double frequency and half
/// amplitude. Normalized so the result stays roughly within [-1, 1].
pub fn fbm(seed: u64, x: f64, z: f64, octaves: u32) -> f64 {
    let mut sum = 0.0;
    let mut amplitude = 1.0;
    let mut frequency = 1.0;
    let mut norm = 0.0;
    for octave in 0..octaves {
        let octave_seed = seed.wrapping_add(u64::from(octave).wrapping_mul(0x632B_E59B_D9B4_E019));
        sum += amplitude * perlin(octave_seed, x * frequency, z * frequency);
        norm += amplitude;
        amplitude *= 0.5;
        frequency *= 2.0;
    }
    // Single-octave Perlin peaks near 0.7; scale so the typical range is about [-1, 1].
    sum / norm * 1.4
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn noise_is_zero_on_lattice_points() {
        for (x, z) in [(0.0, 0.0), (3.0, -7.0), (-120.0, 55.0)] {
            assert!(perlin(42, x, z).abs() < 1e-12);
        }
    }

    #[test]
    fn noise_is_deterministic_and_seed_dependent() {
        let a = perlin(1, 10.3, -4.7);
        assert_eq!(a, perlin(1, 10.3, -4.7));
        assert_ne!(a, perlin(2, 10.3, -4.7));
    }

    #[test]
    fn noise_is_continuous() {
        let step = 1e-4;
        let mut previous = perlin(7, 0.0, 0.5);
        let mut x = step;
        while x < 4.0 {
            let current = perlin(7, x, 0.5);
            assert!((current - previous).abs() < 0.01, "jump at x = {x}");
            previous = current;
            x += step;
        }
    }

    #[test]
    fn fbm_stays_in_a_bounded_range() {
        let mut min = f64::MAX;
        let mut max = f64::MIN;
        for i in 0..20_000 {
            let v = fbm(99, i as f64 * 0.173, i as f64 * -0.091, 5);
            min = min.min(v);
            max = max.max(v);
        }
        assert!(min > -1.6 && max < 1.6, "range [{min}, {max}]");
        assert!(max - min > 0.5, "noise should vary");
    }
}
