// K-space convolver, standalone app: the shared painter plus an audio panel
// driving the miniaudio engine.
#include <algorithm>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <GLFW/glfw3.h>

#include "engine.h"
#include "midi_in.h"
#include "imgui.h"
#include "imgui_impl_glfw.h"
#include "imgui_impl_opengl3.h"
#include "shared/image_io.h"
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
    kcui::LiveRunner* live = nullptr;  // guarded by eng_mu
    kcui::Painter painter([&](const float* h, int n) {
        std::lock_guard<std::mutex> l(eng_mu);
        if (!eng.running()) return true;
        if (live && live->enabled()) return true;  // live mode: resent when it ends
        kcui::LiveRunner::canvas_fade(eng.switcher(), (float)eng.sample_rate(), Engine::kConvBlock);
        return eng.try_load_ir(h, n);
    });
    // Live mode: the second sound (a capture channel or the audio file) as
    // the impulse response, refreshed by this runner's thread.
    auto runner = std::make_unique<kcui::LiveRunner>(
        [&](kcui::LiveRunner& r) {
            std::lock_guard<std::mutex> l(eng_mu);
            if (eng.running()) r.step(eng.live_ir(), eng.switcher(), (float)eng.sample_rate(), Engine::kConvBlock);
        },
        [&] { painter.worker().resend(); });
    {
        std::lock_guard<std::mutex> l(eng_mu);
        live = runner.get();
    }
    painter.set_live(runner.get(), {"Interface channel (see Audio)", "Audio file (see Audio)"},
                     [&] { return eng.side_peak.load(); });
    painter.set_mix_handler([&](int which, float v) { (which == 0 ? eng.wet : eng.dry) = v; });
    painter.init_gl();

    // MIDI input for MIDI control (driver thread -> painter's queue).
    MidiIn midi;
    std::vector<std::string> midi_devs = MidiIn::devices();
    int midi_idx = -1;
    std::string midi_msg;
    auto open_midi = [&](int idx) {
        midi.close();
        midi_idx = idx;
        if (idx < 0) return;
        if (!midi.open(idx, [&](const kcui::MidiMsg& msg) {
                // Stamp with the live ring position on arrival, so a grab
                // takes the sound up to this moment.
                kcui::MidiMsg m = msg;
                m.stamped = true;
                m.live_pos = eng.live_ir().position();
                painter.midi_queue().push(m);
            })) {
            midi_msg = midi.error();
            midi_idx = -1;
        } else {
            midi_msg = "MIDI: " + midi_devs[idx];
        }
    };
    // Open a MIDI input automatically: a known instrument (KeyStep) first,
    // otherwise the first device. The Audio panel switches it.
    {
        int pick = midi_devs.empty() ? -1 : 0;
        for (int i = 0; i < (int)midi_devs.size(); ++i)
            if (midi_devs[i].find("KeyStep") != std::string::npos) {
                pick = i;
                break;
            }
        if (pick >= 0) open_midi(pick);
    }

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
            if (is_kspace(p) || kcui::is_image_file(p)) {
                painter.handle_drop(p);
            } else {
                std::snprintf(file_in, sizeof file_in, "%s", p.c_str());
                audio_msg = "audio file set; choose File input and Start";
            }
        }
        g_dropped.clear();

        const float fs = (float)eng.sample_rate();
        painter.update(fs);
        // Live mode may need the capture device or the file opened: restart
        // the audio when what it needs changes.
        ecfg.live = painter.model().prm.live_on;
        ecfg.side_source = painter.model().prm.live_source;
        if (eng.running()) {
            const Engine::Config& run = eng.config();
            if (Engine::needs_capture(run) != Engine::needs_capture(ecfg) ||
                Engine::needs_file(run) != Engine::needs_file(ecfg) ||
                (ecfg.live && (run.side_source != ecfg.side_source || run.side_channel != ecfg.side_channel)))
                restart_audio();
        }

        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();
        painter.handle_shortcuts();
        painter.draw_main(fs, [&] {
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
                }
                if (ecfg.use_file || (ecfg.live && ecfg.side_source == 1)) {
                    ImGui::InputText("Audio file", file_in, sizeof file_in);
                    ImGui::TextDisabled(ecfg.use_file ? "(or drop a .wav / .mp3 / .flac on the window)"
                                                      : "(sidechain for live mode; or drop a file)");
                }
                if (ecfg.live && ecfg.side_source == 0) {
                    const char* chs[] = {"1", "2", "3", "4", "5", "6", "7", "8"};
                    ImGui::Combo("Sidechain channel", &ecfg.side_channel, chs, 8);
                    ImGui::SetItemTooltip("Capture channel used as the live impulse response.");
                }
                combo("Output device", ecfg.playback_index, eng.playback_devices());
                const char* bs[] = {"64", "128", "256", "512"};
                ImGui::Combo("Device period", &block_idx, bs, 4);
                ImGui::SetItemTooltip("Samples per audio callback: the only latency (the convolver adds none). "
                                      "Smaller = lower latency, more risk of dropouts.");
                ImGui::Checkbox("WASAPI exclusive mode (lower latency)", &ecfg.exclusive);
                if (ImGui::Button(eng.running() ? "Restart audio" : "Start audio")) restart_audio();
                ImGui::SameLine();
                if (ImGui::Button("Stop")) {
                    std::lock_guard<std::mutex> l(eng_mu);
                    eng.stop();
                }
                ImGui::SameLine();
                if (ImGui::Button("Rescan devices")) {
                    eng.refresh_devices();
                    midi_devs = MidiIn::devices();
                }
                if (MidiIn::supported()) {
                    const char* cur = midi_idx < 0 ? "None" : midi_devs[midi_idx].c_str();
                    if (ImGui::BeginCombo("MIDI input", cur)) {
                        if (ImGui::Selectable("None", midi_idx < 0)) open_midi(-1);
                        for (int i = 0; i < (int)midi_devs.size(); ++i)
                            if (ImGui::Selectable(midi_devs[i].c_str(), midi_idx == i)) open_midi(i);
                        ImGui::EndCombo();
                    }
                    ImGui::SetItemTooltip("For MIDI control (any instrument). Transport: MIDI Start / Stop.");
                } else {
                    ImGui::TextDisabled("MIDI input: Windows only in this build");
                }
                if (!midi_msg.empty()) ImGui::TextDisabled("%s", midi_msg.c_str());
                ImGui::TextWrapped("%s", eng.status().c_str());
                {
                    const bool can = eng.running() && !eng.config().use_file && !eng.measuring();
                    ImGui::BeginDisabled(!can);
                    if (ImGui::Button("Measure latency (loopback)")) eng.start_measure();
                    ImGui::EndDisabled();
                    ImGui::SetItemTooltip("Sends 8 clicks to the output and listens on the input. Connect an output "
                                          "to the input with a cable (or hold a mic to the speaker), turn monitoring "
                                          "and speakers down first. Gives the full round trip: converters, driver "
                                          "buffers and this app. Needs interface input, not file input.");
                    const std::string mt = eng.measure_text();
                    if (!mt.empty()) {
                        ImGui::SameLine();
                        ImGui::TextWrapped("%s", mt.c_str());
                    }
                }
                if (!audio_msg.empty()) ImGui::TextWrapped("%s", audio_msg.c_str());
                ImGui::ProgressBar(std::min(1.0f, eng.in_peak.load()), ImVec2(ImGui::CalcItemWidth(), 0), "");
                ImGui::SameLine();
                ImGui::TextUnformatted("in");
                ImGui::ProgressBar(std::min(1.0f, eng.out_peak.load()), ImVec2(ImGui::CalcItemWidth(), 0), "");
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
        });

        ImGui::Render();
        int w, h;
        glfwGetFramebufferSize(win, &w, &h);
        glViewport(0, 0, w, h);
        glClearColor(0.05f, 0.06f, 0.07f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        glfwSwapBuffers(win);
    }

    midi.close();
    painter.set_live(nullptr, {}, nullptr);
    {
        std::lock_guard<std::mutex> l(eng_mu);
        live = nullptr;
    }
    runner.reset();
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
