// style.h - shared Dear ImGui look for the app and the plugin.
#pragma once
#include "imgui.h"

namespace kcui {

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
