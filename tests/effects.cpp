#include "effects.hpp"
#include <cassert>
#include <iostream>
using namespace qqm;

// RMS ratio after settling, using synthetic tones only.
double response(SoundSettings s, int hz, int phase=1, float amplitude=2000) {
    Effects fx;
    double before=0, after=0;
    for (int block=0;block<48;++block) {
        float in[2000];
        int16_t out[2000];
        for (int i=0;i<1000;++i) {
            in[2*i] = amplitude*std::sin(6.283185307179586*hz*(1000*block+i)/48000);
            in[2*i+1] = phase*in[2*i];
        }
        fx.apply(in,out,1000,s,1);
        if (block>=24) for (int i=0;i<2000;++i) {
            before += in[i]*in[i];
            after += float(out[i])*out[i];
        }
    }
    return 10*std::log10(after/before);
}
int main() {
    SoundSettings s;
    s.enabled=true;
    for (int i=0;i<10;++i) {
        for (int db : {-12,6}) {
            s.db[i]=db;
            assert(std::abs(response(s,s.hz[i])-db)<.05);
        }
        s.db[i]=0;
    }
    s.level[s.Clarity]=10;
    assert(response(s,10000)>3 && response(s,100)<.1);
    s.level[s.Clarity]=0;
    s.level[s.Bass]=10;
    assert(response(s,60)>4 && response(s,5000)<.1);
    s.level[s.Bass]=0;
    s.level[s.Width]=10;
    assert(response(s,1000,-1)>4 && std::abs(response(s,1000))<.01);
    s.level[s.Width]=0;
    s.level[s.Dynamics]=10;
    assert(response(s,1000)>7 && response(s,1000,1,28000)<2);
    s.level[s.Dynamics]=0;
    s.level[s.Room]=10;
    Effects fx;
    float in[8192]{15000,15000};
    int16_t out[8192];
    fx.apply(in,out,4096,s,1);
    assert(out[2*1217]>0 && out[2*1451+1]>0);
    s.enabled=false;
    std::fill_n(in,8192,0.f);
    fx.apply(in,out,4096,s,1);
    s.enabled=true;
    fx.apply(in,out,4096,s,1);
    for (auto v : out) assert(v==0);
    for (auto &v : s.level) v=10;
    for (auto &v : s.db) v=12;
    for (int i=0;i<8192;++i) in[i]=(i%5-2)*65000.f;
    fx.apply(in,out,4096,s,1);
    assert(*std::max_element(out,out+8192)>30000);
    for (auto v : out) assert(std::abs(int(v))<=32000);
    fx.apply(in,out,4096,s,0);
    for (auto v : out) assert(v==0);
    s.enabled=false;
    for (int i=0;i<8192;++i) in[i]=i*8-32768;
    fx.apply(in,out,4096,s,1);
    for (int i=1024;i<8192;++i) assert(in[i]==out[i]);
    std::cout<<"PASS: ten bands, five effects, bypass, cleared tails, limiter and sleep fade\n";
}
