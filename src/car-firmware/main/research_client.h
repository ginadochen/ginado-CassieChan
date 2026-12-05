#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include "esp_err.h"

enum class ResearchErrCode {
    None = 0,
    AudioTooShort,
    ConnectFailed,
    Timeout,
    AuthFailed,
    RateOrQuota,
    AsrFailed,
    ZhidaFailed,
    TtsFailed,
    StreamBroken,
    InternalError,
};

struct ResearchResult {
    bool ok = false;
    ResearchErrCode err_code = ResearchErrCode::None;
    int http_status = 0;
    std::string stage;
    std::string id;
    std::string query;
    std::string summary;
    std::string audio_url;  // Full resolved URL (e.g. https://car.ginado.ai/audio/research/r_xxx.mp3)
    std::string error;
};

class ResearchClient {
public:
    static ResearchClient& instance();

    // Build a 44-byte RIFF/WAVE header for 16kHz 16-bit mono PCM
    static void writeWavHeader(uint8_t* dst44, uint32_t pcm_bytes, uint32_t sample_rate = 16000);

    // POST binary WAV audio to ${CAR_API_BASE_URL}/api/research
    esp_err_t postAudioWav(const uint8_t* wav_data, size_t wav_len, ResearchResult& out);

    // POST JSON { "query": "..." } to ${CAR_API_BASE_URL}/api/research (handy for serial testing)
    esp_err_t postTextQuery(const std::string& query, ResearchResult& out);

    // Stream & decode MP3 via PSRAM ring buffer; plays through AudioHal (local) or BtAudioBridge (car BT).
    // Returns ESP_ERR_INVALID_RESPONSE if the stream cuts off before EOF without user abort.
    esp_err_t downloadAndPlayMp3(const std::string& url, const std::atomic<bool>& abort_flag,
                                 bool use_bt_audio = false);

    // Decode & play an in-memory MP3 buffer (e.g. embedded offline prompt in Flash)
    static esp_err_t playMp3Buffer(const uint8_t* mp3_data, size_t mp3_len, const std::atomic<bool>& abort_flag,
                                   bool use_bt_audio = false);

    static std::string resolveUrl(const std::string& path_or_url);

private:
    ResearchClient() = default;

    esp_err_t parseResearchJson(const std::string& body, ResearchResult& out);
};
