#include "Editor/Editor.h"

#include <imgui.h>
#include <imgui_impl_dx12.h>
#include <imgui_impl_sdl3.h>

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <format>

#include "Core/Log.h"
#include "Graphics/Camera.h"
#include "Graphics/FlyCameraController.h"
#include "Platform/Window.h"
#include "Voxel/Materials.h"
#include "Voxel/VoxelConstants.h"

using namespace DirectX;

namespace nova {
namespace {

Renderer* RendererOf(ImGui_ImplDX12_InitInfo* info) {
    return static_cast<Renderer*>(info->UserData);
}

void AllocateDescriptor(ImGui_ImplDX12_InitInfo* info, D3D12_CPU_DESCRIPTOR_HANDLE* cpu, D3D12_GPU_DESCRIPTOR_HANDLE* gpu) {
    u64 c = 0, g = 0;
    if (!RendererOf(info)->AllocateShaderDescriptor(c, g)) {
        NOVA_LOG_ERROR("Editor: the shader-visible descriptor heap is full");
    }
    cpu->ptr = static_cast<SIZE_T>(c);
    gpu->ptr = g;
}

void FreeDescriptor(ImGui_ImplDX12_InitInfo* info, D3D12_CPU_DESCRIPTOR_HANDLE cpu, D3D12_GPU_DESCRIPTOR_HANDLE) {
    if (cpu.ptr != 0) {
        RendererOf(info)->FreeShaderDescriptor(cpu.ptr);
    }
}

const char* const kToolNames[] = {"Explosion", "Laser", "Builder", "Water"};
const char* const kDebugViews[] = {"Normal", "SSAO", "Bloom", "TAA off"};

} // namespace

Result<std::unique_ptr<Editor>> Editor::Create(Window& window, Renderer& renderer, const std::filesystem::path& iniFile) {
    auto editor = std::unique_ptr<Editor>(new Editor());
    editor->m_renderer = &renderer;
    editor->m_iniPath = iniFile.string();

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_DockingEnable;
    io.IniFilename = editor->m_iniPath.c_str();
    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 4.0f;
    style.Colors[ImGuiCol_WindowBg].w = 0.90f;
    // The built-in font is made of pixels and knows only Western letters.
    io.Fonts->AddFontDefault();
    editor->m_font = io.Fonts->Fonts[0];
    if (const char* windows = SDL_getenv("WINDIR")) {
        const std::filesystem::path file = std::filesystem::path(windows) / "Fonts" / "segoeui.ttf";
        std::error_code ec;
        if (std::filesystem::exists(file, ec)) {
            if (ImFont* font = io.Fonts->AddFontFromFileTTF(file.string().c_str(), 18.0f)) {
                editor->m_font = font;
            }
        }
    }

    editor->m_pixelFont = io.Fonts->AddFontDefaultBitmap();

    if (!ImGui_ImplSDL3_InitForD3D(window.SdlHandle())) {
        ImGui::DestroyContext();
        return std::unexpected(Error{"ImGui SDL3 backend initialization failed"});
    }
    const UiBackendInfo backend = renderer.GetUiBackendInfo();
    ImGui_ImplDX12_InitInfo init;
    init.Device = backend.device;
    init.CommandQueue = backend.queue;
    init.NumFramesInFlight = static_cast<int>(backend.framesInFlight);
    init.RTVFormat = static_cast<DXGI_FORMAT>(backend.backBufferFormat);
    init.DSVFormat = DXGI_FORMAT_UNKNOWN;
    init.UserData = &renderer;
    init.SrvDescriptorHeap = backend.shaderHeap;
    init.SrvDescriptorAllocFn = &AllocateDescriptor;
    init.SrvDescriptorFreeFn = &FreeDescriptor;
    if (!ImGui_ImplDX12_Init(&init)) {
        ImGui_ImplSDL3_Shutdown();
        ImGui::DestroyContext();
        return std::unexpected(Error{"ImGui DX12 backend initialization failed"});
    }

    Editor* raw = editor.get();
    renderer.SetUiCallback([raw](ID3D12GraphicsCommandList* cmd) {
        if (raw->m_frameStarted) {
            ImGui::Render();
            ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), cmd);
            raw->m_frameStarted = false;
        }
    });
    NOVA_LOG_INFO("Editor ready (Dear ImGui {}); F1 shows or hides it", IMGUI_VERSION);
    return editor;
}

Editor::~Editor() {
    m_renderer->SetUiCallback({});
    if (m_frameStarted) {
        ImGui::EndFrame();
    }
    m_renderer->WaitForGpu(); // the last frames still use the fonts: quitting from the menu always draws text
    ImGui_ImplDX12_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
}

void Editor::ProcessEvent(const SDL_Event& event) {
    ImGui_ImplSDL3_ProcessEvent(&event);
}

bool Editor::WantsMouse() const {
    return (m_visible || m_gamePanels) && ImGui::GetIO().WantCaptureMouse;
}

bool Editor::WantsKeyboard() const {
    return (m_visible && ImGui::GetIO().WantCaptureKeyboard) || WantsText();
}

bool Editor::WantsText() const {
    return m_chatWasOpen || ((m_visible || m_gamePanels) && ImGui::GetIO().WantTextInput);
}

void Editor::Update(EditorFrame& frame) {
    m_frameTimes[m_frameTimeIndex] = frame.stats.frameMs;
    m_frameTimeIndex = (m_frameTimeIndex + 1) % static_cast<u32>(m_frameTimes.size());

    if (m_frameStarted) {
        ImGui::EndFrame(); // the previous frame was never rendered (e.g. minimized)
    }
    ImGui_ImplDX12_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();
    m_frameStarted = true;

    DrawOutlines(frame);
    if (!frame.hint.empty()) {
        const ImVec2 screen = ImGui::GetMainViewport()->Size;
        const f32 size = std::max(18.0f, screen.y * 0.024f);
        const ImVec2 text = ImGui::GetFont()->CalcTextSizeA(size, 1e6f, 0.0f, frame.hint.c_str());
        const ImVec2 at((screen.x - text.x) * 0.5f, screen.y * 0.9f);
        ImDrawList* list = ImGui::GetBackgroundDrawList();
        list->AddRectFilled(ImVec2(at.x - 12, at.y - 7), ImVec2(at.x + text.x + 12, at.y + text.y + 7), IM_COL32(0, 0, 0, 130), 6.0f);
        list->AddText(ImGui::GetFont(), size, at, IM_COL32(255, 255, 255, 235), frame.hint.c_str());
    }
    DrawWorldMarks(frame);
    if (!frame.fps.empty()) {
        DrawFps(frame.fps);
    }
    if (frame.menu) { // nothing else is worked meanwhile
        m_gamePanels = false;
        DrawMenu(*frame.menu);
        return;
    }
    m_gamePanels = frame.build != nullptr || (frame.chat && frame.chat->open);
    if (frame.build) {
        DrawBuild(*frame.build);
    }
    if (frame.chat) {
        DrawChat(*frame.chat);
    }
    if (!m_visible) {
        return;
    }
    ImGui::DockSpaceOverViewport(0, nullptr, ImGuiDockNodeFlags_PassthruCentralNode);
    DrawRendering(frame);
    if (frame.model) {
        DrawModel(*frame.model);
        if (!m_allPanels) {
            return;
        }
    }
    DrawPerformance(frame);
    DrawGpu(frame);
    DrawCamera(frame);
    DrawWorld(frame);
    DrawMaterials(frame);
    DrawDebris(frame);
    DrawConsole();
}

void Editor::DrawPerformance(const EditorFrame& frame) {
    const EditorStats& s = frame.stats;
    const RenderStats& r = s.render;
    ImGui::SetNextWindowPos(ImVec2(10, 10), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(360, 420), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Performance")) {
        ImGui::End();
        return;
    }
    ImGui::Text("%.0f FPS  (%.2f ms)", s.fps, s.frameMs);
    f32 peak = 0.0f;
    for (const f32 t : m_frameTimes) peak = std::max(peak, t);
    ImGui::PlotLines("##frametimes", m_frameTimes.data(), static_cast<int>(m_frameTimes.size()),
                     static_cast<int>(m_frameTimeIndex), std::format("peak {:.2f} ms", peak).c_str(), 0.0f,
                     std::max(peak * 1.2f, 2.0f), ImVec2(-1, 60));
    if (ImGui::CollapsingHeader("Frame breakdown", ImGuiTreeNodeFlags_DefaultOpen)) {
        auto table = [](const char* id, const FrameProfiler& profile) {
            if (ImGui::BeginTable(id, 2, ImGuiTableFlags_SizingStretchProp)) {
                for (u32 i = 0; i < profile.SectionCount(); ++i) {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(profile.SectionName(i).c_str());
                    ImGui::TableNextColumn();
                    ImGui::Text("%.2f ms", profile.RecentMs(i));
                }
                ImGui::EndTable();
            }
        };
        if (s.cpuProfile) {
            ImGui::TextUnformatted("CPU");
            table("##cpu", *s.cpuProfile);
        }
        if (s.gpuProfile && r.gpuFrameMs > 0.0f) {
            ImGui::Text("GPU  %.2f ms", r.gpuFrameMs);
            table("##gpu", *s.gpuProfile);
        }
    }
    if (ImGui::CollapsingHeader("Rendering", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::Text("Chunks drawn %u / %u resident, hidden %u, outside %u", r.chunksDrawn, r.chunksResident, r.chunksHidden, r.chunksCulled);
        ImGui::Text("Triangles %.2f M, mesh %.1f MiB (%.1f MiB reserved)", static_cast<f64>(r.trianglesDrawn) / 1e6,
                    static_cast<f64>(r.chunkMeshBytes) / 1048576.0, static_cast<f64>(r.chunkMeshBytesReserved) / 1048576.0);
        ImGui::Text("Uploads pending %u, %.1f KiB this frame", r.pendingUploads, static_cast<f64>(r.bytesUploaded) / 1024.0);
        ImGui::Text("Water %u chunks, %llu quads", r.waterChunksDrawn, static_cast<unsigned long long>(r.waterQuadsDrawn));
        if (r.rtBlasCount > 0) {
            ImGui::Text("Ray tracing: %u BLAS (%.1f MiB), %u instances, %u pending", r.rtBlasCount,
                        static_cast<f64>(r.rtBlasBytes) / 1048576.0, r.rtInstances, r.rtPendingBuilds);
        }
    }
    if (ImGui::CollapsingHeader("World", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::Text("Chunks loaded %u, generating %u, meshing %u", s.chunksLoaded, s.pendingGeneration, s.pendingMeshing);
        ImGui::Text("Voxel data %.1f MiB, destroyed %llu voxels", static_cast<f64>(s.voxelBytes) / 1048576.0,
                    static_cast<unsigned long long>(s.voxelsDestroyed));
    }
    if (ImGui::CollapsingHeader("Physics & destruction", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::Text("Debris %u (%u moving), colliders %u, fractures %llu", s.debrisPieces, s.debrisActive, s.colliders,
                    static_cast<unsigned long long>(s.fractures));
        ImGui::Text("Bodies %u (%u awake)", s.physicsBodies, s.physicsActive);
        ImGui::Text("Last structure check: worker %.1f ms, main thread %.1f ms", s.structureWorkerMs, s.structureMainMs);
    }
    if (ImGui::CollapsingHeader("Water", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::Text("%.0f litres in %u chunks, %u cells moving", s.waterLitres, s.waterChunks, s.waterActiveCells);
        ImGui::Text("Step %.2f ms, meshing %.2f ms", s.waterStepMs, s.waterMeshMs);
    }
    ImGui::End();
}

void Editor::DrawGpu(const EditorFrame& frame) {
    if (!frame.gpu) {
        return;
    }
    ImGui::SetNextWindowPos(ImVec2(10, 440), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(360, 130), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("GPU")) {
        const GpuInfo& g = *frame.gpu;
        ImGui::TextWrapped("%s", g.adapterName.c_str());
        ImGui::Text("VRAM %llu MiB, feature level %s, %s", static_cast<unsigned long long>(g.dedicatedVideoMemoryBytes >> 20),
                    g.featureLevel.c_str(), g.shaderModel.c_str());
        ImGui::Text("Ray tracing: %s", frame.rayTracingAvailable ? "available (DXR 1.1)" : "not available");
    }
    ImGui::End();
}

void Editor::DrawCamera(EditorFrame& frame) {
    ImGui::SetNextWindowPos(ImVec2(10, 580), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(360, 140), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Camera") && frame.camera) {
        XMFLOAT3 p = frame.camera->Position();
        if (ImGui::DragFloat3("Position (m)", &p.x, 0.05f)) {
            frame.camera->SetPosition(p);
        }
        f32 yaw = XMConvertToDegrees(frame.camera->Yaw());
        f32 pitch = XMConvertToDegrees(frame.camera->Pitch());
        const bool yawChanged = ImGui::DragFloat("Yaw", &yaw, 0.5f);
        const bool pitchChanged = ImGui::DragFloat("Pitch", &pitch, 0.5f, -89.0f, 89.0f);
        if (yawChanged || pitchChanged) {
            frame.camera->SetYawPitch(XMConvertToRadians(yaw), XMConvertToRadians(pitch));
        }
        if (frame.cameraController) {
            f32 speed = frame.cameraController->MoveSpeed();
            if (ImGui::SliderFloat("Speed (m/s)", &speed, 0.1f, 50.0f, "%.1f", ImGuiSliderFlags_Logarithmic)) {
                frame.cameraController->SetMoveSpeed(speed);
            }
        }
    }
    ImGui::End();
}

void Editor::DrawRendering(EditorFrame& frame) {
    EditorSettings& s = *frame.settings;
    ImGui::SetNextWindowPos(ImVec2(ImGui::GetIO().DisplaySize.x - 370, 10), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(360, 360), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Rendering")) {
        if (!frame.model) {
            const i32 minutes = static_cast<i32>(s.hour * 60.0f);
            ImGui::SliderFloat("Time of day (N)", &s.hour, 0.0f, 23.99f,
                               std::format("{:02}:{:02}", minutes / 60, minutes % 60).c_str());
            ImGui::SliderFloat("Day length", &s.dayMinutes, 0.0f, 60.0f, s.dayMinutes > 0.0f ? "%.0f min" : "stands still");
            ImGui::ColorEdit3("Sun / moon color", s.sunColor.data(), ImGuiColorEditFlags_Float);
            ImGui::SliderFloat("Stars", &s.stars, 0.0f, 1.0f);
            ImGui::SliderFloat("Clouds", &s.clouds, 0.0f, 1.0f);
        }
        ImGui::SliderFloat("Exposure", &s.exposure, 0.1f, 3.0f);
        ImGui::SliderFloat("Sun intensity", &s.sunIntensity, 0.0f, 8.0f);
        ImGui::SliderFloat("Sun azimuth", &s.sunAzimuthDegrees, -180.0f, 180.0f, "%.0f deg");
        ImGui::SliderFloat("Sun elevation", &s.sunElevationDegrees, -20.0f, 89.0f, "%.0f deg");
        ImGui::Checkbox("Indirect light (glow, bounces)", &s.indirectLight);
        ImGui::ColorEdit3("Horizon", s.horizonColor.data(), ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
        ImGui::ColorEdit3("Zenith", s.zenithColor.data(), ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
        ImGui::SliderFloat("Fog density", &s.fogDensity, 0.0f, 0.2f, "%.3f /m");
        ImGui::SeparatorText("Effects");
        ImGui::SliderFloat("SSAO radius", &s.ssaoRadius, 0.05f, 2.0f, "%.2f m");
        ImGui::SliderFloat("SSAO strength", &s.ssaoStrength, 0.0f, 4.0f);
        ImGui::SliderFloat("Bloom threshold", &s.bloomThreshold, 0.2f, 10.0f);
        ImGui::SliderFloat("Bloom intensity", &s.bloomIntensity, 0.0f, 0.5f);
        ImGui::Combo("Debug view", &s.debugView, kDebugViews, IM_ARRAYSIZE(kDebugViews));
        ImGui::BeginDisabled(!frame.rayTracingAvailable);
        ImGui::Checkbox("Ray-traced shadows (DXR)", &s.rayTracedShadows);
        ImGui::EndDisabled();
        ImGui::Checkbox("VSync", &s.vsync);
        ImGui::SeparatorText("Debug drawing");
        ImGui::Checkbox("Chunk borders", &s.showChunkBounds);
        ImGui::SameLine();
        ImGui::Checkbox("Debris bounds", &s.showDebrisBounds);
    }
    ImGui::End();
}

void Editor::DrawWorld(EditorFrame& frame) {
    EditorSettings& s = *frame.settings;
    ImGui::SetNextWindowPos(ImVec2(ImGui::GetIO().DisplaySize.x - 370, 380), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(360, 170), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("World & tools")) {
        ImGui::Text("Seed %d, voxel %.1f cm", frame.stats.seed, voxel::kDefaultVoxelSize * 100.0f);
        if (ImGui::Button("Save world (F5)")) {
            s.saveRequested = true;
        }
        ImGui::SeparatorText("Tool (left mouse)");
        ImGui::Combo("Tool", &s.tool, kToolNames, IM_ARRAYSIZE(kToolNames));
        const size_t t = static_cast<size_t>(std::clamp(s.tool, 0, 3));
        ImGui::SliderFloat("Radius", &s.toolRadiusMeters[t], 0.025f, 3.0f, "%.2f m", ImGuiSliderFlags_Logarithmic);
    }
    ImGui::End();
}

void Editor::DrawMaterials(EditorFrame& frame) {
    if (!frame.materials) {
        return;
    }
    ImGui::SetNextWindowPos(ImVec2(ImGui::GetIO().DisplaySize.x - 370, 560), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(360, 300), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Materials")) {
        const auto materials = frame.materials->AllMutable();
        if (ImGui::BeginTable("materials", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_ScrollY)) {
            ImGui::TableSetupColumn("Name");
            ImGui::TableSetupColumn("Color");
            ImGui::TableSetupColumn("Strength");
            ImGui::TableSetupColumn("kg/m3");
            ImGui::TableSetupColumn("Span");
            ImGui::TableHeadersRow();
            for (size_t i = 1; i < materials.size(); ++i) {
                voxel::MaterialDesc& m = materials[i];
                ImGui::PushID(static_cast<int>(i));
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(m.name.c_str());
                ImGui::TableNextColumn();
                bool changed = ImGui::ColorEdit3("##color", &m.baseColor.r, ImGuiColorEditFlags_NoInputs);
                ImGui::TableNextColumn();
                ImGui::SetNextItemWidth(-1);
                changed |= ImGui::DragFloat("##strength", &m.strength, 0.01f, 0.0f, 1.0f, "%.2f");
                ImGui::TableNextColumn();
                ImGui::SetNextItemWidth(-1);
                changed |= ImGui::DragFloat("##density", &m.density, 10.0f, 1.0f, 20000.0f, "%.0f");
                ImGui::TableNextColumn();
                ImGui::SetNextItemWidth(-1);
                if (m.ground) {
                    ImGui::TextDisabled("ground");
                } else {
                    changed |= ImGui::DragFloat("##span", &m.maxSpanVoxels, 1.0f, 0.0f, 400.0f, "%.0f");
                }
                frame.settings->materialsChanged |= changed;
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
    }
    ImGui::End();
}

void Editor::DrawDebris(EditorFrame& frame) {
    ImGui::SetNextWindowPos(ImVec2(380, 10), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(330, 240), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Debris")) {
        ImGui::Text("%zu pieces", frame.debris.size());
        if (ImGui::BeginTable("debris", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Borders)) {
            ImGui::TableSetupColumn("Id");
            ImGui::TableSetupColumn("Voxels");
            ImGui::TableSetupColumn("Mass");
            ImGui::TableSetupColumn("State");
            ImGui::TableHeadersRow();
            for (size_t i = 0; i < frame.debris.size(); ++i) {
                const DebrisRow& d = frame.debris[i];
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                const bool selected = m_selectedDebris == static_cast<i32>(d.id);
                if (ImGui::Selectable(std::format("{}", d.id).c_str(), selected, ImGuiSelectableFlags_SpanAllColumns)) {
                    m_selectedDebris = selected ? -1 : static_cast<i32>(d.id);
                }
                ImGui::TableNextColumn();
                ImGui::Text("%llu", static_cast<unsigned long long>(d.voxels));
                ImGui::TableNextColumn();
                ImGui::Text("%.1f kg", d.massKg);
                ImGui::TableNextColumn();
                ImGui::Text("%s%s", d.moving ? "moving" : "rest", d.generation > 0 ? " (fragment)" : "");
            }
            ImGui::EndTable();
        }
    }
    ImGui::End();
}

void Editor::DrawConsole() {
    ImGui::SetNextWindowPos(ImVec2(380, ImGui::GetIO().DisplaySize.y - 230), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(ImGui::GetIO().DisplaySize.x - 760, 220), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Console")) {
        ImGui::Checkbox("Auto-scroll", &m_consoleAutoScroll);
        ImGui::Separator();
        if (ImGui::BeginChild("lines", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar)) {
            for (const std::string& line : log::RecentLines()) {
                const bool warning = line.find("[warning") != std::string::npos;
                const bool error = line.find("[error") != std::string::npos || line.find("[critical") != std::string::npos;
                if (error) {
                    ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(255, 110, 110, 255));
                } else if (warning) {
                    ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(255, 210, 90, 255));
                }
                ImGui::TextUnformatted(line.c_str());
                if (error || warning) {
                    ImGui::PopStyleColor();
                }
            }
            if (m_consoleAutoScroll && ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 20.0f) {
                ImGui::SetScrollHereY(1.0f);
            }
        }
        ImGui::EndChild();
    }
    ImGui::End();
}

void Editor::DrawModel(ModelPanel& p) {
    using voxel::ModelTool;
    ImGui::SetNextWindowPos(ImVec2(10, 10), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(330, std::max(ImGui::GetIO().DisplaySize.y - 20.0f, 400.0f)), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Model")) {
        ImGui::End();
        return;
    }
    const voxel::VoxelModel& model = *p.model;
    ImGui::TextWrapped("%s%s", p.file.c_str(), p.modified ? " *" : "");
    if (!p.message.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(255, 120, 110, 255));
        ImGui::TextWrapped("%s", p.message.c_str());
        ImGui::PopStyleColor();
    }
    p.save = ImGui::Button("Save (F5)");
    ImGui::SameLine();
    ImGui::BeginDisabled(!p.canUndo);
    p.undo = ImGui::Button("Undo");
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("Ctrl+Z");
    ImGui::SameLine();
    ImGui::BeginDisabled(!p.canRedo);
    p.redo = ImGui::Button("Redo");
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("Ctrl+Y");
    if (p.modified) {
        ImGui::SameLine();
        if (ImGui::Button("Discard...")) {
            ImGui::OpenPopup("discard");
        }
    }
    if (ImGui::BeginPopup("discard")) {
        ImGui::TextUnformatted("Lose all edits since the last save?");
        p.discard = ImGui::Button("Discard edits");
        if (p.discard) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    ImGui::Checkbox("Break it (test the physics)", p.breakIt);
    ImGui::SetItemTooltip("Left mouse uses the game's tools: 1 explosion, 2 laser, 3 builder, 4 water.\nThe model file is not touched.");
    if (*p.breakIt) {
        p.restore = ImGui::Button("Restore the model");
    }
    ImGui::BeginDisabled(*p.breakIt);
    ImGui::SeparatorText("Tool (left mouse)");
    static constexpr const char* kNames[] = {"1 Pencil", "2 Erase", "3 Box", "4 Line", "5 Sphere", "6 Paint", "7 Fill", "8 Pick"};
    static constexpr const char* kHelp[] = {"Place voxels on the surface", "Remove voxels", "Drag a box; wheel = height",
                                            "Drag a line", "Drag from the middle", "Recolor what is there",
                                            "Recolor a connected area of one color", "Take a color (or hold Alt)"};
    voxel::ModelToolSettings& t = *p.tools;
    const f32 width = (ImGui::GetContentRegionAvail().x - 3.0f * ImGui::GetStyle().ItemSpacing.x) / 4.0f;
    for (int i = 0; i < static_cast<int>(ModelTool::Count); ++i) {
        const bool active = static_cast<int>(t.tool) == i;
        if (active) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
        }
        if (ImGui::Button(kNames[i], ImVec2(width, 0))) {
            t.tool = static_cast<ModelTool>(i);
        }
        if (active) {
            ImGui::PopStyleColor();
        }
        ImGui::SetItemTooltip("%s", kHelp[i]);
        if (i % 4 != 3) {
            ImGui::SameLine();
        }
    }
    if (t.tool == ModelTool::Box) {
        ImGui::SliderInt("Height", &t.height, 1, 256, "%d", ImGuiSliderFlags_Logarithmic);
    } else if (t.tool != ModelTool::Sphere && t.tool != ModelTool::Fill && t.tool != ModelTool::Pick) {
        ImGui::SliderInt("Brush (R/F)", &t.brush, 1, voxel::ModelTools::kMaxBrush, "%d", ImGuiSliderFlags_Logarithmic);
        if (t.tool != ModelTool::Line) {
            ImGui::Checkbox("Round", &t.round);
        }
    }
    ImGui::Checkbox("Mirror left-right", p.mirrorX);
    ImGui::SameLine();
    ImGui::Checkbox("front-back", p.mirrorZ);
    ImGui::TextDisabled("Ctrl: remove   Alt: pick color   right mouse: look");
    ImGui::EndDisabled();

    DrawModelColors(p);

    if (ImGui::CollapsingHeader("Views", ImGuiTreeNodeFlags_DefaultOpen)) {
        for (size_t i = 0; i < model.views.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            if (ImGui::Button(model.views[i].name.c_str())) {
                p.showView = i;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("x")) {
                p.removeView = i;
            }
            ImGui::SetItemTooltip("Remove this view");
            ImGui::PopID();
            if (i + 1 < model.views.size() && i % 3 != 2) {
                ImGui::SameLine();
            }
        }
        ImGui::SetNextItemWidth(140);
        ImGui::InputTextWithHint("##view", "name", m_viewName.data(), m_viewName.size());
        ImGui::SameLine();
        ImGui::BeginDisabled(m_viewName[0] == '\0');
        if (ImGui::Button("Add this view")) {
            p.addView = m_viewName.data();
            m_viewName[0] = '\0';
        }
        ImGui::EndDisabled();
    }
    if (ImGui::CollapsingHeader("Size")) {
        ImGui::Text("%u x %u x %u voxels (%.2f x %.2f x %.2f m)", model.size[0], model.size[1], model.size[2],
                    static_cast<f32>(model.size[0]) * voxel::kDefaultVoxelSize, static_cast<f32>(model.size[1]) * voxel::kDefaultVoxelSize,
                    static_cast<f32>(model.size[2]) * voxel::kDefaultVoxelSize);
        if (m_newSize[0] == 0) {
            m_newSize = {static_cast<i32>(model.size[0]), static_cast<i32>(model.size[1]), static_cast<i32>(model.size[2])};
        }
        ImGui::InputInt3("##size", m_newSize.data());
        for (i32& edge : m_newSize) {
            edge = std::clamp(edge, 1, 1024);
        }
        ImGui::SameLine();
        if (ImGui::Button("Change")) {
            p.resize = {static_cast<u32>(m_newSize[0]), static_cast<u32>(m_newSize[1]), static_cast<u32>(m_newSize[2])};
        }
        ImGui::TextDisabled("Making it smaller cuts off what no longer fits.");
    }
    ImGui::Checkbox("Show the game's panels too", &m_allPanels);
    ImGui::End();
}

void Editor::DrawModelColors(ModelPanel& p) {
    const std::vector<voxel::ModelColor>& palette = p.model->palette;
    ImGui::SeparatorText("Colors");
    u8& selected = p.tools->color;
    if (ImGui::BeginChild("palette", ImVec2(0, 150), ImGuiChildFlags_Borders)) {
        const f32 size = 22.0f;
        const int perRow = std::max(1, static_cast<int>(ImGui::GetContentRegionAvail().x / (size + 4.0f)));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4, 4));
        for (size_t i = 0; i < palette.size(); ++i) {
            const voxel::ModelColor& c = palette[i];
            ImGui::PushID(static_cast<int>(i));
            const ImVec4 color(static_cast<f32>(c.rgb[0]) / 255.0f, static_cast<f32>(c.rgb[1]) / 255.0f, static_cast<f32>(c.rgb[2]) / 255.0f, 1.0f);
            if (ImGui::ColorButton(c.name.c_str(), color, ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoDragDrop, ImVec2(size, size))) {
                selected = static_cast<u8>(i + 1);
            }
            ImGui::SetItemTooltip("%s%s", c.name.c_str(), c.emissive > 0.0f ? " (glows)" : "");
            if (selected == i + 1) {
                const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
                ImGui::GetWindowDrawList()->AddRect(ImVec2(a.x - 1, a.y - 1), ImVec2(b.x + 1, b.y + 1), IM_COL32(255, 255, 255, 255), 2.0f, 2.0f);
            }
            ImGui::PopID();
            if (static_cast<int>(i % static_cast<size_t>(perRow)) != perRow - 1 && i + 1 < palette.size()) {
                ImGui::SameLine();
            }
        }
        ImGui::PopStyleVar();
    }
    ImGui::EndChild();
    if (selected == 0 || selected > palette.size()) {
        selected = 1;
    }
    const size_t index = size_t{selected} - 1;
    if (index >= palette.size()) {
        m_draft = {};
        if (ImGui::Button("+ New color")) {
            p.setColor = {palette.size(), voxel::ModelColor{.name = "color"}};
        }
        return;
    }
    // Edits collect in a copy and take effect when the control is let go.
    const bool editing = ImGui::IsAnyItemActive() || ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
    if (m_draftIndex != index || (!editing && m_draft != palette[index])) {
        if (m_draftIndex == index) {
            p.setColor = {index, m_draft};
        }
        m_draftIndex = index;
        if (!p.setColor) {
            m_draft = palette[index];
        }
    }
    voxel::ModelColor& c = m_draft;
    std::array<char, 64> name{};
    c.name.copy(name.data(), name.size() - 1);
    if (ImGui::InputText("Name", name.data(), name.size())) {
        c.name = name.data();
    }
    std::array<f32, 3> rgb{static_cast<f32>(c.rgb[0]) / 255.0f, static_cast<f32>(c.rgb[1]) / 255.0f, static_cast<f32>(c.rgb[2]) / 255.0f};
    if (ImGui::ColorEdit3("Color", rgb.data())) {
        for (size_t i = 0; i < 3; ++i) {
            c.rgb[i] = static_cast<u8>(std::lround(std::clamp(rgb[i], 0.0f, 1.0f) * 255.0f));
        }
    }
    ImGui::SliderFloat("Glow", &c.emissive, 0.0f, 50.0f, "%.1f", ImGuiSliderFlags_Logarithmic);
    ImGui::SliderFloat("Gloss", &c.gloss, 0.0f, 1.0f);
    ImGui::SliderFloat("Grain", &c.grain, 0.0f, 0.5f);
    static constexpr const char* kBases[] = {"masonry", "brick", "concrete", "wood", "metal", "bodywork", "chassis", "glass",
                                             "machinery", "rubber", "upholstery", "sheetsteel", "asphalt", "bridge"};
    int base = 0;
    for (int i = 0; i < IM_ARRAYSIZE(kBases); ++i) {
        if (c.base == kBases[i]) {
            base = i;
        }
    }
    if (ImGui::Combo("Behaves like", &base, kBases, IM_ARRAYSIZE(kBases))) {
        c.base = kBases[base];
    }
    ImGui::SetItemTooltip("Weight and strength when it is broken");
    ImGui::BeginDisabled(palette.size() >= 255);
    if (ImGui::Button("+ New color like this")) {
        voxel::ModelColor copy = c;
        p.setColor = {palette.size(), std::move(copy)};
        selected = static_cast<u8>(palette.size() + 1);
    }
    ImGui::EndDisabled();
}

void Editor::DrawOutlines(const EditorFrame& frame) {
    if (!frame.camera || (frame.boxes.empty() && m_selectedDebris < 0)) {
        return;
    }
    // Project world points with the camera (camera-relative, like the renderer).
    const XMFLOAT3 eye = frame.camera->Position();
    const XMMATRIX viewProjection = frame.camera->ViewProjectionCameraRelative();
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    ImDrawList* draw = ImGui::GetBackgroundDrawList();
    auto project = [&](const XMFLOAT3& p, ImVec2& out) {
        const XMVECTOR clip = XMVector4Transform(XMVectorSet(p.x - eye.x, p.y - eye.y, p.z - eye.z, 1.0f), viewProjection);
        const f32 w = XMVectorGetW(clip);
        if (w < 0.05f) {
            return false; // behind the camera
        }
        out = ImVec2((XMVectorGetX(clip) / w * 0.5f + 0.5f) * size.x, (-XMVectorGetY(clip) / w * 0.5f + 0.5f) * size.y);
        return true;
    };
    static constexpr int kEdges[12][2] = {{0, 1}, {1, 3}, {3, 2}, {2, 0}, {4, 5}, {5, 7}, {7, 6}, {6, 4}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
    // The debris piece selected in the Debris panel gets a marker.
    for (const DebrisRow& d : frame.debris) {
        ImVec2 c;
        if (static_cast<i32>(d.id) == m_selectedDebris && project(d.center, c)) {
            draw->AddCircle(c, 14.0f, IM_COL32(255, 220, 0, 255), 24, 2.5f);
            draw->AddText(ImVec2(c.x + 16, c.y - 8), IM_COL32(255, 220, 0, 255), std::format("#{} {:.0f} kg", d.id, d.massKg).c_str());
        }
    }
    for (const DebugBox& box : frame.boxes) {
        ImVec2 corners[8];
        bool visible[8];
        for (int c = 0; c < 8; ++c) {
            const XMFLOAT3 p{(c & 1) ? box.max.x : box.min.x, (c & 4) ? box.max.y : box.min.y, (c & 2) ? box.max.z : box.min.z};
            visible[c] = project(p, corners[c]);
        }
        for (const auto& e : kEdges) {
            if (visible[e[0]] && visible[e[1]]) {
                draw->AddLine(corners[e[0]], corners[e[1]], box.color, frame.model ? 2.0f : 1.0f);
            }
        }
    }
}

} // namespace nova
