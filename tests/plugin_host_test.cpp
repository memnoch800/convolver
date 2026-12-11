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
  ProcessContext ctx{}; ctx.state=ProcessContext::kTempoValid; ctx.tempo=93.0; ctx.sampleRate=48000.0;
  int pos=0, sizes[]={512,300,77,1024,128};
  for(int k=0;pos<N;k++){ int n=std::min(sizes[k%5],N-pos);
    float* in[2]={&L[pos],&R[pos]}; float* out[2]={&OL[pos],&OR[pos]};
    AudioBusBuffers ib{}; ib.numChannels=2; ib.channelBuffers32=in; AudioBusBuffers ob{}; ob.numChannels=2; ob.channelBuffers32=out;
    ProcessData pd; pd.numSamples=n; pd.numInputs=1; pd.inputs=&ib; pd.numOutputs=1; pd.outputs=&ob; pd.symbolicSampleSize=kSample32; pd.processContext=&ctx;
    p->process(pd); pos+=n; }
  // expected: out = 0.7 * (1.0 * conv(mono, h) + 0.0 * dry), delayed by 127
  const int lat=127; double err=0, pk=0;
  for(int n=lat;n<N;n+=7){ int m=n-lat; double c=0; for(size_t j=0;j<h.size()&&j<=(size_t)m;j++) c+=0.5*(L[m-j]+R[m-j])*h[j];
    double ref=0.7*c; pk=std::fmax(pk,std::fabs(ref)); err=std::fmax(err,std::fabs(OL[n]-ref)); err=std::fmax(err,std::fabs(OR[n]-ref)); }
  printf("process vs direct convolution: max rel err %.2e\n", err/pk);
  const float hb = p->painter().worker().host_bpm.load();
  printf("host tempo seen by the painter: %.1f BPM (sent 93.0)\n", hb);
  // Tempo-synced step: one pencil cell at step 4 (1/16 notes) must follow the host tempo.
  auto& m = p->painter().model();
  m.clear_all(); m.prm.mapping = 0; m.prm.cell_grid = 0; m.prm.cell_sync = true; m.prm.cell_note = 2;
  m.brush.tool = kcui::kToolPencil; m.brush.level_db = 0.0f; m.pencil_click(4 * 16.0f, 0.0f);
  auto step_at = [&](double bpm) {  // wait for the impulse to land where this tempo puts it
    const int want = (int)std::llround(4 * 48000.0 * 60.0 / bpm / 4.0);
    for (int i = 0; i < 300; ++i) {
      std::vector<float> ir = p->painter().worker().last_ir(); int at = -1;
      for (size_t n = 0; n < ir.size(); ++n) if (ir[n] != 0.0f) { at = (int)n; break; }
      if (at == want) return at;
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return -1; };
  p->painter().post_now(48000.0f);
  const int at93 = step_at(93.0);
  ctx.tempo = 140.0;  // the host changes tempo: one more block carries it
  { float* in[2]={&L[0],&R[0]}; float* out[2]={&OL[0],&OR[0]};
    AudioBusBuffers ib{}; ib.numChannels=2; ib.channelBuffers32=in; AudioBusBuffers ob{}; ob.numChannels=2; ob.channelBuffers32=out;
    ProcessData pd; pd.numSamples=128; pd.numInputs=1; pd.inputs=&ib; pd.numOutputs=1; pd.outputs=&ob; pd.symbolicSampleSize=kSample32; pd.processContext=&ctx;
    p->process(pd); }
  const int at140 = step_at(140.0);
  printf("tempo-synced step 4: sample %d at 93 BPM, %d after the host moves to 140 BPM (expected %d, %d)\n",
         at93, at140, (int)std::llround(48000.0 * 60.0 / 93.0), (int)std::llround(48000.0 * 60.0 / 140.0));
  // state round trip
  auto* ms = new MemoryStream(); p->getState(ms); int64 sz=0; ms->tell(&sz);
  ms->seek(0, IBStream::kIBSeekSet, nullptr);
  auto* q = new kcvst::KspacePlugin(); q->initialize(nullptr); q->setupProcessing(ps);
  tresult sr = q->setState(ms);
  std::vector<uint8_t> a,b; p->painter().serialize(a); q->painter().serialize(b);
  printf("state: %lld bytes, setState %s, painter blobs equal %d\n", (long long)sz, sr==kResultOk?"ok":"FAILED", (int)(a==b));
  p->setActive(false); q->setActive(false); p->terminate(); q->terminate(); ms->release(); p->release(); q->release();
  bool ok = err/pk<1e-5 && sr==kResultOk && a==b && hb==93.0f && at93>0 && at140>0; printf(ok?"PLUGIN HOST TEST PASSED\n":"PLUGIN HOST TEST FAILED\n"); return ok?0:1;
}
