// Run with python3 tests/login.py. Every transfer goes to a local HTTPS fixture.
#include "api.hpp"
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
        assert(api.loggedIn() && api.musicid() == 1234);
        assert(http.cookie("p_skey").empty() && http.cookie("qrsig").empty());
        api.saveSession("saved.txt");
        api.logout();
        assert(!api.loggedIn() && http.cookies().empty());
        api.loadSession("saved.txt");
        assert(api.loggedIn() && api.musicid() == 1234);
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
