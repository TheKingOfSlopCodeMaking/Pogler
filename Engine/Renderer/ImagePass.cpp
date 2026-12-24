#include "Renderer/ImagePass.h"

#include <algorithm>
#include <array>
#include <cstring>

#include "Renderer/DX12/ShaderBytecode.h"

namespace nova {
namespace {

struct ImageConstants {
    f32 rect[4];
    f32 tint[4];
    VideoColors colors;
    f32 unused[2]{};
};
static_assert(sizeof(ImageConstants) == 16 * sizeof(u32), "must match IMAGE_ROOT_SIGNATURE and VIDEO_ROOT_SIGNATURE");

} // namespace

VideoColors ColorsOf(bool bt709, bool fullRange) {
    // From the shares of red and blue in brightness (ITU-R BT.709 / BT.601).
    const f32 kr = bt709 ? 0.2126f : 0.299f;
    const f32 kb = bt709 ? 0.0722f : 0.114f;
    const f32 kg = 1.0f - kr - kb;
    const f32 color = fullRange ? 1.0f : 255.0f / 224.0f;
    return {.redCr = 2.0f * (1.0f - kr) * color,
            .greenCb = -2.0f * (1.0f - kb) * kb / kg * color,
            .greenCr = -2.0f * (1.0f - kr) * kr / kg * color,
            .blueCb = 2.0f * (1.0f - kb) * color,
            .offset = fullRange ? 0.0f : 16.0f / 255.0f,
            .scale = fullRange ? 1.0f : 255.0f / 219.0f};
}

std::vector<MipLevel> BuildMips(u32 width, u32 height, std::span<const u8> rgba) {
    NOVA_ASSERT(width > 0 && height > 0 && rgba.size() == size_t{width} * height * 4);
    std::vector<MipLevel> levels;
    levels.push_back({width, height, {rgba.begin(), rgba.end()}});
    std::vector<u8>& first = levels.front().rgba;
    for (size_t i = 0; i < first.size(); i += 4) {
        const u32 alpha = first[i + 3];
        for (size_t c = 0; c < 3; ++c) {
            first[i + c] = static_cast<u8>((first[i + c] * alpha + 127) / 255);
        }
    }
    while (levels.back().width > 1 || levels.back().height > 1) {
        const MipLevel& from = levels.back();
        MipLevel to{std::max(from.width / 2, 1u), std::max(from.height / 2, 1u), {}};
        to.rgba.resize(size_t{to.width} * to.height * 4);
        for (u32 y = 0; y < to.height; ++y) {
            const u32 y0 = std::min(y * 2, from.height - 1), y1 = std::min(y * 2 + 1, from.height - 1);
            for (u32 x = 0; x < to.width; ++x) {
                const u32 x0 = std::min(x * 2, from.width - 1), x1 = std::min(x * 2 + 1, from.width - 1);
                for (u32 c = 0; c < 4; ++c) {
                    const auto at = [&](u32 px, u32 py) { return u32{from.rgba[(size_t{py} * from.width + px) * 4 + c]}; };
                    to.rgba[(size_t{y} * to.width + x) * 4 + c] =
                        static_cast<u8>((at(x0, y0) + at(x1, y0) + at(x0, y1) + at(x1, y1) + 2) / 4);
                }
            }
        }
        levels.push_back(std::move(to));
    }
    return levels;
}

Result<std::unique_ptr<ImagePass>> ImagePass::Create(ID3D12Device* device, const std::filesystem::path& shaderDirectory,
                                                      DXGI_FORMAT renderTargetFormat) {
    auto vs = dx12::ShaderBytecode::LoadFromFile(shaderDirectory / "Image.vs.cso");
    if (!vs) {
        return std::unexpected(vs.error());
    }
    auto ps = dx12::ShaderBytecode::LoadFromFile(shaderDirectory / "Image.ps.cso");
    if (!ps) {
        return std::unexpected(ps.error());
    }
    auto pass = std::unique_ptr<ImagePass>(new ImagePass());
    NOVA_HR_TRY(device->CreateRootSignature(0, vs->Data(), vs->Size(), IID_PPV_ARGS(&pass->m_rootSignature)));
    dx12::SetDebugName(pass->m_rootSignature.Get(), L"Image RootSignature");

    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso{};
    pso.pRootSignature = pass->m_rootSignature.Get();
    pso.VS = vs->Get();
    pso.PS = ps->Get();
    pso.BlendState = CD3DX12_BLEND_DESC(D3D12_DEFAULT);
    D3D12_RENDER_TARGET_BLEND_DESC& blend = pso.BlendState.RenderTarget[0];
    blend.BlendEnable = TRUE;
    blend.SrcBlend = D3D12_BLEND_ONE;
    blend.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
    blend.BlendOp = D3D12_BLEND_OP_ADD;
    pso.SampleMask = UINT_MAX;
    pso.RasterizerState = CD3DX12_RASTERIZER_DESC(D3D12_DEFAULT);
    pso.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pso.DepthStencilState.DepthEnable = FALSE;
    pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pso.NumRenderTargets = 1;
    pso.RTVFormats[0] = renderTargetFormat;
    pso.SampleDesc = {1, 0};
    NOVA_HR_TRY(device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&pass->m_pipeline)));
    dx12::SetDebugName(pass->m_pipeline.Get(), L"Image PSO");

    auto video = dx12::ShaderBytecode::LoadFromFile(shaderDirectory / "ImageVideo.ps.cso");
    if (!video) {
        return std::unexpected(video.error());
    }
    NOVA_HR_TRY(device->CreateRootSignature(0, video->Data(), video->Size(), IID_PPV_ARGS(&pass->m_videoRootSignature)));
    dx12::SetDebugName(pass->m_videoRootSignature.Get(), L"Video RootSignature");
    pso.pRootSignature = pass->m_videoRootSignature.Get();
    pso.PS = video->Get();
    NOVA_HR_TRY(device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&pass->m_videoPipeline)));
    dx12::SetDebugName(pass->m_videoPipeline.Get(), L"Video PSO");
    return pass;
}

Result<u32> ImagePass::Add(ID3D12Device* device, dx12::CommandQueue& queue, dx12::DescriptorHeap& heap, u32 width, u32 height,
                           std::span<const u8> rgba) {
    if (width == 0 || height == 0 || width > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
        height > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION || rgba.size() != size_t{width} * height * 4) {
        return MakeError("a picture of {} x {} pixels cannot be shown", width, height);
    }
    const std::vector<MipLevel> levels = BuildMips(width, height, rgba);
    const UINT count = static_cast<UINT>(levels.size());

    Texture texture;
    const CD3DX12_HEAP_PROPERTIES defaultHeap(D3D12_HEAP_TYPE_DEFAULT);
    const CD3DX12_RESOURCE_DESC desc =
        CD3DX12_RESOURCE_DESC::Tex2D(DXGI_FORMAT_R8G8B8A8_UNORM, width, height, 1, static_cast<UINT16>(count));
    NOVA_HR_TRY(device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                IID_PPV_ARGS(&texture.resource)));
    dx12::SetDebugName(texture.resource.Get(), L"Screen image");

    dx12::ComPtr<ID3D12Resource> upload;
    const CD3DX12_HEAP_PROPERTIES uploadHeap(D3D12_HEAP_TYPE_UPLOAD);
    const CD3DX12_RESOURCE_DESC uploadDesc = CD3DX12_RESOURCE_DESC::Buffer(GetRequiredIntermediateSize(texture.resource.Get(), 0, count));
    NOVA_HR_TRY(device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &uploadDesc, D3D12_RESOURCE_STATE_GENERIC_READ,
                                                nullptr, IID_PPV_ARGS(&upload)));
    dx12::ComPtr<ID3D12CommandAllocator> allocator;
    dx12::ComPtr<ID3D12GraphicsCommandList> cmd;
    NOVA_HR_TRY(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));
    NOVA_HR_TRY(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&cmd)));

    std::vector<D3D12_SUBRESOURCE_DATA> data;
    for (const MipLevel& level : levels) {
        const LONG_PTR row = static_cast<LONG_PTR>(level.width) * 4;
        data.push_back({level.rgba.data(), row, row * static_cast<LONG_PTR>(level.height)});
    }
    if (UpdateSubresources(cmd.Get(), texture.resource.Get(), upload.Get(), 0, 0, count, data.data()) == 0) {
        return MakeError("copying a picture to the GPU failed");
    }
    const auto toShader = CD3DX12_RESOURCE_BARRIER::Transition(texture.resource.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                                                               D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    cmd->ResourceBarrier(1, &toShader);
    NOVA_HR_TRY(cmd->Close());
    const auto slot = heap.Allocate();
    if (!slot) {
        return MakeError("descriptor heap exhausted (pictures)");
    }
    ID3D12CommandList* lists[] = {cmd.Get()};
    queue.Execute(lists);
    queue.Flush(); // the upload buffer goes away with this function

    texture.srv = *slot;
    device->CreateShaderResourceView(texture.resource.Get(), nullptr, heap.Cpu(*slot));
    m_textures.push_back(std::move(texture));
    return static_cast<u32>(m_textures.size() - 1);
}

Result<u32> ImagePass::AddVideo(ID3D12Device* device, dx12::DescriptorHeap& heap, u32 width, u32 height, const VideoColors& colors) {
    if (width == 0 || height == 0 || width % 2 != 0 || height % 2 != 0 || width > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
        height > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION) {
        return MakeError("a video of {} x {} pixels cannot be shown", width, height);
    }
    Texture texture{.colors = colors, .width = width, .height = height};
    const CD3DX12_HEAP_PROPERTIES defaultHeap(D3D12_HEAP_TYPE_DEFAULT);
    const CD3DX12_RESOURCE_DESC brightness = CD3DX12_RESOURCE_DESC::Tex2D(DXGI_FORMAT_R8_UNORM, width, height, 1, 1);
    const CD3DX12_RESOURCE_DESC color = CD3DX12_RESOURCE_DESC::Tex2D(DXGI_FORMAT_R8G8_UNORM, width / 2, height / 2, 1, 1);
    NOVA_HR_TRY(device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &brightness, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                                nullptr, IID_PPV_ARGS(&texture.resource)));
    NOVA_HR_TRY(device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &color, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                                nullptr, IID_PPV_ARGS(&texture.color)));
    dx12::SetDebugName(texture.resource.Get(), L"Video brightness");
    dx12::SetDebugName(texture.color.Get(), L"Video color");
    const auto first = heap.Allocate();
    const auto second = heap.Allocate();
    if (!first || !second || *second != *first + 1) {
        return MakeError("descriptor heap exhausted (video)");
    }
    texture.srv = *first;
    device->CreateShaderResourceView(texture.resource.Get(), nullptr, heap.Cpu(*first));
    device->CreateShaderResourceView(texture.color.Get(), nullptr, heap.Cpu(*second));
    m_textures.push_back(std::move(texture));
    return static_cast<u32>(m_textures.size() - 1);
}

void ImagePass::SetVideoFrame(u32 image, std::vector<u8> nv12) {
    NOVA_ASSERT(image < m_textures.size() && m_textures[image].color);
    Texture& t = m_textures[image];
    NOVA_ASSERT(nv12.size() == size_t{t.width} * t.height * 3 / 2);
    t.next = std::move(nv12);
}

void ImagePass::RecordUploads(ID3D12GraphicsCommandList* cmd, dx12::UploadRing& ring) {
    for (Texture& t : m_textures) {
        if (t.next.empty()) {
            continue;
        }
        // Both planes have rows of `width` bytes; on the GPU's side rows start at multiples of 256.
        const u32 pitch = (t.width + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1u);
        const u64 brightnessBytes =
            (u64{pitch} * t.height + D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1) & ~(u64{D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT} - 1);
        const auto staging = ring.Allocate(brightnessBytes + u64{pitch} * (t.height / 2), D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
        if (!staging) {
            continue;
        }
        u8* const to = static_cast<u8*>(staging->cpu);
        const u8* from = t.next.data();
        for (u32 y = 0; y < t.height; ++y, from += t.width) {
            std::memcpy(to + u64{pitch} * y, from, t.width);
        }
        for (u32 y = 0; y < t.height / 2; ++y, from += t.width) {
            std::memcpy(to + brightnessBytes + u64{pitch} * y, from, t.width);
        }
        std::array<D3D12_RESOURCE_BARRIER, 2> barriers{
            CD3DX12_RESOURCE_BARRIER::Transition(t.resource.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST),
            CD3DX12_RESOURCE_BARRIER::Transition(t.color.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST)};
        cmd->ResourceBarrier(2, barriers.data());
        const D3D12_PLACED_SUBRESOURCE_FOOTPRINT brightness{staging->offset, {DXGI_FORMAT_R8_UNORM, t.width, t.height, 1, pitch}};
        const D3D12_PLACED_SUBRESOURCE_FOOTPRINT color{staging->offset + brightnessBytes,
                                                       {DXGI_FORMAT_R8G8_UNORM, t.width / 2, t.height / 2, 1, pitch}};
        const CD3DX12_TEXTURE_COPY_LOCATION toBrightness(t.resource.Get(), 0), fromBrightness(staging->resource, brightness);
        const CD3DX12_TEXTURE_COPY_LOCATION toColor(t.color.Get(), 0), fromColor(staging->resource, color);
        cmd->CopyTextureRegion(&toBrightness, 0, 0, 0, &fromBrightness, nullptr);
        cmd->CopyTextureRegion(&toColor, 0, 0, 0, &fromColor, nullptr);
        for (D3D12_RESOURCE_BARRIER& b : barriers) {
            std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
        }
        cmd->ResourceBarrier(2, barriers.data());
        t.next.clear();
        t.filled = true;
    }
}

void ImagePass::Record(ID3D12GraphicsCommandList* cmd, const dx12::DescriptorHeap& heap, std::span<const ScreenImage> images,
                       u32 viewportWidth, u32 viewportHeight) const {
    if (viewportWidth == 0 || viewportHeight == 0) {
        return;
    }
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    const f32 sx = 2.0f / static_cast<f32>(viewportWidth), sy = 2.0f / static_cast<f32>(viewportHeight);
    for (const ScreenImage& i : images) {
        if (i.image >= m_textures.size()) {
            continue;
        }
        const Texture& t = m_textures[i.image];
        const bool video = t.color != nullptr;
        if (video && !t.filled) {
            continue;
        }
        cmd->SetGraphicsRootSignature(video ? m_videoRootSignature.Get() : m_rootSignature.Get());
        cmd->SetPipelineState(video ? m_videoPipeline.Get() : m_pipeline.Get());
        const ImageConstants constants{
            {i.x * sx - 1.0f, 1.0f - i.y * sy, (i.x + i.width) * sx - 1.0f, 1.0f - (i.y + i.height) * sy},
            {i.brightness, i.brightness, i.brightness, 1.0f},
            t.colors};
        cmd->SetGraphicsRoot32BitConstants(0, sizeof(constants) / sizeof(u32), &constants, 0);
        cmd->SetGraphicsRootDescriptorTable(1, heap.Gpu(t.srv));
        cmd->DrawInstanced(4, 1, 0, 0);
    }
}

} // namespace nova
