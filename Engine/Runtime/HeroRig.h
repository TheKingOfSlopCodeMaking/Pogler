#pragma once

#include <DirectXMath.h>

#include <array>
#include <filesystem>
#include <memory>

#include "Core/Error.h"
#include "Core/Types.h"
#include "Renderer/ObjectTransform.h"
#include "Voxel/Materials.h"

namespace nova {

class Renderer;

// What the character's body is doing; HeroPose turns it into joint angles.
struct HeroAction {
    enum class Kind : u8 { Ground, Air, Swim, Climb, Sit };
    Kind kind = Kind::Ground;
    f32 speed = 0.0f;       // m/s along the ground (or in the water)
    f32 stride = 0.0f;      // radians, grows by 2 pi per two steps (shrinks when it walks backwards)
    f32 moveYaw = 0.0f;     // where the legs go relative to the body, at most a quarter turn
    f32 time = 0.0f;        // seconds, for breathing
    f32 swing = -1.0f;      // seconds since the hammer started, < 0 = not swinging
    f32 lookPitch = 0.0f;   // radians, up positive
    f32 lookYaw = 0.0f;     // relative to the body
    bool launcher = false;  // the rocket launcher instead of the hammer
    f32 sinceShot = 1.0e6f; // seconds
};

inline constexpr f32 kHammerSwingSeconds = 0.52f;
inline constexpr f32 kHammerStrikeSeconds = 0.25f; // when it lands

// Joint angles in radians. Swings go forward, bends are positive.
struct HeroPose {
    struct Leg { f32 swing = 0, knee = 0, out = 0; };
    struct Arm { f32 swing = 0, elbow = 0, out = 0; };
    std::array<Leg, 2> legs;  // left, right
    std::array<Arm, 2> arms;
    f32 lean = 0;   // of the torso, forward
    f32 twist = 0;  // of the torso, right shoulder back = positive
    f32 headPitch = 0, headYaw = 0;
    f32 grip = 0;   // the hammer's head to the outside
    f32 belt = 0;   // 0 = the hammer is in the hand, 1 = on the belt
    f32 hipYaw = 0; // of the legs
    f32 aim = 0;    // 0 = the launcher is on the back, 1 = on the shoulder, held by both hands
    f32 aimPitch = 0, aimYaw = 0; // of the launcher, relative to the body
    f32 recoil = 0; // voxels
    f32 reach = 0;  // the left hand: 0 = at its grip, 1 = pushes the next rocket in
    f32 hipHeight = 0; // meters above the soles, so that the lower foot is on the ground
};
[[nodiscard]] HeroPose PoseFor(const HeroAction& action);
[[nodiscard]] HeroPose Blend(const HeroPose& a, const HeroPose& b, f32 t);

inline constexpr f32 kHeroHipHeight = 35.0f * 0.025f; // standing straight

// The body: voxel parts (Models/hero.rhai) hung on a skeleton, each a render object of its own.
class HeroRig {
public:
    static constexpr size_t kParts = 11;

    static Result<std::unique_ptr<HeroRig>> Create(const std::filesystem::path& model, voxel::MaterialRegistry& materials,
                                                   Renderer& renderer, RenderObjectId firstId);
    ~HeroRig();
    HeroRig(const HeroRig&) = delete;
    HeroRig& operator=(const HeroRig&) = delete;

    // `hips`: world position of the hips (meters), `orientation`: of the whole body (0 = facing +z).
    void Show(const DirectX::XMFLOAT3& hips, const DirectX::XMFLOAT4& orientation, const HeroPose& pose);
    void Hide();

    // Where the parts are (position of the corner of each part's grid), without rendering; for tests.
    [[nodiscard]] static std::array<ObjectTransform, kParts> Place(const DirectX::XMFLOAT3& hips, const DirectX::XMFLOAT4& orientation,
                                                                   const HeroPose& pose);
    // Where the rocket launcher is (Models/rocket_launcher.rhai), on the shoulder or on the back.
    [[nodiscard]] static ObjectTransform PlaceLauncher(const DirectX::XMFLOAT3& hips, const DirectX::XMFLOAT4& orientation,
                                                       const HeroPose& pose);

private:
    HeroRig(Renderer& renderer, RenderObjectId firstId) : m_renderer(renderer), m_firstId(firstId) {}
    Renderer& m_renderer;
    RenderObjectId m_firstId;
};

} // namespace nova
