#include "Core/Time.h"
#include "Renderer/RayTracingScene.h"

#include <DirectXPackedVector.h>

#include <algorithm>
#include <cstring>

#include "Core/Log.h"
#include "Renderer/DX12/UploadRing.h"

namespace nova {
namespace {

constexpr u64 kPageBytes = 8ull * 1024 * 1024; // larger structures get a page of their own
constexpr u64 kScratchBytes = 64ull * 1024 * 1024;
constexpr u32 kMaxBuildsPerFrame = 96;
constexpr u32 kMinWorldInstances = 24'576; // room in the top level structures from the start
constexpr u32 kMinMovingInstances = 8'192;
constexpr u32 kMaxQuadsPerFrame = 90'000; // GPU time: more than a few milliseconds of building would be seen
constexpr f64 kBuildSeconds = 0.0025; // CPU time per frame for unpacking meshes
constexpr u64 kAlign = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT; // 256
constexpr u64 kQuadIndexBytes = u64{voxel::kMaxQuadsPerChunk} * voxel::kIndicesPerQuad * sizeof(u32);
// Post-build info regions: one per frame of builds; more than the frames in flight, so a region is
// only reused after its sizes were read.
constexpr u32 kCompactionRegions = 4;
constexpr u64 kPostbuildBytes = u64{kCompactionRegions} * kMaxBuildsPerFrame * sizeof(u64);
constexpr u32 kMaxCompactionsPerFrame = 128;

u64 AlignUp(u64 v, u64 a) {
    return (v + a - 1) & ~(a - 1);
}

D3D12_RAYTRACING_GEOMETRY_DESC TriangleGeometry(D3D12_GPU_VIRTUAL_ADDRESS vertices, u32 vertexCount,
                                                D3D12_GPU_VIRTUAL_ADDRESS indices, u32 indexCount) {
    D3D12_RAYTRACING_GEOMETRY_DESC geometry{};
    geometry.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
    geometry.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
    geometry.Triangles.IndexFormat = DXGI_FORMAT_R32_UINT;
    geometry.Triangles.VertexFormat = DXGI_FORMAT_R16G16B16A16_FLOAT; // .w ignored
    geometry.Triangles.IndexCount = indexCount;
    geometry.Triangles.VertexCount = vertexCount;
    geometry.Triangles.IndexBuffer = indices;
    geometry.Triangles.VertexBuffer.StartAddress = vertices;
    geometry.Triangles.VertexBuffer.StrideInBytes = 8;
    return geometry;
}

} // namespace

Result<dx12::ComPtr<ID3D12Resource>> RayTracingScene::CreateBuffer(u64 size, D3D12_HEAP_TYPE heap,
                                                                    D3D12_RESOURCE_STATES state,
                                                                    D3D12_RESOURCE_FLAGS flags, const wchar_t* name) const {
    dx12::ComPtr<ID3D12Resource> buffer;
    const CD3DX12_HEAP_PROPERTIES heapProps(heap);
    const CD3DX12_RESOURCE_DESC desc = CD3DX12_RESOURCE_DESC::Buffer(size, flags);
    NOVA_HR_TRY(m_device->CreateCommittedResource(&heapProps, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr,
                                                  IID_PPV_ARGS(&buffer)));
    dx12::SetDebugName(buffer.Get(), name);
    return buffer;
}

Result<std::unique_ptr<RayTracingScene>> RayTracingScene::Create(ID3D12Device* device) {
    auto scene = std::unique_ptr<RayTracingScene>(new RayTracingScene());
    NOVA_HR_TRY(device->QueryInterface(IID_PPV_ARGS(&scene->m_device)));

    // Quad indices in an upload heap: always in GENERIC_READ, which acceleration structure builds
    // accept as input.
    auto indices = scene->CreateBuffer(kQuadIndexBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
                                       D3D12_RESOURCE_FLAG_NONE, L"RT Quad Indices");
    if (!indices) {
        return std::unexpected(indices.error());
    }
    scene->m_quadIndices = std::move(*indices);
    void* mapped = nullptr;
    NOVA_HR_TRY(scene->m_quadIndices->Map(0, nullptr, &mapped));
    auto* out = static_cast<u32*>(mapped);
    for (u32 quad = 0; quad < voxel::kMaxQuadsPerChunk; ++quad) {
        for (u32 i = 0; i < voxel::kIndicesPerQuad; ++i) {
            out[quad * voxel::kIndicesPerQuad + i] = quad * voxel::kVerticesPerQuad + voxel::kQuadIndexPattern[i];
        }
    }
    scene->m_quadIndices->Unmap(0, nullptr);

    auto scratch = scene->CreateBuffer(kScratchBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                       D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, L"RT BLAS Scratch");
    if (!scratch) {
        return std::unexpected(scratch.error());
    }
    scene->m_scratch = std::move(*scratch);
    auto postbuild = scene->CreateBuffer(kPostbuildBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                         D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, L"RT BLAS Compacted Sizes");
    auto readback = scene->CreateBuffer(kPostbuildBytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST,
                                        D3D12_RESOURCE_FLAG_NONE, L"RT BLAS Compacted Sizes Readback");
    if (!postbuild || !readback) {
        return std::unexpected(!postbuild ? postbuild.error() : readback.error());
    }
    scene->m_postbuild = std::move(*postbuild);
    scene->m_postbuildReadback = std::move(*readback);
    NOVA_LOG_INFO("Ray tracing: DXR acceleration structures enabled (BLAS pages {} MiB, scratch {} MiB)",
                  kPageBytes >> 20, kScratchBytes >> 20);
    return scene;
}

void RayTracingScene::QueueBuild(MeshKey key, std::vector<voxel::ChunkVertex>&& vertices) {
    const auto [it, inserted] = m_pending.insert_or_assign(key, std::move(vertices));
    if (inserted) {
        m_pendingOrder.push_back(key);
    }
}

void RayTracingScene::Remove(MeshKey key, u64 releaseFence) {
    m_pending.erase(key);
    if (const auto it = m_blas.find(key); it != m_blas.end()) {
        FreeBlas(it->second, releaseFence);
        m_blas.erase(it);
        m_worldRevision += key.object == kWorldObject ? 1u : 0u;
        m_changed.push_back(key);
    }
}

void RayTracingScene::PrepareSparePage() {
    m_sparePage = std::async(std::launch::async, [device = m_device] {
        dx12::ComPtr<ID3D12Resource> buffer;
        const CD3DX12_HEAP_PROPERTIES heap(D3D12_HEAP_TYPE_DEFAULT);
        const CD3DX12_RESOURCE_DESC desc = CD3DX12_RESOURCE_DESC::Buffer(kPageBytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE,
                                                   nullptr, IID_PPV_ARGS(&buffer)))) {
            buffer.Reset(); // AllocateBlas() tries again and reports it
        }
        return buffer;
    });
}

std::optional<RayTracingScene::Blas> RayTracingScene::AllocateBlas(u64 size) {
    std::optional<u32> emptySlot;
    for (u32 p = 0; p < m_pages.size(); ++p) {
        if (!m_pages[p].buffer) {
            emptySlot = emptySlot.value_or(p); // page released earlier; its index can be reused
            continue;
        }
        if (const auto offset = m_pages[p].ranges.Allocate(size, kAlign)) {
            return Blas{p, *offset, size, m_pages[p].buffer->GetGPUVirtualAddress() + *offset};
        }
    }
    const u64 capacity = std::max(kPageBytes, size);
    dx12::ComPtr<ID3D12Resource> memory;
    if (capacity == kPageBytes) {
        if (m_sparePage.valid()) {
            memory = m_sparePage.get(); // at worst as long as making one here
        }
        PrepareSparePage();
    }
    if (!memory) {
        auto buffer = CreateBuffer(capacity, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE,
                                   D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, L"RT BLAS Page");
        if (!buffer) {
            NOVA_LOG_ERROR("Ray tracing: {}", buffer.error().message);
            return std::nullopt;
        }
        memory = std::move(*buffer);
    }
    Page page{std::move(memory), RangeAllocator(capacity)};
    const u32 p = emptySlot.value_or(static_cast<u32>(m_pages.size()));
    if (emptySlot) {
        m_pages[p] = std::move(page);
    } else {
        m_pages.push_back(std::move(page));
    }
    const auto offset = m_pages[p].ranges.Allocate(size, kAlign);
    return Blas{p, *offset, size, m_pages[p].buffer->GetGPUVirtualAddress() + *offset};
}

void RayTracingScene::FreeBlas(const Blas& blas, u64 fence) {
    m_pendingFrees.push_back({fence, blas});
}

void RayTracingScene::ReleaseCompleted(u64 completedFenceValue) {
    bool freed = false;
    while (!m_pendingFrees.empty() && m_pendingFrees.front().fence <= completedFenceValue) {
        const Blas& b = m_pendingFrees.front().blas;
        m_pages[b.page].ranges.Free(b.offset, b.size);
        m_pendingFrees.pop_front();
        freed = true;
    }
    if (freed) {
        ReleaseEmptyPages();
    }
    while (!m_retiredBuffers.empty() && m_retiredBuffers.front().first <= completedFenceValue) {
        m_retiredBuffers.pop_front();
    }
    // Builds whose frame finished: read their compacted sizes and queue the compaction copies of
    // those that are still current (not replaced or removed meanwhile).
    while (!m_batches.empty() && m_batches.front().fence <= completedFenceValue) {
        const CompactionBatch& batch = m_batches.front();
        const u64 begin = u64{batch.region} * kMaxBuildsPerFrame * sizeof(u64);
        const D3D12_RANGE readRange{begin, begin + batch.builds.size() * sizeof(u64)};
        void* mapped = nullptr;
        if (SUCCEEDED(m_postbuildReadback->Map(0, &readRange, &mapped))) {
            const auto* sizes = reinterpret_cast<const u64*>(static_cast<const u8*>(mapped) + begin);
            for (size_t i = 0; i < batch.builds.size(); ++i) {
                const auto& [key, blas] = batch.builds[i];
                const auto current = m_blas.find(key);
                const u64 compacted = AlignUp(sizes[i], kAlign);
                if (current != m_blas.end() && current->second.address == blas.address && compacted > 0 &&
                    compacted < blas.size) {
                    m_compactions.push_back({key, blas, compacted});
                }
            }
            const D3D12_RANGE nothingWritten{0, 0};
            m_postbuildReadback->Unmap(0, &nothingWritten);
        }
        m_batches.pop_front();
    }
}

void RayTracingScene::ReleaseEmptyPages() {
    // Every range of an empty page was freed after its fence passed, so the GPU is done with it.
    // One empty page stays as a spare: edits would otherwise create and destroy pages repeatedly.
    bool spareKept = false;
    for (Page& page : m_pages) {
        if (!page.buffer || page.ranges.BytesAllocated() != 0) {
            continue;
        }
        if (!spareKept && page.ranges.Capacity() == kPageBytes) {
            spareKept = true;
            continue;
        }
        page.buffer.Reset(); // the slot stays: other BLAS refer to pages by index
    }
}

D3D12_GPU_VIRTUAL_ADDRESS RayTracingScene::BlasAddress(MeshKey key) const {
    const auto it = m_blas.find(key);
    return it != m_blas.end() ? it->second.address : 0;
}

void RayTracingScene::RecordBuilds(ID3D12GraphicsCommandList4* cmd, dx12::UploadRing& ring, u64 releaseFence) {
    m_stats.buildsThisFrame = 0;
    u64 scratchUsed = 0;

    // Compaction copies of finished builds (their sources completed in earlier frames).
    u32 compactedThisFrame = 0;
    while (!m_compactions.empty() && compactedThisFrame < kMaxCompactionsPerFrame) {
        const CompactionRequest request = m_compactions.front();
        m_compactions.pop_front();
        const auto current = m_blas.find(request.key);
        if (current == m_blas.end() || current->second.address != request.source.address) {
            continue; // replaced or removed since
        }
        const auto compact = AllocateBlas(request.compactedSize);
        if (!compact) {
            continue; // keep the uncompacted one
        }
        cmd->CopyRaytracingAccelerationStructure(compact->address, request.source.address,
                                                 D3D12_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_COMPACT);
        FreeBlas(request.source, releaseFence); // frames in flight may still trace it
        current->second = *compact;
        m_worldRevision += request.key.object == kWorldObject ? 1u : 0u;
        m_changed.push_back(request.key);
        ++compactedThisFrame;
        ++m_stats.compactions;
        m_stats.bytesSavedByCompaction += request.source.size - compact->size;
    }

    CompactionBatch batch{.fence = releaseFence, .region = m_nextRegion};
    const Stopwatch clock;
    u32 quadsBuilt = 0;
    while (!m_pendingOrder.empty() && m_stats.buildsThisFrame < kMaxBuildsPerFrame && clock.Elapsed() < kBuildSeconds) {
        const MeshKey key = m_pendingOrder.front();
        const auto pending = m_pending.find(key);
        if (pending == m_pending.end()) {
            m_pendingOrder.pop_front();
            continue;
        }
        const std::vector<voxel::ChunkVertex>& vertices = pending->second;
        const u32 vertexCount = static_cast<u32>(vertices.size());
        const u32 quadCount = vertexCount / voxel::kVerticesPerQuad;
        if (quadsBuilt > 0 && quadsBuilt + quadCount > kMaxQuadsPerFrame) {
            break;
        }

        // Unpacked positions (half floats are exact for the integer corners 0..32).
        const auto positions = ring.AllocateBulk(u64{vertexCount} * 8, 16);
        if (!positions) {
            break; // upload ring full: try again next frame
        }
        static const auto kHalf = [] {
            std::array<u64, 64> table{};
            for (size_t i = 0; i < table.size(); ++i) {
                table[i] = DirectX::PackedVector::XMConvertFloatToHalf(static_cast<f32>(i));
            }
            return table;
        }();
        auto* halfs = static_cast<u64*>(positions->cpu); // write-combined memory: whole vertices, in order
        for (u32 v = 0; v < vertexCount; ++v) {
            const auto u = voxel::UnpackChunkVertex(vertices[v]);
            halfs[v] = kHalf[u.x & 63u] | (kHalf[u.y & 63u] << 16) | (kHalf[u.z & 63u] << 32);
        }

        const D3D12_RAYTRACING_GEOMETRY_DESC geometry = TriangleGeometry(
            positions->gpu, vertexCount, m_quadIndices->GetGPUVirtualAddress(), quadCount * voxel::kIndicesPerQuad);
        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs{};
        inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
        // Pieces that fall are small, and often soon broken again.
        inputs.Flags = (key.object == kWorldObject ? D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE
                                                   : D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD) |
                       D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_COMPACTION;
        inputs.NumDescs = 1;
        inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
        inputs.pGeometryDescs = &geometry;
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info{};
        m_device->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &info);
        const u64 scratchSize = AlignUp(info.ScratchDataSizeInBytes, kAlign);
        if (scratchUsed + scratchSize > kScratchBytes) {
            if (scratchUsed == 0) {
                NOVA_LOG_ERROR("Ray tracing: mesh needs {} MiB of scratch; skipped", scratchSize >> 20);
                m_pending.erase(pending);
                m_pendingOrder.pop_front();
                continue;
            }
            break; // this frame's scratch is used up
        }
        const auto blas = AllocateBlas(AlignUp(info.ResultDataMaxSizeInBytes, kAlign));
        if (!blas) {
            m_pending.erase(pending);
            m_pendingOrder.pop_front();
            continue;
        }

        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC build{};
        build.Inputs = inputs;
        build.DestAccelerationStructureData = blas->address;
        build.ScratchAccelerationStructureData = m_scratch->GetGPUVirtualAddress() + scratchUsed;
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC postbuild{};
        postbuild.InfoType = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_COMPACTED_SIZE;
        postbuild.DestBuffer = m_postbuild->GetGPUVirtualAddress() +
                               (u64{batch.region} * kMaxBuildsPerFrame + batch.builds.size()) * sizeof(u64);
        cmd->BuildRaytracingAccelerationStructure(&build, 1, &postbuild);
        batch.builds.emplace_back(key, *blas);
        scratchUsed += scratchSize;

        if (const auto old = m_blas.find(key); old != m_blas.end()) {
            FreeBlas(old->second, releaseFence); // earlier frames in flight may still trace it
        }
        m_blas.insert_or_assign(key, *blas);
        m_worldRevision += key.object == kWorldObject ? 1u : 0u;
        m_changed.push_back(key);
        m_pending.erase(pending);
        m_pendingOrder.pop_front();
        ++m_stats.buildsThisFrame;
        quadsBuilt += quadCount;
    }
    if (m_stats.buildsThisFrame > 0 || compactedThisFrame > 0) {
        // Builds and copies must finish before the TLAS build reads them.
        const auto barrier = CD3DX12_RESOURCE_BARRIER::UAV(nullptr);
        cmd->ResourceBarrier(1, &barrier);
    }
    if (!batch.builds.empty()) {
        // Compacted sizes to the readback buffer; read once this frame's fence has passed.
        const u64 offset = u64{batch.region} * kMaxBuildsPerFrame * sizeof(u64);
        const auto toCopy = CD3DX12_RESOURCE_BARRIER::Transition(m_postbuild.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                                                 D3D12_RESOURCE_STATE_COPY_SOURCE);
        cmd->ResourceBarrier(1, &toCopy);
        cmd->CopyBufferRegion(m_postbuildReadback.Get(), offset, m_postbuild.Get(), offset, batch.builds.size() * sizeof(u64));
        const auto toUav = CD3DX12_RESOURCE_BARRIER::Transition(m_postbuild.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE,
                                                                D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        cmd->ResourceBarrier(1, &toUav);
        m_nextRegion = (m_nextRegion + 1) % kCompactionRegions;
        m_batches.push_back(std::move(batch));
    }
    m_stats.blasCount = static_cast<u32>(m_blas.size());
    m_stats.pendingBuilds = static_cast<u32>(m_pending.size());
    m_stats.blasBytes = 0;
    m_stats.blasReserved = 0;
    for (const Page& p : m_pages) {
        if (p.buffer) {
            m_stats.blasBytes += p.ranges.BytesAllocated();
            m_stats.blasReserved += p.ranges.Capacity();
        }
    }
    m_stats.blasReservedPeak = std::max(m_stats.blasReservedPeak, m_stats.blasReserved);
}

D3D12_GPU_VIRTUAL_ADDRESS RayTracingScene::RecordTopLevel(ID3D12GraphicsCommandList4* cmd, TopLevelKind kind,
                                                          D3D12_GPU_VIRTUAL_ADDRESS instances, u32 count, u64 releaseFence) {
    if (instances == 0 || count == 0) {
        return 0;
    }
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs{};
    inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
    // The world's structure is traced for many frames once everything is loaded.
    inputs.Flags = kind == TopLevelKind::World && m_pending.empty()
                       ? D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE
                       : D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD;
    inputs.NumDescs = count;
    inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    inputs.InstanceDescs = instances;
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info{};
    m_device->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &info);

    const size_t k = static_cast<size_t>(kind);
    TopLevel& tl = m_topLevel[k][m_topLevelBuilds[k]++ % kFramesInFlight];
    if (tl.resultSize < info.ResultDataMaxSizeInBytes || tl.scratchSize < info.ScratchDataSizeInBytes) {
        // Grow with headroom, rarely: making buffers holds up the frame. The old ones may still be in
        // use by frames in flight.
        inputs.NumDescs = std::max(count * 2, kind == TopLevelKind::World ? kMinWorldInstances : kMinMovingInstances);
        m_device->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &info);
        inputs.NumDescs = count;
        if (tl.result) {
            m_retiredBuffers.emplace_back(releaseFence, tl.result);
            m_retiredBuffers.emplace_back(releaseFence, tl.scratch);
        }
        tl.resultSize = AlignUp(info.ResultDataMaxSizeInBytes, kAlign);
        tl.scratchSize = AlignUp(info.ScratchDataSizeInBytes, kAlign);
        auto result = CreateBuffer(tl.resultSize, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE,
                                   D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, L"RT TLAS");
        auto scratch = CreateBuffer(tl.scratchSize, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                    D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, L"RT TLAS Scratch");
        if (!result || !scratch) {
            tl = {};
            return 0;
        }
        tl.result = std::move(*result);
        tl.scratch = std::move(*scratch);
    }

    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC build{};
    build.Inputs = inputs;
    build.DestAccelerationStructureData = tl.result->GetGPUVirtualAddress();
    build.ScratchAccelerationStructureData = tl.scratch->GetGPUVirtualAddress();
    cmd->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
    const auto barrier = CD3DX12_RESOURCE_BARRIER::UAV(tl.result.Get());
    cmd->ResourceBarrier(1, &barrier);
    return tl.result->GetGPUVirtualAddress();
}

} // namespace nova
