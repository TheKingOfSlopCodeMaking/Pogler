#pragma once

#include <array>

#include <DirectXMath.h>

#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <optional>
#include <string>
#include <vector>

#include "Core/Error.h"
#include "Core/Types.h"
#include "Voxel/ChunkMesher.h"
#include "Voxel/Coordinates.h"
#include "Voxel/LightCells.h"
#include "Voxel/Materials.h"
#include "Renderer/DisplayOptions.h"
#include "Renderer/ObjectTransform.h"
#include "Renderer/RubbleInstance.h"
#include "Renderer/ScreenImage.h"
#include "Renderer/RiverRenderer.h"
#include "Water/WaterMesher.h"

// D3D12 interfaces (declared globally, matching <d3d12.h>; this header does not include it).
struct ID3D12Device;
struct ID3D12CommandQueue;
struct ID3D12DescriptorHeap;
struct ID3D12GraphicsCommandList;

namespace nova {

struct RendererDesc {
    void* nativeWindowHandle = nullptr; // HWND
    u32 width = 0;
    u32 height = 0;
    bool vsync = true;
    bool enableDebugLayer = false;
    bool enableGpuValidation = false;
    bool useWarpAdapter = false;
    std::filesystem::path shaderDirectory; // where the compiled .cso files live
    bool enableRayTracing = true;          // use DXR when the device supports it
    std::filesystem::path libraryDirectory; // where the DLSS libraries live
};

// Everything the renderer needs to draw one frame. Built by the runtime each frame; the
// renderer keeps no reference to game objects.
struct FrameView {
    // Camera-relative view-projection (camera at the origin; see Camera::ViewProjectionCameraRelative),
    // row-vector convention, not transposed.
    DirectX::XMFLOAT4X4 viewProjectionCameraRelative{};
    DirectX::XMFLOAT3 cameraPosition{}; // world space, meters
    // The camera once more, for frame generation: its projection (not transposed), directions and lens.
    DirectX::XMFLOAT4X4 projection{};
    DirectX::XMFLOAT3 cameraRight{1.0f, 0.0f, 0.0f};
    DirectX::XMFLOAT3 cameraForward{0.0f, 0.0f, 1.0f};
    f32 cameraFovY = 1.2f; // radians
    f32 cameraNear = 0.01f;
    bool inMenu = false; // the game's menu covers the picture: no frames are generated
    f32 timeSeconds = 0.0f;
    DirectX::XMFLOAT3 skyColor{0.45f, 0.62f, 0.85f};      // linear RGB; horizon and fog color
    DirectX::XMFLOAT3 sunDirection{0.35f, -0.85f, 0.40f}; // direction light travels (normalized by renderer)
    f32 fogDensity = 0.045f;                              // per meter; hides the streaming edge
    DirectX::XMFLOAT3 zenithColor{0.16f, 0.33f, 0.72f};   // linear; sky straight up
    f32 sunIntensity = 2.6f;                              // HDR sun brightness (lighting and sky)
    DirectX::XMFLOAT3 sunColor{1.00f, 0.93f, 0.80f};      // linear; at night the "sun" is the moon
    f32 stars = 0.0f;                                     // 0 = none .. 1 = a clear night
    f32 clouds = 0.0f;                                    // 0 = none .. 1 = overcast
    DirectX::XMFLOAT3 cloudDark{0.5f, 0.55f, 0.65f};      // linear; the shaded side of the clouds
    DirectX::XMFLOAT3 cloudGlow{1.0f, 1.0f, 1.0f};        // and where the sun lights them
    std::optional<RiverLook> river;
    std::vector<FlashLight> flashes; // brightest first; at most kMaxFlashLights are used
    f32 exposure = 0.8f;                                  // scene color scale before tone mapping
    f32 ssaoRadius = 0.5f;                                // meters
    f32 ssaoStrength = 2.0f;                              // 0 = off
    f32 bloomThreshold = 1.5f;                            // HDR brightness where bloom starts
    f32 bloomIntensity = 0.06f;
    bool rayTracedShadows = true; // trace sun shadows with DXR when available (else shadow map)
    bool indirectLight = true;    // light volume (glowing materials, bounces); else a constant sky light
    std::optional<DirectX::XMFLOAT3> lightCenter; // center of the light volume (default: the camera)
    // Debug view: 0 = normal, 1 = SSAO only, 2 = bloom only, 3 = TAA off.
    u8 debugView = 0;
    bool drawCrosshair = false;
    // Pictures instead of the world, drawn in this order (the main menu). Empty = show the world.
    std::vector<ScreenImage> images;
};

struct GpuInfo {
    std::string adapterName;
    u64 dedicatedVideoMemoryBytes = 0;
    std::string featureLevel;
    std::string shaderModel;
    bool raytracingSupported = false;
    bool meshShadersSupported = false;
    bool tearingSupported = false;
    bool debugLayerActive = false;
    bool software = false;
};

struct RenderStats {
    u32 chunksResident = 0;
    u32 chunksDrawn = 0;
    u32 chunksCulled = 0; // outside the view
    u32 chunksHidden = 0; // behind other things
    u64 trianglesDrawn = 0;
    u64 chunkMeshBytes = 0;         // vertex data in use
    u64 chunkMeshBytesReserved = 0; // VRAM committed for mesh pool pages
    u32 pendingUploads = 0;
    u64 bytesUploaded = 0; // this frame
    u32 waterChunksDrawn = 0;
    u64 waterQuadsDrawn = 0;
    u32 rtBlasCount = 0;       // ray tracing: built bottom-level structures
    u32 rtInstances = 0;       // instances in this frame's top-level structure (0 = not traced)
    u64 rtBlasBytes = 0;       // acceleration structure memory in use
    u64 rtBlasReserved = 0;    // video memory reserved for them
    u64 rtBlasReservedPeak = 0;
    u32 rtPendingBuilds = 0;
    u64 rtCompactions = 0;          // BLAS compacted so far
    u64 rtBytesSavedByCompaction = 0;
    // Timing. GPU values come from timestamp queries and lag a few frames (0 if unavailable).
    f32 cpuWaitMs = 0.0f;   // waiting for the swap chain / the frame's fence (GPU or vsync bound)
    f32 cpuRecordMs = 0.0f; // recording and submitting the frame
    f32 cpuUploadMs = 0.0f; // parts of that: meshes, acceleration structures of new ones,
    f32 cpuSceneMs = 0.0f;  // the instances for ray tracing,
    f32 cpuDrawMs = 0.0f;   // and the passes
    f32 gpuFrameMs = 0.0f;
    std::array<f32, 10> gpuPassMs{}; // GpuTimer::Pass order; names from Renderer::GpuPassName
    u32 generatedFrames = 0; // shown before this one (DLSS frame generation)
    Extent2D renderSize;     // the scene was drawn at
};

// Direct3D 12 renderer front end.
//
// Frame pacing: kFramesInFlight frames may be queued on the GPU. Each in-flight frame owns
// its command allocator; before reusing one the CPU waits on that frame's fence value.
// The swap chain's frame-latency waitable object bounds how far ahead the CPU can run.
// What an immediate-mode UI backend (Dear ImGui's DX12 backend) needs from the renderer.
struct UiBackendInfo {
    ID3D12Device* device = nullptr;
    ID3D12CommandQueue* queue = nullptr;
    ID3D12DescriptorHeap* shaderHeap = nullptr; // shader-visible CBV/SRV/UAV heap
    u32 backBufferFormat = 0;                           // DXGI_FORMAT
    u32 framesInFlight = 0;
};

class Renderer {
public:
    static constexpr DirectX::XMFLOAT3 kLightVolumeMeters{25.6f, 12.8f, 25.6f};
    static constexpr u32 kFramesInFlight = 2;
    // Chunk mesh bytes copied to the GPU per frame at most (one mesh always goes through).
    static constexpr u64 kUploadBudgetBytesPerFrame = 8ull * 1024 * 1024;

    static Result<std::unique_ptr<Renderer>> Create(const RendererDesc& desc);
    ~Renderer(); // waits for the GPU before releasing resources

    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    void Resize(u32 width, u32 height);
    void RenderFrame(const FrameView& view);

    // Material table used to color voxels (uploaded every frame; it is tiny).
    void SetMaterials(const voxel::MaterialRegistry& materials);
    // Queues a chunk mesh for upload, replacing any previous mesh of that chunk.
    void UploadChunkMesh(voxel::ChunkCoord coord, voxel::ChunkMeshData&& mesh);
    void RemoveChunkMesh(voxel::ChunkCoord coord);
    // What indirect light sees of a chunk (nullptr = only air).
    void SetChunkLightCells(voxel::ChunkCoord coord, std::shared_ptr<const voxel::ChunkLightCells> cells);

    // Movable voxel objects (physics debris): meshes in object-local chunk coordinates plus
    // a transform updated every frame.
    void UploadObjectMesh(RenderObjectId object, voxel::ChunkCoord localChunk, voxel::ChunkMeshData&& mesh);
    void SetObjectTransform(RenderObjectId object, const ObjectTransform& transform);
    void RemoveObjectMesh(RenderObjectId object, voxel::ChunkCoord localChunk); // one that has nothing to show any more
    void RemoveObject(RenderObjectId object);
    // Whether meshes of the objects numbered from..to still wait for their upload.
    [[nodiscard]] bool HasPendingUploads(RenderObjectId from, RenderObjectId to) const;
    // Small boxes of rubble (at most once per frame), and how far to blend from their previous poses.
    void SetRubble(std::span<const RubbleInstance> grains);
    void SetRubbleBlend(f32 blend);
    // Boxes of fire and smoke, at their present poses (at most once per frame).
    void SetParticles(std::span<const RubbleInstance> particles);

    // Transparent water surfaces, one mesh per chunk (empty mesh = remove).
    void UploadWaterMesh(voxel::ChunkCoord coord, water::WaterMeshData&& mesh);
    void RemoveWaterMesh(voxel::ChunkCoord coord);

    // Copies a picture (8-bit RGBA) to the GPU for FrameView::images and returns its number. Waits for
    // the GPU: meant for start-up.
    Result<u32> CreateImage(u32 width, u32 height, std::span<const u8> rgba);
    // A picture whose content changes (see ImagePass::AddVideo), and its next frame as NV12.
    Result<u32> CreateVideo(u32 width, u32 height, bool bt709, bool fullRange);
    void SetVideoFrame(u32 image, std::vector<u8> nv12);

    // Captures the next rendered frame to a 24-bit BMP file (stalls that one frame until the GPU
    // finishes; meant for tests and tooling, not per-frame use).
    void RequestScreenshot(std::filesystem::path path);
    [[nodiscard]] bool ScreenshotPending() const;

    // DLSS, frame generation, render scale and HDR. Takes effect with the next frame; what needs other render
    // targets waits for the GPU once. What this computer cannot do is left out (see Support).
    void SetDisplayOptions(const DisplayOptions& options);
    [[nodiscard]] const DisplaySupport& Support() const;
    // Looks at the screen again: HDR may have been switched on or off in Windows, or the window moved.
    void RefreshDisplaySupport();

    void SetVSync(bool enabled);
    [[nodiscard]] bool VSync() const;
    [[nodiscard]] const GpuInfo& GetGpuInfo() const;
    [[nodiscard]] bool RayTracingAvailable() const;

    // UI integration: the backend info, descriptor slots in the shader-visible heap (handles as
    // raw pointer values), and a callback recording the UI into the back buffer after the
    // overlay (render target bound, no depth buffer). An empty callback removes it.
    [[nodiscard]] UiBackendInfo GetUiBackendInfo() const;
    bool AllocateShaderDescriptor(u64& cpuHandle, u64& gpuHandle);
    void FreeShaderDescriptor(u64 cpuHandle);
    void SetUiCallback(std::function<void(ID3D12GraphicsCommandList*)> callback);
    // Until everything drawn so far is finished. The backend has to wait before it frees what it draws with.
    void WaitForGpu();
    [[nodiscard]] const RenderStats& LastFrameStats() const;
    // Name of a RenderStats::gpuPassMs entry.
    [[nodiscard]] static const char* GpuPassName(u32 pass);
    [[nodiscard]] u64 FramesRendered() const;

private:
    struct Impl;
    explicit Renderer(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m_impl;
};

} // namespace nova
