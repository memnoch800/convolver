// test_model.cpp - checks the painter's canvas model (brushes, layers,
// undo, state) without any GUI. Build: see CMakeLists.txt; run ./test_model.
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#include "../desktop/shared/canvas_model.h"
#include "../desktop/shared/image_io.h"
#include "../desktop/shared/midi_map.h"
#include "../desktop/shared/presets.h"
#include <filesystem>

using namespace kcui;

static int g_fail = 0;
#define CHECK(cond, ...)                         \
    do {                                         \
        if (!(cond)) {                           \
            std::printf("  FAIL: " __VA_ARGS__); \
            std::printf("\n");                   \
            ++g_fail;                            \
        }                                        \
    } while (0)

static float mag(const CanvasModel& m, int x, int y) {
    const int i = y * NX + x;
    return std::hypot(m.cv.paint.re[i], m.cv.paint.im[i]);
}

static void test_stroke_strength() {
    std::printf("Per-stroke strength: holding still for N frames changes a cell once\n");
    CanvasModel m;
    m.clear();
    m.cv.peak = 1.0f;
    m.brush.radius = 3.0f;
    m.brush.strength = 0.3f;
    m.brush.level_db = -20.0f;
    m.brush.hard = true;
    // Expected after one application from an empty cell: -80 + 0.3 * (-20 + 80) = -62 dB.
    const float expect = std::pow(10.0f, -62.0f / 20.0f);
    m.begin_stroke(100.0f, 100.0f, false);
    const float once = mag(m, 100, 100);
    for (int f = 0; f < 500; ++f) m.stroke_to(100.0f, 100.0f);
    const float held = mag(m, 100, 100);
    // Wiggle away and back over the same cell: still applied only once.
    m.stroke_to(110.0f, 100.0f);
    m.stroke_to(100.0f, 100.0f);
    const float crossed = mag(m, 100, 100);
    m.end_stroke();
    std::printf("  after press %.6f, after 500 frames %.6f, after re-crossing %.6f (expected %.6f)\n",
                once, held, crossed, expect);
    CHECK(std::fabs(once - expect) < 1e-6f, "single application");
    CHECK(held == once && crossed == once, "hold / re-cross changed the cell");
    // A second stroke applies again (from the new value).
    m.begin_stroke(100.0f, 100.0f, false);
    const float second = mag(m, 100, 100);
    m.end_stroke();
    const float expect2 = std::pow(10.0f, (-62.0f + 0.3f * (-20.0f + 62.0f)) / 20.0f);
    std::printf("  second stroke %.6f (expected %.6f)\n", second, expect2);
    CHECK(std::fabs(second - expect2) < 1e-6f, "second stroke");

    // Soft edge: the cell under the centre gets the full strength, an edge
    // cell less, and neither grows while held.
    CanvasModel s;
    s.clear();
    s.brush.radius = 4.0f;
    s.brush.hard = false;
    s.begin_stroke(50.0f, 50.0f, false);
    const float c0 = mag(s, 50, 50), e0 = mag(s, 53, 50);
    for (int f = 0; f < 100; ++f) s.stroke_to(50.0f, 50.0f);
    s.end_stroke();
    CHECK(c0 > e0 && e0 > 0.0f, "soft falloff");
    CHECK(mag(s, 50, 50) == c0 && mag(s, 53, 50) == e0, "soft brush grew while held");
    // Erase: one stroke with strength 0.5 halves the magnitude once.
    s.brush.strength = 0.5f;
    s.brush.hard = true;
    s.begin_stroke(50.0f, 50.0f, true);
    for (int f = 0; f < 100; ++f) s.stroke_to(50.0f, 50.0f);
    s.end_stroke();
    CHECK(std::fabs(mag(s, 50, 50) - 0.5f * c0) < 1e-7f, "erase once");
}

static void test_undo_redo() {
    std::printf("Undo / redo\n");
    CanvasModel m;
    m.clear();
    m.brush.hard = true;
    m.brush.strength = 1.0f;
    m.begin_stroke(10, 10, false);
    m.end_stroke();
    const float a = mag(m, 10, 10);
    CHECK(a > 0.0f, "painted");
    CHECK(m.undo() && mag(m, 10, 10) == 0.0f, "undo");
    CHECK(m.redo() && mag(m, 10, 10) == a, "redo");
    CHECK(m.undo(), "undo again");
    m.begin_stroke(20, 20, false);  // a new edit clears the redo stack
    m.end_stroke();
    CHECK(!m.can_redo(), "redo cleared by new edit");
    std::printf("  ok\n");
}

// Writes a version-1 state blob the way v0.2 did (one layer).
static std::vector<std::uint8_t> v1_blob(const Params& p, const std::vector<float>& re,
                                         const std::vector<float>& im, float peak) {
    std::vector<std::uint8_t> o;
    auto put = [&](const void* v, size_t n) {
        const auto* b = (const std::uint8_t*)v;
        o.insert(o.end(), b, b + n);
    };
    const std::uint32_t magic = 0x3156434B, ver = 1, n = (std::uint32_t)re.size();
    const std::uint8_t b1 = p.spec_snap, b2 = p.son_centric;
    put(&magic, 4); put(&ver, 4);
    put(&p.mapping, 4); put(&p.max_len_s, 4); put(&p.decay_s, 4); put(&p.predelay_ms, 4);
    put(&p.spec_duration_s, 4); put(&p.spec_fmin, 4); put(&p.spec_fmax, 4); put(&b1, 1);
    put(&p.spec_threshold, 4); put(&p.son_gamma, 4); put(&p.son_stretch, 4); put(&p.son_carrier, 4);
    put(&b2, 1); put(&n, 4);
    put(re.data(), 4 * n); put(im.data(), 4 * n); put(&peak, 4);
    return o;
}

static void test_state() {
    std::printf("State: version-1 to -4 blobs load; version-5 round trip is exact\n");
    // v1: canvas becomes the background, paint layer empty, parameters kept.
    CanvasModel ref;  // phantom
    Params p1;
    p1.mapping = 3;
    p1.decay_s = 0.7f;
    p1.son_gamma = 0.5f;
    p1.spec_snap = true;
    const auto blob = v1_blob(p1, ref.cv.bg.re, ref.cv.bg.im, ref.cv.peak);
    CanvasModel a;
    a.clear();
    const bool ok1 = a.deserialize(blob.data(), blob.size());
    bool paint_empty = true;
    for (float v : a.cv.paint.re) paint_empty = paint_empty && v == 0.0f;
    std::printf("  v1 blob %zu bytes: loaded %d, background equal %d, paint empty %d\n", blob.size(),
                (int)ok1, (int)(a.cv.bg.re == ref.cv.bg.re && a.cv.bg.im == ref.cv.bg.im),
                (int)paint_empty);
    CHECK(ok1 && a.cv.bg.re == ref.cv.bg.re && a.cv.bg.im == ref.cv.bg.im && paint_empty, "v1 load");
    CHECK(a.prm.mapping == 3 && a.prm.decay_s == 0.7f && a.prm.son_gamma == 0.5f && a.prm.spec_snap &&
          a.prm.cells_per_row == 256 && a.prm.cell_samples == 1.0f && a.prm.bg_level == 1.0f,
          "v1 params");
    // A v1 project sounds the same as before: S = background.
    std::vector<float> h_ref, h_new;
    build_ir(ref.cv, p1, 48000.0f, h_ref);
    build_ir(a.cv, a.prm, 48000.0f, h_new);
    CHECK(h_ref == h_new, "v1 project impulse response unchanged");

    // v2 round trip with both layers and every new field changed.
    CanvasModel b;
    b.prm.cells_per_row = 32; b.prm.cell_samples = 123.5f; b.prm.tempo_sync = true;
    b.prm.note_div = 8; b.prm.triplet = true; b.prm.bpm = 97.0f; b.prm.follow_host = false;
    b.prm.bg_level = 0.25f; b.prm.painted_only = true;
    b.prm.live_on = true; b.prm.live_source = 1; b.prm.live_window_ms = 250.0f;
    b.prm.live_update_ms = 75.0f; b.prm.live_fade_ms = 12.0f; b.prm.live_equal_power = false;
    b.prm.live_edge_ms = 2.5f; b.prm.live_gate_db = -42.0f; b.prm.live_mute = true;
    b.prm.midi_on = true;
    b.midi = midi_preset(4);
    b.midi.name = "Pads, edited";
    b.midi.b[2].chan = 9; b.midi.b[3].invert = true; b.midi.b[3].on = false;
    b.midi.b.push_back(midi_binding_for(kSrcCC, 21, kActDecay));
    b.midi.b.back().lo = 0.5f; b.midi.b.back().hi = 3.0f;
    b.brush.hard = true;
    b.prm.live_instant = true;
    b.prm.live_instant_blocks = 4;
    b.prm.canvas_fade_ms = 120.0f;
    b.begin_stroke(30, 40, false);
    b.stroke_to(60, 80);
    b.end_stroke();
    std::vector<std::uint8_t> s1, s2;
    b.serialize(s1);
    CanvasModel c;
    const bool ok2 = c.deserialize(s1.data(), s1.size());
    c.serialize(s2);
    std::printf("  v9 blob %zu bytes: loaded %d, re-serialised identical %d, mapping kept %d\n", s1.size(),
                (int)ok2, (int)(s1 == s2), (int)(c.midi == b.midi));
    CHECK(ok2 && s1 == s2 && c.prm == b.prm && c.midi == b.midi && c.cv.paint.re == b.cv.paint.re &&
          c.cv.bg.im == b.cv.bg.im && c.cv.peak == b.cv.peak && c.prm.live_instant &&
          c.prm.live_instant_blocks == 4, "v9 round trip");
    // A v8 blob: without the v9 tail (artefacts, rack length + rack blob).
    {
        std::vector<std::uint8_t> fxb;
        serialize_fx(b.fx, fxb);
        s1.resize(s1.size() - fxb.size() - 4 - 32);
        s1[4] = 8;
        CanvasModel d;
        CHECK(d.deserialize(s1.data(), s1.size()) && d.prm == b.prm, "v8 load");
    }
    // A v7 blob (v8 without the 4 smoothing bytes) loads with 15 ms.
    std::vector<std::uint8_t> v7(s1.begin(), s1.end() - 4);
    v7[4] = 7;
    {
        CanvasModel d;
        const bool ok = d.deserialize(v7.data(), v7.size());
        CHECK(ok && d.prm.canvas_fade_ms == 15.0f && d.prm.live_instant, "v7 load");
    }
    // A v6 blob (v7 without the 17 audio-file bytes of a blob with no clip)
    // loads in canvas mode.
    std::vector<std::uint8_t> v6(v7.begin(), v7.end() - 17);
    v6[4] = 6;
    {
        CanvasModel d;
        const bool ok = d.deserialize(v6.data(), v6.size());
        CHECK(ok && d.prm.ir_source == 0 && !d.cv.clip && d.prm.live_instant, "v6 load");
    }
    // A v5 blob (v6 without the 5 instant bytes at the end) loads with
    // instant mode off.
    std::vector<std::uint8_t> v5(v6.begin(), v6.end() - 5);
    v5[4] = 5;
    {
        CanvasModel d;
        const bool ok = d.deserialize(v5.data(), v5.size());
        std::printf("  v5 blob %zu bytes: loaded %d, instant off %d\n", v5.size(), (int)ok,
                    (int)(!d.prm.live_instant && d.prm.live_instant_blocks == 2));
        CHECK(ok && !d.prm.live_instant && d.prm.live_instant_blocks == 2 && d.midi == b.midi, "v5 load");
    }
    // A v3 blob (v5 without MIDI on + mapping), a v4 blob (v3 + the 21 bytes
    // of v0.5 KeyStep fields) and a v2 blob (v3 without the 27 bytes of live
    // fields) load.
    const std::size_t tail = 4 + 4 * 4 * (std::size_t)(NX * NY) + 4;  // n, 2 layers re/im, peak
    std::vector<std::uint8_t> map_bytes;
    serialize_midi_map(b.midi, map_bytes);
    std::vector<std::uint8_t> v3(v5);
    {
        const std::size_t len = 1 + map_bytes.size();
        const std::size_t at = v3.size() - tail - len;
        v3.erase(v3.begin() + (long)at, v3.begin() + (long)(at + len));
        v3[4] = 3;
        CanvasModel d;
        const bool ok = d.deserialize(v3.data(), v3.size());
        std::printf("  v3 blob %zu bytes: loaded %d, MIDI off with the default mapping %d\n", v3.size(), (int)ok,
                    (int)(!d.prm.midi_on && d.midi == default_midi_map()));
        CHECK(ok && !d.prm.midi_on && d.midi == default_midi_map() && d.prm.live_on && d.prm.live_gate_db == -42.0f,
              "v3 load");
    }
    {
        std::vector<std::uint8_t> v4(v3);
        std::vector<std::uint8_t> ks;
        auto put32 = [&](std::int32_t v) {
            const std::uint8_t* q = (const std::uint8_t*)&v;
            ks.insert(ks.end(), q, q + 4);
        };
        ks.push_back(1);  // KeyStep mode on
        put32(1);         // image / canvas
        put32(74); put32(71); put32(20); put32(77);
        v4.insert(v4.end() - (long)tail, ks.begin(), ks.end());
        v4[4] = 4;
        CanvasModel d;
        const bool ok = d.deserialize(v4.data(), v4.size());
        const int cc[4] = {74, 71, 20, 77};
        const MidiMap want = keystep_mapping(1, cc);
        std::printf("  v4 blob %zu bytes: loaded %d, KeyStep mode -> mapping \"%s\" %d\n", v4.size(), (int)ok,
                    d.midi.name.c_str(), (int)(d.midi == want));
        CHECK(ok && d.prm.midi_on && d.midi == want, "v4 KeyStep fields become a mapping");
        bool knob3 = false;
        for (const auto& bb : d.midi.b) knob3 = knob3 || (bb.src == kSrcCC && bb.num == 20);
        CHECK(knob3, "v4 learned knob CC kept");
    }
    {
        std::vector<std::uint8_t> v2(v3);
        const std::size_t at = v2.size() - tail - 27;
        v2.erase(v2.begin() + (long)at, v2.begin() + (long)(at + 27));
        v2[4] = 2;
        CanvasModel d;
        const bool ok3 = d.deserialize(v2.data(), v2.size());
        const Params defs;
        std::printf("  v2 blob %zu bytes: loaded %d, live fields at defaults %d\n", v2.size(), (int)ok3,
                    (int)(d.prm.live_on == defs.live_on && d.prm.live_window_ms == defs.live_window_ms));
        CHECK(ok3 && !d.prm.live_on && d.prm.live_window_ms == defs.live_window_ms &&
              d.prm.live_equal_power == defs.live_equal_power && d.prm.bg_level == 0.25f &&
              d.prm.cells_per_row == 32 && d.cv.paint.re == b.cv.paint.re, "v2 load");
    }
    // Live parameter conversion.
    {
        const kc::LiveIrParams lp = live_params(b.prm, 48000.0f);
        CHECK(lp.window == 12000 && lp.update == 3600 && lp.edge == 120 && lp.mute_on_silence &&
              std::fabs(lp.gate_rms - std::pow(10.0f, -42.0f / 20.0f)) < 1e-7f, "live params");
        CHECK(live_fade_blocks(b.prm, 48000.0f, 128) == 5 && canvas_fade_blocks(48000.0f, 128) == 6,
              "fade blocks");
    }
    // Truncated or foreign blobs are refused without touching the model.
    CHECK(!c.deserialize(s1.data(), s1.size() - 1), "truncated blob refused");
    s1[4] = 10;
    CHECK(!c.deserialize(s1.data(), s1.size()), "unknown version refused");
}

static void test_layers() {
    std::printf("Paint layer: b = 0 gives only painted cells; b = 1 with no paint equals the background\n");
    CanvasModel m;  // phantom background
    Params p = m.prm;
    p.mapping = 0;
    // Background only, b = 1: the response equals the plain raster of the background.
    std::vector<float> h1, h2;
    build_ir(m.cv, p, 48000.0f, h1);
    {
        std::vector<int> order(NY);
        kc::KGrid g;
        g.nx = NX; g.ny = NY;
        g.re = m.cv.bg.re.data(); g.im = m.cv.bg.im.data();
        kc::ShapeParams s;
        h2.assign(NX * NY + 16, 0.0f);
        h2.resize(kc::raster_ir(g, kc::LineOrder::Linear, s, h2.data(), NX * NY, order.data()));
    }
    CHECK(h1 == h2, "b = 1, empty paint == background");
    // Painted only: two pencil cells give exactly two echoes, at their raster positions.
    m.brush.level_db = -6.0f;
    m.pencil_down(10.0f, 3.0f);
    m.pencil_up();
    m.pencil_down(200.0f, 100.0f);
    m.pencil_up();
    p.painted_only = true;
    kc::ShapeParams none;
    build_ir(m.cv, p, 48000.0f, h1);
    int nz = 0;
    for (size_t t = 0; t < h1.size(); ++t) if (h1[t] != 0.0f) ++nz;
    const bool at = h1.size() == (size_t)(100 * NX + 200 + 1) && h1[3 * NX + 10] != 0.0f &&
                    std::fabs(h1[3 * NX + 10] - h1[100 * NX + 200]) < 1e-6f;
    std::printf("  painted only: %d non-zero samples (expected 2), length %zu, equal levels %d\n", nz,
                h1.size(), (int)at);
    CHECK(nz == 2 && at, "painted only");
    // b = 0.5 scales the background part exactly.
    std::vector<float> re, im;
    p.painted_only = false;
    p.bg_level = 0.5f;
    composite(m.cv, p, re, im);
    const int i = 77 * NX + 91;
    CHECK(re[i] == 0.5f * m.cv.bg.re[i] + m.cv.paint.re[i], "b = 0.5 mix");
    // Erase acts on the paint layer only, unless asked.
    m.brush.strength = 1.0f;
    m.brush.hard = true;
    m.brush.radius = 2.0f;
    const float bg_before = m.cv.bg.re[3 * NX + 10];
    m.begin_stroke(10, 3, true);
    m.end_stroke();
    CHECK(m.cv.paint.re[3 * NX + 10] == 0.0f && m.cv.bg.re[3 * NX + 10] == bg_before, "erase paint only");
    m.brush.erase_bg = true;
    m.begin_stroke(10, 3, true);
    m.end_stroke();
    CHECK(m.cv.bg.re[3 * NX + 10] == 0.0f, "erase background too");
    CHECK(m.undo() && m.cv.bg.re[3 * NX + 10] == bg_before, "background erase undone");
    std::printf("  ok\n");
}

static void test_spacing_and_pencil() {
    std::printf("Coarse grid at 1/16 notes: a pencil cell is one echo at n * Delta\n");
    CanvasModel m;
    m.prm.mapping = 0;
    m.prm.painted_only = true;
    m.prm.cells_per_row = 16;
    m.prm.tempo_sync = true;
    m.prm.note_div = 16;
    m.prm.bpm = 120.0f;
    m.brush.level_db = 0.0f;
    // Coarse cell (3, 1) -> n = 16 * 1 + 3 = 19 -> 19 * 6000 samples.
    m.pencil_down(3 * 16 + 5.0f, 1 * 16 + 9.0f);
    m.pencil_up();
    std::vector<float> h;
    kc::ShapeParams none;
    Params p = m.prm;
    build_ir(m.cv, p, 48000.0f, h);
    int at = -1;
    for (size_t t = 0; t < h.size(); ++t) if (h[t] != 0.0f) at = (int)t;
    std::printf("  echo at sample %d (expected %d)\n", at, 19 * 6000);
    CHECK(at == 19 * 6000, "coarse tempo echo");
    // Host tempo overrides the BPM field when followed.
    build_ir(m.cv, p, 48000.0f, h, 60.0f);
    at = -1;
    for (size_t t = 0; t < h.size(); ++t) if (h[t] != 0.0f) at = (int)t;
    CHECK(at == 19 * 12000, "host tempo");
    // Span message numbers: 256 cells of 1/16 at 120 BPM = 255 * 0.125 s + 1 sample.
    const IrSpan sp = ir_span(p, 48000.0f, 0.0f);
    std::printf("  canvas covers %.3f s, kept %.3f s\n", sp.full / 48000.0, sp.kept / 48000.0);
    CHECK(std::fabs(sp.full - (255 * 6000.0 + 1)) < 1e-6 && sp.kept == 480000.0, "span");
    // Clicking the same cell again removes it.
    m.pencil_down(3 * 16 + 1.0f, 1 * 16 + 1.0f);
    m.pencil_up();
    bool empty = true;
    for (float v : m.cv.paint.re) empty = empty && v == 0.0f;
    CHECK(empty, "pencil toggle removes");
}

static void test_events() {
    std::printf("Echo list: events, move in time, change level, delete\n");
    CanvasModel m;
    m.clear();
    m.prm.mapping = 0;
    m.prm.cells_per_row = 32;
    m.prm.cell_samples = 480.0f;  // 10 ms per cell at 48 kHz
    m.fs = 48000.0f;
    m.brush.level_db = -12.0f;
    m.pencil_down(8 * 5 + 2.0f, 8 * 2 + 2.0f);  // cell n = 2 * 32 + 5 = 69 -> 690 ms
    m.pencil_up();
    m.brush.level_db = -30.0f;
    m.pencil_down(8 * 1 + 2.0f, 0.0f);  // n = 1 -> 10 ms
    m.pencil_up();
    auto ev = m.events();
    std::printf("  %zu events: %.1f ms %.1f dB, %.1f ms %.1f dB\n", ev.size(), ev[0].time_s * 1e3,
                ev[0].level_db, ev[1].time_s * 1e3, ev[1].level_db);
    CHECK(ev.size() == 2 && std::fabs(ev[0].time_s - 0.69) < 1e-9 && std::fabs(ev[0].level_db + 12) < 1e-3 &&
          std::fabs(ev[1].time_s - 0.01) < 1e-9, "event list");
    m.event_move_time(ev[0], 0.300);  // -> n = 30
    m.event_set_level(m.events()[0], -6.0f);
    ev = m.events();
    CHECK(ev.size() == 2 && std::fabs(ev[0].time_s - 0.30) < 1e-9 && std::fabs(ev[0].level_db + 6) < 1e-3 &&
          ev[0].n == 30, "move / level");
    m.event_delete(ev[1]);
    CHECK(m.events().size() == 1, "delete");
    // Spectrogram: event pitch and time; move in pitch.
    CanvasModel s;
    s.clear();
    s.prm.mapping = 2;
    s.pencil_down(51.0f, 128.0f);
    s.pencil_up();
    ev = s.events();
    const double f = kc::additive_row_freq(s.additive_params(), NY, 128);
    CHECK(ev.size() == 1 && ev[0].freq_hz == f && std::fabs(ev[0].time_s - 51.0 / 255 * 2.0) < 1e-9,
          "spectrogram event");
    s.event_move_freq(ev[0], 440.0);
    ev = s.events();
    CHECK(ev.size() == 1 && ev[0].y == kc::additive_freq_row(s.additive_params(), NY, 440.0), "move pitch");
    // The list is capped at the strongest 500.
    CanvasModel big;
    big.clear();
    big.prm.mapping = 2;
    big.brush.radius = 20.0f;
    big.begin_stroke(128, 128, false);
    big.end_stroke();
    ev = big.events();
    CHECK(ev.size() == 500 && ev.front().level_db >= ev.back().level_db, "500 strongest");
    std::printf("  ok\n");
}

static void test_beat_snap() {
    std::printf("Spectrogram beat snap: a dab fills exactly one grid cell in time\n");
    CanvasModel m;
    m.clear();
    m.prm.mapping = 2;
    m.prm.spec_duration_s = 2.0f;
    m.prm.bpm = 120.0f;
    m.prm.note_div = 4;  // grid = 0.5 s = 63.75 columns
    m.brush.beat_snap = true;
    m.brush.hard = true;
    m.brush.radius = 0.5f;
    m.begin_stroke(100.0f, 60.0f, false);
    m.end_stroke();
    int x0 = -1, x1 = -1;
    for (int x = 0; x < NX; ++x)
        if (mag(m, x, 60) > 0.0f) { if (x0 < 0) x0 = x; x1 = x; }
    // Cell 1 spans t in [0.5, 1.0) s -> columns ceil(63.75) .. ceil(127.5) - 1 = 64 .. 127.
    std::printf("  columns %d..%d (expected 64..127)\n", x0, x1);
    CHECK(x0 == 64 && x1 == 127, "beat columns");
}

static std::vector<int> painted_rows(const CanvasModel& m, int x) {
    std::vector<int> r;
    for (int y = 0; y < NY; ++y) if (mag(m, x, y) > 0.0f) r.push_back(y);
    return r;
}

static void test_harmonic() {
    std::printf("Harmonic brush: painted rows sit at k f0 within one row\n");
    for (bool odd : {false, true}) {
        CanvasModel m;
        m.clear();
        m.prm.mapping = 2;
        m.brush.type = kHarmonic;
        m.brush.hard = true;
        m.brush.radius = 2.0f;
        m.brush.strength = 1.0f;
        m.brush.level_db = -10.0f;
        m.brush.harm_odd = odd;
        const kc::AdditiveParams a = m.additive_params();
        const int y0 = kc::additive_freq_row(a, NY, 220.0);
        const double f0 = kc::additive_row_freq(a, NY, y0);
        m.begin_stroke(100.0f, (float)y0, false);
        m.end_stroke();
        const std::vector<int> rows = painted_rows(m, 100);
        // One row step in log frequency.
        const double step = std::log((double)a.f_max / a.f_min) / (NY - 1);
        int expect = 0;
        for (int k = 1; k * f0 <= a.f_max * std::exp(0.5 * step); ++k) if (!odd || k % 2) ++expect;
        double worst = 0.0, worst_db = 0.0;
        for (int y : rows) {
            const double f = kc::additive_row_freq(a, NY, y);
            const int k = (int)std::lround(f / f0);
            worst = std::fmax(worst, std::fabs(std::log(f / (k * f0))) / step);
            const double want = -10.0 - 20.0 * std::log10((double)k);
            worst_db = std::fmax(worst_db, std::fabs(20.0 * std::log10(mag(m, 100, y) / m.cv.peak) - want));
            if (odd) CHECK(k % 2 == 1, "even harmonic painted in odd mode (k=%d)", k);
        }
        std::printf("  f0 %.1f Hz%s: %zu rows (expected %d), worst offset %.2f rows, level err %.1e dB\n", f0,
                    odd ? " odd only" : "", rows.size(), expect, worst, worst_db);
        CHECK((int)rows.size() == expect && worst <= 0.5 + 1e-9 && worst_db < 1e-3, "harmonic rows");
        // Painted cells span the brush width along x.
        CHECK(mag(m, 98, y0) > 0.0f && mag(m, 102, y0) > 0.0f && mag(m, 103, y0) == 0.0f, "harmonic width");
    }
}

static void test_chord() {
    std::printf("Chord brush: row frequencies match the interval ratios 2^(s/12)\n");
    for (int c = 0; c < kChordPresets; ++c) {
        for (bool snap : {false, true}) {
            CanvasModel m;
            m.clear();
            m.prm.mapping = 2;
            m.prm.spec_snap = snap;
            m.brush.type = kChord;
            m.brush.chord = c;
            m.brush.hard = true;
            m.brush.radius = 0.5f;
            m.brush.strength = 1.0f;
            const kc::AdditiveParams a = m.additive_params();
            const int y0 = kc::additive_freq_row(a, NY, 196.0);  // about G3
            const double f0 = kc::additive_row_freq(a, NY, y0);
            m.begin_stroke(60.0f, (float)y0, false);
            m.end_stroke();
            int iv[16];
            const int n = chord_intervals(c, m.brush.chord_custom, iv);
            const double step = std::log((double)a.f_max / a.f_min) / (NY - 1);
            double worst = 0.0;
            int found = 0;
            for (int k = 0; k < n; ++k) {
                const double want = f0 * std::pow(2.0, iv[k] / 12.0);
                const int y = kc::additive_freq_row(a, NY, want);
                if (mag(m, 60, y) > 0.0f) ++found;
                // Unsnapped row frequency vs the exact interval: within half a row.
                kc::AdditiveParams raw = a;
                raw.snap_semitones = false;
                worst = std::fmax(worst, std::fabs(std::log(kc::additive_row_freq(raw, NY, y) / want)) / step);
                if (snap) {  // snapped rows land exactly on the semitone
                    const double fs = kc::additive_row_freq(a, NY, y);
                    CHECK(std::fabs(12.0 * std::log2(fs / f0) - iv[k]) < 1e-6, "snapped interval %d", iv[k]);
                }
            }
            const size_t rows = painted_rows(m, 60).size();
            if (!snap)
                std::printf("  %-12s %d intervals: %d rows found, %zu painted, worst %.2f rows\n", chord_name(c), n,
                            found, rows, worst);
            CHECK(found == n && (int)rows == n && worst <= 0.5 + 1e-9, "chord %s", chord_name(c));
        }
    }
    int iv[16];
    CHECK(chord_intervals(kChordPresets - 1, "0, 3 7;10 99", iv) == 4 && iv[3] == 10, "custom parse");
}

static void test_fade_line() {
    std::printf("Fading line: h(t) = sum g^n delta(t - n Delta) along a row\n");
    CanvasModel m;
    m.clear();
    m.prm.mapping = 0;
    m.prm.painted_only = true;
    m.prm.cell_samples = 100.0f;
    m.brush.type = kFadeLine;
    m.brush.hard = true;
    m.brush.radius = 0.5f;
    m.brush.strength = 1.0f;
    m.brush.level_db = 0.0f;
    m.brush.fade_db = 3.0f;  // random phase stays on: the fading line ignores it
    m.begin_stroke(10.0f, 0.0f, false);
    for (float x = 10.0f; x <= 30.0f; x += 0.37f) m.stroke_to(x, 0.0f);
    m.stroke_to(30.0f, 0.0f);
    m.end_stroke();
    std::vector<float> h;
    Params p = m.prm;
    p.max_len_s = 1.0f;
    build_ir(m.cv, p, 48000.0f, h);
    // Normalised IR: ratios between successive echoes are g = 10^(-3/20).
    const double g = std::pow(10.0, -3.0 / 20.0);
    double worst = 0.0;
    int n_echo = 0;
    for (int n = 0; n <= 20; ++n) {
        const float v = h[(10 + n) * 100];
        if (v != 0.0f) ++n_echo;
        if (n > 0) worst = std::fmax(worst, std::fabs(v / h[(10 + n - 1) * 100] - g));
    }
    int nz = 0;
    for (float v : h) if (v != 0.0f) ++nz;
    std::printf("  %d echoes (expected 21), %d non-zero samples, worst |ratio - g| %.1e\n", n_echo, nz, worst);
    CHECK(n_echo == 21 && nz == 21 && worst < 1e-5, "fading line");
}

static void test_comb_spatter_stamp() {
    std::printf("Comb, spatter and image stamp\n");
    CanvasModel m;
    m.clear();
    m.brush.type = kComb;
    m.brush.hard = true;
    m.brush.radius = 0.5f;
    m.brush.comb_count = 5;
    m.brush.comb_spacing = 10.0f;
    m.begin_stroke(40.0f, 20.0f, false);
    m.end_stroke();
    const std::vector<int> rows = painted_rows(m, 40);
    CHECK(rows.size() == 5 && rows[0] == 20 && rows[4] == 60, "comb rows");
    // Spatter: same seed gives the same dots; holding still adds none.
    CanvasModel a, b;
    a.clear(); b.clear();
    for (CanvasModel* c : {&a, &b}) {
        c->brush.type = kSpatter;
        c->brush.spatter_density = 20;
        c->brush.radius = 10.0f;
        c->brush.spatter_seed = 7;
        c->begin_stroke(128.0f, 128.0f, false);
    }
    for (int f = 0; f < 50; ++f) a.stroke_to(128.0f, 128.0f);
    a.end_stroke(); b.end_stroke();
    int dots = 0, outside = 0;
    for (int y = 0; y < NY; ++y)
        for (int x = 0; x < NX; ++x)
            if (mag(a, x, y) > 0.0f) {
                ++dots;
                if ((x - 128) * (x - 128) + (y - 128) * (y - 128) > 11 * 11) ++outside;
            }
    std::printf("  spatter: %d cells painted, %d outside the radius, repeatable %d\n", dots, outside,
                (int)(a.cv.paint.re == b.cv.paint.re));
    CHECK(dots > 5 && dots <= 20 && outside == 0 && a.cv.paint.re == b.cv.paint.re, "spatter");
    // Stamp: a 2 x 2 image, left half white, right half black.
    CanvasModel s;
    s.clear();
    s.set_stamp({1.0f, 0.0f, 0.5f, 0.0f}, 2, 2);
    s.brush.type = kStamp;
    s.brush.hard = true;
    s.brush.radius = 4.0f;
    s.brush.strength = 1.0f;
    s.brush.level_db = -6.0f;
    s.begin_stroke(100.0f, 100.0f, false);
    s.end_stroke();
    const float top = 20 * std::log10(mag(s, 97, 97) / s.cv.peak), bottom = 20 * std::log10(mag(s, 97, 102) / s.cv.peak);
    std::printf("  stamp: top-left %.2f dB, bottom-left %.2f dB, right %g\n", top, bottom, mag(s, 102, 97));
    CHECK(std::fabs(top + 6.0f) < 1e-3f && std::fabs(bottom + 6.0f + 6.0206f) < 1e-3f && mag(s, 102, 97) == 0.0f,
          "stamp levels");
}

// 24-bit BMP writer (bottom-up rows, padded to 4 bytes).
static bool write_bmp(const char* path, const std::vector<unsigned char>& g, int w, int h) {
    FILE* f = std::fopen(path, "wb");
    if (!f) return false;
    const int row = (3 * w + 3) & ~3, size = 54 + row * h;
    unsigned char hd[54] = {'B', 'M'};
    auto le32 = [&](int at, int v) { for (int k = 0; k < 4; ++k) hd[at + k] = (unsigned char)(v >> (8 * k)); };
    le32(2, size); le32(10, 54); le32(14, 40); le32(18, w); le32(22, h);
    hd[26] = 1; hd[28] = 24; le32(34, row * h);
    std::fwrite(hd, 1, 54, f);
    std::vector<unsigned char> line(row, 0);
    for (int y = h - 1; y >= 0; --y) {
        for (int x = 0; x < w; ++x) line[3 * x] = line[3 * x + 1] = line[3 * x + 2] = g[(size_t)y * w + x];
        std::fwrite(line.data(), 1, row, f);
    }
    std::fclose(f);
    return true;
}

static void test_image_converter() {
    std::printf("Image converter: reconstruct(converted image) matches the input to 8-bit rounding\n");
    // A 256 x 256 test picture: gradient, disc, stripes, a few single pixels.
    const int n = 256;
    std::vector<unsigned char> g8((size_t)n * n);
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x) {
            int v = (x + y) / 2;
            if ((x - 150) * (x - 150) + (y - 90) * (y - 90) < 40 * 40) v = 255;
            if (y > 200 && (x / 4) % 2) v = 30;
            g8[(size_t)y * n + x] = (unsigned char)v;
        }
    g8[5 * n + 7] = 255;
    g8[250 * n + 3] = 0;
    CHECK(write_bmp("test_image.bmp", g8, n, n), "write bmp");
    std::vector<float> px, fit, re, im;
    int w = 0, h = 0;
    std::string err;
    const bool ok = load_image_grey("test_image.bmp", px, w, h, err);
    CHECK(ok && w == n && h == n, "load bmp: %s", err.c_str());
    if (!ok) return;
    fit_image(px, w, h, n, false, fit);
    image_to_kspace(fit, n, re, im);
    // k = 0 at the centre holds the sum of the image; S(-k) = S*(k).
    double sum = 0.0;
    for (float v : fit) sum += v;
    double herm = 0.0;
    for (int y = 1; y < n; ++y)
        for (int x = 1; x < n; ++x) {
            const int i = y * n + x, j = (n - y) * n + (n - x);
            herm = std::fmax(herm, std::fabs(re[i] - re[j]) + std::fabs(im[i] + im[j]));
        }
    // Back through the app's own reconstruction.
    std::vector<unsigned char> mem(16 << 20);
    kc::Arena a(mem.data(), mem.size());
    kc::KspaceImage k;
    k.init(a, n, n);
    kc::KGrid gr;
    gr.nx = gr.ny = n;
    gr.re = re.data();
    gr.im = im.data();
    std::vector<float> mag((size_t)n * n);
    k.reconstruct(gr, mag.data());
    int mism = 0;
    float worst = 0.0f;
    for (int i = 0; i < n * n; ++i) {
        const int back = (int)std::lround(255.0f * mag[i]);
        if (back != g8[i]) ++mism;
        worst = std::fmax(worst, std::fabs(255.0f * mag[i] - g8[i]));
    }
    std::printf("  DC %.1f (sum %.1f), Hermitian max err %.2e, 8-bit mismatches %d, worst %.4f grey levels\n",
                re[128 * n + 128], sum, herm / std::fabs(re[128 * n + 128]), mism, worst);
    CHECK(std::fabs(re[128 * n + 128] - sum) < 1e-3 * sum && im[128 * n + 128] == im[128 * n + 128], "DC");
    CHECK(mism == 0, "8-bit round trip");
    CHECK(herm / std::fabs(re[128 * n + 128]) < 1e-6, "conjugate symmetric");

    // Fitting: a 512 x 256 white image, letterboxed -> rows 64..191 white;
    // cropped -> the whole square white. A 100 x 50 image letterboxes to 256 x 128.
    std::vector<float> wide((size_t)512 * 256, 1.0f), out;
    fit_image(wide, 512, 256, n, false, out);
    CHECK(out[63 * n + 10] == 0.0f && std::fabs(out[64 * n + 10] - 1.0f) < 1e-5f &&
          std::fabs(out[191 * n + 255] - 1.0f) < 1e-5f && out[192 * n + 10] == 0.0f, "letterbox");
    fit_image(wide, 512, 256, n, true, out);
    float mn = 1.0f;
    for (float v : out) mn = std::fmin(mn, v);
    CHECK(mn > 0.99999f, "crop fills");
    // Crop keeps the centre: left half black, right half white, 512 x 256
    // -> the centre 256 columns of the source, split at x = 128.
    for (int y = 0; y < 256; ++y)
        for (int x = 0; x < 512; ++x) wide[(size_t)y * 512 + x] = x < 256 ? 0.0f : 1.0f;
    fit_image(wide, 512, 256, n, true, out);
    CHECK(out[10 * n + 127] == 0.0f && std::fabs(out[10 * n + 128] - 1.0f) < 1e-6f, "crop centre");
    // Mean brightness is preserved by the area resampling.
    std::vector<float> odd((size_t)100 * 50);
    double mean_src = 0.0;
    for (size_t i = 0; i < odd.size(); ++i) mean_src += odd[i] = (float)((i * 37) % 101) / 100.0f;
    mean_src /= odd.size();
    fit_image(odd, 100, 50, n, false, out);
    double mean_out = 0.0;
    for (int y = 64; y < 192; ++y)
        for (int x = 0; x < n; ++x) mean_out += out[(size_t)y * n + x];
    mean_out /= 128.0 * 256.0;
    std::printf("  letterbox / crop geometry ok; mean %.5f -> %.5f after resampling\n", mean_src, mean_out);
    CHECK(std::fabs(mean_src - mean_out) < 1e-4, "mean preserved");
    CHECK(is_image_file("a/B.JPEG") && is_image_file("x.png") && !is_image_file("x.cfl"), "extensions");
}

static void test_defaults() {
    std::printf("Defaults: conjugate symmetry off\n");
    CanvasModel m;
    CHECK(!m.brush.conj_sym, "conjugate symmetry should be off by default");
    m.clear();
    m.brush.hard = true;
    m.brush.radius = 0.5f;
    m.begin_stroke(40, 60, false);
    m.end_stroke();
    CHECK(mag(m, 40, 60) > 0.0f && mag(m, NX - 40, NY - 60) == 0.0f, "no mirror cell");
    std::printf("  ok\n");
}

static void ks(MidiMapper& k, CanvasModel& m, const MidiHost& h, int s, int d1, int d2 = 0) {
    MidiMsg msg;
    msg.status = (std::uint8_t)s;
    msg.d1 = (std::uint8_t)d1;
    msg.d2 = (std::uint8_t)d2;
    k.handle(msg, m, h);
}

static void test_midi_keystep() {
    std::printf("MIDI mapping presets for the KeyStep 37: keys, strips, knobs, pedal, transport\n");
    float mix[2] = {-1.0f, -1.0f};
    MidiHost h;
    h.set_mix = [&](int w, float v) { mix[w] = v; };
    // --- Image mode, spectrogram: notes at the step cursor; chords stack.
    {
        CanvasModel m;
        m.clear();
        m.prm.mapping = 2;
        m.prm.midi_on = true;
        m.midi = midi_preset(2);
        MidiMapper k;
        const int row440 = kc::additive_freq_row(m.additive_params(), NY, 440.0);
        const int row523 = kc::additive_freq_row(m.additive_params(), NY, 523.25);
        const int row659 = kc::additive_freq_row(m.additive_params(), NY, 659.26);
        int a0, a1, b0, b1;
        m.beat_columns(0.0f, &a0, &a1);
        m.beat_columns((float)a1 + 1.0f, &b0, &b1);
        ks(k, m, h, 0x90, 69, 127);  // A4 at step 0
        ks(k, m, h, 0x80, 69, 0);
        ks(k, m, h, 0x90, 72, 127);  // C5 at step 1 ...
        ks(k, m, h, 0x90, 76, 64);   // ... E5 stacked while C5 is held
        ks(k, m, h, 0x80, 72, 0);
        ks(k, m, h, 0x80, 76, 0);
        const bool step0 = mag(m, a0, row440) > 0 && mag(m, a1, row440) > 0 && mag(m, b0, row440) == 0;
        const bool step1 = mag(m, b0, row523) > 0 && mag(m, b1, row523) > 0 && mag(m, b0, row659) > 0 &&
                           mag(m, a0, row523) == 0;
        // Velocity 64 is 20 log10(64/127) = -5.95 dB below velocity 127.
        const float rel = 20.0f * std::log10(mag(m, b0, row659) / mag(m, b0, row523));
        std::printf("  spectrogram: step 0 cols %d-%d A4 %d, step 1 cols %d-%d C5+E5 %d, E5 %.2f dB\n", a0, a1,
                    (int)step0, b0, b1, (int)step1, rel);
        CHECK(step0 && step1 && std::fabs(rel + 5.95f) < 0.1f, "spectrogram notes");
        ks(k, m, h, kMidiStop, 0);  // Stop = undo: E5 goes
        CHECK(mag(m, b0, row659) == 0 && mag(m, b0, row523) > 0, "stop = undo");
        ks(k, m, h, 0xE0, 0x7F, 0x7F);  // pitch strip flick up: cursor +1
        ks(k, m, h, 0xE0, 0x00, 0x40);
        CHECK(k.cursor_x > b1, "pitch flick moves the cursor");
        ks(k, m, h, kMidiStart, 0);
        CHECK(k.cursor_x == 0, "play = cursor to start");
        // Knobs (default CCs), mod strip, learn.
        ks(k, m, h, 0xB0, 74, 127);
        ks(k, m, h, 0xB0, 71, 127);
        ks(k, m, h, 0xB0, 77, 127);
        ks(k, m, h, 0xB0, 1, 0);
        CHECK(m.prm.decay_s == 10.0f && m.prm.predelay_ms == 500.0f && mix[0] == 2.0f && m.prm.bg_level == 0.0f,
              "image knobs");
        k.learn = 6;  // knob 3 (CC 76 -> duration / spacing)
        ks(k, m, h, 0xB0, 20, 5);
        ks(k, m, h, 0xB0, 20, 127);
        CHECK(m.midi.b[6].src == kSrcCC && m.midi.b[6].num == 20 && k.learn < 0 &&
              std::fabs(m.prm.spec_duration_s - 10.0f) < 1e-3f, "knob learn");
        std::printf("  knobs, mod strip, learn ok (%s)\n", k.last_action.c_str());
    }
    // --- Image mode, raster: keys are steps on a 16-per-row grid.
    {
        CanvasModel m;
        m.clear();
        m.prm.mapping = 0;
        m.prm.midi_on = true;
        m.midi = midi_preset(2);
        midi_setup_steps(m);
        MidiMapper k;
        auto step_on = [&](int n) {
            kc::KGrid g;
            g.nx = NX;
            g.ny = NY;
            std::vector<int> sc(NY);
            int cx, cy;
            kc::cell_coords(g, raster_order(m.prm), cell_layout(m.prm, m.fs, m.host_bpm), n, &cx, &cy, sc.data());
            return m.cell_painted((float)cx, (float)cy);
        };
        ks(k, m, h, 0x90, 48, 127);
        ks(k, m, h, 0x90, 50, 100);
        const bool set = step_on(0) && step_on(2) && !step_on(1);
        ks(k, m, h, 0x90, 48, 127);  // again: toggles off
        const bool toggled = !step_on(0) && step_on(2);
        ks(k, m, h, kMidiRecord, 0);  // erase mode
        ks(k, m, h, 0x90, 49, 127);   // empty step: stays empty
        ks(k, m, h, 0x90, 50, 127);   // removes
        const bool erased = !step_on(1) && !step_on(2);
        // The echo lands at step * (1/16 note at 120 BPM) = 6000 samples.
        ks(k, m, h, kMidiRecord, 0);
        ks(k, m, h, 0x90, 51, 127);
        m.prm.painted_only = true;
        std::vector<float> ir;
        build_ir(m.cv, m.prm, 48000.0f, ir);
        int first = -1;
        for (size_t t = 0; t < ir.size(); ++t)
            if (ir[t] != 0.0f) {
                first = (int)t;
                break;
            }
        std::printf("  raster steps: set %d, toggle %d, erase %d, step 3 echo at %d (expected 18000)\n", (int)set,
                    (int)toggled, (int)erased, first);
        CHECK(set && toggled && erased && first == 18000, "raster steps");
    }
    // --- Live mode: grab, freeze, pitch, bend, pedal, transport.
    {
        CanvasModel m;
        m.prm.midi_on = true;
        m.midi = midi_preset(3);
        LiveRunner r([](LiveRunner&) {}, nullptr);
        h.live = &r;
        MidiMapper k;
        ks(k, m, h, 0x90, 72, 127);
        const bool held = r.frozen() && std::fabs(r.rate() - 2.0f) < 1e-5f && std::fabs(mix[0] - 1.8f) < 1e-5f;
        ks(k, m, h, 0xE0, 0x7F, 0x7F);  // +2 semitones
        const bool bent = std::fabs(r.rate() - std::pow(2.0f, 14.0f / 12.0f)) < 1e-3f;
        ks(k, m, h, 0xE0, 0x00, 0x40);
        ks(k, m, h, 0x80, 72, 0);
        const bool released = !r.frozen() && std::fabs(r.rate() - 1.0f) < 1e-5f;
        ks(k, m, h, 0xB0, 64, 127);
        const bool pedal = r.frozen();
        ks(k, m, h, 0xB0, 64, 0);
        ks(k, m, h, 0xB0, 1, 127);
        ks(k, m, h, 0xB0, 74, 0);
        ks(k, m, h, 0xB0, 76, 127);
        ks(k, m, h, 0xD0, 127);
        const bool knobs = std::fabs(m.prm.live_window_ms - 2000.0f) < 0.5f &&
                           std::fabs(m.prm.live_update_ms - 10.0f) < 1e-3f && m.prm.live_gate_db == -10.0f &&
                           m.prm.live_edge_ms == 50.0f;
        ks(k, m, h, kMidiStart, 0);
        const bool on = m.prm.live_on;
        ks(k, m, h, kMidiRecord, 0);
        const bool latch = r.frozen();
        ks(k, m, h, kMidiStop, 0);
        const bool off = !m.prm.live_on && !r.frozen();
        std::printf("  live: hold %d, bend %d, release %d, pedal %d, knobs %d, play %d, rec latch %d, stop %d\n",
                    (int)held, (int)bent, (int)released, (int)pedal, (int)knobs, (int)on, (int)latch, (int)off);
        CHECK(held && bent && released && pedal && knobs && on && latch && off, "live mode controls");
        h.live = nullptr;
    }
}

static void test_midi_generic() {
    std::printf("MIDI mapping: generic instruments, pads, learn, channels, ranges, monitor\n");
    float mix[2] = {-1.0f, -1.0f};
    MidiHost h;
    h.set_mix = [&](int w, float v) { mix[w] = v; };
    // Off: nothing changes, but the monitor lists every message.
    {
        CanvasModel m;
        m.prm.midi_on = false;
        MidiMapper k;
        ks(k, m, h, 0xB0, 7, 127);
        ks(k, m, h, 0x93, 60, 100);
        CHECK(mix[0] < 0.0f && k.received == 2 && k.monitor.size() == 2 &&
              k.monitor.front().result == "MIDI control is off" && k.monitor.front().text.find("C3") != std::string::npos &&
              k.monitor.front().text.find("ch 4") != std::string::npos,
              "monitor while off");
        std::printf("  off: %u received, newest \"%s\" -> %s\n", k.received, k.monitor.front().text.c_str(),
                    k.monitor.front().result.c_str());
        // Unmapped controls say so.
        m.prm.midi_on = true;
        ks(k, m, h, 0xB0, 99, 1);
        CHECK(k.monitor.front().result == "unmapped", "unmapped");
        ks(k, m, h, 0xB0, 7, 127);  // generic keyboard: CC 7 = wet
        CHECK(std::fabs(mix[0] - 2.0f) < 1e-6f && k.monitor.front().result.find("wet") != std::string::npos,
              "default mapping CC 7 = wet");
    }
    // Pads: notes 36-43 are buttons and are not painted.
    {
        CanvasModel m;
        m.clear();
        m.prm.mapping = 2;
        m.prm.midi_on = true;
        m.midi = midi_preset(4);
        m.midi.b.push_back(midi_binding_for(kSrcKeys, 0, kActKeysPaint));  // keys paint too
        MidiMapper k;
        ks(k, m, h, 0x90, 69, 127);  // A4: painted
        ks(k, m, h, 0x80, 69, 0);
        const unsigned rev = m.revision();
        ks(k, m, h, 0x99, 36, 100);  // pad 1 = undo (ch 10)
        ks(k, m, h, 0x89, 36, 0);
        const bool undone = !m.can_undo();
        ks(k, m, h, 0x99, 37, 100);  // pad 2 = redo
        ks(k, m, h, 0x89, 37, 0);
        const bool redone = m.can_undo();
        ks(k, m, h, 0x99, 41, 100);  // erase toggle
        const bool erase = k.erase_keys;
        ks(k, m, h, 0x99, 43, 100);  // next library preset
        const bool lib = k.preset_index == 0;
        std::printf("  pads: undo %d, redo %d, erase %d, library %d (%s)\n", (int)undone, (int)redone, (int)erase,
                    (int)lib, k.last_action.c_str());
        CHECK(rev != 0 && undone && redone && erase && lib, "pad buttons");
    }
    // Learn, channel filter, invert, exponential range, velocity.
    {
        CanvasModel m;
        m.prm.midi_on = true;
        m.midi = midi_preset(6);
        CHECK(m.midi.b.empty(), "empty preset");
        m.midi.b.push_back(midi_binding_for(kSrcCC, 1, kActLiveWindow));  // 10..2000 ms, exponential
        MidiMapper k;
        k.learn = 0;
        ks(k, m, h, 0xB2, 30, 64);  // learns CC 30 (channel 3 message)
        CHECK(m.midi.b[0].src == kSrcCC && m.midi.b[0].num == 30 && k.learn == -1, "learn CC");
        ks(k, m, h, 0xB2, 30, 127);
        const bool top = std::fabs(m.prm.live_window_ms - 2000.0f) < 0.5f;
        ks(k, m, h, 0xB2, 30, 0);
        const bool bottom = std::fabs(m.prm.live_window_ms - 10.0f) < 1e-3f;
        // Exponential: the middle is the geometric mean, sqrt(10 * 2000) = 141 ms.
        MidiMsg mid;
        mid.status = 0xB2; mid.d1 = 30; mid.d2 = 64;
        k.handle(mid, m, h);
        const float expect = 10.0f * std::pow(200.0f, 64.0f / 127.0f);
        const bool geo = std::fabs(m.prm.live_window_ms - expect) < 0.01f;
        // Channel 1 only: a channel-3 message is ignored.
        m.midi.b[0].chan = 0;
        ks(k, m, h, 0xB2, 30, 127);
        const bool chan = std::fabs(m.prm.live_window_ms - expect) < 0.01f;
        ks(k, m, h, 0xB0, 30, 127);
        const bool chan1 = std::fabs(m.prm.live_window_ms - 2000.0f) < 0.5f;
        // Invert.
        m.midi.b[0].invert = true;
        ks(k, m, h, 0xB0, 30, 127);
        const bool inv = std::fabs(m.prm.live_window_ms - 10.0f) < 1e-3f;
        std::printf("  learn CC 30, top %d, bottom %d, middle %.1f ms (exp %d), channel filter %d/%d, invert %d\n",
                    (int)top, (int)bottom, expect, (int)geo, (int)chan, (int)chan1, (int)inv);
        CHECK(top && bottom && geo && chan && chan1 && inv, "ranges and channels");
        // Learn a key for a button: becomes a Note binding.
        m.midi.b.push_back(midi_binding_for(kSrcCC, 1, kActEraseToggle));
        k.learn = 1;
        ks(k, m, h, 0x90, 50, 90);
        ks(k, m, h, 0x80, 50, 0);
        CHECK(m.midi.b[1].src == kSrcNote && m.midi.b[1].num == 50 && !k.erase_keys, "learn a note");
        ks(k, m, h, 0x90, 50, 90);
        CHECK(k.erase_keys, "learned note presses the button");
        // Learn transport and pitch bend.
        m.midi.b.push_back(midi_binding_for(kSrcCC, 1, kActUndo));
        k.learn = 2;
        ks(k, m, h, kMidiStop, 0);
        CHECK(m.midi.b[2].src == kSrcStop, "learn transport");
        m.midi.b.push_back(midi_binding_for(kSrcCC, 1, kActDecay));
        k.learn = 3;
        ks(k, m, h, 0xE0, 0, 0x40);
        CHECK(m.midi.b[3].src == kSrcBend, "learn pitch bend");
        // A mapping survives the text round trip.
        const std::string t = midi_map_to_text(m.midi);
        MidiMap back;
        std::string err;
        CHECK(t.rfind("KSM1:", 0) == 0 && midi_map_from_text("  " + t + "\n", back, err) && back == m.midi,
              "mapping text round trip");
        CHECK(!midi_map_from_text("KSM1:AAAA", back, err) && !midi_map_from_text("hello", back, err),
              "bad mapping text refused");
        std::printf("  mapping text %zu characters for %d bindings\n", t.size(), (int)m.midi.b.size());
    }
    // Every preset survives serialisation.
    for (int i = 0; i < midi_preset_count(); ++i) {
        std::vector<std::uint8_t> bytes;
        const MidiMap pm = midi_preset(i);
        serialize_midi_map(pm, bytes);
        MidiMap back;
        std::size_t used = 0;
        CHECK(deserialize_midi_map(bytes.data(), bytes.size(), &used, back) && used == bytes.size() && back == pm,
              "preset %d round trip", i);
    }
}

static double gain_at(const std::vector<float>& h, double f, double fs = 48000.0) {
    double re = 0, im = 0;
    for (size_t n = 0; n < h.size(); ++n) {
        re += h[n] * std::cos(2 * 3.14159265358979 * f * n / fs);
        im -= h[n] * std::sin(2 * 3.14159265358979 * f * n / fs);
    }
    return std::hypot(re, im);
}
// Mean power over [f1, f2] (log-spaced points), in dB.
static double band_db(const std::vector<float>& h, double f1, double f2) {
    double e = 0;
    const int n = 40;
    for (int i = 0; i < n; ++i) {
        const double g = gain_at(h, f1 * std::pow(f2 / f1, (i + 0.5) / n));
        e += g * g;
    }
    return 10.0 * std::log10(e / n);
}
static double db(double a, double b) { return 20.0 * std::log10(a / b); }

static std::vector<int> nonzero(const std::vector<float>& h, float rel = 1e-3f) {
    float pk = 0;
    for (float v : h) pk = std::max(pk, std::fabs(v));
    std::vector<int> t;
    for (size_t n = 0; n < h.size(); ++n)
        if (std::fabs(h[n]) > rel * pk) t.push_back((int)n);
    return t;
}

static void test_factory_presets() {
    std::printf("Factory presets: each builds, is one undo step, and does what its name says\n");
    const auto& lib = factory_presets();
    CHECK(lib.size() == 16, "16 factory presets");
    std::vector<std::vector<float>> ir(lib.size());
    for (size_t i = 0; i < lib.size(); ++i) {
        CanvasModel m;
        const Canvas before = m.cv;
        CHECK(load_factory_preset(m, (int)i), "load");
        build_ir(m.cv, m.prm, 48000.0f, ir[i]);
        const bool one_step = m.undo() && m.cv.bg.re == before.bg.re && !m.can_undo();
        std::printf("  %-8s %-30s %6zu samples, one undo step %d\n", lib[i].category, lib[i].name, ir[i].size(),
                    (int)one_step);
        CHECK(!ir[i].empty() && one_step, "factory preset builds");
    }
    // Filters (spectrogram presets): compare the response at a few frequencies.
    const auto& lp = ir[7]; const auto& hp = ir[8]; const auto& tel = ir[9]; const auto& cab = ir[13];
    // Band energies (octave-ish bands), so the comb of partials averages out.
    const double lp_r = band_db(lp, 150, 300) - band_db(lp, 3000, 6000);
    const double hp_r = band_db(hp, 4000, 8000) - band_db(hp, 150, 300);
    const double tel_lo = band_db(tel, 700, 1400) - band_db(tel, 70, 140);
    const double tel_hi = band_db(tel, 700, 1400) - band_db(tel, 7000, 11000);
    const double cab_hi = band_db(cab, 1800, 3600) - band_db(cab, 8000, 11000);
    const double cab_lo = band_db(cab, 1800, 3600) - band_db(cab, 35, 50);
    const double flat = band_db(ir[2], 150, 300) - band_db(ir[2], 2000, 4000);
    std::printf("  low-pass 150-300 Hz vs 3-6 kHz %+.1f dB; high-pass 4-8 kHz vs 150-300 Hz %+.1f dB\n", lp_r, hp_r);
    std::printf("  telephone 0.7-1.4 kHz vs 70-140 Hz %+.1f dB, vs 7-11 kHz %+.1f dB\n", tel_lo, tel_hi);
    std::printf("  amp cab 1.8-3.6 kHz vs 8-11 kHz %+.1f dB, vs 35-50 Hz %+.1f dB; plate low vs mid %+.1f dB\n", cab_hi,
                cab_lo, flat);
    CHECK(lp_r > 25 && hp_r > 25 && tel_lo > 25 && tel_hi > 25 && cab_hi > 20 && cab_lo > 15, "filter shapes");
    const double fcs[3] = {450, 1000, 2200};
    for (int k = 0; k < 3; ++k) {
        double best = 0, fbest = 0;
        for (double f = 150; f < 6000; f *= 1.02) {
            const double g = gain_at(ir[10 + k], f);
            if (g > best) { best = g; fbest = f; }
        }
        std::printf("  wah %d: peak at %.0f Hz (target %.0f), %+.1f dB over 2 octaves away\n", k, fbest, fcs[k],
                    db(best, gain_at(ir[10 + k], k == 2 ? fcs[k] / 4 : fcs[k] * 4)));
        CHECK(std::fabs(fbest / fcs[k] - 1.0) < 0.1, "wah centre");
    }
    const auto slap = nonzero(ir[4]), delay = nonzero(ir[5]), comb = nonzero(ir[14]);
    std::printf("  slapback taps %zu at %d, %d; tempo delay taps %zu, 2nd at %d; comb taps at %d, %d\n", slap.size(),
                slap[0], slap.size() > 1 ? slap[1] : -1, delay.size(), delay.size() > 1 ? delay[1] : -1, comb[0],
                comb.size() > 1 ? comb[1] : -1);
    CHECK(slap.size() == 2 && slap[1] - slap[0] == 4800, "slapback 100 ms");
    CHECK(delay.size() == 7 && delay[1] - delay[0] == 12000 &&
          std::fabs(db(std::fabs(ir[5][delay[1]]), std::fabs(ir[5][delay[2]])) - 4.0) < 0.01, "tempo delay");
    CHECK(comb.size() == 2 && comb[1] - comb[0] == 144, "comb 3 ms");
    const double res = db(gain_at(ir[15], 440), gain_at(ir[15], 466.16));
    std::printf("  resonator: A4 vs A#4 %+.1f dB\n", res);
    CHECK(res > 15, "resonator");
}

static void test_user_presets() {
    std::printf("User presets: files and pasteable text\n");
    const std::string dir = "test_presets_tmp";
    std::filesystem::remove_all(dir);
    CanvasModel a;
    a.prm.decay_s = 1.25f;
    a.prm.midi_on = true;
    a.midi = midi_preset(4);
    a.brush.hard = true;
    a.begin_stroke(30, 40, false);
    a.stroke_to(80, 90);
    a.end_stroke();
    std::string err;
    CHECK(save_preset(a, dir, "My / preset", err), "save");
    const auto names = list_presets(dir);
    CHECK(names.size() == 1 && names[0] == "My  preset", "list (name cleaned)");
    CanvasModel b;
    b.clear();
    CHECK(load_preset(b, dir, names[0], true, err) && b.prm == a.prm && b.cv.paint.re != a.cv.paint.re,
          "settings only keeps the canvas");
    CHECK(load_preset(b, dir, names[0], false, err) && b.midi == a.midi && b.cv.paint.re == a.cv.paint.re && b.cv.bg.re == a.cv.bg.re,
          "full load");
    CHECK(b.undo() && b.undo() && !b.can_undo(), "two loads = two undo steps");
    CHECK(delete_preset(dir, names[0], err) && list_presets(dir).empty(), "delete");
    std::filesystem::remove_all(dir);

    // Text: phantom background travels as a reference.
    std::string note;
    const std::string t = preset_to_text(a, false, &note);
    CanvasModel c;
    c.clear();
    c.cv.bg.re[5] = 3.0f;  // a different background on the receiving side
    const bool ok = preset_from_text(c, "  pasted:\n" + t.substr(0, 60) + "\n" + t.substr(60) + "  ", false, err);
    std::printf("  phantom + strokes: %zu characters (%s), round trip %d\n", t.size(), note.c_str(),
                (int)(ok && c.prm == a.prm && c.cv.bg.re == a.cv.bg.re && c.cv.paint.re == a.cv.paint.re &&
                      c.cv.paint.im == a.cv.paint.im && c.cv.peak == a.cv.peak));
    CHECK(t.rfind("KSC1:", 0) == 0 && t.size() < 40000, "short text");
    CHECK(ok && c.prm == a.prm && c.cv.bg.re == a.cv.bg.re && c.cv.paint.re == a.cv.paint.re &&
          c.cv.paint.im == a.cv.paint.im, "text round trip");
    // Factory background as a reference.
    CanvasModel f;
    load_factory_preset(f, 1);  // concert hall: a noise background
    const std::string tf = preset_to_text(f, false);
    CanvasModel g;
    CHECK(preset_from_text(g, tf, false, err) && g.cv.bg.re == f.cv.bg.re && g.prm == f.prm,
          "factory background by reference");
    std::printf("  concert hall: %zu characters\n", tf.size());
    // A custom background: left out (receiver keeps theirs) or included.
    CanvasModel h;
    std::vector<float> re((size_t)NX * NY, 0.0f), im((size_t)NX * NY, 0.0f);
    for (int i = 0; i < NX * NY; ++i) re[i] = (float)((i * 2654435761u) % 1000) / 1000.0f;
    h.set_background(re, im);
    const std::string t_out = preset_to_text(h, false, &note), t_in = preset_to_text(h, true);
    CanvasModel r1, r2;
    const auto keep = r1.cv.bg.re;
    CHECK(preset_from_text(r1, t_out, false, err) && r1.cv.bg.re == keep, "custom background left out");
    CHECK(preset_from_text(r2, t_in, false, err) && r2.cv.bg.re == h.cv.bg.re, "custom background included");
    std::printf("  custom background: %zu characters without (%s), %zu with\n", t_out.size(), note.c_str(),
                t_in.size());
    // Settings only, and damaged text.
    CanvasModel s1;
    const auto paint0 = s1.cv.paint.re;
    CHECK(preset_from_text(s1, t, true, err) && s1.prm == a.prm && s1.cv.paint.re == paint0, "text settings only");
    std::string bad = t;
    bad[bad.size() / 2] = bad[bad.size() / 2] == 'A' ? 'B' : 'A';
    CanvasModel s2;
    const bool rejected = !preset_from_text(s2, bad.substr(0, bad.size() / 2), false, err) &&
                          !preset_from_text(s2, "hello", false, err);
    std::printf("  damaged text rejected %d (%s)\n", (int)rejected, err.c_str());
    CHECK(rejected && !s2.can_undo(), "damaged text");
}

// Audio-file response: the chosen part of the clip, resampled, reversed,
// scaled to unit energy, saved with the state.
static void test_audio_file() {
    std::printf("audio file response\n");
    CanvasModel m;
    auto a = std::make_shared<AudioClip>();
    a->fs = 24000;  // half the build rate: every other output sample is a source sample
    a->name = "ramp.wav";
    for (int i = 0; i < 24000; ++i) a->s.push_back(std::sin(0.01f * i) * (1.0f - i / 24000.0f));
    m.cv.clip = a;
    m.prm.ir_source = 1;
    m.prm.file_start_s = 0.25f;
    m.prm.file_len_s = 0.5f;
    std::vector<float> h;
    const int n = build_ir(m.cv, m.prm, 48000.0f, h);
    double e = 0.0;
    for (float v : h) e += (double)v * v;
    // Source sample 6000 + k sits at output 2k (inside the edge fades, compare ratios).
    const float r1 = h[2000] / h[4000], r2 = a->s[7000] / a->s[8000];
    std::printf("  length %d (expect 24000), energy %.6f, ratio %.5f vs %.5f\n", n, e, r1, r2);
    CHECK(n == 24000 && std::fabs(e - 1.0) < 1e-4 && std::fabs(r1 - r2) < 1e-3f, "file response");
    m.prm.file_reverse = true;
    std::vector<float> hr;
    build_ir(m.cv, m.prm, 48000.0f, hr);
    // The edge fades fall on different parts, so the overall scale differs: compare shapes.
    const float rr = hr[n - 1 - 2000] / hr[n - 1 - 4000];
    std::printf("  reversed: %zu samples, ratio %.5f vs %.5f\n", hr.size(), rr, r1);
    CHECK((int)hr.size() == n && std::fabs(rr - r1) < 1e-3f, "reversed");
    m.prm.file_reverse = false;
    m.prm.predelay_ms = 10.0f;
    std::vector<float> hp;
    build_ir(m.cv, m.prm, 48000.0f, hp);
    CHECK((int)hp.size() == n + 480 && hp[100] == 0.0f && std::fabs(hp[480 + 4000] - h[4000]) < 1e-5f, "pre-delay");
    // State round trip keeps the clip (16-bit) and the settings.
    std::vector<std::uint8_t> blob;
    m.serialize(blob);
    CanvasModel b;
    const bool ok = b.deserialize(blob.data(), blob.size());
    float err = 0.0f;
    if (ok && b.cv.clip)
        for (std::size_t i = 0; i < a->s.size(); ++i) err = std::max(err, std::fabs(b.cv.clip->s[i] - a->s[i]));
    std::printf("  state %zu bytes, loaded %d, max sample error %.2e\n", blob.size(), (int)ok, err);
    CHECK(ok && b.cv.clip && b.cv.clip->fs == 24000 && b.cv.clip->name == "ramp.wav" && b.prm == m.prm &&
          err < 1e-4f, "file state");
    // No clip: a single impulse (sound passes through).
    m.cv.clip.reset();
    build_ir(m.cv, m.prm, 48000.0f, h);
    CHECK(h.size() == 1 && h[0] == 1.0f, "no clip");
}

// Keys pitch: one canvas row lasts one cycle of the key's note; the
// response repeats at that period; change smoothing scales the crossfade.
static void test_key_pitch() {
    std::printf("key pitch\n");
    const float fs = 48000.0f;
    CanvasModel m;
    m.fs = fs;
    m.prm.mapping = 0;
    m.prm.tempo_sync = true;
    m.prm.cells_per_row = 16;
    m.prm.midi_on = true;
    m.midi = midi_preset(5);
    CHECK(m.midi.b[0].action == kActKeysPitch, "synth preset");
    const std::string r = key_pitch(m.prm, 57, fs, 0.0f);  // A3 = 220 Hz
    const double row = 16.0 * m.prm.cell_samples;
    std::printf("  A3: %s, cell %.3f samples, row %.2f samples (want %.2f)\n", r.c_str(), m.prm.cell_samples, row,
                fs / 220.0);
    CHECK(!m.prm.tempo_sync && std::fabs(row - fs / 220.0) < 0.01, "A3 period");
    // Too high for 16 steps per row (48000 / 16 = 3000 Hz top): octaves down.
    key_pitch(m.prm, 69 + 36, fs, 0.0f);  // A7 = 3520 Hz
    CHECK(std::fabs(16.0 * m.prm.cell_samples - fs / 1760.0) < 0.01, "octave down");
    // Through the mapper: a note-on sets the spacing; transpose shifts it.
    MidiMapper k;
    MidiHost h;
    m.midi.b[0].lo = 12;
    ks(k, m, h, 0x90, 57, 100);
    CHECK(std::fabs(16.0 * m.prm.cell_samples - fs / 440.0) < 0.01, "mapped key + transpose (%s)",
          k.last_action.c_str());
    // Change smoothing.
    CHECK(canvas_fade_blocks(fs, 128, 15.0f) == 6 && canvas_fade_blocks(fs, 128, 300.0f) == 113 &&
              canvas_fade_blocks(fs, 128, 10000.0f) == canvas_fade_blocks(fs, 128, kCanvasFadeMaxMs),
          "smoothing blocks");
}

#include "fx_model_tests.inc"

int main() {
    test_stroke_strength();
    test_undo_redo();
    test_defaults();
    test_state();
    test_layers();
    test_spacing_and_pencil();
    test_events();
    test_beat_snap();
    test_harmonic();
    test_chord();
    test_fade_line();
    test_comb_spatter_stamp();
    test_image_converter();
    test_midi_keystep();
    test_midi_generic();
    test_factory_presets();
    test_user_presets();
    test_audio_file();
    test_key_pitch();
    test_fx_model();
    std::printf(g_fail ? "\n%d FAILURE(S)\n" : "\nALL MODEL TESTS PASSED\n", g_fail);
    return g_fail ? 1 : 0;
}
