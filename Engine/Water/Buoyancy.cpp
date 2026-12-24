#include "Water/Buoyancy.h"

using namespace DirectX;

namespace nova::water {

f32 ComputeBuoyancy(std::span<const XMFLOAT3> localSamples, f32 volumePerSample, const BodyMotion& motion, f32 dt,
                    const SubmergedFunction& submerged, std::vector<PointImpulse>& out, const FlowFunction& flow) {
    if (localSamples.empty() || !submerged) {
        return 0.0f;
    }
    const XMVECTOR rotation = XMLoadFloat4(&motion.rotation);
    const XMVECTOR origin = XMLoadFloat3(&motion.position);
    const XMVECTOR com = XMLoadFloat3(&motion.centerOfMass);
    const XMVECTOR v = XMLoadFloat3(&motion.linearVelocity);
    const XMVECTOR w = XMLoadFloat3(&motion.angularVelocity);
    const f32 displacedMass = kWaterDensity * volumePerSample; // per fully submerged sample

    f32 submergedSum = 0.0f;
    for (const XMFLOAT3& local : localSamples) {
        const XMVECTOR p = XMVectorAdd(origin, XMVector3Rotate(XMLoadFloat3(&local), rotation));
        XMFLOAT3 point;
        XMStoreFloat3(&point, p);
        const f32 s = submerged(point);
        if (s <= 0.0f) {
            continue;
        }
        submergedSum += s;
        const f32 mass = displacedMass * s;
        // Point velocity = v + w x r.
        XMVECTOR pointVelocity = XMVectorAdd(v, XMVector3Cross(w, XMVectorSubtract(p, com)));
        if (flow) {
            const XMFLOAT3 water = flow(point);
            pointVelocity = XMVectorSubtract(pointVelocity, XMLoadFloat3(&water));
        }
        XMVECTOR impulse = XMVectorSet(0.0f, mass * kGravity * dt, 0.0f, 0.0f);
        impulse = XMVectorSubtract(impulse, XMVectorScale(pointVelocity, kWaterDrag * mass * dt));
        PointImpulse result;
        result.point = point;
        XMStoreFloat3(&result.impulse, impulse);
        out.push_back(result);
    }
    return submergedSum / static_cast<f32>(localSamples.size());
}

} // namespace nova::water
