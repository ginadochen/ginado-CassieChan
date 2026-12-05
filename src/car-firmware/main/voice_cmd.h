#pragma once

#include <cstddef>
#include <cstdint>
#include "esp_err.h"

enum class CarCommand {
    None = 0,
    WakeXiaoGe,
    WakeLixiang,
    OpenSunroof,
    CloseSunroof,
    OpenDriverWindow,
    OpenPassengerWindow,
    CoolAc,
    StartMusic,
    StopMusic,
    EnterCombat,
    ExitCombat,
    DeepSearch,
    StopSpeaking,
    FullShow,
    PlayMorning,
    PlayWeekly,
    RouteBt,
    RouteLocal,
};

const char* carCommandName(CarCommand cmd);

class VoiceCmdEngine {
public:
    static VoiceCmdEngine& instance();

    esp_err_t init();
    bool isReady() const { return ready_; }

    // Exact PCM frame length (16kHz 16-bit mono samples) expected per feed() call
    int chunkSamples() const { return chunk_samples_; }

    // Feed 16kHz mono PCM chunk; returns CarCommand != None within ~300-500ms of utterance
    CarCommand feed(const int16_t* pcm_16k_mono, size_t sample_count);
    void reset();

private:
    VoiceCmdEngine() = default;

    void* models_       = nullptr;
    const void* mn_if_  = nullptr;
    void* mn_data_      = nullptr;
    int chunk_samples_  = 512;
    bool ready_         = false;
    int64_t cooldown_until_ms_ = 0;
};
