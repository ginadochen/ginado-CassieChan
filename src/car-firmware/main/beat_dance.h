#pragma once

#include <cstddef>
#include <cstdint>

struct BeatUpdate {
    bool is_dancing     = false;
    bool beat_triggered = false;
    bool entered_dance  = false;
    bool exited_dance   = false;
    int beat_count      = 0;
    float intensity     = 0.0f;  // 0.0 .. 1.0
    float rms_level     = 0.0f;  // 0.0 .. 1.0 overall mic level
};

struct BeatDebugStats {
    float rms_boosted   = 0.0f;
    float noise_floor   = 0.0f;
    float rhythm_rms    = 0.0f;
    float rhythm_avg    = 0.0f;
    int active_frames   = 0;
    int consistent_beats = 0;
    bool dancing        = false;
};

// Adaptive rhythm beat detector with anti-navigation voice gating:
// - Applies 4x digital gain + adaptive noise-floor tracking (works on both desktop speakers & highway cabin)
// - Monitors 100..520 Hz kick/snare/rhythm band (works on phone/laptop speakers AND car door woofers)
// - Anti-nav gate: requires sustained continuous audio fill (music has few micro-pauses unlike speech)
//   + >=3 periodic rhythm pulses within 63..210 BPM before auto-entering DANCE mode.
class BeatDanceDetector {
public:
    void reset();
    void forceStart(int64_t now_ms);
    void forceStop();

    BeatUpdate processFrame(const int16_t* pcm_16k_mono, size_t samples, int64_t now_ms);
    bool isDancing() const { return dancing_; }
    BeatDebugStats debugStats() const { return dbg_; }

private:
    struct Biquad {
        float b0 = 0, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
        float z1 = 0, z2 = 0;
        void reset() { z1 = z2 = 0.0f; }
        float step(float x) {
            float y = b0 * x + z1;
            z1      = b1 * x - a1 * y + z2;
            z2      = b2 * x - a2 * y;
            return y;
        }
    };

    void ensureFilters();

    bool filters_ready_ = false;
    Biquad lp_rhythm_;   // 520 Hz lowpass
    Biquad hp_rhythm_;   // 100 Hz highpass

    float noise_floor_     = 0.015f;
    float avg_rhythm_      = 0.010f;
    float avg_full_        = 0.015f;
    float prev_rhythm_     = 0.010f;
    float prev_full_       = 0.015f;

    int64_t last_onset_ms_     = 0;
    int64_t last_music_ms_     = 0;
    int64_t force_grace_until_ = 0;
    int64_t recent_ioi_[5]     = {};
    int ioi_count_             = 0;
    int consistent_beats_      = 0;
    int active_frames_window_  = 0;

    bool dancing_       = false;
    int beat_count_     = 0;
    BeatDebugStats dbg_ = {};
};
