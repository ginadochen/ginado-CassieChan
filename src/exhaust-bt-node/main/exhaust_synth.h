#pragma once

#include <cstddef>
#include <cstdint>
#include "exhaust_proto.h"

// ============================================================================
// Forza-Style Real-Sample Multi-Layer Exhaust Engine (44.1kHz Stereo PCM)
// Plays real recorded 22.05kHz supercar/V8 PCM loops from Flash with:
//   - Real cold-start ignition roar (one-shot)
//   - Linear-interpolated variable-rate Idle <-> Rev equal-power crossfade
//   - Fixed-pitch cylinder combustion knock overlay (real metal exhaust bark)
//   - Real Hellcat Supercharger / Turbo Whistle + Real Wastegate + Pop & Bang
//   - Dynamic exhaust-valve lowpass + chest-thumping sub-bass boost
// ============================================================================

class ExhaustSynth {
public:
    ExhaustSynth();

    void setTargetState(bool active, ExhaustProfile profile, float rpm, float throttle_0_1, uint8_t event_bits);
    void setProfile(ExhaustProfile profile);
    void setMasterVolume(float vol_0_1);
    void triggerTestBlip(ExhaustProfile profile);

    ExhaustProfile currentProfile() const { return profile_; }
    bool isAudible() const { return env_gain_ > 0.002f || start_playing_; }

    // Fill `out_bytes` with 44.1kHz 16-bit signed interleaved stereo PCM (L, R, L, R...)
    int32_t renderStereoPcm(uint8_t* out_bytes, int32_t len_bytes);

private:
    void updateLowpassCoeffs(float fc_hz, float q);

    volatile bool           active_      = false;
    volatile ExhaustProfile profile_     = ExhaustProfile::FerrariV12;
    volatile float          tgt_rpm_     = 950.0f;
    volatile float          tgt_thr_     = 0.0f;
    volatile float          master_vol_  = 0.88f;
    volatile uint32_t       pending_ev_  = 0;

    // Smoothed playback state
    float   cur_rpm_   = 950.0f;
    float   cur_thr_   = 0.0f;
    float   env_gain_  = 0.0f;
    uint8_t last_prof_ = 0xFF;

    // Sample cursors (floating-point index into 22050Hz Flash arrays)
    float idle_pos_  = 0.0f;
    float rev_pos_   = 0.0f;
    float high_pos_  = 0.0f;
    float aux_pos_   = 0.0f;
    float dyno_pos_[9] = {};  // 9-band 16-bit Ferrari 812 GTS real dyno loop cursors

    // One-shot cold-start ignition roar cursor
    bool  start_playing_ = false;
    float start_pos_     = 0.0f;

    // Fixed-pitch combustion knock overlay (triggered periodically under load)
    bool  knock_playing_  = false;
    float knock_pos_      = 0.0f;
    float knock_rate_     = 1.0f;
    int   knock_cooldown_ = 0;

    // Multi-burst Pop & Bang backfire using real exhaust knock sample pitched down
    bool  pop_playing_    = false;
    float pop_pos_        = 0.0f;
    float pop_rate_       = 0.65f;
    float pop_amp_        = 1.0f;
    int   pop_bursts_     = 0;
    int   pop_gap_        = 0;

    // Real recorded wastegate blow-off valve one-shot
    bool  bov_playing_ = false;
    float bov_pos_     = 0.0f;

    // DCT upshift ignition-cut torque dip
    float shift_dip_env_ = 0.0f;

    // Warm exhaust-valve dynamic lowpass biquad (true L/R stereo!) + sub-bass booster
    float b0_ = 1.0f, b1_ = 0.0f, b2_ = 0.0f, a1_ = 0.0f, a2_ = 0.0f;
    float z1_ = 0.0f, z2_ = 0.0f;
    float z1_r_ = 0.0f, z2_r_ = 0.0f;
    float sub_lp_ = 0.0f, sub_lp_r_ = 0.0f;

    uint32_t rng_state_         = 0x2468ACE1U;
    int      test_blip_samples_ = 0;
};
