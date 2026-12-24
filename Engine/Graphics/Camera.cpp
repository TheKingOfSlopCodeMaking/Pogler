#include "Graphics/Camera.h"

#include <algorithm>
#include <cmath>

#include "Core/Assert.h"

using namespace DirectX;

namespace nova {

XMMATRIX MakeReversedInfinitePerspectiveLH(f32 fovYRadians, f32 aspectRatio, f32 nearZ) {
    NOVA_ASSERT(fovYRadians > 0.0f && fovYRadians < XM_PI);
    NOVA_ASSERT(aspectRatio > 0.0f);
    NOVA_ASSERT(nearZ > 0.0f);

    const f32 yScale = 1.0f / std::tan(fovYRadians * 0.5f);
    const f32 xScale = yScale / aspectRatio;

    // Row-vector form. For view-space (x, y, z, 1):
    //   clip = (x * xScale, y * yScale, nearZ, z)  =>  depth = nearZ / z
    // which is 1 at z = nearZ and tends to 0 as z -> infinity.
    return XMMATRIX(xScale, 0.0f, 0.0f, 0.0f,
                    0.0f, yScale, 0.0f, 0.0f,
                    0.0f, 0.0f, 0.0f, 1.0f,
                    0.0f, 0.0f, nearZ, 0.0f);
}

void Camera::SetYawPitch(f32 yawRadians, f32 pitchRadians) {
    m_yaw = std::remainder(yawRadians, XM_2PI); // wrap to [-pi, pi]
    m_pitch = std::clamp(pitchRadians, -kMaxPitch, kMaxPitch);
}

void Camera::AddYawPitch(f32 yawDelta, f32 pitchDelta) {
    SetYawPitch(m_yaw + yawDelta, m_pitch + pitchDelta);
}

void Camera::SetPerspective(f32 fovYRadians, f32 aspectRatio, f32 nearZ) {
    m_fovY = fovYRadians;
    m_aspect = aspectRatio;
    m_nearZ = nearZ;
}

void Camera::SetAspectRatio(f32 aspectRatio) {
    if (aspectRatio > 0.0f && std::isfinite(aspectRatio)) {
        m_aspect = aspectRatio;
    }
}

XMFLOAT3 Camera::Forward() const {
    const f32 cp = std::cos(m_pitch);
    return {std::sin(m_yaw) * cp, std::sin(m_pitch), std::cos(m_yaw) * cp};
}

XMFLOAT3 Camera::Right() const {
    // cross(worldUp, forward) in a left-handed system; independent of pitch.
    return {std::cos(m_yaw), 0.0f, -std::sin(m_yaw)};
}

XMFLOAT3 Camera::RayThrough(f32 x, f32 y) const {
    const XMFLOAT3 f = Forward();
    const XMFLOAT3 r = Right();
    const XMVECTOR forward = XMLoadFloat3(&f), right = XMLoadFloat3(&r);
    const XMVECTOR up = XMVector3Cross(forward, right);
    const f32 t = std::tan(m_fovY * 0.5f);
    XMFLOAT3 out;
    XMStoreFloat3(&out, XMVector3Normalize(forward + right * (x * t * m_aspect) + up * (y * t)));
    return out;
}

void Camera::MoveLocal(f32 right, f32 up, f32 forward) {
    const XMFLOAT3 f = Forward();
    const XMFLOAT3 r = Right();
    m_position.x += r.x * right + f.x * forward;
    m_position.y += up + f.y * forward;
    m_position.z += r.z * right + f.z * forward;
}

XMMATRIX Camera::ViewMatrix() const {
    const XMFLOAT3 f = Forward();
    return XMMatrixLookToLH(XMLoadFloat3(&m_position), XMLoadFloat3(&f), XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f));
}

XMMATRIX Camera::ProjectionMatrix() const {
    return MakeReversedInfinitePerspectiveLH(m_fovY, m_aspect, m_nearZ);
}

XMMATRIX Camera::ViewProjectionMatrix() const {
    return XMMatrixMultiply(ViewMatrix(), ProjectionMatrix());
}

XMMATRIX Camera::ViewMatrixCameraRelative() const {
    const XMFLOAT3 f = Forward();
    return XMMatrixLookToLH(XMVectorZero(), XMLoadFloat3(&f), XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f));
}

XMMATRIX Camera::ViewProjectionCameraRelative() const {
    return XMMatrixMultiply(ViewMatrixCameraRelative(), ProjectionMatrix());
}

} // namespace nova
