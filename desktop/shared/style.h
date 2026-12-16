// style.h - shared Dear ImGui look for the app and the plugin.
#pragma once
#include <cstdarg>
#include <filesystem>

#include "imgui.h"

namespace kcui {

// Tooltip for the last item, wrapped to a readable width (SetItemTooltip
// does not wrap, so long help texts would make one very wide line).
inline void tip(const char* fmt, ...) IM_FMTARGS(1);
inline void tip(const char* fmt, ...) {
    if (!ImGui::BeginItemTooltip()) return;
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 32.0f);
    va_list ap;
    va_start(ap, fmt);
    ImGui::TextV(fmt, ap);
    va_end(ap);
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
}

// Fonts: a clean system UI font (regular + semibold) at the given size,
// else Dear ImGui's built-in one. Call after creating the context, before
// apply_style(). font_bold() (widgets.h) returns the semibold one.
inline void load_fonts(float size = 16.0f) {
    ImGuiIO& io = ImGui::GetIO();
    static const char* regular[] = {"C:\\Windows\\Fonts\\segoeui.ttf",
                                    "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
                                    "/System/Library/Fonts/Supplemental/Arial.ttf"};
    static const char* bold[] = {"C:\\Windows\\Fonts\\seguisb.ttf",
                                 "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
                                 "/System/Library/Fonts/Supplemental/Arial Bold.ttf"};
    auto exists = [](const char* f) {
        std::error_code ec;
        return std::filesystem::is_regular_file(f, ec);
    };
    ImFont* r = nullptr;
    for (int i = 0; i < 3 && !r; ++i)
        if (exists(regular[i]) && exists(bold[i])) {
            r = io.Fonts->AddFontFromFileTTF(regular[i], size);
            if (r) io.Fonts->AddFontFromFileTTF(bold[i], size);
        }
    if (!r) io.Fonts->AddFontDefault();
    ImGui::GetStyle().FontSizeBase = r ? size : 13.0f;
}

inline void apply_style() {
    ImGui::StyleColorsDark();
    ImGuiStyle& st = ImGui::GetStyle();
    st.WindowRounding = 0.0f;
    st.ChildRounding = 6.0f;
    st.FrameRounding = 4.0f;
    st.PopupRounding = 6.0f;
    st.GrabRounding = 4.0f;
    st.TabRounding = 4.0f;
    st.WindowPadding = ImVec2(10.0f, 10.0f);
    st.FramePadding = ImVec2(8.0f, 4.0f);
    st.ItemSpacing = ImVec2(8.0f, 6.0f);
    st.ScrollbarSize = 12.0f;
    const ImVec4 teal(0.22f, 0.82f, 0.88f, 1.0f);
    ImVec4* c = st.Colors;
    c[ImGuiCol_WindowBg] = ImVec4(0.105f, 0.113f, 0.130f, 1.0f);
    c[ImGuiCol_ChildBg] = ImVec4(0.135f, 0.145f, 0.165f, 1.0f);
    c[ImGuiCol_PopupBg] = ImVec4(0.120f, 0.128f, 0.148f, 0.98f);
    c[ImGuiCol_Border] = ImVec4(1.0f, 1.0f, 1.0f, 0.08f);
    c[ImGuiCol_FrameBg] = ImVec4(0.20f, 0.215f, 0.24f, 1.0f);
    c[ImGuiCol_FrameBgHovered] = ImVec4(0.25f, 0.27f, 0.30f, 1.0f);
    c[ImGuiCol_FrameBgActive] = ImVec4(0.28f, 0.30f, 0.34f, 1.0f);
    c[ImGuiCol_Button] = ImVec4(0.22f, 0.235f, 0.265f, 1.0f);
    c[ImGuiCol_ButtonHovered] = ImVec4(0.29f, 0.31f, 0.35f, 1.0f);
    c[ImGuiCol_ButtonActive] = ImVec4(0.34f, 0.37f, 0.42f, 1.0f);
    c[ImGuiCol_Header] = ImVec4(0.20f, 0.30f, 0.34f, 1.0f);
    c[ImGuiCol_HeaderHovered] = ImVec4(0.24f, 0.38f, 0.43f, 1.0f);
    c[ImGuiCol_HeaderActive] = ImVec4(0.27f, 0.45f, 0.50f, 1.0f);
    c[ImGuiCol_SliderGrab] = teal;
    c[ImGuiCol_SliderGrabActive] = teal;
    c[ImGuiCol_CheckMark] = teal;
    c[ImGuiCol_PlotLines] = teal;
    c[ImGuiCol_TextDisabled] = ImVec4(0.55f, 0.57f, 0.61f, 1.0f);
}

}  // namespace kcui
