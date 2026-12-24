#pragma once

#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <vector>

#include "Runtime/Car.h"
#include "Runtime/Multiplayer.h"
#include "Runtime/RocketLauncher.h"

namespace nova {

class Renderer;

// The states of one player as they came in, played back a moment later so that it moves smoothly
// although they come only some times a second, and not evenly.
class StateBuffer {
public:
    static constexpr f64 kDelaySeconds = 0.12;

    void Add(f64 now, const PlayerState& state);
    // What to show at `now`; nothing before the first one came.
    [[nodiscard]] std::optional<PlayerState> At(f64 now) const;

private:
    struct Timed {
        f64 at = 0.0;
        PlayerState state;
    };
    std::vector<Timed> m_states; // oldest first
};
[[nodiscard]] PlayerState Between(const PlayerState& a, const PlayerState& b, f32 t);

// Shows the other players: body, launcher with its rockets and fire, car. They only look like it: what they
// break arrives as Blow.
class RemotePlayers {
public:
    struct Models {
        std::filesystem::path hero;
        std::filesystem::path launcher; // may be empty
        std::shared_ptr<const CarKit> car; // may be null
    };
    RemotePlayers(Renderer& renderer, voxel::MaterialRegistry& materials, Models models)
        : m_renderer(renderer), m_materials(materials), m_models(std::move(models)) {}
    ~RemotePlayers();
    RemotePlayers(const RemotePlayers&) = delete;
    RemotePlayers& operator=(const RemotePlayers&) = delete;

    void SetState(PlayerId id, const PlayerState& state);
    void Fire(PlayerId id, const RocketShot& shot);
    void Remove(PlayerId id);
    void Clear();

    void Update(f64 deltaSeconds, const RocketFlight::FirstHit& firstHit, const RocketFlight::WaterSurface& surface);
    // Appends their fire and smoke.
    void Show(const DirectX::XMFLOAT3& camera, std::vector<RubbleInstance>& particles);
    void GatherLights(std::vector<FlashLight>& out) const;

    struct Head {
        PlayerId id = 0;
        DirectX::XMFLOAT3 at{}; // a little above it, meters
    };
    [[nodiscard]] std::vector<Head> Heads() const;

private:
    struct Body {
        StateBuffer states;
        std::optional<PlayerState> shown;
        std::unique_ptr<HeroRig> rig;
        std::unique_ptr<RocketLauncher> launcher;
        HeroPose pose;
        bool hasCar = false; // its meshes are there
    };
    Body* Find(PlayerId id); // makes one; null if its models cannot be loaded
    void ShowCar(PlayerId id, Body& body);

    Renderer& m_renderer;
    voxel::MaterialRegistry& m_materials;
    Models m_models;
    std::map<PlayerId, Body> m_bodies;
    f64 m_now = 0.0;
    f64 m_lastDelta = 0.0;
};

} // namespace nova
