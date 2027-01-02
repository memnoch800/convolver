// style.h - shared Dear ImGui look for the app and the plugin.
#pragma once
#include <cstdarg>
#include <filesystem>

#include "imgui.h"
#include "widgets.h"

extern const unsigned int kBarlowMedium_compressed_size, kBarlowMedium_compressed_data[];
extern const unsigned int kBarlowSemiBold_compressed_size, kBarlowSemiBold_compressed_data[];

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

// Fonts: Barlow Semi Condensed (third_party/barlow), medium and semibold, the
// same on every system; a system font fills in what it lacks (arrows, other
// alphabets in file names). Call after creating the context, before
// apply_style(). font_bold() (widgets.h) returns the semibold one.
inline void load_fonts(float size = 18.0f) {
    ImGuiIO& io = ImGui::GetIO();
    static const char* more[] = {"C:\\Windows\\Fonts\\segoeui.ttf",
                                 "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
                                 "/System/Library/Fonts/Supplemental/Arial Unicode.ttf",
                                 "/System/Library/Fonts/Supplemental/Arial.ttf"};
    const char* fill = nullptr;
    for (const char* f : more) {
        std::error_code ec;
        if (!fill && std::filesystem::is_regular_file(f, ec)) fill = f;
    }
    auto add = [&](const unsigned int* data, unsigned int n) {
        io.Fonts->AddFontFromMemoryCompressedTTF(data, (int)n, size);
        if (!fill) return;
        ImFontConfig c;
        c.MergeMode = true;
        io.Fonts->AddFontFromFileTTF(fill, size * 0.85f, &c);
    };
    add(kBarlowMedium_compressed_data, kBarlowMedium_compressed_size);
    add(kBarlowSemiBold_compressed_data, kBarlowSemiBold_compressed_size);
    ImGui::GetStyle().FontSizeBase = size;
}

// The look: flat graphite surfaces told apart by brightness instead of outlines,
// soft corners, teal for values and amber for live sound. The colours are in
// widgets.h (kcui::col); nothing else should invent any.
inline void apply_style() {
    ImGui::StyleColorsDark();
    ImGuiStyle& st = ImGui::GetStyle();
    st.WindowRounding = 8.0f;
    st.ChildRounding = 8.0f;
    st.FrameRounding = 6.0f;
    st.PopupRounding = 8.0f;
    st.GrabRounding = 4.0f;
    st.TabRounding = 6.0f;
    st.ScrollbarRounding = 5.0f;
    st.WindowPadding = ImVec2(12.0f, 10.0f);
    st.FramePadding = ImVec2(10.0f, 4.0f);
    st.ItemSpacing = ImVec2(8.0f, 6.0f);
    st.ScrollbarSize = 10.0f;
    st.GrabMinSize = 8.0f;
    st.FrameBorderSize = 0.0f;
    st.WindowBorderSize = 1.0f;
    st.ChildBorderSize = 1.0f;  // without one, ImGui drops the padding too
    st.SeparatorTextBorderSize = 1.0f;
    st.DisabledAlpha = 0.45f;
    auto v = [](ImU32 u, float a = 1.0f) {
        ImVec4 x = ImGui::ColorConvertU32ToFloat4(u);
        x.w = a;
        return x;
    };
    ImVec4* c = st.Colors;
    c[ImGuiCol_Text] = v(col::kText);
    c[ImGuiCol_TextDisabled] = v(col::kDim);
    c[ImGuiCol_WindowBg] = v(col::kPanel);
    c[ImGuiCol_ChildBg] = v(col::kCard);
    c[ImGuiCol_PopupBg] = v(col::kPaper);
    c[ImGuiCol_Border] = v(col::kText, 0.07f);
    c[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_FrameBg] = v(col::kPaper);
    c[ImGuiCol_FrameBgHovered] = v(col::kHover);
    c[ImGuiCol_FrameBgActive] = v(col::kHover);
    c[ImGuiCol_TitleBg] = v(col::kTrack);
    c[ImGuiCol_TitleBgActive] = v(col::kTrack);
    c[ImGuiCol_TitleBgCollapsed] = v(col::kTrack);
    c[ImGuiCol_MenuBarBg] = v(col::kCard);
    c[ImGuiCol_Button] = v(col::kKey);
    c[ImGuiCol_ButtonHovered] = v(col::kHover);
    c[ImGuiCol_ButtonActive] = v(col::kTrack);
    c[ImGuiCol_Header] = v(col::kHover, 0.6f);
    c[ImGuiCol_HeaderHovered] = v(col::kHover);
    c[ImGuiCol_HeaderActive] = v(col::kHover);
    c[ImGuiCol_Separator] = v(col::kText, 0.10f);
    c[ImGuiCol_SeparatorHovered] = v(col::kText, 0.6f);
    c[ImGuiCol_SeparatorActive] = v(col::kText);
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab] = v(col::kText, 0.16f);
    c[ImGuiCol_ScrollbarGrabHovered] = v(col::kText, 0.30f);
    c[ImGuiCol_ScrollbarGrabActive] = v(col::kText, 0.60f);
    c[ImGuiCol_ResizeGrip] = v(col::kText, 0.20f);
    c[ImGuiCol_ResizeGripHovered] = v(col::kText, 0.5f);
    c[ImGuiCol_ResizeGripActive] = v(col::kText, 0.7f);
    c[ImGuiCol_SliderGrab] = v(col::kAccent, 0.45f);
    c[ImGuiCol_SliderGrabActive] = v(col::kAccent, 0.7f);
    c[ImGuiCol_CheckboxSelectedBg] = v(col::kPaper);
    c[ImGuiCol_CheckMark] = v(col::kAccent);
    c[ImGuiCol_Tab] = v(col::kPanel);
    c[ImGuiCol_TabHovered] = v(col::kHover);
    c[ImGuiCol_TabSelected] = v(col::kPaper);
    c[ImGuiCol_TabSelectedOverline] = v(col::kAccent);
    c[ImGuiCol_PlotLines] = v(col::kAccent);
    c[ImGuiCol_PlotHistogram] = v(col::kAccent);
    c[ImGuiCol_TableHeaderBg] = v(col::kTrack);
    c[ImGuiCol_TableBorderStrong] = v(col::kText, 0.10f);
    c[ImGuiCol_TableBorderLight] = v(col::kText, 0.06f);
    c[ImGuiCol_TableRowBgAlt] = v(col::kText, 0.04f);
    c[ImGuiCol_TextSelectedBg] = v(col::kAccent, 0.25f);
    c[ImGuiCol_NavCursor] = v(col::kText);
    c[ImGuiCol_ModalWindowDimBg] = ImVec4(0, 0, 0, 0.5f);
}

}  // namespace kcui
