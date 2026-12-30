// Run the binary inside a fresh temporary directory.
#include "listening.hpp"
#include "effects.hpp"
#include "cache.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>

int main() {
    using namespace qqm;
    PlayQueue q(54);
    Song a,b,c;
    a.mid="A"; b.mid="B"; c.mid="C";
    b.name="音乐 \"Mixed\"\n名前"; b.id=12345678901; b.type=111;
    q.select({a,b},1);
    q.insert(c,true);
    q.insert(a,false);
    assert(q.position()==1 && q.upcoming()->mid=="C");
    q.move(1,3);
    assert(q.current().mid=="B" && q.position()==3);
    q.erase(1);
    assert(q.size()==3 && q.position()==2 && q.current().mid=="B");
    q.cycleMode();
    Listening state, restored;
    state.remember(a);
    state.remember(b);
    state.remember(a);
    state.resume=11399;
    state.volume=64;
    state.quality=1;
    state.sound.enabled=true;
    state.sound.level[4]=7;
    state.sound.db[9]=-11;
    state.crossfade=true;
    assert(state.write("guest",q) && state.write("guest",q));
    PlayQueue copy(55);
    assert(!restored.read("other",copy));
    assert(restored.read("guest",copy));
    assert(restored.volume==64 && restored.resume==11399 && restored.sound.enabled && restored.sound.level[4]==7 && restored.sound.db[9]==-11 &&
           restored.quality==1 && restored.crossfade && restored.recent.size()==2);
    assert(copy.mode()==PlayMode::Shuffle && copy.current().name==b.name && copy.current().id==b.id);
    for (size_t i=0; i<q.size(); ++i) assert(copy.at(i).mid==q.at(i).mid);
    std::ofstream("guest")<<"[1,0,0,0,0,0,0,64,1,3,0,1,0,0,1,0]\n";
    assert(restored.read("guest",copy) && !restored.sound.enabled && !restored.sound.db[9]);
    std::ofstream("guest")<<"[1,100";
    assert(!restored.read("guest",copy));
    std::cout<<"PASS: insert, move, remove, shuffle order, history deduplication, resume, settings and truncated state\n";

    SleepTimer timer;
    timer.set(10,15);
    assert(!timer.expired(909) && timer.expired(910) && timer.gain(905,90)==.5);
    timer.set(10,-1);
    assert(timer.end && !timer.expired(999) && timer.gain(100,2)<.21f);
    timer.set(12,0);
    assert(!timer.end && timer.gain(1234,1)==1);
    std::string tag="REPLAYGAIN_TRACK_GAIN=-6.00 dB";
    auto gain=trackGain((const unsigned char*)tag.data(),tag.size());
    assert(gain>.5f && gain<.51f);
    std::cout<<"PASS: deadline, end-of-track, cancellation, fade and ReplayGain\n";

    std::filesystem::create_directories(kCacheAudioDir);
    CacheIndex cache;
    for (auto name : {"A","B","C","D"}) {
        CacheEntry f;
        f.mid=name; f.ext="m4a"; f.bytes=4; f.ts=name[0];
        std::ofstream(cacheAudioPath(name,f.ext))<<"data";
        cache.add(f);
    }
    std::ofstream(cacheAudioPath("A","part"))<<"data";
    cache.trimTo(12,"A","B");
    assert(cache.has("A") && cache.has("B") && !cache.has("C") && cache.has("D"));
    assert(!fileBytes(cacheAudioPath("C","m4a").c_str()));
    cache.clearAudio();
    assert(cache.totalBytes()==0 && fileBytes(cacheAudioPath("A","part").c_str())==4);
    std::cout<<"PASS: oldest-first cache eviction protects playback, next track and partial downloads\n";
}
