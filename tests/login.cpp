// Run with python3 tests/login.py. Every transfer goes to a local HTTPS fixture.
#include "api.hpp"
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
            assert(api.myPlaylists(playlists, error) && playlists.size() == 1);
            assert(api.playlistSongs("test_playlist", songs, error) && songs.empty());
            assert(!api.dailyRecommend(songs, error));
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
