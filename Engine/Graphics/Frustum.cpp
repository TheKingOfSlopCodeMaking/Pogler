#include "Graphics/Frustum.h"

using namespace DirectX;

namespace nova {

Frustum Frustum::FromViewProjection(FXMMATRIX viewProjection) {
    // clip = v * M, so each clip component is v dotted with a column of M. Transposing turns
    // columns into rows we can load directly (Gribb & Hartmann).
    const XMMATRIX t = XMMatrixTranspose(viewProjection);
    const XMVECTOR cx = t.r[0];
    const XMVECTOR cy = t.r[1];
    const XMVECTOR cz = t.r[2];
    const XMVECTOR cw = t.r[3];

    // D3D clip volume: -w <= x <= w, -w <= y <= w, 0 <= z <= w.
    // With reversed-Z, z <= w is the near plane; z >= 0 is the far plane, which degenerates to
    // "nearZ >= 0" for an infinite projection and is skipped below.
    const XMVECTOR candidates[6] = {
        XMVectorAdd(cw, cx),      // left
        XMVectorSubtract(cw, cx), // right
        XMVectorAdd(cw, cy),      // bottom
        XMVectorSubtract(cw, cy), // top
        XMVectorSubtract(cw, cz), // near (reversed-Z)
        cz,                       // far  (reversed-Z)
    };

    Frustum frustum;
    for (const XMVECTOR& plane : candidates) {
        const f32 normalLength = XMVectorGetX(XMVector3Length(plane));
        if (normalLength < 1e-6f) {
            continue; // degenerate (infinite far plane)
        }
        XMStoreFloat4(&frustum.m_planes[frustum.m_planeCount++], XMVectorScale(plane, 1.0f / normalLength));
    }
    return frustum;
}

bool Frustum::Intersects(const Aabb& box) const {
    for (u32 i = 0; i < m_planeCount; ++i) {
        const XMFLOAT4& p = m_planes[i];
        // The box corner furthest along the plane normal ("positive vertex").
        const f32 x = p.x >= 0.0f ? box.max.x : box.min.x;
        const f32 y = p.y >= 0.0f ? box.max.y : box.min.y;
        const f32 z = p.z >= 0.0f ? box.max.z : box.min.z;
        if (p.x * x + p.y * y + p.z * z + p.w < 0.0f) {
            return false;
        }
    }
    return true;
}

} // namespace nova
