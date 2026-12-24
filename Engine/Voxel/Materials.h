#pragma once

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "Core/Error.h"
#include "Core/Types.h"
#include "Voxel/Voxel.h"

namespace nova::voxel {

// Linear-space RGB (not sRGB): what the shader multiplies with light.
struct LinearColor {
    f32 r = 0.0f;
    f32 g = 0.0f;
    f32 b = 0.0f;
    bool operator==(const LinearColor&) const = default;
};

struct MaterialDesc {
    std::string name;
    LinearColor baseColor;
    // Resistance to destruction in [0, 1]: a voxel is removed only where the destructive
    // power reaching it exceeds its strength (see DestructionSystem). 0 = no resistance.
    f32 strength = 0.5f;
    // kg/m^3; gives debris its mass and center of mass.
    f32 density = 1500.0f;
    // Natural ground (rock, soil): carries any load; structures standing on it are supported.
    bool ground = false;
    // Structural materials: how far (in voxels) the material can reach horizontally from the
    // nearest vertical support before it breaks off (cantilever / span limit).
    f32 maxSpanVoxels = 40.0f;
    // Structural materials: stress (kPa) at which the material breaks under the weight above it.
    // Far below the real values, so that structures of a few meters react to damage like
    // buildings do. 0 = carries anything.
    f32 bearingStrengthKPa = 300.0f;
    // Real values, for crashes (destruction::CrushSolver): the stress (MPa) at which the material gives
    // way for good when it is pressed together, and when it is torn off sideways; and the grip of a tyre.
    f32 crushMPa = 10.0f;
    f32 shearMPa = 2.0f;
    f32 friction = 0.7f;
    bool brittle = false; // breaks to pieces instead of folding up
    // Looks. Light given off, as a multiple of the color; it lights up the surroundings.
    f32 emissive = 0.0f;
    // Mirror-like reflection, 0 (matte) to 1.
    f32 gloss = 0.0f;
    // Random brightness variation from voxel to voxel.
    f32 grain = 0.12f;
};

// IDs of the materials created by MaterialRegistry::CreateDefault(), in registration order.
namespace materials {
inline constexpr MaterialId Stone = 1;
inline constexpr MaterialId Dirt = 2;
inline constexpr MaterialId Grass = 3;
inline constexpr MaterialId Sand = 4;
inline constexpr MaterialId Snow = 5;
inline constexpr MaterialId Wood = 6;
inline constexpr MaterialId Brick = 7;
inline constexpr MaterialId Concrete = 8;
inline constexpr MaterialId Metal = 9;
inline constexpr MaterialId Masonry = 10; // cut stone blocks: a building material, unlike Stone
} // namespace materials

// Further materials for the parts of models to be based on. They have no ids of their own (those of
// saved worlds depend on how many there are); a model's color takes over their properties.
// Several are thin sheets or hollow castings that fill only part of their 2.5 cm cube: their density
// is that of the filled cube, and their crush strength follows from the share that is metal
// (Gibson and Ashby: 0.3 x yield strength x share^1.5).
[[nodiscard]] std::span<const MaterialDesc> ModelBaseMaterials();

// Maps MaterialId -> material properties. ID 0 is always "air".
// The renderer uploads the table to the GPU; later phases add physical properties
// (strength for destruction, density and friction for physics) as those systems need them.
class MaterialRegistry {
public:
    MaterialRegistry();

    static MaterialRegistry CreateDefault();

    Result<MaterialId> Register(MaterialDesc desc);

    [[nodiscard]] const MaterialDesc* Find(MaterialId id) const;
    [[nodiscard]] std::optional<MaterialId> FindByName(std::string_view name) const;
    [[nodiscard]] size_t Count() const { return m_materials.size(); }
    [[nodiscard]] std::span<const MaterialDesc> All() const { return m_materials; }
    // Editable access (the editor's material panel). Ids stay the same; the caller re-sends the
    // table to the renderer and rebuilds anything derived from it.
    [[nodiscard]] std::span<MaterialDesc> AllMutable() { return m_materials; }

private:
    std::vector<MaterialDesc> m_materials;
};

} // namespace nova::voxel
