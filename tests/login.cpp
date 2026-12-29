// g++ -std=c++17 -Isrc tests/login.cpp src/api.cpp src/util.cpp -o /tmp/qqm-login-test
// Synthetic callbacks only. No network access or account needed.
#include "api.hpp"
#include <cassert>
#include <iostream>

namespace qqm {
static std::string reply;
static int polls;
HttpClient::HttpClient() = default;
HttpClient::~HttpClient() = default;
void HttpClient::loadCookies(const std::string &) { setCookie("qm_keyst", "partial"); }
bool HttpClient::saveCookies(const std::string &) const { return true; }
std::string HttpClient::cookie(const std::string &name) const {
    auto it = cookies_.find(name);
    return it == cookies_.end() ? "" : it->second;
}
void HttpClient::setCookie(const std::string &name, const std::string &v) { cookies_[name] = v; }
HttpResult HttpClient::get(const std::string &, const std::string &) {
    ++polls;
    return {200, reply, "", ""};
}
HttpResult HttpClient::getNoRedirect(const std::string &url, const std::string &) {
    assert(url.find("uin=1234&") != std::string::npos);
    assert(url.find("ptsigx=test_sig&") != std::string::npos);
    setCookie("p_skey", "fake_session");
    return {302, "", "", ""};
}
HttpResult HttpClient::postFormNoRedirect(const std::string &, const std::string &, const std::string &) {
    return {302, "", "", "https://example.invalid/callback?code=fake_code&state=state"};
}
HttpResult HttpClient::postJson(const std::string &, const std::string &data, const std::string &) {
    assert(data.find("fake_code") != std::string::npos);
    return {200, R"({"req":{"code":0,"data":{"musicid":1234,"musickey":"fake_key"}}})", "", ""};
}
}

int main() {
    using namespace qqm;
    HttpClient http;
    QQMusicApi api(http);
    std::string err;
    api.loadSession("");
    assert(!api.loggedIn());
    reply = "ptuiCB('66','0','','0','二维码未失效。', '')";
    assert(api.qrCheck("fake", &err) == 0 && err.empty() && polls == 1);
    reply = R"( ptuiCB("67", "0", "", "0", "scanned", ""))";
    assert(api.qrCheck("fake", &err) == 1 && err.empty() && polls == 2);
    reply = "ptuiCB('65','0','','0','expired','')";
    assert(api.qrCheck("fake", &err) == 3 && err.empty() && polls == 3);
    reply = "ptuiCB('0','0','https://example.invalid/?x=1&uin=1234&ptsigx=test_sig','0','ok','')";
    assert(api.qrCheck("fake", &err) == 2 && err.empty() && polls == 4);
    assert(api.loggedIn() && api.musicid() == 1234);
    api.logout();
    assert(!api.loggedIn() && http.cookies().empty());
    reply = "ptuiCB('0','0','fake_secret";
    assert(api.qrCheck("fake", &err) == 0 && !err.empty() && err.find("fake_secret") == std::string::npos);
    std::cout << "Login tests passed\n";
}
