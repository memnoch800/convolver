// preset_browser.h - the "Presets" window: the library that comes with the
// program and the user's own presets in one searchable list, saving, and
// sharing as text. Draws with Dear ImGui; needs nothing from the painter.
#pragma once
#include <string>
#include <vector>

#include "canvas_model.h"
#include "presets.h"

namespace kcui {

class PresetBrowser {
public:
    // folder: where the user's presets are; empty = preset_folder().
    explicit PresetBrowser(std::string folder = std::string());

    bool open = false;
    // Call every frame between NewFrame and Render; draws nothing while !open.
    // message: replaced by one sentence whenever something was done or failed.
    void draw(CanvasModel& m, std::string& message);

    // A preset file or a text file with a preset text was dropped on the
    // window. True if it was one of these kinds (also when it is damaged).
    bool drop_file(const std::string& path, std::string& message);

    // Put text into the "Preset text" box, as Paste does, and check it.
    void set_text(const std::string& text);

private:
    enum class Kind { None, Factory, Mine };
    std::string folder_;
    std::vector<PresetEntry> mine_;
    bool listed_ = false;
    Kind sel_kind_ = Kind::None;
    int sel_factory_ = -1;
    std::string sel_name_;           // of the selected own preset
    char search_[96] = "";
    int filter_ = 0;                 // index into the filter combo
    PresetParts parts_;
    // Save.
    char save_name_[96] = "", save_category_[48] = "", save_notes_[512] = "";
    // Rename.
    char rename_[96] = "";
    std::string deleted_;            // name offered by "Undo delete"
    // Share.
    bool include_bg_ = false;
    std::string text_;               // contents of the text box
    bool text_ok_ = false;
    std::string text_error_;
    ParsedPreset parsed_;
    std::vector<std::string> copy_warnings_;
    // More private members and helpers may be added below this line.
    std::vector<std::string> categories_;
    std::string filter_cat_;
    bool text_checked_ = false;
    bool text_replaced_ = false;
    bool scroll_to_sel_ = false;
    bool open_rename_ = false;
    bool open_overwrite_save_ = false;
    bool open_overwrite_update_ = false;
    std::string rename_from_;
    std::string rename_error_;
    PresetMeta pending_meta_;

    void refresh_list();
    void rebuild_categories();
    int find_mine_index(const std::string& name) const;
    bool select_mine(const std::string& name, bool ensure_visible);
    bool entry_visible(const PresetEntry& e) const;
    bool save_with_free_name(const CanvasModel& model, const PresetMeta& meta, std::string& saved_name,
                             std::string& err);
    void load_selected_factory(CanvasModel& m, std::string& message);
    void load_selected_mine(CanvasModel& m, std::string& message);
    void check_text();
    void draw_parts_row(bool allow_wrap);
    void draw_popups(CanvasModel& m, std::string& message);
};

}  // namespace kcui
