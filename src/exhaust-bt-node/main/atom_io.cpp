#include "atom_io.h"

#include "driver/gpio.h"
#include "driver/rmt_tx.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char* TAG = "AtomIo";

namespace {
constexpr gpio_num_t kAtomBtnPin = GPIO_NUM_39;  // Active LOW
constexpr gpio_num_t kAtomLedPin = GPIO_NUM_27;  // Single SK6812 GRB LED
}  // namespace

AtomIo& AtomIo::instance() {
    static AtomIo inst;
    return inst;
}

esp_err_t AtomIo::init() {
    // 1. Configure front physical button (GPIO39 is input-only with board pull-up)
    gpio_config_t io = {};
    io.pin_bit_mask  = (1ULL << kAtomBtnPin);
    io.mode          = GPIO_MODE_INPUT;
    io.pull_up_en    = GPIO_PULLUP_DISABLE;
    io.pull_down_en  = GPIO_PULLDOWN_DISABLE;
    ESP_ERROR_CHECK(gpio_config(&io));

    // 2. Configure RMT TX channel for SK6812 RGB LED on GPIO27 (10 MHz resolution = 100ns ticks)
    rmt_tx_channel_config_t tx_cfg = {};
    tx_cfg.gpio_num                = kAtomLedPin;
    tx_cfg.clk_src                 = RMT_CLK_SRC_DEFAULT;
    tx_cfg.resolution_hz           = 10000000;
    tx_cfg.mem_block_symbols       = 64;
    tx_cfg.trans_queue_depth       = 4;

    rmt_channel_handle_t chan = nullptr;
    if (rmt_new_tx_channel(&tx_cfg, &chan) == ESP_OK) {
        rmt_bytes_encoder_config_t enc_cfg = {};
        // SK6812 / WS2812B timing at 10 MHz (1 tick = 0.1 us):
        //   0 bit: 0.3us high (3), 0.9us low (9)
        //   1 bit: 0.6us high (6), 0.6us low (6)
        enc_cfg.bit0.level0    = 1;
        enc_cfg.bit0.duration0 = 3;
        enc_cfg.bit0.level1    = 0;
        enc_cfg.bit0.duration1 = 9;
        enc_cfg.bit1.level0    = 1;
        enc_cfg.bit1.duration0 = 6;
        enc_cfg.bit1.level1    = 0;
        enc_cfg.bit1.duration1 = 6;
        enc_cfg.flags.msb_first = 1;

        rmt_encoder_handle_t enc = nullptr;
        if (rmt_new_bytes_encoder(&enc_cfg, &enc) == ESP_OK) {
            rmt_enable(chan);
            rmt_chan_ = chan;
            rmt_enc_  = enc;
        }
    }

    setLed(0, 0, 32);
    ESP_LOGI(TAG, "M5Stack ATOM Lite IO ready (BTN=GPIO39, SK6812=GPIO27)");
    return ESP_OK;
}

void AtomIo::setLed(uint8_t r, uint8_t g, uint8_t b) {
    if (!rmt_chan_ || !rmt_enc_) return;
    // Scale down to 25% so LED is pleasant inside the car cabin
    uint8_t grb[3] = {static_cast<uint8_t>(g >> 2), static_cast<uint8_t>(r >> 2), static_cast<uint8_t>(b >> 2)};
    rmt_transmit_config_t tcfg = {};
    tcfg.loop_count            = 0;
    rmt_transmit(static_cast<rmt_channel_handle_t>(rmt_chan_), static_cast<rmt_encoder_handle_t>(rmt_enc_), grb,
                 sizeof(grb), &tcfg);
}

AtomBtnEvent AtomIo::pollButton() {
    int64_t now_ms = esp_timer_get_time() / 1000;
    bool    down   = (gpio_get_level(kAtomBtnPin) == 0);

    if (down && !pressed_) {
        pressed_    = true;
        long_fired_ = false;
        down_ms_    = now_ms;
    } else if (down && pressed_) {
        if (!long_fired_ && (now_ms - down_ms_) >= 3000) {
            long_fired_ = true;
            click_cnt_  = 0;
            return AtomBtnEvent::LongPress;
        }
    } else if (!down && pressed_) {
        pressed_ = false;
        if (!long_fired_ && (now_ms - down_ms_) >= 35) {
            click_cnt_++;
            last_click_ms_ = now_ms;
            if (click_cnt_ >= 2) {
                click_cnt_ = 0;
                return AtomBtnEvent::DoublePress;
            }
        }
    }

    if (click_cnt_ == 1 && (now_ms - last_click_ms_) > 320) {
        click_cnt_ = 0;
        return AtomBtnEvent::ShortPress;
    }
    return AtomBtnEvent::None;
}
