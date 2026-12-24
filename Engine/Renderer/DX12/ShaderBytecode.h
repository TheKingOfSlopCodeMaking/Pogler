#pragma once

#include <cstddef>
#include <filesystem>
#include <vector>

#include "Core/Error.h"
#include "Renderer/DX12/D3D12Common.h"

namespace nova::dx12 {

// A compiled DXIL shader (.cso produced by DXC at build time).
class ShaderBytecode {
public:
    static Result<ShaderBytecode> LoadFromFile(const std::filesystem::path& path);

    [[nodiscard]] D3D12_SHADER_BYTECODE Get() const { return {m_data.data(), m_data.size()}; }
    [[nodiscard]] const void* Data() const { return m_data.data(); }
    [[nodiscard]] size_t Size() const { return m_data.size(); }

private:
    std::vector<std::byte> m_data;
};

} // namespace nova::dx12
