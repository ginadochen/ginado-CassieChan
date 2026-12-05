#pragma once

#include <atomic>
#include <cstdint>
#include "exhaust_proto.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"

// ============================================================================
// Wireless Voice Stream Player (ESP-NOW IMA-ADPCM -> 44.1 kHz Stereo PCM)
// - Thread-safe across Wi-Fi RX, Bluedroid A2DP/AVRCP, and main loop tasks
// - 64-slot compressed ADPCM ring buffer (~15 KB SRAM, ~1.2s jitter buffer @ 24kHz)
// - Linear-interpolated resampler (any input rate -> 44.1kHz) + clickless fade
// ============================================================================

class VoiceStreamPlayer {
public:
    static constexpr size_t kRingSlots = 64;  // Must be power of 2
    static constexpr size_t kRingMask  = kRingSlots - 1;

    VoiceStreamPlayer() = default;

    // Called from ESP-NOW RX callback (non-blocking)
    void onVoicePacket(const VoiceAudioPacket& pkt, int64_t now_ms);

    // Immediate local stop/flush (e.g. car steering-wheel AVRCP Pause/Stop)
    void abort();

    // Periodic housekeeping from main loop (~30ms) to enforce failsafe timeout
    void tick(int64_t now_ms);

    // Called from Bluedroid A2DP Source audio data callback (44.1kHz 16-bit stereo)
    int32_t renderStereoPcm(uint8_t* out_bytes, int32_t len_bytes);

    void setVolume(float vol_0_1);

    bool     isActive() const { return active_.load(std::memory_order_acquire); }
    uint16_t bufferedMs() const;
    uint16_t rxPackets() const { return static_cast<uint16_t>(rx_pkts_.load(std::memory_order_relaxed)); }
    uint32_t dropCount() const { return drop_cnt_.load(std::memory_order_relaxed); }

private:
    bool popNextBlock();

    mutable portMUX_TYPE mux_ = portMUX_INITIALIZER_UNLOCKED;
    uint32_t             head_ = 0;
    uint32_t             tail_ = 0;

    std::atomic<bool>     active_{false};
    std::atomic<bool>     eof_{false};
    std::atomic<bool>     flush_req_{false};
    std::atomic<uint8_t>  stream_id_{0};
    std::atomic<uint16_t> sample_rate_{24000};
    std::atomic<int64_t>  last_rx_ms_{0};
    std::atomic<uint32_t> rx_pkts_{0};
    std::atomic<uint32_t> drop_cnt_{0};

    // Consumer-only state (accessed exclusively in A2DP audio callback)
    uint16_t       cur_len_    = 0;
    uint16_t       cur_idx_    = 0;
    int16_t        prev_samp_  = 0;
    int16_t        next_samp_  = 0;
    float          frac_pos_   = 0.0f;
    float          fade_gain_  = 0.0f;
    bool           buffering_  = true;
    volatile float vol_        = 0.92f;
};
