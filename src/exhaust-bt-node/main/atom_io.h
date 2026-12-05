#pragma once

#include <cstdint>
#include "esp_err.h"

// M5Stack ATOM Lite (C008 / ESP32-PICO-D4) onboard button (GPIO39) & SK6812 RGB LED (GPIO27)

enum class AtomBtnEvent {
    None = 0,
    ShortPress,   // Cycle exhaust sound profile (V12 / 458 V8 / AMG V8 / Turbo Pop&Bang)
    DoublePress,  // Toggle standalone rev-sweep test
    LongPress,    // Clear BT pairing & enter discoverable mode
};

class AtomIo {
public:
    static AtomIo& instance();

    esp_err_t init();
    void setLed(uint8_t r, uint8_t g, uint8_t b);
    AtomBtnEvent pollButton();

private:
    AtomIo() = default;

    void* rmt_chan_   = nullptr;
    void* rmt_enc_    = nullptr;
    bool  pressed_    = false;
    bool  long_fired_ = false;
    int64_t down_ms_  = 0;
    int64_t last_click_ms_ = 0;
    int   click_cnt_  = 0;
};
