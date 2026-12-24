#pragma once

#include <DirectXMath.h>

#include <array>
#include <vector>

#include "Core/Types.h"
#include "Renderer/RubbleInstance.h"
#include "Voxel/Voxel.h"

namespace nova {

// Fire and smoke made of small boxes, like everything else here: the blast behind a launcher, the trail
// of a rocket, explosions. They are only seen; what an explosion breaks is up to DestructionSystem.
// All lengths are meters.
class FireEffects {
public:
    enum class Paint : u8 { White, Yellow, Orange, Red, SmokeDark, SmokeGrey, SmokeLight, Spray };
    static constexpr size_t kPaints = 8;
    static constexpr size_t kMaxParticles = 5000;

    explicit FireEffects(const std::array<voxel::MaterialId, kPaints>& paints) : m_paints(paints) {}

    // The shot itself: fire out of the back of the tube, a puff at its muzzle.
    void Launch(const DirectX::XMFLOAT3& muzzle, const DirectX::XMFLOAT3& tail, const DirectX::XMFLOAT3& direction);
    // One piece of a flying rocket's trail.
    void Trail(const DirectX::XMFLOAT3& nozzle, const DirectX::XMFLOAT3& direction);
    // `out`: away from what was hit. In water it throws up spray instead of dust.
    void Explosion(const DirectX::XMFLOAT3& center, const DirectX::XMFLOAT3& out, f32 radius, bool water);

    void Update(f64 deltaSeconds);

    // The boxes at this moment. What comes too close to the camera shrinks out of its way.
    void Gather(const DirectX::XMFLOAT3& camera, std::vector<RubbleInstance>& out) const;
    void GatherLights(std::vector<FlashLight>& out) const;

    [[nodiscard]] size_t ParticleCount() const { return m_particles.size(); }

private:
    enum class Kind : u8 { Fire, Smoke, Spark, Dust, Spray };
    struct Particle {
        DirectX::XMFLOAT3 position, velocity;
        DirectX::XMFLOAT4 rotation;
        f32 age, life; // seconds
        f32 size;      // voxels, at its largest
        f32 drag, lift;
        Kind kind;
        std::array<i16, 3> colorOrigin;
    };
    struct Flash {
        FlashLight light; // at its brightest
        f32 age, life;
    };
    f32 Random(f32 low, f32 high);
    DirectX::XMFLOAT3 RandomDirection();
    void Add(Kind kind, const DirectX::XMFLOAT3& position, const DirectX::XMFLOAT3& velocity, f32 life, f32 size, f32 drag, f32 lift);
    [[nodiscard]] static Paint PaintAt(Kind kind, f32 progress);

    std::array<voxel::MaterialId, kPaints> m_paints;
    std::vector<Particle> m_particles;
    std::vector<Flash> m_flashes;
    u32 m_random = 0x9E3779B9u;
};

} // namespace nova
