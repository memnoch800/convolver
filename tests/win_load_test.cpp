// win_load_test.cpp - Windows-only smoke test of the built .vst3: loads the
// DLL like a host (LoadLibrary, InitDll, GetPluginFactory), lists its
// classes, creates the effect, initializes it, runs audio through it and
// reads its state. Cross-compiled and run under Wine by
// tests/run_win_load_test.sh, or run directly on Windows.
#include <windows.h>

#include <cmath>
#include <cstdio>
#include <vector>

#include "pluginterfaces/base/ipluginbase.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "public.sdk/source/common/memorystream.h"

using namespace Steinberg;
using namespace Steinberg::Vst;

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) return 2;
    HMODULE m = LoadLibraryW(argv[1]);
    if (!m) {
        std::printf("LoadLibrary failed: %lu\n", GetLastError());
        return 1;
    }
    using InitFn = bool (*)();
    using FactoryFn = IPluginFactory* (*)();
    auto init = (InitFn)GetProcAddress(m, "InitDll");
    auto get = (FactoryFn)GetProcAddress(m, "GetPluginFactory");
    if (!init || !get || !init()) return 1;
    IPluginFactory* f = get();
    PFactoryInfo fi;
    f->getFactoryInfo(&fi);
    std::printf("factory: vendor %s, %d class(es)\n", fi.vendor, f->countClasses());
    PClassInfo ci;
    f->getClassInfo(0, &ci);
    IPluginFactory2* f2 = nullptr;
    PClassInfo2 ci2;
    if (f->queryInterface(IPluginFactory2::iid, (void**)&f2) == kResultOk) {
        f2->getClassInfo2(0, &ci2);
        std::printf("class: %s, %s, version %s, sdk %s\n", ci2.name, ci2.subCategories, ci2.version,
                    ci2.sdkVersion);
        f2->release();
    }
    IComponent* comp = nullptr;
    if (f->createInstance(ci.cid, IComponent::iid, (void**)&comp) != kResultOk || !comp) return 1;
    if (comp->initialize(nullptr) != kResultOk) return 1;
    IAudioProcessor* ap = nullptr;
    comp->queryInterface(IAudioProcessor::iid, (void**)&ap);
    ProcessSetup ps{kRealtime, kSample32, 512, 48000.0};
    ap->setupProcessing(ps);
    Sleep(500);  // impulse response built on the worker thread
    comp->setActive(true);
    ap->setProcessing(true);
    std::vector<float> l(512), r(512), ol(512), orr(512);
    double e = 0.0;
    for (int b = 0; b < 40; ++b) {
        for (int i = 0; i < 512; ++i) l[i] = r[i] = (b == 0 && i == 0) ? 1.0f : 0.0f;
        float* in[2] = {l.data(), r.data()};
        float* out[2] = {ol.data(), orr.data()};
        AudioBusBuffers ib{}, ob{};
        ib.numChannels = ob.numChannels = 2;
        ib.channelBuffers32 = in;
        ob.channelBuffers32 = out;
        ProcessData pd;
        pd.numSamples = 512;
        pd.numInputs = pd.numOutputs = 1;
        pd.inputs = &ib;
        pd.outputs = &ob;
        pd.symbolicSampleSize = kSample32;
        ap->process(pd);
        for (int i = 0; i < 512; ++i) e += (double)ol[i] * ol[i];
    }
    std::printf("latency %u, impulse response energy out %.4f\n", ap->getLatencySamples(), e);
    auto* ms = new MemoryStream();
    comp->getState(ms);
    int64 sz = 0;
    ms->tell(&sz);
    std::printf("state %lld bytes\n", (long long)sz);
    ap->setProcessing(false);
    comp->setActive(false);
    comp->terminate();
    ap->release();
    comp->release();
    ms->release();
    const bool ok = e > 0.01 && sz > 1000000;
    std::printf(ok ? "WINDOWS LOAD TEST PASSED\n" : "WINDOWS LOAD TEST FAILED\n");
    return ok ? 0 : 1;
}
