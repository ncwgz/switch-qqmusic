#pragma once
#include "play_queue.hpp"
#include "effects.hpp"
#include "util.hpp"
#include <cstdio>

namespace qqm {

struct SleepTimer {
    double deadline = 0;
    bool end = false, fade = true;
    void set(double now, int minutes) {
        end = minutes < 0;
        deadline = minutes > 0 ? now+60*minutes : 0;
    }
    bool expired(double now) const { return deadline > 0 && now >= deadline; }
    float gain(double now, double remaining) const {
        if (!fade || (!deadline && (!end || remaining < 0))) return 1;
        return std::clamp((deadline ? deadline-now : remaining)/10., 0., 1.);
    }
};

struct Listening {
    std::vector<Song> recent;
    int64_t resume = 0;
    int volume = 75, quality = 2, capacity = 0;
    SoundSettings sound;
    bool offline = false, seamless = true, crossfade = false, normalize = false, fade = true;

    void remember(const Song &s) {
        recent.erase(std::remove_if(recent.begin(),recent.end(),
                     [&](auto &old){ return old.mid == s.mid; }),recent.end());
        recent.insert(recent.begin(),s);
        if (recent.size() > 100) recent.resize(100);
    }

    static std::string encode(const Song &s) {
        return jarr({jstr(s.mid),jstr(s.media_mid),jstr(s.name),jstr(s.singer),jstr(s.album),
                     jstr(s.album_mid),jint(s.duration_ms),jint(s.id),jint(s.type),jint(s.has_lossless)});
    }
    bool write(const std::string &path, const PlayQueue &queue) const {
        const auto tmp = path+".tmp";
        FILE *f = fopen(tmp.c_str(),"wb");
        if (!f) return false;
        auto line = [&](const std::string &s) { return fprintf(f,"%s\n",s.c_str()) > 0; };
        std::vector<std::string> header = {jint(1),jint(queue.size()),jint(queue.position()),jint((int)queue.mode()),
                   jint(queue.fromForYou()),jint(resume),jint(offline),jint(volume),jint(quality),
                   jint(0),jint(capacity),jint(seamless),jint(crossfade),jint(normalize),jint(fade),
                   jint(recent.size()),jint(sound.enabled)};
        // Keep legacy preset slot 9 neutral and append manual controls.
        for (int v : sound.level) header.push_back(jint(v));
        for (int v : sound.db) header.push_back(jint(v));
        bool ok = line(jarr(header));
        for (size_t i=0; ok && i<queue.size(); ++i) ok = line(encode(queue.at(i)));
        for (auto &s : recent) ok = ok && line(encode(s));
        if (fclose(f) || !ok) return false;
        if (!rename(tmp.c_str(),path.c_str())) return true;
        // Some SD filesystems cannot rename over an existing file.
        const auto bak = path+".bak";
        std::remove(bak.c_str());
        if (rename(path.c_str(),bak.c_str())) return false;
        if (!rename(tmp.c_str(),path.c_str())) { std::remove(bak.c_str()); return true; }
        rename(bak.c_str(),path.c_str());
        return false;
    }
    bool read(const std::string &path, PlayQueue &queue) {
        FILE *f = fopen(path.c_str(),"rb");
        if (!f) f = fopen((path+".bak").c_str(),"rb");
        if (!f) return false;
        char buf[8192];
        std::string header = fgets(buf,sizeof(buf),f) ? buf : "";
        JsonView j(header);
        size_t count = j.num("1",-1), history = j.num("15",-1);
        bool ok = j.num("0") == 1 && count <= 100000 && history <= 100;
        std::vector<Song> songs, saved;
        for (size_t i=0; ok && i<count+history; ++i) {
            if (!fgets(buf,sizeof(buf),f)) { ok = false; break; }
            std::string line(buf);
            JsonView row(line);
            Song s;
            s.mid = row.str("0");
            if (s.mid.empty() || s.mid.find_first_of("/\\:") != std::string::npos ||
                row.num("9",-1)<0) { ok = false; break; }
            s.media_mid = row.str("1");
            s.name = row.str("2");
            s.singer = row.str("3");
            s.album = row.str("4");
            s.album_mid = row.str("5");
            s.duration_ms = row.num("6");
            s.id = row.num("7");
            s.type = row.num("8");
            s.has_lossless = row.num("9");
            (i<count ? songs : saved).push_back(std::move(s));
        }
        fclose(f);
        if (!ok) return false;
        queue.restore(std::move(songs),j.num("2"),PlayMode(std::clamp<int>(j.num("3"),0,3)),j.num("4"));
        recent = std::move(saved);
        resume = std::clamp<int64_t>(j.num("5"),0,86400000);
        offline = j.num("6");
        volume = std::clamp<int>(j.num("7"),0,100);
        quality = std::clamp<int>(j.num("8"),0,2);
        sound.enabled = j.num("16") == 1;
        int index = 17;
        for (auto &v : sound.level) v = std::clamp<int64_t>(j.num(jint(index++)),0,10);
        for (auto &v : sound.db) v = std::clamp<int64_t>(j.num(jint(index++)),-12,12);
        capacity = std::clamp<int>(j.num("10"),0,4);
        seamless = j.num("11");
        crossfade = j.num("12");
        normalize = j.num("13");
        fade = j.num("14");
        return true;
    }
};
}
