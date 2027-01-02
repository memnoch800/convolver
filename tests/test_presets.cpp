// Tests of presets.h: text, files, apply, undo. argv[1]: folder with samples
// written by version 0.13 (tests/data).
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include "../desktop/shared/fx_model.h"
#include "../desktop/shared/midi_map.h"
#include "../desktop/shared/presets.h"
using namespace kcui;
namespace fs = std::filesystem;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { ++fails; std::printf("FAIL line %d: ", __LINE__); std::printf(__VA_ARGS__); std::puts(""); } } while (0)

static bool same_layer(const Layer& a, const Layer& b, double tol) {
    double mx = 0;
    for (std::size_t i = 0; i < a.re.size(); ++i) mx = std::max(mx, std::hypot((double)a.re[i], (double)a.im[i]));
    for (std::size_t i = 0; i < a.re.size(); ++i) {
        const double m = std::hypot((double)a.re[i], (double)a.im[i]);
        const double d = std::hypot((double)a.re[i] - b.re[i], (double)a.im[i] - b.im[i]);
        if (m == 0 ? d != 0 : d > tol * m + (m < 1e-6 * mx ? m : 0)) return false;
    }
    return true;
}
static double ir_diff(const CanvasModel& a, const CanvasModel& b) {
    std::vector<float> x, y;
    build_ir(a.cv, a.prm, 48000, x);
    build_ir(b.cv, b.prm, 48000, y);
    if (x.size() != y.size()) return 1;
    double e = 0, p = 1e-30;
    for (std::size_t i = 0; i < x.size(); ++i) { e += (x[i] - y[i]) * (double)(x[i] - y[i]); p += x[i] * (double)x[i]; }
    return std::sqrt(e / p);
}
static bool same_rack(const FxState& a, const FxState& b, bool frames) {
    std::vector<std::uint8_t> x, y;
    FxState c = b;
    c.fast_frames = a.fast_frames;
    serialize_fx(a, x, frames);
    serialize_fx(c, y, frames);
    return x == y;
}
static CanvasModel painted() {
    CanvasModel a;
    a.prm.decay_s = 1.25f;
    a.prm.midi_on = true;
    a.midi = midi_preset(4);
    a.fx.s.macro[2] = 0.75f;
    a.brush.hard = true;
    a.begin_stroke(30, 40, false);
    a.stroke_to(80, 90);
    a.end_stroke();
    return a;
}
static bool equal_all(const CanvasModel& a, const CanvasModel& b, double tol) {
    return a.prm == b.prm && a.midi == b.midi && same_rack(a.fx, b.fx, false) && same_layer(a.cv.bg, b.cv.bg, tol) &&
           same_layer(a.cv.paint, b.cv.paint, tol) && a.cv.peak == b.cv.peak;
}
static ParsedPreset parse(const std::string& t, bool want = true, std::string* e = nullptr) {
    ParsedPreset p;
    std::string err;
    const bool ok = parse_preset_text(t, p, err);
    CHECK(ok == want, "parse %d, wanted %d (%s) for %.40s", (int)ok, (int)want, err.c_str(), t.c_str());
    CHECK(ok || !err.empty(), "an error sentence");
    if (e) *e = err;
    return p;
}
static bool has(const std::string& s, const char* w) { return s.find(w) != std::string::npos; }

static void text_round_trip() {
    const CanvasModel a = painted();
    PresetTextInfo info;
    const std::string t = preset_to_text(a, {"Gr\xc3\xb6\xc3\x9f" "e", "Halls", "line one\nline two"}, false, &info);
    std::printf("stroke: %zu characters\n", t.size());
    CHECK(t.rfind("KSC2:", 0) == 0 && t.find_first_of(" \r\n\t") == std::string::npos && info.chars == t.size(), "one line");
    CHECK(t.size() <= 7000, "stroke text is %zu characters", t.size());
    CHECK(info.warnings.empty(), "no warnings");
    const ParsedPreset p = parse(t);
    CHECK(equal_all(a, p.model, 1e-3) && p.warnings.empty() && !p.background_missing, "stroke round trip");
    CHECK(ir_diff(a, p.model) < 1e-3, "same response");
    CHECK(p.meta.name == "Gr\xc3\xb6\xc3\x9f" "e" && p.meta.category == "Halls" && p.meta.notes == "line one\nline two", "meta");
    for (float rate : {44100.0f, 48000.0f, 96000.0f})
        for (int i = 0; i < (int)factory_presets().size(); ++i) {
            CanvasModel f;
            f.fs = rate;
            load_factory_preset(f, i, rate);
            bool cells = false;
            for (float v : f.cv.paint.re) cells |= v != 0;
            const std::string x = preset_to_text(f, {}, false, &info);
            if (rate == 48000.0f) std::printf("%s: %zu\n", factory_presets()[i].name, x.size());
            CHECK(cells || x.size() <= 1900, "%s: %zu characters", factory_presets()[i].name, x.size());
            CHECK(info.warnings.empty(), "factory: no warning");
            CanvasModel g = parse(x).model;
            CHECK(equal_all(f, g, 1e-3), "%s at %.0f", factory_presets()[i].name, rate);
            CHECK(g.cv.bg_tag == 100 + i, "origin kept");
            f.cv.bg_tag = -1;  // a project from an older version forgot it
            const std::string y = preset_to_text(f, {}, false, &info);
            CHECK(info.warnings.empty() && equal_all(f, parse(y).model, 1e-3), "%s recognised", factory_presets()[i].name);
        }
    CanvasModel r;
    r.load_random_phantom(77);
    std::string x = preset_to_text(r, {}, false, &info);
    CHECK(info.warnings.empty() && x.size() <= 1900 && equal_all(r, parse(x).model, 1e-3), "random phantom");
    CanvasModel z;
    z.clear();
    x = preset_to_text(z, {}, false);
    CHECK(x.size() <= 1900 && equal_all(z, parse(x).model, 0), "empty canvas (%zu)", x.size());
    // A paint layer without symmetry, with a wide range of levels.
    CanvasModel w;
    std::mt19937 g(5);
    for (int i = 0; i < 3000; ++i) {
        const int k = (int)(g() % w.cv.paint.re.size());
        w.cv.paint.re[k] = std::pow(10.0f, -(float)(g() % 5)) * ((g() & 1) ? 1.0f : -1.0f);
        w.cv.paint.im[k] = (g() % 3) ? 0.3f * w.cv.paint.re[k] : 0.0f;
    }
    CHECK(equal_all(w, parse(preset_to_text(w, {}, false)).model, 1e-3), "paint without symmetry");
}

static void text_left_out() {
    CanvasModel h;
    std::vector<float> re((std::size_t)NX * NY), im((std::size_t)NX * NY, 0.0f);
    for (std::size_t i = 0; i < re.size(); ++i) re[i] = (float)((i * 2654435761u) % 1000) / 1000.0f;
    h.set_background(re, im);
    PresetTextInfo info;
    ParsedPreset p = parse(preset_to_text(h, {}, false, &info));
    CHECK(info.warnings.size() == 1 && p.warnings.size() == 1 && p.background_missing, "custom background: warned");
    CanvasModel me;
    const Layer mine = me.cv.bg;
    apply_preset(me, p, {});
    CHECK(me.cv.bg.re == mine.re && me.cv.bg_tag == 1, "receiver keeps the background");
    p = parse(preset_to_text(h, {}, true, &info));
    CHECK(info.warnings.empty() && !p.background_missing && same_layer(h.cv.bg, p.model.cv.bg, 1e-3), "included");
    // Audio clip.
    CanvasModel c;
    auto clip = std::make_shared<AudioClip>();
    clip->s.assign(4000, 0.5f);
    clip->name = "plate.wav";
    c.cv.clip = clip;
    preset_to_text(c, {}, false, &info);
    CHECK(info.warnings.empty(), "unused clip: silent");
    c.prm.ir_source = 1;
    p = parse(preset_to_text(c, {}, false, &info));
    CHECK(info.warnings.size() == 1 && has(info.warnings[0], "plate.wav") && p.clip_missing && p.warnings.size() == 1, "clip warned");
    CanvasModel d;
    apply_preset(d, p, {});
    CHECK(d.prm.ir_source == 1 && !d.cv.clip, "applies without a clip");
    CanvasModel e;
    e.cv.clip = clip;
    apply_preset(e, p, {});
    CHECK(e.cv.clip == clip, "receiver keeps the clip");
    // Frames.
    CanvasModel f;
    std::vector<float> fr(500, 0.1f);
    f.fx.frame[2] = fx_make_frame(fr.data(), 500, 48000, "a");
    f.fx.frame[5] = fx_make_frame(fr.data(), 500, 48000, "b");
    p = parse(preset_to_text(f, {}, false, &info));
    CHECK(info.warnings.size() == 1 && has(info.warnings[0], "2") && p.frames_missing, "frames warned");
    CanvasModel k;
    k.fx.frame[0] = f.fx.frame[2];
    k.fx.fast_frames = false;
    apply_preset(k, p, {});
    CHECK(k.fx.frame[0] == f.fx.frame[2] && !k.fx.frame[2] && !k.fx.fast_frames, "receiver keeps frames and speed");
}

static void pasted() {
    const CanvasModel a = painted();
    const std::string n = preset_to_text(a, {"P", "", ""}, false);
    std::ifstream of(std::string(".") + "/old_ksc1.txt");
    const std::string o((std::istreambuf_iterator<char>(of)), std::istreambuf_iterator<char>());
    CHECK(o.size() > 1000, "old sample");
    CanvasModel old;
    load_factory_preset(old, 1);
    old.prm.decay_s = 1.75f;
    old.fx.s.macro[1] = 0.5f;
    old.midi = midi_preset(0);  // the default of that version; the text carries it
    for (int v = 0; v < 2; ++v) {
        const std::string& t = v ? o : n;
        const CanvasModel& want = v ? old : a;
        auto good = [&](const char* what, const std::string& s) {
            const ParsedPreset p = parse(s);
#ifdef __GLIBCXX__
            const bool same = equal_all(want, p.model, 1e-3);
#else
            // The old sample holds noise drawn with GCC's std::normal_distribution,
            // which other libraries draw in another order: everything else must match.
            const bool same = v ? want.prm == p.model.prm && want.midi == p.model.midi && same_rack(want.fx, p.model.fx, false) &&
                                      same_layer(want.cv.paint, p.model.cv.paint, 1e-3)
                                : equal_all(want, p.model, 1e-3);
#endif
            CHECK(same, "%s, KSC%d", what, v ? 1 : 2);
        };
        auto ins = [&](const std::string& x) { return t.substr(0, 99) + x + t.substr(99, 700) + x + t.substr(799) + x; };
        good("plain", t);
        good("quotes", "\"" + t + "\"");
        good("backticks", "`" + t + "`");
        good("code block", "```\n" + t + "\n```");
        good("bold", "**" + t + "**");
        good("sentence", "Try this: " + t + "\nIt is great! Let me know, OK?");
        good("words", t + "\nenjoy it");
        good("full stop", t + ".");
        good("brackets", "(" + t + ")");
        good("CRLF wrapped", ins("\r\n"));
        good("mail quote", "> " + ins("\r\n> > "));
        good("tab", ins("\t"));
        for (const char* u : {"\xc2\xa0", "\xc2\xad", "\xe2\x80\x8b", "\xe2\x80\x8d", "\xe2\x80\x8f", "\xe2\x80\xa8", "\xe2\x80\xaf", "\xe2\x81\xa0", "\xef\xbb\xbf"})
            good("invisible character", u + ins(u));
        good("prefix case", (v ? "ksc1:" : "Ksc2:") + t.substr(5));
        good("space after prefix", t.substr(0, 5) + " \n" + t.substr(5));
        std::string pc, url;
        for (char c : t) {
            pc += c == '+' ? "%2B" : c == '/' ? "%2f" : c == '=' ? "%3D" : std::string(1, c);
            url += c == '+' ? '-' : c == '/' ? '_' : c;
        }
        good("percent codes", pc);
        good("URL alphabet", url);
        good("twice", t + "\n" + t);
        good("after a broken one", t.substr(0, 300) + "\n\n" + t);
        good("prefix mentioned before", "a text that starts with KSC2: or KSC1: like this\n" + t);
        // Damage.
        std::string e;
        for (std::size_t cut : {(std::size_t)6, (std::size_t)40, t.size() / 2, t.size() - 200, t.size() - 9, t.size() - 5}) parse(t.substr(0, cut), false, &e);
        if (!v) CHECK(has(e, "cut off"), "says cut off: %s", e.c_str());
        std::mt19937 g(9);
        for (int k = 0; k < 40; ++k) {
            std::string b = t;
            const std::size_t at = 5 + g() % (t.size() - 12);
            b[at] = b[at] == 'A' ? 'B' : 'A';
            if (b == t) continue;
            ParsedPreset p;
            // The old format's zero runs: some changes unpack to the very same data, which is no damage.
            CHECK(!parse_preset_text(b, p, e) || (v && equal_all(parse(t).model, p.model, 0)), "changed character %zu noticed, KSC%d", at, v ? 1 : 2);
        }
    }
    std::string e;
    parse("", false, &e);
    parse("hello", false, &e);
    CHECK(has(e, "KSC2"), "names the prefix: %s", e.c_str());
    parse("KSC2:", false);
    parse("KSC1:", false);
    parse("KSC2:////////////////", false);
    std::string b = n;
    b[n.size() / 2] = b[n.size() / 2] == 'A' ? 'B' : 'A';
    parse(b, false, &e);
    CHECK(has(e, "damaged"), "says damaged: %s", e.c_str());
    // Random input never crashes or hangs.
    std::mt19937 g(3);
    const auto t0 = std::chrono::steady_clock::now();
    for (int k = 0; k < 300; ++k) {
        std::string s = k % 2 ? "KSC1:" : "KSC2:";
        const int len = (int)(g() % 3000);
        for (int i = 0; i < len; ++i) s += "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"[g() % 64];
        ParsedPreset p;
        CHECK(!parse_preset_text(s, p, e), "random text refused");
    }
    std::string many;
    for (int k = 0; k < 20000; ++k) many += "KSC2:AAAA ";
    parse(many, false);
    CHECK(std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() < 60, "fast enough");
}

static void files(const std::string& samples) {
    const std::string dir = "lib \xc3\xa9 \xe6\x97\xa5";
    std::error_code ec;
    fs::remove_all(fs::u8path(dir), ec);
    CHECK(scan_presets(dir).empty(), "missing folder");
    CanvasModel a = painted();
    std::vector<float> fr(500, 0.1f);
    a.fx.frame[2] = fx_make_frame(fr.data(), 500, 48000, "a");
    auto clip = std::make_shared<AudioClip>();
    clip->s.assign(4000, 0.5f);
    a.cv.clip = clip;
    std::string err;
    CHECK(save_preset(a, dir, {"  ", "", ""}, false, err) == SaveResult::Failed && !err.empty(), "empty name");
    const std::string uni = "Gr\xc3\xb6\xc3\x9f" "e \xe6\x97\xa5";
    CHECK(save_preset(a, dir, {uni, "Halls", "big, slow"}, false, err) == SaveResult::Saved, "save: %s", err.c_str());
    CHECK(save_preset(a, dir, {"alpha", "", ""}, false, err) == SaveResult::Saved, "save 2");
    CHECK(save_preset(a, dir, {"Beta", "Halls", ""}, false, err) == SaveResult::Saved, "save 3");
    CHECK(save_preset(CanvasModel(), dir, {"ALPHA", "", ""}, false, err) == SaveResult::Exists, "exists, any case");
    ParsedPreset p;
    CHECK(read_preset(dir, "alpha", p, err) && equal_all(a, p.model, 0) && same_rack(a.fx, p.model.fx, true) &&
              p.model.cv.clip && p.model.cv.clip->s.size() == 4000, "exact round trip, nothing overwritten");
    CHECK(read_preset(dir, uni, p, err) && p.meta.name == uni && p.meta.category == "Halls" && p.meta.notes == "big, slow", "meta");
    CanvasModel b;
    b.prm.decay_s = 0.5f;
    CHECK(save_preset(b, dir, {"alpha", "Rooms", ""}, true, err) == SaveResult::Saved && read_preset(dir, "alpha", p, err) &&
              p.model.prm == b.prm && p.meta.category == "Rooms", "overwrite");
    for (auto& it : fs::directory_iterator(fs::u8path(dir)))
        CHECK(it.path().extension() == ".kcpreset", "no temporary file left: %s", it.path().u8string().c_str());
    // Listing, damaged and foreign files.
    { std::ofstream(fs::u8path(dir) / "broken.kcpreset", std::ios::binary) << "nonsense"; }
    { std::ofstream(fs::u8path(dir) / "notes.txt") << "x"; }
    auto v = scan_presets(dir);
    CHECK(v.size() == 4 && v[0].meta.name == "alpha" && v[1].meta.name == "Beta" && v[2].meta.name == "broken" && v[3].meta.name == uni,
          "sorted without case (%zu)", v.size());
    CHECK(v.size() == 4 && v[0].ok && v[0].meta.category == "Rooms" && !v[2].ok && !v[2].error.empty() && v[3].modified > 0, "entries");
    CHECK(preset_matches({"Big Hall", "Rooms", "cold stone"}, "STONE hall") && !preset_matches({"Big Hall", "", ""}, "hall x") &&
              preset_matches({"a", "", ""}, "  "), "search");
    // One byte changed inside.
    {
        const fs::path f = fs::u8path(dir) / "Beta.kcpreset";
        std::fstream io(f, std::ios::in | std::ios::out | std::ios::binary);
        io.seekp(500000);
        io.put('\x55');
    }
    CanvasModel keep;
    const unsigned rev = keep.revision();
    CHECK(!read_preset(dir, "Beta", p, err) && has(err, "damaged"), "damage noticed: %s", err.c_str());
    CHECK(!read_preset(dir, "nothing here", p, err) && !err.empty() && keep.revision() == rev, "missing file");
    // Old files, and text files.
    CHECK(read_preset_file(samples + "/old_file.kcpreset", p, err) && p.meta.name == "old_file" && p.model.prm.decay_s == 1.75f, "old file: %s", err.c_str());
    CHECK(read_preset_file(samples + "/old_ksc1.txt", p, err) && p.model.prm.decay_s == 1.75f, "text file: %s", err.c_str());
    // Edit, rename, delete, restore.
    CHECK(set_preset_meta(dir, "alpha", "Caves", "wet", err) && read_preset(dir, "alpha", p, err) && p.meta.category == "Caves" &&
              p.meta.notes == "wet" && p.model.prm == b.prm, "edit meta");
    CHECK(!rename_preset(dir, "alpha", uni, err) && !err.empty() && read_preset(dir, "alpha", p, err), "rename onto another");
    CHECK(rename_preset(dir, "alpha", "Alpha", err) && scan_presets(dir)[0].meta.name == "Alpha", "change of case");
    CHECK(rename_preset(dir, "Alpha", "Gamma", err) && read_preset(dir, "Gamma", p, err) && p.meta.name == "Gamma" && p.meta.category == "Caves", "rename");
    CHECK(delete_preset(dir, "Gamma", err) && !read_preset(dir, "Gamma", p, err) && scan_presets(dir).size() == 3, "delete");
    CHECK(save_preset(a, dir, {"Gamma", "second", ""}, false, err) == SaveResult::Saved && delete_preset(dir, "Gamma", err), "delete a second one");
    CHECK(restore_preset(dir, "Gamma", err) && read_preset(dir, "Gamma", p, err) && p.meta.category == "second", "restore the latest");
    CHECK(!restore_preset(dir, "Gamma", err) && read_preset(dir, "Gamma", p, err) && p.meta.category == "second", "restore never overwrites");
    CHECK(!delete_preset(dir, "nothing here", err), "delete a missing one");
    // Names.
    CHECK(clean_preset_name(" a/b:c*?\"<>|\\d\n. ") == "abcd", "forbidden characters: '%s'", clean_preset_name(" a/b:c*?\"<>|\\d\n. ").c_str());
    CHECK(clean_preset_name("con") == "con_" && clean_preset_name("LPT1") == "LPT1_" && clean_preset_name("...") == "" && clean_preset_name("console") == "console", "reserved names");
    std::string lng;
    for (int i = 0; i < 60; ++i) lng += "\xc3\xa9";
    const std::string cut = clean_preset_name("a" + lng);
    CHECK(cut.size() == 79 && cut.substr(77) == "\xc3\xa9", "cut between characters (%zu)", cut.size());
    fs::remove_all(fs::u8path(dir), ec);
}

static void apply_and_undo() {
    ParsedPreset p;
    p.model = painted();
    load_factory_preset(p.model, 1);
    p.model.midi = midi_preset(4);
    p.model.prm.decay_s = 2.5f;
    p.model.fx.s.macro[0] = 0.9f;
    for (int bits = 0; bits < 16; ++bits) {
        PresetParts q;
        q.canvas = bits & 1; q.settings = bits & 2; q.rack = bits & 4; q.midi = bits & 8;
        CanvasModel m, was = m;
        m.fx.fast_frames = false;
        apply_preset(m, p, q);
        auto state = [&](const CanvasModel& c, const CanvasModel& d) {
            const CanvasModel& n = d;
            return (c.cv.bg.re == (q.canvas ? n : was).cv.bg.re) && (c.prm == (q.settings ? n : was).prm) &&
                   same_rack(c.fx, (q.rack ? n : was).fx, true) && (c.midi == (q.midi ? n : was).midi);
        };
        CHECK(state(m, p.model) && !m.fx.fast_frames, "parts %d", bits);
        CHECK(m.undo() && !m.can_undo() && state(m, was), "undo brings everything back %d", bits);
        CHECK(m.redo() && state(m, p.model) && !m.can_redo(), "redo %d", bits);
    }
    CanvasModel m;
    m.prm.decay_s = 0.7f;
    m.push_undo();
    m.cv.paint.re[5] = 1.0f;
    m.prm.decay_s = 0.9f;
    CHECK(m.undo() && m.cv.paint.re[5] == 0.0f && m.prm.decay_s == 0.9f, "ordinary step leaves settings");
    CanvasModel f;
    const Params before = f.prm;
    load_factory_preset(f, 7);
    const Params after = f.prm;
    CHECK(!(before == after) && f.undo() && f.prm == before && f.redo() && f.prm == after, "library preset: undo and redo");
    // Mixed steps in order.
    CanvasModel x;
    x.push_undo(); x.cv.paint.re[1] = 1; x.touch();
    apply_preset(x, p, {});
    x.push_undo(); x.cv.paint.re[2] = 2; x.touch();
    CHECK(x.undo() && x.prm == p.model.prm && x.undo() && x.cv.paint.re[1] == 1 && x.prm == before && x.undo() && x.cv.paint.re[1] == 0 && !x.can_undo(), "mixed undo");
    CHECK(x.redo() && x.prm == before && x.redo() && x.prm == p.model.prm && x.redo() && x.cv.paint.re[2] == 2, "mixed redo");
    // The origin of the background is saved with the project.
    std::vector<std::uint8_t> blob;
    f.serialize(blob);
    CanvasModel g;
    CHECK(g.deserialize(blob.data(), blob.size()) && g.cv.bg_tag == 107, "origin saved (%d)", g.cv.bg_tag);
    std::vector<std::uint8_t> old(blob.begin(), blob.end() - 16);
    CHECK(g.deserialize(old.data(), old.size()) && g.cv.bg_tag == -1 && g.prm == f.prm, "older project");
}

int main(int argc, char** argv) {
    const std::string samples = argc > 1 ? argv[1] : ".";
    std::error_code ec;
    if (samples != ".") fs::copy_file(samples + "/old_ksc1.txt", "old_ksc1.txt", fs::copy_options::overwrite_existing, ec);
    CHECK(factory_presets().size() == 16, "factory presets");
    text_round_trip();
    text_left_out();
    pasted();
    files(samples);
    apply_and_undo();
    std::printf(fails ? "%d FAILED\n" : "ALL PRESET TESTS PASSED\n", fails);
    return fails ? 1 : 0;
}
