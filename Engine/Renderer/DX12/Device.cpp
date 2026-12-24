#include "Renderer/DX12/Device.h"

#include <array>

#include <dxgidebug.h>

#include "Core/Log.h"
#include "Core/StringUtils.h"

namespace nova::dx12 {
namespace {

void CALLBACK OnD3D12Message(D3D12_MESSAGE_CATEGORY /*category*/, D3D12_MESSAGE_SEVERITY severity,
                             D3D12_MESSAGE_ID id, LPCSTR description, void* /*context*/) {
    const char* text = description ? description : "(no description)";
    switch (severity) {
    case D3D12_MESSAGE_SEVERITY_CORRUPTION:
    case D3D12_MESSAGE_SEVERITY_ERROR: NOVA_LOG_ERROR("[D3D12 #{}] {}", static_cast<int>(id), text); break;
    case D3D12_MESSAGE_SEVERITY_WARNING: NOVA_LOG_WARN("[D3D12 #{}] {}", static_cast<int>(id), text); break;
    case D3D12_MESSAGE_SEVERITY_INFO: NOVA_LOG_DEBUG("[D3D12 #{}] {}", static_cast<int>(id), text); break;
    default: NOVA_LOG_TRACE("[D3D12 #{}] {}", static_cast<int>(id), text); break;
    }
}

const char* RaytracingTierName(D3D12_RAYTRACING_TIER tier) {
    switch (tier) {
    case D3D12_RAYTRACING_TIER_1_0: return "1.0";
    case D3D12_RAYTRACING_TIER_1_1: return "1.1";
    case D3D12_RAYTRACING_TIER_NOT_SUPPORTED: return "not supported";
    default: return "1.2+";
    }
}

} // namespace

Result<std::unique_ptr<Device>> Device::Create(const DeviceDesc& desc) {
    auto device = std::unique_ptr<Device>(new Device());

    UINT factoryFlags = 0;
    if (desc.enableDebugLayer) {
        ComPtr<ID3D12Debug> debug;
        if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) {
            debug->EnableDebugLayer();
            device->m_debugLayerEnabled = true;

            if (desc.enableGpuValidation) {
                ComPtr<ID3D12Debug1> debug1;
                if (SUCCEEDED(debug.As(&debug1))) {
                    debug1->SetEnableGPUBasedValidation(TRUE);
                    NOVA_LOG_INFO("D3D12 GPU-based validation enabled (expect much lower performance)");
                }
            }

            ComPtr<IDXGIInfoQueue> dxgiInfoQueue;
            if (SUCCEEDED(DXGIGetDebugInterface1(0, IID_PPV_ARGS(&dxgiInfoQueue)))) {
                factoryFlags |= DXGI_CREATE_FACTORY_DEBUG;
                if (IsDebuggerPresent()) {
                    dxgiInfoQueue->SetBreakOnSeverity(DXGI_DEBUG_ALL, DXGI_INFO_QUEUE_MESSAGE_SEVERITY_ERROR, TRUE);
                    dxgiInfoQueue->SetBreakOnSeverity(DXGI_DEBUG_ALL, DXGI_INFO_QUEUE_MESSAGE_SEVERITY_CORRUPTION, TRUE);
                }
            }
            NOVA_LOG_INFO("D3D12 debug layer enabled");
        } else {
            NOVA_LOG_WARN("D3D12 debug layer requested but unavailable. Install the Windows optional feature "
                          "\"Graphics Tools\" to enable validation.");
        }
    }

    NOVA_HR_TRY(CreateDXGIFactory2(factoryFlags, IID_PPV_ARGS(&device->m_factory)));

    if (auto selected = device->SelectAdapter(desc.useWarpAdapter); !selected) {
        return std::unexpected(selected.error());
    }

    NOVA_HR_TRY(D3D12CreateDevice(device->m_adapter.Get(), kMinimumFeatureLevel, IID_PPV_ARGS(&device->m_device)));
    SetDebugName(device->m_device.Get(), L"NOVA Device");

    device->QueryFeatures();
    if (device->m_features.highestShaderModel < D3D_SHADER_MODEL_6_0) {
        return MakeError("GPU '{}' does not support Shader Model 6.0, which NOVA requires",
                         device->m_adapterInfo.name);
    }
    if (device->m_debugLayerEnabled) {
        device->ConfigureInfoQueue();
    }

    const AdapterInfo& a = device->m_adapterInfo;
    const DeviceFeatures& f = device->m_features;
    NOVA_LOG_INFO("GPU: {} (vendor 0x{:04X}, device 0x{:04X}, {} MiB dedicated VRAM{})", a.name, a.vendorId,
                  a.deviceId, a.dedicatedVideoMemory / (1024 * 1024), a.isSoftware ? ", software" : "");
    NOVA_LOG_INFO("Features: FL {}, SM {}.{}, binding tier {}, raytracing {}, mesh shaders {}, tearing {}",
                  FeatureLevelToString(f.featureLevel), (static_cast<int>(f.highestShaderModel) >> 4) & 0xF,
                  static_cast<int>(f.highestShaderModel) & 0xF, static_cast<int>(f.resourceBindingTier),
                  RaytracingTierName(f.raytracingTier),
                  f.meshShaderTier != D3D12_MESH_SHADER_TIER_NOT_SUPPORTED ? "yes" : "no",
                  f.tearingSupported ? "yes" : "no");

    return device;
}

Device::~Device() {
    if (m_infoQueue1 && m_messageCallbackCookie != 0) {
        m_infoQueue1->UnregisterMessageCallback(m_messageCallbackCookie);
    }
    m_infoQueue1.Reset();
    m_device.Reset();
    m_adapter.Reset();
    m_factory.Reset();

    if (m_debugLayerEnabled) {
        // Everything should be released by now; anything listed here is a leak.
        ComPtr<IDXGIDebug1> dxgiDebug;
        if (SUCCEEDED(DXGIGetDebugInterface1(0, IID_PPV_ARGS(&dxgiDebug)))) {
            dxgiDebug->ReportLiveObjects(
                DXGI_DEBUG_ALL, static_cast<DXGI_DEBUG_RLO_FLAGS>(DXGI_DEBUG_RLO_SUMMARY | DXGI_DEBUG_RLO_IGNORE_INTERNAL));
        }
    }
}

Result<void> Device::SelectAdapter(bool useWarp) {
    if (useWarp) {
        NOVA_HR_TRY(m_factory->EnumWarpAdapter(IID_PPV_ARGS(&m_adapter)));
    } else {
        // Highest-performance hardware adapter that can create a 12_0 device.
        for (UINT i = 0;; ++i) {
            ComPtr<IDXGIAdapter1> candidate;
            if (m_factory->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                                                      IID_PPV_ARGS(&candidate)) == DXGI_ERROR_NOT_FOUND) {
                break;
            }
            DXGI_ADAPTER_DESC1 desc{};
            candidate->GetDesc1(&desc);
            if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) {
                continue;
            }
            if (SUCCEEDED(D3D12CreateDevice(candidate.Get(), kMinimumFeatureLevel, __uuidof(ID3D12Device), nullptr))) {
                m_adapter = candidate;
                break;
            }
        }
        if (!m_adapter) {
            return MakeError("No GPU supporting Direct3D 12 feature level 12_0 was found. Update the graphics "
                             "driver, or run with --warp to use the software rasterizer.");
        }
    }

    DXGI_ADAPTER_DESC1 desc{};
    NOVA_HR_TRY(m_adapter->GetDesc1(&desc));
    m_adapterInfo.name = WideToUtf8(desc.Description);
    m_adapterInfo.vendorId = desc.VendorId;
    m_adapterInfo.deviceId = desc.DeviceId;
    m_adapterInfo.dedicatedVideoMemory = desc.DedicatedVideoMemory;
    m_adapterInfo.sharedSystemMemory = desc.SharedSystemMemory;
    m_adapterInfo.isSoftware = (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;
    return {};
}

void Device::QueryFeatures() {
    constexpr std::array kLevels = {D3D_FEATURE_LEVEL_12_2, D3D_FEATURE_LEVEL_12_1, D3D_FEATURE_LEVEL_12_0};
    D3D12_FEATURE_DATA_FEATURE_LEVELS levels{};
    levels.NumFeatureLevels = static_cast<UINT>(kLevels.size());
    levels.pFeatureLevelsRequested = kLevels.data();
    if (SUCCEEDED(m_device->CheckFeatureSupport(D3D12_FEATURE_FEATURE_LEVELS, &levels, sizeof(levels)))) {
        m_features.featureLevel = levels.MaxSupportedFeatureLevel;
    }

    // The runtime rejects shader models it does not know, so walk down from the newest.
    constexpr std::array kShaderModels = {D3D_SHADER_MODEL_6_8, D3D_SHADER_MODEL_6_7, D3D_SHADER_MODEL_6_6,
                                          D3D_SHADER_MODEL_6_5, D3D_SHADER_MODEL_6_4, D3D_SHADER_MODEL_6_3,
                                          D3D_SHADER_MODEL_6_2, D3D_SHADER_MODEL_6_1, D3D_SHADER_MODEL_6_0};
    m_features.highestShaderModel = D3D_SHADER_MODEL_5_1;
    for (const D3D_SHADER_MODEL model : kShaderModels) {
        D3D12_FEATURE_DATA_SHADER_MODEL sm{model};
        if (SUCCEEDED(m_device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &sm, sizeof(sm)))) {
            m_features.highestShaderModel = sm.HighestShaderModel;
            break;
        }
    }

    D3D12_FEATURE_DATA_D3D12_OPTIONS options{};
    if (SUCCEEDED(m_device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options)))) {
        m_features.resourceBindingTier = options.ResourceBindingTier;
    }
    D3D12_FEATURE_DATA_D3D12_OPTIONS5 options5{};
    if (SUCCEEDED(m_device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &options5, sizeof(options5)))) {
        m_features.raytracingTier = options5.RaytracingTier;
    }
    D3D12_FEATURE_DATA_D3D12_OPTIONS7 options7{};
    if (SUCCEEDED(m_device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS7, &options7, sizeof(options7)))) {
        m_features.meshShaderTier = options7.MeshShaderTier;
    }

    BOOL allowTearing = FALSE;
    if (SUCCEEDED(m_factory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allowTearing,
                                                 sizeof(allowTearing)))) {
        m_features.tearingSupported = allowTearing == TRUE;
    }
}

void Device::ConfigureInfoQueue() {
    ComPtr<ID3D12InfoQueue> infoQueue;
    if (FAILED(m_device.As(&infoQueue))) {
        return;
    }
    if (IsDebuggerPresent()) {
        infoQueue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_CORRUPTION, TRUE);
        infoQueue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_ERROR, TRUE);
    }

    // Route validation messages into the engine log (ID3D12InfoQueue1: Windows 11 / recent
    // runtimes). On older systems messages still reach the debugger output window.
    if (SUCCEEDED(m_device.As(&m_infoQueue1))) {
        if (FAILED(m_infoQueue1->RegisterMessageCallback(OnD3D12Message, D3D12_MESSAGE_CALLBACK_FLAG_NONE, nullptr,
                                                         &m_messageCallbackCookie))) {
            m_messageCallbackCookie = 0;
            m_infoQueue1.Reset();
        }
    }
}

HRESULT Device::LogDeviceRemovedReason() const {
    const HRESULT reason = m_device ? m_device->GetDeviceRemovedReason() : E_POINTER;
    if (FAILED(reason)) {
        NOVA_LOG_CRITICAL("D3D12 device removed: {}", HResultToString(reason));
    }
    return reason;
}

} // namespace nova::dx12
