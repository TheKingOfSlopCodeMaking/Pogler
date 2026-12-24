#include "Renderer/DX12/ShaderBytecode.h"

#include <fstream>

namespace nova::dx12 {

Result<ShaderBytecode> ShaderBytecode::LoadFromFile(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        return MakeError("Cannot open shader '{}'. Was the nova_shaders target built?", path.string());
    }
    const std::streamsize size = file.tellg();
    if (size <= 0) {
        return MakeError("Shader '{}' is empty", path.string());
    }
    file.seekg(0, std::ios::beg);

    ShaderBytecode shader;
    shader.m_data.resize(static_cast<size_t>(size));
    if (!file.read(reinterpret_cast<char*>(shader.m_data.data()), size)) {
        return MakeError("Failed to read shader '{}'", path.string());
    }
    return shader;
}

} // namespace nova::dx12
