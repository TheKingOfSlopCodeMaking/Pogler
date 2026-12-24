#include "Voxel/WorldShape.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <tuple>
#include <unordered_set>

#include "Voxel/Noise.h"

namespace nova::voxel {
namespace {

using Vec = std::array<f64, 3>;

Vec operator+(const Vec& a, const Vec& b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
Vec operator-(const Vec& a, const Vec& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
Vec operator*(const Vec& a, f64 s) { return {a[0] * s, a[1] * s, a[2] * s}; }

i32 Floor(f64 v) { return static_cast<i32>(std::floor(v)); }

using ChunkSet = std::unordered_set<ChunkCoord, ChunkCoordHash>;

// Nearest chunks first is nobody's business here, but the same order on every machine is.
std::vector<ChunkCoord> Sorted(const ChunkSet& set) {
    std::vector<ChunkCoord> chunks(set.begin(), set.end());
    std::ranges::sort(chunks, [](const ChunkCoord& a, const ChunkCoord& b) { return std::tie(a.y, a.z, a.x) < std::tie(b.y, b.z, b.x); });
    return chunks;
}

// ---- Turned boxes ----------------------------------------------------------------------------------------

// Rasterizes something described in its own box of voxels: `sample(x, y, z)` gives the material at a voxel
// inside of `size`.
template <class Sample>
class TurnedShape final : public WorldShape {
public:
    TurnedShape(const ShapePose& pose, const std::array<u32, 3>& size, Sample sample)
        : m_position(pose.position), m_rotation(ShapeRotation::From(pose.degrees)), m_size(size), m_sample(std::move(sample)) {
        m_middle = {static_cast<f64>(size[0]) * 0.5, 0.0, static_cast<f64>(size[2]) * 0.5};
        m_straight = m_rotation.IsStraight();
        Vec lo{1e30, 1e30, 1e30}, hi{-1e30, -1e30, -1e30};
        for (const Vec& c : ShapeCorners(pose, size)) {
            for (size_t a = 0; a < 3; ++a) {
                lo[a] = std::min(lo[a], c[a]);
                hi[a] = std::max(hi[a], c[a]);
            }
        }
        const f64 slack = m_straight ? 1e-6 : 1.0;
        const ChunkCoord c0 = ChunkOf({Floor(lo[0] - slack + 2e-6), Floor(lo[1] - slack + 2e-6), Floor(lo[2] - slack + 2e-6)});
        const ChunkCoord c1 = ChunkOf({Floor(hi[0] + slack - 2e-6), Floor(hi[1] + slack - 2e-6), Floor(hi[2] + slack - 2e-6)});
        // Leaves out the chunks of the upright box that the turned one does not touch.
        constexpr f64 kHalf = kChunkEdge * 0.5;
        for (i32 y = c0.y; y <= c1.y; ++y) {
            for (i32 z = c0.z; z <= c1.z; ++z) {
                for (i32 x = c0.x; x <= c1.x; ++x) {
                    const VoxelCoord o = ChunkOrigin({x, y, z});
                    const Vec middle = Own({o.x + kHalf, o.y + kHalf, o.z + kHalf});
                    bool apart = false;
                    for (size_t a = 0; a < 3; ++a) {
                        f64 reach = slack;
                        for (size_t w = 0; w < 3; ++w) {
                            reach += std::abs(m_rotation.axis[a][w]) * kHalf;
                        }
                        apart |= middle[a] < -reach || middle[a] > static_cast<f64>(m_size[a]) + reach;
                    }
                    if (!apart) {
                        m_chunks.push_back({x, y, z});
                    }
                }
            }
        }
    }

    bool Rasterize(ChunkCoord coord, std::span<MaterialId> out) const override {
        const VoxelCoord o = ChunkOrigin(coord);
        const Vec step{m_rotation.axis[0][0], m_rotation.axis[1][0], m_rotation.axis[2][0]}; // own coordinates per voxel along x
        const f64 slack = m_straight ? 0.0 : kThick;
        bool any = false;
        for (i32 y = 0; y < kChunkEdge; ++y) {
            for (i32 z = 0; z < kChunkEdge; ++z) {
                const Vec start = Own({o.x + 0.5, o.y + y + 0.5, o.z + z + 0.5});
                // The part of the row inside the box.
                f64 from = 0.0, to = kChunkEdge - 1;
                for (size_t a = 0; a < 3; ++a) {
                    const f64 lo = -slack - 1e-6, hi = static_cast<f64>(m_size[a]) + slack + 1e-6;
                    if (std::abs(step[a]) < 1e-12) {
                        if (start[a] < lo || start[a] > hi) {
                            to = -1.0;
                        }
                        continue;
                    }
                    const f64 t0 = (lo - start[a]) / step[a], t1 = (hi - start[a]) / step[a];
                    from = std::max(from, std::min(t0, t1));
                    to = std::min(to, std::max(t0, t1));
                }
                if (to < from) {
                    continue;
                }
                MaterialId* row = &out[static_cast<size_t>(kChunkEdge * (z + kChunkEdge * y))];
                for (i32 x = static_cast<i32>(std::ceil(from)); x <= Floor(to); ++x) {
                    if (const MaterialId m = Sampled(start + step * static_cast<f64>(x)); m != kAirMaterial) {
                        row[x] = m;
                        any = true;
                    }
                }
            }
        }
        return any;
    }

    MaterialId At(VoxelCoord v) const override { return Sampled(Own({v.x + 0.5, v.y + 0.5, v.z + 0.5})); }

private:
    [[nodiscard]] Vec Own(const Vec& world) const { return m_rotation.TurnBack(world - m_position) + m_middle; }
    [[nodiscard]] MaterialId Point(const Vec& p) const {
        const i32 x = Floor(p[0]), y = Floor(p[1]), z = Floor(p[2]);
        if (x < 0 || y < 0 || z < 0 || x >= static_cast<i32>(m_size[0]) || y >= static_cast<i32>(m_size[1]) || z >= static_cast<i32>(m_size[2])) {
            return kAirMaterial;
        }
        return m_sample(static_cast<u32>(x), static_cast<u32>(y), static_cast<u32>(z));
    }
    // Turned askew, a sheet one voxel thick would come out as voxels that only touch at edges, and fall
    // apart. So whatever has the thing within a third of a voxel of its middle is filled as well.
    static constexpr f64 kThick = 0.36;
    [[nodiscard]] MaterialId Sampled(const Vec& p) const {
        if (const MaterialId m = Point(p); m != kAirMaterial || m_straight) {
            return m;
        }
        for (size_t w = 0; w < 3; ++w) {
            const Vec d = Vec{m_rotation.axis[0][w], m_rotation.axis[1][w], m_rotation.axis[2][w]} * kThick;
            for (const Vec& near : {p + d, p - d}) {
                if (const MaterialId m = Point(near); m != kAirMaterial) {
                    return m;
                }
            }
        }
        return kAirMaterial;
    }

    Vec m_position;
    ShapeRotation m_rotation;
    std::array<u32, 3> m_size;
    Sample m_sample;
    Vec m_middle{};
    bool m_straight = true;
};

template <class Sample>
std::unique_ptr<WorldShape> MakeTurned(const ShapePose& pose, const std::array<u32, 3>& size, Sample sample) {
    return std::make_unique<TurnedShape<Sample>>(pose, size, std::move(sample));
}

// ---- Hills -----------------------------------------------------------------------------------------------

constexpr f64 kPerMeter = kVoxelsPerMeter;
constexpr i32 kKerb = 8; // voxels, the width of the wall around a platform

struct ReliefMap {
    u32 width = 0;
    std::vector<u16> top;       // of each column, voxels
    std::vector<MaterialId> skin; // of its uppermost layer
};

ReliefMap MakeReliefMap(const ReliefSettings& s) {
    const std::array<u32, 3> size = ReliefSize(s);
    const i32 w = static_cast<i32>(size[0]), d = static_cast<i32>(size[2]);
    ReliefMap map{size[0], std::vector<u16>(size_t{size[0]} * size[2]), std::vector<MaterialId>(size_t{size[0]} * size[2])};
    const f64 base = static_cast<f64>(s.base) * kPerMeter, hills = static_cast<f64>(s.hills) * kPerMeter;
    const f64 scale = static_cast<f64>(s.scale) * kPerMeter;
    const f64 rise = std::min(4.0 * kPerMeter, 0.35 * std::min(w, d)); // the hills begin this far from the edge
    const auto index = [&](i32 x, i32 z) { return static_cast<size_t>(x) + static_cast<size_t>(z) * size[0]; };
    std::vector<f64> height(map.top.size());
    for (i32 z = 0; z < d; ++z) {
        for (i32 x = 0; x < w; ++x) {
            const f64 edge = std::min({x, z, w - 1 - x, d - 1 - z}) - kKerb;
            f64 h = 0.0;
            if (edge > 0.0) {
                f64 sum = 0.0, all = 0.0, weight = 1.0, f = 1.0 / scale;
                for (u32 octave = 0; octave < 5; ++octave) {
                    sum += weight * Noise(x * f + 17.3 * octave, z * f - 9.1 * octave, s.seed + octave);
                    all += weight;
                    weight *= octave == 0 ? 0.42 : 0.45;
                    f *= 2.03;
                }
                const f64 n = std::clamp((sum / all - 0.22) / 0.56, 0.0, 1.0); // valleys lie flat at the height of the edge
                h = hills * n * n * (1.6 - 0.6 * n) * Smooth(std::clamp(edge / rise, 0.0, 1.0));
            }
            height[index(x, z)] = base + h;
        }
    }
    for (i32 z = 0; z < d; ++z) {
        for (i32 x = 0; x < w; ++x) {
            const f64 h = height[index(x, z)];
            map.top[index(x, z)] = static_cast<u16>(std::clamp(std::lround(h), 1l, static_cast<long>(size[1])));
            constexpr i32 kReach = 10;
            const auto at = [&](i32 ax, i32 az) { return height[index(std::clamp(ax, 0, w - 1), std::clamp(az, 0, d - 1))]; };
            const f64 slope = std::hypot(at(x + kReach, z) - at(x - kReach, z), at(x, z + kReach) - at(x, z - kReach)) / (2.0 * kReach);
            const f64 speckle = Noise(x * 0.11, z * 0.11, s.seed + 91) + 0.35 * Lattice(x, z, s.seed + 7);
            const f64 above = (h - base) / kPerMeter;
            MaterialId skin = materials::Grass;
            if (std::min({x, z, w - 1 - x, d - 1 - z}) < kKerb) {
                skin = materials::Masonry;
            } else if (above + speckle > 7.5) {
                skin = materials::Snow;
            } else if (slope + 0.30 * speckle > 1.05) {
                skin = materials::Stone;
            } else if (slope + 0.25 * speckle > 0.82) {
                skin = materials::Dirt;
            }
            map.skin[index(x, z)] = skin;
        }
    }
    return map;
}

// ---- Roads -----------------------------------------------------------------------------------------------


class RoadShape final : public WorldShape {
public:
    RoadShape(const RoadParts& parts, const RoadSettings& settings, const std::function<i32(f64, f64)>& ground, i32 bottom)
        : m_parts(parts), m_line(LayRoad(settings.points, kStep)) {
        if (m_line.size() < 2) {
            return;
        }
        f64 length = 0.0;
        m_along.push_back(0.0);
        for (size_t i = 1; i < m_line.size(); ++i) {
            length += std::hypot(m_line[i].at[0] - m_line[i - 1].at[0], m_line[i].at[2] - m_line[i - 1].at[2]);
            m_along.push_back(length);
        }
        ChunkSet chunks;
        const VoxelModel& deck = *m_parts.deck.model;
        const f64 half = static_cast<f64>(deck.size[0]) * 0.5;
        for (u32 i = 0; i + 1 < m_line.size(); ++i) {
            const RoadStation &a = m_line[i], &b = m_line[i + 1];
            f64 x0 = 1e30, x1 = -1e30, z0 = 1e30, z1 = -1e30;
            for (const RoadStation* s : {&a, &b}) {
                for (const f64 side : {-half - 1.0, half + 1.0}) {
                    const f64 x = s->at[0] + s->ahead[1] * side, z = s->at[2] - s->ahead[0] * side;
                    x0 = std::min(x0, x);
                    x1 = std::max(x1, x);
                    z0 = std::min(z0, z);
                    z1 = std::max(z1, z);
                }
            }
            const f64 y0 = std::min(a.at[1], b.at[1]) - m_parts.surface - 1.0;
            const f64 y1 = std::max(a.at[1], b.at[1]) - m_parts.surface + static_cast<f64>(deck.size[1]) + 1.0;
            const ChunkCoord c0 = ChunkOf({Floor(x0) - 1, Floor(y0), Floor(z0) - 1}), c1 = ChunkOf({Floor(x1) + 1, Floor(y1), Floor(z1) + 1});
            for (i32 z = c0.z; z <= c1.z; ++z) {
                for (i32 x = c0.x; x <= c1.x; ++x) {
                    m_cells[{x, 0, z}].push_back(i);
                    for (i32 y = c0.y; y <= c1.y; ++y) {
                        chunks.insert({x, y, z});
                    }
                }
            }
        }
        if (settings.piers && m_parts.pier.model) {
            for (f64 s = kFirstPier; s < length - 60.0; s += kPierDistance) {
                const RoadStation at = AtLength(s);
                const i32 top = Floor(at.at[1] - m_parts.surface + 0.5);
                const i32 foot = ground(at.at[0], at.at[2]);
                if (top - foot < 8) {
                    continue; // lies on the ground
                }
                AddUpright(m_parts.pier, at, 0.0, foot - 10, top, false, chunks, bottom);
            }
        }
        if (settings.lamps && m_parts.lamp.model) {
            for (f64 s = kFirstLamp; s < length - 60.0; s += kLampDistance) {
                const RoadStation at = AtLength(s);
                const i32 base = Floor(at.at[1] - m_parts.surface + kBarrierTop + 0.5);
                // The mast is at x = 6 of the lamp's model and stands on the middle of the barrier.
                AddUpright(m_parts.lamp, at, -half + 8.0 + static_cast<f64>(m_parts.lamp.model->size[0]) * 0.5 - 6.0, base - 3,
                           base + static_cast<i32>(m_parts.lamp.model->size[1]), true, chunks, base);
            }
        }
        m_chunks = Sorted(chunks);
    }

    bool Rasterize(ChunkCoord coord, std::span<MaterialId> out) const override {
        const VoxelCoord o = ChunkOrigin(coord);
        bool any = false;
        if (const auto cells = m_cells.find({coord.x, 0, coord.z}); cells != m_cells.end()) {
            for (const u32 cell : cells->second) {
                for (i32 z = 0; z < kChunkEdge; ++z) {
                    for (i32 x = 0; x < kChunkEdge; ++x) {
                        Column column;
                        if (!Locate(cell, o.x + x + 0.5, o.z + z + 0.5, column)) {
                            continue;
                        }
                        const i32 y0 = std::max(0, column.base - o.y);
                        const i32 y1 = std::min(kChunkEdge, column.base + static_cast<i32>(m_parts.deck.model->size[1]) - o.y);
                        for (i32 y = y0; y < y1; ++y) {
                            if (const MaterialId m = DeckAt(column, o.y + y); m != kAirMaterial) {
                                out[static_cast<size_t>(x + kChunkEdge * (z + kChunkEdge * y))] = m;
                                any = true;
                            }
                        }
                    }
                }
            }
        }
        if (const auto here = m_uprightsAt.find({coord.x, 0, coord.z}); here != m_uprightsAt.end()) {
            for (const u32 u : here->second) {
                const Upright& upright = m_uprights[u];
                const i32 y0 = std::max(0, upright.foot - o.y), y1 = std::min(kChunkEdge, upright.top - o.y);
                if (y0 >= y1) {
                    continue;
                }
                for (i32 z = 0; z < kChunkEdge; ++z) {
                    for (i32 x = 0; x < kChunkEdge; ++x) {
                        i32 px = 0, pz = 0;
                        if (!Under(upright, o.x + x + 0.5, o.z + z + 0.5, px, pz)) {
                            continue;
                        }
                        for (i32 y = y0; y < y1; ++y) {
                            if (const MaterialId m = UprightAt(upright, px, o.y + y, pz); m != kAirMaterial) {
                                out[static_cast<size_t>(x + kChunkEdge * (z + kChunkEdge * y))] = m;
                                any = true;
                            }
                        }
                    }
                }
            }
        }
        return any;
    }

    MaterialId At(VoxelCoord v) const override {
        const ChunkCoord c = ChunkOf(v);
        MaterialId found = kAirMaterial; // the last one written wins, as in Rasterize
        if (const auto cells = m_cells.find({c.x, 0, c.z}); cells != m_cells.end()) {
            for (const u32 cell : cells->second) {
                Column column;
                if (Locate(cell, v.x + 0.5, v.z + 0.5, column)) {
                    if (const MaterialId m = DeckAt(column, v.y); m != kAirMaterial) {
                        found = m;
                    }
                }
            }
        }
        if (const auto here = m_uprightsAt.find({c.x, 0, c.z}); here != m_uprightsAt.end()) {
            for (const u32 u : here->second) {
                i32 px = 0, pz = 0;
                if (v.y >= m_uprights[u].foot && v.y < m_uprights[u].top && Under(m_uprights[u], v.x + 0.5, v.z + 0.5, px, pz)) {
                    if (const MaterialId m = UprightAt(m_uprights[u], px, v.y, pz); m != kAirMaterial) {
                        found = m;
                    }
                }
            }
        }
        return found;
    }

private:
    static constexpr f64 kStep = 16.0;
    static constexpr f64 kFirstPier = 512.0, kPierDistance = 800.0; // voxels: every 20 m
    static constexpr f64 kFirstLamp = 672.0, kLampDistance = 1600.0;
    static constexpr f64 kBarrierTop = 63.0; // of the deck's model

    struct Column { // of voxels over one place on the road
        i32 x = 0, z = 0; // in the deck's model
        i32 base = 0;     // world height of its lowest voxel
    };
    // Something upright beside or under the road.
    struct Upright {
        const RoadParts::Part* part = nullptr;
        std::array<f64, 2> middle{}, ahead{};
        i32 foot = 0, top = 0; // top exclusive
        bool lamp = false;
    };

    [[nodiscard]] RoadStation AtLength(f64 s) const {
        const auto next = std::ranges::upper_bound(m_along, s);
        const size_t i = std::clamp<size_t>(static_cast<size_t>(next - m_along.begin()), 1, m_line.size() - 1);
        const f64 t = std::clamp((s - m_along[i - 1]) / std::max(m_along[i] - m_along[i - 1], 1e-9), 0.0, 1.0);
        const RoadStation &a = m_line[i - 1], &b = m_line[i];
        RoadStation r;
        r.at = a.at + (b.at - a.at) * t;
        r.ahead = {std::lerp(a.ahead[0], b.ahead[0], t), std::lerp(a.ahead[1], b.ahead[1], t)};
        const f64 length = std::max(std::hypot(r.ahead[0], r.ahead[1]), 1e-9);
        r.ahead = {r.ahead[0] / length, r.ahead[1] / length};
        return r;
    }

    // The cross-sections at the stations cut the road into cells that share their walls: every place on
    // the road is in one of them, without gaps in the bends.
    [[nodiscard]] bool Locate(u32 cell, f64 x, f64 z, Column& column) const {
        const RoadStation &a = m_line[cell], &b = m_line[cell + 1];
        const f64 before = (x - a.at[0]) * a.ahead[0] + (z - a.at[2]) * a.ahead[1];
        const f64 after = (x - b.at[0]) * b.ahead[0] + (z - b.at[2]) * b.ahead[1];
        if (before < 0.0 || after >= 0.0) {
            return false;
        }
        const f64 t = before / (before - after);
        const f64 cx = std::lerp(a.at[0], b.at[0], t), cz = std::lerp(a.at[2], b.at[2], t);
        f64 nx = std::lerp(a.ahead[1], b.ahead[1], t), nz = -std::lerp(a.ahead[0], b.ahead[0], t); // to the right
        const f64 length = std::max(std::hypot(nx, nz), 1e-9);
        const f64 side = ((x - cx) * nx + (z - cz) * nz) / length;
        const VoxelModel& deck = *m_parts.deck.model;
        column.x = Floor(side + static_cast<f64>(deck.size[0]) * 0.5);
        if (column.x < 0 || column.x >= static_cast<i32>(deck.size[0])) {
            return false;
        }
        const f64 s = std::lerp(m_along[cell], m_along[cell + 1], t);
        column.z = std::clamp(Floor(std::fmod(s, static_cast<f64>(deck.size[2]))), 0, static_cast<i32>(deck.size[2]) - 1);
        column.base = Floor(std::lerp(a.at[1], b.at[1], t) - m_parts.surface + 0.5);
        return true;
    }
    [[nodiscard]] MaterialId DeckAt(const Column& c, i32 y) const {
        const VoxelModel& deck = *m_parts.deck.model;
        const i32 own = y - c.base;
        if (own < 0 || own >= static_cast<i32>(deck.size[1])) {
            return kAirMaterial;
        }
        return m_parts.deck.ids[deck.voxels[deck.Index(static_cast<u32>(c.x), static_cast<u32>(own), static_cast<u32>(c.z))]];
    }

    void AddUpright(const RoadParts::Part& part, const RoadStation& at, f64 side, i32 foot, i32 top, bool lamp, ChunkSet& chunks, i32 deepest) {
        Upright u{.part = &part, .middle = {at.at[0] + at.ahead[1] * side, at.at[2] - at.ahead[0] * side}, .ahead = at.ahead, .foot = foot, .top = top, .lamp = lamp};
        const f64 reach = 0.5 * std::hypot(static_cast<f64>(part.model->size[0]), static_cast<f64>(part.model->size[2])) + 1.0;
        const ChunkCoord c0 = ChunkOf({Floor(u.middle[0] - reach), std::min(foot, deepest), Floor(u.middle[1] - reach)});
        const ChunkCoord c1 = ChunkOf({Floor(u.middle[0] + reach), top, Floor(u.middle[1] + reach)});
        for (i32 z = c0.z; z <= c1.z; ++z) {
            for (i32 x = c0.x; x <= c1.x; ++x) {
                m_uprightsAt[{x, 0, z}].push_back(static_cast<u32>(m_uprights.size()));
                for (i32 y = c0.y; y <= c1.y; ++y) {
                    chunks.insert({x, y, z});
                }
            }
        }
        m_uprights.push_back(u);
    }
    [[nodiscard]] static bool Under(const Upright& u, f64 x, f64 z, i32& px, i32& pz) {
        const f64 dx = x - u.middle[0], dz = z - u.middle[1];
        px = Floor(dx * u.ahead[1] - dz * u.ahead[0] + static_cast<f64>(u.part->model->size[0]) * 0.5);
        pz = Floor(dx * u.ahead[0] + dz * u.ahead[1] + static_cast<f64>(u.part->model->size[2]) * 0.5);
        return px >= 0 && pz >= 0 && px < static_cast<i32>(u.part->model->size[0]) && pz < static_cast<i32>(u.part->model->size[2]);
    }
    [[nodiscard]] static MaterialId UprightAt(const Upright& u, i32 px, i32 y, i32 pz) {
        const VoxelModel& model = *u.part->model;
        const i32 height = static_cast<i32>(model.size[1]);
        const i32 below = u.top - 1 - y; // under its top
        i32 own = height - 1 - below;
        if (!u.lamp) {
            // The head and the foot of a pier as they are, the legs between them as long as needed.
            constexpr i32 kHead = 24, kFoot = 32;
            if (below >= kHead) {
                own = std::min(y - u.foot, kFoot + 8);
            }
        }
        own = std::clamp(own, 0, height - 1);
        return u.part->ids[model.voxels[model.Index(static_cast<u32>(px), static_cast<u32>(own), static_cast<u32>(pz))]];
    }

    RoadParts m_parts;
    std::vector<RoadStation> m_line;
    std::vector<f64> m_along; // length up to each station
    std::unordered_map<ChunkCoord, std::vector<u32>, ChunkCoordHash> m_cells, m_uprightsAt; // by column of chunks (y = 0)
    std::vector<Upright> m_uprights;
};

} // namespace

ShapeRotation ShapeRotation::From(const std::array<f32, 3>& degrees) {
    std::array<f64, 3> s{}, c{};
    for (size_t i = 0; i < 3; ++i) {
        const f64 a = std::remainder(static_cast<f64>(degrees[i]), 360.0) * std::numbers::pi / 180.0;
        const auto exact = [](f64 v) { return std::abs(v) < 1e-9 ? 0.0 : std::abs(std::abs(v) - 1.0) < 1e-9 ? std::copysign(1.0, v) : v; };
        s[i] = exact(std::sin(a));
        c[i] = exact(std::cos(a));
    }
    const auto turn = [&](Vec v) {
        v = {v[0] * c[2] - v[1] * s[2], v[0] * s[2] + v[1] * c[2], v[2]}; // roll
        v = {v[0], v[1] * c[1] - v[2] * s[1], v[1] * s[1] + v[2] * c[1]}; // pitch
        return Vec{v[0] * c[0] + v[2] * s[0], v[1], v[2] * c[0] - v[0] * s[0]}; // yaw
    };
    ShapeRotation r;
    r.axis = {turn({1, 0, 0}), turn({0, 1, 0}), turn({0, 0, 1})};
    return r;
}

std::array<f64, 3> ShapeRotation::Turn(const std::array<f64, 3>& v) const {
    return axis[0] * v[0] + axis[1] * v[1] + axis[2] * v[2];
}

std::array<f64, 3> ShapeRotation::TurnBack(const std::array<f64, 3>& v) const {
    const auto along = [&](size_t a) { return axis[a][0] * v[0] + axis[a][1] * v[1] + axis[a][2] * v[2]; };
    return {along(0), along(1), along(2)};
}

bool ShapeRotation::IsStraight() const {
    for (const auto& a : axis) {
        for (const f64 v : a) {
            if (v != 0.0 && std::abs(v) != 1.0) {
                return false;
            }
        }
    }
    return true;
}

std::array<std::array<f64, 3>, 8> ShapeCorners(const ShapePose& pose, const std::array<u32, 3>& size) {
    const ShapeRotation r = ShapeRotation::From(pose.degrees);
    std::array<std::array<f64, 3>, 8> corners{};
    for (size_t i = 0; i < 8; ++i) {
        const Vec own{((i & 1) != 0 ? 0.5 : -0.5) * size[0], (i & 4) != 0 ? static_cast<f64>(size[1]) : 0.0, ((i & 2) != 0 ? 0.5 : -0.5) * size[2]};
        corners[i] = pose.position + r.Turn(own);
    }
    return corners;
}

f64 ShapeSink(const std::array<f32, 3>& degrees, const std::array<u32, 3>& size) {
    f64 sink = 0.0;
    for (const auto& c : ShapeCorners({{}, degrees}, size)) {
        sink = std::max(sink, -c[1]);
    }
    return sink;
}

std::unique_ptr<WorldShape> MakeModelShape(std::shared_ptr<const VoxelModel> model, std::vector<MaterialId> ids, const ShapePose& pose) {
    const std::array<u32, 3> size = model->size;
    return MakeTurned(pose, size, [model = std::move(model), ids = std::move(ids)](u32 x, u32 y, u32 z) {
        return ids[model->voxels[model->Index(x, y, z)]];
    });
}

ReliefSettings Clamped(ReliefSettings s) {
    const auto within = [](f32 v, f32 lo, f32 hi, f32 otherwise) { return std::isfinite(v) ? std::clamp(v, lo, hi) : otherwise; };
    s.width = within(s.width, kReliefSmallest, kReliefLargest, 20.0f);
    s.depth = within(s.depth, kReliefSmallest, kReliefLargest, 20.0f);
    s.base = within(s.base, 0.1f, kReliefHighest, 1.0f);
    s.hills = within(s.hills, 0.0f, kReliefHighest, 4.0f);
    s.scale = within(s.scale, 1.0f, 60.0f, 9.0f);
    return s;
}

std::array<u32, 3> ReliefSize(const ReliefSettings& settings) {
    const ReliefSettings s = Clamped(settings);
    const auto voxels = [](f32 meters) { return static_cast<u32>(std::max(1l, std::lround(static_cast<f64>(meters) * kPerMeter))); };
    return {voxels(s.width), voxels(s.base + s.hills), voxels(s.depth)};
}

std::unique_ptr<WorldShape> MakeReliefShape(const ReliefSettings& settings, const ShapePose& pose) {
    const ReliefSettings s = Clamped(settings);
    return MakeTurned(pose, ReliefSize(s), [map = std::make_shared<const ReliefMap>(MakeReliefMap(s))](u32 x, u32 y, u32 z) {
        const size_t i = x + size_t{map->width} * z;
        const u32 top = map->top[i];
        if (y >= top) {
            return kAirMaterial;
        }
        const u32 depth = top - y;
        const MaterialId skin = map->skin[i];
        if (skin == materials::Masonry) {
            return skin;
        }
        return depth <= 3 ? skin : depth <= 14 && skin != materials::Stone ? materials::Dirt : materials::Stone;
    });
}

std::vector<RoadStation> LayRoad(std::span<const std::array<f64, 3>> given, f64 step) {
    // Points on top of each other have no direction.
    std::vector<Vec> points;
    for (const Vec& p : given) {
        if (points.empty() || std::hypot(p[0] - points.back()[0], p[2] - points.back()[2]) > 4.0) {
            points.push_back(p);
        }
    }
    if (points.size() < 2) {
        return {};
    }
    // Centripetal Catmull-Rom: passes every point, without loops however unevenly they lie.
    const auto point = [&](i32 i) {
        const i32 last = static_cast<i32>(points.size()) - 1;
        if (i < 0) {
            return points[0] + (points[0] - points[1]);
        }
        if (i > last) {
            const size_t e = static_cast<size_t>(last);
            return points[e] + (points[e] - points[e - 1]);
        }
        return points[static_cast<size_t>(i)];
    };
    std::vector<Vec> fine;
    for (i32 i = 0; i + 1 < static_cast<i32>(points.size()); ++i) {
        const std::array<Vec, 4> p{point(i - 1), point(i), point(i + 1), point(i + 2)};
        std::array<f64, 4> t{};
        for (size_t k = 1; k < 4; ++k) {
            const Vec d = p[k] - p[k - 1];
            t[k] = t[k - 1] + std::max(std::pow(d[0] * d[0] + d[1] * d[1] + d[2] * d[2], 0.25), 1e-6);
        }
        const i32 parts = std::max(4, Floor(std::hypot(p[2][0] - p[1][0], p[2][2] - p[1][2]) / 4.0));
        for (i32 k = 0; k < parts; ++k) {
            const f64 u = std::lerp(t[1], t[2], static_cast<f64>(k) / parts);
            const auto mix = [&](const Vec& a, const Vec& b, f64 ta, f64 tb) { return a * ((tb - u) / (tb - ta)) + b * ((u - ta) / (tb - ta)); };
            const Vec a1 = mix(p[0], p[1], t[0], t[1]), a2 = mix(p[1], p[2], t[1], t[2]), a3 = mix(p[2], p[3], t[2], t[3]);
            fine.push_back(mix(mix(a1, a2, t[0], t[2]), mix(a2, a3, t[1], t[3]), t[1], t[2]));
        }
    }
    fine.push_back(points.back());

    std::vector<f64> along{0.0};
    for (size_t i = 1; i < fine.size(); ++i) {
        along.push_back(along.back() + std::hypot(fine[i][0] - fine[i - 1][0], fine[i][2] - fine[i - 1][2]));
    }
    const size_t count = std::max<size_t>(1, static_cast<size_t>(std::lround(along.back() / std::max(step, 1.0))));
    std::vector<RoadStation> line(count + 1);
    size_t k = 1;
    for (size_t i = 0; i <= count; ++i) {
        const f64 s = along.back() * static_cast<f64>(i) / static_cast<f64>(count);
        while (k + 1 < along.size() && along[k] < s) {
            ++k;
        }
        const f64 t = std::clamp((s - along[k - 1]) / std::max(along[k] - along[k - 1], 1e-9), 0.0, 1.0);
        line[i].at = fine[k - 1] + (fine[k] - fine[k - 1]) * t;
    }
    for (size_t i = 0; i <= count; ++i) {
        const Vec& a = line[i > 0 ? i - 1 : 0].at;
        const Vec& b = line[std::min(i + 1, count)].at;
        const f64 length = std::max(std::hypot(b[0] - a[0], b[2] - a[2]), 1e-9);
        line[i].ahead = {(b[0] - a[0]) / length, (b[2] - a[2]) / length};
    }
    return line;
}

std::unique_ptr<WorldShape> MakeRoadShape(const RoadParts& parts, const RoadSettings& settings, const std::function<i32(f64, f64)>& ground, i32 bottom) {
    return std::make_unique<RoadShape>(parts, settings, ground, bottom);
}

} // namespace nova::voxel
