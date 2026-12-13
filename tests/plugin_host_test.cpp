// Run with tests/run_plugin_host_test.sh
// Minimal offline host: drives KspacePlugin's processor like a DAW would.
#include "kc_plugin.h"
#include "public.sdk/source/common/memorystream.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"
#include <chrono>
#include <cmath>
#include <cstdio>
#include <random>
#include <thread>
using namespace Steinberg; using namespace Steinberg::Vst;
int main(){
  auto* p = new kcvst::KspacePlugin();
  if (p->initialize(nullptr)!=kResultOk){ printf("init failed\n"); return 1; }
  ProcessSetup ps{kRealtime, kSample32, 512, 48000.0}; p->setupProcessing(ps);
  // wait for the worker to build the phantom IR at 48 kHz
  for(int i=0;i<200 && p->painter().worker().last_ir().empty();++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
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
  // expected: out = 0.7 * (1.0 * conv(mono, h) + 0.0 * dry), delayed by 127
  const int lat=127; double err=0, pk=0;
  for(int n=lat;n<N;n+=7){ int m=n-lat; double c=0; for(size_t j=0;j<h.size()&&j<=(size_t)m;j++) c+=0.5*(L[m-j]+R[m-j])*h[j];
    double ref=0.7*c; pk=std::fmax(pk,std::fabs(ref)); err=std::fmax(err,std::fabs(OL[n]-ref)); err=std::fmax(err,std::fabs(OR[n]-ref)); }
  printf("process vs direct convolution: max rel err %.2e\n", err/pk);
  // state round trip
  auto* ms = new MemoryStream(); p->getState(ms); int64 sz=0; ms->tell(&sz);
  ms->seek(0, IBStream::kIBSeekSet, nullptr);
  auto* q = new kcvst::KspacePlugin(); q->initialize(nullptr); q->setupProcessing(ps);
  tresult sr = q->setState(ms);
  std::vector<uint8_t> a,b; p->painter().serialize(a); q->painter().serialize(b);
  printf("state: %lld bytes, setState %s, painter blobs equal %d\n", (long long)sz, sr==kResultOk?"ok":"FAILED", (int)(a==b));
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
  bool live_ok=false;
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
  p->setActive(false); q->setActive(false); p->terminate(); q->terminate(); ms->release(); p->release(); q->release();
  bool ok = err/pk<1e-5 && sr==kResultOk && a==b && tempo_at==16*7200 && live_ok; printf(ok?"PLUGIN HOST TEST PASSED\n":"PLUGIN HOST TEST FAILED\n"); return ok?0:1;
}
