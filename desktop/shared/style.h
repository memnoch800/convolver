// style.h - shared Dear ImGui look for the app and the plugin.
#pragma once
#include <cstdarg>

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

inline void apply_style() {
    ImGui::StyleColorsDark();
    ImGuiStyle& st = ImGui::GetStyle();
    st.WindowRounding = 0.0f;
    st.FrameRounding = 3.0f;
    const ImVec4 teal(0.22f, 0.82f, 0.88f, 1.0f);
    st.Colors[ImGuiCol_SliderGrab] = teal;
    st.Colors[ImGuiCol_CheckMark] = teal;
    st.Colors[ImGuiCol_PlotLines] = teal;
}

}  // namespace kcui
