#include "ui.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <tuple>
#include <ctime>

#include "image.hpp"
#include "util.hpp"

namespace qqm {

namespace {

// 官方客户端配色：近黑底 + 一抹绿
const Color kBg{13, 13, 15};
const Color kNav{18, 18, 21};
const Color kPanel{26, 26, 30};
const Color kPanelHi{38, 38, 44};
const Color kPanelSoft{22, 22, 26};
const Color kAccent{31, 196, 126};
const Color kAccentDim{22, 92, 64};
const Color kText{240, 240, 245};
const Color kSub{150, 152, 162};
const Color kDim{96, 98, 108};
const Color kWarn{232, 88, 88};
const Color kGold{226, 180, 78};

constexpr int kPadX = 36;
constexpr int kRowH = 64;
constexpr int kGridCols = 5;
constexpr int kGridGap = 20;

int measureFont(TTF_Font *font, const std::string &s) {
    int w = 0, h = 0;
    if (font && !s.empty() && TTF_SizeUTF8(font, s.c_str(), &w, &h) == 0) return w;
    return 0;
}

void clipText(TTF_Font *font, std::string &s, int max_w) {
    if (measureFont(font, s) <= max_w) return;
    size_t n = utf8Length(s);
    while (n > 1) {
        --n;
        std::string cand = utf8Truncate(s, n) + "…";
        if (measureFont(font, cand) <= max_w) {
            s = cand;
            return;
        }
    }
}

std::string qualityLabel(Quality q) {
    switch (q) {
        case Quality::Lossless: return "无损";
        case Quality::High: return "320K";
        default: return "128K";
    }
}

std::string sizeText(int64_t bytes) {
    char buf[64];
    if (bytes >= 1024LL * 1024 * 1024)
        snprintf(buf, sizeof(buf), "%.2f GB", (double)bytes / (1024.0 * 1024 * 1024));
    else if (bytes >= 1024 * 1024)
        snprintf(buf, sizeof(buf), "%.1f MB", (double)bytes / (1024.0 * 1024));
    else
        snprintf(buf, sizeof(buf), "%lld KB", (long long)(bytes / 1024));
    return buf;
}

} // namespace

// ---------------------------------------------------------------------------
// 生命周期
// ---------------------------------------------------------------------------

Ui::Ui() : queue_((unsigned)svcGetSystemTick()), api_(http_) {}
Ui::~Ui() { shutdown(); }

bool Ui::init() {
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        logf("[ui] SDL_Init failed: %s", SDL_GetError());
        return false;
    }
    if (TTF_Init() != 0) logf("[ui] TTF_Init failed: %s", TTF_GetError());

    if (R_FAILED(plGetSharedFontByType(&pl_font_, PlSharedFontType_ChineseSimplified)))
        logf("[ui] 共享字体不可用，文字会缺字");
    if (!syncDisplay()) return false;

    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&pad_);
    hidInitializeTouchScreen();

    player_.init(&http_);
    api_.loadSession("sdmc:/switch/qqmusic/cookies.txt");
    cache_.load();
    cache_.rescan();

    FILE *f = fopen("sdmc:/switch/qqmusic/quality.txt", "rb");
    if (f) {
        char buf[16] = {0};
        if (fgets(buf, sizeof(buf), f)) {
            int q = atoi(buf);
            if (q >= 0 && q <= 2) player_.setQuality((Quality)q);
        }
        fclose(f);
    }

    loadProfile();
    appletHook(&hook_, [](AppletHookType type, void *ctx) {
        if (type == AppletHookType_OnFocusState) {
            Ui &ui = *static_cast<Ui *>(ctx);
            ui.media(appletGetFocusState() == AppletFocusState_InFocus &&
                     ui.player_.state() == PlayState::Playing);
        }
    }, this);
    hooked_ = true;
    covers_.init(renderer_);

    logf("[ui] init ok, loggedIn=%d, cache=%zu", (int)api_.loggedIn(), cache_.entries().size());
    return true;
}

void Ui::shutdown() {
    if (hooked_) {
        appletUnhook(&hook_);
        hooked_ = false;
        media(false);
        saveProfile();
    }
    covers_.shutdown();
    player_.shutdown();
    addCacheFromPlayer();
    if (thread_open_) {
        threadWaitForExit(&async_thread_);
        threadClose(&async_thread_);
        thread_open_ = false;
    }
    if (font_xs_) TTF_CloseFont(font_xs_);
    if (font_s_) TTF_CloseFont(font_s_);
    if (font_m_) TTF_CloseFont(font_m_);
    if (font_l_) TTF_CloseFont(font_l_);
    if (font_xl_) TTF_CloseFont(font_xl_);
    font_xs_ = font_s_ = font_m_ = font_l_ = font_xl_ = nullptr;
    TTF_Quit();
    if (brand_) SDL_DestroyTexture(brand_);
    if (brand_hd_) SDL_DestroyTexture(brand_hd_);
    brand_ = brand_hd_ = nullptr;
    if (renderer_) SDL_DestroyRenderer(renderer_);
    if (window_) SDL_DestroyWindow(window_);
    renderer_ = nullptr;
    window_ = nullptr;
    SDL_Quit();
}

// ---------------------------------------------------------------------------
// 绘制原语
// ---------------------------------------------------------------------------

void Ui::clear(Color c) {
    SDL_SetRenderDrawColor(renderer_, c.r, c.g, c.b, c.a);
    SDL_RenderClear(renderer_);
}

void Ui::fillRect(int x, int y, int w, int h, Color c) {
    if (w <= 0 || h <= 0) return;
    fillPixels(pixels(x, y, w, h), c);
}

void Ui::fillPixels(SDL_Rect r, Color c) {
    if (r.w <= 0 || r.h <= 0) return;
    SDL_SetRenderDrawColor(renderer_, c.r, c.g, c.b, c.a);
    SDL_RenderFillRect(renderer_, &r);
}

void Ui::fillCircle(int cx, int cy, int r, Color c) {
    if (r <= 0) return;
    SDL_SetRenderDrawColor(renderer_, c.r, c.g, c.b, c.a);
    cx = px(cx); cy = px(cy); r = px(r);
    for (int dy = -r; dy <= r; ++dy) {
        int dx = (int)(sqrtf((float)(r * r - dy * dy)) + 0.5f);
        SDL_Rect row{cx - dx, cy + dy, dx * 2 + 1, 1};
        SDL_RenderFillRect(renderer_, &row);
    }
}

void Ui::fillRoundRect(int x, int y, int w, int h, int r, Color c) {
    if (w <= 0 || h <= 0) return;
    if (r <= 0) {
        fillRect(x, y, w, h, c);
        return;
    }
    auto rect = pixels(x, y, w, h);
    x = rect.x; y = rect.y; w = rect.w; h = rect.h; r = px(r);
    if (r * 2 > h) r = h / 2;
    if (r * 2 > w) r = w / 2;
    fillPixels({x + r, y, w - 2 * r, h}, c);
    fillPixels({x, y + r, r, h - 2 * r}, c);
    fillPixels({x + w - r, y + r, r, h - 2 * r}, c);
    SDL_SetRenderDrawColor(renderer_, c.r, c.g, c.b, c.a);
    for (int dy = 0; dy < r; ++dy) {
        int dx = (int)(sqrtf((float)(r * r - (r - dy - 1) * (r - dy - 1))) + 0.5f);
        if (dx <= 0) continue;
        SDL_Rect a{x + r - dx, y + dy, dx, 1};
        SDL_Rect b{x + w - r, y + dy, dx, 1};
        SDL_Rect d{x + r - dx, y + h - dy - 1, dx, 1};
        SDL_Rect e{x + w - r, y + h - dy - 1, dx, 1};
        SDL_RenderFillRect(renderer_, &a);
        SDL_RenderFillRect(renderer_, &b);
        SDL_RenderFillRect(renderer_, &d);
        SDL_RenderFillRect(renderer_, &e);
    }
}

void Ui::fillVGradient(int x, int y, int w, int h, Color top, Color bottom) {
    const auto rect = pixels(x, y, w, h);
    for (int i = 0; i < rect.h; ++i) {
        float t = rect.h > 1 ? (float)i / (float)(rect.h - 1) : 0.f;
        Color c{(uint8_t)(top.r + (bottom.r - top.r) * t),
                (uint8_t)(top.g + (bottom.g - top.g) * t),
                (uint8_t)(top.b + (bottom.b - top.b) * t), 255};
        fillPixels({rect.x, rect.y + i, rect.w, 1}, c);
    }
}

void Ui::strokeRoundRect(int x, int y, int w, int h, int r, Color c) {
    auto rect = pixels(x, y, w, h);
    x = rect.x; y = rect.y; w = rect.w; h = rect.h; r = px(r);
    // Draw a hairline in physical pixels.
    fillPixels({x + r, y, w - 2 * r, 1}, c);
    fillPixels({x + r, y + h - 1, w - 2 * r, 1}, c);
    fillPixels({x, y + r, 1, h - 2 * r}, c);
    fillPixels({x + w - 1, y + r, 1, h - 2 * r}, c);
    SDL_SetRenderDrawColor(renderer_, c.r, c.g, c.b, c.a);
    for (int dy = 0; dy < r; ++dy) {
        int dx = (int)(sqrtf((float)(r * r - (r - dy - 1) * (r - dy - 1))) + 0.5f);
        SDL_Rect p{x + r - dx, y + dy, 1, 1};
        SDL_Rect q{x + w - r + dx - 1, y + dy, 1, 1};
        SDL_Rect s{x + r - dx, y + h - dy - 1, 1, 1};
        SDL_Rect t{x + w - r + dx - 1, y + h - dy - 1, 1, 1};
        SDL_RenderDrawRect(renderer_, &p);
        SDL_RenderDrawRect(renderer_, &q);
        SDL_RenderDrawRect(renderer_, &s);
        SDL_RenderDrawRect(renderer_, &t);
    }
}

void Ui::maskCorner(int x, int y, int size, int r, Color bg) {
    if (r <= 0) return;
    for (int dy = 0; dy < r; ++dy) {
        int dx = (int)(sqrtf((float)(r * r - (r - dy - 1) * (r - dy - 1))) + 0.5f);
        int cut = r - dx;
        if (cut <= 0) continue;
        fillPixels({x, y + dy, cut, 1}, bg);
        fillPixels({x + size - cut, y + dy, cut, 1}, bg);
        fillPixels({x, y + size - dy - 1, cut, 1}, bg);
        fillPixels({x + size - cut, y + size - dy - 1, cut, 1}, bg);
    }
}

void Ui::text(int x, int y, const std::string &s, Color c, TTF_Font *font) {
    if (!font || s.empty()) return;
    SDL_Color sc{c.r, c.g, c.b, c.a};
    SDL_Surface *surf = TTF_RenderUTF8_Blended(font, s.c_str(), sc);
    if (!surf) return;
    SDL_Texture *tex = SDL_CreateTextureFromSurface(renderer_, surf);
    if (tex) {
        SDL_Rect dst{px(x), px(y), surf->w, surf->h};
        SDL_RenderCopy(renderer_, tex, nullptr, &dst);
        SDL_DestroyTexture(tex);
    }
    SDL_FreeSurface(surf);
}

int Ui::textW(const std::string &s, TTF_Font *font) {
    const int width = measureFont(font, s);
    return hd_ ? (width*2 + 1)/3 : width;
}

void Ui::textClip(int x, int y, int max_w, const std::string &s, Color c, TTF_Font *font) {
    std::string out = s;
    clipText(font, out, px(x+max_w)-px(x));
    text(x, y, out, c, font);
}

void Ui::textCenter(int cx, int y, const std::string &s, Color c, TTF_Font *font) {
    text(cx - textW(s, font) / 2, y, s, c, font);
}

// ---------------------------------------------------------------------------
// 背景任务
// ---------------------------------------------------------------------------

void Ui::setStatus(const std::string &s, double seconds) {
    status_ = s;
    status_until_ = nowSeconds() + seconds;
    logf("[ui] %s", s.c_str());
}

void Ui::launch(TaskKind kind, const std::string &param, const Song *song) {
    if (busy_) return;
    if (thread_open_) {
        threadWaitForExit(&async_thread_);
        threadClose(&async_thread_);
        thread_open_ = false;
    }

    async_.ok = false;
    async_.error.clear();
    async_.songs.clear();
    async_.playlists.clear();
    async_.url = SongUrl();
    async_.lyric = LyricDoc();
    async_.qr_rgba.clear();
    async_.qr_dim = 0;
    async_.qr_sig.clear();
    async_.qr_state = 0;
    async_.text.clear();
    if (song) async_.url_song = *song;
    async_.done = false;
    async_.running = true;

    pending_kind_ = kind;
    busy_ = true;

    auto *ctx = new std::tuple<Ui *, TaskKind, std::string>(this, kind, param);
    // cpuid = -2 不绑核：Switch 只允许 core 0/1/2，绑 3 会被内核拒绝
    Result rc =
        threadCreate(&async_thread_, &Ui::taskEntry, ctx, nullptr, 512 * 1024, 0x2C, -2);
    if (R_SUCCEEDED(rc)) rc = threadStart(&async_thread_);
    if (R_FAILED(rc)) {
        char buf[96];
        snprintf(buf, sizeof(buf), "后台线程启动失败 0x%08x", (unsigned)rc);
        logf("[ui] thread for kind=%d failed: 0x%08x", (int)kind, (unsigned)rc);
        delete ctx;
        async_.running = false;
        busy_ = false;
        pending_kind_ = kTaskNone;
        setStatus(buf);
        return;
    }
    thread_open_ = true;
}

void Ui::taskEntry(void *arg) {
    auto *ctx = static_cast<std::tuple<Ui *, TaskKind, std::string> *>(arg);
    Ui *self = std::get<0>(*ctx);
    TaskKind kind = std::get<1>(*ctx);
    std::string param = std::get<2>(*ctx);
    delete ctx;

    Async &a = self->async_;
    switch (kind) {
        case kTaskLikes: {
            Playlist pl;
            pl.dirid = 201;
            pl.dissid = "0";
            a.ok = self->api_.playlistSongs(pl,a.songs,a.error);
            break;
        }
        case kTaskHeart:
            a.text = param;
            a.ok = self->api_.setLiked(a.url_song,param == "add",a.error);
            break;
        case kTaskSearch: a.ok = self->api_.search(param, 1, 40, a.songs, a.error); break;
        case kTaskPlaylists: a.ok = self->api_.myPlaylists(a.playlists, a.error); break;
        case kTaskPlaylistSongs: a.ok = self->api_.playlistSongs(self->selected_playlist_, a.songs, a.error); break;
        case kTaskForYou: a.ok = self->api_.forYou(a.songs, a.error); break;
        case kTaskRecommend:
            a.ok = self->api_.recommendedPlaylists(a.playlists, a.error);
            if (!a.ok) {
                std::string fallbackError;
                a.ok = self->api_.dailyRecommend(a.songs, fallbackError, &a.playlists);
            }
            break;
        case kTaskQrCreate: {
            std::vector<unsigned char> png;
            a.ok = self->api_.qrCreate(png, a.qr_sig, &a.error);
            if (a.ok) {
                a.ok = decodePngToRgba(png, a.qr_rgba, a.qr_dim);
                if (!a.ok)
                    a.error = "二维码图片解码失败（不是 PNG？" + std::to_string(png.size()) +
                              " 字节）";
            }
            break;
        }
        case kTaskQrCheck: a.qr_state = self->api_.qrCheck(param, &a.error); a.ok = true; break;
        case kTaskLyric: a.ok = self->api_.lyric(param, a.lyric); break;
        case kTaskSongUrl:
            a.url = self->api_.songUrl(a.url_song, self->player_.quality());
            a.ok = a.url.ok();
            if (!a.url.ok()) a.error = a.url.error;
            break;
        default: break;
    }
    a.running = false;
    a.done = true;
}

void Ui::pollAsync() {
    if (!async_.done.load()) return;
    async_.done = false;

    TaskKind kind = pending_kind_;
    pending_kind_ = kTaskNone;
    busy_ = false;

    switch (kind) {
        case kTaskLikes:
            likes_ready_ = async_.ok && async_.error.empty();
            if (likes_ready_) {
                liked_.clear();
                for (auto &song : async_.songs) liked_.insert(song.mid);
            } else setStatus("收藏同步失败，按右摇杆重试");
            break;
        case kTaskHeart:
            if (!async_.ok) { setStatus(async_.error); break; }
            if (async_.text == "add") liked_.insert(async_.url_song.mid);
            else liked_.erase(async_.url_song.mid);
            if (selected_playlist_.dirid == 201) {
                auto &s = async_.url_song;
                pl_songs_.erase(std::remove_if(pl_songs_.begin(),pl_songs_.end(),
                    [&](const Song &item){ return item.mid == s.mid; }), pl_songs_.end());
                if (async_.text == "add") pl_songs_.insert(pl_songs_.begin(),s);
                pl_song_cursor_ = std::min(pl_song_cursor_,std::max(0,(int)pl_songs_.size()-1));
            }
            setStatus(async_.text == "add" ? "已加入我喜欢" : "已取消喜欢");
            break;
        case kTaskSearch:
            if (async_.ok) {
                results_ = async_.songs;
                result_cursor_ = 0;
                result_scroll_ = 0;
                screen_ = Screen::Results;
                nav_focus_ = false;
                setStatus("找到 " + std::to_string(results_.size()) + " 首");
            } else {
                setStatus(async_.error.empty() ? "搜索失败" : async_.error);
            }
            break;

        case kTaskPlaylists:
            if (async_.ok) {
                playlists_ = async_.playlists;
                pl_cursor_ = 0;
                screen_ = Screen::Playlists;
                nav_focus_ = false;
            } else {
                setStatus(async_.error.empty() ? "歌单加载失败" : async_.error);
            }
            break;

        case kTaskPlaylistSongs:
            if (async_.ok) {
                pl_songs_ = std::move(async_.songs);
                if (selected_playlist_.dirid == 201 && async_.error.empty()) {
                    liked_.clear();
                    for (auto &song : pl_songs_) liked_.insert(song.mid);
                    likes_ready_ = true;
                    sync_likes_ = false;
                }
                pl_song_cursor_ = 0;
                pl_song_scroll_ = 0;
                screen_ = Screen::PlaylistSongs;
                nav_focus_ = false;
                setStatus(!async_.error.empty() ? async_.error : selected_playlist_.name + "：" + std::to_string(pl_songs_.size()) + " 首");
            } else {
                setStatus(async_.error.empty() ? "歌单读取失败" : async_.error);
            }
            break;

        case kTaskForYou: {
            auto &batch = async_.songs;
            if (async_.ok) {
                // Preserve server order. Don't replay the previous batch if the radio
                // endpoint returns a cached response, including after a manual refresh.
                batch.erase(std::remove_if(batch.begin(), batch.end(), [&](const Song &song) {
                    if (queue_.fromForYou() && queue_.contains(song.mid)) return true;
                    return std::any_of(for_you_.begin(), for_you_.end(),
                                       [&](const Song &old) { return song.mid == old.mid; });
                }), batch.end());
                verbosef("for_you fresh=%zu continuing=%d", batch.size(), waiting_for_batch_);
            }
            if (!async_.ok || batch.empty()) {
                for_you_error_ = async_.ok ? "暂时没有新的推荐" : async_.error;
                if (screen_ == Screen::ForYou)
                    setStatus(for_you_error_ + "，按 Y 重试");
                else if (waiting_for_batch_)
                    setStatus(for_you_error_ + "，请在播放页按右键重试");
                waiting_for_batch_ = false;
                break;
            }
            for_you_ = std::move(batch);
            for_you_cursor_ = for_you_scroll_ = 0;
            for_you_ready_ = true;
            for_you_error_.clear();
            break;
        }

        case kTaskRecommend:
            recommend_loaded_ = true;
            if (async_.ok) {
                rec_playlists_ = std::move(async_.playlists);
                recommend_ = std::move(async_.songs);
                rec_error_.clear();
                rec_cursor_ = 0;
                if (rec_playlists_.empty()) setStatus("推荐歌单暂不可用，显示推荐单曲");
            } else {
                rec_error_ = async_.error.empty() ? "推荐加载失败" : async_.error;
                setStatus(rec_error_);
            }
            break;

        case kTaskQrCreate:
            if (async_.ok) {
                qr_rgba_ = async_.qr_rgba;
                qr_dim_ = async_.qr_dim;
                qr_sig_ = async_.qr_sig;
                qr_state_ = 0;
                qr_next_poll_ = nowSeconds() + 2.0;
                setStatus("用手机 QQ 扫码登录");
            } else {
                setStatus(async_.error.empty() ? "二维码获取失败" : async_.error);
            }
            break;

        case kTaskQrCheck:
            qr_state_ = async_.qr_state;
            if (qr_state_ >= 2) qr_sig_.clear();
            if (qr_state_ == 0 && !async_.error.empty()) setStatus(async_.error);
            if (qr_state_ == 2) {
                api_.saveSession("sdmc:/switch/qqmusic/cookies.txt");
                setStatus("登录成功");
                saveProfile();
                clearForYou();
                loadProfile();
                recommend_loaded_ = false;
                nav_cursor_ = login_for_you_ ? 1 : 0;
                screen_ = login_for_you_ ? Screen::ForYou : Screen::Home;
                nav_focus_ = !login_for_you_;
                if (login_for_you_) requestForYou();
                login_for_you_ = false;
            } else if (qr_state_ == 4) {
                setStatus(async_.error + "，按 Y 刷新");
            } else if (qr_state_ == 3) {
                setStatus("二维码已过期，按 Y 刷新");
            } else if (qr_state_ == 1) {
                setStatus("已扫码，请在手机上点确认");
                qr_next_poll_ = nowSeconds() + 2.0;
            } else {
                qr_next_poll_ = nowSeconds() + 2.0;
            }
            break;

        case kTaskLyric:
            if (async_.ok && queue_active_ && !queue_pending_ && !waiting_for_batch_) lyric_ = std::move(async_.lyric);
            break;

        case kTaskSongUrl:
            if (ignored_url_ || !queue_.size() || queue_pending_ || waiting_for_batch_) break; // superseded selection
            if (async_.ok && async_.url.ok()) {
                player_.resumeAt(listening_.resume);
                player_.playUrl(async_.url, async_.url_song);
                queue_active_ = true;
                doLoadLyric(async_.url_song.mid);
            } else {
                trackFailed(async_.url.error.empty() ? "取播放地址失败" : async_.url.error);
            }
            break;

        default: break;
    }
}

// ---------------------------------------------------------------------------
// 业务
// ---------------------------------------------------------------------------

void Ui::doSearch() {
    if (keyword_.empty()) {
        setStatus("关键词为空");
        return;
    }
    search_pending_ = busy_;
    if (!busy_) launch(kTaskSearch, keyword_);
}

void Ui::doLoadPlaylists() {
    if (!api_.loggedIn()) {
        setStatus("请先登录");
        doOpenLogin();
        return;
    }
    launch(kTaskPlaylists);
}

void Ui::doLoadPlaylistSongs(const Playlist &pl) {
    if (busy_) {
        setStatus("正在加载，请稍后再试");
        return;
    }
    selected_playlist_ = pl;
    playlist_origin_ = screen_;
    launch(kTaskPlaylistSongs);
}

void Ui::startQueue(const std::vector<Song> &songs, size_t index, bool offline) {
    listening_.resume = 0;
    if (!queue_.select(songs, index, screen_ == Screen::ForYou)) return;
    if (queue_.fromForYou()) for_you_ready_ = false;
    player_origin_ = screen_;
    screen_ = Screen::NowPlaying;
    nav_focus_ = false;
    queue_offline_ = offline;
    queue_failures_ = 0;
    scheduleTrack();
}

void Ui::scheduleTrack() {
    player_.cancelPrepared();
    remembered_ = false;
    waiting_for_batch_ = false;
    queue_active_ = false;
    queue_pending_ = true;
    lyric_ = LyricDoc();
    lyric_mid_.clear();
    auto state = player_.state();
    if (state != PlayState::Idle && state != PlayState::Finished) {
        player_.stop();
        addCacheFromPlayer();
    }
}

void Ui::requestForYou() {
    if (!api_.loggedIn()) {
        for_you_pending_ = waiting_for_batch_ = false;
        return;
    }
    if (pending_kind_ == kTaskForYou) return;
    for_you_error_.clear();
    for_you_pending_ = busy_;
    if (busy_) return;
    launch(kTaskForYou);
    if (!busy_) {
        for_you_error_ = "无法启动推荐请求";
        waiting_for_batch_ = false;
    }
}

void Ui::clearForYou() {
    for_you_.clear();
    for_you_error_.clear();
    for_you_cursor_ = for_you_scroll_ = 0;
    for_you_pending_ = for_you_ready_ = waiting_for_batch_ = false;
    if (queue_.fromForYou()) {
        player_.stop();
        queue_ = PlayQueue((unsigned)svcGetSystemTick());
        queue_active_ = queue_pending_ = false;
        lyric_ = LyricDoc();
        lyric_mid_.clear();
    }
}

void Ui::advanceQueue(bool natural) {
    listening_.resume = 0;
    if (natural && sleep_.end) { stopQueue(); setStatus("已播完，定时停止"); return; }
    if (!queue_.needsBatch()) {
        queue_.advance(natural);
        if (natural && player_.playPrepared(queue_.current())) {
            lyric_ = {};
            lyric_mid_.clear();
            remembered_ = false;
            if (!busy_) doLoadLyric(queue_.current().mid);
            return;
        }
        scheduleTrack();
        return;
    }
    // The HTTP worker may still be serving a lyric, search or manual refresh.
    // Keep the transition pending until it can run without replacing that job.
    scheduleTrack();
    queue_pending_ = false;
    waiting_for_batch_ = true;
}

void Ui::trackFailed(const std::string &error) {
    queue_active_ = false;
    if (sleep_.end) { stopQueue(); setStatus(error); return; }
    ++queue_failures_;
    if (queue_.mode() == PlayMode::Single || queue_failures_ >= queue_.size() || queue_failures_ >= 5) {
        setStatus(error + "，已停止连播", 5);
        return;
    }
    setStatus(error + "，跳到下一首");
    advanceQueue(false);
}

void Ui::updateQueue() {
    if (queue_active_) {
        if (player_.finished()) {
            addCacheFromPlayer();
            queue_failures_ = 0;
            advanceQueue(true);
        } else if (player_.hasError()) {
            trackFailed(player_.error());
        }
    }
    if (waiting_for_batch_ && !busy_) {
        if (!for_you_ready_) {
            requestForYou();
            return;
        }
        queue_.select(for_you_, 0, true);
        for_you_ready_ = false;
        scheduleTrack();
    }
    // Leave pending selections intact until the shared HTTP worker is available.
    if (!queue_pending_ || busy_) return;
    queue_pending_ = false;
    const Song &song = queue_.current();
    verbosef("queue position=%zu count=%zu mode=%d", queue_.position()+1, queue_.size(), (int)queue_.mode());
    std::string path, ext;
    if (cacheFindAudio(song.mid, path, ext)) {
        player_.resumeAt(listening_.resume);
        player_.playFile(path, song);
        queue_active_ = true;
        doLoadLyric(song.mid);
    } else if (queue_offline_) {
        trackFailed("缓存文件不存在");
    } else {
        ignored_url_ = false;
        launch(kTaskSongUrl, "", &song);
    }
}

void Ui::doOpenLogin() {
    screen_ = Screen::Login;
    nav_focus_ = false;
    qr_rgba_.clear();
    qr_dim_ = 0;
    qr_sig_.clear();
    qr_state_ = 0;
    launch(kTaskQrCreate);
}

void Ui::doPollLogin() {
    if (qr_sig_.empty() || busy_) return;
    launch(kTaskQrCheck, qr_sig_);
}

void Ui::doLoadLyric(const std::string &mid) {
    if (mid.empty() || mid == lyric_mid_) return;
    lyric_mid_ = mid;
    launch(kTaskLyric, mid);
}

void Ui::doRecommend() {
    if (busy_) return;
    launch(kTaskRecommend);
}

void Ui::addCacheFromPlayer() {
    std::string path, ext;
    if (!player_.takeCacheEvent(path, ext)) return;
    Song s = player_.currentSong();
    if (s.mid.empty()) return;

    CacheEntry e;
    e.mid = s.mid;
    e.song_id = s.id;
    e.song_type = s.type;
    e.name = s.name;
    e.singer = s.singer;
    e.album = s.album;
    e.album_mid = s.album_mid;
    e.ext = ext;
    e.bytes = fileBytes(path.c_str());
    e.quality = ext == "flac" ? 0 : (player_.info().kbps > 220 ? 1 : 2);
    e.ts = std::time(nullptr);
    cache_.add(e);
    trimCache();
    cache_.save();
    if (screen_ == Screen::NowPlaying && cache_.has(s.mid)) setStatus("已缓存：" + s.name, 1.0);
}

namespace {
struct NavItem {
    Screen screen;
    const char *name;
};
constexpr NavItem kNavItems[] = {
    {Screen::Login, "扫码登录"}, {Screen::Home, "推荐"}, {Screen::ForYou, "猜你喜欢"},
    {Screen::Search, "搜索"}, {Screen::Playlists, "我的歌单"}, {Screen::Cache, "缓存"},
    {Screen::Settings, "设置"},
};
} // namespace

int Ui::navCount() const { return (int)std::size(kNavItems) - (api_.loggedIn() ? 1 : 0); }

void Ui::openScreen(int i) {
    int offset = api_.loggedIn() ? 1 : 0;
    if (i < 0 || i + offset >= (int)std::size(kNavItems)) return;
    const auto target = kNavItems[i + offset].screen;
    if (busy_ && (target == Screen::Playlists || target == Screen::Login)) {
        setStatus("正在加载，请稍后再试");
        return;
    }
    if (target == Screen::Login) {
        login_for_you_ = false;
        doOpenLogin();
        return;
    }
    screen_ = target;
    nav_focus_ = target == Screen::Home;
    switch (target) {
        case Screen::Home:
            if (!recommend_loaded_) doRecommend();
            break;
        case Screen::ForYou:
            if (api_.loggedIn() && for_you_.empty()) requestForYou();
            break;
        case Screen::Playlists: doLoadPlaylists(); break;
        case Screen::Cache: cache_cursor_ = 0; break;
        case Screen::Settings: settings_cursor_ = 0; break;
        default: break;
    }
}

// ---------------------------------------------------------------------------
// 输入
// ---------------------------------------------------------------------------

void Ui::handleInput() {
    padUpdate(&pad_);
    u64 down = padGetButtonsDown(&pad_);
    u64 held = padGetButtons(&pad_);

    const uint64_t now = svcGetSystemTick();
    const uint64_t freq = armGetSystemTickFreq();
    bool repeat = (now - last_repeat_tick_) > freq / 9;
    bool go_up = (down & HidNpadButton_Up) || ((held & HidNpadButton_Up) && repeat);
    bool go_dn = (down & HidNpadButton_Down) || ((held & HidNpadButton_Down) && repeat);
    bool go_lt = (down & HidNpadButton_Left) || ((held & HidNpadButton_Left) && repeat);
    bool go_rt = (down & HidNpadButton_Right) || ((held & HidNpadButton_Right) && repeat);

    if (panelInput(down,go_up,go_dn,go_lt,go_rt)) {
        if (go_up || go_dn || go_lt || go_rt) last_repeat_tick_ = now;
        return;
    }

    // 全局播放控制
    if ((down & HidNpadButton_Plus) || (screen_ == Screen::NowPlaying && (down & HidNpadButton_A))) {
        if (queue_.size() && !waiting_for_batch_ && !queue_active_ && !queue_pending_ && pending_kind_ != kTaskSongUrl) {
            queue_failures_ = 0;
            scheduleTrack();
        } else player_.togglePause();
    }
    if ((down & HidNpadButton_L) && player_.duration() > 0)
        { player_.cancelPrepared(); player_.seek(player_.position() - 10.0); }
    if ((down & HidNpadButton_R) && player_.duration() > 0)
        { player_.cancelPrepared(); player_.seek(player_.position() + 10.0); }
    if (down & HidNpadButton_ZL) player_.adjustVolume(-0.1f);
    if (down & HidNpadButton_ZR) player_.adjustVolume(+0.1f);

    // 左导航
    if (nav_focus_) {
        if (go_up) {
            if (nav_cursor_ > 0) --nav_cursor_;
            last_repeat_tick_ = now;
        }
        if (go_dn) {
            if (nav_cursor_ + 1 < navCount()) ++nav_cursor_;
            last_repeat_tick_ = now;
        }
        if (down & HidNpadButton_A) {
            openScreen(nav_cursor_);
            return;
        }
        // 首页按右键进入推荐网格
        if ((down & HidNpadButton_Right) && screen_ == Screen::Home && recommendationCount()) {
            nav_focus_ = false;
            last_repeat_tick_ = now;
            return;
        }
    }

    if (!nav_focus_) {
        handleContentInput(down, now, go_up, go_dn, go_lt, go_rt);
    }

    // 返回
    if (down & HidNpadButton_B) {
        switch (screen_) {
            case Screen::Home: break;
            case Screen::Results: screen_ = Screen::Search; nav_focus_ = false; break;
            case Screen::PlaylistSongs: screen_ = playlist_origin_; nav_focus_ = false; break;
            case Screen::NowPlaying: screen_ = player_origin_; nav_focus_ = false; break;
            case Screen::ForYou:
            case Screen::Settings:
            case Screen::Playlists:
            case Screen::Search:
            case Screen::Cache:
                screen_ = Screen::Home;
                nav_focus_ = true;
                break;
            case Screen::Login:
                screen_ = login_for_you_ ? Screen::ForYou : Screen::Settings;
                login_for_you_ = false;
                nav_focus_ = false;
                break;
        }
    }

    // X：切播放页 / 进设置
    if (down & HidNpadButton_X) {
        if (screen_ != Screen::Cache) {
            if (screen_ == Screen::NowPlaying) {
                screen_ = player_origin_;
                nav_focus_ = false;
            } else if (queue_.size()) {
                player_origin_ = screen_;
                screen_ = Screen::NowPlaying;
                nav_focus_ = false;
            } else {
                screen_ = Screen::Settings;
                nav_focus_ = false;
            }
        }
    }

    // Y：刷新 / 重输关键词
    if (down & HidNpadButton_Y) {
        if (screen_ == Screen::Results) {
            screen_ = Screen::Search;
            nav_focus_ = false;
        } else if (screen_ == Screen::Login && !busy_) {
            doOpenLogin();
        } else if (screen_ == Screen::ForYou) {
            requestForYou();
        } else if (screen_ == Screen::Playlists) {
            doLoadPlaylists();
        } else if (screen_ == Screen::Home) {
            recommend_loaded_ = false;
            doRecommend();
        }
    }
}

void Ui::handleContentInput(u64 down, uint64_t now, bool go_up, bool go_dn, bool go_lt, bool go_rt) {
    switch (screen_) {
        case Screen::Home: {
            if (go_lt) {
                if (!recommendationCount() || rec_cursor_ % kGridCols == 0)
                    nav_focus_ = true;
                else
                    --rec_cursor_;
                last_repeat_tick_ = now;
            }
            if (go_rt) {
                if (rec_cursor_ + 1 < recommendationCount()) ++rec_cursor_;
                last_repeat_tick_ = now;
            }
            if (go_up && rec_cursor_ - kGridCols >= 0) {
                rec_cursor_ -= kGridCols;
                last_repeat_tick_ = now;
            }
            if (go_dn && rec_cursor_ + kGridCols < recommendationCount()) {
                rec_cursor_ += kGridCols;
                last_repeat_tick_ = now;
            }
            if ((down & HidNpadButton_A) && rec_cursor_ < recommendationCount()) {
                if (!rec_playlists_.empty()) doLoadPlaylistSongs(rec_playlists_[rec_cursor_]);
                else startQueue(recommend_, rec_cursor_);
            }
            break;
        }
        case Screen::ForYou: {
            if (go_lt) nav_focus_ = true;
            if (go_up && for_you_cursor_ > 0) --for_you_cursor_;
            if (go_dn && for_you_cursor_ + 1 < (int)for_you_.size()) ++for_you_cursor_;
            if (go_up || go_dn) last_repeat_tick_ = now;
            if (down & HidNpadButton_A) {
                if (!api_.loggedIn()) {
                    if (busy_) {
                        setStatus("正在加载，请稍后再试");
                        break;
                    }
                    login_for_you_ = true;
                    doOpenLogin();
                } else if (!for_you_.empty()) {
                    startQueue(for_you_, for_you_cursor_);
                } else requestForYou();
            }
            break;
        }
        case Screen::Results: {
            if (go_up) {
                if (result_cursor_ > 0) --result_cursor_;
                last_repeat_tick_ = now;
            }
            if (go_dn && result_cursor_ + 1 < (int)results_.size()) {
                ++result_cursor_;
                last_repeat_tick_ = now;
            }
            if (go_lt) nav_focus_ = true;
            if ((down & HidNpadButton_A) && result_cursor_ < (int)results_.size())
                startQueue(results_, result_cursor_);
            break;
        }
        case Screen::Playlists: {
            if (go_up && pl_cursor_ > 0) --pl_cursor_;
            if (go_dn && pl_cursor_ + 1 < (int)playlists_.size()) ++pl_cursor_;
            if (go_up || go_dn) last_repeat_tick_ = now;
            if (go_lt) nav_focus_ = true;
            if ((down & HidNpadButton_A) && pl_cursor_ < (int)playlists_.size())
                doLoadPlaylistSongs(playlists_[pl_cursor_]);
            break;
        }
        case Screen::PlaylistSongs: {
            if (go_up && pl_song_cursor_ > 0) --pl_song_cursor_;
            if (go_dn && pl_song_cursor_ + 1 < (int)pl_songs_.size()) ++pl_song_cursor_;
            if (go_up || go_dn) last_repeat_tick_ = now;
            if (go_lt) nav_focus_ = true;
            if ((down & HidNpadButton_A) && pl_song_cursor_ < (int)pl_songs_.size())
                startQueue(pl_songs_, pl_song_cursor_);
            break;
        }
        case Screen::Cache: {
            const int n = (int)cache_.entries().size();
            if (go_up && cache_cursor_ > 0) --cache_cursor_;
            if (go_dn && cache_cursor_ + 1 < n) ++cache_cursor_;
            if (go_up || go_dn) last_repeat_tick_ = now;
            if (go_lt) nav_focus_ = true;
            if (down & HidNpadButton_X) {
                if (cache_cursor_ < n) {
                    CacheEntry e = cache_.entries()[cache_cursor_];
                    if (e.mid == player_.currentSong().mid && player_.state() != PlayState::Idle) {
                        setStatus("正在播放这首，先换一首再删");
                    } else {
                        cache_.remove(e.mid);
                        cache_.save();
                        if (cache_cursor_ >= (int)cache_.entries().size())
                            cache_cursor_ = std::max(0, (int)cache_.entries().size() - 1);
                        setStatus("已删除：" + (e.name.empty() ? e.mid : e.name));
                    }
                }
            }
            if ((down & HidNpadButton_A) && cache_cursor_ < n) {
                std::vector<Song> songs;
                for (auto &e : cache_.entries()) {
                    Song s;
                    s.mid = e.mid;
                    s.id = e.song_id;
                    s.type = e.song_type;
                    s.name = e.name;
                    s.singer = e.singer;
                    s.album = e.album;
                    s.album_mid = e.album_mid;
                    songs.push_back(std::move(s));
                }
                startQueue(songs, cache_cursor_, true);
            }
            if (down & HidNpadButton_Y) {
                if (!cache_.entries().empty()) {
                    if (queue_active_) { setStatus("请先停止播放再清空缓存"); break; }
                    cache_.clearAudio();
                    cache_.save();
                    cache_cursor_ = 0;
                    setStatus("缓存已清空");
                }
            }
            break;
        }
        case Screen::Settings: {
            if (go_up && settings_cursor_ > 0) --settings_cursor_;
            if (go_dn && settings_cursor_ + 1 < 8) ++settings_cursor_;
            if (go_up || go_dn) last_repeat_tick_ = now;
            if (go_lt) nav_focus_ = true;
            if (down & HidNpadButton_A) {
                if (busy_ && settings_cursor_ <= 2) {
                    setStatus("正在加载，请稍后再试");
                    break;
                }
                switch (settings_cursor_) {
                    case 0: {
                        if (api_.loggedIn()) {
                            saveProfile();
                            clearForYou();
                            api_.logout();
                            loadProfile();
                            api_.saveSession("sdmc:/switch/qqmusic/cookies.txt");
                            recommend_loaded_ = false;
                            recommend_.clear();
                            rec_playlists_.clear();
                            rec_error_.clear();
                            rec_cursor_ = 0;
                            playlists_.clear();
                            pl_songs_.clear();
                            setStatus("已退出登录");
                        } else {
                            doOpenLogin();
                        }
                        break;
                    }
                    case 1: {
                        Quality q = player_.quality();
                        q = q == Quality::Lossless ? Quality::High
                            : q == Quality::High   ? Quality::Standard
                                                   : Quality::Lossless;
                        player_.cancelPrepared();
                        player_.setQuality(q);
                        FILE *f = fopen("sdmc:/switch/qqmusic/quality.txt", "wb");
                        if (f) {
                            fprintf(f, "%d", (int)q);
                            fclose(f);
                        }
                        setStatus(std::string("音质：") + qualityLabel(q));
                        break;
                    }
                    case 2:
                        saveProfile();
                        clearForYou();
                        api_.loadSession("sdmc:/switch/qqmusic/cookies.txt");
                        loadProfile();
                        setStatus(api_.loggedIn() ? "cookies.txt 已重新加载"
                                                  : "cookies.txt 里没有有效 cookie");
                        break;
                    case 3:
                        covers_.shutdown();
                        covers_.init(renderer_);
                        setStatus("封面缓存已刷新");
                        break;
                    case 4:
                        setStatus("日志：sdmc:/switch/qqmusic/logs/app.log");
                        break;
                    case 5: {
                        int64_t free_b = diskFreeBytes("sdmc:/");
                        setStatus("SD 剩余 " + sizeText(free_b) + " / 缓存 " +
                                  sizeText(cache_.totalBytes()));
                        break;
                    }
                    case 6: {
                        bool enable = !verboseEnabled();
                        if (!setVerboseLog(enable)) {
                            setStatus("日志写入失败，请检查 SD 卡");
                            break;
                        }
                        verbosef("session logged_in=%d", (int)api_.loggedIn());
                        setStatus(enable ? "详细日志已开启：switch/qqmusic/logs/verbose.log"
                                         : "详细日志已关闭，文件已保留");
                        break;
                    }
                    case 7: quit_ = true; break;
                    default: break;
                }
            }
            break;
        }
        case Screen::NowPlaying:
            if (down & HidNpadButton_Y) {
                player_.cancelPrepared();
                queue_.cycleMode();
                if (waiting_for_batch_) advanceQueue(true);
            }
            if (queue_.size() && (down & (HidNpadButton_Left | HidNpadButton_Right))) {
                queue_failures_ = 0;
                if (down & HidNpadButton_Left) {
                    listening_.resume = 0;
                    queue_.previous();
                    scheduleTrack();
                } else advanceQueue(false);
            }
            break;
        case Screen::Login:
        case Screen::Search:
            if (go_lt) nav_focus_ = true;
            if (screen_ == Screen::Search && (down & HidNpadButton_A)) {
                SwkbdConfig kbd;
                if (R_SUCCEEDED(swkbdCreate(&kbd, 0))) {
                    swkbdConfigMakePresetDefault(&kbd);
                    swkbdConfigSetType(&kbd, SwkbdType_All);
                    swkbdConfigSetDicFlag(&kbd, 1);
                    swkbdConfigSetReturnButtonFlag(&kbd, 0);
                    swkbdConfigSetStringLenMax(&kbd, 60);
                    swkbdConfigSetOkButtonText(&kbd, "搜索");
                    swkbdConfigSetGuideText(&kbd, "搜索歌曲 / 歌手 / 专辑");
                    char buf[256] = {0};
                    if (keyword_.size() < sizeof(buf))
                        strncpy(buf, keyword_.c_str(), sizeof(buf) - 1);
                    swkbdConfigSetInitialText(&kbd, buf);
                    char out[256] = {0};
                    Result rc = swkbdShow(&kbd, out, sizeof(out));
                    swkbdClose(&kbd);
                    if (R_SUCCEEDED(rc)) {
                        keyword_ = trim(out);
                        if (!keyword_.empty()) doSearch();
                    }
                }
            }
            break;
        default: break;
    }
}

// ---------------------------------------------------------------------------
// 主循环
// ---------------------------------------------------------------------------

void Ui::frame() {
    handleInput();
    syncDisplay();
    pollAsync();
    if (search_pending_ && !busy_) {
        search_pending_ = false;
        if (screen_ == Screen::Search) doSearch();
    }
    tickListening();
    addCacheFromPlayer();
    updateQueue();
    if (for_you_pending_ && !busy_) {
        for_you_pending_ = false;
        if (screen_ == Screen::ForYou || waiting_for_batch_) requestForYou();
    }
    covers_.pump();

    if (screen_ == Screen::Login && qr_state_ < 2 && !busy_ && nowSeconds() >= qr_next_poll_)
        doPollLogin();

    // 首页第一次进来就把推荐拉起来
    if (screen_ == Screen::Home && !recommend_loaded_ && !busy_ && api_.loggedIn()) {
        recommend_loaded_ = true;
        doRecommend();
    }

    if (sync_likes_ && !busy_ && !queue_pending_ && !waiting_for_batch_ &&
        (screen_ == Screen::NowPlaying || screen_ == Screen::ForYou || screen_ == Screen::Results ||
         screen_ == Screen::PlaylistSongs)) {
        sync_likes_ = false;
        launch(kTaskLikes);
    }
    if (panel_ != Panel::Closed) drawPanel();
    else if (screen_ == Screen::NowPlaying && queue_.size()) {
        drawNowPlaying();
    } else {
        fillRect(0, 0, kScreenW, kScreenH, kBg);
        drawNav();
        switch (screen_) {
            case Screen::Home: drawHome(); break;
            case Screen::Search: drawSearch(); break;
            case Screen::Results: drawResults(); break;
            case Screen::ForYou: drawForYou(); break;
            case Screen::Playlists: drawPlaylists(); break;
            case Screen::PlaylistSongs: drawPlaylistSongs(); break;
            case Screen::Cache: drawCache(); break;
            case Screen::Login: drawLogin(); break;
            case Screen::Settings: drawSettings(); break;
            default: break;
        }
        drawFooterPlayer();
    }

    drawStatus();
    SDL_RenderPresent(renderer_);
}

// ---------------------------------------------------------------------------
// 复用构件
// ---------------------------------------------------------------------------

void Ui::drawNav() {
    fillRect(0, 0, kNavW, kScreenH, kNav);

    auto *brand = hd_ && brand_hd_ ? brand_hd_ : brand_;
    if (brand) {
        SDL_Rect dst = pixels(20, 24, 40, 40);
        SDL_RenderCopy(renderer_, brand, nullptr, &dst);
        maskCorner(dst.x, dst.y, dst.w, px(10), kNav);
    }
    text(brand ? 70 : 20, 32, "QQ音乐", kText, font_m_);

    int y = 104;
    const int offset = api_.loggedIn() ? 1 : 0;
    for (int i = 0; i + offset < (int)std::size(kNavItems); ++i) {
        bool sel = nav_focus_ && i == nav_cursor_;
        if (sel) {
            fillRoundRect(14, y, kNavW - 28, 52, 12, kPanelHi);
            fillRoundRect(14, y + 14, 3, 24, 2, kAccent);
        }
        // 高亮当前屏幕对应的导航项（即使焦点在内容区）
        const auto &item = kNavItems[i + offset];
        Screen activeScreen = screen_ == Screen::Results ? Screen::Search :
                              screen_ == Screen::PlaylistSongs ? playlist_origin_ : screen_;
        bool active = item.screen == activeScreen;
        const char *label = item.name;
        Color c = sel ? kText : (active ? kAccent : kSub);
        text(36, y + 15, label, c, font_m_);
        y += 56;
    }

    // 底部：音量 + 版本
    int by = kScreenH - 96;
    fillRect(24, by - 18, kNavW - 48, 1, kPanelHi);
    char vol[32];
    snprintf(vol, sizeof(vol), "音量 %d%%", (int)(player_.volume() * 100));
    text(24, by, vol, kDim, font_xs_);
    text(24, by + 22, "ZL / ZR 调节", kDim, font_xs_);
    text(24, by + 46, hd_ ? "v0.7.0-dev  ·  1080p" : "v0.7.0-dev  ·  720p", kSub, font_xs_);
}

void Ui::drawTopBar(const std::string &title) {
    fillRect(kNavW, 0, kScreenW - kNavW, kTopH, kBg);
    text(kNavW + kPadX, 20, title, kText, font_l_);

    text(785,26,"− 播放选项    R3 喜欢    " + sleepText(),kSub,font_xs_);
    std::string who = api_.loggedIn() ? "已登录" : "未登录";
    Color dot = api_.loggedIn() ? kAccent : kWarn;
    int right = kScreenW - kPadX;
    int tw = textW(who, font_xs_);
    fillCircle(right - tw - 14, 34, 4, dot);
    text(right - tw, 26, who, kSub, font_xs_);
}

void Ui::drawPlayGlyph(int cx, int cy, bool playing) {
    fillCircle(cx, cy, 22, kAccent);
    if (playing) {
        fillRoundRect(cx - 7, cy - 9, 5, 18, 2, Color{12, 12, 14});
        fillRoundRect(cx + 2, cy - 9, 5, 18, 2, Color{12, 12, 14});
    } else {
        const int width = px(16);
        for (int dx = 0; dx <= width; ++dx) {
            int half = (px(10) * (width - dx) + width/2) / width;
            fillPixels({px(cx - 6) + dx, px(cy) - half, 1, 2*half + 1}, Color{12, 12, 14});
        }
    }
}

void Ui::drawCover(int x, int y, int size, const std::string &key, const std::string &url,
                   bool largeAlbum) {
    SDL_Texture *tex = nullptr;
    if (largeAlbum && hd_ && !key.empty()) {
        auto high = "hd500_" + key;
        tex = covers_.get(high);
        if (!tex) covers_.request(high, QQMusicApi::coverUrl(key, 500));
    }
    // Keep the existing thumbnail visible during the upgrade or if it fails.
    if (!tex && !key.empty()) {
        tex = covers_.get(key);
        if (!tex && !url.empty()) covers_.request(key, url);
    }
    if (tex) {
        SDL_Rect dst = pixels(x, y, size, size);
        SDL_RenderCopy(renderer_, tex, nullptr, &dst);
    } else {
        fillRoundRect(x, y, size, size, 6, kPanelHi);
        int cx = x + size / 2, cy = y + size / 2;
        int r = size / 6;
        fillCircle(cx - r / 2, cy + r / 2, r / 2 + 2, kDim);
        fillRect(cx - r / 2 + r / 2 + 2, cy - r, 3, r + r / 2 + 2, kDim);
        fillRect(cx - r / 2 + r / 2 + 2, cy - r, r / 2 + 2, 3, kDim);
    }
}

void Ui::drawStatus() {
    if (status_.empty() || nowSeconds() > status_until_) return;
    int w = textW(status_, font_s_);
    int pad = 22;
    int bw = w + pad * 2;
    if (bw > kScreenW - 80) bw = kScreenW - 80;
    int x = (kScreenW - bw) / 2;
    int y = kScreenH - 150;
    fillRoundRect(x + 2, y + 3, bw, 44, 22, Color{0, 0, 0, 120});
    fillRoundRect(x, y, bw, 44, 22, kPanelHi);
    textClip(x + pad, y + 11, bw - pad * 2, status_, kText, font_s_);
}

void Ui::drawProgress(int x, int y, int width, int height, int played, int buffered) {
    const int radius = (height+1)/2;
    fillRoundRect(x,y,width,height,radius,kPanelHi);
    if (buffered > played) fillRoundRect(x,y,buffered,height,radius,kDim);
    fillRoundRect(x,y,played,height,radius,kAccent);
    fillCircle(x+played,y+height/2,height+1,kAccent);
}

void Ui::drawFooterPlayer() {
    int top = kScreenH - kFooterH;
    fillRect(kNavW, top, kScreenW - kNavW, kFooterH, kPanel);
    fillRect(kNavW, top, kScreenW - kNavW, 1, kPanelHi);

    Song s = player_.currentSong();
    bool has = player_.state() != PlayState::Idle;

    // 封面 + 曲名
    int cx = kNavW + 24;
    if (has && !s.album_mid.empty())
        drawCover(cx, top + 18, 56, s.album_mid, QQMusicApi::coverUrl(s.album_mid));
    else
        drawCover(cx, top + 18, 56, "", "");

    std::string name = has ? (s.name.empty() ? "未知曲目" : s.name) : "未在播放";
    std::string singer = has ? s.singer : "选一首歌开始";
    textClip(cx + 72, top + 20, 300, name, has ? kText : kSub, font_s_);
    textClip(cx + 72, top + 46, 300, singer, kSub, font_xs_);

    // 进度
    int bar_x = kNavW + 420;
    int bar_w = 366;
    int bar_y = top + 46;
    double pos = player_.position(), dur = player_.duration();
    const double ratio = dur > 0 ? std::clamp(pos/dur,0.,1.) : 0.;
    drawProgress(bar_x,bar_y,bar_w,4,int(bar_w*ratio),
                 has ? int(bar_w*player_.bufferedRatio()) : 0);
    text(bar_x, top + 18, formatMs((int64_t)(pos * 1000)), kDim, font_xs_);
    text(bar_x + bar_w - textW(formatMs((int64_t)(dur * 1000)), font_xs_), top + 18,
         formatMs((int64_t)(dur * 1000)), kDim, font_xs_);

    // 控制按钮
    int by = top + 46;
    int center = bar_x + bar_w + 92;
    for (int dir : {-1, 1}) {
        int x = center + 52 * dir;
        fillCircle(x, by, 14, kPanelHi);
        fillRect(x + dir * 6 - 1, by - 6, 2, 13, kSub);
        for (int dx = 0; dx <= 9; ++dx) {
            int half = 6 * (9 - dx) / 9;
            fillRect(x + dir * (dx - 5), by - half, 1, 2 * half + 1, kSub);
        }
    }
    drawPlayGlyph(center, by, player_.state() == PlayState::Playing);

    textClip(bar_x + bar_w + 168, by - 10, 90, has ? player_.info().kind : "", kDim, font_xs_);
}

// ---------------------------------------------------------------------------
// 首页
// ---------------------------------------------------------------------------

void Ui::drawHome() {
    drawTopBar("推荐");

    int x0 = kNavW + kPadX;
    int y0 = kTopH + 16;
    int w = kScreenW - kNavW - kPadX * 2;

    // 正在播放 / 欢迎卡
    Song s = player_.currentSong();
    bool has = player_.state() != PlayState::Idle;
    fillRoundRect(x0, y0, w, 132, 14, kPanel);
    if (has && !s.album_mid.empty())
        drawCover(x0 + 16, y0 + 14, 104, s.album_mid, QQMusicApi::coverUrl(s.album_mid));
    else
        drawCover(x0 + 16, y0 + 14, 104, "", "");

    textClip(x0 + 140, y0 + 26, w - 300, has ? s.name : "欢迎使用 QQ 音乐", kText, font_l_);
    textClip(x0 + 140, y0 + 66, w - 300, has ? s.singer + " · " + s.album : "扫码登录后可看推荐歌单与我的歌单",
             kSub, font_s_);
    text(x0 + 140, y0 + 96,
         has ? (player_.state() == PlayState::Playing ? "正在播放" : "已暂停") : "ZR 音量 · Plus 暂停 · X 播放页",
         kDim, font_xs_);

    // 右侧按钮提示
    text(x0 + w - 150, y0 + 50, has ? "X 打开播放页" : "设置里扫码登录", kAccent, font_xs_);

    int gy = y0 + 152;
    bool playlists = !rec_playlists_.empty();
    int total = recommendationCount();
    text(x0, gy, playlists || !total ? "推荐歌单" : "推荐单曲", kText, font_m_);
    std::string hint = "Y 刷新";
    if (total) hint = std::to_string(rec_cursor_ + 1) + " / " + std::to_string(total) +
                      (playlists ? "    A 打开    " : "    A 播放    ") + hint;
    text(x0 + w - textW(hint, font_xs_), gy + 6, hint, kDim, font_xs_);
    gy += 40;
    if (!total) {
        fillRoundRect(x0, gy, w, 180, 14, kPanelSoft);
        std::string message = pending_kind_ == kTaskRecommend ? "正在获取推荐歌单…" :
            !rec_error_.empty() ? rec_error_ + "，按 Y 重试" :
            api_.loggedIn() ? "按 Y 加载推荐歌单" : "登录后查看推荐歌单";
        textCenter(x0 + w / 2, gy + 76, message, kSub, font_s_);
        return;
    }

    // A full row of square covers fits between the welcome panel and the player.
    const int card_w = (w - (kGridCols - 1) * kGridGap) / kGridCols;
    int start = rec_cursor_ / kGridCols * kGridCols;
    for (int i = start; i < total && i < start + kGridCols; ++i) {
        int cx = x0 + (i - start) * (card_w + kGridGap);
        bool sel = !nav_focus_ && i == rec_cursor_;
        if (sel) fillRoundRect(cx - 6, gy - 6, card_w + 12, card_w + 66, 14, kPanelHi);
        if (playlists) {
            const auto &pl = rec_playlists_[i];
            drawCover(cx, gy, card_w, "pl_" + pl.dissid, QQMusicApi::normalizeCoverUrl(pl.cover));
        } else {
            const auto &mid = recommend_[i].album_mid;
            drawCover(cx, gy, card_w, mid, QQMusicApi::coverUrl(mid));
        }
        std::string name = playlists ? rec_playlists_[i].name : recommend_[i].name;
        std::string subtitle = playlists ? rec_playlists_[i].creator : recommend_[i].singer;
        if (playlists && rec_playlists_[i].song_count > 0)
            subtitle = std::to_string(rec_playlists_[i].song_count) + " 首  " + subtitle;
        textClip(cx, gy + card_w + 8, card_w, name, sel ? kAccent : kText, font_s_);
        textClip(cx, gy + card_w + 32, card_w, subtitle, kSub, font_xs_);
    }
    text(x0, gy + card_w + 84, "左右选择   上下换行", kSub, font_xs_);
}

// ---------------------------------------------------------------------------
// 搜索 / 结果
// ---------------------------------------------------------------------------

void Ui::drawSearch() {
    drawTopBar("搜索");

    int x0 = kNavW + kPadX;
    int y0 = kTopH + 28;
    int w = kScreenW - kNavW - kPadX * 2;

    fillRoundRect(x0, y0, w, 62, 31, kPanel);
    fillCircle(x0 + 34, y0 + 31, 11, kDim);
    fillCircle(x0 + 34, y0 + 31, 7, kPanel);
    fillRect(x0 + 41, y0 + 38, 12, 3, kDim);
    textClip(x0 + 62, y0 + 18, w - 180,
             keyword_.empty() ? "搜索歌曲 / 歌手 / 专辑" : keyword_, keyword_.empty() ? kDim : kText,
             font_m_);
    text(x0 + w - 130, y0 + 20, "A 输入关键词", kAccent, font_xs_);

    int ty = y0 + 100;
    text(x0, ty, "提示", kText, font_m_);
    const char *tips[] = {
        "在系统键盘上切换输入语言，可输入中文、日文等",
        "按 A 从选中歌曲开始连播本次搜索结果，播放页按 Y 切换模式",
        "Plus 暂停 / L R 快退快进 10 秒 / ZL ZR 音量",
        "缓存页可以单首删除，也可以一次清空",
        "如果没有登录，只能在搜索结果里播放免费曲目",
    };
    int yy = ty + 40;
    for (const char *t : tips) {
        fillCircle(x0 + 5, yy + 10, 3, kAccent);
        text(x0 + 20, yy, t, kSub, font_s_);
        yy += 34;
    }
}

void Ui::drawForYou() {
    drawTopBar("猜你喜欢  ·  For You");
    int x = kNavW + kPadX, w = kScreenW - kNavW - kPadX * 2;
    const bool loading = for_you_pending_ || pending_kind_ == kTaskForYou;
    const bool logged = api_.loggedIn();
    fillRoundRect(x, kTopH + 10, w, 86, 14, kPanel);
    int cx = x + 46, cy = kTopH + 53;
    fillCircle(cx, cy, 27, kAccent);
    for (int i = -2; i <= 2; ++i) {
        int half = 15 - std::abs(i) * 5;
        fillRoundRect(cx + i * 7 - 2, cy - half, 4, half * 2, 2, kBg);
    }
    text(x + 90, cy - 26, "你的私人电台", kText, font_m_);
    text(x + 90, cy + 5, logged ? "选歌开始播放，连续推荐模式下自动换一批" : "登录后获取 QQ 音乐为你挑选的歌曲",
         kSub, font_s_);
    text(x + w - 148, cy - 11, !logged ? "A 扫码登录" : loading ? "正在加载…" : "Y 换一批", kAccent, font_s_);
    if (!logged) return;
    if (for_you_.empty()) {
        textCenter(x + w/2, 320, loading ? "正在获取个性化推荐…" : for_you_error_ + "，按 Y 重试",
                   kSub, font_s_);
        return;
    }
    drawSongRows(for_you_, for_you_cursor_, for_you_scroll_, kTopH + 116);
    std::string hint = std::to_string(for_you_cursor_ + 1) + " / " + std::to_string(for_you_.size()) +
                       "    A 播放    Y 换一批    B 返回";
    if (!for_you_error_.empty()) hint += "       " + for_you_error_;
    textClip(x, kScreenH - kFooterH - 30, w, hint, kSub, font_xs_);
}

void Ui::drawResults() {
    drawTopBar("搜索：" + keyword_);
    if (results_.empty()) {
        textCenter(kNavW + (kScreenW - kNavW) / 2, kTopH + 132, busy_ ? "正在搜索…" : "没有结果",
                   kSub, font_m_);
        return;
    }
    drawSongRows(results_, result_cursor_, result_scroll_, kTopH + 12);
    std::string foot = std::to_string(result_cursor_ + 1) + " / " +
                       std::to_string(results_.size()) + "   A 播放   ← 返回导航";
    text(kNavW + kPadX, kScreenH - kFooterH - 24, foot, kDim, font_xs_);
}

void Ui::drawSongRows(const std::vector<Song> &songs, int cursor, int &scroll, int y0) {
    int x0 = kNavW + kPadX;
    int w = kScreenW - kNavW - kPadX * 2;
    int visible = std::max(1, (kScreenH - kFooterH - y0 - 34) / kRowH);
    if (cursor < scroll) scroll = cursor;
    if (cursor >= scroll + visible) scroll = cursor - visible + 1;
    for (int i = scroll; i < (int)songs.size() && i < scroll + visible; ++i) {
        int ry = y0 + (i - scroll) * kRowH;
        bool sel = !nav_focus_ && i == cursor;
        if (sel) {
            fillRoundRect(x0 - 10, ry, w + 20, kRowH - 8, 10, kPanelHi);
            fillRoundRect(x0 - 10, ry + 12, 3, kRowH - 32, 2, kAccent);
        }

        const Song &s = songs[i];
        int cover = 44;
        if (!s.album_mid.empty())
            drawCover(x0 + 4, ry + 6, cover, s.album_mid, QQMusicApi::coverUrl(s.album_mid));
        else
            drawCover(x0 + 4, ry + 6, cover, "", "");

        textClip(x0 + 62, ry + 8, w - 420, s.name, kText, font_s_);
        textClip(x0 + 62, ry + 32, w - 420, s.singer + " · " + s.album, kSub, font_xs_);

        std::string dur = formatMs(s.duration_ms);
        text(x0 + w - 90, ry + 20, dur, kDim, font_xs_);
        if (s.has_lossless) text(x0 + w - 150, ry + 22, "SQ", kGold, font_xs_);
        if (liked_.count(s.mid)) text(x0+w-260,ry+20,"喜欢",kWarn,font_xs_);
        if (cache_.has(s.mid)) text(x0 + w - 200, ry + 22, "离线", kAccent, font_xs_);
    }
}

// ---------------------------------------------------------------------------
// 歌单
// ---------------------------------------------------------------------------

void Ui::drawPlaylists() {
    drawTopBar("我的歌单");

    int x0 = kNavW + kPadX;
    int y0 = kTopH + 12;
    int w = kScreenW - kNavW - kPadX * 2;

    if (playlists_.empty()) {
        textCenter(kNavW + (kScreenW - kNavW) / 2, y0 + 120,
                   busy_ ? "正在读取歌单…" : "没有歌单，Y 重新加载", kSub, font_m_);
        return;
    }

    int list_h = kScreenH - kFooterH - y0 - 12;
    int visible = list_h / kRowH;
    int scroll = 0;
    if (pl_cursor_ >= visible) scroll = pl_cursor_ - visible + 1;

    for (int i = scroll; i < (int)playlists_.size() && i < scroll + visible; ++i) {
        int ry = y0 + (i - scroll) * kRowH;
        bool sel = !nav_focus_ && i == pl_cursor_;
        if (sel) {
            fillRoundRect(x0 - 10, ry, w + 20, kRowH - 8, 10, kPanelHi);
            fillRoundRect(x0 - 10, ry + 12, 3, kRowH - 32, 2, kAccent);
        }
        const Playlist &pl = playlists_[i];
        std::string url = QQMusicApi::normalizeCoverUrl(pl.cover, 150);
        if (!url.empty())
            drawCover(x0 + 4, ry + 6, 44, pl.dissid, url);
        else
            drawCover(x0 + 4, ry + 6, 44, "", "");

        textClip(x0 + 62, ry + 8, w - 300, pl.name, kText, font_s_);
        textClip(x0 + 62, ry + 32, w - 300, std::to_string(pl.song_count) + " 首 · " + pl.creator,
                 kSub, font_xs_);
    }
}

void Ui::drawPlaylistSongs() {
    drawTopBar(selected_playlist_.name.empty() ? "歌单" : selected_playlist_.name);

    int x0 = kNavW + kPadX;
    int y0 = kTopH + 12;
    int w = kScreenW - kNavW - kPadX * 2;
    int list_h = kScreenH - kFooterH - y0 - 12;
    int visible = list_h / kRowH;
    if (visible < 1) visible = 1;

    if (pl_song_cursor_ < pl_song_scroll_) pl_song_scroll_ = pl_song_cursor_;
    if (pl_song_cursor_ >= pl_song_scroll_ + visible)
        pl_song_scroll_ = pl_song_cursor_ - visible + 1;

    if (pl_songs_.empty()) {
        textCenter(kNavW + (kScreenW - kNavW) / 2, y0 + 120,
                   busy_ ? "正在读取…" : "歌单为空", kSub, font_m_);
        return;
    }

    for (int i = pl_song_scroll_; i < (int)pl_songs_.size() && i < pl_song_scroll_ + visible; ++i) {
        int ry = y0 + (i - pl_song_scroll_) * kRowH;
        bool sel = !nav_focus_ && i == pl_song_cursor_;
        if (sel) {
            fillRoundRect(x0 - 10, ry, w + 20, kRowH - 8, 10, kPanelHi);
            fillRoundRect(x0 - 10, ry + 12, 3, kRowH - 32, 2, kAccent);
        }
        const Song &s = pl_songs_[i];
        if (!s.album_mid.empty())
            drawCover(x0 + 4, ry + 6, 44, s.album_mid, QQMusicApi::coverUrl(s.album_mid));
        else
            drawCover(x0 + 4, ry + 6, 44, "", "");

        textClip(x0 + 62, ry + 8, w - 420, s.name, kText, font_s_);
        textClip(x0 + 62, ry + 32, w - 420, s.singer, kSub, font_xs_);
        text(x0 + w - 90, ry + 20, formatMs(s.duration_ms), kDim, font_xs_);
        if (liked_.count(s.mid)) text(x0+w-260,ry+20,"喜欢",kWarn,font_xs_);
        if (cache_.has(s.mid)) text(x0 + w - 160, ry + 22, "离线", kAccent, font_xs_);
    }
}

// ---------------------------------------------------------------------------
// 缓存页
// ---------------------------------------------------------------------------

void Ui::drawCache() {
    drawTopBar("缓存");

    int x0 = kNavW + kPadX;
    int y0 = kTopH + 12;
    int w = kScreenW - kNavW - kPadX * 2;
    int list_h = kScreenH - kFooterH - y0 - 52;
    int visible = list_h / kRowH;
    if (visible < 1) visible = 1;

    const auto &list = cache_.entries();
    if (cache_cursor_ >= (int)list.size()) cache_cursor_ = std::max(0, (int)list.size() - 1);

    int scroll = 0;
    if (cache_cursor_ >= visible) scroll = cache_cursor_ - visible + 1;

    if (list.empty()) {
        textCenter(kNavW + (kScreenW - kNavW) / 2, y0 + 100, "还没有缓存", kSub, font_m_);
        textCenter(kNavW + (kScreenW - kNavW) / 2, y0 + 140,
                   "播放过的歌会自动存到 sdmc:/switch/qqmusic/cache/audio", kDim, font_s_);
    }

    for (int i = scroll; i < (int)list.size() && i < scroll + visible; ++i) {
        int ry = y0 + (i - scroll) * kRowH;
        bool sel = !nav_focus_ && i == cache_cursor_;
        if (sel) {
            fillRoundRect(x0 - 10, ry, w + 20, kRowH - 8, 10, kPanelHi);
            fillRoundRect(x0 - 10, ry + 12, 3, kRowH - 32, 2, kAccent);
        }
        const CacheEntry &e = list[i];
        std::string url =
            e.album_mid.empty() ? "" : QQMusicApi::coverUrl(e.album_mid);
        if (!url.empty())
            drawCover(x0 + 4, ry + 6, 44, e.album_mid, url);
        else
            drawCover(x0 + 4, ry + 6, 44, "", "");

        textClip(x0 + 62, ry + 8, w - 380, e.name.empty() ? e.mid : e.name, kText, font_s_);
        textClip(x0 + 62, ry + 32, w - 380, e.singer + " · " + e.album, kSub, font_xs_);
        text(x0 + w - 210, ry + 22, e.ext == "flac" ? "无损" : e.ext == "mp3" ? (e.quality == 1 ? "320K" : "MP3") : "AAC", kGold, font_xs_);
        text(x0 + w - 150, ry + 22, sizeText(e.bytes), kDim, font_xs_);
        text(x0 + w - 66, ry + 22, e.ext == "flac" ? "FLAC" : "MP3", kDim, font_xs_);
    }

    // 底部统计
    int64_t free_b = diskFreeBytes("sdmc:/");
    std::string stat = "共 " + std::to_string(list.size()) + " 首 · " +
                       sizeText(cache_.totalBytes()) + " · SD 剩余 " + sizeText(free_b);
    text(x0, kScreenH - kFooterH - 74, stat, kSub, font_s_);
    text(x0, kScreenH - kFooterH - 44, "A 离线播放   X 删除选中   Y 清空全部   ← 返回导航", kDim, font_xs_);
}

// ---------------------------------------------------------------------------
// 登录
// ---------------------------------------------------------------------------

void Ui::drawLogin() {
    fillRect(0, 0, kScreenW, kScreenH, kBg);
    fillRect(0, 0, kScreenW, 4, kAccent);

    text(kPadX, 56, "扫码登录", kText, font_xl_);
    text(kPadX, 118, "用手机 QQ 扫右侧二维码，和登录 QQ 音乐 App 一样", kSub, font_s_);

    // 二维码
    int qx = 96, qy = 190, qs = 340;
    fillRoundRect(qx - 16, qy - 16, qs + 32, qs + 32, 20, Color{250, 250, 252});
    if (qr_dim_ > 0 && !qr_rgba_.empty()) {
        SDL_Texture *tex =
            SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC,
                              qr_dim_, qr_dim_);
        if (tex) {
            SDL_UpdateTexture(tex, nullptr, qr_rgba_.data(), qr_dim_ * 4);
            SDL_Rect dst = pixels(qx, qy, qs, qs);
            SDL_RenderCopy(renderer_, tex, nullptr, &dst);
            SDL_DestroyTexture(tex);
        }
    } else {
        textCenter(qx + qs / 2, qy + qs / 2 - 12, busy_ ? "正在获取二维码…" : "初始化中…", kSub,
                   font_s_);
    }

    // 右侧状态
    int tx = 520;
    const char *state_txt = "等待扫码";
    Color state_col = kSub;
    if (qr_state_ == 1) {
        state_txt = "已扫码，请在手机上确认";
        state_col = kAccent;
    } else if (qr_state_ == 2) {
        state_txt = "登录成功";
        state_col = kAccent;
    } else if (qr_state_ == 3) {
        state_txt = "二维码已过期";
        state_col = kWarn;
    } else if (qr_state_ == 4) {
        state_txt = "授权未完成，请按 Y 重新扫码";
        state_col = kWarn;
    }
    fillRoundRect(tx, 190, 640, 88, 14, kPanel);
    fillCircle(tx + 32, 234, 6, state_col);
    text(tx + 52, 216, state_txt, state_col, font_m_);
    text(tx + 52, 246, status_.empty() ? "打开手机 QQ → 扫一扫" : status_, kSub, font_xs_);

    const char *steps[] = {
        "1  手机 QQ 右上角 “+” → 扫一扫",
        "2  对着左侧二维码扫描",
        "3  手机上点“确认登录”，Switch 会自动跳回首页",
        "",
        "登录后 cookie 存在 sdmc:/switch/qqmusic/cookies.txt，下次免登录",
        "请使用手机 QQ 扫码，单独的 qm_keyst 不含账号信息",
    };
    int sy = 320;
    for (const char *s : steps) {
        if (*s) text(tx, sy, s, kSub, font_s_);
        sy += 38;
    }

    text(tx, 600, "Y 刷新二维码      B 返回设置", kDim, font_xs_);
}

// ---------------------------------------------------------------------------
// 设置
// ---------------------------------------------------------------------------

void Ui::drawSettings() {
    drawTopBar("设置");

    int x0 = kNavW + kPadX;
    int y0 = kTopH + 16;
    int w = kScreenW - kNavW - kPadX * 2;

    struct Item {
        std::string label;
        std::string value;
    };
    std::vector<Item> items;
    items.push_back({"账号", api_.loggedIn() ? "已登录（A 退出登录）" : "未登录（A 扫码登录）"});
    items.push_back({"音质", qualityLabel(player_.quality()) + "（支持 MP3 / FLAC / AAC）"});
    items.push_back({"重新加载 cookies.txt", "重新读取已保存的登录信息"});
    items.push_back({"刷新封面缓存", "清掉内存里的封面纹理"});
    items.push_back({"日志位置", "sdmc:/switch/qqmusic/logs/app.log"});
    items.push_back({"存储信息", "缓存与 SD 剩余空间"});
    items.push_back({"详细日志", verboseEnabled() ? "开 · A 停止并保留 verbose.log" : "关 · A 开始新记录（覆盖上次）"});
    items.push_back({"退出程序", "回到 hbmenu"});

    for (int i = 0; i < (int)items.size(); ++i) {
        int ry = y0 + i * 61;
        bool sel = !nav_focus_ && i == settings_cursor_;
        fillRoundRect(x0, ry, w, 60, 12, sel ? kPanelHi : kPanelSoft);
        if (sel) fillRoundRect(x0, ry + 16, 3, 28, 2, kAccent);
        text(x0 + 26, ry + 18, items[i].label, kText, font_s_);
        textClip(x0 + 300, ry + 20, w - 340, items[i].value, kSub, font_xs_);
    }

    text(x0, y0 + 8 * 61 + 8, "A 执行   ↑↓ 选择   B 返回首页   X 播放页", kDim, font_xs_);
}

// ---------------------------------------------------------------------------
// 播放页
// ---------------------------------------------------------------------------

void Ui::drawNowPlaying() {
    fillVGradient(0, 0, kScreenW, kScreenH, Color{18, 34, 28}, Color{9, 9, 11});
    fillRect(0, 0, kScreenW, 3, kAccent);
    text(kPadX, 34, queue_.fromForYou() ? "猜你喜欢" : "正在播放", kSub, font_xs_);
    text(kScreenW - kPadX - textW("X 返回", font_xs_), 34, "X 返回", kDim, font_xs_);

    const Song &s = queue_.current();
    std::string mode = std::string("Y  ") + queue_.label() + "     " +
                       std::to_string(queue_.position()+1) + " / " + std::to_string(queue_.size());
    text(180, 34, mode, kAccent, font_xs_);
    text(502,34,"− 队列 / 音频详情 / 定时",kSub,font_xs_);
    bool liked = liked_.count(s.mid);
    text(762,34,liked ? "R3 已喜欢" : "R3 喜欢",liked ? kWarn : kSub,font_xs_);
    text(922,34,sleepText(),kGold,font_xs_);

    // 封面
    int cover = 320;
    int cx = 80, cy = 96;
    if (!s.album_mid.empty())
        drawCover(cx, cy, cover, s.album_mid, QQMusicApi::coverUrl(s.album_mid), true);
    else
        drawCover(cx, cy, cover, "", "");
    // 封面下方一点投影
    fillRect(cx, cy + cover, cover, 1, kPanelHi);

    textClip(cx, cy + cover + 28, cover + 60, s.name.empty() ? "未在播放" : s.name, kText, font_l_);
    textClip(cx, cy + cover + 70, cover + 60, s.singer, kSub, font_s_);
    textClip(cx, cy + cover + 100, cover + 60, s.album, kDim, font_xs_);

    // 进度 + 控制
    int bar_x = cx, bar_w = cover;
    int bar_y = cy + cover + 146;
    double pos = queue_active_ ? player_.position() : listening_.resume/1000.;
    double dur = queue_active_ ? player_.duration() : s.duration_ms / 1000.0;
    const double ratio = dur > 0 ? std::clamp(pos/dur,0.,1.) : 0.;
    drawProgress(bar_x,bar_y,bar_w,5,int(bar_w*ratio),
                 queue_active_ ? int(bar_w*player_.bufferedRatio()) : 0);
    text(bar_x, bar_y + 14, formatMs((int64_t)(pos * 1000)), kDim, font_xs_);
    text(bar_x + bar_w - textW(formatMs((int64_t)(dur * 1000)), font_xs_), bar_y + 14,
         formatMs((int64_t)(dur * 1000)), kDim, font_xs_);

    text(cx + 30, bar_y + 56, "上一首", kSub, font_s_);
    text(cx + cover - 80, bar_y + 56, "下一首", kSub, font_s_);
    drawPlayGlyph(cx + cover / 2, bar_y + 66, player_.state() == PlayState::Playing);
    auto info = queue_active_ ? player_.info() : AudioInfo{};
    std::string kind = info.kind == "m4a" ? "AAC (M4A)" : info.kind;
    std::string src = info.kind.empty() ? "未知" : kind + (info.kbps ? " 约"+jint(info.kbps)+" kbps" : " 未知码率");
    bool lower = !info.kind.empty() && info.kind != "flac" &&
                 (player_.quality() == Quality::Lossless ||
                  (info.kbps && info.kbps < (player_.quality()==Quality::High ? 260 : 110)));
    textClip(cx,bar_y+92,432,"目标 "+qualityLabel(player_.quality())+"   "+(lower ? "已降档 " : "")+src,
             lower ? kGold : kAccent, font_xs_);
    if (info.rate) text(cx,bar_y+117,(info.cached ? "本地缓存  " : "网络  ")+jint(info.rate)+" Hz"+
        (info.bits ? "   "+jint(info.bits)+" bit" : ""),kSub,font_xs_);

    // 歌词
    int lx = 520, lw = kScreenW - lx - 80;
    fillRoundRect(lx - 24, 60, lw + 48, kScreenH - 120, 18, Color{0, 0, 0, 70});
    if (lyric_.lines.empty()) {
        textCenter(lx + lw / 2, 320, waiting_for_batch_ ? "正在获取下一批推荐…" :
                   queue_pending_ || pending_kind_ == kTaskSongUrl || player_.state() == PlayState::Loading ?
                   "正在缓冲…" : pending_kind_ == kTaskLyric ? "正在获取歌词…" : "暂无歌词", kDim, font_s_);
    } else {
        int cur = lyric_.timed ? lyric_.indexAt(pos) : -1;
        int cy0 = 300;
        int spacing = 46;
        for (int i = 0; i < (int)lyric_.lines.size(); ++i) {
            int off = i - (cur < 0 ? 0 : cur);
            if (off < -4 || off > 6) continue;
            int y = cy0 + off * spacing;
            Color c = off == 0 ? kAccent : (abs(off) == 1 ? kText : kDim);
            TTF_Font *f = off == 0 ? font_m_ : font_s_;
            std::string t = lyric_.lines[i].text;
            std::string tr = lyric_.lines[i].translation;
            if (off == 0) {
                textCenter(lx + lw / 2, y, t, c, f);
                if (!tr.empty()) textCenter(lx + lw / 2, y + 28, tr, kSub, font_xs_);
            } else {
                textCenter(lx + lw / 2, y, t, c, f);
            }
        }
    }
    text(lx, kScreenH - 100, "左右切歌   A 播放 / 暂停   Y 切换模式   L R 快退快进   ZL ZR 音量", kSub, font_xs_);
}

} // namespace qqm

namespace qqm {
namespace {
constexpr int kLimits[] = {0,256,512,1024,2048};
constexpr int kTimers[] = {0,15,30,45,60,90,-1};
constexpr const char *kEffects[] = {"清晰度","环境混响","立体声扩展","动态增强","低音增强"};
enum Option {
    Queue, Details, Recent, Next, Append, Timer, Custom, Fade, Gapless, Blend,
    Normalize, Equalizer, Capacity, OptionCount
};
}

void Ui::media(bool enabled) {
    if (enabled == awake_) return;
    Result rc = appletSetMediaPlaybackState(enabled);
    if (R_FAILED(rc)) {
        logf("[ui] media state failed 0x%x",(unsigned)rc);
        media_retry_ = nowSeconds()+5;
    } else {
        awake_ = enabled;
        media_retry_ = 0;
    }
}

void Ui::saveProfile() {
    if (profile_.empty()) return;
    if (queue_active_ && (player_.state()==PlayState::Playing || player_.state()==PlayState::Paused))
        listening_.resume = (int64_t)(player_.position()*1000);
    listening_.volume = (int)std::round(player_.volume()*100);
    listening_.quality = (int)player_.quality();
    listening_.offline = queue_offline_;
    listening_.normalize = player_.normalize;
    listening_.seamless = player_.seamless;
    listening_.crossfade = player_.crossfade;
    listening_.fade = sleep_.fade;
    if (!listening_.write(profile_,queue_)) logf("[ui] playback state save failed");
    last_save_ = nowSeconds();
}

void Ui::loadProfile() {
    if (!profile_.empty() || queue_.size()) stopQueue();
    queue_ = PlayQueue((unsigned)svcGetSystemTick());
    listening_ = {};
    liked_.clear();
    likes_ready_ = false;
    sync_likes_ = api_.loggedIn();
    panel_ = Panel::Closed;
    auto id = api_.musicid() ? jint(api_.musicid()) : api_.uin();
    if (!api_.loggedIn()) id = "guest";
    if (id.empty() || id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != std::string::npos)
        profile_.clear();
    else profile_ = "sdmc:/switch/qqmusic/listening-"+id+".jsonl";
    if (!profile_.empty() && listening_.read(profile_,queue_))
        player_.setQuality((Quality)listening_.quality);
    queue_offline_ = listening_.offline;
    player_.adjustVolume(listening_.volume/100.f-player_.volume());
    player_.setSound(listening_.sound);
    player_.normalize = listening_.normalize;
    player_.seamless = listening_.seamless;
    player_.crossfade = listening_.crossfade;
    sleep_.fade = listening_.fade;
    last_save_ = nowSeconds();
    if (queue_.size()) setStatus("已恢复播放队列，按 + 继续播放");
}

void Ui::stopQueue() {
    ignored_url_ = true;
    queue_pending_ = queue_active_ = waiting_for_batch_ = for_you_pending_ = false;
    sleep_.set(0,0);
    preset_ = 0;
    listening_.resume = 0;
    player_.sleepGain = 1;
    media(false);
    player_.stop();
    addCacheFromPlayer();
    lyric_ = {};
    lyric_mid_.clear();
}

void Ui::tickListening() {
    double now = nowSeconds();
    if (sleep_.expired(now)) {
        stopQueue();
        setStatus("睡眠定时已结束");
        return;
    }
    const bool playing = queue_active_ && player_.state() == PlayState::Playing;
    if (now >= media_retry_) media(playing && appletGetFocusState() == AppletFocusState_InFocus);
    const auto remaining = player_.duration()>0 ? std::max(0.,player_.duration()-player_.position()) : -1;
    player_.sleepGain = sleep_.gain(now,remaining);
    if (playing && queue_.size()) {
        if (!remembered_) {
            listening_.remember(queue_.current());
            remembered_ = true;
            listening_.resume = 0;
            trimCache();
        }
        if (!sleep_.end && remaining > 0 && remaining < 20 &&
            (!sleep_.deadline || now+remaining < sleep_.deadline)) {
            if (const auto *next = queue_.upcoming()) player_.prepare(*next,queue_offline_);
        }
        if (now-last_save_ > 30) saveProfile();
    }
}

void Ui::trimCache() {
    if (!listening_.capacity) return;
    const auto *next = queue_.upcoming();
    auto count = cache_.entries().size();
    cache_.trimTo(int64_t(kLimits[listening_.capacity])*1024*1024,
                  queue_active_ ? player_.currentSong().mid : "", next ? next->mid : "");
    if (cache_.entries().size() != count) {
        cache_.save();
        cache_cursor_ = std::min(cache_cursor_,std::max(0,(int)cache_.entries().size()-1));
    }
}

const Song *Ui::selected() const {
    auto item = [](const auto &songs, int i) -> const Song * {
        return i>=0 && i<(int)songs.size() ? &songs[i] : nullptr;
    };
    if (panel_ == Panel::Queue) return row_ >= 0 && row_ < (int)queue_.size() ? &queue_.at(row_) : nullptr;
    if (panel_ == Panel::Recent) return item(listening_.recent,row_);
    if (!nav_focus_) {
        if (screen_ == Screen::Results) return item(results_,result_cursor_);
        if (screen_ == Screen::ForYou) return item(for_you_,for_you_cursor_);
        if (screen_ == Screen::PlaylistSongs) return item(pl_songs_,pl_song_cursor_);
        if (screen_ == Screen::Home && rec_playlists_.empty()) return item(recommend_,rec_cursor_);
    }
    return queue_.size() ? &queue_.current() : nullptr;
}

void Ui::toggleLike() {
    auto *song = selected();
    if (!api_.loggedIn()) { setStatus("请先登录 QQ 音乐"); return; }
    if (!song) { setStatus("请先选择歌曲"); return; }
    if (busy_) { setStatus("正在加载，请稍后重试"); return; }
    if (!likes_ready_) {
        sync_likes_ = false;
        launch(kTaskLikes);
        setStatus("正在同步我喜欢，完成后请再按一次");
        return;
    }
    launch(kTaskHeart,liked_.count(song->mid) ? "remove" : "add",song);
}

std::string Ui::sleepText() const {
    if (sleep_.end) return "本曲结束时停止";
    if (!sleep_.deadline) return "";
    return "剩余 "+formatMs((int64_t)std::ceil(std::max(0.,sleep_.deadline-nowSeconds()))*1000);
}

bool Ui::panelInput(u64 down, bool up, bool dn, bool left, bool right) {
    if (down & HidNpadButton_StickR) { toggleLike(); return true; }
    if (down & HidNpadButton_Minus) {
        capacity_choice_ = listening_.capacity;
        panel_ = panel_ == Panel::Closed ? Panel::Options : Panel::Closed;
        choice_ = 0;
        confirm_clear_ = false;
        return true;
    }
    if (panel_ == Panel::Closed) return false;
    if (down & HidNpadButton_B) {
        if (panel_ == Panel::Bands) { panel_ = Panel::Sound; row_ = 6; }
        else panel_ = panel_ == Panel::Options ? Panel::Closed : Panel::Options;
        confirm_clear_ = false;
        return true;
    }
    bool accept = down & HidNpadButton_A;
    int change = left ? -1 : 1;
    if (panel_ == Panel::Options) {
        choice_ = std::clamp(choice_+int(dn)-int(up),0,int(OptionCount)-1);
        if (!accept && !left && !right) return true;
        if (!accept && choice_ < Timer) return true;
        switch (choice_) {
            case Queue: panel_ = Panel::Queue; row_ = queue_.position(); break;
            case Recent: panel_ = Panel::Recent; row_ = 0; break;
            case Details: panel_ = Panel::Info; break;
            case Next:
            case Append: {
                auto *s = selected();
                if (!s) { setStatus("请先选择一首歌"); break; }
                player_.cancelPrepared();
                queue_.insert(*s,choice_ == Next);
                queue_offline_ = false;
                panel_ = Panel::Closed;
                if (queue_.size() == 1) scheduleTrack();
                setStatus(choice_ == Next ? "已设为下一首" : "已加入队尾");
                break;
            }
            case Timer:
                preset_ = (preset_+change+7)%7;
                sleep_.set(nowSeconds(),kTimers[preset_]);
                player_.cancelPrepared();
                break;
            case Custom:
                if (accept) {
                    sleep_.set(nowSeconds(),custom_);
                    preset_ = 6;
                    player_.cancelPrepared();
                    setStatus("已设置 "+jint(custom_)+" 分钟后停止");
                } else custom_ = std::clamp(custom_+change,1,720);
                break;
            case Fade: sleep_.fade = !sleep_.fade; break;
            case Gapless:
                player_.seamless = !player_.seamless;
                player_.crossfade = false;
                break;
            case Blend:
                player_.crossfade = !player_.crossfade;
                player_.cancelPrepared();
                break;
            case Normalize: player_.normalize = !player_.normalize; break;
            case Equalizer:
                if (accept) { panel_ = Panel::Sound; row_ = 0; }
                else {
                    listening_.sound.enabled = !listening_.sound.enabled;
                    player_.setSound(listening_.sound);
                }
                break;
            case Capacity:
                if (accept) {
                    listening_.capacity = capacity_choice_;
                    trimCache();
                    setStatus("缓存上限已应用");
                } else capacity_choice_ = (capacity_choice_+change+5)%5;
                break;
        }
        return true;
    }
    if (panel_ == Panel::Sound || panel_ == Panel::Bands) {
        auto &s = listening_.sound;
        bool bands = panel_ == Panel::Bands;
        row_ = std::clamp(row_+int(dn)-int(up),0,bands ? 9 : 6);
        if (!bands && row_ == 6) {
            if (accept) { panel_ = Panel::Bands; row_ = 0; }
            return true;
        }
        if (!bands && !row_) {
            if (accept || left || right) s.enabled = !s.enabled;
        } else if (left || right) {
            auto &v = bands ? s.db[row_] : s.level[row_-1];
            v = std::clamp(v+change,bands ? -12 : 0,bands ? 12 : 10);
        } else return true;
        player_.setSound(s);
        return true;
    }
    if (panel_ == Panel::Info) return true;
    const bool queue = panel_ == Panel::Queue;
    int count = queue ? queue_.size() : listening_.recent.size();
    if (!count) return true;
    row_ = std::clamp(row_+int(dn)-int(up),0,count-1);
    if (queue && (down & HidNpadButton_Y)) {
        if (!confirm_clear_) { confirm_clear_ = true; setStatus("再次按 Y 清空队列并停止播放"); }
        else {
            stopQueue();
            queue_.restore({},0,PlayMode::List,false);
            if (screen_ == Screen::NowPlaying) screen_ = player_origin_;
            panel_ = Panel::Closed;
            confirm_clear_ = false;
        }
        return true;
    }
    if (down) confirm_clear_ = false;
    if (accept) {
        panel_ = Panel::Closed;
        listening_.resume = 0;
        queue_failures_ = 0;
        if (screen_ != Screen::NowPlaying) player_origin_ = screen_;
        screen_ = Screen::NowPlaying;
        nav_focus_ = false;
        if (queue) queue_.jump(row_);
        else {
            queue_.select(listening_.recent,row_);
            queue_offline_ = false;
        }
        scheduleTrack();
    } else if (queue && (down & HidNpadButton_X)) {
        player_.cancelPrepared();
        bool current = (size_t)row_ == queue_.position();
        queue_.erase(row_);
        row_ = std::max(0,std::min(row_,count-2));
        if (!queue_.size()) {
            stopQueue();
            if (screen_ == Screen::NowPlaying) screen_ = player_origin_;
        } else if (current) {
            listening_.resume = 0;
            scheduleTrack();
        }
    } else if (queue && (left || right)) {
        player_.cancelPrepared();
        int to = std::clamp(row_+change,0,count-1);
        queue_.move(row_,to);
        row_ = to;
    }
    return true;
}

void Ui::drawPanel() {
    clear(kBg);
    bool queue = panel_ == Panel::Queue, recent = panel_ == Panel::Recent;
    bool options = panel_ == Panel::Options;
    bool sound = panel_ == Panel::Sound, bands = panel_ == Panel::Bands;
    const char *title = sound ? "音效增强" : bands ? "均衡器" : queue ? "播放队列" : recent ? "最近播放" : options ? "播放选项" : "音频详情";
    text(86,50,title,kText,font_l_);
    text(936,56,sleepText(),kGold,font_s_);
    std::string hint = "B 返回    − 关闭";
    std::vector<std::pair<std::string,std::string>> rows;
    auto toggle = [](bool value){ return value ? "开启" : "关闭"; };
    if (options) {
        const auto *s = selected();
        auto name = s ? s->name : "请先选择歌曲";
        auto limit = kLimits[capacity_choice_];
        rows = {
            {"播放队列",jint(queue_.size())+" 首"},
            {"音频详情",queue_active_ ? player_.info().kind : "未在播放"},
            {"最近播放",jint(listening_.recent.size())+" 首"},
            {"下一首播放",name},{"添加到队尾",name},
            {"睡眠定时",sleep_.end ? "本曲结束" : sleep_.deadline ?
              jint(preset_==6 ? custom_ : kTimers[preset_])+" 分钟" : "关闭"},
            {"自定义定时",jint(custom_)+" 分钟，按 A 开始"},
            {"停止前淡出","最后 10 秒   "+std::string(toggle(sleep_.fade))},
            {"无缝播放",player_.crossfade ? "交叉淡化中" : toggle(player_.seamless)},
            {"交叉淡化",player_.crossfade ? "2 秒" : "关闭"},
            {"ReplayGain 音量标准化",player_.normalize ? "使用曲目增益标签" : "关闭"},
            {"音效增强",std::string(toggle(listening_.sound.enabled))+"    A 调整音效与均衡器"},
            {"音频缓存上限",limit ? jint(limit)+" MiB" : "不限"}
        };
        hint = "↑↓ 选择    ← → 调整    A 确认    "+hint;
        if (choice_ == Capacity) hint = "← → 调整    A 应用并自动清理最早的缓存    B 返回";
    } else if (sound || bands) {
        const auto &s = listening_.sound;
        if (bands) {
            for (int i=0;i<10;++i)
                rows.push_back({jint(SoundSettings::hz[i])+" Hz",
                    (s.db[i]>0 ? "+" : "")+jint(s.db[i])+" dB"});
        } else {
            rows.push_back({"音效增强",toggle(s.enabled)});
            for (int i=0;i<SoundSettings::Count;++i)
                rows.push_back({kEffects[i],jint(s.level[i])+" / 10"});
            rows.push_back({"10 段均衡器","A 调整"});
        }
        hint = (s.enabled ? "防削波已开启" : "音效已关闭，调整将在开启后生效")+
               std::string("    ↑↓ 选择    ← → 调整    ")+hint;
    } else if (panel_ == Panel::Info) {
        auto info = queue_active_ ? player_.info() : AudioInfo{};
        const std::string unknown = "未知";
        auto codec = info.kind == "m4a" ? "AAC / M4A" : info.kind == "aac" ? "AAC / ADTS" :
                     info.kind == "flac" ? "FLAC" : info.kind == "mp3" ? "MP3" : unknown;
        rows = {{"目标音质",qualityLabel(player_.quality())},
                {"实际编码",codec},
                {"平均码率",info.kbps ? "约 "+jint(info.kbps)+" kbps" : unknown},
                {"采样率 / 声道",info.rate ? jint(info.rate)+" Hz  /  "+jint(info.channels)+" 声道" : unknown},
                {"原始位深",info.bits ? jint(info.bits)+" bit" : info.kind.empty() ? unknown : "有损编码，不适用"},
                {"文件大小",info.bytes ? sizeText(info.bytes) : unknown},
                {"音源 / 缓存",!info.rate ? unknown : info.cached ? "本地缓存" :
                    cache_.has(player_.currentSong().mid) ? "网络 / 已缓存" : "网络 / 未缓存"},
                {"音频输出","48,000 Hz   /   16 bit PCM   /   立体声"}};
    } else {
        hint = (queue ? "A 播放    ← → 移动    X 移除    Y 清空    " : "A 从此处播放    ")+hint;
    }
    int count = queue ? queue_.size() : recent ? listening_.recent.size() : rows.size();
    int cursor = count ? std::min(count-1,options ? choice_ : queue || recent || sound || bands ? row_ : 0) : 0;
    if (!count) textCenter(640,306,"暂无歌曲",kSub,font_m_);
    else if (queue || recent || options || sound || bands)
        text(310,58,jint(cursor+1)+" / "+jint(count),kSub,font_s_);
    int begin = std::clamp(cursor-3,0,std::max(0,count-8));
    for (int i=begin;i<std::min(begin+8,count);++i) {
        int y = 114+(i-begin)*64;
        bool focus = i==cursor && panel_!=Panel::Info;
        if (focus) {
            fillRoundRect(72,y,1136,58,10,kPanelHi);
            fillRoundRect(72,y+13,4,32,2,kAccent);
        }
        std::string label, value;
        bool active = queue && i==(int)queue_.position();
        if (queue || recent) {
            auto &s = queue ? queue_.at(i) : listening_.recent[i];
            label = (active ? "当前   " : jint(i+1)+"   ")+s.name;
            value = (liked_.count(s.mid) ? "喜欢    " : "")+s.singer;
        } else {
            label = rows[i].first;
            value = rows[i].second;
        }
        textClip(100,y+15,585,label,active ? kAccent : kText,font_m_);
        textClip(700,y+18,480,value,focus ? kAccent : kSub,font_s_);
    }
    text(86,652,hint,kSub,font_s_);
}
} // namespace qqm
