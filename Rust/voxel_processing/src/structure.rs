//! Structural analysis after damage: which parts are cut loose (connectivity) and which parts
//! reach too far from their supports and break off under their own weight (stress).
//!
//! This is the Rust counterpart of `voxel::FindDetachedClusters` and
//! `voxel::FindOverstressedParts` in the C++ engine, working on a *snapshot region* instead of
//! the live world, so it can run on a worker thread while the game continues. The results are
//! the same sets of clusters (verified by differential tests on the C++ side).
//!
//! # Voxel classes
//! The analysis does not need materials, only what each voxel *is*:
//! * [`CLASS_AIR`] (0): empty.
//! * [`CLASS_GROUND`] (1): natural ground (rock, soil): carries anything, never analysed for stress.
//! * `2..=254`: a structural material class; its span limit is `Settings::max_span[class]`.
//!   Hanging costs reach too (see [`hanging_step`]): brick and stone are strong under pressure but
//!   not when pulled, so a pillar that lost its foot does not stay up under the vault it carried.
//! * [`CLASS_UNKNOWN`] (255): content not known (an unloaded chunk). Reaching it counts as
//!   anchored / supported: we cannot know what holds the structure up there.
//!
//! # Region
//! A grid of cubic blocks (one per engine chunk); each block is either uniform (one class) or a
//! dense array of classes in XZY order. Outside the region is unknown, except through faces
//! marked open (open sky above the loaded band), where it is air.

use std::collections::hash_map::{Entry, HashMap};
use std::collections::HashSet;
use std::hash::{BuildHasherDefault, Hasher};

use crate::loads::{self, LoadProperties};

/// Reach used up per voxel of hanging below what holds it. Materials that span far (metal) are
/// also good at being pulled, the others less so.
#[must_use]
pub const fn hanging_step(max_span: u32) -> u32 {
    if max_span >= 128 { 1 } else { 2 }
}

/// Empty voxel.
pub const CLASS_AIR: u8 = 0;
/// Natural ground.
pub const CLASS_GROUND: u8 = 1;
/// Unknown content (unloaded); anchors and supports whatever touches it.
pub const CLASS_UNKNOWN: u8 = 255;

/// Face bits for [`Region::open_faces`].
pub const FACE_POS_X: u8 = 1 << 0;
/// See [`FACE_POS_X`].
pub const FACE_NEG_X: u8 = 1 << 1;
/// See [`FACE_POS_X`].
pub const FACE_POS_Y: u8 = 1 << 2;
/// See [`FACE_POS_X`].
pub const FACE_NEG_Y: u8 = 1 << 3;
/// See [`FACE_POS_X`].
pub const FACE_POS_Z: u8 = 1 << 4;
/// See [`FACE_POS_X`].
pub const FACE_NEG_Z: u8 = 1 << 5;

/// [`STEPS`] in an order that makes a depth-first search go down first.
const DOWN_LAST: [[i32; 3]; 6] = [[0, 1, 0], [1, 0, 0], [-1, 0, 0], [0, 0, 1], [0, 0, -1], [0, -1, 0]];
const STEPS: [[i32; 3]; 6] = [[1, 0, 0], [-1, 0, 0], [0, 1, 0], [0, -1, 0], [0, 0, 1], [0, 0, -1]];

/// One block of a [`Region`].
#[derive(Clone, Copy, Debug)]
pub enum Block<'a> {
    /// Every voxel has this class.
    Uniform(u8),
    /// `edge^3` classes in XZY order.
    Dense(&'a [u8]),
}

/// Errors in the region description.
#[derive(Debug, PartialEq, Eq)]
pub enum RegionError {
    /// Block edge not a power of two (1..=256), zero blocks along an axis, or the voxel count
    /// overflows.
    InvalidSize,
    /// The block list does not have one entry per block.
    WrongBlockCount,
    /// A dense block does not have `edge^3` entries.
    WrongBlockLength,
}

/// A snapshot of part of the world, as voxel classes.
#[derive(Debug)]
pub struct Region<'a> {
    origin: [i32; 3],
    blocks: [u32; 3],
    edge: u32,
    data: Vec<Block<'a>>,
    open_faces: u8,
    dims: [i32; 3],
    shift: u32, // log2(edge)
    mask: i32,  // edge - 1
}

impl<'a> Region<'a> {
    /// Creates a region. `origin` is the world voxel coordinate of block (0,0,0)'s minimum
    /// corner; `data` lists the blocks with X fastest, then Z, then Y.
    pub fn new(
        origin: [i32; 3],
        blocks: [u32; 3],
        edge: u32,
        data: Vec<Block<'a>>,
        open_faces: u8,
    ) -> Result<Self, RegionError> {
        if !edge.is_power_of_two() || edge > 256 || blocks.contains(&0) {
            return Err(RegionError::InvalidSize);
        }
        let mut dims = [0i32; 3];
        for a in 0..3 {
            let d = (blocks[a] as u64) * (edge as u64);
            if d > i32::MAX as u64 / 2 {
                return Err(RegionError::InvalidSize);
            }
            dims[a] = d as i32;
        }
        let count = blocks[0] as usize * blocks[1] as usize * blocks[2] as usize;
        if data.len() != count {
            return Err(RegionError::WrongBlockCount);
        }
        let volume = (edge as usize).pow(3);
        if data.iter().any(|b| matches!(b, Block::Dense(d) if d.len() != volume)) {
            return Err(RegionError::WrongBlockLength);
        }
        Ok(Self { origin, blocks, edge, data, open_faces, dims, shift: edge.trailing_zeros(), mask: edge as i32 - 1 })
    }

    /// Size in voxels.
    pub fn dims(&self) -> [i32; 3] {
        self.dims
    }

    /// World coordinate of local voxel (0,0,0).
    pub fn origin(&self) -> [i32; 3] {
        self.origin
    }

    /// The six voxels around one inside the region, in the order of [`STEPS`].
    #[inline]
    fn neighbours(&self, p: [i32; 3]) -> [Neighbour; 6] {
        let (block, local) = (self.block_index(p), self.local_index(p));
        let data = self.data[block];
        // Distance in a block between neighbours along x, y and z.
        let strides = [1usize, 1 << (2 * self.shift), 1 << self.shift];
        std::array::from_fn(|i| {
            let (axis, up) = (i / 2, i % 2 == 0);
            let mut position = p;
            position[axis] += if up { 1 } else { -1 };
            if p[axis] & self.mask != if up { self.mask } else { 0 } {
                // In the same block, as nearly always.
                let local = if up { local + strides[axis] } else { local - strides[axis] };
                let class = match data {
                    Block::Uniform(c) => c,
                    Block::Dense(d) => d[local],
                };
                return Neighbour { position, block, local, class };
            }
            let class = self.class_at(position);
            if self.inside(position) {
                Neighbour { position, block: self.block_index(position), local: self.local_index(position), class }
            } else {
                Neighbour { position, block: 0, local: 0, class } // air or unknown: not looked up any further
            }
        })
    }

    fn inside(&self, p: [i32; 3]) -> bool {
        (0..3).all(|a| p[a] >= 0 && p[a] < self.dims[a])
    }

    #[inline]
    fn block_index(&self, p: [i32; 3]) -> usize {
        let b = [p[0] >> self.shift, p[1] >> self.shift, p[2] >> self.shift];
        b[0] as usize + self.blocks[0] as usize * (b[2] as usize + self.blocks[2] as usize * b[1] as usize)
    }

    /// Class of a region-local voxel; outside the region it is air through open faces and
    /// unknown elsewhere.
    pub fn class_at(&self, p: [i32; 3]) -> u8 {
        if !self.inside(p) {
            let mut open = true;
            let faces = [
                (p[0] >= self.dims[0], FACE_POS_X),
                (p[0] < 0, FACE_NEG_X),
                (p[1] >= self.dims[1], FACE_POS_Y),
                (p[1] < 0, FACE_NEG_Y),
                (p[2] >= self.dims[2], FACE_POS_Z),
                (p[2] < 0, FACE_NEG_Z),
            ];
            for (outside, bit) in faces {
                if outside && self.open_faces & bit == 0 {
                    open = false;
                }
            }
            return if open { CLASS_AIR } else { CLASS_UNKNOWN };
        }
        match self.data[self.block_index(p)] {
            Block::Uniform(c) => c,
            Block::Dense(d) => d[self.local_index(p)],
        }
    }

    /// Index of a voxel inside its block (XZY).
    #[inline]
    fn local_index(&self, p: [i32; 3]) -> usize {
        let (m, s) = (self.mask, self.shift);
        ((p[0] & m) | ((p[2] & m) << s) | ((p[1] & m) << (2 * s))) as usize
    }

    /// True if the voxel lies in a block that is uniformly solid known material (untouched
    /// terrain mass): such a block anchors anything connected to it.
    fn in_solid_block(&self, p: [i32; 3]) -> bool {
        self.inside(p) && matches!(self.data[self.block_index(p)], Block::Uniform(c) if is_solid(c))
    }
}

fn is_solid(class: u8) -> bool {
    class != CLASS_AIR && class != CLASS_UNKNOWN
}

fn is_structural(class: u8) -> bool {
    is_solid(class) && class != CLASS_GROUND
}

/// A voxel next to another one, and where its class and grid values are stored.
#[derive(Clone, Copy)]
struct Neighbour {
    position: [i32; 3],
    block: usize,
    local: usize,
    class: u8,
}

/// Analysis limits.
#[derive(Clone, Debug)]
pub struct Settings {
    /// World voxel y below which everything is ground.
    pub ground_y: i32,
    /// A connected component larger than this is anchored (big masses are ground).
    pub max_cluster_voxels: u64,
    /// Of a larger structure only this many voxels around the damage are analysed. What is left
    /// out is taken to hold them, but only where it reaches the ground by itself. 0: only look for
    /// what is cut loose.
    pub max_structure_voxels: u64,
    /// Span limit (voxels of horizontal reach from support) per class.
    pub max_span: [u16; 256],
    /// Densities and strengths for the load-bearing check (see [`crate::loads`]); `None` skips it.
    pub loads: Option<Box<LoadProperties>>,
}

/// Why a cluster falls.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ClusterKind {
    /// No longer connected to anything that holds it.
    Detached,
    /// Reaches too far from its supports.
    Overstressed,
    /// Too heavy for what was left under it.
    Overloaded,
    /// The thin layer crushed under an overloaded part.
    Crushed,
}

/// A group of connected voxels that falls.
#[derive(Clone, Debug)]
pub struct Cluster {
    /// Why it falls.
    pub kind: ClusterKind,
    /// World voxel coordinate of the bounding box minimum.
    pub min: [i32; 3],
    /// Bounding box size.
    pub size: [u32; 3],
    /// Every voxel, world coordinates.
    pub voxels: Vec<[i32; 3]>,
}

/// Counters of the last analysis.
#[derive(Clone, Copy, Debug, Default)]
pub struct Stats {
    /// Seeds (exposed solid voxels near the damage).
    pub seeds: u64,
    /// Voxels visited by the connectivity flood fills.
    pub connectivity_voxels: u64,
    /// Voxels in the stress-analysed structure.
    pub structure_voxels: u64,
}

/// A damaged spot: everything exposed within `radius` of `center` (world voxel space) seeds the
/// analysis.
#[derive(Clone, Copy, Debug)]
pub struct Damage {
    /// Center, world voxel space.
    pub center: [f64; 3],
    /// Radius in voxels.
    pub radius: f64,
}

/// Small, fast hasher for voxel coordinates (keys are well-distributed after the multiply-mix).
#[derive(Default)]
struct CoordHasher(u64);

impl Hasher for CoordHasher {
    fn finish(&self) -> u64 {
        self.0
    }
    fn write(&mut self, bytes: &[u8]) {
        for &b in bytes {
            self.0 = (self.0 ^ b as u64).wrapping_mul(0x100_0000_01B3);
        }
    }
    fn write_i32(&mut self, v: i32) {
        self.0 = (self.0.rotate_left(21) ^ (v as u32 as u64)).wrapping_mul(0x9E37_79B9_7F4A_7C15);
    }
    fn write_usize(&mut self, v: usize) {
        self.0 = (self.0.rotate_left(21) ^ v as u64).wrapping_mul(0x9E37_79B9_7F4A_7C15);
    }
}

type CoordSet = HashSet<[i32; 3], BuildHasherDefault<CoordHasher>>;

/// A value per voxel of a region, stored in per-block arrays allocated only for blocks that are
/// written, and kept between analyses (reset, not freed) to avoid re-allocating.
struct SparseGrid {
    blocks: Vec<Option<Box<[u32]>>>,
    touched: Vec<bool>,
    used: Vec<usize>,
    edge: i32,
    blocks_dims: [u32; 3],
    default: u32,
}

impl SparseGrid {
    fn new(default: u32) -> Self {
        Self { blocks: Vec::new(), touched: Vec::new(), used: Vec::new(), edge: 0, blocks_dims: [0; 3], default }
    }

    fn reset(&mut self, region: &Region<'_>) {
        for &i in &self.used {
            if let Some(b) = self.blocks.get_mut(i).and_then(|b| b.as_mut()) {
                b.fill(self.default);
            }
            if let Some(t) = self.touched.get_mut(i) {
                *t = false;
            }
        }
        self.used.clear();
        let count = region.data.len();
        if self.blocks.len() != count || self.edge != region.edge as i32 || self.blocks_dims != region.blocks {
            self.blocks.clear();
            self.blocks.resize_with(count, || None);
            self.touched.clear();
            self.touched.resize(count, false);
        }
        self.edge = region.edge as i32;
        self.blocks_dims = region.blocks;
    }

    /// Writable slot of a voxel inside the region.
    fn slot(&mut self, region: &Region<'_>, p: [i32; 3]) -> &mut u32 {
        self.slot_at(region.block_index(p), region.local_index(p))
    }

    #[inline]
    fn slot_at(&mut self, block: usize, local: usize) -> &mut u32 {
        if !self.touched[block] {
            self.touched[block] = true;
            self.used.push(block);
        }
        let volume = (self.edge as usize).pow(3);
        let default = self.default;
        &mut self.blocks[block].get_or_insert_with(|| vec![default; volume].into_boxed_slice())[local]
    }

    /// Value of a voxel inside the region (the default where nothing was written).
    fn get(&self, region: &Region<'_>, p: [i32; 3]) -> u32 {
        self.at(region.block_index(p), region.local_index(p))
    }

    #[inline]
    fn at(&self, block: usize, local: usize) -> u32 {
        self.blocks[block].as_ref().map_or(self.default, |b| b[local])
    }
}

// Values of the index grid besides member numbers.
const UNSET: u32 = u32::MAX;
const DETACHED: u32 = u32::MAX - 1;
/// Span of what no support reaches.
const UNREACHED: u32 = u32::MAX;

/// In a table of neighbours: nothing there that belongs to the structure.
pub(crate) const NO_NEIGHBOUR: u32 = u32::MAX;
/// In a table of neighbours: something that holds the voxel (ground, unknown content, or a standing
/// structure beyond the budget). Smaller values are member numbers.
pub(crate) const HOLDS: u32 = u32::MAX - 1;
/// Place of the voxel above in a table of neighbours (the order of [`STEPS`]).
pub(crate) const UP: usize = 2;
/// Place of the voxel below.
pub(crate) const DOWN: usize = 3;

/// Runs the analysis and keeps its results and scratch memory between runs.
pub struct Analyzer {
    labels: SparseGrid,
    index: SparseGrid, // member number per voxel, see UNSET
    beyond: SparseGrid,
    members: Vec<[i32; 3]>,
    near: Vec<[u32; 6]>, // per member: member numbers of its neighbours, see HOLDS
    clusters: Vec<Cluster>,
    stats: Stats,
}

impl Default for Analyzer {
    fn default() -> Self {
        Self {
            labels: SparseGrid::new(0),
            index: SparseGrid::new(UNSET),
            beyond: SparseGrid::new(0),
            members: Vec::new(),
            near: Vec::new(),
            clusters: Vec::new(),
            stats: Stats::default(),
        }
    }
}

impl Analyzer {
    /// Creates an analyzer with no results.
    pub fn new() -> Self {
        Self::default()
    }

    /// Clusters found by the last [`Analyzer::analyze`] (detached ones first).
    pub fn clusters(&self) -> &[Cluster] {
        &self.clusters
    }

    /// Counters of the last analysis.
    pub fn stats(&self) -> Stats {
        self.stats
    }

    /// Finds what falls after damage at `damage` spots:
    /// 1. seeds = solid voxels with an exposed face (touching non-solid) within each radius;
    /// 2. connectivity: 6-connected solid components from the seeds that reach neither ground
    ///    (`ground_y`), a uniformly solid block, unknown content, nor exceed
    ///    `max_cluster_voxels` are detached;
    /// 3. stress (ignoring detached voxels): structural voxels connected to the seeds get their
    ///    horizontal distance to the nearest support (vertical steps free); voxels beyond their
    ///    class's span limit form overstressed clusters;
    /// 4. loads (if `settings.loads` is set): parts too heavy for the cross-section left under
    ///    them break off (see [`crate::loads`]);
    /// 5. crumbs (with loads): small bits that touched a falling part only along an edge or a
    ///    corner, and nothing else, fall with it instead of staying in the air.
    ///
    /// Steps 3 and 4 take most of the time; `max_structure_voxels` = 0 leaves them out, for a quick
    /// answer to what is cut loose.
    pub fn analyze(&mut self, region: &Region<'_>, settings: &Settings, damage: &[Damage]) {
        self.clusters.clear();
        self.stats = Stats::default();
        self.labels.reset(region);
        self.index.reset(region);
        self.beyond.reset(region);

        let seeds = collect_seeds(region, damage);
        self.stats.seeds = seeds.len() as u64;
        self.connectivity(region, settings, &seeds);
        if settings.max_structure_voxels > 0 {
            self.stress(region, settings, &seeds);
        }
        if settings.loads.is_some() {
            self.crumbs(region, settings);
        }
    }

    fn crumbs(&mut self, region: &Region<'_>, settings: &Settings) {
        const MAX_CRUMB: usize = 4096;
        let origin = region.origin;
        let ground_local = settings.ground_y - origin[1];
        let mut gone = CoordSet::default();
        for v in self.clusters.iter().flat_map(|c| &c.voxels) {
            gone.insert([v[0] - origin[0], v[1] - origin[1], v[2] - origin[2]]);
        }
        let around = |c: [i32; 3]| {
            (0..27).filter(|i| *i != 13).map(move |i| [c[0] + i % 3 - 1, c[1] + i / 9 - 1, c[2] + i / 3 % 3 - 1])
        };
        let mut group_of: HashMap<[i32; 3], usize, BuildHasherDefault<CoordHasher>> = HashMap::default();
        let mut groups = 0;
        let mut group: Vec<[i32; 3]> = Vec::new();
        let mut at = 0;
        while at < self.clusters.len() {
            for i in 0..self.clusters[at].voxels.len() {
                let v = self.clusters[at].voxels[i];
                let v = [v[0] - origin[0], v[1] - origin[1], v[2] - origin[2]];
                if STEPS.iter().all(|s| region.class_at([v[0] + s[0], v[1] + s[1], v[2] + s[2]]) != CLASS_AIR) {
                    continue; // inside the part
                }
                for start in around(v) {
                    let steps = (0..3).filter(|&a| start[a] != v[a]).count();
                    if steps < 2 || !region.inside(start) || !is_solid(region.class_at(start)) {
                        continue;
                    }
                    if gone.contains(&start) || group_of.contains_key(&start) {
                        continue;
                    }
                    groups += 1;
                    group_of.insert(start, groups);
                    group.clear();
                    group.push(start);
                    let mut next = 0;
                    let mut held = false;
                    while next < group.len() && !held {
                        let c = group[next];
                        next += 1;
                        held = c[1] < ground_local || group.len() > MAX_CRUMB || region.class_at(c) == CLASS_GROUND;
                        for n in around(c) {
                            let class = region.class_at(n);
                            if class == CLASS_AIR || gone.contains(&n) {
                                continue;
                            }
                            if class == CLASS_UNKNOWN || !region.inside(n) {
                                held = true;
                                break;
                            }
                            match group_of.entry(n) {
                                Entry::Occupied(other) => held |= *other.get() != groups,
                                Entry::Vacant(free) => {
                                    free.insert(groups);
                                    group.push(n);
                                }
                            }
                        }
                    }
                    if !held {
                        gone.extend(group.iter().copied());
                        self.clusters.push(make_cluster(ClusterKind::Overstressed, origin, &group));
                    }
                }
            }
            at += 1;
        }
    }

    fn connectivity(&mut self, region: &Region<'_>, settings: &Settings, seeds: &[[i32; 3]]) {
        let mut next_label: u32 = 1; // 0 = unvisited
        let ground_local = settings.ground_y - region.origin[1];
        let mut stack: Vec<[i32; 3]> = Vec::new();
        let mut members: Vec<[i32; 3]> = Vec::new();

        for &seed in seeds {
            if !is_solid(region.class_at(seed)) || self.labels.get(region, seed) != 0 {
                continue;
            }
            let label = next_label;
            next_label += 1;
            stack.clear();
            members.clear();
            stack.push(seed);
            *self.labels.slot(region, seed) = label;
            let mut anchored = false;
            'flood: while let Some(v) = stack.pop() {
                members.push(v);
                if v[1] < ground_local || members.len() as u64 > settings.max_cluster_voxels || region.in_solid_block(v)
                {
                    anchored = true;
                    break;
                }
                for s in STEPS {
                    let n = [v[0] + s[0], v[1] + s[1], v[2] + s[2]];
                    let class = region.class_at(n);
                    if class == CLASS_UNKNOWN {
                        anchored = true; // held by something we cannot see
                        break 'flood;
                    }
                    if class == CLASS_AIR {
                        continue;
                    }
                    let slot = self.labels.slot(region, n);
                    if *slot == label {
                        continue;
                    }
                    if *slot != 0 {
                        anchored = true; // touches an earlier component, which was anchored
                        break 'flood;
                    }
                    *slot = label;
                    stack.push(n);
                }
            }
            self.stats.connectivity_voxels += members.len() as u64;
            if anchored {
                continue;
            }
            self.clusters.push(make_cluster(ClusterKind::Detached, region.origin, &members));
        }
    }

    fn stress(&mut self, region: &Region<'_>, settings: &Settings, seeds: &[[i32; 3]]) {
        let ground_local = settings.ground_y - region.origin[1];
        let index = &mut self.index;
        // Detached clusters are as good as gone.
        for cluster in &self.clusters {
            for v in &cluster.voxels {
                let local = [v[0] - region.origin[0], v[1] - region.origin[1], v[2] - region.origin[2]];
                *index.slot(region, local) = DETACHED;
            }
        }

        // 1. The structure(s) touched by the damage, nearest voxels first. Of a structure larger
        //    than the budget only the part around the damage is analysed. Who is next to whom is
        //    looked up once, here; everything after this works on plain arrays.
        let members = &mut self.members;
        let near = &mut self.near;
        members.clear();
        near.clear();
        for &seed in seeds {
            if is_structural(region.class_at(seed)) {
                let slot = index.slot(region, seed);
                if *slot == UNSET {
                    *slot = members.len() as u32;
                    members.push(seed);
                }
            }
        }
        let mut next = 0;
        while next < members.len() && (members.len() as u64) < settings.max_structure_voxels {
            let c = members[next];
            next += 1;
            let mut around = [NO_NEIGHBOUR; 6];
            for (place, at) in around.iter_mut().zip(region.neighbours(c)) {
                *place = match at.class {
                    CLASS_AIR => NO_NEIGHBOUR,
                    CLASS_UNKNOWN => HOLDS,
                    CLASS_GROUND if index.at(at.block, at.local) == DETACHED => NO_NEIGHBOUR,
                    CLASS_GROUND => HOLDS,
                    _ => {
                        let slot = index.slot_at(at.block, at.local);
                        if *slot == UNSET {
                            *slot = members.len() as u32;
                            members.push(at.position);
                        }
                        if *slot == DETACHED { NO_NEIGHBOUR } else { *slot }
                    }
                };
            }
            near.push(around);
        }
        //    What lies beyond the budget holds the part only if it stands by itself. The free end of
        //    something that reaches out of a thick wall does not: it belongs to the structure.
        //    Searching downwards first finds the ground quickly under whatever stands.
        if next < members.len() {
            const MAX_LOOSE: usize = 2_000_000; // a larger part is taken to stand
            // Class of a voxel with detached clusters already removed.
            let class_of = |index: &SparseGrid, p: [i32; 3]| -> u8 {
                let c = region.class_at(p);
                if is_solid(c) && region.inside(p) && index.get(region, p) == DETACHED { CLASS_AIR } else { c }
            };
            let in_structure = |index: &SparseGrid, p: [i32; 3]| index.get(region, p) < DETACHED;
            let beyond = &mut self.beyond;
            let mut label = 0;
            let mut held = vec![false]; // indexed by label; label 0 = not visited
            let mut part: Vec<[i32; 3]> = Vec::new();
            let mut stack: Vec<[i32; 3]> = Vec::new();
            let edge = members[next..].to_vec();
            for start in edge.iter().flat_map(|c| STEPS.map(|s| [c[0] + s[0], c[1] + s[1], c[2] + s[2]])) {
                if !region.inside(start)
                    || in_structure(index, start)
                    || !is_structural(class_of(index, start))
                    || beyond.get(region, start) != 0
                {
                    continue;
                }
                label += 1;
                *beyond.slot(region, start) = label;
                part.clear();
                stack.clear();
                stack.push(start);
                let mut stands = false;
                while let Some(c) = stack.pop() {
                    part.push(c);
                    stands = c[1] < ground_local || part.len() > MAX_LOOSE;
                    for s in DOWN_LAST {
                        let n = [c[0] + s[0], c[1] + s[1], c[2] + s[2]];
                        let class = class_of(index, n);
                        if class == CLASS_AIR {
                            continue;
                        }
                        if !is_structural(class) {
                            stands = true; // ground or unknown content
                            break;
                        }
                        if in_structure(index, n) {
                            continue;
                        }
                        let slot = beyond.slot(region, n);
                        if *slot == 0 {
                            *slot = label;
                            stack.push(n);
                        } else if *slot != label && held[*slot as usize] {
                            stands = true;
                            break;
                        }
                    }
                    if stands {
                        break;
                    }
                }
                held.push(stands);
                if !stands {
                    for &c in &part {
                        *index.slot(region, c) = members.len() as u32;
                        members.push(c);
                    }
                }
            }
            // The voxels at the edge of the budget: structure outside it holds them.
            for &c in &members[next..] {
                near.push(region.neighbours(c).map(|at| match at.class {
                    CLASS_AIR => NO_NEIGHBOUR,
                    CLASS_UNKNOWN => HOLDS,
                    _ => match index.at(at.block, at.local) {
                        UNSET => HOLDS,
                        DETACHED => NO_NEIGHBOUR,
                        member => member,
                    },
                }));
            }
        }
        self.stats.structure_voxels = members.len() as u64;
        if members.is_empty() {
            return;
        }
        let classes: Vec<u8> = members.iter().map(|&m| region.class_at(m)).collect();

        // 2. Supports: touching natural ground or unknown content, or below ground level.
        let supports: Vec<bool> =
            members.iter().zip(near.iter()).map(|(m, n)| m[1] < ground_local || n.contains(&HOLDS)).collect();
        // One list of voxels per span; the search takes the smallest span first.
        let mut open: Vec<Vec<u32>> = vec![Vec::new()];
        let mut spans = vec![UNREACHED; members.len()];
        for (i, _) in supports.iter().enumerate().filter(|(_, s)| **s) {
            spans[i] = 0;
            open[0].push(i as u32);
        }

        // 3. Shortest reach: what stands on something keeps its span, a horizontal step adds one,
        //    hanging adds `hanging_step`.
        let mut span = 0;
        while span < open.len() {
            while let Some(c) = open[span].pop() {
                if spans[c as usize] != span as u32 {
                    continue; // a shorter way was found meanwhile
                }
                for (direction, &n) in near[c as usize].iter().enumerate() {
                    if n >= HOLDS || spans[n as usize] <= span as u32 {
                        continue;
                    }
                    let limit = u32::from(settings.max_span[classes[n as usize] as usize]);
                    let step = match direction {
                        UP => 0,
                        DOWN => hanging_step(limit),
                        _ => 1,
                    };
                    let candidate = span as u32 + step;
                    if candidate < spans[n as usize] {
                        spans[n as usize] = candidate;
                        // Overstressed voxels carry nothing, so the search does not go on from them.
                        if candidate <= limit {
                            let list = candidate as usize;
                            if open.len() <= list {
                                open.resize_with(list + 1, Vec::new);
                            }
                            open[list].push(n);
                        }
                    }
                }
            }
            span += 1;
        }

        // 4. Overstressed voxels (unreached or beyond their span), grouped into connected clusters.
        let mut broken: Vec<bool> =
            spans.iter().zip(&classes).map(|(&s, &c)| s > u32::from(settings.max_span[c as usize])).collect();
        let standing: Vec<bool> = broken.iter().map(|b| !b).collect();
        let mut group: Vec<[i32; 3]> = Vec::new();
        let mut stack: Vec<u32> = Vec::new();
        for start in 0..members.len() {
            if broken[start] {
                flood_broken(members, near, &mut broken, start as u32, &mut stack, &mut group);
                self.clusters.push(make_cluster(ClusterKind::Overstressed, region.origin, &group));
            }
        }

        // 5. Does what is left carry the weight above it?
        let Some(properties) = settings.loads.as_deref() else {
            return;
        };
        let structure =
            loads::Structure { members, near, classes: &classes, supported: &supports, standing: &standing };
        for part in loads::find_overloaded(&structure, properties) {
            if !part.crushed.is_empty() {
                let crushed: Vec<_> = part.crushed.iter().map(|&i| members[i as usize]).collect();
                self.clusters.push(make_cluster(ClusterKind::Crushed, region.origin, &crushed));
            }
            // Crushing can split the part; every connected piece falls by itself.
            for &m in &part.fallen {
                broken[m as usize] = true;
            }
            for &start in &part.fallen {
                if broken[start as usize] {
                    flood_broken(members, near, &mut broken, start, &mut stack, &mut group);
                    self.clusters.push(make_cluster(ClusterKind::Overloaded, region.origin, &group));
                }
            }
        }
    }
}

/// Collects the connected `broken` voxels around `start` into `group` and clears their marks.
fn flood_broken(
    members: &[[i32; 3]],
    near: &[[u32; 6]],
    broken: &mut [bool],
    start: u32,
    stack: &mut Vec<u32>,
    group: &mut Vec<[i32; 3]>,
) {
    broken[start as usize] = false;
    group.clear();
    group.push(members[start as usize]);
    stack.clear();
    stack.push(start);
    while let Some(c) = stack.pop() {
        for &n in &near[c as usize] {
            if n < HOLDS && broken[n as usize] {
                broken[n as usize] = false;
                group.push(members[n as usize]);
                stack.push(n);
            }
        }
    }
}

fn collect_seeds(region: &Region<'_>, damage: &[Damage]) -> Vec<[i32; 3]> {
    let mut seeds = Vec::new();
    let mut seen = CoordSet::default();
    let o = region.origin;
    let dims = region.dims;
    let e = region.edge as i32;
    for d in damage {
        let c = [d.center[0] - o[0] as f64, d.center[1] - o[1] as f64, d.center[2] - o[2] as f64];
        let r2 = d.radius * d.radius;
        let lo: [i32; 3] = std::array::from_fn(|a| ((c[a] - d.radius).floor() as i32).max(0));
        let hi: [i32; 3] = std::array::from_fn(|a| ((c[a] + d.radius).floor() as i32 + 1).min(dims[a]));
        if (0..3).any(|a| lo[a] >= hi[a]) {
            continue;
        }
        // Block by block: uniform air/unknown blocks have no seeds; in a uniformly solid block only
        // voxels on the block's faces can touch non-solid; dense blocks are read directly.
        for by in lo[1] / e..=(hi[1] - 1) / e {
            for bz in lo[2] / e..=(hi[2] - 1) / e {
                for bx in lo[0] / e..=(hi[0] - 1) / e {
                    let base = [bx * e, by * e, bz * e];
                    let block = region.data[region.block_index(base)];
                    let uniform_solid = match block {
                        Block::Uniform(class) if !is_solid(class) => continue,
                        Block::Uniform(_) => true,
                        Block::Dense(_) => false,
                    };
                    let from: [i32; 3] = std::array::from_fn(|a| lo[a].max(base[a]));
                    let to: [i32; 3] = std::array::from_fn(|a| hi[a].min(base[a] + e));
                    for y in from[1]..to[1] {
                        let dy = y as f64 + 0.5 - c[1];
                        let y_face = y == base[1] || y == base[1] + e - 1;
                        for z in from[2]..to[2] {
                            let dz = z as f64 + 0.5 - c[2];
                            let z_face = z == base[2] || z == base[2] + e - 1;
                            if uniform_solid && !y_face && !z_face {
                                // Only the two x faces of this row can be exposed.
                                for x in [base[0], base[0] + e - 1] {
                                    if x >= from[0] && x < to[0] {
                                        try_seed(region, [x, y, z], c, r2, dy, dz, &mut seen, &mut seeds);
                                    }
                                }
                                continue;
                            }
                            for x in from[0]..to[0] {
                                try_seed(region, [x, y, z], c, r2, dy, dz, &mut seen, &mut seeds);
                            }
                        }
                    }
                }
            }
        }
    }
    seeds
}

#[inline]
#[allow(clippy::too_many_arguments)]
fn try_seed(
    region: &Region<'_>,
    p: [i32; 3],
    c: [f64; 3],
    r2: f64,
    dy: f64,
    dz: f64,
    seen: &mut CoordSet,
    seeds: &mut Vec<[i32; 3]>,
) {
    let dx = p[0] as f64 + 0.5 - c[0];
    if dx * dx + dy * dy + dz * dz >= r2 || !is_solid(region.class_at(p)) {
        return;
    }
    let exposed = STEPS.iter().any(|s| !is_solid(region.class_at([p[0] + s[0], p[1] + s[1], p[2] + s[2]])));
    if exposed && seen.insert(p) {
        seeds.push(p);
    }
}

fn make_cluster(kind: ClusterKind, origin: [i32; 3], members: &[[i32; 3]]) -> Cluster {
    let mut lo = [i32::MAX; 3];
    let mut hi = [i32::MIN; 3];
    let mut voxels = Vec::with_capacity(members.len());
    for m in members {
        let w = [m[0] + origin[0], m[1] + origin[1], m[2] + origin[2]];
        for a in 0..3 {
            lo[a] = lo[a].min(w[a]);
            hi[a] = hi[a].max(w[a]);
        }
        voxels.push(w);
    }
    let size = [(hi[0] - lo[0] + 1) as u32, (hi[1] - lo[1] + 1) as u32, (hi[2] - lo[2] + 1) as u32];
    Cluster { kind, min: lo, size, voxels }
}

#[cfg(test)]
mod tests {
    use super::*;

    const EDGE: u32 = 16;
    const BRICK: u8 = 2;
    const CONCRETE: u8 = 3;

    fn settings() -> Settings {
        let mut max_span = [0u16; 256];
        max_span[BRICK as usize] = 40;
        max_span[CONCRETE as usize] = 80;
        Settings { ground_y: -1000, max_cluster_voxels: 150_000, max_structure_voxels: 300_000, max_span, loads: None }
    }

    /// Settings with loads: brick of 1,900 kg/m^3 that breaks at 300 kPa.
    fn load_settings() -> Settings {
        let mut density = [0f32; 256];
        let mut strength = [0f32; 256];
        density[BRICK as usize] = 1900.0;
        strength[BRICK as usize] = 300_000.0;
        Settings { loads: Some(Box::new(LoadProperties { voxel_size: 0.025, density, strength })), ..settings() }
    }

    /// A hollow brick tower (outer radius 16, wall 4, 120 voxels tall) on ground below y = 4, with
    /// the wall missing where `hole(angle in degrees, y)` says so.
    fn tower(hole: impl Fn(f64, i32) -> bool) -> World {
        World::new([3, 8, 3], |x, y, z| {
            let (dx, dz) = (x as f64 + 0.5 - 24.0, z as f64 + 0.5 - 24.0);
            let r = (dx * dx + dz * dz).sqrt();
            if y < 4 {
                CLASS_GROUND
            } else if y < 124 && (12.0..16.0).contains(&r) && !hole(dz.atan2(dx).to_degrees().abs(), y) {
                BRICK
            } else {
                CLASS_AIR
            }
        })
    }

    fn falling(world: &World, settings: &Settings) -> Vec<Cluster> {
        let region = world.region(ALL_OPEN & !FACE_NEG_Y);
        let mut analyzer = Analyzer::new();
        analyzer.analyze(&region, settings, &[Damage { center: [38.0, 12.0, 24.0], radius: 8.0 }]);
        analyzer.clusters().to_vec()
    }

    #[test]
    fn an_intact_or_slightly_damaged_tower_stands() {
        assert!(falling(&tower(|_, _| false), &load_settings()).is_empty());
        // A hole through 80 of 360 degrees.
        assert!(falling(&tower(|a, y| a < 40.0 && (8..20).contains(&y)), &load_settings()).is_empty());
    }

    #[test]
    fn a_tower_on_half_its_wall_breaks_there_and_falls_in_one_piece() {
        let world = tower(|a, y| a < 100.0 && (8..20).contains(&y));
        assert!(falling(&world, &settings()).is_empty()); // connectivity and spans alone leave it standing
        let clusters = falling(&world, &load_settings());
        let crushed: usize =
            clusters.iter().filter(|c| c.kind == ClusterKind::Crushed).map(|c| c.voxels.len()).sum();
        let largest = clusters.iter().filter(|c| c.kind == ClusterKind::Overloaded).max_by_key(|c| c.voxels.len());
        let largest = largest.expect("the tower falls");
        assert!(crushed > 0);
        assert!(largest.voxels.len() > 30_000, "{} voxels", largest.voxels.len());
        assert!((8..=20).contains(&largest.min[1]), "breaks beside the hole, not at y = {}", largest.min[1]);
        // No voxel falls twice.
        let mut seen = CoordSet::default();
        assert!(clusters.iter().flat_map(|c| &c.voxels).all(|v| seen.insert(*v)));
    }

    #[test]
    fn a_quick_check_only_finds_what_is_cut_loose() {
        let quick = Settings { max_structure_voxels: 0, ..load_settings() };
        // Too much weight on half a wall: not for the quick check.
        assert!(falling(&tower(|a, y| a < 100.0 && (8..20).contains(&y)), &quick).is_empty());
        // Cut all around: the same part as in a full one.
        let cut = tower(|_, y| (8..16).contains(&y));
        let clusters = falling(&cut, &quick);
        assert_eq!(clusters.len(), 1);
        assert!(clusters[0].kind == ClusterKind::Detached);
        assert_eq!(clusters[0].voxels.len(), falling(&cut, &load_settings())[0].voxels.len());
    }

    #[test]
    fn what_hung_on_a_falling_part_falls_too() {
        // The tower of the test above with a metal lantern hanging from it, down past the break.
        const METAL: u8 = 4;
        let tower = tower(|a, y| a < 100.0 && (8..20).contains(&y));
        let region = tower.region(0);
        let world = World::new([3, 8, 3], |x, y, z| {
            let arm = (40..44).contains(&x) && (30..32).contains(&y);
            let rod = (42..44).contains(&x) && (10..32).contains(&y);
            if (23..25).contains(&z) && (arm || rod) { METAL } else { region.class_at([x, y, z]) }
        });
        let mut s = load_settings();
        s.max_span[METAL as usize] = 160;
        s.loads.as_mut().unwrap().strength[METAL as usize] = 1e6;
        let clusters = falling(&world, &s);
        let mut seen = CoordSet::default();
        assert!(clusters.iter().flat_map(|c| &c.voxels).all(|v| seen.insert(*v)));
        for y in 10..32 {
            assert!(seen.contains(&[42, y, 23]), "the lantern floats at y = {y}");
        }
    }

    #[test]
    fn bits_touching_only_a_corner_fall_with_their_part() {
        // A staircase of single voxels up beside the falling tower, each touching the next only
        // along an edge; and one more staircase that leans on a wall that stays.
        let tower = tower(|a, y| a < 100.0 && (8..20).contains(&y));
        let region = tower.region(0);
        let world = World::new([4, 8, 3], |x, y, z| {
            let stairs = y - x == 20 && (40..46).contains(&x);
            let wall = x >= 60 && y < 90;
            let leaning = y - x == 20 && (56..60).contains(&x);
            if z == 24 && (stairs || leaning) || wall && y >= 4 {
                BRICK
            } else if x < 48 {
                region.class_at([x, y, z])
            } else if y < 4 {
                CLASS_GROUND
            } else {
                CLASS_AIR
            }
        });
        let clusters = falling(&world, &load_settings());
        let mut seen = CoordSet::default();
        assert!(clusters.iter().flat_map(|c| &c.voxels).all(|v| seen.insert(*v)));
        for x in 40..46 {
            assert!(seen.contains(&[x, x + 20, 24]), "the bit at x = {x} floats");
        }
        assert!(!seen.contains(&[57, 77, 24]));
    }

    #[test]
    fn the_same_neck_carries_a_light_part_but_not_a_heavy_one() {
        // A block on a centered neck of 4 x 4 voxels.
        let block = |height: i32| {
            World::new([2, 4, 2], move |x, y, z| {
                let neck = (14..18).contains(&x) && (14..18).contains(&z) && y < 8;
                let part = (6..26).contains(&x) && (6..26).contains(&z) && (8..8 + height).contains(&y);
                if y < 4 {
                    CLASS_GROUND
                } else if neck || part {
                    BRICK
                } else {
                    CLASS_AIR
                }
            })
        };
        let analyze = |world: &World| {
            let region = world.region(ALL_OPEN & !FACE_NEG_Y);
            let mut analyzer = Analyzer::new();
            analyzer.analyze(&region, &load_settings(), &[Damage { center: [16.0, 6.0, 16.0], radius: 5.0 }]);
            analyzer.clusters().iter().filter(|c| c.kind == ClusterKind::Overloaded).count()
        };
        // 16 cells of 6.25 cm^2 at 300 kPa carry 3 kN = 306 kg, i.e. about 10,300 voxels.
        assert_eq!(analyze(&block(20)), 0); //  8,000 voxels
        assert_eq!(analyze(&block(40)), 1); // 16,000 voxels
    }

    /// A dense test world of `blocks` blocks, filled by `f(x, y, z) -> class`.
    struct World {
        blocks: [u32; 3],
        data: Vec<Vec<u8>>,
    }

    impl World {
        fn new(blocks: [u32; 3], f: impl Fn(i32, i32, i32) -> u8) -> Self {
            let e = EDGE as i32;
            let mut data = Vec::new();
            for by in 0..blocks[1] as i32 {
                for bz in 0..blocks[2] as i32 {
                    for bx in 0..blocks[0] as i32 {
                        let mut d = vec![0u8; (EDGE as usize).pow(3)];
                        for y in 0..e {
                            for z in 0..e {
                                for x in 0..e {
                                    d[(x + e * (z + e * y)) as usize] = f(bx * e + x, by * e + y, bz * e + z);
                                }
                            }
                        }
                        data.push(d);
                    }
                }
            }
            Self { blocks, data }
        }

        fn region(&self, open: u8) -> Region<'_> {
            let blocks = self.data.iter().map(|d| Block::Dense(d.as_slice())).collect();
            Region::new([0, 0, 0], self.blocks, EDGE, blocks, open).unwrap()
        }
    }

    const ALL_OPEN: u8 = 0b11_1111;

    #[test]
    fn region_validation() {
        assert_eq!(Region::new([0; 3], [0, 1, 1], 16, vec![], 0).unwrap_err(), RegionError::InvalidSize);
        assert_eq!(Region::new([0; 3], [1, 1, 1], 16, vec![], 0).unwrap_err(), RegionError::WrongBlockCount);
        let short = [0u8; 10];
        assert_eq!(
            Region::new([0; 3], [1, 1, 1], 16, vec![Block::Dense(&short)], 0).unwrap_err(),
            RegionError::WrongBlockLength
        );
    }

    #[test]
    fn outside_is_unknown_except_through_open_faces() {
        let region = Region::new([0; 3], [1, 1, 1], 16, vec![Block::Uniform(CLASS_AIR)], FACE_POS_Y).unwrap();
        assert_eq!(region.class_at([5, 16, 5]), CLASS_AIR);
        assert_eq!(region.class_at([5, -1, 5]), CLASS_UNKNOWN);
        assert_eq!(region.class_at([16, 20, 5]), CLASS_UNKNOWN); // +x is closed
    }

    #[test]
    fn a_cut_pillar_top_is_detached() {
        // Ground below y = 4, a brick pillar on it with a gap at y = 10.
        let world = World::new([2, 2, 2], |x, y, z| {
            if y < 4 {
                CLASS_GROUND
            } else if (8..12).contains(&x) && (8..12).contains(&z) && y != 10 && y < 28 {
                BRICK
            } else {
                CLASS_AIR
            }
        });
        let region = world.region(ALL_OPEN & !FACE_NEG_Y);
        let mut analyzer = Analyzer::new();
        analyzer.analyze(&region, &settings(), &[Damage { center: [10.0, 10.5, 10.0], radius: 3.0 }]);
        let detached: Vec<_> = analyzer.clusters().iter().filter(|c| c.kind == ClusterKind::Detached).collect();
        assert_eq!(detached.len(), 1);
        assert_eq!(detached[0].min, [8, 11, 8]);
        assert_eq!(detached[0].voxels.len(), 4 * 4 * 17);
    }

    #[test]
    fn a_pillar_without_its_foot_does_not_hang_from_the_ceiling() {
        // Two brick walls with a slab across; a pillar in the middle hangs from it, 60 voxels down.
        let world = |class: u8| {
            World::new([3, 6, 1], move |x, y, z| {
                if y < 2 {
                    CLASS_GROUND
                } else if z < 4 && x < 40 && (y < 80 && !(4..36).contains(&x) || (76..80).contains(&y)) {
                    BRICK
                } else if z < 4 && (18..22).contains(&x) && (16..76).contains(&y) {
                    class
                } else {
                    CLASS_AIR
                }
            })
        };
        let lowest_left = |class: u8, limit: u16| {
            let world = world(class);
            let region = world.region(ALL_OPEN & !FACE_NEG_Y);
            let mut s = settings();
            s.max_span[class as usize] = limit;
            let mut analyzer = Analyzer::new();
            analyzer.analyze(&region, &s, &[Damage { center: [20.0, 12.0, 2.0], radius: 6.0 }]);
            analyzer.clusters().iter().filter(|c| c.kind == ClusterKind::Overstressed).map(|c| c.voxels.len()).sum::<usize>()
        };
        // Brick reaches 40: 15 or 16 across the slab leave 12 rows hanging, the rest falls.
        let fallen = lowest_left(BRICK, 40);
        assert!((46 * 16..=50 * 16).contains(&fallen), "{fallen}");
        assert_eq!(lowest_left(CONCRETE, 160), 0); // a metal rod holds
    }

    #[test]
    fn a_structure_over_the_budget_is_still_checked_near_the_damage() {
        // A long brick hall (two walls and a roof); a pillar hanging from the roof lost its foot.
        let world = World::new([3, 6, 16], |x, y, z| {
            if y < 2 {
                CLASS_GROUND
            } else if x < 40 && (y < 80 && !(4..36).contains(&x) || (76..80).contains(&y)) {
                BRICK
            } else if (126..130).contains(&z) && (18..22).contains(&x) && (16..76).contains(&y) {
                BRICK
            } else {
                CLASS_AIR
            }
        });
        let region = world.region(ALL_OPEN & !FACE_NEG_Y);
        let mut s = settings();
        s.max_structure_voxels = 60_000; // the hall has about 200 000
        let mut analyzer = Analyzer::new();
        analyzer.analyze(&region, &s, &[Damage { center: [20.0, 12.0, 128.0], radius: 6.0 }]);
        let fallen: usize =
            analyzer.clusters().iter().filter(|c| c.kind == ClusterKind::Overstressed).map(|c| c.voxels.len()).sum();
        assert!((40 * 16..=55 * 16).contains(&fallen), "{fallen}");
    }

    #[test]
    fn a_long_cantilever_breaks_at_its_span() {
        // Column on ground, a brick beam 60 voxels long at the top.
        let world = World::new([5, 3, 1], |x, y, z| {
            if y < 2 {
                CLASS_GROUND
            } else if z < 4 && ((x < 4 && y < 40) || (x < 64 && (36..40).contains(&y))) {
                BRICK
            } else {
                CLASS_AIR
            }
        });
        let region = world.region(ALL_OPEN & !FACE_NEG_Y);
        let mut analyzer = Analyzer::new();
        analyzer.analyze(&region, &settings(), &[Damage { center: [30.0, 38.0, 2.0], radius: 6.0 }]);
        let broken: Vec<_> = analyzer.clusters().iter().filter(|c| c.kind == ClusterKind::Overstressed).collect();
        assert_eq!(broken.len(), 1);
        assert_eq!(broken[0].min[0], 44); // 40 voxels from the column's face at x = 3
        assert_eq!(broken[0].voxels.len(), 20 * 4 * 4);

        // The same if the budget ends before the free end: that does not hold anything.
        let s = Settings { max_structure_voxels: 800, ..settings() };
        analyzer.analyze(&region, &s, &[Damage { center: [12.0, 38.0, 2.0], radius: 6.0 }]);
        let broken: usize = analyzer.clusters().iter().map(|c| c.voxels.len()).sum();
        assert_eq!(broken, 20 * 4 * 4);
    }

    #[test]
    fn unknown_content_anchors_and_solid_blocks_anchor() {
        // A floating brick slab touching an unknown block is not detached.
        let mut data = vec![Block::Uniform(CLASS_AIR); 2];
        let slab: Vec<u8> = (0..16 * 16 * 16).map(|i| if (i / 256) == 8 { BRICK } else { CLASS_AIR }).collect();
        data[0] = Block::Dense(&slab);
        data[1] = Block::Uniform(CLASS_UNKNOWN);
        let region = Region::new([0; 3], [2, 1, 1], 16, data, ALL_OPEN).unwrap();
        let mut analyzer = Analyzer::new();
        analyzer.analyze(&region, &settings(), &[Damage { center: [8.0, 8.5, 8.0], radius: 4.0 }]);
        assert!(analyzer.clusters().iter().all(|c| c.kind != ClusterKind::Detached));

        // The same slab touching a solid uniform block is anchored too.
        let data = vec![Block::Dense(&slab), Block::Uniform(CLASS_GROUND)];
        let region = Region::new([0; 3], [2, 1, 1], 16, data, ALL_OPEN).unwrap();
        analyzer.analyze(&region, &settings(), &[Damage { center: [8.0, 8.5, 8.0], radius: 4.0 }]);
        assert!(analyzer.clusters().iter().all(|c| c.kind != ClusterKind::Detached));
    }

    /// Tiny deterministic PRNG for property tests (no external crates).
    struct Rng(u64);
    impl Rng {
        fn next(&mut self) -> u64 {
            self.0 = self.0.wrapping_add(0x9E37_79B9_7F4A_7C15);
            let mut z = self.0;
            z = (z ^ (z >> 30)).wrapping_mul(0xBF58_476D_1CE4_E5B9);
            z = (z ^ (z >> 27)).wrapping_mul(0x94D0_49BB_1331_11EB);
            z ^ (z >> 31)
        }
        fn below(&mut self, n: u64) -> u64 {
            self.next() % n
        }
    }

    #[test]
    fn property_detached_clusters_are_connected_disjoint_and_ungrounded() {
        for case in 0..40u64 {
            let mut rng = Rng(case * 7919 + 1);
            // Random brick boxes floating or standing on a ground layer.
            let boxes: Vec<([i32; 3], [i32; 3])> = (0..12)
                .map(|_| {
                    let min = [rng.below(40) as i32, 2 + rng.below(30) as i32, rng.below(40) as i32];
                    let size = [1 + rng.below(8) as i32, 1 + rng.below(8) as i32, 1 + rng.below(8) as i32];
                    (min, size)
                })
                .collect();
            let world = World::new([3, 3, 3], |x, y, z| {
                if y < 2 {
                    return CLASS_GROUND;
                }
                for (min, size) in &boxes {
                    if (0..3).all(|a| [x, y, z][a] >= min[a] && [x, y, z][a] < min[a] + size[a]) {
                        return BRICK;
                    }
                }
                CLASS_AIR
            });
            let region = world.region(ALL_OPEN & !FACE_NEG_Y);
            let mut analyzer = Analyzer::new();
            analyzer.analyze(&region, &settings(), &[Damage { center: [24.0, 20.0, 24.0], radius: 40.0 }]);

            let mut owner: CoordSet = CoordSet::default();
            for cluster in analyzer.clusters() {
                let set: CoordSet = cluster.voxels.iter().copied().collect();
                assert_eq!(set.len(), cluster.voxels.len(), "case {case}: duplicate voxel in a cluster");
                for v in &cluster.voxels {
                    assert!(owner.insert(*v), "case {case}: voxel in two clusters");
                    assert!(is_solid(region.class_at(*v)), "case {case}: cluster voxel is not solid");
                    for a in 0..3 {
                        assert!(v[a] >= cluster.min[a] && v[a] < cluster.min[a] + cluster.size[a] as i32);
                    }
                }
                if cluster.kind == ClusterKind::Detached {
                    // Connected, and no voxel touches ground or a solid voxel outside the cluster.
                    for v in &cluster.voxels {
                        for s in STEPS {
                            let n = [v[0] + s[0], v[1] + s[1], v[2] + s[2]];
                            let c = region.class_at(n);
                            assert!(c != CLASS_GROUND, "case {case}: detached cluster touches ground");
                            if is_solid(c) {
                                assert!(set.contains(&n), "case {case}: detached cluster touches other solid");
                            }
                        }
                    }
                }
            }
        }
    }

    #[test]
    fn reusing_an_analyzer_gives_the_same_result() {
        let world = World::new([2, 2, 2], |x, y, z| {
            if y < 4 {
                CLASS_GROUND
            } else if (8..12).contains(&x) && (8..12).contains(&z) && y != 10 && y < 28 {
                BRICK
            } else {
                CLASS_AIR
            }
        });
        let region = world.region(ALL_OPEN & !FACE_NEG_Y);
        let damage = [Damage { center: [10.0, 10.5, 10.0], radius: 3.0 }];
        let mut analyzer = Analyzer::new();
        analyzer.analyze(&region, &settings(), &damage);
        let first: Vec<usize> = analyzer.clusters().iter().map(|c| c.voxels.len()).collect();
        analyzer.analyze(&region, &settings(), &damage);
        let second: Vec<usize> = analyzer.clusters().iter().map(|c| c.voxels.len()).collect();
        assert_eq!(first, second);
    }
}
