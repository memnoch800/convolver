// The screen of the shape source: a drawing to grab and turn, and its knobs.
#include <algorithm>
#include <cmath>
#include <cstdio>

#include "imgui.h"
#include "painter.h"
#include "style.h"
#include "widgets.h"

namespace kcui {

void Painter::tick_shape() {
    const auto now = std::chrono::steady_clock::now();
    const double dt = std::min(0.25, std::chrono::duration<double>(now - shape_time_).count());
    shape_time_ = now;
    Params& p = m_.prm;
    bool cables = false;
    for (int k = 0; k < kc::kShapeKnobs; ++k) cables = cables || (p.shape.src[k] != 0 && p.shape.amt[k] != 0.0f);
    m_.fx.s.watched = cables && p.ir_source == 2;
    const bool listen = p.ir_source == 2 && p.shape.scale == kScFollow && m_.fx.s.shape[kSkHarmony] + (p.shape.src[kSkHarmony] ? 1.0f : 0.0f) > 0.0f;
    m_.fx.s.listen = listen;
    if (p.ir_source != 2 || p.live_on) m_.fx.s.strike = 0.0f;
    if (p.ir_source != 2) return;
    const bool heard = listen && rack_ && rack_->ready() && shape_ear_.tick(rack_->tap, m_.fs, (float)dt);
    const ShapeChoice& c = p.shape;
    float mod[kc::kModSources] = {};
    if (rack_ && rack_->ready())
        for (int i = 1; i < kc::kModSources; ++i) mod[i] = rack_->mod_value(i);
    if (c.sync && song_on_.load(std::memory_order_relaxed)) shape_turns_ = song_beats_.load(std::memory_order_relaxed) / c.beats;
    else if (c.sync) shape_turns_ += dt * effective_bpm(p, worker_.host_bpm()) / 60.0 / c.beats;
    else shape_turns_ += dt * shape_now(c, m_.fx.s.shape, mod, 0.0, -1).v[kSkSpeed];
    if (!c.sync && std::fabs(shape_turns_) > 1e6) shape_turns_ = 0.0;
    // At rest the knobs alone say where it stands, so that a saved sound comes back exactly.
    if (!c.sync && !(m_.fx.s.shape[kSkSpeed] > 0.0f) && c.src[kSkSpeed] == 0) shape_turns_ = 0.0;
    p.shape_at = shape_now(c, m_.fx.s.shape, mod, shape_turns_, shape_note_, heard ? shape_ear_.heard() : nullptr);
    if (!p.live_on) m_.fx.s.strike = p.shape_at.v[kSkHit];
    p.shape_at.v[kSkHit] = 0.0f;  // the response does not depend on it
}

void Painter::shape_edit() {
    if (!shape_gesture_) m_.push_undo_all();
    shape_gesture_ = true;
}

bool Painter::load_shape_file(const std::string& path) {
    std::string err;
    std::shared_ptr<ShapeMesh> mesh;
    std::shared_ptr<ShapeFilm> film;
    bool ok = false;
    if (is_film_file(path)) {
        film = std::make_shared<ShapeFilm>();
        ok = load_film(path, *film, err);
    } else {
        mesh = std::make_shared<ShapeMesh>();
        ok = load_stl(path, *mesh, err);
    }
    if (!ok) {
        message = err;
        return false;
    }
    m_.push_undo_all();
    Params& p = m_.prm;
    p.ir_source = 2;
    p.live_on = false;
    int& slot = m_.fx.s.shape[kSkMorph] > 0.5f ? p.shape.b : p.shape.a;
    char buf[400];
    if (film) {
        m_.cv.film = film;
        slot = kShFilm;
        std::snprintf(buf, sizeof buf, "Loaded %.200s (%d frames). Speed runs the film. Undo goes back.", film->name.c_str(), film->frames);
    } else {
        m_.cv.mesh = mesh;
        slot = kShMesh;
        std::snprintf(buf, sizeof buf, "Loaded %.200s (%d points). Undo goes back.", mesh->name.c_str(), (int)mesh->p.size() / 3);
    }
    message = buf;
    m_.touch();
    return true;
}

bool Painter::shape_knob_ui(int k, const char* fmt) {
    const kc::FxParamInfo& i = shape_knob(k);
    ShapeChoice& c = m_.prm.shape;
    float& n = m_.fx.s.shape[k];
    const bool used = shape_uses(c.a, k) || (m_.prm.shape_at.v[kSkMorph] > 0.0f && shape_uses(c.b, k));
    float v = kc::fx_to_plain(i, n);
    KnobOpt o;
    o.log = i.scale == 1;
    o.def = i.def;
    o.width = 76.0f;
    ImGui::PushID(k);
    ImGui::BeginDisabled(!used);
    const bool changed = knob(i.name, &v, i.lo, i.hi, fmt, o);
    if (changed) {
        shape_edit();
        n = std::clamp(kc::fx_to_norm(i, v), 0.0f, 1.0f);
    }
    ImGui::EndDisabled();
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(1)) ImGui::OpenPopup("cable");
    const bool cable = c.src[k] > kc::kModNone && c.amt[k] != 0.0f;
    if (cable || ((k == kSkTurn || k == kSkTwist) && used)) {
        // Where the knob stands at this moment.
        const ImVec2 mid(0.5f * (a.x + b.x), a.y + ImGui::GetTextLineHeight() + 4.0f + o.radius);
        const float now = kc::fx_to_norm(i, m_.prm.shape_at.v[k]), ang = (0.75f + 1.5f * now) * IM_PI, r = o.radius + 4.0f;
        ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(mid.x + std::cos(ang) * r, mid.y + std::sin(ang) * r), 2.6f,
                                                    cable ? mod_source_color(c.src[k]) : col::kLive);
    }
    if (ImGui::BeginPopup("cable")) {
        ImGui::TextDisabled("Moves %s", i.name);
        ImGui::SetNextItemWidth(170.0f);
        const int src = std::clamp(c.src[k], 0, (int)kc::kModSources - 1);
        if (ImGui::BeginCombo("##src", src ? mod_source_name(src) : "Nothing")) {
            for (int s = 0; s < kc::kModSources; ++s)
                if (ImGui::Selectable(s ? mod_source_name(s) : "Nothing", s == src)) {
                    shape_edit();
                    c.src[k] = s;
                    if (s && c.amt[k] == 0.0f) c.amt[k] = 0.25f;
                }
            ImGui::EndCombo();
        }
        float amt = 100.0f * c.amt[k];
        ImGui::SetNextItemWidth(170.0f);
        if (ImGui::SliderFloat("##amt", &amt, -100.0f, 100.0f, "%.0f %% of the knob")) {
            shape_edit();
            c.amt[k] = std::clamp(amt / 100.0f, -1.0f, 1.0f);
        }
        if (ImGui::Button("Set up the sources...")) {
            show_rack_window = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    ImGui::PopID();
    return changed;
}

void Painter::draw_shape_view(float w, float h) {
    Params& p = m_.prm;
    ShapeChoice& c = p.shape;
    const ShapeNow& s = p.shape_at;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 o = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##shape", ImVec2(w, h));
    const bool active = ImGui::IsItemActive(), pressed = ImGui::IsItemActivated();
    ImGuiIO& io = ImGui::GetIO();
    dl->AddRectFilled(o, ImVec2(o.x + w, o.y + h), col::kFilm, col::kRound);
    dl->PushClipRect(o, ImVec2(o.x + w, o.y + h), true);

    const float morph = s.v[kSkMorph];
    const ImVec2 mid(o.x + 0.5f * w, o.y + 0.5f * h);
    const float R = 0.40f * std::min(w, h * 1.1f);
    bool empty = false;
    for (int which = 0; which < 2; ++which) {
        const float seen = which ? morph : 1.0f - morph;
        const int kind = which ? c.b : c.a;
        if (seen < 0.02f) continue;
        const ImU32 ink = which ? col::kFilmLive : col::kTrace;
        if (kind == kShFilm) {
            const ShapeFilm* f = m_.cv.film.get();
            if (!f || f->frames < 1) { empty = true; continue; }
            const int i = std::min((int)(s.v[kSkTurn] / 360.0f * f->frames), f->frames - 1);
            const std::uint8_t* px = &f->px[(std::size_t)i * kFilmW * kFilmH];
            const float cell = 2.0f * R / kFilmW;
            for (int y = 0; y < kFilmH; ++y)
                for (int x = 0; x < kFilmW;) {  // equal neighbours as one
                    const int v = px[y * kFilmW + x] >> 4;
                    int e = x + 1;
                    while (e < kFilmW && px[y * kFilmW + e] >> 4 == v) ++e;
                    if (v) dl->AddRectFilled(ImVec2(mid.x - R + x * cell, mid.y - R + y * cell), ImVec2(mid.x - R + e * cell, mid.y - R + (y + 1) * cell),
                                             (ink & ~IM_COL32_A_MASK) | (ImU32)(v * 16.0f * seen) << IM_COL32_A_SHIFT);
                    x = e;
                }
            const float at = mid.x - R + 2.0f * R * s.v[kSkListenX];
            if (s.v[kSkRoom] < 0.99f) dl->AddLine(ImVec2(at, mid.y - R), ImVec2(at, mid.y + R), col::kFilmLive);
            continue;
        }
        if (kind == kShMesh && !m_.cv.mesh) { empty = true; continue; }
        const float dim = kind == kShKnot ? s.v[kSkStrikeX] : kind == kShCube ? s.v[kSkDim] : 0.0f;
        ShapeWire& g = shape_wire_[which];
        if (shape_wire_of_[which] != kind || shape_wire_dim_[which] != dim || (kind == kShMesh && shape_wire_mesh_ != m_.cv.mesh.get())) {
            shape_wire(kind, dim, m_.cv.mesh.get(), g);
            shape_wire_of_[which] = kind;
            shape_wire_dim_[which] = dim;
            if (kind == kShMesh) shape_wire_mesh_ = m_.cv.mesh.get();
        }
        const float R1 = g.dims > 4 ? R * std::pow(0.87f, (float)(g.dims - 4)) : R;  // perspective makes the near ones large
        shape_project(g, s.v[kSkTurn], s.v[kSkTwist], shape_xyz_);
        const std::size_t lines = g.line.size() / 2, step = 1 + lines / 3000;
        for (std::size_t k = 0; k < lines; k += step) {
            const float *a = &shape_xyz_[3 * (std::size_t)g.line[2 * k]], *b = &shape_xyz_[3 * (std::size_t)g.line[2 * k + 1]];
            const float near = 0.5f + 0.25f * (a[2] + b[2]);  // 0 far .. 1 near
            const ImU32 q = col::mix(col::kFilmLine, ink, 0.25f + 0.75f * near);
            dl->AddLine(ImVec2(mid.x + R1 * a[0], mid.y + R1 * a[1]), ImVec2(mid.x + R1 * b[0], mid.y + R1 * b[1]),
                        (q & ~IM_COL32_A_MASK) | (ImU32)(255.0f * seen * (lines > 1500 ? 0.55f : 0.9f)) << IM_COL32_A_SHIFT, 1.0f + 0.7f * near);
        }
    }
    if (empty) {
        const char* t = (morph < 0.5f ? c.a : c.b) == kShMesh ? "Drop an .stl file here, or press Open 3D file" : "Drop a .gif or .mp4 here, or press Open film";
        const ImVec2 ts = ImGui::CalcTextSize(t);
        dl->AddText(ImVec2(mid.x - 0.5f * ts.x, mid.y - 0.5f * ts.y), col::kFilmDim, t);
    }

    // ---- where it is struck and where you listen: two points on a small map
    const float side = std::clamp(0.26f * h, 64.0f, 110.0f);
    const ImVec2 q0(o.x + w - side - 12.0f, o.y + h - side - 12.0f), q1(q0.x + side, q0.y + side);
    dl->AddRectFilled(q0, q1, IM_COL32(0, 0, 0, 110), 6.0f);
    dl->AddRect(q0, q1, col::kFilmLine, 6.0f);
    const int kx[2] = {kSkStrikeX, kSkListenX};
    const ImU32 colour[2] = {col::kFilmLive, col::kTrace};
    ImVec2 pt[2];
    for (int i = 0; i < 2; ++i) {
        pt[i] = ImVec2(q0.x + side * m_.fx.s.shape[kx[i]], q0.y + side * m_.fx.s.shape[kx[i] + 1]);
        const ImVec2 now(q0.x + side * s.v[kx[i]], q0.y + side * s.v[kx[i] + 1]);
        dl->AddCircle(now, 6.5f, colour[i]);
        dl->AddCircleFilled(pt[i], 4.0f, colour[i]);
    }
    const float lh = ImGui::GetTextLineHeight();
    const char* caption[2] = {"Strike", "Listen"};
    dl->AddText(ImVec2(q0.x, q0.y - lh - 3.0f), colour[0], caption[0]);
    dl->AddText(ImVec2(q0.x, q0.y - 2.0f * lh - 3.0f), colour[1], caption[1]);
    dl->PopClipRect();

    const ImVec2 mp = io.MousePos;
    const bool on_map = mp.x >= q0.x - 6 && mp.x <= q1.x + 6 && mp.y >= q0.y - 6 && mp.y <= q1.y + 6;
    if (pressed) {
        auto d = [&](int i) { return std::hypot(mp.x - pt[i].x, mp.y - pt[i].y); };
        shape_drag_ = !on_map ? 1 : d(0) < d(1) ? 2 : 3;
    }
    if (!active) shape_drag_ = 0;
    float* v = m_.fx.s.shape;
    if (shape_drag_ == 1 && (io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f)) {
        shape_edit();
        const float fine = io.KeyShift ? 0.1f : 1.0f;
        auto wrap = [](float x) { return x - std::floor(x); };
        v[kSkTurn] = wrap(v[kSkTurn] + fine * io.MouseDelta.x / 700.0f);
        v[kSkTwist] = wrap(v[kSkTwist] + fine * io.MouseDelta.y / 700.0f);
    } else if (shape_drag_ >= 2 && (pressed || io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f)) {
        shape_edit();
        const int k = kx[shape_drag_ - 2];
        v[k] = std::clamp((mp.x - q0.x) / side, 0.0f, 1.0f);
        v[k + 1] = std::clamp((mp.y - q0.y) / side, 0.0f, 1.0f);
    }
    if (!active) {
        if (on_map) tip("Drag the amber point: where the shape is struck. Drag the teal point: where you listen. Near the middle and "
                        "near an edge different notes come out.");
        else tip("Drag to turn the shape (Shift: finer). Turning changes which notes and echoes you hear, not their pitch. In four "
                 "and more dimensions every dimension takes part.");
    }
}

void Painter::draw_shape_screen(float fs) {
    Params& p = m_.prm;
    ShapeChoice& c = p.shape;
    const ImGuiStyle& st = ImGui::GetStyle();
    if (!ImGui::IsMouseDown(0)) shape_gesture_ = false;

    // ---- which shape
    const float avail_w = ImGui::GetContentRegionAvail().x;
    const float cw = std::clamp(0.24f * avail_w, 120.0f, 190.0f);
    auto choose = [&](const char* id, int& kind, const char* help) {
        ImGui::SetNextItemWidth(cw);
        if (ImGui::BeginCombo(id, shape_name(kind), ImGuiComboFlags_HeightLargest)) {
            for (int k = 0; k < kShapeKinds; ++k) {
                if (ImGui::Selectable(shape_name(k), k == kind) && k != kind) {
                    m_.push_undo_all();
                    kind = k;
                }
                tip("%s", shape_help(k));
            }
            ImGui::EndCombo();
        }
        tip("%s\n\n%s", help, shape_help(kind));
    };
    auto flow = [&](const char* label) {
        const float w = ImGui::CalcTextSize(label, nullptr, true).x + 2.0f * st.FramePadding.x;
        if (ImGui::GetItemRectMax().x + st.ItemSpacing.x + w <= ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x) ImGui::SameLine();
    };
    choose("##a", c.a, "The shape you hear.");
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("morphs to");
    ImGui::SameLine();
    choose("##b", c.b, "The shape at the other end of the Morph knob.");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(cw);
    if (ImGui::BeginCombo("##start", "Starting points", ImGuiComboFlags_HeightLargest)) {
        for (const ShapeStart& q : shape_starts()) {
            if (ImGui::Selectable(q.name)) {
                m_.push_undo_all();
                apply_shape_start(q, c, m_.fx.s.shape);
                shape_turns_ = 0.0;
                message = std::string(q.name) + " (Undo goes back)";
            }
            tip("%s", q.help);
        }
        ImGui::EndCombo();
    }
    tip("Ready-made settings to begin with.");
    flow("Open 3D file...");
    if (ImGui::Button("Open 3D file...")) want_open_ = 3;
    tip("An .stl file becomes a bell or a room. You can also drop it onto the window.");
    flow("Open film...");
    if (ImGui::Button("Open film...")) want_open_ = 4;
    tip("A .gif or .mp4: each row of pixels is a note, or each pixel an echo, while the film runs.");

    // ---- drawing, response
    const int n_knobs = 14;
    const int per = std::max(1, (int)((avail_w + st.ItemSpacing.x) / (76.0f + st.ItemSpacing.x)));
    const int rows = (n_knobs + 3 + per - 1) / per;  // the scale is two knobs wide
    const float below = rows * (knob_cell_height() + st.ItemSpacing.y) + ImGui::GetTextLineHeightWithSpacing() + 14.0f;
    const float rest = std::max(200.0f, ImGui::GetContentRegionAvail().y - below);
    const float resp = std::clamp(0.22f * rest, 50.0f, 110.0f);
    draw_shape_view(avail_w, rest - resp);
    draw_response(fs, resp, false);

    // ---- knobs
    int i = 0;
    auto next = [&] {
        if (i++ % per) ImGui::SameLine();
    };
    auto show = [&](int k, const char* fmt, const char* help) {
        next();
        shape_knob_ui(k, fmt);
        tip("%s\n\nRight-click: let an LFO, an envelope, a macro or the steps move it.", help);
    };
    show(kSkRoom, "%.2f", "0: the shape rings, like something you strike. 1: you are inside it and hear its echoes. Between: both.");
    show(kSkSize, "%.0f Hz", "How large it is, as the pitch of its lowest note. Low is large: below about 30 Hz the echoes of a room come apart.");
    show(kSkDim, "%.2f D", "The number of dimensions, 2 to 8. Values between are real: the next dimension starts infinitely thin and grows.");
    show(kSkHarmony, "%.2f", "How much of it is music, how much is the shape. 0: only the shape, in tune with nothing. In between: the strike is the shape's own, "
                             "then every note bends into what you play (or the scale below). 1: in tune from the start.");
    show(kSkHit, "%.2f", "0: your sound goes through the shape, which can only bring out what is already in it. Up: every note you play also hits the shape "
                         "like a mallet, so that it answers with all its own notes.");
    show(kSkBloom, "%.2f", "0: struck, all at once. Up: its notes come in one after the other, each in its own time.");
    show(kSkStiff, "%.2f", "0: a skin or a string. 1: a stiff plate, whose overtones spread apart like those of metal.");
    show(kSkTime, "%.2f s", "How long it sounds after a short hit.");
    show(kSkMaterial, "%.2f", "How much sooner high notes die than low ones: 0 is glass, 1 is wood and cloth.");
    show(kSkMorph, "%.2f", "From the first shape to the second, note by note and echo by echo.");
    show(kSkTurn, "%.0f\xc2\xb0", "Turns the shape (or runs the film). The amber dot shows where it is now.");
    show(kSkTwist, "%.0f\xc2\xb0", "Turns it about another axis; from four dimensions on, through the hidden ones.");
    ImGui::BeginDisabled(c.sync);
    show(kSkSpeed, c.sync ? "beat" : "%.2f /s", "Turns per second. 0: it stands still, and the sound with it.");
    ImGui::EndDisabled();
    show(kSkMotion, "%.2f", "How it turns. 0: smoothly. 0.5: in 16 clear steps a turn. 1: it jumps to a new place at every step.");
    next();
    ImGui::BeginGroup();
    const float bh = (knob_cell_height() - 2.0f * st.ItemSpacing.y) / 3.0f;
    bool sync = c.sync, keys = c.keys;
    if (toggle_button("Sync", &sync, ImVec2(76.0f, bh))) {
        m_.push_undo_all();
        c.sync = sync;
    }
    tip("Turns in time with the song (or the tempo set here) instead of at Speed.");
    if (c.sync) {
        static const float beats[] = {0.5f, 1, 2, 4, 8, 16, 32};
        static const char* const name[] = {"1/2 beat", "1 beat", "2 beats", "4 beats", "8 beats", "16 beats", "32 beats"};
        int at = 3;
        for (int k = 0; k < 7; ++k)
            if (std::fabs(beats[k] - c.beats) < 0.01f) at = k;
        ImGui::SetNextItemWidth(76.0f);
        if (ImGui::BeginCombo("##beats", name[at], ImGuiComboFlags_NoArrowButton)) {
            for (int k = 0; k < 7; ++k)
                if (ImGui::Selectable(name[k], k == at)) {
                    m_.push_undo_all();
                    c.beats = beats[k];
                }
            ImGui::EndCombo();
        }
        tip("One full turn takes this long; with Motion up, each of its 16 steps a sixteenth of that.");
    }
    if (toggle_button("Keys", &keys, ImVec2(76.0f, bh))) {
        m_.push_undo_all();
        c.keys = keys;
    }
    tip("The last key played on a MIDI keyboard (or on the keyboard panel) tunes the shape's lowest note.");
    ImGui::EndGroup();
    next();
    ImGui::BeginGroup();
    static const char* const notes[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    ImGui::BeginDisabled(!(m_.fx.s.shape[kSkHarmony] > 0.0f) && !c.src[kSkHarmony]);
    ImGui::SetNextItemWidth(150.0f);
    if (ImGui::BeginCombo("##scale", shape_scale_name(c.scale), ImGuiComboFlags_HeightLargest)) {
        for (int k = 0; k < kShapeScales; ++k)
            if (ImGui::Selectable(shape_scale_name(k), k == c.scale) && k != c.scale) {
                m_.push_undo_all();
                c.scale = k;
            }
        ImGui::EndCombo();
    }
    tip("Harmony's notes. What you play: it listens to the input, and the whole sound moves to your new chord when you change it, "
        "also what is still ringing.");
    if (c.scale != kScFollow) {
        ImGui::SetNextItemWidth(70.0f);
        if (ImGui::BeginCombo("##key", notes[((c.key % 12) + 12) % 12], ImGuiComboFlags_HeightLargest)) {
            for (int k = 0; k < 12; ++k)
                if (ImGui::Selectable(notes[k], k == c.key) && k != c.key) {
                    m_.push_undo_all();
                    c.key = k;
                }
            ImGui::EndCombo();
        }
    } else {
        // What it hears: twelve lamps, C first.
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 o = ImGui::GetCursorScreenPos();
        for (int k = 0; k < 12; ++k) {
            const ImVec2 q(o.x + 6.0f + 12.4f * (float)k, o.y + 8.0f);
            dl->AddCircleFilled(q, 4.2f, col::mix(col::kFilmLine, col::kTrace, std::clamp(p.shape_at.pc[k], 0.0f, 1.0f)));
        }
        ImGui::Dummy(ImVec2(150.0f, 16.0f));
        tip("The notes it hears, from C to B.");
    }
    ImGui::EndDisabled();
    ImGui::EndGroup();
}

}  // namespace kcui
