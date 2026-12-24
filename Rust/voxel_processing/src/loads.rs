//! Load-bearing check: does what is left of a structure still carry the weight above it?
//!
//! The structure is cut into horizontal slices; the connected areas of each slice are the nodes of
//! a graph, the contact areas between slices its edges. For every horizontal cut, everything above
//! it that has no support of its own rests on the contact area at the cut. That area is treated as
//! one stiff cross-section carrying the weight `W` at its center of mass:
//!
//! ```text
//! stress = W / A  +  bending (W times the distance between the load and the section's center)
//! ```
//!
//! So a tower stands on a thick base, and on a base with a hole in it, but tips over once so much
//! of one side is missing that the rest is overloaded; the heavier the part above, the sooner.
//! The most overloaded cut breaks first: a thin layer is crushed and the part above falls. Then the
//! rest is checked again, without that weight.

use std::collections::HashMap;

use crate::structure::{DOWN, HOLDS, UP};

const NONE: u32 = u32::MAX;
const GRAVITY: f64 = 9.81;
/// Breaking parts are taken off one after another, at most this many per analysis.
const MAX_ROUNDS: usize = 12;
/// Tensile strength relative to the compressive one.
const TENSION_FACTOR: f64 = 0.5;
/// Parts smaller than this are left alone.
const MIN_PART_VOXELS: u32 = 8;

/// Eight directions (45 degrees apart) in which the extent of a section is recorded.
const D: f64 = std::f64::consts::FRAC_1_SQRT_2;
const DIRECTIONS: [[f64; 2]; 8] =
    [[1.0, 0.0], [D, D], [0.0, 1.0], [-D, D], [-1.0, 0.0], [-D, -D], [0.0, -1.0], [D, -D]];

/// Physical properties per voxel class.
#[derive(Clone, Debug)]
pub struct LoadProperties {
    /// Edge length of a voxel in meters.
    pub voxel_size: f64,
    /// Density per class, kg/m^3.
    pub density: [f32; 256],
    /// Stress per class at which it breaks, Pa.
    pub strength: [f32; 256],
}

/// The voxels to check, one entry per member in every slice.
pub(crate) struct Structure<'a> {
    pub members: &'a [[i32; 3]],
    /// Member numbers of the six neighbours ([`HOLDS`] and above: none).
    pub near: &'a [[u32; 6]],
    pub classes: &'a [u8],
    pub supported: &'a [bool],
    /// Members that broke off before are left out.
    pub standing: &'a [bool],
}

/// One part that breaks off, and the thin layer crushed under it (member numbers).
pub(crate) struct Overload {
    pub fallen: Vec<u32>,
    pub crushed: Vec<u32>,
}

#[derive(Clone, Copy, Default)]
struct Weight {
    voxels: u32,
    mass: f64,
    mx: f64,
    mz: f64,
}

impl Weight {
    fn add(&mut self, o: &Weight) {
        self.voxels = self.voxels.saturating_add(o.voxels);
        self.mass += o.mass;
        self.mx += o.mx;
        self.mz += o.mz;
    }
}

struct Node {
    layer: i32,
    weight: Weight,
    supported: bool,
    fallen: bool,
}

/// Contact area (or a sum of contact areas) with its moments, in voxel units.
#[derive(Clone, Copy)]
struct Section {
    n: f64,
    sx: f64,
    sz: f64,
    sxx: f64,
    szz: f64,
    sxz: f64,
    strength: f64,
    extent: [f64; 8],
}

impl Section {
    const EMPTY: Section =
        Section { n: 0.0, sx: 0.0, sz: 0.0, sxx: 0.0, szz: 0.0, sxz: 0.0, strength: 0.0, extent: [f64::MIN; 8] };

    fn add_cell(&mut self, x: f64, z: f64, strength: f64) {
        self.n += 1.0;
        self.sx += x;
        self.sz += z;
        self.sxx += x * x;
        self.szz += z * z;
        self.sxz += x * z;
        self.strength += strength;
        for (e, d) in self.extent.iter_mut().zip(DIRECTIONS) {
            *e = e.max(x * d[0] + z * d[1] + 0.5);
        }
    }

    fn add(&mut self, o: &Section) {
        self.n += o.n;
        self.sx += o.sx;
        self.sz += o.sz;
        self.sxx += o.sxx;
        self.szz += o.szz;
        self.sxz += o.sxz;
        self.strength += o.strength;
        for (e, v) in self.extent.iter_mut().zip(o.extent) {
            *e = e.max(v);
        }
    }

    /// Highest stress in the section relative to its strength (above 1 it breaks).
    fn utilization(&self, w: &Weight, voxel_size: f64) -> f64 {
        let (cx, cz) = (self.sx / self.n, self.sz / self.n);
        // Second moments about the center, including each cell's own (1/12).
        let ixx = self.sxx - self.n * cx * cx + self.n / 12.0;
        let izz = self.szz - self.n * cz * cz + self.n / 12.0;
        let ixz = self.sxz - self.n * cx * cz;
        let det = (ixx * izz - ixz * ixz).max(1e-9);
        let (ex, ez) = (w.mx / w.mass - cx, w.mz / w.mass - cz);
        // Stress gradient over the section, per unit of load.
        let (gx, gz) = ((izz * ex - ixz * ez) / det, (ixx * ez - ixz * ex) / det);
        let slope = (gx * gx + gz * gz).sqrt();
        let axial = 1.0 / self.n;
        let (mut compression, mut tension) = (axial, 0.0);
        if slope > 1e-12 {
            let toward = self.reach(gx / slope, gz / slope, cx, cz);
            let away = self.reach(-gx / slope, -gz / slope, cx, cz);
            compression = axial + slope * toward;
            tension = slope * away - axial;
        }
        let force = w.mass * GRAVITY / (voxel_size * voxel_size);
        let strength = self.strength / self.n;
        force * compression.max(tension / TENSION_FACTOR) / strength
    }

    /// Distance from the center to the edge of the section in the recorded direction nearest to (x, z).
    fn reach(&self, x: f64, z: f64, cx: f64, cz: f64) -> f64 {
        let mut best = (f64::MIN, 0.0);
        for (e, d) in self.extent.iter().zip(DIRECTIONS) {
            let along = d[0] * x + d[1] * z;
            if along > best.0 {
                best = (along, e - (cx * d[0] + cz * d[1]));
            }
        }
        best.1
    }
}

struct Contact {
    upper: u32,
    lower: u32,
    section: Section,
}

struct UnionFind {
    parent: Vec<u32>,
    weight: Vec<Weight>,
    supported: Vec<bool>,
}

impl UnionFind {
    fn new(nodes: &[Node]) -> Self {
        Self {
            parent: (0..nodes.len() as u32).collect(),
            weight: nodes.iter().map(|n| n.weight).collect(),
            supported: nodes.iter().map(|n| n.supported).collect(),
        }
    }

    fn find(&mut self, mut a: u32) -> u32 {
        while self.parent[a as usize] != a {
            let up = self.parent[self.parent[a as usize] as usize];
            self.parent[a as usize] = up;
            a = up;
        }
        a
    }

    fn union(&mut self, a: u32, b: u32) {
        let (a, b) = (self.find(a), self.find(b));
        if a == b {
            return;
        }
        let (keep, gone) = if self.weight[a as usize].voxels >= self.weight[b as usize].voxels { (a, b) } else { (b, a) };
        self.parent[gone as usize] = keep;
        let w = self.weight[gone as usize];
        self.weight[keep as usize].add(&w);
        self.supported[keep as usize] |= self.supported[gone as usize];
    }
}

/// Finds the parts that break off because the material under them cannot carry them.
pub(crate) fn find_overloaded(structure: &Structure<'_>, properties: &LoadProperties) -> Vec<Overload> {
    let Structure { members, near, classes, supported, standing } = *structure;
    let mut out = Vec::new();
    let neighbour = |i: u32, direction: usize| {
        let n = near[i as usize][direction];
        if n < HOLDS && standing[n as usize] { n } else { NONE }
    };

    // Members by layer, lowest first, so that node numbers rise with the layer.
    let (Some(lowest), Some(highest)) = (members.iter().map(|m| m[1]).min(), members.iter().map(|m| m[1]).max()) else {
        return out;
    };
    let mut starts = vec![0usize; (highest - lowest) as usize + 2];
    let alive = || (0..members.len() as u32).filter(|&i| standing[i as usize]);
    for i in alive() {
        starts[(members[i as usize][1] - lowest) as usize + 1] += 1;
    }
    for layer in 1..starts.len() {
        starts[layer] += starts[layer - 1];
    }
    let mut order = vec![0u32; starts[starts.len() - 1]];
    for i in alive() {
        let place = &mut starts[(members[i as usize][1] - lowest) as usize];
        order[*place] = i;
        *place += 1;
    }

    // Nodes: connected areas within one layer.
    let voxel_volume = properties.voxel_size.powi(3);
    let mut node_of = vec![NONE; members.len()];
    let mut nodes: Vec<Node> = Vec::new();
    let mut stack: Vec<u32> = Vec::new();
    for &start in &order {
        if node_of[start as usize] != NONE {
            continue;
        }
        let id = nodes.len() as u32;
        let mut node =
            Node { layer: members[start as usize][1], weight: Weight::default(), supported: false, fallen: false };
        node_of[start as usize] = id;
        stack.push(start);
        while let Some(i) = stack.pop() {
            let m = members[i as usize];
            let mass = properties.density[classes[i as usize] as usize] as f64 * voxel_volume;
            node.weight.add(&Weight { voxels: 1, mass, mx: mass * m[0] as f64, mz: mass * m[2] as f64 });
            node.supported |= supported[i as usize];
            for direction in (0..6).filter(|&d| d != UP && d != DOWN) {
                let n = neighbour(i, direction);
                if n != NONE && node_of[n as usize] == NONE {
                    node_of[n as usize] = id;
                    stack.push(n);
                }
            }
        }
        nodes.push(node);
    }

    // Contacts between neighbouring layers.
    let mut contact_index: HashMap<(u32, u32), usize> = HashMap::new();
    let mut contacts: Vec<Contact> = Vec::new();
    let mut last = ((NONE, NONE), 0usize);
    for &i in &order {
        let m = members[i as usize];
        let below = neighbour(i, DOWN);
        if below == NONE {
            continue;
        }
        let key = (node_of[i as usize], node_of[below as usize]);
        if last.0 != key {
            let slot = *contact_index.entry(key).or_insert_with(|| {
                contacts.push(Contact { upper: key.0, lower: key.1, section: Section::EMPTY });
                contacts.len() - 1
            });
            last = (key, slot);
        }
        let strength =
            properties.strength[classes[i as usize] as usize].min(properties.strength[classes[below as usize] as usize]);
        contacts[last.1].section.add_cell(m[0] as f64, m[2] as f64, strength as f64);
    }
    contacts.sort_by_key(|c| (c.upper, c.lower));
    let mut links: Vec<Vec<u32>> = vec![Vec::new(); nodes.len()]; // node -> its contacts
    for (i, c) in contacts.iter().enumerate() {
        links[c.upper as usize].push(i as u32);
        links[c.lower as usize].push(i as u32);
    }

    for _ in 0..MAX_ROUNDS {
        let Some(weakest) = most_overloaded(&nodes, &contacts, &links, properties.voxel_size) else {
            break;
        };
        // Everything connected to the part above the cut falls.
        let cut = nodes[weakest as usize].layer;
        let mut falling = vec![weakest];
        nodes[weakest as usize].fallen = true;
        let mut next = 0;
        while next < falling.len() {
            let a = falling[next];
            next += 1;
            for &l in &links[a as usize] {
                let c = &contacts[l as usize];
                let b = if c.upper == a { c.lower } else { c.upper };
                if nodes[b as usize].layer >= cut && !nodes[b as usize].fallen {
                    nodes[b as usize].fallen = true;
                    falling.push(b);
                }
            }
        }
        // So does what only hung from it.
        let mut held: Vec<bool> = nodes.iter().map(|n| n.supported && !n.fallen).collect();
        let mut queue: Vec<u32> = (0..nodes.len() as u32).filter(|&n| held[n as usize]).collect();
        while let Some(a) = queue.pop() {
            for &l in &links[a as usize] {
                let c = &contacts[l as usize];
                let b = if c.upper == a { c.lower } else { c.upper };
                if !nodes[b as usize].fallen && !held[b as usize] {
                    held[b as usize] = true;
                    queue.push(b);
                }
            }
        }
        for n in 0..nodes.len() {
            if !nodes[n].fallen && !held[n] {
                nodes[n].fallen = true;
                falling.push(n as u32);
            }
        }

        // Crush a thin layer over the cut, thicker for bigger sections.
        let mut in_part = vec![false; nodes.len()];
        for &n in &falling {
            in_part[n as usize] = true;
        }
        let part: Vec<u32> = order.iter().copied().filter(|&i| in_part[node_of[i as usize] as usize]).collect();
        let on_section = |i: u32| {
            let below = neighbour(i, DOWN);
            members[i as usize][1] == cut && below != NONE && !nodes[node_of[below as usize] as usize].fallen
        };
        let section: Vec<u32> = part.iter().copied().filter(|&i| on_section(i)).collect();
        let depth = ((section.len() as f64).sqrt() / 6.0).clamp(1.0, 4.0) as i32;
        let mut crushed_ids: Vec<u32> = Vec::new();
        for &i in &section {
            let mut above = i;
            for _ in 0..depth {
                if above == NONE || !in_part[node_of[above as usize] as usize] {
                    break;
                }
                crushed_ids.push(above);
                above = neighbour(above, UP);
            }
        }
        if crushed_ids.len() * 2 > part.len() {
            crushed_ids.clear();
        }
        crushed_ids.sort_unstable();
        out.push(Overload {
            fallen: part.iter().copied().filter(|i| crushed_ids.binary_search(i).is_err()).collect(),
            crushed: crushed_ids,
        });
    }
    out
}

/// A node directly above the most overloaded cut, if any cut is loaded beyond its strength.
fn most_overloaded(nodes: &[Node], contacts: &[Contact], links: &[Vec<u32>], voxel_size: f64) -> Option<u32> {
    let standing = |c: &Contact| !nodes[c.upper as usize].fallen && !nodes[c.lower as usize].fallen;

    // From the bottom up: is a node held from below (through nodes no higher than itself)? If not,
    // it hangs, and its weight counts for whatever it hangs from.
    let mut below = UnionFind::new(nodes);
    let mut held_from_below: Vec<(bool, u32, Weight)> = Vec::with_capacity(nodes.len());
    let mut start = 0;
    while start < nodes.len() {
        let end = start + nodes[start..].iter().take_while(|n| n.layer == nodes[start].layer).count();
        for n in start..end {
            for &l in &links[n] {
                let c = &contacts[l as usize];
                if c.upper as usize == n && standing(c) {
                    below.union(c.upper, c.lower);
                }
            }
        }
        for n in start..end {
            let root = below.find(n as u32);
            held_from_below.push((below.supported[root as usize], root, below.weight[root as usize]));
        }
        start = end;
    }

    // From the top down: the parts above each cut and the section they rest on.
    let mut above = UnionFind::new(nodes);
    let mut worst: Option<(f64, u32)> = None;
    let mut end = nodes.len();
    while end > 0 {
        let layer = nodes[end - 1].layer;
        let start = end - nodes[..end].iter().rev().take_while(|n| n.layer == layer).count();
        for n in start..end {
            for &l in &links[n] {
                let c = &contacts[l as usize];
                if c.lower as usize == n && standing(c) {
                    above.union(c.upper, c.lower);
                }
            }
        }
        let mut cuts: HashMap<u32, (Section, Weight, Vec<u32>, u32)> = HashMap::new();
        for n in start..end {
            if nodes[n].fallen {
                continue;
            }
            let root = above.find(n as u32);
            if above.supported[root as usize] {
                continue; // part of it stands on the ground itself
            }
            let cut = cuts
                .entry(root)
                .or_insert_with(|| (Section::EMPTY, above.weight[root as usize], Vec::new(), n as u32));
            for &l in &links[n] {
                let c = &contacts[l as usize];
                if c.upper as usize != n || !standing(c) {
                    continue;
                }
                let (held, hanging, weight) = held_from_below[c.lower as usize];
                if held {
                    cut.0.add(&c.section);
                } else if !cut.2.contains(&hanging) {
                    cut.2.push(hanging);
                    cut.1.add(&weight);
                }
            }
        }
        for (section, weight, _, node) in cuts.into_values() {
            if section.n < 1.0 || weight.voxels < MIN_PART_VOXELS || section.strength <= 0.0 {
                continue;
            }
            let u = section.utilization(&weight, voxel_size);
            // Ties are broken by node number, so results do not depend on hash order.
            if u > 1.0 && worst.is_none_or(|(w, n)| u > w || (u == w && node < n)) {
                worst = Some((u, node));
            }
        }
        end = start;
    }
    worst.map(|(_, node)| node)
}
