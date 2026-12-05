#include "audio_hal.h"
#include "board_hal.h"
#include "config_loader.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>
#include "driver/i2s_std.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"

static const char* TAG = "AudioHal";

namespace {
// Lock-protected 16kHz mono AEC speaker-reference ring buffer (~0.5s capacity)
constexpr size_t kAecRefCap = 8192;
int16_t g_aec_ref_ring[kAecRefCap];
size_t g_aec_ref_r      = 0;
size_t g_aec_ref_w      = 0;
size_t g_aec_ref_cnt    = 0;
double g_aec_ds_phase   = 0.0;
int16_t g_aec_ds_prev   = 0;
bool g_aec_ds_has_prev  = false;
portMUX_TYPE g_aec_mux  = portMUX_INITIALIZER_UNLOCKED;

void aecRefPushMono(const int16_t* pcm, size_t frames, int src_rate, int channels) {
    if (!pcm || frames == 0 || src_rate <= 0) return;
    auto getMono = [&](size_t idx) -> int16_t {
        if (channels <= 1) return pcm[idx];
        int32_t s = static_cast<int32_t>(pcm[idx * 2]) + static_cast<int32_t>(pcm[idx * 2 + 1]);
        return static_cast<int16_t>(s / 2);
    };

    static int16_t ds_tmp[1024];
    size_t out_n = 0;
    if (src_rate == 16000) {
        out_n = std::min<size_t>(frames, 1024);
        for (size_t i = 0; i < out_n; ++i) ds_tmp[i] = getMono(i);
    } else {
        double step = static_cast<double>(src_rate) / 16000.0;
        while (g_aec_ds_phase < static_cast<double>(frames) && out_n < 1024) {
            int idx0    = static_cast<int>(std::floor(g_aec_ds_phase));
            double frac = g_aec_ds_phase - static_cast<double>(idx0);
            int16_t s0  = (idx0 < 0) ? (g_aec_ds_has_prev ? g_aec_ds_prev : getMono(0))
                                     : getMono(static_cast<size_t>(idx0));
            int16_t s1  = (idx0 + 1 < static_cast<int>(frames)) ? getMono(static_cast<size_t>(idx0 + 1)) : s0;
            ds_tmp[out_n++] = static_cast<int16_t>(s0 + (s1 - s0) * frac);
            g_aec_ds_phase += step;
        }
        g_aec_ds_prev     = getMono(frames - 1);
        g_aec_ds_has_prev = true;
        g_aec_ds_phase -= static_cast<double>(frames);
    }

    if (out_n == 0) return;
    portENTER_CRITICAL(&g_aec_mux);
    for (size_t i = 0; i < out_n; ++i) {
        if (g_aec_ref_cnt == kAecRefCap) {
            g_aec_ref_r = (g_aec_ref_r + 1) % kAecRefCap;
            g_aec_ref_cnt--;
        }
        g_aec_ref_ring[g_aec_ref_w] = ds_tmp[i];
        g_aec_ref_w                 = (g_aec_ref_w + 1) % kAecRefCap;
        g_aec_ref_cnt++;
    }
    // Keep generous headroom (<= 256ms = 4096 samples) so initial TX DMA prefill never drops ref samples
    while (g_aec_ref_cnt > 4096) {
        g_aec_ref_r = (g_aec_ref_r + 1) % kAecRefCap;
        g_aec_ref_cnt--;
    }
    portEXIT_CRITICAL(&g_aec_mux);
}
}  // namespace

AudioHal& AudioHal::instance() {
    static AudioHal inst;
    return inst;
}

esp_err_t AudioHal::init(i2c_master_bus_handle_t i2c_bus) {
    volume_ = CAR_SPEAKER_VOLUME;
    BoardHal::instance().resetAudioAmp();

    ESP_ERROR_CHECK(setupI2s(16000));

    // Output codec: AW88298 speaker amp
    audio_codec_i2c_cfg_t out_i2c_cfg = {};
    out_i2c_cfg.port                  = static_cast<uint8_t>(k151_pins::kI2cPortInternal);
    out_i2c_cfg.addr                  = AW88298_CODEC_DEFAULT_ADDR;
    out_i2c_cfg.bus_handle            = i2c_bus;
    const audio_codec_ctrl_if_t* out_ctrl = audio_codec_new_i2c_ctrl(&out_i2c_cfg);
    out_ctrl_if_ = const_cast<audio_codec_ctrl_if_t*>(out_ctrl);

    const audio_codec_gpio_if_t* gpio_if = audio_codec_new_gpio();
    aw88298_codec_cfg_t aw_cfg           = {};
    aw_cfg.ctrl_if                       = out_ctrl;
    aw_cfg.gpio_if                       = gpio_if;
    aw_cfg.reset_pin                     = -1;
    const audio_codec_if_t* out_codec    = aw88298_codec_new(&aw_cfg);
    out_codec_if_ = const_cast<audio_codec_if_t*>(out_codec);

    esp_codec_dev_cfg_t out_dev_cfg = {};
    out_dev_cfg.dev_type            = ESP_CODEC_DEV_TYPE_OUT;
    out_dev_cfg.codec_if            = out_codec;
    out_dev_cfg.data_if             = static_cast<const audio_codec_data_if_t*>(i2s_data_if_);
    out_dev_                        = esp_codec_dev_new(&out_dev_cfg);

    // Input codec: ES7210 microphone ADC (MIC1 + MIC2 on CoreS3 / K151)
    audio_codec_i2c_cfg_t in_i2c_cfg = {};
    in_i2c_cfg.port                  = static_cast<uint8_t>(k151_pins::kI2cPortInternal);
    in_i2c_cfg.addr                  = ES7210_CODEC_DEFAULT_ADDR;
    in_i2c_cfg.bus_handle            = i2c_bus;
    const audio_codec_ctrl_if_t* in_ctrl = audio_codec_new_i2c_ctrl(&in_i2c_cfg);
    in_ctrl_if_ = const_cast<audio_codec_ctrl_if_t*>(in_ctrl);

    es7210_codec_cfg_t es_cfg = {};
    es_cfg.ctrl_if            = in_ctrl;
    es_cfg.mic_selected       = ES7210_SEL_MIC1 | ES7210_SEL_MIC2;
    const audio_codec_if_t* in_codec = es7210_codec_new(&es_cfg);
    in_codec_if_ = const_cast<audio_codec_if_t*>(in_codec);

    esp_codec_dev_cfg_t in_dev_cfg = {};
    in_dev_cfg.dev_type            = ESP_CODEC_DEV_TYPE_IN;
    in_dev_cfg.codec_if            = in_codec;
    in_dev_cfg.data_if             = static_cast<const audio_codec_data_if_t*>(i2s_data_if_);
    in_dev_                        = esp_codec_dev_new(&in_dev_cfg);

    if (!out_dev_ || !in_dev_) {
        ESP_LOGE(TAG, "Failed to create audio codec devices (out=%p in=%p)", out_dev_, in_dev_);
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "CoreS3/K151 Audio HAL initialized (ES7210 mic + AW88298 speaker)");
    return ESP_OK;
}

esp_err_t AudioHal::setupI2s(int sample_rate) {
    if (tx_chan_ && rx_chan_ && current_rate_ == sample_rate) {
        return ESP_OK;
    }

    if (tx_chan_ && rx_chan_) {
        // Reconfigure clock on existing I2S channels cleanly
        auto tx = static_cast<i2s_chan_handle_t>(tx_chan_);
        auto rx = static_cast<i2s_chan_handle_t>(rx_chan_);
        i2s_channel_disable(tx);
        i2s_channel_disable(rx);

        i2s_std_clk_config_t clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(static_cast<uint32_t>(sample_rate));
        clk_cfg.mclk_multiple        = I2S_MCLK_MULTIPLE_256;
        ESP_ERROR_CHECK(i2s_channel_reconfig_std_clock(tx, &clk_cfg));
        ESP_ERROR_CHECK(i2s_channel_reconfig_std_clock(rx, &clk_cfg));
        ESP_ERROR_CHECK(i2s_channel_enable(tx));
        ESP_ERROR_CHECK(i2s_channel_enable(rx));
        current_rate_ = sample_rate;
        ESP_LOGI(TAG, "I2S clock reconfigured to %d Hz", sample_rate);
        return ESP_OK;
    }

    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.auto_clear        = true;
    chan_cfg.dma_desc_num      = 6;
    chan_cfg.dma_frame_num     = 240;

    i2s_chan_handle_t tx = nullptr;
    i2s_chan_handle_t rx = nullptr;
    ESP_ERROR_CHECK(i2s_new_channel(&chan_cfg, &tx, &rx));

    i2s_std_config_t std_cfg = {};
    std_cfg.clk_cfg          = I2S_STD_CLK_DEFAULT_CONFIG(static_cast<uint32_t>(sample_rate));
    std_cfg.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
    std_cfg.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
    std_cfg.gpio_cfg.mclk = static_cast<gpio_num_t>(k151_pins::kI2sMclk);
    std_cfg.gpio_cfg.bclk = static_cast<gpio_num_t>(k151_pins::kI2sBclk);
    std_cfg.gpio_cfg.ws   = static_cast<gpio_num_t>(k151_pins::kI2sWs);
    std_cfg.gpio_cfg.dout = static_cast<gpio_num_t>(k151_pins::kI2sDout);
    std_cfg.gpio_cfg.din  = static_cast<gpio_num_t>(k151_pins::kI2sDin);

    ESP_ERROR_CHECK(i2s_channel_init_std_mode(tx, &std_cfg));
    ESP_ERROR_CHECK(i2s_channel_init_std_mode(rx, &std_cfg));
    ESP_ERROR_CHECK(i2s_channel_enable(tx));
    ESP_ERROR_CHECK(i2s_channel_enable(rx));

    tx_chan_      = tx;
    rx_chan_      = rx;
    current_rate_ = sample_rate;

    audio_codec_i2s_cfg_t i2s_cfg = {};
    i2s_cfg.port                  = I2S_NUM_0;
    i2s_cfg.rx_handle             = rx;
    i2s_cfg.tx_handle             = tx;
    i2s_data_if_ = const_cast<audio_codec_data_if_t*>(audio_codec_new_i2s_data(&i2s_cfg));
    return ESP_OK;
}

esp_err_t AudioHal::startMic(int sample_rate) {
    if (spk_open_) stopSpeaker();
    if (mic_open_ && current_rate_ == sample_rate) return ESP_OK;
    if (mic_open_) stopMic();

    ESP_ERROR_CHECK(setupI2s(sample_rate));

    esp_codec_dev_sample_info_t fs = {};
    fs.bits_per_sample             = 16;
    fs.channel                     = 2;
    fs.sample_rate                 = static_cast<uint32_t>(sample_rate);
    auto dev                       = static_cast<esp_codec_dev_handle_t>(in_dev_);
    esp_err_t err                  = esp_codec_dev_open(dev, &fs);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ES7210 open failed: %s", esp_err_to_name(err));
        return err;
    }
    esp_codec_dev_set_in_gain(dev, 36.0f);
    mic_open_ = true;
    ESP_LOGI(TAG, "Mic started (%d Hz, gain=36.0dB)", sample_rate);
    return ESP_OK;
}

void AudioHal::stopMic() {
    if (!mic_open_) return;
    esp_codec_dev_close(static_cast<esp_codec_dev_handle_t>(in_dev_));
    mic_open_ = false;
}

int AudioHal::readMicMono(int16_t* out_samples, size_t max_samples) {
    if (!mic_open_ || !out_samples || max_samples == 0) return 0;

    // Read stereo (MIC1 + MIC2); track each channel peak separately and output primary mic (MIC1)
    static int16_t stereo_buf[1024];  // 512 stereo frames max per chunk
    size_t frames_left = max_samples;
    size_t written     = 0;
    auto dev           = static_cast<esp_codec_dev_handle_t>(in_dev_);
    int p0 = 0, p1 = 0;
    double sum_sq = 0.0;

    while (frames_left > 0) {
        size_t chunk_frames = std::min<size_t>(frames_left, 512);
        int ret = esp_codec_dev_read(dev, stereo_buf, static_cast<int>(chunk_frames * 2 * sizeof(int16_t)));
        if (ret != ESP_CODEC_DEV_OK) {
            break;
        }
        for (size_t i = 0; i < chunk_frames; ++i) {
            int16_t c0 = stereo_buf[i * 2];
            int16_t c1 = stereo_buf[i * 2 + 1];
            int a0     = c0 < 0 ? -c0 : c0;
            int a1     = c1 < 0 ? -c1 : c1;
            if (a0 > p0) p0 = a0;
            if (a1 > p1) p1 = a1;
            // Use louder active channel to avoid any inter-mic phase cancellation
            int16_t s               = (p1 > p0 * 4 && p0 < 50) ? c1 : c0;
            out_samples[written + i] = s;
            double v                = static_cast<double>(s) / 32768.0;
            sum_sq += v * v;
        }
        written += chunk_frames;
        frames_left -= chunk_frames;
    }
    mic_ch0_peak_ = p0;
    mic_ch1_peak_ = p1;
    if (written > 0) {
        mic_rms_ = static_cast<float>(std::sqrt(sum_sq / static_cast<double>(written)));
    }
    return static_cast<int>(written);
}

esp_err_t AudioHal::startSpeaker(int sample_rate, int channels) {
    (void)channels;
    if (mic_open_) stopMic();
    if (spk_open_ && current_rate_ == sample_rate) return ESP_OK;
    if (spk_open_) stopSpeaker();

    ESP_ERROR_CHECK(setupI2s(sample_rate));

    esp_codec_dev_sample_info_t fs = {};
    fs.bits_per_sample             = 16;
    fs.channel                     = 2;
    fs.sample_rate                 = static_cast<uint32_t>(sample_rate);
    auto dev                       = static_cast<esp_codec_dev_handle_t>(out_dev_);
    esp_err_t err                  = esp_codec_dev_open(dev, &fs);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "AW88298 open failed: %s", esp_err_to_name(err));
        return err;
    }
    esp_codec_dev_set_out_vol(dev, volume_);
    esp_codec_dev_set_out_mute(dev, false);
    spk_open_     = true;
    output_level_ = 0.0f;
    ESP_LOGI(TAG, "Speaker started (%d Hz, vol=%d)", sample_rate, volume_);
    return ESP_OK;
}

void AudioHal::stopSpeaker() {
    if (!spk_open_) return;
    auto dev = static_cast<esp_codec_dev_handle_t>(out_dev_);
    esp_codec_dev_set_out_mute(dev, true);
    esp_codec_dev_close(dev);
    spk_open_     = false;
    output_level_ = 0.0f;
}

esp_err_t AudioHal::startFullDuplex(int sample_rate, float mic_gain_db) {
    if (spk_open_) stopSpeaker();
    if (mic_open_ && current_rate_ != sample_rate) stopMic();

    ESP_ERROR_CHECK(setupI2s(sample_rate));

    esp_codec_dev_sample_info_t fs = {};
    fs.bits_per_sample             = 16;
    fs.channel                     = 2;
    fs.sample_rate                 = static_cast<uint32_t>(sample_rate);

    auto in_dev = static_cast<esp_codec_dev_handle_t>(in_dev_);
    if (!mic_open_) {
        esp_err_t err = esp_codec_dev_open(in_dev, &fs);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Full-duplex ES7210 open failed: %s", esp_err_to_name(err));
            return err;
        }
        mic_open_ = true;
    }
    esp_codec_dev_set_in_gain(in_dev, mic_gain_db);

    auto out_dev  = static_cast<esp_codec_dev_handle_t>(out_dev_);
    esp_err_t err = esp_codec_dev_open(out_dev, &fs);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Full-duplex AW88298 open failed: %s", esp_err_to_name(err));
        return err;
    }
    esp_codec_dev_set_out_vol(out_dev, volume_);
    esp_codec_dev_set_out_mute(out_dev, false);
    spk_open_     = true;
    output_level_ = 0.0f;
    clearAecRef();
    ESP_LOGI(TAG, "Full-duplex audio started (%d Hz, mic=%.1fdB, spk_vol=%d)", sample_rate, mic_gain_db, volume_);
    return ESP_OK;
}

void AudioHal::clearAecRef() {
    portENTER_CRITICAL(&g_aec_mux);
    g_aec_ref_r       = 0;
    g_aec_ref_w       = 0;
    g_aec_ref_cnt     = 0;
    g_aec_ds_phase    = 0.0;
    g_aec_ds_prev     = 0;
    g_aec_ds_has_prev = false;
    portEXIT_CRITICAL(&g_aec_mux);
}

size_t AudioHal::popAecRef16k(int16_t* dst, size_t count) {
    if (!dst || count == 0) return 0;
    size_t got = 0;
    portENTER_CRITICAL(&g_aec_mux);
    while (got < count && g_aec_ref_cnt > 0) {
        dst[got++]  = g_aec_ref_ring[g_aec_ref_r];
        g_aec_ref_r = (g_aec_ref_r + 1) % kAecRefCap;
        g_aec_ref_cnt--;
    }
    portEXIT_CRITICAL(&g_aec_mux);
    if (got < count) {
        std::memset(dst + got, 0, (count - got) * sizeof(int16_t));
    }
    return got;
}

void AudioHal::stopFullDuplex() {
    stopSpeaker();
    if (mic_open_) {
        stopMic();
    }
    clearAecRef();
}

esp_err_t AudioHal::writeSpeakerPcm(const int16_t* samples, size_t sample_count, int channels) {
    if (!spk_open_ || !samples || sample_count == 0) return ESP_ERR_INVALID_STATE;
    auto dev = static_cast<esp_codec_dev_handle_t>(out_dev_);

    // Compute quick RMS for mouth animation
    double sum_sq = 0.0;
    for (size_t i = 0; i < sample_count; i += 4) {
        double v = static_cast<double>(samples[i]) / 32768.0;
        sum_sq += v * v;
    }
    size_t cnt    = std::max<size_t>(1, sample_count / 4);
    float rms     = static_cast<float>(std::sqrt(sum_sq / static_cast<double>(cnt)));
    output_level_ = std::min(1.0f, rms * 3.5f);

    if (channels == 2) {
        if (isFullDuplex()) {
            size_t frames = sample_count / 2;
            aecRefPushMono(samples, frames, current_rate_, 2);
        }
        int ret = esp_codec_dev_write(dev, const_cast<int16_t*>(samples),
                                      static_cast<int>(sample_count * sizeof(int16_t)));
        return ret == ESP_CODEC_DEV_OK ? ESP_OK : ESP_FAIL;
    }

    // Mono -> stereo interleaved for I2S Philips stereo slot
    // Push reference per-chunk right before I2S TX write so AEC reference streams smoothly (~21ms granularity)
    static int16_t stereo_out[1024];
    size_t idx = 0;
    while (idx < sample_count) {
        size_t chunk = std::min<size_t>(sample_count - idx, 512);
        if (isFullDuplex()) {
            aecRefPushMono(samples + idx, chunk, current_rate_, 1);
        }
        for (size_t i = 0; i < chunk; ++i) {
            int16_t s           = samples[idx + i];
            stereo_out[i * 2]     = s;
            stereo_out[i * 2 + 1] = s;
        }
        int ret = esp_codec_dev_write(dev, stereo_out, static_cast<int>(chunk * 2 * sizeof(int16_t)));
        if (ret != ESP_CODEC_DEV_OK) return ESP_FAIL;
        idx += chunk;
    }
    return ESP_OK;
}

void AudioHal::setVolume(int volume_0_100) {
    volume_ = std::clamp(volume_0_100, 0, 100);
    if (spk_open_ && out_dev_) {
        esp_codec_dev_set_out_vol(static_cast<esp_codec_dev_handle_t>(out_dev_), volume_);
    }
}
