// Daytona USA - iOS 9 / armv7 frontend (iPad 2, iPhone 4s and up). Derived from platform/vita/main.cpp:
// the same native runtime, an SDL2 window + streaming texture, a touch overlay instead of a pad.
// Jailbroken device: the ROM is bundled in the .app or in /var/mobile/daytona/ (saves go there).
#include <SDL.h>
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/stat.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>
#include "audio.h"
#include "controls.h"
#include "text.h"
#include "app/link_socket.h"
#include "runtime/comm_board.h"
#include "runtime/game_loop.h"
#include "runtime/rom_import.h"
#include "runtime/test_hold.h"
#ifdef DAYTONA_GPU
#include "gpu_gl.h"
#endif

namespace {
constexpr const char *kDirectory = "/var/mobile/daytona";
#ifndef DAYTONA_ROM_NAME
#define DAYTONA_ROM_NAME "daytona.zip"
#endif
#ifndef DAYTONA_SAVE_PREFIX
#define DAYTONA_SAVE_PREFIX ""
#endif
#ifndef DAYTONA_TITLE
#define DAYTONA_TITLE "DAYTONA USA"
#endif
// The cabinet's button lamps: one byte of work RAM written by the game (bit 0x04 Start,
// 0x08..0x40 the four View buttons). Documented by the Model 2 community; shown in the FPS line.
constexpr uint32_t kLampAddress = 0x00500824;

int gW = 1024, gH = 768; // logical size: same aspect as the screen, so touches map 1:1
SDL_Window *gWindow = nullptr;
#ifdef DAYTONA_GPU
uint32_t gCol = 0xffffffffu;       // current draw colour (RGBA8)
float gUi = 1.0f;                  // logical units -> drawable pixels
int gDW = 1024, gDH = 768;         // drawable size in pixels
vita::GpuGlRenderer *gGpu = nullptr;
#else
SDL_Renderer *gR = nullptr;
#endif
void write_error_log(const std::string &what) { // readable in Filza when the app cannot start
    if (std::FILE *f = std::fopen("/var/mobile/daytona/error.txt", "w")) { std::fprintf(f, "%s\n", what.c_str()); std::fclose(f); }
}

struct Finger { bool down = false; SDL_FingerID id = 0; float x = 0, y = 0; };
Finger fingers[10];
void finger_event(const SDL_TouchFingerEvent &e, bool down) {
    int free_slot = -1;
    for (int i = 0; i < 10; ++i) {
        if (fingers[i].down && fingers[i].id == e.fingerId) { free_slot = i; break; }
        if (!fingers[i].down && free_slot < 0) free_slot = i;
    }
    if (free_slot < 0) return;
    Finger &f = fingers[free_slot];
    f.down = down; f.id = e.fingerId; f.x = e.x * gW; f.y = e.y * gH;
}
bool inside(const SDL_Rect &r, float x, float y) { return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h; }

// A touch button: maps to a pad button; `lamp` is its cabinet lamp bit (0 = no lamp).
struct Btn { SDL_Rect r; uint32_t bit; const char *label; uint8_t cr, cg, cb; uint8_t lamp; };
struct Layout { SDL_Rect steer, test, menu; std::vector<Btn> btns; };

Layout make_layout(int W, int H) {
    Layout L;
    const bool ph = H < 600; // phone: a smaller logical screen with bigger relative buttons
    const int m = ph ? 8 : 16, gap = ph ? 6 : 8;
    const int bw = ph ? 80 : 100, bh = ph ? 50 : 64;
    const int big = ph ? 140 : 192, by = H - m - big;
    L.steer = {m, by, ph ? 300 : 520, big};
    const int gasw = ph ? 150 : 228, brkw = ph ? 130 : 200;
    const SDL_Rect gas{W - m - gasw, by, gasw, big};
    const SDL_Rect brk{gas.x - gap - brkw, by, brkw, big};
    const int gw = ph ? 84 : 112, gh = ph ? 56 : 100;
    const SDL_Rect up{m, by - gap - gh, gw, gh}, dn{m + gw + gap, by - gap - gh, gw, gh};
    int x = m;
    const SDL_Rect coin{x, m, bw, bh}; x += bw + gap;
    const SDL_Rect start{x, m, bw, bh}; x += bw + gap;
    L.test = {x, m, bw, bh}; x += bw + gap;
    L.menu = {x, m, bw, bh};
    SDL_Rect v[4];
    int xr = W - m - bw;
    for (int i = 3; i >= 0; --i) { v[i] = {xr, m, bw, bh}; xr -= bw + gap; }
    L.btns = {
        {brk, vita::L, "BRAKE", 235, 235, 235, 0},    {gas, vita::R, "GAS", 235, 235, 235, 0},
        {dn, vita::Down, "GEAR -", 235, 235, 235, 0}, {up, vita::Up, "GEAR +", 235, 235, 235, 0},
        {coin, vita::Select, "COIN", 235, 235, 235, 0}, {start, vita::Start, "START", 255, 235, 190, 0x04},
        {v[0], vita::Cross, "RED", 235, 60, 60, 0x08},     {v[1], vita::Circle, "BLUE", 70, 120, 245, 0x10},
        {v[2], vita::Square, "YELLOW", 245, 215, 50, 0x20}, {v[3], vita::Triangle, "GREEN", 60, 200, 90, 0x40},
    };
    return L;
}

struct Touch { vita::Pad pad; uint8_t cab = 0; };
Touch read_touch(const Layout &L) {
    Touch t;
    for (const auto &f : fingers) {
        if (!f.down) continue;
        if (inside(L.steer, f.x, f.y)) {
            const float n = std::clamp((f.x - (L.steer.x + L.steer.w / 2)) / (L.steer.w / 2.f), -1.f, 1.f);
            t.pad.lx = uint8_t(std::clamp(int(128 + n * 127), 0, 255));
        }
        for (const auto &b : L.btns) if (inside(b.r, f.x, f.y)) t.pad.buttons |= b.bit;
        if (inside(L.test, f.x, f.y)) t.cab |= 0x04; // the cabinet's test switch, held while touched
    }
    return t;
}

bool load_bytes(const std::string &path, uint8_t *data, size_t size) {
    std::FILE *file = std::fopen(path.c_str(), "rb");
    if (!file) return false;
    std::vector<uint8_t> tmp(size);
    const bool ok = std::fread(tmp.data(), 1, size, file) == size && std::fgetc(file) == EOF && !std::ferror(file);
    std::fclose(file);
    if (ok) std::copy(tmp.begin(), tmp.end(), data);
    return ok;
}
bool save_bytes(const std::string &path, const uint8_t *data, size_t size) {
    const std::string tmp = path + ".tmp";
    std::FILE *file = std::fopen(tmp.c_str(), "wb");
    if (!file) return false;
    bool ok = std::fwrite(data, 1, size, file) == size;
    if (std::fflush(file) != 0) ok = false;
    if (std::fclose(file) != 0) ok = false;
    return ok && std::rename(tmp.c_str(), path.c_str()) == 0; // POSIX rename replaces
}
std::string save_path(const char *name) { return std::string(kDirectory) + "/" + DAYTONA_SAVE_PREFIX + name; }
template<class C> void load_nv(const char *name, C &data) { load_bytes(save_path(name), data.data(), data.size()); }

// The ROM can be bundled inside the .app (preferred) or placed in /var/mobile/daytona/.
std::string rom_path() {
    char *base = SDL_GetBasePath();
    if (base) {
        const std::string p = std::string(base) + DAYTONA_ROM_NAME;
        SDL_free(base);
        if (std::FILE *f = std::fopen(p.c_str(), "rb")) { std::fclose(f); return p; }
    }
    return std::string(kDirectory) + "/" DAYTONA_ROM_NAME;
}
bool rom_exists() {
    std::FILE *f = std::fopen(rom_path().c_str(), "rb");
    if (!f) return false;
    std::fclose(f);
    return true;
}
void check(bool ok, const char *what) { if (!ok) throw std::runtime_error(std::string(what) + ": " + SDL_GetError()); }

// ---- Menu font: a pre-rendered glyph atlas (ASCII 32..127, 8-bit alpha) + one advance width per glyph.
constexpr int kCW = 52, kCH = 64, kFontCols = 16, kFontRows = 6;
struct Font { SDL_Texture *tex = nullptr; uint32_t gl = 0; uint8_t adv[96] = {}; bool ready = false; };
Font gFont;
bool load_font() {
    char *base = SDL_GetBasePath();
    if (!base) return false;
    const std::string p = std::string(base) + "font_atlas.raw";
    SDL_free(base);
    const size_t pixels = size_t(kCW) * kFontCols * kCH * kFontRows;
    std::vector<uint8_t> raw(pixels + 96);
    std::FILE *f = std::fopen(p.c_str(), "rb");
    if (!f) return false;
    const bool ok = std::fread(raw.data(), 1, raw.size(), f) == raw.size();
    std::fclose(f);
    if (!ok) return false;
    std::vector<uint8_t> rgba(pixels * 4);
    for (size_t i = 0; i < pixels; ++i) { rgba[i * 4] = rgba[i * 4 + 1] = rgba[i * 4 + 2] = 255; rgba[i * 4 + 3] = raw[i]; }
#ifdef DAYTONA_GPU
    gFont.gl = vita::gl_create_ui_texture(kCW * kFontCols, kCH * kFontRows, rgba.data());
    if (!gFont.gl) return false;
#else
    SDL_Texture *t = SDL_CreateTexture(gR, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, kCW * kFontCols, kCH * kFontRows);
    if (!t) return false;
    SDL_UpdateTexture(t, nullptr, rgba.data(), kCW * kFontCols * 4);
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    gFont.tex = t;
#endif
    std::memcpy(gFont.adv, raw.data() + pixels, 96);
    gFont.ready = true;
    return true;
}
int glyph_adv(char c) { const int i = (c >= 32 && c < 128) ? c - 32 : 0; return gFont.adv[i]; }
int text_px(std::string_view s, int px) { int w = 0; for (char c : s) w += glyph_adv(c); return w * px / kCH; }

#ifdef DAYTONA_GPU
std::vector<vita::GlUiVertex> gTextVerts;
void begin_text() { gTextVerts.clear(); }
void emit_glyph(const SDL_Rect &src, const SDL_Rect &dst) {
    const float aw = float(kCW * kFontCols), ah = float(kCH * kFontRows);
    const float u0 = src.x / aw, v0 = src.y / ah, u1 = (src.x + src.w) / aw, v1 = (src.y + src.h) / ah;
    const float x0 = dst.x * gUi, y0 = dst.y * gUi, x1 = (dst.x + dst.w) * gUi, y1 = (dst.y + dst.h) * gUi;
    const uint32_t c = gCol;
    gTextVerts.push_back({x0, y0, u0, v0, c}); gTextVerts.push_back({x1, y0, u1, v0, c}); gTextVerts.push_back({x0, y1, u0, v1, c});
    gTextVerts.push_back({x1, y0, u1, v0, c}); gTextVerts.push_back({x1, y1, u1, v1, c}); gTextVerts.push_back({x0, y1, u0, v1, c});
}
void end_text() { if (!gTextVerts.empty()) vita::gl_ui_triangles(gFont.gl, gTextVerts.data(), gTextVerts.size(), 0, 0, gDW, gDH); }
#else
void begin_text() {
    Uint8 cr, cg, cb, ca;
    SDL_GetRenderDrawColor(gR, &cr, &cg, &cb, &ca);
    SDL_SetTextureColorMod(gFont.tex, cr, cg, cb);
    SDL_SetTextureAlphaMod(gFont.tex, ca);
}
void emit_glyph(const SDL_Rect &src, const SDL_Rect &dst) { SDL_RenderCopy(gR, gFont.tex, &src, &dst); }
void end_text() {}
#endif

// Draws with the current draw colour. `scale` = old pixel-font scale (line height = scale*10 px);
// text wraps at ~`cols` average-width letters and stops after `lines` lines.
void ui_text(std::string_view s, int x, int y, int scale = 2, int cols = 74, int lines = 8) {
    if (!gFont.ready) {
#ifndef DAYTONA_GPU
        vita::text(gR, s, x, y, scale, cols, lines);
#endif
        return;
    }
    const int px = scale * 10;
    const int max_w = cols * px * 22 / 64;
    begin_text();
    int cx = x, cy = y, line = 0;
    size_t i = 0;
    while (i < s.size() && line < lines) {
        if (s[i] == '\n') { cx = x; cy += px * 5 / 4; ++line; ++i; continue; }
        size_t j = i; // one word (and the space after it)
        while (j < s.size() && s[j] != ' ' && s[j] != '\n') ++j;
        const std::string_view word = s.substr(i, j - i);
        if (cx > x && cx + text_px(word, px) - x > max_w) { cx = x; cy += px * 5 / 4; ++line; if (line >= lines) break; }
        for (size_t k = i; k < j + (j < s.size() && s[j] == ' ' ? 1 : 0); ++k) {
            const char c = s[k];
            const int gi = (c >= 32 && c < 128) ? c - 32 : 0;
            const SDL_Rect src{(gi % kFontCols) * kCW, (gi / kFontCols) * kCH, kCW, kCH};
            const SDL_Rect dst{cx, cy, kCW * px / kCH, px};
            if (c != ' ') emit_glyph(src, dst);
            cx += gFont.adv[gi] * px / kCH;
        }
        i = j + (j < s.size() && s[j] == ' ' ? 1 : 0);
    }
    end_text();
}

// ---- drawing primitives: SDL_Renderer (CPU app) or the GLES2 renderer's UI list (GPU app)
#ifdef DAYTONA_GPU
void g_color(int r, int g, int b, int a) { gCol = RGBA8(r, g, b, a); }
void g_rect(const SDL_Rect &r) { vita::gl_fill_rect(r.x * gUi, r.y * gUi, r.w * gUi, r.h * gUi, gCol); }
void g_clear() { vita::gl_fill_rect(0, 0, float(gDW), float(gDH), gCol); }
void begin_frame() { if (gGpu) gGpu->prepare_frame(); vita::gl_begin_frame(); }
void end_frame() { vita::gl_end_frame(); }
#else
void g_color(int r, int g, int b, int a) { SDL_SetRenderDrawColor(gR, Uint8(r), Uint8(g), Uint8(b), Uint8(a)); }
void g_rect(const SDL_Rect &r) { SDL_RenderFillRect(gR, &r); }
void g_clear() { SDL_RenderClear(gR); }
void begin_frame() {}
void end_frame() { SDL_RenderPresent(gR); }
#endif

std::string local_ip() {
    std::string best = "NO WIFI";
    ifaddrs *ifs = nullptr;
    if (getifaddrs(&ifs) == 0) {
        for (ifaddrs *p = ifs; p; p = p->ifa_next) {
            if (!p->ifa_addr || p->ifa_addr->sa_family != AF_INET) continue;
            if (!(p->ifa_flags & IFF_UP) || (p->ifa_flags & IFF_LOOPBACK)) continue;
            char buf[INET_ADDRSTRLEN];
            inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in *>(p->ifa_addr)->sin_addr, buf, sizeof buf);
            best = buf;
            if (std::strncmp(p->ifa_name, "en", 2) == 0) break; // WiFi
        }
        freeifaddrs(ifs);
    }
    return best;
}
bool valid_ipv4(const std::string &s) {
    int parts = 0, val = 0, digits = 0;
    for (size_t i = 0; i <= s.size(); ++i) {
        if (i == s.size() || s[i] == '.') {
            if (!digits || val > 255) return false;
            ++parts; val = digits = 0;
        } else if (s[i] >= '0' && s[i] <= '9') { val = val * 10 + (s[i] - '0'); if (++digits > 3) return false; }
        else return false;
    }
    return parts == 4;
}
constexpr int kLinkPort = 15112; // the same on every device; each connects to the next one's IP

// Splash picture shown in the app after the system launch image (BMP: SDL2 has no PNG loader).
struct Splash { SDL_Texture *tex = nullptr; uint32_t gl = 0; bool ready = false; };
Splash load_splash(int W, int H) {
    Splash sp;
    const double aspect = double(W) / double(H);
    const char *name = aspect > 1.65 ? "splash169.bmp" : aspect > 1.42 ? "splash32.bmp" : "splash43.bmp";
    char *base = SDL_GetBasePath();
    if (!base) return sp;
    const std::string p = std::string(base) + name;
    SDL_free(base);
    SDL_Surface *surf = SDL_LoadBMP(p.c_str());
    if (!surf) return sp;
#ifdef DAYTONA_GPU
    SDL_Surface *c = SDL_ConvertSurfaceFormat(surf, SDL_PIXELFORMAT_ABGR8888, 0);
    SDL_FreeSurface(surf);
    if (!c) return sp;
    sp.gl = vita::gl_create_ui_texture(c->w, c->h, c->pixels);
    SDL_FreeSurface(c);
    sp.ready = sp.gl != 0;
#else
    sp.tex = SDL_CreateTextureFromSurface(gR, surf);
    SDL_FreeSurface(surf);
    if (sp.tex) { SDL_SetTextureBlendMode(sp.tex, SDL_BLENDMODE_BLEND); sp.ready = true; }
#endif
    return sp;
}
void draw_splash(const Splash &sp, double alpha) {
    const int a = int(std::clamp(alpha, 0.0, 1.0) * 255.0);
#ifdef DAYTONA_GPU
    const float w = float(gDW), h = float(gDH);
    const uint32_t c = RGBA8(255, 255, 255, a);
    const vita::GlUiVertex v[6] = {{0, 0, 0, 0, c}, {w, 0, 1, 0, c}, {0, h, 0, 1, c}, {w, 0, 1, 0, c}, {w, h, 1, 1, c}, {0, h, 0, 1, c}};
    vita::gl_ui_triangles(sp.gl, v, 6, 0, 0, gDW, gDH);
#else
    SDL_SetTextureAlphaMod(sp.tex, Uint8(a));
    SDL_RenderCopy(gR, sp.tex, nullptr, nullptr);
#endif
}

// Saved options (options.bin): draw mode, FPS counter, mute, renderer (0 = GLES 2.0, 1 = GLES 1.1).
struct Options { uint8_t draw = 1, fps = 1, mute = 0, gles = 0; };
const char *kDrawLabels[] = {"DRAW: EVERY FRAME", "DRAW: EVERY 2ND FRAME", "DRAW: EVERY 3RD FRAME"};
} // namespace

int main(int, char **) {
    mkdir(kDirectory, 0777);
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
    SDL_SetHint(SDL_HINT_IDLE_TIMER_DISABLED, "1");
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0) return 1;
    try {
        const std::string options_file = std::string(kDirectory) + "/options.bin";
        Options opt;
        {
            uint8_t raw[4] = {opt.draw, opt.fps, opt.mute, opt.gles};
            if (load_bytes(options_file, raw, 4)) { opt.draw = std::min<uint8_t>(raw[0], 2); opt.fps = raw[1] != 0; opt.mute = raw[2] != 0; opt.gles = raw[3] != 0; }
        }
        auto save_options = [&]() { const uint8_t raw[4] = {opt.draw, opt.fps, opt.mute, opt.gles}; save_bytes(options_file, raw, 4); };

#ifdef DAYTONA_GPU
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
        SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
        SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
        SDL_Window *window = SDL_CreateWindow("Daytona USA", 0, 0, 1024, 768, SDL_WINDOW_FULLSCREEN | SDL_WINDOW_SHOWN | SDL_WINDOW_OPENGL);
        check(window != nullptr, "create window");
        gWindow = window;
        SDL_GLContext glctx = SDL_GL_CreateContext(window);
        check(glctx != nullptr, "create OpenGL ES 2.0 context");
        SDL_GL_SetSwapInterval(1);
        int ww = 1024, wh = 768;
        SDL_GetWindowSize(window, &ww, &wh);
        if (ww < wh) std::swap(ww, wh);
        gH = wh < 600 ? 480 : 768;
        gW = int(double(gH) * double(ww) / double(wh) + 0.5);
        SDL_GL_GetDrawableSize(window, &gDW, &gDH);
        if (gDW < gDH) std::swap(gDW, gDH);
        gUi = float(gDW) / float(gW);
        vita::gl_set_display(gDW, gDH);
        vita::gl_set_swap([]() { SDL_GL_SwapWindow(gWindow); });
        if (!vita::gl_init()) throw std::runtime_error(std::string("GPU init: ") + vita::gl_error());
        auto gpu = std::make_unique<vita::GpuGlRenderer>();
        if (!gpu->ok()) throw std::runtime_error(std::string("GPU renderer: ") + vita::gl_error());
        gGpu = gpu.get();
        const std::string gpu_name = "GPU GLES 2.0";
#else
        SDL_Window *window = SDL_CreateWindow("Daytona USA", 0, 0, 1024, 768, SDL_WINDOW_FULLSCREEN | SDL_WINDOW_SHOWN);
        check(window != nullptr, "create window");
        gWindow = window;
        int ww = 1024, wh = 768;
        SDL_GetWindowSize(window, &ww, &wh);
        if (ww < wh) std::swap(ww, wh);
        gH = wh < 600 ? 480 : 768;                       // phones get a smaller logical screen
        gW = int(double(gH) * double(ww) / double(wh) + 0.5);
        // The renderer is chosen at start-up: GLES 2.0 (A6 and newer) or GLES 1.1 (legacy A5); it falls back to the other.
        auto make_renderer = [&](bool gles1) {
            SDL_SetHint(SDL_HINT_RENDER_DRIVER, gles1 ? "opengles" : "opengles2");
            return SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
        };
        SDL_Renderer *renderer = make_renderer(opt.gles != 0);
        if (!renderer) { renderer = make_renderer(opt.gles == 0); if (renderer) { opt.gles = !opt.gles; save_options(); } }
        if (!renderer) { SDL_SetHint(SDL_HINT_RENDER_DRIVER, ""); renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED); }
        check(renderer != nullptr, "create renderer");
        gR = renderer;
        SDL_RendererInfo info{};
        SDL_GetRendererInfo(renderer, &info);
        const std::string gpu_name = info.name ? info.name : "?";
        check(SDL_RenderSetLogicalSize(renderer, gW, gH) == 0, "logical size");
        SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
        SDL_Texture *screen = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING,
                                                rt::GameLoop::kWidth, rt::GameLoop::kHeight);
        check(screen != nullptr, "create texture");
        SDL_SetTextureBlendMode(screen, SDL_BLENDMODE_NONE);
#endif
        Splash splash = load_splash(gW, gH);
        load_font();

        const Layout layout = make_layout(gW, gH);
        const bool phone = gH < 600;
        std::vector<float> glow(layout.btns.size(), 0.f);

        vita::Audio audio;
        if (SDL_InitSubSystem(SDL_INIT_AUDIO) == 0) audio.open();
        audio.mute(opt.mute != 0);

        // Multiplayer: link.cfg = three lines (on, frame sync, next cabinet IP)
        bool link_on = false, link_sync = false, keypad = false;
        std::string link_ip = "192.168.1.", ip_edit;
        {
            std::FILE *f = std::fopen((std::string(kDirectory) + "/link.cfg").c_str(), "r");
            if (f) { char a[8] = {}, b[8] = {}, c[64] = {};
                if (std::fscanf(f, "%7s %7s %63s", a, b, c) == 3 && valid_ipv4(c)) { link_on = a[0] == '1'; link_sync = b[0] == '1'; link_ip = c; }
                std::fclose(f); }
        }
        auto save_link_cfg = [&]() {
            if (std::FILE *f = std::fopen((std::string(kDirectory) + "/link.cfg").c_str(), "w")) {
                std::fprintf(f, "%d %d %s\n", link_on ? 1 : 0, link_sync ? 1 : 0, link_ip.c_str()); std::fclose(f); }
        };
        std::unique_ptr<app::TcpLink> link; // declared before the game: outlives it
        std::unique_ptr<rt::GameLoop> game;
        std::vector<uint8_t> saved_eeprom, saved_backup;
        vita::Controls controls;
        rt::TestHold test_hold;
        vita::FrameClock clock(rt::GameLoop::kFrameHz, 1); // one frame per present; lost time is dropped
        bool running = true, menu = true, have_frame = false;
        int page = 0; // 0 main menu, 1 options
        double save_elapsed = 0, splash_t = 0;
        double fps_wall = 0, fps_run_ms = 0; int fps_frames = 0; std::string fps_text;
        uint8_t lamps = 0;
        std::string status = rom_exists() ? std::string("Tap START GAME")
                                          : std::string("ROM not found. Put ") + DAYTONA_ROM_NAME + " in /var/mobile/daytona/";
        const double freq = double(SDL_GetPerformanceFrequency());
        uint64_t previous = SDL_GetPerformanceCounter();
        float tap_x = -1, tap_y = -1;
        constexpr double kSplashHold = 3.0, kSplashFade = 0.8;

        auto save = [&]() {
            if (!game) return true;
            auto one = [&](const char *name, const auto &d, std::vector<uint8_t> &prev) {
                if (d.size() == prev.size() && std::equal(d.begin(), d.end(), prev.begin())) return true;
                if (!save_bytes(save_path(name), d.data(), d.size())) return false;
                prev.assign(d.begin(), d.end());
                return true;
            };
            const bool a = one("ioboard_eeprom.bin", game->board().io().eeprom, saved_eeprom);
            const bool b = one("backup_ram.bin", game->board().backup_ram(), saved_backup);
            if (!a || !b) status = "Save failed";
            return a && b;
        };
        // Menu geometry: iPad has big rows at the left; phones get compact rows that fit 320 pt of height.
        auto row = [&](int i) { return phone ? SDL_Rect{24, 62 + i * 56, 480, 48} : SDL_Rect{60, 150 + i * 80, 600, 64}; };
        auto row_count = [&]() { return page == 0 ? 6 : 5; };
        auto row_label = [&](int i) -> std::string {
            if (page == 0) {
                switch (i) {
                case 0: return game ? "RESUME GAME" : "START GAME";
                case 1: return "RESET GAME";
                case 2: return "OPEN TEST MENU";
                case 3: return "MULTIPLAYER";
                case 4: return "OPTIONS";
                default: return "QUIT";
                }
            }
            if (page == 1) {
                switch (i) {
                case 0:
#ifdef DAYTONA_GPU
                    return "DRAW: EVERY FRAME (GPU)";
#else
                    return kDrawLabels[opt.draw];
#endif
                case 1: return opt.fps ? "FPS COUNTER: ON" : "FPS COUNTER: OFF";
                case 2: return opt.mute ? "SOUND: MUTED" : "SOUND: ON";
                case 3:
#ifdef DAYTONA_GPU
                    return "RENDERER: GPU (GLES 2.0)";
#else
                    return opt.gles ? "RENDERER: GLES 1.1 (A5)" : "RENDERER: GLES 2.0 (A6+)";
#endif
                default: return "BACK";
                }
            }
            switch (i) {
            case 0: return link_on ? "MULTIPLAYER: ON" : "MULTIPLAYER: OFF";
            case 1: return "NEXT CABINET: " + link_ip;
            case 2: return link_sync ? "FRAME SYNC: ON" : "FRAME SYNC: OFF";
            case 3: return "THIS DEVICE: " + local_ip();
            default: return "BACK";
            }
        };
        // IP keypad (3x4 keys, OK / CANCEL)
        auto key_rect = [&](int k) { // k 0..11 keys, 12 = OK, 13 = CANCEL
            const int kw = phone ? 70 : 100, kh = phone ? 44 : 72, g = phone ? 6 : 10, ox = phone ? 24 : 60, oy = phone ? 62 : 150;
            if (k < 12) return SDL_Rect{ox + (k % 3) * (kw + g), oy + (k / 3) * (kh + g), kw, kh};
            return k == 12 ? SDL_Rect{ox, oy + 4 * (kh + g), 2 * kw + g, kh} : SDL_Rect{ox + 2 * (kw + g), oy + 4 * (kh + g), kw, kh};
        };
        const char *kKeyLabels[14] = {"1", "2", "3", "4", "5", "6", "7", "8", "9", ".", "0", "DEL", "OK", "X"};
        auto draw_menu = [&]() {
            g_color(16, 18, 24, 255);
            g_clear();
            g_color(235, 235, 235, 255);
            const char *title = keypad ? "NEXT CABINET IP" : page == 0 ? DAYTONA_TITLE : page == 1 ? "OPTIONS" : "MULTIPLAYER";
            ui_text(title, phone ? 24 : 40, phone ? 8 : 34, phone ? 4 : 5, 60, 1);
            if (keypad) {
                for (int k = 0; k < 14; ++k) {
                    const SDL_Rect r = key_rect(k);
                    g_color(k == 12 ? 40 : 50, k == 12 ? 120 : 56, k == 12 ? 60 : 72, 255);
                    g_rect(r);
                    g_color(255, 200, 70, 255);
                    ui_text(kKeyLabels[k], r.x + 14, r.y + (r.h - 30) / 2, 3, 20, 1);
                }
                g_color(255, 255, 255, 255);
                ui_text(ip_edit.empty() ? "_" : ip_edit + "_", phone ? 270 : 420, phone ? 80 : 170, phone ? 4 : 6, 40, 1);
                g_color(220, 220, 225, 255);
                ui_text("Type the other cabinet's WiFi address (shown on its MULTIPLAYER page).",
                        phone ? 270 : 420, phone ? 140 : 280, 2, phone ? 30 : 44, 4);
            } else {
                for (int i = 0; i < row_count(); ++i) {
                    const SDL_Rect r = row(i);
                    g_color(50, 56, 72, 255);
                    g_rect(r);
                    g_color(255, 200, 70, 255);
                    ui_text(row_label(i), r.x + 20, r.y + (r.h - 30) / 2, 3, 60, 1);
                }
                g_color(220, 220, 225, 255);
                if (page == 1)
                    ui_text("Draw modes skip picture updates only. The renderer applies after you restart the app.",
                            phone ? 24 : 40, phone ? 340 : 570, 2, phone ? 70 : 110, 3);
                if (page == 2)
                    ui_text("Both devices on the same WiFi. Enter the other one's address in each. In the game's TEST MENU set CABINET: TWIN and LINK ID: one MASTER, one SLAVE. Restart the game after changing.",
                            phone ? 24 : 40, phone ? 340 : 570, 2, phone ? 70 : 110, 4);
            }
            g_color(220, 220, 225, 255);
            ui_text(status + "  [" + gpu_name + "]", phone ? 24 : 40, phone ? 415 : 665, 2, phone ? 70 : 110, 3);
        };
        auto start = [&]() {
            if (!save()) return false;
            game.reset(); link.reset(); have_frame = false; audio.pause();
            status = "Loading and checking your ROM set...";
            begin_frame(); draw_menu(); end_frame();
            try {
                auto images = rt::import_rom_set(rom_path());
                game = std::make_unique<rt::GameLoop>(std::move(images));
                load_nv("ioboard_eeprom.bin", game->board().io().eeprom);
                load_nv("backup_ram.bin", game->board().backup_ram());
                saved_eeprom.assign(game->board().io().eeprom.begin(), game->board().io().eeprom.end());
                saved_backup = game->board().backup_ram();
#ifdef DAYTONA_GPU
                game->board().video().set_external_3d(true);       // the GPU draws the 3D and the System 24 layers
                game->board().video().set_gpu_background(false);
                gGpu->reset_materials();
#else
                game->set_frame_skip(opt.draw);
#endif
                if (link_on) {
                    link = std::make_unique<app::TcpLink>(uint16_t(kLinkPort), link_ip + ":" + std::to_string(kLinkPort));
                    if (!link->error().empty()) { status = "Link: " + link->error(); link.reset(); }
                    else game->board().set_link(link.get(), link_sync);
                }
                controls = vita::Controls{}; test_hold.cancel(); save_elapsed = 0; lamps = 0;
                if (status.rfind("Link:", 0) != 0) status = "Touch: slide STEER, hold GAS/BRAKE";
                return true;
            } catch (const std::exception &e) { status = e.what(); return false; }
        };
        auto reset_clock = [&]() { clock.reset(); previous = SDL_GetPerformanceCounter(); fps_wall = fps_run_ms = 0; fps_frames = 0; audio.set_speed(1.0); };

        while (running) {
            SDL_Event ev; tap_x = tap_y = -1;
            while (SDL_PollEvent(&ev)) {
                if (ev.type == SDL_QUIT) running = false;
                else if (ev.type == SDL_FINGERDOWN || ev.type == SDL_FINGERMOTION) finger_event(ev.tfinger, true);
                else if (ev.type == SDL_FINGERUP) { tap_x = ev.tfinger.x * gW; tap_y = ev.tfinger.y * gH; finger_event(ev.tfinger, false); }
                else if (ev.type == SDL_APP_WILLENTERBACKGROUND) { if (!menu) { menu = true; page = 0; audio.pause(); save(); } }
                else if (ev.type == SDL_APP_DIDENTERFOREGROUND) reset_clock();
            }
            if (!running) break;
            const uint64_t now = SDL_GetPerformanceCounter();
            const double elapsed = double(now - previous) / freq; previous = now;

            // Splash: held, then faded out; a tap skips ahead to the fade.
            splash_t += elapsed;
            if (splash.ready && splash_t < kSplashHold + kSplashFade) {
                if (tap_x >= 0 && splash_t < kSplashHold) splash_t = kSplashHold;
                tap_x = -1;
            }
            if (!menu && tap_x >= 0 && inside(layout.menu, tap_x, tap_y)) { menu = true; page = 0; audio.pause(); save(); reset_clock(); }
            if (menu && tap_x >= 0 && keypad) {
                for (int k = 0; k < 14; ++k) if (inside(key_rect(k), tap_x, tap_y)) {
                    if (k < 10 || k == 10) { if (ip_edit.size() < 15) ip_edit += kKeyLabels[k][0]; }
                    else if (k == 9) { if (ip_edit.size() < 15) ip_edit += '.'; }
                    else if (k == 11) { if (!ip_edit.empty()) ip_edit.pop_back(); }
                    else if (k == 12) {
                        if (valid_ipv4(ip_edit)) { link_ip = ip_edit; save_link_cfg(); keypad = false; status = "Saved. Restart the game to link."; }
                        else status = "That is not an IPv4 address (like 192.168.1.20)";
                    } else keypad = false;
                    break;
                }
            } else if (menu && tap_x >= 0) {
                for (int i = 0; i < row_count(); ++i) if (inside(row(i), tap_x, tap_y)) {
                    if (page == 0) {
                        switch (i) {
                        case 0: if (game || start()) { menu = false; reset_clock(); } break;
                        case 1: if (start()) { menu = false; reset_clock(); } break;
                        case 2:
                            if (game) { test_hold.arm(); menu = false; reset_clock(); status = "Test menu opening: RED moves, START selects"; }
                            else status = "Start the game first";
                            break;
                        case 3: page = 2; break;
                        case 4: page = 1; break;
                        default: save(); std::_Exit(0); // QUIT: leave at once (iOS has no clean quit)
                        }
                    } else if (page == 1) {
                        switch (i) {
                        case 0: opt.draw = uint8_t((opt.draw + 1) % 3);
#ifndef DAYTONA_GPU
                            if (game) game->set_frame_skip(opt.draw);
#endif
                            save_options(); break;
                        case 1: opt.fps = !opt.fps; save_options(); break;
                        case 2: opt.mute = !opt.mute; audio.mute(opt.mute != 0); save_options(); break;
                        case 3:
#ifdef DAYTONA_GPU
                            status = "This is the GPU app: it always uses GLES 2.0"; break;
#else
                            opt.gles = !opt.gles; save_options(); status = "Restart the app to switch the renderer"; break;
#endif
                        default: page = 0; break;
                        }
                    } else {
                        switch (i) {
                        case 0: link_on = !link_on; save_link_cfg(); status = "Restart the game (RESET GAME) to apply"; break;
                        case 1: keypad = true; ip_edit = link_ip; break;
                        case 2: link_sync = !link_sync; save_link_cfg(); status = "Restart the game (RESET GAME) to apply"; break;
                        case 3: break;
                        default: page = 0; break;
                        }
                    }
                    break; // the row list may have changed
                }
            }
            if (game && !menu) {
                const int frames = clock.advance(elapsed);
                try {
                    const Touch touch = read_touch(layout);
                    const uint64_t t0 = SDL_GetPerformanceCounter();
                    for (int n = 0; n < frames; ++n) {
                        const auto in = controls.sample(touch.pad);
                        rt::Inputs m;
                        m.steer = in.steer; m.accel = in.accel; m.brake = in.brake;
                        m.in0 = uint8_t(in.in0 & ~touch.cab); m.in1 = in.in1; m.in2 = in.in2;
                        test_hold.apply(game->frames(), m.in0);
                        game->run_frame(m);
                        if (game->sound()) audio.push(*game->sound());
                        have_frame = true;
                    }
                    if (frames) lamps = game->board().read_byte(kLampAddress);
                    fps_run_ms += double(SDL_GetPerformanceCounter() - t0) * 1000.0 / freq;
                    fps_frames += frames;
#ifndef DAYTONA_GPU
                    if (frames) SDL_UpdateTexture(screen, nullptr, game->screen().data(), rt::GameLoop::kWidth * int(sizeof(uint32_t)));
#endif
                    fps_wall += elapsed;
                    if (fps_wall >= 1.0) {
                        const double fps = fps_frames / fps_wall;
                        audio.set_speed(fps / rt::GameLoop::kFrameHz); // slow game: sound slows with it, no gaps
                        char buf[96];
                        std::snprintf(buf, sizeof buf, "GAME %d FPS  %.1f MS  LAMP %02X", int(fps + 0.5),
                                      fps_frames ? fps_run_ms / fps_frames : 0.0, unsigned(lamps));
                        fps_text = buf; fps_wall = fps_run_ms = 0; fps_frames = 0;
                    }
                    save_elapsed += elapsed;
                    if (save_elapsed >= 5.0) { save(); save_elapsed = 0; }
                } catch (const std::exception &e) { status = e.what(); menu = true; audio.pause(); game.reset(); have_frame = false; }
            } else clock.reset();

            begin_frame();
            if (menu) draw_menu();
            else {
                g_color(0, 0, 0, 255);
                g_clear();
                if (have_frame) {
#ifdef DAYTONA_GPU
                    gpu->draw(game->board().video());
#else
                    const int w = gH * rt::GameLoop::kWidth / rt::GameLoop::kHeight;
                    const SDL_Rect dst{(gW - w) / 2, 0, w, gH};
                    SDL_RenderCopy(renderer, screen, nullptr, &dst);
#endif
                }
                // touch overlay: lamp buttons glow (brighter fill) when the game lights them
                g_color(255, 255, 255, 40);
                g_rect(layout.steer);
                g_rect(layout.test);
                g_rect(layout.menu);
                for (size_t i = 0; i < layout.btns.size(); ++i) {
                    const Btn &b = layout.btns[i];
                    if (b.lamp) {
                        const float target = (lamps & b.lamp) ? 1.f : 0.f;
                        glow[i] += (target - glow[i]) * 0.5f;
                        g_color(b.cr, b.cg, b.cb, uint8_t(48 + glow[i] * 170));
                    } else g_color(b.cr, b.cg, b.cb, 40);
                    g_rect(b.r);
                }
                g_color(255, 255, 255, 210);
                ui_text("STEER", layout.steer.x + 8, layout.steer.y + 8, 2, 20, 1);
                ui_text("TEST", layout.test.x + 8, layout.test.y + 8, 2, 12, 1);
                ui_text("MENU", layout.menu.x + 8, layout.menu.y + 8, 2, 12, 1);
                for (const auto &b : layout.btns) ui_text(b.label, b.r.x + 8, b.r.y + 8, 2, 12, 1);
                if (opt.fps && !fps_text.empty()) {
                    g_color(255, 220, 80, 255);
                    ui_text(fps_text, layout.menu.x + layout.menu.w + 24, layout.menu.y + layout.menu.h + 8, 2, 60, 1);
                }
                if (link_on) {
                    std::string ls = "LINK: ";
                    const rt::CommBoard *cb = game ? game->board().comm_board() : nullptr;
                    if (!cb) ls += "STARTING";
                    else switch (cb->link()) {
                        case rt::CommBoard::Link::Off: ls += "SET LINK ID IN TEST MODE"; break;
                        case rt::CommBoard::Link::Waiting: ls += link && link->tx_open() ? "NEXT CABINET REACHED, WAITING" : "WAITING FOR THE OTHER CABINET"; break;
                        case rt::CommBoard::Link::Up: ls += "CABINET " + std::to_string(cb->id()) + " OF " + std::to_string(cb->count()); break;
                        default: ls += "LOST - RESET GAME"; break;
                    }
                    g_color(120, 235, 140, 255);
                    ui_text(ls, layout.menu.x + layout.menu.w + 24, layout.menu.y + layout.menu.h + 34, 2, 60, 1);
                }
            }
            if (splash.ready && splash_t < kSplashHold + kSplashFade)
                draw_splash(splash, splash_t < kSplashHold ? 1.0 : 1.0 - (splash_t - kSplashHold) / kSplashFade);
            end_frame();
        }
        save();
        audio.close();
#ifdef DAYTONA_GPU
        gGpu = nullptr;
        gpu->shutdown();
        gpu.reset();
        vita::gl_fini();
        SDL_GL_DeleteContext(glctx);
#endif
    } catch (const std::exception &e) {
        std::fprintf(stderr, "fatal: %s\n", e.what());
        write_error_log(e.what());
        SDL_Quit();
        return 1;
    }
    SDL_Quit();
    return 0;
}
