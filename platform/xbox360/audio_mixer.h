// The sound board's two outputs to the console's 48 kHz, without xsdk so the
// host tests run it (tests/test_xbox360_frontend.cpp). The game thread pushes
// the YM3438's and the MultiPCMs' stereo floats at the chips' own rates
// (snd::SoundBoard::fm_rate, pcm_rate); the audio thread takes 256-frame
// blocks at 48 kHz, as xsdk's audio driver wants them (xsdk/audio.h).
//
// Pacing is the Vita's (platform/vita/audio_rate.h): the queue is held near a
// cushion by playing a few per mille faster or slower, and after an underrun
// the output stays silent until the cushion is back, one short gap instead
// of a crackle on every block.
#pragma once
#include "audio_rate.h" // platform/vita
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <mutex>
#include <vector>

namespace x360 {

class AudioMixer {
public:
    static constexpr int kRate = 48000;
    static constexpr int kBlock = 256; // frames per block (xsdk/audio.h)

    AudioMixer(double fm_rate, double pcm_rate) : fm_step_(fm_rate / kRate), pcm_step_(pcm_rate / kRate) {}

    // Game thread: one board frame's samples (interleaved stereo).
    void push(const std::vector<float> &fm, const std::vector<float> &pcm) {
        std::lock_guard<std::mutex> lock(mutex_);
        // A stall (the menu, a slow load) leaves a backlog: drop it rather than play it late.
        if (pcm_.size() / 2 > size_t(kRate) / 4) clear_locked();
        fm_.insert(fm_.end(), fm.begin(), fm.end());
        pcm_.insert(pcm_.end(), pcm.begin(), pcm.end());
        // The FM stream lags or leads the PCM one only by rounding; keep it within a block.
        const size_t fm_want = size_t(double(pcm_.size() / 2) * fm_step_ / pcm_step_) + kBlock;
        while (fm_.size() / 2 > fm_want) fm_.pop_front(), fm_.pop_front();
    }
    void clear() {
        std::lock_guard<std::mutex> lock(mutex_);
        clear_locked();
    }
    void set_gain(float gain) {
        std::lock_guard<std::mutex> lock(mutex_);
        gain_ = std::clamp(gain, 0.f, 1.f);
    }

    // Audio thread: the next block, kBlock stereo frames into out (interleaved).
    void fill(float *out) {
        std::lock_guard<std::mutex> lock(mutex_);
        std::fill(out, out + kBlock * 2, 0.f);
        // Queue level in output frames.
        const int level = int(double(pcm_.size() / 2) / pcm_step_);
        if (buffering_) {
            if (level < vita::AudioRate::kPrimeFrames) return;
            buffering_ = false;
            rate_.reset(level);
        }
        const double ratio = rate_.update(level);
        const int pcm_need = pcm_resampler_.needed(kBlock, pcm_step_ * ratio);
        if (pcm_need > int(pcm_.size() / 2)) { // underrun: silence until the cushion is back
            ++underruns_;
            restart_locked();
            return;
        }
        take(pcm_, pcm_need, scratch_in_);
        pcm_resampler_.run(scratch_in_.data(), pcm_need, out, kBlock, pcm_step_ * ratio);
        const int fm_need = std::min(fm_resampler_.needed(kBlock, fm_step_ * ratio), int(fm_.size() / 2));
        take(fm_, fm_need, scratch_in_);
        fm_resampler_.run(scratch_in_.data(), fm_need, scratch_out_, kBlock, fm_step_ * ratio);
        for (int i = 0; i < kBlock * 2; ++i) {
            float v = (out[i] + scratch_out_[i]) * gain_;
            if (!std::isfinite(v)) v = 0.f;
            out[i] = std::clamp(v, -1.f, 1.f);
        }
    }
    unsigned underruns() {
        std::lock_guard<std::mutex> lock(mutex_);
        return underruns_;
    }
    double ratio() {
        std::lock_guard<std::mutex> lock(mutex_);
        return rate_.ratio();
    }

private:
    static void take(std::deque<float> &from, int frames, std::vector<float> &to) {
        to.resize(size_t(frames) * 2);
        std::copy_n(from.begin(), to.size(), to.begin());
        from.erase(from.begin(), from.begin() + std::ptrdiff_t(to.size()));
    }
    void restart_locked() {
        buffering_ = true;
        pcm_resampler_.reset();
        fm_resampler_.reset();
    }
    void clear_locked() {
        fm_.clear();
        pcm_.clear();
        restart_locked();
    }

    std::mutex mutex_;
    std::deque<float> fm_, pcm_;
    const double fm_step_, pcm_step_; // input frames per output frame at speed 1
    vita::AudioRate rate_;
    vita::StereoResampler fm_resampler_, pcm_resampler_;
    bool buffering_ = true;
    unsigned underruns_ = 0;
    float gain_ = 1.f;
    std::vector<float> scratch_in_;
    float scratch_out_[kBlock * 2] = {};
};

} // namespace x360
