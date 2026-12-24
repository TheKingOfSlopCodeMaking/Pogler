#pragma once

// Single include point for Direct3D 12 in the engine. d3d12.h / d3dx12.h come from the
// DirectX-Headers project (pinned in cmake/NovaDependencies.cmake), DXGI from the Windows SDK.
#include <directx/d3d12.h>
#include <directx/d3dx12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <format>
#include <string>
#include <string_view>

#include "Core/Assert.h"
#include "Core/Error.h"

namespace nova::dx12 {

template <class T>
using ComPtr = Microsoft::WRL::ComPtr<T>;

// "0x887A0005 (The GPU device instance has been suspended...)".
std::string HResultToString(HRESULT hr);

// Names the object for the debug layer, PIX and RenderDoc.
void SetDebugName(ID3D12Object* object, std::wstring_view name);

std::string_view FeatureLevelToString(D3D_FEATURE_LEVEL level);

} // namespace nova::dx12

// In a function returning nova::Result<T>: return an Error if the HRESULT is a failure.
#define NOVA_HR_TRY(expr)                                                                          \
    do {                                                                                           \
        const HRESULT nova_hr_ = (expr);                                                           \
        if (FAILED(nova_hr_)) [[unlikely]] {                                                       \
            return ::nova::MakeError("{} failed: {}", #expr, ::nova::dx12::HResultToString(nova_hr_)); \
        }                                                                                          \
    } while (false)

// For calls that can only fail on programmer error or device loss: fatal on failure.
#define NOVA_HR_VERIFY(expr)                                                                       \
    do {                                                                                           \
        const HRESULT nova_hr_ = (expr);                                                           \
        if (FAILED(nova_hr_)) [[unlikely]] {                                                       \
            ::nova::Fatal(std::format("{} failed: {}", #expr, ::nova::dx12::HResultToString(nova_hr_))); \
        }                                                                                          \
    } while (false)
