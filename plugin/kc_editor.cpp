#include "kc_editor.h"

#include <algorithm>
#include <string>

#include "kc_plugin.h"
#include "imgui.h"
#include "../desktop/shared/layout.h"
#include "../desktop/shared/style.h"
#include "pluginterfaces/base/keycodes.h"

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

// Hosts often keep keystrokes for themselves and forward them here instead
// of to the child window, so Ctrl+Z / Ctrl+Y must work from this path too.
tresult PLUGIN_API KspaceEditor::onKeyDown(char16 key, int16 keyCode, int16 modifiers) {
    (void)keyCode;
    if (!(modifiers & kCommandKey)) return kResultFalse;
    if (imgui_) {
        ImGui::SetCurrentContext(imgui_);
        if (ImGui::GetIO().WantTextInput) return kResultFalse;  // let text fields have it
    }
    // With Ctrl held, some hosts pass the control character (Ctrl+Z = 0x1A).
    const bool z = key == 'z' || key == 'Z' || key == 0x1A;
    const bool y = key == 'y' || key == 'Y' || key == 0x19;
    if (z && (modifiers & kShiftKey)) return plugin_->painter().key_redo() ? kResultTrue : kResultFalse;
    if (z) return plugin_->painter().key_undo() ? kResultTrue : kResultFalse;
    if (y) return plugin_->painter().key_redo() ? kResultTrue : kResultFalse;
    return kResultFalse;
}

tresult PLUGIN_API KspaceEditor::onKeyUp(char16 key, int16 keyCode, int16 modifiers) {
    (void)keyCode;
    const bool zy = key == 'z' || key == 'Z' || key == 0x1A || key == 'y' || key == 'Y' || key == 0x19;
    return (modifiers & kCommandKey) && zy ? kResultTrue : kResultFalse;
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

    SetTimer(hwnd, 1, 16, nullptr);
    return CPluginView::attached(parent, type);
}

tresult PLUGIN_API KspaceEditor::removed() {
    HWND hwnd = (HWND)hwnd_;
    if (hwnd) {
        KillTimer(hwnd, 1);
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
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::Begin("main", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                      ImGuiWindowFlags_NoBringToFrontOnFocus);
    const float panel_w = kcui::panel_width(vp->WorkSize.x);
    ImGui::BeginChild("views", ImVec2(-panel_w, 0));
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    painter.draw_views(fs, avail.x, avail.y);
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("panel", ImVec2(0, 0), ImGuiChildFlags_Borders);
    ImGui::PushItemWidth(-150);

    if (ImGui::CollapsingHeader("Output", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::Text("%.0f Hz, latency %d samples", fs, KspacePlugin::kBlock - 1);
        ImGui::ProgressBar(std::min(1.0f, plugin_->meter_in()), ImVec2(-150, 0), "");
        ImGui::SameLine();
        ImGui::TextUnformatted("in");
        ImGui::ProgressBar(std::min(1.0f, plugin_->meter_out()), ImVec2(-150, 0), "");
        ImGui::SameLine();
        ImGui::TextUnformatted("out");
        // Each slider is a host parameter: begin/perform/endEdit for automation.
        struct P { ParamID id; const char* label; float lo, hi; };
        const P ps[] = {{kWet, "Wet", 0.0f, 2.0f}, {kDry, "Dry", 0.0f, 1.0f}, {kOut, "Output gain", 0.0f, 2.0f}};
        for (const P& p : ps) {
            float v = (float)plugin_->param_plain(p.id);
            const bool changed = ImGui::SliderFloat(p.label, &v, p.lo, p.hi, "%.2f");
            if (ImGui::IsItemActivated()) plugin_->edit_param(p.id, v, 0);
            if (changed) plugin_->edit_param(p.id, v, 1);
            if (ImGui::IsItemDeactivated()) plugin_->edit_param(p.id, v, 2);
        }
        bool byp = plugin_->param_plain(kBypass) >= 0.5;
        if (ImGui::Checkbox("Bypass", &byp)) {
            plugin_->edit_param(kBypass, byp ? 1.0 : 0.0, 0);
            plugin_->edit_param(kBypass, byp ? 1.0 : 0.0, 1);
            plugin_->edit_param(kBypass, byp ? 1.0 : 0.0, 2);
        }
    }
    painter.draw_panels(fs);
    ImGui::PopItemWidth();
    ImGui::EndChild();
    ImGui::End();
}

}  // namespace kcvst
