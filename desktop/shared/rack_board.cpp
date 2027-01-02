// rack_board.cpp - Dear ImGui pedalboard UI for editing kc::FxSettings.
#include "rack_board.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "style.h"
#include "widgets.h"

namespace kcui {
namespace {

constexpr int kMaxMod = kc::kFxModSlots;
constexpr int kFbSlot = kc::kFxSlots;  // 8

// ---------------------------------------------------------------- per-instance UI state
struct BoardState {
    // Reorder drag (pedal block dragged by its title).
    int drag_block = -1;
    ImVec2 drag_block_start = ImVec2(0.0f, 0.0f);
    bool drag_block_active = false;
    int drag_insert_pos = -1;

    // Feedback cable drag (0 = none, 1 = from Loop out, 2 = from Loop in).
    int drag_fb = 0;
    ImVec2 drag_fb_start = ImVec2(0.0f, 0.0f);
    bool drag_fb_moved = false;

    // Modulation cable drag (kc::FxModSource 1..8, or 0 = none).
    int drag_mod_src = 0;

    // Popup state for editing a modulation link.
    bool open_mod_popup = false;
    int popup_slot = -1;
    int popup_param = 0;
    int popup_mod_idx = -1;
    int selected_mod_idx = -1;

    // Popup state for the '+' add menu.
    bool open_add_menu = false;
};

// Emit the item label for Dear ImGui's test engine even when clipped off-screen
// (matching ImGui::Checkbox), so test scroll helpers can locate and scroll to it.
inline void report_test_item_label(const char* label) {
#ifdef IMGUI_ENABLE_TEST_ENGINE
    ImGuiContext& g = *ImGui::GetCurrentContext();
    if (g.TestEngineHookItems && g.LastItemData.ID != 0)
        IMGUI_TEST_ENGINE_ITEM_INFO(g.LastItemData.ID, label, g.LastItemData.StatusFlags);
#else
    (void)label;
#endif
}

inline bool rack_invisible_button(const char* id, const ImVec2& size) {
    const bool pressed = ImGui::InvisibleButton(id, size);
    report_test_item_label(id);
    return pressed;
}


// ---------------------------------------------------------------- visual helpers
ImU32 with_alpha(ImU32 c, float a) {
    ImVec4 v = ImGui::ColorConvertU32ToFloat4(c);
    v.w = std::clamp(a, 0.0f, 1.0f);
    return ImGui::ColorConvertFloat4ToU32(v);
}

ImU32 pedal_color(int type) {
    switch (type) {
        case kc::kFxResponse: return IM_COL32(56, 209, 224, 255);   // teal
        case kc::kFxShaper:   return IM_COL32(255, 148, 56, 255);   // orange
        case kc::kFxMotion:   return IM_COL32(96, 178, 255, 255);   // sky blue
        case kc::kFxFilter:   return IM_COL32(96, 208, 120, 255);   // green
        case kc::kFxEcho:     return IM_COL32(176, 130, 255, 255);  // violet
        case kc::kFxTalkbox:  return IM_COL32(232, 140, 232, 255);  // orchid
        case kc::kFxSpectral: return IM_COL32(80, 220, 195, 255);   // mint
        case kc::kFxMorph:    return IM_COL32(240, 120, 178, 255);  // rose
        case kc::kFxHarmonic: return IM_COL32(240, 198, 72, 255);   // gold
        case kc::kFxKernel:   return IM_COL32(240, 100, 88, 255);   // coral
        case kc::kFxFeedback: return IM_COL32(255, 176, 68, 255);   // amber
        default:              return IM_COL32(140, 146, 156, 255);
    }
}

ImU32 mod_source_color(int src) {
    switch (src) {
        case kc::kModLfo1:   return IM_COL32(72, 212, 240, 255);
        case kc::kModLfo2:   return IM_COL32(96, 156, 255, 255);
        case kc::kModEnv1:   return IM_COL32(104, 224, 132, 255);
        case kc::kModEnv2:   return IM_COL32(180, 228, 96, 255);
        case kc::kModMacro1: return IM_COL32(255, 196, 72, 255);
        case kc::kModMacro2: return IM_COL32(255, 144, 72, 255);
        case kc::kModMacro3: return IM_COL32(248, 112, 144, 255);
        case kc::kModMacro4: return IM_COL32(196, 132, 255, 255);
        case kc::kModSteps:  return IM_COL32(120, 232, 208, 255);
        default:             return col::kAccent;
    }
}

const char* mod_source_name(int src) {
    switch (src) {
        case kc::kModLfo1:   return "LFO 1";
        case kc::kModLfo2:   return "LFO 2";
        case kc::kModEnv1:   return "Envelope 1";
        case kc::kModEnv2:   return "Envelope 2";
        case kc::kModMacro1: return "Macro 1";
        case kc::kModMacro2: return "Macro 2";
        case kc::kModMacro3: return "Macro 3";
        case kc::kModMacro4: return "Macro 4";
        case kc::kModSteps:  return "Steps";
        default:             return "Mod";
    }
}

const char* mod_source_tip(int src) {
    switch (src) {
        case kc::kModLfo1:
        case kc::kModLfo2:
            return "Slow wave that moves a knob back and forth. Drag from its jack to any knob.";
        case kc::kModEnv1:
        case kc::kModEnv2:
            return "Follows how hard you play. Drag from its jack to any knob.";
        case kc::kModMacro1:
        case kc::kModMacro2:
        case kc::kModMacro3:
        case kc::kModMacro4:
            return "A hand knob you can wire to several controls at once. Drag from its jack to any knob.";
        case kc::kModSteps:
            return "A pattern in time with the song. Click to draw it. Drag from its jack to any knob.";
        default:
            return "";
    }
}

void show_tip(const char* text) {
    if (!text || !text[0]) return;
    if (!ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled)) return;
    if (!ImGui::BeginTooltip()) return;
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 32.0f);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
}

const char* stage_help_text(const RackBoard& b, int type) {
    if (b.stage_help) {
        const char* s = b.stage_help(type);
        if (s && s[0]) return s;
    }
    switch (type) {
        case kc::kFxResponse: return "The main reverb space.";
        case kc::kFxShaper:   return "Adds warmth, crunch or fuzz.";
        case kc::kFxMotion:   return "Thickens the sound with swirling movement.";
        case kc::kFxFilter:   return "Shapes how bright or dark the tone is.";
        case kc::kFxEcho:     return "Repeats your notes in time.";
        case kc::kFxFeedback: return "Sends the output back to the input for long tails and echoes.";
        default:              return "Shapes the sound passing through this pedal.";
    }
}

const char* param_help_text(const RackBoard& b, int type, int param) {
    if (b.param_help) {
        const char* s = b.param_help(type, param);
        if (s && s[0]) return s;
    }
    if (param == -1) return "Blends the dry signal with this pedal's effect.";
    const kc::FxParamInfo* p = kc::fx_params(type);
    if (p && param >= 0 && param < kc::fx_param_count(type) && p[param].name) return p[param].name;
    return "";
}

std::string reverb_label(const RackBoard& b) {
    if (b.reverb_name) {
        std::string n = b.reverb_name();
        if (!n.empty()) return n;
    }
    return "Reverb";
}

// Extract the idx-th choice from a '|'-separated string.
std::string choice_text(const char* choices, int idx) {
    if (!choices || !choices[0]) return "";
    if (idx < 0) idx = 0;
    const char* p = choices;
    int cur = 0;
    while (*p) {
        const char* bar = std::strchr(p, '|');
        const char* end = bar ? bar : p + std::strlen(p);
        if (cur == idx) return std::string(p, static_cast<std::size_t>(end - p));
        if (!bar) break;
        p = bar + 1;
        ++cur;
    }
    return "";
}

bool eq_icase(const char* a, const char* b) {
    if (!a || !b) return false;
    while (*a && *b) {
        char ca = *a >= 'A' && *a <= 'Z' ? static_cast<char>(*a - 'A' + 'a') : *a;
        char cb = *b >= 'A' && *b <= 'Z' ? static_cast<char>(*b - 'A' + 'a') : *b;
        if (ca != cb) return false;
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

int find_param_by_name(int type, const char* name) {
    const kc::FxParamInfo* p = kc::fx_params(type);
    const int n = kc::fx_param_count(type);
    if (!p || n <= 0) return -1;
    for (int i = 0; i < n; ++i)
        if (eq_icase(p[i].name, name)) return i;
    return -1;
}

std::string format_param_value(const kc::FxParamInfo& info, float plain) {
    char buf[64];
    const char* u = info.unit ? info.unit : "";
    if (info.scale == 4) {
        std::string ct = choice_text(info.choices, static_cast<int>(std::lround(plain)));
        if (!ct.empty()) return ct;
    }
    if (info.scale == 2) {
        if (u[0]) std::snprintf(buf, sizeof buf, "%d %s", static_cast<int>(std::lround(plain)), u);
        else std::snprintf(buf, sizeof buf, "%d", static_cast<int>(std::lround(plain)));
        return buf;
    }
    if (std::strcmp(u, "Hz") == 0) {
        if (plain >= 1000.0f) std::snprintf(buf, sizeof buf, "%.2f kHz", plain * 0.001f);
        else if (plain >= 100.0f) std::snprintf(buf, sizeof buf, "%.0f Hz", plain);
        else std::snprintf(buf, sizeof buf, "%.1f Hz", plain);
        return buf;
    }
    if (std::strcmp(u, "dB") == 0) {
        std::snprintf(buf, sizeof buf, "%+.1f dB", plain);
        return buf;
    }
    if (std::strcmp(u, "ms") == 0) {
        if (plain >= 100.0f) std::snprintf(buf, sizeof buf, "%.0f ms", plain);
        else if (plain >= 10.0f) std::snprintf(buf, sizeof buf, "%.1f ms", plain);
        else std::snprintf(buf, sizeof buf, "%.2f ms", plain);
        return buf;
    }
    if (std::strcmp(u, "s") == 0) {
        std::snprintf(buf, sizeof buf, "%.2f s", plain);
        return buf;
    }
    if (std::strcmp(u, "st") == 0) {
        std::snprintf(buf, sizeof buf, "%+.0f st", plain);
        return buf;
    }
    if (u[0]) std::snprintf(buf, sizeof buf, "%.2f %s", plain, u);
    else std::snprintf(buf, sizeof buf, "%.2f", plain);
    return buf;
}

// A knob descriptor for a block.
struct KnobSpec {
    int param = -1;              // -1 = Mix, else param index in fx_params(type)
    const char* name = "";       // label above the knob
    std::string override_value;  // non-empty overrides formatted value (e.g. Echo Sync note)
    bool is_mix = false;
    bool warn = false;           // warning colour (e.g. Feedback Amount > 1)
};

std::vector<KnobSpec> main_knobs_for_slot(const kc::FxSlot& slot) {
    std::vector<KnobSpec> out;
    const kc::FxParamInfo* p = kc::fx_params(slot.type);
    const int count = kc::fx_param_count(slot.type);

    if (slot.type == kc::kFxResponse) {
        KnobSpec mix;
        mix.param = -1;
        mix.name = "Mix";
        mix.is_mix = true;
        out.push_back(mix);
        if (p && count > 0) {
            KnobSpec gain;
            gain.param = 0;
            gain.name = p[0].name ? p[0].name : "Gain";
            out.push_back(gain);
        }
        return out;
    }

    if (slot.type == kc::kFxFeedback) {
        if (p && count >= 1) {
            KnobSpec amt;
            amt.param = 0;
            amt.name = p[0].name ? p[0].name : "Amount";
            amt.warn = kc::fx_to_plain(p[0], slot.p[0]) > 1.0f;
            out.push_back(amt);
        }
        if (p && count >= 2) {
            KnobSpec dly;
            dly.param = 1;
            dly.name = p[1].name ? p[1].name : "Delay";
            out.push_back(dly);
        }
        return out;
    }

    if (!p || count <= 0) return out;

    if (slot.type == kc::kFxEcho) {
        const int time_idx = find_param_by_name(slot.type, "Time");
        const int rep_idx = find_param_by_name(slot.type, "Repeats");
        const int lev_idx = find_param_by_name(slot.type, "Level");
        const int sync_idx = find_param_by_name(slot.type, "Sync");
        const int note_idx = find_param_by_name(slot.type, "Note");
        const bool synced = (sync_idx >= 0 && kc::fx_to_plain(p[sync_idx], slot.p[sync_idx]) >= 0.5f);
        std::string note_str;
        if (synced && note_idx >= 0 && p[note_idx].choices) {
            note_str = choice_text(p[note_idx].choices,
                                   static_cast<int>(std::lround(kc::fx_to_plain(p[note_idx], slot.p[note_idx]))));
        }
        if (time_idx >= 0) {
            KnobSpec k;
            k.param = time_idx;
            k.name = p[time_idx].name ? p[time_idx].name : "Time";
            if (synced && !note_str.empty()) k.override_value = note_str;
            out.push_back(k);
        }
        if (rep_idx >= 0) {
            KnobSpec k;
            k.param = rep_idx;
            k.name = p[rep_idx].name ? p[rep_idx].name : "Repeats";
            out.push_back(k);
        }
        if (lev_idx >= 0) {
            KnobSpec k;
            k.param = lev_idx;
            k.name = p[lev_idx].name ? p[lev_idx].name : "Level";
            out.push_back(k);
        }
        if (!out.empty()) return out;
        // Fallback if Echo parameter names differ.
    }

    for (int i = 0; i < count && static_cast<int>(out.size()) < 3; ++i) {
        if (p[i].scale == 0 || p[i].scale == 1 || p[i].scale == 2) {
            KnobSpec k;
            k.param = i;
            k.name = p[i].name ? p[i].name : "";
            out.push_back(k);
        }
    }
    return out;
}

std::string knob_target_name(const kc::FxSettings& s, int slot, int param) {
    if (slot == kFbSlot) {
        const kc::FxParamInfo* p = kc::fx_params(kc::kFxFeedback);
        if (p && param >= 0 && param < kc::fx_param_count(kc::kFxFeedback) && p[param].name)
            return std::string("Feedback ") + p[param].name;
        return "Feedback";
    }
    if (slot < 0 || slot >= std::clamp(s.n, 0, kc::kFxSlots)) return "Unknown";
    const char* tname = kc::fx_type_name(s.slot[slot].type);
    if (param == -1) return std::string(tname) + " Mix";
    const kc::FxParamInfo* p = kc::fx_params(s.slot[slot].type);
    if (p && param >= 0 && param < kc::fx_param_count(s.slot[slot].type) && p[param].name)
        return std::string(tname) + " " + p[param].name;
    return tname;
}

// Compute current normalized modulation value (-1..1 plus its offset for LFOs, 0..1 for Env/Macro).
float source_meter_value(const RackBoard& b, const kc::FxSettings& s, int src) {
    if (b.meter) return std::clamp(b.meter(src), -2.0f, 2.0f);  // an LFO with its offset
    if (src >= kc::kModMacro1 && src <= kc::kModMacro4)
        return std::clamp(s.macro[src - kc::kModMacro1], 0.0f, 1.0f);
    return 0.0f;
}

// Draw a slightly sagging audio cable between two points.
void draw_audio_cable(ImDrawList* dl, ImVec2 a, ImVec2 b, ImU32 core_col, float thickness, float sag) {
    const float dx = std::fabs(b.x - a.x);
    const float dy = std::fabs(b.y - a.y);
    ImVec2 c1, c2;
    if (b.x >= a.x - 10.0f && dy < 40.0f) {
        const float s = std::max(sag, dx * 0.16f);
        c1 = ImVec2(a.x + dx * 0.30f, a.y + s);
        c2 = ImVec2(b.x - dx * 0.30f, b.y + s);
    } else if (dy >= 40.0f) {
        // Row wrap continuation: gentle S-curve downward.
        c1 = ImVec2(a.x + 28.0f, a.y + dy * 0.45f);
        c2 = ImVec2(b.x - 28.0f, b.y - dy * 0.45f);
    } else {
        // Right-to-left (feedback / long wrap).
        const float s = std::max(sag, 28.0f);
        c1 = ImVec2(a.x + 24.0f, a.y + s);
        c2 = ImVec2(b.x - 24.0f, b.y + s);
    }
    // Shadow
    dl->AddBezierCubic(ImVec2(a.x, a.y + 3.0f), ImVec2(c1.x, c1.y + 3.0f),
                       ImVec2(c2.x, c2.y + 3.0f), ImVec2(b.x, b.y + 3.0f),
                       IM_COL32(0, 0, 0, 80), thickness + 2.0f);
    // Outer jacket
    dl->AddBezierCubic(a, c1, c2, b, IM_COL32(18, 20, 24, 255), thickness + 2.2f);
    // Inner sheath
    dl->AddBezierCubic(a, c1, c2, b, core_col, thickness);
    // Subtle specular line
    dl->AddBezierCubic(ImVec2(a.x, a.y - 0.8f), ImVec2(c1.x, c1.y - 0.8f),
                       ImVec2(c2.x, c2.y - 0.8f), ImVec2(b.x, b.y - 0.8f),
                       IM_COL32(255, 255, 255, 42), 1.0f);
}

void draw_plug_cap(ImDrawList* dl, ImVec2 center, ImU32 ring_col, float r = 5.5f) {
    dl->AddCircleFilled(center, r + 2.0f, IM_COL32(14, 16, 20, 255), 16);
    dl->AddCircleFilled(center, r, IM_COL32(165, 172, 184, 255), 16);
    dl->AddCircle(center, r, ring_col, 16, 1.8f);
    dl->AddCircleFilled(center, r * 0.36f, IM_COL32(30, 32, 38, 255), 12);
}

// Draw a rounded jack socket.
void draw_jack_socket(ImDrawList* dl, ImVec2 c, ImU32 accent, bool plugged, bool hovered, float r = 8.5f) {
    dl->AddCircleFilled(c, r + 3.0f, IM_COL32(16, 18, 22, 230), 20);
    dl->AddCircleFilled(c, r + 1.0f, hovered ? IM_COL32(190, 196, 206, 255) : IM_COL32(128, 134, 145, 255), 20);
    dl->AddCircle(c, r + 1.0f, plugged || hovered ? accent : IM_COL32(70, 74, 82, 255), 20, hovered ? 2.0f : 1.2f);
    dl->AddCircleFilled(c, r * 0.56f, IM_COL32(10, 12, 16, 255), 16);
    if (plugged) {
        dl->AddCircleFilled(c, r * 0.38f, accent, 14);
    }
}

// Emit text via ImGui (so LogToClipboard / screen readers capture it) at an explicit position.
void emit_text(ImVec2 pos, ImU32 color, const char* text) {
    ImGui::SetCursorScreenPos(pos);
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(color));
    ImGui::TextUnformatted(text);
    ImGui::PopStyleColor();
}

// Distance from point p to cubic bezier curve (sampled).
float dist_to_bezier(ImVec2 p, ImVec2 p0, ImVec2 p1, ImVec2 p2, ImVec2 p3) {
    float best = 1e9f;
    ImVec2 prev = p0;
    constexpr int kSteps = 20;
    for (int i = 1; i <= kSteps; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(kSteps);
        const float u = 1.0f - t;
        const ImVec2 cur(
            u * u * u * p0.x + 3 * u * u * t * p1.x + 3 * u * t * t * p2.x + t * t * t * p3.x,
            u * u * u * p0.y + 3 * u * u * t * p1.y + 3 * u * t * t * p2.y + t * t * t * p3.y);
        const float vx = cur.x - prev.x, vy = cur.y - prev.y;
        const float wx = p.x - prev.x, wy = p.y - prev.y;
        const float l2 = vx * vx + vy * vy;
        const float s = l2 > 1e-4f ? std::clamp((wx * vx + wy * vy) / l2, 0.0f, 1.0f) : 0.0f;
        const float dx = p.x - (prev.x + s * vx), dy = p.y - (prev.y + s * vy);
        best = std::min(best, std::sqrt(dx * dx + dy * dy));
        prev = cur;
    }
    return best;
}

// Compute bezier control points for a modulation cable.
void mod_cable_pts(ImVec2 src, ImVec2 dst, ImVec2& c1, ImVec2& c2) {
    const float dy = src.y - dst.y;
    const float pull = std::max(45.0f, std::fabs(dy) * 0.48f);
    c1 = ImVec2(src.x, src.y - pull * 0.85f);
    c2 = ImVec2(dst.x, dst.y + pull * 0.70f);
}

// Records a knob's screen geometry for modulation overlays and drop targets.
struct KnobGeom {
    int slot = -1;
    int param = -1;
    ImVec2 center = ImVec2(0.0f, 0.0f);
    float radius = 16.0f;
    ImRect bb;
    ImVec2 plug_pos = ImVec2(0.0f, 0.0f);
    float base_norm = 0.0f;
    bool hovered = false;
};

// Custom knob widget with exact InvisibleButton id, modulation ring support, and crisp styling.
bool board_knob(const char* id, const char* label, const char* value_text, float* norm_val,
                float def_norm, float radius, ImU32 accent, bool dimmed, const char* tooltip,
                ImVec2 pos, float cell_w, ImVec2& out_center, bool& out_hovered,
                const ImRect& viewport_clip) {
    ImGuiIO& io = ImGui::GetIO();
    const float lh = ImGui::GetTextLineHeight();
    const float cell_h = lh + 2.0f * radius + lh + 4.0f;

    ImGui::SetCursorScreenPos(pos);
    rack_invisible_button(id, ImVec2(cell_w, cell_h));
    const bool active = ImGui::IsItemActive();
    const bool hovered = ImGui::IsItemHovered();
    out_hovered = hovered;

    bool changed = false;
    float n = std::clamp(*norm_val, 0.0f, 1.0f);
    if (active && io.MouseDelta.y != 0.0f) {
        n = std::clamp(n - io.MouseDelta.y * (io.KeyShift ? 0.0008f : 0.005f), 0.0f, 1.0f);
        *norm_val = n;
        changed = true;
    }
    if (hovered) {
        const bool in_edge = (io.MousePos.y < viewport_clip.Min.y + 8.0f) ||
                             (io.MousePos.y > viewport_clip.Max.y - 8.0f);
        if (!in_edge) {
            ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
            if (io.MouseWheel != 0.0f && !active) {
                n = std::clamp(n + io.MouseWheel * (io.KeyShift ? 0.004f : 0.025f), 0.0f, 1.0f);
                *norm_val = n;
                changed = true;
            }
        }
        if (!std::isnan(def_norm) && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            n = std::clamp(def_norm, 0.0f, 1.0f);
            *norm_val = n;
            changed = true;
        }
    }
    if (active || hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
    show_tip(tooltip);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float alpha = dimmed ? 0.45f : 1.0f;
    const ImVec2 c(pos.x + 0.5f * cell_w, pos.y + lh + 2.0f + radius);
    out_center = c;

    // Label above
    // Text no wider than its cell: long names in a smaller size.
    auto fitted = [&](const char* t, float y, ImU32 c_) {
        const float fsz = ImGui::GetFontSize(), w = ImGui::CalcTextSize(t).x;
        const float k = std::clamp((cell_w - 3.0f) / std::max(1.0f, w), 0.6f, 1.0f);
        dl->AddText(ImGui::GetFont(), fsz * k, ImVec2(pos.x + 0.5f * (cell_w - w * k), y + 0.5f * fsz * (1.0f - k)), c_, t);
    };
    fitted(label, pos.y, with_alpha(col::kDim, alpha));

    // Track & active arc
    const float a0 = 0.75f * IM_PI, a1 = 2.25f * IM_PI, an = a0 + n * (a1 - a0);
    dl->PathArcTo(c, radius, a0, a1, 32);
    dl->PathStroke(with_alpha(col::kTrack, alpha), 0, 3.2f);
    if (an > a0 + 1e-3f) {
        dl->PathArcTo(c, radius, a0, an, 32);
        dl->PathStroke(with_alpha(accent, alpha), 0, 3.2f);
    }

    // Body
    const float body_r = radius - 4.5f;
    dl->AddCircleFilled(c, body_r, with_alpha(hovered || active ? col::kBodyHover : col::kBody, alpha), 24);
    dl->AddCircle(c, body_r, with_alpha(IM_COL32(0, 0, 0, 140), alpha), 24, 1.0f);

    // Pointer tick
    const ImVec2 dir(std::cos(an), std::sin(an));
    dl->AddLine(ImVec2(c.x + dir.x * (body_r * 0.30f), c.y + dir.y * (body_r * 0.30f)),
                ImVec2(c.x + dir.x * (body_r - 1.5f), c.y + dir.y * (body_r - 1.5f)),
                with_alpha(col::kText, alpha), 2.0f);

    // Value below
    fitted(value_text, c.y + radius + 2.0f, with_alpha(active ? accent : col::kText, alpha));

    return changed;
}

// A valid modulation link points at an existing stage & valid param (or active feedback loop).
bool mod_link_valid(const kc::FxSettings& s, int n_clamped, const kc::FxMod& m) {
    if (m.src <= kc::kModNone || m.src >= kc::kModSources) return false;
    if (m.slot == kFbSlot) {
        if (!s.feedback.on) return false;
        const int cnt = kc::fx_param_count(kc::kFxFeedback);
        return kc::fx_params(kc::kFxFeedback) != nullptr && m.param >= 0 && m.param < cnt;
    }
    if (m.slot < 0 || m.slot >= n_clamped) return false;
    if (m.param == -1) return true;  // Mix
    const int type = s.slot[m.slot].type;
    const kc::FxParamInfo* p = kc::fx_params(type);
    return p != nullptr && m.param >= 0 && m.param < kc::fx_param_count(type);
}

// Draws an add-menu item for a pedal type, disabled with reason if no instance is free.
void add_menu_entry(kc::FxSettings& s, int type, int& sel, const RackBoard& b) {
    const char* name = kc::fx_type_name(type);
    const int free_n = fx_free_of_type(s, type);
    const bool disabled = free_n <= 0;
    if (disabled) ImGui::BeginDisabled(true);
    if (ImGui::MenuItem(name)) {
        const int idx = fx_add_stage(s, type);
        if (idx >= 0) sel = idx;
    }
    if (disabled) {
        if (s.n >= kc::kFxSlots)
            show_tip("The board is full (8 pedals maximum).");
        else if (type == kc::kFxResponse)
            show_tip("Only one Reverb can be on the board.");
        else
            show_tip("No more pedals of this type can be added.");
    } else {
        show_tip(stage_help_text(b, type));
    }
    if (disabled) ImGui::EndDisabled();
}

}  // namespace

bool mod_range_field(const char* label, const kc::FxSettings& s, kc::FxMod& m, int end) {
    float r[2];
    fx_mod_range(s, m, r[0], r[1]);
    const int type = m.slot >= kFbSlot ? (int)kc::kFxFeedback : s.slot[std::max(m.slot, 0)].type;
    const kc::FxParamInfo mix{"Mix", 0.0f, 100.0f, 100.0f, 0, "%", nullptr};
    const kc::FxParamInfo* p = m.param < 0 ? &mix : kc::fx_params(type);
    if (!p || (m.param >= 0 && m.param >= kc::fx_param_count(type))) {
        ImGui::TextDisabled("-");
        return false;
    }
    if (m.param >= 0) p += m.param;
    // Whole-number knobs keep their fractions here, or a slow drag would stick.
    float v = p->scale == 1 ? kc::fx_to_plain(*p, r[end]) : p->lo + r[end] * (p->hi - p->lo);
    std::string fmt = p->hi - p->lo >= 50.0f ? "%.1f" : "%.2f";
    if (p->unit && p->unit[0]) fmt += std::string(" ") + (p->unit[0] == '%' ? "%%" : p->unit);
    const bool changed = ImGui::DragFloat(label, &v, (p->hi - p->lo) * 0.002f, p->lo, p->hi, fmt.c_str(),
                                          ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoRoundToFormat |
                                              (p->scale == 1 ? ImGuiSliderFlags_Logarithmic : 0));
    if (changed) {
        r[end] = kc::fx_to_norm(*p, v);
        fx_mod_set_range(s, m, r[0], r[1]);
    }
    show_tip(end == 0 ? "Where the knob is when the source is at its lowest. Drag (Alt: finer, Shift: faster), or "
                        "Ctrl+click to type. Turning the knob itself moves the whole range."
                      : "Where the knob is when the source is at its highest. Set it below From to turn the "
                        "movement around. Drag (Alt: finer, Shift: faster), or Ctrl+click to type.");
    return changed;
}

void RackBoard::draw(FxState& f, std::string& message, float height) {
    kc::FxSettings& s = f.s;
    BoardState& st = [this]() -> BoardState& {
        if (!state_) state_ = std::make_shared<BoardState>();
        return *static_cast<BoardState*>(state_.get());
    }();
    const int n = std::clamp(s.n, 0, kc::kFxSlots);
    const float font_h = ImGui::GetTextLineHeight();
    ImGuiIO& io = ImGui::GetIO();

    // ---------------------------------------------------------------- signal path line
    {
        const ImFont* fnt = ImGui::GetFont();
        const bool has_arrow = fnt && const_cast<ImFont*>(fnt)->IsGlyphInFont(0x2192);
        const char* sep = has_arrow ? " \xe2\x86\x92 " : " -> ";
        std::string path = "Input";
        for (int i = 0; i < n; ++i) {
            if (!s.slot[i].on) continue;
            path += sep;
            if (s.slot[i].type == kc::kFxResponse) path += reverb_label(*this);
            else path += kc::fx_type_name(s.slot[i].type);
        }
        path += sep;
        path += "Output";

        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(col::kText));
        ImGui::TextUnformatted(path.c_str());
        ImGui::PopStyleColor();
        show_tip("The order your guitar signal passes through the pedals. Switched-off pedals are skipped.");
    }

    const float avail_w = std::max(100.0f, ImGui::GetContentRegionAvail().x);
    float child_h = height > 0.0f ? height - (font_h + ImGui::GetStyle().ItemSpacing.y)
                                  : ImGui::GetContentRegionAvail().y;
    child_h = std::max(120.0f, child_h);

    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.085f, 0.092f, 0.106f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(1.0f, 1.0f, 1.0f, 0.07f));
    ImGui::BeginChild("##rack_board", ImVec2(avail_w, child_h), ImGuiChildFlags_Borders,
                      ImGuiWindowFlags_HorizontalScrollbar);
    ImGui::PopStyleColor(2);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float inner_avail_w = ImGui::GetContentRegionAvail().x;
    const float pad = 12.0f;
    // Wrap rows inside the visible width (minimum 500 px so tiny windows scroll cleanly).
    const float wrap_w = std::max(500.0f, inner_avail_w);
    const float board_w = std::max(wrap_w, 500.0f);

    // ---------------------------------------------------------------- layout metrics
    const float jack_col_w = 50.0f;
    const float block_gap_x = 14.0f;
    const float row_gap_y = 20.0f;
    const float knob_r = 14.0f;
    const float knob_cell_w = 52.0f;
    const float knob_cell_h = font_h + 2.0f * knob_r + font_h + 4.0f;
    const float block_pad_x = 5.0f;
    const float block_header_h = 22.0f;
    const float block_sub_h = font_h + 1.0f;
    const float block_w = 3.0f * knob_cell_w + 2.0f * block_pad_x;   // 166 px
    const float block_h = block_header_h + block_sub_h + knob_cell_h + 10.0f;
    const float add_w = 62.0f;

    const float chain_x0 = origin.x + pad + jack_col_w + 10.0f;
    const float chain_x1 = origin.x + board_w - pad - jack_col_w - 10.0f;
    const float chain_span = std::max(block_w + 4.0f, chain_x1 - chain_x0);

    // Compute positions of blocks 0..n-1 and the '+' block.
    struct BlockLayout {
        ImVec2 pos;
        int row = 0;
    };
    BlockLayout blayout[kc::kFxSlots];
    float cur_x = chain_x0;
    float cur_y = origin.y + pad + 2.0f;
    int cur_row = 0;
    for (int i = 0; i < n; ++i) {
        if (cur_x > chain_x0 && cur_x + block_w > chain_x0 + chain_span) {
            cur_x = chain_x0;
            cur_y += block_h + row_gap_y;
            ++cur_row;
        }
        blayout[i].pos = ImVec2(cur_x, cur_y);
        blayout[i].row = cur_row;
        cur_x += block_w + block_gap_x;
    }

    // '+' block position (always at end of chain).
    ImVec2 add_pos(cur_x, cur_y);
    int add_row = cur_row;
    if (n > 0 && cur_x + add_w > chain_x0 + chain_span) {
        add_pos = ImVec2(chain_x0, cur_y + block_h + row_gap_y);
        add_row = cur_row + 1;
    }
    const float add_h = block_h;
    const int total_chain_rows = std::max(cur_row, add_row) + 1;
    const float chain_bottom_y = origin.y + pad + 2.0f + total_chain_rows * block_h +
                                 (total_chain_rows - 1) * row_gap_y;

    // Input / Loop in on left edge; Output / Loop out on right edge.
    const float first_row_cy = origin.y + pad + 2.0f + block_h * 0.5f;
    const float last_row_cy = origin.y + pad + 2.0f + (total_chain_rows - 1) * (block_h + row_gap_y) + block_h * 0.5f;
    const ImVec2 in_jack_c(origin.x + pad + jack_col_w * 0.5f, first_row_cy - 18.0f);
    const ImVec2 loopin_c(origin.x + pad + jack_col_w * 0.5f, first_row_cy + 26.0f);
    const ImVec2 out_jack_c(origin.x + board_w - pad - jack_col_w * 0.5f, last_row_cy - 18.0f);
    const ImVec2 loopout_c(origin.x + board_w - pad - jack_col_w * 0.5f, last_row_cy + 26.0f);

    // Feedback lane below the pedal rows.
    const float fb_block_w = 2.0f * knob_cell_w + 2.0f * block_pad_x + 28.0f;
    const float fb_block_h = block_header_h + knob_cell_h + 20.0f;
    const float fb_lane_y = chain_bottom_y + 16.0f;
    const float fb_cable_y = s.feedback.on ? (fb_lane_y + fb_block_h * 0.5f) : (chain_bottom_y + 8.0f);
    const ImVec2 fb_block_pos(origin.x + 0.5f * (board_w - fb_block_w), fb_lane_y);

    // Modulation row at the bottom.
    const float mod_top_y = s.feedback.on ? (fb_lane_y + fb_block_h + 20.0f) : (chain_bottom_y + 22.0f);
    const float mod_w = 104.0f;
    const float mod_h = 88.0f;
    const float mod_gap_x = 8.0f;
    const float mod_gap_y = 10.0f;
    const float mod_usable_w = std::max(mod_w, board_w - 2.0f * pad);
    const int mod_per_row = std::max(1, static_cast<int>((mod_usable_w + mod_gap_x) / (mod_w + mod_gap_x)));
    const int mod_rows = (kc::kModSources - 1 + mod_per_row - 1) / mod_per_row;
    const float mod_bottom_y = mod_top_y + mod_rows * mod_h + (mod_rows - 1) * mod_gap_y + 20.0f;

    // Helper: submit the clickable plug dot of a driven knob BEFORE the knob itself
    // so it always receives clicks without competing with the knob's hit box.
    auto submit_knob_plug = [&](int slot_idx, int param_idx, ImVec2 plug_pos) {
        int first_link = -1;
        int link_count = 0;
        ImU32 dot_col = col::kAccent;
        for (int mk = 0; mk < kMaxMod; ++mk) {
            const kc::FxMod& m = s.mod[mk];
            if (!mod_link_valid(s, n, m)) continue;
            if (m.slot != slot_idx || m.param != param_idx) continue;
            if (first_link < 0) {
                first_link = mk;
                dot_col = mod_source_color(m.src);
            }
            ++link_count;
        }
        if (first_link < 0) return;
        char pid[32];
        std::snprintf(pid, sizeof pid, "##plug%d_%d", slot_idx, param_idx);
        ImGui::SetCursorScreenPos(ImVec2(plug_pos.x - 6.0f, plug_pos.y - 6.0f));
        if (rack_invisible_button(pid, ImVec2(12.0f, 12.0f))) {
            st.open_mod_popup = true;
            st.popup_slot = slot_idx;
            st.popup_param = param_idx;
            st.popup_mod_idx = first_link;
            st.selected_mod_idx = first_link;
        }
        const bool phov = ImGui::IsItemHovered();
        show_tip(link_count > 1 ? "Click to adjust or unplug modulation links on this knob."
                                : "Click to adjust or unplug this modulation cable.");
        dl->AddCircleFilled(plug_pos, phov ? 5.2f : 4.2f, IM_COL32(14, 16, 20, 255), 12);
        dl->AddCircleFilled(plug_pos, phov ? 3.8f : 3.0f, dot_col, 12);
    };

    // Board subtle rails behind each pedal row.
    for (int r = 0; r < total_chain_rows; ++r) {
        const float ry = origin.y + pad + 2.0f + r * (block_h + row_gap_y);
        dl->AddRectFilled(ImVec2(origin.x + 6.0f, ry + 14.0f),
                          ImVec2(origin.x + board_w - 6.0f, ry + 20.0f),
                          IM_COL32(255, 255, 255, 10), 3.0f);
        dl->AddRectFilled(ImVec2(origin.x + 6.0f, ry + block_h - 20.0f),
                          ImVec2(origin.x + board_w - 6.0f, ry + block_h - 14.0f),
                          IM_COL32(255, 255, 255, 10), 3.0f);
    }

    // Track geometry for overlays and hit-testing.
    std::vector<KnobGeom> knob_geoms;
    knob_geoms.reserve(32);
    ImRect block_bbs[kc::kFxSlots];
    bool block_hovered[kc::kFxSlots] = {};
    bool fb_hovered = false;
    ImVec2 src_jack_pos[kc::kModSources] = {};
    bool src_hovered[kc::kModSources] = {};
    const ImRect child_clip = ImGui::GetCurrentWindow()->ClipRect;

    // ---------------------------------------------------------------- audio cables (behind blocks)
    const ImU32 audio_col = IM_COL32(68, 76, 92, 255);
    const ImU32 bypass_col = IM_COL32(110, 120, 134, 200);
    if (n == 0) {
        draw_audio_cable(dl, in_jack_c, ImVec2(add_pos.x, add_pos.y + add_h * 0.5f), bypass_col, 4.0f, 16.0f);
        draw_audio_cable(dl, ImVec2(add_pos.x + add_w, add_pos.y + add_h * 0.5f), out_jack_c, bypass_col, 4.0f, 16.0f);
    } else {
        ImVec2 prev = in_jack_c;
        for (int i = 0; i < n; ++i) {
            const ImVec2 left_port(blayout[i].pos.x, blayout[i].pos.y + block_h * 0.5f);
            const ImVec2 right_port(blayout[i].pos.x + block_w, blayout[i].pos.y + block_h * 0.5f);
            if (i > 0 && blayout[i].row != blayout[i - 1].row) {
                // Clear wrap cable across rows: drop below prev row, glide left, enter next row.
                const float mid_y = blayout[i - 1].pos.y + block_h + row_gap_y * 0.5f;
                const ImVec2 p1(prev.x + 20.0f, prev.y + 8.0f);
                const ImVec2 p2(prev.x + 20.0f, mid_y);
                const ImVec2 p3(left_port.x - 20.0f, mid_y);
                const ImVec2 p4(left_port.x - 20.0f, left_port.y);
                dl->AddLine(prev, p1, IM_COL32(18, 20, 24, 255), 6.2f);
                dl->AddLine(p1, p2, IM_COL32(18, 20, 24, 255), 6.2f);
                dl->AddLine(p2, p3, IM_COL32(18, 20, 24, 255), 6.2f);
                dl->AddLine(p3, p4, IM_COL32(18, 20, 24, 255), 6.2f);
                dl->AddLine(p4, left_port, IM_COL32(18, 20, 24, 255), 6.2f);
                dl->AddLine(prev, p1, audio_col, 3.8f);
                dl->AddLine(p1, p2, audio_col, 3.8f);
                dl->AddLine(p2, p3, audio_col, 3.8f);
                dl->AddLine(p3, p4, audio_col, 3.8f);
                dl->AddLine(p4, left_port, audio_col, 3.8f);
            } else {
                draw_audio_cable(dl, prev, left_port, audio_col, 4.0f, 10.0f);
            }
            prev = right_port;
        }
        draw_audio_cable(dl, prev, out_jack_c, audio_col, 4.0f, 14.0f);
    }

    // ---------------------------------------------------------------- empty board message
    if (n == 0) {
        const char* empty_msg = "Add a block with +";
        const ImVec2 esz = ImGui::CalcTextSize(empty_msg);
        emit_text(ImVec2(origin.x + 0.5f * (board_w - esz.x), add_pos.y + add_h * 0.5f - font_h * 0.5f - 44.0f),
                  col::kDim, empty_msg);
    }

    // ---------------------------------------------------------------- pedal blocks
    int remove_idx = -1;
    for (int i = 0; i < n; ++i) {
        kc::FxSlot& slot = s.slot[i];
        const ImVec2 bp = blayout[i].pos;
        const ImRect bb(bp, ImVec2(bp.x + block_w, bp.y + block_h));
        block_bbs[i] = bb;
        const bool is_sel = (sel_ == i);
        const bool on = slot.on;
        const float alpha = on ? 1.0f : 0.48f;
        const ImU32 accent = pedal_color(slot.type);
        const ImU32 bg = on ? IM_COL32(34, 38, 46, 255) : IM_COL32(25, 28, 34, 240);

        // Drop shadow
        dl->AddRectFilled(ImVec2(bb.Min.x + 2.0f, bb.Min.y + 4.0f),
                          ImVec2(bb.Max.x + 2.0f, bb.Max.y + 4.0f),
                          IM_COL32(0, 0, 0, on ? 110 : 60), 8.0f);

        // Enclosure
        dl->AddRectFilled(bb.Min, bb.Max, bg, 8.0f);

        // Top coloured stripe
        dl->AddRectFilled(bb.Min, ImVec2(bb.Max.x, bb.Min.y + block_header_h),
                          with_alpha(accent, on ? 0.24f : 0.08f), 8.0f, ImDrawFlags_RoundCornersTop);

        // Bypass cable drawn visibly across off blocks
        if (!on) {
            const float cy = bb.Min.y + block_h * 0.5f;
            dl->AddLine(ImVec2(bb.Min.x, cy), ImVec2(bb.Max.x, cy), IM_COL32(14, 16, 20, 220), 6.0f);
            dl->AddLine(ImVec2(bb.Min.x, cy), ImVec2(bb.Max.x, cy), IM_COL32(120, 130, 145, 220), 3.4f);
        }

        // Frame border (bright when selected)
        dl->AddRect(bb.Min, bb.Max,
                    is_sel ? col::kAccent : with_alpha(accent, on ? 0.48f : 0.20f),
                    8.0f, 0, is_sel ? 2.4f : 1.2f);

        // Side plugs
        draw_plug_cap(dl, ImVec2(bb.Min.x, bb.Min.y + block_h * 0.5f), with_alpha(accent, alpha), 4.8f);
        draw_plug_cap(dl, ImVec2(bb.Max.x, bb.Min.y + block_h * 0.5f), with_alpha(accent, alpha), 4.8f);

        // Lamp (on/off toggle)
        char id_buf[32];
        std::snprintf(id_buf, sizeof id_buf, "##lamp%d", i);
        const ImVec2 lamp_pos(bb.Min.x + 5.0f, bb.Min.y + 2.0f);
        ImGui::SetCursorScreenPos(lamp_pos);
        if (rack_invisible_button(id_buf, ImVec2(18.0f, 18.0f))) {
            slot.on = !slot.on;
        }
        const bool lamp_hov = ImGui::IsItemHovered();
        show_tip(slot.on ? "Switch this pedal off (bypass it)." : "Switch this pedal on.");
        const ImVec2 lamp_c(lamp_pos.x + 9.0f, lamp_pos.y + 9.0f);
        if (slot.on) {
            dl->AddCircleFilled(lamp_c, 7.5f, with_alpha(accent, 0.28f), 16);
            dl->AddCircleFilled(lamp_c, 5.0f, accent, 16);
            dl->AddCircleFilled(ImVec2(lamp_c.x - 1.5f, lamp_c.y - 1.5f), 1.8f, IM_COL32(255, 255, 255, 190), 10);
        } else {
            dl->AddCircleFilled(lamp_c, 5.0f, IM_COL32(48, 52, 60, 255), 16);
            dl->AddCircle(lamp_c, 5.0f, lamp_hov ? col::kDim : IM_COL32(80, 84, 92, 255), 16, 1.2f);
        }

        // Remove button 'x'
        std::snprintf(id_buf, sizeof id_buf, "##x%d", i);
        const ImVec2 x_pos(bb.Max.x - 21.0f, bb.Min.y + 2.0f);
        ImGui::SetCursorScreenPos(x_pos);
        if (rack_invisible_button(id_buf, ImVec2(18.0f, 18.0f))) {
            remove_idx = i;
        }
        const bool x_hov = ImGui::IsItemHovered();
        show_tip("Remove this pedal from the board.");
        const ImVec2 xc(x_pos.x + 9.0f, x_pos.y + 9.0f);
        const ImU32 xcol = x_hov ? col::kHot : with_alpha(col::kDim, alpha);
        dl->AddLine(ImVec2(xc.x - 3.5f, xc.y - 3.5f), ImVec2(xc.x + 3.5f, xc.y + 3.5f), xcol, 1.6f);
        dl->AddLine(ImVec2(xc.x - 3.5f, xc.y + 3.5f), ImVec2(xc.x + 3.5f, xc.y - 3.5f), xcol, 1.6f);

        // Title drag handle & click-to-select
        std::snprintf(id_buf, sizeof id_buf, "##title%d", i);
        const ImVec2 title_pos(bb.Min.x + 25.0f, bb.Min.y + 1.0f);
        const float title_w = block_w - 48.0f;
        ImGui::SetCursorScreenPos(title_pos);
        rack_invisible_button(id_buf, ImVec2(title_w, block_header_h - 2.0f));
        const bool title_hov = ImGui::IsItemHovered();
        const bool title_act = ImGui::IsItemActive();
        if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
            sel_ = i;
            st.drag_block = i;
            st.drag_block_start = io.MousePos;
            st.drag_block_active = false;
            st.drag_insert_pos = -1;
        }
        if (title_act && st.drag_block == i) {
            const float dx = io.MousePos.x - st.drag_block_start.x;
            const float dy = io.MousePos.y - st.drag_block_start.y;
            if (dx * dx + dy * dy >= 64.0f) st.drag_block_active = true;
        }
        if (title_hov || (st.drag_block == i && st.drag_block_active))
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        show_tip(stage_help_text(*this, slot.type));

        // Title text
        const char* tname = kc::fx_type_name(slot.type);
        {
            FontScope fs(true, 0.96f);
            const ImVec2 tsz = ImGui::CalcTextSize(tname);
            dl->AddText(ImVec2(title_pos.x + 0.5f * std::max(0.0f, title_w - tsz.x),
                               bb.Min.y + 0.5f * (block_header_h - tsz.y)),
                        with_alpha(col::kText, alpha), tname);
        }

        // Subtitle (Reverb shows reverb_name() underneath)
        if (slot.type == kc::kFxResponse) {
            std::string rname = reverb_label(*this);
            const ImVec2 rsz = ImGui::CalcTextSize(rname.c_str());
            dl->AddText(ImVec2(bb.Min.x + 0.5f * (block_w - rsz.x), bb.Min.y + block_header_h + 1.0f),
                        with_alpha(accent, alpha), rname.c_str());
        }

        // Main knobs (up to 3)
        std::vector<KnobSpec> ks = main_knobs_for_slot(slot);
        const int nk = static_cast<int>(ks.size());
        const float knob_y = bb.Min.y + block_header_h + block_sub_h + 2.0f;
        const float total_kw = nk * knob_cell_w;
        const float kx0 = bb.Min.x + 0.5f * (block_w - total_kw);
        const kc::FxParamInfo* pinfo = kc::fx_params(slot.type);
        const int pcnt = kc::fx_param_count(slot.type);

        for (int k = 0; k < nk; ++k) {
            const KnobSpec& spec = ks[k];
            const ImVec2 kp(kx0 + k * knob_cell_w, knob_y);
            std::snprintf(id_buf, sizeof id_buf, "##knob%d_%d", i, spec.param);

            float norm = 0.0f;
            float def_norm = NAN;
            std::string vtext;
            if (spec.is_mix) {
                norm = slot.mix;
                def_norm = (slot.type == kc::kFxMotion) ? 0.5f : 1.0f;
                char vbuf[32];
                std::snprintf(vbuf, sizeof vbuf, "%.0f%%", std::clamp(norm, 0.0f, 1.0f) * 100.0f);
                vtext = vbuf;
            } else if (pinfo && spec.param >= 0 && spec.param < pcnt) {
                norm = slot.p[spec.param];
                def_norm = kc::fx_to_norm(pinfo[spec.param], pinfo[spec.param].def);
                if (!spec.override_value.empty()) {
                    vtext = spec.override_value;
                } else {
                    const float plain = kc::fx_to_plain(pinfo[spec.param], norm);
                    vtext = format_param_value(pinfo[spec.param], plain);
                }
            }

            const ImVec2 pred_center(kp.x + 0.5f * knob_cell_w, kp.y + font_h + 2.0f + knob_r);
            const ImVec2 plug_pos(pred_center.x + knob_r + 5.0f, pred_center.y + knob_r - 3.0f);
            submit_knob_plug(i, spec.param, plug_pos);

            ImVec2 kc_pt;
            bool k_hov = false;
            const char* ktip = param_help_text(*this, slot.type, spec.param);
            if (board_knob(id_buf, spec.name, vtext.c_str(), &norm, def_norm, knob_r,
                           spec.warn ? col::kWarn : accent, !on, ktip, kp, knob_cell_w, kc_pt, k_hov, child_clip)) {
                if (spec.is_mix) slot.mix = norm;
                else if (pinfo && spec.param >= 0 && spec.param < pcnt) slot.p[spec.param] = norm;
            }

            KnobGeom g;
            g.slot = i;
            g.param = spec.param;
            g.center = kc_pt;
            g.radius = knob_r;
            g.bb = ImRect(kp, ImVec2(kp.x + knob_cell_w, kp.y + knob_cell_h));
            g.plug_pos = plug_pos;
            g.base_norm = norm;
            g.hovered = k_hov;
            knob_geoms.push_back(g);
        }

        block_hovered[i] = bb.Contains(io.MousePos) && child_clip.Contains(io.MousePos);
    }

    if (remove_idx >= 0) {
        fx_remove_stage(s, remove_idx);
        if (sel_ == remove_idx) sel_ = s.n > 0 ? std::min(remove_idx, s.n - 1) : -1;
        else if (sel_ > remove_idx && sel_ < kc::kFxSlots) --sel_;
    }

    // Reorder drag insertion mark & release handling.
    if (st.drag_block >= 0 && st.drag_block < n && st.drag_block_active) {
        // Pick row closest to mouse.y
        int best_row = 0;
        float best_dy = 1e9f;
        for (int i = 0; i < n; ++i) {
            const float cy = blayout[i].pos.y + block_h * 0.5f;
            const float d = std::fabs(io.MousePos.y - cy);
            if (d < best_dy) {
                best_dy = d;
                best_row = blayout[i].row;
            }
        }
        int r_first = -1, r_last = -1;
        for (int i = 0; i < n; ++i) {
            if (blayout[i].row == best_row) {
                if (r_first < 0) r_first = i;
                r_last = i;
            }
        }
        int ins = r_first;
        float mark_x = blayout[r_first].pos.x - block_gap_x * 0.5f;
        for (int i = r_first; i <= r_last; ++i) {
            const float cx = blayout[i].pos.x + block_w * 0.5f;
            if (io.MousePos.x >= cx) {
                ins = i + 1;
                mark_x = blayout[i].pos.x + block_w + block_gap_x * 0.5f;
            }
        }
        st.drag_insert_pos = ins;
        const float mark_y = blayout[r_first].pos.y;
        dl->AddLine(ImVec2(mark_x, mark_y - 4.0f), ImVec2(mark_x, mark_y + block_h + 4.0f), col::kAccent, 4.0f);
        dl->AddCircleFilled(ImVec2(mark_x, mark_y - 4.0f), 4.5f, col::kAccent, 12);
        dl->AddCircleFilled(ImVec2(mark_x, mark_y + block_h + 4.0f), 4.5f, col::kAccent, 12);
    }
    if (st.drag_block >= 0 && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        if (st.drag_block_active && st.drag_insert_pos >= 0 && st.drag_block < n) {
            const int from = st.drag_block;
            const int to = (st.drag_insert_pos > from) ? (st.drag_insert_pos - 1) : st.drag_insert_pos;
            if (to >= 0 && to < n && to != from) {
                fx_move_stage(s, from, to);
                sel_ = to;
            }
        }
        st.drag_block = -1;
        st.drag_block_active = false;
        st.drag_insert_pos = -1;
    }

    // ---------------------------------------------------------------- '+' add block
    {
        ImGui::SetCursorScreenPos(add_pos);
        if (rack_invisible_button("##add", ImVec2(add_w, add_h))) {
            st.open_add_menu = true;
        }
        const bool hov = ImGui::IsItemHovered();
        const ImRect abb(add_pos, ImVec2(add_pos.x + add_w, add_pos.y + add_h));
        dl->AddRectFilled(abb.Min, abb.Max, hov ? IM_COL32(42, 48, 58, 255) : IM_COL32(28, 32, 38, 220), 8.0f);
        dl->AddRect(abb.Min, abb.Max, hov ? col::kAccent : IM_COL32(255, 255, 255, 40), 8.0f, 0, hov ? 1.8f : 1.2f);
        const ImVec2 ac = abb.GetCenter();
        const ImU32 pc = hov ? col::kAccent : col::kDim;
        dl->AddLine(ImVec2(ac.x - 10.0f, ac.y), ImVec2(ac.x + 10.0f, ac.y), pc, 2.6f);
        dl->AddLine(ImVec2(ac.x, ac.y - 10.0f), ImVec2(ac.x, ac.y + 10.0f), pc, 2.6f);
        show_tip("Add another pedal to the end of the board.");

        if (st.open_add_menu) {
            ImGui::OpenPopup("##add_menu");
            st.open_add_menu = false;
        }
        if (ImGui::BeginPopup("##add_menu")) {
            static const int kBasic[] = {kc::kFxResponse, kc::kFxShaper, kc::kFxMotion, kc::kFxFilter, kc::kFxEcho,
                                         kc::kFxTalkbox};
            static const int kMore[] = {kc::kFxSpectral, kc::kFxMorph, kc::kFxHarmonic, kc::kFxKernel};
            for (int t : kBasic) add_menu_entry(s, t, sel_, *this);
            ImGui::Separator();
            if (advanced) {
                for (int t : kMore) add_menu_entry(s, t, sel_, *this);
            } else if (ImGui::BeginMenu("More...")) {
                for (int t : kMore) add_menu_entry(s, t, sel_, *this);
                ImGui::EndMenu();
            }
            ImGui::EndPopup();
        }
    }

    // ---------------------------------------------------------------- Input / Output / Loop jacks
    auto draw_labeled_jack = [&](const char* id, ImVec2 c, const char* label, ImU32 accent, bool plugged,
                                 const char* tooltip, bool interactive, bool& out_hov, bool& out_dbl) {
        out_hov = false;
        out_dbl = false;
        const ImVec2 sz(44.0f, 36.0f);
        const ImVec2 jp(c.x - sz.x * 0.5f, c.y - 11.0f);
        if (interactive) {
            ImGui::SetCursorScreenPos(jp);
            rack_invisible_button(id, sz);
            out_hov = ImGui::IsItemHovered();
            out_dbl = out_hov && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
            show_tip(tooltip);
        }
        draw_jack_socket(dl, c, accent, plugged, out_hov);
        const ImVec2 lsz = ImGui::CalcTextSize(label);
        dl->AddText(ImVec2(c.x - lsz.x * 0.5f, c.y + 11.0f), with_alpha(col::kDim, out_hov ? 1.0f : 0.9f), label);
    };

    bool dummy_hov = false, dummy_dbl = false;
    draw_labeled_jack("##in_jack", in_jack_c, "Input", col::kGood, true,
                      "Your guitar signal enters here.", false, dummy_hov, dummy_dbl);
    draw_labeled_jack("##out_jack", out_jack_c, "Output", col::kGood, true,
                      "The finished sound leaves here.", false, dummy_hov, dummy_dbl);

    bool loopin_hov = false, loopin_dbl = false;
    draw_labeled_jack("##loopin", loopin_c, "Loop in", pedal_color(kc::kFxFeedback), s.feedback.on,
                      "Where the feedback cable returns. Drag to or from Loop out to connect or unplug.",
                      true, loopin_hov, loopin_dbl);
    const bool loopin_act = ImGui::IsItemActive();
    if (ImGui::IsItemActivated()) {
        st.drag_fb = 2;
        st.drag_fb_start = io.MousePos;
        st.drag_fb_moved = false;
    }

    bool loopout_hov = false, loopout_dbl = false;
    draw_labeled_jack("##loopout", loopout_c, "Loop out", pedal_color(kc::kFxFeedback), s.feedback.on,
                      "Sends the output back to the input. Drag to Loop in or double-click to switch on or off.",
                      true, loopout_hov, loopout_dbl);
    const bool loopout_act = ImGui::IsItemActive();
    if (ImGui::IsItemActivated()) {
        st.drag_fb = 1;
        st.drag_fb_start = io.MousePos;
        st.drag_fb_moved = false;
    }
    if (loopout_dbl) {
        s.feedback.on = !s.feedback.on;
        st.drag_fb = 0;
    }

    if (st.drag_fb != 0 && (loopout_act || loopin_act)) {
        const float dx = io.MousePos.x - st.drag_fb_start.x;
        const float dy = io.MousePos.y - st.drag_fb_start.y;
        if (dx * dx + dy * dy >= 144.0f) st.drag_fb_moved = true;
    }
    if (st.drag_fb != 0 && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        if (st.drag_fb_moved) {
            const float d_in = std::hypot(io.MousePos.x - loopin_c.x, io.MousePos.y - loopin_c.y);
            const float d_out = std::hypot(io.MousePos.x - loopout_c.x, io.MousePos.y - loopout_c.y);
            if (st.drag_fb == 1 && d_in < 36.0f) {
                s.feedback.on = true;
            } else if (st.drag_fb == 2 && d_out < 36.0f) {
                s.feedback.on = true;
            } else if (st.drag_fb == 2 && s.feedback.on && d_in > 36.0f) {
                // Pulled plug off Loop in.
                s.feedback.on = false;
            }
        }
        st.drag_fb = 0;
        st.drag_fb_moved = false;
    }

    // ---------------------------------------------------------------- feedback loop cable & block
    const bool fb_howl = s.feedback.on && kc::fx_params(kc::kFxFeedback) != nullptr &&
                         fx_get(s.feedback, 0) > 1.0f;
    if (s.feedback.on) {
        const ImU32 fb_col = fb_howl ? col::kWarn : pedal_color(kc::kFxFeedback);
        const ImVec2 fb_l(fb_block_pos.x, fb_block_pos.y + fb_block_h * 0.5f);
        const ImVec2 fb_r(fb_block_pos.x + fb_block_w, fb_block_pos.y + fb_block_h * 0.5f);

        // Path: Loop out -> down -> left -> Feedback right port; Feedback left port -> left -> up -> Loop in.
        const float rail_r_x = loopout_c.x;
        const float rail_l_x = loopin_c.x;
        auto seg = [&](ImVec2 a, ImVec2 b) {
            dl->AddLine(a, b, IM_COL32(16, 18, 22, 255), 6.2f);
            dl->AddLine(a, b, fb_col, 3.6f);
        };
        seg(loopout_c, ImVec2(rail_r_x, fb_cable_y));
        seg(ImVec2(rail_r_x, fb_cable_y), fb_r);
        seg(fb_l, ImVec2(rail_l_x, fb_cable_y));
        seg(ImVec2(rail_l_x, fb_cable_y), loopin_c);
        draw_plug_cap(dl, loopout_c, fb_col, 5.2f);
        draw_plug_cap(dl, loopin_c, fb_col, 5.2f);

        // Feedback block enclosure.
        const ImRect fbb(fb_block_pos, ImVec2(fb_block_pos.x + fb_block_w, fb_block_pos.y + fb_block_h));
        fb_hovered = fbb.Contains(io.MousePos) && child_clip.Contains(io.MousePos);
        const bool fb_sel = (sel_ == kFbSlot);
        dl->AddRectFilled(ImVec2(fbb.Min.x + 2.0f, fbb.Min.y + 4.0f),
                          ImVec2(fbb.Max.x + 2.0f, fbb.Max.y + 4.0f), IM_COL32(0, 0, 0, 100), 8.0f);
        dl->AddRectFilled(fbb.Min, fbb.Max, IM_COL32(36, 35, 32, 255), 8.0f);
        dl->AddRectFilled(fbb.Min, ImVec2(fbb.Max.x, fbb.Min.y + block_header_h),
                          with_alpha(fb_col, 0.24f), 8.0f, ImDrawFlags_RoundCornersTop);
        dl->AddRect(fbb.Min, fbb.Max, fb_sel ? col::kAccent : with_alpha(fb_col, 0.7f), 8.0f, 0, fb_sel ? 2.4f : 1.4f);

        // Feedback unplug button 'x'
        const ImVec2 fx_pos(fbb.Max.x - 21.0f, fbb.Min.y + 2.0f);
        ImGui::SetCursorScreenPos(fx_pos);
        if (rack_invisible_button("##fbx", ImVec2(18.0f, 18.0f))) {
            s.feedback.on = false;
        }
        const bool fx_hov = ImGui::IsItemHovered();
        show_tip("Unplug the feedback loop.");
        const ImVec2 fxc(fx_pos.x + 9.0f, fx_pos.y + 9.0f);
        dl->AddLine(ImVec2(fxc.x - 3.5f, fxc.y - 3.5f), ImVec2(fxc.x + 3.5f, fxc.y + 3.5f),
                    fx_hov ? col::kHot : col::kDim, 1.6f);
        dl->AddLine(ImVec2(fxc.x - 3.5f, fxc.y + 3.5f), ImVec2(fxc.x + 3.5f, fxc.y - 3.5f),
                    fx_hov ? col::kHot : col::kDim, 1.6f);

        // Feedback title handle
        const ImVec2 ft_pos(fbb.Min.x + 8.0f, fbb.Min.y + 1.0f);
        const float ft_w = fb_block_w - 32.0f;
        ImGui::SetCursorScreenPos(ft_pos);
        if (rack_invisible_button("##title8", ImVec2(ft_w, block_header_h - 2.0f))) {
            sel_ = kFbSlot;
        }
        show_tip(stage_help_text(*this, kc::kFxFeedback));
        {
            FontScope fs(true, 0.96f);
            const char* fname = kc::fx_type_name(kc::kFxFeedback);
            const ImVec2 fsz = ImGui::CalcTextSize(fname);
            dl->AddText(ImVec2(ft_pos.x + 0.5f * std::max(0.0f, ft_w - fsz.x),
                               fbb.Min.y + 0.5f * (block_header_h - fsz.y)),
                        col::kText, fname);
        }

        // Feedback knobs (Amount, Delay)
        std::vector<KnobSpec> fks = main_knobs_for_slot(s.feedback);
        const kc::FxParamInfo* fp = kc::fx_params(kc::kFxFeedback);
        const int fpc = kc::fx_param_count(kc::kFxFeedback);
        const float fkx0 = fbb.Min.x + 0.5f * (fb_block_w - fks.size() * knob_cell_w);
        const float fky = fbb.Min.y + block_header_h + 4.0f;
        for (int k = 0; k < static_cast<int>(fks.size()); ++k) {
            const KnobSpec& spec = fks[k];
            char id_buf[32];
            std::snprintf(id_buf, sizeof id_buf, "##knob8_%d", spec.param);
            float norm = s.feedback.p[spec.param];
            float def_norm = (fp && spec.param < fpc) ? kc::fx_to_norm(fp[spec.param], fp[spec.param].def) : NAN;
            std::string vtext = (fp && spec.param < fpc)
                                    ? format_param_value(fp[spec.param], kc::fx_to_plain(fp[spec.param], norm))
                                    : "";
            ImVec2 kp(fkx0 + k * knob_cell_w, fky);
            const ImVec2 pred_center(kp.x + 0.5f * knob_cell_w, kp.y + font_h + 2.0f + knob_r);
            const ImVec2 plug_pos(pred_center.x + knob_r + 5.0f, pred_center.y + knob_r - 3.0f);
            submit_knob_plug(kFbSlot, spec.param, plug_pos);
            ImVec2 kc_pt;
            bool k_hov = false;
            if (board_knob(id_buf, spec.name, vtext.c_str(), &norm, def_norm, knob_r,
                           spec.warn ? col::kWarn : fb_col, false,
                           param_help_text(*this, kc::kFxFeedback, spec.param),
                           kp, knob_cell_w, kc_pt, k_hov, child_clip)) {
                s.feedback.p[spec.param] = norm;
            }
            KnobGeom g;
            g.slot = kFbSlot;
            g.param = spec.param;
            g.center = kc_pt;
            g.radius = knob_r;
            g.bb = ImRect(kp, ImVec2(kp.x + knob_cell_w, kp.y + knob_cell_h));
            g.plug_pos = plug_pos;
            g.base_norm = norm;
            g.hovered = k_hov;
            knob_geoms.push_back(g);
        }

        // Howl warning text (emitted via ImGui so tests / clipboard log see it)
        if (fb_howl) {
            const char* wtext = "will howl";
            const ImVec2 wsz = ImGui::CalcTextSize(wtext);
            emit_text(ImVec2(fbb.Min.x + 0.5f * (fb_block_w - wsz.x), fbb.Max.y - font_h - 3.0f),
                      col::kWarn, wtext);
        }
    }

    // Live feedback cable while dragging
    if (st.drag_fb != 0 && st.drag_fb_moved) {
        const ImVec2 anchor = (st.drag_fb == 1) ? loopout_c : loopin_c;
        draw_audio_cable(dl, anchor, io.MousePos, pedal_color(kc::kFxFeedback), 3.6f, 24.0f);
        draw_plug_cap(dl, io.MousePos, pedal_color(kc::kFxFeedback), 5.0f);
    }

    // ---------------------------------------------------------------- modulation sources row
    dl->AddLine(ImVec2(origin.x + pad, mod_top_y - 12.0f),
                ImVec2(origin.x + board_w - pad, mod_top_y - 12.0f),
                IM_COL32(255, 255, 255, 22), 1.0f);

    for (int src = 1; src < kc::kModSources; ++src) {
        const int idx = src - 1;
        const int row = idx / mod_per_row;
        const int col_i = idx % mod_per_row;
        const ImVec2 mp(origin.x + pad + col_i * (mod_w + mod_gap_x),
                        mod_top_y + row * (mod_h + mod_gap_y));
        const ImRect mbb(mp, ImVec2(mp.x + mod_w, mp.y + mod_h));
        const ImU32 scol = mod_source_color(src);
        const bool msel = (sel_ == -2 - src);

        dl->AddRectFilled(mbb.Min, mbb.Max, IM_COL32(30, 34, 42, 255), 6.0f);
        dl->AddRect(mbb.Min, mbb.Max, msel ? scol : with_alpha(scol, 0.35f), 6.0f, 0, msel ? 2.0f : 1.0f);

        // Source body (click to select)
        char id_buf[32];
        std::snprintf(id_buf, sizeof id_buf, "##mod%d", src);
        ImGui::SetCursorScreenPos(mbb.Min);
        if (rack_invisible_button(id_buf, ImVec2(mod_w, 22.0f))) {
            sel_ = -2 - src;
        }
        show_tip(mod_source_tip(src));
        const char* sname = mod_source_name(src);
        {
            FontScope fs(true, 0.88f);
            const ImVec2 ssz = ImGui::CalcTextSize(sname);
            dl->AddText(ImVec2(mbb.Min.x + 6.0f, mbb.Min.y + 0.5f * (22.0f - ssz.y)), col::kText, sname);
        }

        // Level lamp
        const float mv = source_meter_value(*this, s, src);
        const float glow = std::clamp(std::fabs(mv), 0.0f, 1.0f);
        const ImVec2 mlamp(mbb.Max.x - 12.0f, mbb.Min.y + 11.0f);
        if (glow > 0.05f) dl->AddCircleFilled(mlamp, 6.0f, with_alpha(scol, glow * 0.4f), 14);
        dl->AddCircleFilled(mlamp, 3.8f, with_alpha(scol, 0.22f + glow * 0.78f), 14);

        // Jack (drag to any knob)
        const ImVec2 jack_c(mbb.Min.x + 20.0f, mbb.Min.y + 52.0f);
        src_jack_pos[src] = jack_c;
        std::snprintf(id_buf, sizeof id_buf, "##src%d", src);
        ImGui::SetCursorScreenPos(ImVec2(jack_c.x - 14.0f, jack_c.y - 14.0f));
        rack_invisible_button(id_buf, ImVec2(28.0f, 28.0f));
        const bool jhov = ImGui::IsItemHovered();
        const bool jact = ImGui::IsItemActive();
        if (ImGui::IsItemActivated()) {
            st.drag_mod_src = src;
        }
        show_tip("Drag from this jack to any knob to modulate it.");
        bool src_used = false;
        for (const kc::FxMod& m : s.mod)
            if (m.src == src && mod_link_valid(s, n, m)) { src_used = true; break; }
        draw_jack_socket(dl, jack_c, scol, src_used, jhov || jact, 7.5f);

        // Knob for LFOs (rate, log) and Macros (0..1)
        if (src == kc::kModLfo1 || src == kc::kModLfo2) {
            kc::FxLfo& lfo = s.lfo[src - kc::kModLfo1];
            constexpr float kMinHz = 0.01f, kMaxHz = 20.0f;
            const float lo_log = std::log(kMinHz), hi_log = std::log(kMaxHz);
            float norm = std::clamp((std::log(std::clamp(lfo.rate_hz, kMinHz, kMaxHz)) - lo_log) / (hi_log - lo_log),
                                    0.0f, 1.0f);
            const float def_norm = (std::log(0.5f) - lo_log) / (hi_log - lo_log);
            char vbuf[32];
            if (lfo.rate_hz >= 10.0f) std::snprintf(vbuf, sizeof vbuf, "%.1f", lfo.rate_hz);
            else std::snprintf(vbuf, sizeof vbuf, "%.2f", lfo.rate_hz);
            std::snprintf(id_buf, sizeof id_buf, "##srcknob%d", src);
            ImVec2 kc_pt;
            bool khov = false;
            if (board_knob(id_buf, "Rate", vbuf, &norm, def_norm, 12.0f, scol, false,
                           "Speed of this wave in Hz (rounds per second).", ImVec2(mbb.Min.x + 35.0f, mbb.Min.y + 24.0f),
                           34.0f, kc_pt, khov, child_clip)) {
                lfo.rate_hz = std::exp(lo_log + norm * (hi_log - lo_log));
            }
            norm = 0.5f + 0.5f * lfo.offset;
            std::snprintf(vbuf, sizeof vbuf, "%+.2f", lfo.offset);
            std::snprintf(id_buf, sizeof id_buf, "##srcoff%d", src);
            if (board_knob(id_buf, "Offset", vbuf, &norm, 0.5f, 12.0f, scol, false,
                           "Shifts the whole wave. 0: it swings both ways around the knob. +1: only upwards. "
                           "-1: only downwards. Double-click: back to 0.",
                           ImVec2(mbb.Min.x + 69.0f, mbb.Min.y + 24.0f), 34.0f, kc_pt, khov, child_clip)) {
                lfo.offset = std::clamp(2.0f * norm - 1.0f, -1.0f, 1.0f);
            }
        } else if (src >= kc::kModMacro1 && src <= kc::kModMacro4) {
            float& macro = s.macro[src - kc::kModMacro1];
            float norm = std::clamp(macro, 0.0f, 1.0f);
            char vbuf[32];
            std::snprintf(vbuf, sizeof vbuf, "%.2f", norm);
            std::snprintf(id_buf, sizeof id_buf, "##srcknob%d", src);
            ImVec2 kc_pt;
            bool khov = false;
            if (board_knob(id_buf, "Value", vbuf, &norm, 0.0f, 12.0f, scol, false,
                           "Turn this knob to move every control wired to it.",
                           ImVec2(mbb.Min.x + 42.0f, mbb.Min.y + 24.0f), 56.0f, kc_pt, khov, child_clip)) {
                macro = norm;
            }
        } else if (src == kc::kModSteps) {
            // The pattern, small; click opens it for drawing.
            const ImVec2 q0(mbb.Min.x + 38.0f, mbb.Min.y + 30.0f);
            const float qw = mod_w - 46.0f, qh = 44.0f;
            ImGui::SetCursorScreenPos(q0);
            if (rack_invisible_button("##steps_mini", ImVec2(qw, qh))) sel_ = -2 - src;
            show_tip("Click to draw the pattern below.");
            const int ns = std::clamp(s.steps.n, 1, kc::kFxSteps);
            const float cw = qw / (float)ns, my = q0.y + 0.5f * qh;
            dl->AddRectFilled(q0, ImVec2(q0.x + qw, q0.y + qh), IM_COL32(18, 20, 24, 255), 3.0f);
            for (int i = 0; i < ns; ++i) {
                const float y = my - 0.5f * qh * s.steps.v[i], x = q0.x + cw * (float)i;
                dl->AddRectFilled(ImVec2(x + 0.5f, std::min(y, my) - 0.5f), ImVec2(x + cw - 0.5f, std::max(y, my) + 0.5f), scol);
            }
        } else {
            dl->AddText(ImVec2(mbb.Min.x + 40.0f, mbb.Min.y + 45.0f), col::kDim, "Level");
        }

        src_hovered[src] = mbb.Contains(io.MousePos) && child_clip.Contains(io.MousePos);
    }

    // ---------------------------------------------------------------- modulation overlays (rings, dots, plugs, cables)
    auto find_knob_geom = [&](int slot, int param) -> const KnobGeom* {
        for (const KnobGeom& g : knob_geoms)
            if (g.slot == slot && g.param == param) return &g;
        return nullptr;
    };

    // Draw cables first (under plug dots).
    int clicked_mod_cable = -1;
    const bool any_popup_open = ImGui::IsPopupOpen("##mod_popup");
    for (int k = 0; k < kMaxMod; ++k) {
        const kc::FxMod& m = s.mod[k];
        if (!mod_link_valid(s, n, m)) continue;
        const KnobGeom* kg = find_knob_geom(m.slot, m.param);
        if (!kg) continue;
        const ImVec2 a = src_jack_pos[m.src];
        const ImVec2 b = kg->plug_pos;
        const ImU32 c = mod_source_color(m.src);
        ImVec2 c1, c2;
        mod_cable_pts(a, b, c1, c2);

        const bool src_active = (sel_ == -2 - m.src) || src_hovered[m.src];
        const bool tgt_active = (sel_ == m.slot) || (m.slot == kFbSlot ? fb_hovered : block_hovered[m.slot]);
        const bool link_active = (st.selected_mod_idx == k) || (any_popup_open && st.popup_mod_idx == k);
        const bool full = src_active || tgt_active || link_active;

        const bool near = full && child_clip.Contains(io.MousePos) &&
                          dist_to_bezier(io.MousePos, a, c1, c2, b) < 7.0f;
        if (full) {
            dl->AddBezierCubic(a, c1, c2, b, IM_COL32(14, 16, 20, 200), near ? 5.2f : 4.2f);
            dl->AddBezierCubic(a, c1, c2, b, with_alpha(c, near ? 1.0f : 0.88f), near ? 3.2f : 2.2f);
            if (near && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsAnyItemHovered()) {
                clicked_mod_cable = k;
            }
        } else {
            dl->AddBezierCubic(a, c1, c2, b, with_alpha(c, 0.22f), 1.2f);
        }
    }

    // Draw modulation range rings, present-value dots, and clickable ##plug<slot>_<param> buttons.
    for (const KnobGeom& g : knob_geoms) {
        const float a0 = 0.75f * IM_PI, a1 = 2.25f * IM_PI;
        int first_link = -1;
        float sum_offset = 0.0f;
        ImU32 dot_col = col::kAccent;
        for (int k = 0; k < kMaxMod; ++k) {
            const kc::FxMod& m = s.mod[k];
            if (!mod_link_valid(s, n, m)) continue;
            if (m.slot != g.slot || m.param != g.param) continue;
            if (first_link < 0) {
                first_link = k;
                dot_col = mod_source_color(m.src);
            }
            const ImU32 mc = mod_source_color(m.src);
            float from, to;
            fx_mod_range(s, m, from, to);
            const float seg_a = a0 + std::min(from, to) * (a1 - a0);
            const float seg_b = a0 + std::max(from, to) * (a1 - a0);
            if (seg_b - seg_a > 1e-3f) {
                dl->PathArcTo(g.center, g.radius + 3.5f, seg_a, seg_b, 28);
                dl->PathStroke(with_alpha(mc, 0.85f), 0, 2.2f);
            }
            sum_offset += m.amount * source_meter_value(*this, s, m.src) + m.offset;
        }
        if (first_link < 0) continue;

        // Present modulated value dot
        const float cur_n = std::clamp(g.base_norm + sum_offset, 0.0f, 1.0f);
        const float cur_a = a0 + cur_n * (a1 - a0);
        const ImVec2 dot(g.center.x + std::cos(cur_a) * (g.radius + 3.5f),
                         g.center.y + std::sin(cur_a) * (g.radius + 3.5f));
        dl->AddCircleFilled(dot, 3.2f, IM_COL32(14, 16, 20, 255), 12);
        dl->AddCircleFilled(dot, 2.2f, dot_col, 12);

        // Redraw plug dot on top of cables so it stays crisp visually
        dl->AddCircleFilled(g.plug_pos, 4.2f, IM_COL32(14, 16, 20, 255), 12);
        dl->AddCircleFilled(g.plug_pos, 3.0f, dot_col, 12);
    }

    if (clicked_mod_cable >= 0) {
        st.open_mod_popup = true;
        st.popup_mod_idx = clicked_mod_cable;
        st.popup_slot = s.mod[clicked_mod_cable].slot;
        st.popup_param = s.mod[clicked_mod_cable].param;
    }

    // Live modulation drag cable and drop handling.
    if (st.drag_mod_src != 0) {
        const ImVec2 a = src_jack_pos[st.drag_mod_src];
        const ImU32 c = mod_source_color(st.drag_mod_src);
        ImVec2 c1, c2;
        mod_cable_pts(a, io.MousePos, c1, c2);
        dl->AddBezierCubic(a, c1, c2, io.MousePos, IM_COL32(14, 16, 20, 220), 4.6f);
        dl->AddBezierCubic(a, c1, c2, io.MousePos, c, 2.6f);
        dl->AddCircleFilled(io.MousePos, 4.5f, c, 14);

        // Highlight knob under cursor while dragging
        for (const KnobGeom& g : knob_geoms) {
            if (g.bb.Contains(io.MousePos) && child_clip.Contains(io.MousePos)) {
                dl->AddCircle(g.center, g.radius + 5.0f, c, 28, 2.2f);
                break;
            }
        }

        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            for (const KnobGeom& g : knob_geoms) {
                if (g.bb.Contains(io.MousePos) && child_clip.Contains(io.MousePos)) {
                    int existing = -1;
                    int free_idx = -1;
                    for (int k = 0; k < kMaxMod; ++k) {
                        if (s.mod[k].src == st.drag_mod_src && s.mod[k].slot == g.slot && s.mod[k].param == g.param) {
                            existing = k;
                            break;
                        }
                        if (free_idx < 0 && s.mod[k].src == kc::kModNone) free_idx = k;
                    }
                    if (existing >= 0) {
                        st.selected_mod_idx = existing;
                        sel_ = g.slot;
                    } else if (free_idx >= 0) {
                        s.mod[free_idx].src = st.drag_mod_src;
                        s.mod[free_idx].slot = g.slot;
                        s.mod[free_idx].param = g.param;
                        s.mod[free_idx].amount = 0.30f;
                        s.mod[free_idx].offset = 0.0f;
                        st.selected_mod_idx = free_idx;
                    } else {
                        message = "All 8 modulation links are in use. Unplug one first.";
                    }
                    break;
                }
            }
            st.drag_mod_src = 0;
        }
    }

    // ---------------------------------------------------------------- modulation link popup
    if (st.open_mod_popup) {
        ImGui::OpenPopup("##mod_popup");
        st.open_mod_popup = false;
    }
    if (ImGui::BeginPopup("##mod_popup")) {
        if (st.popup_mod_idx >= 0 && st.popup_mod_idx < kMaxMod &&
            mod_link_valid(s, n, s.mod[st.popup_mod_idx])) {
            kc::FxMod& m = s.mod[st.popup_mod_idx];
            const std::string tname = knob_target_name(s, m.slot, m.param);
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(mod_source_color(m.src)),
                               "%s -> %s", mod_source_name(m.src), tname.c_str());
            ImGui::Separator();

            // If multiple links drive the same knob, allow picking which one to adjust.
            int matches = 0;
            for (int k = 0; k < kMaxMod; ++k)
                if (mod_link_valid(s, n, s.mod[k]) && s.mod[k].slot == m.slot && s.mod[k].param == m.param)
                    ++matches;
            if (matches > 1) {
                for (int k = 0; k < kMaxMod; ++k) {
                    if (!mod_link_valid(s, n, s.mod[k]) || s.mod[k].slot != m.slot || s.mod[k].param != m.param)
                        continue;
                    if (ImGui::Selectable(mod_source_name(s.mod[k].src), k == st.popup_mod_idx,
                                          ImGuiSelectableFlags_NoAutoClosePopups)) {
                        st.popup_mod_idx = k;
                    }
                }
                ImGui::Separator();
            }

            kc::FxMod& cur = s.mod[st.popup_mod_idx];
            ImGui::SetNextItemWidth(160.0f);
            mod_range_field("From", s, cur, 0);
            ImGui::SetNextItemWidth(160.0f);
            mod_range_field("To", s, cur, 1);
            ImGui::Separator();
            ImGui::SetNextItemWidth(160.0f);
            ImGui::DragFloat("Amount", &cur.amount, 0.002f, -1.0f, 1.0f, "%+.3f", ImGuiSliderFlags_AlwaysClamp);
            show_tip("How far this source moves the knob, as a share of its travel. Negative turns it the other way. "
                     "Ctrl+click to type.");
            ImGui::SetNextItemWidth(160.0f);
            ImGui::DragFloat("Offset", &cur.offset, 0.002f, -1.0f, 1.0f, "%+.3f", ImGuiSliderFlags_AlwaysClamp);
            show_tip("Shifts the range of this cable only, as a share of the knob's travel. Ctrl+click to type.");
            ImGui::SetNextItemWidth(160.0f);
            ImGui::DragFloat("Smooth", &cur.smooth_ms, 1.0f, 0.0f, 2000.0f, "%.0f ms", ImGuiSliderFlags_AlwaysClamp);
            show_tip("Slows this cable's movement down. 0: as it comes.");
            if (ImGui::Button("Unplug")) {
                cur = kc::FxMod();
                if (st.selected_mod_idx == st.popup_mod_idx) st.selected_mod_idx = -1;
                st.popup_mod_idx = -1;
                ImGui::CloseCurrentPopup();
            }
            show_tip("Disconnect this modulation cable.");
        } else {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    // Reserve full scrollable area inside the child window (avoids ImGui cursor bounds assert).
    ImGui::SetCursorScreenPos(origin);
    ImGui::Dummy(ImVec2(board_w, std::max(100.0f, mod_bottom_y - origin.y)));

    ImGui::EndChild();
}

}  // namespace kcui
