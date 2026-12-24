#include "Interop/StructureAnalyzer.h"

#include <algorithm>
#include <cmath>
#include <format>

#include "Core/Time.h"
#include "Voxel/Materials.h"
#include "Voxel/VoxelConstants.h"
#include "nova_ffi.h"

namespace nova::interop {
namespace {

constexpr u8 kClassAir = 0;
constexpr u8 kClassGround = 1;
constexpr u8 kClassUnknown = 255;

Error FfiError(NovaStatus status, const char* what) {
    return Error{std::format("{} failed: {}", what, nova_ffi_status_string(status))};
}

} // namespace

StructureClassTable StructureClassTable::FromMaterials(const voxel::MaterialRegistry& materials) {
    StructureClassTable table;
    table.materialClass.assign(65536, kClassGround);
    table.materialClass[voxel::kAirMaterial] = kClassAir;
    u32 nextClass = 2;
    const auto all = materials.All();
    for (size_t id = 1; id < all.size(); ++id) {
        const voxel::MaterialDesc& m = all[id];
        if (m.ground) {
            continue; // stays ground
        }
        // Materials that behave alike (the many colors of a model) share a class.
        const auto maxSpan = static_cast<u16>(std::clamp(std::floor(m.maxSpanVoxels), 0.0f, 65535.0f));
        const f32 strength = m.bearingStrengthKPa * 1000.0f;
        u32 existing = 2;
        while (existing < nextClass && (table.maxSpan[existing] != maxSpan || table.density[existing] != m.density ||
                                        table.strength[existing] != strength)) {
            ++existing;
        }
        if (existing < nextClass || nextClass >= kClassUnknown) {
            table.materialClass[id] = existing < nextClass ? static_cast<u8>(existing) : kClassGround;
            continue;
        }
        table.materialClass[id] = static_cast<u8>(nextClass);
        table.maxSpan[nextClass] = maxSpan;
        table.density[nextClass] = m.density;
        table.strength[nextClass] = strength;
        ++nextClass;
    }
    return table;
}

Result<std::unique_ptr<StructureAnalyzer>> StructureAnalyzer::Create() {
    NovaStructureAnalyzer* handle = nullptr;
    const NovaStatus status = nova_structure_create(&handle);
    if (status != NOVA_STATUS_OK) {
        return std::unexpected(FfiError(status, "nova_structure_create"));
    }
    return std::unique_ptr<StructureAnalyzer>(new StructureAnalyzer(handle));
}

StructureAnalyzer::~StructureAnalyzer() {
    nova_structure_destroy(m_handle);
}

std::vector<StructureBlockCache::Block> StructureBlockCache::Find(std::span<const std::pair<voxel::ChunkCoord, u64>> chunks) {
    std::vector<Block> found(chunks.size());
    const std::scoped_lock lock(m_mutex);
    ++m_look;
    for (size_t i = 0; i < chunks.size(); ++i) {
        const auto it = m_blocks.find(chunks[i].first);
        if (it != m_blocks.end() && it->second.version == chunks[i].second) {
            it->second.lastLook = m_look;
            found[i] = it->second.block;
        }
    }
    return found;
}

void StructureBlockCache::Store(std::span<const std::tuple<voxel::ChunkCoord, u64, Block>> blocks) {
    const std::scoped_lock lock(m_mutex);
    for (const auto& [coord, version, block] : blocks) {
        Entry& entry = m_blocks[coord];
        if (entry.version <= version) { // another look may have seen a newer one
            entry = {version, m_look, block};
        }
    }
    if (m_blocks.size() > kMaxBlocks) {
        std::erase_if(m_blocks, [&](const auto& entry) { return entry.second.lastLook < m_look; });
    }
}

void StructureBlockCache::Clear() {
    const std::scoped_lock lock(m_mutex);
    m_blocks.clear();
}

size_t StructureBlockCache::Size() const {
    const std::scoped_lock lock(m_mutex);
    return m_blocks.size();
}

Result<StructureResult> StructureAnalyzer::Analyze(const StructureSnapshot& snapshot, const StructureClassTable& classes,
                                                   const StructureSettings& settings,
                                                   std::span<const StructureDamage> damage, StructureBlockCache* cache) {
    StructureResult result;
    Stopwatch decodeClock;

    // 1. Chunks -> voxel classes: uniform chunks stay one byte, others become dense blocks.
    const size_t total = snapshot.chunks.size();
    std::vector<u8> uniform(total, kClassAir);
    std::vector<const u8*> data(total, nullptr);
    std::vector<std::pair<voxel::ChunkCoord, u64>> mixed; // chunks of several materials
    std::vector<size_t> places;                           // where they are in the region
    for (size_t i = 0; i < total; ++i) {
        uniform[i] = snapshot.unknown[i] ? kClassUnknown : kClassAir;
    }
    for (const auto& known : snapshot.versions) {
        const voxel::ChunkCoord& c = known.first;
        const size_t i = snapshot.Index(c.x - snapshot.minChunk.x, c.y - snapshot.minChunk.y, c.z - snapshot.minChunk.z);
        const voxel::Chunk* chunk = snapshot.chunks[i].get();
        if (!chunk) {
            continue; // air
        }
        if (chunk->IsUniform()) {
            uniform[i] = classes.materialClass[chunk->Get(0, 0, 0).material];
            continue;
        }
        mixed.push_back(known);
        places.push_back(i);
    }
    std::vector<StructureBlockCache::Block> blocks = cache ? cache->Find(mixed) : std::vector<StructureBlockCache::Block>(mixed.size());
    std::vector<std::tuple<voxel::ChunkCoord, u64, StructureBlockCache::Block>> decoded;
    std::vector<voxel::MaterialId> materials(static_cast<size_t>(voxel::kChunkVolume));
    for (size_t k = 0; k < mixed.size(); ++k) {
        if (!blocks[k]) {
            snapshot.chunks[places[k]]->DecodeMaterials(materials);
            auto block = std::make_shared<std::vector<u8>>(materials.size());
            for (size_t v = 0; v < materials.size(); ++v) {
                (*block)[v] = classes.materialClass[materials[v]];
            }
            blocks[k] = std::move(block);
            decoded.emplace_back(mixed[k].first, mixed[k].second, blocks[k]);
        }
        data[places[k]] = blocks[k]->data();
    }
    if (cache && !decoded.empty()) {
        cache->Store(decoded);
    }
    result.decodeMs = decodeClock.Elapsed() * 1000.0;

    // 2. Rust analysis.
    const voxel::VoxelCoord origin = voxel::ChunkOrigin(snapshot.minChunk);
    const NovaStructureRegion region{
        .origin = {origin.x, origin.y, origin.z},
        .blocks = {static_cast<u32>(snapshot.chunkCount[0]), static_cast<u32>(snapshot.chunkCount[1]),
                   static_cast<u32>(snapshot.chunkCount[2])},
        .block_edge = static_cast<u32>(voxel::kChunkEdge),
        .block_uniform = uniform.data(),
        .block_data = data.data(),
        .open_faces = snapshot.openFaces,
    };
    const NovaStructureSettings ffiSettings{
        .ground_y = settings.groundY,
        .max_cluster_voxels = settings.maxClusterVoxels,
        .max_structure_voxels = settings.maxStructureVoxels,
        .class_max_span = classes.maxSpan.data(),
        .class_density = settings.checkLoads ? classes.density.data() : nullptr,
        .class_strength = settings.checkLoads ? classes.strength.data() : nullptr,
        .voxel_size = voxel::kDefaultVoxelSize,
    };
    std::vector<NovaStructureDamage> ffiDamage;
    ffiDamage.reserve(damage.size());
    for (const StructureDamage& d : damage) {
        ffiDamage.push_back({{d.center[0], d.center[1], d.center[2]}, d.radius});
    }
    NovaStructureStats stats{};
    const NovaStatus status = nova_structure_analyze(m_handle, &region, &ffiSettings, ffiDamage.data(), ffiDamage.size(), &stats);
    if (status != NOVA_STATUS_OK) {
        return std::unexpected(FfiError(status, "nova_structure_analyze"));
    }
    result.seeds = stats.seeds;
    result.connectivityVoxels = stats.connectivity_voxels;
    result.structureVoxels = stats.structure_voxels;
    result.analyzeMs = static_cast<f64>(stats.microseconds) / 1000.0;

    // 3. Copy the clusters out.
    const size_t count = nova_structure_cluster_count(m_handle);
    result.clusters.reserve(count);
    std::vector<i32> xyz;
    for (size_t i = 0; i < count; ++i) {
        NovaStructureCluster c{};
        if (const NovaStatus s = nova_structure_cluster(m_handle, i, &c); s != NOVA_STATUS_OK) {
            return std::unexpected(FfiError(s, "nova_structure_cluster"));
        }
        xyz.resize(static_cast<size_t>(c.voxel_count) * 3);
        if (const NovaStatus s = nova_structure_cluster_voxels(m_handle, i, xyz.data(), xyz.size()); s != NOVA_STATUS_OK) {
            return std::unexpected(FfiError(s, "nova_structure_cluster_voxels"));
        }
        StructureCluster cluster;
        cluster.kind = static_cast<StructureCluster::Kind>(std::min<u32>(c.kind, 3));
        cluster.min = {c.min[0], c.min[1], c.min[2]};
        cluster.size = {static_cast<i32>(c.size[0]), static_cast<i32>(c.size[1]), static_cast<i32>(c.size[2])};
        cluster.voxels.resize(static_cast<size_t>(c.voxel_count));
        for (size_t v = 0; v < cluster.voxels.size(); ++v) {
            cluster.voxels[v] = {xyz[3 * v], xyz[3 * v + 1], xyz[3 * v + 2]};
        }
        result.clusters.push_back(std::move(cluster));
    }
    return result;
}

} // namespace nova::interop
