#include "Voxel/DemoScene.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <limits>

#include "Core/Assert.h"
#include "Voxel/Chunk.h"
#include "Voxel/Materials.h"

namespace nova::voxel {
namespace {

// "Leave the terrain as it is."
constexpr MaterialId kKeep = std::numeric_limits<MaterialId>::max();

// --- House: 2.6 m x 2.1 m footprint, 10 cm walls, 2.4 m walls + 10 cm concrete roof --------
constexpr i32 kHouseMinX = 48, kHouseMaxX = 152;
constexpr i32 kHouseMinZ = -52, kHouseMaxZ = 32;
constexpr i32 kSiteMargin = 6;     // terrain is cleared this far around the walls
constexpr i32 kFoundationDepth = 24;
constexpr i32 kClearHeight = 160;  // terrain above the floor is carved up to here
constexpr i32 kWall = 4;
constexpr i32 kWallHeight = 96;
constexpr i32 kRoofThickness = 4;
constexpr i32 kDoorMinX = 88, kDoorMaxX = 112, kDoorHeight = 84;
constexpr i32 kWindowBottom = 36, kWindowTop = 68;
constexpr i32 kRoofHoleX = 120, kRoofHoleZ = 0, kRoofHoleRadius = 18;

// --- Tower: hollow, 1.2 m across, 4.4 m above ground, sunk 20 cm into it ----------------------
constexpr i32 kTowerX = -120, kTowerZ = -100;
constexpr i32 kTowerOuter = 24, kTowerInner = 18;
constexpr i32 kTowerHeight = 176, kTowerSink = 8;

// --- Fence along z = 96 ------------------------------------------------------------------------
constexpr i32 kFenceZ = 96, kFenceMinX = -200, kFenceMaxX = 200;
constexpr i32 kFencePostSpacing = 32, kFenceHeight = 40;

// --- Water tank: open concrete box, 1.6 m x 1.6 m outside, 1.4 m tall, 10 cm walls --------------
constexpr i32 kTankMinX = 200, kTankMaxX = 264;
constexpr i32 kTankMinZ = -60, kTankMaxZ = 4;
constexpr i32 kTankWall = 4, kTankHeight = 56, kTankFloor = 4;
constexpr i32 kTankSiteMargin = 4, kTankClear = 96;

// --- Metal crates, 60 cm cubes ----------------------------------------------------------------
constexpr i32 kCrate = 24;
constexpr std::array<std::array<i32, 2>, 3> kCrateXZ = {{{-40, 140}, {-70, 150}, {-55, 120}}};

} // namespace

DemoStructures::DemoStructures(SurfaceHeightFunction surfaceHeight) : m_surfaceHeight(std::move(surfaceHeight)) {
    NOVA_VERIFY(static_cast<bool>(m_surfaceHeight), "DemoStructures needs a height function");

    m_houseFloor = m_surfaceHeight((kHouseMinX + kHouseMaxX) / 2, (kHouseMinZ + kHouseMaxZ) / 2);
    m_bounds.push_back({{kHouseMinX - kSiteMargin, m_houseFloor - kFoundationDepth, kHouseMinZ - kSiteMargin},
                        {kHouseMaxX + kSiteMargin, m_houseFloor + kClearHeight, kHouseMaxZ + kSiteMargin}});

    m_towerBase = m_surfaceHeight(kTowerX, kTowerZ);
    m_bounds.push_back({{kTowerX - kTowerOuter, m_towerBase - kTowerSink, kTowerZ - kTowerOuter},
                        {kTowerX + kTowerOuter, m_towerBase + kTowerHeight, kTowerZ + kTowerOuter}});

    m_tankBase = m_surfaceHeight((kTankMinX + kTankMaxX) / 2, (kTankMinZ + kTankMaxZ) / 2);
    m_bounds.push_back({{kTankMinX - kTankSiteMargin, m_tankBase - kTankFloor, kTankMinZ - kTankSiteMargin},
                        {kTankMaxX + kTankSiteMargin, m_tankBase + kTankClear, kTankMaxZ + kTankSiteMargin}});

    for (const auto& [cx, cz] : kCrateXZ) {
        const i32 base = m_surfaceHeight(cx + kCrate / 2, cz + kCrate / 2);
        m_crateBases.push_back(base);
        m_bounds.push_back({{cx, base, cz}, {cx + kCrate, base + kCrate, cz + kCrate}});
    }

    i32 fenceMin = std::numeric_limits<i32>::max();
    i32 fenceMax = std::numeric_limits<i32>::min();
    for (i32 x = kFenceMinX; x < kFenceMaxX; ++x) {
        const i32 ground = m_surfaceHeight(x, kFenceZ);
        fenceMin = std::min(fenceMin, ground);
        fenceMax = std::max(fenceMax, ground);
    }
    m_bounds.push_back({{kFenceMinX, fenceMin, kFenceZ - 1}, {kFenceMaxX, fenceMax + kFenceHeight, kFenceZ + 2}});
}

bool DemoStructures::Intersects(ChunkCoord coord) const {
    const VoxelCoord o = ChunkOrigin(coord);
    const Box chunk{o, {o.x + kChunkEdge, o.y + kChunkEdge, o.z + kChunkEdge}};
    return std::any_of(m_bounds.begin(), m_bounds.end(), [&](const Box& b) {
        return b.min.x < chunk.max.x && chunk.min.x < b.max.x && b.min.y < chunk.max.y && chunk.min.y < b.max.y &&
               b.min.z < chunk.max.z && chunk.min.z < b.max.z;
    });
}

MaterialId DemoStructures::HouseAt(i32 x, i32 y, i32 z, MaterialId /*terrain*/) const {
    const bool inSite = x >= kHouseMinX - kSiteMargin && x < kHouseMaxX + kSiteMargin &&
                        z >= kHouseMinZ - kSiteMargin && z < kHouseMaxZ + kSiteMargin;
    if (!inSite) {
        return kKeep;
    }
    const i32 f = m_houseFloor;
    const bool inFootprint = x >= kHouseMinX && x < kHouseMaxX && z >= kHouseMinZ && z < kHouseMaxZ;
    if (y < f) {
        // Stone foundation: the house stands on natural ground (see StructuralAnalysis).
        return inFootprint && y >= f - kFoundationDepth ? materials::Stone : kKeep;
    }
    if (y >= f + kClearHeight) {
        return kKeep;
    }
    if (!inFootprint) {
        return kAirMaterial; // dug-out site around the walls
    }

    const i32 h = y - f; // height above the floor
    if (h >= kWallHeight) {
        if (h >= kWallHeight + kRoofThickness) {
            return kAirMaterial;
        }
        const i32 dx = x - kRoofHoleX;
        const i32 dz = z - kRoofHoleZ;
        return dx * dx + dz * dz < kRoofHoleRadius * kRoofHoleRadius ? kAirMaterial : materials::Concrete;
    }

    const bool west = x < kHouseMinX + kWall;
    const bool east = x >= kHouseMaxX - kWall;
    const bool south = z < kHouseMinZ + kWall;
    const bool north = z >= kHouseMaxZ - kWall;
    if (!(west || east || south || north)) {
        return h == 0 ? materials::Concrete : kAirMaterial; // floor slab, empty interior
    }
    if (south && x >= kDoorMinX && x < kDoorMaxX && h < kDoorHeight) {
        return kAirMaterial;
    }
    const bool windowRows = h >= kWindowBottom && h < kWindowTop;
    if (windowRows && (west || east) && z >= -20 && z < 4) {
        return kAirMaterial;
    }
    if (windowRows && north && ((x >= 64 && x < 88) || (x >= 112 && x < 136))) {
        return kAirMaterial;
    }
    return materials::Brick;
}

MaterialId DemoStructures::TowerAt(i32 x, i32 y, i32 z) const {
    const i32 dx = x - kTowerX;
    const i32 dz = z - kTowerZ;
    const i32 d2 = dx * dx + dz * dz;
    const i32 top = m_towerBase + kTowerHeight;
    if (d2 >= kTowerOuter * kTowerOuter || y < m_towerBase - kTowerSink || y >= top) {
        return kKeep;
    }
    if (d2 < kTowerInner * kTowerInner) {
        return y >= m_towerBase ? kAirMaterial : kKeep; // hollow inside, natural floor
    }
    // Battlements: four 30 cm gaps in the top 12 voxels.
    if (y >= top - 12 && (std::abs(dx) < 6 || std::abs(dz) < 6)) {
        return kAirMaterial;
    }
    return materials::Masonry;
}

MaterialId DemoStructures::TankAt(i32 x, i32 y, i32 z) const {
    const bool inSite = x >= kTankMinX - kTankSiteMargin && x < kTankMaxX + kTankSiteMargin &&
                        z >= kTankMinZ - kTankSiteMargin && z < kTankMaxZ + kTankSiteMargin;
    if (!inSite || y < m_tankBase - kTankFloor || y >= m_tankBase + kTankClear) {
        return kKeep;
    }
    const bool inFootprint = x >= kTankMinX && x < kTankMaxX && z >= kTankMinZ && z < kTankMaxZ;
    if (y < m_tankBase) {
        return inFootprint ? materials::Concrete : kKeep; // floor slab, sunk into the ground
    }
    if (!inFootprint || y >= m_tankBase + kTankHeight) {
        return kAirMaterial; // cleared site around and above the tank
    }
    const bool wall = x < kTankMinX + kTankWall || x >= kTankMaxX - kTankWall || z < kTankMinZ + kTankWall ||
                      z >= kTankMaxZ - kTankWall;
    return wall ? materials::Concrete : kAirMaterial;
}

DemoStructures::Box DemoStructures::WaterTankInterior() const {
    return {{kTankMinX + kTankWall, m_tankBase, kTankMinZ + kTankWall},
            {kTankMaxX - kTankWall, m_tankBase + kTankHeight - 2, kTankMaxZ - kTankWall}};
}

MaterialId DemoStructures::CrateAt(i32 x, i32 y, i32 z) const {
    for (size_t i = 0; i < kCrateXZ.size(); ++i) {
        const auto [cx, cz] = kCrateXZ[i];
        const i32 base = m_crateBases[i];
        if (x >= cx && x < cx + kCrate && z >= cz && z < cz + kCrate && y >= base && y < base + kCrate) {
            return materials::Metal;
        }
    }
    return kKeep;
}

MaterialId DemoStructures::FenceAt(i32 x, i32 y, i32 z, i32 ground) const {
    const i32 above = y - ground;
    const bool post = FloorMod(x, kFencePostSpacing) < 3 && above >= 0 && above < kFenceHeight;
    const bool rail = z == kFenceZ && ((above >= 14 && above < 16) || (above >= 30 && above < 32));
    return post || rail ? materials::Wood : kKeep;
}

void DemoStructures::Stamp(ChunkCoord coord, std::span<MaterialId> materials) const {
    NOVA_VERIFY(materials.size() == static_cast<size_t>(kChunkVolume), "Stamp needs a full chunk");
    if (!Intersects(coord)) {
        return;
    }
    const VoxelCoord origin = ChunkOrigin(coord);
    for (i32 lz = 0; lz < kChunkEdge; ++lz) {
        const i32 z = origin.z + lz;
        for (i32 lx = 0; lx < kChunkEdge; ++lx) {
            const i32 x = origin.x + lx;
            const bool fenceColumn = x >= kFenceMinX && x < kFenceMaxX && z >= kFenceZ - 1 && z < kFenceZ + 2;
            const i32 fenceGround = fenceColumn ? m_surfaceHeight(x, kFenceZ) : 0;

            for (i32 ly = 0; ly < kChunkEdge; ++ly) {
                const i32 y = origin.y + ly;
                MaterialId& voxel = materials[Chunk::Index(lx, ly, lz)];
                MaterialId result = HouseAt(x, y, z, voxel);
                if (result == kKeep) result = TowerAt(x, y, z);
                if (result == kKeep) result = CrateAt(x, y, z);
                if (result == kKeep) result = TankAt(x, y, z);
                if (result == kKeep && fenceColumn) result = FenceAt(x, y, z, fenceGround);
                if (result != kKeep) {
                    voxel = result;
                }
            }
        }
    }
}

} // namespace nova::voxel
