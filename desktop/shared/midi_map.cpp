#include "midi_map.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "presets.h"

namespace kcui {

// ---------------------------------------------------------------- tables
const MidiActionInfo& midi_action_info(int a) {
    static const MidiActionInfo t[kActCount] = {
        {"", "(nothing)", kKindNone, 0, 1, false, "", "Does nothing."},
        {"Keys", "Keys: grab + freeze the sidechain (live)", kKindKeys, 60, 0, false, "root",
         "Holding a key grabs the second sound now and freezes it; the key's distance from the root note "
         "plays the snapshot faster or slower (root = as heard). Releasing all keys follows the sound again."},
        {"Keys", "Keys: paint notes / steps (canvas)", kKindKeys, 48, 0, false, "root",
         "Spectrogram mapping: paints the note at the step cursor (held keys stack into chords; the next key "
         "moves on a step). Raster mappings: the key's distance from the root is a step; the key toggles an "
         "echo there. Velocity sets the level."},
        {"Hold", "Freeze while held (live)", kKindHold, 0, 1, false, "", "Keeps the current snapshot while held."},
        {"Hold", "Tie: hold the step cursor while held", kKindHold, 0, 1, false, "",
         "Notes stack on the same step while held."},
        {"Live", "Live mode on", kKindTrigger, 0, 1, false, "", "Use the sidechain as the impulse response."},
        {"Live", "Live mode off (canvas back)", kKindTrigger, 0, 1, false, "", ""},
        {"Live", "Live mode on / off", kKindTrigger, 0, 1, false, "", ""},
        {"Live", "Grab + latch freeze (press again: release)", kKindTrigger, 0, 1, false, "", ""},
        {"Live", "Grab a snapshot now", kKindTrigger, 0, 1, false, "", ""},
        {"Edit", "Undo", kKindTrigger, 0, 1, false, "", ""},
        {"Edit", "Redo", kKindTrigger, 0, 1, false, "", ""},
        {"Steps", "Step cursor to the start", kKindTrigger, 0, 1, false, "", ""},
        {"Steps", "Step cursor forward", kKindTrigger, 0, 1, false, "", ""},
        {"Steps", "Step cursor back", kKindTrigger, 0, 1, false, "", ""},
        {"Edit", "Erase mode on / off (keys remove)", kKindTrigger, 0, 1, false, "", ""},
        {"Edit", "Clear the paint layer", kKindTrigger, 0, 1, false, "", ""},
        {"Presets", "Next library preset", kKindTrigger, 0, 1, false, "", ""},
        {"Presets", "Previous library preset", kKindTrigger, 0, 1, false, "", ""},
        {"Mix", "Wet", kKindValue, 0, 2, false, "x", ""},
        {"Mix", "Dry", kKindValue, 0, 1, false, "x", ""},
        {"Live", "Window", kKindValue, 10, 2000, true, "ms", "Length of each snapshot."},
        {"Live", "Update", kKindValue, 10, 2000, true, "ms", "Time between snapshots."},
        {"Live", "Crossfade", kKindValue, 3, 1000, true, "ms", ""},
        {"Live", "Silence gate", kKindValue, -100, -10, false, "dB", ""},
        {"Live", "Edge fade", kKindValue, 0, 50, false, "ms", ""},
        {"Live", "Snapshot pitch (bend)", kKindValue, -2, 2, false, "semitones",
         "Added to the keys' pitch; centre = 0 for a pitch bend between -lo and hi."},
        {"Canvas", "Decay", kKindValue, 0, 10, false, "s", "0 = off."},
        {"Canvas", "Pre-delay", kKindValue, 0, 500, false, "ms", ""},
        {"Canvas", "Background level", kKindValue, 0, 1, false, "", ""},
        {"Canvas", "Duration / spacing (follows the mapping)", kKindValue, 0, 1, false, "",
         "Spectrogram: duration 0.25-10 s; raster: cell spacing 1-4800 samples, or the note value when "
         "tempo-synced."},
        {"Canvas", "Spectrogram duration", kKindValue, 0.25f, 10, true, "s", ""},
        {"Canvas", "Cell spacing", kKindValue, 1, 4800, true, "samples", ""},
        {"Canvas", "Note value (1/32 .. 1/4)", kKindValue, 0, 1, false, "", ""},
        {"Brush", "Brush / note level", kKindValue, -60, 0, false, "dB", ""},
        {"Brush", "Brush radius", kKindValue, 0.5f, 30, true, "cells", ""},
        {"Canvas", "Sonified carrier", kKindValue, 0, 16000, false, "Hz", ""},
        {"Presets", "Library preset (by value)", kKindValue, 0, 15, false, "#",
         "Loads library preset round(value) when it changes."},
        {"Steps", "Step cursor flick (centre-return strip / bend)", kKindFlick, 0, 1, false, "",
         "Past 3/4 moves the cursor forward, under 1/4 back; return to the centre to flick again."},
        {"Keys", "Keys: play the canvas at the key's pitch (synth)", kKindKeys, 0, 0, false, "transpose",
         "Echoes and Texture mappings: each key sets the cell spacing so one canvas row lasts one cycle of "
         "that note, so whatever you play through the canvas rings at the key's pitch (A4 = 440 Hz). Notes "
         "above the highest one the grid can reach play an octave (or more) lower: fewer steps per row "
         "reach higher. Raise Change smoothing so note changes glide instead of click."},
        {"Canvas", "Change smoothing", kKindValue, 5, 500, true, "ms",
         "How long the sound takes to blend into a new response after any canvas change."},
        {"Rack", "Macro 1", kKindValue, 0, 1, false, "",
         "Effects rack macro 1. Route it to any stage parameter in the rack's modulation matrix."},
        {"Rack", "Macro 2", kKindValue, 0, 1, false, "", "Effects rack macro 2 (see the modulation matrix)."},
        {"Rack", "Macro 3", kKindValue, 0, 1, false, "", "Effects rack macro 3 (see the modulation matrix)."},
        {"Rack", "Macro 4", kKindValue, 0, 1, false, "", "Effects rack macro 4 (see the modulation matrix)."},
        {"Rack", "Feedback loop on / off", kKindTrigger, 0, 1, false, "", "Toggles the rack's feedback loop."},
        {"Rack", "Feedback amount", kKindValue, 0, 1.1f, false, "",
         "Gain around the rack's feedback loop. Above 1 it rings on its own, held back by its drive."},
        {"Keys", "Keys: play notes through the effect", kKindKeys, 0, 0, false, "transpose",
         "Each key plays a plucked string that goes through the canvas and the pedals like your own sound. The "
         "sustain pedal holds the notes."},
        {"Rack", "Scene 1", kKindTrigger, 0, 1, false, "", "Glides the pedalboard to scene 1."},
        {"Rack", "Scene 2", kKindTrigger, 0, 1, false, "", "Glides the pedalboard to scene 2."},
        {"Rack", "Scene 3", kKindTrigger, 0, 1, false, "", "Glides the pedalboard to scene 3."},
        {"Rack", "Scene 4", kKindTrigger, 0, 1, false, "", "Glides the pedalboard to scene 4."},
        {"Rack", "Scene knob", kKindValue, 0, 1, false, "", "Blends between the stored scenes, like the Scene knob."},
    };
    return t[a >= 0 && a < kActCount ? a : 0];
}

const char* midi_source_name(int s) {
    static const char* n[kSrcCount] = {"Keys (range)", "Note",           "CC",       "Pitch bend",
                                       "Aftertouch",   "Velocity",       "Program",  "Start",
                                       "Stop",         "Record"};
    return s >= 0 && s < kSrcCount ? n[s] : "?";
}

std::string midi_note_name(int note) {
    static const char* n[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    note = std::clamp(note, 0, 127);
    return std::string(n[note % 12]) + std::to_string(note / 12 - 2);
}

std::string midi_describe(const MidiMsg& m) {
    char b[96];
    const int type = m.status & 0xF0, ch = (m.status & 15) + 1;
    if (m.status >= 0xF8) {
        const char* t = m.status == kMidiStart ? "Start" : m.status == kMidiContinue ? "Continue"
                        : m.status == kMidiStop ? "Stop" : m.status == kMidiRecord ? "Record" : "Real-time";
        return t;
    }
    switch (type) {
        case 0x90:
            if (m.d2 > 0) {
                std::snprintf(b, sizeof b, "Note on  %-4s (%3d) vel %3d  ch %d", midi_note_name(m.d1).c_str(), m.d1,
                              m.d2, ch);
                return b;
            }
            [[fallthrough]];
        case 0x80:
            std::snprintf(b, sizeof b, "Note off %-4s (%3d)          ch %d", midi_note_name(m.d1).c_str(), m.d1, ch);
            return b;
        case 0xB0: std::snprintf(b, sizeof b, "CC %3d = %3d              ch %d", m.d1, m.d2, ch); return b;
        case 0xE0: {
            const int v = (m.d2 << 7 | m.d1) - 8192;
            std::snprintf(b, sizeof b, "Pitch bend %+5d           ch %d", v, ch);
            return b;
        }
        case 0xD0: std::snprintf(b, sizeof b, "Aftertouch %3d            ch %d", m.d1, ch); return b;
        case 0xA0:
            std::snprintf(b, sizeof b, "Poly aftertouch %s %3d   ch %d", midi_note_name(m.d1).c_str(), m.d2, ch);
            return b;
        case 0xC0: std::snprintf(b, sizeof b, "Program %3d               ch %d", m.d1 + 1, ch); return b;
        default: std::snprintf(b, sizeof b, "Status %02X %02X %02X", m.status, m.d1, m.d2); return b;
    }
}

MidiBinding midi_binding_for(int src, int num, int action) {
    const MidiActionInfo& a = midi_action_info(action);
    MidiBinding b;
    b.src = src;
    b.num = num;
    b.num2 = src == kSrcKeys ? 127 : num;
    if (src == kSrcKeys) b.num = 0;
    b.action = action;
    b.lo = a.lo;
    b.hi = a.hi;
    return b;
}

namespace {
MidiBinding bind(int src, int num, int action, float lo = NAN, float hi = NAN) {
    MidiBinding b = midi_binding_for(src, num, action);
    if (!std::isnan(lo)) b.lo = lo;
    if (!std::isnan(hi)) b.hi = hi;
    return b;
}
}  // namespace

MidiMap keystep_mapping(int mode, const int cc[4]) {
    MidiMap m;
    if (mode == 0) {
        m.name = "KeyStep 37: another instrument (live)";
        m.b = {bind(kSrcKeys, 0, kActKeysGrab, 60),
               bind(kSrcVelocity, 0, kActWet, 0.2f, 1.8f),
               bind(kSrcPressure, 0, kActLiveEdge),
               bind(kSrcBend, 0, kActLivePitch),
               bind(kSrcCC, 1, kActLiveWindow),
               bind(kSrcCC, cc[0], kActLiveUpdate),
               bind(kSrcCC, cc[1], kActLiveFade),
               bind(kSrcCC, cc[2], kActLiveGate),
               bind(kSrcCC, cc[3], kActDry),
               bind(kSrcCC, 64, kActFreezeHold),
               bind(kSrcStart, 0, kActLiveOn),
               bind(kSrcStop, 0, kActLiveOff),
               bind(kSrcRecord, 0, kActGrabLatch)};
    } else {
        m.name = "KeyStep 37: image / canvas";
        m.b = {bind(kSrcKeys, 0, kActKeysPaint, 48),
               bind(kSrcPressure, 0, kActDry),
               bind(kSrcBend, 0, kActCursorFlick),
               bind(kSrcCC, 1, kActBgLevel),
               bind(kSrcCC, cc[0], kActDecay),
               bind(kSrcCC, cc[1], kActPredelay),
               bind(kSrcCC, cc[2], kActSpacingAuto),
               bind(kSrcCC, cc[3], kActWet),
               bind(kSrcCC, 64, kActTieHold),
               bind(kSrcStart, 0, kActCursorStart),
               bind(kSrcStop, 0, kActUndo),
               bind(kSrcRecord, 0, kActEraseToggle)};
    }
    return m;
}

static const char* kPresetNames[] = {
    "Keyboard: paint the canvas",
    "Keyboard: play another instrument (live)",
    "KeyStep 37: image / canvas",
    "KeyStep 37: another instrument (live)",
    "Pad controller (notes 36-43)",
    "Keyboard: play the canvas as a synth",
    "Empty",
    "Effects rack: macros and feedback (CC 20-24)",
    "Keyboard: play notes through the effect",
};
static const char* kPresetHelp[] = {
    "Any MIDI keyboard. Keys paint notes or steps, velocity = level, pitch bend flicks the step cursor, mod "
    "wheel (CC 1) = background level, volume (CC 7) = wet, sustain = tie. Start / Stop = cursor to start / undo.",
    "Any MIDI keyboard with a sidechain. Keys grab and freeze the second sound at a pitch (C3 = as heard), "
    "velocity = wet, pitch bend +-2 semitones, mod wheel = window, volume (CC 7) = dry, sustain = freeze. "
    "Start / Stop = live on / off.",
    "Arturia KeyStep 37, canvas. Knobs assumed at CC 74, 71, 76, 77 (decay, pre-delay, spacing, wet): learn "
    "them if yours differ. Pitch strip flicks the cursor, mod strip = background, sustain = tie.",
    "Arturia KeyStep 37 with a sidechain. Knobs assumed at CC 74, 71, 76, 77 (update, crossfade, gate, dry). "
    "Pitch strip bends the snapshot, mod strip = window, aftertouch = edge fade, sustain = freeze.",
    "Eight pads sending notes 36-43 (most pad controllers' first bank): undo, redo, grab, live on/off, "
    "cursor to start, erase mode, previous / next library preset.",
    "Any MIDI keyboard, Echoes or Texture mapping. Keys set the pitch the canvas rings at, so anything you "
    "play through it becomes a synth voice at that note. Mod wheel (CC 1) = change smoothing (glide), "
    "volume (CC 7) = wet, CC 74 = decay.",
    "No bindings: add your own, or learn them.",
    "Effects rack: CC 20-23 = macros 1-4, CC 24 = feedback amount, note 36 (C2) toggles the feedback loop. "
    "Route the macros to stage parameters in the rack's modulation matrix.",
    "Any MIDI keyboard. Every key plays a plucked string through the canvas and the pedals; sustain holds it. Mod "
    "wheel (CC 1) and volume (CC 7) = effect level, CC 74 = length, CC 71 = pre-delay.",
};

int midi_preset_count() { return (int)(sizeof kPresetNames / sizeof kPresetNames[0]); }
const char* midi_preset_name(int i) { return i >= 0 && i < midi_preset_count() ? kPresetNames[i] : ""; }
const char* midi_preset_help(int i) { return i >= 0 && i < midi_preset_count() ? kPresetHelp[i] : ""; }

MidiMap midi_preset(int i) {
    const int ks_cc[4] = {74, 71, 76, 77};
    MidiMap m;
    m.name = midi_preset_name(i);
    switch (i) {
        case 0:
            m.b = {bind(kSrcKeys, 0, kActKeysPaint, 48),
                   bind(kSrcBend, 0, kActCursorFlick),
                   bind(kSrcCC, 1, kActBgLevel),
                   bind(kSrcCC, 7, kActWet),
                   bind(kSrcCC, 64, kActTieHold),
                   bind(kSrcStart, 0, kActCursorStart),
                   bind(kSrcStop, 0, kActUndo)};
            break;
        case 1:
            m.b = {bind(kSrcKeys, 0, kActKeysGrab, 60),
                   bind(kSrcVelocity, 0, kActWet, 0.2f, 1.8f),
                   bind(kSrcBend, 0, kActLivePitch),
                   bind(kSrcCC, 1, kActLiveWindow),
                   bind(kSrcCC, 7, kActDry),
                   bind(kSrcCC, 64, kActFreezeHold),
                   bind(kSrcStart, 0, kActLiveOn),
                   bind(kSrcStop, 0, kActLiveOff)};
            break;
        case 2: m = keystep_mapping(1, ks_cc); break;
        case 3: m = keystep_mapping(0, ks_cc); break;
        case 4: {
            const int acts[8] = {kActUndo,        kActRedo,        kActGrab,       kActLiveToggle,
                                 kActCursorStart, kActEraseToggle, kActPresetPrev, kActPresetNext};
            for (int k = 0; k < 8; ++k) m.b.push_back(bind(kSrcNote, 36 + k, acts[k]));
            break;
        }
        case 5:
            m.b = {bind(kSrcKeys, 0, kActKeysPitch, 0),
                   bind(kSrcCC, 1, kActCanvasFade, 15.0f, 300.0f),
                   bind(kSrcCC, 7, kActWet),
                   bind(kSrcCC, 74, kActDecay, 0.0f, 3.0f)};
            break;
        case 7:
            m.b = {bind(kSrcCC, 20, kActMacro1), bind(kSrcCC, 21, kActMacro2), bind(kSrcCC, 22, kActMacro3),
                   bind(kSrcCC, 23, kActMacro4), bind(kSrcCC, 24, kActFeedbackAmt, 0.0f, 1.1f),
                   bind(kSrcNote, 36, kActFeedbackOn)};
            break;
        case 8:
            m.b = {bind(kSrcKeys, 0, kActKeysPlay, 0), bind(kSrcCC, 1, kActWet), bind(kSrcCC, 7, kActWet),
                   bind(kSrcCC, 74, kActDecay, 0.0f, 3.0f), bind(kSrcCC, 71, kActPredelay)};
            break;
        default: break;
    }
    return m;
}

void midi_setup_steps(CanvasModel& m) {
    if (m.prm.mapping == 2) {
        m.prm.spec_snap = true;
        return;
    }
    m.prm.cells_per_row = 16;
    m.prm.tempo_sync = true;
    m.prm.note_div = 16;
}

MidiMap default_midi_map() { return midi_preset(8); }

std::string key_pitch(Params& p, int note, float fs, float host_bpm) {
    char buf[200];
    if (p.mapping == 2) return "key pitch: use the Echoes or Texture mapping (Tones has its own pitches)";
    const double f0 = 440.0 * std::pow(2.0, (note - 69) / 12.0);
    p.tempo_sync = false;
    kc::KGrid g;
    g.nx = NX;
    g.ny = NY;
    const kc::CellLayout lay = cell_layout(p, fs, host_bpm);
    const int cols = std::max(1, kc::layout_cols(g, lay));
    // One row (cols cells) per cycle; sonified cells last longer than the spacing.
    const double ratio = cell_period(p, fs, host_bpm) / std::max(1e-6f, cell_spacing(p, fs, host_bpm));
    double f = f0, d = fs / (f * cols * ratio);
    int down = 0;
    while (d < 1.0 && down < 10) {  // the spacing cannot go below one sample
        f *= 0.5;
        d *= 2.0;
        ++down;
    }
    p.cell_samples = (float)std::min(d, 0.1 * fs);
    std::snprintf(buf, sizeof buf, "pitch %s (%.1f Hz)%s", midi_note_name(note).c_str(), f,
                  down ? ", octave(s) down: fewer steps per row reach higher" : "");
    return buf;
}

// ---------------------------------------------------------------- mapper
void MidiMapper::grow(std::size_t n) {
    if (value.size() < n) {
        value.resize(n, 0.0f);
        moved.resize(n, Clock::time_point());
        prev_.resize(n, 0.0f);
        flick_.resize(n, 0);
        hold_on_.resize(n, 0);
    }
}

void MidiMapper::reset(const MidiHost& h) {
    held_grab_ = held_paint_ = freeze_holds_ = tie_holds_ = 0;
    latch = false;
    advance_ = false;
    bend_semis_ = 0.0f;
    std::fill(prev_.begin(), prev_.end(), 0.0f);
    std::fill(flick_.begin(), flick_.end(), 0);
    std::fill(hold_on_.begin(), hold_on_.end(), 0);
    freeze_on_ = false;
    if (h.live) {
        h.live->set_freeze(false);
        h.live->set_rate(1.0f);
    }
}

void MidiMapper::live_rate(const MidiHost& h) {
    if (!h.live) return;
    const float semis = (held_grab_ > 0 ? (float)(last_note_ - root_) : 0.0f) + bend_semis_;
    h.live->set_rate(std::clamp(std::pow(2.0f, semis / 12.0f), 0.25f, 4.0f));
}

void MidiMapper::update_freeze(const MidiHost& h) {
    freeze_on_ = held_grab_ > 0 || freeze_holds_ > 0 || latch;
    if (h.live) h.live->set_freeze(freeze_on_);
}

void MidiMapper::step_cursor(int dir, CanvasModel& m) {
    if (m.prm.mapping == 2) {
        int x0, x1;
        m.beat_columns((float)cursor_x, &x0, &x1);
        if (dir > 0) {
            cursor_x = x1 + 1 >= NX ? 0 : x1 + 1;
        } else {
            const int prev = x0 - 1 < 0 ? NX - 1 : x0 - 1;
            m.beat_columns((float)prev, &x0, &x1);
            cursor_x = x0;
        }
    } else {
        raster_offset += dir;
    }
    advance_ = false;
}

void MidiMapper::value_action(int a, float x, CanvasModel& m, const MidiHost& h) {
    Params& p = m.prm;
    char buf[128];
    buf[0] = 0;
    switch (a) {
        case kActWet: if (h.set_mix) h.set_mix(0, x); std::snprintf(buf, sizeof buf, "wet %.2f", x); break;
        case kActDry: if (h.set_mix) h.set_mix(1, x); std::snprintf(buf, sizeof buf, "dry %.2f", x); break;
        case kActLiveWindow: p.live_window_ms = x; std::snprintf(buf, sizeof buf, "window %.0f ms", x); break;
        case kActLiveUpdate: p.live_update_ms = x; std::snprintf(buf, sizeof buf, "update %.0f ms", x); break;
        case kActLiveFade: p.live_fade_ms = x; std::snprintf(buf, sizeof buf, "crossfade %.0f ms", x); break;
        case kActLiveGate: p.live_gate_db = x; std::snprintf(buf, sizeof buf, "silence gate %.0f dB", x); break;
        case kActLiveEdge: p.live_edge_ms = x; std::snprintf(buf, sizeof buf, "edge fade %.1f ms", x); break;
        case kActLivePitch:
            bend_semis_ = x;
            live_rate(h);
            std::snprintf(buf, sizeof buf, "snapshot pitch %+.2f semitones", x);
            break;
        case kActDecay: p.decay_s = std::max(0.0f, x); std::snprintf(buf, sizeof buf, "decay %.2f s", x); break;
        case kActPredelay: p.predelay_ms = std::max(0.0f, x); std::snprintf(buf, sizeof buf, "pre-delay %.0f ms", x); break;
        case kActBgLevel: p.bg_level = std::clamp(x, 0.0f, 1.0f); std::snprintf(buf, sizeof buf, "background %.2f", x); break;
        case kActSpacingAuto: {
            const float t = std::clamp(x, 0.0f, 1.0f);
            if (p.mapping == 2) {
                p.spec_duration_s = 0.25f * std::pow(40.0f, t);
                std::snprintf(buf, sizeof buf, "spectrogram duration %.2f s", p.spec_duration_s);
            } else if (p.tempo_sync) {
                const int divs[4] = {32, 16, 8, 4};
                p.note_div = divs[std::min(3, (int)(t * 4.0f))];
                std::snprintf(buf, sizeof buf, "cell = 1/%d note", p.note_div);
            } else {
                p.cell_samples = std::pow(4800.0f, t);
                std::snprintf(buf, sizeof buf, "cell spacing %.1f samples", p.cell_samples);
            }
            break;
        }
        case kActSpecDuration:
            p.spec_duration_s = std::clamp(x, 0.05f, 30.0f);
            std::snprintf(buf, sizeof buf, "spectrogram duration %.2f s", p.spec_duration_s);
            break;
        case kActCellSpacing:
            p.cell_samples = std::clamp(x, 1.0f, 4800.0f);
            std::snprintf(buf, sizeof buf, "cell spacing %.1f samples", p.cell_samples);
            break;
        case kActNoteValue: {
            const int divs[4] = {32, 16, 8, 4};
            p.note_div = divs[std::clamp((int)(x * 4.0f), 0, 3)];
            std::snprintf(buf, sizeof buf, "cell = 1/%d note", p.note_div);
            break;
        }
        case kActBrushLevel: m.brush.level_db = x; std::snprintf(buf, sizeof buf, "brush level %.0f dB", x); break;
        case kActBrushRadius: m.brush.radius = std::max(0.5f, x); std::snprintf(buf, sizeof buf, "brush radius %.1f", x); break;
        case kActCanvasFade:
            p.canvas_fade_ms = std::clamp(x, kCanvasFadeMinMs, kCanvasFadeMaxMs);
            std::snprintf(buf, sizeof buf, "change smoothing %.0f ms", p.canvas_fade_ms);
            break;
        case kActMacro1:
        case kActMacro2:
        case kActMacro3:
        case kActMacro4: {
            const int k = a - kActMacro1;
            m.fx.s.macro[k] = std::clamp(x, 0.0f, 1.0f);
            std::snprintf(buf, sizeof buf, "macro %d: %.2f", k + 1, m.fx.s.macro[k]);
            break;
        }
        case kActScenePos:
            kc::fx_auto_set(m.fx.s, kc::kAutoScene, std::clamp(x, 0.0f, 1.0f));
            std::snprintf(buf, sizeof buf, "scene knob %.2f", x);
            break;
        case kActFeedbackAmt:
            m.fx.s.feedback.p[0] = kc::fx_to_norm(kc::fx_params(kc::kFxFeedback)[0], x);
            std::snprintf(buf, sizeof buf, "feedback %.2f", x);
            break;
        case kActCarrier: p.son_carrier = std::max(0.0f, x); std::snprintf(buf, sizeof buf, "carrier %.0f Hz", x); break;
        case kActPresetSelect: {
            const int n = (int)factory_presets().size();
            const int k = std::clamp((int)std::lround(x), 0, n - 1);
            if (k != preset_index) {
                preset_index = k;
                load_factory_preset(m, k, m.fs);
                std::snprintf(buf, sizeof buf, "library: %s", factory_presets()[k].name);
            }
            break;
        }
        default: break;
    }
    if (buf[0]) last_action = buf;
}

void MidiMapper::trigger(int a, CanvasModel& m, const MidiHost& h) {
    Params& p = m.prm;
    const int n = (int)factory_presets().size();
    switch (a) {
        case kActLiveOn: p.live_on = true; last_action = "live mode on"; break;
        case kActLiveOff:
            p.live_on = false;
            latch = false;
            update_freeze(h);
            last_action = "live mode off";
            break;
        case kActLiveToggle:
            p.live_on = !p.live_on;
            if (!p.live_on) {
                latch = false;
                update_freeze(h);
            }
            last_action = p.live_on ? "live mode on" : "live mode off";
            break;
        case kActGrabLatch:
            latch = !latch;
            if (latch) grab(h);
            update_freeze(h);
            last_action = latch ? "grabbed and frozen" : "following again";
            break;
        case kActGrab:
            grab(h);
            last_action = "grab";
            break;
        case kActUndo: last_action = m.undo() ? "undo" : "nothing to undo"; break;
        case kActRedo: last_action = m.redo() ? "redo" : "nothing to redo"; break;
        case kActFeedbackOn:
            m.fx.s.feedback.on = !m.fx.s.feedback.on;
            last_action = m.fx.s.feedback.on ? "feedback loop on" : "feedback loop off";
            break;
        case kActScene1:
        case kActScene2:
        case kActScene3:
        case kActScene4: {
            const int k = a - kActScene1;
            last_action = "scene " + std::to_string(k + 1) + (h.scene && h.scene(k) ? "" : " is empty");
            break;
        }
        case kActCursorStart:
            cursor_x = 0;
            raster_offset = 0;
            advance_ = false;
            last_action = "step cursor to the start";
            break;
        case kActCursorNext: step_cursor(+1, m); last_action = "step cursor forward"; break;
        case kActCursorPrev: step_cursor(-1, m); last_action = "step cursor back"; break;
        case kActEraseToggle:
            erase_keys = !erase_keys;
            last_action = erase_keys ? "keys erase" : "keys paint";
            break;
        case kActClearPaint:
            m.push_undo();
            m.clear_paint();
            last_action = "paint layer cleared";
            break;
        case kActPresetNext:
        case kActPresetPrev:
            preset_index = ((preset_index < 0 ? (a == kActPresetNext ? -1 : 0) : preset_index) +
                            (a == kActPresetNext ? 1 : -1) + n) % n;
            load_factory_preset(m, preset_index, m.fs);
            last_action = std::string("library: ") + factory_presets()[preset_index].name;
            break;
        default: break;
    }
}

void MidiMapper::keys(int i, const MidiBinding& b, const Ev& e, CanvasModel& m, const MidiHost& h,
                      std::string& res) {
    const bool on = e.vel > 0;
    const int note = e.note;
    value[i] = (note % 128) / 127.0f;
    moved[i] = Clock::now();
    char buf[160];
    if (b.action == kActKeysGrab) {
        if (on) {
            ++held_grab_;
            last_note_ = note;
            root_ = (int)std::lround(b.lo);
            live_rate(h);
            grab(h);
            std::snprintf(buf, sizeof buf, "grab at %+d semitones", note - root_);
            last_action = buf;
        } else {
            held_grab_ = std::max(0, held_grab_ - 1);
            live_rate(h);
        }
        update_freeze(h);
        res = on ? last_action : "release";
        return;
    }
    if (b.action == kActKeysPlay) {  // the sound itself is made where the message arrives
        res = on ? "plays " + midi_note_name(std::clamp(note + (int)std::lround(b.lo), 0, 127)) : "release";
        if (on) last_action = res;
        return;
    }
    if (b.action == kActKeysPitch) {
        if (!on) {
            res = "release";
            return;
        }
        res = last_action = key_pitch(m.prm, note + (int)std::lround(b.lo), m.fs, m.host_bpm);
        return;
    }
    // Paint.
    if (!on) {
        held_paint_ = std::max(0, held_paint_ - 1);
        res = "release";
        return;
    }
    const float v = e.vel / 127.0f;
    const float level = m.brush.level_db + 20.0f * std::log10(std::max(v, 1.0f / 127.0f));
    if (m.prm.mapping == 2) {
        if (held_paint_ == 0 && tie_holds_ == 0 && advance_) step_cursor(+1, m);
        ++held_paint_;
        const double f = 440.0 * std::pow(2.0, (note - 69) / 12.0);
        const int row = kc::additive_freq_row(m.additive_params(), NY, f);
        if (row < 0 || row >= NY) {
            std::snprintf(buf, sizeof buf, "%.1f Hz is outside the spectrogram range", f);
            last_action = res = buf;
            return;
        }
        int x0, x1;
        m.beat_columns((float)cursor_x, &x0, &x1);
        const BrushSettings saved = m.brush;
        if (m.brush.type != kHarmonic && m.brush.type != kChord) m.brush.type = kRound;
        m.brush.radius = 0.5f;
        m.brush.hard = true;
        m.brush.strength = 1.0f;
        m.brush.level_db = level;
        m.brush.beat_snap = false;
        m.begin_stroke((float)x0, (float)row, erase_keys);
        for (int x = x0 + 1; x <= x1; ++x) m.stroke_to((float)x, (float)row);
        m.end_stroke();
        m.brush = saved;
        advance_ = true;
        std::snprintf(buf, sizeof buf, "%s %s (%.1f Hz) at columns %d-%d, %.0f dB", erase_keys ? "erased" : "painted",
                      midi_note_name(note).c_str(), f, x0, x1, level);
        last_action = res = buf;
        return;
    }
    ++held_paint_;
    kc::KGrid g;
    g.nx = NX;
    g.ny = NY;
    const kc::CellLayout lay = cell_layout(m.prm, m.fs, m.host_bpm);
    const int count = std::max(1, kc::layout_count(g, lay));
    const int n = (((raster_offset + note - (int)std::lround(b.lo)) % count) + count) % count;
    std::vector<int> scratch(NY);
    int cx = 0, cy = 0;
    kc::cell_coords(g, raster_order(m.prm), lay, n, &cx, &cy, scratch.data());
    const bool painted = m.cell_painted((float)cx, (float)cy);
    const bool erase = erase_keys || painted;
    if (erase_keys && !painted) {
        std::snprintf(buf, sizeof buf, "step %d is empty", n);
    } else {
        m.place_cell((float)cx, (float)cy, erase, level);
        if (erase) std::snprintf(buf, sizeof buf, "step %d cleared", n);
        else std::snprintf(buf, sizeof buf, "step %d set at %.0f dB", n, level);
    }
    last_action = res = buf;
}

void MidiMapper::act(int i, const MidiBinding& b, float t, bool impulse, CanvasModel& m, const MidiHost& h,
                     std::string& res) {
    const MidiActionInfo& info = midi_action_info(b.action);
    if (b.invert) t = 1.0f - t;
    value[i] = t;
    moved[i] = Clock::now();
    const float prev = prev_[i];
    prev_[i] = impulse ? 0.0f : t;
    switch (info.kind) {
        case kKindValue: {
            float x;
            if (info.log && b.lo > 0.0f && b.hi > 0.0f) x = b.lo * std::pow(b.hi / b.lo, t);
            else x = b.lo + (b.hi - b.lo) * t;
            value_action(b.action, x, m, h);
            res = last_action;
            break;
        }
        case kKindTrigger:
            if (t >= 0.5f && (prev < 0.5f || impulse)) {
                trigger(b.action, m, h);
                res = last_action;
            }
            break;
        case kKindHold: {
            const bool on = t >= 0.5f;
            if (on == (hold_on_[i] != 0)) break;
            hold_on_[i] = on;
            int& count = b.action == kActFreezeHold ? freeze_holds_ : tie_holds_;
            count = std::max(0, count + (on ? 1 : -1));
            if (b.action == kActFreezeHold) {
                update_freeze(h);
                last_action = on ? "freeze" : "release";
            } else {
                last_action = on ? "tie: cursor held" : "tie released";
            }
            res = last_action;
            break;
        }
        case kKindFlick:
            if (flick_[i] == 0 && (t > 0.75f || t < 0.25f)) {
                flick_[i] = t > 0.5f ? 1 : -1;
                step_cursor(flick_[i], m);
                last_action = res = flick_[i] > 0 ? "step cursor forward" : "step cursor back";
            } else if (std::fabs(t - 0.5f) < 0.15f) {
                flick_[i] = 0;
            }
            break;
        default: break;
    }
}

void MidiMapper::learn_from(const Ev& e, CanvasModel& m) {
    if (learn < 0 || learn >= (int)m.midi.b.size()) {
        learn = -1;
        return;
    }
    MidiBinding& b = m.midi.b[learn];
    const bool keys_action = midi_action_info(b.action).kind == kKindKeys;
    if (e.src == kSrcKeys) {
        if (keys_action) {
            b.src = kSrcKeys;
            if (b.num > e.note || b.num2 < e.note) {
                b.num = 0;
                b.num2 = 127;
            }
        } else {
            b.src = kSrcNote;
            b.num = b.num2 = e.note;
        }
    } else {
        b.src = e.src;
        b.num = b.num2 = e.num;
    }
    last_action = "binding " + std::to_string(learn + 1) + " learned " + midi_source_name(b.src) +
                  (b.src == kSrcCC || b.src == kSrcNote ? " " + std::to_string(b.num) : std::string());
    learn = -1;
}

std::string MidiMapper::apply(const Ev& e, CanvasModel& m, const MidiHost& h) {
    std::string out;
    auto add = [&](int i, const std::string& r) {
        if (r.empty()) return;
        if (!out.empty()) out += "; ";
        out += "#" + std::to_string(i + 1) + " " + r;
    };
    const auto& bs = m.midi.b;
    auto chan_ok = [&](const MidiBinding& b) { return b.chan < 0 || b.chan == e.chan; };
    bool any = false;
    if (e.src == kSrcKeys) {
        // A Note binding on this note takes it (pads); else key ranges and velocity.
        bool taken = false;
        for (int i = 0; i < (int)bs.size(); ++i) {
            const MidiBinding& b = bs[i];
            if (!b.on || b.src != kSrcNote || b.num != e.note || !chan_ok(b)) continue;
            taken = any = true;
            const bool cont = midi_action_info(b.action).kind == kKindValue;
            std::string r;
            act(i, b, e.vel > 0 ? (cont ? e.vel / 127.0f : 1.0f) : 0.0f, false, m, h, r);
            add(i, r);
        }
        if (!taken) {
            // Velocity first, so a velocity -> wet binding applies to this note.
            if (e.vel > 0)
                for (int i = 0; i < (int)bs.size(); ++i) {
                    const MidiBinding& b = bs[i];
                    if (!b.on || b.src != kSrcVelocity || !chan_ok(b)) continue;
                    any = true;
                    std::string r;
                    act(i, b, e.vel / 127.0f, true, m, h, r);
                    add(i, r);
                }
            for (int i = 0; i < (int)bs.size(); ++i) {
                const MidiBinding& b = bs[i];
                if (!b.on || b.src != kSrcKeys || e.note < b.num || e.note > b.num2 || !chan_ok(b)) continue;
                any = true;
                std::string r;
                if (midi_action_info(b.action).kind == kKindKeys) {
                    keys(i, b, e, m, h, r);
                } else {
                    const bool cont = midi_action_info(b.action).kind == kKindValue;
                    act(i, b, e.vel > 0 ? (cont ? e.vel / 127.0f : 1.0f) : 0.0f, false, m, h, r);
                }
                add(i, r);
            }
        }
    } else {
        for (int i = 0; i < (int)bs.size(); ++i) {
            const MidiBinding& b = bs[i];
            if (!b.on || b.src != e.src || !chan_ok(b)) continue;
            if (e.src == kSrcCC && b.num != e.num) continue;
            float v = e.v;
            if (e.src == kSrcProgram) {
                if (b.num >= 0 && b.num != e.num) continue;
                if (b.num >= 0) v = 1.0f;
            }
            any = true;
            std::string r;
            act(i, b, v, e.impulse, m, h, r);
            add(i, r);
        }
    }
    if (!any) return "unmapped";
    return out.empty() ? "mapped" : out;
}

void MidiMapper::grab(const MidiHost& h) {
    if (!h.live) return;
    if (cur_.stamped) h.live->grab_at(cur_.live_pos);
    else h.live->grab();
}

void MidiMapper::handle(const MidiMsg& msg, CanvasModel& m, const MidiHost& h) {
    cur_ = msg;
    grow(m.midi.b.size());
    ++received;
    Ev e{-1, 0, msg.status & 15, 0.0f};
    const int type = msg.status & 0xF0;
    if (msg.status >= 0xF8) {
        e.chan = -1;
        e.v = 1.0f;
        e.impulse = true;
        if (msg.status == kMidiStart || msg.status == kMidiContinue) e.src = kSrcStart;
        else if (msg.status == kMidiStop) e.src = kSrcStop;
        else if (msg.status == kMidiRecord) e.src = kSrcRecord;
    } else if (type == 0x90 || type == 0x80) {
        e.src = kSrcKeys;
        e.note = msg.d1 & 127;
        e.num = e.note;
        e.vel = type == 0x90 ? (msg.d2 & 127) : 0;
        e.v = e.vel / 127.0f;
    } else if (type == 0xB0) {
        e.src = kSrcCC;
        e.num = msg.d1 & 127;
        e.v = (msg.d2 & 127) / 127.0f;
    } else if (type == 0xE0) {
        e.src = kSrcBend;
        e.v = (float)(((msg.d2 & 127) << 7) | (msg.d1 & 127)) / 16383.0f;
    } else if (type == 0xD0) {
        e.src = kSrcPressure;
        e.v = (msg.d1 & 127) / 127.0f;
    } else if (type == 0xA0) {
        e.src = kSrcPressure;
        e.v = (msg.d2 & 127) / 127.0f;
    } else if (type == 0xC0) {
        e.src = kSrcProgram;
        e.num = msg.d1 & 127;
        e.v = e.num / 127.0f;
        e.impulse = true;
    }
    if (type == 0x90 || type == 0x80) down[msg.d1 & 127] = type == 0x90 && msg.d2 > 0;
    if (type == 0xB0 && msg.d1 == 123) std::fill(std::begin(down), std::end(down), false);
    std::string result;
    if (e.src < 0) {
        result = "ignored";
    } else if (learn >= 0 && !(e.src == kSrcKeys && e.vel == 0)) {
        learn_from(e, m);
        result = last_action;
    } else if (!m.prm.midi_on) {
        result = "MIDI control is off";
    } else {
        result = apply(e, m, h);
    }
    if (!monitor_paused) {
        monitor.push_front(Entry{msg, Clock::now(), midi_describe(msg), result});
        if (monitor.size() > 200) monitor.pop_back();
    }
}

}  // namespace kcui
