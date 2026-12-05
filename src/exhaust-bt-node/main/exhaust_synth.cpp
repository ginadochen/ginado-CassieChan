#include "exhaust_synth.h"

#include <algorithm>
#include <cmath>

#if __has_include("engine_samples_real.h")
#include "engine_samples_real.h"
#endif
#if __has_include("ferrari812_bank.h")
#include "ferrari812_bank.h"
#endif
#if __has_include("gt3_bank.h")
#include "gt3_bank.h"
#endif
#if __has_include("amgv8_bank.h")
#include "amgv8_bank.h"
#endif
#if __has_include("golfr_bank.h")
#include "golfr_bank.h"
#endif

namespace {

constexpr float kOutRate = 44100.0f;
constexpr float kTwoPi   = 6.283185307f;

struct SampleSlice {
    const int8_t* data;
    uint32_t      len;
    float         rate;
};

struct CarSampleBank {
    float       idle_rpm;
    float       redline_rpm;
    SampleSlice start;
    SampleSlice idle;
    SampleSlice rev;
    SampleSlice high;  // Optional 3rd high-RPM layer (e.g. Ferrari 8900 RPM F1 scream!)
    SampleSlice knock;
    SampleSlice aux;   // Supercharger or Turbo whistle
    SampleSlice bov;   // Wastegate blow-off
    float       mid_native_rpm;  // >0 = exact RPM/native_rpm pitch lock for 3-layer handoff
    float       high_native_rpm;
    float       high_start_rpm;
    float       high_full_rpm;
    float       high_gain;
    float       idle_rate_min;
    float       idle_rate_max;
    float       rev_rate_min;
    float       rev_rate_max;
    float       rev_mix_start;
    float       rev_mix_full;
    float       cyl_per_rev;
    float       knock_gain;
    float       aux_gain;
    float       aux_rate_min;
    float       aux_rate_max;
    bool        aux_is_body;
    float       pitch_exp;
    float       idle_cutoff;
    float       max_cutoff;
    float       sub_boost;
    float       drive;
};

#ifdef HAS_REAL_ENGINE_SAMPLES
using namespace real_sfx;

const CarSampleBank kBanks[4] = {
    // 0: Ferrari 812 GTS 6.5L NA V12 — native 44.1kHz Stereo 16-bit 9-band f812_bank
    {
        1050.0f, 8900.0f,
        {nullptr, 0, 22050.0f}, {nullptr, 0, 22050.0f}, {nullptr, 0, 22050.0f}, {nullptr, 0, 22050.0f},
        {nullptr, 0, 22050.0f}, {nullptr, 0, 22050.0f}, {nullptr, 0, 22050.0f},
        0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
        1.0f, 1.0f, 1.0f, 1.0f, 0.1f, 0.5f,
        12.0f, 0.0f, 0.0f, 1.0f, 1.0f, false, 0.86f,
        3400.0f, 17500.0f, 0.38f, 1.05f,
    },
    // 1: Porsche 911 GT3 4.0L NA Flat-6 — native 44.1kHz Stereo 16-bit 8-band gt3_bank
    {
        1000.0f, 9000.0f,
        {nullptr, 0, 22050.0f}, {nullptr, 0, 22050.0f}, {nullptr, 0, 22050.0f}, {nullptr, 0, 22050.0f},
        {nullptr, 0, 22050.0f}, {nullptr, 0, 22050.0f}, {nullptr, 0, 22050.0f},
        0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
        1.0f, 1.0f, 1.0f, 1.0f, 0.1f, 0.5f,
        6.0f, 0.0f, 0.0f, 1.0f, 1.0f, false, 0.86f,
        3600.0f, 17500.0f, 0.35f, 1.05f,
    },
    // 2: Mercedes-AMG C63 / GT V8 — native 44.1kHz Stereo 16-bit 7-band amgv8_bank + cannon pops
    {
        820.0f, 7000.0f,
        {nullptr, 0, 22050.0f}, {nullptr, 0, 22050.0f}, {nullptr, 0, 22050.0f}, {nullptr, 0, 22050.0f},
        {nullptr, 0, 22050.0f}, {nullptr, 0, 22050.0f}, {nullptr, 0, 22050.0f},
        0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
        1.0f, 1.0f, 1.0f, 1.0f, 0.1f, 0.5f,
        8.0f, 0.0f, 0.0f, 1.0f, 1.0f, false, 0.86f,
        2400.0f, 17000.0f, 0.52f, 1.08f,
    },
    // 3: VW Golf R (EA888 2.0T Akrapovic) — native 44.1kHz Stereo 16-bit 7-band golfr_bank + Turbo BOV
    {
        880.0f, 6800.0f,
        {nullptr, 0, 22050.0f}, {nullptr, 0, 22050.0f}, {nullptr, 0, 22050.0f}, {nullptr, 0, 22050.0f},
        {nullptr, 0, 22050.0f},
        {k_turbo_whistle_pcm, k_turbo_whistle_len, static_cast<float>(k_turbo_whistle_rate)},
        {k_wastegate_pcm, k_wastegate_len, static_cast<float>(k_wastegate_rate)},
        0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
        1.0f, 1.0f, 1.0f, 1.0f, 0.1f, 0.5f,
        4.0f, 0.0f, 0.13f, 0.90f, 2.35f, false, 0.85f,
        2600.0f, 17500.0f, 0.42f, 1.06f,
    },
};

const SampleSlice kPopBank = {nullptr, 0, 22050.0f};
#endif

inline float readLoopInterp(const SampleSlice& s, float& pos, float step) {
    if (!s.data || s.len < 2) return 0.0f;
    uint32_t i0 = static_cast<uint32_t>(pos);
    if (i0 >= s.len) {
        pos -= static_cast<float>(s.len);
        i0 = static_cast<uint32_t>(pos) % s.len;
    }
    uint32_t i1   = (i0 + 1 < s.len) ? (i0 + 1) : 0;
    float    frac = pos - static_cast<float>(i0);
    float    v0   = static_cast<float>(s.data[i0]) * (1.0f / 128.0f);
    float    v1   = static_cast<float>(s.data[i1]) * (1.0f / 128.0f);
    pos += step;
    if (pos >= static_cast<float>(s.len)) {
        pos -= static_cast<float>(s.len);
    }
    return v0 + frac * (v1 - v0);
}

inline void readLoopStereoInterp16(const int16_t* data, uint32_t frames, float& pos, float step, float& out_l,
                                   float& out_r) {
    if (!data || frames < 2) {
        out_l = out_r = 0.0f;
        return;
    }
    uint32_t i0 = static_cast<uint32_t>(pos);
    if (i0 >= frames) {
        pos -= static_cast<float>(frames);
        i0 = static_cast<uint32_t>(pos) % frames;
    }
    uint32_t i1   = (i0 + 1 < frames) ? (i0 + 1) : 0;
    float    frac = pos - static_cast<float>(i0);
    float    l0   = static_cast<float>(data[i0 * 2]) * (1.0f / 32768.0f);
    float    r0   = static_cast<float>(data[i0 * 2 + 1]) * (1.0f / 32768.0f);
    float    l1   = static_cast<float>(data[i1 * 2]) * (1.0f / 32768.0f);
    float    r1   = static_cast<float>(data[i1 * 2 + 1]) * (1.0f / 32768.0f);
    pos += step;
    if (pos >= static_cast<float>(frames)) {
        pos -= static_cast<float>(frames);
    }
    out_l = l0 + frac * (l1 - l0);
    out_r = r0 + frac * (r1 - r0);
}

inline void readOneShotStereoInterp16(const int16_t* data, uint32_t frames, float& pos, float step, bool& playing,
                                      float& out_l, float& out_r) {
    if (!playing || !data || frames < 2) {
        playing = false;
        out_l = out_r = 0.0f;
        return;
    }
    uint32_t i0 = static_cast<uint32_t>(pos);
    if (i0 + 1 >= frames) {
        playing = false;
        out_l = out_r = 0.0f;
        return;
    }
    float frac = pos - static_cast<float>(i0);
    float l0   = static_cast<float>(data[i0 * 2]) * (1.0f / 32768.0f);
    float r0   = static_cast<float>(data[i0 * 2 + 1]) * (1.0f / 32768.0f);
    float l1   = static_cast<float>(data[(i0 + 1) * 2]) * (1.0f / 32768.0f);
    float r1   = static_cast<float>(data[(i0 + 1) * 2 + 1]) * (1.0f / 32768.0f);
    pos += step;
    out_l = l0 + frac * (l1 - l0);
    out_r = r0 + frac * (r1 - r0);
}

inline float readOneShotInterp(const SampleSlice& s, float& pos, float step, bool& playing) {
    if (!playing || !s.data || s.len < 2) {
        playing = false;
        return 0.0f;
    }
    uint32_t i0 = static_cast<uint32_t>(pos);
    if (i0 + 1 >= s.len) {
        playing = false;
        return 0.0f;
    }
    float frac = pos - static_cast<float>(i0);
    float v0   = static_cast<float>(s.data[i0]) * (1.0f / 128.0f);
    float v1   = static_cast<float>(s.data[i0 + 1]) * (1.0f / 128.0f);
    pos += step;
    return v0 + frac * (v1 - v0);
}

inline float fastTanh(float x) {
    if (x > 3.0f) return 1.0f;
    if (x < -3.0f) return -1.0f;
    float x2 = x * x;
    return x * (27.0f + x2) / (27.0f + 9.0f * x2);
}

}  // namespace

ExhaustSynth::ExhaustSynth() {
    updateLowpassCoeffs(2400.0f, 0.72f);
}

void ExhaustSynth::setTargetState(bool active, ExhaustProfile profile, float rpm, float throttle_0_1,
                                  uint8_t event_bits) {
    active_  = active;
    uint8_t p = static_cast<uint8_t>(profile);
    if (p < 4) profile_ = profile;
    tgt_rpm_ = std::clamp(rpm, 650.0f, 9200.0f);
    tgt_thr_ = std::clamp(throttle_0_1, 0.0f, 1.0f);
    if (event_bits != 0) {
        pending_ev_ |= event_bits;
    }
}

void ExhaustSynth::setProfile(ExhaustProfile profile) {
    uint8_t p = static_cast<uint8_t>(profile);
    if (p < 4) profile_ = profile;
}

void ExhaustSynth::setMasterVolume(float vol_0_1) {
    master_vol_ = std::clamp(vol_0_1, 0.0f, 1.0f);
}

void ExhaustSynth::triggerTestBlip(ExhaustProfile profile) {
    setProfile(profile);
    test_blip_samples_ = static_cast<int>(kOutRate * 2.1f);  // Real ignition start + rev blip!
    pending_ev_ |= kExhaustEvtIgnition;
}

void ExhaustSynth::updateLowpassCoeffs(float fc_hz, float q) {
    fc_hz       = std::clamp(fc_hz, 400.0f, 18500.0f);
    float w0    = kTwoPi * fc_hz / kOutRate;
    float cosw  = std::cos(w0);
    float alpha = std::sin(w0) / (2.0f * q);
    float inv   = 1.0f / (1.0f + alpha);

    b0_ = ((1.0f - cosw) * 0.5f) * inv;
    b1_ = (1.0f - cosw) * inv;
    b2_ = b0_;
    a1_ = (-2.0f * cosw) * inv;
    a2_ = (1.0f - alpha) * inv;
}

int32_t ExhaustSynth::renderStereoPcm(uint8_t* out_bytes, int32_t len_bytes) {
    if (!out_bytes || len_bytes <= 0) return 0;

    int16_t* pcm    = reinterpret_cast<int16_t*>(out_bytes);
    int32_t  frames = len_bytes / 4;

#ifndef HAS_REAL_ENGINE_SAMPLES
    for (int32_t i = 0; i < frames * 2; ++i) pcm[i] = 0;
    return len_bytes;
#else
    uint8_t p_idx = static_cast<uint8_t>(profile_);
    if (p_idx >= 4) p_idx = 0;
    const auto& bk = kBanks[p_idx];

    if (p_idx != last_prof_) {
        last_prof_     = p_idx;
        idle_pos_      = 0.0f;
        rev_pos_       = 0.0f;
        high_pos_      = 0.0f;
        aux_pos_       = 0.0f;
        for (float& dp : dyno_pos_) dp = 0.0f;
        knock_playing_ = false;
        bov_playing_   = false;
    }

    // Consume pending discrete events
    uint32_t ev = pending_ev_;
    pending_ev_ = 0;
    if (ev & kExhaustEvtIgnition) {
        start_playing_ = true;
        start_pos_     = 0.0f;
    }
    if (ev & kExhaustEvtUpshift) {
        shift_dip_env_ = 1.0f;
        pop_bursts_    = std::max(pop_bursts_, 1);
        pop_gap_       = 500;
    }
    if (ev & kExhaustEvtBackfire) {
        int bursts  = (p_idx == 3) ? 4 : ((p_idx == 2) ? 3 : ((p_idx == 1) ? 1 : 2));
        pop_bursts_ = std::max(pop_bursts_, bursts);
        pop_gap_    = 0;
    }
    if ((ev & kExhaustEvtTurboBov) && bk.bov.data) {
        bov_playing_ = true;
        bov_pos_     = 0.0f;
    }

    const bool  demo_blip = (test_blip_samples_ > 0);
    const bool  audible   = active_ || demo_blip;
    const float vol       = master_vol_;

    float block_tgt_rpm = tgt_rpm_;
    float block_tgt_thr = tgt_thr_;
    if (demo_blip) {
        float u = 1.0f - static_cast<float>(test_blip_samples_) / (kOutRate * 2.1f);
        if (u < 0.42f) {
            block_tgt_rpm = bk.idle_rpm * 1.15f;
            block_tgt_thr = 0.15f;
        } else if (u < 0.72f) {
            float k       = (u - 0.42f) / 0.30f;
            block_tgt_rpm = bk.idle_rpm + (bk.redline_rpm * 0.85f - bk.idle_rpm) * k;
            block_tgt_thr = 0.95f;
        } else {
            float k       = (u - 0.72f) / 0.28f;
            block_tgt_rpm = bk.idle_rpm + (bk.redline_rpm * 0.85f - bk.idle_rpm) * (1.0f - k * 0.85f);
            block_tgt_thr = 0.0f;
            if (u > 0.72f && u < 0.74f && pop_bursts_ == 0) {
                pop_bursts_ = (p_idx == 3) ? 3 : 2;
                if (bk.bov.data) {
                    bov_playing_ = true;
                    bov_pos_     = 0.0f;
                }
            }
        }
        test_blip_samples_ = std::max(0, test_blip_samples_ - static_cast<int>(frames));
    }

    // Dynamic exhaust-valve lowpass (updates once per ~2.9ms block)
    float rpm_norm = std::clamp((cur_rpm_ - bk.idle_rpm) / (bk.redline_rpm - bk.idle_rpm), 0.0f, 1.0f);

    struct StereoBandRef {
        float          rpm;
        uint32_t       frames;
        const int16_t* pcm;
    };
    const int16_t* mb_start_pcm    = nullptr;
    uint32_t       mb_start_frames = 0;
    const int16_t* mb_pop_pcm      = nullptr;
    uint32_t       mb_pop_frames   = 0;
    float          mb_sr           = kOutRate;
    uint32_t       mb_num_bands    = 0;
    StereoBandRef  mb_bands[9]     = {};

#ifdef HAS_FERRARI812_DYNO_BANK
    if (p_idx == 0) {
        mb_start_pcm    = f812_bank::k_start_pcm;
        mb_start_frames = f812_bank::k_start_frames;
        mb_pop_pcm      = f812_bank::k_pop_pcm;
        mb_pop_frames   = f812_bank::k_pop_frames;
        mb_sr           = static_cast<float>(f812_bank::kSampleRate);
        mb_num_bands    = f812_bank::kNumBands;
        for (uint32_t k = 0; k < mb_num_bands && k < 9; ++k) {
            mb_bands[k] = {f812_bank::kBands[k].rpm, f812_bank::kBands[k].frames, f812_bank::kBands[k].pcm};
        }
    }
#endif
#ifdef HAS_GT3_DYNO_BANK
    if (p_idx == 1) {
        mb_start_pcm    = gt3_bank::k_start_pcm;
        mb_start_frames = gt3_bank::k_start_frames;
        mb_pop_pcm      = gt3_bank::k_pop_pcm;
        mb_pop_frames   = gt3_bank::k_pop_frames;
        mb_sr           = static_cast<float>(gt3_bank::kSampleRate);
        mb_num_bands    = gt3_bank::kNumBands;
        for (uint32_t k = 0; k < mb_num_bands && k < 9; ++k) {
            mb_bands[k] = {gt3_bank::kBands[k].rpm, gt3_bank::kBands[k].frames, gt3_bank::kBands[k].pcm};
        }
    }
#endif
#ifdef HAS_AMGV8_DYNO_BANK
    if (p_idx == 2) {
        mb_start_pcm    = amgv8_bank::k_start_pcm;
        mb_start_frames = amgv8_bank::k_start_frames;
        mb_pop_pcm      = amgv8_bank::k_pop_pcm;
        mb_pop_frames   = amgv8_bank::k_pop_frames;
        mb_sr           = static_cast<float>(amgv8_bank::kSampleRate);
        mb_num_bands    = amgv8_bank::kNumBands;
        for (uint32_t k = 0; k < mb_num_bands && k < 9; ++k) {
            mb_bands[k] = {amgv8_bank::kBands[k].rpm, amgv8_bank::kBands[k].frames, amgv8_bank::kBands[k].pcm};
        }
    }
#endif
#ifdef HAS_GOLFR_DYNO_BANK
    if (p_idx == 3) {
        mb_start_pcm    = golfr_bank::k_start_pcm;
        mb_start_frames = golfr_bank::k_start_frames;
        mb_pop_pcm      = golfr_bank::k_pop_pcm;
        mb_pop_frames   = golfr_bank::k_pop_frames;
        mb_sr           = static_cast<float>(golfr_bank::kSampleRate);
        mb_num_bands    = golfr_bank::kNumBands;
        for (uint32_t k = 0; k < mb_num_bands && k < 9; ++k) {
            mb_bands[k] = {golfr_bank::kBands[k].rpm, golfr_bank::kBands[k].frames, golfr_bank::kBands[k].pcm};
        }
    }
#endif
    const bool use_multiband = (mb_num_bands >= 2);
    float cutoff = use_multiband
                       ? (bk.idle_cutoff + (bk.max_cutoff - bk.idle_cutoff) * std::min(1.0f, cur_thr_ * 0.72f + rpm_norm * 0.35f))
                       : (bk.idle_cutoff + (bk.max_cutoff - bk.idle_cutoff) * std::min(1.0f, rpm_norm * 0.65f + cur_thr_ * 0.55f));
    updateLowpassCoeffs(cutoff, 0.68f);

    // Precompute bracketing dyno bands for native 44.1kHz Stereo 16-bit multi-band playback (Ferrari 812 & VW Golf R)
    uint32_t dyno_bi = 0;
    float    dyno_w0 = 1.0f, dyno_w1 = 0.0f, dyno_s0 = 0.5f, dyno_s1 = 0.5f;
    if (use_multiband) {
        while (dyno_bi + 2 < mb_num_bands && cur_rpm_ > mb_bands[dyno_bi + 1].rpm) {
            dyno_bi++;
        }
        const auto& db0 = mb_bands[dyno_bi];
        const auto& db1 = mb_bands[dyno_bi + 1];
        float u         = std::clamp((cur_rpm_ - db0.rpm) / std::max(1.0f, db1.rpm - db0.rpm), 0.0f, 1.0f);
        float lg        = 0.68f + 0.54f * cur_thr_;
        dyno_w0         = std::cos(u * 1.5707963f) * lg;
        dyno_w1         = std::sin(u * 1.5707963f) * lg;
        dyno_s0         = (mb_sr / kOutRate) * std::clamp(cur_rpm_ / db0.rpm, 0.72f, 1.38f);
        dyno_s1         = (mb_sr / kOutRate) * std::clamp(cur_rpm_ / db1.rpm, 0.72f, 1.38f);
    }

    const float tgt_env    = audible ? (0.50f + 0.34f * cur_thr_ + 0.26f * rpm_norm) : 0.0f;
    const float pitch_curv = std::pow(rpm_norm, bk.pitch_exp);

    // Equal-power 2-layer or 3-layer crossfade: Idle -> Mid Rev -> High 8900 RPM F1 Scream!
    float mix_u  = std::clamp((rpm_norm + cur_thr_ * 0.22f - bk.rev_mix_start) / (bk.rev_mix_full - bk.rev_mix_start),
                              0.0f, 1.0f);
    float idle_w = std::cos(mix_u * 1.5707963f) * (0.65f + 0.55f * cur_thr_);
    float rev_w  = std::sin(mix_u * 1.5707963f) * (0.72f + 0.65f * cur_thr_);
    float high_w = 0.0f;
    float high_step = 0.0f;

    if (bk.high.data && bk.high_native_rpm > 1.0f) {
        float r_high = std::clamp(cur_rpm_ / bk.high_native_rpm, 0.55f, 1.22f);
        high_step    = (bk.high.rate / kOutRate) * r_high;
        float hi_u   = std::clamp((cur_rpm_ - bk.high_start_rpm) / (bk.high_full_rpm - bk.high_start_rpm), 0.0f, 1.0f);
        high_w       = std::sin(hi_u * 1.5707963f) * bk.high_gain * (0.68f + 0.68f * cur_thr_);
        rev_w       *= (0.15f + 0.85f * std::cos(hi_u * 1.5707963f));
    }

    const float idle_step = (bk.idle.rate / kOutRate) * (bk.idle_rate_min + (bk.idle_rate_max - bk.idle_rate_min) * pitch_curv);
    const float rev_rate  = (bk.mid_native_rpm > 1.0f)
                                ? std::clamp(cur_rpm_ / bk.mid_native_rpm, 0.65f, 3.35f)
                                : (bk.rev_rate_min + (bk.rev_rate_max - bk.rev_rate_min) * pitch_curv);
    const float rev_step  = (bk.rev.rate / kOutRate) * rev_rate;
    const float aux_param = bk.aux_is_body ? pitch_curv : rpm_norm;
    const float aux_step  = bk.aux.data
                                ? (bk.aux.rate / kOutRate) * (bk.aux_rate_min + (bk.aux_rate_max - bk.aux_rate_min) * aux_param)
                                : 0.0f;
    const float start_step = bk.start.rate / kOutRate;
    const float bov_step   = bk.bov.data ? (bk.bov.rate / kOutRate) * 1.15f : 0.0f;
    float aux_vol          = 0.0f;
    if (bk.aux.data) {
        if (bk.aux_is_body) {
            float top_blend = std::max(0.0f, (rpm_norm - 0.42f) / 0.58f);
            aux_vol         = bk.aux_gain * top_blend * (0.55f + 0.55f * cur_thr_);
        } else {
            aux_vol = bk.aux_gain * (0.12f + 0.88f * cur_thr_) * (0.25f + 0.75f * rpm_norm);
        }
    }

    // Cylinder knock interval in output samples
    float firing_hz      = std::max(8.0f, (cur_rpm_ / 120.0f) * (bk.cyl_per_rev * 0.25f));
    int   knock_interval = std::max(1400, static_cast<int>(kOutRate / firing_hz));

    for (int32_t i = 0; i < frames; ++i) {
        cur_rpm_ += (block_tgt_rpm - cur_rpm_) * 0.0018f;
        cur_thr_ += (block_tgt_thr - cur_thr_) * 0.0015f;
        env_gain_ += (tgt_env - env_gain_) * (audible ? 0.0014f : 0.0009f);

        if (env_gain_ < 0.0005f && !start_playing_ && !pop_playing_ && !bov_playing_) {
            pcm[i * 2]     = 0;
            pcm[i * 2 + 1] = 0;
            continue;
        }

        float eng_l = 0.0f, eng_r = 0.0f;
        if (use_multiband) {
            // 1. Native 44.1kHz STEREO 16-bit Real Dyno equal-power crossfade (Ferrari 812 GTS / VW Golf R)!
            const auto& db0 = mb_bands[dyno_bi];
            const auto& db1 = mb_bands[dyno_bi + 1];
            float l0, r0, l1, r1;
            readLoopStereoInterp16(db0.pcm, db0.frames, dyno_pos_[dyno_bi], dyno_s0, l0, r0);
            readLoopStereoInterp16(db1.pcm, db1.frames, dyno_pos_[dyno_bi + 1], dyno_s1, l1, r1);
            eng_l = l0 * dyno_w0 + l1 * dyno_w1;
            eng_r = r0 * dyno_w0 + r1 * dyno_w1;
        } else {
            // 1. Real recorded Idle + Mid Rev + High seamless crossfaded loops (V8 banks)
            float s_idle = readLoopInterp(bk.idle, idle_pos_, idle_step);
            float s_rev  = readLoopInterp(bk.rev, rev_pos_, rev_step);
            float m      = s_idle * idle_w + s_rev * rev_w;
            if (high_w > 0.002f) {
                m += readLoopInterp(bk.high, high_pos_, high_step) * high_w;
            }
            eng_l = eng_r = m;
        }

        // 2. Fixed-pitch cylinder combustion knock overlay under load (V8 banks)
        if (!use_multiband && audible && cur_thr_ > 0.14f && bk.knock.data) {
            if (knock_cooldown_ <= 0) {
                knock_playing_  = true;
                knock_pos_      = 0.0f;
                rng_state_      = rng_state_ * 1664525U + 1013904223U;
                float jitter    = 0.96f + static_cast<float>(rng_state_ & 0xFFU) * (0.08f / 255.0f);
                knock_rate_     = (bk.knock.rate / kOutRate) * jitter;
                knock_cooldown_ = knock_interval;
            } else {
                knock_cooldown_--;
            }
        }
        if (knock_playing_) {
            float k_sig = readOneShotInterp(bk.knock, knock_pos_, knock_rate_, knock_playing_) * bk.knock_gain *
                          cur_thr_ * (0.35f + 0.65f * rpm_norm);
            eng_l += k_sig;
            eng_r += k_sig;
        }

        // 3. Clean saturation + dual-channel L/R dynamic exhaust-valve lowpass + chest sub-bass
        float drive = bk.drive;
        float sat_l = fastTanh(eng_l * drive);
        float sat_r = fastTanh(eng_r * drive);

        float filt_l = b0_ * sat_l + z1_;
        z1_          = b1_ * sat_l - a1_ * filt_l + z2_;
        z2_          = b2_ * sat_l - a2_ * filt_l;

        float filt_r = b0_ * sat_r + z1_r_;
        z1_r_        = b1_ * sat_r - a1_ * filt_r + z2_r_;
        z2_r_        = b2_ * sat_r - a2_ * filt_r;

        sub_lp_   += (filt_l - sub_lp_) * 0.015f;
        sub_lp_r_ += (filt_r - sub_lp_r_) * 0.015f;
        float sub_g = bk.sub_boost;
        float out_l = (filt_l + sub_lp_ * sub_g) * env_gain_;
        float out_r = (filt_r + sub_lp_r_ * sub_g) * env_gain_;

        // 4. DCT / DSG upshift brief torque cut
        if (shift_dip_env_ > 0.001f) {
            float dip = 1.0f - 0.72f * shift_dip_env_;
            out_l *= dip;
            out_r *= dip;
            shift_dip_env_ *= 0.9990f;
        }

        // 5. Real Hellcat Supercharger or Golf R Turbo Whistle layer
        if (aux_vol > 0.002f && audible) {
            float s_aux = readLoopInterp(bk.aux, aux_pos_, aux_step) * aux_vol;
            out_l += s_aux;
            out_r += s_aux;
        }

        // 6. Real Cold-Start Ignition Roar (native stereo on Ferrari 812 & VW Golf R!)
        if (start_playing_) {
            if (use_multiband && mb_start_pcm) {
                float sl, sr_s;
                readOneShotStereoInterp16(mb_start_pcm, mb_start_frames, start_pos_, mb_sr / kOutRate, start_playing_,
                                          sl, sr_s);
                out_l += sl * 1.05f;
                out_r += sr_s * 1.05f;
            } else {
                float s_start = readOneShotInterp(bk.start, start_pos_, start_step, start_playing_) * 1.05f;
                out_l += s_start;
                out_r += s_start;
            }
        }

        // 7. Multi-burst Pop & Bang backfire
        if (pop_bursts_ > 0) {
            if (pop_gap_ <= 0) {
                pop_playing_ = true;
                pop_pos_     = 0.0f;
                rng_state_   = rng_state_ * 1664525U + 1013904223U;
                float r_var  = use_multiband
                                   ? (0.86f + static_cast<float>(rng_state_ & 0xFFU) * (0.26f / 255.0f))
                                   : (0.55f + static_cast<float>(rng_state_ & 0xFFU) * (0.32f / 255.0f));
                pop_rate_    = (use_multiband ? (mb_sr / kOutRate) : (kPopBank.rate / kOutRate)) * r_var;
                pop_amp_     = 1.10f * (0.65f + 0.12f * static_cast<float>(pop_bursts_));
                pop_bursts_--;
                pop_gap_ = 3200 + static_cast<int>(rng_state_ % 3000);
            } else {
                pop_gap_--;
            }
        }
        if (pop_playing_) {
            if (use_multiband && mb_pop_pcm) {
                float pl, pr;
                readOneShotStereoInterp16(mb_pop_pcm, mb_pop_frames, pop_pos_, pop_rate_, pop_playing_, pl, pr);
                out_l += pl * pop_amp_;
                out_r += pr * pop_amp_;
            } else {
                float s_pop = readOneShotInterp(kPopBank, pop_pos_, pop_rate_, pop_playing_) * pop_amp_;
                out_l += s_pop;
                out_r += s_pop;
            }
        }

        // 8. Real Turbo Wastegate Blow-Off Valve ("pssshhh")
        if (bov_playing_) {
            float s_bov = readOneShotInterp(bk.bov, bov_pos_, bov_step, bov_playing_) * 0.65f;
            out_l += s_bov;
            out_r += s_bov;
        }

        float   lim_l = fastTanh(out_l * vol * 1.10f);
        float   lim_r = fastTanh(out_r * vol * 1.10f);
        pcm[i * 2]     = static_cast<int16_t>(std::clamp(lim_l * 31000.0f, -32767.0f, 32767.0f));
        pcm[i * 2 + 1] = static_cast<int16_t>(std::clamp(lim_r * 31000.0f, -32767.0f, 32767.0f));
    }

    return len_bytes;
#endif
}
