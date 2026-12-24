#include "Destruction/Crush.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <unordered_set>

#include "Voxel/VoxelConstants.h"
#include "Voxel/VoxelWorld.h"

using namespace DirectX;

namespace nova::destruction {
namespace {

constexpr f32 kVoxel = voxel::kDefaultVoxelSize;
constexpr f32 kArea = kVoxel * kVoxel;           // m^2, of one voxel's face
constexpr f32 kVolume = kVoxel * kVoxel * kVoxel; // m^3
// Folded sheets and tubes cannot be pressed closer than to this many times their density (a crumple zone
// gives way over about 70 % of its length).
constexpr f32 kDensest = 3.5f;
// A sheet pushed flat, with nothing behind it, only bends: this share of its strength.
constexpr f32 kBending = 0.06f;
constexpr i32 kThickest = 24;  // voxels: what is thicker does not break out as a whole
constexpr u64 kKeepPasses = 120;
constexpr i32 kBlockEdge = 8; // cells
constexpr f32 kMega = 1.0e6f;

f32 Dot(FXMVECTOR a, FXMVECTOR b) { return XMVectorGetX(XMVector3Dot(a, b)); }
std::array<f32, 3> Array(FXMVECTOR v) { return {XMVectorGetX(v), XMVectorGetY(v), XMVectorGetZ(v)}; }
i32 Floor(f32 v) { return static_cast<i32>(std::floor(v)); }

} // namespace

// ---- SolidBits

void SolidBits::Prepare(const voxel::VoxelWorld& world, voxel::VoxelCoord min, voxel::VoxelCoord max) {
    ++m_pass;
    const voxel::ChunkCoord a = voxel::ChunkOf(min), b = voxel::ChunkOf(max);
    m_min = a;
    m_size = {b.x - a.x + 1, b.y - a.y + 1, b.z - a.z + 1};
    m_window.assign(static_cast<size_t>(m_size[0]) * static_cast<size_t>(m_size[1]) * static_cast<size_t>(m_size[2]), nullptr);
    size_t at = 0;
    std::array<voxel::Voxel, static_cast<size_t>(voxel::kChunkEdge)> row;
    for (i32 y = a.y; y <= b.y; ++y) {
        for (i32 z = a.z; z <= b.z; ++z) {
            for (i32 x = a.x; x <= b.x; ++x, ++at) {
                const voxel::ChunkCoord c{x, y, z};
                const voxel::Chunk* chunk = world.FindChunk(c);
                if (!chunk) {
                    continue;
                }
                std::unique_ptr<Bits>& bits = m_chunks[c];
                const u64 version = world.Version(c);
                if (!bits || bits->version != version || bits->touched) {
                    if (!bits) {
                        bits = std::make_unique<Bits>();
                    }
                    bits->version = version;
                    bits->touched = false;
                    bits->layers = 0;
                    for (i32 vy = 0; vy < voxel::kChunkEdge; ++vy) {
                        for (i32 vz = 0; vz < voxel::kChunkEdge; ++vz) {
                            chunk->DecodeRow(vy, vz, row.data());
                            u32 r = 0;
                            for (size_t vx = 0; vx < row.size(); ++vx) {
                                r |= row[vx].IsSolid() ? 1u << vx : 0u;
                            }
                            bits->rows[Row(vy, vz)] = r;
                            bits->layers |= r != 0 ? 1u << vy : 0u;
                        }
                    }
                }
                bits->used = m_pass;
                m_window[at] = bits.get();
            }
        }
    }
    if (m_pass % kKeepPasses == 0) {
        std::erase_if(m_chunks, [&](const auto& entry) { return m_pass - entry.second->used > kKeepPasses; });
    }
}

bool SolidBits::AnySolid(voxel::VoxelCoord min, voxel::VoxelCoord max) const {
    constexpr i32 kLast = voxel::kChunkEdge - 1;
    const auto from = [](i32 v, i32 origin) { return std::max((v >> 5) - origin, 0); };
    const auto to = [](i32 v, i32 origin, i32 size) { return std::min((v >> 5) - origin, size - 1); };
    for (i32 cy = from(min.y, m_min.y); cy <= to(max.y, m_min.y, m_size[1]); ++cy) {
        for (i32 cz = from(min.z, m_min.z); cz <= to(max.z, m_min.z, m_size[2]); ++cz) {
            for (i32 cx = from(min.x, m_min.x); cx <= to(max.x, m_min.x, m_size[0]); ++cx) {
                const Bits* b = m_window[static_cast<size_t>(cx + m_size[0] * (cz + m_size[2] * cy))];
                if (!b || b->layers == 0) {
                    continue;
                }
                const voxel::VoxelCoord o = voxel::ChunkOrigin({m_min.x + cx, m_min.y + cy, m_min.z + cz});
                const i32 x0 = std::max(min.x - o.x, 0), x1 = std::min(max.x - o.x, kLast);
                const i32 z0 = std::max(min.z - o.z, 0), z1 = std::min(max.z - o.z, kLast);
                if (x0 > x1 || z0 > z1) {
                    continue;
                }
                const u32 mask = (~0u >> (kLast - x1)) & (~0u << x0);
                for (i32 y = std::max(min.y - o.y, 0); y <= std::min(max.y - o.y, kLast); ++y) {
                    if ((b->layers >> y & 1u) == 0) {
                        continue;
                    }
                    for (i32 z = z0; z <= z1; ++z) {
                        if ((b->rows[Row(y, z)] & mask) != 0) {
                            return true;
                        }
                    }
                }
            }
        }
    }
    return false;
}

void SolidBits::Clear(voxel::VoxelCoord v) {
    if (Bits* b = At(v.x, v.y, v.z)) {
        b->rows[Row(v.y, v.z)] &= ~(1u << (v.x & (voxel::kChunkEdge - 1)));
        b->touched = true;
    }
}

// ---- CrushBody

CrushBody::CrushBody(voxel::DetachedCluster&& voxels, const voxel::MaterialRegistry& materials) : grid(std::move(voxels)) {
    mass.resize(grid.materials.size());
    crush.resize(grid.materials.size());
    for (size_t i = 0; i < mass.size(); ++i) {
        if (const voxel::MaterialId m = grid.materials[i]; m != voxel::kAirMaterial) {
            const voxel::MaterialDesc* d = materials.Find(m);
            mass[i] = (d ? d->density : 1000.0f) * kVolume;
            crush[i] = d ? d->crushMPa : 1.0f;
        }
    }
}

f64 CrushBody::TotalMass() const {
    f64 sum = 0.0;
    for (const f32 m : mass) {
        sum += static_cast<f64>(m);
    }
    return sum;
}

// ---- CrushSolver

CrushSolver::CrushSolver(const voxel::MaterialRegistry& materials) { RefreshMaterials(materials); }

void CrushSolver::RefreshMaterials(const voxel::MaterialRegistry& materials) {
    m_materials.clear();
    for (const voxel::MaterialDesc& d : materials.All()) {
        m_materials.push_back({d.crushMPa, d.shearMPa, d.friction, d.density, d.brittle});
    }
}

void CrushSolver::FindSkin(const CrushBody& body) {
    std::vector<u32> cells;
    m_skinDirty = false;
    const auto& g = body.grid;
    const std::ptrdiff_t dx = 1, dz = g.size[0], dy = static_cast<std::ptrdiff_t>(g.size[0]) * g.size[2];
    size_t i = 0;
    for (i32 y = 0; y < g.size[1]; ++y) {
        for (i32 z = 0; z < g.size[2]; ++z) {
            for (i32 x = 0; x < g.size[0]; ++x, ++i) {
                const voxel::MaterialId* m = &g.materials[i];
                if (*m == voxel::kAirMaterial) {
                    continue;
                }
                if (x == 0 || y == 0 || z == 0 || x + 1 == g.size[0] || y + 1 == g.size[1] || z + 1 == g.size[2] || m[dx] == 0 || m[-dx] == 0 ||
                    m[dz] == 0 || m[-dz] == 0 || m[dy] == 0 || m[-dy] == 0) {
                    cells.push_back(static_cast<u32>(i));
                }
            }
        }
    }
    // Sorted into blocks.
    m_blockCount = {(g.size[0] + kBlockEdge - 1) / kBlockEdge, (g.size[1] + kBlockEdge - 1) / kBlockEdge, (g.size[2] + kBlockEdge - 1) / kBlockEdge};
    m_blocks.resize(static_cast<size_t>(m_blockCount[0]) * static_cast<size_t>(m_blockCount[1]) * static_cast<size_t>(m_blockCount[2]));
    for (Block& b : m_blocks) {
        b.low = {INT32_MAX, INT32_MAX, INT32_MAX};
        b.high = {INT32_MIN, INT32_MIN, INT32_MIN};
        b.cells.clear();
    }
    m_isSkin.assign(g.materials.size(), 0);
    for (const u32 cell : cells) {
        AddSkin(body, cell);
    }
}

// Returns the block of a cell that is on the outside from now on.
u32 CrushSolver::AddSkin(const CrushBody& body, u32 cell) {
    const auto& size = body.grid.size;
    const i32 c = static_cast<i32>(cell);
    const std::array<i32, 3> at{c % size[0], c / (size[0] * size[2]), c / size[0] % size[2]};
    const u32 index = static_cast<u32>(at[0] / kBlockEdge + m_blockCount[0] * (at[2] / kBlockEdge + m_blockCount[2] * (at[1] / kBlockEdge)));
    if (m_isSkin[cell] == 0) {
        m_isSkin[cell] = 1;
        Block& b = m_blocks[index];
        b.cells.push_back(cell);
        for (size_t a = 0; a < 3; ++a) {
            b.low[a] = std::min(b.low[a], at[a]);
            b.high[a] = std::max(b.high[a], at[a]);
        }
    }
    return index;
}

namespace {
struct Line { // of cells, from one cell on
    std::ptrdiff_t stride = 0;
    i32 length = 0; // cells after the first
};
Line LineFrom(const voxel::DetachedCluster& g, u32 cell, i32 axis, i32 sign) {
    const i32 x = static_cast<i32>(cell) % g.size[0];
    const i32 z = static_cast<i32>(cell) / g.size[0] % g.size[2];
    const i32 y = static_cast<i32>(cell) / (g.size[0] * g.size[2]);
    const i32 at = axis == 0 ? x : axis == 1 ? y : z;
    const std::ptrdiff_t stride = axis == 0 ? 1 : axis == 2 ? g.size[0] : static_cast<std::ptrdiff_t>(g.size[0]) * g.size[2];
    return {stride * sign, sign > 0 ? g.size[static_cast<size_t>(axis)] - 1 - at : at};
}
} // namespace

// The stress at which the column behind a cell gives way: that of the first cell with room left in it. What
// is already pressed together only passes the force on.
f32 CrushSolver::Resistance(const CrushBody& body, u32 cell, i32 axis, i32 sign) const {
    const Line line = LineFrom(body.grid, cell, axis, sign);
    const auto densest = [&](size_t i) { return kDensest * m_materials[body.grid.materials[i]].density * kVolume; };
    f32 carry = body.mass[cell];
    f32 strongest = body.crush[cell];
    for (i32 k = 1; k <= line.length; ++k) {
        const size_t i = static_cast<size_t>(static_cast<std::ptrdiff_t>(cell) + line.stride * k);
        if (body.grid.materials[i] == voxel::kAirMaterial) {
            return kBending * strongest;
        }
        const f32 room = densest(i) - body.mass[i];
        if (room > 0.0f && carry <= room * 1.0001f) {
            return std::max(std::min(strongest, body.crush[i]), body.crush[i]);
        }
        carry = std::min(carry, carry - std::max(room, 0.0f));
        carry = std::max(carry, 1e-6f);
        strongest = std::max(strongest, body.crush[i]);
    }
    return kBending * strongest; // nothing holds it from behind
}

// Empties a cell by pushing what is in it into those behind it.
void CrushSolver::Press(CrushBody& body, u32 cell, i32 axis, i32 sign, Result& result, std::vector<u32>& exposed, std::vector<u32>& loose) const {
    voxel::DetachedCluster& g = body.grid;
    const Line line = LineFrom(g, cell, axis, sign);
    voxel::MaterialId front = g.materials[cell];
    f32 carry = body.mass[cell], strength = body.crush[cell];
    g.materials[cell] = voxel::kAirMaterial;
    body.mass[cell] = body.crush[cell] = 0.0f;
    ++result.cellsPressed;
    result.deformed = true;
    if (m_materials[front].brittle) {
        --g.voxelCount;
        loose.push_back(cell);
        loose.push_back(front);
        if (line.length > 0) {
            exposed.push_back(static_cast<u32>(static_cast<std::ptrdiff_t>(cell) + line.stride));
        }
        return;
    }
    for (i32 k = 1; k <= line.length; ++k) {
        const size_t i = static_cast<size_t>(static_cast<std::ptrdiff_t>(cell) + line.stride * k);
        if (k == 1) {
            exposed.push_back(static_cast<u32>(i));
        }
        if (g.materials[i] == voxel::kAirMaterial) {
            g.materials[i] = front;
            body.mass[i] = carry;
            body.crush[i] = strength;
            exposed.push_back(static_cast<u32>(i));
            return;
        }
        // The paint stays outside: every cell takes the look of the one in front of it.
        std::swap(front, g.materials[i]);
        const f32 total = carry + body.mass[i];
        const f32 most = kDensest * std::max(m_materials[front].density, m_materials[g.materials[i]].density) * kVolume;
        std::swap(strength, body.crush[i]);
        if (total <= most * 1.0001f) {
            body.mass[i] = total;
            body.crush[i] = std::max(body.crush[i], strength);
            // Its look is kept if it is the stronger part.
            --g.voxelCount;
            return;
        }
        body.mass[i] = most;
        carry = total - most;
    }
    // Out at the other end.
    --g.voxelCount;
    loose.push_back(static_cast<u32>(static_cast<std::ptrdiff_t>(cell) + line.stride * line.length));
    loose.push_back(front);
}

// Does the part of the world that is pressed on break out as a whole? `push` = direction of the force on it.
bool CrushSolver::BreakOut(const std::function<voxel::MaterialId(const voxel::VoxelCoord&)>& materialAt, std::span<const Contact> contacts, const std::array<f32, 3>& push, f32 force,
                           Result& result) {
    size_t axis = 0;
    for (size_t a = 1; a < 3; ++a) {
        axis = std::abs(push[a]) > std::abs(push[axis]) ? a : axis;
    }
    const i32 sign = push[axis] > 0.0f ? 1 : -1;
    const size_t u = (axis + 1) % 3, w = (axis + 2) % 3;
    const auto coordinate = [](const voxel::VoxelCoord& v, size_t a) { return a == 0 ? v.x : a == 1 ? v.y : v.z; };
    std::array<i32, 3> lo{INT32_MAX, INT32_MAX, INT32_MAX}, hi{INT32_MIN, INT32_MIN, INT32_MIN};
    for (const Contact& c : contacts) {
        for (size_t a = 0; a < 3; ++a) {
            lo[a] = std::min(lo[a], coordinate(c.voxel, a));
            hi[a] = std::max(hi[a], coordinate(c.voxel, a));
        }
    }
    // The area in touch, with the small gaps in it filled.
    constexpr i32 kFill = 3;
    const i32 nu = hi[u] - lo[u] + 1 + 2 * kFill, nw = hi[w] - lo[w] + 1 + 2 * kFill;
    std::vector<u8> area(static_cast<size_t>(nu) * static_cast<size_t>(nw), 0);
    std::vector<i32> front(area.size(), sign > 0 ? INT32_MAX : INT32_MIN);
    for (const Contact& c : contacts) {
        const i32 cu = coordinate(c.voxel, u) - lo[u] + kFill, cw = coordinate(c.voxel, w) - lo[w] + kFill;
        const i32 depth = coordinate(c.voxel, axis);
        for (i32 dw = -kFill; dw <= kFill; ++dw) {
            for (i32 du = -kFill; du <= kFill; ++du) {
                const size_t i = static_cast<size_t>(cu + du + nu * (cw + dw < 0 ? 0 : std::min(cw + dw, nw - 1)));
                if (i < area.size()) {
                    area[i] = 1;
                    front[i] = sign > 0 ? std::min(front[i], depth) : std::max(front[i], depth);
                }
            }
        }
    }
    const auto at = [&](i32 iu, i32 iw, i32 depth) {
        std::array<i32, 3> p{};
        p[axis] = depth;
        p[u] = lo[u] - kFill + iu;
        p[w] = lo[w] - kFill + iw;
        return voxel::VoxelCoord{p[0], p[1], p[2]};
    };
    // How far it goes through; each column between where it is touched and the far side.
    std::vector<i32> thickness(area.size(), 0);
    u32 columns = 0, deep = 0;
    for (i32 iw = 0; iw < nw; ++iw) {
        for (i32 iu = 0; iu < nu; ++iu) {
            const size_t i = static_cast<size_t>(iu + nu * iw);
            if (area[i] == 0) {
                continue;
            }
            i32 t = 0;
            while (t <= kThickest) {
                const voxel::VoxelCoord v = at(iu, iw, front[i] + sign * t);
                if (!m_solid.Solid(v.x, v.y, v.z)) {
                    break;
                }
                ++t;
            }
            columns += t > 0 ? 1u : 0u;
            deep += t > kThickest ? 1u : 0u;
            thickness[i] = t;
            if (deep > 40 && deep * 5 > columns) {
                return false;
            }
        }
    }
    if (columns == 0 || deep * 5 > columns) {
        return false;
    }
    // What holds it: the faces it shares with the rest.
    const auto shearOf = [&](const voxel::VoxelCoord& v) { return m_materials[materialAt(v)].shear; };
    f64 capacity = 0.0;
    for (i32 iw = 0; iw < nw; ++iw) {
        for (i32 iu = 0; iu < nu; ++iu) {
            const size_t i = static_cast<size_t>(iu + nu * iw);
            for (i32 t = 0; t < std::min(thickness[i], kThickest); ++t) {
                const voxel::VoxelCoord v = at(iu, iw, front[i] + sign * t);
                for (const auto& [du, dw] : {std::pair{1, 0}, {-1, 0}, {0, 1}, {0, -1}}) {
                    const i32 ju = iu + du, jw = iw + dw;
                    if (ju >= 0 && jw >= 0 && ju < nu && jw < nw) {
                        const size_t j = static_cast<size_t>(ju + nu * jw);
                        const i32 rel = (front[i] + sign * t - front[j]) * sign;
                        if (area[j] != 0 && rel >= 0 && rel < thickness[j]) {
                            continue; // breaks out as well
                        }
                    }
                    if (const voxel::VoxelCoord n = at(ju, jw, front[i] + sign * t); m_solid.Solid(n.x, n.y, n.z)) {
                        capacity += static_cast<f64>(std::min(shearOf(v), shearOf(n)) * kMega * kArea);
                    }
                }
            }
            if (capacity > static_cast<f64>(force)) {
                return false;
            }
        }
    }
    if (deep > 0) {
        return false;
    }
    for (i32 iw = 0; iw < nw; ++iw) {
        for (i32 iu = 0; iu < nu; ++iu) {
            const size_t i = static_cast<size_t>(iu + nu * iw);
            for (i32 t = 0; t < thickness[i]; ++t) {
                const voxel::VoxelCoord v = at(iu, iw, front[i] + sign * t);
                m_solid.Clear(v);
                result.broken.voxels.emplace_back(v, materialAt(v));
            }
        }
    }
    return true;
}

CrushSolver::Result CrushSolver::Step(const voxel::VoxelWorld& world, CrushBody& body, CrushMotion& motion, f32 dt) {
    Result result;
    const voxel::DetachedCluster& g = body.grid;
    XMVECTOR v = XMLoadFloat3(&motion.velocity);
    XMVECTOR w = XMLoadFloat3(&motion.angularVelocity);
    XMVECTOR rotation = XMQuaternionNormalize(XMLoadFloat4(&motion.rotation));
    const XMVECTOR corner0 = XMLoadFloat3(&motion.position);
    XMVECTOR center = XMLoadFloat3(&motion.centerOfMass);
    const XMVECTOR localCenter = XMVector3InverseRotate(XMVectorSubtract(center, corner0), rotation);
    const XMVECTOR start = center;
    const XMVECTOR before = v;

    // Everything it can reach in this step.
    const XMVECTOR size = XMVectorSet(static_cast<f32>(g.size[0]) * kVoxel, static_cast<f32>(g.size[1]) * kVoxel, static_cast<f32>(g.size[2]) * kVoxel, 0);
    const XMVECTOR middle = XMVectorAdd(corner0, XMVector3Rotate(XMVectorScale(size, 0.5f), rotation));
    const f32 radius = 0.5f * XMVectorGetX(XMVector3Length(size));
    const XMMATRIX turn = XMMatrixRotationQuaternion(rotation);
    const XMVECTOR half = XMVectorScale(XMVectorAdd(XMVectorAdd(XMVectorAbs(XMVectorScale(turn.r[0], XMVectorGetX(size))),
                                                                XMVectorAbs(XMVectorScale(turn.r[1], XMVectorGetY(size)))),
                                                    XMVectorAbs(XMVectorScale(turn.r[2], XMVectorGetZ(size)))),
                                        0.5f);
    const f32 swing = XMVectorGetX(XMVector3Length(w)) * radius * dt + kVoxel;
    const XMVECTOR end = XMVectorAdd(middle, XMVectorScale(v, dt));
    const XMVECTOR reach = XMVectorAdd(half, XMVectorReplicate(swing));
    const auto low = Array(XMVectorScale(XMVectorSubtract(XMVectorMin(middle, end), reach), 1.0f / kVoxel));
    const auto high = Array(XMVectorScale(XMVectorAdd(XMVectorMax(middle, end), reach), 1.0f / kVoxel));
    const voxel::VoxelCoord min{Floor(low[0]), Floor(low[1]), Floor(low[2])}, max{Floor(high[0]), Floor(high[1]), Floor(high[2])};
    m_solid.Prepare(world, {min.x - 4, min.y - 4, min.z - 4}, {max.x + 4, max.y + 4, max.z + 4});
    if (!m_solid.AnySolid(min, max)) {
        XMStoreFloat3(&result.travelled, XMVectorScale(v, dt));
        return result;
    }
    if (m_skinDirty) {
        FindSkin(body);
    }

    const auto cellPoint = [&](u32 cell) {
        const i32 x = static_cast<i32>(cell) % g.size[0];
        const i32 z = static_cast<i32>(cell) / g.size[0] % g.size[2];
        const i32 y = static_cast<i32>(cell) / (g.size[0] * g.size[2]);
        return XMVectorSet((static_cast<f32>(x) + 0.5f) * kVoxel, (static_cast<f32>(y) + 0.5f) * kVoxel, (static_cast<f32>(z) + 0.5f) * kVoxel, 0);
    };
    // Of its skin only the blocks that come near something solid, each from the moment on when it does. The
    // path is looked at in pieces of a few voxels.
    std::vector<u32> active; // blocks
    std::vector<u8> isActive(m_blocks.size(), 0);
    struct Later {
        i32 piece = 0;
        u32 block = 0;
    };
    std::vector<Later> later;
    const f32 pathVoxels = XMVectorGetX(XMVector3Length(v)) * dt / kVoxel;
    const i32 pieces = 1 + static_cast<i32>(pathVoxels / 6.0f);
    {
        const XMVECTOR piece = XMVectorScale(v, dt / (static_cast<f32>(pieces) * kVoxel));
        const XMVECTOR c0 = XMVectorScale(corner0, 1.0f / kVoxel);
        // Half a voxel for the cell itself, and what its turning (and a changed course) can add.
        const XMVECTOR extra = XMVectorAdd(XMVectorScale(XMVectorAbs(piece), 0.5f), XMVectorReplicate(0.6f + swing / kVoxel - 1.0f + 0.05f * pathVoxels));
        for (u32 i = 0; i < m_blocks.size(); ++i) {
            const Block& b = m_blocks[i];
            if (b.cells.empty()) {
                continue;
            }
            const auto mid = [&](size_t a) { return 0.5f * static_cast<f32>(b.low[a] + b.high[a] + 1); };
            const auto ext = [&](size_t a) { return 0.5f * static_cast<f32>(b.high[a] - b.low[a]); };
            XMVECTOR m = XMVectorAdd(c0, XMVectorAdd(XMVectorAdd(XMVectorScale(turn.r[0], mid(0)), XMVectorScale(turn.r[1], mid(1))), XMVectorScale(turn.r[2], mid(2))));
            const XMVECTOR e = XMVectorAdd(extra, XMVectorAdd(XMVectorAdd(XMVectorScale(XMVectorAbs(turn.r[0]), ext(0)), XMVectorScale(XMVectorAbs(turn.r[1]), ext(1))),
                                                              XMVectorScale(XMVectorAbs(turn.r[2]), ext(2))));
            m = XMVectorAdd(m, XMVectorScale(piece, 0.5f));
            for (i32 k = 0; k < pieces; ++k) {
                const auto lo = Array(XMVectorSubtract(m, e)), hi = Array(XMVectorAdd(m, e));
                if (m_solid.AnySolid({Floor(lo[0]), Floor(lo[1]), Floor(lo[2])}, {Floor(hi[0]), Floor(hi[1]), Floor(hi[2])})) {
                    later.push_back({k, i});
                    break;
                }
                m = XMVectorAdd(m, piece);
            }
        }
        std::ranges::sort(later, {}, &Later::piece);
    }

    const XMVECTOR inertia = XMVectorSetW(XMLoadFloat3(&motion.inertia), 1.0f);
    const XMVECTOR frame = XMLoadFloat4(&motion.inertiaFrame);
    const auto inverseInertia = [&](FXMVECTOR t) {
        const XMVECTOR axes = XMQuaternionMultiply(frame, rotation);
        return XMVector3Rotate(XMVectorDivide(XMVector3InverseRotate(t, axes), inertia), axes);
    };
    const auto apply = [&](FXMVECTOR impulse, FXMVECTOR arm) {
        v = XMVectorAdd(v, XMVectorScale(impulse, 1.0f / motion.mass));
        w = XMVectorAdd(w, inverseInertia(XMVector3Cross(arm, impulse)));
    };

    std::array<std::vector<Contact>, 6> groups;
    std::vector<u32> exposed, loose;
    XMVECTOR pointSum = XMVectorZero();
    f32 left = later.empty() ? 0.0f : dt;
    if (later.empty()) {
        center = XMVectorAdd(center, XMVectorScale(v, dt));
    }
    size_t next = 0;
    // The material of a voxel of the world; most of them lie in the same chunk as the last.
    voxel::ChunkCoord lastCoord{};
    const voxel::Chunk* lastChunk = nullptr;
    const auto materialAt = [&](const voxel::VoxelCoord& c) {
        if (const voxel::ChunkCoord coord = voxel::ChunkOf(c); !lastChunk || !(coord == lastCoord)) {
            lastCoord = coord;
            lastChunk = world.FindChunk(coord);
        }
        return lastChunk ? lastChunk->Get(voxel::LocalOf(c)).material : voxel::kAirMaterial;
    };
    for (int guard = 0; left > 1e-7f && guard < 400; ++guard) {
        const f32 fastest = XMVectorGetX(XMVector3Length(v)) + XMVectorGetX(XMVector3Length(w)) * radius;
        const f32 h = std::min(left, 0.5f * kVoxel / std::max(fastest, 1e-3f));
        left -= h;
        // Those that can touch by now (it never moves faster than it did at the start).
        const i32 piece = static_cast<i32>(static_cast<f32>(pieces) * (dt - left) / dt);
        for (; next < later.size() && later[next].piece <= piece; ++next) {
            if (u8& on = isActive[later[next].block]; on == 0) {
                on = 1;
                active.push_back(later[next].block);
            }
        }
        center = XMVectorAdd(center, XMVectorScale(v, h));
        rotation = XMQuaternionNormalize(XMVectorAdd(rotation, XMVectorScale(XMQuaternionMultiply(rotation, XMVectorSetW(w, 0.0f)), 0.5f * h)));

        const XMMATRIX axes = XMMatrixRotationQuaternion(rotation);
        const XMVECTOR corner = XMVectorSubtract(center, XMVector3Rotate(localCenter, rotation));
        const auto o = Array(XMVectorScale(corner, 1.0f / kVoxel));
        const auto rx = Array(axes.r[0]), ry = Array(axes.r[1]), rz = Array(axes.r[2]);
        for (auto& group : groups) {
            group.clear();
        }
        bool any = false;
        const i32 sx = g.size[0], sz = g.size[2];
        for (const u32 index : active) {
            Block& b = m_blocks[index];
            { // is anything solid where this block is now?
                f32 lo[3], hi[3];
                for (size_t a = 0; a < 3; ++a) {
                    const f32 m0 = 0.5f * static_cast<f32>(b.low[0] + b.high[0] + 1), m1 = 0.5f * static_cast<f32>(b.low[1] + b.high[1] + 1),
                              m2 = 0.5f * static_cast<f32>(b.low[2] + b.high[2] + 1);
                    const f32 middleAt = o[a] + rx[a] * m0 + ry[a] * m1 + rz[a] * m2;
                    const f32 extent = 0.5f * (std::abs(rx[a]) * static_cast<f32>(b.high[0] - b.low[0]) + std::abs(ry[a]) * static_cast<f32>(b.high[1] - b.low[1]) +
                                               std::abs(rz[a]) * static_cast<f32>(b.high[2] - b.low[2])) + 0.01f;
                    lo[a] = middleAt - extent;
                    hi[a] = middleAt + extent;
                }
                if (!m_solid.AnySolid({Floor(lo[0]), Floor(lo[1]), Floor(lo[2])}, {Floor(hi[0]), Floor(hi[1]), Floor(hi[2])})) {
                    continue;
                }
            }
            std::erase_if(b.cells, [&](u32 cell) {
                if (g.materials[cell] != voxel::kAirMaterial) {
                    return false;
                }
                m_isSkin[cell] = 0;
                return true;
            });
        for (const u32 cell : b.cells) {
            const i32 c = static_cast<i32>(cell);
            const f32 x = static_cast<f32>(c % sx) + 0.5f, z = static_cast<f32>(c / sx % sz) + 0.5f, y = static_cast<f32>(c / (sx * sz)) + 0.5f;
            const i32 px = Floor(o[0] + rx[0] * x + ry[0] * y + rz[0] * z);
            const i32 py = Floor(o[1] + rx[1] * x + ry[1] * y + rz[1] * z);
            const i32 pz = Floor(o[2] + rx[2] * x + ry[2] * y + rz[2] * z);
            if (!m_solid.Solid(px, py, pz)) {
                continue;
            }
            Contact contact{.cell = cell, .voxel = {px, py, pz}};
            const XMVECTOR arm = XMVector3Rotate(XMVectorSubtract(cellPoint(cell), localCenter), rotation);
            const XMVECTOR pv = XMVectorAdd(v, XMVector3Cross(w, arm));
            // Out of the solid: towards the free voxels around.
            std::array<f32, 3> out{};
            for (i32 r = 1; r <= 2 && out == std::array<f32, 3>{}; ++r) {
                out[0] = static_cast<f32>(m_solid.Solid(px - r, py, pz)) - static_cast<f32>(m_solid.Solid(px + r, py, pz));
                out[1] = static_cast<f32>(m_solid.Solid(px, py - r, pz)) - static_cast<f32>(m_solid.Solid(px, py + r, pz));
                out[2] = static_cast<f32>(m_solid.Solid(px, py, pz - r)) - static_cast<f32>(m_solid.Solid(px, py, pz + r));
            }
            // Of an edge only the side it runs into counts.
            const auto pvs = Array(pv);
            for (size_t a = 0; a < 3; ++a) {
                if (out[a] * pvs[a] >= 0.0f) {
                    out[a] = 0.0f;
                }
            }
            XMVECTOR n = XMVectorSet(out[0], out[1], out[2], 0);
            if (XMVectorGetX(XMVector3LengthSq(n)) < 0.5f) {
                if (XMVectorGetX(XMVector3LengthSq(pv)) < 1e-6f) {
                    continue;
                }
                n = XMVectorNegate(pv);
            }
            const auto local = Array(XMVector3InverseRotate(XMVector3Normalize(n), rotation));
            size_t axis = 0;
            for (size_t a = 1; a < 3; ++a) {
                axis = std::abs(local[a]) > std::abs(local[axis]) ? a : axis;
            }
            XMStoreFloat3(&contact.arm, arm);
            groups[axis * 2 + (local[axis] > 0.0f ? 0 : 1)].push_back(contact);
            any = true;
        }
        }
        if (!any) {
            continue;
        }
        result.touched = true;
        for (size_t group = 0; group < groups.size(); ++group) {
            std::vector<Contact>& contacts = groups[group];
            if (contacts.empty()) {
                continue;
            }
            const i32 axis = static_cast<i32>(group / 2), sign = group % 2 == 0 ? 1 : -1;
            // The force is square to the side that is hit.
            const XMVECTOR n = XMVectorScale(axes.r[axis], static_cast<f32>(sign));
            f32 force = 0.0f, grip = 0.0f;
            XMVECTOR arm = XMVectorZero();
            for (Contact& c : contacts) {
                c.material = materialAt(c.voxel);
                const Material& m = m_materials[c.material];
                const f32 own = Resistance(body, c.cell, axis, sign);
                c.worldYields = m.crush < own;
                c.stress = std::min(m.crush, own);
                const f32 f = c.stress * kMega * kArea;
                force += f;
                grip += f * std::min(m.friction, m_materials[g.materials[c.cell]].friction);
                arm = XMVectorAdd(arm, XMVectorScale(XMLoadFloat3(&c.arm), f));
            }
            arm = XMVectorScale(arm, 1.0f / force);
            const XMVECTOR pv = XMVectorAdd(v, XMVector3Cross(w, arm));
            const f32 closing = -Dot(pv, n);
            if (closing <= 1e-4f) {
                continue;
            }
            const auto along = [&](FXMVECTOR d) { // speed gained per newton second
                return 1.0f / motion.mass + Dot(XMVector3Cross(inverseInertia(XMVector3Cross(arm, d)), arm), d);
            };
            const f32 stopping = closing / along(n);
            // Each cell in touch gives way by one voxel; that takes the time voxel / closing.
            const f32 needed = force * kVoxel / closing;
            f32 impulse = std::min(needed, stopping);
            const XMVECTOR point = XMVectorAdd(center, arm);

            std::array<f32, 3> push = Array(XMVectorNegate(n));
            const size_t already = result.broken.voxels.size();
            // Looked at every 1.5 voxels of the way, and when it comes to a stop. Then the force does not reach
            // what makes the materials yield.
            const bool broke = (guard % 3 == 0 || needed >= stopping) && BreakOut(materialAt, contacts, push, force * std::min(1.0f, stopping / needed), result);
            if (broke) {
                // It is carried along: a perfectly inelastic hit.
                f32 mass = 0.0f;
                for (size_t i = already; i < result.broken.voxels.size(); ++i) {
                    mass += m_materials[result.broken.voxels[i].second].density * kVolume;
                }
                impulse = closing / (along(n) + 1.0f / std::max(mass, 1e-3f));
                XMStoreFloat3(&result.broken.velocity, XMVectorScale(n, -(closing - impulse * along(n))));
            }
            const f32 speedBefore = closing;
            apply(XMVectorScale(n, impulse), arm);
            // Friction along the surface.
            const XMVECTOR pv2 = XMVectorAdd(v, XMVector3Cross(w, arm));
            const XMVECTOR slide = XMVectorSubtract(pv2, XMVectorScale(n, Dot(pv2, n)));
            const f32 sliding = XMVectorGetX(XMVector3Length(slide));
            f32 rubbing = 0.0f;
            if (sliding > 1e-3f) {
                const XMVECTOR d = XMVectorScale(slide, -1.0f / sliding);
                rubbing = std::min(grip / force * impulse, sliding / along(d));
                apply(XMVectorScale(d, rubbing), arm);
                result.energy += rubbing * sliding * 0.5f;
            }
            result.energy += impulse * (speedBefore - 0.5f * impulse * along(n));
            result.impulse += impulse;
            pointSum = XMVectorAdd(pointSum, XMVectorScale(point, impulse));
            if (broke || needed >= stopping) {
                continue; // stopped here: nothing yields any more
            }
            exposed.clear();
            loose.clear();
            for (const Contact& c : contacts) {
                if (c.worldYields) {
                    if (m_solid.Solid(c.voxel.x, c.voxel.y, c.voxel.z)) {
                        m_solid.Clear(c.voxel);
                        result.broken.voxels.emplace_back(c.voxel, c.material);
                    }
                } else if (g.materials[c.cell] != voxel::kAirMaterial) {
                    Press(body, c.cell, axis, sign, result, exposed, loose);
                }
            }
            for (const u32 cell : exposed) {
                const u32 index = AddSkin(body, cell);
                if (isActive[index] == 0) {
                    isActive[index] = 1;
                    active.push_back(index);
                }
            }
            for (size_t i = 0; i + 1 < loose.size(); i += 2) {
                const XMVECTOR a = XMVector3Rotate(XMVectorSubtract(cellPoint(loose[i]), localCenter), rotation);
                Crumb crumb{.material = static_cast<voxel::MaterialId>(loose[i + 1])};
                XMStoreFloat3(&crumb.position, XMVectorAdd(center, a));
                XMStoreFloat3(&crumb.velocity, XMVectorAdd(v, XMVector3Cross(w, a)));
                result.crumbs.push_back(crumb);
            }
        }
    }
    XMStoreFloat3(&result.travelled, XMVectorSubtract(center, start));
    if (result.touched) {
        XMStoreFloat3(&motion.velocity, v);
        XMStoreFloat3(&motion.angularVelocity, w);
        result.deceleration = XMVectorGetX(XMVector3Length(XMVectorSubtract(v, before))) / dt;
        XMStoreFloat3(&result.point, XMVectorScale(pointSum, 1.0f / std::max(result.impulse, 1e-6f)));
        m_skinDirty = m_skinDirty || result.deformed;
    }
    return result;
}

CrushSolver::Result CrushSolver::Dent(CrushBody& body, const std::array<f32, 3>& point, const std::array<f32, 3>& into, f32 joules, const CrushMotion& motion) {
    constexpr i32 kReach = 6; // cells around the point
    Result result;
    const voxel::DetachedCluster& g = body.grid;
    size_t axis = 0;
    for (size_t a = 1; a < 3; ++a) {
        axis = std::abs(into[a]) > std::abs(into[axis]) ? a : axis;
    }
    const i32 sign = into[axis] > 0.0f ? 1 : -1;
    const size_t u = (axis + 1) % 3, w = (axis + 2) % 3;
    std::vector<u32> exposed, loose;
    // Layer by layer, the middle first.
    for (i32 depth = 0; depth < 20 && joules > 0.0f; ++depth) {
        const f32 left = joules;
        for (i32 dw = -kReach; dw <= kReach && joules > 0.0f; ++dw) {
            for (i32 du = -kReach; du <= kReach && joules > 0.0f; ++du) {
                if (du * du + dw * dw > kReach * kReach) {
                    continue;
                }
                std::array<i32, 3> at{};
                at[u] = Floor(point[u]) + du;
                at[w] = Floor(point[w]) + dw;
                if (at[u] < 0 || at[w] < 0 || at[u] >= g.size[u] || at[w] >= g.size[w]) {
                    continue;
                }
                // The outermost cell of this column, not far from where it was hit.
                const i32 from = std::clamp(Floor(point[axis]) - sign * 4, 0, g.size[axis] - 1);
                for (i32 k = 0; k < 26; ++k) {
                    at[axis] = from + sign * k;
                    if (at[axis] < 0 || at[axis] >= g.size[axis]) {
                        break;
                    }
                    const size_t cell = g.Index(at[0], at[1], at[2]);
                    if (g.materials[cell] != voxel::kAirMaterial) {
                        joules -= Resistance(body, static_cast<u32>(cell), static_cast<i32>(axis), sign) * kMega * kArea * kVoxel;
                        Press(body, static_cast<u32>(cell), static_cast<i32>(axis), sign, result, exposed, loose);
                        break;
                    }
                }
            }
        }
        if (joules == left) {
            break; // nothing there
        }
    }
    const XMVECTOR rotation = XMLoadFloat4(&motion.rotation), corner = XMLoadFloat3(&motion.position);
    for (size_t i = 0; i + 1 < loose.size(); i += 2) {
        const i32 c = static_cast<i32>(loose[i]);
        const XMVECTOR local = XMVectorSet((static_cast<f32>(c % g.size[0]) + 0.5f) * kVoxel, (static_cast<f32>(c / (g.size[0] * g.size[2])) + 0.5f) * kVoxel,
                                           (static_cast<f32>(c / g.size[0] % g.size[2]) + 0.5f) * kVoxel, 0);
        Crumb crumb{.velocity = motion.velocity, .material = static_cast<voxel::MaterialId>(loose[i + 1])};
        XMStoreFloat3(&crumb.position, XMVectorAdd(corner, XMVector3Rotate(local, rotation)));
        result.crumbs.push_back(crumb);
    }
    m_skinDirty = m_skinDirty || result.deformed;
    return result;
}

} // namespace nova::destruction
