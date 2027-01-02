// Scenes (core/fx_scenes.h) by themselves, with stand-ins for the knob lists.
#include "../core/fx_scenes.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
using namespace kc; static int bad=0;
#define CHECK(c,...) do{ if(!(c)){++bad; std::printf("FAIL line %d: ",__LINE__); std::printf(__VA_ARGS__); std::printf("\n");} }while(0)
namespace kc { // stand-ins
static const FxParamInfo P[]={{"lin",0,1,0,0,"",nullptr},{"log",1,10,1,1,"",nullptr},{"int",0,8,0,2,"",nullptr},{"sw",0,1,0,3,"",nullptr},{"ch",0,3,0,4,"","a|b|c|d"}};
const FxParamInfo* fx_params(int t){return t==kFxNone?nullptr:P;} int fx_param_count(int t){return t==kFxNone?0:5;}
FxSettings::FxSettings(){std::memset(curve,0,sizeof curve);std::memset(map,0,sizeof map);feedback.type=kFxFeedback;}
}
static bool close_to(float a,float b){return std::fabs(a-b)<1e-5f;}
int main(){
 auto S=std::make_unique<FxSettings>();auto&s=*S; s.n=3; int ty[3]={kFxFilter,kFxEcho,kFxResponse}; for(int i=0;i<3;++i)s.slot[i].type=ty[i]; s.curve[1][5]=.25f;s.bpm=99;
 auto setk=[&](float v,bool on,float mix){for(int i=0;i<3;++i){s.slot[i].on=on;s.slot[i].mix=mix;for(float&q:s.slot[i].p)q=v;}s.feedback.on=on;for(float&q:s.feedback.p)q=v;s.macro[1]=v;s.lfo[0].offset=v;s.steps.v[3]=v;s.steps.glide=v;s.env[1].gain_db=10*v;};
 FxScene c[4]; setk(.2f,true,.4f); s.lfo[0].rate_hz=1;s.lfo[0].shape=1;s.lfo[1].beats=2;s.steps.n=4;s.env[0].attack_ms=1;s.mod[0].src=kModLfo1;s.mod[0].slot=1;s.mod[0].param=0;s.mod[0].amount=.2f;s.mod[0].smooth_ms=10; s.mod[1].src=kModEnv1;s.mod[1].amount=.8f;s.mod[1].offset=.4f; s.mod[2].src=kModEnv1;s.mod[2].amount=1; fx_scene_store(s,c[0]); CHECK(c[0].used&&c[0].n==3&&c[0].slot[8].type==kFxFeedback,"store");
 setk(.8f,false,1.f); s.lfo[0].rate_hz=4;s.lfo[0].shape=3;s.lfo[1].beats=4;s.steps.n=16;s.env[0].attack_ms=100;s.mod[0].amount=.6f;s.mod[0].smooth_ms=30;s.mod[1]=FxMod();s.mod[2].src=kModMacro1;s.mod[2].amount=-1;s.mod[3].src=kModSteps;s.mod[3].amount=.5f; fx_scene_store(s,c[2]);
 fx_scene_blend(c[0],c[2],.25f,s); CHECK(close_to(s.slot[0].p[0],.35f)&&close_to(s.slot[2].p[1],.35f),"lin"); for(int k=2;k<10;++k)CHECK(s.slot[1].p[k]==.2f,"switch %d",k); CHECK(s.slot[0].on&&close_to(s.slot[0].mix,.3f),"level %f",s.slot[0].mix); CHECK(s.feedback.on&&close_to(s.feedback.p[0],.15f)&&close_to(s.feedback.p[1],.35f),"fb %f",s.feedback.p[0]);
 CHECK(close_to(s.lfo[0].rate_hz,std::pow(4.f,.25f))&&s.lfo[0].shape==1&&close_to(s.lfo[1].beats,2.5f)&&s.steps.n==4&&close_to(s.steps.v[3],.35f)&&close_to(s.macro[1],.35f)&&std::fabs(s.env[0].attack_ms-std::pow(100.f,.25f))<1e-3,"mods");
 CHECK(close_to(s.mod[0].amount,.3f)&&close_to(s.mod[0].smooth_ms,15),"cable"); CHECK(s.mod[1].src==kModEnv1&&close_to(s.mod[1].amount,.6f)&&close_to(s.mod[1].offset,.3f),"cable out"); CHECK(s.mod[2].src==kModEnv1&&close_to(s.mod[2].amount,.5f),"cable swap"); CHECK(s.mod[3].src==kModSteps&&close_to(s.mod[3].amount,.125f),"cable in"); CHECK(s.curve[1][5]==.25f&&s.bpm==99&&s.n==3,"rest");
 fx_scene_blend(c[0],c[2],.75f,s); CHECK(s.slot[0].p[2]==.8f&&s.lfo[0].shape==3&&s.steps.n==16&&s.mod[2].src==kModMacro1&&close_to(s.mod[2].amount,-.5f),"upper half"); CHECK(s.slot[0].on&&close_to(s.slot[0].mix,.1f),"level 2");
 for(int e=0;e<2;++e){fx_scene_blend(c[0],c[2],e?1.5f:-1.f,s);const FxScene&q=c[e?2:0];for(int i=0;i<3;++i){CHECK(s.slot[i].on==q.slot[i].on&&s.slot[i].mix==q.slot[i].mix&&!std::memcmp(s.slot[i].p,q.slot[i].p,sizeof s.slot[i].p),"exact slot");}CHECK(s.feedback.on==q.slot[8].on&&!std::memcmp(s.feedback.p,q.slot[8].p,sizeof s.feedback.p),"exact fb");for(int j=0;j<8;++j)CHECK(s.mod[j].src==q.mod[j].src&&s.mod[j].amount==q.mod[j].amount&&s.mod[j].offset==q.mod[j].offset&&s.mod[j].smooth_ms==q.mod[j].smooth_ms,"exact mod");CHECK(s.lfo[0].rate_hz==q.lfo[0].rate_hz&&s.env[0].attack_ms==q.env[0].attack_ms&&s.macro[1]==q.macro[1]&&s.lfo[1].beats==q.lfo[1].beats,"exact lfo");}
 fx_scene_blend(c[0],c[2],std::numeric_limits<float>::quiet_NaN(),s); CHECK(s.slot[0].p[0]==.2f,"nan");
 { FxScene a=c[0],b=c[2];a.lfo[1].sync=true;fx_scene_blend(a,b,.25f,s);CHECK(s.lfo[1].beats==2,"sync beats");b.slot[1].type=kFxShaper;fx_scene_blend(a,b,.75f,s);CHECK(s.slot[1].p[0]==.2f&&s.slot[1].type==kFxEcho&&s.slot[1].on&&s.slot[1].mix==.4f,"known in one");a.n=1;s.slot[1].p[0]=.77f;fx_scene_blend(a,b,.3f,s);CHECK(s.slot[1].p[0]==.77f,"known in none"); }
 CHECK(fx_scene_position(c,0)==0&&fx_scene_position(c,2)==1&&fx_scene_position(c,1)==-1&&fx_scene_position(c,7)==-1,"position"); fx_scene_store(s,c[3]);for(auto&q:c[3].slot)for(float&v:q.p)v=1; CHECK(close_to(fx_scene_position(c,2),.5f)&&fx_scene_position(c,3)==1,"position 3");
 CHECK(fx_scene_apply(c,.75f,s)&&close_to(s.slot[0].p[0],.9f),"apply %f",s.slot[0].p[0]); CHECK(fx_scene_apply(c,.5f,s)&&s.slot[0].p[0]==.8f&&!s.slot[0].on,"apply mid"); CHECK(fx_scene_apply(c,9,s)&&s.slot[0].p[0]==1,"clamp"); FxScene none[4];float keep=s.slot[0].p[0];CHECK(!fx_scene_apply(none,.5f,s)&&s.slot[0].p[0]==keep&&fx_scene_position(none,0)==-1,"none"); none[2]=c[0];CHECK(fx_scene_apply(none,1,s)&&s.slot[0].p[0]==.2f&&fx_scene_position(none,2)==0,"one");
 { FxScene a=c[0];a.slot[0].p[0]=.11f;a.slot[2].p[0]=.33f;a.mod[4].src=kModLfo2;a.mod[4].slot=8;a.mod[4].amount=1;a.mod[5].src=kModLfo2;a.mod[5].slot=2;a.mod[5].amount=1;int o[3]={2,-1,0};fx_scene_reorder(a,o,3);CHECK(a.n==3&&a.slot[0].type==kFxResponse&&a.slot[0].p[0]==.33f&&a.slot[1].type==kFxNone&&a.slot[2].type==kFxFilter&&a.slot[2].p[0]==.11f&&a.slot[3].type==kFxNone,"reorder");CHECK(a.mod[0].src==kModNone&&a.mod[0].amount==0&&a.mod[1].slot==2&&a.mod[4].slot==8&&a.mod[4].src==kModLfo2&&a.mod[5].slot==0&&a.slot[8].type==kFxFeedback,"cables follow"); int o2[2]={0,5};FxScene b=c[0];fx_scene_reorder(b,o2,2);CHECK(b.n==2&&b.slot[1].type==kFxNone&&b.slot[2].type==kFxNone,"shrink");FxScene u;u.n=2;fx_scene_reorder(u,o2,1);CHECK(u.n==2&&!u.used,"unused");fx_scene_reorder(b,nullptr,0);CHECK(b.n==0,"empty"); }
 std::printf("%d failures\n",bad);return bad?1:0;}
