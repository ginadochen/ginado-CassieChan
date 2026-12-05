#include "voice_prompt.h"
#include "esp_log.h"

static const char* TAG = "VoicePrompt";

extern const uint8_t err_no_speech_start[] asm("_binary_err_no_speech_mp3_start");
extern const uint8_t err_no_speech_end[] asm("_binary_err_no_speech_mp3_end");

extern const uint8_t err_wifi_start[] asm("_binary_err_wifi_mp3_start");
extern const uint8_t err_wifi_end[] asm("_binary_err_wifi_mp3_end");

extern const uint8_t err_connect_start[] asm("_binary_err_connect_mp3_start");
extern const uint8_t err_connect_end[] asm("_binary_err_connect_mp3_end");

extern const uint8_t err_timeout_start[] asm("_binary_err_timeout_mp3_start");
extern const uint8_t err_timeout_end[] asm("_binary_err_timeout_mp3_end");

extern const uint8_t err_asr_start[] asm("_binary_err_asr_mp3_start");
extern const uint8_t err_asr_end[] asm("_binary_err_asr_mp3_end");

extern const uint8_t err_zhida_start[] asm("_binary_err_zhida_mp3_start");
extern const uint8_t err_zhida_end[] asm("_binary_err_zhida_mp3_end");

extern const uint8_t err_tts_start[] asm("_binary_err_tts_mp3_start");
extern const uint8_t err_tts_end[] asm("_binary_err_tts_mp3_end");

extern const uint8_t err_auth_start[] asm("_binary_err_auth_mp3_start");
extern const uint8_t err_auth_end[] asm("_binary_err_auth_mp3_end");

extern const uint8_t err_quota_start[] asm("_binary_err_quota_mp3_start");
extern const uint8_t err_quota_end[] asm("_binary_err_quota_mp3_end");

extern const uint8_t err_stream_start[] asm("_binary_err_stream_mp3_start");
extern const uint8_t err_stream_end[] asm("_binary_err_stream_mp3_end");

extern const uint8_t err_generic_start[] asm("_binary_err_generic_mp3_start");
extern const uint8_t err_generic_end[] asm("_binary_err_generic_mp3_end");

namespace {

struct PromptAsset {
    ErrorPromptId id;
    const char* name;
    const char* text;
    const uint8_t* start;
    const uint8_t* end;
};

const PromptAsset kAssets[] = {
    {ErrorPromptId::NoSpeech, "NoSpeech", "没听清你的问题，再说一次吧。", err_no_speech_start, err_no_speech_end},
    {ErrorPromptId::WifiDisconnected, "WifiDisconnected", "网络还没连上，检查一下热点吧。", err_wifi_start, err_wifi_end},
    {ErrorPromptId::ConnectFailed, "ConnectFailed", "连不上服务器，看看信号好不好。", err_connect_start, err_connect_end},
    {ErrorPromptId::Timeout, "Timeout", "这次等太久超时了，稍后再试试。", err_timeout_start, err_timeout_end},
    {ErrorPromptId::AsrFailed, "AsrFailed", "语音识别没成功，靠近一点再问吧。", err_asr_start, err_asr_end},
    {ErrorPromptId::ZhidaFailed, "ZhidaFailed", "知乎大脑有点忙，稍后再问我吧。", err_zhida_start, err_zhida_end},
    {ErrorPromptId::TtsFailed, "TtsFailed", "答案查到了，但语音合成出错了。", err_tts_start, err_tts_end},
    {ErrorPromptId::AuthFailed, "AuthFailed", "访问口令不对，检查一下配置。", err_auth_start, err_auth_end},
    {ErrorPromptId::RateOrQuota, "RateOrQuota", "提问太频繁，或者今天额度用完啦。", err_quota_start, err_quota_end},
    {ErrorPromptId::StreamBroken, "StreamBroken", "音频加载断开了，网络不太稳。", err_stream_start, err_stream_end},
    {ErrorPromptId::GenericError, "GenericError", "出了点小故障，再试一次吧。", err_generic_start, err_generic_end},
};

const PromptAsset* findAsset(ErrorPromptId id) {
    for (const auto& a : kAssets) {
        if (a.id == id) return &a;
    }
    return nullptr;
}

}  // namespace

ErrorPromptId VoicePrompt::mapResearchError(ResearchErrCode code) {
    switch (code) {
        case ResearchErrCode::AudioTooShort:
            return ErrorPromptId::NoSpeech;
        case ResearchErrCode::ConnectFailed:
            return ErrorPromptId::ConnectFailed;
        case ResearchErrCode::Timeout:
            return ErrorPromptId::Timeout;
        case ResearchErrCode::AuthFailed:
            return ErrorPromptId::AuthFailed;
        case ResearchErrCode::RateOrQuota:
            return ErrorPromptId::RateOrQuota;
        case ResearchErrCode::AsrFailed:
            return ErrorPromptId::AsrFailed;
        case ResearchErrCode::ZhidaFailed:
            return ErrorPromptId::ZhidaFailed;
        case ResearchErrCode::TtsFailed:
            return ErrorPromptId::TtsFailed;
        case ResearchErrCode::StreamBroken:
            return ErrorPromptId::StreamBroken;
        case ResearchErrCode::InternalError:
        case ResearchErrCode::None:
        default:
            return ErrorPromptId::GenericError;
    }
}

const char* VoicePrompt::name(ErrorPromptId id) {
    const auto* a = findAsset(id);
    return a ? a->name : "Unknown";
}

const char* VoicePrompt::text(ErrorPromptId id) {
    const auto* a = findAsset(id);
    return a ? a->text : "";
}

esp_err_t VoicePrompt::play(ErrorPromptId id, const std::atomic<bool>& abort_flag, bool use_bt_audio) {
    const auto* a = findAsset(id);
    if (!a || !a->start || a->end <= a->start) {
        ESP_LOGW(TAG, "Prompt asset missing for id=%d", static_cast<int>(id));
        return ESP_ERR_NOT_FOUND;
    }
    size_t len = static_cast<size_t>(a->end - a->start);
    ESP_LOGI(TAG, "Playing offline prompt [%s] (%u B, out=%s): %s", a->name, static_cast<unsigned>(len),
             use_bt_audio ? "car-BT" : "local-spk", a->text);
    return ResearchClient::playMp3Buffer(a->start, len, abort_flag, use_bt_audio);
}
