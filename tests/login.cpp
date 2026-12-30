// Run with python3 tests/login.py. Every transfer goes to a local HTTPS fixture.
#include "api.hpp"
#include "player.hpp"
#include "util.hpp"
#include <cassert>
#include <cstdlib>
#include <curl/curl.h>
#include <iostream>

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
    assert(qqm::setVerboseLog(true));
    qqm::verbosef("old_capture");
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
                for (int tick = 0; tick < 500 && !player.hasError() &&
                        player.state() != qqm::PlayState::Finished; ++tick) svcSleepThread(5000000);
                assert(player.state() == (success ? qqm::PlayState::Finished : qqm::PlayState::Error));
                if (!success) assert(player.error().find("404") != std::string::npos);
            };
            play("fallback", playback, true);
            play("fallback", playback, true);
            assert(player.currentIsCached());
            playback.alternate.clear();
            play("missing", playback, false);
            playback.url = "https://backup.invalid/file?private=test_link";
            play("primary", playback, true);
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
