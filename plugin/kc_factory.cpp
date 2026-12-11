// kc_factory.cpp - VST3 module entry: one effect class.
#include "kc_plugin.h"
#include "public.sdk/source/main/pluginfactory.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"

#include "../res/version.h"

#define KC_VERSION KC_VERSION_STR  // 0.3.0

BEGIN_FACTORY(KC_VENDOR, KC_URL, "", PFactoryInfo::kUnicode)

DEF_CLASS2(INLINE_UID_FROM_FUID(kcvst::kPluginUID), PClassInfo::kManyInstances, kVstAudioEffectClass,
           "K-space Convolver", 0, "Fx|Reverb", KC_VERSION, kVstVersionString,
           kcvst::KspacePlugin::create)

END_FACTORY
