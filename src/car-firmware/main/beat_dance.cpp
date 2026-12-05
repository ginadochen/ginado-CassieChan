#include "beat_dance.h"

#include <algorithm>
#include <cmath>

namespace {
constexpr float kPi         = 3.14159265f;
constexpr float kSampleRate = 16000.0f;
}  // namespace

void BeatDanceDetector::ensureFilters() {
    if (filters_ready_) return;

    auto makeLowpass = [](Biquad& q, float fc, float Q) {
        float w0    = 2.0f * kPi * fc / kSampleRate;
        float cosw  = std::cos(w0);
        float alpha = std::sin(w0) / (2.0f * Q);
        float a0    = 1.0f + alpha;
        q.b0        = ((1.0f - cosw) * 0.5f) / a0;
        q.b1        = (1.0f - cosw) / a0;
        q.b2        = q.b0;
        q.a1        = (-2.0f * cosw) / a0;
        q.a2        = (1.0f - alpha) / a0;
        q.reset();
    };

    auto makeHighpass = [](Biquad& q, float fc, float Q) {
        float w0    = 2.0f * kPi * fc / kSampleRate;
        float cosw  = std::cos(w0);
        float alpha = std::sin(w0) / (2.0f * Q);
        float a0    = 1.0f + alpha;
        q.b0        = ((1.0f + cosw) * 0.5f) / a0;
        q.b1        = -(1.0f + cosw) / a0;
        q.b2        = q.b0;
        q.a1        = (-2.0f * cosw) / a0;
        q.a2        = (1.0f - alpha) / a0;
        q.reset();
    };

    // 100..520 Hz rhythm band catches BOTH car door woofers AND phone/laptop speaker beats
    makeLowpass(lp_rhythm_, 520.0f, 0.707f);
    makeHighpass(hp_rhythm_, 100.0f, 0.707f);
    filters_ready_ = true;
}

void BeatDanceDetector::reset() {
    ensureFilters();
    lp_rhythm_.reset();
    hp_rhythm_.reset();
    noise_floor_          = 0.015f;
    avg_rhythm_           = 0.010f;
    avg_full_             = 0.015f;
    prev_rhythm_          = 0.010f;
    prev_full_            = 0.015f;
    last_onset_ms_        = 0;
    last_music_ms_        = 0;
    force_grace_until_    = 0;
    ioi_count_            = 0;
    consistent_beats_     = 0;
    active_frames_window_ = 0;
    dancing_              = false;
    beat_count_           = 0;
    dbg_                  = {};
}

void BeatDanceDetector::forceStart(int64_t now_ms) {
    ensureFilters();
    dancing_           = true;
    beat_count_        = 0;
    last_music_ms_     = now_ms;
    last_onset_ms_     = now_ms - 520;  // Fire first beat immediately on voice command
    force_grace_until_ = now_ms + 10000;  // 10s guaranteed self-paced groove even without loud music
}

void BeatDanceDetector::forceStop() {
    dancing_           = false;
    consistent_beats_  = 0;
    ioi_count_         = 0;
    force_grace_until_ = 0;
}

BeatUpdate BeatDanceDetector::processFrame(const int16_t* pcm_16k_mono, size_t samples, int64_t now_ms) {
    ensureFilters();
    BeatUpdate out;
    if (!pcm_16k_mono || samples == 0) {
        out.is_dancing = dancing_;
        return out;
    }

    float sum_full   = 0.0f;
    float sum_rhythm = 0.0f;

    // 4x soft-clamped digital gain matching VoiceCmdEngine so desktop/cabin playback has clean SNR
    for (size_t i = 0; i < samples; ++i) {
        float x = std::clamp(static_cast<float>(pcm_16k_mono[i]) * (4.0f / 32768.0f), -1.0f, 1.0f);
        float r = lp_rhythm_.step(hp_rhythm_.step(x));
        sum_full += x * x;
        sum_rhythm += r * r;
    }

    float inv_n      = 1.0f / static_cast<float>(samples);
    float rms_full   = std::sqrt(sum_full * inv_n);
    float rms_rhythm = std::sqrt(sum_rhythm * inv_n);

    out.rms_level = std::clamp(rms_full * 2.0f, 0.0f, 1.0f);

    // Adaptive ambient noise floor: drops quickly in silence, rises very slowly when steady sound exists
    if (rms_full < noise_floor_) {
        noise_floor_ = noise_floor_ * 0.90f + rms_full * 0.10f;
    } else if (!dancing_) {
        noise_floor_ = noise_floor_ * 0.997f + rms_full * 0.003f;
    }
    noise_floor_ = std::clamp(noise_floor_, 0.010f, 0.12f);

    // Continuous acoustic presence threshold above ambient floor
    // Since BeatDanceDetector now only runs AFTER explicit wake + dance/music command,
    // use a responsive threshold while dancing so normal phone/car music keeps the beat alive!
    float music_thresh = dancing_ ? std::max(0.032f, noise_floor_ * 1.65f)
                                  : std::max(0.085f, noise_floor_ * 2.80f);
    bool frame_active  = (rms_full > music_thresh);

    if (frame_active) {
        active_frames_window_ = std::min(180, active_frames_window_ + 1);
        last_music_ms_        = now_ms;
    } else {
        // Speech/nav pauses and isolated noises drain the continuity window quickly
        active_frames_window_ = std::max(0, active_frames_window_ - 3);
    }

    // Smooth moving baselines for onset flux (~0.6s time constant at 32ms/frame)
    avg_rhythm_ = avg_rhythm_ * 0.86f + rms_rhythm * 0.14f;
    avg_full_   = avg_full_ * 0.86f + rms_full * 0.14f;

    // Beat onset: sharp positive energy jump in 100..520 Hz rhythm band OR full-band transient with rhythm body
    float rhythm_floor = std::max(0.038f, noise_floor_ * 1.50f);
    bool rhy_spike     = (rms_rhythm > prev_rhythm_ * 1.12f) && (rms_rhythm > rhythm_floor) &&
                         (rms_rhythm > avg_rhythm_ * 1.28f);
    bool full_spike    = (rms_full > prev_full_ * 1.18f) && (rms_full > music_thresh * 1.40f) &&
                         (rms_full > avg_full_ * 1.32f) && (rms_rhythm > rhythm_floor * 0.65f);
    bool rhythm_spike  = frame_active && (rhy_spike || full_spike);
    prev_rhythm_       = rms_rhythm;
    prev_full_         = rms_full;

    if (rhythm_spike && (now_ms - last_onset_ms_) >= 280) {
        int64_t ioi    = (last_onset_ms_ > 0) ? (now_ms - last_onset_ms_) : 0;
        last_onset_ms_ = now_ms;

        // Musical tempo window: 280ms..980ms (~61..214 BPM)
        if (ioi >= 280 && ioi <= 980) {
            if (ioi_count_ < 5) {
                recent_ioi_[ioi_count_++] = ioi;
            } else {
                for (int i = 0; i < 4; ++i) recent_ioi_[i] = recent_ioi_[i + 1];
                recent_ioi_[4] = ioi;
            }

            int64_t sum = 0;
            for (int i = 0; i < ioi_count_; ++i) sum += recent_ioi_[i];
            float mean_ioi = static_cast<float>(sum) / static_cast<float>(ioi_count_);
            float diff_pct = std::fabs(static_cast<float>(ioi) - mean_ioi) / std::max(mean_ioi, 1.0f);

            // Also accept half-time / double-time beats (e.g. 2x or 0.5x of mean IOI)
            bool tempo_match = (diff_pct < 0.30f) ||
                               (std::fabs(static_cast<float>(ioi) - mean_ioi * 2.0f) / std::max(mean_ioi * 2.0f, 1.0f) < 0.25f) ||
                               (std::fabs(static_cast<float>(ioi) - mean_ioi * 0.5f) / std::max(mean_ioi * 0.5f, 1.0f) < 0.25f);

            if (tempo_match) {
                consistent_beats_ = std::min(12, consistent_beats_ + 1);
            } else {
                consistent_beats_ = std::max(0, consistent_beats_ - 1);
            }
        } else if (ioi > 1500) {
            consistent_beats_ = 0;
            ioi_count_        = 0;
        }

        // Anti-noise / anti-navigation entry gate:
        // Requires sustained continuous music (>= ~2.6s continuous fill) AND >= 5 rhythmic beats
        if (!dancing_ && consistent_beats_ >= 5 && active_frames_window_ >= 80) {
            dancing_          = true;
            beat_count_       = 0;
            out.entered_dance = true;
        }

        if (dancing_) {
            beat_count_++;
            out.beat_triggered = true;
            out.beat_count     = beat_count_;
            float ratio_r      = rms_rhythm / std::max(avg_rhythm_, 0.008f);
            float ratio_f      = rms_full / std::max(avg_full_, 0.012f);
            float best_ratio   = std::max(ratio_r, ratio_f);
            out.intensity      = std::clamp((best_ratio - 1.0f) * 1.5f + 0.35f, 0.55f, 1.0f);
        }
    }

    // Secondary sustained-music entry (for melodic songs with soft drums playing continuously >= 4.5s)
    if (!dancing_ && active_frames_window_ >= 140 && consistent_beats_ >= 4) {
        dancing_          = true;
        beat_count_       = 0;
        out.entered_dance = true;
    }

    // Keep lively rhythmic sway during self-paced 10s dance grace period OR during soft musical verses
    bool in_grace = (now_ms <= force_grace_until_);
    if (dancing_ && !out.beat_triggered && (frame_active || in_grace) && (now_ms - last_onset_ms_) >= 520) {
        last_onset_ms_     = now_ms;
        beat_count_++;
        out.beat_triggered = true;
        out.beat_count     = beat_count_;
        out.intensity      = in_grace && !frame_active ? 0.80f : 0.72f;
    }

    // Auto-stop and re-center when music stops for >= 2.0 seconds
    if (dancing_ && now_ms > force_grace_until_ && (now_ms - last_music_ms_) > 2000) {
        dancing_              = false;
        consistent_beats_     = 0;
        ioi_count_            = 0;
        active_frames_window_ = 0;
        out.exited_dance      = true;
    }

    dbg_.rms_boosted      = rms_full;
    dbg_.noise_floor      = noise_floor_;
    dbg_.rhythm_rms       = rms_rhythm;
    dbg_.rhythm_avg       = avg_rhythm_;
    dbg_.active_frames    = active_frames_window_;
    dbg_.consistent_beats = consistent_beats_;
    dbg_.dancing          = dancing_;

    out.is_dancing = dancing_;
    return out;
}
