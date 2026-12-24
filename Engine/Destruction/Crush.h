#pragma once

#include <DirectXMath.h>

#include <array>
#include <functional>
#include <memory>
#include <span>
#include <unordered_map>
#include <vector>

#include "Core/Types.h"
#include "Voxel/Chunk.h"
#include "Voxel/Connectivity.h"
#include "Voxel/Coordinates.h"
#include "Voxel/Materials.h"

namespace nova::voxel {
class VoxelWorld;
}

namespace nova::destruction {

// Which voxels of the world are solid, one bit each, kept per chunk until the chunk changes. For code
// that asks about millions of voxels around something fast.
class SolidBits {
public:
    // Makes [min, max] (voxels) ready. Chunks not used for a while are forgotten.
    void Prepare(const voxel::VoxelWorld& world, voxel::VoxelCoord min, voxel::VoxelCoord max);
    // Only within the prepared box.
    [[nodiscard]] bool Solid(i32 x, i32 y, i32 z) const {
        const Bits* b = At(x, y, z);
        return b && ((b->rows[Row(y, z)] >> (x & (voxel::kChunkEdge - 1))) & 1u) != 0;
    }
    [[nodiscard]] bool AnySolid(voxel::VoxelCoord min, voxel::VoxelCoord max) const;
    // Until the next Prepare after the world changed there as well.
    void Clear(voxel::VoxelCoord v);

private:
    struct Bits {
        std::array<u32, static_cast<size_t>(voxel::kChunkEdge) * voxel::kChunkEdge> rows{};
        u32 layers = 0; // bit y: something is solid at this height
        u64 version = 0;
        u64 used = 0;
        bool touched = false; // Clear()ed
    };
    static size_t Row(i32 y, i32 z) {
        return static_cast<size_t>((z & (voxel::kChunkEdge - 1)) + voxel::kChunkEdge * (y & (voxel::kChunkEdge - 1)));
    }
    [[nodiscard]] Bits* At(i32 x, i32 y, i32 z) const {
        const i32 cx = (x >> 5) - m_min.x, cy = (y >> 5) - m_min.y, cz = (z >> 5) - m_min.z;
        if (cx < 0 || cy < 0 || cz < 0 || cx >= m_size[0] || cy >= m_size[1] || cz >= m_size[2]) {
            return nullptr;
        }
        return m_window[static_cast<size_t>(cx + m_size[0] * (cz + m_size[2] * cy))];
    }

    std::unordered_map<voxel::ChunkCoord, std::unique_ptr<Bits>, voxel::ChunkCoordHash> m_chunks;
    std::vector<Bits*> m_window; // null = air
    voxel::ChunkCoord m_min{};
    std::array<i32, 3> m_size{};
    u64 m_pass = 0;
};

// Something made of voxels that gives way when it runs into the world: a car. Its voxels are thin sheets
// and tubes that take up only part of their cube, so they can be pressed together. Every cell has its
// own mass; pressed cells become denser, and no gram gets lost.
struct CrushBody {
    voxel::DetachedCluster grid; // `min` is not used
    std::vector<f32> mass;       // kg per cell
    std::vector<f32> crush;      // MPa at which the cell gives way

    CrushBody() = default;
    CrushBody(voxel::DetachedCluster&& voxels, const voxel::MaterialRegistry& materials);
    [[nodiscard]] f64 TotalMass() const;
};

// How it moves; world space, meters.
struct CrushMotion {
    DirectX::XMFLOAT3 position{}; // of the grid's corner
    DirectX::XMFLOAT4 rotation{0, 0, 0, 1};
    DirectX::XMFLOAT3 centerOfMass{};
    DirectX::XMFLOAT3 velocity{};
    DirectX::XMFLOAT3 angularVelocity{};
    f32 mass = 1.0f;
    DirectX::XMFLOAT3 inertia{1, 1, 1};
    DirectX::XMFLOAT4 inertiaFrame{0, 0, 0, 1}; // axes of inertia -> grid
};

// Collisions between a body and the world, from the strength of their materials.
//
// The body is moved along its path in steps of at most half a voxel. Where one of its voxels enters a
// solid voxel of the world, the two press on one another, and the weaker one gives way:
//     force = stress at which the weaker material yields x area,
//     energy taken from the motion = force x the way it is pressed in.
// The sum over all voxels in touch brakes the body (and turns it, if they are off its center). What its
// own voxels lose in room they push into those behind, which grow denser up to a limit and then pass the
// push on: the front of a car folds up. So how deep a crash goes, how hard it brakes and what breaks is
// not set anywhere: it follows from mass, speed and materials. When what is left of the motion cannot make
// any voxel yield, the body stops there.
//
// A wall can also break as a whole: if the body presses harder than the material around the pressed area can
// hold by its shear strength, that part breaks out and is carried along.
class CrushSolver {
public:
    explicit CrushSolver(const voxel::MaterialRegistry& materials);
    // Needed whenever new materials came into the world: it may run into them.
    void RefreshMaterials(const voxel::MaterialRegistry& materials);

    struct BrokenOut { // from the world
        std::vector<std::pair<voxel::VoxelCoord, voxel::MaterialId>> voxels;
        DirectX::XMFLOAT3 velocity{}; // m/s
    };
    struct Crumb { // of the body
        DirectX::XMFLOAT3 position{}; // world, meters
        DirectX::XMFLOAT3 velocity{};
        voxel::MaterialId material = voxel::kAirMaterial;
    };
    struct Result {
        bool touched = false;   // anything
        bool deformed = false;  // the body changed
        u32 cellsPressed = 0;
        f32 energy = 0.0f;      // J turned into deformation and friction
        f32 impulse = 0.0f;     // N s
        f32 deceleration = 0.0f; // m/s^2, mean over the step
        DirectX::XMFLOAT3 point{};   // where the force acted, on average
        DirectX::XMFLOAT3 travelled{}; // by the center of mass during the step, m
        BrokenOut broken;            // world voxels that are gone
        std::vector<Crumb> crumbs;   // that came off the body
    };
    // Moves the body for `dt` seconds. Changes the body and the velocities in `motion`; position and rotation
    // stay as they were (see Result::travelled). Gravity and wheels are not its business.
    Result Step(const voxel::VoxelWorld& world, CrushBody& body, CrushMotion& motion, f32 dt);

    // Something else hit the body at `point` (cells) towards `into`: presses cells in around it until the
    // energy (J) is used up. `motion` is only read, for where the crumbs are.
    Result Dent(CrushBody& body, const std::array<f32, 3>& point, const std::array<f32, 3>& into, f32 joules, const CrushMotion& motion);

    // Coefficient of friction of a material.
    [[nodiscard]] f32 Friction(voxel::MaterialId material) const { return material < m_materials.size() ? m_materials[material].friction : 0.6f; }

    // The body's voxels changed from outside.
    void Refresh() { m_skinDirty = true; }

private:
    struct Material {
        f32 crush = 10.0f, shear = 2.0f, friction = 0.6f, density = 1000.0f;
        bool brittle = false;
    };
    struct Contact {
        u32 cell = 0;
        voxel::VoxelCoord voxel{};
        voxel::MaterialId material = 0;
        f32 stress = 0.0f; // MPa
        bool worldYields = false;
        bool pressed = false;
        DirectX::XMFLOAT3 arm{}; // from the center of mass, world
    };
    void FindSkin(const CrushBody& body);
    [[nodiscard]] f32 Resistance(const CrushBody& body, u32 cell, i32 axis, i32 sign) const;
    void Press(CrushBody& body, u32 cell, i32 axis, i32 sign, Result& result, std::vector<u32>& exposed, std::vector<u32>& loose) const;
    bool BreakOut(const std::function<voxel::MaterialId(const voxel::VoxelCoord&)>& materialAt, std::span<const Contact> contacts, const std::array<f32, 3>& push, f32 force, Result& result);

    std::vector<Material> m_materials;
    SolidBits m_solid;
    struct Block { // of 8^3 cells, as far as its skin reaches
        std::array<i32, 3> low{}, high{};
        std::vector<u32> cells; // with a free side
    };
    u32 AddSkin(const CrushBody& body, u32 cell);
    std::vector<Block> m_blocks;
    std::array<i32, 3> m_blockCount{};
    std::vector<u8> m_isSkin;
    bool m_skinDirty = true;
};

} // namespace nova::destruction
