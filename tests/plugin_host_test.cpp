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
  p->setActive(false); q->setActive(false); p->terminate(); q->terminate(); ms->release(); p->release(); q->release();
  bool ok = err/pk<1e-5 && sr==kResultOk && a==b && tempo_at==16*7200; printf(ok?"PLUGIN HOST TEST PASSED\n":"PLUGIN HOST TEST FAILED\n"); return ok?0:1;
}
