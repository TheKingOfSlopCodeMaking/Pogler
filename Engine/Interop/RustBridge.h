#pragma once

#include <string>

#include "Core/Error.h"
#include "Core/Types.h"

namespace nova::interop {

struct RustModuleInfo {
    u32 abiVersion = 0;
    std::string buildInfo;
    f32 voxelSizeMeters = 0.0f;
};

// Queries the linked Rust library and checks that it matches what this C++ build expects:
// the ABI version in nova_ffi.h and the engine voxel size (voxel::kDefaultVoxelSize).
// Any mismatch is an error: running with an incompatible library would corrupt data.
Result<RustModuleInfo> QueryRustModule();

// C++ wrapper over nova_voxel_linear_index (XZY layout), translating status codes to errors.
Result<u64> VoxelLinearIndex(u32 sizeX, u32 sizeY, u32 sizeZ, u32 x, u32 y, u32 z);

} // namespace nova::interop
