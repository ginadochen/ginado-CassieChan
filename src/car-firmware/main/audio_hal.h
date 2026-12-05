#pragma once

#include <cstddef>
#include <cstdint>
#include "driver/i2c_master.h"
#include "esp_err.h"

class AudioHal {
public:
    static AudioHal& instance();

    esp_err_t init(i2c_master_bus_handle_t i2c_bus);

    // Half-duplex clean switching:
    // - Mic mode: 16kHz mono PCM from ES7210 (exact native rate for ESP-SR MultiNet & Whisper WAV)
    // - Speaker mode: dynamic sample rate (e.g. 24kHz for Doubao 3.0 / EdgeTTS MP3) via AW88298
    esp_err_t startMic(int sample_rate = 16000);
    void stopMic();
    int readMicMono(int16_t* out_samples, size_t max_samples);

    esp_err_t startSpeaker(int sample_rate = 24000, int channels = 1);
    void stopSpeaker();
    esp_err_t writeSpeakerPcm(const int16_t* samples, size_t sample_count, int channels = 1);

    // Full-duplex mode (e.g. 24kHz native speaker + 24kHz mic downsampled to 16kHz for ESP-SR AEC barge-in)
    esp_err_t startFullDuplex(int sample_rate = 24000, float mic_gain_db = 12.0f);
    void stopFullDuplex();
    bool isFullDuplex() const { return mic_open_ && spk_open_; }
    int currentSampleRate() const { return current_rate_; }

    // AEC 16kHz reference ring buffer (auto-fed by writeSpeakerPcm during full-duplex playback)
    void clearAecRef();
    size_t popAecRef16k(int16_t* dst, size_t count);

    void setVolume(int volume_0_100);
    int volume() const { return volume_; }

    // Latest output RMS level (0.0 .. 1.0) for speaking lip-sync animation
    float outputLevel() const { return output_level_; }
    int lastMicCh0Peak() const { return mic_ch0_peak_; }
    int lastMicCh1Peak() const { return mic_ch1_peak_; }
    float lastMicRms() const { return mic_rms_; }

private:
    AudioHal() = default;

    esp_err_t setupI2s(int sample_rate);
    void teardownI2s();

    void* tx_chan_      = nullptr;  // i2s_chan_handle_t
    void* rx_chan_      = nullptr;  // i2s_chan_handle_t
    void* i2s_data_if_  = nullptr;  // const audio_codec_data_if_t*
    void* out_ctrl_if_  = nullptr;
    void* in_ctrl_if_   = nullptr;
    void* out_codec_if_ = nullptr;
    void* in_codec_if_  = nullptr;
    void* out_dev_      = nullptr;  // esp_codec_dev_handle_t
    void* in_dev_       = nullptr;  // esp_codec_dev_handle_t

    int current_rate_    = 0;
    bool mic_open_       = false;
    bool spk_open_       = false;
    int volume_                  = 80;
    volatile float output_level_ = 0.0f;
    volatile int mic_ch0_peak_   = 0;
    volatile int mic_ch1_peak_   = 0;
    volatile float mic_rms_      = 0.0f;
};
