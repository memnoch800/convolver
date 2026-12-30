// Clicks through the Presets window without a screen: Dear ImGui's test hooks give the place of every widget.
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include "../desktop/shared/fx_model.h"
#include "../desktop/shared/midi_map.h"
#include "../desktop/shared/preset_browser.h"
#include "imgui.h"
#include "imgui_internal.h"
using namespace kcui;
namespace fs = std::filesystem;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { ++fails; std::printf("FAIL line %d: ", __LINE__); std::printf(__VA_ARGS__); std::puts(""); } } while (0)

struct Item { ImGuiID id; ImRect bb, clip; std::string label; int flags; bool disabled; ImGuiWindow* win; };
static std::vector<Item> items, last;
void ImGuiTestEngineHook_ItemAdd(ImGuiContext* c, ImGuiID id, const ImRect& bb, const ImGuiLastItemData*) {
    if (!id || !c->CurrentWindow) return;
    items.push_back({id, bb, c->CurrentWindow->ClipRect, "", 0, (c->CurrentItemFlags & ImGuiItemFlags_Disabled) != 0, c->CurrentWindow});
}
void ImGuiTestEngineHook_ItemInfo(ImGuiContext*, ImGuiID id, const char* label, ImGuiItemStatusFlags f) {
    for (std::size_t k = items.size(); k-- > 0;)
        if (items[k].id == id) { items[k].label = label ? label : ""; items[k].flags = (int)f; return; }
}
void ImGuiTestEngineHook_Log(ImGuiContext*, const char*, ...) {}
const char* ImGuiTestEngine_FindItemDebugLabel(ImGuiContext*, ImGuiID) { return nullptr; }

static std::string clip;
static int clip_fail = 0;     // refuse this many reads
static bool clip_dead = false;
static ImVec2 display(1300, 850);

struct Rig {
    CanvasModel m;
    PresetBrowser b;
    std::string msg, shown;   // shown: all text drawn in the last frame
    explicit Rig(const std::string& dir) : b(dir) { b.open = true; frame(3); }
    void frame(int n = 1) {
        for (int k = 0; k < n; ++k) {
            ImGuiIO& io = ImGui::GetIO();
            io.DisplaySize = display;
            io.DeltaTime = 1 / 60.0f;
            items.clear();
            ImGui::NewFrame();
            ImGui::GetCurrentContext()->TestEngineHookItems = true;
            b.draw(m, msg);
            ImGui::Render();
            for (ImTextureData* t : *ImGui::GetDrawData()->Textures)
                if (t->Status == ImTextureStatus_WantCreate || t->Status == ImTextureStatus_WantUpdates) { t->SetTexID((ImTextureID)1); t->SetStatus(ImTextureStatus_OK); }
                else if (t->Status == ImTextureStatus_WantDestroy) { t->SetTexID(ImTextureID_Invalid); t->SetStatus(ImTextureStatus_Destroyed); }
            last = items;
        }
    }
    static std::string plain(const std::string& l) { return l.substr(0, l.find("##")); }
    Item* find(const std::string& label) {
        for (auto& i : last) if (label.rfind("##", 0) == 0 ? i.label == label : plain(i.label) == label) return &i;
        return nullptr;
    }
    // Bring into view with the wheel if a scrolling area hides it.
    Item* visible(const std::string& label) {
        for (int k = 0; k < 120; ++k) {
            Item* i = find(label);
            if (!i) return nullptr;
            const ImVec2 c = i->bb.GetCenter();
            if (i->clip.Contains(c)) return i;
            const ImRect r = i->win->InnerRect;
            ImGui::GetIO().AddMousePosEvent(r.GetCenter().x, r.Min.y + 4);
            ImGui::GetIO().AddMouseWheelEvent(0, c.y > i->clip.Max.y ? -1.0f : 1.0f);
            frame(2);
        }
        return nullptr;
    }
    bool click(const std::string& label, int times = 1) {
        Item* i = visible(label);
        CHECK(i, "'%s' is not on screen", label.c_str());
        if (!i) return false;
        if (i->disabled) return false;
        const ImVec2 c = i->bb.GetCenter();
        ImGuiIO& io = ImGui::GetIO();
        frame(30);  // so that two clicks are never a double click
        io.AddMousePosEvent(c.x, c.y);
        frame(2);
        for (int k = 0; k < times; ++k) { io.AddMouseButtonEvent(0, true); frame(); io.AddMouseButtonEvent(0, false); frame(); }
        io.AddMousePosEvent(-50, -50);
        frame(3);
        return true;
    }
    void type(const std::string& label, const std::string& s) {
        if (!click(label)) { CHECK(false, "cannot type into %s", label.c_str()); return; }
        ImGuiIO& io = ImGui::GetIO();
        io.AddKeyEvent(ImGuiMod_Ctrl, true); io.AddKeyEvent(ImGuiKey_A, true); frame(2);
        io.AddKeyEvent(ImGuiKey_A, false); io.AddKeyEvent(ImGuiMod_Ctrl, false); frame(2);
        io.AddKeyEvent(ImGuiKey_Delete, true); frame(2); io.AddKeyEvent(ImGuiKey_Delete, false); frame(2);
        io.AddInputCharactersUTF8(s.c_str());
        frame(4);
        io.AddKeyEvent(ImGuiKey_Tab, true); frame(2); io.AddKeyEvent(ImGuiKey_Tab, false); frame(3);
    }
    void ctrl_v(const std::string& label) {
        click(label);
        ImGuiIO& io = ImGui::GetIO();
        io.AddKeyEvent(ImGuiMod_Ctrl, true); io.AddKeyEvent(ImGuiKey_V, true); frame(3);
        io.AddKeyEvent(ImGuiKey_V, false); io.AddKeyEvent(ImGuiMod_Ctrl, false); frame(3);
    }
    bool enabled(const std::string& label) { Item* i = find(label); return i && !i->disabled; }
    // Everything the window writes, through ImGui's text log.
    std::string words() {
        // Text is logged into the clipboard function: take it from there.
        const std::string keep = clip;
        const bool dead = clip_dead;
        clip_dead = false;
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = display; io.DeltaTime = 1 / 60.0f;
        items.clear();
        ImGui::NewFrame();
        ImGui::LogToClipboard();
        b.draw(m, msg);
        ImGui::LogFinish();
        ImGui::Render();
        last = items;
        const std::string w = clip;
        clip = keep; clip_dead = dead;
        return w;
    }
};
static bool has(const std::string& s, const std::string& w) { return s.find(w) != std::string::npos; }
static bool same_sound(const CanvasModel& a, const CanvasModel& b) {
    double e = 0, p = 1e-30;
    if (!(a.prm == b.prm)) return false;
    for (std::size_t i = 0; i < a.cv.paint.re.size(); ++i) {
        const double x = (double)a.cv.paint.re[i] - b.cv.paint.re[i], y = (double)a.cv.bg.re[i] - b.cv.bg.re[i];
        e += x * x + y * y; p += (double)a.cv.paint.re[i] * a.cv.paint.re[i] + (double)a.cv.bg.re[i] * a.cv.bg.re[i];
    }
    return e / p < 1e-5;
}

int main() {
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    io.ConfigFlags &= ~ImGuiConfigFlags_NavEnableKeyboard;
    auto& pio = ImGui::GetPlatformIO();
    pio.Platform_GetClipboardTextFn = [](ImGuiContext*) -> const char* { if (clip_dead) return nullptr; if (clip_fail > 0) { --clip_fail; return nullptr; } return clip.c_str(); };
    pio.Platform_SetClipboardTextFn = [](ImGuiContext*, const char* s) { if (!clip_dead) clip = s; };
    const std::string dir = "ui lib \xc3\xa9";
    std::error_code ec;
    fs::remove_all(fs::u8path(dir), ec);
    fs::remove_all("ui lib 2", ec);
    std::string err;
    {
        Rig r(dir);
        CHECK(!r.enabled("Load"), "nothing selected yet");
        // Built-in presets: select, load, double click, undo.
        CHECK(r.click("Concert hall") || r.find(factory_presets()[1].name), "built-in list");
        const std::string f1 = factory_presets()[1].name, f7 = factory_presets()[7].name;
        r.click(f1);
        const Params p0 = r.m.prm;
        CHECK(has(r.words(), std::string(factory_presets()[1].description).substr(0, 20)), "description shown");
        CHECK(r.m.prm == p0 && r.enabled("Load"), "a click only selects");
        r.click("Load");
        CHECK(r.m.cv.bg_tag == 101 && has(r.msg, "Undo"), "loaded: %s", r.msg.c_str());
        r.click(f7, 2);
        CHECK(r.m.cv.bg_tag == 107, "double click loads (%d)", r.m.cv.bg_tag);
        r.m.undo();
        CHECK(r.m.cv.bg_tag == 101, "undo");
        // Save.
        r.m.prm.decay_s = 1.25f; r.m.fx.s.macro[1] = 0.5f; r.m.midi = midi_preset(4);
        r.click("Save");
        CHECK(scan_presets(dir).empty() && !r.msg.empty(), "no name: %s", r.msg.c_str());
        r.type("Name", "Gr\xc3\xb6\xc3\x9f" "e Halle"); r.type("Category", "Halls"); r.type("Notes", "wide");
        r.type("Search", "zzz");
        CHECK(has(r.words(), "Nothing matches"), "empty result explained");
        r.click("Save");
        auto v = scan_presets(dir);
        CHECK(v.size() == 1 && v[0].meta.name == "Gr\xc3\xb6\xc3\x9f" "e Halle" && v[0].meta.category == "Halls" && v[0].meta.notes == "wide", "saved: %s", r.msg.c_str());
        CHECK(r.find("Gr\xc3\xb6\xc3\x9f" "e Halle"), "visible although the search hid it");
        // The same name asks.
        const CanvasModel first = r.m;
        r.m.prm.decay_s = 3.0f;
        r.click("Save");
        CHECK(r.find("Replace") && r.find("Cancel"), "asks before replacing");
        r.click("Cancel");
        ParsedPreset p;
        CHECK(read_preset(dir, v[0].meta.name, p, err) && p.model.prm.decay_s == 1.25f && !r.find("Replace"), "cancel keeps it");
        r.click("Save"); r.click("Replace");
        CHECK(read_preset(dir, v[0].meta.name, p, err) && p.model.prm.decay_s == 3.0f, "replaced");
        r.m.prm.decay_s = 4.0f;
        r.click("Save changes to it"); r.click("Replace");
        CHECK(read_preset(dir, v[0].meta.name, p, err) && p.model.prm.decay_s == 4.0f && p.meta.notes == "wide" && p.meta.category == "Halls", "save changes keeps the notes");
        // Load parts.
        r.m = CanvasModel();
        r.click("Canvas"); r.click("Rack"); r.click("MIDI mapping");
        r.click("Load");
        CHECK(r.m.prm.decay_s == 4.0f && r.m.fx.s.macro[1] != 0.5f && r.m.cv.bg_tag != 101 && !(r.m.midi == first.midi), "settings only");
        r.click("Settings");
        CHECK(!r.enabled("Load"), "nothing to load");
        for (const char* c : {"Canvas", "Settings", "Rack", "MIDI mapping"}) r.click(c);
        r.click("Load");
        CHECK(r.m.fx.s.macro[1] == 0.5f && r.m.cv.bg_tag != 1 && r.m.midi == first.midi, "all parts");
        // Rename, delete, undo.
        r.click("Rename..."); r.type("New name", "Kirche"); if (r.find("Rename")) r.click("Rename");
        CHECK(scan_presets(dir).size() == 1 && scan_presets(dir)[0].meta.name == "Kirche" && r.find("Kirche"), "renamed: %s", r.msg.c_str());
        CHECK(!r.find("Undo delete"), "no undo yet");
        r.click("Delete");
        CHECK(scan_presets(dir).empty() && r.find("Undo delete") && !r.enabled("Load"), "deleted");
        r.click("Undo delete");
        CHECK(scan_presets(dir).size() == 1 && r.find("Kirche") && !r.find("Undo delete"), "restored");
        // Search and filter.
        r.type("Search", "HALLS wide");
        CHECK(r.find("Kirche") && !r.find(f7), "search in category and notes");
        r.type("Search", "");
        r.click("Show"); r.click("Library");
        CHECK(!r.find("Kirche") && r.find(f1), "filter: library");
        r.click("Show"); r.click("Halls");
        CHECK(r.find("Kirche") && !r.find(f1), "filter: own category");
        r.click("Show"); r.click("Everything");
    }
    {   // Sharing.
        Rig a(dir), z("ui lib 2");
        a.m = CanvasModel();
        a.m.prm.decay_s = 1.5f;
        a.m.brush.hard = true;
        a.m.begin_stroke(30, 40, false); a.m.stroke_to(80, 90); a.m.end_stroke();
        a.frame(3);
        CHECK(!a.enabled("Load text") && !a.enabled("Add to my presets"), "nothing pasted");
        a.type("Name", "Shared one");
        a.click("Copy current sound");
        CHECK(clip.rfind("KSC2:", 0) == 0 && has(a.msg, std::to_string(clip.size())) && has(a.msg, ".txt"), "copied: %s", a.msg.c_str());
        const std::string text = clip;
        // Paste it with a sentence around it, on a clipboard that is busy at first.
        clip = "Try this: `" + text + "`\nGreat, isn't it?";
        clip_fail = 3;
        a.b.open = false; a.frame(2);
        const Params before = z.m.prm;
        z.frame(3);
        z.click("Paste");
        std::string w = z.words();
        CHECK(has(w, "Ready") && has(w, "Shared one"), "verdict: %s", w.substr(0, 900).c_str());
        CHECK(z.m.prm == before && z.enabled("Load text") && z.enabled("Add to my presets"), "pasting loads nothing");
        z.click("Load text");
        CHECK(same_sound(a.m, z.m) && has(z.msg, "Undo"), "loaded from text: %s", z.msg.c_str());
        z.m.undo();
        CHECK(z.m.prm == before, "undo of a pasted preset");
        z.click("Add to my presets"); z.click("Add to my presets");
        auto v = scan_presets("ui lib 2");
        CHECK(v.size() == 2 && v[0].meta.name == "Shared one" && v[1].meta.name == "Shared one 2", "added twice");
        // Damage, nonsense, emptiness.
        clip = text.substr(0, 2000);
        z.click("Paste"); w = z.words();
        CHECK(has(w, "cut off") && !z.enabled("Load text"), "cut text explained");
        clip = "hello"; z.click("Paste"); w = z.words();
        CHECK(has(w, "KSC2") && !z.enabled("Load text"), "nonsense explained");
        clip = ""; z.click("Paste");
        CHECK(!z.msg.empty(), "empty clipboard: %s", z.msg.c_str());
        // Ctrl+V into the box.
        z.b.set_text(""); z.frame(2);
        clip = text;
        z.ctrl_v("##text"); w = z.words();
        CHECK(has(w, "Ready") && z.enabled("Load text"), "Ctrl+V into the box");
        // A blocked clipboard.
        clip_dead = true;
        z.b.set_text(""); z.frame(2);
        z.click("Copy current sound");
        CHECK(has(z.msg, "clipboard"), "blocked clipboard: %s", z.msg.c_str());
        clip_dead = false;
        CHECK(z.enabled("Load text"), "the text is in the box");
        // What the text leaves out.
        std::vector<float> h(500, 0.1f);
        z.m.fx.frame[2] = fx_make_frame(h.data(), 500, 48000, "a");
        PresetTextInfo info;
        preset_to_text(z.m, {}, false, &info);
        z.click("Copy current sound"); w = z.words();
        CHECK(info.warnings.size() == 1 && has(w, info.warnings[0].substr(0, 12)), "left-out frames are named");
        // Dropped files.
        std::string msg;
        CHECK(!z.b.drop_file("picture.png", msg), "not a preset");
        { std::ofstream("plain.txt") << "a shopping list"; std::ofstream("sent.TXT") << "\xef\xbb\xbf" << text; }
        CHECK(!z.b.drop_file("plain.txt", msg), "an ordinary text file");
        z.b.set_text(""); z.b.open = false;
        CHECK(z.b.drop_file("sent.TXT", msg) && z.b.open, "a text file with a preset");
        z.frame(3);
        CHECK(z.enabled("Load text"), "ready to load");
        CHECK(z.b.drop_file(dir + "/Kirche.kcpreset", msg), "a preset file");
        z.frame(3);
        CHECK(scan_presets("ui lib 2").size() == 3 && z.find("Kirche"), "added to the list: %s", msg.c_str());
        { std::ofstream("bad.kcpreset") << "xx"; }
        CHECK(z.b.drop_file("bad.kcpreset", msg) && !msg.empty() && scan_presets("ui lib 2").size() == 3, "a damaged file: %s", msg.c_str());
        // A damaged file in the folder.
        { std::ofstream("ui lib 2/broken.kcpreset") << "xx"; }
        z.click("Refresh"); z.click("broken");
        CHECK(!z.enabled("Load"), "damaged preset cannot be loaded");
        // Sizes: every button stays reachable.
        for (ImVec2 d : {ImVec2(640, 420), ImVec2(700, 900), ImVec2(1900, 1000)}) {
            display = d;
            ImGui::SetWindowSize("Presets", d); ImGui::SetWindowPos("Presets", ImVec2(0, 0));
            z.frame(5);
            ImGui::SetWindowSize("Presets", d); z.frame(3);
            for (const char* l : {"Save", "Copy current sound", "Paste", "Load text", "Add to my presets", "Search", "Show"}) {
                Item* i = z.visible(l);
                CHECK(i, "%s reachable at %.0f x %.0f", l, d.x, d.y);
                if (i) CHECK(i->bb.Max.x <= i->win->InnerRect.Max.x + 1 && i->bb.Min.x >= i->win->InnerRect.Min.x - 1, "%s cut off at %.0f x %.0f", l, d.x, d.y);
            }
        }
    }
    std::printf(fails ? "%d FAILED\n" : "ALL PRESET WINDOW TESTS PASSED\n", fails);
    return fails ? 1 : 0;
}
