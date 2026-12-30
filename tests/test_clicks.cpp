// Turning any knob while a pure 220 Hz tone plays must add no high frequencies:
// a click shows as a burst above 6 kHz. Same signal path as the app (one
// convolver) and the plugin (two layouts).
#include "../core/fx.h"
#include "../core/zl_dual.h"
#include "../core/test_sound.h"
#include "../core/levels.h"
#include "../desktop/shared/canvas_model.h"
#include "../desktop/shared/front_model.h"
#include "../desktop/shared/fx_model.h"
#include "../desktop/shared/presets.h"
#include "../desktop/shared/live_runner.h"
#include <cmath>
#include <cstdio>
#include <functional>
using namespace kcui; using namespace kc;
static bool plugin_path=false;static int fails=0;
struct Sim{ static constexpr int B=64; ZlDual du;  std::vector<char> m; Arena a; ZlConvolver cv; FxRack rack; FxFeeder feed; CanvasModel md; float dry=1,wet=.7f; std::vector<float> pend; TestSound ts; Levels lev;
 static void mainf(void*c,const float*i,float*o,int n,int){if(plugin_path)((Sim*)c)->du.process(i,o,n);else ((Sim*)c)->cv.process(i,o,n);}
 Sim(){FxRack::Config c;c.block=B;c.fast_frames=true;m.resize(ZlConvolver::bytes_needed(B,1<<19,512)+FxRack::bytes_needed(c)+TestSound::bytes_needed(48000)+ZlDual::bytes_needed(32,1<<19,48000,128)+(1<<20));a.reset(m.data(),m.size());cv.init(a,B,1<<19,37,512);du.init(a,32,1<<19,48000,74,128);IrTarget&t=plugin_path?(IrTarget&)du:(IrTarget&)cv;auto go=[&](float*z,float*o){if(plugin_path)du.process(z,o,64);else cv.process(z,o,64);};rack.init(a,c,mainf,this);ts.init(a,48000);load_factory_preset(md,1);std::vector<float>h;build_ir(md.cv,md.prm,48000,h);t.try_load(h.data(),(int)h.size());float z[64]={},o[64];while(t.busy())go(z,o);if(plugin_path)du.reset_state();else cv.reset_state();}
 std::vector<float> run(double secs,const std::function<void(int)>&ui,bool sound){int N=(int)(secs*48000/128);std::vector<float>out;double ph=0;Params posted=md.prm;int k=0;for(int b=0;b<N;b++){ if(b%6==0){ui(k++);feed.feed(md.fx,120,rack,48000,96000);if(!(md.prm==posted)){posted=md.prm;build_ir(md.cv,md.prm,48000,pend);} }
   if(!pend.empty()){IrTarget&t=plugin_path?(IrTarget&)du:(IrTarget&)cv;t.set_fade(canvas_fade_blocks(48000,plugin_path?32:B,md.prm.canvas_fade_ms),FadeShape::Linear);if(t.try_load(pend.data(),(int)pend.size()))pend.clear();}
   float x[128],y[128];for(int i=0;i<128;i++){x[i]=sound?0:.3f*(float)std::sin(ph);ph+=2*3.14159265358979*220/48000;}if(sound)ts.add(x,128);rack.process(x,nullptr,y,128);for(int i=0;i<128;i++){lev.step(dry,wet,.7f,0,Levels::speed(48000));out.push_back(lev.mix(x[i],x[i],y[i]));}}
  return out;}};
static void rep(const char*n,const std::vector<float>&y){ // 4th-order high-pass at 6 kHz (two biquads)
 double w=2*3.14159265358979*6000/48000,al=std::sin(w)/1.414,c=std::cos(w),a0=1+al,b0=(1+c)/2/a0,b1=-(1+c)/a0,a1=-2*c/a0,a2=(1-al)/a0;std::vector<double>v(y.begin(),y.end());for(int p=0;p<2;p++){double x1=0,x2=0,y1=0,y2=0;for(auto&s:v){double o=b0*s+b1*x1+b0*x2-a1*y1-a2*y2;x2=x1;x1=s;y2=y1;y1=o;s=o;}}
 double pk=0,mx=0;int cnt=0;long last=-9999;for(size_t i=72000;i<v.size();i++){mx=std::max(mx,(double)std::fabs(y[i]));pk=std::max(pk,std::fabs(v[i]));if(std::fabs(v[i])>1e-3&&(long)i-last>480){cnt++;last=i;}}
 if(20*std::log10(pk+1e-12)>-65){++fails;std::printf("FAIL ");}
 printf("%-34s click peak %7.1f dB   bursts %3d   output peak %.2f\n",n,20*std::log10(pk+1e-12),cnt,mx);}
int main(){for(int pl=0;pl<2;++pl){plugin_path=pl;std::puts(pl?"plugin path":"app path");auto S=[](int k){return .5f+.5f*std::sin(k*.12f);};
 {Sim s;rep("nothing moves",s.run(5,[](int){},false));}
 {Sim s;rep("Mix",s.run(5,[&](int k){if(k>90)mix_to_levels(.2f+.5f*S(k),s.dry,s.wet);},false));}
 {Sim s;rep("Length",s.run(5,[&](int k){if(k>90)set_front_length(s.md.prm,.3f+2*S(k));},false));}
 {Sim s;rep("Tone",s.run(5,[&](int k){if(k>90)s.md.prm.tone=2*S(k)-1;},false));}
 {Sim s;rep("Pre-delay",s.run(5,[&](int k){if(k>90)s.md.prm.predelay_ms=100*S(k);},false));}
 for(int p=0;p<5;p++){Sim s;int e=fx_add_stage(s.md.fx.s,kFxEcho);const char*n[]={"Echo Time","Echo Repeats","Echo Level","Echo Tone","Echo Low cut"};rep(n[p],s.run(5,[&](int k){if(k>90)s.md.fx.s.slot[e].p[p]=.2f+.6f*S(k);},false));}
 {Sim s;int e=fx_add_stage(s.md.fx.s,kFxEcho);rep("Echo mix",s.run(5,[&](int k){if(k>90)s.md.fx.s.slot[e].mix=S(k);},false));}
 {Sim s;rep("Reverb gain (pedal)",s.run(5,[&](int k){if(k>90)s.md.fx.s.slot[0].p[0]=.3f+.4f*S(k);},false));}
 {Sim s;rep("Echo pedal added/removed",s.run(5,[&](int k){if(k>90&&k%40==0){if(s.md.fx.s.n==1)fx_add_stage(s.md.fx.s,kFxEcho);else fx_remove_stage(s.md.fx.s,1);}},false));}
 {Sim s;rep("Echo lamp on/off",s.run(5,[&](int k){if(k==5)fx_add_stage(s.md.fx.s,kFxEcho);if(k>90&&k%40==0)s.md.fx.s.slot[1].on^=1;},false));}
 {Sim s;rep("feedback plugged in/out",s.run(5,[&](int k){if(k>90&&k%40==0)s.md.fx.s.feedback.on^=1;},false));}
 {Sim s;fx_add_stage(s.md.fx.s,kFxFilter);rep("filter cutoff",s.run(5,[&](int k){if(k>90)s.md.fx.s.slot[1].p[1]=.3f+.6f*S(k);},false));}
 {Sim s;fx_add_stage(s.md.fx.s,kFxFilter);fx_add_stage(s.md.fx.s,kFxEcho);rep("pedals swapped",s.run(5,[&](int k){if(k>90&&k%40==0)fx_move_stage(s.md.fx.s,2,0);},false));}
}
 std::printf(fails?"%d FAILED\n":"ALL CLICK TESTS PASSED\n",fails);return fails?1:0;}
