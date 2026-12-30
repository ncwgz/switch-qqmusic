// Run with python3 tests/login.py. Every transfer goes to a local HTTPS fixture.
#include "api.hpp"
#include "player.hpp"
#include "playback_trace.hpp"
#include "util.hpp"
#include <cassert>
#include <cstdlib>
#include <curl/curl.h>
#include <iostream>

// Delay one cache write to exercise diagnostics without changing production timing.
static std::atomic<bool> slowWrite{false};
extern "C" size_t __real_fwrite(const void *, size_t, size_t, FILE *);
extern "C" size_t __wrap_fwrite(const void *data, size_t size, size_t count, FILE *file) {
    if (size == 1 && count >= 1024 && slowWrite.exchange(false)) svcSleepThread(30000000);
    return __real_fwrite(data,size,count,file);
}

extern "C" CURLcode __real_curl_easy_perform(CURL *);
extern "C" CURLcode __wrap_curl_easy_perform(CURL *curl) {
    const std::string route = std::string("::127.0.0.1:") + std::getenv("TEST_PORT");
    auto *routes = curl_slist_append(nullptr, route.c_str());
    assert(routes && curl_easy_setopt(curl, CURLOPT_CONNECT_TO, routes) == CURLE_OK);
    assert(curl_easy_setopt(curl, CURLOPT_PROXY, "") == CURLE_OK);
    auto rc = __real_curl_easy_perform(curl);
    curl_easy_setopt(curl, CURLOPT_CONNECT_TO, nullptr);
    curl_slist_free_all(routes);
    return rc;
}

int main() {
    setbuf(stdout, nullptr);
    assert(!qqm::verboseEnabled());
    qqm::verbosef("disabled_before");
    qqm::playbackTrace("disabled_before_probe");
    assert(qqm::setVerboseLog(true));
    qqm::verbosef("old_capture");
    qqm::playbackTrace("old_capture_probe");
    assert(qqm::setVerboseLog(false));
    assert(qqm::setVerboseLog(true) && qqm::verboseEnabled());
    qqm::HttpClient http;
    qqm::QQMusicApi api(http);
    std::string sig, error;
    std::vector<unsigned char> png;
    std::vector<qqm::Song> radio;
    assert(!api.forYou(radio, error) && error.find("登录") != std::string::npos);
    api.loadSession("partial.txt");
    assert(!api.loggedIn());
    auto start = [&] {
        assert(api.qrCreate(png, sig, &error) && sig == "test_qr" && error.empty());
    };
    start();
    assert(api.qrCheck(sig, &error) == 0 && error.empty());
    assert(api.qrCheck(sig, &error) == 1 && error.empty());
    assert(api.qrCheck(sig, &error) == 3 && error.empty());
    for (int i = 0; i < 2; ++i) {
        start();
        assert(api.qrCheck(sig, &error) == 2 && error.empty());
        assert(api.loggedIn() && api.musicid() == 987654321);
        assert(http.cookie("p_skey").empty() && http.cookie("qrsig").empty());
        if (i == 0) {
            qqm::Song song;
            song.mid = "test_track";
            auto playback = api.songUrl(song, qqm::Quality::Standard);
            assert(playback.ok() && playback.url == "https://example.invalid/file?private=test_link");
            assert(playback.alternate == "https://backup.invalid/file?private=test_link");
            qqm::Player player;
            assert(player.init(&http));
            auto play = [&](const std::string &mid, const qqm::SongUrl &src, bool success) {
                qqm::Song fixture;
                fixture.mid = mid;
                player.playUrl(src, fixture);
                // Match Ui::updateQueue: Finished precedes the stream cache rename.
                bool complete = false;
                for (int tick = 0; tick < 500 && !player.hasError(); ++tick) {
                    if (player.finished()) { complete = true; break; }
                    svcSleepThread(5000000);
                }
                assert(complete == success);
                assert(player.bufferedRatio() == (success ? 1.0 : 0.0));
                assert(player.state() == (success ? qqm::PlayState::Finished : qqm::PlayState::Error));
                if (!success) assert(player.error().find("404") != std::string::npos);
            };
            play("fallback", playback, true);
            play("fallback", playback, true);
            assert(player.currentIsCached());
            playback.alternate.clear();
            play("missing", playback, false);
            playback.url = "https://backup.invalid/file?private=test_link";
            slowWrite = true;
            play("primary", playback, true);
            assert(!slowWrite);
            auto like = qqm::QQMusicApi::parseSong(R"({"songid":77,"songmid":"a","type":5})");
            assert(api.setLiked(like,true,error) && error.empty());
            assert(!api.setLiked(like,false,error) && !error.empty());
            song.mid = "test_aac";
            auto fallback = api.songUrl(song,qqm::Quality::Standard);
            assert(fallback.ok() && fallback.format == "aac");
            play("stream",fallback,true);
            auto info = player.info();
            assert(info.kind == "m4a" && info.rate == 44100 && info.channels == 2 && info.kbps > 0);
            play("stream",fallback,true);
            assert(player.currentIsCached());
            for (auto ext : {"m4a","aac","flac"}) {
                FILE *f = fopen((std::string("fixture.")+ext).c_str(),"rb");
                assert(f);
                fseek(f,0,SEEK_END);
                std::vector<unsigned char> data(ftell(f));
                rewind(f);
                assert(fread(data.data(),1,data.size(),f)==data.size());
                fclose(f);
                assert(qqm::Decoder::sniff(data) == ext);
                std::unique_ptr<qqm::Decoder> d(qqm::createStreamDecoder(ext,nullptr));
                assert(d && d->open(std::move(data)));
                int16_t pcm[2048];
                assert(d->read(pcm,1024)==1024 && d->seekMs(2000) && d->read(pcm,1024)==1024);
                if (std::string(ext)=="flac") assert(d->bits()==16);
            }
            std::cout << "Likes, AAC fallback, streaming, cache, seek and FLAC depth tests passed\n";
            // Two local four-second tracks. Check PCM frame counts and that the
            // output queue is still live at the boundary, not just a flag.
            paceAudio = true;
            auto waitEnd = [&] {
                for (int trial=0; trial<2000; ++trial) {
                    if (player.finished()) return;
                    svcSleepThread(1000000);
                }
                assert(false);
            };
            for (bool blend : {false,true}) {
                player.crossfade = blend;
                submittedFrames = 0;
                song.mid = "stream";
                player.playFile("fixture.flac",song);
                player.prepare(song,true);
                waitEnd();
                assert(queued.size()>0 && player.playPrepared(song));
                waitEnd();
                assert(queued.empty());
                assert(player.bufferedRatio()==1.0);
                size_t expected = (blend ? 6 : 8)*48000;
                assert(submittedFrames+1500>expected && submittedFrames<expected+1500);
            }
            player.crossfade = false;
            player.playFile("fixture.flac",song);
            player.prepare(song,true);
            player.cancelPrepared();
            waitEnd();
            assert(!player.playPrepared(song) && queued.empty());
            player.resumeAt(2000);
            submittedFrames = 0;
            player.playFile("fixture.flac",song);
            waitEnd();
            assert(submittedFrames>95000 && submittedFrames<97000);
            std::cout << "Preload, gapless handoff, two-second overlap, cancellation and resume tests passed\n";
            player.shutdown();
            std::cout << "HTTP 404, alternate, cache and direct stream tests passed\n";
            for (const char *scenario : {"missing", "invalid", "top_error", "item_error", "empty", "http"}) {
                song.mid = std::string("test_") + scenario;
                playback = api.songUrl(song, qqm::Quality::Standard);
                assert(!playback.ok() && !playback.error.empty());
                assert(playback.error.find("VIP") == std::string::npos);
                if (song.mid == "test_top_error") assert(playback.result_code == 2001);
                if (song.mid == "test_item_error") assert(playback.result_code == 104003);
            }
            std::vector<qqm::Song> songs;
            std::vector<qqm::Playlist> playlists;
            assert(api.search("test_private_search", 1, 40, songs, error));
            assert(api.myPlaylists(playlists, error) && playlists.size() == 10);
            assert(playlists[1].dissid == "100" && playlists[1].song_count == 2);
            assert(api.playlistSongs(playlists[0], songs, error) && songs.empty());
            assert(api.playlistSongs(playlists[1], songs, error) && songs.size() == 2);
            assert(songs[0].mid == "test_one" && songs[1].mid == "test_two");
            assert(api.playlistSongs(playlists[2], songs, error) && songs.size() == 2);
            assert(!api.playlistSongs(playlists[3], songs, error) && !error.empty());
            assert(!api.playlistSongs(playlists[4], songs, error) && error.find("40000") != std::string::npos);
            assert(!api.playlistSongs(playlists[5], songs, error) && !error.empty());
            assert(!api.playlistSongs(playlists[6], songs, error) && !error.empty());
            assert(api.recommendedPlaylists(playlists, error) && playlists.size() == 1);
            assert(playlists[0].dissid == "12345678901" && playlists[0].song_count == 1);
            assert(playlists[0].creator == "test_creator" && playlists[0].cover == "https://example.invalid/p");
            assert(api.playlistSongs(playlists[0], songs, error) && songs.size() == 1);
            assert(songs[0].name == "test_title" && songs[0].mid == "test_song");
            std::cout << "Playlist detail, pagination, directory retry, errors and recommended playlist tests passed\n";
            assert(!api.dailyRecommend(songs, error) && error.find("40000") != std::string::npos);
            assert(api.dailyRecommend(songs, error) && songs.size() == 1);
            assert(songs[0].media_mid == "test_media");
            assert(api.songUrl(songs[0], qqm::Quality::High).ok());
            assert(api.dailyRecommend(songs, error, &playlists) && songs.empty());
            assert(playlists.size() == 1 && playlists[0].dissid == "501");
            assert(api.forYou(radio, error) && radio.size() == 2 && error.empty());
            assert(radio[0].mid == "test_first" && radio[0].media_mid == "test_file");
            assert(radio[0].singer == "test_artist" && radio[0].duration_ms == 210000);
            assert(radio[1].mid == "test_second" && radio[1].name == "test_title");
            for (const auto *reason : {"40000", "2001", "900", "暂时没有", "未返回", "无法解析", "503"}) {
                assert(!api.forYou(radio, error) && radio.empty());
                assert(error.find(reason) != std::string::npos);
                assert(error.find("test_") == std::string::npos);
            }
            std::cout << "For You login, metadata, duplicates, empty, malformed and error tests passed\n";
            qqm::PlaybackTrace probe{nullptr};
            probe.output(1.,100,4,true);
            probe.output(1.125,121,4,true);
            assert(qqm::setVerboseLog(false) && !qqm::verboseEnabled());
            qqm::verbosef("disabled_after");
        }
        api.saveSession("saved.txt");
        api.logout();
        assert(!api.loggedIn() && http.cookies().empty());
        api.loadSession("saved.txt");
        assert(api.loggedIn() && api.musicid() == 987654321);
        api.logout();
    }
    for (int i = 0; i < 4; ++i) {
        start();
        assert(api.qrCheck(sig, &error) == 4 && !error.empty() && !api.loggedIn());
        assert(error.find("test_") == std::string::npos);
        assert(api.qrCheck(sig, &error) == 3);  // spent QR cannot be replayed
    }
    start();
    assert(api.qrCheck(sig, &error) == 0 && !error.empty());
    assert(error.find("test_") == std::string::npos);
    std::cout << "Login tests passed\n";
}
