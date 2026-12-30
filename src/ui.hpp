#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>
#include <switch.h>

#include "api.hpp"
#include "cache.hpp"
#include "cover.hpp"
#include "player.hpp"
#include "listening.hpp"
#include <set>

namespace qqm {

enum class Screen {
    Home,
    Search,
    Results,
    Playlists,
    PlaylistSongs,
    NowPlaying,
    Cache,
    Login,
    Settings,
    ForYou,
};

// Layout units, independent of the native framebuffer size.
constexpr int kScreenW = 1280;
constexpr int kScreenH = 720;
constexpr int kNavW = 208;
constexpr int kTopH = 68;
constexpr int kFooterH = 92;

struct Color {
    uint8_t r, g, b, a;
    constexpr Color(uint8_t rr, uint8_t gg, uint8_t bb, uint8_t aa = 255)
        : r(rr), g(gg), b(bb), a(aa) {}
    constexpr Color() : r(0), g(0), b(0), a(255) {}
};

enum TaskKind {
    kTaskNone = 0,
    kTaskSearch,
    kTaskPlaylists,
    kTaskPlaylistSongs,
    kTaskRecommend,
    kTaskQrCreate,
    kTaskQrCheck,
    kTaskLyric,
    kTaskSongUrl,
    kTaskForYou,
    kTaskLikes,
    kTaskHeart,
};

struct Async {
    std::atomic<bool> running{false};
    std::atomic<bool> done{false};
    bool ok = false;
    std::string error;

    std::vector<Song> songs;
    std::vector<Playlist> playlists;
    SongUrl url;
    Song url_song;
    LyricDoc lyric;
    std::vector<uint8_t> qr_rgba;
    int qr_dim = 0;
    std::string qr_sig;
    int qr_state = 0;
    std::string text;
};

class Ui {
public:
    Ui();
    ~Ui();

    bool init();
    void shutdown();
    void frame();
    bool wantQuit() const { return quit_; }

private:
    // ---- 绘制原语 ----
    void clear(Color c);
    void fillRect(int x, int y, int w, int h, Color c);
    void fillRoundRect(int x, int y, int w, int h, int r, Color c);
    void fillCircle(int cx, int cy, int r, Color c);
    void fillVGradient(int x, int y, int w, int h, Color top, Color bottom);
    void strokeRoundRect(int x, int y, int w, int h, int r, Color c);
    void maskCorner(int x, int y, int size, int r, Color bg);
    void text(int x, int y, const std::string &s, Color c, TTF_Font *font);
    int textW(const std::string &s, TTF_Font *font);
    void textClip(int x, int y, int max_w, const std::string &s, Color c, TTF_Font *font);
    void textCenter(int cx, int y, const std::string &s, Color c, TTF_Font *font);

    // 封面：有纹理画图，没有画占位块
    void drawCover(int x, int y, int size, const std::string &key, const std::string &url,
                   bool largeAlbum = false);

    // ---- 结构件 ----
    void drawNav();
    void drawTopBar(const std::string &title);
    void drawFooterPlayer();
    void drawStatus();
    void drawProgress(int x, int y, int width, int height, int played, int buffered);
    void drawPlayGlyph(int cx, int cy, bool playing);

    // ---- 屏幕 ----
    void drawHome();
    void drawSearch();
    void drawResults();
    void drawForYou();
    void drawSongRows(const std::vector<Song> &songs, int cursor, int &scroll, int y0);
    void drawPlaylists();
    void drawPlaylistSongs();
    void drawNowPlaying();
    void drawCache();
    void drawLogin();
    void drawSettings();

    // ---- 输入 / 异步 ----
    void handleInput();
    void handleContentInput(u64 down, uint64_t now, bool go_up, bool go_dn, bool go_lt, bool go_rt);
    void pollAsync();
    void setStatus(const std::string &s, double seconds = 3.0);
    void launch(TaskKind kind, const std::string &param = "", const Song *song = nullptr);
    static void taskEntry(void *arg);

    // ---- 业务 ----
    void doSearch();
    void doLoadPlaylists();
    void doLoadPlaylistSongs(const Playlist &pl);
    void startQueue(const std::vector<Song> &songs, size_t index, bool offline = false);
    void scheduleTrack();
    void advanceQueue(bool natural);
    void requestForYou();
    void clearForYou();
    void trackFailed(const std::string &error);
    void updateQueue();
    int recommendationCount() const { return (int)(rec_playlists_.size() + recommend_.size()); }
    void doOpenLogin();
    void doPollLogin();
    void doLoadLyric(const std::string &mid);
    void doRecommend();
    void openScreen(int nav_index);
    void addCacheFromPlayer();

    int navCount() const;

    // ---- 数据 ----
    std::string keyword_;
    std::vector<Song> results_;
    int result_cursor_ = 0;
    int result_scroll_ = 0;

    std::vector<Playlist> playlists_;
    int pl_cursor_ = 0;
    std::vector<Song> pl_songs_;
    int pl_song_cursor_ = 0;
    int pl_song_scroll_ = 0;
    Playlist selected_playlist_;
    Screen playlist_origin_ = Screen::Playlists;

    PlayQueue queue_;
    Screen player_origin_ = Screen::Home;
    bool queue_active_ = false;
    bool queue_pending_ = false;
    bool queue_offline_ = false;
    size_t queue_failures_ = 0;

    std::vector<Playlist> rec_playlists_;
    std::string rec_error_;

    std::vector<Song> recommend_;
    int rec_cursor_ = 0;
    bool recommend_loaded_ = false;

    LyricDoc lyric_;
    std::string lyric_mid_;

    // 登录
    std::vector<uint8_t> qr_rgba_;
    int qr_dim_ = 0;
    std::string qr_sig_;
    int qr_state_ = 0;
    double qr_next_poll_ = 0.0;

    // 状态
    Screen screen_ = Screen::Home;
    bool quit_ = false;
    int nav_cursor_ = 0;
    bool nav_focus_ = true;
    int cache_cursor_ = 0;
    int settings_cursor_ = 0;
    std::string status_;
    double status_until_ = 0.0;
    bool busy_ = false;
    bool search_pending_ = false;
    TaskKind pending_kind_ = kTaskNone;

    HttpClient http_;
    QQMusicApi api_;
    Player player_;
    CacheIndex cache_;
    CoverLoader covers_;

    Thread async_thread_{};
    bool thread_open_ = false;
    Async async_;

    SDL_Window *window_ = nullptr;
    SDL_Renderer *renderer_ = nullptr;
    PlFontData pl_font_{};
    TTF_Font *font_xs_ = nullptr;
    TTF_Font *font_s_ = nullptr;
    TTF_Font *font_m_ = nullptr;
    TTF_Font *font_l_ = nullptr;
    TTF_Font *font_xl_ = nullptr;
    PadState pad_{};
    uint64_t last_repeat_tick_ = 0;

    std::vector<Song> for_you_;
    int for_you_cursor_ = 0;
    int for_you_scroll_ = 0;
    std::string for_you_error_;
    bool for_you_pending_ = false;
    bool for_you_ready_ = false;  // A fresh batch is available for the next radio transition.
    bool waiting_for_batch_ = false;
    bool login_for_you_ = false;

    enum class Panel { Closed, Options, Queue, Recent, Info, Sound, Bands };
    Panel panel_ = Panel::Closed;
    int capacity_choice_ = 0;
    int choice_ = 0, row_ = 0, custom_ = 20, preset_ = 0;
    bool confirm_clear_ = false, remembered_ = false, ignored_url_ = false;
    Listening listening_;
    SleepTimer sleep_;
    std::string profile_;
    double last_save_ = 0, media_retry_ = 0;
    std::set<std::string> liked_;
    bool likes_ready_ = false, sync_likes_ = false;
    AppletHookCookie hook_{};
    bool awake_ = false, hooked_ = false;

    void loadProfile();
    void saveProfile();
    void stopQueue();
    void tickListening();
    void trimCache();
    void media(bool enabled);
    void toggleLike();
    const Song *selected() const;
    std::string sleepText() const;
    SDL_Texture *brand_ = nullptr;
    SDL_Texture *brand_hd_ = nullptr;
    int display_mode_ = -1;
    bool hd_ = false;
    bool openDisplay(int width, int height);
    bool syncDisplay();
    void updateFonts();

    // Round both edges, so adjacent rectangles never have a half-pixel gap.
    int px(int n) const { return hd_ ? (n*3 + (n >= 0 ? 1 : -1))/2 : n; }
    SDL_Rect pixels(int x, int y, int w, int h) const {
        return {px(x), px(y), px(x+w)-px(x), px(y+h)-px(y)};
    }
    void fillPixels(SDL_Rect rect, Color c);
    void drawPanel();
    bool panelInput(u64 down, bool up, bool dn, bool left, bool right);
};

} // namespace qqm
