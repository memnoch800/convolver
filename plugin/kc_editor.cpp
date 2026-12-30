#include "kc_editor.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

#include "kc_plugin.h"
#include "pluginterfaces/base/keycodes.h"
#include "imgui.h"
#include "../desktop/shared/style.h"
#include "../desktop/shared/widgets.h"
#include "../desktop/shared/audio_clip.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#include <GL/gl.h>

#include "imgui_impl_opengl3.h"
#include "imgui_impl_win32.h"

extern HINSTANCE ghInst;  // this DLL's instance (SDK dllmain.cpp)

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam,
                                                             LPARAM lParam);
#endif

namespace kcvst {

using namespace Steinberg;

static ViewRect default_rect() { return ViewRect(0, 0, KspaceEditor::kWidth, KspaceEditor::kHeight); }

KspaceEditor::KspaceEditor(KspacePlugin* plugin) : CPluginView(nullptr), plugin_(plugin) {
    ViewRect r = default_rect();
    setRect(r);
    plugin_->addRef();
}

KspaceEditor::~KspaceEditor() { plugin_->release(); }

tresult PLUGIN_API KspaceEditor::isPlatformTypeSupported(FIDString type) {
#ifdef _WIN32
    return std::string(type) == kPlatformTypeHWND ? kResultTrue : kResultFalse;
#elif defined(__APPLE__)
    return std::string(type) == kPlatformTypeNSView ? kResultTrue : kResultFalse;
#else
    (void)type;
    return kResultFalse;
#endif
}

tresult PLUGIN_API KspaceEditor::checkSizeConstraint(ViewRect* r) {
    if (r->getWidth() < 900) r->right = r->left + 900;
    if (r->getHeight() < 600) r->bottom = r->top + 600;
    return kResultTrue;
}

#ifdef _WIN32

static const wchar_t* kClassName = L"KspaceConvolverEditor";
static const UINT kMsgOpenFile = WM_APP + 7;

static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* ed = reinterpret_cast<KspaceEditor*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (ed) {
        bool handled = false;
        LRESULT r = (LRESULT)ed->handle_message(hwnd, msg, (unsigned long long)wp, (long long)lp, handled);
        if (handled) return r;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void register_class() {
    static bool done = false;
    if (done) return;
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof wc;
    wc.style = CS_OWNDC | CS_DBLCLKS;
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = ghInst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);
    done = true;
}

tresult PLUGIN_API KspaceEditor::attached(void* parent, FIDString type) {
    if (isPlatformTypeSupported(type) != kResultTrue) return kResultFalse;
    register_class();
    const ViewRect& r = getRect();
    HWND hwnd = CreateWindowExW(0, kClassName, L"K-space convolver", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
                                0, 0, r.getWidth(), r.getHeight(), (HWND)parent, nullptr,
                                ghInst, nullptr);
    if (!hwnd) return kResultFalse;
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)this);
    DragAcceptFiles(hwnd, TRUE);
    hwnd_ = hwnd;

    HDC dc = GetDC(hwnd);
    PIXELFORMATDESCRIPTOR pfd = {};
    pfd.nSize = sizeof pfd;
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    pfd.cDepthBits = 0;
    SetPixelFormat(dc, ChoosePixelFormat(dc, &pfd), &pfd);
    HGLRC rc = wglCreateContext(dc);
    wglMakeCurrent(dc, rc);
    hdc_ = dc;
    hglrc_ = rc;

    imgui_ = ImGui::CreateContext();
    ImGui::SetCurrentContext(imgui_);
    ImGui::GetIO().IniFilename = nullptr;
    kcui::load_fonts();
    kcui::apply_style();
    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplOpenGL3_Init("#version 130");
    plugin_->painter().init_gl();
    plugin_->set_editor_open(true);

    SetTimer(hwnd, 1, 16, nullptr);
    return CPluginView::attached(parent, type);
}

tresult PLUGIN_API KspaceEditor::removed() {
    HWND hwnd = (HWND)hwnd_;
    if (hwnd) {
        KillTimer(hwnd, 1);
        plugin_->set_editor_open(false);
        wglMakeCurrent((HDC)hdc_, (HGLRC)hglrc_);
        ImGui::SetCurrentContext(imgui_);
        plugin_->painter().shutdown_gl();
        ImGui_ImplOpenGL3_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext(imgui_);
        imgui_ = nullptr;
        wglMakeCurrent(nullptr, nullptr);
        wglDeleteContext((HGLRC)hglrc_);
        ReleaseDC(hwnd, (HDC)hdc_);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        DestroyWindow(hwnd);
        hwnd_ = hdc_ = hglrc_ = nullptr;
    }
    return CPluginView::removed();
}

tresult PLUGIN_API KspaceEditor::onSize(ViewRect* r) {
    if (hwnd_) SetWindowPos((HWND)hwnd_, nullptr, 0, 0, r->getWidth(), r->getHeight(),
                            SWP_NOZORDER | SWP_NOMOVE | SWP_NOACTIVATE);
    return CPluginView::onSize(r);
}

long long KspaceEditor::handle_message(void* hwnd, unsigned msg, unsigned long long wp, long long lp,
                                       bool& handled) {
    if (!imgui_) return 0;
    ImGui::SetCurrentContext(imgui_);
    switch (msg) {
        case WM_TIMER:
            render();
            handled = true;
            return 0;
        case WM_LBUTTONDOWN:
        case WM_RBUTTONDOWN:
            SetFocus((HWND)hwnd);  // so the canvas gets keyboard input (Ctrl+Z, text fields)
            break;
        case WM_DROPFILES: {
            HDROP drop = (HDROP)wp;
            const UINT n = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
            for (UINT i = 0; i < n; ++i) {
                wchar_t wpath[1024];
                DragQueryFileW(drop, i, wpath, 1024);
                char path[4096];
                WideCharToMultiByte(CP_UTF8, 0, wpath, -1, path, sizeof path, nullptr, nullptr);
                plugin_->painter().handle_drop(path);
            }
            DragFinish(drop);
            handled = true;
            return 0;
        }
        case kMsgOpenFile: {
            std::string path;
            if (kcui::open_audio_file_dialog(hwnd, path)) {
                std::lock_guard<std::recursive_mutex> ul(plugin_->ui_mutex());
                plugin_->painter().handle_drop(path);
            }
            handled = true;
            return 0;
        }
        case WM_GETDLGCODE:
            handled = true;
            return DLGC_WANTALLKEYS;
        case WM_ERASEBKGND:
            handled = true;
            return 1;
        default:
            break;
    }
    if (ImGui_ImplWin32_WndProcHandler((HWND)hwnd, msg, (WPARAM)wp, (LPARAM)lp)) {
        handled = true;
        return 1;
    }
    return 0;
}

void KspaceEditor::render() {
    HWND hwnd = (HWND)hwnd_;
    if (!hwnd) return;
    wglMakeCurrent((HDC)hdc_, (HGLRC)hglrc_);
    ImGui::SetCurrentContext(imgui_);
    const float fs = plugin_->sample_rate();
    std::lock_guard<std::recursive_mutex> ul(plugin_->ui_mutex());
    plugin_->painter().update(fs);
    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    draw();
    ImGui::Render();
    RECT rc;
    GetClientRect(hwnd, &rc);
    glViewport(0, 0, rc.right - rc.left, rc.bottom - rc.top);
    glClearColor(0.05f, 0.06f, 0.07f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    SwapBuffers((HDC)hdc_);
    // "Choose audio file": the modal dialog runs from the message loop,
    // outside this frame (its own loop keeps sending WM_TIMER).
    if (plugin_->painter().take_open_request()) PostMessageW(hwnd, kMsgOpenFile, 0, 0);
}

#elif !defined(__APPLE__)  // no editor on other platforms (macOS: kc_editor_mac.mm)

tresult PLUGIN_API KspaceEditor::attached(void*, FIDString) { return kResultFalse; }
tresult PLUGIN_API KspaceEditor::removed() { return CPluginView::removed(); }
tresult PLUGIN_API KspaceEditor::onSize(ViewRect* r) { return CPluginView::onSize(r); }
long long KspaceEditor::handle_message(void*, unsigned, unsigned long long, long long, bool&) { return 0; }
void KspaceEditor::render() {}

#endif

void KspaceEditor::draw() {
    kcui::Painter& painter = plugin_->painter();
    const float fs = plugin_->sample_rate();
    painter.handle_shortcuts();
    painter.draw_main(fs, nullptr, [&] {
        using namespace kcui;
        const float kh = knob_cell_height();
        const float lh = ImGui::GetTextLineHeightWithSpacing();
        const float row_y = ImGui::GetCursorPosY();
        // ---- meters
        auto vmeter = [&](const char* name, float v) {
            ImGui::BeginGroup();
            ImGui::TextDisabled("%s", name);
            meter(name, v, ImVec2(14.0f, kh - lh));
            ImGui::EndGroup();
        };
        vmeter("IN", plugin_->meter_in());
        kcui::tip("Input level (your guitar, bass or track). Green is healthy; red means it is very hot.");
        ImGui::SameLine();
        vmeter("OUT", plugin_->meter_out());
        kcui::tip("Output level after the effect. Keep it out of the red; turn Output down if needed.");
        ImGui::SameLine(0.0f, 22.0f);
        // ---- mix knobs: each is a host parameter (begin / perform / end edits for automation).
        auto host_knob = [&](ParamID id, const char* label, float shown, float lo, float hi, const char* fmt,
                             float def, auto to_plain, const char* help) {
            KnobOpt o;
            o.def = def;
            o.width = 80.0f;
            float v = shown;
            const bool changed = knob(label, &v, lo, hi, fmt, o);
            if (ImGui::IsItemActivated()) plugin_->edit_param(id, to_plain(v), 0);
            if (changed) {
                if (!ImGui::IsItemActive()) plugin_->edit_param(id, to_plain(v), 0);  // wheel / reset
                plugin_->edit_param(id, to_plain(v), 1);
                if (!ImGui::IsItemActive()) plugin_->edit_param(id, to_plain(v), 2);
            }
            if (ImGui::IsItemDeactivated()) plugin_->edit_param(id, to_plain(v), 2);
            kcui::tip("%s", help);
            ImGui::SameLine();
        };
        const auto pct = [](float x) { return (double)x / 100.0; };
        if (!painter.show_front) {  // the front page has a Mix knob instead
        host_knob(kDry, "Dry", 100.0f * (float)plugin_->param_plain(kDry), 0.0f, 100.0f, "%.0f%%", 0.0f, pct,
                  "Your original, unprocessed sound mixed in. 0% = effect only (the usual choice on a send / "
                  "aux track); raise it on an insert to blend, like a reverb's mix knob.");
        host_knob(kWet, "Effect", 100.0f * (float)plugin_->param_plain(kWet), 0.0f, 200.0f, "%.0f%%", 100.0f, pct,
                  "Level of the effect. 100% is normal, up to 200% for extra level.");
        }
        const float out = (float)plugin_->param_plain(kOut);
        const float out_db = out > 0.001f ? 20.0f * std::log10(out) : -60.0f;
        host_knob(kOut, "Output", std::max(-60.0f, out_db), -60.0f, 6.0f, out_db <= -59.9f ? "off" : "%.1f dB",
                  20.0f * std::log10(0.7f),
                  [](float db) { return db <= -59.9f ? 0.0 : std::min(2.0, std::pow(10.0, db / 20.0)); },
                  "Final volume after the dry sound and the effect are mixed. Watch the OUT meter.");
        // ---- bypass
        ImGui::SameLine(0.0f, 14.0f);
        ImGui::BeginGroup();
        ImGui::Dummy(ImVec2(0.0f, 0.5f * (kh - 34.0f) - 2.0f));
        bool byp = plugin_->param_plain(kBypass) >= 0.5;
        {
            FontScope f(true);
            if (toggle_button("BYPASS", &byp, ImVec2(100.0f, 34.0f), col::kHot)) {
                plugin_->edit_param(kBypass, byp ? 1.0 : 0.0, 0);
                plugin_->edit_param(kBypass, byp ? 1.0 : 0.0, 1);
                plugin_->edit_param(kBypass, byp ? 1.0 : 0.0, 2);
            }
        }
        kcui::tip("Pass your sound straight through, unprocessed, for a quick before / after comparison.");
        ImGui::EndGroup();
        // ---- name and engine info, right-aligned
        const char* title = "K-SPACE CONVOLVER";
        char info[96];
        std::snprintf(info, sizeof info, "%.1f kHz  \xc2\xb7  zero latency", fs / 1000.0f);
        float tw;
        {
            FontScope f(true, 1.15f);
            tw = ImGui::CalcTextSize(title).x;
        }
        const float iw = ImGui::CalcTextSize(info).x;
        const float right = ImGui::GetWindowContentRegionMax().x;
        ImGui::SameLine();
        const float x = std::max(ImGui::GetCursorPosX() + 20.0f, right - std::max(tw, iw));
        ImGui::SetCursorPos(ImVec2(x, row_y + 0.5f * kh - lh));
        ImGui::BeginGroup();
        {
            FontScope f(true, 1.15f);
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(col::kAccent), "%s", title);
        }
        ImGui::TextDisabled("%s", info);
        ImGui::EndGroup();
        kcui::tip("No added delay: the effect is computed so that nothing you play is late, which "
                  "matters when you monitor through it live.");
    });
}

// The host usually keeps keyboard focus and forwards keys here instead of
// to the child window, so Ctrl+Z / Ctrl+Y are handled at this level too.
// kCommandKey is Ctrl on Windows and Cmd on macOS.
tresult PLUGIN_API KspaceEditor::onKeyDown(char16 key, int16 keyCode, int16 modifiers) {
    (void)keyCode;
    if (!(modifiers & kCommandKey)) return kResultFalse;
    if (imgui_) {
        ImGui::SetCurrentContext(imgui_);
        if (ImGui::GetIO().WantTextInput) return kResultFalse;
    }
    const char16 k = (key >= 'A' && key <= 'Z') ? (char16)(key - 'A' + 'a') : key;
    // Ctrl+letter can also arrive as a control character (Ctrl+Z = 26, Ctrl+Y = 25).
    if (k == 'z' || k == 26) {
        if (modifiers & kShiftKey) plugin_->painter().key_redo();
        else plugin_->painter().key_undo();
        return kResultTrue;
    }
    if (k == 'y' || k == 25) {
        plugin_->painter().key_redo();
        return kResultTrue;
    }
    return kResultFalse;
}

tresult PLUGIN_API KspaceEditor::onKeyUp(char16 key, int16 keyCode, int16 modifiers) {
    (void)keyCode;
    if (!(modifiers & kCommandKey)) return kResultFalse;
    const char16 k = (key >= 'A' && key <= 'Z') ? (char16)(key - 'A' + 'a') : key;
    return (k == 'z' || k == 'y' || k == 26 || k == 25) ? kResultTrue : kResultFalse;
}

}  // namespace kcvst
