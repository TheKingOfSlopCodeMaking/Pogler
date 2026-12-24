#include "Voxel/BoxDecomposition.h"

#include <algorithm>
#include <cstdlib>
#include <utility>

#include "Core/Assert.h"

namespace nova::voxel {

std::vector<VoxelBox> DecomposeIntoBoxes(std::span<const MaterialId> grid, std::array<i32, 3> dims,
                                         bool splitByMaterial) {
    const auto [sx, sy, sz] = dims;
    NOVA_VERIFY(sx > 0 && sy > 0 && sz > 0, "box decomposition needs a non-empty grid");
    NOVA_VERIFY(grid.size() == static_cast<size_t>(sx) * sy * sz, "grid size does not match its dimensions");

    auto index = [&](i32 x, i32 y, i32 z) { return static_cast<size_t>(x + sx * (z + sz * y)); };
    std::vector<bool> used(grid.size(), false);
    std::vector<VoxelBox> boxes;

    for (i32 y = 0; y < sy; ++y) {
        for (i32 z = 0; z < sz; ++z) {
            for (i32 x = 0; x < sx; ++x) {
                const size_t start = index(x, y, z);
                if (grid[start] == kAirMaterial || used[start]) {
                    continue;
                }
                const MaterialId material = grid[start];
                auto fits = [&](i32 cx, i32 cy, i32 cz) {
                    const size_t i = index(cx, cy, cz);
                    return grid[i] != kAirMaterial && !used[i] && (!splitByMaterial || grid[i] == material);
                };

                i32 x1 = x + 1;
                while (x1 < sx && fits(x1, y, z)) {
                    ++x1;
                }
                i32 z1 = z + 1;
                for (bool grow = true; grow && z1 < sz;) {
                    for (i32 cx = x; cx < x1 && grow; ++cx) {
                        grow = fits(cx, y, z1);
                    }
                    if (grow) {
                        ++z1;
                    }
                }
                i32 y1 = y + 1;
                for (bool grow = true; grow && y1 < sy;) {
                    for (i32 cz = z; cz < z1 && grow; ++cz) {
                        for (i32 cx = x; cx < x1 && grow; ++cx) {
                            grow = fits(cx, y1, cz);
                        }
                    }
                    if (grow) {
                        ++y1;
                    }
                }

                for (i32 cy = y; cy < y1; ++cy) {
                    for (i32 cz = z; cz < z1; ++cz) {
                        for (i32 cx = x; cx < x1; ++cx) {
                            used[index(cx, cy, cz)] = true;
                        }
                    }
                }
                boxes.push_back({{x, y, z}, {x1, y1, z1}, material});
            }
        }
    }
    return boxes;
}

namespace {

// Number of solid voxels in any box of a grid, in constant time.
class SolidCounts {
public:
    SolidCounts(std::span<const MaterialId> grid, std::array<i32, 3> dims)
        : m_strideZ(static_cast<size_t>(dims[0]) + 1), m_strideY(m_strideZ * (static_cast<size_t>(dims[2]) + 1)),
          m_sums(m_strideY * (static_cast<size_t>(dims[1]) + 1), 0) {
        size_t source = 0;
        for (i32 y = 0; y < dims[1]; ++y) {
            for (i32 z = 0; z < dims[2]; ++z) {
                u32 row = 0;
                for (i32 x = 0; x < dims[0]; ++x) {
                    row += grid[source++] != kAirMaterial ? 1u : 0u;
                    const size_t i = At(x + 1, y + 1, z + 1);
                    m_sums[i] = row + m_sums[i - m_strideZ] + m_sums[i - m_strideY] - m_sums[i - m_strideY - m_strideZ];
                }
            }
        }
    }

    [[nodiscard]] u32 In(const VoxelBox& b) const {
        const auto layer = [&](i32 y) {
            return m_sums[At(b.max[0], y, b.max[2])] - m_sums[At(b.min[0], y, b.max[2])] - m_sums[At(b.max[0], y, b.min[2])] +
                   m_sums[At(b.min[0], y, b.min[2])];
        };
        return layer(b.max[1]) - layer(b.min[1]);
    }

    // The smallest box around the solid voxels of a box that has some.
    [[nodiscard]] VoxelBox Shrink(VoxelBox b) const {
        const u32 all = In(b);
        for (size_t axis = 0; axis < 3; ++axis) {
            const auto search = [&](i32& side, i32 good, i32 bad) { // the last place where nothing is cut off
                while (std::abs(bad - good) > 1) {
                    side = (good + bad) / 2;
                    (In(b) == all ? good : bad) = side;
                }
                side = good;
            };
            search(b.min[axis], b.min[axis], b.max[axis]);
            search(b.max[axis], b.max[axis], b.min[axis]);
        }
        return b;
    }

private:
    [[nodiscard]] size_t At(i32 x, i32 y, i32 z) const {
        return static_cast<size_t>(x) + m_strideZ * static_cast<size_t>(z) + m_strideY * static_cast<size_t>(y);
    }
    size_t m_strideZ;
    size_t m_strideY;
    std::vector<u32> m_sums;
};

} // namespace

std::vector<VoxelBox> CoverWithBoxes(std::span<const MaterialId> grid, std::array<i32, 3> dims, size_t maxBoxes, f32 tolerance) {
    NOVA_VERIFY(dims[0] > 0 && dims[1] > 0 && dims[2] > 0 && maxBoxes > 0, "box cover needs a non-empty grid and a box");
    NOVA_VERIFY(grid.size() == static_cast<size_t>(dims[0]) * dims[1] * dims[2], "grid size does not match its dimensions");
    const SolidCounts counts(grid, dims);
    const VoxelBox all{{0, 0, 0}, dims};
    const u32 solid = counts.In(all);
    if (solid == 0) {
        return {};
    }
    // A heap: the box with the most air in it is on top.
    std::vector<std::pair<i64, VoxelBox>> boxes;
    const auto less = [](const auto& a, const auto& b) { return a.first < b.first; };
    i64 air = 0;
    const auto add = [&](const VoxelBox& box) {
        const i64 inside = box.Volume() - counts.In(box);
        air += inside;
        boxes.emplace_back(inside, box);
        std::push_heap(boxes.begin(), boxes.end(), less);
    };
    add(counts.Shrink(all));
    while (boxes.size() < maxBoxes && static_cast<f32>(air) > tolerance * static_cast<f32>(air + solid)) {
        std::pop_heap(boxes.begin(), boxes.end(), less);
        const auto [inside, box] = boxes.back();
        boxes.pop_back();
        air -= inside;
        // Where the halves are smallest; of equal places the one nearest the middle.
        std::pair<VoxelBox, VoxelBox> best;
        i64 bestVolume = 0;
        i32 bestOff = 0;
        for (size_t axis = 0; axis < 3; ++axis) {
            const i32 length = box.max[axis] - box.min[axis];
            const i32 step = 1 + length / 64; // very large pieces: not every place
            for (i32 at = box.min[axis] + step; at < box.max[axis]; at += step) {
                VoxelBox low = box, high = box;
                low.max[axis] = high.min[axis] = at;
                low = counts.Shrink(low); // both have something: the box is a tight one
                high = counts.Shrink(high);
                const i64 volume = low.Volume() + high.Volume();
                const i32 off = std::abs(2 * at - box.min[axis] - box.max[axis]);
                if (bestVolume == 0 || volume < bestVolume || (volume == bestVolume && off < bestOff)) {
                    best = {low, high};
                    bestVolume = volume;
                    bestOff = off;
                }
            }
        }
        add(best.first); // there is one: a box with air in it is longer than one voxel
        add(best.second);
    }
    std::vector<VoxelBox> result;
    result.reserve(boxes.size());
    for (const auto& [inside, box] : boxes) {
        result.push_back(box);
    }
    return result;
}

} // namespace nova::voxel
