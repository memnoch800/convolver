// kc_editor.h - plugin editor: a child window (Win32 HWND or macOS NSView)
// with its own OpenGL context and Dear ImGui context, drawing the shared
// painter UI. Platform code: kc_editor.cpp (Windows), kc_editor_mac.mm.
#pragma once
#include "public.sdk/source/common/pluginview.h"

struct ImGuiContext;

namespace kcvst {

class KspacePlugin;

class KspaceEditor : public Steinberg::CPluginView {
public:
    explicit KspaceEditor(KspacePlugin* plugin);
    ~KspaceEditor() override;

    Steinberg::tresult PLUGIN_API isPlatformTypeSupported(Steinberg::FIDString type) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API attached(void* parent, Steinberg::FIDString type) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API removed() SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API onSize(Steinberg::ViewRect* r) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API canResize() SMTG_OVERRIDE { return Steinberg::kResultTrue; }
    Steinberg::tresult PLUGIN_API checkSizeConstraint(Steinberg::ViewRect* r) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API onKeyDown(Steinberg::char16 key, Steinberg::int16 keyCode,
                                            Steinberg::int16 modifiers) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API onKeyUp(Steinberg::char16 key, Steinberg::int16 keyCode,
                                          Steinberg::int16 modifiers) SMTG_OVERRIDE;

    // Called from the window procedure.
    void render();
    long long handle_message(void* hwnd, unsigned msg, unsigned long long wp, long long lp, bool& handled);

    // macOS view callbacks (kc_editor_mac.mm).
    void gl_attached();
    void gl_detached();
    void render_frame(int fb_w, int fb_h);
    void undo_key(bool redo);
    void drop_file(const char* path);
    bool open_requested();

    static constexpr int kWidth = 1180, kHeight = 760;

private:
    void draw();
    KspacePlugin* plugin_;
    void* hwnd_ = nullptr;  // HWND, or the NSView on macOS
    void* hdc_ = nullptr;
    void* hglrc_ = nullptr;
    ImGuiContext* imgui_ = nullptr;
    // Parameter sliders: which one is being dragged (for begin/endEdit).
    int active_param_ = -1;
};

}  // namespace kcvst
