// GPU integration tests. They run on WARP (Microsoft's software rasterizer, present on every
// Windows 10/11 install) so they pass on CI machines without a GPU.

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <vector>

#include "Renderer/DX12/CommandQueue.h"
#include "Renderer/DX12/DescriptorHeap.h"
#include "Renderer/DX12/Device.h"

using namespace nova::dx12;

namespace {

std::unique_ptr<Device> CreateWarpDevice() {
    auto device = Device::Create({.enableDebugLayer = false, .enableGpuValidation = false, .useWarpAdapter = true});
    REQUIRE(device.has_value());
    return std::move(*device);
}

} // namespace

TEST_CASE("WARP device meets NOVA's minimum requirements", "[renderer][gpu]") {
    const auto device = CreateWarpDevice();
    CHECK(device->Get() != nullptr);
    CHECK(device->Adapter().isSoftware);
    CHECK(device->Features().featureLevel >= Device::kMinimumFeatureLevel);
    CHECK(device->Features().highestShaderModel >= D3D_SHADER_MODEL_6_0);
}

TEST_CASE("Command queue executes work and fences advance", "[renderer][gpu]") {
    const auto device = CreateWarpDevice();
    auto queue = CommandQueue::Create(device->Get(), D3D12_COMMAND_LIST_TYPE_DIRECT, L"Test Queue");
    REQUIRE(queue.has_value());

    ComPtr<ID3D12CommandAllocator> allocator;
    REQUIRE(SUCCEEDED(device->Get()->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))));
    ComPtr<ID3D12GraphicsCommandList> list;
    REQUIRE(SUCCEEDED(device->Get()->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr,
                                                       IID_PPV_ARGS(&list))));
    REQUIRE(SUCCEEDED(list->Close()));

    ID3D12CommandList* lists[] = {list.Get()};
    (*queue)->Execute(lists);
    const auto first = (*queue)->Signal();
    (*queue)->WaitForFence(first);
    CHECK((*queue)->IsFenceComplete(first));

    const auto second = (*queue)->Signal();
    CHECK(second > first);
    (*queue)->Flush();
    CHECK((*queue)->CompletedValue() >= second);
}

TEST_CASE("Descriptor heap hands out unique slots and recycles them", "[renderer][gpu]") {
    const auto device = CreateWarpDevice();
    auto heap = DescriptorHeap::Create(device->Get(), D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 4, false, L"Test RTV Heap");
    REQUIRE(heap.has_value());
    DescriptorHeap& h = **heap;

    std::vector<uint32_t> slots;
    for (int i = 0; i < 4; ++i) {
        const auto slot = h.Allocate();
        REQUIRE(slot.has_value());
        slots.push_back(*slot);
    }
    CHECK(slots == std::vector<uint32_t>{0, 1, 2, 3});
    CHECK_FALSE(h.Allocate().has_value());
    CHECK(h.AllocatedCount() == 4);

    CHECK(h.Cpu(1).ptr - h.Cpu(0).ptr == device->Get()->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV));

    h.Free(2);
    const auto reused = h.Allocate();
    REQUIRE(reused.has_value());
    CHECK(*reused == 2);
}

TEST_CASE("RTV heaps cannot be shader visible", "[renderer][gpu]") {
    const auto device = CreateWarpDevice();
    auto heap = DescriptorHeap::Create(device->Get(), D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 4, true, L"Invalid");
    CHECK_FALSE(heap.has_value());
}
