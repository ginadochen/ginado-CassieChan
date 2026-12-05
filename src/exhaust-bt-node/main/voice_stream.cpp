#include "voice_stream.h"

#include <algorithm>
#include <cstring>

namespace {

constexpr uint32_t kPrebufferSlots    = 8;     // ~150 ms @ 24kHz before starting audio
constexpr uint32_t kRebufferSlots     = 4;     // ~75 ms mid-stream rebuffer
constexpr int64_t  kRxTimeoutMs       = 1800;  // Failsafe mute if K151 stops sending
constexpr float    kOutputRateHz      = 44100.0f;
constexpr float    kFadeStepPerSample = 1.0f / 160.0f;  // ~3.6 ms smooth fade

// Zero-initialized BSS buffers (keeps 16+ KB out of Flash .data!)
VoiceAudioPacket s_ring[VoiceStreamPlayer::kRingSlots];
int16_t          s_cur_pcm[kVoiceBlockSamples];

}  // namespace

void VoiceStreamPlayer::setVolume(float vol_0_1) {
    vol_ = std::clamp(vol_0_1, 0.0f, 1.2f);
}

void VoiceStreamPlayer::abort() {
    portENTER_CRITICAL(&mux_);
    head_ = 0;
    tail_ = 0;
    portEXIT_CRITICAL(&mux_);
    eof_.store(false, std::memory_order_release);
    active_.store(false, std::memory_order_release);
    flush_req_.store(true, std::memory_order_release);
}

void VoiceStreamPlayer::onVoicePacket(const VoiceAudioPacket& pkt, int64_t now_ms) {
    if (pkt.magic != kVoicePacketMagic || pkt.version != kVoicePacketVersion) return;

    if (pkt.flags & kVoiceFlagAbort) {
        if (pkt.stream_id == stream_id_.load(std::memory_order_relaxed) || !active_.load(std::memory_order_relaxed)) {
            abort();
        }
        return;
    }

    last_rx_ms_.store(now_ms, std::memory_order_relaxed);

    bool    is_start = (pkt.flags & kVoiceFlagStart) != 0;
    bool    is_end   = (pkt.flags & kVoiceFlagEnd) != 0;
    uint8_t cur_sid  = stream_id_.load(std::memory_order_relaxed);

    if (is_start || (!active_.load(std::memory_order_relaxed) && pkt.sample_count > 0)) {
        if (pkt.stream_id != cur_sid || !active_.load(std::memory_order_relaxed)) {
            stream_id_.store(pkt.stream_id, std::memory_order_relaxed);
            uint16_t sr = (pkt.sample_rate >= 8000 && pkt.sample_rate <= 48000) ? pkt.sample_rate : 24000;
            sample_rate_.store(sr, std::memory_order_relaxed);
            portENTER_CRITICAL(&mux_);
            head_ = 0;
            tail_ = 0;
            portEXIT_CRITICAL(&mux_);
            eof_.store(false, std::memory_order_release);
            flush_req_.store(true, std::memory_order_release);
            active_.store(true, std::memory_order_release);
        }
    } else if (pkt.stream_id != cur_sid) {
        return;
    }

    if (pkt.sample_count > 0 && pkt.sample_count <= kVoiceBlockSamples) {
        bool pushed = false;
        portENTER_CRITICAL(&mux_);
        if ((head_ - tail_) < kRingSlots) {
            s_ring[head_ & kRingMask] = pkt;
            head_++;
            pushed = true;
        }
        portEXIT_CRITICAL(&mux_);
        if (pushed) {
            rx_pkts_.fetch_add(1, std::memory_order_relaxed);
        } else {
            drop_cnt_.fetch_add(1, std::memory_order_relaxed);
        }
    }

    if (is_end) {
        eof_.store(true, std::memory_order_release);
    }
}

void VoiceStreamPlayer::tick(int64_t now_ms) {
    if (!active_.load(std::memory_order_acquire)) return;
    int64_t last = last_rx_ms_.load(std::memory_order_relaxed);
    if (!eof_.load(std::memory_order_acquire) && last > 0 && (now_ms - last) > kRxTimeoutMs) {
        eof_.store(true, std::memory_order_release);
    }
}

uint16_t VoiceStreamPlayer::bufferedMs() const {
    if (!active_.load(std::memory_order_relaxed)) return 0;
    portENTER_CRITICAL(&mux_);
    uint32_t queued = head_ - tail_;
    portEXIT_CRITICAL(&mux_);
    uint32_t sr = sample_rate_.load(std::memory_order_relaxed);
    if (sr < 8000) sr = 24000;
    return static_cast<uint16_t>((queued * kVoiceBlockSamples * 1000U) / sr);
}

bool VoiceStreamPlayer::popNextBlock() {
    VoiceAudioPacket pkt;
    bool             has_pkt = false;
    portENTER_CRITICAL(&mux_);
    if (tail_ != head_) {
        pkt = s_ring[tail_ & kRingMask];
        tail_++;
        has_pkt = true;
    }
    portEXIT_CRITICAL(&mux_);
    if (!has_pkt) return false;

    cur_len_ = imaAdpcmDecodeBlock(pkt, s_cur_pcm, kVoiceBlockSamples);
    cur_idx_ = 0;
    if (pkt.sample_rate >= 8000 && pkt.sample_rate <= 48000) {
        sample_rate_.store(pkt.sample_rate, std::memory_order_relaxed);
    }
    return cur_len_ > 0;
}

int32_t VoiceStreamPlayer::renderStereoPcm(uint8_t* out_bytes, int32_t len_bytes) {
    if (!out_bytes || len_bytes <= 0) return 0;

    if (flush_req_.exchange(false, std::memory_order_acq_rel)) {
        cur_len_   = 0;
        cur_idx_   = 0;
        prev_samp_ = 0;
        next_samp_ = 0;
        frac_pos_  = 0.0f;
        fade_gain_ = 0.0f;
        buffering_ = true;
    }

    auto*   out    = reinterpret_cast<int16_t*>(out_bytes);
    int32_t frames = len_bytes / 4;

    if (!active_.load(std::memory_order_acquire)) {
        std::memset(out_bytes, 0, static_cast<size_t>(len_bytes));
        return len_bytes;
    }

    portENTER_CRITICAL(&mux_);
    uint32_t queued = head_ - tail_;
    portEXIT_CRITICAL(&mux_);
    bool is_eof = eof_.load(std::memory_order_acquire);

    if (buffering_) {
        uint32_t need = (fade_gain_ > 0.01f) ? kRebufferSlots : kPrebufferSlots;
        if (queued < need && !is_eof) {
            for (int32_t i = 0; i < frames; ++i) {
                fade_gain_     = std::max(0.0f, fade_gain_ - kFadeStepPerSample);
                int16_t s      = static_cast<int16_t>(static_cast<float>(prev_samp_) * fade_gain_ * vol_);
                out[i * 2]     = s;
                out[i * 2 + 1] = s;
            }
            return len_bytes;
        }
        buffering_ = false;
    }

    float sr = static_cast<float>(sample_rate_.load(std::memory_order_relaxed));
    if (sr < 8000.0f || sr > 48000.0f) sr = 24000.0f;
    float step = sr / kOutputRateHz;
    float vol  = vol_;

    auto pullSample = [&](int16_t& s_out) -> bool {
        while (cur_idx_ >= cur_len_) {
            if (!popNextBlock()) return false;
        }
        s_out = s_cur_pcm[cur_idx_++];
        return true;
    };

    if (cur_len_ == 0 && cur_idx_ == 0) {
        if (!pullSample(prev_samp_)) {
            if (is_eof) active_.store(false, std::memory_order_release);
            std::memset(out_bytes, 0, static_cast<size_t>(len_bytes));
            return len_bytes;
        }
        if (!pullSample(next_samp_)) {
            next_samp_ = prev_samp_;
        }
        frac_pos_ = 0.0f;
    }

    bool underrun = false;
    for (int32_t i = 0; i < frames; ++i) {
        if (!underrun) {
            fade_gain_   = std::min(1.0f, fade_gain_ + kFadeStepPerSample);
            float interp = static_cast<float>(prev_samp_) +
                           frac_pos_ * static_cast<float>(next_samp_ - prev_samp_);
            int32_t v = static_cast<int32_t>(interp * fade_gain_ * vol);
            if (v > 32767) v = 32767;
            else if (v < -32768) v = -32768;
            int16_t s      = static_cast<int16_t>(v);
            out[i * 2]     = s;
            out[i * 2 + 1] = s;

            frac_pos_ += step;
            while (frac_pos_ >= 1.0f) {
                frac_pos_ -= 1.0f;
                prev_samp_ = next_samp_;
                if (!pullSample(next_samp_)) {
                    underrun = true;
                    break;
                }
            }
        } else {
            fade_gain_     = std::max(0.0f, fade_gain_ - kFadeStepPerSample);
            int16_t s      = static_cast<int16_t>(static_cast<float>(prev_samp_) * fade_gain_ * vol);
            out[i * 2]     = s;
            out[i * 2 + 1] = s;
        }
    }

    if (underrun) {
        portENTER_CRITICAL(&mux_);
        bool empty = (head_ == tail_);
        portEXIT_CRITICAL(&mux_);
        if (eof_.load(std::memory_order_acquire) && empty) {
            active_.store(false, std::memory_order_release);
            cur_len_   = 0;
            cur_idx_   = 0;
            fade_gain_ = 0.0f;
        } else {
            buffering_ = true;
        }
    }

    return len_bytes;
}
