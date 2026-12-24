#include "Destruction/PieceDamage.h"

#include <algorithm>
#include <cmath>

namespace nova::destruction {

bool Reaches(const PieceHit& hit, const std::array<i32, 3>& size) {
    f64 d2 = 0.0;
    for (size_t a = 0; a < 3; ++a) {
        const f64 d = hit.center[a] - std::clamp(hit.center[a], 0.0, static_cast<f64>(size[a]));
        d2 += d * d;
    }
    return d2 < static_cast<f64>(hit.radius) * static_cast<f64>(hit.radius);
}

u64 DamagePiece(voxel::DetachedCluster& piece, const std::vector<PieceHit>& hits, const voxel::MaterialRegistry& materials,
                voxel::DetachedCluster* lost) {
    u64 removed = 0;
    for (const PieceHit& hit : hits) {
        if (!Reaches(hit, piece.size)) {
            continue;
        }
        const f64 r = static_cast<f64>(hit.radius);
        std::array<i32, 3> lo{}, hi{};
        for (size_t a = 0; a < 3; ++a) {
            lo[a] = static_cast<i32>(std::clamp(std::floor(hit.center[a] - r), 0.0, static_cast<f64>(piece.size[a])));
            hi[a] = static_cast<i32>(std::clamp(std::floor(hit.center[a] + r) + 1.0, 0.0, static_cast<f64>(piece.size[a])));
        }
        for (i32 y = lo[1]; y < hi[1]; ++y) {
            for (i32 z = lo[2]; z < hi[2]; ++z) {
                for (i32 x = lo[0]; x < hi[0]; ++x) {
                    voxel::MaterialId& m = piece.materials[piece.Index(x, y, z)];
                    if (m == voxel::kAirMaterial) {
                        continue;
                    }
                    const f64 dx = x + 0.5 - hit.center[0], dy = y + 0.5 - hit.center[1], dz = z + 0.5 - hit.center[2];
                    const f64 d = std::sqrt(dx * dx + dy * dy + dz * dz);
                    const voxel::MaterialDesc* material = materials.Find(m);
                    const f32 strength = material ? std::clamp(material->strength, 0.0f, 1.0f) : 1.0f;
                    if (d < r && VoxelDamage(hit.kind, hit.power, d, r, {x, y, z}) > strength) {
                        if (lost) {
                            lost->materials[piece.Index(x, y, z)] = m;
                            ++lost->voxelCount;
                        }
                        m = voxel::kAirMaterial;
                        ++removed;
                    }
                }
            }
        }
    }
    piece.voxelCount -= removed;
    return removed;
}

} // namespace nova::destruction
