// kc_editor_mac.mm - plugin editor on macOS: an NSOpenGLView with its own
// Dear ImGui context, drawing the same shared painter UI as on Windows.
//
// Input is fed to ImGui from this view's own event methods (not the
// imgui_impl_osx backend, whose app-wide event monitor would mix up
// several open editors in one host). Built with ARC.
#define GL_SILENCE_DEPRECATION 1
#import <Cocoa/Cocoa.h>
#import <Carbon/Carbon.h>  // kVK_* key codes
#include <OpenGL/gl3.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <mutex>

#include "kc_editor.h"
#include "kc_plugin.h"
#include "imgui.h"
#include "imgui_impl_opengl3.h"
#include "../desktop/shared/style.h"
#include "../desktop/shared/audio_clip.h"
#include "../resources/version.h"

// Objective-C class names are global per process; a versioned name keeps
// two installed builds (VST3 and AU, or two versions) from clashing.
#define KC_CAT2(a, b) a##b
#define KC_CAT(a, b) KC_CAT2(a, b)
#define KCEditorView KC_CAT(KC_CAT(KC_CAT(KspaceEditorView_, KC_VERSION_MAJOR), _), KC_VERSION_MINOR)

// Key-code table from Dear ImGui's macOS backend (imgui_impl_osx.mm, MIT).
static ImGuiKey kc_key_from_mac(int key_code)
{
    switch (key_code)
    {
        case kVK_ANSI_A: return ImGuiKey_A;
        case kVK_ANSI_S: return ImGuiKey_S;
        case kVK_ANSI_D: return ImGuiKey_D;
        case kVK_ANSI_F: return ImGuiKey_F;
        case kVK_ANSI_H: return ImGuiKey_H;
        case kVK_ANSI_G: return ImGuiKey_G;
        case kVK_ANSI_Z: return ImGuiKey_Z;
        case kVK_ANSI_X: return ImGuiKey_X;
        case kVK_ANSI_C: return ImGuiKey_C;
        case kVK_ANSI_V: return ImGuiKey_V;
        case kVK_ANSI_B: return ImGuiKey_B;
        case kVK_ANSI_Q: return ImGuiKey_Q;
        case kVK_ANSI_W: return ImGuiKey_W;
        case kVK_ANSI_E: return ImGuiKey_E;
        case kVK_ANSI_R: return ImGuiKey_R;
        case kVK_ANSI_Y: return ImGuiKey_Y;
        case kVK_ANSI_T: return ImGuiKey_T;
        case kVK_ANSI_1: return ImGuiKey_1;
        case kVK_ANSI_2: return ImGuiKey_2;
        case kVK_ANSI_3: return ImGuiKey_3;
        case kVK_ANSI_4: return ImGuiKey_4;
        case kVK_ANSI_6: return ImGuiKey_6;
        case kVK_ANSI_5: return ImGuiKey_5;
        case kVK_ANSI_Equal: return ImGuiKey_Equal;
        case kVK_ANSI_9: return ImGuiKey_9;
        case kVK_ANSI_7: return ImGuiKey_7;
        case kVK_ANSI_Minus: return ImGuiKey_Minus;
        case kVK_ANSI_8: return ImGuiKey_8;
        case kVK_ANSI_0: return ImGuiKey_0;
        case kVK_ANSI_RightBracket: return ImGuiKey_RightBracket;
        case kVK_ANSI_O: return ImGuiKey_O;
        case kVK_ANSI_U: return ImGuiKey_U;
        case kVK_ANSI_LeftBracket: return ImGuiKey_LeftBracket;
        case kVK_ANSI_I: return ImGuiKey_I;
        case kVK_ANSI_P: return ImGuiKey_P;
        case kVK_ANSI_L: return ImGuiKey_L;
        case kVK_ANSI_J: return ImGuiKey_J;
        case kVK_ANSI_Quote: return ImGuiKey_Apostrophe;
        case kVK_ANSI_K: return ImGuiKey_K;
        case kVK_ANSI_Semicolon: return ImGuiKey_Semicolon;
        case kVK_ANSI_Backslash: return ImGuiKey_Backslash;
        case kVK_ANSI_Comma: return ImGuiKey_Comma;
        case kVK_ANSI_Slash: return ImGuiKey_Slash;
        case kVK_ANSI_N: return ImGuiKey_N;
        case kVK_ANSI_M: return ImGuiKey_M;
        case kVK_ANSI_Period: return ImGuiKey_Period;
        case kVK_ANSI_Grave: return ImGuiKey_GraveAccent;
        case kVK_ANSI_KeypadDecimal: return ImGuiKey_KeypadDecimal;
        case kVK_ANSI_KeypadMultiply: return ImGuiKey_KeypadMultiply;
        case kVK_ANSI_KeypadPlus: return ImGuiKey_KeypadAdd;
        case kVK_ANSI_KeypadClear: return ImGuiKey_NumLock;
        case kVK_ANSI_KeypadDivide: return ImGuiKey_KeypadDivide;
        case kVK_ANSI_KeypadEnter: return ImGuiKey_KeypadEnter;
        case kVK_ANSI_KeypadMinus: return ImGuiKey_KeypadSubtract;
        case kVK_ANSI_KeypadEquals: return ImGuiKey_KeypadEqual;
        case kVK_ANSI_Keypad0: return ImGuiKey_Keypad0;
        case kVK_ANSI_Keypad1: return ImGuiKey_Keypad1;
        case kVK_ANSI_Keypad2: return ImGuiKey_Keypad2;
        case kVK_ANSI_Keypad3: return ImGuiKey_Keypad3;
        case kVK_ANSI_Keypad4: return ImGuiKey_Keypad4;
        case kVK_ANSI_Keypad5: return ImGuiKey_Keypad5;
        case kVK_ANSI_Keypad6: return ImGuiKey_Keypad6;
        case kVK_ANSI_Keypad7: return ImGuiKey_Keypad7;
        case kVK_ANSI_Keypad8: return ImGuiKey_Keypad8;
        case kVK_ANSI_Keypad9: return ImGuiKey_Keypad9;
        case kVK_Return: return ImGuiKey_Enter;
        case kVK_Tab: return ImGuiKey_Tab;
        case kVK_Space: return ImGuiKey_Space;
        case kVK_Delete: return ImGuiKey_Backspace;
        case kVK_Escape: return ImGuiKey_Escape;
        case kVK_CapsLock: return ImGuiKey_CapsLock;
        case kVK_Control: return ImGuiKey_LeftCtrl;
        case kVK_Shift: return ImGuiKey_LeftShift;
        case kVK_Option: return ImGuiKey_LeftAlt;
        case kVK_Command: return ImGuiKey_LeftSuper;
        case kVK_RightControl: return ImGuiKey_RightCtrl;
        case kVK_RightShift: return ImGuiKey_RightShift;
        case kVK_RightOption: return ImGuiKey_RightAlt;
        case kVK_RightCommand: return ImGuiKey_RightSuper;
//      case kVK_Function: return ImGuiKey_;
//      case kVK_VolumeUp: return ImGuiKey_;
//      case kVK_VolumeDown: return ImGuiKey_;
//      case kVK_Mute: return ImGuiKey_;
        case kVK_F1: return ImGuiKey_F1;
        case kVK_F2: return ImGuiKey_F2;
        case kVK_F3: return ImGuiKey_F3;
        case kVK_F4: return ImGuiKey_F4;
        case kVK_F5: return ImGuiKey_F5;
        case kVK_F6: return ImGuiKey_F6;
        case kVK_F7: return ImGuiKey_F7;
        case kVK_F8: return ImGuiKey_F8;
        case kVK_F9: return ImGuiKey_F9;
        case kVK_F10: return ImGuiKey_F10;
        case kVK_F11: return ImGuiKey_F11;
        case kVK_F12: return ImGuiKey_F12;
        case kVK_F13: return ImGuiKey_F13;
        case kVK_F14: return ImGuiKey_F14;
        case kVK_F15: return ImGuiKey_F15;
        case kVK_F16: return ImGuiKey_F16;
        case kVK_F17: return ImGuiKey_F17;
        case kVK_F18: return ImGuiKey_F18;
        case kVK_F19: return ImGuiKey_F19;
        case kVK_F20: return ImGuiKey_F20;
        case 0x6E: return ImGuiKey_Menu;
        case kVK_Help: return ImGuiKey_Insert;
        case kVK_Home: return ImGuiKey_Home;
        case kVK_PageUp: return ImGuiKey_PageUp;
        case kVK_ForwardDelete: return ImGuiKey_Delete;
        case kVK_End: return ImGuiKey_End;
        case kVK_PageDown: return ImGuiKey_PageDown;
        case kVK_LeftArrow: return ImGuiKey_LeftArrow;
        case kVK_RightArrow: return ImGuiKey_RightArrow;
        case kVK_DownArrow: return ImGuiKey_DownArrow;
        case kVK_UpArrow: return ImGuiKey_UpArrow;
        default: return ImGuiKey_None;
    }
}

using kcvst::KspaceEditor;

@interface KCEditorView : NSOpenGLView {
@public
    KspaceEditor* editor;
    ImGuiContext* imgui;
    NSTimer* timer;
    NSTrackingArea* tracking;
    BOOL gl_ready;
    double last_t;
}
@end

@implementation KCEditorView

- (instancetype)initWithFrame:(NSRect)frame editor:(KspaceEditor*)ed {
    NSOpenGLPixelFormatAttribute attrs[] = {NSOpenGLPFAOpenGLProfile, NSOpenGLProfileVersion3_2Core,
                                            NSOpenGLPFAColorSize, 24, NSOpenGLPFAAlphaSize, 8,
                                            NSOpenGLPFADoubleBuffer, NSOpenGLPFAAccelerated, 0};
    NSOpenGLPixelFormat* pf = [[NSOpenGLPixelFormat alloc] initWithAttributes:attrs];
    self = [super initWithFrame:frame pixelFormat:pf];
    if (self) {
        editor = ed;
        imgui = nullptr;
        gl_ready = NO;
        [self setWantsBestResolutionOpenGLSurface:YES];
        [self registerForDraggedTypes:@[ NSPasteboardTypeFileURL ]];
    }
    return self;
}

- (BOOL)isFlipped { return YES; }
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent*)e { (void)e; return YES; }

- (void)prepareOpenGL {
    [super prepareOpenGL];
    GLint swap = 1;
    [[self openGLContext] setValues:&swap forParameter:NSOpenGLContextParameterSwapInterval];
}

// ImGui context + GL objects, created on first draw (the GL context is current then).
- (void)setupImGui {
    if (gl_ready) return;
    [[self openGLContext] makeCurrentContext];
    imgui = ImGui::CreateContext();
    ImGui::SetCurrentContext(imgui);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.BackendPlatformName = "kc_editor_mac";
    kcui::load_fonts();
    kcui::apply_style();
    ImGui_ImplOpenGL3_Init("#version 150");
    editor->gl_attached();
    gl_ready = YES;
}

- (void)teardown {
    [timer invalidate];
    timer = nil;
    if (gl_ready) {
        [[self openGLContext] makeCurrentContext];
        ImGui::SetCurrentContext(imgui);
        editor->gl_detached();
        ImGui_ImplOpenGL3_Shutdown();
        ImGui::DestroyContext(imgui);
        imgui = nullptr;
        gl_ready = NO;
        [NSOpenGLContext clearCurrentContext];
    }
    editor = nullptr;
}

- (void)startTimer {
    __weak KCEditorView* weak = self;
    timer = [NSTimer timerWithTimeInterval:1.0 / 60.0
                                   repeats:YES
                                     block:^(NSTimer* t) {
                                         (void)t;
                                         [weak setNeedsDisplay:YES];
                                     }];
    [[NSRunLoop currentRunLoop] addTimer:timer forMode:NSRunLoopCommonModes];
}

- (void)reshape {
    [super reshape];
    [[self openGLContext] update];
}

- (void)drawRect:(NSRect)dirty {
    (void)dirty;
    if (!editor) return;
    [self setupImGui];
    [[self openGLContext] makeCurrentContext];
    ImGui::SetCurrentContext(imgui);
    ImGuiIO& io = ImGui::GetIO();
    const NSSize pts = self.bounds.size;
    const NSSize px = [self convertRectToBacking:self.bounds].size;
    io.DisplaySize = ImVec2((float)pts.width, (float)pts.height);
    io.DisplayFramebufferScale =
        ImVec2(pts.width > 0 ? (float)(px.width / pts.width) : 1.0f, pts.height > 0 ? (float)(px.height / pts.height) : 1.0f);
    const double now = [NSDate timeIntervalSinceReferenceDate];
    io.DeltaTime = last_t > 0.0 ? (float)std::max(1e-4, std::min(0.25, now - last_t)) : 1.0f / 60.0f;
    last_t = now;
    editor->render_frame((int)px.width, (int)px.height);
    [[self openGLContext] flushBuffer];
    // "Choose audio file": the modal panel runs after this draw, not inside it.
    if (const int kind = editor->open_requested()) {
        __weak KCEditorView* weak = self;
        dispatch_async(dispatch_get_main_queue(), ^{
            std::string path;
            if (!kcui::open_file_dialog(nullptr, path, kind == 2)) return;
            KCEditorView* v = weak;
            if (v && v->editor) v->editor->drop_file(path.c_str());
        });
    }
}

// ---------------------------------------------------------------- input

- (BOOL)useContext {
    if (!imgui) return NO;
    ImGui::SetCurrentContext(imgui);
    return YES;
}

- (void)updateTrackingAreas {
    if (tracking) [self removeTrackingArea:tracking];
    tracking = [[NSTrackingArea alloc]
        initWithRect:NSZeroRect
             options:NSTrackingMouseMoved | NSTrackingMouseEnteredAndExited | NSTrackingActiveAlways |
                     NSTrackingInVisibleRect
               owner:self
            userInfo:nil];
    [self addTrackingArea:tracking];
    [super updateTrackingAreas];
}

- (void)mousePos:(NSEvent*)e {
    if (![self useContext]) return;
    const NSPoint p = [self convertPoint:[e locationInWindow] fromView:nil];
    ImGui::GetIO().AddMousePosEvent((float)p.x, (float)p.y);
}

- (void)button:(NSEvent*)e down:(bool)down {
    if (![self useContext]) return;
    [self mousePos:e];
    const int b = (int)[e buttonNumber];
    if (b >= 0 && b < ImGuiMouseButton_COUNT) ImGui::GetIO().AddMouseButtonEvent(b, down);
}

- (void)mouseDown:(NSEvent*)e {
    [[self window] makeFirstResponder:self];  // keyboard for text fields and Cmd+Z
    [self button:e down:true];
}
- (void)mouseUp:(NSEvent*)e { [self button:e down:false]; }
- (void)rightMouseDown:(NSEvent*)e {
    [[self window] makeFirstResponder:self];
    [self button:e down:true];
}
- (void)rightMouseUp:(NSEvent*)e { [self button:e down:false]; }
- (void)otherMouseDown:(NSEvent*)e { [self button:e down:true]; }
- (void)otherMouseUp:(NSEvent*)e { [self button:e down:false]; }
- (void)mouseMoved:(NSEvent*)e { [self mousePos:e]; }
- (void)mouseDragged:(NSEvent*)e { [self mousePos:e]; }
- (void)rightMouseDragged:(NSEvent*)e { [self mousePos:e]; }
- (void)otherMouseDragged:(NSEvent*)e { [self mousePos:e]; }
- (void)mouseExited:(NSEvent*)e {
    (void)e;
    if ([self useContext]) ImGui::GetIO().AddMousePosEvent(-FLT_MAX, -FLT_MAX);
}

- (void)scrollWheel:(NSEvent*)e {
    if (![self useContext] || e.phase == NSEventPhaseCancelled) return;
    double dx = [e scrollingDeltaX], dy = [e scrollingDeltaY];
    if ([e hasPreciseScrollingDeltas]) {
        dx *= 0.01;
        dy *= 0.01;
    } else {
        dx *= 0.1;
        dy *= 0.1;
    }
    if (dx != 0.0 || dy != 0.0) ImGui::GetIO().AddMouseWheelEvent((float)dx, (float)dy);
}

- (void)mods:(NSEventModifierFlags)f {
    ImGuiIO& io = ImGui::GetIO();
    io.AddKeyEvent(ImGuiMod_Ctrl, (f & NSEventModifierFlagControl) != 0);
    io.AddKeyEvent(ImGuiMod_Shift, (f & NSEventModifierFlagShift) != 0);
    io.AddKeyEvent(ImGuiMod_Alt, (f & NSEventModifierFlagOption) != 0);
    io.AddKeyEvent(ImGuiMod_Super, (f & NSEventModifierFlagCommand) != 0);  // ImGui maps Cmd to Ctrl
}

- (void)flagsChanged:(NSEvent*)e {
    if ([self useContext]) [self mods:[e modifierFlags]];
}

- (void)keyDown:(NSEvent*)e {
    if (![self useContext]) {
        [super keyDown:e];
        return;
    }
    [self mods:[e modifierFlags]];
    const ImGuiKey k = kc_key_from_mac((int)[e keyCode]);
    if (k != ImGuiKey_None) ImGui::GetIO().AddKeyEvent(k, true);
    if (!([e modifierFlags] & NSEventModifierFlagCommand)) [self interpretKeyEvents:@[ e ]];
}

- (void)keyUp:(NSEvent*)e {
    if (![self useContext]) {
        [super keyUp:e];
        return;
    }
    [self mods:[e modifierFlags]];
    const ImGuiKey k = kc_key_from_mac((int)[e keyCode]);
    if (k != ImGuiKey_None) ImGui::GetIO().AddKeyEvent(k, false);
}

// Text typed into ImGui fields (called by interpretKeyEvents).
- (void)insertText:(id)s {
    if (![self useContext]) return;
    NSString* str = [s isKindOfClass:[NSAttributedString class]] ? [s string] : s;
    ImGui::GetIO().AddInputCharactersUTF8([str UTF8String]);
}
// Keys such as Return, Tab and arrows arrive as commands; ImGui already has them as key events.
- (void)doCommandBySelector:(SEL)sel { (void)sel; }

// Cmd+Z / Cmd+Y while the host has the menu bar: handled here when this view has focus.
- (BOOL)performKeyEquivalent:(NSEvent*)e {
    if ([[self window] firstResponder] != self || ![self useContext]) return NO;
    if (ImGui::GetIO().WantTextInput) return NO;
    NSString* c = [[e charactersIgnoringModifiers] lowercaseString];
    if (([e modifierFlags] & NSEventModifierFlagCommand) && ([c isEqualToString:@"z"] || [c isEqualToString:@"y"])) {
        const bool shift = ([e modifierFlags] & NSEventModifierFlagShift) != 0;
        if (editor) editor->undo_key([c isEqualToString:@"y"] || shift);
        return YES;
    }
    return NO;
}

// ---------------------------------------------------------------- file drop

- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)info {
    (void)info;
    return NSDragOperationCopy;
}

- (BOOL)performDragOperation:(id<NSDraggingInfo>)info {
    NSArray* urls = [[info draggingPasteboard] readObjectsForClasses:@[ [NSURL class] ]
                                                              options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
    if (!editor) return NO;
    for (NSURL* u in urls) editor->drop_file([[u path] UTF8String]);
    return urls.count > 0;
}

@end

// ---------------------------------------------------------------- KspaceEditor (macOS parts)

namespace kcvst {

using namespace Steinberg;

tresult PLUGIN_API KspaceEditor::attached(void* parent, FIDString type) {
    if (isPlatformTypeSupported(type) != kResultTrue || !parent) return kResultFalse;
    const ViewRect& r = getRect();
    KCEditorView* v = [[KCEditorView alloc] initWithFrame:NSMakeRect(0, 0, r.getWidth(), r.getHeight()) editor:this];
    if (!v) return kResultFalse;
    [(__bridge NSView*)parent addSubview:v];
    hwnd_ = (__bridge_retained void*)v;
    plugin_->set_editor_open(true);
    [v startTimer];
    return CPluginView::attached(parent, type);
}

tresult PLUGIN_API KspaceEditor::removed() {
    if (hwnd_) {
        KCEditorView* v = (__bridge_transfer KCEditorView*)hwnd_;
        hwnd_ = nullptr;
        plugin_->set_editor_open(false);
        [v teardown];
        [v removeFromSuperview];
        imgui_ = nullptr;
    }
    return CPluginView::removed();
}

tresult PLUGIN_API KspaceEditor::onSize(ViewRect* r) {
    if (hwnd_) {
        KCEditorView* v = (__bridge KCEditorView*)hwnd_;
        [v setFrame:NSMakeRect(0, 0, r->getWidth(), r->getHeight())];
    }
    return CPluginView::onSize(r);
}

long long KspaceEditor::handle_message(void*, unsigned, unsigned long long, long long, bool&) { return 0; }

void KspaceEditor::render() {
    if (hwnd_) [(__bridge KCEditorView*)hwnd_ setNeedsDisplay:YES];
}

void KspaceEditor::gl_attached() {
    imgui_ = ImGui::GetCurrentContext();
    plugin_->painter().init_gl();
}

void KspaceEditor::gl_detached() { plugin_->painter().shutdown_gl(); }

void KspaceEditor::render_frame(int fb_w, int fb_h) {
    const float fs = plugin_->sample_rate();
    std::lock_guard<std::recursive_mutex> ul(plugin_->ui_mutex());
    plugin_->painter().update(fs);
    ImGui_ImplOpenGL3_NewFrame();
    ImGui::NewFrame();
    draw();
    ImGui::Render();
    glViewport(0, 0, fb_w, fb_h);
    glClearColor(0.106f, 0.114f, 0.129f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
}

int KspaceEditor::open_requested() { return plugin_->painter().take_open_request(); }

void KspaceEditor::undo_key(bool redo) {
    if (redo) plugin_->painter().key_redo();
    else plugin_->painter().key_undo();
}

void KspaceEditor::drop_file(const char* path) {
    std::lock_guard<std::recursive_mutex> ul(plugin_->ui_mutex());
    plugin_->painter().handle_drop(path);
}

}  // namespace kcvst
