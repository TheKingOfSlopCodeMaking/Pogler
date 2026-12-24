#pragma once

#include <DirectXMath.h>

#include <array>
#include <filesystem>
#include <memory>
#include <unordered_map>
#include <vector>

#include "Core/Error.h"
#include "Core/Types.h"
#include "Renderer/DX12/D3D12Common.h"
#include "Voxel/Coordinates.h"
#include "Voxel/LightCells.h"

namespace nova {

namespace dx12 {
class DescriptorHeap;
class UploadRing;
}

struct LightVolumeView {
    DirectX::XMFLOAT3 cameraPosition{};
    DirectX::XMFLOAT3 center{}; // of the volume
    DirectX::XMFLOAT3 sunDirection{}; // light travel, normalized
    f32 sunIntensity = 0.0f;
    DirectX::XMFLOAT3 sunColor{1.0f, 1.0f, 1.0f};
    DirectX::XMFLOAT3 horizon{};
    DirectX::XMFLOAT3 zenith{};
};

// Indirect light: glowing materials and sunlit surfaces light up their surroundings, the sky only
// reaches where it can be seen, and light bounces on.
//
// A window of blocks of 8^3 cells, usually around the camera, is kept on the GPU: color + coverage
// and emission of what is there, and the light in the air next to it. There are two volumes: a fine
// one (a block is a chunk, cells of 10 cm, 25.6 x 12.8 x 25.6 m) and a coarse one that takes over
// where it ends (a block is 4^3 chunks, cells of 40 cm, 102 x 26 x 102 m). Addressing is toroidal: a chunk always lands in slot (coordinate mod window), so moving only
// replaces the slots that enter. Every frame, compute shaders trace a few rays from the cells of
// some chunks and average them over time. Works without ray tracing hardware.
//
// Moving debris is lit by the volume but does not block or give off light in it.
class LightVolume {
public:
    struct Desc {
        std::array<i32, 3> blocks{32, 16, 32}; // powers of two; must match Lighting.hlsli
        i32 blockChunks = 1;                   // chunks per block and axis: 1 or voxel::kCoarseLightChunks
        u32 tracedPerFrame = 144;              // blocks
        u32 tracedAdapting = 256;              // for a moment after something changed; at most 512
        u32 tracedSettled = 48;                // of those, blocks that only need refreshing
        i32 nearBlocks = 6;                    // a change forgets old light quickly this far around it
    };
    static constexpr Desc kFine{};
    static constexpr Desc kCoarse{.blocks = {32, 8, 32}, .blockChunks = voxel::kCoarseLightChunks, .tracedPerFrame = 32, .tracedAdapting = 48, .tracedSettled = 16, .nearBlocks = 2};

    // nullptr (without an error) if the GPU cannot do it (typed UAV loads).
    static Result<std::unique_ptr<LightVolume>> Create(ID3D12Device* device, dx12::DescriptorHeap& heap,
                                                       const std::filesystem::path& shaderDirectory, const Desc& desc);

    void SetChunk(voxel::ChunkCoord coord, std::shared_ptr<const voxel::ChunkLightCells> cells); // nullptr = air
    // Uploads changed chunks and traces. Binds its own root signature and pipelines; the shader
    // heap must be set. Afterwards the light textures can be read by pixel shaders.
    void Record(ID3D12GraphicsCommandList* cmd, dx12::UploadRing& ring, const LightVolumeView& view, u32 frameIndex);

    // Table of two SRVs: light, direction.
    [[nodiscard]] D3D12_GPU_DESCRIPTOR_HANDLE LightTable() const { return m_lightTable; }
    // First texel of the camera's cell and the window relative to the camera, for the shader:
    // texel = position / cell size + offset (modulo the size).
    [[nodiscard]] DirectX::XMFLOAT3 CameraTexel() const { return m_cameraTexel; }
    [[nodiscard]] DirectX::XMFLOAT3 WindowMin() const { return m_windowMin; } // camera-relative, meters
    [[nodiscard]] u32 ActiveSlots() const { return static_cast<u32>(m_active.size()); }

private:
    static constexpr u32 kUploadsPerFrame = 384;
    static constexpr u32 kMaxTraced = 512;
    static constexpr u16 kSettledVisits = 100;       // traces after which a slot counts as settled
    static constexpr u32 kRays = 6;
    static constexpr u32 kMaxLamps = 512; // at most the cells of a block (one thread weighs one lamp)
    static constexpr u32 kAdaptFrames = 90;
    // Visits averaged at most: normally, right next to a change, elsewhere while something changes,
    // and when all the light changes (sun, sky, a lamp).
    static constexpr u32 kHistory = 160, kHistoryNear = 40, kHistoryChanging = 96, kHistoryAll = 32;

    struct Lamp { // matches LightVolume.hlsl
        DirectX::XMFLOAT3 center;
        u32 emission;
        DirectX::XMFLOAT3 halfSize;
        f32 padding = 0.0f;
        DirectX::XMFLOAT3 area;
        f32 padding2 = 0.0f;
    };
    struct Glow { // of one block: as several lamps, and as one for when it is far away
        std::vector<voxel::GlowBlock> fine;
        voxel::GlowBlock whole;
    };

    struct Slot {
        voxel::ChunkCoord coord{INT32_MAX, 0, 0}; // chunk the GPU has here
        bool dirty = true;
        bool filled = false; // has any solid cell
        u16 visits = 0;      // traces since it was uploaded or something changed
        u32 tracedFrame = UINT32_MAX;
        u32 adaptUntil = 0;  // frame; something close by changed
    };

    LightVolume() = default;
    void SetBlock(voxel::ChunkCoord coord, std::shared_ptr<const voxel::ChunkLightCells> cells); // nullptr = air
    void CollectLamps(); // of the window and a little around it
    [[nodiscard]] u32 SlotIndex(i32 x, i32 y, i32 z) const { return static_cast<u32>(x + m_desc.blocks[0] * (z + m_desc.blocks[2] * y)); }
    [[nodiscard]] std::array<i32, 3> SlotPosition(u32 index) const {
        const i32 i = static_cast<i32>(index);
        return {i % m_desc.blocks[0], i / (m_desc.blocks[0] * m_desc.blocks[2]), i / m_desc.blocks[0] % m_desc.blocks[2]};
    }

    Desc m_desc;

    dx12::ComPtr<ID3D12RootSignature> m_rootSignature;
    dx12::ComPtr<ID3D12PipelineState> m_uploadPipeline;
    dx12::ComPtr<ID3D12PipelineState> m_tracePipeline;
    std::array<dx12::ComPtr<ID3D12Resource>, 4> m_textures; // albedo, emission, light, direction
    D3D12_GPU_DESCRIPTOR_HANDLE m_sceneTable{};
    D3D12_GPU_DESCRIPTOR_HANDLE m_outputTable{};
    D3D12_GPU_DESCRIPTOR_HANDLE m_lightTable{};

    std::unordered_map<voxel::ChunkCoord, std::shared_ptr<const voxel::ChunkLightCells>, voxel::ChunkCoordHash> m_cells;
    std::vector<Slot> m_slots;
    std::vector<u32> m_dirtySlots; // uploaded this frame
    std::vector<u32> m_waiting;    // all that are to be uploaded
    bool m_findWaiting = true;     // the window moved
    std::vector<u32> m_active; // packed slots worth tracing
    std::unordered_map<voxel::ChunkCoord, Glow, voxel::ChunkCoordHash> m_glow;
    std::vector<Lamp> m_lamps;
    bool m_lampsChanged = true;
    u32 m_lampsFrame = 0; // when they were collected
    voxel::ChunkCoord m_window{INT32_MAX, 0, 0}; // first block of the window
    u32 m_frame = 0;
    u32 m_changedUntil = 0; // frame; something in the window changed
    size_t m_nextTrace = 0;
    size_t m_nextYoung = 0; // the same, going through the slots that have not settled yet
    u32 m_adaptFrames = 0; // after the light itself changed: forget faster everywhere
    LightVolumeView m_lastView;
    DirectX::XMFLOAT3 m_cameraTexel{};
    DirectX::XMFLOAT3 m_windowMin{};
};

} // namespace nova
