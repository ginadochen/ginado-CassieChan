#pragma once

#include <cstdint>
#include "driver/i2c_master.h"
#include "esp_err.h"
#include "esp_lcd_panel_ops.h"

enum class HeadTouchEvent {
    None = 0,
    Press,
    Release,
    SwipeForward,
    SwipeBackward,
};

class BoardHal {
public:
    static BoardHal& instance();

    esp_err_t init();

    i2c_master_bus_handle_t internalI2cBus() const { return i2c_bus_; }
    void lockI2c();
    void unlockI2c();
    esp_lcd_panel_handle_t lcdPanel() const { return lcd_panel_; }

    void setBacklight(uint8_t percent);
    int getBatteryPercent();

    void resetAudioAmp();
    void setServoPower(bool enabled);

    // 12 onboard RGB LEDs (0-5 left, 6-11 right) via PY32IOExpander
    void setRgbAll(uint8_t r, uint8_t g, uint8_t b);
    void setRgbSide(bool left, uint8_t r, uint8_t g, uint8_t b);
    void setRgbPixel(uint8_t index, uint8_t r, uint8_t g, uint8_t b);
    void refreshRgb();

    // Top Si12T head capacitive touch polling
    HeadTouchEvent pollHeadTouch();

    // Draw RGB565 (big-endian) bitmap to LCD (async SPI DMA) & wait for DMA completion
    esp_err_t drawBitmap(int x1, int y1, int x2, int y2, const void* color_data);
    void      waitDisplayDone();

private:
    BoardHal() = default;

    esp_err_t initI2c();
    esp_err_t initAxp2101();
    esp_err_t initAw9523();
    esp_err_t initFt6336();
    esp_err_t initDisplay();
    esp_err_t initPy32();
    esp_err_t initSi12t();

    esp_err_t writeReg8(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t val);
    esp_err_t readRegs(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t* buf, size_t len);

    i2c_master_bus_handle_t i2c_bus_ = nullptr;
    i2c_master_dev_handle_t axp2101_ = nullptr;
    i2c_master_dev_handle_t aw9523_  = nullptr;
    i2c_master_dev_handle_t ft6336_  = nullptr;
    esp_lcd_panel_io_handle_t lcd_io_ = nullptr;
    esp_lcd_panel_handle_t lcd_panel_ = nullptr;

    void* py32_           = nullptr;  // m5::PY32IOExpander_Class*
    void* si12t_          = nullptr;  // si12t_handle_t
    void* i2c_mutex_      = nullptr;
    void* lcd_trans_done_ = nullptr;  // SemaphoreHandle_t signaled by SPI DMA completion ISR
    bool  lcd_dma_busy_   = false;

    // Head touch gesture recognizer state
    int touch_state_      = 0;  // 0=IDLE, 1=TOUCHED, 2=SWIPING
    int16_t touch_init_x_ = 0;
};
