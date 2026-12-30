#include "player.hpp"

#include "cache.hpp"
#include "effects.hpp"
#include "stream.hpp"
#include "playback_trace.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <unistd.h>

#include <sys/stat.h>

#include "util.hpp"

namespace qqm {

namespace {

bool fileExists(const std::string &p) {
    struct stat st {};
    return stat(p.c_str(), &st) == 0 && st.st_size > 0;
}

bool readWholeFile(const std::string &path, std::vector<unsigned char> &out) {
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size > 0) {
        out.resize((size_t)size);
        size_t got = fread(out.data(), 1, out.size(), f);
        out.resize(got);
    }
    fclose(f);
    return !out.empty();
}

} // namespace

Player::Player() = default;

Player::~Player() {
    stopThread();
    cancelPrepared();
    joinLoader();
    audio_.shutdown();
}

bool Player::init(HttpClient *http) {
    http_ = http;
    mkdir("sdmc:/switch/qqmusic", 0777);
    mkdir(kCacheAudioDir, 0777);
    return audio_.init();
}

void Player::shutdown() {
    stopThread();
    cancelPrepared();
    joinLoader();
    audio_.shutdown();
}

std::string Player::error() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return error_;
}

std::string Player::lastErrorText() const { return error(); }

double Player::position() const { return (double)pos_ms_.load() / 1000.0; }
double Player::duration() const { return (double)dur_ms_.load() / 1000.0; }

Song Player::currentSong() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return song_;
}

bool Player::currentIsCached() const { return current_cached_; }

bool Player::takeCacheEvent(std::string &path, std::string &ext) {
    if (!cache_event_.exchange(false)) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    path = cached_path_;
    ext = cached_ext_;
    return !path.empty();
}

void Player::playUrl(const SongUrl &source, const Song &song) {
    cancelPrepared();
    const auto &url = source.url;
    if (url.empty()) {
        std::lock_guard<std::mutex> lock(mutex_);
        error_ = "播放地址为空";
        state_ = PlayState::Error;
        return;
    }
    // 已缓存就直接播本地文件，连请求都省了
    std::string cached, cext;
    if (!song.mid.empty() && cacheFindAudio(song.mid, cached, cext)) {
        logf("[player] 命中缓存 %s", cached.c_str());
        playFile(cached, song);
        return;
    }
    startThread(url, false, song, source.alternate);
}

void Player::fail(const std::string &msg) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (error_.empty()) error_ = msg;
    state_ = PlayState::Error;
    verbosef("player failure");
    logf("[player] 失败：%s", msg.c_str());
}

void Player::playFile(const std::string &path, const Song &song) {
    cancelPrepared();
    startThread(path, true, song);
}

void Player::stop() {
    cancelPrepared();
    stopThread();
    audio_.shutdown();
    audio_.init();
    finished_ = false;
    state_ = PlayState::Idle;
    pos_ms_ = 0;
    dur_ms_ = 0;
}

void Player::stopThread() {
    cancel_ = true;
    paused_ = false;
    if (thread_running_) {
        threadWaitForExit(&thread_);
        threadClose(&thread_);
        thread_running_ = false;
    }
    buffered_ = 0;
    cancel_ = false;
}

void Player::startThread(const std::string &url, bool is_file, const Song &song,
                         const std::string &alternate) {
    stopThread();

    {
        std::lock_guard<std::mutex> lock(mutex_);
        info_ = {};
        song_ = song;
        error_.clear();
        current_url_ = url;
    }
    current_cached_ = is_file;
    pos_ms_ = 0;
    dur_ms_ = song.duration_ms;
    src_rate_ = 44100;
    paused_ = false;
    finished_ = false;
    seek_request_ = resume_ > 0 ? resume_ : -1;
    resume_ = 0;
    state_ = PlayState::Loading;

    auto *job = new ThreadJob{this, url, is_file, song, alternate};

    // cpuid 给 -2：不绑定核心，由内核自行调度。
    // 之前写死 core 3 会撞上系统保留核，threadCreate 直接失败。
    Result trc = threadCreate(&thread_, &Player::threadEntry, job, nullptr,
                              512 * 1024, 0x2C, -2);
    if (R_SUCCEEDED(trc)) trc = threadStart(&thread_);
    if (R_FAILED(trc)) {
        active_.reset();
        logf("[player] thread create/start failed 0x%08x", (unsigned)trc);
        delete job;
        std::lock_guard<std::mutex> lock(mutex_);
        error_ = "播放线程启动失败";
        state_ = PlayState::Error;
        return;
    }
    thread_running_ = true;
}

void Player::togglePause() {
    PlayState s = state_.load();
    if (s == PlayState::Playing) {
        paused_ = true;
        state_ = PlayState::Paused;
    } else if (s == PlayState::Paused) {
        paused_ = false;
        state_ = PlayState::Playing;
    }
}

void Player::seek(double seconds) {
    if (seconds < 0) seconds = 0;
    seek_request_ = (int64_t)(seconds * 1000.0);
}

void Player::seekRatio(double ratio) {
    if (ratio < 0.0) ratio = 0.0;
    if (ratio > 1.0) ratio = 1.0;
    double d = duration();
    if (d <= 0.0) return;
    seek(d * ratio);
}

void Player::adjustVolume(float delta) {
    audio_.setVolume(audio_.volume() + delta);
}

// ---------------------------------------------------------------------------
// 播放线程主体
// ---------------------------------------------------------------------------

void Player::threadEntry(void *arg) {
    auto *job = static_cast<ThreadJob *>(arg);
    auto &p = *job->self;
    if (p.active_) {
        auto *dec = p.active_->dec.get();
        p.decodeAndPlay(dec, job->song, p.active_->kind, nullptr);
        if (!p.active_->cached) p.storeFile(dec->bytes(), job->song, p.active_->kind);
        p.active_.reset();
    } else p.threadMain(job->url, job->is_file, job->song, job->alternate);
    // Publish completion after the stream cache has been finalized.
    if (job->self->state() == PlayState::Finished) job->self->finished_ = true;
    delete job;
}

void Player::threadMain(std::string url, bool is_file, Song song, const std::string &alternate) {
    verbosef("player source=%s", is_file ? "cache" : "network");
    logf("[player] start %s", is_file ? "file" : "url");

    if (is_file) {
        std::vector<unsigned char> bytes;
        if (!readWholeFile(url, bytes)) {
            fail("缓存文件打不开");
            return;
        }
        logf("[player] 本地 %zu 字节", bytes.size());
        runBytes(std::move(bytes), song);
        return;
    }

    // ---- 1) 优先边下边播 ----
    std::string part;
    if (!song.mid.empty()) part = cacheAudioPath(song.mid,"part");

    bool fell_back = false;
    {
        StreamSource src(&buffered_);
        if (src.start(&audio_http_, url, "https://y.qq.com/", part, &cancel_)) {
            bool ready = src.waitForBytes(16 * 1024, 10000);
            if (ready) {
                std::vector<unsigned char> head(128*1024);
                head.resize(src.peek(head.data(),head.size()));
                std::string kind = Decoder::sniff(head);
                if (kind.empty() && head.size() >= 10 && !memcmp(head.data(),"ID3",3)) {
                    src.waitForBytes(128*1024,6000);
                    head.resize(128*1024);
                    head.resize(src.peek(head.data(),head.size()));
                    kind = Decoder::sniff(head);
                }
                logf("[player] 流式探测 %s（已收 %zu / %zu 字节）", kind.c_str(), src.received(),
                     src.totalSize());

                if (kind == "flac") {
                    src.waitForBytes(384 * 1024, 6000);   // 先攒到 STREAMINFO 之后若干帧
                } else if (kind == "mp3") {
                    src.waitForBytes(160 * 1024, 6000);
                }

                if (!kind.empty()) {
                    Decoder *dec = createStreamDecoder(kind, &src);
                    if (dec && dec->openStream(&src)) {
                        current_cached_ = false;
                        logf("[player] 流式起播 %s", kind.c_str());
                        decodeAndPlay(dec, song, kind, &src);
                        dec->close();
                        delete dec;

                        // 下载完成 → 落盘成正式缓存
                        if (src.completed() && !part.empty() && !song.mid.empty()) {
                            std::string ext = kind;
                            std::string path = cacheAudioPath(song.mid, ext);
                            if (!fileExists(path) && fileBytes(part.c_str()) == (int64_t)src.received() &&
                                rename(part.c_str(), path.c_str()) == 0) {
                                logf("[player] 边下边播已存档 %s (%zu 字节)", path.c_str(),
                                     src.received());
                                std::lock_guard<std::mutex> lock(mutex_);
                                cached_path_ = path;
                                cached_ext_ = ext;
                                cache_event_ = true;
                            } else {
                                unlink(part.c_str());
                            }
                        } else if (!part.empty() && !src.completed()) {
                            unlink(part.c_str());
                        }
                        return;
                    }
                    if (dec) {
                        logf("[player] 流式解码失败：%s，回退整曲下载", dec->error().c_str());
                        delete dec;
                    }
                }
            } else if (!src.failed()) {
                logf("[player] 流式缓冲超时（%zu 字节），回退整曲下载", src.received());
            }
            src.cancel();
            if (!part.empty()) unlink(part.c_str());
            fell_back = true;
        }
    }
    if (cancel_.load()) return;

    buffered_ = 0;
    // ---- 2) 回退：整曲下载后解码（老路径，保证不比以前差）----
    // The streaming worker has joined, so the curl handle is idle here.
    if (fell_back && audio_http_.lastStatus() == 404) {
        if (alternate.empty()) {
            fail("播放地址不存在 (HTTP 404)");
            return;
        }
        url = alternate;
        verbosef("player primary_http=404 retry=alternate");
    }
    if (fell_back) logf("[player] 使用整曲下载模式");
    std::vector<unsigned char> bytes;
    if (!audio_http_.download(url, bytes, "https://y.qq.com/", &cancel_)) {
        if (cancel_.load()) return;
        const auto status = audio_http_.lastStatus();
        fail(status >= 400 ? "下载失败 (HTTP " + std::to_string(status) + ")" : "下载失败，请检查网络");
        return;
    }
    logf("[player] 下载完成 %zu 字节", bytes.size());

    runBytes(std::move(bytes), song);
}

void Player::runBytes(std::vector<unsigned char> bytes, const Song &song) {
    if (bytes.empty()) {
        fail("音频为空");
        return;
    }
    std::string kind = Decoder::sniff(bytes);
    Decoder *dec = createStreamDecoder(kind, nullptr);
    if (!dec) { fail("无法识别的音频格式"); return; }
    if (!dec->open(std::move(bytes))) {
        std::string e = dec->error();
        delete dec;
        fail(e);
        return;
    }
    if (!current_cached_) storeFile(dec->bytes(), song, kind);
    decodeAndPlay(dec, song, kind, nullptr);
    dec->close();
    delete dec;
}

void Player::storeFile(const std::vector<unsigned char> &bytes, const Song &song,
                       const std::string &kind) {
    if (song.mid.empty() || bytes.empty() || kind.empty()) return;
    auto path = cacheAudioPath(song.mid,kind), tmp = path+".part";
    if (path.empty() || fileExists(path)) return;
    FILE *f = fopen(tmp.c_str(),"wb");
    if (!f) return;
    size_t n = fwrite(bytes.data(),1,bytes.size(),f);
    if (fclose(f) || n != bytes.size() || rename(tmp.c_str(),path.c_str())) {
        unlink(tmp.c_str());
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    cached_path_ = path;
    cached_ext_ = kind;
    cache_event_ = true;
}

AudioInfo Player::info() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return info_;
}

void Player::cancelPrepared() {
    abort_load_ = true;
    candidate_.clear();
    std::lock_guard<std::mutex> lock(mutex_);
    ready_.reset();
}

void Player::joinLoader() {
    if (!loading_) return;
    threadWaitForExit(&loader_);
    threadClose(&loader_);
    loading_ = false;
    pending_.reset();
}

void Player::prepare(const Song &song, bool offline) {
    if (candidate_ == song.mid || song.mid.empty()) return;
    if (loading_ && !loaded_) return;
    joinLoader();
    cancelPrepared();
    candidate_ = song.mid;
    loaded_ = abort_load_ = false;
    pending_.reset(new Prepared);
    pending_->song = song;
    pending_->quality = quality();
    pending_->offline = offline;
    Result rc = threadCreate(&loader_, loaderEntry, this, nullptr, 512*1024, 0x30, -2);
    if (R_FAILED(rc)) return;
    if (R_FAILED(threadStart(&loader_))) { threadClose(&loader_); return; }
    loading_ = true;
}

void Player::loaderEntry(void *arg) {
    auto *self = static_cast<Player *>(arg);
    const double begin = traceTime();
    playbackTrace("preload start limit_MiB=12");
    self->loadNext();
    if (begin) playbackTrace("preload end ms=%.0f cancelled=%d",(nowSeconds()-begin)*1000,int(self->abort_load_.load()));
    self->loaded_ = true;
}

void Player::loadNext() {
    auto &p = *pending_;
    std::vector<unsigned char> bytes;
    constexpr size_t limit = 12*1024*1024;
    std::string path, ext;
    p.cached = cacheFindAudio(p.song.mid,path,ext);
    if (p.cached) {
        if (fileBytes(path.c_str()) > (int64_t)limit || !readWholeFile(path,bytes)) return;
    } else {
        if (p.offline || abort_load_) return;
        HttpClient auth, cdn;
        QQMusicApi api(auth);
        api.loadSession("sdmc:/switch/qqmusic/cookies.txt");
        if (abort_load_) return;
        auto url = api.songUrl(p.song,p.quality);
        if (!url.ok() || abort_load_) return;
        auto sink = [](const char *ptr, size_t len, void *arg) -> size_t {
            auto &data = *static_cast<std::vector<unsigned char> *>(arg);
            if (data.size()+len > limit) {
                playbackTrace("preload limit reached bytes=%zu",data.size());
                return 0;
            }
            data.insert(data.end(),ptr,ptr+len);
            return len;
        };
        if (!cdn.downloadStream(url.url,sink,&bytes,&abort_load_,"https://y.qq.com/")) return;
    }
    if (abort_load_) return;
    p.kind = Decoder::sniff(bytes);
    p.gain = trackGain(bytes.data(),bytes.size());
    p.dec.reset(createStreamDecoder(p.kind,nullptr));
    if (!p.dec || !p.dec->open(std::move(bytes))) return;
    p.resampler.configure(p.dec->sourceRate(),48000,2);
    std::vector<int16_t> pcm(2048), out(2*8192);
    // Decode enough for the overlap and at least one more output buffer.
    while (!abort_load_ && p.head.size() < (48000*2+1024)*2) {
        auto n = p.dec->read(pcm.data(),1024);
        if (!n) break;
        size_t produced = p.resampler.process(pcm.data(),n,out.data(),8192);
        p.head.insert(p.head.end(),out.begin(),out.begin()+produced*2);
    }
    if (p.head.empty()) return;
    playbackTrace("preload decoded frames=%zu cached=%d",p.head.size()/2,int(p.cached));
    std::lock_guard<std::mutex> lock(mutex_);
    if (!abort_load_) ready_ = std::move(pending_);
}

bool Player::playPrepared(const Song &song) {
    if (candidate_ != song.mid || state() != PlayState::Finished) return false;
    stopThread();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!ready_ || ready_->song.mid != song.mid) return false;
        active_ = std::move(ready_);
    }
    candidate_.clear();
    startThread("",active_->cached,song);
    return true;
}

void Player::decodeAndPlay(Decoder *dec, const Song &song, const std::string &kind, StreamSource *src) {
    if (!audio_.ready()) { fail("音频设备未就绪"); return; }
    if (!src) buffered_ = 1000;  // Local, fully downloaded or prepared track.
    src_rate_ = dec->sourceRate();
    dur_ms_ = dec->durationMs() > 0 ? dec->durationMs() : song.duration_ms;
    AudioInfo info{kind,dec->sourceRate(),dec->sourceChannels(),dec->bits(),dec->bitrate()/1000};
    info.cached = current_cached_;
    if (src) {
        std::vector<unsigned char> tags(128*1024);
        auto n = src->peek(tags.data(),tags.size());
        info.gain = trackGain(tags.data(),n);
    } else info.gain = trackGain(dec->bytes().data(),dec->bytes().size());
    auto publish = [&] {
        info.bytes = src ? (src->completed() ? src->received() : 0) : dec->bytes().size();
        if (info.bytes && dur_ms_ > 0) info.kbps = int(info.bytes*8/dur_ms_);
        std::lock_guard<std::mutex> lock(mutex_);
        info_ = info;
    };
    publish();

    Resampler resampler;
    resampler.configure(dec->sourceRate(),48000,2);
    if (active_) resampler = std::move(active_->resampler);
    std::vector<int16_t> pcm(2048), out(8192*2);
    std::vector<float> mix(out.size());
    Effects effects;
    bool started = false;
    PlaybackTrace probe{src};
    playbackTrace("decode start codec=%s duration_ms=%lld rate=%d cached=%d prepared=%d received_B=%zu",
                  kind.c_str(),(long long)dur_ms_.load(),dec->sourceRate(),int(info.cached),
                  int(active_!=nullptr),src ? src->received() : 0);
    int64_t frames = active_ ? active_->used : 0;
    while (!cancel_) {
        if (paused_) {
            if (probe.previous) playbackTrace("audio pause pos_ms=%lld",(long long)(frames/48));
            probe.reset();
            svcSleepThread(10000000ULL);
            continue;
        }
        if (src && !info.bytes && src->completed()) publish();
        int64_t seek = seek_request_.exchange(-1);
        if (seek >= 0 && dec->seekMs(seek)) {
            if (active_) active_->head.clear();
            resampler.reset();
            effects = {};
            probe.reset();
            playbackTrace("audio seek pos_ms=%lld",(long long)seek);
            frames = seek*48;
            pos_ms_ = seek;
        }
        const double start = traceTime();
        if (!start && probe.previous) probe.reset();
        size_t produced = 0;
        if (active_ && active_->used < active_->head.size()/2) {
            produced = std::min<size_t>(1024,active_->head.size()/2-active_->used);
            std::copy_n(active_->head.data()+active_->used*2,produced*2,out.data());
            active_->used += produced;
        } else {
            size_t got = dec->read(pcm.data(),1024);
            if (!got) {
                if (src && !src->completed() && !cancel_) fail("缓冲中断，请检查网络");
                break;
            }
            produced = resampler.process(pcm.data(),got,out.data(),8192);
        }
        const double decoded = start ? nowSeconds() : 0;
        float gain = normalize ? info.gain : 1.f;
        SoundSettings sound;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            sound = sound_;
        }
        for (size_t i=0;i<produced*2;++i) mix[i] = out[i]*gain;
        if (crossfade && dur_ms_ > 0 && frames+(int64_t)produced > dur_ms_*48-96000) {
            std::lock_guard<std::mutex> lock(mutex_);
            if (ready_ && ready_->head.size()/2 > 96000) {
                auto &p = *ready_;
                float nextGain = normalize ? p.gain : 1.f;
                for (size_t i=0; i<produced && p.used<96000; ++i) {
                    if (frames+(int64_t)i < dur_ms_*48-96000) continue;
                    float t = p.used/96000.f;
                    for (int c=0;c<2;++c) {
                        auto &v = mix[i*2+c];
                        v = v*(1-t)+p.head[p.used*2+c]*nextGain*t;
                    }
                    ++p.used;
                }
            }
        }
        const double mixed = start ? nowSeconds() : 0;
        effects.apply(mix.data(),out.data(),produced,sound,sleepGain.load());
        if (start) {
            probe.decode = std::max(probe.decode,decoded-start);
            probe.mix = std::max(probe.mix,mixed-decoded);
            probe.dsp = std::max(probe.dsp,nowSeconds()-mixed);
        }
        for (size_t offset=0; offset<produced && !cancel_;) {
            size_t chunk = std::min<size_t>(1024,produced-offset);
            const double before = start ? nowSeconds() : 0;
            bool ready = audio_.waitForBuffer(60);
            const double waited = start ? nowSeconds() : 0;
            if (start) probe.wait = std::max(probe.wait,waited-before);
            if (!ready) {
                if (start && ++probe.retries==1)
                    playbackTrace("audio wait_retry pos_ms=%lld ms=%.2f",(long long)(frames/48),(waited-before)*1000);
                continue;
            }
            if (!audio_.submit(out.data()+offset*2,chunk)) { fail("音频输出失败"); return; }
            offset += chunk;
            frames += chunk;
            pos_ms_ = frames/48;
            if (start) {
                const double sent = nowSeconds();
                probe.submit = std::max(probe.submit,sent-waited);
                probe.output(sent,frames/48,audio_.queuedBuffers(),sound.enabled);
            }
            if (!started) {
                started = true;
                state_ = PlayState::Playing;
                verbosef("player first_buffer_submitted=1");
            }
        }
    }
    playbackTrace("decode end pos_ms=%lld cancelled=%d",(long long)(frames/48),int(cancel_.load()));
    bool chain;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        chain = ready_ && (seamless || crossfade);
    }
    for (int i=0; !chain && i<100 && !cancel_ && audio_.queuedBuffers()>0; ++i)
        audio_.waitForRelease(50);
    if (!cancel_ && state_ != PlayState::Error) {
        if (!started) { fail("没有可播放的音频"); return; }
        pos_ms_ = dur_ms_.load();
        state_ = PlayState::Finished;
        logf("[player] finished");
    }
}

} // namespace qqm
