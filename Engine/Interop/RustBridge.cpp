#include "Interop/RustBridge.h"

#include <nova_ffi.h>

#include "Voxel/VoxelConstants.h"

namespace nova::interop {

static_assert(NOVA_VOXEL_SIZE_METERS == voxel::kDefaultVoxelSize,
              "nova_ffi.h and Engine/Voxel/VoxelConstants.h disagree on the voxel size");

Result<RustModuleInfo> QueryRustModule() {
    RustModuleInfo info;
    info.abiVersion = nova_ffi_abi_version();
    if (info.abiVersion != NOVA_FFI_ABI_VERSION) {
        return MakeError("Rust library ABI version {} does not match nova_ffi.h version {}", info.abiVersion,
                         NOVA_FFI_ABI_VERSION);
    }

    const char* buildInfo = nova_ffi_build_info(); // static, owned by Rust: never freed
    info.buildInfo = buildInfo ? buildInfo : "(unknown)";

    info.voxelSizeMeters = nova_voxel_size_meters();
    if (info.voxelSizeMeters != voxel::kDefaultVoxelSize) {
        return MakeError("Rust library voxel size {} m does not match the engine voxel size {} m",
                         info.voxelSizeMeters, voxel::kDefaultVoxelSize);
    }
    return info;
}

Result<u64> VoxelLinearIndex(u32 sizeX, u32 sizeY, u32 sizeZ, u32 x, u32 y, u32 z) {
    u64 index = 0;
    const NovaStatus status = nova_voxel_linear_index(NovaChunkDims{sizeX, sizeY, sizeZ}, x, y, z, &index);
    if (status != NOVA_STATUS_OK) {
        return MakeError("nova_voxel_linear_index({}x{}x{}, {}, {}, {}) failed: {}", sizeX, sizeY, sizeZ, x, y, z,
                         nova_ffi_status_string(status));
    }
    return index;
}

} // namespace nova::interop
