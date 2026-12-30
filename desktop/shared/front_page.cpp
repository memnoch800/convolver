// front_page.cpp - the first screen of the reverb plugin.
// Draws with Dear ImGui only (no GL, no OS calls).
#include "front_page.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>

#include "../../core/test_sound.h"
#include "fx_model.h"
#include "presets.h"
#include "style.h"
#include "widgets.h"

namespace kcui {

namespace {

constexpr float kMaxContentW = 1000.0f;
constexpr float kKnobRadius = 34.0f;
constexpr float kMinLengthS = 0.05f;
constexpr float kMaxPredelayMs = 200.0f;
constexpr float kLn1000 = 6.907755279982f;
constexpr std::size_t kMaxCachedPages = 32;

struct PageState {
    // Cached waveform envelope (at most one peak per pixel column).
    const float* last_resp = nullptr;
    int last_n = 0;
    int last_w = 0;
    std::uint64_t last_hash = 0;
    float peak = 1e-9f;
    std::vector<float> env;

    // One undo entry per drag gesture (created before the first change).
    bool undo_length = false;
    bool undo_predelay = false;
    bool undo_tone = false;
    bool undo_handle = false;
};

PageState& page_state(const FrontPage* self) {
    thread_local std::unordered_map<const FrontPage*, PageState> states;
    if (states.size() >= kMaxCachedPages && states.find(self) == states.end()) {
        states.clear();
    }
    return states[self];
}

// Fast content fingerprint from a handful of evenly spaced samples.
std::uint64_t sample_fingerprint(const float* h, int n) {
    if (!h || n <= 0) return 0;
    std::uint64_t acc = 14695981039346656037ULL;
    const int kSamples = std::min(n, 24);
    for (int i = 0; i < kSamples; ++i) {
        const int idx = (kSamples == 1) ? 0 : (int)((long long)i * (n - 1) / (kSamples - 1));
        const float v = h[idx];
        std::uint32_t bits = 0;
        const unsigned char* bp = reinterpret_cast<const unsigned char*>(&v);
        for (int b = 0; b < 4; ++b) bits |= (std::uint32_t)bp[b] << (b * 8);
        acc ^= bits;
        acc *= 1099511628211ULL;
    }
    return acc;
}

const std::vector<float>& cached_envelope(PageState& st, const float* h, int n, int width_px) {
    const int W = std::max(2, width_px);
    const std::uint64_t hash = sample_fingerprint(h, n);
    if (st.last_resp == h && st.last_n == n && st.last_w == W && st.last_hash == hash && (int)st.env.size() == W) {
        return st.env;
    }
    st.last_resp = h;
    st.last_n = n;
    st.last_w = W;
    st.last_hash = hash;
    st.env.assign((std::size_t)W, 0.0f);
    float peak = 1e-9f;
    if (h && n > 0) {
        for (int x = 0; x < W; ++x) {
            const int i0 = (int)((long long)x * n / W);
            int i1 = (int)((long long)(x + 1) * n / W);
            if (i1 <= i0) i1 = std::min(n, i0 + 1);
            float m = 0.0f;
            for (int i = i0; i < i1; ++i) {
                const float a = std::fabs(h[i]);
                if (a > m) m = a;
            }
            st.env[(std::size_t)x] = m;
            if (m > peak) peak = m;
        }
    }
    st.peak = peak;
    return st.env;
}

std::string category_label(const char* raw) {
    const std::string c = raw ? raw : "";
    if (c == "Reverb") return "Reverbs";
    if (c == "Echo") return "Echoes";
    if (c == "Filter") return "Filters";
    if (c == "Special") return "Special";
    return c;
}

struct CategoryGroup {
    std::string raw;
    std::string label;
    std::vector<int> indices;
};

std::vector<CategoryGroup> factory_categories(const std::vector<FactoryPreset>& lib) {
    std::vector<CategoryGroup> groups;
    for (int i = 0; i < (int)lib.size(); ++i) {
        const char* cat = lib[(std::size_t)i].category ? lib[(std::size_t)i].category : "";
        bool found = false;
        for (auto& g : groups) {
            if (g.raw == cat) {
                g.indices.push_back(i);
                found = true;
                break;
            }
        }
        if (!found) {
            groups.push_back({cat, category_label(cat), {i}});
        }
    }
    return groups;
}

// Formats a duration in seconds as "350 ms", "1.2 s", or "full".
void format_length(float seconds, bool is_full, char* buf, std::size_t buf_n) {
    if (is_full || seconds <= 0.0f) {
        std::snprintf(buf, buf_n, "full");
    } else if (seconds < 1.0f) {
        std::snprintf(buf, buf_n, "%.0f ms", seconds * 1000.0f);
    } else {
        std::snprintf(buf, buf_n, "%.1f s", seconds);
    }
}

void format_tone(float tone_pct, char* buf, std::size_t buf_n) {
    const int ti = (int)std::lround(tone_pct);
    if (ti == 0) {
        std::snprintf(buf, buf_n, "neutral");
    } else if (ti < 0) {
        std::snprintf(buf, buf_n, "%d %% dark", -ti);
    } else {
        std::snprintf(buf, buf_n, "%d %% bright", ti);
    }
}

// Formats a ruler tick in "ms" below 1 s and "s" at/above 1 s.
void format_tick(float t, bool use_ms, char* buf, std::size_t buf_n) {
    if (t <= 1e-6f) {
        std::snprintf(buf, buf_n, "0");
    } else if (use_ms) {
        std::snprintf(buf, buf_n, "%.0f ms", t * 1000.0f);
    } else {
        const float rounded = std::round(t);
        if (std::fabs(t - rounded) < 0.01f) {
            std::snprintf(buf, buf_n, "%.0f s", rounded);
        } else {
            const float tenths = std::round(t * 10.0f) * 0.1f;
            if (std::fabs(t - tenths) < 0.005f) {
                std::snprintf(buf, buf_n, "%.1f s", tenths);
            } else {
                std::snprintf(buf, buf_n, "%.2f s", t);
            }
        }
    }
}

// Draws a ruler step in {1, 2, 5} * 10^k so labels do not overlap.
float nice_step(float span_s, float width_px, float min_px) {
    if (span_s <= 0.0f || width_px <= 1.0f) return 1.0f;
    const float raw = span_s * min_px / width_px;
    const float exp10 = std::floor(std::log10(std::max(raw, 1e-4f)));
    const float base = std::pow(10.0f, exp10);
    for (float m : {1.0f, 2.0f, 5.0f, 10.0f}) {
        if (m * base >= raw) return m * base;
    }
    return 10.0f * base;
}

float button_width(const char* label) {
    const char* end = ImGui::FindRenderedTextEnd(label);
    return ImGui::CalcTextSize(label, end).x + ImGui::GetStyle().FramePadding.x * 2.0f;
}

// Draws a knob using widgets.h and replaces its value row with logged ImGui text
// so custom strings ("full", "350 ms", "30 % bright", "neutral") render cleanly
// and remain readable to accessibility / UI automation text logs.
bool knob_with_text(const char* label, float* v, float lo, float hi, const KnobOpt& opt, const char* value_text,
                    bool& out_active, bool& out_hovered, const char* tooltip) {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float lh = ImGui::GetTextLineHeight();
    const char* end = ImGui::FindRenderedTextEnd(label);
    const float label_w = ImGui::CalcTextSize(label, end).x;
    const float w = opt.width > 0.0f ? opt.width : std::max(2.0f * opt.radius + 24.0f, label_w + 8.0f);

    ImGui::BeginGroup();
    const bool changed = knob(label, v, lo, hi, " ", opt);
    out_active = ImGui::IsItemActive();
    out_hovered = ImGui::IsItemHovered();
    if (tooltip && *tooltip) tip("%s", tooltip);

    const float vw = ImGui::CalcTextSize(value_text).x;
    const float val_x = p.x + 0.5f * (w - vw);
    const float val_y = p.y + lh + 4.0f + 2.0f * opt.radius + 2.0f;
    ImVec4 col_v = ImGui::ColorConvertU32ToFloat4(out_active ? opt.accent : col::kText);
    col_v.w *= ImGui::GetStyle().Alpha;
    ImGui::SetCursorScreenPos(ImVec2(val_x, val_y));
    ImGui::PushStyleColor(ImGuiCol_Text, col_v);
    ImGui::TextUnformatted(value_text);
    ImGui::PopStyleColor();
    ImGui::EndGroup();
    return changed;
}

void draw_right_arrow(float width, float height) {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(width, height));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float cy = p.y + 0.5f * height;
    const float x0 = p.x + 2.0f;
    const float x1 = p.x + width - 3.0f;
    const ImU32 c = col::kDim;
    dl->AddLine(ImVec2(x0, cy), ImVec2(x1 - 2.0f, cy), c, 1.4f);
    dl->AddLine(ImVec2(x1 - 4.5f, cy - 3.5f), ImVec2(x1, cy), c, 1.4f);
    dl->AddLine(ImVec2(x1 - 4.5f, cy + 3.5f), ImVec2(x1, cy), c, 1.4f);
}

void draw_section_header(const char* title, float content_w) {
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(0.0f, 0.0f));
    if (ImGui::BeginTable("##front_sec_hdr", 1, ImGuiTableFlags_None, ImVec2(content_w, 0.0f))) {
        ImGui::TableNextColumn();
        section(title);
        ImGui::EndTable();
    }
    ImGui::PopStyleVar();
}

}  // namespace

void FrontPage::draw(CanvasModel& m, const Host& h, std::string& message) {
    PageState& st = page_state(this);
    const ImGuiStyle& style = ImGui::GetStyle();
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    if (avail.x <= 8.0f || avail.y <= 8.0f) return;

    const float fs = h.fs > 1.0f ? h.fs : 48000.0f;
    // Call full_length_s at most once per frame.
    const float full_s = full_length_s(m.cv, m.prm, fs, h.host_bpm);

    const float content_w = std::min(avail.x, kMaxContentW);
    const float start_x = ImGui::GetCursorPosX() + std::max(0.0f, 0.5f * (avail.x - content_w));
    const float fh = ImGui::GetFrameHeight();
    const float lh = ImGui::GetTextLineHeight();
    const float gap_y = std::clamp(avail.y * 0.01f, 3.0f, 12.0f);

    const auto& lib = factory_presets();
    int cur_preset = -1;
    if (m.prm.ir_source == 0 && !m.prm.live_on && m.cv.bg_tag >= 100) {
        const int k = m.cv.bg_tag - 100;
        if (k >= 0 && k < (int)lib.size()) cur_preset = k;
    }

    auto load_preset = [&](int idx) {
        if (idx < 0 || idx >= (int)lib.size()) return;
        if (load_factory_preset(m, idx, fs)) {
            message = std::string("Loaded ") + lib[(std::size_t)idx].name + " (Undo goes back)";
        }
    };

    const bool tight_v = avail.y < 600.0f;
    ImGui::PushID(this);

    // --------------------------------------------------------- 1. Title & presets
    {
        const std::string title = sound_name(m);
        const float arrow_sz = fh;
        const float arrow_gap = std::min(14.0f, style.ItemSpacing.x + 6.0f);

        // Fit title scale cleanly between the two arrow buttons.
        float title_scale = 2.0f;
        float title_w = 0.0f;
        float title_h = 0.0f;
        {
            FontScope f(true, title_scale);
            title_w = ImGui::CalcTextSize(title.c_str()).x;
            title_h = ImGui::GetTextLineHeight();
        }
        const float max_title_w = std::max(60.0f, content_w - 2.0f * (arrow_sz + arrow_gap));
        if (title_w > max_title_w && title_w > 0.0f) {
            title_scale = std::max(1.1f, title_scale * max_title_w / title_w);
            FontScope f(true, title_scale);
            title_w = std::min(max_title_w, ImGui::CalcTextSize(title.c_str()).x);
            title_h = ImGui::GetTextLineHeight();
        }

        const float row_h = std::max(arrow_sz, title_h);
        const float row_w = arrow_sz + arrow_gap + title_w + arrow_gap + arrow_sz;
        const float row_x = start_x + std::max(0.0f, 0.5f * (content_w - row_w));
        const float row_y = ImGui::GetCursorPosY();
        const float next_y = row_y + row_h + (tight_v ? 1.0f : 3.0f);

        ImGui::SetCursorPos(ImVec2(row_x, row_y + 0.5f * (row_h - arrow_sz)));
        if (ImGui::ArrowButton("##prev", ImGuiDir_Left)) {
            if (!lib.empty()) {
                const int idx = (cur_preset >= 0) ? (cur_preset + (int)lib.size() - 1) % (int)lib.size()
                                                  : (int)lib.size() - 1;
                load_preset(idx);
            }
        }
        tip("Load the previous built-in sound.");

        ImGui::SetCursorPos(ImVec2(row_x + arrow_sz + arrow_gap, row_y + 0.5f * (row_h - title_h)));
        {
            FontScope f(true, title_scale);
            ImGui::PushStyleColor(ImGuiCol_Text, col::kText);
            ImGui::TextUnformatted(title.c_str());
            ImGui::PopStyleColor();
        }

        ImGui::SetCursorPos(ImVec2(row_x + arrow_sz + arrow_gap + title_w + arrow_gap, row_y + 0.5f * (row_h - arrow_sz)));
        if (ImGui::ArrowButton("##next", ImGuiDir_Right)) {
            if (!lib.empty()) {
                const int idx = (cur_preset >= 0) ? (cur_preset + 1) % (int)lib.size() : 0;
                load_preset(idx);
            }
        }
        tip("Load the next built-in sound.");

        ImGui::SetCursorPos(ImVec2(start_x, next_y));

        // Built-in preset description under the title.
        if (cur_preset >= 0 && lib[(std::size_t)cur_preset].description && *lib[(std::size_t)cur_preset].description) {
            const char* desc = lib[(std::size_t)cur_preset].description;
            const float dw = ImGui::CalcTextSize(desc).x;
            ImGui::PushStyleColor(ImGuiCol_Text, col::kDim);
            if (dw <= content_w) {
                ImGui::SetCursorPosX(start_x + 0.5f * (content_w - dw));
                ImGui::TextUnformatted(desc);
            } else {
                ImGui::SetCursorPosX(start_x);
                ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + content_w);
                ImGui::TextUnformatted(desc);
                ImGui::PopTextWrapPos();
            }
            ImGui::PopStyleColor();
        }

        ImGui::SetCursorPos(ImVec2(start_x, ImGui::GetCursorPosY() + (tight_v ? 2.0f : gap_y * 0.6f)));

        // Category buttons + "All presets..."
        const auto cats = factory_categories(lib);
        const bool show_all_presets = (bool)h.open_presets;
        const float btn_gap = style.ItemSpacing.x;

        // Measure rows so buttons stay centered and never clip horizontally.
        struct CatBtn {
            std::string label;
            std::string popup_id;
            int cat_idx;  // -1 for "All presets..."
            float w;
        };
        std::vector<CatBtn> btns;
        btns.reserve(cats.size() + 1);
        for (int i = 0; i < (int)cats.size(); ++i) {
            const float w = button_width(cats[(std::size_t)i].label.c_str());
            btns.push_back({cats[(std::size_t)i].label, "##cat_" + std::to_string(i), i, w});
        }
        if (show_all_presets) {
            btns.push_back({"All presets...", "", -1, button_width("All presets...")});
        }

        std::size_t bi = 0;
        while (bi < btns.size()) {
            float rw = 0.0f;
            std::size_t end = bi;
            while (end < btns.size()) {
                const float add = (end == bi ? 0.0f : btn_gap) + btns[end].w;
                if (end > bi && rw + add > content_w) break;
                rw += add;
                ++end;
            }
            float bx = start_x + std::max(0.0f, 0.5f * (content_w - rw));
            const float by = ImGui::GetCursorPosY();
            for (std::size_t k = bi; k < end; ++k) {
                ImGui::SetCursorPos(ImVec2(bx, by));
                const CatBtn& b = btns[k];
                if (b.cat_idx >= 0) {
                    const CategoryGroup& g = cats[(std::size_t)b.cat_idx];
                    if (ImGui::Button(b.label.c_str())) {
                        ImGui::OpenPopup(b.popup_id.c_str());
                    }
                    tip("Choose a built-in sound from %s.", b.label.c_str());
                    if (ImGui::BeginPopup(b.popup_id.c_str())) {
                        for (int pidx : g.indices) {
                            const FactoryPreset& fp = lib[(std::size_t)pidx];
                            if (ImGui::Selectable(fp.name, pidx == cur_preset)) {
                                load_preset(pidx);
                            }
                            if (fp.description && *fp.description) {
                                tip("%s", fp.description);
                            }
                        }
                        ImGui::EndPopup();
                    }
                } else {
                    if (ImGui::Button(b.label.c_str())) {
                        h.open_presets();
                    }
                    tip("Browse, save, load, and share all your presets.");
                }
                bx += b.w + btn_gap;
            }
            bi = end;
        }
    }

    ImGui::SetCursorPos(ImVec2(start_x, ImGui::GetCursorPosY() + gap_y));

    // --------------------------------------------------------- 2. Waveform & ruler
    {
        const float wave_h = std::clamp(avail.y * 0.23f, 90.0f, 220.0f);
        const float wave_w = content_w;
        const float ruler_h = lh + 4.0f;

        ImGui::SetCursorPosX(start_x);
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const ImVec2 q(p.x + wave_w, p.y + wave_h);
        ImDrawList* dl = ImGui::GetWindowDrawList();

        dl->AddRectFilled(p, q, IM_COL32(18, 20, 24, 255), 5.0f);
        dl->AddRect(p, q, IM_COL32(255, 255, 255, 24), 5.0f);

        const bool has_resp = (h.response != nullptr && h.response_n > 0);
        const float resp_s = has_resp ? (float)h.response_n / fs : 0.0f;
        const float span_s = std::max(kMinLengthS, std::max(resp_s, full_s));

        if (!has_resp) {
            const char* msg = "Building the sound...";
            const ImVec2 ts = ImGui::CalcTextSize(msg);
            ImGui::SetCursorScreenPos(ImVec2(p.x + 0.5f * (wave_w - ts.x), p.y + 0.5f * (wave_h - ts.y)));
            ImGui::PushStyleColor(ImGuiCol_Text, col::kDim);
            ImGui::TextUnformatted(msg);
            ImGui::PopStyleColor();
            ImGui::SetCursorScreenPos(ImVec2(p.x, q.y + 2.0f));
            ImGui::Dummy(ImVec2(wave_w, ruler_h));
        } else {
            const int draw_w = std::max(2, (int)std::lround(wave_w * std::clamp(resp_s / span_s, 0.0f, 1.0f)));
            const std::vector<float>& env = cached_envelope(st, h.response, h.response_n, draw_w);
            const float peak = std::max(st.peak, 1e-9f);
            const float mid = p.y + 0.5f * wave_h;
            const float half = 0.5f * wave_h - 4.0f;
            const ImU32 fill = IM_COL32(56, 209, 224, 185);
            const ImU32 fill_live = IM_COL32(255, 160, 64, 185);
            const ImU32 wave_col = m.prm.live_on ? fill_live : fill;

            for (int x = 0; x < (int)env.size() && x < (int)wave_w; ++x) {
                const float a = std::sqrt(env[(std::size_t)x] / peak) * half;
                if (a > 0.25f) {
                    dl->AddLine(ImVec2(p.x + x + 0.5f, mid - a), ImVec2(p.x + x + 0.5f, mid + a), wave_col);
                }
            }
            dl->AddLine(ImVec2(p.x + 1.0f, mid), ImVec2(q.x - 1.0f, mid), IM_COL32(255, 255, 255, 26));

            // Pre-delay marker when above 0.
            if (m.prm.predelay_ms > 0.0f) {
                const float pre_s = m.prm.predelay_ms * 0.001f;
                const float pre_x = p.x + std::clamp(pre_s / span_s, 0.0f, 1.0f) * wave_w;
                dl->AddLine(ImVec2(pre_x, p.y + 2.0f), ImVec2(pre_x, q.y - 2.0f), IM_COL32(255, 160, 64, 210), 1.5f);
                char pre_buf[32];
                std::snprintf(pre_buf, sizeof pre_buf, "%.0f ms", m.prm.predelay_ms);
                const float tw = ImGui::CalcTextSize(pre_buf).x;
                const float tx = (pre_x + tw + 6.0f < q.x) ? pre_x + 4.0f : pre_x - tw - 4.0f;
                dl->AddText(ImVec2(tx, p.y + 4.0f), col::kLive, pre_buf);
            }

            // Length handle position.
            const float cur_len = front_length_s(m.prm);
            const float handle_s = (cur_len <= 0.0f || cur_len >= full_s - 1e-4f || full_s <= kMinLengthS)
                                       ? std::min(full_s, span_s)
                                       : std::clamp(cur_len, kMinLengthS, span_s);
            const float hx = p.x + std::clamp(handle_s / span_s, 0.0f, 1.0f) * wave_w;

            // Dimmed region past the length handle.
            if (hx < q.x - 1.0f) {
                dl->AddRectFilled(ImVec2(hx, p.y + 1.0f), ImVec2(q.x - 1.0f, q.y - 1.0f), IM_COL32(10, 12, 16, 145),
                                  4.0f, ImDrawFlags_RoundCornersRight);
            }

            // Vertical length handle.
            const float hit_w = 14.0f;
            const float hit_x = std::clamp(hx - 0.5f * hit_w, p.x, std::max(p.x, q.x - hit_w));
            ImGui::BeginDisabled(m.prm.live_on);
            ImGui::SetCursorScreenPos(ImVec2(hit_x, p.y));
            ImGui::InvisibleButton("##lengthhandle", ImVec2(hit_w, wave_h));
            const bool h_active = ImGui::IsItemActive();
            const bool h_hover = ImGui::IsItemHovered();
            if (h_active || h_hover) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
            char hbuf[32];
            const bool is_full = (cur_len <= 0.0f || cur_len >= full_s - 1e-4f || full_s <= kMinLengthS);
            format_length(handle_s, is_full, hbuf, sizeof hbuf);
            tip("Length: %s. Drag left or right to shorten or lengthen the tail.", hbuf);

            if (!m.prm.live_on && h_active && ImGui::GetIO().MouseDelta.x != 0.0f) {
                const float frac = std::clamp((ImGui::GetIO().MousePos.x - p.x) / std::max(1.0f, wave_w), 0.0f, 1.0f);
                const float target_s = frac * span_s;
                const bool want_full = (full_s <= kMinLengthS || target_s >= full_s * 0.99f);
                const float clamped_s = want_full ? 0.0f : std::clamp(target_s, kMinLengthS, full_s);
                const bool diff = want_full ? (m.prm.decay_s != 0.0f)
                                            : (std::fabs(front_length_s(m.prm) - clamped_s) > 1e-4f);
                if (diff) {
                    if (!st.undo_handle) {
                        m.push_undo_all();
                        st.undo_handle = true;
                    }
                    set_front_length(m.prm, clamped_s);
                    m.touch();
                }
            }
            if (!h_active) st.undo_handle = false;
            ImGui::EndDisabled();

            const ImU32 hcol = m.prm.live_on ? col::kDim
                               : (h_active || h_hover) ? IM_COL32(120, 235, 248, 255)
                                                       : col::kAccent;
            dl->AddLine(ImVec2(hx, p.y + 1.0f), ImVec2(hx, q.y - 1.0f), hcol, (h_active || h_hover) ? 3.0f : 2.0f);
            dl->AddRectFilled(ImVec2(std::clamp(hx - 4.0f, p.x + 1.0f, q.x - 9.0f), p.y + 2.0f),
                              ImVec2(std::clamp(hx + 4.0f, p.x + 9.0f, q.x - 1.0f), p.y + 14.0f), hcol, 2.0f);

            // Ruler below the waveform: steps 1, 2, or 5 x 10^k, non-overlapping labels.
            const float step_s = nice_step(span_s, wave_w, 64.0f);
            const bool use_ms = (step_s < 1.0f);
            const float ry = q.y + 2.0f;
            float last_label_right = p.x - 100.0f;
            const int max_ticks = (int)(span_s / step_s) + 2;
            for (int ti = 0; ti < max_ticks; ++ti) {
                const float t = ti * step_s;
                if (t > span_s + 1e-4f) break;
                const float tx = p.x + std::clamp(t / span_s, 0.0f, 1.0f) * wave_w;
                dl->AddLine(ImVec2(tx, q.y), ImVec2(tx, q.y + 4.0f), IM_COL32(255, 255, 255, 70));
                char tbuf[32];
                format_tick(t, t < 1.0f && (use_ms || t > 0.0f), tbuf, sizeof tbuf);
                const float tw = ImGui::CalcTextSize(tbuf).x;
                float lx = tx - 0.5f * tw;
                if (ti == 0) lx = p.x;
                if (lx + tw > q.x) lx = q.x - tw;
                if (lx >= last_label_right + 8.0f && lx + tw <= q.x + 1.0f) {
                    dl->AddText(ImVec2(lx, ry + 1.0f), col::kDim, tbuf);
                    last_label_right = lx + tw;
                }
            }

            // Advance cursor below the waveform and ruler.
            ImGui::SetCursorScreenPos(ImVec2(p.x, ry));
            ImGui::Dummy(ImVec2(wave_w, ruler_h));
        }
    }

    ImGui::SetCursorPos(ImVec2(start_x, ImGui::GetCursorPosY() + gap_y));

    // --------------------------------------------------------- 3. Four large knobs
    {
        const bool show_mix = (bool)(h.get_levels && h.set_levels);
        const int n_knobs = show_mix ? 4 : 3;
        const float min_knob_w = std::max(2.0f * kKnobRadius + 24.0f, ImGui::CalcTextSize("100 % bright").x + 12.0f);
        const float max_gap = 48.0f;
        const float min_gap = 6.0f;
        const float knob_w = std::min(min_knob_w, (content_w - (n_knobs - 1) * min_gap) / n_knobs);
        const float total_knobs_w = n_knobs * knob_w;
        const float kgap = std::clamp((content_w - total_knobs_w) / std::max(1, n_knobs - 1), min_gap, max_gap);
        const float row_w = total_knobs_w + (n_knobs - 1) * kgap;
        float kx = start_x + std::max(0.0f, 0.5f * (content_w - row_w));
        const float ky = ImGui::GetCursorPosY();
        const float cell_h = knob_cell_height(kKnobRadius);

        // Mix (0..100 %, default 35 %)
        if (show_mix) {
            float dry = 1.0f, wet = 0.0f;
            h.get_levels(dry, wet);
            float mix_pct = levels_to_mix(dry, wet) * 100.0f;
            KnobOpt opt;
            opt.radius = kKnobRadius;
            opt.def = 35.0f;
            opt.width = knob_w;
            ImGui::SetCursorPos(ImVec2(kx, ky));
            if (knob("Mix", &mix_pct, 0.0f, 100.0f, "%.0f %%", opt)) {
                float nd = 1.0f, nw = 0.0f;
                mix_to_levels(mix_pct * 0.01f, nd, nw);
                h.set_levels(nd, nw);
            }
            tip("How much effect you hear mixed with your dry sound. Double-click for 35 %%.");
            kx += knob_w + kgap;
        }

        // Length, Pre-delay, Tone are disabled when live_on is true.
        ImGui::BeginDisabled(m.prm.live_on);

        // Length (0.05 s .. full, logarithmic; top = full / 0)
        {
            const float hi = std::max(kMinLengthS + 0.001f, full_s);
            const float cur_len = front_length_s(m.prm);
            const bool is_full = (cur_len <= 0.0f || cur_len >= full_s - 1e-4f || full_s <= kMinLengthS);
            float len_val = is_full ? hi : std::clamp(cur_len, kMinLengthS, hi);
            char len_buf[32];
            format_length(len_val, is_full, len_buf, sizeof len_buf);

            KnobOpt opt;
            opt.radius = kKnobRadius;
            opt.log = true;
            opt.def = hi;
            opt.width = knob_w;
            if (m.prm.live_on) opt.accent = col::kLive;

            bool active = false, hovered = false;
            ImGui::SetCursorPos(ImVec2(kx, ky));
            const bool ch = knob_with_text("Length", &len_val, kMinLengthS, hi, opt, len_buf, active, hovered,
                                           "How long the sound lasts. Turn all the way up for full length. "
                                           "Double-click for full.");
            if (!m.prm.live_on && ch) {
                const bool want_full = (full_s <= kMinLengthS || len_val >= hi * 0.995f);
                const bool diff = want_full ? (m.prm.decay_s != 0.0f)
                                            : (std::fabs(front_length_s(m.prm) - len_val) > 1e-4f);
                if (diff) {
                    if (!st.undo_length) {
                        m.push_undo_all();
                        if (active) st.undo_length = true;
                    }
                    set_front_length(m.prm, want_full ? 0.0f : len_val);
                    m.touch();
                }
            }
            if (!active) st.undo_length = false;
            kx += knob_w + kgap;
        }

        // Pre-delay (0..200 ms, default 0)
        {
            float pre = std::clamp(m.prm.predelay_ms, 0.0f, kMaxPredelayMs);
            KnobOpt opt;
            opt.radius = kKnobRadius;
            opt.def = 0.0f;
            opt.width = knob_w;
            if (m.prm.live_on) opt.accent = col::kLive;

            ImGui::SetCursorPos(ImVec2(kx, ky));
            const bool ch = knob("Pre-delay", &pre, 0.0f, kMaxPredelayMs, "%.0f ms", opt);
            const bool active = ImGui::IsItemActive();
            tip("Wait before the reverb begins, so your note stays clear. Double-click for 0 ms.");
            if (!m.prm.live_on && ch && pre != m.prm.predelay_ms) {
                if (!st.undo_predelay) {
                    m.push_undo_all();
                    if (active) st.undo_predelay = true;
                }
                m.prm.predelay_ms = pre;
                m.touch();
            }
            if (!active) st.undo_predelay = false;
            kx += knob_w + kgap;
        }

        // Tone (-100..100, default 0, dark / neutral / bright)
        {
            float tone_pct = std::clamp(m.prm.tone, -1.0f, 1.0f) * 100.0f;
            char tone_buf[32];
            format_tone(tone_pct, tone_buf, sizeof tone_buf);

            KnobOpt opt;
            opt.radius = kKnobRadius;
            opt.def = 0.0f;
            opt.bipolar = true;
            opt.width = knob_w;
            if (m.prm.live_on) opt.accent = col::kLive;

            bool active = false, hovered = false;
            ImGui::SetCursorPos(ImVec2(kx, ky));
            const bool ch = knob_with_text("Tone", &tone_pct, -100.0f, 100.0f, opt, tone_buf, active, hovered,
                                           "Make the effect darker or brighter. Double-click for neutral.");
            if (!m.prm.live_on && ch) {
                const float new_tone = (std::fabs(tone_pct) < 0.01f) ? 0.0f : std::clamp(tone_pct * 0.01f, -1.0f, 1.0f);
                if (new_tone != m.prm.tone) {
                    if (!st.undo_tone) {
                        m.push_undo_all();
                        if (active) st.undo_tone = true;
                    }
                    m.prm.tone = new_tone;
                    m.touch();
                }
            }
            if (!active) st.undo_tone = false;
        }

        ImGui::EndDisabled();

        ImGui::SetCursorPos(ImVec2(start_x, ky + cell_h));

        if (m.prm.live_on) {
            const char* live_msg = "These follow the live sound.";
            const float lw = ImGui::CalcTextSize(live_msg).x;
            ImGui::SetCursorPosX(start_x + std::max(0.0f, 0.5f * (content_w - lw)));
            ImGui::PushStyleColor(ImGuiCol_Text, col::kLive);
            ImGui::TextUnformatted(live_msg);
            ImGui::PopStyleColor();
        }
    }

    // --------------------------------------------------------- 4. HEAR IT & audio problem
    const bool show_test = (bool)(h.get_test && h.set_test);
    const bool show_audio = !h.audio_problem.empty();
    if (show_test || show_audio) {
        ImGui::SetCursorPos(ImVec2(start_x, ImGui::GetCursorPosY() + gap_y));
        draw_section_header("HEAR IT", content_w);

        if (show_test) {
            const int playing = h.get_test();
            const char* hint_txt = "Plays a test sound through the effect.";
            const float gw = button_width("Guitar");
            const float dw = button_width("Drums");
            const float hw = ImGui::CalcTextSize(hint_txt).x;
            const float gap = style.ItemSpacing.x;
            const float base_y = ImGui::GetCursorPosY();

            ImGui::SetCursorPos(ImVec2(start_x, base_y));
            bool g_on = (playing == kc::TestSound::kGuitar);
            if (toggle_button("Guitar", &g_on)) {
                h.set_test(g_on ? kc::TestSound::kGuitar : kc::TestSound::kOff);
            }
            tip("Play a strummed guitar chord through the effect. Click again to stop.");

            ImGui::SetCursorPos(ImVec2(start_x + gw + gap, base_y));
            bool d_on = (playing == kc::TestSound::kDrums);
            if (toggle_button("Drums", &d_on)) {
                h.set_test(d_on ? kc::TestSound::kDrums : kc::TestSound::kOff);
            }
            tip("Play a drum beat through the effect. Click again to stop.");

            const float hint_x = start_x + gw + gap + dw + gap * 1.5f;
            ImGui::PushStyleColor(ImGuiCol_Text, col::kDim);
            if (hint_x + hw <= start_x + content_w) {
                ImGui::SetCursorPos(ImVec2(hint_x, base_y + 0.5f * (fh - lh)));
                ImGui::TextUnformatted(hint_txt);
                ImGui::SetCursorPos(ImVec2(start_x, base_y + fh + style.ItemSpacing.y));
            } else {
                ImGui::SetCursorPos(ImVec2(start_x, base_y + fh + 2.0f));
                ImGui::PushTextWrapPos(start_x + content_w);
                ImGui::TextUnformatted(hint_txt);
                ImGui::PopTextWrapPos();
            }
            ImGui::PopStyleColor();
        }

        if (show_audio) {
            const float gap = style.ItemSpacing.x;
            const bool has_fix = (bool)h.fix_audio;
            const float fix_w = has_fix ? button_width("Turn on audio") : 0.0f;
            const float msg_w = ImGui::CalcTextSize(h.audio_problem.c_str()).x;
            const float base_y = ImGui::GetCursorPosY();

            if (!has_fix || msg_w + gap + fix_w <= content_w) {
                ImGui::SetCursorPos(ImVec2(start_x, base_y + 0.5f * (fh - lh)));
                ImGui::PushStyleColor(ImGuiCol_Text, col::kWarn);
                ImGui::TextUnformatted(h.audio_problem.c_str());
                ImGui::PopStyleColor();
                if (has_fix) {
                    ImGui::SetCursorPos(ImVec2(start_x + msg_w + gap, base_y));
                    if (ImGui::Button("Turn on audio")) {
                        h.fix_audio();
                    }
                    tip("Turn audio back on so you can hear the effect.");
                }
                ImGui::SetCursorPos(ImVec2(start_x, base_y + fh + style.ItemSpacing.y));
            } else {
                ImGui::SetCursorPos(ImVec2(start_x, base_y));
                ImGui::PushStyleColor(ImGuiCol_Text, col::kWarn);
                ImGui::PushTextWrapPos(start_x + content_w);
                ImGui::TextUnformatted(h.audio_problem.c_str());
                ImGui::PopTextWrapPos();
                ImGui::PopStyleColor();
                ImGui::SetCursorPosX(start_x);
                if (ImGui::Button("Turn on audio")) {
                    h.fix_audio();
                }
                tip("Turn audio back on so you can hear the effect.");
            }
        }
    }

    // --------------------------------------------------------- 5. Signal path
    {
        ImGui::SetCursorPos(ImVec2(start_x, ImGui::GetCursorPosY() + gap_y));
        const auto path = signal_path(m);
        const float arrow_w = 16.0f;
        const float gap = style.ItemSpacing.x;
        const float right = start_x + content_w;
        float cx = start_x;
        float cy = ImGui::GetCursorPosY();

        auto wrap_if_needed = [&](float need_w) {
            if (cx > start_x && cx + need_w > right) {
                cx = start_x;
                cy += fh + 4.0f;
            }
        };

        for (std::size_t k = 0; k < path.size(); ++k) {
            const PathWord& pw = path[k];
            const bool is_btn = (pw.stage >= 0 && (bool)h.open_rack);
            const float item_w = is_btn ? button_width(pw.text.c_str()) : ImGui::CalcTextSize(pw.text.c_str()).x;
            const float need_w = (k > 0 ? arrow_w + 2.0f : 0.0f) + item_w;
            wrap_if_needed(need_w);

            if (k > 0) {
                ImGui::SetCursorPos(ImVec2(cx, cy));
                draw_right_arrow(arrow_w, fh);
                cx += arrow_w + 2.0f;
            }

            if (is_btn) {
                const std::string lbl = pw.text + "##path" + std::to_string(k);
                ImGui::SetCursorPos(ImVec2(cx, cy));
                if (ImGui::Button(lbl.c_str())) {
                    h.open_rack(pw.stage);
                }
                tip("Open %s in the effects rack.", pw.text.c_str());
            } else {
                ImGui::SetCursorPos(ImVec2(cx, cy + 0.5f * (fh - lh)));
                ImGui::PushStyleColor(ImGuiCol_Text, pw.stage < 0 ? col::kDim : col::kText);
                ImGui::TextUnformatted(pw.text.c_str());
                ImGui::PopStyleColor();
            }
            cx += item_w + gap;
        }

        if (h.open_rack) {
            const float add_w = button_width("Add an effect");
            const float lead = (cx > start_x) ? 4.0f : 0.0f;
            if (cx > start_x && cx + lead + add_w > right) {
                cx = start_x;
                cy += fh + 4.0f;
                ImGui::SetCursorPos(ImVec2(cx, cy));
            } else {
                ImGui::SetCursorPos(ImVec2(cx + lead, cy));
            }
            if (ImGui::Button("Add an effect")) {
                h.open_rack(-1);
            }
            tip("Open the effects rack to add distortion, chorus, echo, filters and more.");
        }

        ImGui::SetCursorPos(ImVec2(start_x, cy + fh + style.ItemSpacing.y));
    }

    // --------------------------------------------------------- 6. Bottom row
    {
        ImGui::SetCursorPos(ImVec2(start_x, ImGui::GetCursorPosY() + gap_y));
        const float gap = style.ItemSpacing.x;
        const bool show_edit = (bool)h.edit_sound;
        const float edit_w = show_edit ? button_width("Edit sound") : 0.0f;
        const float a_w = button_width("A");
        const float b_w = button_width("B");
        const float copy_w = button_width("Copy to other");
        const float ab_w = a_w + 4.0f + b_w + gap + copy_w;
        const float by = ImGui::GetCursorPosY();

        if (show_edit) {
            ImGui::SetCursorPos(ImVec2(start_x, by));
            if (ImGui::Button("Edit sound")) {
                h.edit_sound();
            }
            tip("Open the full editor to paint a sound, load a file, or use live input.");
        }

        float ab_x = start_x + std::max(0.0f, 0.5f * (content_w - ab_w));
        float ab_y = by;
        if (show_edit) {
            if (edit_w + gap + ab_w <= content_w) {
                ab_x = start_x + content_w - ab_w;
            } else {
                ab_x = start_x;
                ab_y = by + fh + 4.0f;
            }
        }

        ImGui::SetCursorPos(ImVec2(ab_x, ab_y));
        bool a_on = (ab_.active() == 0);
        if (toggle_button("A", &a_on)) {
            ab_.switch_to(0, m);
        }
        tip("Compare two versions of your sound. Switch to version A without losing version B.");

        ImGui::SetCursorPos(ImVec2(ab_x + a_w + 4.0f, ab_y));
        bool b_on = (ab_.active() == 1);
        if (toggle_button("B", &b_on)) {
            ab_.switch_to(1, m);
        }
        tip("Compare two versions of your sound. Switch to version B without losing version A.");

        ImGui::SetCursorPos(ImVec2(ab_x + a_w + 4.0f + b_w + gap, ab_y));
        if (ImGui::Button("Copy to other")) {
            ab_.copy_to_other(m);
            message = (ab_.active() == 0) ? "Copied A to B" : "Copied B to A";
        }
        tip("Copy the current version over the other one so you can compare a change safely.");

        ImGui::SetCursorPos(ImVec2(start_x, ab_y + fh + style.ItemSpacing.y));
        ImGui::Dummy(ImVec2(0.0f, 0.0f));
    }

    ImGui::PopID();
}

}  // namespace kcui
