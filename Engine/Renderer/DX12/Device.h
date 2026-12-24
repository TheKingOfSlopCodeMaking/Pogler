#pragma once

#include <memory>
#include <string>

#include "Core/Types.h"
#include "Renderer/DX12/D3D12Common.h"

namespace nova::dx12 {

struct DeviceDesc {
    bool enableDebugLayer = false;    // D3D12 + DXGI validation (needs the "Graphics Tools" feature)
    bool enableGpuValidation = false; // GPU-based validation: thorough but very slow
    bool useWarpAdapter = false;      // Microsoft's software rasterizer (CI, GPU-less machines)
};

struct AdapterInfo {
    std::string name;
    u32 vendorId = 0;
    u32 deviceId = 0;
    u64 dedicatedVideoMemory = 0;
    u64 sharedSystemMemory = 0;
    bool isSoftware = false;
};

struct DeviceFeatures {
    D3D_FEATURE_LEVEL featureLevel = D3D_FEATURE_LEVEL_12_0;
    D3D_SHADER_MODEL highestShaderModel = D3D_SHADER_MODEL_6_0;
    D3D12_RESOURCE_BINDING_TIER resourceBindingTier = D3D12_RESOURCE_BINDING_TIER_1;
    D3D12_RAYTRACING_TIER raytracingTier = D3D12_RAYTRACING_TIER_NOT_SUPPORTED;
    D3D12_MESH_SHADER_TIER meshShaderTier = D3D12_MESH_SHADER_TIER_NOT_SUPPORTED;
    bool tearingSupported = false;
};

// Owns the DXGI factory, the chosen adapter and the ID3D12Device.
// Minimum requirement: feature level 12_0 and Shader Model 6.0. Hardware ray tracing and mesh
// shaders are detected and reported, never required.
class Device {
public:
    static constexpr D3D_FEATURE_LEVEL kMinimumFeatureLevel = D3D_FEATURE_LEVEL_12_0;

    static Result<std::unique_ptr<Device>> Create(const DeviceDesc& desc);
    ~Device();

    Device(const Device&) = delete;
    Device& operator=(const Device&) = delete;

    [[nodiscard]] ID3D12Device* Get() const { return m_device.Get(); }
    [[nodiscard]] IDXGIFactory6* Factory() const { return m_factory.Get(); }
    [[nodiscard]] const AdapterInfo& Adapter() const { return m_adapterInfo; }
    [[nodiscard]] const DeviceFeatures& Features() const { return m_features; }
    [[nodiscard]] bool DebugLayerEnabled() const { return m_debugLayerEnabled; }

    // Logs the device-removed reason (if any) and returns it.
    HRESULT LogDeviceRemovedReason() const;

private:
    Device() = default;
    Result<void> SelectAdapter(bool useWarp);
    void QueryFeatures();
    void ConfigureInfoQueue();

    ComPtr<IDXGIFactory6> m_factory;
    ComPtr<IDXGIAdapter1> m_adapter;
    ComPtr<ID3D12Device> m_device;
    ComPtr<ID3D12InfoQueue1> m_infoQueue1;
    DWORD m_messageCallbackCookie = 0;
    AdapterInfo m_adapterInfo;
    DeviceFeatures m_features;
    bool m_debugLayerEnabled = false;
};

} // namespace nova::dx12
