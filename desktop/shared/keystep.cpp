#include "keystep.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace kcui {

namespace {
float logmap(float t, float lo, float hi) { return lo * std::pow(hi / lo, std::clamp(t, 0.0f, 1.0f)); }
}  // namespace

const char* Keystep::control_name(int c) {
    static const char* n[kKsCount] = {"Keys",     "Velocity", "Aftertouch", "Pitch strip", "Mod strip",
                                      "Knob 1",   "Knob 2",   "Knob 3",     "Knob 4",      "Sustain pedal",
                                      "Play",     "Stop",     "Rec"};
    return c >= 0 && c < kKsCount ? n[c] : "";
}

const char* Keystep::control_action(int mode, int c) {
    static const char* live[kKsCount] = {
        "hold: grab the sidechain now and freeze it; pitch plays the snapshot faster/slower (C3 = as heard)",
        "wet level",
        "edge fade 0..50 ms",
        "bend the snapshot +-2 semitones",
        "window 10 ms..2 s",
        "update 10 ms..2 s",
        "crossfade 3 ms..1 s",
        "silence gate -100..-10 dB",
        "dry level",
        "freeze the current snapshot while down",
        "live mode on",
        "live mode off (canvas back)",
        "grab + latch freeze (again: release)"};
    static const char* image[kKsCount] = {
        "spectrogram: paint the note at the step cursor (chords stack, then the cursor moves on); "
        "raster: key = step (C3 = cursor), toggles an echo",
        "note / echo level (-dB)",
        "dry level",
        "flick up/down: step cursor +-1",
        "background (image) level",
        "decay 0..10 s",
        "pre-delay 0..500 ms",
        "spectrogram: duration 0.25..10 s; raster: cell spacing (or note value when tempo-synced)",
        "wet level",
        "tie: hold the step cursor (stack notes)",
        "step cursor to the start",
        "undo",
        "erase mode on/off (keys remove notes)"};
    if (c < 0 || c >= kKsCount) return "";
    return mode == kKsImage ? image[c] : live[c];
}

void Keystep::setup_steps(CanvasModel& m) {
    if (m.prm.mapping == 2) {
        m.prm.spec_snap = true;
        return;
    }
    m.prm.cells_per_row = 16;
    m.prm.tempo_sync = true;
    m.prm.note_div = 16;
}

void Keystep::reset(const KsHost& h) {
    held_ = 0;
    sustain_ = false;
    rec_latch = false;
    advance_ = false;
    bend_ = 0.0f;
    bend_latch_ = 0;
    if (h.live) {
        h.live->set_freeze(false);
        h.live->set_rate(1.0f);
    }
}

void Keystep::live_rate(const KsHost& h) {
    if (!h.live) return;
    const float semis = (held_ > 0 ? (float)(last_note_ - 60) : 0.0f) + 2.0f * bend_;
    h.live->set_rate(std::clamp(std::pow(2.0f, semis / 12.0f), 0.25f, 4.0f));
}

void Keystep::update_freeze(const KsHost& h) {
    if (h.live) h.live->set_freeze(held_ > 0 || sustain_ || rec_latch);
}

void Keystep::step_cursor(int dir, CanvasModel& m) {
    if (m.prm.mapping == 2) {
        int x0, x1;
        if (dir > 0) {
            m.beat_columns((float)cursor_x, &x0, &x1);
            cursor_x = x1 + 1 >= NX ? 0 : x1 + 1;
        } else {
            m.beat_columns((float)cursor_x, &x0, &x1);
            const int prev = x0 - 1 < 0 ? NX - 1 : x0 - 1;
            m.beat_columns((float)prev, &x0, &x1);
            cursor_x = x0;
        }
    } else {
        raster_offset += dir;
    }
    advance_ = false;
}

void Keystep::note_on(int note, int vel, CanvasModel& m, const KsHost& h) {
    const float v = vel / 127.0f;
    value[kKsKeys] = (note % 128) / 127.0f;
    value[kKsVelocity] = v;
    ++touches[kKsKeys];
    ++touches[kKsVelocity];
    last_control = kKsKeys;
    char buf[160];
    if (m.prm.ks_mode == kKsLive) {
        ++held_;
        last_note_ = note;
        if (h.set_mix) h.set_mix(0, 0.2f + 1.6f * v);
        live_rate(h);
        if (h.live) h.live->grab();
        update_freeze(h);
        std::snprintf(buf, sizeof buf, "grab at %+d semitones, wet %.2f", note - 60, 0.2f + 1.6f * v);
        last_action = buf;
        return;
    }
    // Image mode.
    const float level = m.brush.level_db + 20.0f * std::log10(std::max(v, 1.0f / 127.0f));
    if (m.prm.mapping == 2) {
        // A new step when the previous notes were released (chords stack).
        if (held_ == 0 && !sustain_ && advance_) step_cursor(+1, m);
        ++held_;
        const double f = 440.0 * std::pow(2.0, (note - 69) / 12.0);
        const int row = kc::additive_freq_row(m.additive_params(), NY, f);
        if (row < 0 || row >= NY) {
            std::snprintf(buf, sizeof buf, "%.1f Hz is outside the spectrogram range", f);
            last_action = buf;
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
        std::snprintf(buf, sizeof buf, "%s %.1f Hz at columns %d-%d, %.0f dB", erase_keys ? "erased" : "painted",
                      f, x0, x1, level);
        last_action = buf;
        return;
    }
    ++held_;
    kc::KGrid g;
    g.nx = NX;
    g.ny = NY;
    const kc::CellLayout lay = cell_layout(m.prm, m.fs, m.host_bpm);
    const int count = std::max(1, kc::layout_count(g, lay));
    const int n = (((raster_offset + note - 48) % count) + count) % count;
    std::vector<int> scratch(NY);
    int cx = 0, cy = 0;
    kc::cell_coords(g, raster_order(m.prm), lay, n, &cx, &cy, scratch.data());
    const bool painted = m.cell_painted((float)cx, (float)cy);
    // Paint mode: a key toggles its step; erase mode only removes.
    const bool erase = erase_keys || painted;
    if (erase_keys && !painted) {
        std::snprintf(buf, sizeof buf, "step %d is empty", n);
    } else {
        m.place_cell((float)cx, (float)cy, erase, level);
        std::snprintf(buf, sizeof buf, "step %d %s", n, erase ? "cleared" : "set");
        if (!erase) std::snprintf(buf + std::strlen(buf), sizeof buf - std::strlen(buf), " at %.0f dB", level);
    }
    last_action = buf;
}

void Keystep::note_off(CanvasModel& m, const KsHost& h) {
    held_ = std::max(0, held_ - 1);
    if (m.prm.ks_mode == kKsLive) {
        live_rate(h);
        update_freeze(h);
    }
}

void Keystep::control(int c, float t, CanvasModel& m, const KsHost& h) {
    last_control = c;
    value[c] = t;
    ++touches[c];
    Params& p = m.prm;
    char buf[160];
    buf[0] = 0;
    const bool live = p.ks_mode == kKsLive;
    switch (c) {
        case kKsAftertouch:
            if (live) {
                p.live_edge_ms = 50.0f * t;
                std::snprintf(buf, sizeof buf, "edge fade %.1f ms", p.live_edge_ms);
            } else {
                if (h.set_mix) h.set_mix(1, t);
                std::snprintf(buf, sizeof buf, "dry %.2f", t);
            }
            break;
        case kKsPitch:
            bend_ = t;
            if (live) {
                live_rate(h);
                std::snprintf(buf, sizeof buf, "bend %+.2f semitones", 2.0f * t);
            } else {
                if (bend_latch_ == 0 && std::fabs(t) > 0.5f) {
                    bend_latch_ = t > 0 ? 1 : -1;
                    step_cursor(bend_latch_, m);
                    std::snprintf(buf, sizeof buf, "step cursor %s", bend_latch_ > 0 ? "forward" : "back");
                } else if (std::fabs(t) < 0.2f) {
                    bend_latch_ = 0;
                }
            }
            break;
        case kKsMod:
            if (live) {
                p.live_window_ms = logmap(t, 10.0f, 2000.0f);
                std::snprintf(buf, sizeof buf, "window %.0f ms", p.live_window_ms);
            } else {
                p.bg_level = t;
                std::snprintf(buf, sizeof buf, "background level %.2f", t);
            }
            break;
        case kKsKnob1:
            if (live) {
                p.live_update_ms = logmap(t, 10.0f, 2000.0f);
                std::snprintf(buf, sizeof buf, "update %.0f ms", p.live_update_ms);
            } else {
                p.decay_s = 10.0f * t * t;
                std::snprintf(buf, sizeof buf, "decay %.2f s", p.decay_s);
            }
            break;
        case kKsKnob2:
            if (live) {
                p.live_fade_ms = logmap(t, 3.0f, 1000.0f);
                std::snprintf(buf, sizeof buf, "crossfade %.0f ms", p.live_fade_ms);
            } else {
                p.predelay_ms = 500.0f * t;
                std::snprintf(buf, sizeof buf, "pre-delay %.0f ms", p.predelay_ms);
            }
            break;
        case kKsKnob3:
            if (live) {
                p.live_gate_db = -100.0f + 90.0f * t;
                std::snprintf(buf, sizeof buf, "silence gate %.0f dB", p.live_gate_db);
            } else if (p.mapping == 2) {
                p.spec_duration_s = logmap(t, 0.25f, 10.0f);
                std::snprintf(buf, sizeof buf, "spectrogram duration %.2f s", p.spec_duration_s);
            } else if (p.tempo_sync) {
                const int divs[4] = {32, 16, 8, 4};
                p.note_div = divs[std::min(3, (int)(t * 4.0f))];
                std::snprintf(buf, sizeof buf, "cell = 1/%d note", p.note_div);
            } else {
                p.cell_samples = logmap(t, 1.0f, 4800.0f);
                std::snprintf(buf, sizeof buf, "cell spacing %.1f samples", p.cell_samples);
            }
            break;
        case kKsKnob4:
            if (live) {
                if (h.set_mix) h.set_mix(1, t);
                std::snprintf(buf, sizeof buf, "dry %.2f", t);
            } else {
                if (h.set_mix) h.set_mix(0, 2.0f * t);
                std::snprintf(buf, sizeof buf, "wet %.2f", 2.0f * t);
            }
            break;
        case kKsSustain:
            sustain_ = t >= 0.5f;
            if (live) {
                update_freeze(h);
                std::snprintf(buf, sizeof buf, sustain_ ? "freeze" : "release");
            } else {
                std::snprintf(buf, sizeof buf, sustain_ ? "tie: cursor held" : "tie released");
            }
            break;
        case kKsPlay:
            if (live) {
                p.live_on = true;
                std::snprintf(buf, sizeof buf, "live mode on");
            } else {
                cursor_x = 0;
                raster_offset = 0;
                advance_ = false;
                std::snprintf(buf, sizeof buf, "step cursor to the start");
            }
            break;
        case kKsStop:
            if (live) {
                p.live_on = false;
                rec_latch = false;
                update_freeze(h);
                std::snprintf(buf, sizeof buf, "live mode off");
            } else {
                std::snprintf(buf, sizeof buf, m.undo() ? "undo" : "nothing to undo");
            }
            break;
        case kKsRec:
            if (live) {
                rec_latch = !rec_latch;
                if (rec_latch && h.live) h.live->grab();
                update_freeze(h);
                std::snprintf(buf, sizeof buf, rec_latch ? "grabbed and frozen" : "following again");
            } else {
                erase_keys = !erase_keys;
                std::snprintf(buf, sizeof buf, erase_keys ? "keys erase" : "keys paint");
            }
            break;
        default:
            break;
    }
    if (buf[0]) last_action = buf;
}

void Keystep::handle(const MidiMsg& msg, CanvasModel& m, const KsHost& h) {
    const int type = msg.status & 0xF0;
    if (msg.status >= 0xF8) {  // real-time: transport
        if (msg.status == kMidiStart || msg.status == kMidiContinue) control(kKsPlay, 1.0f, m, h);
        else if (msg.status == kMidiStop) control(kKsStop, 1.0f, m, h);
        else if (msg.status == kMidiRecord) control(kKsRec, 1.0f, m, h);
        return;
    }
    switch (type) {
        case 0x90:
            if (msg.d2 > 0) {
                note_on(msg.d1 & 0x7F, msg.d2 & 0x7F, m, h);
                break;
            }
            [[fallthrough]];
        case 0x80:
            note_off(m, h);
            break;
        case 0xA0:  // poly pressure: treated as channel pressure
            control(kKsAftertouch, (msg.d2 & 0x7F) / 127.0f, m, h);
            break;
        case 0xD0:
            control(kKsAftertouch, (msg.d1 & 0x7F) / 127.0f, m, h);
            break;
        case 0xE0: {
            const int v = ((msg.d2 & 0x7F) << 7) | (msg.d1 & 0x7F);
            control(kKsPitch, std::clamp((v - 8192) / 8191.0f, -1.0f, 1.0f), m, h);
            break;
        }
        case 0xB0: {
            const int cc = msg.d1 & 0x7F;
            const float t = (msg.d2 & 0x7F) / 127.0f;
            if (learn >= 0 && learn < 4 && cc != 1 && cc != 64) {
                m.prm.ks_cc[learn] = cc;
                char buf[64];
                std::snprintf(buf, sizeof buf, "knob %d learned CC %d", learn + 1, cc);
                last_action = buf;
                learn = -1;
                break;
            }
            if (cc == 1) {
                control(kKsMod, t, m, h);
            } else if (cc == 64) {
                control(kKsSustain, t, m, h);
            } else {
                for (int k = 0; k < 4; ++k)
                    if (m.prm.ks_cc[k] == cc) {
                        control(kKsKnob1 + k, t, m, h);
                        break;
                    }
            }
            break;
        }
        default:
            break;
    }
}

}  // namespace kcui
