//! The voxel grid under construction: shapes, block patterns, and filling one with the other.
//!
//! A voxel belongs to a shape if its centre is inside. Shapes are defined in their own space and
//! placed by any number of transforms (repeats, mirrors, rotations).

use std::f64::consts::TAU;

/// 3 x 4 affine transform: `m * p + t`.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Transform {
    /// Rows of the linear part.
    pub m: [[f64; 3]; 3],
    /// Translation.
    pub t: [f64; 3],
}

impl Transform {
    /// Does nothing.
    pub const IDENTITY: Self = Self { m: [[1.0, 0.0, 0.0], [0.0, 1.0, 0.0], [0.0, 0.0, 1.0]], t: [0.0; 3] };

    /// Moves.
    #[must_use]
    pub fn translation(t: [f64; 3]) -> Self {
        Self { t, ..Self::IDENTITY }
    }
    /// Scales each axis around the origin.
    #[must_use]
    pub fn scale(s: [f64; 3]) -> Self {
        Self { m: [[s[0], 0.0, 0.0], [0.0, s[1], 0.0], [0.0, 0.0, s[2]]], t: [0.0; 3] }
    }
    /// Rotates around an axis (0 = x, 1 = y, 2 = z) through the origin. Quarter turns are exact.
    #[must_use]
    pub fn rotation(axis: usize, degrees: f64) -> Self {
        let clean = |v: f64| if (v - v.round()).abs() < 1e-12 { v.round() } else { v };
        let (s, c) = (clean(degrees.to_radians().sin()), clean(degrees.to_radians().cos()));
        let (a, b) = ((axis + 1) % 3, (axis + 2) % 3);
        let mut m = Self::IDENTITY.m;
        m[a][a] = c;
        m[a][b] = -s;
        m[b][a] = s;
        m[b][b] = c;
        Self { m, t: [0.0; 3] }
    }
    /// Applies the transform to a point.
    #[must_use]
    pub fn apply(&self, p: [f64; 3]) -> [f64; 3] {
        std::array::from_fn(|i| self.m[i][0] * p[0] + self.m[i][1] * p[1] + self.m[i][2] * p[2] + self.t[i])
    }
    /// `self * inner`: `inner` first.
    #[must_use]
    pub fn then_inner(&self, inner: &Self) -> Self {
        let m = std::array::from_fn(|i| {
            std::array::from_fn(|j| (0..3).map(|k| self.m[i][k] * inner.m[k][j]).sum())
        });
        Self { m, t: self.apply(inner.t) }
    }
    /// The inverse, or `None` if the transform flattens space.
    #[must_use]
    pub fn inverse(&self) -> Option<Self> {
        let m = &self.m;
        let cof = |r: usize, c: usize| {
            let (r1, r2, c1, c2) = ((r + 1) % 3, (r + 2) % 3, (c + 1) % 3, (c + 2) % 3);
            m[r1][c1] * m[r2][c2] - m[r1][c2] * m[r2][c1]
        };
        let det = (0..3).map(|c| m[0][c] * cof(0, c)).sum::<f64>();
        if det.abs() < 1e-9 {
            return None;
        }
        let inv: [[f64; 3]; 3] = std::array::from_fn(|i| std::array::from_fn(|j| cof(j, i) / det));
        let linear = Self { m: inv, t: [0.0; 3] };
        let t = linear.apply(self.t).map(|v| -v);
        Some(Self { m: inv, t })
    }
}

/// Height of a pointed arch of half width `half` above its spring line, at distance `a` from the
/// middle. `k` = arc radius / width: 0.5 is a round arch, 1 an equilateral pointed one.
fn arch_height(half: f64, k: f64, a: f64) -> f64 {
    let r = 2.0 * half * k.max(0.5);
    let x = a + r - half;
    if a > half { -1.0 } else { (r * r - x * x).max(0.0).sqrt() }
}

/// A solid in its own space.
#[derive(Clone, Debug)]
pub enum Shape {
    /// Box from the origin.
    Box([f64; 3]),
    /// Ellipsoid around the origin.
    Ellipsoid([f64; 3]),
    /// Solid of revolution around y: (radius, height) points, rising.
    Lathe {
        /// Outline.
        profile: Vec<(f64, f64)>,
        /// Polygonal cross-section with this many sides (0 = round).
        sides: u32,
        /// Number of vertical grooves (0 = none).
        flutes: u32,
        /// Depth of the grooves.
        depth: f64,
        /// Hollow: wall thickness (0 = solid).
        wall: f64,
    },
    /// Capsule-like rod between two points, tapering from the first to the second radius.
    Rod([f64; 3], [f64; 3], f64, f64),
    /// Pointed or round arch opening in the xy plane (bottom centre at the origin), deep along z.
    Arch {
        /// Half of the opening's width.
        half: f64,
        /// Height at which the curve starts.
        spring: f64,
        /// Depth.
        depth: f64,
        /// Pointedness, see `arch_height`.
        k: f64,
        /// 0 = the opening itself, else a frame of this thickness around it.
        frame: f64,
        /// Length of the frame's stones along the curve.
        stone: f64,
    },
    /// Annulus in the xy plane around the origin, deep along z.
    Ring {
        /// Outer radius.
        outer: f64,
        /// Inner radius (0 = disc).
        inner: f64,
        /// Depth.
        depth: f64,
        /// Number of stones around (0 = one).
        stones: f64,
    },
    /// Polygon in the xy plane, deep along z.
    Prism(Vec<(f64, f64)>, f64),
    /// Shell of a groin vault over the box (w, d), rising to `rise`.
    Vault {
        /// Span along x.
        w: f64,
        /// Span along z.
        d: f64,
        /// Height of the crown above the spring line.
        rise: f64,
        /// Shell thickness.
        shell: f64,
        /// Pointedness.
        k: f64,
        /// Barrel along z only (no cross vault).
        barrel: bool,
    },
    /// Letters, `scale` voxels per pixel, deep along z.
    Text(Vec<char>, f64, f64),
    /// Irregular ellipsoid with holes (foliage, rocks).
    Blob {
        /// Radii.
        r: [f64; 3],
        /// Bumpiness 0..1.
        rough: f64,
        /// Share of voxels left out near the surface 0..1.
        holes: f64,
        /// Random seed.
        seed: u32,
    },
    /// Rolling ground: box (w, d) with a noisy top between 0 and h.
    Hills([f64; 3], f64, u32),
}

/// Hash of integer coordinates to [0, 1).
#[must_use]
pub fn hash(x: i64, y: i64, z: i64, seed: u32) -> f64 {
    let mut h = (x as u64).wrapping_mul(0x9E37_79B9_7F4A_7C15)
        ^ (y as u64).wrapping_mul(0xC2B2_AE3D_27D4_EB4F)
        ^ (z as u64).wrapping_mul(0x1656_67B1_9E37_79F9)
        ^ u64::from(seed).wrapping_mul(0x2545_F491_4F6C_DD1D);
    h = (h ^ (h >> 31)).wrapping_mul(0xBF58_476D_1CE4_E5B9);
    h = (h ^ (h >> 29)).wrapping_mul(0x94D0_49BB_1331_11EB);
    ((h ^ (h >> 32)) >> 11) as f64 / (1u64 << 53) as f64
}

/// Smooth 3D noise in [0, 1).
#[must_use]
pub fn noise(p: [f64; 3], seed: u32) -> f64 {
    let base = p.map(f64::floor);
    let f: [f64; 3] = std::array::from_fn(|i| {
        let t = p[i] - base[i];
        t * t * (3.0 - 2.0 * t)
    });
    let mut sum = 0.0;
    for c in 0..8u8 {
        let mut w = 1.0;
        let mut q = [0i64; 3];
        for i in 0..3 {
            let up = c >> i & 1 == 1;
            w *= if up { f[i] } else { 1.0 - f[i] };
            q[i] = base[i] as i64 + i64::from(up);
        }
        sum += w * hash(q[0], q[1], q[2], seed);
    }
    sum
}

impl Shape {
    /// Bounds in the shape's own space.
    fn bounds(&self) -> ([f64; 3], [f64; 3]) {
        match self {
            Self::Box(s) => ([0.0; 3], *s),
            Self::Ellipsoid(r) => (r.map(|v| -v), *r),
            Self::Lathe { profile, sides, .. } => {
                let grow = if *sides > 2 { 1.0 / (TAU / 2.0 / f64::from(*sides)).cos() } else { 1.0 };
                let r = profile.iter().fold(0.0f64, |m, p| m.max(p.0)) * grow;
                let (lo, hi) = (profile[0].1, profile[profile.len() - 1].1);
                ([-r, lo, -r], [r, hi, r])
            }
            Self::Rod(a, b, r0, r1) => {
                let r = r0.max(*r1);
                (std::array::from_fn(|i| a[i].min(b[i]) - r), std::array::from_fn(|i| a[i].max(b[i]) + r))
            }
            Self::Arch { half, spring, depth, k, frame, .. } => {
                let w = half + frame;
                let apex = spring + arch_height(*half, *k, 0.0) + frame * 2.0;
                ([-w, 0.0, 0.0], [w, apex, *depth])
            }
            Self::Ring { outer, depth, .. } => ([-outer, -outer, 0.0], [*outer, *outer, *depth]),
            Self::Prism(points, depth) => {
                let (mut lo, mut hi) = ([f64::MAX, f64::MAX, 0.0], [f64::MIN, f64::MIN, *depth]);
                for p in points {
                    lo = [lo[0].min(p.0), lo[1].min(p.1), 0.0];
                    hi = [hi[0].max(p.0), hi[1].max(p.1), *depth];
                }
                (lo, hi)
            }
            Self::Vault { w, d, rise, shell, .. } => ([0.0; 3], [*w, rise + shell * 3.0, *d]),
            Self::Text(chars, scale, depth) => {
                ([0.0; 3], [(chars.len() as f64 * 6.0 - 1.0).max(0.0) * scale, 7.0 * scale, *depth])
            }
            Self::Blob { r, rough, .. } => (r.map(|v| -v * (1.0 + rough)), r.map(|v| v * (1.0 + rough))),
            Self::Hills(s, ..) => ([0.0; 3], *s),
        }
    }

    /// `None` = outside; `Some(stone)` = inside, with the number of the stone for shapes that are
    /// built of their own stones (arch frames, rings), else 0.
    fn test(&self, p: [f64; 3]) -> Option<u32> {
        let [x, y, z] = p;
        let inside = match self {
            Self::Box(s) => (0..3).all(|i| p[i] >= 0.0 && p[i] < s[i]),
            Self::Ellipsoid(r) => (0..3).map(|i| (p[i] / r[i]).powi(2)).sum::<f64>() <= 1.0,
            Self::Lathe { profile, sides, flutes, depth, wall } => {
                let i = profile.partition_point(|q| q.1 <= y);
                if i == 0 || i == profile.len() {
                    return None;
                }
                let (a, b) = (profile[i - 1], profile[i]);
                let mut limit = a.0 + (b.0 - a.0) * (y - a.1) / (b.1 - a.1);
                let mut rho = x.hypot(z);
                if *sides > 2 || *flutes > 0 {
                    let angle = z.atan2(x);
                    if *sides > 2 {
                        let sector = TAU / f64::from(*sides);
                        rho *= ((angle.rem_euclid(sector)) - sector / 2.0).cos();
                    }
                    if *flutes > 0 {
                        limit -= depth * (0.5 + 0.5 * (angle * f64::from(*flutes)).cos());
                    }
                }
                rho <= limit && (*wall <= 0.0 || rho > limit - wall)
            }
            Self::Rod(a, b, r0, r1) => {
                let d: [f64; 3] = std::array::from_fn(|i| b[i] - a[i]);
                let v: [f64; 3] = std::array::from_fn(|i| p[i] - a[i]);
                let dd = d.iter().map(|c| c * c).sum::<f64>();
                let t = if dd > 0.0 { ((0..3).map(|i| v[i] * d[i]).sum::<f64>() / dd).clamp(0.0, 1.0) } else { 0.0 };
                let r = r0 + (r1 - r0) * t;
                (0..3).map(|i| (v[i] - d[i] * t).powi(2)).sum::<f64>() <= r * r
            }
            Self::Arch { half, spring, depth, k, frame, stone } => {
                if y < 0.0 || z < 0.0 || z >= *depth {
                    return None;
                }
                let a = x.abs();
                // Distance outside the opening: negative inside.
                let radius = 2.0 * half * k.max(0.5);
                let from_center = (a + radius - half).hypot((y - spring).max(0.0));
                let outside = if y <= *spring { a - half } else { from_center - radius };
                if *frame <= 0.0 {
                    return (outside <= 0.0).then_some(0);
                }
                if outside <= 0.0 || outside > *frame {
                    return None;
                }
                let side = if x < 0.0 { 7919 } else { 0 };
                let along = if y <= *spring {
                    y
                } else {
                    spring + radius * ((y - spring) / from_center).clamp(0.0, 1.0).asin()
                };
                return Some(1 + side + (along / stone.max(1.0)) as u32);
            }
            Self::Ring { outer, inner, depth, stones } => {
                let rho = x.hypot(y);
                if z < 0.0 || z >= *depth || rho > *outer || rho < *inner {
                    return None;
                }
                let turn = (y.atan2(x) / TAU).rem_euclid(1.0);
                return Some(if *stones > 0.0 { 1 + (turn * stones) as u32 } else { 0 });
            }
            Self::Prism(points, depth) => {
                let mut odd = false;
                let mut j = points.len() - 1;
                for i in 0..points.len() {
                    let ((xi, yi), (xj, yj)) = (points[i], points[j]);
                    if (yi > y) != (yj > y) && x < (xj - xi) * (y - yi) / (yj - yi) + xi {
                        odd = !odd;
                    }
                    j = i;
                }
                odd && z >= 0.0 && z < *depth
            }
            Self::Vault { w, d, rise, shell, k, barrel } => {
                if x < 0.0 || x >= *w || z < 0.0 || z >= *d {
                    return None;
                }
                let profile = |half: f64, a: f64| {
                    rise * arch_height(half, *k, a.min(half)) / arch_height(half, *k, 0.0)
                };
                let ceiling = |x: f64, z: f64| {
                    let hx = profile(w / 2.0, (x - w / 2.0).abs());
                    if *barrel { hx } else { hx.max(profile(d / 2.0, (z - d / 2.0).abs())) }
                };
                let c = ceiling(x, z);
                // Steep parts need a taller cut to stay as thick (and closed).
                let slope = (ceiling(x - 0.5, z) - ceiling(x + 0.5, z)).hypot(ceiling(x, z - 0.5) - ceiling(x, z + 0.5));
                y >= c && y < c + shell * (1.0 + slope * slope).sqrt().min(6.0)
            }
            Self::Text(chars, scale, depth) => {
                let (col, row) = ((x / scale).floor(), 6.0 - (y / scale).floor());
                if col < 0.0 || !(0.0..7.0).contains(&row) || z < 0.0 || z >= *depth {
                    return None;
                }
                let (letter, pixel) = (col as usize / 6, col as usize % 6);
                pixel < 5 && chars.get(letter).is_some_and(|&c| crate::font::glyph(c)[row as usize] >> (4 - pixel) & 1 == 1)
            }
            Self::Blob { r, rough, holes, seed } => {
                let q: [f64; 3] = std::array::from_fn(|i| p[i] / r[i]);
                let rho = q.iter().map(|c| c * c).sum::<f64>().sqrt();
                let bump = noise(p.map(|c| c / 5.0), *seed) * 0.6 + noise(p.map(|c| c / 2.3), *seed ^ 77) * 0.4;
                let limit = 1.0 + rough * (bump * 2.0 - 1.0);
                rho <= limit
                    && (rho < limit * 0.6
                        || hash(x.floor() as i64, y.floor() as i64, z.floor() as i64, *seed ^ 991) >= *holes)
            }
            Self::Hills(s, scale, seed) => {
                let n = noise([x / scale, 0.5, z / scale], *seed) * 0.65
                    + noise([x / scale * 2.3, 3.5, z / scale * 2.3], *seed) * 0.35;
                x >= 0.0 && x < s[0] && z >= 0.0 && z < s[2] && y >= 0.0 && y < (n * s[1]).max(1.0)
            }
        };
        inside.then_some(0)
    }
}

/// How the voxels of a shape are coloured. Values are palette indices + 1 (0 = empty).
#[derive(Clone, Debug)]
pub enum Brush {
    /// Removes voxels.
    Air,
    /// One material: a random one of `count` neighbouring shades per voxel.
    Material {
        /// First shade.
        first: u8,
        /// Number of shades.
        count: u8,
    },
    /// Stones or planks: one shade per block, rows offset, optional joints.
    Blocks {
        /// Block colour.
        of: Box<Brush>,
        /// Block size; 0 = endless along that axis (for a wall facing it, so that its whole
        /// surface does not land in a joint).
        size: [f64; 3],
        /// Joint colour, one voxel wide.
        joint: Option<Box<Brush>>,
        /// Shift of every second row, as a share of the block.
        offset: f64,
    },
    /// Alternating blocks.
    Checker(Box<Brush>, Box<Brush>, [f64; 3]),
    /// Patches of the second in the first: share, patch size (0 = single voxels).
    Mix(Box<Brush>, Box<Brush>, f64, f64),
    /// Horizontal layers with their heights, repeating.
    Layers(Vec<(Brush, f64)>),
    /// The first with thin wavy lines of the second (marble): distance between lines.
    Veins(Box<Brush>, Box<Brush>, f64),
}

impl Brush {
    /// The voxel value at a position. `stone` replaces the block number where it is not 0.
    fn at(&self, v: [i64; 3], stone: u32) -> u8 {
        let block = |size: &[f64; 3], offset: f64| -> ([i64; 3], bool) {
            let row = if size[1] > 0.0 { (v[1] as f64 / size[1]).floor() } else { 0.0 };
            let shift = if row.rem_euclid(2.0) == 1.0 { offset } else { 0.0 };
            let along = |i: usize, shift: f64| if size[i] > 0.0 { v[i] as f64 / size[i] + shift } else { 0.5 };
            let at = [along(0, shift), along(1, 0.0), along(2, shift)];
            let id = at.map(|c| c.floor() as i64);
            let edge = (0..3).any(|i| size[i] >= 3.0 && (at[i] - at[i].floor()) * size[i] < 1.0 - 1e-9);
            (id, edge)
        };
        match self {
            Self::Air => 0,
            Self::Material { first, count } => first + (hash(v[0], v[1], v[2], 11) * f64::from(*count)) as u8,
            Self::Blocks { of, size, joint, offset } => {
                let (mut id, edge) = block(size, *offset);
                if stone != 0 {
                    id = [i64::from(stone), 0, 0];
                } else if edge && let Some(joint) = joint {
                    return joint.at(v, 0);
                }
                of.at(id, 0)
            }
            Self::Checker(a, b, size) => {
                let (id, _) = block(size, 0.0);
                if (id[0] + id[1] + id[2]).rem_euclid(2) == 0 { a.at(v, stone) } else { b.at(v, stone) }
            }
            Self::Mix(a, b, share, patch) => {
                let n = if *patch > 0.0 {
                    let f = v.map(|c| c as f64 / patch);
                    // Stretch the bell-shaped noise so that `share` is about the covered part.
                    ((noise(f, 5) - 0.5) * 1.7 + 0.5) * 0.85 + hash(v[0], v[1], v[2], 5) * 0.15
                } else {
                    hash(v[0], v[1], v[2], 5)
                };
                if n < *share { b.at(v, stone) } else { a.at(v, stone) }
            }
            Self::Layers(layers) => {
                let total = layers.iter().map(|l| l.1).sum::<f64>();
                let mut y = (v[1] as f64 + 0.5).rem_euclid(total);
                for (brush, height) in layers {
                    if y < *height {
                        return brush.at(v, stone);
                    }
                    y -= height;
                }
                0
            }
            Self::Veins(a, b, scale) => {
                let f = v.map(|c| c as f64 / scale);
                let bend = noise(f, 21) * 3.0 + noise(f.map(|c| c * 2.7), 22);
                let line = ((f[0] + f[1] * 0.7 + f[2] * 1.3) * 0.8 + bend).fract().abs();
                if (line - 0.5).abs() < 0.035 { b.at(v, stone) } else { a.at(v, stone) }
            }
        }
    }
}

/// Which voxels a fill may touch.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Mode {
    /// All.
    Set,
    /// Only empty ones.
    Add,
    /// Only filled ones.
    Paint,
}

/// The voxels being built.
pub struct Grid {
    /// Size.
    pub size: [u32; 3],
    /// Values, `x + size.x * (z + size.z * y)`.
    pub voxels: Vec<u8>,
}

/// How a fill is done.
#[derive(Clone, Copy, Debug)]
pub struct Fill {
    /// Which voxels.
    pub mode: Mode,
    /// Share of the voxels filled at random (1 = all).
    pub chance: f64,
    /// Random seed for `chance`.
    pub seed: u32,
}

impl Grid {
    /// Fills a shape, once per transform. Returns the number of voxels tested.
    pub fn fill(&mut self, shape: &Shape, brush: &Brush, transforms: &[Transform], fill: Fill) -> u64 {
        transforms.iter().map(|t| self.fill_one(shape, brush, t, fill)).sum()
    }

    fn fill_one(&mut self, shape: &Shape, brush: &Brush, transform: &Transform, fill: Fill) -> u64 {
        let Some(inverse) = transform.inverse() else { return 0 };
        let (lo, hi) = shape.bounds();
        let (mut min, mut max) = ([f64::MAX; 3], [f64::MIN; 3]);
        for c in 0..8u8 {
            let corner = transform.apply(std::array::from_fn(|i| if c >> i & 1 == 1 { hi[i] } else { lo[i] }));
            for i in 0..3 {
                min[i] = min[i].min(corner[i]);
                max[i] = max[i].max(corner[i]);
            }
        }
        // Clip in floating point first: far away shapes must not overflow.
        let from: [usize; 3] = std::array::from_fn(|i| min[i].floor().clamp(0.0, f64::from(self.size[i])) as usize);
        let to: [usize; 3] = std::array::from_fn(|i| max[i].ceil().clamp(0.0, f64::from(self.size[i])) as usize);
        if (0..3).any(|i| from[i] >= to[i]) {
            return 0;
        }
        let (sx, sz) = (self.size[0] as usize, self.size[2] as usize);
        let layer = sx * sz;
        let tested = ((to[0] - from[0]) * (to[1] - from[1]) * (to[2] - from[2])) as u64;
        let work = |first_y: usize, slab: &mut [u8]| {
            for (dy, plane) in slab.chunks_mut(layer).enumerate() {
                let y = first_y + dy;
                for z in from[2]..to[2] {
                    let row = &mut plane[z * sx..(z + 1) * sx];
                    for (x, voxel) in row.iter_mut().enumerate().take(to[0]).skip(from[0]) {
                        if (fill.mode == Mode::Add && *voxel != 0) || (fill.mode == Mode::Paint && *voxel == 0) {
                            continue;
                        }
                        let p = inverse.apply([x as f64 + 0.5, y as f64 + 0.5, z as f64 + 0.5]);
                        let Some(stone) = shape.test(p) else { continue };
                        let v = [x as i64, y as i64, z as i64];
                        if fill.chance < 1.0 && hash(v[0], v[1], v[2], fill.seed ^ 0xA5) >= fill.chance {
                            continue;
                        }
                        *voxel = brush.at(v, stone);
                    }
                }
            }
        };
        let slab = &mut self.voxels[from[1] * layer..to[1] * layer];
        let threads = if tested < 300_000 { 1 } else { std::thread::available_parallelism().map_or(4, |n| n.get().min(8)) };
        if threads == 1 {
            work(from[1], slab);
        } else {
            let rows = (to[1] - from[1]).div_ceil(threads * 4).max(1);
            let parts = std::sync::Mutex::new(slab.chunks_mut(rows * layer).enumerate());
            std::thread::scope(|scope| {
                for _ in 0..threads {
                    scope.spawn(|| {
                        loop {
                            let next = parts.lock().expect("no thread panics while holding it").next();
                            let Some((i, part)) = next else { break };
                            work(from[1] + i * rows, part);
                        }
                    });
                }
            });
        }
        tested
    }
}
