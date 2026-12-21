// iOS 9 / armv7 (iPad 2) CPU-rendered frontend. Derived from platform/vita/main.cpp:
// same native runtime, SDL2 window + streaming texture, touch overlay instead of a pad.
// Jailbroken device: ROM and saves live in /var/mobile/daytona/.
#include <SDL.h>
#include <sys/stat.h>
#include <algorithm>
#include <cstdio>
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

namespace {
constexpr const char *kDirectory = "/var/mobile/daytona";
#ifndef DAYTONA_ROM_NAME
#define DAYTONA_ROM_NAME "daytona.zip"
#endif
constexpr int kW = 1024, kH = 768; // iPad 2 landscape, logical size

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
    f.down = down; f.id = e.fingerId; f.x = e.x * kW; f.y = e.y * kH;
}
bool inside(const SDL_Rect &r, float x, float y) { return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h; }

struct Btn { SDL_Rect r; uint32_t bit; const char *label; };
const SDL_Rect kSteer{16, 560, 520, 192};
const Btn kBtns[] = {
    {{560, 560, 200, 192}, vita::L, "BRAKE"},  {{780, 560, 228, 192}, vita::R, "GAS"},
    {{16, 430, 112, 100}, vita::Down, "GEAR-"}, {{144, 430, 112, 100}, vita::Up, "GEAR+"},
    {{540, 12, 110, 64}, vita::Cross, "V1"},    {{660, 12, 110, 64}, vita::Circle, "V2"},
    {{780, 12, 110, 64}, vita::Square, "V3"},   {{900, 12, 108, 64}, vita::Triangle, "V4"},
    {{16, 12, 110, 64}, vita::Select, "COIN"},  {{136, 12, 110, 64}, vita::Start, "START"},
};
const SDL_Rect kMenuBtn{256, 12, 110, 64};

vita::Pad read_pad() {
    vita::Pad pad;
    for (const auto &f : fingers) {
        if (!f.down) continue;
        if (inside(kSteer, f.x, f.y)) {
            const float n = std::clamp((f.x - (kSteer.x + kSteer.w / 2)) / (kSteer.w / 2.f), -1.f, 1.f);
            pad.lx = uint8_t(std::clamp(int(128 + n * 127), 0, 255));
        }
        for (const auto &b : kBtns) if (inside(b.r, f.x, f.y)) pad.buttons |= b.bit;
    }
    return pad;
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
template<class C> void load_nv(const std::string &name, C &data) {
    load_bytes(std::string(kDirectory) + "/" + name, data.data(), data.size());
}
void check(bool ok, const char *what) { if (!ok) throw std::runtime_error(std::string(what) + ": " + SDL_GetError()); }
} // namespace

int main(int, char **) {
    mkdir(kDirectory, 0777);
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
    SDL_SetHint(SDL_HINT_IDLE_TIMER_DISABLED, "1");
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0) return 1;
    try {
        SDL_Window *window = SDL_CreateWindow("Daytona USA", 0, 0, kW, kH, SDL_WINDOW_FULLSCREEN | SDL_WINDOW_SHOWN);
        check(window != nullptr, "create window");
        SDL_Renderer *renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
        if (!renderer) renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED);
        check(renderer != nullptr, "create renderer");
        check(SDL_RenderSetLogicalSize(renderer, kW, kH) == 0, "logical size");
        SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
        SDL_Texture *screen = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING,
                                                rt::GameLoop::kWidth, rt::GameLoop::kHeight);
        check(screen != nullptr, "create texture");
        SDL_SetTextureBlendMode(screen, SDL_BLENDMODE_NONE);

        vita::Audio audio;
        if (SDL_InitSubSystem(SDL_INIT_AUDIO) == 0) audio.open();
        uint8_t mute_setting = 0;
        load_bytes(std::string(kDirectory) + "/mute.bin", &mute_setting, 1);
        bool muted = mute_setting != 0;
        audio.mute(muted);

        std::unique_ptr<rt::GameLoop> game;
        std::vector<uint8_t> saved_eeprom, saved_backup;
        vita::Controls controls;
        vita::FrameClock clock(rt::GameLoop::kFrameHz, 1); // one frame per present; lost time is dropped
        bool running = true, menu = true, have_frame = false;
        uint8_t pulse = 0;
        double save_elapsed = 0;
        std::string status = std::string("Put ") + DAYTONA_ROM_NAME + " in /var/mobile/daytona/ then tap START GAME";
        const double freq = double(SDL_GetPerformanceFrequency());
        uint64_t previous = SDL_GetPerformanceCounter();
        float tap_x = -1, tap_y = -1;

        auto save = [&]() {
            if (!game) return true;
            auto one = [&](const char *name, const auto &d, std::vector<uint8_t> &prev) {
                if (d.size() == prev.size() && std::equal(d.begin(), d.end(), prev.begin())) return true;
                if (!save_bytes(std::string(kDirectory) + "/" + name, d.data(), d.size())) return false;
                prev.assign(d.begin(), d.end());
                return true;
            };
            const bool a = one("ioboard_eeprom.bin", game->board().io().eeprom, saved_eeprom);
            const bool b = one("backup_ram.bin", game->board().backup_ram(), saved_backup);
            if (!a || !b) status = "Save failed";
            return a && b;
        };
        const char *labels_on[] = {"START GAME", "RESET GAME", "TEST SWITCH", "SERVICE COIN", "SOUND: ON", "SAVE AND QUIT"};
        auto row = [](int i) { return SDL_Rect{60, 150 + i * 80, 600, 64}; };
        auto draw_menu = [&]() {
            SDL_SetRenderDrawColor(renderer, 16, 18, 24, 255);
            SDL_RenderClear(renderer);
            SDL_SetRenderDrawColor(renderer, 235, 235, 235, 255);
            vita::text(renderer, "DAYTONA RECOMP - IOS 9 / IPAD 2", 40, 40, 4, 60, 1);
            for (int i = 0; i < 6; ++i) {
                const SDL_Rect r = row(i);
                SDL_SetRenderDrawColor(renderer, 50, 56, 72, 255);
                SDL_RenderFillRect(renderer, &r);
                SDL_SetRenderDrawColor(renderer, 255, 200, 70, 255);
                std::string label = labels_on[i];
                if (i == 0 && game) label = "RESUME GAME";
                if (i == 4) label = muted ? "SOUND: MUTED" : "SOUND: ON";
                vita::text(renderer, label, r.x + 20, r.y + 20, 3, 40, 1);
            }
            SDL_SetRenderDrawColor(renderer, 220, 220, 225, 255);
            vita::text(renderer, status, 40, 660, 2, 80, 4);
        };
        auto start = [&]() {
            if (!save()) return false;
            game.reset(); have_frame = false; audio.pause();
            status = "Loading and checking your ROM set...";
            draw_menu(); SDL_RenderPresent(renderer);
            try {
                auto images = rt::import_rom_set(std::string(kDirectory) + "/" DAYTONA_ROM_NAME);
                game = std::make_unique<rt::GameLoop>(std::move(images));
                load_nv("ioboard_eeprom.bin", game->board().io().eeprom);
                load_nv("backup_ram.bin", game->board().backup_ram());
                saved_eeprom.assign(game->board().io().eeprom.begin(), game->board().io().eeprom.end());
                saved_backup = game->board().backup_ram();
                controls = vita::Controls{}; pulse = 0; save_elapsed = 0;
                status = "Touch: slide STEER, hold GAS/BRAKE";
                return true;
            } catch (const std::exception &e) { status = e.what(); return false; }
        };
        auto reset_clock = [&]() { clock.reset(); previous = SDL_GetPerformanceCounter(); };

        while (running) {
            SDL_Event ev; tap_x = tap_y = -1;
            while (SDL_PollEvent(&ev)) {
                if (ev.type == SDL_QUIT) running = false;
                else if (ev.type == SDL_FINGERDOWN || ev.type == SDL_FINGERMOTION) finger_event(ev.tfinger, true);
                else if (ev.type == SDL_FINGERUP) { tap_x = ev.tfinger.x * kW; tap_y = ev.tfinger.y * kH; finger_event(ev.tfinger, false); }
                else if (ev.type == SDL_APP_WILLENTERBACKGROUND) { if (!menu) { menu = true; audio.pause(); save(); } }
                else if (ev.type == SDL_APP_DIDENTERFOREGROUND) reset_clock();
            }
            if (!running) break;
            if (!menu && tap_x >= 0 && inside(kMenuBtn, tap_x, tap_y)) { menu = true; audio.pause(); save(); reset_clock(); }
            if (menu && tap_x >= 0) {
                for (int i = 0; i < 6; ++i) if (inside(row(i), tap_x, tap_y)) {
                    switch (i) {
                    case 0: if (game || start()) { menu = false; reset_clock(); } break;
                    case 1: if (start()) { menu = false; reset_clock(); } break;
                    case 2: case 3: if (game) { pulse = i == 2 ? 0x04 : 0x08; menu = false; reset_clock(); } else status = "Start the game first"; break;
                    case 4: muted = !muted; audio.mute(muted); mute_setting = muted; save_bytes(std::string(kDirectory) + "/mute.bin", &mute_setting, 1); break;
                    case 5: if (save()) running = false; break;
                    }
                }
            }
            const uint64_t now = SDL_GetPerformanceCounter();
            const double elapsed = double(now - previous) / freq; previous = now;
            if (game && !menu) {
                const int frames = clock.advance(elapsed);
                try {
                    const vita::Pad pad = read_pad();
                    for (int n = 0; n < frames; ++n) {
                        const auto in = controls.sample(pad);
                        rt::Inputs m;
                        m.steer = in.steer; m.accel = in.accel; m.brake = in.brake;
                        m.in0 = uint8_t(in.in0 & ~pulse); m.in1 = in.in1; m.in2 = in.in2;
                        game->run_frame(m); pulse = 0;
                        if (game->sound()) audio.push(*game->sound());
                        have_frame = true;
                    }
                    if (frames) SDL_UpdateTexture(screen, nullptr, game->screen().data(), rt::GameLoop::kWidth * int(sizeof(uint32_t)));
                    save_elapsed += elapsed;
                    if (save_elapsed >= 5.0) { save(); save_elapsed = 0; }
                } catch (const std::exception &e) { status = e.what(); menu = true; audio.pause(); game.reset(); have_frame = false; }
            } else clock.reset();

            if (menu) draw_menu();
            else {
                SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
                SDL_RenderClear(renderer);
                if (have_frame) {
                    const int w = kH * rt::GameLoop::kWidth / rt::GameLoop::kHeight;
                    const SDL_Rect dst{(kW - w) / 2, 0, w, kH};
                    SDL_RenderCopy(renderer, screen, nullptr, &dst);
                }
                // touch overlay
                SDL_SetRenderDrawColor(renderer, 255, 255, 255, 40);
                SDL_RenderFillRect(renderer, &kSteer);
                for (const auto &b : kBtns) SDL_RenderFillRect(renderer, &b.r);
                SDL_RenderFillRect(renderer, &kMenuBtn);
                SDL_SetRenderDrawColor(renderer, 255, 255, 255, 200);
                vita::text(renderer, "STEER", kSteer.x + 8, kSteer.y + 8, 2, 20, 1);
                for (const auto &b : kBtns) vita::text(renderer, b.label, b.r.x + 8, b.r.y + 8, 2, 12, 1);
                vita::text(renderer, "MENU", kMenuBtn.x + 8, kMenuBtn.y + 8, 2, 12, 1);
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
