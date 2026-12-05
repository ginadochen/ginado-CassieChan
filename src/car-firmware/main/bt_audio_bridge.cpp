#include "bt_audio_bridge.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include "esp_log.h"
#include "esp_now.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char* TAG = "BtAudioBridge";

namespace {

constexpr uint8_t kBroadcastMac[6]   = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
constexpr int64_t kAtomOnlineTimeout = 3500;    // Consider ATOM offline if silent > 3.5s
constexpr int64_t kPrefillLeadUs     = 260000;  // 260 ms initial prefill lead for smooth BT jitter buffer

}  // namespace

const char* audioRouteModeName(AudioRouteMode mode) {
    switch (mode) {
        case AudioRouteMode::Auto:       return "auto";
        case AudioRouteMode::ForceBt:    return "bt";
        case AudioRouteMode::ForceLocal: return "local";
        default:                         return "auto";
    }
}

BtAudioBridge& BtAudioBridge::instance() {
    static BtAudioBridge inst;
    return inst;
}

void BtAudioBridge::onEspNowRecv(const uint8_t* mac, const uint8_t* data, int len) {
    (void)mac;
    if (!data || len != sizeof(BtNodeStatusPacket)) return;
    uint32_t magic = 0;
    std::memcpy(&magic, data, sizeof(magic));
    if (magic != kBtStatusMagic) return;

    BtNodeStatusPacket pkt;
    std::memcpy(&pkt, data, sizeof(pkt));
    if (!btStatusValidatePacket(pkt)) return;
    BtAudioBridge::instance().handleStatusPacket(pkt);
}

void BtAudioBridge::handleStatusPacket(const BtNodeStatusPacket& pkt) {
    int64_t now_ms  = esp_timer_get_time() / 1000;
    uint8_t prev_st = bt_state_.exchange(pkt.bt_state, std::memory_order_relaxed);
    bool    was_on  = isAtomOnline();

    last_rx_ms_.store(now_ms, std::memory_order_release);
    hfp_connected_.store(pkt.hfp_connected != 0, std::memory_order_relaxed);
    atom_voice_active_.store(pkt.voice_active != 0, std::memory_order_relaxed);
    atom_buf_ms_.store(pkt.buf_ms, std::memory_order_relaxed);
    atom_rx_pkts_.store(pkt.rx_voice_pkts, std::memory_order_relaxed);

    if (!was_on || prev_st != pkt.bt_state) {
        ESP_LOGI(TAG, "ATOM Lite status: bt_state=%u hfp=%u voice=%u buf=%ums (route=%s)", pkt.bt_state,
                 pkt.hfp_connected, pkt.voice_active, pkt.buf_ms, audioRouteModeName(routeMode()));
    }

    if ((pkt.events & kBtEvtAbortVoice) && abort_cb_) {
        abort_cb_();
    }
}

esp_err_t BtAudioBridge::init() {
    if (initialized_) return ESP_OK;

    wifi_mode_t mode = WIFI_MODE_NULL;
    if (esp_wifi_get_mode(&mode) != ESP_OK || mode == WIFI_MODE_NULL) {
        ESP_LOGW(TAG, "WiFi not started yet; BtAudioBridge ESP-NOW init skipped");
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t err = esp_now_init();
    if (err != ESP_OK && err != ESP_ERR_ESPNOW_EXIST) {
        ESP_LOGW(TAG, "esp_now_init failed: %s", esp_err_to_name(err));
        return err;
    }

    if (!esp_now_is_peer_exist(kBroadcastMac)) {
        esp_now_peer_info_t peer = {};
        std::memcpy(peer.peer_addr, kBroadcastMac, 6);
        peer.channel = 0;
        peer.encrypt = false;
        peer.ifidx   = WIFI_IF_STA;
        err          = esp_now_add_peer(&peer);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "esp_now_add_peer(broadcast) failed: %s", esp_err_to_name(err));
            return err;
        }
    }

    err = esp_now_register_recv_cb([](const esp_now_recv_info_t* info, const uint8_t* data, int len) {
        BtAudioBridge::onEspNowRecv(info ? info->src_addr : nullptr, data, len);
    });
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "esp_now_register_recv_cb failed: %s", esp_err_to_name(err));
        return err;
    }

    initialized_ = true;
    ESP_LOGI(TAG, "Wireless BT audio bridge online (ESP-NOW XGVA TX + XGBT RX, route=auto)");
    return ESP_OK;
}

void BtAudioBridge::setRouteMode(AudioRouteMode mode) {
    route_mode_.store(mode, std::memory_order_relaxed);
    ESP_LOGI(TAG, "Audio route mode -> %s (atom_online=%d car_bt=%d)", audioRouteModeName(mode),
             isAtomOnline() ? 1 : 0, isCarBtConnected() ? 1 : 0);
}

bool BtAudioBridge::isAtomOnline() const {
    int64_t last = last_rx_ms_.load(std::memory_order_acquire);
    if (last <= 0) return false;
    int64_t now_ms = esp_timer_get_time() / 1000;
    return (now_ms - last) < kAtomOnlineTimeout;
}

bool BtAudioBridge::isCarBtConnected() const {
    if (!isAtomOnline()) return false;
    uint8_t st = bt_state_.load(std::memory_order_relaxed);
    return (st == 3 || st == 4);  // BtAudioState::Connected or BtAudioState::Streaming
}

bool BtAudioBridge::shouldUseCarBt() const {
    AudioRouteMode m = route_mode_.load(std::memory_order_relaxed);
    if (m == AudioRouteMode::ForceLocal) return false;
    if (m == AudioRouteMode::ForceBt) return isAtomOnline();
    return isCarBtConnected();
}

BtNodeSnapshot BtAudioBridge::snapshot() const {
    BtNodeSnapshot s;
    s.online        = isAtomOnline();
    s.bt_state      = s.online ? bt_state_.load(std::memory_order_relaxed) : 0;
    s.hfp_connected = s.online && hfp_connected_.load(std::memory_order_relaxed);
    s.voice_active  = s.online && atom_voice_active_.load(std::memory_order_relaxed);
    s.buf_ms        = s.online ? atom_buf_ms_.load(std::memory_order_relaxed) : 0;
    s.rx_voice_pkts = s.online ? atom_rx_pkts_.load(std::memory_order_relaxed) : 0;
    return s;
}

void BtAudioBridge::sendControlPacket(uint8_t flags) {
    VoiceAudioPacket pkt = {};
    pkt.magic            = kVoicePacketMagic;
    pkt.version          = kVoicePacketVersion;
    pkt.flags            = flags;
    pkt.stream_id        = stream_id_;
    pkt.sample_rate      = sample_rate_;
    pkt.seq              = seq_++;
    pkt.sample_count     = 0;
    esp_now_send(kBroadcastMac, reinterpret_cast<const uint8_t*>(&pkt), kVoiceHeaderBytes);
}

void BtAudioBridge::beginStream(int sample_rate_hz) {
    if (!initialized_) init();
    stream_id_++;
    if (stream_id_ == 0) stream_id_ = 1;
    seq_             = 0;
    sample_rate_     = static_cast<uint16_t>(std::clamp(sample_rate_hz, 8000, 48000));
    adpcm_idx_       = 0;
    first_block_     = true;
    stage_fill_      = 0;
    sent_samples_    = 0;
    stream_start_us_ = esp_timer_get_time();
    output_level_.store(0.0f, std::memory_order_relaxed);

    // Send 2x START control packets so ATOM Lite flushes & wakes A2DP immediately
    sendControlPacket(kVoiceFlagStart);
    vTaskDelay(pdMS_TO_TICKS(10));
    sendControlPacket(kVoiceFlagStart);
    ESP_LOGI(TAG, ">>> BT voice stream START (sid=%u rate=%u Hz, atom_bt=%u)", stream_id_, sample_rate_,
             bt_state_.load(std::memory_order_relaxed));
}

void BtAudioBridge::flushBlock(bool is_first, const std::atomic<bool>& abort_flag) {
    if (stage_fill_ == 0) return;

    // Pace transmission accurately at 1.0x real-time with 260ms prefill cushion
    if (sent_samples_ > 0 && sample_rate_ > 0) {
        int64_t target_us = stream_start_us_ +
                            static_cast<int64_t>((sent_samples_ * 1000000ULL) / sample_rate_) - kPrefillLeadUs;
        // Soft clock-drift guard if ATOM Lite reports >650ms buffered
        if (atom_buf_ms_.load(std::memory_order_relaxed) > 650) {
            target_us += 15000;
        }
        while (!abort_flag.load()) {
            int64_t now_us = esp_timer_get_time();
            int64_t wait_us = target_us - now_us;
            if (wait_us <= 1500) break;
            uint32_t sleep_ms = static_cast<uint32_t>(std::min<int64_t>(wait_us / 1000, 15));
            vTaskDelay(pdMS_TO_TICKS(sleep_ms > 0 ? sleep_ms : 1));
        }
        if (abort_flag.load()) {
            stage_fill_ = 0;
            return;
        }
    }

    VoiceAudioPacket pkt = {};
    pkt.magic            = kVoicePacketMagic;
    pkt.version          = kVoicePacketVersion;
    pkt.flags            = is_first ? kVoiceFlagStart : kVoiceFlagNone;
    pkt.stream_id        = stream_id_;
    pkt.sample_rate      = sample_rate_;
    pkt.seq              = seq_++;
    imaAdpcmEncodeBlock(stage_pcm_, static_cast<uint16_t>(stage_fill_), pkt, adpcm_idx_);

    size_t wire_len = voicePacketWireSize(pkt.sample_count);
    esp_err_t err   = esp_now_send(kBroadcastMac, reinterpret_cast<const uint8_t*>(&pkt), wire_len);
    if (err == ESP_ERR_ESPNOW_NO_MEM) {
        // Brief Wi-Fi TX queue backpressure: retry once after 6ms
        vTaskDelay(pdMS_TO_TICKS(6));
        esp_now_send(kBroadcastMac, reinterpret_cast<const uint8_t*>(&pkt), wire_len);
    }

    sent_samples_ += stage_fill_;
    stage_fill_ = 0;
}

void BtAudioBridge::pushPcm(const int16_t* pcm, size_t samples, int channels, int sample_rate_hz,
                            const std::atomic<bool>& abort_flag) {
    if (!pcm || samples == 0 || abort_flag.load()) return;

    if (sample_rate_hz >= 8000 && sample_rate_hz <= 48000) {
        sample_rate_ = static_cast<uint16_t>(sample_rate_hz);
    }

    size_t frames = (channels >= 2) ? (samples / static_cast<size_t>(channels)) : samples;
    if (frames == 0) return;

    // Compute smooth RMS audio level for XiaoGe mouth/head animation in sync with car audio
    double sum_sq = 0.0;
    for (size_t i = 0; i < frames && !abort_flag.load(); ++i) {
        int16_t s = 0;
        if (channels >= 2) {
            int32_t avg = (static_cast<int32_t>(pcm[i * channels]) + static_cast<int32_t>(pcm[i * channels + 1])) / 2;
            s           = static_cast<int16_t>(avg);
        } else {
            s = pcm[i];
        }
        double norm = static_cast<double>(s) / 32768.0;
        sum_sq += norm * norm;

        stage_pcm_[stage_fill_++] = s;
        if (stage_fill_ >= kVoiceBlockSamples) {
            flushBlock(first_block_, abort_flag);
            first_block_ = false;
        }
    }

    float rms = static_cast<float>(std::sqrt(sum_sq / static_cast<double>(frames)));
    float lv  = std::min(1.0f, rms * 3.8f);
    output_level_.store(lv, std::memory_order_relaxed);
}

void BtAudioBridge::endStream(bool aborted, const std::atomic<bool>& abort_flag) {
    if (!aborted && stage_fill_ > 0) {
        flushBlock(first_block_, abort_flag);
        first_block_ = false;
    } else {
        stage_fill_ = 0;
    }

    uint8_t flag = aborted ? kVoiceFlagAbort : kVoiceFlagEnd;
    for (int i = 0; i < 3; ++i) {
        sendControlPacket(flag);
        if (i < 2) vTaskDelay(pdMS_TO_TICKS(15));
    }

    // If normal completion, wait briefly for ATOM Lite's ~250ms jitter buffer to finish playing out
    if (!aborted) {
        int64_t wait_until = (esp_timer_get_time() / 1000) + 550;
        while (!abort_flag.load() && (esp_timer_get_time() / 1000) < wait_until) {
            if (!atom_voice_active_.load(std::memory_order_relaxed)) break;
            vTaskDelay(pdMS_TO_TICKS(30));
        }
    }

    output_level_.store(0.0f, std::memory_order_relaxed);
    ESP_LOGI(TAG, "<<< BT voice stream %s (sid=%u sent_pkts=%u sent_samples=%llu)",
             aborted ? "ABORTED" : "ENDED", stream_id_, seq_, static_cast<unsigned long long>(sent_samples_));
}
