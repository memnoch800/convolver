// The talkbox by itself: where its resonances lie, level, clicks, the sidechain
// voice, latency, wild input and speed.
#include "../core/fx_talkbox.h"
#define _USE_MATH_DEFINES
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>
#include <random>
#include <limits>
#include <chrono>
using namespace kc; typedef std::vector<float> V; static int bad=0;
#define CHECK(c,...) do{ if(!(c)){++bad; std::printf("FAIL: "); std::printf(__VA_ARGS__); std::printf("\n");} }while(0)
static V run(FxTalkbox& t, FxTalkbox::Ctl c, V x, const V* s, float fs, int b=32){ for(size_t o=0;o<x.size();o+=b){int n=(int)std::min<size_t>(b,x.size()-o); t.process(c,&x[o],s?&(*s)[o]:nullptr,n,fs);} return x; }
static double mag(const V& h,double f,double fs){double a=0,b=0;for(size_t i=0;i<h.size();++i){a+=h[i]*std::cos(2*M_PI*f*i/fs);b+=h[i]*std::sin(2*M_PI*f*i/fs);}return std::sqrt(a*a+b*b);}
static double rms(const V& x,size_t a,size_t b){double s=0;for(size_t i=a;i<b;++i)s+=x[i]*x[i];return std::sqrt(s/(b-a));}
int main(){
 const double F[5][4]={{730,1090,2440,3400},{530,1840,2480,3500},{270,2290,3010,3600},{570,840,2410,3300},{300,870,2240,3200}};
 for(float fs:{44100.f,48000.f,96000.f}) for(int v=0;v<5;++v) for(float sh:{0.f,5.f}){ FxTalkbox t;t.reset();FxTalkbox::Ctl c;c.drive_db=0;c.position=v*.25f;c.reso=.8f;c.shift_semi=sh; V x(16384);x[0]=1e-4f; V h=run(t,c,x,nullptr,fs); const double k=std::pow(2.,sh/12);
  for(int j=0;j<2;++j){double best=0,bf=0;for(double f=F[v][j]*k*.85;f<F[v][j]*k*1.15;f*=1.004){double m=mag(h,f,fs);if(m>best){best=m;bf=f;}} CHECK(std::fabs(bf/(F[v][j]*k)-1)<.06,"vowel %d formant %d at %.0f, want %.0f (fs %.0f)",v,j,bf,F[v][j]*k,fs);}
  double pk=mag(h,F[v][0]*k,fs)/1e-4; CHECK(pk>.6&&pk<1.9,"vowel %d first formant gain %.2f",v,pk); CHECK(mag(h,9000,fs)/1e-4<.15,"treble leaks"); }
 { double l[2];int q=0;for(float d:{0.f,30.f}){FxTalkbox t;t.reset();FxTalkbox::Ctl c;c.drive_db=d;V x(48000);for(size_t i=0;i<x.size();++i)x[i]=.3f*(2*std::fmod(i*110./48000,1.)-1);V y=run(t,c,x,nullptr,48000);l[q++]=rms(y,24000,48000);} double db=20*std::log10(l[1]/l[0]);CHECK(std::fabs(db)<9,"drive changes the level by %.1f dB",db);CHECK(l[0]>.02&&l[0]<.5,"level %.3f",l[0]);}
 // sweeps do not click: no energy above 12 kHz from a low sine
 for(int k=0;k<5;++k){FxTalkbox t;t.reset();FxTalkbox::Ctl c;c.drive_db=0;V x(48000),s(48000);std::mt19937 g(1);for(size_t i=0;i<x.size();++i){x[i]=.01f*std::sin(2*M_PI*300*i/48000);s[i]=.3f*std::sin(2*M_PI*300*i/48000);}
  for(size_t o=0;o<x.size();o+=32){float u=.5f+.5f*std::sin(2*M_PI*2*o/48000);if(k==0)c.position=u;if(k==1)c.shift_semi=24*u-12;if(k==2)c.reso=u;if(k==3)c.cross=u;if(k==4)c.drive_db=12*u;t.process(c,&x[o],&s[o],32,48000);}
  double hf=0,all=1e-12;for(size_t i=4800+4;i<x.size();++i){double d=x[i]-4*x[i-1]+6*x[i-2]-4*x[i-3]+x[i-4];hf=std::max(hf,std::fabs(d)/16);all=std::max(all,(double)std::fabs(x[i]));}CHECK(hf/all<3e-3,"knob %d clicks: %.5f",k,hf/all);}
 { // cross: the output follows the sidechain's spectrum
  std::mt19937 g(2);std::normal_distribution<float> N(0,.25f);V x(96000),s(96000);for(auto&v:x)v=N(g);for(size_t i=0;i<s.size();++i)s[i]=.35f*std::sin(2*M_PI*1000*i/48000);FxTalkbox::Ctl c;c.cross=1;c.drive_db=0;FxTalkbox t;t.reset();V y=run(t,c,x,&s,48000);V w(y.begin()+48000,y.begin()+48000+8192);double in=0,out=0;for(double f=800;f<1250;f+=7)in+=std::pow(mag(w,f,48000),2);for(double f=3000;f<3450;f+=7)out+=std::pow(mag(w,f,48000),2);CHECK(in>30*out,"cross selectivity %.1f",in/out);
  V n2(96000);for(auto&v:n2)v=N(g);t.reset();V z=run(t,c,x,&n2,48000);double r=rms(z,48000,96000)/rms(x,48000,96000);CHECK(r>.4&&r<2.5,"cross level %.2f",r);
  V q(96000);t.reset();V e=run(t,c,x,&q,48000);CHECK(rms(e,48000,96000)<1e-4,"silent sidechain: %.5f",rms(e,48000,96000));
  t.reset();V a=run(t,c,x,nullptr,48000);c.cross=0;t.reset();V b=run(t,c,x,nullptr,48000);double d=0;for(size_t i=0;i<a.size();++i)d=std::max(d,(double)std::fabs(a[i]-b[i]));CHECK(d<1e-6,"no sidechain: cross must act as 0"); }
 { // block size does not matter at steady knobs; zero latency
  V x(4800);std::mt19937 g(3);std::normal_distribution<float> N(0,.2f);for(auto&v:x)v=N(g);FxTalkbox::Ctl c;c.cross=.5f;FxTalkbox a,b;a.reset();b.reset();V p=run(a,c,x,&x,48000,32),q=run(b,c,x,&x,48000,7);double d=0;for(size_t i=0;i<p.size();++i)d=std::max(d,(double)std::fabs(p[i]-q[i]));CHECK(d<2e-3,"block size changes the sound: %.5f",d);FxTalkbox t;t.reset();V i(64);i[0]=.1f;c.cross=0;V h=run(t,c,i,nullptr,48000);CHECK(h[0]!=0,"latency"); }
 { const float nan=std::numeric_limits<float>::quiet_NaN();std::mt19937 g(4);std::uniform_real_distribution<float> U(-1,1);FxTalkbox t;t.reset();for(float fs:{8000.f,22050.f,192000.f})for(int r=0;r<3000;++r){FxTalkbox::Ctl c;c.drive_db=U(g)*80;c.position=U(g)*3;c.shift_semi=U(g)*50;c.reso=U(g)*3;c.cross=U(g)*2;if(r%50==0)c.position=nan;if(r%70==0)c.reso=c.drive_db=nan;if(r%90==0)c.cross=c.shift_semi=nan;float x[32],s[32];for(int i=0;i<32;++i){x[i]=100*U(g);s[i]=100*U(g);}t.process(c,x,r%5?s:nullptr,1+r%32,fs);for(int i=0;i<1+r%32;++i)if(!std::isfinite(x[i])||std::fabs(x[i])>1e5){CHECK(false,"output %g at fs %.0f",x[i],fs);r=3000;break;}}
  t.reset();FxTalkbox::Ctl c;c.cross=.5f;V x(192000);for(int i=0;i<1000;++i)x[i]=U(g);V s=x;V y=run(t,c,x,&s,48000);double tail=0;for(size_t i=180000;i<y.size();++i)tail=std::max(tail,(double)std::fabs(y[i]));CHECK(tail==0,"tail %g",tail);}
 { FxTalkbox t;t.reset();FxTalkbox::Ctl c;V x(480000,.1f),s=x;auto t0=std::chrono::steady_clock::now();run(t,c,x,nullptr,48000);double a=std::chrono::duration<double>(std::chrono::steady_clock::now()-t0).count();c.cross=1;run(t,c,x,&s,48000);double b=std::chrono::duration<double>(std::chrono::steady_clock::now()-t0).count()-a;std::printf("10 s: %.3f s, cross %.3f s\n",a,b);CHECK(a<2&&b<4,"too slow");}
 std::printf("%d failures\n",bad);return bad?1:0;}
