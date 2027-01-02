// K-space convolver, standalone app: the shared painter plus an audio panel
// driving the miniaudio engine.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <GLFW/glfw3.h>

#include "engine.h"
#include "shared/fx_model.h"
#include "midi_in.h"
#include "imgui.h"
#include "imgui_impl_glfw.h"
#include "imgui_impl_opengl3.h"
#include "shared/audio_clip.h"
#include "shared/image_io.h"
#include "shared/painter.h"
#include "shared/style.h"
#include "shared/widgets.h"

static std::vector<std::string> g_dropped;

// Undo / redo straight from GLFW's key events: each press counts once, and
// Ctrl is read from the event itself (its mods), so a quick tap whose Ctrl
// release lands in the same frame as the letter is not lost. Letters follow
// the keyboard layout (GLFW key codes are US positions; on QWERTZ the key
// labelled Z sends GLFW_KEY_Y). Applied in the main loop: +1 redo, -1 undo.
static std::vector<int> g_undo_keys;
static void key_cb(GLFWwindow*, int key, int scancode, int action, int mods) {
    if (action == GLFW_RELEASE || !(mods & GLFW_MOD_CONTROL) || (mods & GLFW_MOD_ALT)) return;
    int c = 0;
    if (key >= GLFW_KEY_A && key <= GLFW_KEY_Z) {
        const char* name = glfwGetKeyName(key, scancode);
        c = (name && name[0] && !name[1]) ? (name[0] | 0x20) : 'a' + (key - GLFW_KEY_A);
    }
    if (c == 'z') g_undo_keys.push_back((mods & GLFW_MOD_SHIFT) ? 1 : -1);
    else if (c == 'y') g_undo_keys.push_back(1);
}
static void drop_cb(GLFWwindow*, int n, const char** paths) {
    for (int i = 0; i < n; ++i) g_dropped.push_back(paths[i]);
}

static bool is_kspace(const std::string& p) {
    if (p.size() < 4) return false;
    std::string e = p.substr(p.size() - 4);
    for (auto& ch : e) ch = (char)tolower(ch);
    return e == ".cfl" || e == ".hdr";
}

// A preset, or a text file with a preset text in it.
static bool is_preset(const std::string& p) {
    std::string e = p.substr(p.find_last_of('.') == std::string::npos ? p.size() : p.find_last_of('.'));
    for (auto& ch : e) ch = (char)tolower((unsigned char)ch);
    return e == ".kcpreset" || e == ".txt";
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
    glfwSetKeyCallback(win, key_cb);  // before ImGui's backend, which chains to it

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = "kspace_convolver.ini";
    kcui::load_fonts();
    kcui::apply_style();
    ImGui_ImplGlfw_InitForOpenGL(win, true);
    ImGui_ImplOpenGL3_Init("#version 130");

    Engine eng;
    std::mutex eng_mu;
    eng.init_context();
    Engine::Config ecfg;
    kcui::LiveRunner* live = nullptr;  // guarded by eng_mu
    kcui::Painter* self = nullptr;     // set below; the worker starts with no job
    kcui::Painter painter([&](const float* h, int n) {
        std::lock_guard<std::mutex> l(eng_mu);
        if (!eng.running()) return true;
        if (live && live->enabled()) return true;  // live mode: resent when it ends
        auto both = eng.both_sides();
        kcui::LiveRunner::canvas_fade(both, (float)eng.sample_rate(), Engine::kConvBlock,
                                      self ? self->worker().fade_ms() : 15.0f);
        return eng.try_load_ir(h, n, self ? self->worker().right_ir() : nullptr);
    });
    self = &painter;
    // Live mode: the second sound (a capture channel or the audio file) as
    // the impulse response, refreshed by this runner's thread.
    auto runner = std::make_unique<kcui::LiveRunner>(
        [&](kcui::LiveRunner& r) {
            std::lock_guard<std::mutex> l(eng_mu);
            auto both = eng.both_sides();
            if (eng.running()) r.step(eng.live_ir(), both, (float)eng.sample_rate(), Engine::kConvBlock);
        },
        [&] { painter.worker().resend(); });
    {
        std::lock_guard<std::mutex> l(eng_mu);
        live = runner.get();
    }
    painter.set_live(runner.get(),
                     {"Interface channel (see Audio)", "Audio file (see Audio)", "Own output (self-convolution)"},
                     [&] { return eng.side_peak.load(); });
    // Effects rack: settings and frames from the UI thread.
    kcui::FxFeeder feeder, feeder_r;
    kcui::fx_new_instance(painter.model().fx);
    painter.set_rack(&eng.rack(), [&](bool) {
        std::lock_guard<std::mutex> l(eng_mu);
        if (!eng.running()) {
            feeder.invalidate();
            return;
        }
        const kcui::CanvasModel& m = painter.model();
        const float bpm = kcui::effective_bpm(m.prm, 0.0f), fs = (float)eng.sample_rate();
        auto& right = eng.right();
        eng.limiter = m.fx.limiter;
        if (!(m.fx.stereo && eng.can_stereo())) {
            if (right.on()) right.stop();
        } else if (!right.on() && right.idle()) {
            int ir_fs = painter.worker().last_fs();
            std::vector<float> ir = painter.worker().last_ir(true);
            if (live && live->enabled()) {
                int lf = 0;
                std::vector<float> snap = live->snapshot(&lf);
                if (!snap.empty()) {
                    ir = std::move(snap);
                    ir_fs = lf;
                }
            }
            if (ir_fs != eng.sample_rate()) ir.clear();
            feeder_r.invalidate();
            right.prepare(ir.data(), (int)ir.size(), false,
                          [&] { return feeder_r.feed(m.fx, bpm, right.rack, fs, eng.rack_max_frame()); });
        }
        feeder.feed(m.fx, bpm, eng.rack(), fs, eng.rack_max_frame());
        if (right.on()) feeder_r.feed(m.fx, bpm, right.rack, fs, eng.rack_max_frame());
    });
    painter.set_mix_handler([&](int which, float v) { (which == 0 ? eng.wet : eng.dry) = v; });
    painter.has_audio_window = true;
    painter.init_gl();

    // MIDI input for MIDI control (driver thread -> painter's queue).
    MidiIn midi;
    std::vector<std::string> midi_devs = MidiIn::devices();
    int midi_idx = -1;
    std::string midi_msg;
    int midi_retry = -1;  // an input that another program holds: tried again every second
    std::atomic<bool> key_hit{false};  // a key came in: start the audio if it is off
    bool audio_stopped = false;        // unless it was stopped on purpose
    auto open_midi = [&](int idx) {
        midi.close();
        if (midi_idx >= 0) painter.release_keys(eng.key_synth());  // e.g. one held while the cable is pulled
        midi_idx = idx;
        midi_msg.clear();
        midi_retry = -1;
        if (idx < 0) return;
        if (!midi.open(idx, [&](const kcui::MidiMsg& msg) {
                // Stamp with the live ring position on arrival, so a grab
                // takes the sound up to this moment.
                kcui::MidiMsg m = msg;
                m.stamped = true;
                m.live_pos = eng.live_ir().position();
                painter.play_midi(m, eng.key_synth(), 0);
                if ((m.status & 0xF0) == 0x90 && m.d2 > 0) {
                    key_hit = true;
                    eng.rack().note_on();
                }
                painter.midi_queue().push(m);
            })) {
            midi_msg = midi_devs[idx] + " is in use by another program, such as your DAW. Close that program or switch "
                                        "the keyboard off there; it then connects here by itself.";
            midi_idx = -1;
            midi_retry = idx;
        } else {
            midi_msg = "MIDI: " + midi_devs[idx];
        }
    };
    // Open a MIDI input automatically: a known instrument (KeyStep) first,
    // otherwise the first device. The sound panel switches it.
    auto auto_midi = [&] {
        int pick = midi_devs.empty() ? -1 : 0;
        for (int i = 0; i < (int)midi_devs.size(); ++i)
            if (midi_devs[i].find("KeyStep") != std::string::npos) {
                pick = i;
                break;
            }
        if (pick >= 0) open_midi(pick);
    };
    auto_midi();
    painter.model().prm.midi_on = true;  // the app: keys sound as soon as a keyboard is there
    // Keyboards plugged in or pulled out later are noticed by themselves.
    auto midi_seen = std::chrono::steady_clock::now();
    auto watch_midi = [&] {
        const auto t = std::chrono::steady_clock::now();
        if (t - midi_seen < std::chrono::seconds(1)) return;
        midi_seen = t;
        std::vector<std::string> now = MidiIn::devices();
        if (now == midi_devs) {
            if (midi_retry >= 0) open_midi(midi_retry);
            return;
        }
        const std::string had = midi_idx >= 0 && midi_idx < (int)midi_devs.size() ? midi_devs[midi_idx] : std::string();
        midi_devs = std::move(now);
        const auto it = std::find(midi_devs.begin(), midi_devs.end(), had);
        if (!had.empty() && it != midi_devs.end()) {
            open_midi((int)(it - midi_devs.begin()));  // numbers may have moved
        } else {
            open_midi(-1);
            auto_midi();
        }
    };

    char file_in[512] = "";
    const int block_sizes[] = {64, 128, 256, 512};
    int block_idx = 1;
    std::string audio_msg;

    auto restart_audio = [&] {
        std::lock_guard<std::mutex> l(eng_mu);
        ecfg.block_size = block_sizes[block_idx];
        ecfg.file_path = file_in;
        audio_stopped = false;
        const bool ok = eng.start(ecfg, painter.worker().last_ir());
        feeder.invalidate();  // a new rack: send everything again
        audio_msg = ok ? (eng.last_error().empty() ? "audio running" : eng.last_error()) : eng.last_error();
        painter.request_rebuild();  // rebuild at the device's sample rate
    };

    {
        kcui::Painter::HomeHost h;
        h.get_levels = [&](float& d, float& w) {
            d = eng.dry.load();
            w = eng.wet.load();
        };
        h.set_levels = [&](float d, float w) {
            eng.dry = d;
            eng.wet = w;
        };
        h.get_test = [&] { return eng.running() ? eng.test_sound().playing() : 0; };
        h.set_test = [&](int k) {
            if (k && !eng.running()) restart_audio();
            if (eng.running()) eng.test_sound().play(k);
        };
        h.audio_problem = [&]() -> std::string {
            if (eng.running()) return std::string();
            return audio_msg.empty() || audio_msg == "audio running" ? "Audio is off." : "Audio is off: " + audio_msg;
        };
        h.fix_audio = [&] {
            restart_audio();
            if (!eng.running()) painter.show_audio_window = true;
        };
        h.keyboard.devices = [&] { return midi_devs; };
        h.keyboard.device = [&] { return midi_idx; };
        h.keyboard.set_device = open_midi;
        h.midi_problem = [&] { return midi_idx < 0 ? midi_msg : std::string(); };
        h.synth = [&] {
            if (!eng.running()) restart_audio();
            return &eng.key_synth();
        };
        painter.set_home(std::move(h));
    }

    while (!glfwWindowShouldClose(win)) {
        glfwPollEvents();
        watch_midi();
        if (key_hit.exchange(false) && !eng.running() && !audio_stopped && painter.plays_notes()) {
            restart_audio();
            if (eng.running()) painter.play_held(eng.key_synth());
            else audio_stopped = true;  // it cannot start: the panel says why, keys do not try again
        }
        // Text fields keep Ctrl+Z / Ctrl+Y for their own editing.
        if (!ImGui::GetIO().WantTextInput)
            for (int k : g_undo_keys) {
                if (k > 0) painter.model().redo();
                else painter.model().undo();
            }
        g_undo_keys.clear();
        for (const std::string& p : g_dropped) {
            // Audio in Audio file mode becomes the response; otherwise it is the input file.
            if (is_kspace(p) || kcui::is_image_file(p) || is_preset(p) ||
                (kcui::is_audio_file(p) && painter.model().prm.ir_source == 1 && !painter.model().prm.live_on)) {
                painter.handle_drop(p);
            } else if (!kcui::is_audio_file(p)) {
                painter.handle_drop(p);  // says that it cannot be used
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
        ecfg.fast_frames = painter.model().fx.fast_frames;
        if (eng.running()) {
            const Engine::Config& run = eng.config();
            if (run.fast_frames != ecfg.fast_frames || Engine::needs_capture(run) != Engine::needs_capture(ecfg) ||
                Engine::needs_file(run) != Engine::needs_file(ecfg) ||
                (ecfg.live && (run.side_source != ecfg.side_source || run.side_channel != ecfg.side_channel)))
                restart_audio();
        }

        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();
        painter.draw_main(fs, [&] {
            {
                int src = ecfg.use_file ? 1 : 0;
                ImGui::RadioButton("Interface input", &src, 0);
                kcui::tip("Process live sound from your audio interface: a mic, an instrument, or another program "
                          "routed in.");
                ImGui::SameLine();
                ImGui::RadioButton("File input", &src, 1);
                kcui::tip("Process an audio file instead of live input; handy for trying settings on a mix or a loop.");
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
                    kcui::tip("The audio interface or device to record from.");
                    const char* chs[] = {"Average all", "1", "2", "3", "4", "5", "6", "7", "8"};
                    int ch = ecfg.input_channel + 1;
                    ImGui::Combo("Input channel", &ch, chs, 9);
                    kcui::tip("Which input of the interface to process. 'Average all' mixes every input to mono.");
                    ecfg.input_channel = ch - 1;
                } else {
                }
                if (ecfg.use_file || (ecfg.live && ecfg.side_source == 1)) {
                    ImGui::InputText("Audio file", file_in, sizeof file_in);
                    kcui::tip("Path to a .wav, .mp3 or .flac file: the main input in File mode, or the second sound "
                              "for live mode. You can also drop a file onto the window.");
                    ImGui::TextDisabled(ecfg.use_file ? "(or drop a .wav / .mp3 / .flac on the window)"
                                                      : "(sidechain for live mode; or drop a file)");
                }
                if (ecfg.live && ecfg.side_source == 0) {
                    const char* chs[] = {"1", "2", "3", "4", "5", "6", "7", "8"};
                    ImGui::Combo("Sidechain channel", &ecfg.side_channel, chs, 8);
                    kcui::tip("Which input of the interface carries the second sound for live mode, e.g. plug a mic "
                              "into input 2 and choose 2.");
                }
                combo("Output device", ecfg.playback_index, eng.playback_devices());
                kcui::tip("Where the processed sound plays: speakers, headphones or interface outputs.");
                const char* bs[] = {"64", "128", "256", "512"};
                ImGui::Combo("Device period", &block_idx, bs, 4);
                kcui::tip("How many samples the audio device handles at a time. This is the only delay the app "
                          "adds (the convolver adds none): 64 = 1.3 ms, 128 = 2.7 ms, 256 = 5.3 ms at 48 kHz. Smaller "
                          "feels more immediate when playing live, but crackles and dropouts are more likely on a busy "
                          "computer.");
                ImGui::Checkbox("WASAPI exclusive mode (lower latency)", &ecfg.exclusive);
                kcui::tip("Take over the audio device and bypass the Windows mixer: lower, steadier delay, but other "
                          "programs can't play through that device while this runs.");
                if (ImGui::Button(eng.running() ? "Restart audio" : "Start audio")) restart_audio();
                kcui::tip("Start audio with the settings above; Restart applies changed devices or period.");
                ImGui::SameLine();
                if (ImGui::Button("Stop")) {
                    audio_stopped = true;
                    std::lock_guard<std::mutex> l(eng_mu);
                    eng.stop();
                }
                kcui::tip("Stop audio processing.");
                ImGui::SameLine();
                if (ImGui::Button("Rescan devices")) {
                    eng.refresh_devices();
                    midi_devs = MidiIn::devices();
                }
                kcui::tip("Look again for audio and MIDI devices, e.g. after plugging something in.");
                if (MidiIn::supported()) {
                    const char* cur = midi_idx < 0 ? "None" : midi_devs[midi_idx].c_str();
                    if (ImGui::BeginCombo("MIDI input", cur)) {
                        if (ImGui::Selectable("None", midi_idx < 0)) open_midi(-1);
                        for (int i = 0; i < (int)midi_devs.size(); ++i)
                            if (ImGui::Selectable(midi_devs[i].c_str(), midi_idx == i)) open_midi(i);
                        ImGui::EndCombo();
                    }
                    kcui::tip("The MIDI keyboard or controller that drives MIDI control (see the MIDI control panel). "
                              "Its Start / Stop messages act as the transport.");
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
                    kcui::tip("Sends 8 clicks to the output and listens on the input. Connect an output "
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
            }
        }, [&] {
            using namespace kcui;
            const float kh = knob_cell_height(), lh = ImGui::GetTextLineHeightWithSpacing();
            auto vmeter = [&](const char* name, float v, const char* help) {
                ImGui::BeginGroup();
                ImGui::TextDisabled("%s", name);
                meter(name, v, ImVec2(14.0f, kh - lh));
                ImGui::EndGroup();
                tip("%s", help);
                ImGui::SameLine();
            };
            vmeter("In", eng.in_peak.load(), "Level coming in. Green is healthy, red is very hot.");
            vmeter("Out", eng.out_peak.load(), "Level going out. Keep it out of the red.");
            auto level = [&](const char* label, std::atomic<float>& a, float lo_db, float hi_db, float def_db, const char* help) {
                KnobOpt o;
                o.def = def_db;
                o.width = 80.0f;
                float db = std::max(lo_db, 20.0f * std::log10(std::max(1e-6f, a.load())));
                if (knob(label, &db, lo_db, hi_db, db <= lo_db + 0.05f ? "off" : "%.1f dB", o))
                    a = db <= lo_db + 0.05f ? 0.0f : std::pow(10.0f, db / 20.0f);
                tip("%s", help);
                ImGui::SameLine();
            };
            ImGui::SameLine(0.0f, 22.0f);
            level("Input", eng.in_gain, -40.0f, 18.0f, 0.0f, "How loud your instrument goes in.");
            {
                KnobOpt o;
                o.width = 80.0f;
                float d = 100.0f * eng.dry.load(), w = 100.0f * eng.wet.load();
                o.def = 100.0f;
                if (knob("Dry", &d, 0.0f, 100.0f, "%.0f%%", o)) eng.dry = d / 100.0f;
                tip("Your own sound, unprocessed.");
                ImGui::SameLine();
                o.def = 70.0f;
                if (knob("Effect", &w, 0.0f, 200.0f, "%.0f%%", o)) eng.wet = w / 100.0f;
                tip("Loudness of the effect.");
                ImGui::SameLine();
            }
            level("Output", eng.out_gain, -60.0f, 6.0f, 20.0f * std::log10(0.7f), "Final volume.");
            ImGui::SameLine(0.0f, 14.0f);
            ImGui::BeginGroup();
            ImGui::Dummy(ImVec2(0.0f, 0.5f * (kh - 34.0f) - 2.0f));
            bool b = eng.bypass.load();
            if (toggle_button("Bypass", &b, ImVec2(100.0f, 34.0f), col::kHot)) eng.bypass = b;
            tip("Hear your instrument without the effect, for comparison.");
            ImGui::EndGroup();
            char info[96];
            if (eng.running()) std::snprintf(info, sizeof info, "%.1f kHz, zero latency", eng.sample_rate() / 1000.0f);
            else std::snprintf(info, sizeof info, "Audio is off");
            nameplate(info, ImGui::GetCursorStartPos().y, kh);
        });

        ImGui::Render();
        int w, h;
        glfwGetFramebufferSize(win, &w, &h);
        glViewport(0, 0, w, h);
        glClearColor(0.106f, 0.114f, 0.129f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        glfwSwapBuffers(win);
        if (const int kind = painter.take_open_request()) {
            std::string path;
            if (kcui::open_file_dialog(nullptr, path, kind)) painter.handle_drop(path);
        }
    }

    midi.close();
    painter.set_live(nullptr, {}, nullptr);
    painter.set_rack(nullptr, nullptr);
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
