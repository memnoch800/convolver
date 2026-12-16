#include "kc_editor.h"

#include <algorithm>
#include <string>

#include "kc_plugin.h"
#include "pluginterfaces/base/keycodes.h"
#include "imgui.h"
#include "../desktop/shared/style.h"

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
}

#else  // not Windows: editor unavailable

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
    painter.draw_main(fs, [&] {
        if (!ImGui::CollapsingHeader("Output", ImGuiTreeNodeFlags_DefaultOpen)) return;
        const float lw = ImGui::CalcItemWidth();
        ImGui::Text("%.0f Hz, latency 0 samples (zero-latency convolver)", fs);
        ImGui::ProgressBar(std::min(1.0f, plugin_->meter_in()), ImVec2(lw, 0), "");
        ImGui::SameLine();
        ImGui::TextUnformatted("in");
        ImGui::ProgressBar(std::min(1.0f, plugin_->meter_out()), ImVec2(lw, 0), "");
        ImGui::SameLine();
        ImGui::TextUnformatted("out");
        // Each slider is a host parameter: begin/perform/endEdit for automation.
        struct P { ParamID id; const char* label; float lo, hi; const char* help; };
        const P ps[] = {
            {kWet, "Wet", 0.0f, 2.0f,
             "Level of the processed sound (the effect). 1 = normal, up to 2 for extra level. Can be "
             "automated from the DAW."},
            {kDry, "Dry", 0.0f, 1.0f,
             "Level of the original, unprocessed sound mixed in. 0 = effect only, the usual choice on a "
             "send / aux track; raise it on an insert to blend, like a reverb's mix knob."},
            {kOut, "Output gain", 0.0f, 2.0f,
             "Final volume after wet and dry are mixed. Watch the 'out' meter."}};
        for (const P& p : ps) {
            float v = (float)plugin_->param_plain(p.id);
            const bool changed = ImGui::SliderFloat(p.label, &v, p.lo, p.hi, "%.2f");
            if (ImGui::IsItemActivated()) plugin_->edit_param(p.id, v, 0);
            if (changed) plugin_->edit_param(p.id, v, 1);
            if (ImGui::IsItemDeactivated()) plugin_->edit_param(p.id, v, 2);
            kcui::tip("%s", p.help);
        }
        bool byp = plugin_->param_plain(kBypass) >= 0.5;
        if (ImGui::Checkbox("Bypass", &byp)) {
            plugin_->edit_param(kBypass, byp ? 1.0 : 0.0, 0);
            plugin_->edit_param(kBypass, byp ? 1.0 : 0.0, 1);
            plugin_->edit_param(kBypass, byp ? 1.0 : 0.0, 2);
        }
        kcui::tip("Pass the input straight through, unprocessed, for a quick before/after comparison.");
    });
}

// The host usually keeps keyboard focus and forwards keys here instead of
// to the child window, so Ctrl+Z / Ctrl+Y are handled at this level too.
// On Windows kCommandKey is the Ctrl key.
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
