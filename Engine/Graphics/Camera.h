#pragma once

#include <DirectXMath.h>

#include "Core/Types.h"

namespace nova {

// Engine-wide conventions (Docs/Architecture.md, "Coordinate system"):
//   * Left-handed, +Y up, +Z forward, +X right (Direct3D convention).
//   * 1 world unit = 1 meter. One voxel is 2.5 cm (voxel::kDefaultVoxelSize).
//   * DirectXMath row-vector convention: clip = position * View * Projection.
//   * Reversed-Z with an infinite far plane: depth 1 at the near plane, 0 at infinity.
//     Clear depth to 0 and test with GREATER. This keeps depth precision uniform over the
//     long view distances a voxel world needs.

// Reversed-Z, infinite-far perspective projection (left-handed).
DirectX::XMMATRIX MakeReversedInfinitePerspectiveLH(f32 fovYRadians, f32 aspectRatio, f32 nearZ);

// Perspective camera described by position + yaw/pitch (no roll).
// yaw = 0, pitch = 0 looks down +Z. Positive yaw turns right (toward +X), positive pitch
// looks up.
class Camera {
public:
    static constexpr f32 kMaxPitch = DirectX::XM_PIDIV2 - 0.01f;

    void SetPosition(const DirectX::XMFLOAT3& position) { m_position = position; }
    [[nodiscard]] const DirectX::XMFLOAT3& Position() const { return m_position; }

    void SetYawPitch(f32 yawRadians, f32 pitchRadians);
    void AddYawPitch(f32 yawDelta, f32 pitchDelta);
    [[nodiscard]] f32 Yaw() const { return m_yaw; }
    [[nodiscard]] f32 Pitch() const { return m_pitch; }

    void SetPerspective(f32 fovYRadians, f32 aspectRatio, f32 nearZ);
    void SetAspectRatio(f32 aspectRatio);
    [[nodiscard]] f32 FovY() const { return m_fovY; }
    [[nodiscard]] f32 AspectRatio() const { return m_aspect; }
    [[nodiscard]] f32 NearZ() const { return m_nearZ; }

    // Unit basis vectors in world space.
    [[nodiscard]] DirectX::XMFLOAT3 Forward() const;
    [[nodiscard]] DirectX::XMFLOAT3 Right() const;
    // Unit direction through a point of the picture: x and y from -1 (left, bottom) to 1.
    [[nodiscard]] DirectX::XMFLOAT3 RayThrough(f32 x, f32 y) const;

    // Moves along the camera's right / world-up / forward axes.
    void MoveLocal(f32 right, f32 up, f32 forward);

    [[nodiscard]] DirectX::XMMATRIX ViewMatrix() const;
    [[nodiscard]] DirectX::XMMATRIX ProjectionMatrix() const;
    [[nodiscard]] DirectX::XMMATRIX ViewProjectionMatrix() const;

    // Camera-relative rendering: the view matrix with the camera placed at the origin (rotation
    // only). Geometry is then positioned relative to the camera on the CPU in higher precision,
    // which keeps vertex positions small and precise however far the camera is from the world
    // origin - essential with 2.5 cm voxels.
    [[nodiscard]] DirectX::XMMATRIX ViewMatrixCameraRelative() const;
    [[nodiscard]] DirectX::XMMATRIX ViewProjectionCameraRelative() const;

private:
    DirectX::XMFLOAT3 m_position{0.0f, 0.0f, 0.0f};
    f32 m_yaw = 0.0f;
    f32 m_pitch = 0.0f;
    f32 m_fovY = DirectX::XMConvertToRadians(70.0f);
    f32 m_aspect = 16.0f / 9.0f;
    f32 m_nearZ = 0.01f; // 1 cm: well under one 2.5 cm voxel, cheap with reversed-Z
};

} // namespace nova
