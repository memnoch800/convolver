// K-space convolver, standalone app: the shared painter plus an audio panel
// driving the miniaudio engine.
#include <algorithm>
#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

#include <GLFW/glfw3.h>

#include "engine.h"
#include "image_io.h"
#include "imgui.h"
#include "imgui_impl_glfw.h"
#include "imgui_impl_opengl3.h"
#include "shared/layout.h"
#include "shared/painter.h"
#include "shared/style.h"

static std::vector<std::string> g_dropped;
static void drop_cb(GLFWwindow*, int n, const char** paths) {
    for (int i = 0; i < n; ++i) g_dropped.push_back(paths[i]);
}

static bool is_kspace(const std::string& p) {
    if (p.size() < 4) return false;
    std::string e = p.substr(p.size() - 4);
    for (auto& ch : e) ch = (char)tolower(ch);
    return e == ".cfl" || e == ".hdr";
}

int main() {
    if (!glfwInit()) return 1;
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 0);
    GLFWwindow* win = glfwCreateWindow(1500, 900, "K-space convolver", nullptr, nullptr);
    if (!win) return 1;
    glfwMakeContextCurrent(win);
    glfwSwapInterval(1);
    glfwSetDropCallback(win, drop_cb);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = "kspace_convolver.ini";
    kcui::apply_style();
    ImGui_ImplGlfw_InitForOpenGL(win, true);
    ImGui_ImplOpenGL3_Init("#version 130");

    Engine eng;
    std::mutex eng_mu;
    eng.init_context();
    Engine::Config ecfg;
    kcui::Painter painter([&](const float* h, int n) {
        std::lock_guard<std::mutex> l(eng_mu);
        return !eng.running() || eng.try_load_ir(h, n);
    });
    painter.init_gl();

    char file_in[512] = "";
    const int block_sizes[] = {64, 128, 256, 512};
    int block_idx = 1;
    std::string audio_msg;

    auto restart_audio = [&] {
        std::lock_guard<std::mutex> l(eng_mu);
        ecfg.block_size = block_sizes[block_idx];
        ecfg.file_path = file_in;
        const bool ok = eng.start(ecfg, painter.worker().last_ir());
        audio_msg = ok ? (eng.last_error().empty() ? "audio running" : eng.last_error()) : eng.last_error();
        painter.request_rebuild();  // rebuild at the device's sample rate
    };

    while (!glfwWindowShouldClose(win)) {
        glfwPollEvents();
        for (const std::string& p : g_dropped) {
            if (is_kspace(p) || is_image_path(p)) {
                painter.handle_drop(p);
            } else {
                std::snprintf(file_in, sizeof file_in, "%s", p.c_str());
                audio_msg = "audio file set; choose File input and Start";
            }
        }
        g_dropped.clear();

        const float fs = (float)eng.sample_rate();
        painter.update(fs);

        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();
        painter.handle_shortcuts();
        const ImGuiViewport* vp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(vp->WorkPos);
        ImGui::SetNextWindowSize(vp->WorkSize);
        ImGui::Begin("main", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                         ImGuiWindowFlags_NoBringToFrontOnFocus);
        const float panel_w = kcui::panel_width(vp->WorkSize.x);
        ImGui::BeginChild("views", ImVec2(-panel_w, 0));
        const ImVec2 avail = ImGui::GetContentRegionAvail();
        painter.draw_views(fs, avail.x, avail.y);
        ImGui::EndChild();
        ImGui::SameLine();
        ImGui::BeginChild("panel", ImVec2(0, 0), ImGuiChildFlags_Borders);
        ImGui::PushItemWidth(-150);

        if (ImGui::CollapsingHeader("Audio", ImGuiTreeNodeFlags_DefaultOpen)) {
            int src = ecfg.use_file ? 1 : 0;
            ImGui::RadioButton("Interface input", &src, 0);
            ImGui::SameLine();
            ImGui::RadioButton("File input", &src, 1);
            ecfg.use_file = src == 1;
            auto combo = [](const char* label, int& idx, const std::vector<DeviceEntry>& v) {
                const char* cur = idx < 0 || idx >= (int)v.size() ? "System default" : v[idx].name.c_str();
                if (ImGui::BeginCombo(label, cur)) {
                    if (ImGui::Selectable("System default", idx < 0)) idx = -1;
                    for (int i = 0; i < (int)v.size(); ++i)
                        if (ImGui::Selectable(v[i].name.c_str(), idx == i)) idx = i;
                    ImGui::EndCombo();
                }
            };
            if (!ecfg.use_file) {
                combo("Input device", ecfg.capture_index, eng.capture_devices());
                const char* chs[] = {"Average all", "1", "2", "3", "4", "5", "6", "7", "8"};
                int ch = ecfg.input_channel + 1;
                ImGui::Combo("Input channel", &ch, chs, 9);
                ecfg.input_channel = ch - 1;
            } else {
                ImGui::InputText("Audio file", file_in, sizeof file_in);
                ImGui::TextDisabled("(or drop a .wav / .mp3 / .flac on the window)");
            }
            combo("Output device", ecfg.playback_index, eng.playback_devices());
            const char* bs[] = {"64", "128", "256", "512"};
            ImGui::Combo("Block size", &block_idx, bs, 4);
            ImGui::Checkbox("WASAPI exclusive mode (lower latency)", &ecfg.exclusive);
            if (ImGui::Button(eng.running() ? "Restart audio" : "Start audio")) restart_audio();
            ImGui::SameLine();
            if (ImGui::Button("Stop")) {
                std::lock_guard<std::mutex> l(eng_mu);
                eng.stop();
            }
            ImGui::SameLine();
            if (ImGui::Button("Rescan devices")) eng.refresh_devices();
            ImGui::TextWrapped("%s", eng.status().c_str());
            if (!audio_msg.empty()) ImGui::TextWrapped("%s", audio_msg.c_str());
            ImGui::ProgressBar(std::min(1.0f, eng.in_peak.load()), ImVec2(-150, 0), "");
            ImGui::SameLine();
            ImGui::TextUnformatted("in");
            ImGui::ProgressBar(std::min(1.0f, eng.out_peak.load()), ImVec2(-150, 0), "");
            ImGui::SameLine();
            ImGui::TextUnformatted("out");
            float v = eng.in_gain.load();
            if (ImGui::SliderFloat("Input gain", &v, 0.0f, 8.0f, "%.2f")) eng.in_gain = v;
            v = eng.wet.load();
            if (ImGui::SliderFloat("Wet", &v, 0.0f, 2.0f, "%.2f")) eng.wet = v;
            v = eng.dry.load();
            if (ImGui::SliderFloat("Dry", &v, 0.0f, 1.0f, "%.2f")) eng.dry = v;
            v = eng.out_gain.load();
            if (ImGui::SliderFloat("Output gain", &v, 0.0f, 2.0f, "%.2f")) eng.out_gain = v;
            bool b = eng.bypass.load();
            if (ImGui::Checkbox("Bypass", &b)) eng.bypass = b;
        }
        painter.draw_panels(fs);
        ImGui::PopItemWidth();
        ImGui::EndChild();
        ImGui::End();

        ImGui::Render();
        int w, h;
        glfwGetFramebufferSize(win, &w, &h);
        glViewport(0, 0, w, h);
        glClearColor(0.05f, 0.06f, 0.07f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        glfwSwapBuffers(win);
    }

    {
        std::lock_guard<std::mutex> l(eng_mu);
        eng.stop();
    }
    painter.shutdown_gl();
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    glfwDestroyWindow(win);
    glfwTerminate();
    return 0;
}
