#include "Core/Time.h"
#include "Renderer/ChunkRenderer.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

#include "Core/Log.h"
#include "Renderer/DX12/DescriptorHeap.h"
#include "Renderer/DX12/ShaderBytecode.h"
#include "Renderer/DX12/UploadRing.h"
#include "Renderer/RayTracingScene.h"
#include "Voxel/VoxelConstants.h"

using namespace DirectX;

namespace nova {
namespace {

// Root parameter slots; must match VOXEL_CHUNK_ROOT_SIGNATURE in VoxelChunk.hlsl.
// CPU time per frame for new meshes; the old ones are drawn until then.
constexpr f64 kUploadSeconds = 0.003;
constexpr UINT kRootFrameConstants = 0; // CBV b0
constexpr UINT kRootMaterials = 1;      // SRV t0
constexpr UINT kRootChunkConstants = 2; // 16 root constants, b1
constexpr UINT kRootShadowMap = 3;      // descriptor table: SRV t1
constexpr UINT kRootSsao = 4;           // descriptor table: SRV t2
constexpr UINT kRootScene = 5;          // root SRV t3: top-level acceleration structure
constexpr UINT kRootLight = 6;          // descriptor table: SRVs t4, t5 (light volume)
constexpr UINT kRootInstances = 7;      // root SRV t6: InstanceGpu per ray tracing instance
constexpr UINT kRootMeshPages = 8;      // descriptor table: mesh pages, t0.. space1
constexpr UINT kRootMovingScene = 9;    // root SRV t7: top-level structure of what moves
constexpr UINT kRootFarLight = 10;     // descriptor table: SRVs t8, t9 (coarse light volume)
constexpr UINT kRootDepth = 11;        // descriptor table: SRV t10 (main pass only)

constexpr D3D12_RESOURCE_STATES kPageReadState =
    D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
constexpr f32 kMetalDensity = 5000.0f; // kg/m^3: heavier materials are metals

struct FrameConstantsGpu {
    XMFLOAT4X4 viewProjection; // transposed for HLSL column-major packing
    XMFLOAT3 sunDirection;
    f32 timeSeconds;
    XMFLOAT3 skyColor;
    f32 fogDensity;
    f32 voxelSize;
    f32 sunIntensity;
    f32 padding[2];
    XMFLOAT4X4 shadowMatrix; // camera-relative position -> shadow clip space, transposed
    f32 shadowTexel;
    f32 frameIndex;
    f32 padding2[2];
    XMFLOAT3 cameraTexel;
    f32 indirectLight;
    XMFLOAT3 lightWindowMin;
    f32 padding3;
    XMFLOAT3 zenithColor;
    f32 padding4;
    XMFLOAT3 sunColor;
    f32 padding5;
    XMFLOAT3 cameraFromAnchor;
    f32 padding6;
    std::array<XMFLOAT4, kMaxFlashLights> flashPosition; // camera-relative; w = 1 / radius
    std::array<XMFLOAT4, kMaxFlashLights> flashColor;    // black = none
    XMFLOAT3 farCameraTexel;
    f32 padding7;
    XMFLOAT3 farLightWindowMin;
    f32 padding8;
    std::array<XMFLOAT4, 3> rays; // corner, per pixel to the right, per pixel down
};
static_assert(sizeof(FrameConstantsGpu) == 480);

constexpr UINT kChunkConstantWords = 16; // rows, color origin and padding of a DrawCommand

// Rotation matrix (column-vector convention) of a unit quaternion.
std::array<std::array<f64, 3>, 3> RotationOf(const XMFLOAT4& q) {
    const f64 x = q.x, y = q.y, z = q.z, w = q.w;
    return {{{1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y)},
             {2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x)},
             {2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y)}}};
}

struct MaterialGpu {
    XMFLOAT3 baseColor;
    f32 emissive;
    f32 gloss;
    f32 grain;
    f32 metal;
    f32 padding;
};
static_assert(sizeof(MaterialGpu) == 32);

constexpr u64 kIndexBufferBytes = u64{voxel::kMaxQuadsPerChunk} * voxel::kIndicesPerQuad * sizeof(u32);
// 16 MiB pages: room for ~500 typical chunk meshes, and larger than the worst-case mesh (3 MiB).
constexpr u64 kMeshPoolPageBytes = 16ull * 1024 * 1024;
static_assert(kMeshPoolPageBytes >= u64{voxel::kMaxQuadsPerChunk} * voxel::kVerticesPerQuad * sizeof(voxel::ChunkVertex));

} // namespace

Result<std::unique_ptr<ChunkRenderer>> ChunkRenderer::Create(ID3D12Device* device,
                                                              const std::filesystem::path& shaderDirectory,
                                                              DXGI_FORMAT renderTargetFormat, DXGI_FORMAT depthFormat,
                                                              DXGI_FORMAT shadowDepthFormat, DXGI_FORMAT velocityFormat,
                                                              bool rayTracing) {
    auto vs = dx12::ShaderBytecode::LoadFromFile(shaderDirectory / "VoxelChunk.vs.cso");
    if (!vs) {
        return std::unexpected(vs.error());
    }
    auto ps = dx12::ShaderBytecode::LoadFromFile(shaderDirectory / "VoxelChunk.ps.cso");
    if (!ps) {
        return std::unexpected(ps.error());
    }

    auto grainVs = dx12::ShaderBytecode::LoadFromFile(shaderDirectory / "VoxelGrain.vs.cso");
    if (!grainVs) {
        return std::unexpected(grainVs.error());
    }

    auto renderer = std::unique_ptr<ChunkRenderer>(new ChunkRenderer());
    renderer->m_device = device;

    NOVA_HR_TRY(device->CreateRootSignature(0, vs->Data(), vs->Size(), IID_PPV_ARGS(&renderer->m_rootSignature)));
    dx12::SetDebugName(renderer->m_rootSignature.Get(), L"VoxelChunk RootSignature");

    const D3D12_INPUT_ELEMENT_DESC inputLayout[] = {
        {"POSITION", 0, DXGI_FORMAT_R32_UINT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"MATERIAL", 0, DXGI_FORMAT_R32_UINT, 0, 4, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
    };

    constexpr D3D12_INPUT_CLASSIFICATION kPerInstance = D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA;
    const D3D12_INPUT_ELEMENT_DESC grainLayout[] = {
        {"PREVIOUS", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(RubbleInstance, previous), kPerInstance, 1},
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(RubbleInstance, position), kPerInstance, 1},
        {"PREVROTATION", 0, DXGI_FORMAT_R16G16B16A16_SNORM, 0, offsetof(RubbleInstance, previousRotation), kPerInstance, 1},
        {"ROTATION", 0, DXGI_FORMAT_R16G16B16A16_SNORM, 0, offsetof(RubbleInstance, rotation), kPerInstance, 1},
        {"ORIGIN", 0, DXGI_FORMAT_R16G16B16A16_SINT, 0, offsetof(RubbleInstance, colorOrigin), kPerInstance, 1},
        {"SIZE", 0, DXGI_FORMAT_R8G8B8A8_UINT, 0, offsetof(RubbleInstance, size), kPerInstance, 1},
    };
    // The same pass for rubble: only the vertices come from elsewhere.
    const auto createForGrains = [&](D3D12_GRAPHICS_PIPELINE_STATE_DESC desc, dx12::ComPtr<ID3D12PipelineState>& out) {
        desc.VS = grainVs->Get();
        desc.InputLayout = {grainLayout, static_cast<UINT>(std::size(grainLayout))};
        return device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&out));
    };

    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso{};
    pso.pRootSignature = renderer->m_rootSignature.Get();
    pso.VS = vs->Get();
    pso.PS = ps->Get();
    pso.BlendState = CD3DX12_BLEND_DESC(D3D12_DEFAULT);
    pso.SampleMask = UINT_MAX;
    pso.RasterizerState = CD3DX12_RASTERIZER_DESC(D3D12_DEFAULT); // back-face culling, clockwise = front
    pso.DepthStencilState = CD3DX12_DEPTH_STENCIL_DESC(D3D12_DEFAULT);
    pso.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_GREATER; // reversed-Z
    pso.InputLayout = {inputLayout, static_cast<UINT>(std::size(inputLayout))};
    pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pso.NumRenderTargets = 1;
    pso.RTVFormats[0] = renderTargetFormat;
    pso.DSVFormat = depthFormat;
    pso.SampleDesc = {1, 0};
    // Depth prepass: the same vertex shader (identical depth), no pixel shader, writes depth.
    D3D12_GRAPHICS_PIPELINE_STATE_DESC prepassPso = pso;
    prepassPso.PS = {};
    prepassPso.NumRenderTargets = 0;
    prepassPso.RTVFormats[0] = DXGI_FORMAT_UNKNOWN;
    NOVA_HR_TRY(device->CreateGraphicsPipelineState(&prepassPso, IID_PPV_ARGS(&renderer->m_prepassPipeline)));
    dx12::SetDebugName(renderer->m_prepassPipeline.Get(), L"VoxelChunk Depth Prepass PSO");
    NOVA_HR_TRY(createForGrains(prepassPso, renderer->m_grainPrepassPipeline));

    // Main pass: shades only the surfaces the prepass left in the depth buffer (no overdraw),
    // with depth read-only so the depth buffer can be sampled (SSAO, TAA) at the same time.
    pso.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_GREATER_EQUAL;
    pso.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
    NOVA_HR_TRY(device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&renderer->m_pipeline)));
    dx12::SetDebugName(renderer->m_pipeline.Get(), L"VoxelChunk PSO");
    NOVA_HR_TRY(createForGrains(pso, renderer->m_grainPipeline));
    if (rayTracing) {
        // Same pass, Shader Model 6.5 pixel shader that traces sun shadow rays (RayQuery).
        auto rtPs = dx12::ShaderBytecode::LoadFromFile(shaderDirectory / "VoxelChunkRT.ps.cso");
        if (!rtPs) {
            return std::unexpected(rtPs.error());
        }
        D3D12_GRAPHICS_PIPELINE_STATE_DESC rtPso = pso;
        rtPso.PS = rtPs->Get();
        NOVA_HR_TRY(device->CreateGraphicsPipelineState(&rtPso, IID_PPV_ARGS(&renderer->m_rtPipeline)));
        dx12::SetDebugName(renderer->m_rtPipeline.Get(), L"VoxelChunk RT PSO");
        NOVA_HR_TRY(createForGrains(rtPso, renderer->m_grainRtPipeline));
    }

    // Motion of what moves by itself: on the surfaces the prepass left. The transform comes from the CPU here, not
    // from the culling shader, so the depth can differ in the last digits: a small bias towards the camera.
    {
        auto motionVs = dx12::ShaderBytecode::LoadFromFile(shaderDirectory / "VoxelMotion.vs.cso");
        auto grainMotionVs = dx12::ShaderBytecode::LoadFromFile(shaderDirectory / "VoxelGrainMotion.vs.cso");
        auto motionPs = dx12::ShaderBytecode::LoadFromFile(shaderDirectory / "VoxelMotion.ps.cso");
        for (const auto* shader : {&motionVs, &grainMotionVs, &motionPs}) {
            if (!*shader) {
                return std::unexpected(shader->error());
            }
        }
        NOVA_HR_TRY(device->CreateRootSignature(0, motionVs->Data(), motionVs->Size(), IID_PPV_ARGS(&renderer->m_motionRootSignature)));
        dx12::SetDebugName(renderer->m_motionRootSignature.Get(), L"VoxelMotion RootSignature");
        D3D12_GRAPHICS_PIPELINE_STATE_DESC motionPso = pso;
        motionPso.pRootSignature = renderer->m_motionRootSignature.Get();
        motionPso.VS = motionVs->Get();
        motionPso.PS = motionPs->Get();
        motionPso.RTVFormats[0] = velocityFormat;
        motionPso.RasterizerState.DepthBias = 256; // reversed-Z: more is nearer
        motionPso.RasterizerState.SlopeScaledDepthBias = 1.0f;
        NOVA_HR_TRY(device->CreateGraphicsPipelineState(&motionPso, IID_PPV_ARGS(&renderer->m_motionPipeline)));
        dx12::SetDebugName(renderer->m_motionPipeline.Get(), L"VoxelMotion PSO");
        motionPso.VS = grainMotionVs->Get();
        motionPso.InputLayout = {grainLayout, static_cast<UINT>(std::size(grainLayout))};
        NOVA_HR_TRY(device->CreateGraphicsPipelineState(&motionPso, IID_PPV_ARGS(&renderer->m_grainMotionPipeline)));
        dx12::SetDebugName(renderer->m_grainMotionPipeline.Get(), L"VoxelMotion Grain PSO");
    }

    // Shadow map pass: depth only from the sun. Both faces cast (thin walls must not leak light),
    // slope-scaled bias against acne, no depth clipping so casters behind the light's near
    // plane still land in the map.
    D3D12_GRAPHICS_PIPELINE_STATE_DESC shadowPso = prepassPso;
    shadowPso.DSVFormat = shadowDepthFormat;
    shadowPso.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
    shadowPso.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    shadowPso.RasterizerState.SlopeScaledDepthBias = 1.5f;
    shadowPso.RasterizerState.DepthClipEnable = FALSE;
    NOVA_HR_TRY(device->CreateGraphicsPipelineState(&shadowPso, IID_PPV_ARGS(&renderer->m_shadowPipeline)));
    dx12::SetDebugName(renderer->m_shadowPipeline.Get(), L"VoxelChunk Shadow PSO");
    NOVA_HR_TRY(createForGrains(shadowPso, renderer->m_grainShadowPipeline));

    D3D12_INDIRECT_ARGUMENT_DESC arguments[3]{};
    arguments[0].Type = D3D12_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW;
    arguments[0].VertexBuffer.Slot = 0;
    arguments[1].Type = D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT;
    arguments[1].Constant.RootParameterIndex = kRootChunkConstants;
    arguments[1].Constant.DestOffsetIn32BitValues = 0;
    arguments[1].Constant.Num32BitValuesToSet = kChunkConstantWords;
    arguments[2].Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED;
    D3D12_COMMAND_SIGNATURE_DESC signature{};
    signature.ByteStride = sizeof(DrawCommand);
    signature.NumArgumentDescs = static_cast<UINT>(std::size(arguments));
    signature.pArgumentDescs = arguments;
    NOVA_HR_TRY(device->CreateCommandSignature(&signature, renderer->m_rootSignature.Get(),
                                               IID_PPV_ARGS(&renderer->m_commandSignature)));

    // Shared quad index buffer; its contents are copied in on the first ProcessUploads().
    const CD3DX12_HEAP_PROPERTIES defaultHeap(D3D12_HEAP_TYPE_DEFAULT);
    const CD3DX12_RESOURCE_DESC indexDesc = CD3DX12_RESOURCE_DESC::Buffer(kIndexBufferBytes);
    NOVA_HR_TRY(device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &indexDesc,
                                                D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                IID_PPV_ARGS(&renderer->m_quadIndexBuffer)));
    dx12::SetDebugName(renderer->m_quadIndexBuffer.Get(), L"Chunk Quad Index Buffer");

    auto pool = GpuMeshPool::Create(device, kMeshPoolPageBytes);
    if (!pool) {
        return std::unexpected(pool.error());
    }
    renderer->m_meshPool = std::move(*pool);

    static_assert(sizeof(DrawCommand) == ChunkCuller::kCommandBytes);
    auto culler = ChunkCuller::Create(device, shaderDirectory);
    if (!culler) {
        return std::unexpected(culler.error());
    }
    renderer->m_culler = std::move(*culler);
    constexpr u32 kTableEntries = 32'768;
    renderer->m_records.Init(device, L"Chunk Mesh Records", kTableEntries);
    renderer->m_instances.Init(device, L"Chunk Mesh Places", kTableEntries);
    renderer->m_staticInstances.Init(device, L"RT World Instances", kTableEntries);

    NOVA_LOG_DEBUG("ChunkRenderer ready (shared index buffer {:.1f} MiB for up to {} quads per chunk)",
                   static_cast<f64>(kIndexBufferBytes) / (1024.0 * 1024.0), voxel::kMaxQuadsPerChunk);
    return renderer;
}

Result<void> ChunkRenderer::SetRayTracing(RayTracingScene& scene, dx12::DescriptorHeap& heap) {
    for (u32 i = 0; i < kMaxPageViews; ++i) {
        const auto slot = heap.Allocate();
        if (!slot || (i > 0 && *slot != m_firstPageView + i)) {
            return MakeError("chunk renderer: no consecutive descriptors left");
        }
        if (i == 0) {
            m_firstPageView = *slot;
        }
        // Null views keep the whole table valid on every binding tier.
        D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
        desc.Format = DXGI_FORMAT_R32_TYPELESS;
        desc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        desc.Buffer.NumElements = 1;
        desc.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
        m_device->CreateShaderResourceView(nullptr, &desc, heap.Cpu(*slot));
    }
    m_viewHeap = &heap;
    m_rayTracing = &scene;
    return {};
}

void ChunkRenderer::CreatePageViews() {
    for (; m_viewHeap && m_pageViews < std::min(m_meshPool->PageCount(), kMaxPageViews); ++m_pageViews) {
        D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
        desc.Format = DXGI_FORMAT_R32_TYPELESS;
        desc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        desc.Buffer.NumElements = static_cast<UINT>(m_meshPool->PageSize() / sizeof(u32));
        desc.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
        m_device->CreateShaderResourceView(m_meshPool->Page(m_pageViews), &desc, m_viewHeap->Cpu(m_firstPageView + m_pageViews));
    }
}

void ChunkRenderer::SetMaterials(std::span<const voxel::MaterialDesc> materials) {
    m_materials.assign(materials.begin(), materials.end());
}

void ChunkRenderer::QueueUpload(MeshKey key, voxel::ChunkMeshData&& mesh) {
    NOVA_ASSERT(!mesh.IsEmpty());
    NOVA_ASSERT(mesh.QuadCount() <= voxel::kMaxQuadsPerChunk);
    const auto [it, inserted] = m_pending.insert_or_assign(key, PendingMesh{std::move(mesh)});
    if (inserted) {
        m_pendingOrder.push_back(key);
    }
    if (key.object != kWorldObject) {
        std::vector<Object::Mesh>& meshes = FindOrAddObject(key.object).meshes;
        if (std::ranges::find(meshes, key.coord, &Object::Mesh::coord) == meshes.end()) {
            meshes.push_back({key.coord});
        }
    }
}

void ChunkRenderer::Remove(MeshKey key, u64 releaseFence) {
    m_pending.erase(key);
    if (m_rayTracing) {
        m_rayTracing->Remove(key, releaseFence);
    }
    if (const auto it = m_meshIndex.find(key); it != m_meshIndex.end()) {
        m_meshPool->FreeDeferred(m_meshes[it->second].allocation, releaseFence);
        NoteIndex(key, UINT32_MAX);
        EraseMesh(it->second);
    }
}

void ChunkRenderer::EraseMesh(u32 index) {
    m_worldRevision += m_meshes[index].key.object == kWorldObject ? 1u : 0u;
    m_meshIndex.erase(m_meshes[index].key);
    if (index + 1 != m_meshes.size()) {
        m_meshes[index] = m_meshes.back();
        m_meshIndex[m_meshes[index].key] = index;
        NoteIndex(m_meshes[index].key, index);
        NoteChanged(index);
        // Its place in the ray tracing scene changed.
        m_worldRevision += m_meshes[index].key.object == kWorldObject ? 1u : 0u;
    }
    m_meshes.pop_back();
    m_records.Resize(static_cast<u32>(m_meshes.size()));
    if (m_rayTracing) {
        m_instances.Resize(m_records.Size());
        m_staticInstances.Resize(m_records.Size());
    }
}

void ChunkRenderer::RemoveObjectMesh(RenderObjectId object, voxel::ChunkCoord coord, u64 releaseFence) {
    const auto it = m_objects.find(object);
    if (it == m_objects.end()) {
        return;
    }
    Remove({object, coord}, releaseFence);
    std::erase_if(it->second.meshes, [&](const Object::Mesh& mesh) { return mesh.coord == coord; });
}

void ChunkRenderer::RemoveObject(RenderObjectId object, u64 releaseFence) {
    const auto it = m_objects.find(object);
    if (it == m_objects.end()) {
        return;
    }
    for (const Object::Mesh& mesh : it->second.meshes) {
        Remove({object, mesh.coord}, releaseFence);
    }
    m_freeObjectSlots.push_back(it->second.slot);
    m_objects.erase(it);
}

void ChunkRenderer::SetObjectTransform(RenderObjectId object, const ObjectTransform& transform) {
    Object& o = FindOrAddObject(object);
    const bool recolored = !o.transform || o.transform->colorOrigin != transform.colorOrigin;
    o.transform = transform;
    if (recolored) {
        for (const Object::Mesh& mesh : o.meshes) {
            if (mesh.index != UINT32_MAX) {
                NoteChanged(mesh.index);
            }
        }
    }
}

Result<void> ChunkRenderer::SetBoxes(BoxSet& set, std::span<const RubbleInstance> grains) {
    std::erase_if(set.old, [](auto& old) { return --old.second == 0; });
    set.count = 0;
    if (grains.empty()) {
        return {};
    }
    set.current = (set.current + 1) % kRubbleBuffers;
    set.blendBefore = std::max(set.blendBefore - 1.0f, -3.0f); // what was the present pose is the previous one now
    RubbleBuffer& buffer = set.buffers[set.current];
    const u32 count = static_cast<u32>(grains.size());
    if (buffer.capacity < count) {
        if (buffer.resource) {
            set.old.push_back({std::move(buffer.resource), static_cast<u32>(kRubbleBuffers)});
        }
        buffer = {};
        const u32 capacity = std::max(4096u, std::bit_ceil(count));
        const CD3DX12_HEAP_PROPERTIES uploadHeap(D3D12_HEAP_TYPE_UPLOAD);
        const CD3DX12_RESOURCE_DESC desc = CD3DX12_RESOURCE_DESC::Buffer(u64{capacity} * sizeof(RubbleInstance));
        NOVA_HR_TRY(m_device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_GENERIC_READ,
                                                      nullptr, IID_PPV_ARGS(&buffer.resource)));
        dx12::SetDebugName(buffer.resource.Get(), L"Rubble Instances");
        const D3D12_RANGE nothingRead{0, 0};
        void* cpu = nullptr;
        NOVA_HR_TRY(buffer.resource->Map(0, &nothingRead, &cpu));
        buffer.cpu = static_cast<RubbleInstance*>(cpu);
        buffer.capacity = capacity;
    }
    std::memcpy(buffer.cpu, grains.data(), grains.size_bytes());
    set.count = count;
    return {};
}

void ChunkRenderer::ReleaseCompleted(u64 completedFenceValue) {
    m_meshPool->ReleaseCompleted(completedFenceValue);
}

void ChunkRenderer::ProcessUploads(ID3D12GraphicsCommandList* cmd, dx12::UploadRing& ring, u64 byteBudget,
                                   u64 releaseFence) {
    m_stats.bytesUploadedThisFrame = 0;
    std::vector<D3D12_RESOURCE_BARRIER> barriers;
    std::vector<u32> touchedPages;
    const Stopwatch clock;

    if (!m_quadIndexBufferReady) {
        const auto staging = ring.Allocate(kIndexBufferBytes, 256);
        NOVA_VERIFY(staging.has_value(), "upload ring too small for the shared quad index buffer");
        auto* indices = static_cast<u32*>(staging->cpu);
        for (u32 quad = 0; quad < voxel::kMaxQuadsPerChunk; ++quad) {
            for (u32 i = 0; i < voxel::kIndicesPerQuad; ++i) {
                indices[quad * voxel::kIndicesPerQuad + i] = quad * voxel::kVerticesPerQuad + voxel::kQuadIndexPattern[i];
            }
        }
        cmd->CopyBufferRegion(m_quadIndexBuffer.Get(), 0, staging->resource, staging->offset, kIndexBufferBytes);
        barriers.push_back(CD3DX12_RESOURCE_BARRIER::Transition(m_quadIndexBuffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                                                                D3D12_RESOURCE_STATE_INDEX_BUFFER));
        m_quadIndexBufferReady = true;
        m_stats.bytesUploadedThisFrame += kIndexBufferBytes;
    }

    while (!m_pendingOrder.empty()) {
        const MeshKey coord = m_pendingOrder.front();
        const auto pendingIt = m_pending.find(coord);
        if (pendingIt == m_pending.end()) {
            m_pendingOrder.pop_front(); // removed after it was queued
            continue;
        }
        voxel::ChunkMeshData& mesh = pendingIt->second.mesh;
        const u64 bytes = mesh.vertices.size() * sizeof(voxel::ChunkVertex);
        if (m_stats.bytesUploadedThisFrame > 0 && m_stats.bytesUploadedThisFrame + bytes > byteBudget) {
            break; // budget spent; continue next frame
        }
        if (clock.Elapsed() > kUploadSeconds) {
            break;
        }
        const auto staging = ring.AllocateBulk(bytes, 16);
        if (!staging) {
            break; // ring full; frames in flight still own it
        }

        const auto allocation = m_meshPool->Allocate(bytes);
        NOVA_VERIFY(allocation.has_value(), "chunk mesh larger than a mesh pool page");

        GpuMesh gpu;
        gpu.key = coord;
        gpu.object = coord.object == kWorldObject ? 0 : FindOrAddObject(coord.object).slot;
        for (u32 f = 1; f <= voxel::kFaceCount; ++f) {
            const auto end = std::partition_point(mesh.vertices.begin(), mesh.vertices.end(), [f](voxel::ChunkVertex v) {
                return static_cast<u32>(voxel::UnpackChunkVertex(v).face) < f;
            });
            gpu.faceStart[f] = static_cast<u32>(end - mesh.vertices.begin()) / voxel::kVerticesPerQuad;
        }
        gpu.allocation = *allocation;
        gpu.quadCount = mesh.QuadCount();
        gpu.boundsMin = mesh.boundsMin;
        gpu.boundsMax = mesh.boundsMax;

        // The page decayed to COMMON at the end of the last frame; the copy promotes it to
        // COPY_DEST, and one barrier per touched page below makes it readable as vertices.
        std::memcpy(staging->cpu, mesh.vertices.data(), bytes);
        if (m_rayTracing) {
            m_rayTracing->QueueBuild(coord, std::move(mesh.vertices)); // done with them here
        }
        cmd->CopyBufferRegion(m_meshPool->Page(gpu.allocation.page), gpu.allocation.offset, staging->resource,
                              staging->offset, bytes);
        if (std::find(touchedPages.begin(), touchedPages.end(), gpu.allocation.page) == touchedPages.end()) {
            touchedPages.push_back(gpu.allocation.page);
        }

        m_worldRevision += coord.object == kWorldObject ? 1u : 0u;
        const auto [slot, added] = m_meshIndex.try_emplace(coord, static_cast<u32>(m_meshes.size()));
        if (added) {
            m_meshes.push_back(gpu);
            m_records.Resize(static_cast<u32>(m_meshes.size()));
            if (m_rayTracing) {
                m_instances.Resize(m_records.Size());
                m_staticInstances.Resize(m_records.Size());
            }
        } else {
            m_meshPool->FreeDeferred(m_meshes[slot->second].allocation, releaseFence);
            gpu.blas = m_meshes[slot->second].blas; // until the new one is built
            m_meshes[slot->second] = gpu;
        }
        NoteIndex(coord, slot->second);
        NoteChanged(slot->second);

        m_stats.bytesUploadedThisFrame += bytes;
        m_pending.erase(pendingIt);
        m_pendingOrder.pop_front();
    }

    for (const u32 page : touchedPages) {
        barriers.push_back(CD3DX12_RESOURCE_BARRIER::Transition(
            m_meshPool->Page(page), D3D12_RESOURCE_STATE_COPY_DEST, kPageReadState));
    }
    CreatePageViews();
    if (!barriers.empty()) {
        cmd->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
    }
    m_stats.meshBytes = m_meshPool->BytesAllocated();
    m_stats.meshBytesReserved = m_meshPool->BytesReserved();
    m_stats.pendingUploads = static_cast<u32>(m_pending.size());
    m_stats.chunksResident = static_cast<u32>(m_meshes.size());
}

std::optional<ChunkRenderer::Placement> ChunkRenderer::PlacementOf(const GpuMesh& mesh) const {
    if (mesh.key.object == kWorldObject) {
        return Placement{};
    }
    const auto it = m_objects.find(mesh.key.object);
    if (it == m_objects.end() || !it->second.transform) {
        return std::nullopt; // not placed yet
    }
    const ObjectTransform& t = *it->second.transform;
    return Placement{RotationOf(t.rotation), t.position, t.colorOrigin};
}

void ChunkRenderer::BuildShadowDraws(const ChunkDrawContext& context, DrawList& list) {
    list.commands.clear();
    list.culled = 0;
    list.triangles = 0;

    // Camera-relative space. Chunk origins are computed in double precision so they stay exact far
    // from the world origin; only the small camera-relative result is a float.
    const Frustum frustum = Frustum::FromViewProjection(XMLoadFloat4x4(&context.viewProjectionCameraRelative));
    constexpr f64 kVoxel = static_cast<f64>(voxel::kDefaultVoxelSize);
    constexpr f32 kHalfVoxel = voxel::kDefaultVoxelSize * 0.5f;
    const std::array<f64, 3> camera{context.cameraPosition.x, context.cameraPosition.y, context.cameraPosition.z};
    m_visible.clear();
    for (u32 index = 0; index < m_meshes.size(); ++index) {
        const GpuMesh& mesh = m_meshes[index];
        const voxel::VoxelCoord local = voxel::ChunkOrigin(mesh.key.coord);
        const std::array<f64, 3> origin{local.x * kVoxel, local.y * kVoxel, local.z * kVoxel};
        std::array<f32, 3> center{}, half{};
        std::array<f32, 3> boxCenter{}, boxHalf{};
        for (size_t i = 0; i < 3; ++i) {
            boxCenter[i] = static_cast<f32>(mesh.boundsMin[i] + mesh.boundsMax[i]) * kHalfVoxel;
            boxHalf[i] = static_cast<f32>(mesh.boundsMax[i] - mesh.boundsMin[i]) * kHalfVoxel;
        }
        if (mesh.key.object == kWorldObject) {
            for (size_t i = 0; i < 3; ++i) {
                center[i] = static_cast<f32>(origin[i] - camera[i]) + boxCenter[i];
            }
            half = boxHalf;
        } else {
            const auto placement = PlacementOf(mesh);
            if (!placement) {
                continue;
            }
            for (size_t i = 0; i < 3; ++i) {
                const auto& r = placement->rotation[i];
                f64 c = placement->position[i] - camera[i];
                f64 h = 0.0;
                for (size_t j = 0; j < 3; ++j) {
                    c += r[j] * (origin[j] + static_cast<f64>(boxCenter[j]));
                    h += std::abs(r[j]) * static_cast<f64>(boxHalf[j]);
                }
                center[i] = static_cast<f32>(c);
                half[i] = static_cast<f32>(h);
            }
        }
        if (!frustum.Intersects({center[0], center[1], center[2]}, {half[0], half[1], half[2]})) {
            ++list.culled;
            continue;
        }
        m_visible.push_back({center[0] * center[0] + center[1] * center[1] + center[2] * center[2], index});
    }
    // Front to back: lets early depth testing reject hidden pixels.
    std::sort(m_visible.begin(), m_visible.end(),
              [](const Visible& a, const Visible& b) { return a.distanceSq < b.distanceSq; });
    list.chunks = static_cast<u32>(m_visible.size());

    for (const Visible& visible : m_visible) {
        const GpuMesh& mesh = m_meshes[visible.mesh];
        const Placement placement = *PlacementOf(mesh);
        const voxel::VoxelCoord local = voxel::ChunkOrigin(mesh.key.coord);
        const std::array<f64, 3> origin{local.x * kVoxel, local.y * kVoxel, local.z * kVoxel};
        DrawCommand command{};
        std::array<f64, 3> translation{};
        for (size_t i = 0; i < 3; ++i) {
            const auto& r = placement.rotation[i];
            translation[i] = placement.position[i] + r[0] * origin[0] + r[1] * origin[1] + r[2] * origin[2] - camera[i];
            for (size_t j = 0; j < 3; ++j) {
                command.rows[i * 4 + j] = static_cast<f32>(r[j]);
            }
            command.rows[i * 4 + 3] = static_cast<f32>(translation[i]);
        }
        command.vertices = {m_meshPool->Address(mesh.allocation), static_cast<UINT>(mesh.allocation.size),
                            sizeof(voxel::ChunkVertex)};
        command.colorOrigin[0] = placement.colorOrigin.x + local.x;
        command.colorOrigin[1] = placement.colorOrigin.y + local.y;
        command.colorOrigin[2] = placement.colorOrigin.z + local.z;
        command.draw.InstanceCount = 1;

        command.draw.IndexCountPerInstance = mesh.quadCount * voxel::kIndicesPerQuad;
        list.commands.push_back(command);
        list.triangles += u64{mesh.quadCount} * 2;
    }
}

void ChunkRenderer::Record(ID3D12GraphicsCommandList* cmd, dx12::UploadRing& ring, const ChunkDrawContext& context) {
    const bool shadow = context.pass == ChunkPass::Shadow;
    const bool prepass = context.pass == ChunkPass::DepthPrepass || context.pass == ChunkPass::DepthRest;
    if (shadow) {
        m_stats.shadowChunksDrawn = 0;
    } else if (!m_cullReady) {
        return;
    }
    if (m_meshes.empty() || !m_quadIndexBufferReady) {
        return;
    }

    // Per-frame constants and the material table live in the upload ring for this frame.
    const auto frameAlloc = ring.Allocate(sizeof(FrameConstantsGpu), D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT);
    const size_t materialCount = std::max<size_t>(m_materials.size(), 1);
    const auto materialAlloc = ring.Allocate(materialCount * sizeof(MaterialGpu), 256);
    if (!frameAlloc || !materialAlloc) {
        NOVA_LOG_WARN("Upload ring exhausted; skipping chunk drawing this frame");
        return;
    }

    ChunkCuller::List draws;
    u64 drawsOffset = 0;
    if (shadow) {
        DrawList& list = m_shadowDraws;
        BuildShadowDraws(context, list);
        if (list.commands.empty()) {
            return;
        }
        const u64 bytes = list.commands.size() * sizeof(DrawCommand);
        const auto alloc = ring.Allocate(bytes, 256);
        if (!alloc) {
            NOVA_LOG_WARN("Upload ring exhausted; skipping chunk drawing this frame");
            return;
        }
        std::memcpy(alloc->cpu, list.commands.data(), bytes);
        draws = {.commands = alloc->resource, .maxCommands = static_cast<u32>(list.commands.size())};
        drawsOffset = alloc->offset;
        m_stats.shadowChunksDrawn = list.chunks;
    } else {
        // The main pass draws what of the two depth passes is really visible.
        draws = context.pass == ChunkPass::DepthPrepass ? m_culler->First()
                : context.pass == ChunkPass::DepthRest  ? m_culler->Rest()
                                                        : m_culler->All();
    }

    FrameConstantsGpu frame{};
    XMStoreFloat4x4(&frame.viewProjection, XMMatrixTranspose(XMLoadFloat4x4(&context.viewProjectionCameraRelative)));
    XMStoreFloat3(&frame.sunDirection, XMVector3Normalize(XMLoadFloat3(&context.sunDirection)));
    frame.timeSeconds = context.timeSeconds;
    frame.skyColor = context.skyColor;
    frame.fogDensity = context.fogDensity;
    frame.voxelSize = voxel::kDefaultVoxelSize;
    frame.sunIntensity = context.sunIntensity;
    XMStoreFloat4x4(&frame.shadowMatrix, XMMatrixTranspose(XMLoadFloat4x4(&context.shadowViewProjection)));
    frame.shadowTexel = context.shadowTexelSize;
    frame.frameIndex = static_cast<f32>(context.frameIndex % 1024);
    frame.cameraTexel = context.cameraTexel;
    frame.indirectLight = context.indirectLight ? 1.0f : 0.0f;
    frame.lightWindowMin = context.lightWindowMin;
    frame.farCameraTexel = context.farCameraTexel;
    frame.farLightWindowMin = context.farLightWindowMin;
    frame.zenithColor = context.zenithColor;
    frame.sunColor = context.sunColor;
    frame.cameraFromAnchor = context.cameraFromAnchor;
    if (context.pass == ChunkPass::Main) {
        const XMMATRIX vp = XMLoadFloat4x4(&context.viewProjectionCameraRelative);
        const XMMATRIX inverse = XMMatrixInverse(nullptr, vp);
        // The point one meter deep that a pixel shows.
        const auto ray = [&](f32 px, f32 py) {
            const XMVECTOR ndc = XMVectorSet(px / static_cast<f32>(context.width) * 2.0f - 1.0f,
                                             1.0f - py / static_cast<f32>(context.height) * 2.0f, 0.5f, 1.0f);
            const XMVECTOR p = XMVector3TransformCoord(ndc, inverse);
            return XMVectorDivide(p, XMVectorSplatW(XMVector4Transform(XMVectorSetW(p, 1.0f), vp)));
        };
        const XMVECTOR corner = ray(0, 0);
        const f32 w = static_cast<f32>(context.width), h = static_cast<f32>(context.height);
        XMStoreFloat4(&frame.rays[0], XMVectorSetW(corner, 0.0f));
        XMStoreFloat4(&frame.rays[1], XMVectorSetW(XMVectorScale(XMVectorSubtract(ray(w, 0), corner), 1.0f / w), 0.0f));
        XMStoreFloat4(&frame.rays[2], XMVectorSetW(XMVectorScale(XMVectorSubtract(ray(0, h), corner), 1.0f / h), 0.0f));
    }
    for (size_t i = 0; i < std::min(context.flashes.size(), kMaxFlashLights); ++i) {
        const FlashLight& l = context.flashes[i];
        frame.flashPosition[i] = {l.position.x - context.cameraPosition.x, l.position.y - context.cameraPosition.y,
                                  l.position.z - context.cameraPosition.z, 1.0f / std::max(l.radius, 0.01f)};
        frame.flashColor[i] = {l.color.x, l.color.y, l.color.z, 0.0f};
    }
    std::memcpy(frameAlloc->cpu, &frame, sizeof(frame));

    auto* materialsGpu = static_cast<MaterialGpu*>(materialAlloc->cpu);
    for (size_t i = 0; i < materialCount; ++i) {
        const voxel::MaterialDesc missing{.baseColor = {1, 0, 1}};
        const voxel::MaterialDesc& m = i < m_materials.size() ? m_materials[i] : missing;
        materialsGpu[i] = MaterialGpu{{m.baseColor.r, m.baseColor.g, m.baseColor.b}, m.emissive, m.gloss, m.grain,
                                      m.density > kMetalDensity ? 1.0f : 0.0f, 0.0f};
    }

    cmd->SetGraphicsRootSignature(m_rootSignature.Get());
    const bool rayTraced = context.pass == ChunkPass::Main && context.rayTracingScene != 0 && m_rtPipeline;
    cmd->SetPipelineState(shadow                                    ? m_shadowPipeline.Get()
                          : prepass ? m_prepassPipeline.Get()
                          : rayTraced                               ? m_rtPipeline.Get()
                                                                    : m_pipeline.Get());
    if (rayTraced) {
        cmd->SetGraphicsRootShaderResourceView(kRootScene, context.rayTracingScene);
        cmd->SetGraphicsRootShaderResourceView(kRootMovingScene, context.rayTracingMovingScene);
        cmd->SetGraphicsRootShaderResourceView(kRootInstances, m_instances.Address());
        cmd->SetGraphicsRootDescriptorTable(kRootMeshPages, m_viewHeap->Gpu(m_firstPageView));
    }
    if (context.lightTable.ptr != 0) {
        cmd->SetGraphicsRootDescriptorTable(kRootLight, context.lightTable);
    }
    if (context.farLightTable.ptr != 0) {
        cmd->SetGraphicsRootDescriptorTable(kRootFarLight, context.farLightTable);
    }
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    cmd->SetGraphicsRootConstantBufferView(kRootFrameConstants, frameAlloc->gpu);
    cmd->SetGraphicsRootShaderResourceView(kRootMaterials, materialAlloc->gpu);
    if (context.shadowMapSrv.ptr != 0) {
        cmd->SetGraphicsRootDescriptorTable(kRootShadowMap, context.shadowMapSrv);
    }
    if (context.ssaoSrv.ptr != 0) {
        cmd->SetGraphicsRootDescriptorTable(kRootSsao, context.ssaoSrv);
    }
    if (context.pass == ChunkPass::Main) {
        cmd->SetGraphicsRootDescriptorTable(kRootDepth, context.depthSrv);
    }

    const D3D12_INDEX_BUFFER_VIEW ibv = QuadIndexBufferView();
    cmd->IASetIndexBuffer(&ibv);
    // The upload heap is always readable as indirect arguments.
    cmd->ExecuteIndirect(m_commandSignature.Get(), draws.maxCommands, draws.commands, drawsOffset, draws.counts, draws.countOffset);
    if (context.pass == ChunkPass::DepthRest) {
        return; // the grains were drawn before
    }

    for (const BoxSet* set : {&m_rubble, &m_particles}) {
        if (set->count == 0) {
            continue;
        }
        const RubbleBuffer& buffer = set->buffers[set->current];
        cmd->SetPipelineState(shadow                                    ? m_grainShadowPipeline.Get()
                              : prepass ? m_grainPrepassPipeline.Get()
                              : rayTraced                               ? m_grainRtPipeline.Get()
                                                                        : m_grainPipeline.Get());
        std::array<f32, kChunkConstantWords> constants{}; // color origin 0: the instances have their own
        constants[0] = context.cameraPosition.x / voxel::kDefaultVoxelSize;
        constants[1] = context.cameraPosition.y / voxel::kDefaultVoxelSize;
        constants[2] = context.cameraPosition.z / voxel::kDefaultVoxelSize;
        constants[3] = set->blend;
        cmd->SetGraphicsRoot32BitConstants(kRootChunkConstants, kChunkConstantWords, constants.data(), 0);
        const D3D12_VERTEX_BUFFER_VIEW view{buffer.resource->GetGPUVirtualAddress(),
                                            static_cast<UINT>(set->count * sizeof(RubbleInstance)), sizeof(RubbleInstance)};
        cmd->IASetVertexBuffers(0, 1, &view);
        cmd->DrawIndexedInstanced(36, set->count, 0, 0, 0);
    }
}

void ChunkRenderer::RememberPoses() {
    for (auto& [id, object] : m_objects) {
        object.before = object.transform;
    }
    m_rubble.blendBefore = m_rubble.blend;
}

void ChunkRenderer::RecordMotion(ID3D12GraphicsCommandList* cmd, dx12::UploadRing& ring, const MotionContext& context) const {
    if (!m_quadIndexBufferReady) {
        return;
    }
    struct MotionFrameGpu {
        XMFLOAT4X4 viewProjection, viewProjectionNoJitter, prevViewProjectionNoJitter;
        f32 halfSize[2];
        f32 voxelSize;
        f32 padding;
    };
    const auto frame = ring.Allocate(sizeof(MotionFrameGpu), D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT);
    if (!frame) {
        return; // everything counts as standing still in this frame
    }
    MotionFrameGpu gpu{};
    XMStoreFloat4x4(&gpu.viewProjection, XMMatrixTranspose(XMLoadFloat4x4(&context.viewProjection)));
    XMStoreFloat4x4(&gpu.viewProjectionNoJitter, XMMatrixTranspose(XMLoadFloat4x4(&context.viewProjectionNoJitter)));
    XMStoreFloat4x4(&gpu.prevViewProjectionNoJitter, XMMatrixTranspose(XMLoadFloat4x4(&context.prevViewProjectionNoJitter)));
    gpu.halfSize[0] = static_cast<f32>(context.width) * 0.5f;
    gpu.halfSize[1] = static_cast<f32>(context.height) * 0.5f;
    gpu.voxelSize = voxel::kDefaultVoxelSize;
    std::memcpy(frame->cpu, &gpu, sizeof(gpu));

    constexpr UINT kMotionFrame = 0, kMotionObject = 1, kMotionWords = 24;
    const D3D12_INDEX_BUFFER_VIEW ibv = QuadIndexBufferView();
    cmd->SetGraphicsRootSignature(m_motionRootSignature.Get());
    cmd->SetGraphicsRootConstantBufferView(kMotionFrame, frame->gpu);
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    cmd->IASetIndexBuffer(&ibv);
    cmd->SetPipelineState(m_motionPipeline.Get());

    const Frustum frustum = Frustum::FromViewProjection(XMLoadFloat4x4(&context.viewProjection));
    constexpr f64 kVoxel = static_cast<f64>(voxel::kDefaultVoxelSize);
    using Rows = std::array<f32, 12>;
    // Mesh-local meters -> meters relative to a camera.
    const auto place = [](const ObjectTransform& t, const voxel::ChunkCoord& chunk, const XMFLOAT3& camera) {
        const auto rotation = RotationOf(t.rotation);
        const voxel::VoxelCoord o = voxel::ChunkOrigin(chunk);
        const std::array<f64, 3> origin{o.x * kVoxel, o.y * kVoxel, o.z * kVoxel};
        const std::array<f64, 3> eye{camera.x, camera.y, camera.z};
        Rows rows{};
        for (size_t i = 0; i < 3; ++i) {
            const auto& r = rotation[i];
            for (size_t j = 0; j < 3; ++j) {
                rows[i * 4 + j] = static_cast<f32>(r[j]);
            }
            rows[i * 4 + 3] = static_cast<f32>(t.position[i] + r[0] * origin[0] + r[1] * origin[1] + r[2] * origin[2] - eye[i]);
        }
        return rows;
    };
    for (const auto& [id, object] : m_objects) {
        if (!object.transform || !object.before) {
            continue;
        }
        const ObjectTransform& now = *object.transform;
        const ObjectTransform& before = *object.before;
        const XMFLOAT4 &q = now.rotation, &p = before.rotation;
        if (now.position == before.position && q.x == p.x && q.y == p.y && q.z == p.z && q.w == p.w) {
            continue; // stands still: the camera's motion is all there is
        }
        for (const Object::Mesh& part : object.meshes) {
            if (part.index == UINT32_MAX) {
                continue;
            }
            const GpuMesh& mesh = m_meshes[part.index];
            std::array<Rows, 2> rows{place(now, part.coord, context.cameraPosition), {}};
            // A ball around its bounds is enough to leave out what is not in the picture.
            std::array<f32, 3> middle{}, center{};
            f32 radius = 0.0f;
            for (size_t i = 0; i < 3; ++i) {
                middle[i] = static_cast<f32>(mesh.boundsMin[i] + mesh.boundsMax[i]) * 0.5f * voxel::kDefaultVoxelSize;
                const f32 half = static_cast<f32>(mesh.boundsMax[i] - mesh.boundsMin[i]) * 0.5f * voxel::kDefaultVoxelSize;
                radius += half * half;
            }
            radius = std::sqrt(radius);
            for (size_t i = 0; i < 3; ++i) {
                const f32* row = rows[0].data() + i * 4;
                center[i] = row[0] * middle[0] + row[1] * middle[1] + row[2] * middle[2] + row[3];
            }
            if (!frustum.Intersects({center[0], center[1], center[2]}, {radius, radius, radius})) {
                continue;
            }
            rows[1] = place(before, part.coord, context.prevCameraPosition);
            const D3D12_VERTEX_BUFFER_VIEW view{m_meshPool->Address(mesh.allocation), static_cast<UINT>(mesh.allocation.size),
                                                sizeof(voxel::ChunkVertex)};
            static_assert(sizeof(rows) == kMotionWords * sizeof(u32));
            cmd->IASetVertexBuffers(0, 1, &view);
            cmd->SetGraphicsRoot32BitConstants(kMotionObject, kMotionWords, rows.data(), 0);
            cmd->DrawIndexedInstanced(mesh.quadCount * voxel::kIndicesPerQuad, 1, 0, 0, 0);
        }
    }

    // Fire and smoke are left out: they have only one pose.
    if (m_rubble.count > 0) {
        const RubbleBuffer& buffer = m_rubble.buffers[m_rubble.current];
        std::array<Rows, 2> rows{};
        const auto put = [](Rows& to, const XMFLOAT3& camera, f32 blend) {
            to[0] = camera.x / voxel::kDefaultVoxelSize;
            to[1] = camera.y / voxel::kDefaultVoxelSize;
            to[2] = camera.z / voxel::kDefaultVoxelSize;
            to[3] = blend;
        };
        put(rows[0], context.cameraPosition, m_rubble.blend);
        put(rows[1], context.prevCameraPosition, m_rubble.blendBefore);
        const D3D12_VERTEX_BUFFER_VIEW view{buffer.resource->GetGPUVirtualAddress(),
                                            static_cast<UINT>(m_rubble.count * sizeof(RubbleInstance)), sizeof(RubbleInstance)};
        cmd->SetPipelineState(m_grainMotionPipeline.Get());
        cmd->IASetVertexBuffers(0, 1, &view);
        cmd->SetGraphicsRoot32BitConstants(kMotionObject, kMotionWords, rows.data(), 0);
        cmd->DrawIndexedInstanced(36, m_rubble.count, 0, 0, 0);
    }
}

D3D12_INDEX_BUFFER_VIEW ChunkRenderer::QuadIndexBufferView() const {
    return {m_quadIndexBuffer->GetGPUVirtualAddress(), static_cast<UINT>(kIndexBufferBytes), DXGI_FORMAT_R32_UINT};
}

ChunkRenderer::Object& ChunkRenderer::FindOrAddObject(RenderObjectId id) {
    const auto [it, added] = m_objects.try_emplace(id);
    if (added) {
        if (m_freeObjectSlots.empty()) {
            it->second.slot = m_objectSlots++;
        } else {
            it->second.slot = m_freeObjectSlots.back();
            m_freeObjectSlots.pop_back();
        }
    }
    return it->second;
}

D3D12_RAYTRACING_INSTANCE_DESC ChunkRenderer::StaticInstance(const GpuMesh& mesh) const {
    D3D12_RAYTRACING_INSTANCE_DESC instance{};
    if (mesh.key.object != kWorldObject || mesh.blas == 0) {
        return instance; // without a structure it is inactive
    }
    // Mesh positions are in voxels: scaled by the voxel size, then placed relative to the anchor.
    constexpr f64 kVoxel = static_cast<f64>(voxel::kDefaultVoxelSize);
    const voxel::VoxelCoord o = voxel::ChunkOrigin(mesh.key.coord);
    instance.Transform[0][0] = instance.Transform[1][1] = instance.Transform[2][2] = voxel::kDefaultVoxelSize;
    instance.Transform[0][3] = static_cast<f32>(o.x * kVoxel - m_instanceAnchor[0]);
    instance.Transform[1][3] = static_cast<f32>(o.y * kVoxel - m_instanceAnchor[1]);
    instance.Transform[2][3] = static_cast<f32>(o.z * kVoxel - m_instanceAnchor[2]);
    instance.InstanceMask = 0xFF;
    instance.Flags = D3D12_RAYTRACING_INSTANCE_FLAG_TRIANGLE_CULL_DISABLE;
    instance.AccelerationStructure = mesh.blas;
    return instance;
}

void ChunkRenderer::NoteIndex(MeshKey key, u32 index) {
    if (key.object == kWorldObject) {
        return;
    }
    if (const auto it = m_objects.find(key.object); it != m_objects.end()) {
        if (const auto mesh = std::ranges::find(it->second.meshes, key.coord, &Object::Mesh::coord); mesh != it->second.meshes.end()) {
            mesh->index = index;
        }
    }
}

void ChunkRenderer::NoteChanged(u32 index) {
    const GpuMesh& mesh = m_meshes[index];
    const auto pack = [](const std::array<u32, 3>& v) { return v[0] | (v[1] << 8) | (v[2] << 16); };
    const voxel::VoxelCoord o = voxel::ChunkOrigin(mesh.key.coord);
    m_records.Set(index, {.vertices = m_meshPool->Address(mesh.allocation),
                          .vertexBytes = static_cast<u32>(mesh.allocation.size),
                          .object = mesh.object,
                          .origin = {o.x, o.y, o.z},
                          .boundsMin = pack(mesh.boundsMin),
                          .boundsMax = pack(mesh.boundsMax),
                          .faceStart = mesh.faceStart});
    if (!m_rayTracing) {
        return;
    }
    voxel::VoxelCoord color = o;
    if (mesh.key.object != kWorldObject) {
        if (const auto it = m_objects.find(mesh.key.object); it != m_objects.end() && it->second.transform) {
            const voxel::VoxelCoord& c = it->second.transform->colorOrigin;
            color = {o.x + c.x, o.y + c.y, o.z + c.z};
        }
    }
    m_instances.Set(index, {mesh.allocation.page < kMaxPageViews ? mesh.allocation.page : UINT32_MAX,
                            static_cast<u32>(mesh.allocation.offset), mesh.quadCount, 0, {color.x, color.y, color.z}, 0});
    D3D12_RAYTRACING_INSTANCE_DESC instance = StaticInstance(mesh);
    instance.InstanceID = index & 0xFFFFFFu;
    m_staticInstances.Set(index, instance);
}

bool ChunkRenderer::SyncTables(ID3D12GraphicsCommandList* cmd, dx12::UploadRing& ring, const std::array<f64, 3>& anchor,
                               u64 releaseFence, u64 completedFence) {
    if (m_rayTracing) {
        for (const MeshKey& key : m_rayTracing->TakeChanged()) {
            if (const auto it = m_meshIndex.find(key); it != m_meshIndex.end()) {
                m_meshes[it->second].blas = m_rayTracing->BlasAddress(key);
                NoteChanged(it->second);
            }
        }
        if (anchor != m_instanceAnchor) {
            m_instanceAnchor = anchor;
            for (u32 i = 0; i < m_meshes.size(); ++i) {
                NoteChanged(i);
            }
        }
    }
    m_tablesReady = m_meshes.empty() || (m_records.Flush(cmd, ring, releaseFence, completedFence) &&
                                         (!m_rayTracing || (m_instances.Flush(cmd, ring, releaseFence, completedFence) &&
                                                            m_staticInstances.Flush(cmd, ring, releaseFence, completedFence))));
    if (!m_tablesReady) {
        NOVA_LOG_WARN("Upload ring exhausted; skipping chunk drawing this frame");
    }
    return m_tablesReady;
}

void ChunkRenderer::GatherMovingInstances(const std::array<f64, 3>& anchor,
                                          std::vector<D3D12_RAYTRACING_INSTANCE_DESC>& out) const {
    out.clear();
    if (!m_rayTracing) {
        return;
    }
    constexpr f64 kVoxel = static_cast<f64>(voxel::kDefaultVoxelSize);
    for (const auto& [id, object] : m_objects) {
        if (!object.transform) {
            continue; // not placed yet
        }
        const auto rotation = RotationOf(object.transform->rotation);
        for (const Object::Mesh& mesh : object.meshes) {
            if (mesh.index == UINT32_MAX || m_meshes[mesh.index].blas == 0) {
                continue;
            }
            const voxel::VoxelCoord local = voxel::ChunkOrigin(mesh.coord);
            const std::array<f64, 3> origin{local.x * kVoxel, local.y * kVoxel, local.z * kVoxel};
            D3D12_RAYTRACING_INSTANCE_DESC instance{};
            for (size_t i = 0; i < 3; ++i) {
                const auto& r = rotation[i];
                for (size_t j = 0; j < 3; ++j) {
                    instance.Transform[i][j] = static_cast<f32>(r[j] * kVoxel);
                }
                instance.Transform[i][3] = static_cast<f32>(object.transform->position[i] + r[0] * origin[0] + r[1] * origin[1] +
                                                            r[2] * origin[2] - anchor[i]);
            }
            instance.InstanceID = mesh.index & 0xFFFFFFu;
            instance.InstanceMask = 0xFF;
            instance.Flags = D3D12_RAYTRACING_INSTANCE_FLAG_TRIANGLE_CULL_DISABLE;
            instance.AccelerationStructure = m_meshes[mesh.index].blas;
            out.push_back(instance);
        }
    }
}

void ChunkRenderer::CullFirst(ID3D12GraphicsCommandList* cmd, dx12::UploadRing& ring, const ChunkDrawContext& context, u32 width,
                              u32 height, u32 frameSlot, u64 releaseFence, u64 completedFence) {
    m_cullReady = false;
    if (!m_tablesReady || m_meshes.empty()) {
        return;
    }
    const auto objects = ring.Allocate(u64{m_objectSlots} * sizeof(ObjectGpu), 256);
    if (!objects) {
        NOVA_LOG_WARN("Upload ring exhausted; skipping chunk drawing this frame");
        return;
    }
    auto* gpu = static_cast<ObjectGpu*>(objects->cpu);
    std::memset(gpu, 0, u64{m_objectSlots} * sizeof(ObjectGpu));
    constexpr f64 kVoxel = static_cast<f64>(voxel::kDefaultVoxelSize);
    const std::array<f64, 3> camera{context.cameraPosition.x, context.cameraPosition.y, context.cameraPosition.z};
    ObjectGpu world{.placed = 1};
    for (size_t i = 0; i < 3; ++i) {
        // Chunk origins are exact integers relative to a voxel at the camera; only the rest is rounded.
        world.anchor[i] = static_cast<i32>(std::floor(camera[i] / kVoxel));
        world.rows[i * 4 + i] = 1.0f;
        world.rows[i * 4 + 3] = static_cast<f32>(world.anchor[i] * kVoxel - camera[i]);
    }
    gpu[0] = world;
    for (const auto& [id, object] : m_objects) {
        if (!object.transform) {
            continue;
        }
        const ObjectTransform& t = *object.transform;
        ObjectGpu o{.colorOrigin = {t.colorOrigin.x, t.colorOrigin.y, t.colorOrigin.z}, .placed = 1};
        const auto rotation = RotationOf(t.rotation);
        for (size_t i = 0; i < 3; ++i) {
            for (size_t j = 0; j < 3; ++j) {
                o.rows[i * 4 + j] = static_cast<f32>(rotation[i][j]);
            }
            o.rows[i * 4 + 3] = static_cast<f32>(t.position[i] - camera[i]);
        }
        gpu[object.slot] = o;
    }
    m_cullReady = m_culler->RecordFirst(cmd, ring,
                                        {.meshes = m_records.Address(),
                                         .objects = objects->gpu,
                                         .meshCount = static_cast<u32>(m_meshes.size()),
                                         .viewProjection = context.viewProjectionCameraRelative,
                                         .width = width,
                                         .height = height,
                                         .frameSlot = frameSlot,
                                         .releaseFence = releaseFence,
                                         .completedFence = completedFence});
    const ChunkCuller::Stats& seen = m_culler->LastStats();
    m_stats.chunksDrawn = seen.drawn;
    m_stats.chunksHidden = seen.hidden;
    m_stats.chunksCulled = seen.outside;
    m_stats.trianglesDrawn = seen.triangles;
}

void ChunkRenderer::CullSecond(ID3D12GraphicsCommandList* cmd, D3D12_GPU_DESCRIPTOR_HANDLE depthSrv) {
    if (m_cullReady) {
        m_culler->RecordSecond(cmd, depthSrv);
    }
}

} // namespace nova
