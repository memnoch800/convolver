// widgets.h - instrument-style controls on top of Dear ImGui: rotary knobs,
// level meters, lit toggle buttons, segmented switches and section titles.
// Header-only; shared by the app and the plugin.
//
// Every control is one ImGui item, so IsItemActivated / IsItemDeactivated /
// tip() work on it as on any other widget (the plugin uses them for host
// automation).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

#include "imgui.h"
#include "imgui_internal.h"

namespace kcui {

// ---------------------------------------------------------------- palette
namespace col {
constexpr ImU32 kAccent = IM_COL32(56, 209, 224, 255);     // teal: paint mode, values
constexpr ImU32 kLive = IM_COL32(255, 160, 64, 255);       // amber: live mode
constexpr ImU32 kTrack = IM_COL32(58, 62, 70, 255);        // knob track, meter background
constexpr ImU32 kBody = IM_COL32(40, 43, 50, 255);         // knob body
constexpr ImU32 kBodyHover = IM_COL32(50, 54, 62, 255);
constexpr ImU32 kText = IM_COL32(225, 228, 232, 255);
constexpr ImU32 kDim = IM_COL32(140, 146, 156, 255);
constexpr ImU32 kGood = IM_COL32(96, 208, 120, 255);
constexpr ImU32 kWarn = IM_COL32(240, 200, 80, 255);
constexpr ImU32 kHot = IM_COL32(240, 80, 70, 255);
}  // namespace col

// The second font loaded by load_fonts() (semibold), or the default.
inline ImFont* font_bold() {
    ImFontAtlas* a = ImGui::GetIO().Fonts;
    return a->Fonts.Size > 1 ? a->Fonts[1] : nullptr;
}

// Scoped font: bold and / or a size relative to the base size.
struct FontScope {
    explicit FontScope(bool bold, float scale = 1.0f) {
        ImGui::PushFont(bold ? font_bold() : nullptr, ImGui::GetStyle().FontSizeBase * scale);
    }
    ~FontScope() { ImGui::PopFont(); }
};

// ---------------------------------------------------------------- knob
struct KnobOpt {
    bool log = false;        // logarithmic travel (lo and hi > 0)
    float def = NAN;         // double-click resets to this (NAN: no reset)
    float radius = 21.0f;
    ImU32 accent = col::kAccent;
    bool bipolar = false;    // value arc drawn from the middle
    float width = 0.0f;      // cell width (0: automatic)
    bool integer = false;    // whole numbers; fmt formats an int
};

inline float knob_cell_height(float radius = 21.0f) {
    return 2.0f * ImGui::GetTextLineHeight() + 2.0f * radius + 8.0f;
}

// A rotary knob: label above, value below. Drag up / down (Shift: fine),
// mouse wheel, double-click to reset. Returns true while the value changes.
inline bool knob(const char* label, float* v, float lo, float hi, const char* fmt, const KnobOpt& o = KnobOpt()) {
    ImGuiIO& io = ImGui::GetIO();
    const float r = o.radius, lh = ImGui::GetTextLineHeight();
    const char* end = ImGui::FindRenderedTextEnd(label);
    const float label_w = ImGui::CalcTextSize(label, end).x;
    const float w = o.width > 0.0f ? o.width : std::max(2.0f * r + 24.0f, label_w + 8.0f);
    const float h = knob_cell_height(r);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton(label, ImVec2(w, h));
    const bool active = ImGui::IsItemActive(), hovered = ImGui::IsItemHovered();
    const bool lg = o.log && lo > 0.0f && hi > 0.0f;
    auto to_n = [&](float x) {
        x = std::clamp(x, std::min(lo, hi), std::max(lo, hi));
        return lg ? std::log(x / lo) / std::log(hi / lo) : (x - lo) / (hi - lo);
    };
    auto from_n = [&](float n) { return lg ? lo * std::pow(hi / lo, n) : lo + n * (hi - lo); };
    float n = to_n(*v);
    bool changed = false;
    if (active && io.MouseDelta.y != 0.0f) {
        n = std::clamp(n - io.MouseDelta.y * (io.KeyShift ? 0.0008f : 0.005f), 0.0f, 1.0f);
        *v = from_n(n);
        changed = true;
    }
    if (hovered) {
        ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);  // the wheel turns the knob, not the page
        if (io.MouseWheel != 0.0f && !active) {
            n = std::clamp(n + io.MouseWheel * (io.KeyShift ? 0.004f : 0.025f), 0.0f, 1.0f);
            *v = from_n(n);
            changed = true;
        }
        if (!std::isnan(o.def) && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            *v = o.def;
            n = to_n(*v);
            changed = true;
        }
    }
    if (active || hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    // Label.
    dl->AddText(ImVec2(p.x + 0.5f * (w - label_w), p.y), col::kDim, label, end);
    // Dial.
    const ImVec2 c(p.x + 0.5f * w, p.y + lh + 4.0f + r);
    const float a0 = 0.75f * IM_PI, a1 = 2.25f * IM_PI, an = a0 + n * (a1 - a0);
    dl->PathArcTo(c, r, a0, a1, 40);
    dl->PathStroke(col::kTrack, 0, 4.0f);
    const float from = o.bipolar ? 0.5f * (a0 + a1) : a0;
    if (std::fabs(an - from) > 1e-3f) {
        dl->PathArcTo(c, r, std::min(from, an), std::max(from, an), 40);
        dl->PathStroke(o.accent, 0, 4.0f);
    }
    dl->AddCircleFilled(c, r - 6.0f, hovered || active ? col::kBodyHover : col::kBody, 32);
    dl->AddCircle(c, r - 6.0f, IM_COL32(0, 0, 0, 120), 32, 1.0f);
    const ImVec2 dir(std::cos(an), std::sin(an));
    dl->AddLine(ImVec2(c.x + dir.x * (r - 15.0f), c.y + dir.y * (r - 15.0f)),
                ImVec2(c.x + dir.x * (r - 7.0f), c.y + dir.y * (r - 7.0f)), col::kText, 2.5f);
    // Value.
    char buf[64];
    if (o.integer) std::snprintf(buf, sizeof buf, fmt, (int)std::lround(*v));
    else std::snprintf(buf, sizeof buf, fmt, *v);
    const float vw = ImGui::CalcTextSize(buf).x;
    dl->AddText(ImVec2(p.x + 0.5f * (w - vw), c.y + r + 2.0f), active ? o.accent : col::kText, buf);
    ImGui::LogText(" %.*s %s", (int)(end - label), label, buf);  // drawn text is not logged by itself
    return changed;
}

// The same for an integer setting (fmt formats an int).
inline bool knob_int(const char* label, int* v, int lo, int hi, const char* fmt, KnobOpt o = KnobOpt()) {
    o.integer = true;
    float f = (float)*v;
    const bool ch = knob(label, &f, (float)lo, (float)hi, fmt, o);
    if (ch) *v = std::clamp((int)std::lround(f), lo, hi);
    return ch;
}

// ---------------------------------------------------------------- meters
// Peak meter, -60..+6 dBFS, bottom up (vertical) or left to right.
inline void meter(const char* id, float lin, ImVec2 size, bool vertical = true) {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::Dummy(size);
    (void)id;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 q(p.x + size.x, p.y + size.y);
    dl->AddRectFilled(p, q, col::kTrack, 3.0f);
    const float db = lin > 1e-6f ? 20.0f * std::log10(lin) : -120.0f;
    auto frac = [](float d) { return std::clamp((d + 60.0f) / 66.0f, 0.0f, 1.0f); };
    const float f = frac(db);
    // Three colour zones: up to -12, -12..-3, above -3 dB.
    const float z[4] = {0.0f, frac(-12.0f), frac(-3.0f), 1.0f};
    const ImU32 zc[3] = {col::kGood, col::kWarn, col::kHot};
    for (int k = 0; k < 3; ++k) {
        const float s = z[k], e = std::min(f, z[k + 1]);
        if (e <= s) break;
        if (vertical)
            dl->AddRectFilled(ImVec2(p.x + 1, q.y - e * size.y), ImVec2(q.x - 1, q.y - s * size.y), zc[k]);
        else
            dl->AddRectFilled(ImVec2(p.x + s * size.x, p.y + 1), ImVec2(p.x + e * size.x, q.y - 1), zc[k]);
    }
    // Ticks at 0, -12, -24, -48 dB.
    for (float t : {0.0f, -12.0f, -24.0f, -48.0f}) {
        const float u = frac(t);
        if (vertical)
            dl->AddLine(ImVec2(p.x, q.y - u * size.y), ImVec2(q.x, q.y - u * size.y), IM_COL32(0, 0, 0, 140));
        else
            dl->AddLine(ImVec2(p.x + u * size.x, p.y), ImVec2(p.x + u * size.x, q.y), IM_COL32(0, 0, 0, 140));
    }
}

// ---------------------------------------------------------------- buttons
// A button that stays lit while *on. Returns true when clicked.
inline bool toggle_button(const char* label, bool* on, ImVec2 size = ImVec2(0, 0), ImU32 lit = col::kAccent) {
    const ImVec4 c = ImGui::ColorConvertU32ToFloat4(lit);
    if (*on) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(c.x * 0.75f, c.y * 0.75f, c.z * 0.75f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(c.x * 0.85f, c.y * 0.85f, c.z * 0.85f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, c);
        ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(16, 18, 22, 255));
    }
    const bool clicked = ImGui::Button(label, size);
    if (*on) ImGui::PopStyleColor(4);
    if (clicked) *on = !*on;
    return clicked;
}

// One of n choices as joined buttons. Returns true when the choice changed.
inline bool segmented(const char* id, int* v, const char* const* names, int n, float width = 0.0f,
                      ImU32 lit = col::kAccent) {
    ImGui::PushID(id);
    const ImGuiStyle& st = ImGui::GetStyle();
    float w = width;
    if (w <= 0.0f) {
        w = 0.0f;
        for (int i = 0; i < n; ++i) w = std::max(w, ImGui::CalcTextSize(names[i]).x);
        w = (w + 2.0f * st.FramePadding.x + 6.0f) * n;
    }
    const float bw = w / n;
    bool changed = false;
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(1.0f, st.ItemSpacing.y));
    for (int i = 0; i < n; ++i) {
        if (i) ImGui::SameLine();
        bool on = *v == i;
        if (toggle_button(names[i], &on, ImVec2(bw - (i ? 1.0f : 0.0f), 0.0f), lit) && *v != i) {
            *v = i;
            changed = true;
        }
    }
    ImGui::PopStyleVar();
    ImGui::PopID();
    return changed;
}

// Small bold capitals with a rule: the title of a group of controls.
inline void section(const char* title, ImU32 c = col::kAccent) {
    ImGui::Dummy(ImVec2(0.0f, 2.0f));
    {
        FontScope f(true, 0.85f);
        ImGui::PushStyleColor(ImGuiCol_Text, c);
        ImGui::TextUnformatted(title);
        ImGui::PopStyleColor();
    }
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddLine(ImVec2(p.x, p.y - 1.0f),
                                        ImVec2(p.x + ImGui::GetContentRegionAvail().x, p.y - 1.0f),
                                        IM_COL32(255, 255, 255, 28));
    ImGui::Dummy(ImVec2(0.0f, 2.0f));
}

// Dim, wrapped explanatory text.
inline void hint(const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(col::kDim));
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
}

// A filled waveform envelope (abs peak per pixel column) of h[0..n).
inline void envelope_plot(const float* h, int n, ImVec2 size, ImU32 c, const char* empty_text = nullptr) {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::Dummy(size);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 q(p.x + size.x, p.y + size.y);
    dl->AddRectFilled(p, q, IM_COL32(18, 20, 24, 255), 4.0f);
    if (n <= 0 || size.x < 2.0f) {
        if (empty_text) {
            const ImVec2 ts = ImGui::CalcTextSize(empty_text);
            dl->AddText(ImVec2(p.x + 0.5f * (size.x - ts.x), p.y + 0.5f * (size.y - ts.y)), col::kDim, empty_text);
        }
        return;
    }
    const int W = std::max(2, (int)size.x);
    float peak = 1e-9f;
    std::vector<float> env((size_t)W, 0.0f);
    for (int i = 0; i < n; ++i) {
        const int b = std::min(W - 1, (int)((long long)i * W / n));
        env[(size_t)b] = std::max(env[(size_t)b], std::fabs(h[i]));
    }
    for (float e : env) peak = std::max(peak, e);
    const float mid = p.y + 0.5f * size.y, half = 0.5f * size.y - 3.0f;
    const ImVec4 cf = ImGui::ColorConvertU32ToFloat4(c);
    const ImU32 fill = ImGui::ColorConvertFloat4ToU32(ImVec4(cf.x, cf.y, cf.z, 0.75f));
    for (int x = 0; x < W; ++x) {
        // Square-root scale: quiet tails stay visible.
        const float a = std::sqrt(env[(size_t)x] / peak) * half;
        if (a > 0.25f) dl->AddLine(ImVec2(p.x + x + 0.5f, mid - a), ImVec2(p.x + x + 0.5f, mid + a), fill);
    }
    dl->AddLine(ImVec2(p.x, mid), q.x > p.x ? ImVec2(q.x, mid) : ImVec2(p.x, mid), IM_COL32(255, 255, 255, 30));
}

// Marks in seconds over the last item (a response secs long).
inline void time_ruler(float secs) {
    if (secs <= 0.0f) return;
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    float step = std::pow(10.0f, std::floor(std::log10(secs)));
    const float want = secs * 70.0f / std::max(70.0f, b.x - a.x);  // at least 70 px apart
    for (const float s : {step * 0.01f, step * 0.02f, step * 0.05f, step * 0.1f, step * 0.2f, step * 0.5f, step, step * 2, step * 5, step * 10})
        if (s >= want) {
            step = s;
            break;
        }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    for (int k = 1; k * step < secs; ++k) {
        const float x = a.x + (b.x - a.x) * k * step / secs;
        char t[24];
        if (step < 0.1f) std::snprintf(t, sizeof t, "%.0f ms", 1000.0f * k * step);
        else std::snprintf(t, sizeof t, step < 1.0f ? "%.1f s" : "%.0f s", k * step);
        dl->AddLine(ImVec2(x, b.y - 8.0f), ImVec2(x, b.y), IM_COL32(255, 255, 255, 110));
        if (x + ImGui::CalcTextSize(t).x + 6.0f < b.x) dl->AddText(ImVec2(x + 3.0f, b.y - 18.0f), IM_COL32(200, 205, 212, 200), t);
    }
}

}  // namespace kcui
