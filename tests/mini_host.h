// mini_host.h - the host's side of VST 3, as little as the plugin tests need.
#pragma once
#include <thread>
#include <utility>
#include <vector>
#include "kc_plugin.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"
using namespace Steinberg; using namespace Steinberg::Vst;
// Minimal host-side event list and parameter changes.
struct Events : IEventList {
  std::vector<Event> ev;
  tresult PLUGIN_API queryInterface(const TUID, void**) override { return kNoInterface; }
  uint32 PLUGIN_API addRef() override { return 1; } uint32 PLUGIN_API release() override { return 1; }
  int32 PLUGIN_API getEventCount() override { return (int32)ev.size(); }
  tresult PLUGIN_API getEvent(int32 i, Event& e) override { if(i<0||i>=(int32)ev.size()) return kResultFalse; e=ev[i]; return kResultOk; }
  tresult PLUGIN_API addEvent(Event& e) override { ev.push_back(e); return kResultOk; }
};
struct Queue : IParamValueQueue {
  ParamID id; std::vector<std::pair<int32,ParamValue>> pt;
  Queue(ParamID i, ParamValue x) : id(i), pt{{0,x}} {}
  Queue(ParamID i, std::vector<std::pair<int32,ParamValue>> p) : id(i), pt(std::move(p)) {}
  tresult PLUGIN_API queryInterface(const TUID, void**) override { return kNoInterface; }
  uint32 PLUGIN_API addRef() override { return 1; } uint32 PLUGIN_API release() override { return 1; }
  ParamID PLUGIN_API getParameterId() override { return id; }
  int32 PLUGIN_API getPointCount() override { return (int32)pt.size(); }
  tresult PLUGIN_API getPoint(int32 i, int32& off, ParamValue& val) override { if(i<0||i>=(int32)pt.size()) return kResultFalse; off=pt[i].first; val=pt[i].second; return kResultTrue; }
  tresult PLUGIN_API addPoint(int32, ParamValue, int32&) override { return kResultFalse; }
};
struct Changes : IParameterChanges {
  std::vector<Queue> q;
  tresult PLUGIN_API queryInterface(const TUID, void**) override { return kNoInterface; }
  uint32 PLUGIN_API addRef() override { return 1; } uint32 PLUGIN_API release() override { return 1; }
  int32 PLUGIN_API getParameterCount() override { return (int32)q.size(); }
  IParamValueQueue* PLUGIN_API getParameterData(int32 i) override { return i>=0&&i<(int32)q.size()? &q[i] : nullptr; }
  IParamValueQueue* PLUGIN_API addParameterData(const ParamID&, int32&) override { return nullptr; }
};
// A host that restarts the plugin when asked, as hosts do for a latency change.
struct Handler : IComponentHandler {
  IComponent* c=nullptr; int restarts=0, reread=0; std::vector<std::pair<ParamID,ParamValue>> edits;
  tresult PLUGIN_API queryInterface(const TUID, void**) override { return kNoInterface; }
  uint32 PLUGIN_API addRef() override { return 1; } uint32 PLUGIN_API release() override { return 1; }
  tresult PLUGIN_API beginEdit(ParamID) override { return kResultOk; }
  tresult PLUGIN_API performEdit(ParamID i, ParamValue v) override { edits.push_back({i,v}); return kResultOk; }
  tresult PLUGIN_API endEdit(ParamID) override { return kResultOk; }
  tresult PLUGIN_API restartComponent(int32 f) override { if(f&kParamValuesChanged) ++reread; if(!(f&~kParamValuesChanged)) return kResultOk; ++restarts;
    // from another thread, as some hosts do, while the plugin waits
    std::thread([&]{ c->setActive(false); c->setActive(true); }).join(); return kResultOk; }
};
