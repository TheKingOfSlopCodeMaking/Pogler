#include "Voxel/Materials.h"

#include <limits>

#include "Core/Assert.h"

namespace nova::voxel {

MaterialRegistry::MaterialRegistry() {
    m_materials.push_back({"air", {0.0f, 0.0f, 0.0f}, 0.0f, 1.2f, false, 0.0f});
}

MaterialRegistry MaterialRegistry::CreateDefault() {
    MaterialRegistry registry;
    // Colors are linear RGB approximations of the named surfaces.
    const MaterialDesc defaults[] = {
        // name       linear color         strength density  ground  max span (voxels; 40 = 1 m), bearing (kPa),
        //                                                          crush, shear (MPa), grip
        {"stone", {0.30f, 0.30f, 0.31f}, 0.70f, 2600.0f, true, 0.0f, 300.0f, 100.0f, 10.0f, 0.7f},
        {"dirt", {0.22f, 0.13f, 0.07f}, 0.25f, 1500.0f, true, 0.0f, 300.0f, 0.8f, 0.05f, 0.5f},
        {"grass", {0.12f, 0.30f, 0.06f}, 0.25f, 1300.0f, true, 0.0f, 300.0f, 0.8f, 0.05f, 0.4f},
        {"sand", {0.62f, 0.50f, 0.30f}, 0.15f, 1600.0f, true, 0.0f, 300.0f, 0.5f, 0.02f, 0.4f},
        {"snow", {0.85f, 0.88f, 0.92f}, 0.10f, 400.0f, true, 0.0f, 300.0f, 0.1f, 0.01f, 0.2f},
        {"wood", {0.36f, 0.20f, 0.09f}, 0.35f, 700.0f, false, 64.0f, 600.0f, 10.0f, 7.0f, 0.6f},   // 1.6 m
        {"brick", {0.45f, 0.13f, 0.08f}, 0.55f, 1900.0f, false, 40.0f, 300.0f, 10.0f, 0.3f, 0.7f}, // 1.0 m
        {"concrete", {0.50f, 0.50f, 0.48f}, 0.70f, 2400.0f, false, 80.0f, 800.0f, 30.0f, 4.0f, 0.8f}, // 2.0 m
        {"metal", {0.55f, 0.57f, 0.60f}, 0.92f, 7800.0f, false, 160.0f, 4000.0f, 250.0f, 145.0f, 0.5f},   // 4.0 m
        {"masonry", {0.34f, 0.33f, 0.31f}, 0.60f, 2300.0f, false, 48.0f, 400.0f, 8.0f, 0.5f, 0.7f}, // 1.2 m
    };
    for (const MaterialDesc& desc : defaults) {
        const auto id = registry.Register(desc);
        NOVA_VERIFY(id.has_value(), "default material registration cannot fail");
    }
    NOVA_ASSERT(registry.FindByName("masonry") == materials::Masonry);
    return registry;
}

std::span<const MaterialDesc> ModelBaseMaterials() {
    static const std::vector<MaterialDesc> kBases{
        // Outer and inner aluminium sheet, 2 mm together: 8 % of the cube, 270 MPa. (Thin-walled
        // things give way at 0.3 x yield stress x share^1.5: Gibson and Ashby.)
        {"bodywork", {0.5f, 0.5f, 0.5f}, 0.40f, 220.0f, false, 160.0f, 4000.0f, 1.87f, 12.5f, 0.4f},
        // Aluminium and carbon tubes and boxes: 18 %.
        {"chassis", {0.2f, 0.2f, 0.2f}, 0.70f, 500.0f, false, 160.0f, 4000.0f, 6.4f, 29.0f, 0.4f},
        // Laminated glass of 5 mm. It does not bend, it breaks.
        {"glass", {0.05f, 0.06f, 0.07f}, 0.15f, 500.0f, false, 80.0f, 1000.0f, 0.5f, 1.0f, 0.4f, true},
        // Engine, gearbox: hollow castings, half metal, half channels and air.
        {"machinery", {0.3f, 0.3f, 0.3f}, 0.80f, 2300.0f, false, 160.0f, 4000.0f, 14.0f, 60.0f, 0.4f},
        // A full tank and its lines.
        {"machinery_light", {0.15f, 0.15f, 0.16f}, 0.70f, 950.0f, false, 160.0f, 4000.0f, 2.0f, 12.0f, 0.4f},
        {"rubber", {0.02f, 0.02f, 0.02f}, 0.60f, 1100.0f, false, 80.0f, 1000.0f, 7.0f, 7.0f, 0.9f},
        {"upholstery", {0.1f, 0.1f, 0.1f}, 0.20f, 240.0f, false, 80.0f, 300.0f, 0.1f, 0.2f, 0.6f},
        // Steel profile of 3 mm (guard rails, lamp posts): 12 %, 250 MPa.
        {"sheetsteel", {0.5f, 0.5f, 0.5f}, 0.75f, 940.0f, false, 800.0f, 4000.0f, 3.1f, 17.0f, 0.5f},
        {"asphalt", {0.05f, 0.05f, 0.05f}, 0.45f, 2300.0f, false, 640.0f, 800.0f, 5.0f, 1.5f, 1.2f},
        // Prestressed concrete: 16 m from a pier. What lies or stands on it (above) must reach as far.
        {"bridge", {0.5f, 0.5f, 0.48f}, 0.75f, 2500.0f, false, 640.0f, 6000.0f, 45.0f, 6.0f, 0.8f},
    };
    return kBases;
}

Result<MaterialId> MaterialRegistry::Register(MaterialDesc desc) {
    if (desc.name.empty()) {
        return MakeError("material name must not be empty");
    }
    if (FindByName(desc.name)) {
        return MakeError("material '{}' is already registered", desc.name);
    }
    if (m_materials.size() > std::numeric_limits<MaterialId>::max()) {
        return MakeError("material table is full ({} entries)", m_materials.size());
    }
    const auto id = static_cast<MaterialId>(m_materials.size());
    m_materials.push_back(std::move(desc));
    return id;
}

const MaterialDesc* MaterialRegistry::Find(MaterialId id) const {
    return id < m_materials.size() ? &m_materials[id] : nullptr;
}

std::optional<MaterialId> MaterialRegistry::FindByName(std::string_view name) const {
    for (size_t i = 0; i < m_materials.size(); ++i) {
        if (m_materials[i].name == name) {
            return static_cast<MaterialId>(i);
        }
    }
    return std::nullopt;
}

} // namespace nova::voxel
