// fx_scenes.h - scenes: up to four snapshots of the whole board (knobs, lamps,
// modulation), and blending between them. Used by the UI and, for a scene knob
// that the host automates, by the audio thread: no allocation, no locks.
#pragma once
#include "fx.h"

namespace kc {

// Stores the board in c (used = true).
void fx_scene_store(const FxSettings& s, FxScene& c);

// Sets the board to the blend of scenes a and b: t <= 0 is exactly a, t >= 1
// exactly b. Stages are never added, removed, moved or changed in type.
void fx_scene_blend(const FxScene& a, const FxScene& b, float t, FxSettings& s);

// The scene knob, 0..1, over the scenes in use (in order, evenly spaced): with
// scenes 1, 2 and 4 stored, 0 is scene 1, 0.5 scene 2 and 1 scene 4. Applies
// the blend; false (nothing changed) when no scene is in use.
bool fx_scene_apply(const FxScene* c /* kFxScenes */, float pos, FxSettings& s);
// The knob position of scene k, or -1 when it is not in use.
float fx_scene_position(const FxScene* c, int k);

// The pedals moved: new slot j was old slot order[j] (-1 = a new pedal), n_new
// pedals in all. Slots and cables in the scene follow. A cable to a removed
// pedal becomes unused; a new pedal keeps the board's own values (see blend).
void fx_scene_reorder(FxScene& c, const int* order, int n_new);

}  // namespace kc
