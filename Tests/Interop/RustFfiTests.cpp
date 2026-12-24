// Exercises the real Rust static library through the C ABI (Rust/nova_ffi).

#include <catch2/catch_test_macros.hpp>

#include <cstring>
#include <string_view>

#include <nova_ffi.h>

#include "Interop/RustBridge.h"
#include "Voxel/VoxelConstants.h"

TEST_CASE("Rust library reports the expected ABI version", "[interop][rust]") {
    CHECK(nova_ffi_abi_version() == NOVA_FFI_ABI_VERSION);
}

TEST_CASE("Rust build info is a static C string", "[interop][rust]") {
    const char* info = nova_ffi_build_info();
    REQUIRE(info != nullptr);
    CHECK(std::string_view(info).starts_with("nova_ffi "));
    CHECK(nova_ffi_build_info() == info); // same static storage every call
}

TEST_CASE("Rust and C++ agree on the 2.5 cm voxel size", "[interop][rust][voxel]") {
    CHECK(nova::voxel::kDefaultVoxelSize == 0.025f);
    CHECK(nova_voxel_size_meters() == nova::voxel::kDefaultVoxelSize);
    CHECK(nova::voxel::kVoxelsPerMeter == 40.0f);
}

TEST_CASE("nova_voxel_linear_index uses XZY order", "[interop][rust]") {
    const NovaChunkDims dims{32, 32, 32};
    uint64_t index = 0;
    REQUIRE(nova_voxel_linear_index(dims, 1, 0, 0, &index) == NOVA_STATUS_OK);
    CHECK(index == 1);
    REQUIRE(nova_voxel_linear_index(dims, 0, 0, 1, &index) == NOVA_STATUS_OK);
    CHECK(index == 32);
    REQUIRE(nova_voxel_linear_index(dims, 0, 1, 0, &index) == NOVA_STATUS_OK);
    CHECK(index == 32 * 32);
    REQUIRE(nova_voxel_linear_index(dims, 31, 31, 31, &index) == NOVA_STATUS_OK);
    CHECK(index == 32 * 32 * 32 - 1);
}

TEST_CASE("nova_voxel_linear_index reports errors with status codes", "[interop][rust]") {
    const NovaChunkDims dims{16, 16, 16};
    uint64_t index = 1234;
    CHECK(nova_voxel_linear_index(dims, 16, 0, 0, &index) == NOVA_STATUS_OUT_OF_BOUNDS);
    CHECK(index == 1234); // untouched on failure
    CHECK(nova_voxel_linear_index(NovaChunkDims{0, 16, 16}, 0, 0, 0, &index) == NOVA_STATUS_INVALID_ARGUMENT);
    CHECK(nova_voxel_linear_index(dims, 0, 0, 0, nullptr) == NOVA_STATUS_NULL_POINTER);
    CHECK(std::strcmp(nova_ffi_status_string(NOVA_STATUS_OUT_OF_BOUNDS), "NOVA_STATUS_OUT_OF_BOUNDS") == 0);
    CHECK(std::strcmp(nova_ffi_status_string(99), "NOVA_STATUS_UNKNOWN") == 0);
}

TEST_CASE("RustBridge validates the module and wraps errors", "[interop][rust]") {
    const auto info = nova::interop::QueryRustModule();
    REQUIRE(info.has_value());
    CHECK(info->abiVersion == NOVA_FFI_ABI_VERSION);
    CHECK(info->voxelSizeMeters == 0.025f);

    const auto ok = nova::interop::VoxelLinearIndex(8, 8, 8, 1, 2, 3);
    REQUIRE(ok.has_value());
    CHECK(*ok == 1 + 8 * (3 + 8 * 2));

    const auto bad = nova::interop::VoxelLinearIndex(8, 8, 8, 8, 0, 0);
    REQUIRE_FALSE(bad.has_value());
    CHECK(bad.error().message.find("NOVA_STATUS_OUT_OF_BOUNDS") != std::string::npos);
}
