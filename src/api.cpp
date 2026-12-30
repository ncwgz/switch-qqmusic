#include "api.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#ifdef __SWITCH__
#include <switch.h>
#else
#include <random>
#endif
#include <cstring>

#include "util.hpp"

namespace qqm {

namespace {

const char *kReferer = "https://y.qq.com/";
const char *kUaStyle = "ct=19&cv=1859";

// 从 "xxx=yyy" 形式的 url 中取参数
std::string queryParam(const std::string &url, const std::string &key) {
    size_t pos = 0;
    while (pos < url.size()) {
        size_t end = url.find('#', pos);
        if (end == std::string::npos) end = url.size();
        std::string seg = url.substr(pos, end - pos);
        size_t q = seg.find('?');
        if (q == std::string::npos) {
            pos = end + 1;
            continue;
        }
        for (auto &pair : split(seg.substr(q + 1), '&')) {
            size_t eq = pair.find('=');
            if (eq == std::string::npos) continue;
            if (pair.substr(0, eq) == key) return pair.substr(eq + 1);
        }
        pos = end + 1;
    }
    return "";
}

// Log known status fields only. Neither arbitrary server messages nor JSON
// fragments belong in the shareable log, even when the server returns HTML.
std::string statusField(const JsonView &json, const std::string &path) {
    std::string value;
    if (!json.get(path, value)) return "missing";
    if (value == "null") return "null";
    const size_t first = !value.empty() && value[0] == '-' ? 1 : 0;
    if (value.size() <= first || value.size() - first > 8 ||
        value.find_first_not_of("0123456789", first) != std::string::npos) return "invalid";
    return value;
}

void traceReply(const char *operation, const HttpResult &r, const char *key, bool signedIn) {
    if (!verboseEnabled()) return;
    const auto start = r.body.find_first_not_of(" \r\n\t");
    const char *shape = start == std::string::npos ? "empty" :
                        r.body[start] == '{' ? "object" : r.body[start] == '[' ? "array" :
                        r.body[start] == '<' ? "markup" : "other";
    const JsonView json(r.body);
    verbosef("%s http=%ld curl=%d ms=%ld bytes=%zu body=%s signed_in=%d top=%s %s=%s",
             operation, r.status, r.curl_code, r.elapsed_ms, r.body.size(), shape, (int)signedIn,
             statusField(json, "code").c_str(), key, statusField(json, std::string(key) + "/code").c_str());
}

// QQ 音乐的分页接口偶尔把数字当字符串返回
int64_t numOrZero(const JsonView &j, const std::string &path) { return j.num(path, 0); }

std::string joinSinger(const JsonView &song_view) {
    std::vector<std::string> names;
    std::vector<std::string> singers;
    if (song_view.array("singer", singers)) {
        for (auto &s : singers) {
            JsonView sv = JsonView::sub(s);
            std::string n = sv.str("name");
            if (n.empty()) n = sv.str("title");
            if (!n.empty()) names.push_back(n);
        }
    }
    std::string out;
    for (size_t i = 0; i < names.size(); ++i) {
        if (i) out += " / ";
        out += names[i];
    }
    return out;
}

} // namespace

QQMusicApi::QQMusicApi(HttpClient &http) : http_(http) {}

// ---------------------------------------------------------------------------
// 登录：QQ 互联扫码（ptlogin2 经典流程）
// ---------------------------------------------------------------------------

bool QQMusicApi::qrCreate(std::vector<unsigned char> &png, std::string &qrsig,
                          std::string *err) {
    if (err) err->clear();
    png.clear();
    qrsig.clear();
    login_.clearCookies();

    // appid=716027609 是 QQ 互联网页登录用的 appid，ptqrtoken 只需要它
    const std::string url =
        "https://ssl.ptlogin2.qq.com/ptqrshow"
        "?appid=716027609&e=2&l=M&s=3&d=72&v=4&t=0.123456&daid=383&pt_3rd_aid=100497308";

    HttpResult r = login_.get(url, "https://xui.ptlogin2.qq.com/");
    if (!r.success()) verbosef("qr_create http=%ld curl=%d", r.status, r.curl_code);
    if (!r.success()) {
        logf("[api] ptqrshow failed status=%ld err=%s", r.status, r.error.c_str());
        if (err) {
            char buf[128];
            snprintf(buf, sizeof(buf), "获取二维码失败 http=%ld %s", r.status,
                     r.error.c_str());
            *err = buf;
        }
        return false;
    }
    // 图片就是整个 body
    png = std::vector<unsigned char>(r.body.begin(), r.body.end());
    qrsig = login_.browserCookie("qrsig", "ssl.ptlogin2.qq.com", "/ptqrlogin");
    verbosef("qr_create http=%ld curl=%d qr_present=%d", r.status, r.curl_code, (int)!qrsig.empty());
    logf("[api] qr png %zu bytes, qrsig=%s", png.size(), qrsig.empty() ? "(none)" : "ok");
    if (png.empty()) {
        if (err) *err = "二维码图片为空（接口没返回图）";
        return false;
    }
    if (qrsig.empty()) {
        if (err) *err = "没拿到 qrsig cookie（Set-Cookie 被丢？）";
        return false;
    }
    return true;
}

// ptqrtoken = 用 qrsig 跑一遍 QQ 的 hash33
static uint32_t hash33(const std::string &s) {
    uint32_t e = 0;
    for (unsigned char c : s) {
        e += (e << 5) + (uint32_t)c;
    }
    return e & 0x7FFFFFFF;
}

// g_tk = 把 skey 类 cookie 再跑一遍 hash33（同一算法，offset 5381）
uint32_t calcGtk(const std::string &skey) {
    uint32_t hash = 5381;
    for (unsigned char c : skey) {
        hash += (hash << 5) + (uint32_t)c;
    }
    return hash & 0x7FFFFFFF;
}

// Read the three quoted arguments needed for QR status and the confirmation URL.
// Ignore later fields (which may include a display name). Never evaluate JavaScript.
static std::vector<std::string> parseFields(const std::string &body) {
    const std::string prefix = "ptuiCB(";
    size_t pos = body.find_first_not_of(" \r\n\t");
    if (pos == std::string::npos || body.compare(pos, prefix.size(), prefix) != 0) return {};
    pos += prefix.size();
    std::vector<std::string> fields;
    while (fields.size() < 3) {
        pos = body.find_first_not_of(" \r\n\t", pos);
        if (pos == std::string::npos || (body[pos] != '\'' && body[pos] != '"')) return {};
        const char quote = body[pos++];
        std::string value;
        while (pos < body.size() && body[pos] != quote) {
            if (body[pos] == '\\' && ++pos == body.size()) return {};
            value += body[pos++];
        }
        if (pos == body.size()) return {};
        fields.push_back(value);
        pos = body.find_first_not_of(" \r\n\t", pos + 1);
        if (pos == std::string::npos) return {};
        if (fields.size() == 3 && body[pos] == ')') break;
        if (body[pos++] != ',') return {};
    }
    if (fields[0].empty() || fields[0].size() > 6 ||
        fields[0].find_first_not_of("0123456789") != std::string::npos) return {};
    return fields;
}

static std::string loginUuid() {
    unsigned char bytes[16];
#ifdef __SWITCH__
    randomGet(bytes, sizeof(bytes));
#else
    std::random_device rng;
    for (auto &byte : bytes) byte = static_cast<unsigned char>(rng());
#endif
    bytes[6] = (bytes[6] & 0x0f) | 0x40;
    bytes[8] = (bytes[8] & 0x3f) | 0x80;
    static const char digits[] = "0123456789abcdef";
    std::string uuid;
    for (size_t i = 0; i < sizeof(bytes); ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10) uuid += '-';
        uuid += digits[bytes[i] >> 4];
        uuid += digits[bytes[i] & 15];
    }
    return uuid;
}

// 真·登录链路（照 QQ音乐官方登录台的走法）：
//   ptqrlogin -> check_sig(拿 p_skey) -> graph oauth2/authorize(拿 code) -> QQConnectLogin.LoginServer/QQLogin(拿 musickey)
int QQMusicApi::qrCheck(const std::string &qrsig, std::string *err) {
    if (err) err->clear();
    if (qrsig.empty()) return 0;
    if (login_.browserCookie("qrsig", "ssl.ptlogin2.qq.com", "/ptqrlogin") != qrsig) return 3;

    char token[32];
    snprintf(token, sizeof(token), "%u", hash33(qrsig));
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    const auto ts = std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(now).count());

    // 两套参数：完整版（官方登录台用的）与最小版。
    // 某些网络/TLS 指纹下完整版会被判风控，退回最小版往往就通了。
    const std::string base =
        "https://ssl.ptlogin2.qq.com/ptqrlogin"
        "?u1=https%3A%2F%2Fgraph.qq.com%2Foauth2.0%2Flogin_jump"
        "&ptqrtoken=" + std::string(token) +
        "&ptredirect=0&h=1&t=1&g=1&from_ui=1&ptlang=2052"
        "&aid=716027609&daid=383&pt_3rd_aid=100497308";
    const std::string url_full = base + "&action=0-0-" + ts +
                                 "&js_ver=20102616&js_type=1&pt_uistyle=40&has_onekey=1";
    const std::string url_min = base;

    std::vector<std::string> fields;
    auto knownCode = [](const std::string &c) {
        return c == "66" || c == "67" || c == "65" || c == "0";
    };

    for (int attempt = 0; attempt < 2; ++attempt) {
        const std::string &u = attempt == 0 ? url_full : url_min;
        logf("[api] ptqrlogin 第 %d 次（%s参数）", attempt + 1, attempt == 0 ? "完整" : "最小");
        HttpResult r = login_.get(u, "https://xui.ptlogin2.qq.com/");
        if (!r.success()) {
            logf("[api] ptqrlogin http=%ld", r.status);
            if (err) *err = "轮询失败 http=" + std::to_string(r.status) + " " + r.error;
            if (attempt == 0) continue;
            return 0;
        }
        fields = parseFields(r.body);
        if (err) err->clear();
        if (!fields.empty() && knownCode(fields[0])) break;   // 拿到可用状态码
        if (attempt == 0) {
            logf("[api] 完整参数没拿到可用状态码，改用最小参数重试");
            continue;
        }
    }

    if (fields.empty()) {
        if (err) *err = "二维码响应无法解析，请按 Y 刷新";
        return 0;
    }
    const std::string code = fields[0];
    verbosef("qr status=%s", code.c_str());
    logf("[api] ptqrlogin code=%s", code.c_str());
    if (code == "66") return 0;   // 没扫
    if (code == "67") return 1;   // 扫了，等手机点确认
    if (code == "65") return 3;   // 过期
    if (code != "0") {
        if (err) *err = "登录失败 code=" + code;
        return 0;
    }

    // A confirmed QR is single-use. Any subsequent failure requires a new QR.
    auto failed = [&](const std::string &message) {
        login_.clearCookies();
        if (err) *err = message;
        return 4;
    };
    const auto &callback = fields[2];
    if (!startsWith(callback, "https://ssl.ptlogin2.graph.qq.com/check_sig?") ||
        callback.find_first_of("\r\n\t #") != std::string::npos ||
        callback.find(char(0)) != std::string::npos ||
        queryParam(callback, "uin").empty() || queryParam(callback, "ptsigx").empty()) {
        return failed("QQ 登录回调无效");
    }

    // Preserve all of QQ's query fields and their original escaping. Never
    // follow arbitrary Location headers or log the callback URL.
    const std::string jump = "https://graph.qq.com/oauth2.0/login_jump";
    auto isJump = [&](const std::string &location) {
        return location == jump || startsWith(location, jump + "?");
    };
    auto isRedirect = [](long status) {
        return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
    };
    auto keyForGraph = [&]() {
        return login_.browserCookie("p_skey", "graph.qq.com", "/oauth2.0/authorize");
    };
    auto check = login_.getNoRedirect(callback, "https://xui.ptlogin2.qq.com/");
    std::string p_skey = keyForGraph();
    const bool canJump = isRedirect(check.status) && isJump(check.location);
    verbosef("check_sig http=%ld curl=%d jump=%d session=%d", check.status, check.curl_code,
             (int)canJump, (int)!p_skey.empty());
    logf("[api] check_sig http=%ld next=%s p_skey=%s", check.status,
         canJump ? "login_jump" : (check.location.empty() ? "none" : "other"),
         p_skey.empty() ? "-" : "ok");
    if (p_skey.empty() && canJump) {
        check = login_.getNoRedirect(check.location, "https://xui.ptlogin2.qq.com/");
        p_skey = keyForGraph();
        verbosef("login_jump http=%ld curl=%d session=%d", check.status, check.curl_code,
                 (int)!p_skey.empty());
        logf("[api] login_jump http=%ld p_skey=%s", check.status, p_skey.empty() ? "-" : "ok");
    }
    if ((!check.ok() && !isRedirect(check.status)) || p_skey.empty()) {
        return failed("未获得 QQ 授权会话 (HTTP " + std::to_string(check.status) + ")");
    }

    // 2) graph 授权换 code
    char gtk1[32];
    snprintf(gtk1, sizeof(gtk1), "%u", calcGtk(p_skey));
    const std::string redirect_uri =
        "https://y.qq.com/portal/wx_redirect.html?login_type=1&surl=https://y.qq.com/";
    const std::string state = loginUuid();
    std::string form = "response_type=code&client_id=100497308&redirect_uri=" +
                       urlEncode(redirect_uri) + "&scope=" +
                       urlEncode("get_user_info,get_app_friends") +
                       "&state=" + state + "&switch=&from_ptlogin=1&src=1&update_auth=1"
                       "&openapi=1010_1030&g_tk=" + std::string(gtk1) + "&auth_time=" + ts +
                       "&ui=" + loginUuid();
    HttpResult r3 = login_.postFormNoRedirect("https://graph.qq.com/oauth2.0/authorize", form,
                                             "https://xui.ptlogin2.qq.com/");
    login_.clearCookies();
    std::string code2;
    if (isRedirect(r3.status) && startsWith(r3.location, "https://y.qq.com/portal/wx_redirect.html?") &&
        queryParam(r3.location, "state") == state) {
        code2 = queryParam(r3.location, "code");
    }
    verbosef("authorize http=%ld curl=%d code_present=%d", r3.status, r3.curl_code, (int)!code2.empty());
    logf("[api] authorize http=%ld callback=%s state=%s code=%s", r3.status,
         startsWith(r3.location, "https://y.qq.com/portal/wx_redirect.html?") ? "ok" : "-",
         queryParam(r3.location, "state") == state ? "ok" : "-", code2.empty() ? "-" : "ok");
    if (code2.empty()) {
        return failed("未获得授权码 (HTTP " + std::to_string(r3.status) + ")");
    }

    // 3) 换 musickey
    std::string body = "{\"comm\":{\"ct\":19,\"cv\":1859,\"tmeLoginType\":2},\"req\":{"
                       "\"module\":\"QQConnectLogin.LoginServer\",\"method\":\"QQLogin\","
                       "\"param\":{\"code\":" + jstr(code2) + "}}}";
    HttpResult r4 = login_.postJson(requestUrl(), body, "https://y.qq.com/");
    login_.clearCookies();
    traceReply("login", r4, "req", loggedIn());
    JsonView j(r4.body);
    long long ridx = (long long)j.num("req/code", -1);
    long long mid = (long long)j.num("req/data/musicid", 0);
    std::string mkey = j.str("req/data/musickey");
    logf("[api] QQLogin req.code=%lld musickey=%s", ridx,
         mkey.empty() ? "-" : "ok");
    if (!r4.ok() || ridx != 0 || mkey.empty() || mid <= 0) {
        return failed("QQ 音乐登录失败 (code=" + std::to_string(ridx) + ")");
    }

    http_.clearCookies();
    musickey_ = mkey;
    musicid_ = mid;
    uin_ = std::to_string(mid);
    nickname_ = j.str("req/data/nick");
    http_.setCookie("qm_keyst", mkey);
    http_.setCookie("musickey", mkey);
    http_.setCookie("musicid", std::to_string(mid));
    http_.setCookie("encryptUin", j.str("req/data/encryptUin"));
    char gtk2[32];
    snprintf(gtk2, sizeof(gtk2), "%u", calcGtk(mkey));
    g_tk_ = gtk2;
    http_.setCookie("g_tk", g_tk_);
    logf("[api] 登录完成");
    return 2;
}

bool QQMusicApi::loggedIn() const {
    if (musicid_ > 0 && !musickey_.empty()) return true;
    if (uin_.empty() || uin_ == "0") return false;
    return !http_.cookie("qm_keyst").empty() || !http_.cookie("qqmusic_key").empty();
}

void QQMusicApi::logout() {
    musickey_.clear();
    login_.clearCookies();
    musicid_ = 0;
    g_tk_.clear();
    http_.clearCookies();
    uin_.clear();
    nickname_.clear();
}

std::string QQMusicApi::uinFromCookie() const {
    // uin 常在 o0123456789 这种形式里，或直接 1234567890
    std::string u = http_.cookie("uin");
    if (u.empty()) u = http_.cookie("p_uin");
    if (u.empty()) u = http_.cookie("wxuin");
    if (u.size() > 2 && (u[0] == 'o') && u[1] == '0') u = u.substr(2);
    if (u.empty()) u = uin_;
    return u;
}

void QQMusicApi::loadSession(const std::string &cookies_path) {
    logout();
    http_.loadCookies(cookies_path);
    uin_ = uinFromCookie();
    g_tk_ = http_.cookie("g_tk");
    if (g_tk_.empty()) {
        std::string key = http_.cookie("qm_keyst");
        if (key.empty()) key = http_.cookie("p_skey");
        if (!key.empty()) {
            char buf[32];
            snprintf(buf, sizeof(buf), "%u", calcGtk(key));
            g_tk_ = buf;
        }
    }
    // 持久化过 musickey 就直接用
    std::string mk = http_.cookie("musickey");
    if (!mk.empty()) {
        musickey_ = mk;
        musicid_ = atoll(http_.cookie("musicid").c_str());
        if (musicid_ > 0) uin_ = std::to_string(musicid_);
    }
    verbosef("session loaded=%d", (int)loggedIn());
    logf("[api] session: identity=%s musickey=%s loggedIn=%d", uin_.empty() ? "-" : "ok",
         musickey_.empty() ? "-" : "ok", (int)loggedIn());
}

void QQMusicApi::saveSession(const std::string &cookies_path) {
    if (!musickey_.empty()) {
        http_.setCookie("musickey", musickey_);
        http_.setCookie("musicid", std::to_string(musicid_));
    }
    if (!g_tk_.empty()) http_.setCookie("g_tk", g_tk_);
    const bool saved = http_.saveCookies(cookies_path);
    verbosef("session save_ok=%d logged_in=%d", (int)saved, (int)loggedIn());
}

// ---------------------------------------------------------------------------
// 公共请求封装
// ---------------------------------------------------------------------------

std::string QQMusicApi::commObject(bool with_login) const {
    std::string uin = with_login ? uinFromCookie() : "0";
    if (uin.empty()) uin = "0";
    std::string out = "{";
    out += "\"uin\":" + jstr(uin);
    out += ",\"format\":\"json\",\"ct\":19,\"cv\":1859";
    out += ",\"platform\":\"wk_v17\"";
    std::string gtk = g_tk_;
    if (gtk.empty()) {
        std::string key = musickey_;
        if (key.empty()) key = http_.cookie("qm_keyst");
        if (key.empty()) key = http_.cookie("p_skey");
        if (!key.empty()) {
            char buf[32];
            snprintf(buf, sizeof(buf), "%u", calcGtk(key));
            gtk = buf;
        }
    }
    if (with_login && musicid_ > 0 && !musickey_.empty()) {
        out += ",\"qq\":" + jstr(std::to_string(musicid_));
        out += ",\"authst\":" + jstr(musickey_);
        out += ",\"tmeLoginType\":2";
    }
    if (!gtk.empty()) out += ",\"g_tk\":" + gtk;
    return out + "}";
}

// ---------------------------------------------------------------------------
// 搜索
// ---------------------------------------------------------------------------

Song QQMusicApi::parseSong(const std::string &frag) {
    Song s;
    JsonView j(frag);
    s.mid = j.str("mid");
    if (s.mid.empty()) s.mid = j.str("songmid");
    if (s.mid.empty()) s.mid = j.str("songMid");
    s.media_mid = j.str("file/media_mid");
    if (s.media_mid.empty()) s.media_mid = j.str("file/0/media_mid");
    if (s.media_mid.empty()) s.media_mid = j.str("media_mid");
    if (s.media_mid.empty()) s.media_mid = s.mid;
    s.name = j.str("name");
    if (s.name.empty()) s.name = j.str("title");
    if (s.name.empty()) s.name = j.str("songname", j.str("songName"));
    s.singer = joinSinger(j);
    s.album = j.str("album/name", j.str("albumname"));
    s.album_mid = j.str("album/mid", j.str("albummid"));
    s.duration_ms = numOrZero(j, "interval") * 1000;
    if (s.duration_ms == 0) s.duration_ms = numOrZero(j, "duration") * 1000;
    s.id = j.num("id", j.num("songid", j.num("songId")));
    s.type = (uint8_t)j.num("type", j.num("songType"));

    s.has_lossless = j.num("file/size_flac") > 0 || j.num("file/size_hires") > 0;
    std::vector<std::string> files;
    if (j.array("file", files) && !files.empty()) {
        JsonView f(files[0]);
        s.has_lossless = f.num("size_flac", 0) > 0 || f.num("size_hires", 0) > 0;
    }
    // pay: pay_play=1 通常表示需要付费
    s.pay_play = (int)j.num("pay/pay_play", 0);
    return s;
}

bool QQMusicApi::search(const std::string &keyword, int page, int page_size, std::vector<Song> &out,
                        std::string &error) {
    out.clear();
    error.clear();
    if (keyword.empty()) {
        error = "关键词为空";
        return false;
    }

    std::string body = "{\"comm\":" + commObject(true) +
                       ",\"req_1\":{\"module\":\"music.search.SearchCgiService\","
                       "\"method\":\"DoSearchForQQMusicDesktop\",\"param\":{"
                       "\"num_per_page\":" +
                       std::to_string(page_size) + ",\"page_num\":" + std::to_string(page) +
                       ",\"query\":" + jstr(keyword) + ",\"search_type\":0}}}";

    HttpResult r = http_.postJson(requestUrl(), body, kReferer);
    traceReply("search", r, "req_1", loggedIn());
    if (!r.success()) {
        error = "网络错误（" + std::to_string(r.status) + "）";
        logf("[api] search http fail %ld %s", r.status, r.error.c_str());
        return false;
    }

    JsonView root(r.body);
    int64_t code = root.num("req_1/code", -1);
    if (code != 0) {
        error = "搜索接口返回 code=" + std::to_string((long long)code);
        logf("[api] search code=%lld", (long long)code);
        return false;
    }

    std::vector<std::string> list;
    if (!root.array("req_1/data/body/song/list", list)) {
        error = "搜索无结果";
        return true;   // 空结果不是错误
    }
    for (auto &item : list) {
        Song s = parseSong(item);
        if (!s.mid.empty()) out.push_back(s);
    }
    verbosef("search received=%zu parsed=%zu", list.size(), out.size());
    logf("[api] search -> %zu songs", out.size());
    return true;
}

// ---------------------------------------------------------------------------
// 我的歌单（需要登录）
// ---------------------------------------------------------------------------

static bool validPlaylistId(const std::string &id) {
    return !id.empty() && id.front() != '0' && id.size() <= 19 &&
           id.find_first_not_of("0123456789") == std::string::npos;
}

static Playlist parsePlaylist(const std::string &item) {
    JsonView p(item);
    Playlist pl;
    for (auto key : {"tid", "dissid", "disstid", "id", "pid"}) {
        auto id = p.str(key);
        if (validPlaylistId(id)) {
            pl.dissid = id;
            break;
        }
    }
    for (auto key : {"title", "dissname", "name", "dirName"}) {
        pl.name = p.str(key);
        if (!pl.name.empty()) break;
    }
    for (auto key : {"cover/default_url", "picurl", "picUrl", "logo", "cover"}) {
        auto url = p.str(key);
        if (startsWith(url, "//")) url = "https:" + url;
        if (startsWith(url, "http://") || startsWith(url, "https://")) {
            pl.cover = url;
            break;
        }
    }
    pl.creator = p.str("creator/nick", p.str("nick"));
    pl.song_count = p.num("songnum", p.num("songNum", p.num("song_cnt")));
    return pl;
}

static bool checkPlaylistReply(const JsonView &root, std::string &error) {
    for (auto key : {"code", "req_1/code", "req_1/data/code"}) {
        auto code = statusField(root, key);
        if (code == "0" || code == "missing") continue;
        error = "歌单接口返回 code=" + code;
        return false;
    }
    return true;
}

bool QQMusicApi::myPlaylists(std::vector<Playlist> &out, std::string &error) {
    out.clear();
    error.clear();
    std::string uin = uinFromCookie();
    if (uin.empty()) {
        error = "未登录";
        return false;
    }

    // Favorites use directory 201. A user ID is not a playlist ID.
    Playlist liked;
    liked.dissid = "0";
    liked.dirid = 201;
    liked.name = "我喜欢";
    liked.creator = "我";
    out.push_back(liked);

    std::string body = "{\"comm\":" + commObject(true) +
                       ",\"req_1\":{\"module\":\"music.musicasset.PlaylistBaseRead\","
                       "\"method\":\"GetPlaylistByUin\",\"param\":{\"uin\":" +
                       jstr(uin) + "}}}";

    HttpResult r = http_.postJson(requestUrl(), body, kReferer);
    traceReply("playlists", r, "req_1", loggedIn());
    if (!r.success()) {
        error = "网络错误";
        return false;
    }
    JsonView root(r.body);
    std::vector<std::string> v;
    const bool found = root.array("req_1/data/v_playlist", v);
    verbosef("playlists v_playlist=%s count=%zu local_entries=1", found ? "array" : "missing", v.size());
    if (!checkPlaylistReply(root, error)) return false;
    if (!found) {
        error = "未收到歌单列表";
        return false;
    }
    for (auto &item : v) {
        JsonView p(item);
        Playlist pl = parsePlaylist(item);
        pl.dirid = p.num("dirid", p.num("dirId"));
        if (pl.dirid == 201) {
            if (pl.dissid.empty()) pl.dissid = "0";
            if (pl.name.empty()) pl.name = "我喜欢";
            out.front() = pl;
        } else if (!pl.dissid.empty() && !pl.name.empty()) {
            out.push_back(pl);
        }
    }
    verbosef("playlists visible=%zu including_favorites=1", out.size());
    logf("[api] myPlaylists -> %zu", out.size());
    return true;
}

bool QQMusicApi::setLiked(const Song &song, bool enabled, std::string &error) {
    error.clear();
    if (!loggedIn()) { error = "请先登录"; return false; }
    if (song.id <= 0) { error = "缺少歌曲编号，请从搜索结果重试"; return false; }
    int t = song.type;
    int type = t <= 1 ? 0 : (t == 5 || (t >= 111 && t <= 113)) ? t : 1;
    std::string body = "{\"comm\":" + commObject(true) +
        ",\"req_1\":{\"module\":\"music.musicasset.PlaylistDetailWrite\",\"method\":" +
        jstr(enabled ? "AddSonglist" : "DelSonglist") +
        ",\"param\":{\"dirId\":201,\"tid\":0,\"bFmtUtf8\":true,\"v_songInfo\":[{\"songId\":" +
        jint(song.id) + ",\"songType\":" + jint(type) + "}]}}}";
    auto reply = http_.postJson(requestUrl(), body, kReferer);
    traceReply("like", reply, "req_1", loggedIn());
    JsonView j(reply.body);
    if (!reply.success() || statusField(j,"code") != "0" ||
        statusField(j,"req_1/code") != "0" || statusField(j,"req_1/data/retCode") != "0") {
        error = "收藏同步失败，请重试";
        return false;
    }
    return true;
}

bool QQMusicApi::playlistSongs(const Playlist &pl, std::vector<Song> &out, std::string &error) {
    out.clear();
    error.clear();
    if (!validPlaylistId(pl.dissid) && !(pl.dissid == "0" && pl.dirid == 201)) {
        error = "歌单编号无效";
        return false;
    }
    const auto owner = http_.cookie("encryptUin");
    bool byDirectory = pl.dissid == "0";
    bool retry = false;
    size_t offset = 0;
    int64_t total = -1;
    std::vector<std::string> previousPage;
    for (;;) {
        // disstid is a JSON number. dirid is only meaningful for the owner's directory.
        std::string target = "\"disstid\":" + (byDirectory ? std::string("0") : pl.dissid) +
                             ",\"dirid\":" + std::to_string(byDirectory ? pl.dirid : 0);
        if (byDirectory && !owner.empty()) target += ",\"enc_host_uin\":" + jstr(owner);
        std::string body = "{\"comm\":" + commObject(true) +
                           ",\"req_1\":{\"module\":\"music.srfDissInfo.DissInfo\","
                           "\"method\":\"CgiGetDiss\",\"param\":{" + target +
                           ",\"tag\":true,\"userinfo\":true,\"orderlist\":true,\"onlysonglist\":" +
                           (retry ? "true" : "false") + ",\"song_begin\":" +
                           std::to_string(offset) + ",\"song_num\":100}}}";
        auto r = http_.postJson(requestUrl(), body, kReferer);
        traceReply("playlist_songs", r, "req_1", loggedIn());
        if (!r.success()) {
            error = "歌单网络错误（" + std::to_string(r.status) + "）";
            return false;
        }
        JsonView root(r.body);
        if (!checkPlaylistReply(root, error)) return false;
        const auto data = root.str("req_1/data");
        JsonView page(data);
        total = page.num("total_song_num", page.num("dirinfo/songnum", total));
        std::vector<std::string> list;
        bool found = page.array("songlist", list) || page.array("songList", list) ||
                     page.array("songs", list) || page.array("songlist/list", list);
        bool more = page.boolean("hasmore") || page.num("hasmore") > 0;
        verbosef("playlist_songs received=%zu offset=%zu total=%lld expected=%d more=%d array=%d directory=%d retry=%d",
                 list.size(), offset, (long long)total, pl.song_count, more, found, byDirectory, retry);
        if (list.empty()) {
            if (!retry && !offset && (pl.song_count > 0 || total != 0 || more || !found)) {
                retry = true;
                if (pl.dirid > 0 && !owner.empty()) byDirectory = true;
                continue;
            }
            if (!found || more || total > (int64_t)offset || (!offset && pl.song_count > 0)) {
                error = "歌单未返回曲目，请重试";
                return false;
            }
            break;
        }
        if (offset && previousPage == list) {
            error = "歌单分页重复，请重试";
            return false;
        }
        auto before = out.size();
        for (const auto &item : list) {
            Song song = parseSong(item);
            if (song.mid.empty()) {
                JsonView row(item);
                for (auto key : {"songInfo", "song_info", "track", "song", "musicData"}) {
                    auto nested = row.str(key);
                    if (nested.empty()) continue;
                    song = parseSong(nested);
                    if (!song.mid.empty()) break;
                }
            }
            if (!song.mid.empty()) out.push_back(std::move(song));
        }
        verbosef("playlist_songs page_parsed=%zu accumulated=%zu", out.size() - before, out.size());
        if (out.size() == before) {
            error = "无法解析歌单曲目";
            return false;
        }
        offset += list.size();
        previousPage = std::move(list);
        if (!more && (total < 0 || (int64_t)offset >= total)) break;
        if (offset >= 10000) {
            error = "歌单过大，已加载前 " + std::to_string(out.size()) + " 首";
            break;
        }
    }
    logf("[api] playlist -> %zu songs", out.size());
    return true;
}

// QQ Music's personalized radio, separate from the home playlist feed.
bool QQMusicApi::forYou(std::vector<Song> &out, std::string &error) {
    out.clear();
    error.clear();
    if (!loggedIn()) {
        error = "请先登录 QQ 音乐";
        return false;
    }
    const std::string body = "{\"comm\":" + commObject(true) +
        ",\"req_1\":{\"module\":\"music.radioProxy.MbTrackRadioSvr\","
        "\"method\":\"get_radio_track\",\"param\":{\"id\":99,\"num\":5,"
        "\"from\":0,\"scene\":0,\"song_ids\":[]}}}";
    auto r = http_.postJson(requestUrl(), body, kReferer);
    traceReply("for_you", r, "req_1", true);
    if (!r.success()) {
        error = "猜你喜欢网络错误（" + std::to_string(r.status) + "）";
        return false;
    }
    JsonView root(r.body);
    for (const char *field : {"code", "req_1/code", "req_1/data/code", "req_1/data/retcode"}) {
        auto code = statusField(root, field);
        if (code == "0" || code == "missing") continue;
        error = "猜你喜欢请求失败，code=" + code;
        verbosef("for_you status_field=%s code=%s", field, code.c_str());
        return false;
    }

    std::vector<std::string> tracks;
    if (!root.array("req_1/data/tracks", tracks)) {
        verbosef("for_you tracks=missing");
        error = "猜你喜欢未返回歌曲列表";
        return false;
    }
    for (const auto &item : tracks) {
        Song s = parseSong(item);
        if (s.mid.empty()) {
            JsonView row(item);
            for (const char *key : {"track", "songInfo", "song_info", "song"}) {
                auto nested = row.str(key);
                if (nested.empty()) continue;
                s = parseSong(nested);
                if (!s.mid.empty()) break;
            }
        }
        if (s.mid.empty() || s.name.empty()) continue;
        if (std::none_of(out.begin(), out.end(), [&](const Song &prev) { return prev.mid == s.mid; }))
            out.push_back(std::move(s));
    }
    verbosef("for_you received=%zu parsed=%zu", tracks.size(), out.size());
    if (out.empty()) error = tracks.empty() ? "暂时没有个性化推荐" : "无法解析推荐歌曲";
    return !out.empty();
}

bool QQMusicApi::recommendedPlaylists(std::vector<Playlist> &out, std::string &error) {
    out.clear();
    error.clear();
    std::string body = "{\"comm\":" + commObject(true) +
                       ",\"req_1\":{\"module\":\"music.playlist.PlaylistSquare\","
                       "\"method\":\"GetRecommendFeed\",\"param\":{\"From\":0,\"Size\":25}}}";
    auto r = http_.postJson(requestUrl(), body, kReferer);
    traceReply("recommend_playlists", r, "req_1", loggedIn());
    if (!r.success()) {
        error = "推荐歌单网络错误";
        return false;
    }
    JsonView root(r.body);
    if (!checkPlaylistReply(root, error)) return false;
    std::vector<std::string> items;
    bool found = root.array("req_1/data/List", items) || root.array("req_1/data/list", items);
    for (const auto &item : items) {
        JsonView card(item);
        auto basic = card.str("Playlist/basic", card.str("playlist/basic", item));
        auto pl = parsePlaylist(basic);
        if (!pl.dissid.empty() && !pl.name.empty()) out.push_back(std::move(pl));
    }
    verbosef("recommend_playlists array=%d received=%zu parsed=%zu", found, items.size(), out.size());
    if (out.empty()) error = "未收到推荐歌单";
    return !out.empty();
}

bool QQMusicApi::dailyRecommend(std::vector<Song> &out, std::string &error,
                                std::vector<Playlist> *playlists) {
    if (playlists) playlists->clear();
    out.clear();
    error.clear();

    std::string body = "{\"comm\":" + commObject(true) +
                       ",\"req_2\":{\"module\":\"music.recommend.RecommendFeed\","
                       "\"method\":\"get_recommend_feed\",\"param\":{\"direction\":0,"
                       "\"page\":1,\"s_num\":0,\"v_cache\":[]}}}";

    HttpResult r = http_.postJson(requestUrl(), body, kReferer);
    traceReply("recommend", r, "req_2", loggedIn());
    if (!r.success()) {
        error = "网络错误";
        return false;
    }
    JsonView root(r.body);
    const auto code = statusField(root, "req_2/code");
    if (code != "0" && code != "missing") {
        error = "推荐接口返回 code=" + code;
        return false;
    }
    // 推荐流层级：req_2/data/v_shelf[] -> v_niche[] -> v_card[]
    std::vector<std::string> shelf;
    if (!root.array("req_2/data/v_shelf", shelf)) {
        verbosef("recommend v_shelf=missing");
        error = "推荐接口未返回列表";
        return false;
    }
    std::vector<std::string> niches;
    std::vector<std::string> cards;
    for (auto &item : shelf) {
        JsonView sv = JsonView::sub(item);
        niches.clear();
        if (!sv.array("v_niche", niches)) continue;
        for (auto &niche : niches) {
            JsonView nv = JsonView::sub(niche);
            cards.clear();
            if (!nv.array("v_card", cards)) continue;
            for (auto &card : cards) {
                if (playlists) {
                    JsonView row(card);
                    for (auto key : {"Playlist/basic", "playlist/basic", "playlist", "dissInfo"}) {
                        auto basic = row.str(key);
                        if (basic.empty()) continue;
                        auto pl = parsePlaylist(basic);
                        if (pl.dissid.empty() || pl.name.empty()) continue;
                        playlists->push_back(std::move(pl));
                        break;
                    }
                }
                Song sg = parseSong(card);
                if (sg.mid.empty()) {
                    const JsonView view(card);
                    for (auto key : {"track", "song", "songInfo"}) {
                        const auto nested = view.str(key);
                        if (nested.empty()) continue;
                        sg = parseSong(nested);
                        if (!sg.mid.empty()) break;
                    }
                }
                if (sg.mid.empty()) continue;
                // 推荐流里混有歌单卡片，时长/歌手都空的是卡片不是歌
                if (sg.duration_ms == 0 && sg.singer.empty()) continue;
                out.push_back(sg);
            }
        }
    }
    if (playlists && !playlists->empty()) {
        verbosef("recommend fallback_playlists=%zu", playlists->size());
        out.clear();
        return true;
    }
    if (out.empty()) error = "推荐列表中没有可显示的歌曲";
    verbosef("recommend shelves=%zu parsed=%zu", shelf.size(), out.size());
    logf("[api] dailyRecommend -> %zu", out.size());
    return !out.empty();
}

// ---------------------------------------------------------------------------
// 取直链
// ---------------------------------------------------------------------------

static const char *qualityName(Quality q) {
    switch (q) {
        case Quality::Aac: return "aac";
        case Quality::Lossless: return "flac";
        case Quality::High: return "320mp3";
        default: return "128mp3";
    }
}

SongUrl QQMusicApi::songUrl(const Song &song, Quality quality) {
    SongUrl result;
    if (song.mid.empty()) {
        verbosef("vkey input=missing_song_id");
        result.error = "songmid 为空";
        return result;
    }

    std::string uin = uinFromCookie();
    if (uin.empty()) uin = "0";

    const std::string md = song.media_mid.empty() ? song.mid : song.media_mid;

    // 依次尝试：请求档 → 降级
    std::vector<Quality> ladder;
    switch (quality) {
        case Quality::Lossless:
            ladder = {Quality::Lossless, Quality::High, Quality::Standard};
            break;
        case Quality::High:
            ladder = {Quality::High, Quality::Standard};
            break;
        default:
            ladder = {Quality::Standard};
    }

    ladder.push_back(Quality::Aac);
    for (Quality q : ladder) {
        std::string filename;
        switch (q) {
            case Quality::Lossless: filename = "F000" + md + ".flac"; break;
            case Quality::Aac: filename = "C400" + md + ".m4a"; break;
            case Quality::High: filename = "M800" + md + ".mp3"; break;
            default: filename = "M500" + md + ".mp3"; break;
        }

        std::string body =
            "{\"comm\":" + commObject(true) +
            ",\"req_1\":{\"module\":\"vkey.GetVkeyServer\",\"method\":\"CgiGetVkey\","
            "\"param\":{\"guid\":\"" +
            std::string("10000") + "\",\"songmid\":[" + jstr(song.mid) + "],\"songtype\":[0],"
            "\"uin\":" +
            jstr(uin) + ",\"loginflag\":1,\"platform\":\"20\",\"filename\":[" +
            jstr(filename) + "]}}}";

        verbosef("vkey quality=%s distinct_media_id=%d identity=%d request_bytes=%zu", qualityName(q),
                 (int)(md != song.mid), (int)(uin != "0"), body.size());
        HttpResult r = http_.postJson(requestUrl(), body, kReferer);
        traceReply("vkey", r, "req_1", loggedIn());
        if (!r.success()) {
            result.error = r.status == 0 ? "播放请求网络错误" :
                           r.ok() ? "播放接口返回空响应" : "播放请求 HTTP " + std::to_string(r.status);
            continue;
        }

        JsonView root(r.body);
        const std::string module = statusField(root, "req_1/code");
        const std::string top = statusField(root, "code");
        const std::string item = statusField(root, "req_1/data/midurlinfo/0/result");
        auto numeric = [](const std::string &s) {
            return s != "missing" && s != "null" && s != "invalid";
        };
        std::string purl = root.str("req_1/data/midurlinfo/0/purl");
        std::string sip = root.str("req_1/data/sip/0");
        const bool absolute = startsWith(purl, "https://") || startsWith(purl, "http://");
        verbosef("vkey item=%s purl=%s sip=%d", item.c_str(),
                 purl.empty() ? "empty" : absolute ? "absolute" : "relative", (int)!sip.empty());
        logf("[api] vkey @%s top=%s code=%s item=%s purl=%s", qualityName(q),
             top.c_str(), module.c_str(), item.c_str(), purl.empty() ? "(empty)" : "ok");

        // A missing module code is a parsing/response issue, not evidence of a VIP restriction.
        const std::string failure = numeric(top) && top != "0" ? top :
                                    numeric(module) && module != "0" ? module :
                                    numeric(item) && item != "0" ? item : "";
        result.result_code = !failure.empty() ? std::atoi(failure.c_str()) : module == "0" ? 0 : -1;
        if (!failure.empty()) {
            result.error = failure == "104003" ? "请检查登录状态和播放权限 (104003)" :
                           "播放接口返回 code=" + failure;
        } else if (module != "0") {
            result.error = "播放响应缺少有效状态码";
        } else if (purl.empty()) {
            result.error = "未返回播放地址";
        } else if (sip.empty() && !absolute) {
            result.error = "未返回播放服务器地址";
        } else {
            // purl 有时已带前缀域名
            if (absolute) {
                result.url = purl;
            } else {
                // Preserve the signed path. Only use alternate bases returned by QQ.
                auto join = [&](std::string base) {
                    while (!base.empty() && base.back() == '/') base.pop_back();
                    return base + (purl.front() == '/' ? "" : "/") + purl;
                };
                result.url = join(sip);
                for (int i = 1; i < 8; ++i) {
                    const auto base = root.str("req_1/data/sip/" + std::to_string(i));
                    if (base.empty()) break;
                    if (!startsWith(base, "https://") || base.find_first_of("@?#") != std::string::npos)
                        continue;
                    auto candidate = join(base);
                    if (candidate != result.url) {
                        result.alternate = candidate;
                        break;
                    }
                }
                verbosef("vkey alternate=%d", (int)!result.alternate.empty());
            }
            result.bitrate = q == Quality::Lossless ? 0 : q == Quality::Aac ? 96000
                             : q == Quality::High ? 320000
                                                  : 128000;
            result.format = qualityName(q);
            result.error.clear();
            return result;
        }

    }

    return result;
}

// ---------------------------------------------------------------------------
// 歌词
// ---------------------------------------------------------------------------

LyricDoc parseLrc(const std::string &lrc, const std::string &translated) {
    LyricDoc doc;
    for (auto &raw_line : split(lrc, '\n')) {
        std::string line = raw_line;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;

        // 一行可能带多个时间标签
        std::vector<int64_t> times;
        size_t i = 0;
        while (i < line.size() && line[i] == '[') {
            size_t close = line.find(']', i);
            if (close == std::string::npos) break;
            std::string tag = line.substr(i + 1, close - i - 1);
            size_t colon = tag.find(':');
            if (colon != std::string::npos) {
                int64_t mm = atoll(tag.substr(0, colon).c_str());
                std::string rest = tag.substr(colon + 1);
                double ss = 0.0;
                // 兼容 "12.34" 与 "12:34"
                size_t c2 = rest.find(':');
                if (c2 != std::string::npos) {
                    mm = mm * 60 + atoll(rest.substr(0, c2).c_str());
                    rest = rest.substr(c2 + 1);
                }
                ss = atof(rest.c_str());
                times.push_back((int64_t)((double)mm * 60000.0 + ss * 1000.0));
            }
            i = close + 1;
        }
        if (times.empty()) continue;
        std::string text = trim(line.substr(i));
        if (text.empty()) continue;

        bool meta = false;
        for (const char *tag : {"作词", "作曲", "编曲", "制作", "混音", "母带", "监制", "发行", "出品",
                                "词：", "曲：", "原唱", "和声", "吉他", "贝斯", "录音", "OP", "SP"}) {
            if (text.find(tag) == 0) {
                meta = true;
                break;
            }
        }
        if (meta) continue;

        for (int64_t t : times) {
            LyricLine ll;
            ll.time_ms = t;
            ll.text = text;
            doc.lines.push_back(ll);
        }
    }

    std::sort(doc.lines.begin(), doc.lines.end(),
              [](const LyricLine &a, const LyricLine &b) { return a.time_ms < b.time_ms; });

    // 合并翻译
    if (!translated.empty()) {
        LyricDoc tr = parseLrc(translated, "");
        for (auto &line : doc.lines) {
            for (auto &tl : tr.lines) {
                if (tl.time_ms == line.time_ms) {
                    line.translation = tl.text;
                    break;
                }
            }
        }
    }

    doc.timed = !doc.lines.empty();
    return doc;
}

bool QQMusicApi::lyric(const std::string &songmid, LyricDoc &out) {
    out = LyricDoc();
    if (songmid.empty()) return false;

    std::string body = "{\"comm\":" + commObject(true) +
                       ",\"req_1\":{\"module\":\"music.musichallSong.PlayLyricInfo\","
                       "\"method\":\"GetPlayLyricInfo\",\"param\":{"
                       "\"songMID\":" +
                       jstr(songmid) + ",\"songID\":0}}}";

    HttpResult r = http_.postJson(requestUrl(), body, kReferer);
    traceReply("lyric", r, "req_1", loggedIn());
    if (!r.success()) return false;

    JsonView root(r.body);
    std::string lrc_raw = root.str("req_1/data/lyric");
    std::string tr_raw = root.str("req_1/data/trans");

    // 有些版本返回 base64
    bool looks_b64 = !lrc_raw.empty() && lrc_raw.find('[') == std::string::npos &&
                     lrc_raw.find('%') == std::string::npos && lrc_raw.size() > 8;
    if (looks_b64) {
        auto b64 = [](const std::string &in) {
            static const char *tbl =
                "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            std::string out;
            int val = 0, bits = -8;
            for (unsigned char c : in) {
                const char *p = strchr(tbl, c);
                if (!p || c == '=') continue;
                val = (val << 6) + (int)(p - tbl);
                bits += 6;
                if (bits >= 0) {
                    out.push_back((char)((val >> bits) & 0xFF));
                    bits -= 8;
                }
            }
            return out;
        };
        lrc_raw = b64(lrc_raw);
        tr_raw = b64(tr_raw);
    }

    if (lrc_raw.empty()) {
        logf("[api] lyric empty");
        return false;
    }
    out = parseLrc(lrc_raw, tr_raw);
    logf("[api] lyric %zu lines timed=%d", out.lines.size(),
         (int)out.timed);
    return true;
}

std::string QQMusicApi::coverUrl(const std::string &album_mid, int size) {
    if (album_mid.empty()) return "";
    const std::string side = size == 500 ? "500" : "300";
    return "https://y.gtimg.cn/music/photo_new/T002R" + side + "x" + side + "M000" + album_mid + ".jpg";
}

std::string QQMusicApi::normalizeCoverUrl(const std::string &raw, int size) {
    if (raw.empty()) return "";
    std::string u = raw;
    if (startsWith(u, "http://")) u = "https://" + u.substr(7);
    if (!startsWith(u, "https://")) return "";
    size_t q = u.find('?');
    if (q != std::string::npos) u = u.substr(0, q);
    // 有的地址已经带了 R300x300 之类的段，就不要再补
    if (u.find("T002R") != std::string::npos) return u;
    return u + "?param=" + std::to_string(size) + "y" + std::to_string(size);
}

int LyricDoc::indexAt(double seconds) const {
    if (lines.empty()) return -1;
    int64_t ms = (int64_t)(seconds * 1000.0);
    int lo = 0;
    int hi = (int)lines.size() - 1;
    int best = -1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (lines[mid].time_ms <= ms) {
            best = mid;
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    return best;
}

} // namespace qqm
