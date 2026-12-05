#pragma once

#include <atomic>
#include "esp_err.h"
#include "research_client.h"

enum class ErrorPromptId : int {
    None = 0,
    NoSpeech = 1,          // E1: 没听清你的问题，再说一次吧
    WifiDisconnected = 2,  // E2: 网络还没连上，检查一下热点吧
    ConnectFailed = 3,     // E3: 连不上服务器，看看信号好不好
    Timeout = 4,           // E4: 这次等太久超时了，稍后再试试
    AsrFailed = 5,         // E5: 语音识别没成功，靠近一点再问吧
    ZhidaFailed = 6,       // E6: 知乎大脑有点忙，稍后再问我吧
    TtsFailed = 7,         // E7: 答案查到了，但语音合成出错了
    AuthFailed = 8,        // E8a: 访问口令不对，检查一下配置
    RateOrQuota = 9,       // E8b: 提问太频繁，或者今天额度用完啦
    StreamBroken = 10,     // E9a: 音频加载断开了，网络不太稳
    GenericError = 11,     // E9b: 出了点小故障，再试一次吧
};

class VoicePrompt {
public:
    static ErrorPromptId mapResearchError(ResearchErrCode code);
    static const char* name(ErrorPromptId id);
    static const char* text(ErrorPromptId id);

    // Play an embedded offline Doubao-3.0 MP3 prompt (blocks until done or abort_flag set).
    // Caller must ensure local mic / full-duplex I2S is stopped before calling.
    static esp_err_t play(ErrorPromptId id, const std::atomic<bool>& abort_flag, bool use_bt_audio = false);
};
