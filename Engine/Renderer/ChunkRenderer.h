#pragma once

#include <algorithm>
#include <DirectXMath.h>

#include <deque>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

#include "Core/Error.h"
#include "Core/Types.h"
#include "Graphics/Frustum.h"
#include "Renderer/ChunkCuller.h"
#include "Renderer/DX12/D3D12Common.h"
#include "Renderer/DX12/GpuArray.h"
#include "Renderer/GpuMeshPool.h"
#include "Renderer/ObjectTransform.h"
#include "Renderer/RubbleInstance.h"
#include "Voxel/ChunkMesher.h"
#include "Voxel/Coordinates.h"
#include "Voxel/Materials.h"

namespace nova {

namespace dx12 {
class DescriptorHeap;
class UploadRing;
}
class RayTracingScene;

struct ChunkRenderStats {
    u32 chunksResident = 0; // meshes on the GPU
    u32 chunksDrawn = 0;
    u32 chunksCulled = 0; // outside the view
    u32 chunksHidden = 0; // behind other things
    u64 trianglesDrawn = 0;
    u64 meshBytes = 0;         // chunk vertex data on the GPU
    u64 meshBytesReserved = 0; // mesh pool pages (VRAM actually committed)
    u32 pendingUploads = 0;
    u64 bytesUploadedThisFrame = 0;
    u32 shadowChunksDrawn = 0;
};

// Which pass Record() draws.
enum class ChunkPass : u8 {
    Main,         // shaded, depth test GREATER_EQUAL against the prepass depth, no depth writes
    DepthPrepass, // depth only, from the camera (for SSAO and zero overdraw in the main pass): what
                  // was visible in the last frame
    DepthRest,    // the same for what has come into view since
    Shadow,       // depth only, from the sun, into the shadow map
};

// Per-frame inputs for drawing chunks.
struct ChunkDrawContext {
    DirectX::XMFLOAT4X4 viewProjectionCameraRelative{}; // row-vector, not transposed
    DirectX::XMFLOAT3 cameraPosition{};
    DirectX::XMFLOAT3 sunDirection{};
    DirectX::XMFLOAT3 skyColor{};
    DirectX::XMFLOAT3 zenithColor{};
    f32 fogDensity = 0.0f;
    f32 timeSeconds = 0.0f;
    f32 sunIntensity = 1.0f; // HDR sun brightness
    DirectX::XMFLOAT3 sunColor{1.0f, 1.0f, 1.0f};
    // Sun shadows: camera-relative light view-projection (row-vector, not transposed), the shadow
    // map's SRV in the shader-visible heap, and one texel in shadow-map UV units.
    DirectX::XMFLOAT4X4 shadowViewProjection{};
    D3D12_GPU_DESCRIPTOR_HANDLE shadowMapSrv{};
    f32 shadowTexelSize = 0.0f;
    // Screen-space ambient occlusion (R8, screen resolution) for the main pass.
    D3D12_GPU_DESCRIPTOR_HANDLE ssaoSrv{};
    D3D12_GPU_DESCRIPTOR_HANDLE depthSrv{}; // of the prepass, for the main pass
    u32 width = 1, height = 1;              // of the picture
    // Top-level acceleration structure: when set, the main pass traces sun shadow rays (DXR)
    // instead of sampling the shadow map.
    D3D12_GPU_VIRTUAL_ADDRESS rayTracingScene = 0;       // the world
    D3D12_GPU_VIRTUAL_ADDRESS rayTracingMovingScene = 0; // debris, boat, character
    DirectX::XMFLOAT3 cameraFromAnchor{};                // both scenes are placed relative to an anchor
    // Indirect light (see LightVolume): two SRVs, always bound; used if `indirectLight` is set.
    D3D12_GPU_DESCRIPTOR_HANDLE lightTable{};
    bool indirectLight = false;
    DirectX::XMFLOAT3 cameraTexel{};
    DirectX::XMFLOAT3 lightWindowMin{};
    // The same of the coarse volume that takes over where the first one ends.
    D3D12_GPU_DESCRIPTOR_HANDLE farLightTable{};
    DirectX::XMFLOAT3 farCameraTexel{};
    DirectX::XMFLOAT3 farLightWindowMin{};
    std::span<const FlashLight> flashes; // at most kMaxFlashLights are used
    u32 frameIndex = 0; // varies the per-pixel ray jitter (TAA averages it)
    // For ChunkPass::Shadow, viewProjectionCameraRelative is the light's.
    ChunkPass pass = ChunkPass::Main;
};

// For RecordMotion: the pictures of this and the last frame.
struct MotionContext {
    DirectX::XMFLOAT4X4 viewProjection{}; // jittered; all of them camera-relative and not transposed
    DirectX::XMFLOAT4X4 viewProjectionNoJitter{};
    DirectX::XMFLOAT4X4 prevViewProjectionNoJitter{};
    DirectX::XMFLOAT3 cameraPosition{};
    DirectX::XMFLOAT3 prevCameraPosition{};
    u32 width = 1, height = 1;
};

// Owns the GPU copies of chunk meshes and draws them.
//
// Chunk meshes are suballocated from a GpuMeshPool (large DEFAULT-heap pages); all chunks
// share one quad index buffer. Uploads are queued on the CPU and copied through the
// UploadRing under a per-frame byte budget, so a burst of re-meshed chunks never stalls a
// frame. Replaced or removed meshes are freed only after the GPU passes the release fence,
// because frames in flight may still read them.
class ChunkRenderer {
public:
    static Result<std::unique_ptr<ChunkRenderer>> Create(ID3D12Device* device,
                                                         const std::filesystem::path& shaderDirectory,
                                                         DXGI_FORMAT renderTargetFormat, DXGI_FORMAT depthFormat,
                                                         DXGI_FORMAT shadowDepthFormat, DXGI_FORMAT velocityFormat,
                                                         bool rayTracing);

    // Meshes uploaded from now on also get ray tracing structures. Takes descriptors from `heap`
    // so that reflections can read the meshes that rays hit.
    Result<void> SetRayTracing(RayTracingScene& scene, dx12::DescriptorHeap& heap);
    [[nodiscard]] bool HasRayTracedPipeline() const { return m_rtPipeline != nullptr; }
    // Brings the GPU's tables of meshes up to date; once per frame, after the uploads and before
    // anything is drawn. `anchor`: what the ray tracing scenes are relative to. Returns false if the
    // tables are out of date: nothing may be drawn or traced then.
    [[nodiscard]] bool SyncTables(ID3D12GraphicsCommandList* cmd, dx12::UploadRing& ring, const std::array<f64, 3>& anchor,
                                  u64 releaseFence, u64 completedFence);
    // Ray tracing instances of the world's chunks, on the GPU: one per mesh, inactive for others.
    [[nodiscard]] D3D12_GPU_VIRTUAL_ADDRESS StaticInstances() const { return m_staticInstances.Address(); }
    [[nodiscard]] u32 StaticInstanceCount() const { return m_staticInstances.Size(); }
    // Those of everything that moves.
    void GatherMovingInstances(const std::array<f64, 3>& anchor, std::vector<D3D12_RAYTRACING_INSTANCE_DESC>& out) const;
    // Changes whenever a mesh of the world is added, replaced or removed.
    [[nodiscard]] u64 WorldRevision() const { return m_worldRevision; }

    void SetMaterials(std::span<const voxel::MaterialDesc> materials);
    void QueueUpload(MeshKey key, voxel::ChunkMeshData&& mesh);
    void Remove(MeshKey key, u64 releaseFence);
    void RemoveObjectMesh(RenderObjectId object, voxel::ChunkCoord coord, u64 releaseFence);
    // Removes every mesh of a movable object and forgets its transform.
    void RemoveObject(RenderObjectId object, u64 releaseFence);
    [[nodiscard]] bool HasPending(RenderObjectId from, RenderObjectId to) const {
        return std::any_of(m_pending.begin(), m_pending.end(),
                           [&](const auto& entry) { return entry.first.object >= from && entry.first.object <= to; });
    }
    // Objects without a transform are not drawn (the world, id 0, needs none).
    void SetObjectTransform(RenderObjectId object, const ObjectTransform& transform);
    // The rubble to draw from now on; at most once per frame. `blend`: 0 = previous poses, 1 = present.
    Result<void> SetRubble(std::span<const RubbleInstance> grains) { return SetBoxes(m_rubble, grains); }
    void SetRubbleBlend(f32 blend) { m_rubble.blend = blend; }
    // Fire and smoke, drawn like rubble at their present poses; at most once per frame.
    Result<void> SetParticles(std::span<const RubbleInstance> particles) { return SetBoxes(m_particles, particles); }
    // Returns mesh memory whose release fence the GPU has passed.
    void ReleaseCompleted(u64 completedFenceValue);

    // Records copy commands for queued uploads (up to byteBudget, at least one mesh).
    void ProcessUploads(ID3D12GraphicsCommandList* cmd, dx12::UploadRing& ring, u64 byteBudget, u64 releaseFence);

    // Chooses what the camera sees (see ChunkCuller): the first step before the depth prepass, the
    // second between DepthPrepass and DepthRest, with the depth so far readable by compute shaders.
    void CullFirst(ID3D12GraphicsCommandList* cmd, dx12::UploadRing& ring, const ChunkDrawContext& context, u32 width,
                   u32 height, u32 frameSlot, u64 releaseFence, u64 completedFence);
    void CullSecond(ID3D12GraphicsCommandList* cmd, D3D12_GPU_DESCRIPTOR_HANDLE depthSrv);

    // Draws the chunks of a pass. The render target and depth buffer must be bound.
    void Record(ID3D12GraphicsCommandList* cmd, dx12::UploadRing& ring, const ChunkDrawContext& context);

    // Draws how what moves by itself moved since the last RememberPoses(), over the velocity of the still
    // world (DLSS needs it). The velocity target and the depth buffer, read-only, must be bound.
    void RecordMotion(ID3D12GraphicsCommandList* cmd, dx12::UploadRing& ring, const MotionContext& context) const;
    // At the end of a frame: its poses are what the next one's motion starts from.
    void RememberPoses();

    [[nodiscard]] const ChunkRenderStats& Stats() const { return m_stats; }

    // The shared quad index buffer (4q + {0,1,2,0,2,3} for kMaxQuadsPerChunk quads), for other
    // passes that draw quads. Valid once the first upload batch was recorded.
    [[nodiscard]] bool QuadIndicesReady() const { return m_quadIndexBufferReady; }
    [[nodiscard]] D3D12_INDEX_BUFFER_VIEW QuadIndexBufferView() const;

private:
    struct GpuMesh {
        MeshKey key;
        GpuMeshPool::Allocation allocation;
        u32 quadCount = 0;
        u32 object = 0; // index of its ObjectGpu; 0 = the world
        D3D12_GPU_VIRTUAL_ADDRESS blas = 0; // see RayTracingScene::TakeChanged
        std::array<u32, 3> boundsMin{};
        std::array<u32, 3> boundsMax{};
        // Quads are sorted by face: those of face f are faceStart[f] .. faceStart[f + 1].
        std::array<u32, voxel::kFaceCount + 1> faceStart{};
    };
    struct PendingMesh {
        voxel::ChunkMeshData mesh;
    };

    // What a reflection ray needs to find the mesh it hit; matches VoxelChunk.hlsl.
    struct InstanceGpu {
        u32 page;
        u32 byteOffset;
        u32 quadCount;
        u32 padding;
        std::array<i32, 3> originVoxels;
        u32 padding2;
    };
    static_assert(sizeof(InstanceGpu) == 32);
    // What the culling shader knows of a mesh and of an object; match ChunkCull.hlsl.
    struct MeshRecord {
        D3D12_GPU_VIRTUAL_ADDRESS vertices;
        u32 vertexBytes;
        u32 object;
        std::array<i32, 3> origin;
        u32 boundsMin;
        u32 boundsMax;
        std::array<u32, voxel::kFaceCount + 1> faceStart;
    };
    static_assert(sizeof(MeshRecord) == 64);
    struct ObjectGpu {
        f32 rows[12];
        std::array<i32, 3> colorOrigin;
        u32 placed;
        std::array<i32, 3> anchor;
        u32 padding;
    };
    static_assert(sizeof(ObjectGpu) == 80);
    struct Object { // something that moves
        std::optional<ObjectTransform> transform;
        std::optional<ObjectTransform> before; // in the last frame (see RememberPoses)
        u32 slot = 0;
        struct Mesh {
            voxel::ChunkCoord coord;
            u32 index = UINT32_MAX; // in m_meshes; UINT32_MAX = waiting to be uploaded
        };
        std::vector<Mesh> meshes;
    };
    static constexpr u32 kMaxPageViews = 64; // 1 GiB of meshes; more are not seen in reflections

    ChunkRenderer() = default;
    void CreatePageViews(); // for mesh pages added since the last call
    Object& FindOrAddObject(RenderObjectId id);
    void NoteChanged(u32 index); // the tables' entries of m_meshes[index]
    void NoteIndex(MeshKey key, u32 index); // where an object's mesh is now
    [[nodiscard]] D3D12_RAYTRACING_INSTANCE_DESC StaticInstance(const GpuMesh& mesh) const;

    ID3D12Device* m_device = nullptr;
    dx12::DescriptorHeap* m_viewHeap = nullptr; // only with ray tracing
    u32 m_firstPageView = 0;
    u32 m_pageViews = 0;
    // One entry per mesh each, in the order of m_meshes.
    dx12::GpuArray<MeshRecord> m_records;
    dx12::GpuArray<InstanceGpu> m_instances; // for reflections, by InstanceID
    dx12::GpuArray<D3D12_RAYTRACING_INSTANCE_DESC> m_staticInstances;
    std::array<f64, 3> m_instanceAnchor{};
    std::unique_ptr<ChunkCuller> m_culler;
    bool m_tablesReady = false; // this frame
    bool m_cullReady = false;
    u64 m_worldRevision = 0;
    dx12::ComPtr<ID3D12RootSignature> m_rootSignature;
    dx12::ComPtr<ID3D12PipelineState> m_pipeline;
    dx12::ComPtr<ID3D12PipelineState> m_shadowPipeline;   // depth only, sun's view
    dx12::ComPtr<ID3D12PipelineState> m_prepassPipeline;  // depth only, camera's view
    dx12::ComPtr<ID3D12PipelineState> m_rtPipeline;       // main pass with ray-traced sun shadows
    RayTracingScene* m_rayTracing = nullptr;
    dx12::ComPtr<ID3D12Resource> m_quadIndexBuffer;
    bool m_quadIndexBufferReady = false;
    std::unique_ptr<GpuMeshPool> m_meshPool;

    std::vector<voxel::MaterialDesc> m_materials;
    // Dense arrays, because every frame goes through all of them; m_meshIndex finds an entry.
    std::vector<GpuMesh> m_meshes;
    std::unordered_map<MeshKey, u32, MeshKeyHash> m_meshIndex;
    void EraseMesh(u32 index); // moves the last entry into its place
    std::unordered_map<MeshKey, PendingMesh, MeshKeyHash> m_pending;
    std::deque<MeshKey> m_pendingOrder; // FIFO; may hold stale entries (skipped)
    std::unordered_map<RenderObjectId, Object> m_objects;
    std::vector<u32> m_freeObjectSlots;
    u32 m_objectSlots = 1; // the first is the world

    // One ExecuteIndirect command: vertex buffer, root constants, draw.
    struct DrawCommand {
        D3D12_VERTEX_BUFFER_VIEW vertices;
        f32 rows[12]; // 3x4 object-to-camera-relative transform, row-major
        i32 colorOrigin[3]; // world voxel coordinate of the mesh's local origin
        i32 padding;
        D3D12_DRAW_INDEXED_ARGUMENTS draw;
        u32 padding2; // keeps the 64-bit address of the next command aligned
    };
    static_assert(sizeof(DrawCommand) == 104);
    struct Placement {
        std::array<std::array<f64, 3>, 3> rotation{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
        std::array<f64, 3> position{};
        voxel::VoxelCoord colorOrigin{};
    };
    struct DrawList {
        std::vector<DrawCommand> commands;
        u32 chunks = 0;
        u32 culled = 0;
        u64 triangles = 0;
        // In this frame's upload ring.
        ID3D12Resource* buffer = nullptr;
        u64 offset = 0;
    };
    [[nodiscard]] std::optional<Placement> PlacementOf(const GpuMesh& mesh) const;
    // For the shadow map (used without ray tracing): everything in the sun's view.
    void BuildShadowDraws(const ChunkDrawContext& context, DrawList& list);

    dx12::ComPtr<ID3D12CommandSignature> m_commandSignature;

    // Rubble: one instanced draw per pass. The poses change 60 times a second, not every frame, so they
    // have buffers of their own, one more than can be in use by the GPU or the present frame.
    static constexpr size_t kRubbleBuffers = 4;
    struct RubbleBuffer {
        dx12::ComPtr<ID3D12Resource> resource; // upload heap, always mapped
        RubbleInstance* cpu = nullptr;
        u32 capacity = 0;
    };
    struct BoxSet {
        std::array<RubbleBuffer, kRubbleBuffers> buffers;
        std::vector<std::pair<dx12::ComPtr<ID3D12Resource>, u32>> old; // outgrown; SetBoxes calls until freed
        size_t current = 0;
        u32 count = 0;
        f32 blend = 1.0f;
        f32 blendBefore = 1.0f; // in the last frame, seen from the present poses
    };
    Result<void> SetBoxes(BoxSet& set, std::span<const RubbleInstance> boxes);
    BoxSet m_rubble;
    BoxSet m_particles;
    dx12::ComPtr<ID3D12RootSignature> m_motionRootSignature;
    dx12::ComPtr<ID3D12PipelineState> m_motionPipeline;
    dx12::ComPtr<ID3D12PipelineState> m_grainMotionPipeline;
    dx12::ComPtr<ID3D12PipelineState> m_grainPipeline;
    dx12::ComPtr<ID3D12PipelineState> m_grainShadowPipeline;
    dx12::ComPtr<ID3D12PipelineState> m_grainPrepassPipeline;
    dx12::ComPtr<ID3D12PipelineState> m_grainRtPipeline;
    DrawList m_shadowDraws;
    struct Visible {
        f32 distanceSq;
        u32 mesh;
    };
    std::vector<Visible> m_visible; // scratch, reused every frame
    ChunkRenderStats m_stats;
};

} // namespace nova
