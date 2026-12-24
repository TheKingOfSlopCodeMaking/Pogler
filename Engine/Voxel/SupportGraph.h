#pragma once

#include <array>
#include <functional>
#include <memory>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "Core/Types.h"
#include "Voxel/Chunk.h"
#include "Voxel/Connectivity.h"
#include "Voxel/Coordinates.h"
#include "Voxel/Materials.h"

namespace nova::voxel {

// What carries what, for the whole loaded world at once.
//
// The voxel-exact checks (interop::StructureAnalyzer) look at the surroundings of the damage and have to
// take what lies beyond for a support. That is wrong once a whole building has lost its ground floor, so
// this graph answers the large questions at the scale of chunks (0.8 m): its nodes are the parts of a
// chunk that hang together, its links the areas in which parts of neighbouring chunks touch. A part falls
// if
//  - no way leads from it to the ground (Loose),
//  - it reaches much farther sideways from its supports than its material can (Overreaching), or
//  - what holds it is far too thin for the weight that rests on it (Overloaded).
// The limits are generous: they are meant for what is wrong at the scale of meters.
//
// Parts and links are kept and only made again for chunks that changed. Not thread-safe, but any thread
// may use it; const functions may run at the same time.
class SupportGraph {
public:
    explicit SupportGraph(const MaterialRegistry& materials);

    struct Change {
        ChunkCoord coord;
        u64 version = 0;                    // VoxelWorld::Version
        std::shared_ptr<const Chunk> chunk; // null = air
    };
    void Update(std::span<const Change> changes);

    struct Settings {
        i32 groundY = 0; // what reaches below this voxel height stands
        // Whether a chunk without content is known to be air. One that is not loaded holds what touches it.
        std::function<bool(ChunkCoord)> isKnown;
        // Parts of these chunks never break, but need something under them like any other: more was asked of
        // them as they were made than their material should bear.
        const std::unordered_set<ChunkCoord, ChunkCoordHash>* strong = nullptr;
        f32 spanFactor = 2.0f;  // times the span of the material
        f32 loadFactor = 6.0f;  // times its strength, which is set for buildings of a few meters
    };

    struct PartRef {
        ChunkCoord chunk;
        u16 part = 0;
        bool crushed = false; // it is where the load was too much
        bool operator==(const PartRef&) const = default;
    };
    enum class Reason : u8 { Loose, Overreaching, Overloaded };
    // Parts that hang together and fall.
    struct Mass {
        std::vector<PartRef> parts;
        u64 voxels = 0;
        f64 kilograms = 0.0;
        Reason reason = Reason::Loose; // how it began; Loose only if nothing else is in it
    };
    struct Report {
        std::vector<Mass> masses; // largest first
        u32 chunks = 0, parts = 0, rounds = 0;
        f32 worstSpan = 0.0f; // of what stands, relative to the span of its material
        f32 worstLoad = 0.0f; // of what stands, relative to its strength
        f64 milliseconds = 0.0;
    };
    [[nodiscard]] Report FindFalling(const Settings& settings) const;

    // Divides a mass into blocks along chunk borders, each hanging together: about `voxelsPerBlock`
    // each and at most kMaxBlockChunks wide.
    static constexpr i32 kMaxBlockChunks = 6;
    [[nodiscard]] std::vector<std::vector<PartRef>> Divide(const Mass& mass, u64 voxelsPerBlock) const;

    // All voxels of some parts, chunk by chunk.
    [[nodiscard]] std::vector<VoxelCoord> VoxelsOf(std::vector<PartRef> parts) const;

    // A block as a grid of its own, and what remains of the chunks it is cut out of.
    struct TakenChunk {
        ChunkCoord coord;
        u64 version = 0;             // the chunk it was cut from
        std::shared_ptr<Chunk> rest; // null = air
    };
    struct Block {
        DetachedCluster grid;
        std::vector<TakenChunk> taken;
        // The feet of parts that gave way under their load, a grid per chunk: they are not in `grid`.
        // (Left whole they would go on carrying everything: a stack of rigid blocks stands forever.)
        std::vector<DetachedCluster> crushed;
    };
    [[nodiscard]] Block CutOut(std::span<const PartRef> parts) const;

    [[nodiscard]] size_t ChunkCount() const { return m_index.size(); }

private:
    struct Properties { // by material
        bool ground = false;
        f32 mass = 0.0f;     // kg per voxel
        f32 strength = 0.0f; // Pa
        f32 span = 0.0f;     // voxels
    };
    struct Part {
        u32 voxels = 0;
        f32 mass = 0.0f;
        f32 strength = 0.0f; // mean
        f32 span = 0.0f;     // mean
        bool ground = false; // natural ground in it: carries anything
        i8 lowest = 0;       // layer
    };
    struct Link {
        u16 from = 0, to = 0; // part here and in the next chunk
        u32 area = 0;         // voxels
    };
    struct Entry {
        ChunkCoord coord;
        u64 version = 0;
        std::shared_ptr<const Chunk> chunk;
        std::vector<Part> parts;
        bool full = false;                         // one part that fills the chunk; `faces` are empty then
        std::array<std::vector<u16>, 6> faces;     // part + 1 in each voxel of a face (0 = air); empty = air
        std::array<u32, 3> next{kNone, kNone, kNone}; // entry in +x, +y, +z
        std::array<std::vector<Link>, 3> links;       // to that one
    };
    static constexpr u32 kNone = 0xFFFFFFFFu;

    // Labels (part + 1) of the voxels in XZY order. The same chunk always gets the same ones.
    static u32 Label(const Chunk& chunk, std::vector<MaterialId>& materials, std::vector<u16>& labels);
    void FindParts(Entry& entry, std::vector<MaterialId>& materials, std::vector<u16>& labels) const;
    void Connect(u32 entry, u32 axis);
    [[nodiscard]] u32 Find(ChunkCoord c) const {
        const auto it = m_index.find(c);
        return it != m_index.end() ? it->second : kNone;
    }

    std::vector<Properties> m_materials;
    std::vector<Entry> m_entries;
    std::vector<u32> m_free;
    std::unordered_map<ChunkCoord, u32, ChunkCoordHash> m_index;
};

} // namespace nova::voxel
