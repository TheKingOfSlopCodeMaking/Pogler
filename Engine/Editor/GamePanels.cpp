// The parts of the editor that belong to the game itself: the chat, the in-game editor's panel, and what is
// drawn at places in the world.
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>

#include "Editor/Editor.h"
#include "Graphics/Camera.h"

using namespace DirectX;

namespace nova {
namespace {

struct ChatTyping {
    ChatPanel* panel;
    i32* history;
};

void Replace(ImGuiInputTextCallbackData* data, const std::string& text) {
    data->DeleteChars(0, data->BufTextLen);
    data->InsertChars(0, text.c_str());
}

int OnChatKey(ImGuiInputTextCallbackData* data) {
    auto& typing = *static_cast<ChatTyping*>(data->UserData);
    if (data->EventFlag == ImGuiInputTextFlags_CallbackHistory && typing.panel->history) {
        const auto& history = *typing.panel->history;
        i32& at = *typing.history; // steps back, 0 = what is being typed
        at = std::clamp(at + (data->EventKey == ImGuiKey_UpArrow ? 1 : -1), 0, static_cast<i32>(history.size()));
        Replace(data, at == 0 ? std::string{} : history[history.size() - static_cast<size_t>(at)]);
    }
    if (data->EventFlag == ImGuiInputTextFlags_CallbackCompletion && data->BufTextLen > 1) {
        std::string typed(data->Buf, static_cast<size_t>(data->BufTextLen));
        std::ranges::transform(typed, typed.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; });
        typed[0] = '-';
        for (const std::string& command : typing.panel->commands) {
            if (command.starts_with(typed)) {
                Replace(data, command + " ");
                break;
            }
        }
    }
    return 0;
}

u32 Faded(u32 abgr, f32 opacity) {
    const u32 alpha = static_cast<u32>(static_cast<f32>(abgr >> 24) * std::clamp(opacity, 0.0f, 1.0f));
    return (abgr & 0x00FFFFFFu) | (alpha << 24);
}

} // namespace

void Editor::DrawChat(ChatPanel& chat) {
    const ImVec2 screen = ImGui::GetMainViewport()->Size;
    const bool anything = chat.open || std::ranges::any_of(chat.lines, [](const ChatPanel::Line& l) { return l.opacity > 0.0f; });
    if (!anything) {
        m_chatWasOpen = false;
        return;
    }
    const f32 size = std::max(16.0f, screen.y * 0.021f);
    const f32 width = std::clamp(screen.x * 0.30f, 300.0f, 620.0f), height = std::max(180.0f, screen.y * 0.30f);
    ImGui::SetNextWindowPos(ImVec2(12.0f, screen.y * 0.5f - height * 0.5f), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(width, height), ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.0f, 0.0f, 0.0f, chat.open ? 0.45f : 0.0f));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.1f, 0.1f, 0.1f, 0.55f));
    ImGui::PushFont(m_font, size);
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking |
                             ImGuiWindowFlags_NoNav;
    if (!chat.open) {
        flags |= ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBringToFrontOnFocus;
    }
    if (ImGui::Begin("##chat", nullptr, flags)) {
        const f32 typing = ImGui::GetFrameHeightWithSpacing();
        ImGui::BeginChild("##lines", ImVec2(0.0f, -typing), ImGuiChildFlags_None, chat.open ? ImGuiWindowFlags_None : ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoInputs);
        const f32 wrap = ImGui::GetContentRegionAvail().x;
        // The newest line is at the bottom.
        f32 used = 0.0f;
        for (const ChatPanel::Line& l : chat.lines) {
            if (chat.open || l.opacity > 0.0f) {
                used += ImGui::CalcTextSize(l.text.c_str(), nullptr, false, wrap).y + ImGui::GetStyle().ItemSpacing.y;
            }
        }
        if (const f32 room = ImGui::GetContentRegionAvail().y - used; room > 0.0f) {
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + room);
        }
        for (const ChatPanel::Line& l : chat.lines) {
            const f32 opacity = chat.open ? 1.0f : l.opacity;
            if (opacity <= 0.0f) {
                continue;
            }
            const ImVec2 at = ImGui::GetCursorScreenPos();
            const ImVec2 text = ImGui::CalcTextSize(l.text.c_str(), nullptr, false, wrap);
            ImDrawList* draw = ImGui::GetWindowDrawList();
            if (!chat.open) {
                draw->AddRectFilled(ImVec2(at.x - 4, at.y - 1), ImVec2(at.x + text.x + 4, at.y + text.y + 2), Faded(IM_COL32(0, 0, 0, 105), opacity), 3.0f);
            }
            draw->AddText(m_font, size, ImVec2(at.x + 1, at.y + 1), Faded(IM_COL32(0, 0, 0, 200), opacity), l.text.c_str(), nullptr, wrap);
            draw->AddText(m_font, size, at, Faded(l.color, opacity), l.text.c_str(), nullptr, wrap);
            ImGui::Dummy(text);
        }
        ImGui::Dummy(ImVec2(0.0f, 0.0f));
        if (chat.lines.size() != m_chatLines || !m_chatWasOpen) {
            m_chatLines = chat.lines.size();
            ImGui::SetScrollHereY(1.0f);
        }
        ImGui::EndChild();
        if (chat.open) {
            if (!m_chatWasOpen) {
                m_chatText.fill('\0');
                m_chatHistory = 0;
            }
            if (!m_chatWasOpen || !ImGui::IsAnyItemActive()) {
                ImGui::SetKeyboardFocusHere();
            }
            ImGui::SetNextItemWidth(-1.0f);
            ChatTyping typed{&chat, &m_chatHistory};
            if (ImGui::InputTextWithHint("##typing", "Message, or -command   (-help)", m_chatText.data(), m_chatText.size(),
                                         ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackHistory | ImGuiInputTextFlags_CallbackCompletion,
                                         &OnChatKey, &typed)) {
                chat.entered = std::string(m_chatText.data());
                chat.close = true;
            }
        }
    }
    ImGui::End();
    ImGui::PopFont();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar();
    m_chatWasOpen = chat.open;
}

void Editor::DrawWorldMarks(const EditorFrame& frame) {
    if (!frame.camera || (frame.lines.empty() && frame.marks.empty())) {
        return;
    }
    const XMFLOAT3 eye = frame.camera->Position();
    const XMMATRIX viewProjection = frame.camera->ViewProjectionCameraRelative();
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    ImDrawList* draw = ImGui::GetBackgroundDrawList();
    const auto clip = [&](const XMFLOAT3& p) { return XMVector4Transform(XMVectorSet(p.x - eye.x, p.y - eye.y, p.z - eye.z, 1.0f), viewProjection); };
    const auto onScreen = [&](FXMVECTOR c) {
        const f32 w = XMVectorGetW(c);
        return ImVec2((XMVectorGetX(c) / w * 0.5f + 0.5f) * size.x, (-XMVectorGetY(c) / w * 0.5f + 0.5f) * size.y);
    };
    constexpr f32 kNear = 0.05f;
    for (const WorldLine& l : frame.lines) {
        XMVECTOR a = clip(l.from), b = clip(l.to);
        const f32 wa = XMVectorGetW(a), wb = XMVectorGetW(b);
        if (wa < kNear && wb < kNear) {
            continue;
        }
        if (wa < kNear || wb < kNear) { // cut off what is behind the camera
            const XMVECTOR cut = XMVectorLerp(a, b, (kNear - wa) / (wb - wa));
            (wa < kNear ? a : b) = cut;
        }
        draw->AddLine(onScreen(a), onScreen(b), l.color, l.thickness);
    }
    for (const WorldMark& m : frame.marks) {
        const XMVECTOR c = clip(m.at);
        const f32 w = XMVectorGetW(c);
        if (w < kNear) {
            continue;
        }
        const ImVec2 at = onScreen(c);
        if (m.radius > 0.0f) {
            draw->AddCircleFilled(at, m.radius + 2.0f, IM_COL32(0, 0, 0, 170));
            draw->AddCircleFilled(at, m.radius, m.color);
        }
        if (!m.text.empty()) {
            const f32 letters = m.radius > 0.0f ? 15.0f : std::clamp(130.0f / w, 13.0f, 24.0f);
            const ImVec2 text = m_font->CalcTextSizeA(letters, 1e6f, 0.0f, m.text.c_str());
            const ImVec2 to(at.x - text.x * 0.5f, m.radius > 0.0f ? at.y - m.radius - text.y - 5 : at.y - text.y);
            draw->AddRectFilled(ImVec2(to.x - 5, to.y - 2), ImVec2(to.x + text.x + 5, to.y + text.y + 2), IM_COL32(0, 0, 0, 110), 4.0f);
            draw->AddText(m_font, letters, to, m.radius > 0.0f ? IM_COL32(255, 255, 255, 255) : m.color, m.text.c_str());
        }
    }
}

void Editor::DrawBuild(BuildPanel& p) {
    const ImVec2 screen = ImGui::GetMainViewport()->Size;
    ImGui::SetNextWindowPos(ImVec2(screen.x - 330.0f, 12.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(318.0f, std::min(screen.y - 24.0f, 760.0f)), ImGuiCond_FirstUseEver);
    ImGui::PushFont(m_font, 17.0f);
    bool open = true;
    if (ImGui::Begin("Build", &open, ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoDocking)) {
        ImGui::BeginDisabled(!p.canUndo);
        p.undo = ImGui::Button("Undo");
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!p.canRedo);
        p.redo = ImGui::Button("Redo");
        ImGui::EndDisabled();
        ImGui::SameLine();
        p.save = ImGui::Button("Save world");
        ImGui::SameLine();
        ImGui::TextDisabled(p.busy ? "building..." : "%zu objects", p.objects);
        if (!p.message.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.55f, 0.4f, 1.0f));
            ImGui::TextWrapped("%s", p.message.c_str());
            ImGui::PopStyleColor();
        }

        ImGui::SeparatorText("Put into the world");
        if (p.drawingRoad) {
            ImGui::TextWrapped("Click where the motorway goes, point by point.");
            p.finishRoad = ImGui::Button("Build it  [Enter]");
        } else if (!p.holding.empty()) {
            ImGui::TextWrapped("%s: click to put it down. Wheel turns it, Shift + wheel and Ctrl + wheel tilt it, R / F raise and lower it, Esc lets go.",
                               p.holding.c_str());
        }
        p.takeRelief = ImGui::Button("Hilly platform");
        ImGui::SameLine();
        p.takeRoad = ImGui::Button("Motorway");
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputTextWithHint("##filter", "search models", m_modelFilter.data(), m_modelFilter.size());
        ImGui::BeginChild("##models", ImVec2(0.0f, 210.0f), ImGuiChildFlags_Borders);
        std::string filter(m_modelFilter.data());
        for (const std::string& name : *p.models) {
            if ((filter.empty() || name.find(filter) != std::string::npos) && ImGui::Selectable(name.c_str(), name == p.holding)) {
                p.take = name;
            }
        }
        ImGui::EndChild();
        ImGui::SetNextItemWidth(110.0f);
        ImGui::DragFloat("grid", p.snap, 0.05f, 0.0f, 5.0f, *p.snap > 0.0f ? "%.2f m" : "off");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(90.0f);
        ImGui::DragFloat("turn by", p.turnStep, 1.0f, 1.0f, 90.0f, "%.0f deg");

        ImGui::SeparatorText("Selected");
        if (p.selected.empty()) {
            ImGui::TextWrapped("Click something that was put here to change it.");
        } else {
            ImGui::TextWrapped("%s", p.selected.c_str());
            const auto slider = [&](bool) { p.editing |= ImGui::IsItemActive(); };
            if (p.position) {
                slider(ImGui::DragFloat3("place", p.position->data(), 0.025f, -500.0f, 500.0f, "%.2f"));
            }
            if (p.degrees) {
                slider(ImGui::SliderFloat("turn", &(*p.degrees)[0], -180.0f, 180.0f, "%.0f deg"));
                slider(ImGui::SliderFloat("tilt", &(*p.degrees)[1], -180.0f, 180.0f, "%.0f deg"));
                slider(ImGui::SliderFloat("roll", &(*p.degrees)[2], -180.0f, 180.0f, "%.0f deg"));
            }
            if (p.relief) {
                voxel::ReliefSettings& r = *p.relief;
                slider(ImGui::SliderFloat("width", &r.width, voxel::kReliefSmallest, 60.0f, "%.1f m"));
                slider(ImGui::SliderFloat("depth", &r.depth, voxel::kReliefSmallest, 60.0f, "%.1f m"));
                slider(ImGui::SliderFloat("edge", &r.base, 0.1f, 10.0f, "%.2f m"));
                slider(ImGui::SliderFloat("hills", &r.hills, 0.0f, 15.0f, "%.1f m"));
                slider(ImGui::SliderFloat("hill size", &r.scale, 1.5f, 30.0f, "%.1f m"));
                if (ImGui::Button("Other hills")) {
                    r.seed = r.seed % 999983u + 1u;
                }
            }
            if (p.piers) {
                ImGui::Checkbox("piers", p.piers);
                ImGui::SameLine();
                ImGui::Checkbox("lamps", p.lamps);
                ImGui::TextWrapped("%zu points. Drag them to bend the road (Shift: up and down). Click a small one to add a point there.", p.roadPoints);
                if (p.roadPoint) {
                    slider(ImGui::DragFloat3("point", p.roadPoint->data(), 0.05f, -500.0f, 500.0f, "%.2f"));
                    ImGui::BeginDisabled(p.roadPoints <= 2);
                    p.removePoint = ImGui::Button("Remove point");
                    ImGui::EndDisabled();
                }
            }
            if (!p.piers) {
                p.move = ImGui::Button("Move [G]");
                ImGui::SameLine();
            }
            p.duplicate = ImGui::Button("Copy");
            ImGui::SameLine();
            p.remove = ImGui::Button("Delete [Del]");
            ImGui::SameLine();
            p.deselect = ImGui::Button("Done");
        }
        ImGui::Separator();
        ImGui::TextDisabled("Right mouse: look   WASD, Q/E: fly");
    }
    ImGui::End();
    ImGui::PopFont();
    p.close = !open;
}

} // namespace nova
