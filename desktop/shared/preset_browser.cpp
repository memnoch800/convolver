#include "preset_browser.h"

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include "imgui.h"
#include "style.h"
#include "widgets.h"

namespace fs = std::filesystem;

namespace kcui {

namespace {

constexpr std::size_t kMaxNameBytes = 80;
constexpr std::size_t kMaxDropTextBytes = 4u * 1024u * 1024u;
constexpr int kClipboardRetries = 5;
constexpr int kClipboardRetryMs = 20;

char ascii_lower(char c) {
    const unsigned char u = static_cast<unsigned char>(c);
    return (u >= 'A' && u <= 'Z') ? static_cast<char>(u + 32) : c;
}

bool ascii_iequals(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (ascii_lower(a[i]) != ascii_lower(b[i])) return false;
    return true;
}

bool ascii_iless(const std::string& a, const std::string& b) {
    const std::size_t n = std::min(a.size(), b.size());
    for (std::size_t i = 0; i < n; ++i) {
        const unsigned char ca = static_cast<unsigned char>(ascii_lower(a[i]));
        const unsigned char cb = static_cast<unsigned char>(ascii_lower(b[i]));
        if (ca != cb) return ca < cb;
    }
    return a.size() < b.size();
}

bool contains_ascii_ci(const std::string& haystack, const char* needle_lower) {
    const std::size_t nlen = std::char_traits<char>::length(needle_lower);
    if (nlen == 0) return true;
    if (haystack.size() < nlen) return false;
    for (std::size_t i = 0; i + nlen <= haystack.size(); ++i) {
        bool match = true;
        for (std::size_t k = 0; k < nlen; ++k) {
            if (ascii_lower(haystack[i + k]) != needle_lower[k]) {
                match = false;
                break;
            }
        }
        if (match) return true;
    }
    return false;
}

// Truncate to at most max_bytes without splitting a UTF-8 code point.
std::string utf8_truncate(const std::string& s, std::size_t max_bytes) {
    if (s.size() <= max_bytes) return s;
    std::size_t n = max_bytes;
    while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0u) == 0x80u) --n;
    return s.substr(0, n);
}

bool any_part_selected(const PresetParts& p) {
    return p.canvas || p.settings || p.rack || p.midi;
}

std::string build_loaded_message(const std::string& name, const std::vector<std::string>& warnings) {
    std::string msg = "Loaded \"" + name + "\" (Undo goes back).";
    if (!warnings.empty()) msg += " " + warnings[0];
    return msg;
}

bool is_blank(const std::string& s) {
    for (char c : s) {
        if (!std::isspace(static_cast<unsigned char>(c))) return false;
    }
    return true;
}

int text_resize_cb(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        auto* s = static_cast<std::string*>(data->UserData);
        IM_ASSERT(data->Buf == s->c_str());
        s->resize(static_cast<std::size_t>(data->BufTextLen));
        data->Buf = s->data();
        data->BufSize = static_cast<int>(s->capacity() + 1);
    }
    return 0;
}

float button_width(const char* label) {
    return ImGui::CalcTextSize(label).x + ImGui::GetStyle().FramePadding.x * 2.0f;
}

float checkbox_width(const char* label) {
    return ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x + ImGui::CalcTextSize(label).x;
}

float labeled_field_width(const char* label, float min_label_w = 0.0f) {
    const float lw = std::max(min_label_w, ImGui::CalcTextSize(label).x) + ImGui::GetStyle().ItemInnerSpacing.x;
    return std::max(40.0f, ImGui::GetContentRegionAvail().x - lw - 2.0f);
}

void same_line_if_fits(float row_end_x, float next_w) {
    const float next_x = ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x;
    if (next_x + next_w <= row_end_x) ImGui::SameLine();
}

void text_colored_wrapped(ImU32 color, const std::string& text) {
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(color));
    ImGui::TextWrapped("%s", text.c_str());
    ImGui::PopStyleColor();
}

void copy_to_buf(char* dst, std::size_t dst_size, const std::string& src) {
    if (dst_size == 0) return;
    const std::string t = utf8_truncate(src, dst_size - 1);
    std::copy(t.begin(), t.end(), dst);
    dst[t.size()] = '\0';
}

void register_item_label(const char* label) {
#ifdef IMGUI_ENABLE_TEST_ENGINE
    ImGuiContext& g = *ImGui::GetCurrentContext();
    IMGUI_TEST_ENGINE_ITEM_INFO(g.LastItemData.ID, label, g.LastItemData.StatusFlags);
#else
    (void)label;
#endif
}

}  // namespace

PresetBrowser::PresetBrowser(std::string folder)
    : folder_(folder.empty() ? preset_folder() : std::move(folder)) {}

void PresetBrowser::refresh_list() {
    mine_ = scan_presets(folder_);
    listed_ = true;
    rebuild_categories();
    if (sel_kind_ == Kind::Mine && find_mine_index(sel_name_) < 0) {
        sel_kind_ = Kind::None;
        sel_name_.clear();
    }
}

void PresetBrowser::rebuild_categories() {
    categories_.clear();
    for (const PresetEntry& e : mine_) {
        if (e.meta.category.empty()) continue;
        bool exists = false;
        for (const std::string& c : categories_) {
            if (ascii_iequals(c, e.meta.category)) {
                exists = true;
                break;
            }
        }
        if (!exists) categories_.push_back(e.meta.category);
    }
    std::sort(categories_.begin(), categories_.end(), ascii_iless);

    if (filter_ >= 3) {
        int found = -1;
        for (int i = 0; i < static_cast<int>(categories_.size()); ++i) {
            if (ascii_iequals(categories_[static_cast<std::size_t>(i)], filter_cat_)) {
                found = i;
                break;
            }
        }
        if (found >= 0) {
            filter_ = 3 + found;
            filter_cat_ = categories_[static_cast<std::size_t>(found)];
        } else {
            filter_ = 0;
            filter_cat_.clear();
        }
    } else if (filter_ < 0 || filter_ > 2) {
        filter_ = 0;
        filter_cat_.clear();
    }
}

int PresetBrowser::find_mine_index(const std::string& name) const {
    for (int i = 0; i < static_cast<int>(mine_.size()); ++i) {
        if (ascii_iequals(mine_[static_cast<std::size_t>(i)].meta.name, name)) return i;
    }
    return -1;
}

bool PresetBrowser::entry_visible(const PresetEntry& e) const {
    if (filter_ == 1) return false;  // Library only
    if (filter_ >= 3) {
        const std::size_t ci = static_cast<std::size_t>(filter_ - 3);
        if (ci >= categories_.size() || !ascii_iequals(e.meta.category, categories_[ci])) return false;
    }
    return preset_matches(e.meta, search_);
}

bool PresetBrowser::select_mine(const std::string& name, bool ensure_visible) {
    const int idx = find_mine_index(name);
    if (idx < 0) return false;
    const PresetEntry& e = mine_[static_cast<std::size_t>(idx)];
    sel_kind_ = Kind::Mine;
    sel_factory_ = -1;
    sel_name_ = e.meta.name;
    if (ensure_visible && !entry_visible(e)) {
        search_[0] = '\0';
        filter_ = 0;
        filter_cat_.clear();
    }
    scroll_to_sel_ = true;
    return true;
}

bool PresetBrowser::save_with_free_name(const CanvasModel& model, const PresetMeta& meta, std::string& saved_name,
                                        std::string& err) {
    std::string base = clean_preset_name(meta.name);
    if (base.empty()) base = "Pasted preset";

    for (int n = 1; n <= 9999; ++n) {
        std::string candidate;
        if (n == 1) {
            candidate = base;
        } else {
            const std::string suffix = " " + std::to_string(n);
            const std::size_t max_base = kMaxNameBytes > suffix.size() ? kMaxNameBytes - suffix.size() : 1;
            std::string trimmed = clean_preset_name(utf8_truncate(base, max_base));
            if (trimmed.empty()) trimmed = "Preset";
            candidate = trimmed + suffix;
        }
        PresetMeta try_meta = meta;
        try_meta.name = candidate;
        const SaveResult r = save_preset(model, folder_, try_meta, false, err);
        if (r == SaveResult::Saved) {
            saved_name = candidate;
            return true;
        }
        if (r == SaveResult::Failed) return false;
    }
    err = "Could not find a free file name for the preset.";
    return false;
}

void PresetBrowser::load_selected_factory(CanvasModel& m, std::string& message) {
    const auto& fps = factory_presets();
    if (sel_factory_ < 0 || sel_factory_ >= static_cast<int>(fps.size())) {
        message = "No built-in preset is selected.";
        return;
    }
    const std::string name = fps[static_cast<std::size_t>(sel_factory_)].name;
    if (load_factory_preset(m, sel_factory_, m.fs)) {
        message = build_loaded_message(name, {});
    } else {
        message = "Could not load \"" + name + "\".";
    }
}

void PresetBrowser::load_selected_mine(CanvasModel& m, std::string& message) {
    const int idx = find_mine_index(sel_name_);
    if (idx < 0) {
        message = "Select a preset first.";
        return;
    }
    const PresetEntry& e = mine_[static_cast<std::size_t>(idx)];
    if (!e.ok) {
        message = "Cannot load \"" + e.meta.name + "\": " + e.error;
        return;
    }
    if (!any_part_selected(parts_)) {
        message = "Choose at least one part to load (Canvas, Settings, Rack or MIDI mapping).";
        return;
    }
    ParsedPreset p;
    std::string err;
    if (!read_preset(folder_, e.meta.name, p, err)) {
        message = "Could not load \"" + e.meta.name + "\": " + err;
        return;
    }
    apply_preset(m, p, parts_);
    message = build_loaded_message(e.meta.name, p.warnings);
}

void PresetBrowser::check_text() {
    text_checked_ = true;
    if (text_.empty()) {
        text_ok_ = false;
        text_error_.clear();
        parsed_ = ParsedPreset();
        return;
    }
    ParsedPreset tmp;
    std::string err;
    if (parse_preset_text(text_, tmp, err)) {
        parsed_ = std::move(tmp);
        text_ok_ = true;
        text_error_.clear();
    } else {
        text_ok_ = false;
        text_error_ = err;
        parsed_ = ParsedPreset();
    }
}

void PresetBrowser::set_text(const std::string& text) {
    text_ = text;
    text_replaced_ = true;
    check_text();
}

bool PresetBrowser::drop_file(const std::string& path, std::string& message) {
    const fs::path p = fs::u8path(path);
    const std::string ext = p.extension().u8string();
    const std::string filename = p.filename().u8string();

    if (ascii_iequals(ext, ".kcpreset")) {
        open = true;
        ParsedPreset parsed;
        std::string err;
        if (!read_preset_file(path, parsed, err)) {
            message = "Could not import \"" + filename + "\": " + err;
            return true;
        }
        if (parsed.meta.name.empty()) parsed.meta.name = p.stem().u8string();
        std::string saved_name;
        if (!save_with_free_name(parsed.model, parsed.meta, saved_name, err)) {
            message = "Could not add \"" + filename + "\": " + err;
            return true;
        }
        refresh_list();
        select_mine(saved_name, true);
        message = "Added \"" + sel_name_ + "\" to your presets.";
        return true;
    }

    if (ascii_iequals(ext, ".txt")) {
        std::ifstream f(p, std::ios::binary);
        if (!f) return false;
        std::string content;
        char buf[16384];
        while (content.size() < kMaxDropTextBytes && f) {
            const std::size_t want = std::min(sizeof(buf), kMaxDropTextBytes - content.size());
            f.read(buf, static_cast<std::streamsize>(want));
            const std::streamsize got = f.gcount();
            if (got <= 0) break;
            content.append(buf, static_cast<std::size_t>(got));
        }
        if (!contains_ascii_ci(content, "ksc1:") && !contains_ascii_ci(content, "ksc2:")) return false;

        open = true;
        set_text(content);
        if (text_ok_) {
            message = "Loaded preset text from \"" + filename + "\". Click Load text or Add to my presets.";
        } else {
            message = "Dropped \"" + filename + "\": " + text_error_;
        }
        return true;
    }

    return false;
}

void PresetBrowser::draw_parts_row(bool allow_wrap) {
    const ImGuiStyle& st = ImGui::GetStyle();
    const float row_end_x = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Load:");

    auto part_box = [&](const char* label, bool* val, const char* tooltip) {
        if (allow_wrap) same_line_if_fits(row_end_x, checkbox_width(label));
        else ImGui::SameLine(0.0f, st.ItemSpacing.x);
        ImGui::Checkbox(label, val);
        tip("%s", tooltip);
    };

    part_box("Canvas", &parts_.canvas, "Replace the painted canvas and background image.");
    part_box("Settings", &parts_.settings, "Replace all sound and mapping settings.");
    part_box("Rack", &parts_.rack, "Replace the effects rack.");
    part_box("MIDI mapping", &parts_.midi, "Replace the MIDI controller assignments.");
}

void PresetBrowser::draw_popups(CanvasModel& m, std::string& message) {
    if (open_rename_) {
        ImGui::OpenPopup("Rename preset");
        open_rename_ = false;
    }
    if (open_overwrite_save_) {
        ImGui::OpenPopup("Replace preset?##save");
        open_overwrite_save_ = false;
    }
    if (open_overwrite_update_) {
        ImGui::OpenPopup("Replace preset?##update");
        open_overwrite_update_ = false;
    }

    const float popup_wrap = std::min(400.0f, std::max(240.0f, ImGui::GetIO().DisplaySize.x - 60.0f));
    const float modal_input_w = std::min(280.0f, std::max(120.0f, popup_wrap - 100.0f));

    if (ImGui::BeginPopupModal("Rename preset", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Rename \"%s\" to:", rename_from_.c_str());
        ImGui::SetNextItemWidth(modal_input_w);
        ImGui::InputText("New name", rename_, sizeof(rename_));
        tip("Type the new file name for this preset.");
        if (!rename_error_.empty()) {
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + popup_wrap);
            text_colored_wrapped(col::kWarn, rename_error_);
            ImGui::PopTextWrapPos();
        }
        if (ImGui::Button("Rename")) {
            const std::string to = clean_preset_name(rename_);
            if (to.empty()) {
                rename_error_ = "Give the preset a valid name.";
                message = rename_error_;
            } else {
                std::string err;
                if (rename_preset(folder_, rename_from_, to, err)) {
                    refresh_list();
                    select_mine(to, true);
                    message = "Renamed \"" + rename_from_ + "\" to \"" + sel_name_ + "\".";
                    rename_error_.clear();
                    ImGui::CloseCurrentPopup();
                } else {
                    rename_error_ = err;
                    message = "Could not rename \"" + rename_from_ + "\": " + err;
                }
            }
        }
        tip("Save this preset under the new name.");
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) {
            rename_error_.clear();
            ImGui::CloseCurrentPopup();
        }
        tip("Close without renaming.");
        ImGui::EndPopup();
    }

    if (ImGui::BeginPopupModal("Replace preset?##save", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + popup_wrap);
        ImGui::TextWrapped("A preset named \"%s\" already exists. Replace it with the current sound?",
                           pending_meta_.name.c_str());
        ImGui::PopTextWrapPos();
        if (ImGui::Button("Replace")) {
            std::string err;
            const SaveResult r = save_preset(m, folder_, pending_meta_, true, err);
            if (r == SaveResult::Saved) {
                refresh_list();
                select_mine(pending_meta_.name, true);
                message = "Replaced \"" + sel_name_ + "\".";
            } else {
                message = "Could not replace \"" + pending_meta_.name + "\": " + err;
            }
            ImGui::CloseCurrentPopup();
        }
        tip("Overwrite the existing preset with the current sound.");
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) {
            message = "Save cancelled; \"" + pending_meta_.name + "\" was not changed.";
            ImGui::CloseCurrentPopup();
        }
        tip("Keep the existing preset unchanged.");
        ImGui::EndPopup();
    }

    if (ImGui::BeginPopupModal("Replace preset?##update", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + popup_wrap);
        ImGui::TextWrapped("Replace \"%s\" with the current sound? Its name, category and notes will be kept.",
                           pending_meta_.name.c_str());
        ImGui::PopTextWrapPos();
        if (ImGui::Button("Replace")) {
            std::string err;
            const SaveResult r = save_preset(m, folder_, pending_meta_, true, err);
            if (r == SaveResult::Saved) {
                refresh_list();
                select_mine(pending_meta_.name, false);
                message = "Saved changes to \"" + sel_name_ + "\".";
            } else {
                message = "Could not save changes to \"" + pending_meta_.name + "\": " + err;
            }
            ImGui::CloseCurrentPopup();
        }
        tip("Overwrite this preset with the current sound, keeping its name, category and notes.");
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) {
            message = "Update cancelled; \"" + pending_meta_.name + "\" was not changed.";
            ImGui::CloseCurrentPopup();
        }
        tip("Keep the saved preset unchanged.");
        ImGui::EndPopup();
    }
}

void PresetBrowser::draw(CanvasModel& m, std::string& message) {
    if (!open) {
        listed_ = false;
        return;
    }
    if (!listed_) refresh_list();
    if (!text_checked_) check_text();

    ImGui::SetNextWindowPos(ImVec2(40.0f, 40.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(860.0f, 680.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSizeConstraints(ImVec2(640.0f, 420.0f), ImVec2(FLT_MAX, FLT_MAX));

    const bool visible = ImGui::Begin("Presets", &open);
    if (visible) {
        const ImGuiStyle& st = ImGui::GetStyle();
        const float total_w = ImGui::GetContentRegionAvail().x;
        const float footer_h =
            message.empty() ? 0.0f
                            : (ImGui::CalcTextSize(message.c_str(), nullptr, false, total_w).y + st.ItemSpacing.y * 2.0f +
                               2.0f);
        const float body_h = std::max(120.0f, ImGui::GetContentRegionAvail().y - footer_h);
        const float left_w = std::max(210.0f, std::floor(total_w * 0.40f));

        // -------------------------------------------------------- left column
        if (ImGui::BeginChild("##left", ImVec2(left_w, body_h), ImGuiChildFlags_Borders)) {
            const float left_label_w =
                std::max(ImGui::CalcTextSize("Search").x, ImGui::CalcTextSize("Show").x);

            ImGui::SetNextItemWidth(labeled_field_width("Search", left_label_w));
            ImGui::InputTextWithHint("Search", "Search name, category or notes", search_, sizeof(search_));
            tip("Show only presets matching every word you type (in name, category or notes).");

            const char* show_label = "Everything";
            if (filter_ == 1) show_label = "Library";
            else if (filter_ == 2) show_label = "My presets";
            else if (filter_ >= 3 && static_cast<std::size_t>(filter_ - 3) < categories_.size())
                show_label = categories_[static_cast<std::size_t>(filter_ - 3)].c_str();

            ImGui::SetNextItemWidth(labeled_field_width("Show", left_label_w));
            const bool combo_open = ImGui::BeginCombo("Show", show_label);
            register_item_label("Show");
            if (combo_open) {
                if (ImGui::Selectable("Everything", filter_ == 0)) {
                    filter_ = 0;
                    filter_cat_.clear();
                }
                tip("Show both your presets and the built-in library.");
                if (ImGui::Selectable("Library", filter_ == 1)) {
                    filter_ = 1;
                    filter_cat_.clear();
                }
                tip("Show only the built-in library presets.");
                if (ImGui::Selectable("My presets", filter_ == 2)) {
                    filter_ = 2;
                    filter_cat_.clear();
                }
                tip("Show only your saved presets.");
                for (int i = 0; i < static_cast<int>(categories_.size()); ++i) {
                    const std::string& cat = categories_[static_cast<std::size_t>(i)];
                    const bool is_sel = (filter_ == 3 + i);
                    if (ImGui::Selectable(cat.c_str(), is_sel)) {
                        filter_ = 3 + i;
                        filter_cat_ = cat;
                    }
                    tip("Show only your presets in category \"%s\".", cat.c_str());
                }
                ImGui::EndCombo();
            } else {
                tip("Filter the list by source or by one of your preset categories.");
            }

            if (ImGui::SmallButton("Refresh")) {
                refresh_list();
                message = "Refreshed preset list (" + std::to_string(mine_.size()) +
                          (mine_.size() == 1 ? " saved preset)." : " saved presets).");
            }
            tip("Rescan the preset folder for files added or changed outside this window.");

            if (ImGui::BeginChild("##list", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders)) {
                bool any_shown = false;

                // User's own presets first.
                if (filter_ != 1) {
                    std::vector<int> mine_matches;
                    for (int i = 0; i < static_cast<int>(mine_.size()); ++i) {
                        if (entry_visible(mine_[static_cast<std::size_t>(i)])) mine_matches.push_back(i);
                    }
                    if (!mine_matches.empty()) {
                        any_shown = true;
                        section("My presets");
                        for (int idx : mine_matches) {
                            const PresetEntry& e = mine_[static_cast<std::size_t>(idx)];
                            const bool is_sel = (sel_kind_ == Kind::Mine && sel_name_ == e.meta.name);
                            const std::string item_id = e.meta.name + "##mine_" + std::to_string(idx);
                            if (!e.ok) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(col::kWarn));
                            const bool activated =
                                ImGui::Selectable(item_id.c_str(), is_sel, ImGuiSelectableFlags_AllowDoubleClick);
                            if (!e.ok) ImGui::PopStyleColor();

                            if (is_sel && scroll_to_sel_) {
                                ImGui::SetScrollHereY(0.5f);
                                scroll_to_sel_ = false;
                            }
                            if (activated) {
                                sel_kind_ = Kind::Mine;
                                sel_factory_ = -1;
                                sel_name_ = e.meta.name;
                                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && e.ok &&
                                    any_part_selected(parts_)) {
                                    load_selected_mine(m, message);
                                }
                            }
                            if (!e.ok) {
                                tip("Damaged file: %s", e.error.c_str());
                            } else if (!e.meta.notes.empty()) {
                                tip("%s\nClick to select, double-click to load.", e.meta.notes.c_str());
                            } else {
                                tip("Click to select, double-click to load.");
                            }
                        }
                    }
                }

                // Built-in library presets grouped under their categories.
                if (filter_ == 0 || filter_ == 1) {
                    const auto& fps = factory_presets();
                    std::vector<std::string> fac_cats;
                    for (const FactoryPreset& fp : fps) {
                        const std::string cat = fp.category ? fp.category : "Library";
                        if (std::find(fac_cats.begin(), fac_cats.end(), cat) == fac_cats.end())
                            fac_cats.push_back(cat);
                    }
                    for (const std::string& cat : fac_cats) {
                        std::vector<int> fac_matches;
                        for (int i = 0; i < static_cast<int>(fps.size()); ++i) {
                            const FactoryPreset& fp = fps[static_cast<std::size_t>(i)];
                            const std::string fcat = fp.category ? fp.category : "Library";
                            if (fcat != cat) continue;
                            PresetMeta meta{fp.name ? fp.name : "", fcat, fp.description ? fp.description : ""};
                            if (preset_matches(meta, search_)) fac_matches.push_back(i);
                        }
                        if (fac_matches.empty()) continue;
                        any_shown = true;
                        section(cat.c_str());
                        for (int i : fac_matches) {
                            const FactoryPreset& fp = fps[static_cast<std::size_t>(i)];
                            const bool is_sel = (sel_kind_ == Kind::Factory && sel_factory_ == i);
                            const std::string item_id =
                                std::string(fp.name ? fp.name : "") + "##fac_" + std::to_string(i);
                            if (ImGui::Selectable(item_id.c_str(), is_sel, ImGuiSelectableFlags_AllowDoubleClick)) {
                                sel_kind_ = Kind::Factory;
                                sel_factory_ = i;
                                sel_name_.clear();
                                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                                    load_selected_factory(m, message);
                                }
                            }
                            if (fp.description && fp.description[0] != '\0') {
                                tip("%s\nClick to select, double-click to load.", fp.description);
                            } else {
                                tip("Click to select, double-click to load.");
                            }
                        }
                    }
                }

                if (!any_shown) {
                    if (!is_blank(search_)) {
                        hint("Nothing matches the search.");
                    } else if (filter_ == 2 && mine_.empty()) {
                        hint("You have no saved presets yet. Enter a name under Save the current sound on the right "
                             "and click Save.");
                    } else {
                        hint("Nothing matches this filter.");
                    }
                }
            }
            ImGui::EndChild();
        }
        ImGui::EndChild();

        ImGui::SameLine();

        // -------------------------------------------------------- right column
        if (ImGui::BeginChild("##right", ImVec2(0.0f, body_h), ImGuiChildFlags_Borders)) {
            const int mine_idx = (sel_kind_ == Kind::Mine) ? find_mine_index(sel_name_) : -1;
            const PresetEntry* sel_mine =
                (mine_idx >= 0) ? &mine_[static_cast<std::size_t>(mine_idx)] : nullptr;
            if (sel_kind_ == Kind::Mine && !sel_mine) {
                sel_kind_ = Kind::None;
                sel_name_.clear();
            }

            const float details_row_end = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
            // 1. Details of the selected preset.
            section("DETAILS");
            if (sel_kind_ == Kind::None) {
                hint("Select a preset on the left to inspect its details or load it.");
                ImGui::BeginDisabled(true);
                ImGui::Button("Load");
                tip("Select a preset from the list first.");
                ImGui::EndDisabled();
            } else if (sel_kind_ == Kind::Factory) {
                const auto& fps = factory_presets();
                if (sel_factory_ >= 0 && sel_factory_ < static_cast<int>(fps.size())) {
                    const FactoryPreset& fp = fps[static_cast<std::size_t>(sel_factory_)];
                    {
                        FontScope f(true, 1.05f);
                        ImGui::TextWrapped("%s", fp.name ? fp.name : "");
                    }
                    if (fp.category && fp.category[0] != '\0') hint(fp.category);
                    if (fp.description && fp.description[0] != '\0') ImGui::TextWrapped("%s", fp.description);
                    if (ImGui::Button("Load")) load_selected_factory(m, message);
                    tip("Load this built-in preset (keeps your rack and MIDI mapping).");
                }
            } else if (sel_mine) {
                {
                    FontScope f(true, 1.05f);
                    ImGui::TextWrapped("%s", sel_mine->meta.name.c_str());
                }
                if (!sel_mine->meta.category.empty()) hint(sel_mine->meta.category.c_str());
                if (!sel_mine->ok) {
                    text_colored_wrapped(col::kWarn, sel_mine->error.empty()
                                                         ? "This preset file is damaged and cannot be loaded."
                                                         : sel_mine->error);
                } else if (!sel_mine->meta.notes.empty()) {
                    ImGui::TextWrapped("%s", sel_mine->meta.notes.c_str());
                } else {
                    hint("No notes.");
                }

                draw_parts_row(true);

                const float act_row_end = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
                const bool can_load = sel_mine->ok && any_part_selected(parts_);
                ImGui::BeginDisabled(!can_load);
                if (ImGui::Button("Load")) load_selected_mine(m, message);
                tip(!sel_mine->ok ? "Damaged files cannot be loaded."
                                  : (!any_part_selected(parts_) ? "Turn on at least one part to load."
                                                                : "Load the chosen parts of this preset."));
                ImGui::EndDisabled();

                same_line_if_fits(act_row_end, button_width("Rename..."));
                if (ImGui::Button("Rename...")) {
                    rename_from_ = sel_mine->meta.name;
                    copy_to_buf(rename_, sizeof(rename_), sel_mine->meta.name);
                    rename_error_.clear();
                    open_rename_ = true;
                }
                tip("Give this saved preset a different name.");

                same_line_if_fits(act_row_end, button_width("Save changes to it"));
                if (ImGui::Button("Save changes to it")) {
                    pending_meta_ = sel_mine->meta;
                    open_overwrite_update_ = true;
                }
                tip("Overwrite this preset with the current sound, keeping its name, category and notes.");

                same_line_if_fits(act_row_end, button_width("Delete"));
                if (ImGui::Button("Delete")) {
                    const std::string target = sel_mine->meta.name;
                    std::string err;
                    if (delete_preset(folder_, target, err)) {
                        deleted_ = target;
                        sel_kind_ = Kind::None;
                        sel_name_.clear();
                        refresh_list();
                        message = "Deleted \"" + deleted_ + "\". Click Undo delete to bring it back.";
                    } else {
                        message = "Could not delete \"" + target + "\": " + err;
                    }
                }
                tip("Move this preset to the Deleted folder (you can undo right afterwards).");
            }

            if (!deleted_.empty()) {
                same_line_if_fits(details_row_end, button_width("Undo delete"));
                if (ImGui::Button("Undo delete")) {
                    const std::string to_restore = deleted_;
                    std::string err;
                    if (restore_preset(folder_, to_restore, err)) {
                        deleted_.clear();
                        refresh_list();
                        select_mine(to_restore, true);
                        message = "Restored \"" + to_restore + "\".";
                    } else {
                        message = "Could not restore \"" + to_restore + "\": " + err;
                    }
                }
                tip("Bring back the last deleted preset (\"%s\").", deleted_.c_str());
            }

            ImGui::Spacing();

            // 2. Save the current sound.
            section("SAVE THE CURRENT SOUND");
            const float save_label_w = std::max({ImGui::CalcTextSize("Name").x, ImGui::CalcTextSize("Category").x,
                                                 ImGui::CalcTextSize("Notes").x});

            ImGui::SetNextItemWidth(labeled_field_width("Name", save_label_w));
            ImGui::InputText("Name", save_name_, sizeof(save_name_));
            tip("Name for the new preset file (up to 80 bytes).");

            ImGui::SetNextItemWidth(labeled_field_width("Category", save_label_w));
            ImGui::InputText("Category", save_category_, sizeof(save_category_));
            tip("Optional group name shown in the Show filter (up to 40 bytes).");

            ImGui::SetNextItemWidth(labeled_field_width("Notes", save_label_w));
            ImGui::InputText("Notes", save_notes_, sizeof(save_notes_));
            tip("Optional description to help find this preset later (up to 500 bytes).");

            if (ImGui::Button("Save")) {
                const std::string clean = clean_preset_name(save_name_);
                if (clean.empty()) {
                    message = "Give the preset a valid name before saving.";
                } else {
                    PresetMeta meta{clean, save_category_, save_notes_};
                    std::string err;
                    const SaveResult r = save_preset(m, folder_, meta, false, err);
                    if (r == SaveResult::Saved) {
                        refresh_list();
                        select_mine(clean, true);
                        message = "Saved \"" + sel_name_ + "\".";
                    } else if (r == SaveResult::Exists) {
                        refresh_list();
                        const int existing_idx = find_mine_index(clean);
                        if (existing_idx >= 0) meta.name = mine_[static_cast<std::size_t>(existing_idx)].meta.name;
                        pending_meta_ = meta;
                        open_overwrite_save_ = true;
                    } else {
                        message = "Could not save preset: " + err;
                    }
                }
            }
            tip("Save the current sound, settings, rack and MIDI mapping to your presets folder.");

            ImGui::Spacing();

            // 3. Share as text.
            section("SHARE AS TEXT");
            const float share_row_end = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
            if (ImGui::Button("Copy current sound")) {
                PresetMeta meta;
                if (!is_blank(save_name_)) {
                    meta.name = save_name_;
                    meta.category = save_category_;
                    meta.notes = save_notes_;
                } else if (sel_mine) {
                    meta = sel_mine->meta;
                } else if (sel_kind_ == Kind::Factory && sel_factory_ >= 0 &&
                           sel_factory_ < static_cast<int>(factory_presets().size())) {
                    meta.name = factory_presets()[static_cast<std::size_t>(sel_factory_)].name;
                }

                PresetTextInfo info;
                const std::string encoded = preset_to_text(m, meta, include_bg_, &info);
                copy_warnings_ = info.warnings;
                if (encoded.empty()) {
                    message = "Could not turn the current sound into text.";
                } else {
                    bool copied = false;
                    for (int attempt = 0; attempt < kClipboardRetries; ++attempt) {
                        ImGui::SetClipboardText(encoded.c_str());
                        const char* back = ImGui::GetClipboardText();
                        if (back && encoded == back) {
                            copied = true;
                            break;
                        }
                        if (attempt + 1 < kClipboardRetries)
                            std::this_thread::sleep_for(std::chrono::milliseconds(kClipboardRetryMs));
                    }
                    if (copied) {
                        message = "Copied " + std::to_string(encoded.size()) + " characters to the clipboard.";
                        if (encoded.size() > 2000) {
                            message += " Some chats (Discord) cut or refuse longer messages, so send it as a .txt "
                                       "file, which can be dropped on this window.";
                        }
                    } else {
                        set_text(encoded);
                        message = "The clipboard is blocked by another program. The text has been placed in the box "
                                  "below so you can copy it by hand.";
                    }
                }
            }
            tip("Copy the current sound as a single line of text you can paste into a message.");

            same_line_if_fits(share_row_end, checkbox_width("Include image background"));
            ImGui::Checkbox("Include image background", &include_bg_);
            tip("Include a custom background image inside the copied text (makes it much longer).");

            for (const std::string& w : copy_warnings_) {
                text_colored_wrapped(col::kWarn, w);
            }

            if (ImGui::Button("Paste")) {
                std::string pasted;
                for (int attempt = 0; attempt < kClipboardRetries; ++attempt) {
                    const char* cb = ImGui::GetClipboardText();
                    if (cb && cb[0] != '\0') {
                        pasted = cb;
                        break;
                    }
                    if (attempt + 1 < kClipboardRetries)
                        std::this_thread::sleep_for(std::chrono::milliseconds(kClipboardRetryMs));
                }
                if (pasted.empty()) {
                    message = "The clipboard is empty or blocked by another program.";
                } else {
                    set_text(pasted);
                    if (text_ok_) {
                        message = "Preset text pasted and ready. Nothing was loaded yet.";
                    } else {
                        message = text_error_;
                    }
                }
            }
            tip("Read preset text from the clipboard into the box below and check it.");

            const ImGuiID text_id = ImGui::GetID("##text");
            if (text_replaced_) {
                if (ImGui::GetActiveID() == text_id) ImGui::ClearActiveID();
                text_replaced_ = false;
            }
            const float box_w = std::max(100.0f, ImGui::GetContentRegionAvail().x - 2.0f);
            const float box_h = std::max(60.0f, ImGui::GetTextLineHeight() * 4.5f);
            if (ImGui::InputTextMultiline("##text", text_.data(), text_.capacity() + 1, ImVec2(box_w, box_h),
                                          ImGuiInputTextFlags_CallbackResize, text_resize_cb, &text_)) {
                check_text();
            }
            tip("Preset text (KSC2: or KSC1:). You can also type or press Ctrl+V here.");

            // Verdict under the text box.
            if (!text_.empty()) {
                if (text_ok_) {
                    std::string ready = parsed_.meta.name.empty() ? "Ready" : ("Ready: \"" + parsed_.meta.name + "\"");
                    if (!parsed_.meta.category.empty()) ready += " (" + parsed_.meta.category + ")";
                    text_colored_wrapped(col::kGood, ready);
                    for (const std::string& w : parsed_.warnings) {
                        text_colored_wrapped(col::kWarn, w);
                    }
                } else {
                    text_colored_wrapped(col::kWarn, text_error_);
                }
            }

            if (sel_kind_ != Kind::Mine) draw_parts_row(true);

            const float text_btn_end = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
            const bool can_load_text = text_ok_ && any_part_selected(parts_);
            ImGui::BeginDisabled(!can_load_text);
            if (ImGui::Button("Load text")) {
                apply_preset(m, parsed_, parts_);
                const std::string label = parsed_.meta.name.empty() ? "pasted preset" : parsed_.meta.name;
                message = build_loaded_message(label, parsed_.warnings);
            }
            register_item_label("Load text");
            tip(!text_ok_ ? "Paste a valid preset text first."
                          : (!any_part_selected(parts_) ? "Turn on at least one part to load."
                                                        : "Apply the chosen parts of the pasted preset."));
            ImGui::EndDisabled();

            same_line_if_fits(text_btn_end, button_width("Add to my presets"));
            ImGui::BeginDisabled(!text_ok_);
            if (ImGui::Button("Add to my presets")) {
                PresetMeta meta = parsed_.meta;
                if (clean_preset_name(meta.name).empty()) meta.name = "Pasted preset";
                std::string saved_name, err;
                if (save_with_free_name(parsed_.model, meta, saved_name, err)) {
                    refresh_list();
                    select_mine(saved_name, true);
                    message = "Added \"" + sel_name_ + "\" to your presets.";
                } else {
                    message = "Could not add pasted preset: " + err;
                }
            }
            register_item_label("Add to my presets");
            tip(text_ok_ ? "Save the pasted preset to your presets folder." : "Paste a valid preset text first.");
            ImGui::EndDisabled();
        }
        ImGui::EndChild();

        if (!message.empty()) {
            ImGui::Separator();
            hint(message.c_str());
        }

        draw_popups(m, message);
    }
    ImGui::End();
}

}  // namespace kcui
