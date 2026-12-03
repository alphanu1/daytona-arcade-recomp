// Xbox 360 frontend (xsdk): the shared board runtime and the recompiled game,
// the CPU renderer's screen through the GPU (video_xenos.c), controller 1
// through XamInputGetState, sound through xsdk's audio driver. Modelled on
// the Vita's CPU-renderer frontend (platform/vita/main.cpp).
//
// Threads, by hardware thread (xsdk places a new thread on its creator's, so
// each moves itself; xsdk docs/GUIDE.md, "Threads and where they run"):
//   0  main: the i960 and TGP code, the GPU, the menu, the 3D layer's first band
//   2  sound: the sound board's 68000 code and chips, a frame behind the main
//      board (GameLoop::SoundPacket), on another core
//   4  audio: resampling to 48 kHz, feeding the kernel's driver, which calls
//      back on hardware thread 4 too
//   1 3 5 4 2  the 3D layer's other bands (rt::RasterPool), as many as the
//      menu's 3D THREADS asks for, the busy threads' cores last
//
// RENDERER: CPU draws the 3D layer exactly, as the arcade's (rt::Raster, in
// bands on the threads above); GPU hands the polygons to Xenos instead
// (gpu/model2_xenos.h): the System 24 layers behind and in front stay the
// CPU's, the polygons go between them.
//
// Files are beside the .xex, on game: (the folder it was started from):
//   daytona93.zip (or roms/daytona93.zip)  the ROM set, as MAME names it
//   save/<set>/                              the settings EEPROM, backup RAM, frontend settings
//   dashboard.txt                            optional: the .xex Quit goes to, e.g. usb:\Aurora\Aurora.xex
#include "audio_mixer.h"
#include "cabinet_defaults.h"
#include "pad_controls.h"
#include "video_xenos.h"
#include "gpu/model2_xenos.h"
#include "gpu/system24_xenos.h"
#include "controls.h" // platform/vita: its FrameClock paces the board to real time

#include "runtime/game_loop.h"
#include "runtime/rom_import.h"

#include "xsdk/audio.h"
#include "xsdk/kernel.h"
#include "xsdk/log.h"
#include "xsdk/thread.h"
#include "xsdk/xam.h"

#include <sys/stat.h>
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifndef M2_ROMSET
#error "M2_ROMSET must name the ROM set the game code was generated from"
#endif

namespace {

constexpr const char *kSet = M2_ROMSET;
constexpr uint32_t kMainThread = 0, kSoundThread = 2, kAudioThread = 4, kDiskThread = 5;
// Where the 3D layer's bands after the first go, in order (the menu's 3D THREADS, up to 6).
constexpr uint32_t kRasterThreads[] = {1, 3, 5, 4, 2};
constexpr int kMaxRasterThreads = 1 + int(sizeof kRasterThreads / sizeof kRasterThreads[0]);
constexpr uint32_t kWhite = 0xFFEBEBEB, kGold = 0xFFFFC846, kGrey = 0xFF9A9AA0, kBlack = 0xFF000000;
constexpr uint32_t kMenuBackground = 0xFF10121A;

uint64_t now_us() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return uint64_t(t.tv_sec) * 1000000u + uint64_t(t.tv_nsec) / 1000u;
}

// Where a game frame's time goes, summed between log lines (microseconds): the runtime's stages
// (rt::FrameProfile, rt::VideoProfile) and the frontend's own.
struct Perf {
    uint64_t frames = 0, total = 0, core = 0, geometry = 0, tiles = 0, raster = 0, composite = 0, video = 0;
    uint64_t sound_wait = 0, upload = 0, display_wait = 0, presents = 0;
    uint64_t caught_up = 0; // game frames run but not drawn, catching up after a slow frame
    uint64_t sound_only = 0; // attract mode and name entry: sound frames run without a game frame
    // The longest of each between log lines, to find a single stall: the time between shown frames (the clock's
    // step), one game frame, one shown frame's upload and its display wait.
    uint64_t max_gap = 0, max_frame = 0, max_upload = 0, max_display_wait = 0;
};

std::string save_dir() { return std::string("game:/save/") + kSet; }

bool exists(const std::string &path) {
    struct stat st{};
    return stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

std::string find_rom() {
    for (const std::string &path : {std::string("game:/") + kSet + ".zip", std::string("game:/roms/") + kSet + ".zip"})
        if (exists(path)) return path;
    return {};
}

bool load_bytes(const std::string &path, uint8_t *data, size_t size) {
    std::FILE *file = std::fopen(path.c_str(), "rb");
    if (!file) return false;
    std::vector<uint8_t> buffer(size);
    const bool ok = std::fread(buffer.data(), 1, size, file) == size && std::fgetc(file) == EOF;
    std::fclose(file);
    if (ok) std::copy(buffer.begin(), buffer.end(), data);
    return ok;
}

// Written beside, then moved over the old file, which is kept as .bak until then: Xbox Home ends the title
// without warning (xsdk docs/GUIDE.md, "A title's life"), and a file being written is lost with it. An open
// file can't be renamed or removed (xsdk docs/PITFALLS.md), so each is closed first.
bool save_bytes(const std::string &path, const uint8_t *data, size_t size) {
    const std::string temporary = path + ".tmp", backup = path + ".bak";
    std::FILE *file = std::fopen(temporary.c_str(), "wb");
    if (!file) return false;
    bool ok = std::fwrite(data, 1, size, file) == size;
    ok = std::fflush(file) == 0 && ok;
    ok = std::fclose(file) == 0 && ok;
    if (!ok) return false;
    const bool had_old = exists(path);
    if (had_old) {
        std::remove(backup.c_str());
        if (std::rename(path.c_str(), backup.c_str()) != 0) return false;
    }
    if (std::rename(temporary.c_str(), path.c_str()) == 0) return true;
    if (had_old) std::rename(backup.c_str(), path.c_str());
    return false;
}

// False when neither the file nor its backup is there (a new install).
template <class C> bool load_saved(const std::string &name, C &data) {
    const std::string path = save_dir() + "/" + name;
    return load_bytes(path, data.data(), data.size()) || load_bytes(path + ".bak", data.data(), data.size());
}

// The frontend's own settings: one byte each, in this order, in save/<set>/xbox360.bin. New ones go at the end:
// a shorter file, from an older build, sets the ones it has, the rest keep their defaults.
struct Settings {
    uint8_t muted = 0, sharp = 0, invert = 0, deadzone = 15; // deadzone in percent
    uint8_t volume = 100;                                     // percent
    uint8_t raster_threads = 5;                               // the 3D layer's threads, 1..kMaxRasterThreads
    uint8_t frame_skip = 0;                                   // board frames not drawn after each drawn one, 0..2
    uint8_t renderer = 0;                                     // the 3D layer: 0 the CPU's (exact), 1 the GPU's
    uint8_t steer_smooth = 1;                                 // stick steering: 1 smooth (curve, eased), 0 direct
    uint8_t unused_steer_range = 60;                          // was STEERING RANGE (removed): kept so the file's layout stays
    uint8_t contrast = 115;                                   // percent: 100 the arcade's picture (gpu/tone.h)
    uint8_t full_lock = 1; // smooth: a full push reaches 1 half, 2 three quarters of the lock first, then full; 0 at once
    uint8_t debug_info = 0; // 1: the frame rate and timings at the bottom of the screen (the log has them either way)
};
static_assert(sizeof(Settings) == 13);

x360::Pad read_pad(bool &connected) {
    INPUT_STATE state{};
    x360::Pad pad;
    connected = XamInputGetState(0, 0, &state) == ERROR_SUCCESS;
    if (!connected) return pad;
    pad.buttons = state.gamepad.buttons;
    pad.lx = state.gamepad.thumb_lx;
    pad.ly = state.gamepad.thumb_ly;
    pad.left_trigger = state.gamepad.left_trigger;
    pad.right_trigger = state.gamepad.right_trigger;
    return pad;
}

// The audio thread: the kernel's driver takes a 256-frame block every 5.33 ms; each is filled from the mixer.
class AudioOut {
public:
    explicit AudioOut(x360::AudioMixer &mixer) : mixer_(mixer) {}
    ~AudioOut() { close(); }
    bool open() {
        const NTSTATUS status = xsdk_audio_open(0);
        if (!NT_SUCCESS(status)) {
            xsdk_log_write("audio: xsdk_audio_open failed: 0x%08X", (unsigned)status);
            return false;
        }
        running_ = true;
        thread_ = std::thread([this] { run(); });
        return true;
    }
    void close() {
        if (!running_) return;
        running_ = false;
        xsdk_audio_close(); // wakes the feeder in xsdk_audio_next_frame
        if (thread_.joinable()) thread_.join();
    }

private:
    void run() {
        xsdk_thread_move(kAudioThread);
        float block[x360::AudioMixer::kBlock * 2];
        while (running_) {
            float *frame = nullptr;
            const NTSTATUS status = xsdk_audio_next_frame(100, &frame);
            if (status == STATUS_IO_TIMEOUT) continue;
            if (!NT_SUCCESS(status) || !frame) break;
            mixer_.fill(block);
            // Six channels, a channel after another; all six each time, as slots are reused (xsdk/audio.h).
            std::memset(frame, 0, sizeof(float) * XSDK_AUDIO_FRAME_FLOATS);
            for (int i = 0; i < x360::AudioMixer::kBlock; ++i) {
                frame[kLeft + i] = block[2 * i];
                frame[kRight + i] = block[2 * i + 1];
            }
            xsdk_audio_queue_frame();
        }
    }
    static constexpr int kLeft = int(XSDK_AUDIO_FRONT_LEFT) * int(XSDK_AUDIO_FRAME_SAMPLES);
    static constexpr int kRight = int(XSDK_AUDIO_FRONT_RIGHT) * int(XSDK_AUDIO_FRAME_SAMPLES);
    x360::AudioMixer &mixer_;
    std::atomic<bool> running_{false};
    std::thread thread_;
};

// The sound board a frame behind the main board, on its own core. One packet in flight: submitting the next
// waits for the one before (GameLoop::SoundPacket; the Vita's SoundWorker does the same).
// File writes off the main loop. A small write to the USB stick takes 70-100 ms now and then and up to half a
// second at times (the console's log: a stall like that every ten seconds, the backup RAM's save, as its
// power-on clock changes it all the time), long enough to drop frames and cut the music. Jobs run in order on
// their own hardware thread; finish() waits for them (before a save on the main thread, or leaving).
class DiskWorker {
public:
    DiskWorker() : thread_([this] { run(); }) {}
    ~DiskWorker() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
        }
        wake_.notify_all();
        thread_.join();
    }
    void post(std::function<void()> job) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            jobs_.push_back(std::move(job));
        }
        wake_.notify_all();
    }
    void finish() {
        std::unique_lock<std::mutex> lock(mutex_);
        idle_.wait(lock, [this] { return jobs_.empty() && !busy_; });
    }
    // A line for the log (xsdk_log_write), written by the worker.
    void log(const char *format, ...) {
        char line[1024];
        va_list args;
        va_start(args, format);
        std::vsnprintf(line, sizeof line, format, args);
        va_end(args);
        post([text = std::string(line)] { xsdk_log_write("%s", text.c_str()); });
    }

private:
    void run() {
        xsdk_thread_move(kDiskThread);
        std::unique_lock<std::mutex> lock(mutex_);
        for (;;) {
            wake_.wait(lock, [this] { return stopping_ || !jobs_.empty(); });
            if (jobs_.empty()) return; // stopping, all written
            std::function<void()> job = std::move(jobs_.front());
            jobs_.pop_front();
            busy_ = true;
            lock.unlock();
            job();
            lock.lock();
            busy_ = false;
            idle_.notify_all();
        }
    }
    std::mutex mutex_;
    std::condition_variable wake_, idle_;
    std::deque<std::function<void()>> jobs_;
    bool busy_ = false, stopping_ = false;
    std::thread thread_;
};

class SoundWorker {
public:
    explicit SoundWorker(x360::AudioMixer &mixer) : mixer_(mixer), thread_([this] { run(); }) {}
    ~SoundWorker() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
        }
        wake_.notify_all();
        thread_.join();
    }
    void submit(rt::GameLoop::SoundPacket &&packet) {
        std::unique_lock<std::mutex> lock(mutex_);
        done_.wait(lock, [this] { return !busy_; });
        rethrow_locked();
        packet_ = std::move(packet);
        busy_ = true;
        wake_.notify_all();
    }
    // Waits for the packet in flight: before the game is reset, paused or destroyed.
    void finish() {
        std::unique_lock<std::mutex> lock(mutex_);
        done_.wait(lock, [this] { return !busy_; });
        rethrow_locked();
    }

private:
    void rethrow_locked() {
        if (error_) std::rethrow_exception(std::exchange(error_, nullptr));
    }
    void run() {
        xsdk_thread_move(kSoundThread);
        std::unique_lock<std::mutex> lock(mutex_);
        for (;;) {
            wake_.wait(lock, [this] { return busy_ || stopping_; });
            if (stopping_ && !busy_) return;
            lock.unlock();
            try {
                packet_.execute();
                if (snd::SoundBoard *sound = packet_.sound()) mixer_.push(sound->take_fm(), sound->take_pcm());
            } catch (...) {
                lock.lock();
                error_ = std::current_exception();
                lock.unlock();
            }
            lock.lock();
            packet_ = {};
            busy_ = false;
            done_.notify_all();
        }
    }
    x360::AudioMixer &mixer_;
    std::mutex mutex_;
    std::condition_variable wake_, done_;
    rt::GameLoop::SoundPacket packet_;
    bool busy_ = false, stopping_ = false;
    std::exception_ptr error_;
    std::thread thread_; // last: it starts running once the members above are made
};

class App {
public:
    App(uint32_t width, uint32_t height)
        : width_(width), height_(height), mixer_(snd::SoundBoard::kYmClock / 144.0, snd::SoundBoard::kPcmClock / 224.0),
          audio_(mixer_) {
        mkdir("game:/save", 0777);
        mkdir(save_dir().c_str(), 0777);
        const std::string path = save_dir() + "/xbox360.bin";
        for (size_t size = sizeof(Settings); size >= 7; --size) { // 7: the first build's settings
            uint8_t bytes[sizeof(Settings)];
            if (load_bytes(path, bytes, size) || load_bytes(path + ".bak", bytes, size)) {
                std::memcpy(&settings_, bytes, size);
                break;
            }
        }
        settings_.deadzone = std::min<uint8_t>(settings_.deadzone, 50);
        settings_.volume = std::min<uint8_t>(settings_.volume, 100);
        settings_.raster_threads = uint8_t(std::clamp(int(settings_.raster_threads), 1, kMaxRasterThreads));
        settings_.frame_skip = std::min<uint8_t>(settings_.frame_skip, 2);
        settings_.renderer = std::min<uint8_t>(settings_.renderer, 1);
        settings_.steer_smooth = std::min<uint8_t>(settings_.steer_smooth, 1);
        settings_.contrast = uint8_t(std::clamp(int(settings_.contrast), 100, 150) / 5 * 5);
        settings_.full_lock = std::min<uint8_t>(settings_.full_lock, 2);
        settings_.debug_info = std::min<uint8_t>(settings_.debug_info, 1);
        apply_settings();
        if (!audio_.open()) status_ = "No sound: the audio driver could not be opened.";
        rom_ = find_rom();
        if (rom_.empty())
            status_ = std::string("Put your ") + kSet + ".zip beside default.xex, then choose START GAME.";
        else
            status_ = "ROM set: " + rom_;
    }
    ~App() {
        stop_game();
        audio_.close();
    }
    // Runs until Quit; returns the dashboard to launch, or empty for the default.
    std::string run();

private:
    enum Item { Start, Reset, Test, Service, Sound, Volume, Filter, Contrast, Renderer, Threads, Skip, DebugInfo,
                Steering, SteerFeel, FullLock, DeadZone, Quit, Items };

    void apply_settings() {
        mixer_.set_gain(settings_.muted ? 0.f : float(settings_.volume) / 100.f);
        controls_.set_invert(settings_.invert != 0);
        controls_.set_deadzone(float(settings_.deadzone) / 100.f);
        controls_.set_smooth(settings_.steer_smooth != 0);
        controls_.set_full_lock_first(settings_.full_lock == 1 ? 0.5f : settings_.full_lock == 2 ? 0.75f : 0.f);
        tone_.set_contrast(settings_.contrast);
        x360_video_set_tone(tone_.identity() ? nullptr : tone_.lut.data());
        gpu_.set_tone(tone_);
        layers_.set_tone(tone_);
        if (settings_.renderer && !layers_.is_open() && !layers_.open())
            xsdk_log_write("2d layers: on the CPU instead");
        if (settings_.renderer && !gpu_.is_open() && !gpu_.open()) {
            settings_.renderer = 0;
            status_ = "The GPU renderer could not start (see the log): the CPU draws the 3D.";
        }
        if (game_) {
            game_->set_frame_skip(settings_.frame_skip);
            auto &video = game_->board().video();
            // The System 24 layers: on the GPU too (System24Xenos), or, if it couldn't start, the CPU's bitmaps.
            video.set_cpu_layers(!layers_.is_open());
            video.set_external_3d(settings_.renderer != 0);
            if (video.raster_threads() != settings_.raster_threads)
                video.set_raster_threads(settings_.raster_threads, [](int worker) {
                    xsdk_thread_move(kRasterThreads[size_t(worker - 1) % std::size(kRasterThreads)]);
                });
        }
    }
    void save_settings() {
        if (!save_bytes(save_dir() + "/xbox360.bin", reinterpret_cast<const uint8_t *>(&settings_), sizeof settings_))
            status_ = "Could not save the settings in game:/save.";
    }
    // The periodic save, written by the disk worker: the data copied now, the files written there.
    void save_game_later() {
        if (!game_) return;
        if (save_failed_.exchange(false)) {
            status_ = "Saving failed: check the free space on the drive.";
            saved_eeprom_.clear(), saved_backup_.clear(); // try again next time
        }
        auto later = [&](const char *name, const auto &data, std::vector<uint8_t> &previous) {
            if (data.size() == previous.size() && std::equal(data.begin(), data.end(), previous.begin())) return;
            previous.assign(data.begin(), data.end());
            disk_.post([this, path = save_dir() + "/" + name, bytes = previous] {
                if (!save_bytes(path, bytes.data(), bytes.size())) save_failed_ = true;
            });
        };
        later("ioboard_eeprom.bin", game_->board().io().eeprom, saved_eeprom_);
        later("backup_ram.bin", game_->board().backup_ram(), saved_backup_);
    }
    bool save_game() {
        if (!game_) return true;
        disk_.finish(); // the worker's writes first: one writer at a time
        auto changed = [&](const char *name, const auto &data, std::vector<uint8_t> &previous) {
            if (data.size() == previous.size() && std::equal(data.begin(), data.end(), previous.begin())) return true;
            if (!save_bytes(save_dir() + "/" + name, data.data(), data.size())) return false;
            previous.assign(data.begin(), data.end());
            return true;
        };
        const bool eeprom = changed("ioboard_eeprom.bin", game_->board().io().eeprom, saved_eeprom_);
        const bool backup = changed("backup_ram.bin", game_->board().backup_ram(), saved_backup_);
        if (!eeprom || !backup) status_ = "Saving failed: check the free space on the drive.";
        return eeprom && backup;
    }
    void stop_game() {
        if (!game_) return;
        try { sound_->finish(); } catch (const std::exception &e) { xsdk_log_write("sound: %s", e.what()); }
        save_game();
        sound_.reset();
        game_.reset();
        mixer_.clear();
    }
    bool start_game();
    void menu_input(uint32_t pressed);
    void draw_menu();
    void game_frames(const x360::Pad &pad, bool connected);

    uint32_t width_, height_;
    Settings settings_;
    x360::AudioMixer mixer_;
    AudioOut audio_;
    x360::Controls controls_;
    std::unique_ptr<rt::GameLoop> game_;
    std::unique_ptr<SoundWorker> sound_;
    x360::Model2Xenos gpu_; // the GPU renderer, opened when first chosen
    x360::System24Xenos layers_; // its System 24 tile layers
    x360::Tone tone_;            // the CONTRAST setting's table
    std::vector<uint8_t> saved_eeprom_, saved_backup_;
    std::atomic<bool> save_failed_{false}; // a periodic save the worker could not write (before disk_: its jobs set it)
    DiskWorker disk_;                      // the periodic saves and the log's perf lines
    std::string rom_, status_;
    // Up to kCatchUp game frames per shown frame: after a slow one, the game (and its music) catches up to real
    // time, the frames in between not drawn (M2Board::skip_next_draw), rather than running slow.
    static constexpr int kCatchUp = 3;
    vita::FrameClock clock_{rt::GameLoop::kFrameHz, kCatchUp};
    double sound_pending_ = 0; // the attract mode's and name entry's sound board time not yet run (seconds)
    bool menu_ = true, quit_ = false, wait_release_ = true;
    int selection_ = 0;
    uint8_t pulse_ = 0;
    uint64_t last_us_ = 0, save_us_ = 0;
    unsigned frames_ = 0, presents_ = 0;
    Perf perf_sum_;
    uint64_t fps_us_ = 0;
    char perf_[160] = "";
};

bool App::start_game() {
    stop_game();
    if (rom_.empty()) rom_ = find_rom();
    if (rom_.empty()) {
        status_ = std::string("No ROM set: put ") + kSet + ".zip beside default.xex.";
        return false;
    }
    status_ = "Loading and checking your ROM set...";
    try {
        auto images = rt::import_rom_set(rom_);
        game_ = std::make_unique<rt::GameLoop>(std::move(images));
        gpu_.reset(); // a new game's textures
        layers_.reset();
        if (!load_saved("ioboard_eeprom.bin", game_->board().io().eeprom) && std::strcmp(kSet, "daytona") == 0) {
            // A new install starts as one cabinet on its own (LINK ID: SINGLE, CABINET: UPLIGHT, COUNTRY: USA),
            // not the factory's linked MASTER, which waits at NETWORK CHECKING; test mode still changes it.
            x360::single_cabinet_eeprom(game_->board().io().eeprom);
            xsdk_log_write("game: no saved settings EEPROM: starting as a single US cabinet");
        }
        load_saved("backup_ram.bin", game_->board().backup_ram());
        saved_eeprom_.assign(game_->board().io().eeprom.begin(), game_->board().io().eeprom.end());
        saved_backup_ = game_->board().backup_ram();
        sound_ = std::make_unique<SoundWorker>(mixer_);
        game_->set_profile_clock(now_us);
        game_->board().video().set_profile_clock(now_us);
        controls_ = x360::Controls{};
        apply_settings();
        status_ = "RT/LT: gas/brake  left stick: steer  RB/LB: gears  A B X Y: views  Back: coin  Back+Start: menu";
        xsdk_log_write("game: %s started from %s", kSet, rom_.c_str());
        return true;
    } catch (const std::exception &e) {
        status_ = e.what();
        xsdk_log_write("start: %s", e.what());
        sound_.reset();
        game_.reset();
        return false;
    }
}

void App::menu_input(uint32_t pressed) {
    if (pressed & (x360::DpadUp)) selection_ = (selection_ + Items - 1) % Items;
    if (pressed & (x360::DpadDown)) selection_ = (selection_ + 1) % Items;
    const int step = int(bool(pressed & x360::DpadRight)) - int(bool(pressed & x360::DpadLeft));
    if ((pressed & x360::B) && game_) { menu_ = false; return; }
    if (step) {
        if (selection_ == Volume) settings_.volume = uint8_t(std::clamp(int(settings_.volume) + 10 * step, 0, 100));
        else if (selection_ == DeadZone) settings_.deadzone = uint8_t(std::clamp(int(settings_.deadzone) + 5 * step, 0, 50));
        else if (selection_ == Threads)
            settings_.raster_threads = uint8_t(std::clamp(int(settings_.raster_threads) + step, 1, kMaxRasterThreads));
        else if (selection_ == Skip) settings_.frame_skip = uint8_t(std::clamp(int(settings_.frame_skip) + step, 0, 2));
        else if (selection_ == Contrast)
            settings_.contrast = uint8_t(std::clamp(int(settings_.contrast) + 5 * step, 100, 150));
        else return;
        apply_settings();
        save_settings();
        return;
    }
    if (!(pressed & x360::A)) return;
    switch (selection_) {
    case Start: if (game_ || start_game()) menu_ = false; break;
    case Reset: if (start_game()) menu_ = false; break;
    case Test: case Service:
        if (game_) { pulse_ = selection_ == Test ? 0x04 : 0x08; menu_ = false; }
        else status_ = "Start the game before using the cabinet's switches.";
        break;
    case Sound: settings_.muted ^= 1; apply_settings(); save_settings(); break;
    case Filter: settings_.sharp ^= 1; save_settings(); break;
    case Renderer: settings_.renderer ^= 1; apply_settings(); save_settings(); break;
    case DebugInfo: settings_.debug_info ^= 1; save_settings(); break;
    case Steering: settings_.invert ^= 1; apply_settings(); save_settings(); break;
    case SteerFeel: settings_.steer_smooth ^= 1; apply_settings(); save_settings(); break;
    case FullLock: // half first, three quarters first, at once, round again
        settings_.full_lock = uint8_t(settings_.full_lock == 1 ? 2 : settings_.full_lock == 2 ? 0 : 1);
        apply_settings();
        save_settings();
        break;
    case Volume: case DeadZone: case Threads: case Skip: case Contrast: break;
    case Quit: quit_ = true; break;
    default: break;
    }
}

void App::draw_menu() {
    const int32_t left = int32_t(width_) / 2 - 360;
    x360_video_text(left, 60, 3, kWhite, "DAYTONA USA");
    x360_video_text(left, 124, 1, kGrey, std::strcmp(kSet, "daytona93") == 0 ? "Deluxe '93 (daytona93), Xbox 360"
                                                                             : "Revision A (daytona), Xbox 360");
    char volume[32], deadzone[32], threads[32], contrast[32];
    std::snprintf(volume, sizeof volume, "VOLUME: %u%%", unsigned(settings_.volume));
    std::snprintf(deadzone, sizeof deadzone, "STICK DEAD ZONE: %u%%", unsigned(settings_.deadzone));
    std::snprintf(threads, sizeof threads, "3D THREADS: %u", unsigned(settings_.raster_threads));
    std::snprintf(contrast, sizeof contrast, "CONTRAST: %u%%", unsigned(settings_.contrast));
    static const char *const skips[] = {"DRAW: EVERY FRAME", "DRAW: EVERY 2ND FRAME", "DRAW: EVERY 3RD FRAME"};
    const char *labels[Items] = {game_ ? "RESUME GAME" : "START GAME", "RESET GAME", "TEST SWITCH", "SERVICE COIN",
        settings_.muted ? "SOUND: MUTED" : "SOUND: ON", volume, settings_.sharp ? "PICTURE: SHARP" : "PICTURE: SMOOTH",
        contrast, settings_.renderer ? "RENDERER: GPU" : "RENDERER: CPU (EXACT)", threads, skips[settings_.frame_skip],
        settings_.debug_info ? "DEBUG INFO: ON" : "DEBUG INFO: OFF",
        settings_.invert ? "STEERING: INVERTED" : "STEERING: NORMAL",
        settings_.steer_smooth ? "STEERING FEEL: SMOOTH" : "STEERING FEEL: DIRECT",
        settings_.full_lock == 1 ? "FULL LOCK: HALF FIRST"
        : settings_.full_lock == 2 ? "FULL LOCK: 3/4 FIRST"
                                   : "FULL LOCK: AT ONCE",
        deadzone,
        "SAVE AND QUIT"};
    for (int i = 0; i < Items; ++i) {
        const std::string line = std::string(i == selection_ ? "> " : "  ") + labels[i];
        x360_video_text(left, 146 + i * 27, 2, i == selection_ ? kGold : kWhite, line.c_str());
    }
    x360_video_text(left, 626, 1, kWhite, status_.c_str());
    x360_video_text(left, 656, 1, kGrey, "D-pad: choose   left/right: change   A: select   B: back to the game");
}

void App::game_frames(const x360::Pad &pad, bool connected) {
    const uint64_t now = now_us();
    const double elapsed = double(now - last_us_) / 1e6;
    last_us_ = now;
    perf_sum_.max_gap = std::max<uint64_t>(perf_sum_.max_gap, uint64_t(elapsed * 1e6));
    // The Guide or one of XAM's dialogs over the title: the game waits (xsdk docs/GUIDE.md, "Saves, the user and
    // XAM's dialogs").
    if (xsdk_system_ui_open() || !connected) { clock_.reset(); sound_pending_ = 0; return; }
    int frames = clock_.advance(elapsed);
    // The attract mode (Revision A: the game's mode byte at 0x5010a0 below 0x10, 0x02 to 0x0b in the demo
    // loop; play is 0x12 and up) and the high-score name entry (0x1e): no catching up. A slow frame there slows
    // the picture (and the name entry's countdown) a little rather than running extra game frames, as nothing
    // there needs the game's time; but the sound board still runs every frame of real time
    // (silent_sound_packet: no new commands), so the music keeps the arcade's 57.52 Hz. The sound board's
    // frames are counted on their own clock: the game's drops a stall longer than its catch-up (3 frames,
    // 52 ms: a burst of new textures at the start of a course, say), which cost the music that time; this
    // one keeps up to a quarter second (the mixer drops a longer backlog anyway).
    const uint32_t mode = game_->board().read_dword(0x5010a0) & 0xff;
    if (std::strcmp(kSet, "daytona") == 0 && (mode < 0x10 || mode == 0x1e)) {
        constexpr double kStep = 1.0 / rt::GameLoop::kFrameHz;
        sound_pending_ = std::min(sound_pending_ + elapsed, 0.25);
        const int game = std::min(frames, 1);
        const int silent = std::max(int(sound_pending_ / kStep) - game, 0);
        sound_pending_ = std::max(sound_pending_ - (game + silent) * kStep, -kStep);
        for (int n = 0; n < silent; ++n) {
            const uint64_t before_submit = now_us();
            sound_->submit(game_->silent_sound_packet());
            perf_sum_.sound_wait += now_us() - before_submit;
            ++perf_sum_.sound_only;
        }
        frames = game;
    } else {
        sound_pending_ = 0;
    }
    for (int n = 0; n < frames; ++n) {
        if (n + 1 < frames) { // only the last is shown
            game_->board().skip_next_draw(n + 2 < frames);
            ++perf_sum_.caught_up;
        }
        // The car's speed, for smooth steering: Revision A's word at 0x505198, about (HUD km/h + 14.5) / 1.055
        // (docs/gamepad-steering.md; not found on the '93 set, where the lock doesn't shrink with speed).
        float speed = 0.f;
        if (std::strcmp(kSet, "daytona") == 0) {
            const int32_t raw = int32_t(game_->board().read_dword(0x505198));
            speed = raw > 0 && raw < 400 ? std::max(0.f, 1.055f * float(raw) - 14.5f) / 215.f : 0.f;
        }
        controls_.set_speed(speed);
        // Name entry (Revision A: the game's mode byte at 0x5010a0 is 0x1e, the symbol it shows at 0x501394):
        // the stick steps from symbol to symbol instead of turning the wheel (pad_controls.h).
        if (std::strcmp(kSet, "daytona") == 0)
            controls_.set_name_entry((game_->board().read_dword(0x5010a0) & 0xff) == 0x1e,
                                     int(game_->board().read_dword(0x501394) & 0xff)); // the symbol shown
        const auto input = controls_.sample(wait_release_ ? x360::Pad{} : pad);
        rt::Inputs mapped;
        mapped.steer = input.steer; mapped.accel = input.accel; mapped.brake = input.brake;
        mapped.in0 = uint8_t(input.in0 & ~pulse_); mapped.in1 = input.in1; mapped.in2 = input.in2;
        pulse_ = 0;
        auto packet = game_->run_frame_sound_packet(mapped);
        const uint64_t before_submit = now_us();
        sound_->submit(std::move(packet)); // waits for the sound board's previous frame
        perf_sum_.sound_wait += now_us() - before_submit;
        const auto &p = game_->last_profile();
        const auto &v = game_->board().video().last_profile();
        perf_sum_.total += p.total, perf_sum_.core += p.core(), perf_sum_.geometry += p.geometry;
        perf_sum_.video += p.video, perf_sum_.tiles += v.tile_cache + v.tile_draw, perf_sum_.raster += v.raster;
        perf_sum_.composite += v.composite;
        perf_sum_.max_frame = std::max<uint64_t>(perf_sum_.max_frame, p.total);
        ++perf_sum_.frames;
        ++frames_;
    }
    if (now - save_us_ > 5000000) { save_game_later(); save_us_ = now; }
}

std::string App::run() {
    last_us_ = fps_us_ = save_us_ = now_us();
    uint32_t previous = 0;
    while (!quit_) {
        bool connected = false;
        const x360::Pad pad = read_pad(connected);
        uint32_t pressed = pad.buttons & ~previous;
        previous = pad.buttons;
        if (wait_release_) {
            pressed = 0;
            controls_.latch(pad.buttons);
            if (!(pad.buttons & ~uint32_t(x360::LeftThumb | x360::RightThumb))) wait_release_ = false;
        }
        if (!menu_ && !wait_release_ && x360::menu_chord(pad.buttons)) {
            menu_ = true; wait_release_ = true; pressed = 0;
            try { if (sound_) sound_->finish(); } catch (const std::exception &e) { status_ = e.what(); }
            save_game();
            mixer_.clear();
        }
        if (menu_ && pressed) {
            const bool was_menu = menu_;
            menu_input(pressed);
            if (was_menu && !menu_) { wait_release_ = true; clock_.reset(); last_us_ = now_us(); }
        }
        if (!menu_ && game_) {
            try {
                game_frames(pad, connected);
            } catch (const std::exception &e) {
                status_ = e.what();
                xsdk_log_write("runtime: %s", e.what());
                menu_ = true;
                sound_.reset();
                game_.reset();
            }
        } else {
            last_us_ = now_us();
        }

        const uint64_t before_begin = now_us();
        if (!x360_video_begin()) break;
        perf_sum_.display_wait += now_us() - before_begin;
        perf_sum_.max_display_wait = std::max<uint64_t>(perf_sum_.max_display_wait, now_us() - before_begin);
        if (menu_) {
            draw_menu();
        } else if (game_) {
            const uint64_t before_upload = now_us();
            const auto &video = game_->board().video();
            if (video.external_3d() && gpu_.is_open()) {
                if (layers_.is_open() && !video.cpu_layers()) {
                    // The back tile layers, the polygons, then the front tile layers, all on the GPU.
                    layers_.draw_back(video);
                    gpu_.draw(video);
                    layers_.draw_front();
                } else {
                    // The CPU's back layer, the polygons, then its front layer (rt::Video::W wide).
                    const auto &back = video.background_layer(), &front = video.foreground_layer();
                    const uint32_t w = uint32_t(back.size() / rt::GameLoop::kHeight);
                    x360_video_layer(0, back.data(), w, rt::GameLoop::kHeight, w, settings_.sharp == 0, false);
                    gpu_.draw(video);
                    const uint32_t fw = uint32_t(front.size() / rt::GameLoop::kHeight);
                    x360_video_layer(1, front.data(), fw, rt::GameLoop::kHeight, fw, settings_.sharp == 0, true);
                }
            } else {
                const auto &screen = game_->screen();
                x360_video_screen(screen.data(), uint32_t(game_->screen_width()), rt::GameLoop::kHeight,
                                  uint32_t(game_->screen_width()), settings_.sharp == 0);
            }
            perf_sum_.upload += now_us() - before_upload;
            perf_sum_.max_upload = std::max<uint64_t>(perf_sum_.max_upload, now_us() - before_upload);
            ++perf_sum_.presents;
            if (!connected) x360_video_text(40, 40, 2, kGold, "CONNECT CONTROLLER 1");
            if (settings_.debug_info) x360_video_text(8, int32_t(height_) - 24, 1, kGrey, perf_);
        }
        x360_video_end(menu_ ? kMenuBackground : kBlack);
        ++presents_;
        const uint64_t now = now_us();
        if (now - fps_us_ >= 2000000) {
            const double seconds = double(now - fps_us_) / 1e6;
            std::snprintf(perf_, sizeof perf_, "%.1f game frames/s (arcade 57.52), %.1f shown/s, %.1f sound "
                          "frames/s, audio speed %.1f%%, %u sound gaps", frames_ / seconds, presents_ / seconds,
                          (frames_ + perf_sum_.sound_only) / seconds, mixer_.ratio() * 100.0, mixer_.underruns());
            if (game_ && !menu_) {
                const Perf &q = perf_sum_;
                const double n = q.frames ? double(q.frames) : 1.0, m = q.presents ? double(q.presents) : 1.0;
                const bool gpu = game_->board().video().external_3d();
                disk_.log("perf: %s; ms per game frame: total %.1f = i960+TGP %.1f + geometry %.1f + video %.1f "
                               "(tiles %.1f, 3D %.1f on %d threads, composite %.1f) + sound wait %.1f; per shown "
                               "frame: upload %.1f, display wait %.1f; draw every %d; renderer %s; %llu frames caught "
                               "up undrawn, %llu sound-only",
                               perf_, q.total / n / 1e3, q.core / n / 1e3, q.geometry / n / 1e3, q.video / n / 1e3,
                               q.tiles / n / 1e3, q.raster / n / 1e3, game_->board().video().raster_threads(),
                               q.composite / n / 1e3, q.sound_wait / n / 1e3, q.upload / m / 1e3,
                               q.display_wait / m / 1e3, settings_.frame_skip + 1, gpu ? "GPU" : "CPU",
                               (unsigned long long)q.caught_up, (unsigned long long)q.sound_only);
                disk_.log("longest: %.1f ms between shown frames, game frame %.1f ms, upload %.1f ms, display "
                               "wait %.1f ms", q.max_gap / 1e3, q.max_frame / 1e3, q.max_upload / 1e3,
                               q.max_display_wait / 1e3);
                if (gpu) {
                    // The GPU renderer's CPU side, per shown frame (inside upload above), and what its frame held.
                    const auto &g = gpu_.stats();
                    const auto &f = gpu_.frame().stats();
                    disk_.log("gpu: per shown frame: build %.2f ms, writes %.2f ms; last frame %u polygons "
                                   "(%u drawn), %u batches, %u palette rows, %zu sources; %u textures made, %u pool "
                                   "restarts, %u triangles dropped",
                                   double(g.build_us) / m / 1e3, double(g.upload_us) / m / 1e3, f.polys_in, f.polys_out,
                                   f.batches, f.palette_rows, gpu_.frame().source_count(), g.uploaded_sources,
                                   g.pool_resets, g.dropped_triangles);
                    gpu_.clear_timing();
                    const auto &l = layers_.stats();
                    if (layers_.is_open())
                        disk_.log("2d: per shown frame: prepare %.2f ms, %.1f rects, %.1f tiles and %.1f bands "
                                       "rewritten", double(l.prepare_us) / m / 1e3, l.rects / m, l.tiles / m,
                                       l.bands / m);
                    layers_.clear_timing();
                    std::snprintf(perf_, sizeof perf_, "%.1f fps (57.5)  GPU 3D: CPU side %.1f ms  frame %.1f ms  "
                                  "%u sound gaps", frames_ / seconds, double(g.build_us + g.upload_us) / m / 1e3,
                                  q.total / n / 1e3, mixer_.underruns());
                } else {
                    std::snprintf(perf_, sizeof perf_, "%.1f fps (57.5)  3D %.1f ms on %d threads  frame %.1f ms  "
                                  "%u sound gaps", frames_ / seconds, q.raster / n / 1e3,
                                  game_->board().video().raster_threads(), q.total / n / 1e3, mixer_.underruns());
                }
            }
            perf_sum_ = {};
            frames_ = presents_ = 0;
            fps_us_ = now;
        }
    }
    stop_game();
    // An optional dashboard to go back to (Aurora's .xex on the USB stick, say): one line, its path.
    std::string dashboard;
    if (std::FILE *file = std::fopen("game:/dashboard.txt", "rb")) {
        char line[512] = "";
        if (std::fgets(line, sizeof line, file)) dashboard = line;
        std::fclose(file);
        while (!dashboard.empty() && (dashboard.back() == '\n' || dashboard.back() == '\r' || dashboard.back() == ' '))
            dashboard.pop_back();
    }
    return dashboard;
}

} // namespace

int main() {
    xsdk_thread_move(kMainThread);
    xsdk_log_write("daytona: %s, built %s", kSet, __DATE__);
    uint32_t width = 0, height = 0;
    if (!x360_video_open(&width, &height)) {
        x360_video_close();
        return 1;
    }
    std::string dashboard;
    try {
        App app(width, height);
        dashboard = app.run();
    } catch (const std::exception &e) {
        xsdk_log_write("fatal: %s", e.what());
    }
    x360_video_close();
    if (!dashboard.empty()) {
        xsdk_log_write("daytona: back to %s", dashboard.c_str());
        xsdk_launch(dashboard.c_str(), nullptr, 0); // returns only if it can't: then the default dashboard
        xsdk_log_write("daytona: could not launch %s", dashboard.c_str());
    }
    return 0;
}
