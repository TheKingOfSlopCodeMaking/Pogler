// UploadRing allocation logic, exercised on a WARP device (no GPU work is submitted; fence
// values are simulated).

#include <catch2/catch_test_macros.hpp>

#include "Renderer/DX12/Device.h"
#include "Renderer/DX12/UploadRing.h"

using namespace nova::dx12;

namespace {

std::unique_ptr<UploadRing> MakeRing(std::unique_ptr<Device>& device, uint64_t capacity) {
    auto created = Device::Create({.enableDebugLayer = false, .enableGpuValidation = false, .useWarpAdapter = true});
    REQUIRE(created.has_value());
    device = std::move(*created);
    auto ring = UploadRing::Create(device->Get(), capacity, L"Test Ring");
    REQUIRE(ring.has_value());
    return std::move(*ring);
}

} // namespace

TEST_CASE("UploadRing respects alignment and reports addresses consistently", "[renderer][gpu][ring]") {
    std::unique_ptr<Device> device;
    auto ring = MakeRing(device, 64 * 1024);
    CHECK(ring->Capacity() == 64 * 1024);

    const auto a = ring->Allocate(10, 4);
    const auto b = ring->Allocate(100, 256);
    REQUIRE(a.has_value());
    REQUIRE(b.has_value());
    CHECK(a->offset == 0);
    CHECK(b->offset == 256);
    CHECK(b->gpu - a->gpu == 256);
    CHECK(static_cast<std::byte*>(b->cpu) - static_cast<std::byte*>(a->cpu) == 256);
}

TEST_CASE("UploadRing refuses to overwrite in-flight data and recycles after retire", "[renderer][gpu][ring]") {
    std::unique_ptr<Device> device;
    auto ring = MakeRing(device, 64 * 1024);

    REQUIRE(ring->Allocate(40 * 1024, 16).has_value()); // frame 1
    ring->FinishFrame(1);
    REQUIRE(ring->Allocate(20 * 1024, 16).has_value()); // frame 2
    ring->FinishFrame(2);

    // 60 KiB in flight: another 10 KiB does not fit without wrapping onto frame 1's data.
    CHECK_FALSE(ring->Allocate(10 * 1024, 16).has_value());

    ring->Retire(1); // GPU finished frame 1
    const auto wrapped = ring->Allocate(10 * 1024, 16);
    REQUIRE(wrapped.has_value());
    CHECK(wrapped->offset == 0); // skipped the 4 KiB tail rather than straddling the end

    ring->FinishFrame(3);
    ring->Retire(3);
    CHECK(ring->BytesInUse() == 0);
}

TEST_CASE("UploadRing rejects impossible requests", "[renderer][gpu][ring]") {
    std::unique_ptr<Device> device;
    auto ring = MakeRing(device, 64 * 1024);
    CHECK_FALSE(ring->Allocate(0, 4).has_value());
    CHECK_FALSE(ring->Allocate(128 * 1024, 4).has_value());
}
