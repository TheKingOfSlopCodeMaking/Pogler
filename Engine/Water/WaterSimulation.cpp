#include "Water/WaterSimulation.h"



#include <algorithm>
#include <bit>
#include <numeric>
#include <cmath>

#include "Core/Time.h"
#include "Voxel/VoxelWorld.h"

namespace nova::water {
namespace {

using voxel::ChunkCoord;
using voxel::kChunkArea;
using voxel::kChunkEdge;
using voxel::VoxelCoord;

// Units: voxels and seconds.
constexpr f32 kStep = 1.0f / 60.0f;
constexpr int kMaxSubsteps = 4;
constexpr int kAlertSteps = 20;
constexpr int kLimitPasses = 2;
constexpr f32 kG = 9.81f / 0.025f;

// The explicit scheme is stable while 2 g H dt^2 / T <= 1 (H: depth of the opening, T: volume stored
// per voxel of head; 1 for an open surface). Where that fails, gravity waves are slowed down instead
// of taking smaller steps: only very deep water and closed channels notice.
constexpr f32 StableDepth(f32 dt) { return 0.8f / (2.0f * kG * dt * dt); } // 59 voxels at 4 substeps
constexpr f32 kSlot = 0.05f; // T of a span that is full to its ceiling

constexpr f32 kBedFriction = 0.02f;   // quadratic, like a rough bed
constexpr f32 kFilmFriction = 0.25f;  // slows thin films (viscosity)
constexpr f32 kDamping = 0.35f;       // per second: waves die out
constexpr f32 kSpreadDepth = 0.30f;   // 7.5 mm: a puddle's edge stops here (surface tension, rough ground)
constexpr f32 kDripDepth = 0.02f;     // left behind on an edge
constexpr f32 kDropHeight = 1.5f;     // a fall this high leaves the columns as parcels
constexpr f32 kBreakingStep = 1.0f;    // between neighbouring columns: 45 degrees
constexpr f32 kToppling = 0.12f;       // share of the rest that falls over per substep
constexpr f32 kDryDepth = 0.004f;
constexpr f32 kFilmDepth = 0.12f;     // films thinner than this soak away slowly
constexpr f32 kDryingPerStep = 0.0003f;

constexpr f32 kCalmFlow = 3e-4f; // volume per substep
constexpr u32 kCalmSteps = 40;
constexpr u32 kKeepDrySteps = 240;
constexpr size_t kTilesPerStep = 12; // loaded by one PrepareStep
constexpr f32 kParcelVolume = 2.5f;
constexpr size_t kMaxParcels = 14'000;
constexpr f64 kPourSpeed = 120.0;        // 3 m/s, voxels per second
constexpr f64 kMaxPourRate = 40'000.0; // 625 litres per second



f32 Head(const WaterSimulation::Span& s) {
    const f32 room = s.ceiling - s.base;
    if (s.depth <= room) {
        return s.base + s.depth;
    }
    return std::min(s.ceiling + (s.depth - room) / kSlot, std::max(s.fedLevel, s.ceiling));
}

ChunkCoord ColumnOf(i32 x, i32 z) {
    ChunkCoord c = voxel::ChunkOf({x, 0, z});
    c.y = 0;
    return c;
}

size_t ColumnIndex(i32 x, i32 z) {
    const voxel::LocalCoord l = voxel::LocalOf({x, 0, z});
    return static_cast<size_t>(l.x + kChunkEdge * l.z);
}

i32 FloorToInt(f32 v) { return static_cast<i32>(std::floor(v)); }

} // namespace

WaterSimulation::WaterSimulation(const voxel::VoxelWorld& world, ChunkKnownFunction isChunkKnown)
    : m_world(world), m_isChunkKnown(std::move(isChunkKnown)) {}

WaterSimulation::~WaterSimulation() = default;

void WaterSimulation::SetVerticalBand(i32 minChunkY, i32 maxChunkY) {
    m_minChunkY = minChunkY;
    m_maxChunkY = maxChunkY;
}

f32 WaterSimulation::Random() {
    m_random ^= m_random << 13;
    m_random ^= m_random >> 17;
    m_random ^= m_random << 5;
    return static_cast<f32>(m_random >> 8) / 16777216.0f;
}

// ------------------------------------------------------------------------------------------------
// Tiles
// ------------------------------------------------------------------------------------------------

WaterSimulation::Tile* WaterSimulation::FindTileMutable(ChunkCoord column) const {
    if (m_lastTile && m_lastColumn == column) {
        return m_lastTile;
    }
    const auto it = m_tiles.find(column);
    if (it == m_tiles.end()) {
        return nullptr;
    }
    m_lastColumn = column;
    m_lastTile = it->second.get();
    return m_lastTile;
}

const WaterSimulation::Tile* WaterSimulation::FindTile(ChunkCoord column) const { return FindTileMutable(column); }

void WaterSimulation::PrepareTile(ChunkCoord column) {
    auto& slot = m_tiles[column];
    if (!slot) {
        slot = std::make_unique<Tile>();
        slot->column = column;
        slot->layers.resize(static_cast<size_t>(m_maxChunkY - m_minChunkY));
        m_linksStale = true;
    }
    Tile& tile = *slot;
    for (i32 y = m_minChunkY; y < m_maxChunkY; ++y) {
        Tile::Layer& layer = tile.layers[static_cast<size_t>(y - m_minChunkY)];
        const ChunkCoord c{column.x, y, column.z};
        const bool known = !m_isChunkKnown || m_isChunkKnown(c);
        const u64 version = m_world.Version(c);
        if (layer.version == version && layer.known == known) {
            continue;
        }
        layer.version = version;
        layer.known = known;
        ChunkInput input{.coord = c, .version = version, .known = known, .chunk = nullptr};
        if (const voxel::Chunk* chunk = known ? m_world.FindChunk(c) : nullptr; chunk && !chunk->IsEmpty()) {
            input.chunk = std::make_unique<voxel::Chunk>(*chunk);
        }
        m_inputs.push_back(std::move(input));
    }
}

void WaterSimulation::PrepareStep() {
    std::vector<ChunkCoord> columns;
    columns.reserve(m_tiles.size());
    for (const auto& [column, tile] : m_tiles) {
        columns.push_back(column);
    }
    for (const ChunkCoord& c : columns) {
        PrepareTile(c);
    }
    for (size_t n = 0; n < kTilesPerStep && !m_wanted.empty(); ++n) {
        const ChunkCoord c = *m_wanted.begin();
        m_wanted.erase(m_wanted.begin());
        PrepareTile(c);
    }
}

void WaterSimulation::PrepareBox(VoxelCoord min, VoxelCoord maxExclusive) {
    const ChunkCoord c0 = ColumnOf(min.x, min.z);
    const ChunkCoord c1 = ColumnOf(maxExclusive.x - 1, maxExclusive.z - 1);
    for (i32 z = c0.z; z <= c1.z; ++z) {
        for (i32 x = c0.x; x <= c1.x; ++x) {
            PrepareTile({x, 0, z});
        }
    }
}

void WaterSimulation::NoteWorldChange(VoxelCoord min, VoxelCoord maxExclusive) {
    const bool touches = min.x <= m_river.maxX && maxExclusive.x >= m_river.minX && min.z <= m_river.maxZ &&
                         maxExclusive.z >= m_river.minZ && static_cast<f32>(min.y) < m_river.level && m_river.maxX > m_river.minX;
    if (touches) {
        PrepareBox({min.x - 1, min.y, min.z - 1}, {maxExclusive.x + 1, maxExclusive.y, maxExclusive.z + 1});
    }
}

// The river's water stands at its level again, whatever flowed in or out during the step.
void WaterSimulation::HoldRiver(Tile& tile) const {
    const VoxelCoord o = voxel::ChunkOrigin(tile.column);
    const i32 x0 = std::max(m_river.minX, o.x), x1 = std::min(m_river.maxX, o.x + kChunkEdge);
    const i32 z0 = std::max(m_river.minZ, o.z), z1 = std::min(m_river.maxZ, o.z + kChunkEdge);
    if (x0 >= x1 || z0 >= z1 || tile.spans.empty()) {
        return;
    }
    for (i32 z = z0; z < z1; ++z) {
        for (i32 x = x0; x < x1; ++x) {
            const size_t c = ColumnIndex(x, z);
            for (u32 i = tile.start[c]; i < tile.start[c + 1]; ++i) {
                Span& s = tile.spans[i];
                if (s.floor < m_river.level && s.ceiling > m_river.level) { // the run with the surface in it
                    s.base = s.floor;
                    s.depth = m_river.level - s.floor;
                    s.fallSpeed = 0.0f;
                    s.foam = 0.0f;
                    s.river = true;
                    tile.wet = true;
                }
            }
        }
    }
}

void WaterSimulation::LinkNeighbours() {
    if (!m_linksStale) {
        return;
    }
    m_linksStale = false;
    m_lastTile = nullptr;
    constexpr std::array<std::array<i32, 2>, 4> kSides{{{1, 0}, {0, 1}, {-1, 0}, {0, -1}}};
    for (auto& [column, tile] : m_tiles) {
        for (size_t i = 0; i < kSides.size(); ++i) {
            const auto it = m_tiles.find({column.x + kSides[i][0], 0, column.z + kSides[i][1]});
            Tile* other = it == m_tiles.end() ? nullptr : it->second.get();
            if (tile->neighbours[i] != other) {
                tile->neighbours[i] = other;
                if (i < 2) {
                    tile->bordersStale[i] = true;
                }
            }
        }
    }
}

void WaterSimulation::ApplyInputs() {
    LinkNeighbours();
    if (m_inputs.empty()) {
        return;
    }
    std::vector<voxel::MaterialId> materials;
    std::vector<Tile*> rebuild;
    for (const ChunkInput& input : m_inputs) {
        Tile* tile = FindTileMutable({input.coord.x, 0, input.coord.z});
        if (!tile) {
            continue;
        }
        Tile::Layer& layer = tile->layers[static_cast<size_t>(input.coord.y - m_minChunkY)];
        layer.solid.clear();
        layer.uniform = true;
        layer.uniformSolid = !input.known;
        if (input.chunk) {
            if (input.chunk->IsUniform()) {
                layer.uniformSolid = input.chunk->Get(0, 0, 0).IsSolid();
            } else {
                materials.resize(static_cast<size_t>(voxel::kChunkVolume));
                input.chunk->DecodeMaterials(materials);
                layer.uniform = false;
                layer.solid.assign(static_cast<size_t>(voxel::kChunkVolume) / 64, 0);
                for (size_t i = 0; i < materials.size(); ++i) {
                    layer.solid[i >> 6] |= static_cast<u64>(materials[i] != voxel::kAirMaterial) << (i & 63);
                }
            }
        }
        if (std::find(rebuild.begin(), rebuild.end(), tile) == rebuild.end()) {
            rebuild.push_back(tile);
        }
    }
    m_inputs.clear();


    // Water on its way over an edge belongs to spans that are about to change.
    for (Tile* tile : rebuild) {
        for (u32 set = 0; set < kFaceSets; ++set) {
            FlushSpill(*tile, static_cast<FaceSet>(set));
        }
        if (tile->neighbours[2]) FlushSpill(*tile->neighbours[2], kBorderX);
        if (tile->neighbours[3]) FlushSpill(*tile->neighbours[3], kBorderZ);
    }
    for (Tile* tile : rebuild) {
        RebuildSpans(*tile);
        HoldRiver(*tile);
        tile->awake = tile->awake || tile->wet;
        RebuildFaces(*tile, kInnerX);
        RebuildFaces(*tile, kInnerZ);
        tile->bordersStale = {true, true};
        if (tile->neighbours[2]) tile->neighbours[2]->bordersStale[0] = true;
        if (tile->neighbours[3]) tile->neighbours[3]->bordersStale[1] = true;
    }
}

// Finds the open runs of every column and puts the tile's water back where it was.
void WaterSimulation::RebuildSpans(Tile& tile) {
    // Solid/open changes, layer by layer (1,024 columns = 16 words at a time).
    struct Change {
        u16 column;
        i16 y;
    };
    std::vector<Change> changes; // ascending y
    std::array<u64, kChunkArea / 64> solid;
    solid.fill(~u64{0}); // below the band
    std::array<u32, kChunkArea> count{};
    auto step = [&](size_t word, u64 now, i32 y) {
        for (u64 diff = solid[word] ^ now; diff != 0; diff &= diff - 1) {
            const u16 column = static_cast<u16>(word * 64 + static_cast<size_t>(std::countr_zero(diff)));
            changes.push_back({column, static_cast<i16>(y)});
            ++count[column];
        }
        solid[word] = now;
    };
    for (size_t l = 0; l < tile.layers.size(); ++l) {
        const Tile::Layer& layer = tile.layers[l];
        const i32 y0 = (m_minChunkY + static_cast<i32>(l)) * kChunkEdge;
        for (i32 y = 0; y < (layer.uniform ? 1 : kChunkEdge); ++y) {
            for (size_t w = 0; w < solid.size(); ++w) {
                step(w, layer.uniform ? (layer.uniformSolid ? ~u64{0} : 0) : layer.solid[static_cast<size_t>(y) * solid.size() + w],
                     y0 + y);
            }
        }
    }
    for (size_t w = 0; w < solid.size(); ++w) {
        step(w, ~u64{0}, m_maxChunkY * kChunkEdge); // above the band
    }

    const std::array<u32, kChunkArea + 1> oldStart = tile.start;
    const std::vector<Span> old = std::move(tile.spans);
    std::array<u32, kChunkArea> next{};
    u32 total = 0;
    for (size_t c = 0; c < count.size(); ++c) {
        tile.start[c] = total;
        next[c] = total;
        total += count[c] / 2; // opens and closes alternate
    }
    tile.start[kChunkArea] = total;
    tile.spans.assign(total, {});
    std::array<bool, kChunkArea> open{};
    for (const Change& change : changes) {
        Span& s = tile.spans[next[change.column]];
        if (!open[change.column]) {
            s.floor = s.base = change.y;
        } else {
            s.ceiling = change.y;
            ++next[change.column];
        }
        open[change.column] = !open[change.column];
    }
    tile.changed = true;
    tile.awake = tile.awake || tile.wet;
    tile.calmSteps = 0;
    tile.substeps = kMaxSubsteps;
    tile.alertSteps = kAlertSteps;
    if (old.empty()) {
        return;
    }

    const VoxelCoord origin = voxel::ChunkOrigin(tile.column);
    struct Loose {
        i32 x, z;
        f32 y, volume;
    };
    std::vector<Loose> displaced;
    for (u32 c = 0; c < static_cast<u32>(kChunkArea); ++c) {
        const i32 x = origin.x + static_cast<i32>(c) % kChunkEdge, z = origin.z + static_cast<i32>(c) / kChunkEdge;
        for (u32 i = oldStart[c]; i < oldStart[c + 1]; ++i) {
            const Span& from = old[i];
            if (from.depth <= 0.0f || from.river) {
                continue;
            }
            const f32 top = from.Top();
            f32 left = from.depth; // with the overfill
            Span* highest = nullptr;
            for (u32 n = tile.start[c]; n < tile.start[c + 1] && left > 0.0f; ++n) {
                Span& to = tile.spans[n];
                const f32 lo = std::max(from.base, to.floor), hi = std::min(top, to.ceiling);
                if (hi <= lo) {
                    continue;
                }
                const f32 volume = std::min(hi - lo, left);
                left -= volume;
                if (to.depth <= 0.0f) {
                    to.base = lo;
                    to.depth = volume;
                    to.fallSpeed = from.fallSpeed;
                } else if (lo > to.base + to.depth + kDropHeight) { // two bodies, the floor between them gone
                    for (f32 y = lo; y < hi; y += 4.0f) {
                        Throw({static_cast<f32>(x) + 0.5f, y, static_cast<f32>(z) + 0.5f}, {0, from.fallSpeed, 0}, std::min(4.0f, hi - y));
                    }
                } else {
                    to.depth += volume;
                }
                to.foam = std::max(to.foam, from.foam);
                highest = &to;
            }
            if (left > 1e-5f) {
                if (highest) {
                    highest->depth += left;
                } else {
                    displaced.push_back({x, z, from.base, left});
                }
            }
        }
    }
    for (const Loose& d : displaced) {
        Displace(d.x, d.z, d.y, d.volume);
    }
}

void WaterSimulation::Displace(i32 x, i32 z, f32 y, f32 volume) {
    // The nearest open run at about the same height, up to 8 columns away.
    SpanRef best;
    f32 bestDistance = 1e9f;
    for (i32 r = 0; r <= 8 && !best.tile; ++r) {
        for (i32 dz = -r; dz <= r; ++dz) {
            for (i32 dx = -r; dx <= r; ++dx) {
                if (std::max(std::abs(dx), std::abs(dz)) != r) {
                    continue;
                }
                Tile* tile = FindTileMutable(ColumnOf(x + dx, z + dz));
                if (!tile || tile->spans.empty()) {
                    continue;
                }
                const size_t c = ColumnIndex(x + dx, z + dz);
                for (u32 i = tile->start[c]; i < tile->start[c + 1]; ++i) {
                    const Span& s = tile->spans[i];
                    const f32 distance = std::max({0.0f, s.floor - y, y - s.ceiling});
                    if (distance < 40.0f && distance < bestDistance) {
                        bestDistance = distance;
                        best = {tile, i};
                    }
                }
            }
        }
    }
    if (best.tile) {
        Deposit(best, volume, 0.0f);
    } // else: buried on all sides, lost
}

// The openings between the spans of neighbouring columns, in column order.
void WaterSimulation::RebuildFaces(Tile& tile, FaceSet set) {
    const bool alongX = set == kInnerX || set == kBorderX;
    const bool border = set == kBorderX || set == kBorderZ;
    std::vector<Face> old = std::move(tile.faces[set]);
    std::vector<Face>& faces = tile.faces[set];
    faces.clear();
    tile.faceRow[set].fill(0);
    tile.riverRows[set] = 0;
    tile.neededRows[set] = ~0u;
    tile.activeRows[set] = 0;

    const Tile* other = border ? tile.neighbours[alongX ? 0 : 1] : &tile;
    if (!other || other->spans.empty()) {
        return;
    }
    faces.reserve(border ? 40 : 1100);
    size_t o = 0;
    for (u32 c = 0; c < static_cast<u32>(kChunkArea); ++c) {
        const i32 x = static_cast<i32>(c) % kChunkEdge, z = static_cast<i32>(c) / kChunkEdge;
        const bool atBorder = (alongX ? x : z) == kChunkEdge - 1;
        if (atBorder != border) {
            continue;
        }
        const u32 n = static_cast<u32>(alongX ? (border ? z * kChunkEdge : static_cast<i32>(c) + 1)
                                              : (border ? x : static_cast<i32>(c) + kChunkEdge));
        while (o < old.size() && old[o].column < c) {
            ++o;
        }
        u32 a = tile.start[c], b = other->start[n];
        while (a < tile.start[c + 1] && b < other->start[n + 1]) {
            const Span& sa = tile.spans[a];
            const Span& sb = other->spans[b];
            Face f;
            f.lo = std::max(sa.floor, sb.floor);
            f.hi = std::min(sa.ceiling, sb.ceiling);
            if (f.lo < f.hi && !(sa.river && sb.river)) { // the river's level is the same everywhere
                tile.riverRows[set] |= sa.river || sb.river ? 1u << z : 0u;
                ++tile.faceRow[set][static_cast<size_t>(z) + 1];
                f.a = a;
                f.b = b;
                f.column = static_cast<u16>(c);
                f32 overlap = 0.0f;
                for (size_t k = o; k < old.size() && old[k].column == c; ++k) { // keep the flow
                    const f32 shared = std::min(f.hi, old[k].hi) - std::max(f.lo, old[k].lo);
                    if (shared > overlap) {
                        overlap = shared;
                        f.speed = old[k].speed;
                    }
                }
                faces.push_back(f);
            }
            if (sa.ceiling < sb.ceiling) {
                ++a;
            } else {
                ++b;
            }
        }
    }
    std::partial_sum(tile.faceRow[set].begin(), tile.faceRow[set].end(), tile.faceRow[set].begin());
}

// ------------------------------------------------------------------------------------------------
// Adding water
// ------------------------------------------------------------------------------------------------

WaterSimulation::SpanRef WaterSimulation::FindSpan(i32 x, f32 y, i32 z) const {
    Tile* tile = FindTileMutable(ColumnOf(x, z));
    if (!tile || tile->spans.empty()) {
        return {};
    }
    const size_t c = ColumnIndex(x, z);
    for (u32 i = tile->start[c]; i < tile->start[c + 1]; ++i) {
        if (y < tile->spans[i].ceiling) {
            return y >= tile->spans[i].floor ? SpanRef{tile, i} : SpanRef{};
        }
    }
    return {};
}

void WaterSimulation::Deposit(const SpanRef& ref, f32 volume, f32 impact) {
    Span& s = ref.Get();
    if (s.depth <= 0.0f) {
        s.base = s.floor;
        s.fallSpeed = 0.0f;
    }
    s.depth += volume;
    s.foam = std::min(1.0f, s.foam + impact * volume);
    ref.tile->awake = true;
    ref.tile->wet = true;
    ref.tile->changed = true;
    ref.tile->calmSteps = 0;
}

void WaterSimulation::Throw(const std::array<f32, 3>& position, const std::array<f32, 3>& velocity, f32 volume) {
    if (volume <= 0.0f) {
        return;
    }
    if (m_parcels.size() >= kMaxParcels) {
        if (const SpanRef ref = FindSpan(FloorToInt(position[0]), position[1], FloorToInt(position[2])); ref.tile) {
            Deposit(ref, volume, 0.0f); // too much in the air already
            return;
        }
    }
    m_parcels.push_back({position, velocity, volume});
}

void WaterSimulation::AddColumn(i32 x, i32 z, f32 bottom, f32 volume) {
    const SpanRef ref = FindSpan(x, bottom, z);
    if (!ref.tile || volume <= 0.0f) {
        return;
    }
    Span& s = ref.Get();
    if (s.depth > 0.0f && bottom > s.Top() + kDropHeight) {
        for (f32 done = 0.0f; done < volume; done += 4.0f) {
            Throw({static_cast<f32>(x) + 0.5f, bottom + done, static_cast<f32>(z) + 0.5f}, {0, 0, 0}, std::min(4.0f, volume - done));
        }
        return;
    }
    if (s.depth <= 0.0f) {
        Deposit(ref, volume, 0.0f);
        s.base = bottom;
        return;
    }
    Deposit(ref, volume, 0.0f);
}

void WaterSimulation::FillPreparedBox(VoxelCoord min, VoxelCoord maxExclusive, u32 level) {
    ApplyInputs();
    const f32 share = static_cast<f32>(std::min(level, kFull)) / static_cast<f32>(kFull);
    for (i32 z = min.z; z < maxExclusive.z; ++z) {
        for (i32 x = min.x; x < maxExclusive.x; ++x) {
            const Tile* tile = FindTile(ColumnOf(x, z));
            if (!tile || tile->spans.empty()) {
                continue;
            }
            const size_t c = ColumnIndex(x, z);
            for (u32 i = tile->start[c]; i < tile->start[c + 1]; ++i) {
                const f32 lo = std::max(tile->spans[i].floor, static_cast<f32>(min.y));
                const f32 hi = std::min(tile->spans[i].ceiling, static_cast<f32>(maxExclusive.y));
                if (hi > lo) {
                    AddColumn(x, z, lo, (hi - lo) * share);
                }
            }
        }
    }
}

f64 WaterSimulation::PourRate(f64 radius) {
    return std::min(3.14159265 * radius * radius * kPourSpeed, kMaxPourRate);
}

void WaterSimulation::PourPrepared(const std::array<f64, 3>& center, f64 radius, f64 seconds) {
    ApplyInputs();
    const f64 volume = PourRate(radius) * seconds;
    if (!(volume > 0.0) || !FindSpan(FloorToInt(static_cast<f32>(center[0])), static_cast<f32>(center[1]),
                                     FloorToInt(static_cast<f32>(center[2]))).tile) {
        return;
    }
    // Drops spread evenly over the disc (golden angle), each call turned a little further, and along
    // the way they fell since the last call.
    const u32 count = static_cast<u32>(std::clamp(volume / static_cast<f64>(kParcelVolume), 1.0, 200.0));
    for (u32 i = 0; i < count; ++i) {
        const f64 share = (i + 0.5) / count;
        const f64 angle = 2.39996323 * (m_pourTurn++ & 0xFFFF);
        const f64 r = radius * std::sqrt(share);
        std::array<f32, 3> p{static_cast<f32>(center[0] + r * std::cos(angle)), static_cast<f32>(center[1]),
                             static_cast<f32>(center[2] + r * std::sin(angle))};
        if (!FindSpan(FloorToInt(p[0]), p[1], FloorToInt(p[2])).tile) { // inside a wall: out of the middle instead
            p[0] = static_cast<f32>(center[0]);
            p[2] = static_cast<f32>(center[2]);
        }
        const f32 fallen = static_cast<f32>(kPourSpeed * seconds * ((i * 7) % count) / count);
        const SpanRef ref = FindSpan(FloorToInt(p[0]), p[1], FloorToInt(p[2]));
        p[1] = std::max(p[1] - fallen, ref.Get().floor + 0.01f);
        Throw(p, {0.0f, static_cast<f32>(-kPourSpeed), 0.0f}, static_cast<f32>(volume / count));
    }
}

void WaterSimulation::FillBox(VoxelCoord min, VoxelCoord maxExclusive, u32 level) {
    PrepareBox(min, maxExclusive);
    FillPreparedBox(min, maxExclusive, level);
}

// ------------------------------------------------------------------------------------------------
// One step
// ------------------------------------------------------------------------------------------------

namespace {

// Calls function(first, last) for every run of set bits.
template <typename Function>
void ForRuns(u32 rows, const Function& function) {
    for (u64 left = rows; left != 0;) {
        const int first = std::countr_zero(left);
        const int last = first + std::countr_one(left >> first);
        function(static_cast<size_t>(first), static_cast<size_t>(last));
        left &= ~u64{0} << last;
    }
}

template <typename Function>
void ForFaces(WaterSimulation::Tile& tile, WaterSimulation::FaceSet set, const Function& function) {
    std::vector<WaterSimulation::Face>& faces = tile.faces[set];
    if (faces.empty()) {
        return;
    }
    ForRuns(tile.activeRows[set], [&](size_t first, size_t last) {
        for (u32 i = tile.faceRow[set][first], end = tile.faceRow[set][last]; i < end; ++i) {
            function(faces[i]);
        }
    });
}

template <typename Function>
void ForSpans(WaterSimulation::Tile& tile, const Function& function) {
    if (tile.spans.empty()) {
        return;
    }
    ForRuns(tile.spanRows, [&](size_t first, size_t last) {
        for (u32 i = tile.start[first * kChunkEdge], end = tile.start[last * kChunkEdge]; i < end; ++i) {
            function(tile.spans[i]);
        }
    });
}

} // namespace

void WaterSimulation::FindWetRows(Tile& tile) {
    tile.wetRows = 0;
    if (tile.spans.empty()) {
        return;
    }
    for (size_t row = 0; row < static_cast<size_t>(kChunkEdge); ++row) {
        const auto begin = tile.spans.begin() + tile.start[row * kChunkEdge], end = tile.spans.begin() + tile.start[(row + 1) * kChunkEdge];
        if (std::any_of(begin, end, [](const Span& s) { return (s.depth > 0.0f && !s.river) || s.landed != 0.0f; })) {
            tile.wetRows |= 1u << row;
        }
    }
}

// All rows with a span on either side of an active face, and those where water landed.
void WaterSimulation::FindSpanRows(Tile& tile) {
    u32 rows = tile.wetRows | tile.activeRows[kInnerX] | tile.activeRows[kInnerZ] | (tile.activeRows[kInnerZ] << 1) |
               tile.activeRows[kBorderX] | tile.activeRows[kBorderZ];
    rows |= tile.neighbours[2] ? tile.neighbours[2]->activeRows[kBorderX] : 0u;
    rows |= tile.neighbours[3] ? tile.neighbours[3]->activeRows[kBorderZ] >> (kChunkEdge - 1) : 0u;
    tile.spanRows = rows;
}

void WaterSimulation::AccelerateFaces(Tile& tile, FaceSet set, Tile& other, f32 dt) {
    u32 needed = tile.wetRows | tile.riverRows[set];
    if (set == kInnerZ) {
        needed |= tile.wetRows >> 1;
    } else if (set == kBorderX) {
        needed |= other.wetRows;
    } else if (set == kBorderZ) {
        needed |= other.wetRows << (kChunkEdge - 1);
    }
    // One more time after the water is gone: that clears the flow.
    tile.activeRows[set] = needed | tile.neededRows[set];
    tile.neededRows[set] = needed;

    const f32 stableDepth = StableDepth(dt);
    const f32 maxSpeed = 0.95f / dt; // one voxel per substep
    const bool alongX = set == kInnerX || set == kBorderX;
    f32 fastest = 0.0f, deepest = 0.0f;

    ForFaces(tile, set, [&](Face& f) {
        Span& a = tile.spans[f.a];
        Span& b = other.spans[f.b];
        f.flow = 0.0f;
        f.spills = 0;
        if (a.depth <= 0.0f && b.depth <= 0.0f) {
            f.speed = 0.0f;
            return;
        }
        // Water in the air presses on nothing.
        const f32 headA = a.Airborne() ? f.lo : std::max(Head(a), f.lo);
        const f32 headB = b.Airborne() ? f.lo : std::max(Head(b), f.lo);
        const f32 highest = std::max(headA, headB) - f.lo;
        if (highest <= 0.0f) {
            f.speed = 0.0f;
            return;
        }
        const f32 opening = std::min(highest, f.hi - f.lo);
        const bool closed = a.depth > a.Capacity() || b.depth > b.Capacity();
        const f32 stable = std::min(1.0f, stableDepth * (closed ? kSlot : 1.0f) / opening);
        f32 before = f.speed;

        if (const f32 landed = a.landed + b.landed; landed > 0.0f) { // takes over the momentum of what fell in
            const f32 push = alongX ? a.pushX + b.pushX : a.pushZ + b.pushZ;
            before += (push - before * landed) / std::max(a.depth + b.depth, landed);
        }
        f32 speed = before + kG * dt * stable * (headA - headB);
        const f32 magnitude = std::abs(speed);
        const f32 perDepth = 1.0f / opening;
        speed /= 1.0f + dt * (kDamping + (kBedFriction * magnitude + kFilmFriction * perDepth) * perDepth);

        // A step in the surface steeper than a wave can be: it breaks. Water stops climbing it, and
        // topples over it whatever its speed.
        const f32 stepUp = a.Airborne() || b.Airborne() || closed ? 0.0f : std::abs(headA - headB) - kBreakingStep;
        const bool breaks = stepUp > 0.0f;
        if (breaks && (speed > 0.0f) != (headA > headB)) {
            speed *= 0.5f;
            if (std::abs(speed) < 4.0f) {
                speed = headA > headB ? 0.01f : -0.01f;
            }
        }
        const bool forward = speed > 0.0f;
        const Span& up = forward ? a : b;
        const Span& down = forward ? b : a;
        const f32 above = (forward ? headA : headB) - f.lo; // of the side it comes from
        if (above <= kDripDepth || up.depth <= 0.0f) {
            f.speed = 0.0f;
            return;
        }
        const f32 downTop = down.depth > 0.0f ? down.Top() : down.floor;
        if (down.depth <= 0.0f && f.lo - down.floor < 0.5f && above < kSpreadDepth) {
            f.speed = 0.0f; // the edge of a puddle
            return;
        }
        if (const f32 torricelli = std::max(2.0f * kG * above, before * before); speed * speed > torricelli) {
            speed = std::copysign(std::sqrt(torricelli), speed); // the level alone makes it no faster than out of a hole
        }
        fastest = std::max(fastest, std::abs(speed));
        deepest = std::max(deepest, opening);
        speed = std::clamp(speed, -maxSpeed, maxSpeed);
        f.speed = speed;
        f.flow = speed * dt * std::min(above, f.hi - f.lo);
        if (breaks && forward == (headA > headB)) {
            f.flow = std::copysign(std::max(std::abs(f.flow), kToppling * std::min(stepUp, above)), speed);
        }
        f.spills = f.lo - downTop > kDropHeight ? 1 : 0;

        (forward ? a : b).out += std::abs(f.flow);
        if (!f.spills) {
            // Water arrives with the level it had plus what its speed is worth (v^2 / 2g). Under a
            // ceiling only the level counts: there the speed is what the pressure has become.
            Span& to = forward ? b : a;
            const f32 level = f.lo + above;
            to.in += std::abs(f.flow);
            const f32 runUp = std::min(speed * speed / (2.0f * kG), 0.3f + 0.01f * above);
            to.reach = std::max(to.reach, level > to.ceiling ? level : level + runUp);
        }
    });
    tile.fastest[set] = fastest;
    tile.deepest[set] = deepest;
}

// The share of `out` and `in` that may move: no span gives more than it has, or takes more than
// brings it to the level of the water that feeds it.
void WaterSimulation::LimitSpans(Tile& tile) {
    FindSpanRows(tile);
    tile.limited = false;
    ForSpans(tile, [&](Span& s) {
        if (s.out == 0.0f && s.in == 0.0f) {
            return; // no face reads its shares
        }
        s.give = s.out > s.depth ? s.depth / s.out : 1.0f;
        s.take = 1.0f;
        if (s.in > 0.0f) {
            const f32 height = s.ceiling - s.base;
            s.room = (s.reach <= s.ceiling ? s.reach - s.base : height + (s.reach - s.ceiling) * kSlot) - s.depth;
            s.fedLevel = s.reach;
            const f32 space = std::max(0.0f, s.room + std::min(s.out, s.depth));
            if (s.in > space) {
                s.take = space / s.in;
                tile.limited = true;
            }
        }
    });
}

// LimitSpans counts on everything leaving that wants to. Where the next span does not take it all,
// it stays, and there is less room: these two repeat the sum with what really leaves.
void WaterSimulation::CountLeaving(Tile& tile, FaceSet set, Tile& other) {
    ForFaces(tile, set, [&](const Face& f) {
        if (f.flow != 0.0f) {
            const bool forward = f.flow > 0.0f;
            if ((forward ? tile : other).tighten) {
                Span& up = forward ? tile.spans[f.a] : other.spans[f.b];
                const Span& down = forward ? other.spans[f.b] : tile.spans[f.a];
                up.leaves += std::abs(f.flow) * up.give * (f.spills ? 1.0f : down.take);
            }
        }
    });
}

void WaterSimulation::TightenLimits(Tile& tile) {
    ForSpans(tile, [](Span& s) {
        if (s.in > 0.0f) {
            s.take = std::min(s.take, std::max(0.0f, s.room + s.leaves) / s.in);
        }
        if (s.leaves != 0.0f) {
            s.leaves = 0.0f;
        }
    });
}

void WaterSimulation::MoveFaces(Tile& tile, FaceSet set, Tile& other) {
    f32 movement = 0.0f;
    ForFaces(tile, set, [&](Face& f) {
        if (f.flow == 0.0f) {
            return;
        }
        Span& a = tile.spans[f.a];
        Span& b = other.spans[f.b];
        const bool forward = f.flow > 0.0f;
        Span& down = forward ? b : a;
        const f32 taken = f.spills ? 1.0f : down.take; // see LimitSpans
        const f32 volume = std::abs(f.flow) * (forward ? a : b).give * taken;
        f.speed *= 0.5f + 0.5f * taken; // what does not fit pushes back
        movement = std::max(movement, volume);
        (forward ? a : b).depth -= volume;
        if (f.spills) {
            if (f.spill * f.flow < 0.0f) { // turned around: what hung on the edge drops
                (forward ? a : b).depth += std::abs(f.spill);
                f.spill = 0.0f;
            }
            f.spill += forward ? volume : -volume;
        } else {
            if (down.depth <= 0.0f) {
                down.base = down.floor;
                down.fallSpeed = 0.0f;
            }
            down.depth += volume;
        }
    });
    tile.movement[set] = std::max(tile.movement[set], movement);
}

// Clears the scratch values. The river gives and takes without end: it is at its level again.
void WaterSimulation::FinishSubstep(Tile& tile) const {
    if (tile.spans.empty()) {
        return;
    }
    for (u32 rows = tile.spanRows; rows != 0; rows &= rows - 1) {
        const size_t row = static_cast<size_t>(std::countr_zero(rows));
        bool wet = false;
        for (u32 i = tile.start[row * kChunkEdge], end = tile.start[(row + 1) * kChunkEdge]; i < end; ++i) {
            Span& s = tile.spans[i];
            if (s.out != 0.0f || s.in != 0.0f || s.landed != 0.0f || s.depth < 0.0f) {
                s.out = 0.0f;
                s.in = 0.0f;
                s.reach = -1e9f;
                s.leaves = 0.0f;
                s.landed = s.pushX = s.pushZ = 0.0f;
                s.depth = s.river ? m_river.level - s.floor : std::max(s.depth, 0.0f);
            }
            wet = wet || (s.depth > 0.0f && !s.river);
        }
        tile.wetRows = wet ? tile.wetRows | (1u << row) : tile.wetRows & ~(1u << row);
    }
}

// Water that went over an edge this step flies on as parcels.
void WaterSimulation::EmitSpill(Tile& tile, FaceSet set, Tile& other) {
    const bool alongX = set == kInnerX || set == kBorderX;
    const VoxelCoord origin = voxel::ChunkOrigin(tile.column);
    for (Face& f : tile.faces[set]) {
        const f32 volume = std::abs(f.spill);
        if (volume == 0.0f || (volume < 0.25f && f.spills)) {
            continue; // nothing, or wait for a drop
        }
        const f32 sign = f.spill > 0.0f ? 1.0f : -1.0f;
        const Span& up = f.spill > 0.0f ? tile.spans[f.a] : other.spans[f.b];
        const f32 head = std::max(Head(up) - f.lo, 0.05f);
        const f32 opening = std::min(head, f.hi - f.lo);
        const f32 speed = std::max(std::abs(f.speed), 4.0f);
        const i32 x = origin.x + f.column % kChunkEdge, z = origin.z + f.column / kChunkEdge;
        const int count = static_cast<int>(std::ceil(volume / kParcelVolume));
        for (int i = 0; i < count; ++i) {
            const f32 y = opening * (static_cast<f32>(i) + Random()) / static_cast<f32>(count);
            const f32 along = speed * std::sqrt(std::max(0.1f, (head - y) / head)); // slower near the surface
            const f32 forward = sign * (0.05f + 0.9f * Random()), side = Random(), spread = (Random() - 0.5f) * 0.08f * along;
            const f32 fx = static_cast<f32>(x), fz = static_cast<f32>(z);
            Throw({alongX ? fx + 1.0f + forward : fx + side, f.lo + y, alongX ? fz + side : fz + 1.0f + forward},
                  {alongX ? sign * along : spread, (Random() - 0.5f) * 0.06f * along, alongX ? spread : sign * along},
                  volume / static_cast<f32>(count));
        }
        f.spill = 0.0f;
    }
}

void WaterSimulation::FlushSpill(Tile& tile, FaceSet set) {
    Tile* other = set == kBorderX ? tile.neighbours[0] : set == kBorderZ ? tile.neighbours[1] : &tile;
    for (Face& f : tile.faces[set]) {
        if (f.spill != 0.0f && other) {
            Deposit(f.spill > 0.0f ? SpanRef{other, f.b} : SpanRef{&tile, f.a}, std::abs(f.spill), 0.0f);
        }
        f.spill = 0.0f;
    }
}

// A parcel splashes over the column it hits and the ones around it that are not higher.
void WaterSimulation::Land(const SpanRef& ref, i32 x, i32 z, const Parcel& parcel) {
    std::array<SpanRef, 5> spans{ref};
    size_t count = 1;
    const f32 level = ref.Get().depth > 0.0f ? ref.Get().Top() : ref.Get().floor;
    for (const auto& side : {std::array<i32, 2>{1, 0}, {-1, 0}, {0, 1}, {0, -1}}) {
        const SpanRef n = FindSpan(x + side[0], level + 0.5f, z + side[1]);
        if (n.tile && (n.Get().depth > 0.0f ? n.Get().Top() : n.Get().floor) <= level + 0.5f) {
            spans[count++] = n;
        }
    }
    const f32 share = parcel.volume / static_cast<f32>(count);
    for (size_t i = 0; i < count; ++i) {
        Deposit(spans[i], share, std::min(0.12f, std::abs(parcel.velocity[1]) * 0.0006f));
        Span& s = spans[i].Get();
        s.landed += share;
        s.pushX += share * parcel.velocity[0];
        s.pushZ += share * parcel.velocity[2];
    }
}

void WaterSimulation::MoveParcels() {
    size_t kept = 0;
    for (size_t n = 0; n < m_parcels.size(); ++n) {
        Parcel p = m_parcels[n];
        const Tile* home = FindTile(ColumnOf(FloorToInt(p.position[0]), FloorToInt(p.position[2])));
        if (!home || home->spans.empty()) {
            m_parcels[kept++] = p; // its tile is being loaded: wait
            continue;
        }
        p.velocity[1] -= kG * kStep;
        const f32 longest = std::max({std::abs(p.velocity[0]), std::abs(p.velocity[1]), std::abs(p.velocity[2])}) * kStep;
        const int parts = std::clamp(static_cast<int>(std::ceil(longest / 0.9f)), 1, 24);
        const f32 dt = kStep / static_cast<f32>(parts);
        bool landed = false;
        for (int i = 0; i < parts && !landed; ++i) {
            // Sideways, one axis at a time; a wall takes that speed away.
            for (const size_t axis : {size_t{0}, size_t{2}}) {
                const f32 before = p.position[axis];
                p.position[axis] += p.velocity[axis] * dt;
                if (FloorToInt(before) != FloorToInt(p.position[axis])) {
                    const i32 x = FloorToInt(p.position[0]), z = FloorToInt(p.position[2]);
                    if (!FindSpan(x, p.position[1], z).tile) {
                        p.position[axis] = before;
                        p.velocity[axis] *= -0.1f;
                    }
                }
            }
            const i32 x = FloorToInt(p.position[0]), z = FloorToInt(p.position[2]);
            const SpanRef ref = FindSpan(x, p.position[1], z);
            if (!ref.tile) { // a voxel was built around it
                Displace(x, z, p.position[1], p.volume);
                landed = true;
                break;
            }
            const Span& s = ref.Get();
            p.position[1] += p.velocity[1] * dt;
            if (p.position[1] >= s.ceiling) {
                p.position[1] = s.ceiling - 0.01f;
                p.velocity[1] = 0.0f;
            }
            const f32 surface = s.depth > 0.0f ? s.Top() : s.floor;
            if (p.position[1] <= surface) {
                Land(ref, x, z, p);
                landed = true;
            }
        }
        if (!landed) {
            m_parcels[kept++] = p;
        }
    }
    m_parcels.resize(kept);
}

void WaterSimulation::FinishTile(Tile& tile, f32 movement) {
    bool wet = false, busy = false;
    for (Span& s : tile.spans) {
        if (s.depth <= 0.0f) {
            s.foam = 0.0f;
            continue;
        }
        if (s.Airborne()) {
            s.fallSpeed -= kG * kStep;
            s.base += s.fallSpeed * kStep;
            if (s.base <= s.floor) {
                s.base = s.floor;
                s.foam = std::min(1.0f, s.foam - s.fallSpeed * 0.003f);
                s.fallSpeed = 0.0f;
            }
            busy = true;
        } else if (s.depth < kFilmDepth) {
            s.depth -= kDryingPerStep;
            busy = true;
            if (s.depth < kDryDepth) {
                s.depth = 0.0f;
                continue;
            }
        }
        if (s.foam > 0.0f) {
            s.foam = s.foam > 0.02f ? s.foam * 0.97f : 0.0f;
            busy = true;
        }
        wet = true;
    }
    tile.wet = wet;
    if (busy || movement > kCalmFlow * 0.1f) {
        tile.changed = true;
    }
    if (busy || movement > kCalmFlow) {
        tile.calmSteps = 0;
    } else if (++tile.calmSteps > kCalmSteps) {
        tile.awake = false;
        for (auto& set : tile.faces) {
            for (Face& f : set) {
                f.speed = 0.0f;
            }
        }
    }
}

WaterStepStats WaterSimulation::RunStep(const ParallelFor& parallel) {
    Stopwatch clock;
    WaterStepStats stats;
    ApplyInputs();
    for (auto& [column, tile] : m_tiles) {
        for (size_t i = 0; i < 2; ++i) {
            if (tile->bordersStale[i]) {
                const FaceSet set = i == 0 ? kBorderX : kBorderZ;
                RebuildFaces(*tile, set);
                tile->bordersStale[i] = false;
            }
        }
    }

    stats.inputMs = clock.Elapsed() * 1000.0;

    // Tiles to work on: awake ones, and their neighbours for what flows across the border.
    struct Work {
        Tile* tile;
        FaceSet set;
        Tile* other;
        int substeps;
    };
    std::vector<Tile*> tiles;
    std::vector<Tile*> inner;         // awake
    std::array<std::vector<Work>, 2> borders; // along x, along z
    for (auto& [column, owned] : m_tiles) {
        Tile* tile = owned.get();
        tile->movement = {};
        tile->fastest = {};
        tile->deepest = {};
        bool near = tile->awake;
        for (const Tile* n : tile->neighbours) {
            near = near || (n && n->awake);
        }
        if (!near) {
            continue;
        }
        tiles.push_back(tile);
        if (tile->awake) {
            inner.push_back(tile);
        }
        for (size_t i = 0; i < 2; ++i) {
            if (Tile* n = tile->neighbours[i]; n && (tile->awake || n->awake)) {
                borders[i].push_back({tile, i == 0 ? kBorderX : kBorderZ, n, std::max(tile->substeps, n->substeps)});
            }
        }
    }
    stats.tilesAwake = static_cast<u32>(inner.size());

    // Loops over tiles that never touch the same span at the same time: the inside of each tile, then
    // the borders along x (columns 31 and 0 of neighbours), then those along z.
    const bool several = parallel && inner.size() > 6;
    auto each = [&](size_t count, const std::function<void(u32)>& function) {
        if (several) {
            parallel(static_cast<u32>(count), function);
        } else {
            for (u32 i = 0; i < static_cast<u32>(count); ++i) {
                function(i);
            }
        }
    };
    each(tiles.size(), [&](u32 i) { FindWetRows(*tiles[i]); });
    // A tile (or border) with n substeps takes part in every (4 / n)-th one with a time step to match.
    // Every one of them is complete in itself, so tiles of different resolution exchange water safely.
    int substeps = 1;
    for (const Tile* tile : tiles) {
        substeps = std::max(substeps, tile->substeps);
    }

    stats.substeps = static_cast<u32>(substeps);
    std::vector<Tile*> now;             // inside
    std::array<std::vector<Work>, 2> nowBorders;
    std::vector<Tile*> touched;         // any of its spans
    std::unordered_set<Tile*> touchedSet;
    for (int sub = 0; sub < substeps; ++sub) {
        auto takesPart = [&](int n) { return sub % (substeps / n) == 0; };
        now.clear();
        touched.clear();
        touchedSet.clear();
        auto touch = [&](Tile* tile) {
            if (touchedSet.insert(tile).second) {
                touched.push_back(tile);
            }
        };
        for (Tile* tile : inner) {
            if (takesPart(tile->substeps)) {
                now.push_back(tile);
                touch(tile);
            }
        }
        for (size_t axis = 0; axis < 2; ++axis) {
            nowBorders[axis].clear();
            for (const Work& w : borders[axis]) {
                if (takesPart(w.substeps)) {
                    nowBorders[axis].push_back(w);
                    touch(w.tile);
                    touch(w.other);
                }
            }
        }
        each(now.size(), [&](u32 i) {
            const f32 dt = kStep / static_cast<f32>(now[i]->substeps);
            AccelerateFaces(*now[i], kInnerX, *now[i], dt);
            AccelerateFaces(*now[i], kInnerZ, *now[i], dt);
        });
        for (const auto& border : nowBorders) {
            each(border.size(), [&](u32 i) {
                AccelerateFaces(*border[i].tile, border[i].set, *border[i].other, kStep / static_cast<f32>(border[i].substeps));
            });
        }
        each(touched.size(), [&](u32 i) { LimitSpans(*touched[i]); });
        bool tighten = false;
        for (Tile* tile : touched) { // only where water backs up, and next to it
            tile->tighten = tile->limited || std::any_of(tile->neighbours.begin(), tile->neighbours.end(), [&](const Tile* n) {
                                return n && n->limited && touchedSet.contains(const_cast<Tile*>(n));
                            });
            tighten = tighten || tile->tighten;
        }
        if (tighten) {
            for (int pass = 0; pass < kLimitPasses; ++pass) {
                each(now.size(), [&](u32 i) {
                    if (now[i]->tighten) {
                        CountLeaving(*now[i], kInnerX, *now[i]);
                        CountLeaving(*now[i], kInnerZ, *now[i]);
                    }
                });
                for (const auto& border : nowBorders) {
                    each(border.size(), [&](u32 i) { CountLeaving(*border[i].tile, border[i].set, *border[i].other); });
                }
                each(touched.size(), [&](u32 i) {
                    if (touched[i]->tighten) {
                        TightenLimits(*touched[i]);
                    }
                });
            }
        }
        each(now.size(), [&](u32 i) {
            MoveFaces(*now[i], kInnerX, *now[i]);
            MoveFaces(*now[i], kInnerZ, *now[i]);
        });
        for (const auto& border : nowBorders) {
            each(border.size(), [&](u32 i) { MoveFaces(*border[i].tile, border[i].set, *border[i].other); });
        }
        each(touched.size(), [&](u32 i) { FinishSubstep(*touched[i]); });
    }
    // As many substeps next time as the fastest and the deepest water in the tile need.
    for (Tile* tile : tiles) {
        f32 need = 1.0f;
        for (u32 set = 0; set < kFaceSets; ++set) {
            need = std::max({need, tile->fastest[set] * kStep * 1.15f, std::sqrt(tile->deepest[set] / StableDepth(kStep))});
        }
        tile->alertSteps = std::max(0, tile->alertSteps - 1);
        tile->substeps = tile->alertSteps > 0 || need > 2.0f ? kMaxSubsteps : need > 1.0f ? 2 : 1;
    }

    stats.flowMs = clock.Elapsed() * 1000.0 - stats.inputMs;
    for (Tile* tile : inner) {
        EmitSpill(*tile, kInnerX, *tile);
        EmitSpill(*tile, kInnerZ, *tile);
    }
    for (const auto& border : borders) {
        for (const Work& w : border) {
            EmitSpill(*w.tile, w.set, *w.other);
        }
    }
    MoveParcels();
    stats.parcelMs = clock.Elapsed() * 1000.0 - stats.inputMs - stats.flowMs;

    auto movementOf = [](const Tile& tile) {
        f32 m = *std::max_element(tile.movement.begin(), tile.movement.end());
        if (tile.neighbours[2]) m = std::max(m, tile.neighbours[2]->movement[kBorderX]);
        if (tile.neighbours[3]) m = std::max(m, tile.neighbours[3]->movement[kBorderZ]);
        return m;
    };
    each(tiles.size(), [&](u32 i) {
        Tile* tile = tiles[i];
        const f32 movement = movementOf(*tile);
        if (!tile->awake && movement > kCalmFlow) {
            tile->awake = true;
            tile->calmSteps = 0;
        }
        if (tile->awake) {
            FinishTile(*tile, movement);
            HoldRiver(*tile);
        }
        tile->spreads = std::any_of(tile->spans.begin(), tile->spans.end(),
                                    [](const Span& s) { return s.depth > 0.0f && !s.river; });
    });

    // Look ahead: every tile next to water has to be there before the water arrives.
    for (auto& [column, tile] : m_tiles) {
        tile->parcels = 0;
    }
    for (const Parcel& p : m_parcels) {
        const ChunkCoord c = ColumnOf(FloorToInt(p.position[0]), FloorToInt(p.position[2]));
        if (Tile* tile = FindTileMutable(c)) {
            if (tile->parcels++ == 0) {
                tile->changed = true;
            }
        } else {
            m_wanted.insert(c);
        }
    }
    std::vector<ChunkCoord> unused;
    for (auto& [column, tile] : m_tiles) {
        bool wetAround = false;
        for (i32 z = -1; z <= 1; ++z) {
            for (i32 x = -1; x <= 1; ++x) {
                const auto it = m_tiles.find({column.x + x, 0, column.z + z});
                if (it == m_tiles.end()) {
                    if (tile->spreads || tile->parcels > 0) {
                        m_wanted.insert({column.x + x, 0, column.z + z});
                    }
                } else {
                    wetAround = wetAround || it->second->spreads || it->second->parcels > 0;
                }
            }
        }
        tile->drySteps = wetAround ? 0 : tile->drySteps + 1;
        if (tile->drySteps > kKeepDrySteps) {
            unused.push_back(column);
        }
        if (tile->changed) {
            m_changed.insert(column);
            tile->changed = tile->parcels > 0; // its parcels move, or will be gone next time
        }
    }
    for (const ChunkCoord& c : unused) {
        m_changed.insert(c);
        m_tiles.erase(c);
        m_linksStale = true;
        m_lastTile = nullptr;
    }

    for (const auto& [column, tile] : m_tiles) {
        if (tile->awake) {
            for (const Span& s : tile->spans) {
                stats.columns += s.depth > 0.0f && !s.river ? 1u : 0u;
            }
        }
    }
    stats.droplets = static_cast<u32>(m_parcels.size());
    stats.milliseconds = clock.Elapsed() * 1000.0;
    return stats;
}

WaterStepStats WaterSimulation::Step() {
    PrepareStep();
    return RunStep();
}

// ------------------------------------------------------------------------------------------------
// Reading
// ------------------------------------------------------------------------------------------------

WaterLevel WaterSimulation::Level(VoxelCoord v) const {
    const SpanRef ref = FindSpan(v.x, static_cast<f32>(v.y) + 0.5f, v.z);
    if (!ref.tile || ref.Get().depth <= 0.0f) {
        return 0;
    }
    const f32 y = static_cast<f32>(v.y);
    const f32 part = std::min(ref.Get().Top(), y + 1.0f) - std::max(ref.Get().base, y);
    return static_cast<WaterLevel>(std::clamp(part, 0.0f, 1.0f) * static_cast<f32>(kFull) + 0.5f);
}

u64 WaterSimulation::TotalWater() const {
    f64 total = 0.0;
    for (const auto& [column, tile] : m_tiles) {
        for (const Span& s : tile->spans) {
            total += s.river ? 0.0f : s.depth;
        }
        for (const auto& set : tile->faces) {
            for (const Face& f : set) {
                total += std::abs(f.spill);
            }
        }
    }
    for (const Parcel& p : m_parcels) {
        total += p.volume;
    }
    return static_cast<u64>(total * kFull + 0.5);
}

bool WaterSimulation::HasWork() const {
    if (!m_parcels.empty() || !m_inputs.empty() || !m_wanted.empty() || !m_changed.empty()) {
        return true;
    }
    return AwakeTileCount() > 0;
}

u32 WaterSimulation::AwakeTileCount() const {
    u32 count = 0;
    for (const auto& [column, tile] : m_tiles) {
        count += tile->awake ? 1u : 0u;
    }
    return count;
}

std::vector<ChunkCoord> WaterSimulation::TakeChangedTiles() {
    std::vector<ChunkCoord> changed(m_changed.begin(), m_changed.end());
    m_changed.clear();
    return changed;
}

WaterView::TilePtr WaterSimulation::MakeView(ChunkCoord column) const {
    const Tile* tile = FindTile(column);
    if (!tile || !tile->wet) {
        return nullptr;
    }
    auto view = std::make_shared<ViewTile>();
    view->start = tile->start;
    view->spans.reserve(tile->spans.size());
    for (const Span& s : tile->spans) {
        view->spans.push_back({s.floor, s.ceiling, s.base, s.depth > 0.0f ? s.Top() : s.base, 0.0f, 0.0f});
    }
    // Each face's speed counts half for the spans on both sides.
    for (const Face& f : tile->faces[kInnerX]) {
        view->spans[f.a].flowX += f.speed * 0.5f;
        view->spans[f.b].flowX += f.speed * 0.5f;
    }
    for (const Face& f : tile->faces[kInnerZ]) {
        view->spans[f.a].flowZ += f.speed * 0.5f;
        view->spans[f.b].flowZ += f.speed * 0.5f;
    }
    return view;
}

} // namespace nova::water
