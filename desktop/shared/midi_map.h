// midi_map.h - MIDI control for any instrument or controller.
//
// A mapping (MidiMap, stored in the CanvasModel and in presets) is a list
// of bindings: a source (a key range, one note, a CC, pitch bend,
// aftertouch, velocity, program change or transport) drives an action (a
// setting with a range, a button, a hold, or what the keys play). The
// KeyStep 37 setups of v0.5 are two of the mapping presets.
//
// GUI-free. Hosts turn their MIDI into MidiMsg values (raw MIDI; the plugin
// rebuilds them from VST3 events and mapped parameters) and push them into
// a MidiQueue from their audio or MIDI thread; the thread that owns the
// CanvasModel pops them and calls MidiMapper::handle(), which also feeds
// the monitor and MIDI learn, whether or not MIDI control is on.
#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <vector>

#include "canvas_model.h"
#include "live_runner.h"

namespace kcui {

struct MidiMsg {
    std::uint8_t status = 0, d1 = 0, d2 = 0;
    // LiveIr ring position when the message arrived (for a sample-accurate
    // live grab), if the host stamped it.
    bool stamped = false;
    std::uint32_t live_pos = 0;
};

// Transport as status bytes: MIDI real-time Start / Continue / Stop, and an
// otherwise unused real-time byte for Record (from MMC or the host).
constexpr std::uint8_t kMidiStart = 0xFA, kMidiContinue = 0xFB, kMidiStop = 0xFC,
                       kMidiRecord = 0xF9;

// Single producer, single consumer, fixed size, lock-free.
class MidiQueue {
public:
    static constexpr unsigned kSize = 1024;
    bool push(const MidiMsg& m) {
        const unsigned w = w_.load(std::memory_order_relaxed);
        if (w - r_.load(std::memory_order_acquire) >= kSize) return false;
        buf_[w % kSize] = m;
        w_.store(w + 1, std::memory_order_release);
        return true;
    }
    bool pop(MidiMsg& m) {
        const unsigned r = r_.load(std::memory_order_relaxed);
        if (r == w_.load(std::memory_order_acquire)) return false;
        m = buf_[r % kSize];
        r_.store(r + 1, std::memory_order_release);
        return true;
    }
    void clear() { r_.store(w_.load(std::memory_order_acquire), std::memory_order_release); }

private:
    MidiMsg buf_[kSize];
    std::atomic<unsigned> w_{0}, r_{0};
};

// Sources (stored: append only).
enum MidiSource {
    kSrcKeys = 0,  // notes num..num2: what the keys play
    kSrcNote,      // one note num: a button / pad (gate), or velocity for a setting
    kSrcCC,        // CC num
    kSrcBend,      // pitch bend, 0..1 with the centre at 0.5
    kSrcPressure,  // channel or poly aftertouch
    kSrcVelocity,  // velocity of every note-on not taken by a Note binding
    kSrcProgram,   // program change: num = that program (button), -1 = any (value)
    kSrcStart,     // MIDI Start / Continue, or the host starting
    kSrcStop,      // MIDI Stop, or the host stopping
    kSrcRecord,    // host record (plugin)
    kSrcCount
};

enum MidiActionKind { kKindNone, kKindKeys, kKindHold, kKindTrigger, kKindValue, kKindFlick };

// Actions (stored: append only).
enum MidiAction {
    kActNone = 0,
    kActKeysGrab,     // keys: grab the sidechain and freeze it; pitch = key - root
    kActKeysPaint,    // keys: paint the note at the step cursor / toggle the key's step
    kActFreezeHold,
    kActTieHold,
    kActLiveOn,
    kActLiveOff,
    kActLiveToggle,
    kActGrabLatch,
    kActGrab,
    kActUndo,
    kActRedo,
    kActCursorStart,
    kActCursorNext,
    kActCursorPrev,
    kActEraseToggle,
    kActClearPaint,
    kActPresetNext,
    kActPresetPrev,
    kActWet,
    kActDry,
    kActLiveWindow,
    kActLiveUpdate,
    kActLiveFade,
    kActLiveGate,
    kActLiveEdge,
    kActLivePitch,
    kActDecay,
    kActPredelay,
    kActBgLevel,
    kActSpacingAuto,
    kActSpecDuration,
    kActCellSpacing,
    kActNoteValue,
    kActBrushLevel,
    kActBrushRadius,
    kActCarrier,
    kActPresetSelect,
    kActCursorFlick,
    kActKeysPitch,    // keys: the canvas plays at the key's pitch (sets the cell spacing)
    kActCanvasFade,   // value: change smoothing (canvas_fade_ms)
    kActMacro1,       // value 0..1: effects rack macro 1 (..4)
    kActMacro2,
    kActMacro3,
    kActMacro4,
    kActFeedbackOn,   // trigger: toggle the rack's feedback loop
    kActFeedbackAmt,  // value: feedback amount
    kActKeysPlay,     // keys: play a plucked string through the effect (kc::KeySynth, at the host)
    kActScene1,       // trigger: glide to scene 1 (..4)
    kActScene2,
    kActScene3,
    kActScene4,
    kActScenePos,     // value 0..1: the scene knob
    kActCount
};

struct MidiActionInfo {
    const char* group;
    const char* name;
    int kind;        // MidiActionKind
    float lo, hi;    // default range (keys: lo = root note)
    bool log;        // exponential between lo and hi (both > 0)
    const char* unit;
    const char* help;
};
const MidiActionInfo& midi_action_info(int action);
// Keys pitch: sets the cell spacing so one canvas row lasts one cycle of
// MIDI note `note` (raster and sonified mappings). Returns a description.
std::string key_pitch(Params& p, int note, float fs, float host_bpm);
const char* midi_source_name(int src);
// "C3" for note 60 (the convention of Ableton and Arturia).
std::string midi_note_name(int note);
std::string midi_describe(const MidiMsg& m);

// Mapping presets.
int midi_preset_count();
const char* midi_preset_name(int i);
const char* midi_preset_help(int i);
MidiMap midi_preset(int i);
// A new binding for an action, with its default range.
MidiBinding midi_binding_for(int src, int num, int action);
// Make the canvas easy to play from keys: raster, 16 steps per row as
// tempo-synced 1/16 notes; spectrogram, notes snapped to semitones.
void midi_setup_steps(CanvasModel& m);

// What the host provides: wet / dry (0..2, 0..1) and the live runner.
struct MidiHost {
    std::function<void(int which, float value)> set_mix;  // 0 wet, 1 dry
    LiveRunner* live = nullptr;
    std::function<bool(int k)> scene;  // glide to scene k (0..3); false: not stored
};

class MidiMapper {
public:
    using Clock = std::chrono::steady_clock;

    // Every message: monitor, learn, then (if prm.midi_on) the mapping.
    void handle(const MidiMsg& m, CanvasModel& model, const MidiHost& host);
    // Mapping changed or switched off: release holds, freezes and keys.
    void reset(const MidiHost& host);

    // Learn: the next control moved sets binding `learn`'s source.
    int learn = -1;

    struct Entry {
        MidiMsg msg;
        Clock::time_point t;
        std::string text, result;
    };
    bool down[128] = {};  // keys held now, on or off
    std::deque<Entry> monitor;  // newest first, at most 200
    bool monitor_paused = false;
    unsigned received = 0;

    // Per binding (indexed like model.midi.b): last value 0..1 and when it moved.
    std::vector<float> value;
    std::vector<Clock::time_point> moved;

    std::string last_action;
    // Canvas step cursor.
    int cursor_x = 0;       // spectrogram: a column inside the current step
    int raster_offset = 0;  // raster: added to (key - root)
    bool erase_keys = false;
    // Live.
    bool latch = false;
    int preset_index = -1;  // last library preset loaded by MIDI
    bool frozen() const { return freeze_on_; }
    bool tie() const { return tie_holds_ > 0; }
    // On-screen Freeze / Grab buttons: the same latch as a "Grab + latch
    // freeze" control (held MIDI grabs keep the freeze on as well).
    void set_latch(bool on, const MidiHost& h) {
        latch = on;
        update_freeze(h);
    }
    void grab_now(const MidiHost& h) {
        cur_ = MidiMsg();
        grab(h);
    }

private:
    // Grab the live sound, at the current message's stamp if it has one.
    void grab(const MidiHost& h);
    MidiMsg cur_;
    struct Ev {
        int src, num, chan;
        float v;    // 0..1
        int note = -1, vel = 0;
        bool impulse = false;  // transport / program: no "release" follows
    };
    void learn_from(const Ev& e, CanvasModel& m);
    std::string apply(const Ev& e, CanvasModel& m, const MidiHost& h);
    void act(int i, const MidiBinding& b, float t, bool impulse, CanvasModel& m, const MidiHost& h,
             std::string& res);
    void keys(int i, const MidiBinding& b, const Ev& e, CanvasModel& m, const MidiHost& h, std::string& res);
    void value_action(int a, float x, CanvasModel& m, const MidiHost& h);
    void trigger(int a, CanvasModel& m, const MidiHost& h);
    void update_freeze(const MidiHost& h);
    void live_rate(const MidiHost& h);
    void step_cursor(int dir, CanvasModel& m);
    void grow(std::size_t n);

    std::vector<float> prev_;
    std::vector<int> flick_;
    std::vector<char> hold_on_;
    int held_grab_ = 0, held_paint_ = 0, last_note_ = 60, root_ = 60, freeze_holds_ = 0, tie_holds_ = 0;
    float bend_semis_ = 0.0f;
    bool advance_ = false, freeze_on_ = false;
};

}  // namespace kcui
