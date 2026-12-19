// Daytona USA - iOS 9 / armv7 frontend (iPad 2, iPhone 4s and up). Derived from platform/vita/main.cpp:
// the same native runtime, an SDL2 window + streaming texture, a touch overlay instead of a pad.
// Jailbroken device: the ROM is bundled in the .app or in /var/mobile/daytona/ (saves go there).
#include <SDL.h>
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
#include "runtime/game_loop.h"
#include "runtime/rom_import.h"
#include "runtime/test_hold.h"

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

// Splash picture shown in the app after the system launch image (BMP: SDL2 has no PNG loader).
SDL_Texture *load_splash(SDL_Renderer *r, int W, int H) {
    const double aspect = double(W) / double(H);
    const char *name = aspect > 1.65 ? "splash169.bmp" : aspect > 1.42 ? "splash32.bmp" : "splash43.bmp";
    char *base = SDL_GetBasePath();
    if (!base) return nullptr;
    const std::string p = std::string(base) + name;
    SDL_free(base);
    SDL_Surface *s = SDL_LoadBMP(p.c_str());
    if (!s) return nullptr;
    SDL_Texture *t = SDL_CreateTextureFromSurface(r, s);
    SDL_FreeSurface(s);
    if (t) SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    return t;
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

        SDL_Window *window = SDL_CreateWindow("Daytona USA", 0, 0, 1024, 768, SDL_WINDOW_FULLSCREEN | SDL_WINDOW_SHOWN);
        check(window != nullptr, "create window");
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
        SDL_RendererInfo info{};
        SDL_GetRendererInfo(renderer, &info);
        const std::string gpu_name = info.name ? info.name : "?";
        check(SDL_RenderSetLogicalSize(renderer, gW, gH) == 0, "logical size");
        SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
        SDL_Texture *screen = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING,
                                                rt::GameLoop::kWidth, rt::GameLoop::kHeight);
        check(screen != nullptr, "create texture");
        SDL_SetTextureBlendMode(screen, SDL_BLENDMODE_NONE);
        SDL_Texture *splash = load_splash(renderer, gW, gH);

        const Layout layout = make_layout(gW, gH);
        const bool phone = gH < 600;
        std::vector<float> glow(layout.btns.size(), 0.f);

        vita::Audio audio;
        if (SDL_InitSubSystem(SDL_INIT_AUDIO) == 0) audio.open();
        audio.mute(opt.mute != 0);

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
        auto row_count = [&]() { return 5; };
        auto row_label = [&](int i) -> std::string {
            if (page == 0) {
                switch (i) {
                case 0: return game ? "RESUME GAME" : "START GAME";
                case 1: return "RESET GAME";
                case 2: return "OPEN TEST MENU";
                case 3: return "OPTIONS";
                default: return "QUIT";
                }
            }
            switch (i) {
            case 0: return kDrawLabels[opt.draw];
            case 1: return opt.fps ? "FPS COUNTER: ON" : "FPS COUNTER: OFF";
            case 2: return opt.mute ? "SOUND: MUTED" : "SOUND: ON";
            case 3: return opt.gles ? "RENDERER: GLES 1.1 (A5)" : "RENDERER: GLES 2.0 (A6+)";
            default: return "BACK";
            }
        };
        auto draw_menu = [&]() {
            SDL_SetRenderDrawColor(renderer, 16, 18, 24, 255);
            SDL_RenderClear(renderer);
            SDL_SetRenderDrawColor(renderer, 235, 235, 235, 255);
            if (page == 0) vita::text(renderer, DAYTONA_TITLE, phone ? 24 : 40, phone ? 14 : 40, phone ? 3 : 4, 60, 1);
            else vita::text(renderer, "OPTIONS", phone ? 24 : 40, phone ? 14 : 40, phone ? 3 : 4, 60, 1);
            for (int i = 0; i < row_count(); ++i) {
                const SDL_Rect r = row(i);
                SDL_SetRenderDrawColor(renderer, 50, 56, 72, 255);
                SDL_RenderFillRect(renderer, &r);
                SDL_SetRenderDrawColor(renderer, 255, 200, 70, 255);
                vita::text(renderer, row_label(i), r.x + 20, r.y + (r.h - 21) / 2, 3, 40, 1);
            }
            SDL_SetRenderDrawColor(renderer, 220, 220, 225, 255);
            if (page == 1)
                vita::text(renderer, "Draw modes skip picture updates only. Renderer applies after you restart the app.",
                           phone ? 24 : 40, phone ? 340 : 570, 2, phone ? 56 : 80, 3);
            vita::text(renderer, status + "  [" + gpu_name + "]", phone ? 24 : 40, phone ? 400 : 660, 2, phone ? 56 : 80, 4);
        };
        auto start = [&]() {
            if (!save()) return false;
            game.reset(); have_frame = false; audio.pause();
            status = "Loading and checking your ROM set...";
            draw_menu(); SDL_RenderPresent(renderer);
            try {
                auto images = rt::import_rom_set(rom_path());
                game = std::make_unique<rt::GameLoop>(std::move(images));
                load_nv("ioboard_eeprom.bin", game->board().io().eeprom);
                load_nv("backup_ram.bin", game->board().backup_ram());
                saved_eeprom.assign(game->board().io().eeprom.begin(), game->board().io().eeprom.end());
                saved_backup = game->board().backup_ram();
                game->set_frame_skip(opt.draw);
                controls = vita::Controls{}; test_hold.cancel(); save_elapsed = 0; lamps = 0;
                status = "Touch: slide STEER, hold GAS/BRAKE";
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
            if (splash && splash_t < kSplashHold + kSplashFade) {
                if (tap_x >= 0 && splash_t < kSplashHold) splash_t = kSplashHold;
                tap_x = -1;
            }
            if (!menu && tap_x >= 0 && inside(layout.menu, tap_x, tap_y)) { menu = true; page = 0; audio.pause(); save(); reset_clock(); }
            if (menu && tap_x >= 0) {
                for (int i = 0; i < row_count(); ++i) if (inside(row(i), tap_x, tap_y)) {
                    if (page == 0) {
                        switch (i) {
                        case 0: if (game || start()) { menu = false; reset_clock(); } break;
                        case 1: if (start()) { menu = false; reset_clock(); } break;
                        case 2:
                            if (game) { test_hold.arm(); menu = false; reset_clock(); status = "Test menu opening: RED moves, START selects"; }
                            else status = "Start the game first";
                            break;
                        case 3: page = 1; break;
                        default: save(); std::_Exit(0); // QUIT: leave at once (iOS has no clean quit)
                        }
                    } else {
                        switch (i) {
                        case 0: opt.draw = uint8_t((opt.draw + 1) % 3); if (game) game->set_frame_skip(opt.draw); save_options(); break;
                        case 1: opt.fps = !opt.fps; save_options(); break;
                        case 2: opt.mute = !opt.mute; audio.mute(opt.mute != 0); save_options(); break;
                        case 3: opt.gles = !opt.gles; save_options(); status = "Restart the app to switch the renderer"; break;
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
                    if (frames) SDL_UpdateTexture(screen, nullptr, game->screen().data(), rt::GameLoop::kWidth * int(sizeof(uint32_t)));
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

            if (menu) draw_menu();
            else {
                SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
                SDL_RenderClear(renderer);
                if (have_frame) {
                    const int w = gH * rt::GameLoop::kWidth / rt::GameLoop::kHeight;
                    const SDL_Rect dst{(gW - w) / 2, 0, w, gH};
                    SDL_RenderCopy(renderer, screen, nullptr, &dst);
                }
                // touch overlay: lamp buttons glow (brighter fill) when the game lights them
                SDL_SetRenderDrawColor(renderer, 255, 255, 255, 40);
                SDL_RenderFillRect(renderer, &layout.steer);
                SDL_RenderFillRect(renderer, &layout.test);
                SDL_RenderFillRect(renderer, &layout.menu);
                for (size_t i = 0; i < layout.btns.size(); ++i) {
                    const Btn &b = layout.btns[i];
                    if (b.lamp) {
                        const float target = (lamps & b.lamp) ? 1.f : 0.f;
                        glow[i] += (target - glow[i]) * 0.5f;
                        SDL_SetRenderDrawColor(renderer, b.cr, b.cg, b.cb, uint8_t(48 + glow[i] * 170));
                    } else SDL_SetRenderDrawColor(renderer, b.cr, b.cg, b.cb, 40);
                    SDL_RenderFillRect(renderer, &b.r);
                }
                SDL_SetRenderDrawColor(renderer, 255, 255, 255, 210);
                vita::text(renderer, "STEER", layout.steer.x + 8, layout.steer.y + 8, 2, 20, 1);
                vita::text(renderer, "TEST", layout.test.x + 8, layout.test.y + 8, 2, 12, 1);
                vita::text(renderer, "MENU", layout.menu.x + 8, layout.menu.y + 8, 2, 12, 1);
                for (const auto &b : layout.btns) vita::text(renderer, b.label, b.r.x + 8, b.r.y + 8, 2, 12, 1);
                if (opt.fps && !fps_text.empty()) {
                    SDL_SetRenderDrawColor(renderer, 255, 220, 80, 255);
                    vita::text(renderer, fps_text, layout.menu.x + layout.menu.w + 24, layout.menu.y + layout.menu.h + 8, 2, 40, 1);
                }
            }
            if (splash && splash_t < kSplashHold + kSplashFade) {
                const double a = splash_t < kSplashHold ? 1.0 : 1.0 - (splash_t - kSplashHold) / kSplashFade;
                SDL_SetTextureAlphaMod(splash, uint8_t(std::clamp(a, 0.0, 1.0) * 255.0));
                SDL_RenderCopy(renderer, splash, nullptr, nullptr);
            }
            SDL_RenderPresent(renderer);
        }
        save();
        audio.close();
    } catch (const std::exception &e) {
        std::fprintf(stderr, "fatal: %s\n", e.what());
        SDL_Quit();
        return 1;
    }
    SDL_Quit();
    return 0;
}
