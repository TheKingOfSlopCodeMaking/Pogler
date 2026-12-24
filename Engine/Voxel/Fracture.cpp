#include "Voxel/Fracture.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

#include "Voxel/Voxel.h"

namespace nova::voxel {
namespace {

// SplitMix64: small, fast, good enough for picking seeds and jitter.
u64 Mix(u64 x) {
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

constexpr std::array<std::array<i32, 3>, 6> kSteps = {{{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}}};

} // namespace

f32 BreakSpeed(f32 strength, f32 massKg) {
    const f32 size = std::clamp(std::pow(10.0f / std::max(massKg, 0.01f), 0.15f), 0.35f, 1.3f);
    return (1.5f + 5.0f * strength) * size;
}

u32 FragmentCount(f32 energy, f32 strength, u32 maxFragments) {
    const f32 count = 2.0f + std::pow(std::max(energy, 0.0f) / (200.0f * (0.3f + strength)), 0.4f);
    return static_cast<u32>(std::min(count, static_cast<f32>(maxFragments)));
}

std::vector<DetachedCluster> SplitIntoFragments(const DetachedCluster& piece, u32 fragmentCount, u64 seed,
                                                const std::optional<std::array<f32, 3>>& impact) {
    const i32 sx = piece.size[0], sy = piece.size[1], sz = piece.size[2];
    std::vector<std::array<i32, 3>> solid;
    solid.reserve(piece.voxelCount);
    for (i32 y = 0; y < sy; ++y) {
        for (i32 z = 0; z < sz; ++z) {
            for (i32 x = 0; x < sx; ++x) {
                if (piece.materials[piece.Index(x, y, z)] != kAirMaterial) {
                    solid.push_back({x, y, z});
                }
            }
        }
    }
    if (solid.empty()) {
        return {};
    }
    fragmentCount = std::clamp<u32>(fragmentCount, 1, static_cast<u32>(std::min<size_t>(solid.size(), 250)));

    // 1. Seeds: distinct random solid voxels.
    std::vector<std::array<i32, 3>> seeds;
    u64 state = Mix(seed);
    for (u32 attempt = 0; seeds.size() < fragmentCount && attempt < fragmentCount * 8; ++attempt) {
        state = Mix(state);
        size_t pick = state % solid.size();
        if (impact && attempt % 2 == 0) {
            // Every other seed: the one nearest to the impact out of a few random voxels.
            const auto distance = [&](size_t i) {
                const f32 dx = solid[i][0] - (*impact)[0], dy = solid[i][1] - (*impact)[1], dz = solid[i][2] - (*impact)[2];
                return dx * dx + dy * dy + dz * dz;
            };
            for (int k = 0; k < 5; ++k) {
                state = Mix(state);
                const size_t other = state % solid.size();
                pick = distance(other) < distance(pick) ? other : pick;
            }
        }
        const auto& candidate = solid[pick];
        if (std::find(seeds.begin(), seeds.end(), candidate) == seeds.end()) {
            seeds.push_back(candidate);
        }
    }

    // 2. Voronoi cell per voxel (nearest seed; jitter of up to ~1.5 voxels in squared distance
    //    units scaled to the piece, so cracks wander).
    constexpr u8 kNone = 0xFF;
    std::vector<u8> cell(piece.materials.size(), kNone);
    const f32 jitterScale = 2.0f + 0.15f * static_cast<f32>(std::max({sx, sy, sz}));
    for (const auto& v : solid) {
        f32 best = std::numeric_limits<f32>::max();
        u8 bestIndex = 0;
        const u64 h = Mix(seed ^ (static_cast<u64>(v[0]) * 73856093u) ^ (static_cast<u64>(v[1]) * 19349663u) ^
                          (static_cast<u64>(v[2]) * 83492791u));
        for (size_t i = 0; i < seeds.size(); ++i) {
            const f32 dx = static_cast<f32>(v[0] - seeds[i][0]);
            const f32 dy = static_cast<f32>(v[1] - seeds[i][1]);
            const f32 dz = static_cast<f32>(v[2] - seeds[i][2]);
            const f32 jitter = static_cast<f32>(((h ^ (i * 0x9E3779B97F4A7C15ull)) * 0xBF58476D1CE4E5B9ull) >> 59) / 31.0f *
                               jitterScale;
            const f32 d = dx * dx + dy * dy + dz * dz + jitter;
            if (d < best) {
                best = d;
                bestIndex = static_cast<u8>(i);
            }
        }
        cell[piece.Index(v[0], v[1], v[2])] = bestIndex;
    }

    // 3. Connected components within each cell become fragments.
    std::vector<DetachedCluster> fragments;
    std::vector<bool> visited(piece.materials.size(), false);
    std::vector<std::array<i32, 3>> stack;
    std::vector<std::array<i32, 3>> members;
    for (const auto& start : solid) {
        const size_t startIndex = piece.Index(start[0], start[1], start[2]);
        if (visited[startIndex]) {
            continue;
        }
        const u8 c = cell[startIndex];
        visited[startIndex] = true;
        members.assign(1, start);
        stack.assign(1, start);
        std::array<i32, 3> lo = start, hi = start;
        while (!stack.empty()) {
            const auto v = stack.back();
            stack.pop_back();
            for (const auto& s : kSteps) {
                const std::array<i32, 3> n{v[0] + s[0], v[1] + s[1], v[2] + s[2]};
                if (n[0] < 0 || n[1] < 0 || n[2] < 0 || n[0] >= sx || n[1] >= sy || n[2] >= sz) {
                    continue;
                }
                const size_t ni = piece.Index(n[0], n[1], n[2]);
                if (visited[ni] || cell[ni] != c) {
                    continue;
                }
                visited[ni] = true;
                members.push_back(n);
                stack.push_back(n);
                for (int a = 0; a < 3; ++a) {
                    lo[a] = std::min(lo[a], n[a]);
                    hi[a] = std::max(hi[a], n[a]);
                }
            }
        }
        DetachedCluster fragment;
        fragment.min = {lo[0], lo[1], lo[2]};
        fragment.size = {hi[0] - lo[0] + 1, hi[1] - lo[1] + 1, hi[2] - lo[2] + 1};
        fragment.materials.assign(static_cast<size_t>(fragment.size[0]) * fragment.size[1] * fragment.size[2], kAirMaterial);
        for (const auto& m : members) {
            fragment.materials[fragment.Index(m[0] - lo[0], m[1] - lo[1], m[2] - lo[2])] =
                piece.materials[piece.Index(m[0], m[1], m[2])];
        }
        fragment.voxelCount = members.size();
        fragments.push_back(std::move(fragment));
    }
    return fragments;
}

} // namespace nova::voxel
