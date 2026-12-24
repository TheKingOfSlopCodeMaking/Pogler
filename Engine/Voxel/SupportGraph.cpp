#include "Voxel/SupportGraph.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <numeric>
#include <tuple>
#include <unordered_set>

#include "Core/Time.h"
#include "Voxel/VoxelConstants.h"

namespace nova::voxel {
namespace {

constexpr f32 kGravity = 9.81f;
constexpr u32 kFaceCells = static_cast<u32>(kChunkEdge) * kChunkEdge;
// What is held from the side or from above is held by the tension and shear its material can take.
constexpr i32 kCrushedHeight = 14;  // voxels at the foot of an overloaded part that become rubble: 35 cm
constexpr f32 kSideStrength = 0.3f;
constexpr u32 kMaxRounds = 24; // each lets what rested on broken parts lean on something else, or break too

static_assert(kChunkEdge == 32, "rows are handled as 32 bit masks");

u32 Root(std::vector<u32>& parent, u32 a) {
    while (parent[a] != a) {
        parent[a] = parent[parent[a]];
        a = parent[a];
    }
    return a;
}

} // namespace

SupportGraph::SupportGraph(const MaterialRegistry& materials) {
    constexpr f32 kVolume = kDefaultVoxelSize * kDefaultVoxelSize * kDefaultVoxelSize;
    for (const MaterialDesc& m : materials.All()) {
        m_materials.push_back({m.ground, m.density * kVolume, m.bearingStrengthKPa * 1000.0f, m.maxSpanVoxels});
    }
}

u32 SupportGraph::Label(const Chunk& chunk, std::vector<MaterialId>& materials, std::vector<u16>& labels) {
    materials.resize(static_cast<size_t>(kChunkVolume));
    labels.assign(static_cast<size_t>(kChunkVolume), 0);
    chunk.DecodeMaterials(materials);

    // Runs of solid voxels along x; runs that touch in a neighbouring row belong together.
    struct Run {
        u32 mask;
        u16 row;
        u8 first, length;
    };
    thread_local std::vector<Run> runs;
    thread_local std::vector<u32> parent;
    std::array<u32, kFaceCells + 1> rowStart{};
    runs.clear();
    parent.clear();
    for (u32 row = 0; row < kFaceCells; ++row) { // z + 32 * y
        rowStart[row] = static_cast<u32>(runs.size());
        u32 solid = 0;
        const MaterialId* m = materials.data() + static_cast<size_t>(row) * kChunkEdge;
        for (u32 x = 0; x < 32; ++x) {
            solid |= static_cast<u32>(m[x] != kAirMaterial) << x;
        }
        while (solid != 0) {
            const u32 first = static_cast<u32>(std::countr_zero(solid));
            const u32 length = static_cast<u32>(std::countr_one(solid >> first));
            const u32 mask = (length == 32 ? ~0u : (1u << length) - 1u) << first;
            solid &= ~mask;
            const u32 id = static_cast<u32>(runs.size());
            runs.push_back({mask, static_cast<u16>(row), static_cast<u8>(first), static_cast<u8>(length)});
            parent.push_back(id);
            const auto touch = [&](u32 other) {
                for (u32 r = rowStart[other]; r < rowStart[other + 1]; ++r) {
                    if (runs[r].mask & mask) {
                        const u32 a = Root(parent, r), b = Root(parent, id);
                        parent[std::max(a, b)] = std::min(a, b);
                    }
                }
            };
            if (row % 32 != 0) {
                touch(row - 1);
            }
            if (row >= 32) {
                touch(row - 32);
            }
        }
        rowStart[row + 1] = static_cast<u32>(runs.size());
    }
    u32 count = 0;
    thread_local std::vector<u16> number;
    number.assign(runs.size(), 0);
    for (u32 r = 0; r < runs.size(); ++r) {
        const u32 root = Root(parent, r);
        if (number[root] == 0) {
            number[root] = static_cast<u16>(++count); // at most 16384 parts: a checkerboard
        }
        u16* out = labels.data() + static_cast<size_t>(runs[r].row) * kChunkEdge + runs[r].first;
        std::fill_n(out, runs[r].length, number[root]);
    }
    return count;
}

void SupportGraph::FindParts(Entry& entry, std::vector<MaterialId>& materials, std::vector<u16>& labels) const {
    entry.parts.clear();
    for (auto& face : entry.faces) {
        face.clear();
    }
    static const Properties kUnknownMaterial{false, 0.03f, 300'000.0f, 40.0f};
    const auto of = [&](MaterialId m) -> const Properties& { return m < m_materials.size() ? m_materials[m] : kUnknownMaterial; };
    entry.full = entry.chunk->IsUniform();
    if (entry.full) {
        const Properties& p = of(entry.chunk->Get(0, 0, 0).material);
        entry.parts.push_back({static_cast<u32>(kChunkVolume), p.mass * static_cast<f32>(kChunkVolume), p.strength, p.span, p.ground, 0});
        return;
    }
    entry.parts.resize(Label(*entry.chunk, materials, labels));
    for (Part& p : entry.parts) {
        p.lowest = kChunkEdge - 1;
    }
    for (size_t i = 0; i < labels.size(); ++i) {
        if (labels[i] == 0) {
            continue;
        }
        Part& part = entry.parts[labels[i] - 1u];
        const Properties& p = of(materials[i]);
        ++part.voxels;
        part.mass += p.mass;
        part.strength += p.strength;
        part.span += p.span;
        part.ground |= p.ground;
        part.lowest = std::min(part.lowest, static_cast<i8>(i / kFaceCells));
    }
    for (Part& p : entry.parts) {
        p.strength /= static_cast<f32>(p.voxels);
        p.span /= static_cast<f32>(p.voxels);
    }
    // Faces in the order of kFaceNeighbors: +x -x +y -y +z -z.
    for (u32 f = 0; f < 6; ++f) {
        const u32 axis = f / 2;
        const i32 at = f % 2 == 0 ? kChunkEdge - 1 : 0;
        std::vector<u16> face(kFaceCells);
        u32 any = 0;
        for (i32 v = 0; v < kChunkEdge; ++v) {
            for (i32 u = 0; u < kChunkEdge; ++u) {
                const size_t i = axis == 0 ? Chunk::Index(at, v, u) : axis == 1 ? Chunk::Index(u, at, v) : Chunk::Index(u, v, at);
                const u16 label = labels[i];
                face[static_cast<size_t>(u + kChunkEdge * v)] = label;
                any |= label;
            }
        }
        if (any != 0) {
            entry.faces[f] = std::move(face);
        }
    }
}

void SupportGraph::Connect(u32 index, u32 axis) {
    static constexpr std::array<ChunkCoord, 3> kNext{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
    Entry& a = m_entries[index];
    std::vector<Link>& links = a.links[axis];
    links.clear();
    a.next[axis] = Find(a.coord + kNext[axis]);
    if (a.next[axis] == kNone) {
        return;
    }
    const Entry& b = m_entries[a.next[axis]];
    const std::vector<u16>& here = a.faces[axis * 2];
    const std::vector<u16>& there = b.faces[axis * 2 + 1];
    if ((!a.full && here.empty()) || (!b.full && there.empty())) {
        return;
    }
    if (a.full && b.full) {
        links.push_back({0, 0, kFaceCells});
        return;
    }
    // Sorted, because there may be as many pairs as cells (crumbs).
    std::array<u32, kFaceCells> pairs;
    size_t count = 0;
    bool same = true;
    for (size_t i = 0; i < kFaceCells; ++i) {
        const u32 from = a.full ? 1u : here[i];
        const u32 to = b.full ? 1u : there[i];
        if (from != 0 && to != 0) {
            pairs[count] = (from - 1) << 16 | (to - 1);
            same = same && pairs[count] == pairs[0];
            ++count;
        }
    }
    if (!same) {
        std::sort(pairs.begin(), pairs.begin() + static_cast<std::ptrdiff_t>(count));
    }
    for (size_t i = 0; i < count; ++i) {
        if (i == 0 || pairs[i] != pairs[i - 1]) {
            links.push_back({static_cast<u16>(pairs[i] >> 16), static_cast<u16>(pairs[i] & 0xFFFF), 0});
        }
        ++links.back().area;
    }
}

void SupportGraph::Update(std::span<const Change> changes) {
    std::vector<MaterialId> materials;
    std::vector<u16> labels;
    for (const Change& change : changes) {
        u32 index = Find(change.coord);
        if (!change.chunk || change.chunk->IsEmpty()) {
            if (index != kNone) {
                m_entries[index] = {};
                m_free.push_back(index);
                m_index.erase(change.coord);
            }
            continue;
        }
        if (index == kNone) {
            if (m_free.empty()) {
                index = static_cast<u32>(m_entries.size());
                m_entries.emplace_back();
            } else {
                index = m_free.back();
                m_free.pop_back();
            }
            m_entries[index].coord = change.coord;
            m_index.emplace(change.coord, index);
        }
        Entry& entry = m_entries[index];
        entry.version = change.version;
        entry.chunk = change.chunk;
        FindParts(entry, materials, labels);
    }
    std::unordered_set<ChunkCoord, ChunkCoordHash> done[3];
    static constexpr std::array<ChunkCoord, 3> kPrevious{{{-1, 0, 0}, {0, -1, 0}, {0, 0, -1}}};
    for (const Change& change : changes) {
        for (u32 axis = 0; axis < 3; ++axis) {
            for (const ChunkCoord c : {change.coord, change.coord + kPrevious[axis]}) {
                if (const u32 index = Find(c); index != kNone && done[axis].insert(c).second) {
                    Connect(index, axis);
                }
            }
        }
    }
}

SupportGraph::Report SupportGraph::FindFalling(const Settings& settings) const {
    const Stopwatch clock;
    Report report;
    report.chunks = static_cast<u32>(m_index.size());

    // Nodes: the parts, chunk after chunk.
    std::vector<u32> base(m_entries.size() + 1, 0);
    for (size_t e = 0; e < m_entries.size(); ++e) {
        base[e + 1] = base[e] + static_cast<u32>(m_entries[e].parts.size());
    }
    const u32 count = base.back();
    report.parts = count;
    std::vector<const Part*> parts(count);
    std::vector<u32> chunkOf(count);
    std::vector<u8> stands(count, 0);
    std::vector<u8> strong(count, 0);

    // Links both ways, sorted by node. Direction: how the other end is reached.
    enum Way : u8 { kUp, kDown, kSide };
    struct Edge {
        u32 to;
        u32 area;
        Way way;
    };
    std::vector<u32> start(count + 1, 0);
    for (size_t e = 0; e < m_entries.size(); ++e) {
        for (u32 axis = 0; axis < 3; ++axis) {
            for (const Link& l : m_entries[e].links[axis]) {
                ++start[base[e] + l.from + 1];
                ++start[base[m_entries[e].next[axis]] + l.to + 1];
            }
        }
    }
    std::partial_sum(start.begin(), start.end(), start.begin());
    std::vector<Edge> edges(start.back());
    std::vector<u32> fill(start.begin(), start.end() - 1);
    for (size_t e = 0; e < m_entries.size(); ++e) {
        const Entry& entry = m_entries[e];

        const bool isStrong = settings.strong && !settings.strong->empty() && settings.strong->contains(entry.coord);
        for (size_t p = 0; p < entry.parts.size(); ++p) {
            const u32 n = base[e] + static_cast<u32>(p);
            parts[n] = &entry.parts[p];
            chunkOf[n] = static_cast<u32>(e);
            strong[n] = isStrong;
            stands[n] = entry.coord.y * kChunkEdge + entry.parts[p].lowest < settings.groundY;
        }
        for (u32 axis = 0; axis < 3; ++axis) {
            for (const Link& l : entry.links[axis]) {
                const u32 a = base[e] + l.from, b = base[entry.next[axis]] + l.to;
                edges[fill[a]++] = {b, l.area, axis == 1 ? kUp : kSide};
                edges[fill[b]++] = {a, l.area, axis == 1 ? kDown : kSide};
            }
        }
        // Beyond the loaded world: unknown, taken for a support.
        if (entry.parts.empty() || !settings.isKnown) {
            continue;
        }
        for (u32 f = 0; f < 6; ++f) {
            if (f == 2 || f == 3 || (!entry.full && entry.faces[f].empty())) {
                continue; // above is the sky, below the ground
            }
            const ChunkCoord c = entry.coord + kFaceNeighbors[f];
            if (Find(c) != kNone || settings.isKnown(c)) {
                continue;
            }
            if (entry.full) {
                stands[base[e]] = 1;
            } else {
                for (const u16 label : entry.faces[f]) {
                    if (label != 0) {
                        stands[base[e] + label - 1u] = 1;
                    }
                }
            }
        }
    }

    constexpr u16 kUnreached = 0xFFFF;
    constexpr u8 kSound = 0, kTooHeavy = 1;
    std::vector<u16> reach(count);  // chunks sideways from what stands below
    std::vector<u32> place(count);  // in `order`
    std::vector<u32> order;         // supports before what they carry
    std::vector<u8> broken(count, kSound);
    std::vector<f32> load(count);
    std::vector<std::vector<u32>> open(1);
    for (u32 round = 0; round < kMaxRounds; ++round) {
        report.rounds = round + 1;
        std::fill(reach.begin(), reach.end(), kUnreached);
        std::fill(place.begin(), place.end(), kNone);
        order.clear();
        for (auto& list : open) {
            list.clear();
        }
        for (u32 n = 0; n < count; ++n) {
            if (stands[n]) {
                reach[n] = 0;
                open[0].push_back(n);
            }
        }
        for (size_t level = 0; level < open.size(); ++level) {
            for (size_t i = 0; i < open[level].size(); ++i) {
                const u32 a = open[level][i];
                if (place[a] != kNone) {
                    continue; // had a shorter way
                }
                place[a] = static_cast<u32>(order.size());
                order.push_back(a);
                for (u32 k = start[a]; k < start[a + 1]; ++k) {
                    const Edge& edge = edges[k];
                    const u32 b = edge.to;
                    const bool free = edge.way == kUp || (parts[a]->ground && parts[b]->ground);
                    const u16 there = static_cast<u16>(level + (free ? 0 : 1));
                    if (broken[b] != kSound || there >= reach[b]) {
                        continue;
                    }
                    if (!parts[b]->ground && !strong[b]) {
                        // Half a chunk either way is as exact as it gets.
                        const f32 span = (static_cast<f32>(there) - 1.0f) * static_cast<f32>(kChunkEdge);
                        if (span > settings.spanFactor * parts[b]->span) {
                            continue;
                        }
                    }
                    reach[b] = there;
                    if (open.size() <= there) {
                        open.resize(there + size_t{1});
                    }
                    open[there].push_back(b);
                }
            }
        }

        // The weight goes back the same way, shared among all that held a part before it was reached.
        report.worstSpan = report.worstLoad = 0.0f;
        for (const u32 n : order) {
            load[n] = parts[n]->mass;
        }
        bool more = false;
        for (size_t i = order.size(); i-- > 0;) {
            const u32 n = order[i];
            const Part& part = *parts[n];
            if (!part.ground && !strong[n] && reach[n] > 1 && part.span > 0.0f) {
                report.worstSpan = std::max(report.worstSpan, static_cast<f32>((reach[n] - 1) * kChunkEdge) / part.span);
            }
            if (stands[n]) {
                continue;
            }
            f32 strength = 0.0f; // N
            const auto share = [&](const Edge& e) {
                const f32 weaker = part.ground ? parts[e.to]->strength : parts[e.to]->ground ? part.strength : std::min(part.strength, parts[e.to]->strength);
                return static_cast<f32>(e.area) * weaker * (e.way == kDown ? 1.0f : kSideStrength) * (kDefaultVoxelSize * kDefaultVoxelSize);
            };
            // Down, or sideways to what is nearer to a support. Not to neighbours just as far from one: the
            // weight of a whole bridge would gather in whichever of them came first.
            const auto carries = [&](const Edge& e) {
                return place[e.to] < place[n] && (e.way == kDown || reach[e.to] < reach[n] || (part.ground && parts[e.to]->ground));
            };
            bool onGround = false;
            for (u32 k = start[n]; k < start[n + 1]; ++k) {
                const Edge& e = edges[k];
                if (carries(e)) {
                    strength += share(e);
                    onGround |= part.ground && parts[e.to]->ground;
                }
            }
            if (onGround || strength <= 0.0f) {
                continue; // soil carries anything
            }
            const f32 used = load[n] * kGravity / strength;
            if (!strong[n]) {
                if (used > settings.loadFactor) {
                    broken[n] = kTooHeavy;
                    more = true;
                    continue; // what it carried has to find another support
                }
                report.worstLoad = std::max(report.worstLoad, used);
            }
            for (u32 k = start[n]; k < start[n + 1]; ++k) {
                const Edge& e = edges[k];
                if (carries(e)) {
                    load[e.to] += load[n] * share(e) / strength;
                }
            }
        }
        if (!more) {
            break;
        }
    }

    // What nothing reached falls: with others it hangs together with.
    std::vector<u32> stack;
    std::vector<bool> taken(count, false);
    for (u32 n = 0; n < count; ++n) {
        if (place[n] != kNone && broken[n] == kSound) {
            continue;
        }
        if (taken[n]) {
            continue;
        }
        Mass mass;
        taken[n] = true;
        stack.assign(1, n);
        bool standing = false; // it still touches something: it broke off, it was not loose
        bool heavy = false;
        while (!stack.empty()) {
            const u32 a = stack.back();
            stack.pop_back();
            mass.parts.push_back({m_entries[chunkOf[a]].coord, static_cast<u16>(a - base[chunkOf[a]]), broken[a] == kTooHeavy});
            mass.voxels += parts[a]->voxels;
            mass.kilograms += static_cast<f64>(parts[a]->mass);
            heavy |= broken[a] == kTooHeavy;
            for (u32 k = start[a]; k < start[a + 1]; ++k) {
                const u32 b = edges[k].to;
                if (place[b] != kNone && broken[b] == kSound) {
                    standing = true;
                } else if (!taken[b]) {
                    taken[b] = true;
                    stack.push_back(b);
                }
            }
        }
        mass.reason = heavy ? Reason::Overloaded : standing ? Reason::Overreaching : Reason::Loose;
        report.masses.push_back(std::move(mass));
    }
    std::sort(report.masses.begin(), report.masses.end(), [](const Mass& a, const Mass& b) { return a.voxels > b.voxels; });
    report.milliseconds = clock.Elapsed() * 1000.0;
    return report;
}

std::vector<std::vector<SupportGraph::PartRef>> SupportGraph::Divide(const Mass& mass, u64 voxelsPerBlock) const {
    std::vector<std::vector<PartRef>> blocks;
    std::vector<std::vector<PartRef>> open{mass.parts};
    const auto voxelsOf = [&](const PartRef& p) { return u64{m_entries[Find(p.chunk)].parts[p.part].voxels}; };
    const auto along = [](const ChunkCoord& c, int axis) { return axis == 0 ? c.x : axis == 1 ? c.y : c.z; };
    while (!open.empty()) {
        std::vector<PartRef> set = std::move(open.back());
        open.pop_back();

        // 1. Halve it across its longest side while it is too large.
        u64 total = 0;
        std::array<i32, 3> lo{INT32_MAX, INT32_MAX, INT32_MAX}, hi{INT32_MIN, INT32_MIN, INT32_MIN};
        for (const PartRef& p : set) {
            total += voxelsOf(p);
            for (int a = 0; a < 3; ++a) {
                lo[static_cast<size_t>(a)] = std::min(lo[static_cast<size_t>(a)], along(p.chunk, a));
                hi[static_cast<size_t>(a)] = std::max(hi[static_cast<size_t>(a)], along(p.chunk, a));
            }
        }
        int axis = 0;
        for (int a = 1; a < 3; ++a) {
            if (hi[static_cast<size_t>(a)] - lo[static_cast<size_t>(a)] > hi[static_cast<size_t>(axis)] - lo[static_cast<size_t>(axis)]) {
                axis = a;
            }
        }
        const i32 from = lo[static_cast<size_t>(axis)], width = hi[static_cast<size_t>(axis)] - from + 1;
        if (width > 1 && (total > voxelsPerBlock + voxelsPerBlock / 2 || width > kMaxBlockChunks)) {
            std::vector<u64> layers(static_cast<size_t>(width), 0);
            for (const PartRef& p : set) {
                layers[static_cast<size_t>(along(p.chunk, axis) - from)] += voxelsOf(p);
            }
            u64 below = 0;
            i32 cut = 1;
            for (; cut < width - 1; ++cut) { // where half of it is on either side
                below += layers[static_cast<size_t>(cut - 1)];
                if (below * 2 >= total) {
                    break;
                }
            }
            std::vector<PartRef> upper;
            std::erase_if(set, [&](const PartRef& p) {
                if (along(p.chunk, axis) - from < cut) {
                    return false;
                }
                upper.push_back(p);
                return true;
            });
            open.push_back(std::move(set));
            open.push_back(std::move(upper));
            continue;
        }

        // 2. Only what touches stays together.
        std::unordered_map<ChunkCoord, std::vector<u32>, ChunkCoordHash> at; // chunk -> places in set
        for (u32 i = 0; i < set.size(); ++i) {
            at[set[i].chunk].push_back(i);
        }
        std::vector<u32> parent(set.size());
        std::iota(parent.begin(), parent.end(), 0u);
        const auto placeOf = [&](ChunkCoord c, u16 part) {
            const auto it = at.find(c);
            if (it != at.end()) {
                for (const u32 i : it->second) {
                    if (set[i].part == part) {
                        return i;
                    }
                }
            }
            return kNone;
        };
        for (u32 i = 0; i < set.size(); ++i) {
            const Entry& entry = m_entries[Find(set[i].chunk)];
            for (u32 d = 0; d < 3; ++d) {
                for (const Link& l : entry.links[d]) {
                    if (l.from != set[i].part) {
                        continue;
                    }
                    if (const u32 j = placeOf(m_entries[entry.next[d]].coord, l.to); j != kNone) {
                        const u32 a = Root(parent, i), b = Root(parent, j);
                        parent[std::max(a, b)] = std::min(a, b);
                    }
                }
            }
        }
        std::vector<u32> block(set.size(), kNone);
        for (u32 i = 0; i < set.size(); ++i) {
            const u32 root = Root(parent, i);
            if (block[root] == kNone) {
                block[root] = static_cast<u32>(blocks.size());
                blocks.emplace_back();
            }
            blocks[block[root]].push_back(set[i]);
        }
    }
    return blocks;
}

std::vector<VoxelCoord> SupportGraph::VoxelsOf(std::vector<PartRef> parts) const {
    // There may be hundreds of crumbs in a chunk: look at each chunk once.
    std::sort(parts.begin(), parts.end(), [](const PartRef& a, const PartRef& b) {
        return std::tie(a.chunk.y, a.chunk.z, a.chunk.x) < std::tie(b.chunk.y, b.chunk.z, b.chunk.x);
    });
    std::vector<VoxelCoord> out;
    std::vector<MaterialId> materials;
    std::vector<u16> labels;
    std::vector<u8> wanted;
    for (size_t first = 0, end = 0; first < parts.size(); first = end) {
        const ChunkCoord c = parts[first].chunk;
        const Entry& entry = m_entries[Find(c)];
        wanted.assign(entry.parts.size() + 1, 0);
        for (end = first; end < parts.size() && parts[end].chunk == c; ++end) {
            wanted[parts[end].part + 1u] = 1;
        }
        Label(*entry.chunk, materials, labels);
        const VoxelCoord o = ChunkOrigin(c);
        for (i32 i = 0; i < kChunkVolume; ++i) {
            if (wanted[labels[static_cast<size_t>(i)]]) {
                out.push_back({o.x + i % kChunkEdge, o.y + i / (kChunkEdge * kChunkEdge), o.z + i / kChunkEdge % kChunkEdge});
            }
        }
    }
    return out;
}

SupportGraph::Block SupportGraph::CutOut(std::span<const PartRef> refs) const {
    Block out;
    std::unordered_map<ChunkCoord, std::vector<u16>, ChunkCoordHash> wanted;
    ChunkCoord lo{INT32_MAX, INT32_MAX, INT32_MAX}, hi{INT32_MIN, INT32_MIN, INT32_MIN};
    std::unordered_map<ChunkCoord, std::vector<u16>, ChunkCoordHash> crushed;
    std::vector<i32> crushedTop; // by label
    for (const PartRef& p : refs) {
        wanted[p.chunk].push_back(p.part);
        if (p.crushed) {
            crushed[p.chunk].push_back(p.part);
        }
        lo = {std::min(lo.x, p.chunk.x), std::min(lo.y, p.chunk.y), std::min(lo.z, p.chunk.z)};
        hi = {std::max(hi.x, p.chunk.x), std::max(hi.y, p.chunk.y), std::max(hi.z, p.chunk.z)};
    }
    DetachedCluster& grid = out.grid;
    grid.min = ChunkOrigin(lo);
    grid.size = {(hi.x - lo.x + 1) * kChunkEdge, (hi.y - lo.y + 1) * kChunkEdge, (hi.z - lo.z + 1) * kChunkEdge};
    grid.materials.assign(static_cast<size_t>(grid.size[0]) * static_cast<size_t>(grid.size[1]) * static_cast<size_t>(grid.size[2]), kAirMaterial);
    std::vector<MaterialId> materials, rest;
    std::vector<u16> labels;
    for (const auto& [coord, numbers] : wanted) {
        const Entry& entry = m_entries[Find(coord)];
        TakenChunk taken{coord, entry.version, nullptr};
        if (const auto it = crushed.find(coord); it != crushed.end()) {
            DetachedCluster& grains = out.crushed.emplace_back();
            grains.min = ChunkOrigin(coord);
            grains.size = {kChunkEdge, kChunkEdge, kChunkEdge};
            grains.materials.assign(static_cast<size_t>(kChunkVolume), kAirMaterial);
            crushedTop.assign(entry.parts.size() + 1, 0);
            for (const u16 n : it->second) {
                crushedTop[n + size_t{1}] = entry.parts[n].lowest + kCrushedHeight;
            }
        }
        const bool crushes = crushed.contains(coord);
        const bool whole = numbers.size() == entry.parts.size() && !crushes;
        std::vector<bool> mine;
        if (whole) {
            materials.resize(static_cast<size_t>(kChunkVolume));
            entry.chunk->DecodeMaterials(materials);
        } else {
            Label(*entry.chunk, materials, labels);
            mine.assign(entry.parts.size() + 1, false);
            for (const u16 n : numbers) {
                mine[n + size_t{1}] = true;
            }
            rest.assign(materials.size(), kAirMaterial);
        }
        const VoxelCoord o = ChunkOrigin(coord);
        for (i32 y = 0; y < kChunkEdge; ++y) {
            for (i32 z = 0; z < kChunkEdge; ++z) {
                MaterialId* to = &grid.materials[grid.Index(o.x - grid.min.x, o.y - grid.min.y + y, o.z - grid.min.z + z)];
                const size_t row = Chunk::Index(0, y, z);
                for (size_t x = 0; x < static_cast<size_t>(kChunkEdge); ++x) {
                    const MaterialId m = materials[row + x];
                    if (m == kAirMaterial) {
                        continue;
                    }
                    if (crushes && y < crushedTop[labels[row + x]]) {
                        out.crushed.back().materials[row + x] = m;
                        ++out.crushed.back().voxelCount;
                    } else if (whole || mine[labels[row + x]]) {
                        to[x] = m;
                        ++grid.voxelCount;
                    } else {
                        rest[row + x] = m;
                    }
                }
            }
        }
        if (numbers.size() != entry.parts.size()) {
            taken.rest = std::make_shared<Chunk>(Chunk::FromMaterials(rest));
        }
        out.taken.push_back(std::move(taken));
    }
    return out;
}

} // namespace nova::voxel
