#include "ui.hpp"
#include "image.hpp"
#include "util.hpp"

namespace qqm {
namespace {
SDL_Texture *loadBrand(SDL_Renderer *renderer, const char *path, int size) {
    size_t bytes = 0;
    auto *png = static_cast<unsigned char *>(SDL_LoadFile(path, &bytes));
    if (!png) return nullptr;
    std::vector<uint8_t> rgba;
    int dim = 0;
    bool ok = decodePngToRgba({png, png + bytes}, rgba, dim);
    SDL_free(png);
    if (!ok || dim != size || rgba.size() != size_t(size * size * 4)) return nullptr;
    auto *tex = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, dim, dim);
    if (tex && SDL_UpdateTexture(tex, nullptr, rgba.data(), dim*4) != 0) {
        SDL_DestroyTexture(tex);
        return nullptr;
    }
    return tex;
}
} // namespace

bool Ui::openDisplay(int width, int height) {
    window_ = SDL_CreateWindow("QQMusic", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                               width, height, SDL_WINDOW_SHOWN);
    if (!window_) {
        logf("[display] window %dx%d failed: %s", width, height, SDL_GetError());
        return false;
    }
    renderer_ = SDL_CreateRenderer(window_, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!renderer_) renderer_ = SDL_CreateRenderer(window_, -1, SDL_RENDERER_SOFTWARE);
    if (!renderer_) {
        logf("[display] renderer failed: %s", SDL_GetError());
        SDL_DestroyWindow(window_);
        window_ = nullptr;
        return false;
    }
    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
    return true;
}

// Only the main thread touches SDL. libnx refreshes its cached operation mode in
// appletMainLoop, including when resuming from HOME or a system applet.
bool Ui::syncDisplay() {
    const int mode = appletGetOperationMode();
    if (mode == display_mode_) return true;
    const bool first = !window_;
    bool wantHD = mode == AppletOperationMode_Console;
    if (first && !openDisplay(wantHD ? 1920 : kScreenW, wantHD ? 1080 : kScreenH)) {
        if (!wantHD || !openDisplay(kScreenW, kScreenH)) return false;
        wantHD = false;
    }

    int width = 0, height = 0;
    u32 nativeW = 0, nativeH = 0;
    auto resize = [&](int w, int h) {
        int oldW = 0, oldH = 0;
        SDL_GetWindowSize(window_, &oldW, &oldH);
        // Switch SDL replaces the EGL surface and retains the context. Calling
        // nwindowSetDimensions directly with registered buffers is invalid.
        if (oldW != w || oldH != h) SDL_SetWindowSize(window_, w, h);
        width = height = 0;
        nativeW = nativeH = 0;
        bool viewport = SDL_RenderSetViewport(renderer_, nullptr) == 0;
        bool measured = SDL_GetRendererOutputSize(renderer_, &width, &height) == 0;
        bool native = R_SUCCEEDED(nwindowGetDimensions(nwindowGetDefault(), &nativeW, &nativeH));
        logf("[display] mode=%s request=%dx%d renderer=%dx%d window=%ux%u",
             mode == AppletOperationMode_Console ? "TV" : "handheld", w, h, width, height, nativeW, nativeH);
        return viewport && measured && width == w && height == h &&
               (native ? (nativeW == (u32)w && nativeH == (u32)h) : w == kScreenW);
    };
    if (!wantHD || !resize(1920, 1080)) {
        if (!resize(kScreenW, kScreenH)) {
            logf("[display] could not confirm 720p output");
            if (first && (width <= 0 || height <= 0)) return false;
        }
    }

    display_mode_ = mode;
    const bool hd = width == 1920 && height == 1080;
    if (first || hd != hd_) {
        hd_ = hd;
        updateFonts();
    }
    if (first) {
        brand_ = loadBrand(renderer_, "romfs:/brand.png", 40);
        brand_hd_ = loadBrand(renderer_, "romfs:/brand-hd.png", 60);
    }
    verbosef("display docked=%d output=%dx%d native=%ux%u dpi=%d",
             mode == AppletOperationMode_Console, width, height, nativeW, nativeH, hd_ ? 108 : 72);
    return true;
}

void Ui::updateFonts() {
    const unsigned dpi = hd_ ? 108 : 72;
    auto set = [&](TTF_Font *&font, int pt) {
        if (font && TTF_SetFontSizeDPI(font, pt, dpi, dpi) == 0) return;
        if (!pl_font_.address) return;
        auto *rw = SDL_RWFromConstMem(pl_font_.address, (int)pl_font_.size);
        auto *replacement = rw ? TTF_OpenFontDPIRW(rw, 1, pt, dpi, dpi) : nullptr;
        if (!replacement) {
            logf("[display] font %d pt %u dpi failed: %s", pt, dpi, TTF_GetError());
            return;
        }
        if (font) TTF_CloseFont(font);
        font = replacement;
    };
    set(font_xs_, 14);
    set(font_s_, 17);
    set(font_m_, 21);
    set(font_l_, 27);
    set(font_xl_, 44);
}
} // namespace qqm
