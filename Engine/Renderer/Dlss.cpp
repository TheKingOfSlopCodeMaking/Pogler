#include "Renderer/Dlss.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

#include "Core/Log.h"

#if NOVA_DLSS
#include <nvsdk_ngx.h>
#include <nvsdk_ngx_helpers.h>
#include <nvsdk_ngx_helpers_dlssg.h>
#endif

using namespace DirectX;

namespace nova {

#if NOVA_DLSS

namespace {

// Names this program towards the driver (any fixed number of this form will do).
constexpr const char* kProjectId = "6d1b8a52-3f0e-4c77-9b64-0f5f1c2a7e90";
constexpr const char* kEngineVersion = "0.1";

std::string Describe(NVSDK_NGX_Result result) {
    const wchar_t* text = GetNGXResultAsString(result);
    std::string out;
    for (; text && *text; ++text) {
        out += *text < 128 ? static_cast<char>(*text) : '?';
    }
    return std::format("0x{:08X} {}", static_cast<u32>(result), out);
}

NVSDK_NGX_PerfQuality_Value QualityOf(DlssMode mode) {
    switch (mode) {
    case DlssMode::Balanced: return NVSDK_NGX_PerfQuality_Value_Balanced;
    case DlssMode::Performance: return NVSDK_NGX_PerfQuality_Value_MaxPerf;
    case DlssMode::UltraPerformance: return NVSDK_NGX_PerfQuality_Value_UltraPerformance;
    case DlssMode::Native: return NVSDK_NGX_PerfQuality_Value_DLAA;
    case DlssMode::Quality:
    case DlssMode::Off: break;
    }
    return NVSDK_NGX_PerfQuality_Value_MaxQuality;
}

void Put(float (&to)[4][4], const XMMATRIX& m) {
    XMFLOAT4X4 rows;
    XMStoreFloat4x4(&rows, m);
    static_assert(sizeof(to) == sizeof(rows));
    std::memcpy(to, &rows, sizeof(rows));
}

void Put(float (&to)[3], const XMFLOAT3& v) {
    to[0] = v.x;
    to[1] = v.y;
    to[2] = v.z;
}

} // namespace

struct Dlss::Impl {
    ID3D12Device* device = nullptr;
    NVSDK_NGX_Parameter* capabilities = nullptr;
    NVSDK_NGX_Parameter* parameters = nullptr;
    NVSDK_NGX_Handle* upscaler = nullptr;
    NVSDK_NGX_Handle* generator = nullptr;

    ~Impl() {
        if (upscaler) {
            NVSDK_NGX_D3D12_ReleaseFeature(upscaler);
        }
        if (generator) {
            NVSDK_NGX_D3D12_ReleaseFeature(generator);
        }
        if (parameters) {
            NVSDK_NGX_D3D12_DestroyParameters(parameters);
        }
        if (capabilities) {
            NVSDK_NGX_D3D12_DestroyParameters(capabilities);
        }
        NVSDK_NGX_D3D12_Shutdown1(device);
    }

    [[nodiscard]] i32 Number(const char* name) const {
        int value = 0;
        return NVSDK_NGX_SUCCEED(capabilities->Get(name, &value)) ? value : 0;
    }
};

std::unique_ptr<Dlss> Dlss::Create(ID3D12Device* device, const std::filesystem::path& library) {
    auto dlss = std::unique_ptr<Dlss>(new Dlss(nullptr));
    Support& support = dlss->m_support;
    support.upscalingNote = "Needs an NVIDIA GeForce RTX graphics card.";
    support.generationNote = "Needs a GeForce RTX 40 or 50 graphics card.";

    const std::wstring folder = library.wstring();
    const wchar_t* folders[] = {folder.c_str()};
    NVSDK_NGX_FeatureCommonInfo info{};
    info.PathListInfo.Path = folders;
    info.PathListInfo.Length = 1;
    const NVSDK_NGX_Result started = NVSDK_NGX_D3D12_Init_with_ProjectID(kProjectId, NVSDK_NGX_ENGINE_TYPE_CUSTOM, kEngineVersion,
                                                                        folder.c_str(), device, &info);
    if (NVSDK_NGX_FAILED(started)) {
        NOVA_LOG_INFO("DLSS: not available ({})", Describe(started));
        return dlss;
    }
    auto impl = std::make_unique<Impl>();
    impl->device = device;
    NVSDK_NGX_Result asked = NVSDK_NGX_D3D12_GetCapabilityParameters(&impl->capabilities);
    if (NVSDK_NGX_SUCCEED(asked)) {
        asked = NVSDK_NGX_D3D12_AllocateParameters(&impl->parameters);
    }
    if (NVSDK_NGX_FAILED(asked)) {
        NOVA_LOG_WARN("DLSS: not available ({})", Describe(asked));
        return dlss;
    }

    support.upscaling = impl->Number(NVSDK_NGX_Parameter_SuperSampling_Available) != 0;
    if (!support.upscaling && impl->Number(NVSDK_NGX_Parameter_SuperSampling_NeedsUpdatedDriver) != 0) {
        support.upscalingNote = std::format("Needs a newer NVIDIA driver ({}.{:02} or later).",
                                            impl->Number(NVSDK_NGX_Parameter_SuperSampling_MinDriverVersionMajor),
                                            impl->Number(NVSDK_NGX_Parameter_SuperSampling_MinDriverVersionMinor));
    }
    if (impl->Number(NVSDK_NGX_Parameter_FrameGeneration_Available) != 0) {
        support.maxGeneratedFrames = static_cast<u32>(std::clamp(impl->Number(NVSDK_NGX_DLSSG_Parameter_MultiFrameCountMax), 1, 3));
    } else if (impl->Number(NVSDK_NGX_Parameter_FrameGeneration_NeedsUpdatedDriver) != 0) {
        support.generationNote = std::format("Needs a newer NVIDIA driver ({}.{:02} or later).",
                                             impl->Number(NVSDK_NGX_Parameter_FrameGeneration_MinDriverVersionMajor),
                                             impl->Number(NVSDK_NGX_Parameter_FrameGeneration_MinDriverVersionMinor));
    } else if (support.upscaling) {
        support.generationNote = "Needs an RTX 40/50 card, and GPU scheduling switched on in Windows (Display, Graphics).";
    }
    NOVA_LOG_INFO("DLSS: upscaling {}, frame generation {} (results 0x{:08X}, 0x{:08X})", support.upscaling ? "available" : "not available",
                  support.maxGeneratedFrames == 0 ? std::string("not available") : std::format("up to {}x", support.maxGeneratedFrames + 1),
                  static_cast<u32>(impl->Number(NVSDK_NGX_Parameter_SuperSampling_FeatureInitResult)),
                  static_cast<u32>(impl->Number(NVSDK_NGX_Parameter_FrameGeneration_FeatureInitResult)));
    dlss->m_impl = std::move(impl);
    return dlss;
}

Extent2D Dlss::RenderSize(DlssMode mode, Extent2D output) const {
    if (mode == DlssMode::Off || mode == DlssMode::Native || !m_impl) {
        return output;
    }
    unsigned int width = 0, height = 0, maxWidth = 0, maxHeight = 0, minWidth = 0, minHeight = 0;
    float sharpness = 0.0f;
    const NVSDK_NGX_Result asked = NGX_DLSS_GET_OPTIMAL_SETTINGS(m_impl->capabilities, output.width, output.height, QualityOf(mode), &width, &height,
                                                                &maxWidth, &maxHeight, &minWidth, &minHeight, &sharpness);
    if (NVSDK_NGX_FAILED(asked) || width == 0 || height == 0) {
        // The sizes the modes are known for.
        const f32 scale = mode == DlssMode::Quality       ? 1.0f / 1.5f
                          : mode == DlssMode::Balanced    ? 0.58f
                          : mode == DlssMode::Performance ? 0.5f
                                                          : 1.0f / 3.0f;
        width = static_cast<u32>(std::lround(static_cast<f32>(output.width) * scale));
        height = static_cast<u32>(std::lround(static_cast<f32>(output.height) * scale));
    }
    return {std::clamp(width, 1u, output.width), std::clamp(height, 1u, output.height)};
}

void Dlss::ReleaseUpscaler() {
    if (m_impl && m_impl->upscaler) {
        NVSDK_NGX_D3D12_ReleaseFeature(std::exchange(m_impl->upscaler, nullptr));
    }
}

void Dlss::ReleaseGenerator() {
    if (m_impl && m_impl->generator) {
        NVSDK_NGX_D3D12_ReleaseFeature(std::exchange(m_impl->generator, nullptr));
    }
}

Result<void> Dlss::CreateUpscaler(ID3D12GraphicsCommandList* cmd, DlssMode mode, Extent2D render, Extent2D output) {
    ReleaseUpscaler();
    if (!m_support.upscaling) {
        return MakeError("DLSS is not available");
    }
    NVSDK_NGX_DLSS_Create_Params create{};
    create.Feature.InWidth = render.width;
    create.Feature.InHeight = render.height;
    create.Feature.InTargetWidth = output.width;
    create.Feature.InTargetHeight = output.height;
    create.Feature.InPerfQualityValue = QualityOf(mode);
    // The scene is linear HDR without an exposure of its own; the motion is that of the small picture.
    create.InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_IsHDR | NVSDK_NGX_DLSS_Feature_Flags_MVLowRes |
                                  NVSDK_NGX_DLSS_Feature_Flags_DepthInverted | NVSDK_NGX_DLSS_Feature_Flags_AutoExposure;
    const NVSDK_NGX_Result made = NGX_D3D12_CREATE_DLSS_EXT(cmd, 1, 1, &m_impl->upscaler, m_impl->parameters, &create);
    if (NVSDK_NGX_FAILED(made)) {
        m_impl->upscaler = nullptr;
        return MakeError("DLSS could not be started: {}", Describe(made));
    }
    NOVA_LOG_INFO("DLSS {}: {}x{} -> {}x{}", ToString(mode), render.width, render.height, output.width, output.height);
    return {};
}

Result<void> Dlss::CreateGenerator(ID3D12GraphicsCommandList* cmd, DXGI_FORMAT format, Extent2D render, Extent2D output) {
    ReleaseGenerator();
    if (m_support.maxGeneratedFrames == 0) {
        return MakeError("DLSS frame generation is not available");
    }
    NVSDK_NGX_DLSSG_Create_Params create{};
    create.Width = output.width;
    create.Height = output.height;
    create.NativeBackbufferFormat = static_cast<unsigned int>(format);
    create.RenderWidth = render.width;
    create.RenderHeight = render.height;
    const NVSDK_NGX_Result made = NGX_D3D12_CREATE_DLSSG(cmd, 1, 1, &m_impl->generator, m_impl->parameters, &create);
    if (NVSDK_NGX_FAILED(made)) {
        m_impl->generator = nullptr;
        return MakeError("DLSS frame generation could not be started: {}", Describe(made));
    }
    NOVA_LOG_INFO("DLSS frame generation: {}x{}", output.width, output.height);
    return {};
}

Result<void> Dlss::Upscale(ID3D12GraphicsCommandList* cmd, const UpscaleInputs& in) {
    if (!m_impl || !m_impl->upscaler) {
        return MakeError("DLSS was not started");
    }
    NVSDK_NGX_D3D12_DLSS_Eval_Params eval{};
    eval.Feature.pInColor = in.color;
    eval.Feature.pInOutput = in.output;
    eval.pInDepth = in.depth;
    eval.pInMotionVectors = in.motion;
    eval.InJitterOffsetX = in.jitterX;
    eval.InJitterOffsetY = in.jitterY;
    eval.InRenderSubrectDimensions.Width = in.render.width;
    eval.InRenderSubrectDimensions.Height = in.render.height;
    eval.InReset = in.reset ? 1 : 0;
    eval.InMVScaleX = 1.0f;
    eval.InMVScaleY = 1.0f;
    const NVSDK_NGX_Result done = NGX_D3D12_EVALUATE_DLSS_EXT(cmd, m_impl->upscaler, m_impl->parameters, &eval);
    if (NVSDK_NGX_FAILED(done)) {
        return MakeError("DLSS failed: {}", Describe(done));
    }
    return {};
}

Result<void> Dlss::Generate(ID3D12GraphicsCommandList* cmd, const GenerateInputs& in) {
    if (!m_impl || !m_impl->generator) {
        return MakeError("DLSS frame generation was not started");
    }
    NVSDK_NGX_D3D12_DLSSG_Eval_Params eval{};
    eval.pBackbuffer = in.picture;
    eval.pHudless = in.pictureNoUi;
    eval.pUI = in.ui;
    eval.pDepth = in.depth;
    eval.pMVecs = in.motion;
    eval.pOutputInterpFrame = in.output;

    NVSDK_NGX_DLSSG_Opt_Eval_Params more{};
    more.multiFrameCount = in.count;
    more.multiFrameIndex = in.index;
    const XMMATRIX projection = XMLoadFloat4x4(&in.projection);
    const XMMATRIX toPrevious = XMLoadFloat4x4(&in.clipToPrevClip);
    Put(more.cameraViewToClip, projection);
    Put(more.clipToCameraView, XMMatrixInverse(nullptr, projection));
    Put(more.clipToLensClip, XMMatrixIdentity());
    Put(more.clipToPrevClip, toPrevious);
    Put(more.prevClipToClip, XMMatrixInverse(nullptr, toPrevious));
    more.jitterOffset[0] = in.jitterX;
    more.jitterOffset[1] = in.jitterY;
    more.mvecScale[0] = 1.0f; // in pixels already
    more.mvecScale[1] = 1.0f;
    Put(more.cameraPos, in.cameraPosition);
    Put(more.cameraUp, in.cameraUp);
    Put(more.cameraRight, in.cameraRight);
    Put(more.cameraFwd, in.cameraForward);
    more.cameraNear = in.nearZ;
    more.cameraFar = 10'000.0f; // the projection has none; nothing is further away
    more.cameraFOV = in.fovY;
    more.cameraAspectRatio = in.aspect;
    more.colorBuffersHDR = in.hdr;
    more.depthInverted = true;
    more.cameraMotionIncluded = true;
    more.reset = in.reset;
    const NVSDK_NGX_Result done = NGX_D3D12_EVALUATE_DLSSG(cmd, m_impl->generator, m_impl->parameters, &eval, &more);
    if (NVSDK_NGX_FAILED(done)) {
        return MakeError("DLSS frame generation failed: {}", Describe(done));
    }
    return {};
}

#else // without the SDK

struct Dlss::Impl {};

std::unique_ptr<Dlss> Dlss::Create(ID3D12Device*, const std::filesystem::path&) {
    auto dlss = std::unique_ptr<Dlss>(new Dlss(nullptr));
    dlss->m_support.upscalingNote = "This build of the game was made without DLSS.";
    dlss->m_support.generationNote = dlss->m_support.upscalingNote;
    return dlss;
}

Extent2D Dlss::RenderSize(DlssMode, Extent2D output) const { return output; }
Result<void> Dlss::CreateUpscaler(ID3D12GraphicsCommandList*, DlssMode, Extent2D, Extent2D) { return MakeError("built without DLSS"); }
void Dlss::ReleaseUpscaler() {}
Result<void> Dlss::CreateGenerator(ID3D12GraphicsCommandList*, DXGI_FORMAT, Extent2D, Extent2D) { return MakeError("built without DLSS"); }
void Dlss::ReleaseGenerator() {}
Result<void> Dlss::Upscale(ID3D12GraphicsCommandList*, const UpscaleInputs&) { return MakeError("built without DLSS"); }
Result<void> Dlss::Generate(ID3D12GraphicsCommandList*, const GenerateInputs&) { return MakeError("built without DLSS"); }

#endif

Dlss::Dlss(std::unique_ptr<Impl> impl) : m_impl(std::move(impl)) {}
Dlss::~Dlss() = default;

} // namespace nova
