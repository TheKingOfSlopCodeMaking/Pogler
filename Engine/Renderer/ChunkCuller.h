#pragma once

#include <DirectXMath.h>

#include <array>
#include <filesystem>
#include <memory>
#include <utility>
#include <vector>

#include "Core/Error.h"
#include "Core/Types.h"
#include "Renderer/DX12/D3D12Common.h"

namespace nova {

namespace dx12 {
class UploadRing;
}

// Chooses on the GPU which meshes are drawn, in two steps around the depth prepass, so that what is
// hidden behind other things costs nothing (see ChunkCull.hlsl):
//
//   RecordFirst()   lists the meshes that were visible in the last frame -> draw First() to depth
//   RecordSecond()  tests every mesh against that depth                  -> draw Rest() to depth,
//                                                                           then All() in the main pass
class ChunkCuller {
public:
    static constexpr u32 kCommandBytes = 104; // ChunkRenderer::DrawCommand
    static constexpr u32 kMaxCommandsPerMesh = 3;

    struct Input {
        D3D12_GPU_VIRTUAL_ADDRESS meshes = 0;  // MeshRecord per mesh
        D3D12_GPU_VIRTUAL_ADDRESS objects = 0; // ObjectGpu per object
        u32 meshCount = 0;
        DirectX::XMFLOAT4X4 viewProjection{}; // camera-relative, not transposed
        u32 width = 0;
        u32 height = 0;
        u32 frameSlot = 0; // of the frames in flight; the GPU is done with the last use of it
        u64 releaseFence = 0;
        u64 completedFence = 0;
    };
    struct List {
        ID3D12Resource* commands = nullptr;
        ID3D12Resource* counts = nullptr;
        u64 countOffset = 0;
        u32 maxCommands = 0;
    };
    struct Stats { // a few frames old
        u32 drawn = 0;
        u32 hidden = 0;
        u32 outside = 0;
        u32 triangles = 0;
    };

    static Result<std::unique_ptr<ChunkCuller>> Create(ID3D12Device* device, const std::filesystem::path& shaderDirectory);

    // Returns false if there is no memory for it; nothing can be drawn this frame then.
    [[nodiscard]] bool RecordFirst(ID3D12GraphicsCommandList* cmd, dx12::UploadRing& ring, const Input& input);
    // `depthSrv`: the depth buffer after First(), readable by compute shaders.
    void RecordSecond(ID3D12GraphicsCommandList* cmd, D3D12_GPU_DESCRIPTOR_HANDLE depthSrv);

    [[nodiscard]] List First() const { return {m_first.Get(), m_counts.Get(), 0, m_maxCommands}; }
    [[nodiscard]] List All() const { return {m_all.Get(), m_counts.Get(), 4, m_maxCommands}; }
    [[nodiscard]] List Rest() const { return {m_rest.Get(), m_counts.Get(), 8, m_maxCommands}; }
    [[nodiscard]] const Stats& LastStats() const { return m_stats; }

private:
    static constexpr u32 kFrames = 3; // at least the frames in flight
    static constexpr u32 kCountWords = 8;
    static constexpr u32 kMaxLevels = 14;

    ChunkCuller() = default;
    Result<void> Reserve(const Input& input);
    void Bind(ID3D12GraphicsCommandList* cmd, ID3D12Resource* commandsA, ID3D12Resource* commandsB);

    ID3D12Device* m_device = nullptr;
    dx12::ComPtr<ID3D12RootSignature> m_rootSignature;
    dx12::ComPtr<ID3D12PipelineState> m_firstPipeline;
    dx12::ComPtr<ID3D12PipelineState> m_secondPipeline;
    dx12::ComPtr<ID3D12PipelineState> m_pyramidPipeline;
    dx12::ComPtr<ID3D12Resource> m_first, m_all, m_rest; // commands
    dx12::ComPtr<ID3D12Resource> m_counts;
    dx12::ComPtr<ID3D12Resource> m_visible;
    dx12::ComPtr<ID3D12Resource> m_pyramid;
    dx12::ComPtr<ID3D12Resource> m_readback;
    std::array<bool, kFrames> m_written{};
    u32 m_meshCapacity = 0;
    u32 m_maxCommands = 0;
    u32 m_width = 0, m_height = 0;
    std::array<std::array<u32, 4>, kMaxLevels> m_levels{}; // offset, width, height
    u32 m_levelCount = 0;
    std::vector<std::pair<u64, dx12::ComPtr<ID3D12Resource>>> m_retired; // outgrown, by fence
    D3D12_GPU_VIRTUAL_ADDRESS m_constants = 0; // of this frame
    Input m_input;
    Stats m_stats;
};

} // namespace nova
