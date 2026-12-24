#pragma once

#include <DirectXMath.h>

#include <array>
#include <cmath>

#include "Core/Types.h"

namespace nova {

struct Aabb {
    DirectX::XMFLOAT3 min{};
    DirectX::XMFLOAT3 max{};
};

// View frustum as inward-facing planes (ax + by + cz + d >= 0 means inside), extracted from a
// view-projection matrix (row-vector convention). Works with the engine's reversed-Z infinite
// projection: its "far" plane is degenerate and is dropped, so nothing is ever culled by
// distance - distance limits belong to streaming, not culling.
class Frustum {
public:
    static Frustum FromViewProjection(DirectX::FXMMATRIX viewProjection);

    // Conservative: may report a box as visible when it is just outside near a corner,
    // never reports a visible box as hidden.
    [[nodiscard]] bool Intersects(const Aabb& box) const;
    // The same for a box given by its center and half size (cheaper when those are known).
    [[nodiscard]] bool Intersects(const DirectX::XMFLOAT3& center, const DirectX::XMFLOAT3& halfSize) const {
        for (u32 i = 0; i < m_planeCount; ++i) {
            const DirectX::XMFLOAT4& p = m_planes[i];
            const f32 reach = std::abs(p.x) * halfSize.x + std::abs(p.y) * halfSize.y + std::abs(p.z) * halfSize.z;
            if (p.x * center.x + p.y * center.y + p.z * center.z + p.w + reach < 0.0f) {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] u32 PlaneCount() const { return m_planeCount; }

private:
    std::array<DirectX::XMFLOAT4, 6> m_planes{};
    u32 m_planeCount = 0;
};

} // namespace nova
