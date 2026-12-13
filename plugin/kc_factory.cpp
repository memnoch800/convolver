// kc_factory.cpp - VST3 module entry: one effect class.
#include "kc_plugin.h"
#include "public.sdk/source/main/pluginfactory.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"

#include "../resources/version.h"  // KC_VERSION 0.3.0

BEGIN_FACTORY(KC_AUTHOR, KC_URL, "", PFactoryInfo::kUnicode)

DEF_CLASS2(INLINE_UID_FROM_FUID(kcvst::kPluginUID), PClassInfo::kManyInstances, kVstAudioEffectClass,
           "K-space Convolver", 0, "Fx|Reverb", KC_VERSION, kVstVersionString,
           kcvst::KspacePlugin::create)

END_FACTORY
