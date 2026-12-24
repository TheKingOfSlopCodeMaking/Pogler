#include "Renderer/DX12/D3D12Common.h"

#include <string>

namespace nova::dx12 {

std::string HResultToString(HRESULT hr) {
    char* buffer = nullptr;
    const DWORD length = FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
        static_cast<DWORD>(hr), MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), reinterpret_cast<LPSTR>(&buffer), 0,
        nullptr);

    std::string message;
    if (length > 0 && buffer) {
        message.assign(buffer, length);
        while (!message.empty() && (message.back() == '\n' || message.back() == '\r' || message.back() == ' ')) {
            message.pop_back();
        }
    }
    if (buffer) {
        LocalFree(buffer);
    }

    if (message.empty()) {
        return std::format("0x{:08X}", static_cast<unsigned>(hr));
    }
    return std::format("0x{:08X} ({})", static_cast<unsigned>(hr), message);
}

void SetDebugName(ID3D12Object* object, std::wstring_view name) {
    if (object && !name.empty()) {
        const std::wstring copy(name);
        object->SetName(copy.c_str());
    }
}

std::string_view FeatureLevelToString(D3D_FEATURE_LEVEL level) {
    switch (level) {
    case D3D_FEATURE_LEVEL_12_2: return "12_2";
    case D3D_FEATURE_LEVEL_12_1: return "12_1";
    case D3D_FEATURE_LEVEL_12_0: return "12_0";
    case D3D_FEATURE_LEVEL_11_1: return "11_1";
    case D3D_FEATURE_LEVEL_11_0: return "11_0";
    default: return "unknown";
    }
}

} // namespace nova::dx12
