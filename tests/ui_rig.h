// Drives Dear ImGui without a screen: its test hooks give the place of every item.
#pragma once
#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>
#include "imgui.h"
#include "imgui_internal.h"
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

static ImVec2 display(1300, 850);
struct Rig {
    std::function<void()> draw;
    std::string log;
    static void setup() {
        ImGui::CreateContext(); ImGuiIO& io = ImGui::GetIO(); io.IniFilename = nullptr; io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures; io.ConfigFlags &= ~ImGuiConfigFlags_NavEnableKeyboard;
        static std::string clip; auto& p = ImGui::GetPlatformIO();
        p.Platform_GetClipboardTextFn = [](ImGuiContext*) -> const char* { return clip.c_str(); }; p.Platform_SetClipboardTextFn = [](ImGuiContext*, const char* s) { clip = s; };
    }
    void frame(int n = 1, bool text = false) {
        for (int k = 0; k < n; ++k) {
            ImGuiIO& io = ImGui::GetIO(); io.DisplaySize = display; io.DeltaTime = 1 / 60.0f; items.clear();
            ImGui::NewFrame(); ImGui::GetCurrentContext()->TestEngineHookItems = true;
            if (text) ImGui::LogToClipboard();
            draw();
            if (text) ImGui::LogFinish();
            ImGui::Render();
            for (ImTextureData* t : *ImGui::GetDrawData()->Textures)
                if (t->Status == ImTextureStatus_WantCreate || t->Status == ImTextureStatus_WantUpdates) { t->SetTexID((ImTextureID)1); t->SetStatus(ImTextureStatus_OK); }
                else if (t->Status == ImTextureStatus_WantDestroy) { t->SetTexID(ImTextureID_Invalid); t->SetStatus(ImTextureStatus_Destroyed); }
            { int c = 0; for (auto& i : items) if (i.label.empty()) i.label = "##blank" + std::to_string(c++); }  // combos have no label here
            last = items;
        }
    }
    std::string words() { frame(1, true); return ImGui::GetClipboardText(); }
    static std::string plain(const std::string& l) { return l.substr(0, l.find("##")); }
    Item* find(const std::string& label) { for (auto& i : last) if (label.rfind("##", 0) == 0 ? i.label == label : (plain(i.label) == label || i.label == label)) return &i; return nullptr; }
    Item* visible(const std::string& label) {
        for (int k = 0; k < 120; ++k) {
            Item* i = find(label); if (!i) return nullptr;
            const ImVec2 c = i->bb.GetCenter(); if (i->clip.Contains(c)) return i;
            const ImRect r = i->win->InnerRect; ImGui::GetIO().AddMousePosEvent(r.GetCenter().x, r.Min.y + 4); ImGui::GetIO().AddMouseWheelEvent(0, c.y > i->clip.Max.y ? -1.0f : 1.0f); frame(2);
        }
        return nullptr;
    }
    bool click(const std::string& label, int times = 1, int line = 0) {
        Item* i = visible(label); if (!i) { ++fails; std::printf("FAIL line %d: '%s' is not on screen\n", line, label.c_str()); return false; }
        if (i->disabled) return false;
        const ImVec2 c = i->bb.GetCenter(); ImGuiIO& io = ImGui::GetIO(); frame(30); io.AddMousePosEvent(c.x, c.y); frame(2);
        for (int k = 0; k < times; ++k) { io.AddMouseButtonEvent(0, true); frame(); io.AddMouseButtonEvent(0, false); frame(); }
        io.AddMousePosEvent(-50, -50); frame(3); return true;
    }
    // Press on a, move to b (or by d when b is empty), release.
    bool drag(const std::string& a, const std::string& b, ImVec2 d = ImVec2(0, 0), int line = 0) {
        Item* i = visible(a); if (!i) { ++fails; std::printf("FAIL line %d: '%s' is not on screen\n", line, a.c_str()); return false; }
        const ImVec2 p = i->bb.GetCenter(); ImVec2 q(p.x + d.x, p.y + d.y);
        if (!b.empty()) { Item* j = find(b); if (!j) { ++fails; std::printf("FAIL line %d: '%s' is not on screen\n", line, b.c_str()); return false; } q = ImVec2(j->bb.GetCenter().x + d.x, j->bb.GetCenter().y + d.y); }
        ImGuiIO& io = ImGui::GetIO(); frame(30); io.AddMousePosEvent(p.x, p.y); frame(2); io.AddMouseButtonEvent(0, true); frame(2);
        for (int k = 1; k <= 12; ++k) { io.AddMousePosEvent(p.x + (q.x - p.x) * k / 12, p.y + (q.y - p.y) * k / 12); frame(); }
        frame(2); io.AddMouseButtonEvent(0, false); frame(2); io.AddMousePosEvent(-50, -50); frame(3); return true;
    }
    void escape() { ImGuiIO& io = ImGui::GetIO(); io.AddKeyEvent(ImGuiKey_Escape, true); frame(2); io.AddKeyEvent(ImGuiKey_Escape, false); frame(2); }
    bool enabled(const std::string& label) { Item* i = find(label); return i && !i->disabled; }
};
#define CLICK(l) r.click(l, 1, __LINE__)
#define DRAG(a, b, ...) r.drag(a, b, ImVec2(__VA_ARGS__), __LINE__)
static inline bool has(const std::string& s, const std::string& w) { return s.find(w) != std::string::npos; }
