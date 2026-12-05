#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include "esp_err.h"
#include "exhaust_proto.h"

enum class AudioRouteMode : uint8_t {
    Auto = 0,    // Use car BT speakers when ATOM Lite is connected to car A2DP; else K151 local speaker
    ForceBt,     // Prefer car BT speakers whenever ATOM Lite ESP-NOW link is online
    ForceLocal,  // Always play through K151 onboard speaker
};

const char* audioRouteModeName(AudioRouteMode mode);

struct BtNodeSnapshot {
    bool     online        = false;
    uint8_t  bt_state      = 0;  // 0=Disconn, 1=Scan, 2=Connecting, 3=Connected, 4=Streaming
    bool     hfp_connected = false;
    bool     voice_active  = false;
    uint16_t buf_ms        = 0;
    uint16_t rx_voice_pkts = 0;
};

class BtAudioBridge {
public:
    static BtAudioBridge& instance();

    using AbortCb = void (*)();

    esp_err_t init();
    void      setAbortCallback(AbortCb cb) { abort_cb_ = cb; }

    void           setRouteMode(AudioRouteMode mode);
    AudioRouteMode routeMode() const { return route_mode_.load(std::memory_order_relaxed); }

    BtNodeSnapshot snapshot() const;
    bool           isAtomOnline() const;
    bool           isCarBtConnected() const;
    bool           shouldUseCarBt() const;

    // Wireless voice streaming API (called from ResearchClient MP3 playback loop)
    void  beginStream(int sample_rate_hz);
    void  pushPcm(const int16_t* pcm, size_t samples, int channels, int sample_rate_hz,
                  const std::atomic<bool>& abort_flag);
    void  endStream(bool aborted, const std::atomic<bool>& abort_flag);
    float outputLevel() const { return output_level_.load(std::memory_order_relaxed); }

private:
    BtAudioBridge() = default;

    static void onEspNowRecv(const uint8_t* mac, const uint8_t* data, int len);
    void        handleStatusPacket(const BtNodeStatusPacket& pkt);
    void        sendControlPacket(uint8_t flags);
    void        flushBlock(bool is_first, const std::atomic<bool>& abort_flag);

    bool                         initialized_   = false;
    AbortCb                      abort_cb_      = nullptr;
    std::atomic<AudioRouteMode>  route_mode_{AudioRouteMode::Auto};
    std::atomic<int64_t>         last_rx_ms_{0};
    std::atomic<uint8_t>         bt_state_{0};
    std::atomic<bool>            hfp_connected_{false};
    std::atomic<bool>            atom_voice_active_{false};
    std::atomic<uint16_t>        atom_buf_ms_{0};
    std::atomic<uint16_t>        atom_rx_pkts_{0};
    std::atomic<float>           output_level_{0.0f};

    // Active stream encoder & pacing state (single-threaded from MP3 consumer)
    uint8_t  stream_id_      = 0;
    uint16_t seq_            = 0;
    uint16_t sample_rate_    = 24000;
    int      adpcm_idx_      = 0;
    bool     first_block_    = true;
    int64_t  stream_start_us_ = 0;
    uint64_t sent_samples_   = 0;
    int16_t  stage_pcm_[kVoiceBlockSamples] = {};
    size_t   stage_fill_     = 0;
};
