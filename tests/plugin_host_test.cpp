// Run with tests/run_plugin_host_test.sh
// Minimal offline host: drives KspacePlugin's processor like a DAW would.
#include "kc_plugin.h"
#include "public.sdk/source/common/memorystream.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
#include <random>
#include <thread>
using namespace Steinberg; using namespace Steinberg::Vst;
#include "pluginterfaces/vst/ivstevents.h"
// Minimal host-side event list and parameter changes (one point per queue).
struct Events : IEventList {
  std::vector<Event> ev;
  tresult PLUGIN_API queryInterface(const TUID, void**) override { return kNoInterface; }
  uint32 PLUGIN_API addRef() override { return 1; } uint32 PLUGIN_API release() override { return 1; }
  int32 PLUGIN_API getEventCount() override { return (int32)ev.size(); }
  tresult PLUGIN_API getEvent(int32 i, Event& e) override { if(i<0||i>=(int32)ev.size()) return kResultFalse; e=ev[i]; return kResultOk; }
  tresult PLUGIN_API addEvent(Event& e) override { ev.push_back(e); return kResultOk; }
};
struct Queue : IParamValueQueue {
  ParamID id; ParamValue v;
  Queue(ParamID i, ParamValue x) : id(i), v(x) {}
  tresult PLUGIN_API queryInterface(const TUID, void**) override { return kNoInterface; }
  uint32 PLUGIN_API addRef() override { return 1; } uint32 PLUGIN_API release() override { return 1; }
  ParamID PLUGIN_API getParameterId() override { return id; }
  int32 PLUGIN_API getPointCount() override { return 1; }
  tresult PLUGIN_API getPoint(int32, int32& off, ParamValue& val) override { off=0; val=v; return kResultTrue; }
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
  IComponent* c=nullptr; int restarts=0;
  tresult PLUGIN_API queryInterface(const TUID, void**) override { return kNoInterface; }
  uint32 PLUGIN_API addRef() override { return 1; } uint32 PLUGIN_API release() override { return 1; }
  tresult PLUGIN_API beginEdit(ParamID) override { return kResultOk; }
  tresult PLUGIN_API performEdit(ParamID, ParamValue) override { return kResultOk; }
  tresult PLUGIN_API endEdit(ParamID) override { return kResultOk; }
  tresult PLUGIN_API restartComponent(int32) override { ++restarts;
    // from another thread, as some hosts do, while the plugin waits
    std::thread([&]{ c->setActive(false); c->setActive(true); }).join(); return kResultOk; }
};
int main(){
#ifdef _WIN32
  _putenv_s("KC_STARTUP_SEED","5");
#else
  setenv("KC_STARTUP_SEED","5",1);  // a plain start: no pre-delay
#endif
  auto* p = new kcvst::KspacePlugin();
  if (p->initialize(nullptr)!=kResultOk){ printf("init failed\n"); return 1; }
  ProcessSetup ps{kRealtime, kSample32, 512, 48000.0}; p->setupProcessing(ps);
  // wait for the worker to build the phantom IR at 48 kHz
  for(int i=0;i<200 && p->painter().worker().last_ir().empty();++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
  p->edit_param(kcvst::kDry,0.0,1); p->edit_param(kcvst::kWet,1.0,1);
  p->setActive(true); p->setProcessing(true);
  std::vector<float> h = p->painter().worker().last_ir();
  printf("IR %zu samples at %d Hz, latency %u, tail %u\n", h.size(), p->painter().worker().last_fs(), p->getLatencySamples(), p->getTailSamples());
  const int N=48000; std::mt19937 rng(3); std::uniform_real_distribution<float> d(-0.5f,0.5f);
  std::vector<float> L(N),R(N),OL(N),OR(N); for(int i=0;i<N;i++){L[i]=d(rng);R[i]=d(rng);}
  int pos=0, sizes[]={512,300,77,1024,128};
  for(int k=0;pos<N;k++){ int n=std::min(sizes[k%5],N-pos);
    float* in[2]={&L[pos],&R[pos]}; float* out[2]={&OL[pos],&OR[pos]};
    AudioBusBuffers ib{}; ib.numChannels=2; ib.channelBuffers32=in; AudioBusBuffers ob{}; ob.numChannels=2; ob.channelBuffers32=out;
    ProcessData pd; pd.numSamples=n; pd.numInputs=1; pd.inputs=&ib; pd.numOutputs=1; pd.outputs=&ob; pd.symbolicSampleSize=kSample32;
    p->process(pd); pos+=n; }
  // expected: out = 0.7 * (1.0 * conv(mono, h) + 0.0 * dry), with the reported latency (0)
  const int lat=(int)p->getLatencySamples(); double err=0, pk=0;
  for(int n=lat;n<N;n+=(n<300?1:7)){ int m=n-lat; double c=0; for(size_t j=0;j<h.size()&&j<=(size_t)m;j++) c+=0.5*(L[m-j]+R[m-j])*h[j];
    double ref=0.7*c; pk=std::fmax(pk,std::fabs(ref)); err=std::fmax(err,std::fabs(OL[n]-ref)); err=std::fmax(err,std::fabs(OR[n]-ref)); }
  printf("process vs direct convolution: max rel err %.2e\n", err/pk);
  // Silence: inputs flagged silent hold garbage (must be ignored); once the
  // tail is over the output is exactly zero and flagged silent.
  bool sil_ok=false;
  { std::vector<float> gl(512,0.3f), gr(512,-0.2f), yl(512), yr(512); uint64 lastf=0; bool zero=true;
    const int blocks=(int)(h.size()/512)+4;
    for(int k=0;k<blocks;k++){
      float* in[2]={gl.data(),gr.data()}; float* out[2]={yl.data(),yr.data()};
      AudioBusBuffers ib{}; ib.numChannels=2; ib.channelBuffers32=in; ib.silenceFlags=3;
      AudioBusBuffers ob{}; ob.numChannels=2; ob.channelBuffers32=out;
      ProcessData pd; pd.numSamples=512; pd.numInputs=1; pd.inputs=&ib; pd.numOutputs=1; pd.outputs=&ob; pd.symbolicSampleSize=kSample32;
      p->process(pd); lastf=ob.silenceFlags;
      if(k==blocks-1) for(int i=0;i<512;i++) zero=zero&&yl[i]==0.0f&&yr[i]==0.0f; }
    // and sound again: not flagged
    std::vector<float> nl(512,0.1f); float* in[2]={nl.data(),nl.data()}; float* out[2]={yl.data(),yr.data()};
    AudioBusBuffers ib{}; ib.numChannels=2; ib.channelBuffers32=in; AudioBusBuffers ob{}; ob.numChannels=2; ob.channelBuffers32=out;
    ProcessData pd; pd.numSamples=512; pd.numInputs=1; pd.inputs=&ib; pd.numOutputs=1; pd.outputs=&ob; pd.symbolicSampleSize=kSample32;
    p->process(pd);
    printf("silence: flagged input ignored, output after the tail zero %d, flags %llu; with sound flags %llu\n",(int)zero,(unsigned long long)lastf,(unsigned long long)ob.silenceFlags);
    sil_ok = zero && lastf==3 && ob.silenceFlags==0; }
  // An inactive sidechain bus (channels counted, buffers null, as some AU
  // wrappers pass it) must be ignored, not read.
  { std::vector<float> xl(512,0.1f), yl(512), yr(512); float* in[2]={xl.data(),xl.data()}; float* out[2]={yl.data(),yr.data()};
    float* sc[2]={nullptr,nullptr};
    AudioBusBuffers ibs[2]{}; ibs[0].numChannels=2; ibs[0].channelBuffers32=in; ibs[1].numChannels=2; ibs[1].channelBuffers32=sc;
    AudioBusBuffers ob{}; ob.numChannels=2; ob.channelBuffers32=out;
    ProcessData pd; pd.numSamples=512; pd.numInputs=2; pd.inputs=ibs; pd.numOutputs=1; pd.outputs=&ob; pd.symbolicSampleSize=kSample32;
    p->process(pd);
    printf("inactive sidechain bus (null buffers): processed\n"); }
  // state round trip
  auto* ms = new MemoryStream(); p->getState(ms); int64 sz=0; ms->tell(&sz);
  ms->seek(0, IBStream::kIBSeekSet, nullptr);
  auto* q = new kcvst::KspacePlugin(); q->initialize(nullptr); q->setupProcessing(ps);
  tresult sr = q->setState(ms);
  std::vector<uint8_t> a,b; p->painter().serialize(a); q->painter().serialize(b);
  printf("state: %lld bytes, setState %s, painter blobs equal %d\n", (long long)sz, sr==kResultOk?"ok":"FAILED", (int)(a==b));
  // Knobs the host set while no audio runs are in the next save; once audio
  // has taken a newer value, that one is.
  bool held_ok = true;
  {
    auto* h = new kcvst::KspacePlugin(); h->initialize(nullptr);
    const double want[4] = {0.25, 0.0, 0.5, 1.0};
    for (int i = 0; i < 4; ++i) h->setParamNormalized((ParamID)i, want[i]);
    auto saved = [&](int i) {
      auto* st = new MemoryStream(); h->getState(st); double v[4]; int32 r = 0;
      st->seek(8, IBStream::kIBSeekSet, nullptr); st->read(v, sizeof v, &r); st->release();
      return i == kcvst::kWet || i == kcvst::kOut ? v[i] / 2.0 : v[i];
    };
    for (int i = 0; i < 4; ++i) held_ok = held_ok && std::fabs(saved(i) - want[i]) < 1e-6;
    Changes late; late.q.emplace_back(kcvst::kDry, 0.75);
    ProcessData d{}; d.inputParameterChanges = &late; h->process(d);
    held_ok = held_ok && std::fabs(saved(kcvst::kDry) - 0.75) < 1e-6 && std::fabs(saved(kcvst::kWet) - 0.25) < 1e-6;
    h->terminate(); h->release();
    printf("host knobs set without audio are saved: %d\n", (int)held_ok);
  }
  // host tempo: a tempo-synced coarse grid follows ProcessContext::tempo
  { auto& m = p->painter().model();
    m.clear_paint(); m.prm.mapping=0; m.prm.painted_only=true; m.prm.cells_per_row=16; m.prm.tempo_sync=true;
    m.prm.note_div=16; m.prm.follow_host=true; m.brush.level_db=0.0f; m.pencil_down(1.0f, 17.0f); m.pencil_up(); }
  p->painter().post_now(48000.0f);
  ProcessContext ctx{}; ctx.state = ProcessContext::kTempoValid; ctx.tempo = 100.0; ctx.sampleRate = 48000.0;
  std::vector<float> zl(256,0.0f), zr(256,0.0f), yl(256), yr(256);
  int tempo_at=-1;
  for(int k=0;k<100 && tempo_at!=16*7200;k++){
    float* in[2]={zl.data(),zr.data()}; float* out[2]={yl.data(),yr.data()};
    AudioBusBuffers ib{}; ib.numChannels=2; ib.channelBuffers32=in; AudioBusBuffers ob{}; ob.numChannels=2; ob.channelBuffers32=out;
    ProcessData pd; pd.numSamples=256; pd.numInputs=1; pd.inputs=&ib; pd.numOutputs=1; pd.outputs=&ob; pd.symbolicSampleSize=kSample32; pd.processContext=&ctx;
    p->process(pd); std::this_thread::sleep_for(std::chrono::milliseconds(20));
    std::vector<float> ir=p->painter().worker().last_ir(); tempo_at=-1;
    for(size_t t=0;t<ir.size();t++) if(ir[t]!=0.0f){ tempo_at=(int)t; break; } }
  printf("host tempo 100 BPM, 1/16 cells: echo at %d (expected %d)\n", tempo_at, 16*7200);
  // Live mode: the sidechain bus becomes the impulse response.
  bool live_ok=false, inst_ok=false;
  { auto& m = p->painter().model();
    m.prm.live_on=true; m.prm.live_source=0; m.prm.live_window_ms=50.0f; m.prm.live_update_ms=60.0f;
    m.prm.live_fade_ms=10.0f; m.prm.live_edge_ms=1.0f; m.prm.live_gate_db=-60.0f; m.prm.live_mute=false;
    p->painter().post_now(48000.0f);
    const int B=256; std::vector<float> ml(B),mr(B),sl(B),sr2(B),ol(B),or_(B);
    std::vector<float> outs, mains;
    auto run=[&](int blocks, bool side_on, bool main_on, bool record){
      for(int k=0;k<blocks;k++){
        for(int i=0;i<B;i++){ sl[i]=side_on?d(rng):0.0f; sr2[i]=side_on?d(rng):0.0f; ml[i]=main_on?d(rng):0.0f; mr[i]=main_on?d(rng):0.0f; }
        float* in[2]={ml.data(),mr.data()}; float* sc[2]={sl.data(),sr2.data()}; float* out[2]={ol.data(),or_.data()};
        AudioBusBuffers ibs[2]{}; ibs[0].numChannels=2; ibs[0].channelBuffers32=in; ibs[1].numChannels=2; ibs[1].channelBuffers32=sc;
        AudioBusBuffers ob{}; ob.numChannels=2; ob.channelBuffers32=out;
        ProcessData pd; pd.numSamples=B; pd.numInputs=2; pd.inputs=ibs; pd.numOutputs=1; pd.outputs=&ob; pd.symbolicSampleSize=kSample32;
        p->process(pd);
        if(record) for(int i=0;i<B;i++){ mains.push_back(0.5f*(ml[i]+mr[i])); outs.push_back(ol[i]); }
        std::this_thread::sleep_for(std::chrono::milliseconds(2)); } };
    auto& r = p->live_runner();
    run(100, true, false, false);                 // 0.53 s of sidechain noise
    const int loads_noise = r.loads();
    run(60, false, false, false);                 // sidechain silent: hold the last snapshot
    const int loads_held = r.loads(); const int st_hold = r.status();
    std::vector<float> hs = r.snapshot();
    run(60, false, true, true);                   // main noise through the held snapshot
    const int loads_after = r.loads();
    double e2=0, pk2=0;
    for(size_t n=lat+hs.size(); n<outs.size(); n+=5){ size_t mm=n-lat; double c=0;
      for(size_t j=0;j<hs.size()&&j<=mm;j++) c+=mains[mm-j]*hs[j];
      double ref=0.7*c; pk2=std::fmax(pk2,std::fabs(ref)); e2=std::fmax(e2,std::fabs(outs[n]-ref)); }
    printf("live: %d snapshots from 0.53 s of sidechain, held %d (%s), tail %u (window 2400)\n",
           loads_noise, loads_held, kcui::live_status_text(st_hold), p->getTailSamples());
    printf("live: output vs convolution with the held snapshot: max rel err %.2e, no reload %d\n", e2/std::fmax(pk2,1e-30), (int)(loads_after==loads_held));
    // Mute on silence: the response becomes silence.
    m.prm.live_mute=true; p->painter().post_now(48000.0f);
    outs.clear(); mains.clear(); run(60, false, true, true);
    double tail_pk=0; for(size_t n=outs.size()/2;n<outs.size();n++) tail_pk=std::fmax(tail_pk,std::fabs(outs[n]));
    printf("live: mute on silence -> output peak %.2e\n", tail_pk);
    // Live off: the canvas response comes back.
    m.prm.live_on=false; p->painter().post_now(48000.0f);
    const uint32 canvas_len=(uint32)p->painter().worker().last_ir().size(); uint32 tl=0;
    for(int k=0;k<100 && (tl=p->getTailSamples())!=canvas_len;k++) run(1,false,false,false);
    printf("live off: tail %u (canvas response %u)\n", tl, canvas_len);
    live_ok = loads_noise>=3 && loads_held>=loads_noise && st_hold==kc::LiveIr::kSilentHold &&
              hs.size()==2400 && e2/pk2<1e-5 && loads_after==loads_held && tail_pk<1e-6 && tl==canvas_len;
  }
  // Response time, in (simulated) real time: 64-sample host buffers every
  // 1.33 ms, main input constant, sidechain silent (muted response), then
  // one click: how long until the output turns on. Normal live mode vs
  // instant mode.
  int delay_normal=-1, delay_instant=-1; long inst_loads=0;
  for(int mode=0; mode<2; mode++){
    auto& m = p->painter().model();
    m.prm.live_on=true; m.prm.live_source=0; m.prm.live_window_ms=50.0f; m.prm.live_update_ms=30.0f;
    m.prm.live_fade_ms=15.0f; m.prm.live_edge_ms=0.0f; m.prm.live_gate_db=-60.0f; m.prm.live_mute=true;
    m.prm.live_instant=(mode==1); m.prm.live_instant_blocks=2;
    p->painter().post_now(48000.0f);
    const int HB=64; std::vector<float> ml(HB,0.5f),mr(HB,0.5f),sl(HB),sr2(HB),ol(HB),or_(HB);
    auto t=std::chrono::steady_clock::now();
    int first=-1, click=-1; float before=0.0f; const int start_click=48000/2+21;
    for(int k=0;k<48000/HB && first<0;k++){
      for(int i=0;i<HB;i++){ const int n=k*HB+i; sl[i]=sr2[i]=(n==start_click)?1.0f:0.0f; if(n==start_click) click=n; }
      float* in[2]={ml.data(),mr.data()}; float* sc[2]={sl.data(),sr2.data()}; float* out[2]={ol.data(),or_.data()};
      AudioBusBuffers ibs[2]{}; ibs[0].numChannels=2; ibs[0].channelBuffers32=in; ibs[1].numChannels=2; ibs[1].channelBuffers32=sc;
      AudioBusBuffers ob{}; ob.numChannels=2; ob.channelBuffers32=out;
      ProcessData pd; pd.numSamples=HB; pd.numInputs=2; pd.inputs=ibs; pd.numOutputs=1; pd.outputs=&ob; pd.symbolicSampleSize=kSample32;
      p->process(pd);
      for(int i=0;i<HB;i++){ const int n=k*HB+i;
        if(click<0 && n>start_click-2000) before=std::fmax(before,std::fabs(ol[i]));
        if(click>=0 && n>=click && first<0 && std::fabs(ol[i])>1e-3f) first=n; }
      t+=std::chrono::microseconds(1333); std::this_thread::sleep_until(t);
    }
    const int dly = first<0 ? -1 : first-click;
    if(mode==0) delay_normal=dly; else { delay_instant=dly; inst_loads=p->live_runner().status(); }
    printf("live response (%s): sidechain click heard after %d samples (%.1f ms); silent before %d\n",
           mode==0?"normal, update 30 ms, fade 15 ms":"instant, every 2 blocks", dly, dly/48.0, (int)(before==0.0f));
  }
  { auto& m = p->painter().model(); m.prm.live_on=false; m.prm.live_instant=false; p->painter().post_now(48000.0f); }
  inst_ok = delay_instant>=0 && delay_instant<=3*32+64 && inst_loads==kc::LiveIr::kLoaded && (delay_normal<0 || delay_instant<delay_normal);
  // MIDI control through VST3 MIDI (KeyStep 37 canvas preset): a note event and mapped CC parameters.
  bool ks_ok=false;
  { auto& m = p->painter().model();
    { std::lock_guard<std::recursive_mutex> ul(p->ui_mutex());
      m.clear(); m.prm.mapping=2; m.prm.decay_s=0.0f; m.prm.midi_on=true; m.midi=kcui::midi_preset(2);
      p->painter().service(48000.0f); }   // the control thread applies MIDI while the editor is closed
    ParamID id=0; const bool mapped = p->getMidiControllerAssignment(0, 3, 74, id)==kResultTrue && id==kcvst::kMidiBase+74;
    Events ev; Event e{}; e.type=Event::kNoteOnEvent; e.noteOn.pitch=69; e.noteOn.velocity=1.0f; ev.ev.push_back(e);
    Changes ch; ch.q.push_back(Queue((ParamID)(kcvst::kMidiBase+74), 1.0));
    ch.q.push_back(Queue((ParamID)(kcvst::kMidiBase+77), 0.25));    // knob 4 -> wet 0.5
    ProcessContext tc{}; tc.state = ProcessContext::kPlaying; tc.sampleRate=48000.0;
    std::vector<float> a0(256,0.0f), a1(256,0.0f), b0(256), b1(256);
    float* in[2]={a0.data(),a1.data()}; float* out[2]={b0.data(),b1.data()};
    AudioBusBuffers ib{}; ib.numChannels=2; ib.channelBuffers32=in; AudioBusBuffers ob{}; ob.numChannels=2; ob.channelBuffers32=out;
    ProcessData pd; pd.numSamples=256; pd.numInputs=1; pd.inputs=&ib; pd.numOutputs=1; pd.outputs=&ob; pd.symbolicSampleSize=kSample32;
    pd.inputEvents=&ev; pd.inputParameterChanges=&ch; pd.processContext=&tc;
    p->process(pd);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));   // control thread (editor closed)
    std::lock_guard<std::recursive_mutex> ul(p->ui_mutex());
    const int row=kc::additive_freq_row(m.additive_params(), kcui::NY, 440.0);
    int x0,x1; m.beat_columns(0.0f,&x0,&x1);
    const bool note = m.cv.paint.re[row*kcui::NX+x0]!=0.0f || m.cv.paint.im[row*kcui::NX+x0]!=0.0f;
    const double wet = p->param_plain(kcvst::kWet);
    printf("midi: CC 74 mapped %d, A4 painted at row %d %d, knob 1 -> decay %.1f s, knob 4 -> wet %.2f, %s\n",
           (int)mapped, row, (int)note, m.prm.decay_s, wet, p->painter().midi_mapper().last_action.c_str());
    ks_ok = mapped && note && m.prm.decay_s==10.0f && std::fabs(wet-2.0*32.0/127.0)<1e-6 && p->painter().midi_mapper().cursor_x==0 && p->painter().midi_mapper().received>=3;
  }
  // Audio file mode: a 44.1 kHz wav dropped on the painter becomes the
  // response; a click through the plugin gives that response back.
  bool file_ok=false;
  { const std::string wav = (std::filesystem::temp_directory_path() / "kc_host_test.wav").string();
    { const int fsw=44100, nw=fsw/2; std::FILE* f=std::fopen(wav.c_str(),"wb");
      auto u32=[&](uint32_t v){ std::fwrite(&v,4,1,f); }; auto u16=[&](uint16_t v){ std::fwrite(&v,2,1,f); };
      std::fwrite("RIFF",1,4,f); u32(36+2*nw); std::fwrite("WAVEfmt ",1,8,f); u32(16); u16(1); u16(1); u32(fsw); u32(2*fsw); u16(2); u16(16);
      std::fwrite("data",1,4,f); u32(2*nw);
      for(int i=0;i<nw;i++){ int16_t s=(int16_t)(12000.0*std::sin(0.05*i)*std::exp(-i/8000.0)); std::fwrite(&s,2,1,f); }
      std::fclose(f); }
    auto& m = p->painter().model();
    m.prm.live_on=false;
    p->painter().handle_drop(wav);
    const bool loaded = m.cv.clip && m.cv.clip->fs==44100 && m.cv.clip->s.size()==22050 && m.prm.ir_source==1;
    m.prm.file_len_s=0.25f; p->painter().post_now(48000.0f);
    uint32 tl=0; std::vector<float> zl(256,0.0f), yl(256), yr(256);
    auto block=[&](float first, std::vector<float>* rec){
      std::vector<float> il(256,0.0f); il[0]=first; float* in[2]={il.data(),il.data()}; float* out[2]={yl.data(),yr.data()};
      AudioBusBuffers ib{}; ib.numChannels=2; ib.channelBuffers32=in; AudioBusBuffers ob{}; ob.numChannels=2; ob.channelBuffers32=out;
      ProcessData pd; pd.numSamples=256; pd.numInputs=1; pd.inputs=&ib; pd.numOutputs=1; pd.outputs=&ob; pd.symbolicSampleSize=kSample32;
      p->process(pd); if(rec) rec->insert(rec->end(), yl.begin(), yl.end()); };
    for(int k=0;k<200 && (tl=p->getTailSamples())!=12000;k++){ block(0.0f,nullptr); std::this_thread::sleep_for(std::chrono::milliseconds(5)); }
    for(int k=0;k<60;k++) block(0.0f,nullptr);   // let any crossfade finish
    const std::vector<float> ir = p->painter().worker().last_ir();
    std::vector<float> rec; block(1.0f,&rec); for(int k=0;k<50;k++) block(0.0f,&rec);
    // The MIDI check above left wet at 0.5: expected gain wet * output (dry 0).
    const double gain = p->param_plain(kcvst::kWet) * p->param_plain(kcvst::kOut);
    double fe=0, fpk=0;
    for(size_t n=0;n<ir.size() && n<rec.size();n++){ double ref=gain*ir[n]; fpk=std::fmax(fpk,std::fabs(ref)); fe=std::fmax(fe,std::fabs(rec[n]-ref)); }
    double after=0; for(size_t n=ir.size(); n<rec.size(); n++) after=std::fmax(after,std::fabs(rec[n]));
    printf("audio file: loaded %d, response %zu samples (tail %u), click out vs response max rel err %.2e, silent after %d\n",
           (int)loaded, ir.size(), tl, fe/std::fmax(fpk,1e-30), (int)(after<1e-6));
    file_ok = loaded && ir.size()==12000 && tl==12000 && fe/fpk<1e-5 && after<1e-6;
    std::remove(wav.c_str()); }
  // Effects rack: a spectral stage after the response adds its latency,
  // reported to the host, and the output is the response delayed by it.
  bool rack_ok=false;
  { auto& m = p->painter().model();
    const std::vector<float> ir = p->painter().worker().last_ir();
    const int lat0=(int)p->getLatencySamples();
    kcui::fx_rack_preset(0, m.fx);
    const int sp = kcui::fx_add_stage(m.fx.s, kc::kFxSpectral);
    kcui::fx_set(m.fx.s.slot[sp], 0, 2.0f);   // 1024
    kcui::fx_set(m.fx.s.slot[sp], 1, 0.0f);   // map held
    std::vector<float> yl(256), yr(256);
    auto block=[&](float first, std::vector<float>* rec){
      std::vector<float> il(256,0.0f); il[0]=first; float* in[2]={il.data(),il.data()}; float* out[2]={yl.data(),yr.data()};
      AudioBusBuffers ib{}; ib.numChannels=2; ib.channelBuffers32=in; AudioBusBuffers ob{}; ob.numChannels=2; ob.channelBuffers32=out;
      ProcessData pd; pd.numSamples=256; pd.numInputs=1; pd.inputs=&ib; pd.numOutputs=1; pd.outputs=&ob; pd.symbolicSampleSize=kSample32;
      p->process(pd); if(rec) rec->insert(rec->end(), yl.begin(), yl.end()); };
    p->painter().update(48000.0f); for(int k=0;k<3;k++) block(0.0f,nullptr); p->painter().update(48000.0f);  // 5 ms fade first
    const int lat=(int)p->getLatencySamples();
    for(int k=0;k<20;k++) block(0.0f,nullptr);
    std::vector<float> rec; block(1.0f,&rec); for(int k=0;k<60;k++) block(0.0f,&rec);
    const double gain = p->param_plain(kcvst::kWet) * p->param_plain(kcvst::kOut);
    double e=0, pk=0, before=0;
    for(int n=0;n<lat && n<(int)rec.size();n++) before=std::fmax(before,std::fabs(rec[n]));
    for(size_t n=0;n<ir.size() && n+lat<rec.size();n++){ double ref=gain*ir[n]; pk=std::fmax(pk,std::fabs(ref)); e=std::fmax(e,std::fabs(rec[n+lat]-ref)); }
    // A feedback loop above 1 stays bounded (the loop's drive).
    kcui::fx_rack_preset(11, m.fx);
    p->painter().update(48000.0f);
    double mx=0; bool finite=true;
    for(int k=0;k<400;k++){ block(k==0?1.0f:0.0f,nullptr); for(float v:yl){ finite=finite&&std::isfinite(v); mx=std::fmax(mx,std::fabs(v)); } }
    kcui::fx_rack_preset(0, m.fx);
    p->painter().update(48000.0f); for(int k=0;k<3;k++) block(0.0f,nullptr); p->painter().update(48000.0f);  // 5 ms fade first
    const int lat_back=(int)p->getLatencySamples();
    printf("rack: latency %d -> %d with a 1024 spectral stage -> %d without; response delayed by it, rel err %.2e, silent before %d; feedback 1.03 peak %.2f finite %d\n",
           lat0, lat, lat_back, e/std::fmax(pk,1e-30), (int)(before<1e-6), mx, (int)finite);
    rack_ok = lat0==0 && lat==1024 && lat_back==0 && e/pk<1e-4 && before<1e-6 && finite && mx<20.0 && mx>0.01; }
  // The built-in test sound: heard with a silent input, repeats, stops.
  bool test_ok=false;
  { std::vector<float> zi(512,0.0f), o1(512), o2(512); auto peak_of=[&](int blocks){ float pk=0; for(int k=0;k<blocks;k++){
      float* in[2]={zi.data(),zi.data()}; float* out[2]={o1.data(),o2.data()}; AudioBusBuffers ib{}; ib.numChannels=2; ib.channelBuffers32=in; AudioBusBuffers ob{}; ob.numChannels=2; ob.channelBuffers32=out;
      ProcessData pd; pd.numSamples=512; pd.numInputs=1; pd.inputs=&ib; pd.numOutputs=1; pd.outputs=&ob; pd.symbolicSampleSize=kSample32; p->process(pd); for(float v:o1) pk=std::fmax(pk,std::fabs(v)); } return pk; };
    peak_of(1200); const float quiet=peak_of(20); p->test_sound().play(1); const float on=peak_of(100); p->set_editor_open(true); p->set_editor_open(false); peak_of(1200); const float after=peak_of(20);
    printf("test sound: silence %.1e, guitar %.3f, after closing the window %.1e\n",quiet,on,after); test_ok=quiet<1e-4f&&on>0.05f&&after<1e-4f&&p->test_sound().playing()==0; }
  // A MIDI key sent by the host is heard through the effect, only while the keyboard is on, and stops.
  bool key_ok=false;
  { std::vector<float> zi(512,0.0f), o1(512), o2(512); Events ev; auto peak_of=[&](int blocks){ float pk=0; for(int k=0;k<blocks;k++){
      float* in[2]={zi.data(),zi.data()}; float* out[2]={o1.data(),o2.data()}; AudioBusBuffers ib{}; ib.numChannels=2; ib.channelBuffers32=in; AudioBusBuffers ob{}; ob.numChannels=2; ob.channelBuffers32=out;
      ProcessData pd; pd.numSamples=512; pd.numInputs=1; pd.inputs=&ib; pd.numOutputs=1; pd.outputs=&ob; pd.symbolicSampleSize=kSample32; pd.inputEvents=&ev; p->process(pd); ev.ev.clear(); for(float v:o1) pk=std::fmax(pk,std::fabs(v)); } return pk; };
    auto key=[&](bool on){ Event e{}; e.type=on?Event::kNoteOnEvent:Event::kNoteOffEvent; if(on){ e.noteOn.pitch=60; e.noteOn.velocity=0.8f; } else e.noteOff.pitch=60; ev.ev.push_back(e); };
    auto& m=p->painter().model(); m.midi=kcui::default_midi_map(); m.prm.midi_on=false; p->painter().service(48000.0f);
    key(true); const float off=peak_of(40); key(false); peak_of(2);
    m.prm.midi_on=true; p->painter().service(48000.0f); key(true); const float on=peak_of(40); key(false); peak_of(1200); const float after=peak_of(20); m.prm.midi_on=false;
    printf("MIDI key: keyboard off %.1e, on %.3f, after key up %.1e\n",off,on,after); key_ok=off<1e-4f&&on>0.01f&&after<1e-4f; }
  // The frame-change setting: one restart per change, the new rack uses it, and a saved state brings it back.
  bool fast_ok=false;
  { Handler h; h.c=p; p->setComponentHandler(&h);
    auto& m=p->painter().model(); auto tick=[&]{ for(int k=0;k<3;k++) p->painter().update(48000.0f); };
    tick(); const int r0=h.restarts; const bool f0=p->rack_fast_frames();
    m.fx.fast_frames=false; tick(); const int r1=h.restarts-r0; const bool f1=p->rack_fast_frames();
    auto* s2=new MemoryStream(); p->getState(s2); s2->seek(0,IBStream::kIBSeekSet,nullptr);
    m.fx.fast_frames=true; tick(); const int r2=h.restarts-r0; const bool f2=p->rack_fast_frames();
    auto* t=new kcvst::KspacePlugin(); t->initialize(nullptr); t->setupProcessing(ps); t->setState(s2); t->setActive(true);
    const bool f3=t->rack_fast_frames(); t->setActive(false); t->terminate(); t->release(); s2->release();
    p->setComponentHandler(nullptr);
    printf("fast frame changes: on %d, off %d after %d restart, on %d after %d, from a saved state %d\n",(int)f0,(int)f1,r1,(int)f2,r2,(int)f3);
    fast_ok=f0&&!f1&&r1==1&&f2&&r2==2&&!f3; }
  p->setActive(false); q->setActive(false); p->terminate(); q->terminate(); ms->release(); p->release(); q->release();
  printf("flags: conv %d silence %d state %d tempo %d live %d instant %d midi %d file %d rack %d fast %d test %d\n", (int)(err/pk<1e-5), (int)sil_ok, (int)(sr==kResultOk && a==b), (int)(tempo_at==16*7200), (int)live_ok, (int)inst_ok, (int)ks_ok, (int)file_ok, (int)rack_ok, (int)fast_ok, (int)test_ok);
  bool ok = err/pk<1e-5 && sil_ok && sr==kResultOk && a==b && tempo_at==16*7200 && live_ok && inst_ok && ks_ok && file_ok && rack_ok && fast_ok && test_ok && key_ok && held_ok; printf(ok?"PLUGIN HOST TEST PASSED\n":"PLUGIN HOST TEST FAILED\n"); return ok?0:1;
}
