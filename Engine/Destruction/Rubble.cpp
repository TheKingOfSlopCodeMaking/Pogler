#include "Destruction/Rubble.h"

#include <algorithm>
#include <utility>
#include <cmath>

#include "Core/Assert.h"

using namespace DirectX;

namespace nova::destruction {
namespace {

constexpr f32 kGravity = 9.81f / voxel::kDefaultVoxelSize; // voxels per second squared
constexpr f32 kMaxSpeed = 1'000.0f;    // 25 m/s
constexpr f32 kBounce = 0.22f;         // speed kept when it hits something
constexpr f32 kFriction = 0.72f;       // of the other directions, per hit
constexpr f32 kSettleSpeed = 32.0f;    // slower than this on the ground: comes to rest
constexpr f32 kPatience = 12.0f;       // seconds until it settles even if it still rolls
constexpr f32 kPlacedSeconds = 0.35f;  // shown on after it became part of the world
constexpr f32 kPlacedSecondsMax = 2.5f;
// Timer of a held grain that has to go. Not larger: a step of 1/60 s added to a million is rounded away,
// and the grain would hang in the air for good.
constexpr f32 kFadeAfter = 4096.0f;
constexpr i32 kMaxEdge = 6;       // of a grain,
constexpr i32 kMaxCoarseEdge = 10; // and when so much breaks at once that the grains have to be large
constexpr f32 kCoarseVolume = 45.0f;
constexpr f32 kLowest = -4'000.0f;     // voxels; below everything

struct Random {
    u64 state;
    f32 operator()() { // [0, 1)
        state += 0x9E3779B97F4A7C15ull;
        u64 z = state;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return static_cast<f32>((z ^ (z >> 31)) >> 40) / static_cast<f32>(1u << 24);
    }
};

class Breaker {
public:
    Breaker(const voxel::DetachedCluster& grid, const BreakSettings& settings)
        : m_grid(grid), m_settings(settings), m_maxEdge(settings.volume > kCoarseVolume ? kMaxCoarseEdge : kMaxEdge), m_random{settings.seed} {}

    std::vector<GrainBox> Run() {
        // Blocks a few grains wide first, so that the cuts below only look at a few cells each.
        const i32 edge = std::clamp(static_cast<i32>(std::lround(2.2f * std::cbrt(std::max(m_settings.volume, 1.0f)))), 3, 16);
        for (i32 y = 0; y < m_grid.size[1]; y += edge) {
            for (i32 z = 0; z < m_grid.size[2]; z += edge) {
                for (i32 x = 0; x < m_grid.size[0]; x += edge) {
                    Split({x, y, z}, {std::min(x + edge, m_grid.size[0]), std::min(y + edge, m_grid.size[1]),
                                      std::min(z + edge, m_grid.size[2])});
                }
            }
        }
        return std::move(m_out);
    }

private:
    void Split(std::array<i32, 3> lo, std::array<i32, 3> hi) {
        // Shrink to what is solid.
        std::array<i32, 3> a = hi, b = lo;
        i32 count = 0;
        voxel::MaterialId material = voxel::kAirMaterial;
        for (i32 y = lo[1]; y < hi[1]; ++y) {
            for (i32 z = lo[2]; z < hi[2]; ++z) {
                for (i32 x = lo[0]; x < hi[0]; ++x) {
                    const voxel::MaterialId m = m_grid.materials[m_grid.Index(x, y, z)];
                    if (m == voxel::kAirMaterial) {
                        continue;
                    }
                    ++count;
                    if (material == voxel::kAirMaterial || m_random() * static_cast<f32>(count) < 1.0f) {
                        material = m; // any of its voxels, equally likely
                    }
                    a = {std::min(a[0], x), std::min(a[1], y), std::min(a[2], z)};
                    b = {std::max(b[0], x + 1), std::max(b[1], y + 1), std::max(b[2], z + 1)};
                }
            }
        }
        if (count == 0) {
            return;
        }
        const std::array<i32, 3> size{b[0] - a[0], b[1] - a[1], b[2] - a[2]};
        const i32 volume = size[0] * size[1] * size[2];
        const f32 r = m_random();
        const f32 limit = m_settings.volume * (0.3f + 2.4f * r * r);
        const i32 longest = std::max({size[0], size[1], size[2]});
        if (volume == 1 || (longest <= m_maxEdge && static_cast<f32>(volume) <= limit && count * 4 >= volume * 3)) {
            if (m_settings.keep >= 1.0f || m_random() < m_settings.keep) {
                m_out.push_back({a, size, material});
            }
            return;
        }
        const size_t axis = size[0] == longest ? 0 : size[1] == longest ? 1 : 2;
        const i32 cut = std::clamp(static_cast<i32>(std::lround(static_cast<f32>(longest) * (0.3f + 0.4f * m_random()))), 1, longest - 1);
        std::array<i32, 3> middleHi = b, middleLo = a;
        middleHi[axis] = a[axis] + cut;
        middleLo[axis] = a[axis] + cut;
        Split(a, middleHi);
        Split(middleLo, b);
    }

    const voxel::DetachedCluster& m_grid;
    const BreakSettings& m_settings;
    i32 m_maxEdge;
    Random m_random;
    std::vector<GrainBox> m_out;
};

i32 Floor(f32 v) { return static_cast<i32>(std::floor(v)); }

} // namespace

std::vector<GrainBox> BreakIntoGrains(const voxel::DetachedCluster& grid, const BreakSettings& settings) {
    return Breaker(grid, settings).Run();
}

std::vector<Grain> MakeRubble(const RubbleSource& source, u32 maxGrains, u64 seed) {
    std::vector<Grain> grains;
    if (!source.voxels || source.voxels->voxelCount == 0 || maxGrains == 0) {
        return grains;
    }
    const f32 count = static_cast<f32>(source.voxels->voxelCount);
    BreakSettings settings{.volume = 7.0f, .keep = 1.0f, .seed = seed};
    switch (source.cause) {
    case RubbleSource::Cause::Crumbled: settings.volume = std::clamp(0.4f * std::cbrt(count), 4.0f, 20.0f); break;
    case RubbleSource::Cause::Strike: settings.volume = 14.0f; break;
    case RubbleSource::Cause::Cut: settings = {.volume = 2.5f, .keep = 0.5f, .seed = seed}; break;
    case RubbleSource::Cause::Blast: // the bigger, the more is blown to dust
        settings.volume = std::clamp(0.4f * std::cbrt(count), 5.0f, 30.0f);
        settings.keep = std::clamp(1.15f - 0.12f * std::log10(std::max(count, 10.0f)), 0.5f, 0.9f);
        break;
    }
    settings.volume = std::max(settings.volume, 1.7f * count * settings.keep / static_cast<f32>(maxGrains));

    const std::vector<GrainBox> boxes = BreakIntoGrains(*source.voxels, settings);
    grains.reserve(boxes.size());
    destruction::Random random{seed ^ 0xD1B54A32D192ED03ull};
    const auto around = [&](f32 size) { return (random() * 2.0f - 1.0f) * size; };
    const XMVECTOR q = XMLoadFloat4(&source.rotation);
    for (const GrainBox& b : boxes) {
        Grain g;
        XMFLOAT3 p;
        XMStoreFloat3(&p, XMVector3Rotate(XMVectorSet(static_cast<f32>(b.min[0]) + static_cast<f32>(b.size[0]) * 0.5f,
                                                      static_cast<f32>(b.min[1]) + static_cast<f32>(b.size[1]) * 0.5f,
                                                      static_cast<f32>(b.min[2]) + static_cast<f32>(b.size[2]) * 0.5f, 0),
                                          q));
        g.position = {source.origin[0] + p.x, source.origin[1] + p.y, source.origin[2] + p.z};
        g.previous = g.position;
        g.rotation = source.rotation;
        g.previousRotation = g.rotation;
        g.material = b.material;
        const std::array<i32, 3> from{source.colorOrigin.x + b.min[0], source.colorOrigin.y + b.min[1], source.colorOrigin.z + b.min[2]};
        for (size_t a = 0; a < 3; ++a) {
            g.size[a] = static_cast<u8>(b.size[a]);
            g.colorOrigin[a] = static_cast<i16>(std::clamp(from[a], -32'000, 32'000));
        }

        std::array<f32, 3> away{g.position[0] - source.center[0], g.position[1] - source.center[1], g.position[2] - source.center[2]};
        const f32 distance = std::max(std::hypot(away[0], away[1], away[2]), 0.5f);
        for (f32& a : away) {
            a /= distance;
        }
        const f32 near = 1.0f - 0.6f * std::min(distance / std::max(source.radius, 1.0f), 1.0f);
        f32 spin = 5.0f;
        g.velocity = source.velocity;
        switch (source.cause) {
        case RubbleSource::Cause::Crumbled:
            for (size_t a = 0; a < 3; ++a) {
                g.velocity[a] += around(14.0f);
            }
            break;
        case RubbleSource::Cause::Cut:
            for (size_t a = 0; a < 3; ++a) {
                g.velocity[a] += around(20.0f);
            }
            break;
        case RubbleSource::Cause::Blast: {
            const f32 speed = 230.0f * std::sqrt(std::clamp(source.power, 0.0f, 2.0f)) * near * (0.4f + 1.1f * random());
            g.velocity[0] += away[0] * speed + around(30.0f);
            g.velocity[1] += (away[1] + 0.45f) * speed + around(30.0f); // the open side is up more often than not
            g.velocity[2] += away[2] * speed + around(30.0f);
            spin = 14.0f;
            break;
        }
        case RubbleSource::Cause::Strike: { // back at whoever swings it, as the wall behind it stands
            const f32 speed = 55.0f * (0.4f + 1.2f * random());
            for (size_t a = 0; a < 3; ++a) {
                g.velocity[a] += (away[a] * 0.7f - source.direction[a]) * speed + around(18.0f);
            }
            g.velocity[1] += 15.0f;
            spin = 9.0f;
            break;
        }
        }
        g.spin = {around(spin), around(spin), around(spin)};
        grains.push_back(g);
    }
    return grains;
}

void RubbleSimulation::SetTile(voxel::ChunkCoord coord, Tile&& tile) {
    Occupancy& o = m_tiles[coord];
    m_cache = {};
    o.version = tile.version;
    o.loaded = tile.loaded;
    o.solid.reset();
    if (tile.chunk && !tile.chunk->IsEmpty()) {
        o.solid = std::make_unique<Rows>();
        std::array<voxel::Voxel, voxel::kChunkEdge> row{};
        for (i32 y = 0; y < voxel::kChunkEdge; ++y) {
            for (i32 z = 0; z < voxel::kChunkEdge; ++z) {
                tile.chunk->DecodeRow(y, z, row.data());
                u32 bits = 0;
                for (i32 x = 0; x < voxel::kChunkEdge; ++x) {
                    bits |= row[static_cast<size_t>(x)].IsSolid() ? 1u << x : 0u;
                }
                (*o.solid)[static_cast<size_t>(z + y * voxel::kChunkEdge)] = bits;
            }
        }
    }
}

void RubbleSimulation::SetObstacles(std::vector<Obstacle>&& obstacles) {
    m_obstacles = std::move(obstacles);
    m_obstaclesIn.clear();
    for (u32 i = 0; i < m_obstacles.size(); ++i) {
        const Obstacle& o = m_obstacles[i];
        const XMVECTOR q = XMLoadFloat4(&o.rotation);
        XMVECTOR lo = XMVectorReplicate(1e30f), hi = XMVectorReplicate(-1e30f);
        for (u32 c = 0; c < 8; ++c) {
            const XMVECTOR corner = XMVectorSet((c & 1) ? static_cast<f32>(o.size[0]) : 0.0f, (c & 2) ? static_cast<f32>(o.size[1]) : 0.0f,
                                                (c & 4) ? static_cast<f32>(o.size[2]) : 0.0f, 0.0f);
            const XMVECTOR p = XMVectorAdd(XMVector3Rotate(corner, q), XMVectorSet(o.position[0], o.position[1], o.position[2], 0));
            lo = XMVectorMin(lo, p);
            hi = XMVectorMax(hi, p);
        }
        XMFLOAT3 l, h;
        XMStoreFloat3(&l, lo);
        XMStoreFloat3(&h, hi);
        const voxel::ChunkCoord c0 = voxel::ChunkOf({Floor(l.x), Floor(l.y), Floor(l.z)});
        const voxel::ChunkCoord c1 = voxel::ChunkOf({Floor(h.x), Floor(h.y), Floor(h.z)});
        for (i32 y = c0.y; y <= c1.y; ++y) {
            for (i32 z = c0.z; z <= c1.z; ++z) {
                for (i32 x = c0.x; x <= c1.x; ++x) {
                    m_obstaclesIn[{x, y, z}].push_back(i);
                }
            }
        }
    }
}

void RubbleSimulation::Add(std::span<const Grain> grains) {
    const size_t count = std::min<size_t>(grains.size(), Room());
    for (const Grain& g : grains.subspan(count)) {
        m_stats.lost += static_cast<u64>(g.size[0]) * g.size[1] * g.size[2];
    }
    m_grains.insert(m_grains.end(), grains.begin(), grains.begin() + static_cast<std::ptrdiff_t>(count));
}

f32 RubbleSimulation::Random() {
    destruction::Random r{m_random};
    const f32 v = r();
    m_random = r.state;
    return v;
}

RubbleSimulation::Occupancy* RubbleSimulation::FindTile(voxel::ChunkCoord coord) {
    Cached& cached = m_cache[static_cast<size_t>((coord.x & 7) | ((coord.z & 7) << 3) | ((coord.y & 3) << 6))];
    if (cached.valid && cached.coord == coord) {
        return cached.tile;
    }
    const auto it = m_tiles.find(coord);
    cached = {coord, it != m_tiles.end() ? &it->second : nullptr, true};
    m_wanted.try_emplace(coord, it != m_tiles.end() ? std::optional(it->second.version) : std::nullopt);
    return cached.tile;
}

RubbleSimulation::Cell RubbleSimulation::At(i32 x, i32 y, i32 z) {
    Occupancy* tile = FindTile(voxel::ChunkOf({x, y, z}));
    if (!tile) {
        m_unknownHit = true;
        return Cell::Unknown;
    }
    if (!tile->loaded) {
        m_outsideHit = true;
        return Cell::Outside;
    }
    constexpr i32 kMask = voxel::kChunkEdge - 1;
    const size_t row = static_cast<size_t>((z & kMask) + (y & kMask) * voxel::kChunkEdge);
    const u32 bits = (tile->solid ? (*tile->solid)[row] : 0u) | (tile->reserved ? (*tile->reserved)[row] : 0u);
    return (bits >> (x & kMask)) & 1u ? Cell::Solid : Cell::Air;
}

bool RubbleSimulation::InWorld(const std::array<f32, 3>& p) { return At(Floor(p[0]), Floor(p[1]), Floor(p[2])) == Cell::Solid; }

const RubbleSimulation::Obstacle* RubbleSimulation::ObstacleAt(const std::array<f32, 3>& p) const {
    if (m_obstaclesIn.empty()) {
        return nullptr;
    }
    const auto it = m_obstaclesIn.find(voxel::ChunkOf({Floor(p[0]), Floor(p[1]), Floor(p[2])}));
    if (it == m_obstaclesIn.end()) {
        return nullptr;
    }
    for (const u32 i : it->second) {
        const Obstacle& o = m_obstacles[i];
        XMFLOAT3 l;
        XMStoreFloat3(&l, XMVector3InverseRotate(XMVectorSet(p[0] - o.position[0], p[1] - o.position[1], p[2] - o.position[2], 0),
                                                 XMLoadFloat4(&o.rotation)));
        const i32 x = Floor(l.x), y = Floor(l.y), z = Floor(l.z);
        if (x < 0 || y < 0 || z < 0 || x >= o.size[0] || y >= o.size[1] || z >= o.size[2]) {
            continue;
        }
        if (!o.grid || o.grid->materials[o.grid->Index(x, y, z)] != voxel::kAirMaterial) {
            return &o;
        }
    }
    return nullptr;
}

bool RubbleSimulation::Free(const Box& box) {
    for (i32 y = box.min[1]; y < box.min[1] + box.size[1]; ++y) {
        for (i32 z = box.min[2]; z < box.min[2] + box.size[2]; ++z) {
            for (i32 x = box.min[0]; x < box.min[0] + box.size[0]; ++x) {
                if (At(x, y, z) != Cell::Air) {
                    return false;
                }
            }
        }
    }
    return true;
}

u32 RubbleSimulation::Support(const Box& box) {
    u32 count = 0;
    for (i32 z = box.min[2]; z < box.min[2] + box.size[2]; ++z) {
        for (i32 x = box.min[0]; x < box.min[0] + box.size[0]; ++x) {
            count += At(x, box.min[1] - 1, z) == Cell::Solid ? 1u : 0u;
        }
    }
    return count;
}

void RubbleSimulation::Reserve(const Box& box, bool on) {
    for (i32 y = box.min[1]; y < box.min[1] + box.size[1]; ++y) {
        for (i32 z = box.min[2]; z < box.min[2] + box.size[2]; ++z) {
            for (i32 x = box.min[0]; x < box.min[0] + box.size[0]; ++x) {
                Occupancy* tile = FindTile(voxel::ChunkOf({x, y, z}));
                if (!tile) {
                    continue;
                }
                if (!tile->reserved) {
                    if (!on) {
                        continue;
                    }
                    tile->reserved = std::make_unique<Rows>();
                    tile->reserved->fill(0);
                }
                constexpr i32 kMask = voxel::kChunkEdge - 1;
                u32& row = (*tile->reserved)[static_cast<size_t>((z & kMask) + (y & kMask) * voxel::kChunkEdge)];
                const u32 bit = 1u << (x & kMask);
                row = on ? row | bit : row & ~bit;
            }
        }
    }
}

void RubbleSimulation::Fly(Grain& g, f32 dt) {
    const bool sinking = m_pool && g.position[1] < m_pool->level && At(Floor(g.position[0]), Floor(g.position[1]), Floor(g.position[2])) == Cell::Air &&
                         g.position[0] >= static_cast<f32>(m_pool->minX) && g.position[0] < static_cast<f32>(m_pool->maxX) &&
                         g.position[2] >= static_cast<f32>(m_pool->minZ) && g.position[2] < static_cast<f32>(m_pool->maxZ);
    g.velocity[1] -= kGravity * dt * (sinking ? 0.5f : 1.0f);
    if (sinking) {
        const f32 drag = std::exp(-3.5f * dt);
        for (size_t a = 0; a < 3; ++a) {
            g.velocity[a] *= drag;
            g.spin[a] *= drag;
        }
    }
    const f32 speed = std::hypot(g.velocity[0], g.velocity[1], g.velocity[2]);
    if (speed > kMaxSpeed) {
        for (f32& v : g.velocity) {
            v *= kMaxSpeed / speed;
        }
    }

    const f32 radius = 0.5f * std::cbrt(static_cast<f32>(g.size[0]) * static_cast<f32>(g.size[1]) * static_cast<f32>(g.size[2]));
    const std::array<f32, 3> start = g.position;
    const auto wait = [&] { // for a tile: stay as it was before this step
        g.position = start;
        g.velocity[1] += kGravity * dt;
    };
    if (InWorld(g.position)) { // something was built or fell into place around it
        g.position[1] += 1.0f;
        g.velocity = {};
        return;
    }
    const f32 reach = std::max({std::abs(g.velocity[0]), std::abs(g.velocity[1]), std::abs(g.velocity[2])}) * dt;
    const i32 parts = std::max(1, static_cast<i32>(std::ceil(reach / 0.9f))); // never past a voxel
    bool landed = false, onObstacle = false;
    for (i32 i = 0; i < parts; ++i) {
        for (const size_t axis : {size_t{1}, size_t{0}, size_t{2}}) {
            const f32 step = g.velocity[axis] * dt / static_cast<f32>(parts);
            if (step == 0.0f) {
                continue;
            }
            std::array<f32, 3> probe = g.position;
            probe[axis] += step + std::copysign(radius, step);
            const bool world = InWorld(probe);
            const Obstacle* obstacle = world ? nullptr : ObstacleAt(probe);
            if (m_unknownHit) {
                wait();
                return;
            }
            if (!world && !obstacle) {
                g.position[axis] += step;
                continue;
            }
            const f32 carried = obstacle ? obstacle->velocity[axis] : 0.0f;
            const f32 down = g.velocity[1];
            g.velocity[axis] = carried - (g.velocity[axis] - carried) * kBounce;
            for (size_t other = 0; other < 3; ++other) {
                g.velocity[other] *= other == axis ? 1.0f : kFriction;
                g.spin[other] *= 0.6f;
            }
            if (axis == 1 && down <= 0.0f) {
                landed = true;
                onObstacle = obstacle != nullptr;
            }
        }
    }
    const f32 turn = std::hypot(g.spin[0], g.spin[1], g.spin[2]);
    if (turn > 0.05f) {
        const XMVECTOR q = XMQuaternionRotationNormal(XMVectorSet(g.spin[0] / turn, g.spin[1] / turn, g.spin[2] / turn, 0), turn * dt);
        XMStoreFloat4(&g.rotation, XMQuaternionNormalize(XMQuaternionMultiply(XMLoadFloat4(&g.rotation), q)));
    }

    const f32 now = std::hypot(g.velocity[0], g.velocity[1], g.velocity[2]);
    if (landed && (now < kSettleSpeed || g.age > kPatience)) {
        if (onObstacle) {
            g.state = Grain::State::Held;
            g.timer = 0.0f;
            g.velocity = {};
            g.spin = {};
        } else {
            Settle(g);
            if (m_unknownHit) {
                g.state = Grain::State::Flying;
            }
        }
    }
}

// Looks for cells near the grain where it lies stable: down as far as it goes, and down the side of a
// heap like sand. Only a few cells far; what lies farther it flies to.
bool RubbleSimulation::Settle(Grain& g) {
    // The straight position nearest to how it is turned now.
    XMFLOAT3X3 m;
    XMStoreFloat3x3(&m, XMMatrixRotationQuaternion(XMLoadFloat4(&g.rotation))); // row i: where local axis i points
    std::array<size_t, 3> toWorld{}; // local axis -> world axis
    std::array<bool, 3> taken{};
    XMFLOAT3X3 straight{};
    for (u32 round = 0; round < 3; ++round) {
        f32 best = -1.0f;
        size_t bi = 0, bj = 0;
        for (size_t i = 0; i < 3; ++i) {
            for (size_t j = 0; j < 3; ++j) {
                const bool used = taken[j] || std::abs(straight.m[i][0]) + std::abs(straight.m[i][1]) + std::abs(straight.m[i][2]) > 0.5f;
                if (!used && std::abs(m.m[i][j]) > best) {
                    best = std::abs(m.m[i][j]);
                    bi = i;
                    bj = j;
                }
            }
        }
        toWorld[bi] = bj;
        taken[bj] = true;
        straight.m[bi][bj] = m.m[bi][bj] < 0.0f ? -1.0f : 1.0f;
    }
    XMMATRIX turned = XMLoadFloat3x3(&straight);
    if (XMVectorGetX(XMMatrixDeterminant(turned)) < 0.0f) { // a mirror image: a box looks the same turned over
        straight.m[0][toWorld[0]] *= -1.0f;
        turned = XMLoadFloat3x3(&straight);
    }

    Box box;
    for (size_t i = 0; i < 3; ++i) {
        box.size[toWorld[i]] = g.size[i];
    }
    for (size_t a = 0; a < 3; ++a) {
        box.min[a] = Floor(g.position[a] - static_cast<f32>(box.size[a]) * 0.5f + 0.5f);
    }
    const auto moved = [&](i32 x, i32 y, i32 z) { return Box{{box.min[0] + x, box.min[1] + y, box.min[2] + z}, box.size}; };
    i32 lifted = 0;
    bool stable = false;
    for (i32 tries = 0; tries < 24 && !stable; ++tries) {
        if (!Free(box)) {
            if (++lifted > 7) {
                break;
            }
            box = moved(0, 1, 0);
            continue;
        }
        if (Support(box) == 0) {
            if (lifted > 0) { // came up from below: this is the top
                break;
            }
            box = moved(0, -1, 0);
            continue;
        }
        stable = true;
        if (g.age > kPatience) {
            break; // enough: right here
        }
        const u32 first = static_cast<u32>(Random() * 4.0f);
        constexpr std::array<std::array<i32, 2>, 4> kSides{{{1, 0}, {0, 1}, {-1, 0}, {0, -1}}};
        for (u32 s = 0; s < 4; ++s) {
            const auto& side = kSides[(first + s) % 4];
            if (Free(moved(side[0], 0, side[1])) && Free(moved(side[0], -1, side[1]))) {
                box = moved(side[0], -1, side[1]);
                stable = false;
                lifted = 0;
                break;
            }
        }
    }
    if (m_unknownHit) {
        return false;
    }
    const std::array<f32, 3> target{static_cast<f32>(box.min[0]) + static_cast<f32>(box.size[0]) * 0.5f,
                                    static_cast<f32>(box.min[1]) + static_cast<f32>(box.size[1]) * 0.5f,
                                    static_cast<f32>(box.min[2]) + static_cast<f32>(box.size[2]) * 0.5f};
    if (!stable) { // on with it: hop to where the search got, or out of a tight corner
        for (size_t a : {size_t{0}, size_t{2}}) {
            g.velocity[a] = std::clamp((target[a] - g.position[a]) * 6.0f, -60.0f, 60.0f) + (Random() - 0.5f) * 40.0f;
        }
        g.velocity[1] = lifted > 0 ? 90.0f : 30.0f;
        return false;
    }
    if (ObstacleAt(target)) {
        g.state = Grain::State::Held;
        g.timer = 0.0f;
        g.velocity = {};
        g.spin = {};
        return true;
    }
    Reserve(box, true);
    g.cell = box.min;
    for (size_t a = 0; a < 3; ++a) {
        g.cellSize[a] = static_cast<u8>(box.size[a]);
    }
    g.from = g.position;
    g.fromRotation = g.rotation;
    XMVECTOR to = XMQuaternionRotationMatrix(turned);
    if (XMVectorGetX(XMQuaternionDot(to, XMLoadFloat4(&g.rotation))) < 0.0f) {
        to = XMVectorNegate(to);
    }
    XMStoreFloat4(&g.toRotation, to);
    const f32 way = std::hypot(target[0] - g.position[0], target[1] - g.position[1], target[2] - g.position[2]);
    g.settleSeconds = std::clamp(way / 45.0f, 0.08f, 0.3f);
    g.timer = 0.0f;
    g.state = Grain::State::Settling;
    g.velocity = {};
    g.spin = {};
    return true;
}

void RubbleSimulation::Step(f32 dt, bool holdPlaced, bool first) {
    ++m_step;
    m_wanted.clear();
    m_cache = {};
    u32 moving = 0, held = 0, ready = 0;
    const bool tooManyHeld = m_stats.held > kMaxHeld;
    for (size_t i = 0; i < m_grains.size();) {
        Grain& g = m_grains[i];
        if (first) {
            g.previous = g.position;
            g.previousRotation = g.rotation;
        }
        g.age += dt;
        g.timer += dt;
        m_unknownHit = false;
        m_outsideHit = false;
        bool remove = false;
        const auto cells = [&] { return Box{g.cell, {g.cellSize[0], g.cellSize[1], g.cellSize[2]}}; };
        switch (g.state) {
        case Grain::State::Flying:
            Fly(g, dt);
            remove = m_outsideHit || g.position[1] < kLowest;
            break;
        case Grain::State::Settling: {
            const f32 t = std::min(g.timer / g.settleSeconds, 1.0f);
            const f32 smooth = t * t * (3.0f - 2.0f * t);
            for (size_t a = 0; a < 3; ++a) {
                const f32 to = static_cast<f32>(g.cell[a]) + static_cast<f32>(g.cellSize[a]) * 0.5f;
                g.position[a] = g.from[a] + (to - g.from[a]) * smooth;
            }
            XMStoreFloat4(&g.rotation, XMQuaternionSlerp(XMLoadFloat4(&g.fromRotation), XMLoadFloat4(&g.toRotation), smooth));
            if (t >= 1.0f) {
                g.state = Grain::State::Ready;
            }
            break;
        }
        case Grain::State::Ready: {
            if (ObstacleAt(g.position)) { // someone stepped on it
                Reserve(cells(), false);
                g.state = Grain::State::Held;
                g.timer = 0.0f;
                break;
            }
            // Is it still true that it lies there? (Its own cells count as taken, so look below only.)
            if (((m_step + i) & 7) == 0 && Support(cells()) == 0 && !m_unknownHit) {
                Reserve(cells(), false);
                g.state = Grain::State::Flying;
            }
            break;
        }
        case Grain::State::Held:
            if (g.timer >= kFadeAfter) {
                remove = g.timer >= kFadeAfter + 0.5f;
            } else if (((m_step + i) & 7) == 0) {
                std::array<f32, 3> below = g.position;
                below[1] -= 0.5f * std::cbrt(static_cast<f32>(g.size[0]) * static_cast<f32>(g.size[1]) * static_cast<f32>(g.size[2])) + 0.6f;
                if (!ObstacleAt(below) && !ObstacleAt(g.position)) {
                    g.state = Grain::State::Flying; // what it lay on has moved away
                } else if (tooManyHeld && Random() < 0.1f) {
                    g.timer = kFadeAfter;
                }
            }
            break;
        case Grain::State::Placed:
            remove = g.timer > (holdPlaced ? kPlacedSecondsMax : kPlacedSeconds);
            break;
        }
        if (remove) {
            if (g.state != Grain::State::Placed) {
                m_stats.lost += static_cast<u64>(g.size[0]) * g.size[1] * g.size[2];
            }
            g = m_grains.back();
            m_grains.pop_back();
            continue;
        }
        moving += g.state == Grain::State::Flying || g.state == Grain::State::Settling ? 1u : 0u;
        held += g.state == Grain::State::Held ? 1u : 0u;
        ready += g.state == Grain::State::Ready ? 1u : 0u;
        ++i;
    }
    m_stats.grains = static_cast<u32>(m_grains.size());
    m_stats.moving = moving;
    m_stats.held = held;
    m_stats.ready = ready;
    if (m_grains.empty()) {
        m_tiles.clear();
        m_wanted.clear();
        m_cache = {};
    } else if ((m_step & 255) == 0) { // forget chunks nothing is in anymore
        std::unordered_set<voxel::ChunkCoord, voxel::ChunkCoordHash> used;
        for (const Grain& g : m_grains) {
            const bool cell = g.state == Grain::State::Settling || g.state == Grain::State::Ready;
            const voxel::ChunkCoord c = cell ? voxel::ChunkOf({g.cell[0], g.cell[1], g.cell[2]})
                                             : voxel::ChunkOf({Floor(g.position[0]), Floor(g.position[1]), Floor(g.position[2])});
            for (i32 y = -1; y <= 1; ++y) {
                for (i32 z = -1; z <= 1; ++z) {
                    for (i32 x = -1; x <= 1; ++x) {
                        used.insert({c.x + x, c.y + y, c.z + z});
                    }
                }
            }
        }
        std::erase_if(m_tiles, [&](const auto& entry) { return !used.contains(entry.first); });
        m_cache = {};
    }
}

std::vector<RubbleSimulation::Settled> RubbleSimulation::TakeSettled(u32 maxVoxels, f32 maxWait) {
    std::vector<Settled> out;
    m_cache = {};
    struct Waiting {
        f32 longest = 0.0f;
        u32 voxels = 0;
        bool moving = false;
        bool take = false;
    };
    std::unordered_map<voxel::ChunkCoord, Waiting, voxel::ChunkCoordHash> chunks;
    const auto volumeOf = [](const Grain& g) { return static_cast<u32>(g.cellSize[0]) * g.cellSize[1] * g.cellSize[2]; };
    for (const Grain& g : m_grains) {
        if (g.state == Grain::State::Ready) {
            Waiting& w = chunks[voxel::ChunkOf({g.cell[0], g.cell[1], g.cell[2]})];
            w.longest = std::max(w.longest, g.timer);
            w.voxels += volumeOf(g);
        } else if (g.state == Grain::State::Flying || g.state == Grain::State::Settling) {
            chunks[voxel::ChunkOf({Floor(g.position[0]), Floor(g.position[1]), Floor(g.position[2])})].moving = true;
        }
    }
    std::vector<std::pair<f32, Waiting*>> due;
    for (auto& [coord, w] : chunks) {
        if (w.voxels > 0 && (!w.moving || w.longest >= maxWait)) {
            due.push_back({w.longest, &w});
        }
    }
    std::sort(due.begin(), due.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    u32 voxels = 0;
    for (const auto& [longest, w] : due) {
        if (voxels > 0 && voxels + w->voxels > maxVoxels) {
            break;
        }
        voxels += w->voxels;
        w->take = true;
    }
    for (Grain& g : m_grains) {
        if (voxels == 0) {
            break;
        }
        if (g.state != Grain::State::Ready || !chunks[voxel::ChunkOf({g.cell[0], g.cell[1], g.cell[2]})].take) {
            continue;
        }
        out.push_back({{g.cell[0], g.cell[1], g.cell[2]}, g.cellSize, g.material});
        g.state = Grain::State::Placed;
        g.timer = 0.0f;
        // Solid from now on: until the owner hands over the changed chunk, the claim stands in for it.
        const Box box{g.cell, {g.cellSize[0], g.cellSize[1], g.cellSize[2]}};
        Reserve(box, false);
        for (i32 y = box.min[1]; y < box.min[1] + box.size[1]; ++y) {
            for (i32 z = box.min[2]; z < box.min[2] + box.size[2]; ++z) {
                for (i32 x = box.min[0]; x < box.min[0] + box.size[0]; ++x) {
                    if (Occupancy* tile = FindTile(voxel::ChunkOf({x, y, z}))) {
                        if (!tile->solid) {
                            tile->solid = std::make_unique<Rows>();
                            tile->solid->fill(0);
                        }
                        constexpr i32 kMask = voxel::kChunkEdge - 1;
                        (*tile->solid)[static_cast<size_t>((z & kMask) + (y & kMask) * voxel::kChunkEdge)] |= 1u << (x & kMask);
                    }
                }
            }
        }
    }
    return out;
}

void RubbleSimulation::PutBack(voxel::VoxelCoord min) {
    m_cache = {};
    for (Grain& g : m_grains) {
        if (g.state != Grain::State::Placed || g.cell != std::array<i32, 3>{min.x, min.y, min.z}) {
            continue;
        }
        g.state = Grain::State::Held;
        g.timer = 0.0f;
        for (i32 y = min.y; y < min.y + g.cellSize[1]; ++y) {
            for (i32 z = min.z; z < min.z + g.cellSize[2]; ++z) {
                for (i32 x = min.x; x < min.x + g.cellSize[0]; ++x) {
                    Occupancy* tile = FindTile(voxel::ChunkOf({x, y, z}));
                    if (tile && tile->solid) {
                        constexpr i32 kMask = voxel::kChunkEdge - 1;
                        (*tile->solid)[static_cast<size_t>((z & kMask) + (y & kMask) * voxel::kChunkEdge)] &= ~(1u << (x & kMask));
                    }
                }
            }
        }
        return;
    }
}

void RubbleSimulation::Clear() {
    m_grains.clear();
    m_tiles.clear();
    m_wanted.clear();
    m_cache = {};
    m_stats = {};
}

} // namespace nova::destruction
