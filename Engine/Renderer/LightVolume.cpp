#include "Renderer/LightVolume.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>
#include <span>

#include "Core/Log.h"
#include "Renderer/DX12/DescriptorHeap.h"
#include "Renderer/DX12/ShaderBytecode.h"
#include "Renderer/DX12/UploadRing.h"
#include "Voxel/VoxelConstants.h"

using namespace DirectX;

namespace nova {
namespace {

constexpr D3D12_RESOURCE_STATES kReadState =
    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
constexpr size_t kUploadWords = 4 + 2 * voxel::kLightCellCount;
constexpr f32 kFineCellMeters = voxel::kDefaultVoxelSize * voxel::kLightCellVoxels;
constexpr i32 kLampMargin = 5; // blocks around the window whose lamps shine into it

struct LightConstantsGpu {
    i32 windowOrigin[3];
    u32 frame;
    XMFLOAT3 horizon;
    f32 sunIntensity;
    XMFLOAT3 zenith;
    u32 lampCount;
    XMFLOAT3 toSun;
    u32 rays;
    XMFLOAT3 sunColor;
    f32 padding;
    i32 cells[3];
    f32 padding2;
};
static_assert(sizeof(LightConstantsGpu) == 96);

constexpr UINT kRootConstants = 0;
constexpr UINT kRootInput = 1;
constexpr UINT kRootLamps = 2;
constexpr UINT kRootScene = 3;
constexpr UINT kRootOutput = 4;
constexpr u32 kLampInterval = 8; // frames between looks at all lamps while they change (walls coming down)

i32 FloorDiv(i32 v, i32 n) { return v >= 0 ? v / n : -((-v + n - 1) / n); }

i32 Wrap(i32 v, i32 n) {
    const i32 m = v % n;
    return m < 0 ? m + n : m;
}

bool Near(const XMFLOAT3& a, const XMFLOAT3& b) {
    return std::abs(a.x - b.x) + std::abs(a.y - b.y) + std::abs(a.z - b.z) < 1e-3f;
}

} // namespace

Result<std::unique_ptr<LightVolume>> LightVolume::Create(ID3D12Device* device, dx12::DescriptorHeap& heap,
                                                         const std::filesystem::path& shaderDirectory, const Desc& settings) {
    D3D12_FEATURE_DATA_D3D12_OPTIONS options{};
    D3D12_FEATURE_DATA_FORMAT_SUPPORT support{DXGI_FORMAT_R16G16B16A16_FLOAT};
    if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options))) ||
        !options.TypedUAVLoadAdditionalFormats ||
        FAILED(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support))) ||
        (support.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD) == 0) {
        NOVA_LOG_INFO("Indirect light: not available (needs typed UAV loads); using a constant sky light");
        return std::unique_ptr<LightVolume>();
    }
    auto upload = dx12::ShaderBytecode::LoadFromFile(shaderDirectory / "LightUpload.cs.cso");
    auto trace = dx12::ShaderBytecode::LoadFromFile(shaderDirectory / "LightTrace.cs.cso");
    if (!upload || !trace) {
        return std::unexpected(!upload ? upload.error() : trace.error());
    }
    auto volume = std::unique_ptr<LightVolume>(new LightVolume());
    volume->m_desc = settings;
    const std::array<i32, 3>& blocks = volume->m_desc.blocks;
    NOVA_HR_TRY(device->CreateRootSignature(0, upload->Data(), upload->Size(), IID_PPV_ARGS(&volume->m_rootSignature)));
    D3D12_COMPUTE_PIPELINE_STATE_DESC pso{};
    pso.pRootSignature = volume->m_rootSignature.Get();
    pso.CS = upload->Get();
    NOVA_HR_TRY(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&volume->m_uploadPipeline)));
    pso.CS = trace->Get();
    NOVA_HR_TRY(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&volume->m_tracePipeline)));

    struct Spec {
        DXGI_FORMAT resource, srv, uav;
        const wchar_t* name;
    };
    // Emission is packed shared-exponent color in plain integers (that format cannot be written).
    const Spec specs[4] = {
        {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM, L"NOVA Light: albedo"},
        {DXGI_FORMAT_R32_UINT, DXGI_FORMAT_R32_UINT, DXGI_FORMAT_R32_UINT, L"NOVA Light: emission"},
        {DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT, L"NOVA Light: light"},
        {DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT, L"NOVA Light: direction"},
    };
    // 4 SRVs (scene, light) and 4 UAVs, one block of consecutive descriptors.
    std::array<u32, 8> slots{};
    for (size_t i = 0; i < slots.size(); ++i) {
        const auto slot = heap.Allocate();
        if (!slot || (i > 0 && *slot != slots[i - 1] + 1)) {
            return MakeError("light volume: no consecutive descriptors left");
        }
        slots[i] = *slot;
    }
    constexpr u32 kCells = voxel::kLightCellsPerChunk;
    for (u32 i = 0; i < 4; ++i) {
        const CD3DX12_HEAP_PROPERTIES defaultHeap(D3D12_HEAP_TYPE_DEFAULT);
        const CD3DX12_RESOURCE_DESC desc =
            CD3DX12_RESOURCE_DESC::Tex3D(specs[i].resource, static_cast<u32>(blocks[0]) * kCells, static_cast<u32>(blocks[1]) * kCells,
                                         static_cast<UINT16>(static_cast<u32>(blocks[2]) * kCells), 1, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        NOVA_HR_TRY(device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &desc, kReadState, nullptr,
                                                    IID_PPV_ARGS(&volume->m_textures[i])));
        dx12::SetDebugName(volume->m_textures[i].Get(), specs[i].name);
        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = specs[i].srv;
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Texture3D.MipLevels = 1;
        device->CreateShaderResourceView(volume->m_textures[i].Get(), &srv, heap.Cpu(slots[i]));
        D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
        uav.Format = specs[i].uav;
        uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D;
        uav.Texture3D.WSize = static_cast<UINT>(-1);
        device->CreateUnorderedAccessView(volume->m_textures[i].Get(), nullptr, &uav, heap.Cpu(slots[4 + i]));
    }
    volume->m_sceneTable = heap.Gpu(slots[0]);
    volume->m_lightTable = heap.Gpu(slots[2]);
    volume->m_outputTable = heap.Gpu(slots[4]);
    volume->m_slots.resize(static_cast<size_t>(blocks[0]) * static_cast<size_t>(blocks[1]) * static_cast<size_t>(blocks[2]));
    NOVA_LOG_INFO("Indirect light: {} x {} x {} cells of {:.0f} cm around the camera", blocks[0] * 8, blocks[1] * 8, blocks[2] * 8,
                  kFineCellMeters * static_cast<f32>(settings.blockChunks) * 100.0f);
    return volume;
}

void LightVolume::SetChunk(voxel::ChunkCoord coord, std::shared_ptr<const voxel::ChunkLightCells> cells) {
    if (cells && cells->empty) {
        cells = nullptr;
    }
    const i32 n = m_desc.blockChunks;
    if (n == 1) {
        SetBlock(coord, std::move(cells));
        return;
    }
    const voxel::ChunkCoord block{FloorDiv(coord.x, n), FloorDiv(coord.y, n), FloorDiv(coord.z, n)};
    const auto known = m_cells.find(block);
    if (known == m_cells.end() && !cells) {
        return;
    }
    auto changed = known != m_cells.end() ? std::make_unique<voxel::ChunkLightCells>(*known->second) : std::make_unique<voxel::ChunkLightCells>();
    voxel::CoarsenLightCells(cells.get(), {coord.x - block.x * n, coord.y - block.y * n, coord.z - block.z * n}, *changed);
    SetBlock(block, changed->empty ? nullptr : std::move(changed));
}

void LightVolume::SetBlock(voxel::ChunkCoord coord, std::shared_ptr<const voxel::ChunkLightCells> cells) {
    const auto known = m_cells.find(coord);
    if (cells ? known != m_cells.end() && known->second->albedo == cells->albedo && known->second->emission == cells->emission
              : known == m_cells.end()) {
        return; // looks the same
    }
    // Its lamps. A change of them is seen from far away.
    Glow glow;
    if (cells && cells->glows) {
        glow.fine = voxel::FindGlow(*cells, 4);
        if (const auto whole = voxel::FindGlow(*cells, voxel::kLightCellsPerChunk); !whole.empty()) {
            glow.whole = whole.front();
        }
    }
    const auto lit = m_glow.find(coord);
    const bool lampsChanged = lit != m_glow.end() ? lit->second.fine != glow.fine : !glow.fine.empty();
    if (lampsChanged) {
        m_lampsChanged = true;
        if (glow.fine.empty()) {
            m_glow.erase(coord);
        } else {
            m_glow.insert_or_assign(coord, std::move(glow));
        }
    }
    if (cells) {
        m_cells.insert_or_assign(coord, std::move(cells));
    } else {
        m_cells.erase(known);
    }

    const std::array<i32, 3>& blocks = m_desc.blocks;
    const auto slotOf = [&](i32 x, i32 y, i32 z) -> Slot& { return m_slots[SlotIndex(Wrap(x, blocks[0]), Wrap(y, blocks[1]), Wrap(z, blocks[2]))]; };
    Slot& slot = slotOf(coord.x, coord.y, coord.z);
    if (slot.coord != coord) {
        return; // not in the window
    }
    if (!slot.dirty) {
        slot.dirty = true;
        m_waiting.push_back(static_cast<u32>(&slot - m_slots.data()));
    }
    m_changedUntil = m_frame + kAdaptFrames;
    if (lampsChanged) {
        m_adaptFrames = kAdaptFrames;
    }
    const i32 r = m_desc.nearBlocks;
    for (i32 y = -r; y <= r; ++y) {
        for (i32 z = -r; z <= r; ++z) {
            for (i32 x = -r; x <= r; ++x) {
                Slot& close = slotOf(coord.x + x, coord.y + y, coord.z + z);
                if (close.coord == voxel::ChunkCoord{coord.x + x, coord.y + y, coord.z + z}) {
                    close.adaptUntil = m_frame + kAdaptFrames;
                }
            }
        }
    }
}

void LightVolume::CollectLamps() {
    m_lampsChanged = false;
    struct Near {
        const Glow* glow;
        std::array<f32, 3> corner; // window cells
        f32 distance;              // from the middle of the window, blocks
    };
    std::vector<Near> found;
    const std::array<i32, 3> first{m_window.x, m_window.y, m_window.z};
    for (const auto& [coord, glow] : m_glow) {
        const std::array<i32, 3> at{coord.x - first[0], coord.y - first[1], coord.z - first[2]};
        Near n{&glow, {}, 0.0f};
        bool inside = true;
        for (size_t a = 0; a < 3; ++a) {
            inside &= at[a] >= -kLampMargin && at[a] < m_desc.blocks[a] + kLampMargin;
            n.corner[a] = static_cast<f32>(at[a] * voxel::kLightCellsPerChunk);
            const f32 d = static_cast<f32>(at[a] - m_desc.blocks[a] / 2) + 0.5f;
            n.distance += d * d;
        }
        if (inside) {
            found.push_back(n);
        }
    }
    // Everyone gets one lamp per block; the closest ones are described in more detail as long as there is room.
    std::ranges::sort(found, {}, &Near::distance);
    if (found.size() > kMaxLamps) {
        NOVA_LOG_DEBUG("Indirect light: {} glowing blocks, only the closest {} count", found.size(), kMaxLamps);
        found.resize(kMaxLamps);
    }
    size_t room = kMaxLamps - found.size();
    m_lamps.clear();
    for (const Near& n : found) {
        const bool detailed = n.glow->fine.size() - 1 <= room;
        room -= detailed ? n.glow->fine.size() - 1 : 0;
        for (const voxel::GlowBlock& b : detailed ? std::span<const voxel::GlowBlock>(n.glow->fine) : std::span<const voxel::GlowBlock>(&n.glow->whole, 1)) {
            m_lamps.push_back({.center = {n.corner[0] + b.center[0], n.corner[1] + b.center[1], n.corner[2] + b.center[2]},
                               .emission = voxel::PackSharedExponent(b.emission),
                               .halfSize = {b.halfSize[0], b.halfSize[1], b.halfSize[2]},
                               .area = {b.area[0], b.area[1], b.area[2]}});
        }
    }
}

void LightVolume::Record(ID3D12GraphicsCommandList* cmd, dx12::UploadRing& ring, const LightVolumeView& view, u32 frameIndex) {
    const std::array<f32, 3> camera{view.cameraPosition.x, view.cameraPosition.y, view.cameraPosition.z};
    const std::array<f32, 3> center{view.center.x, view.center.y, view.center.z};
    std::array<i32, 3> first{};
    std::array<f32, 3> texel{}, windowMin{};
    const f64 blockMeters = static_cast<f64>(voxel::kChunkWorldSize) * m_desc.blockChunks;
    const f64 cellMeters = blockMeters / voxel::kLightCellsPerChunk;
    m_frame = frameIndex;
    for (size_t i = 0; i < 3; ++i) {
        first[i] = static_cast<i32>(std::floor(static_cast<f64>(center[i]) / blockMeters + 0.5)) - m_desc.blocks[i] / 2;
        const f64 cells = static_cast<f64>(camera[i]) / cellMeters;
        const f64 size = m_desc.blocks[i] * voxel::kLightCellsPerChunk;
        texel[i] = static_cast<f32>(cells - std::floor(cells / size) * size);
        windowMin[i] = static_cast<f32>(first[i] * blockMeters - static_cast<f64>(camera[i]));
    }
    m_cameraTexel = {texel[0], texel[1], texel[2]};
    m_windowMin = {windowMin[0], windowMin[1], windowMin[2]};
    if (const voxel::ChunkCoord window{first[0], first[1], first[2]}; !(m_window == window)) {
        m_window = window;
        m_lampsChanged = true;
        m_lampsFrame = frameIndex - kLampInterval;
        m_findWaiting = true;
    }

    // Which chunk belongs in each slot now; collect the slots to replace.
    if (std::exchange(m_findWaiting, false)) {
        m_waiting.clear();
        for (i32 y = 0; y < m_desc.blocks[1]; ++y) {
            for (i32 z = 0; z < m_desc.blocks[2]; ++z) {
                for (i32 x = 0; x < m_desc.blocks[0]; ++x) {
                    const u32 index = SlotIndex(x, y, z);
                    const voxel::ChunkCoord wanted{first[0] + Wrap(x - first[0], m_desc.blocks[0]), first[1] + Wrap(y - first[1], m_desc.blocks[1]),
                                                   first[2] + Wrap(z - first[2], m_desc.blocks[2])};
                    if (m_slots[index].dirty || !(m_slots[index].coord == wanted)) {
                        m_slots[index].dirty = true;
                        m_waiting.push_back(index);
                    }
                }
            }
        }
    }
    const size_t uploads = std::min<size_t>(m_waiting.size(), kUploadsPerFrame);
    m_dirtySlots.assign(m_waiting.end() - static_cast<std::ptrdiff_t>(uploads), m_waiting.end());

    const auto constants = ring.Allocate(sizeof(LightConstantsGpu), D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT);
    const auto lamps = ring.Allocate(kMaxLamps * sizeof(Lamp), 256);
    if (!constants || !lamps) {
        return;
    }
    if (m_lampsChanged && frameIndex - m_lampsFrame >= kLampInterval) {
        m_lampsFrame = frameIndex;
        CollectLamps();
    }
    std::memcpy(lamps->cpu, m_lamps.data(), m_lamps.size() * sizeof(Lamp));
    if (!Near(view.horizon, m_lastView.horizon) || !Near(view.zenith, m_lastView.zenith) ||
        !Near(view.sunDirection, m_lastView.sunDirection) || !Near(view.sunColor, m_lastView.sunColor) || std::abs(view.sunIntensity - m_lastView.sunIntensity) > 1e-3f) {
        m_adaptFrames = kAdaptFrames;
    }
    m_lastView = view;
    LightConstantsGpu c{};
    for (size_t i = 0; i < 3; ++i) {
        c.windowOrigin[i] = Wrap(first[i], m_desc.blocks[i]) * voxel::kLightCellsPerChunk;
    }
    c.frame = frameIndex;
    c.horizon = view.horizon;
    c.zenith = view.zenith;
    c.sunIntensity = view.sunIntensity;
    c.sunColor = view.sunColor;
    c.toSun = {-view.sunDirection.x, -view.sunDirection.y, -view.sunDirection.z};
    c.rays = kRays;
    c.lampCount = static_cast<u32>(m_lamps.size());
    for (size_t i = 0; i < 3; ++i) {
        c.cells[i] = m_desc.blocks[i] * voxel::kLightCellsPerChunk;
    }
    std::memcpy(constants->cpu, &c, sizeof(c));
    const bool adapting = m_adaptFrames > 0;
    if (adapting) {
        for (Slot& slot : m_slots) {
            slot.visits = 0; // light from there reaches everywhere
        }
    }
    m_adaptFrames -= m_adaptFrames > 0 ? 1 : 0;

    const auto transition = [&](size_t from, size_t to, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
        std::array<D3D12_RESOURCE_BARRIER, 4> barriers;
        u32 n = 0;
        for (size_t i = from; i < to; ++i) {
            barriers[n++] = CD3DX12_RESOURCE_BARRIER::Transition(m_textures[i].Get(), before, after);
        }
        cmd->ResourceBarrier(n, barriers.data());
    };
    cmd->SetComputeRootSignature(m_rootSignature.Get());
    cmd->SetComputeRootConstantBufferView(kRootConstants, constants->gpu);
    cmd->SetComputeRootShaderResourceView(kRootLamps, lamps->gpu);
    cmd->SetComputeRootDescriptorTable(kRootScene, m_sceneTable);
    cmd->SetComputeRootDescriptorTable(kRootOutput, m_outputTable);

    transition(2, 4, kReadState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    if (!m_dirtySlots.empty()) {
        const auto data = ring.Allocate(m_dirtySlots.size() * kUploadWords * sizeof(u32), 256);
        if (data) {
            m_waiting.resize(m_waiting.size() - m_dirtySlots.size());
            bool filledChanged = false;
            auto* words = static_cast<u32*>(data->cpu);
            for (const u32 index : m_dirtySlots) {
                const auto [x, y, z] = SlotPosition(index);
                Slot& slot = m_slots[index];
                const voxel::ChunkCoord wanted{first[0] + Wrap(x - first[0], m_desc.blocks[0]), first[1] + Wrap(y - first[1], m_desc.blocks[1]),
                                               first[2] + Wrap(z - first[2], m_desc.blocks[2])};
                const auto cells = m_cells.find(wanted);
                words[0] = static_cast<u32>(x) | (static_cast<u32>(y) << 8) | (static_cast<u32>(z) << 16);
                words[1] = slot.coord == wanted ? 0u : 1u;
                words[2] = cells != m_cells.end() ? 1u : 0u;
                words[3] = 0;
                if (cells != m_cells.end()) {
                    std::memcpy(words + 4, cells->second->albedo.data(), sizeof(cells->second->albedo));
                    std::memcpy(words + 4 + voxel::kLightCellCount, cells->second->emission.data(), sizeof(cells->second->emission));
                }
                words += kUploadWords;
                filledChanged |= slot.filled != (cells != m_cells.end());
                slot = {.coord = wanted, .dirty = false, .filled = cells != m_cells.end(), .adaptUntil = slot.coord == wanted ? slot.adaptUntil : 0u};
            }
            transition(0, 2, kReadState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            cmd->SetPipelineState(m_uploadPipeline.Get());
            cmd->SetComputeRootShaderResourceView(kRootInput, data->gpu);
            cmd->Dispatch(static_cast<UINT>(m_dirtySlots.size()), 1, 1);
            transition(0, 2, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kReadState);
            const D3D12_RESOURCE_BARRIER uav = CD3DX12_RESOURCE_BARRIER::UAV(nullptr);
            cmd->ResourceBarrier(1, &uav);

            // Slots worth tracing: something solid in them or next to them.
            if (filledChanged) {
                m_active.clear();
            }
            for (i32 y = 0; filledChanged && y < m_desc.blocks[1]; ++y) {
                for (i32 z = 0; z < m_desc.blocks[2]; ++z) {
                    for (i32 x = 0; x < m_desc.blocks[0]; ++x) {
                        const auto filled = [&](i32 dx, i32 dy, i32 dz) {
                            return m_slots[SlotIndex(Wrap(x + dx, m_desc.blocks[0]), Wrap(y + dy, m_desc.blocks[1]), Wrap(z + dz, m_desc.blocks[2]))].filled;
                        };
                        if (filled(0, 0, 0) || filled(1, 0, 0) || filled(-1, 0, 0) || filled(0, 1, 0) || filled(0, -1, 0) ||
                            filled(0, 0, 1) || filled(0, 0, -1)) {
                            m_active.push_back(static_cast<u32>(x) | (static_cast<u32>(y) << 8) | (static_cast<u32>(z) << 16));
                        }
                    }
                }
            }
        }
    }
    if (!m_active.empty()) {
        // All slots take turns; the rest of the frame's share goes to those that have not settled.
        if (const auto list = ring.Allocate(kMaxTraced * sizeof(u32), 256)) {
            auto* words = static_cast<u32*>(list->cpu);
            u32 count = 0;
            const auto take = [&](u32 packed) {
                Slot& slot = m_slots[SlotIndex(static_cast<i32>(packed & 255), static_cast<i32>((packed >> 8) & 255),
                                               static_cast<i32>(packed >> 16))];
                if (slot.tracedFrame != frameIndex) {
                    slot.tracedFrame = frameIndex;
                    if (slot.visits < kSettledVisits) {
                        ++slot.visits;
                    }
                    const u32 history = adapting                          ? kHistoryAll
                                        : slot.adaptUntil > frameIndex ? kHistoryNear
                                        : m_changedUntil > frameIndex  ? kHistoryChanging
                                                                       : kHistory;
                    words[count++] = packed | (history << 24);
                }
            };
            const u32 turns = adapting ? m_desc.tracedAdapting : m_desc.tracedSettled;
            for (size_t i = 0; i < std::min<size_t>(m_active.size(), turns); ++i) {
                m_nextTrace = (m_nextTrace + 1) % m_active.size();
                take(m_active[m_nextTrace]);
            }
            for (size_t i = 0; i < m_active.size() && count < m_desc.tracedPerFrame; ++i) {
                m_nextYoung = (m_nextYoung + 1) % m_active.size();
                const u32 packed = m_active[m_nextYoung];
                if (m_slots[SlotIndex(static_cast<i32>(packed & 255), static_cast<i32>((packed >> 8) & 255),
                                      static_cast<i32>(packed >> 16))].visits < kSettledVisits) {
                    take(packed);
                }
            }
            cmd->SetPipelineState(m_tracePipeline.Get());
            cmd->SetComputeRootShaderResourceView(kRootInput, list->gpu);
            cmd->Dispatch(count, 1, 1);
        }
    }
    transition(2, 4, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kReadState);
}

} // namespace nova
