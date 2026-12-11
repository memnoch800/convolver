// layout.h - window layout shared by the standalone app and the plugin
// editor, so both scale the same way with the window size.
#pragma once
#include <algorithm>

namespace kcui {

// Right-hand control panel: 28 % of the window, kept between 300 and 420 px.
inline float panel_width(float window_w) { return std::clamp(window_w * 0.28f, 300.0f, 420.0f); }

struct ViewLayout {
    float side;   // edge of each square view (k-space canvas, image)
    float ir_h;   // height of the impulse-response plot
    float x_off;  // left indent that centres the two squares
};

// The two square views share the width w; the impulse-response plot takes
// the height left below them, at least min_ir. `overhead` is the height of
// the text and button rows around the views.
inline ViewLayout view_layout(float w, float h, float overhead, float gap, float min_ir = 80.0f) {
    ViewLayout l;
    l.side = std::min((w - gap) * 0.5f, h - overhead - min_ir);
    l.side = std::max(l.side, 64.0f);
    l.ir_h = std::max(min_ir, h - overhead - l.side);
    l.x_off = std::max(0.0f, (w - (2.0f * l.side + gap)) * 0.5f);
    return l;
}

}  // namespace kcui
