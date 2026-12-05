#include "board_hal.h"
#include "config_loader.h"
#include "drivers/py32/PY32IOExpander_Class.hpp"
#include "drivers/si12t/Si12T.h"

#include <cstring>
#include "driver/spi_master.h"
#include "esp_lcd_ili9341.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char* TAG = "BoardHal";

namespace {

struct LcdInitCmd {
    uint8_t cmd;
    uint8_t data[15];
    uint8_t len;
    uint16_t delay_ms;
};

// Exact ILI9342E init sequence from M5Stack StackChan official firmware
constexpr LcdInitCmd kIli9342eInit[] = {
    {0xDD, {0x01}, 1, 0},
    {0x3A, {0x55}, 1, 0},
    {0x21, {}, 0, 0},
    {0x36, {0x08}, 1, 0},
    {0xD5, {0x00}, 1, 0},
    {0xB1, {0x22}, 1, 0},
    {0xC8, {0x38}, 1, 0},
    {0xCB, {0x1C}, 1, 0},
    {0xC9, {0x1A}, 1, 0},
    {0xCA, {0x1A}, 1, 0},
    {0xB7, {0x5A, 0x41, 0x11, 0x19}, 4, 0},
    {0xE4, {0x04, 0x08, 0x11, 0x06, 0x12, 0x07, 0x3A, 0x76, 0x47, 0x07, 0x0F, 0x0A, 0x11, 0x19, 0x05}, 15, 0},
    {0xE5, {0x02, 0x03, 0x07, 0x06, 0x12, 0x07, 0x36, 0x5F, 0x48, 0x06, 0x10, 0x0C, 0x16, 0x14, 0x09}, 15, 0},
    {0x11, {}, 0, 120},
    {0x29, {}, 0, 120},
};

esp_err_t applyIli9342eInit(esp_lcd_panel_io_handle_t io) {
    for (const auto& c : kIli9342eInit) {
        const void* ptr = c.len ? c.data : nullptr;
        esp_err_t err   = esp_lcd_panel_io_tx_param(io, c.cmd, ptr, c.len);
        if (err != ESP_OK) return err;
        if (c.delay_ms) vTaskDelay(pdMS_TO_TICKS(c.delay_ms));
    }
    return ESP_OK;
}

bool IRAM_ATTR onLcdColorTransDone(esp_lcd_panel_io_handle_t, esp_lcd_panel_io_event_data_t*, void* user_ctx) {
    auto sem         = static_cast<SemaphoreHandle_t>(user_ctx);
    BaseType_t woken = pdFALSE;
    if (sem) {
        xSemaphoreGiveFromISR(sem, &woken);
    }
    return woken == pdTRUE;
}

}  // namespace

BoardHal& BoardHal::instance() {
    static BoardHal inst;
    return inst;
}

void BoardHal::lockI2c() {
    if (i2c_mutex_) {
        xSemaphoreTakeRecursive(static_cast<SemaphoreHandle_t>(i2c_mutex_), portMAX_DELAY);
    }
}

void BoardHal::unlockI2c() {
    if (i2c_mutex_) {
        xSemaphoreGiveRecursive(static_cast<SemaphoreHandle_t>(i2c_mutex_));
    }
}

esp_err_t BoardHal::writeReg8(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t val) {
    uint8_t buf[2] = {reg, val};
    return i2c_master_transmit(dev, buf, sizeof(buf), 100);
}

esp_err_t BoardHal::readRegs(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t* buf, size_t len) {
    return i2c_master_transmit_receive(dev, &reg, 1, buf, len, 100);
}

esp_err_t BoardHal::init() {
    i2c_mutex_ = xSemaphoreCreateRecursiveMutex();

    ESP_ERROR_CHECK(initI2c());
    ESP_ERROR_CHECK(initAxp2101());
    ESP_ERROR_CHECK(initAw9523());
    initFt6336();
    ESP_ERROR_CHECK(initDisplay());
    setBacklight(85);
    initPy32();
    initSi12t();

    ESP_LOGI(TAG, "StackChan K151 Board HAL ready (battery=%d%%)", getBatteryPercent());
    return ESP_OK;
}

esp_err_t BoardHal::initI2c() {
    i2c_master_bus_config_t cfg = {};
    cfg.i2c_port                = static_cast<i2c_port_t>(k151_pins::kI2cPortInternal);
    cfg.sda_io_num              = static_cast<gpio_num_t>(k151_pins::kI2cSdaInternal);
    cfg.scl_io_num              = static_cast<gpio_num_t>(k151_pins::kI2cSclInternal);
    cfg.clk_source              = I2C_CLK_SRC_DEFAULT;
    cfg.glitch_ignore_cnt       = 7;
    cfg.flags.enable_internal_pullup = 1;
    return i2c_new_master_bus(&cfg, &i2c_bus_);
}

esp_err_t BoardHal::initAxp2101() {
    i2c_device_config_t dev_cfg = {};
    dev_cfg.dev_addr_length     = I2C_ADDR_BIT_LEN_7;
    dev_cfg.device_address      = 0x34;
    dev_cfg.scl_speed_hz        = 400000;
    ESP_ERROR_CHECK(i2c_master_bus_add_device(i2c_bus_, &dev_cfg, &axp2101_));

    // Exact CoreS3 / StackChan PMIC power rail bring-up
    uint8_t r90 = 0;
    readRegs(axp2101_, 0x90, &r90, 1);
    writeReg8(axp2101_, 0x90, r90 | 0b10110100);
    writeReg8(axp2101_, 0x97, 0b11110 - 2);
    writeReg8(axp2101_, 0x69, 0b00110101);
    writeReg8(axp2101_, 0x30, 0b111111);
    writeReg8(axp2101_, 0x90, 0xBF);
    writeReg8(axp2101_, 0x94, 33 - 5);
    writeReg8(axp2101_, 0x95, 33 - 5);
    writeReg8(axp2101_, 0x27, 0x00);

    // Set charge current to 700mA (enum value 10)
    uint8_t icc = 0;
    if (readRegs(axp2101_, 0x62, &icc, 1) == ESP_OK) {
        writeReg8(axp2101_, 0x62, (icc & 0xE0) | 10);
    }
    setBacklight(0);
    ESP_LOGI(TAG, "AXP2101 PMIC initialized");
    return ESP_OK;
}

void BoardHal::setBacklight(uint8_t percent) {
    if (!axp2101_) return;
    xSemaphoreTakeRecursive(static_cast<SemaphoreHandle_t>(i2c_mutex_), portMAX_DELAY);
    uint8_t val = 0;
    if (percent == 0) {
        if (readRegs(axp2101_, 0x90, &val, 1) == ESP_OK) {
            writeReg8(axp2101_, 0x90, val & 0x7F);
        }
    } else {
        if (percent > 100) percent = 100;
        uint8_t reg_val = static_cast<uint8_t>(20 + (static_cast<uint16_t>(percent) * 8 / 100));
        writeReg8(axp2101_, 0x99, reg_val);
        if (readRegs(axp2101_, 0x90, &val, 1) == ESP_OK && !(val & 0x80)) {
            writeReg8(axp2101_, 0x90, val | 0x80);
        }
    }
    xSemaphoreGiveRecursive(static_cast<SemaphoreHandle_t>(i2c_mutex_));
}

int BoardHal::getBatteryPercent() {
    if (!axp2101_) return -1;
    xSemaphoreTakeRecursive(static_cast<SemaphoreHandle_t>(i2c_mutex_), portMAX_DELAY);
    uint8_t pct = 0;
    esp_err_t err = readRegs(axp2101_, 0xA4, &pct, 1);
    xSemaphoreGiveRecursive(static_cast<SemaphoreHandle_t>(i2c_mutex_));
    if (err != ESP_OK || pct > 100) return -1;
    return pct;
}

esp_err_t BoardHal::initAw9523() {
    i2c_device_config_t dev_cfg = {};
    dev_cfg.dev_addr_length     = I2C_ADDR_BIT_LEN_7;
    dev_cfg.device_address      = 0x58;
    dev_cfg.scl_speed_hz        = 400000;
    ESP_ERROR_CHECK(i2c_master_bus_add_device(i2c_bus_, &dev_cfg, &aw9523_));

    writeReg8(aw9523_, 0x02, 0b00000111);  // P0 (enables AW88298 & peripherals)
    writeReg8(aw9523_, 0x03, 0b10001111);  // P1
    writeReg8(aw9523_, 0x04, 0b00011000);  // CONFIG_P0
    writeReg8(aw9523_, 0x05, 0b00001100);  // CONFIG_P1
    writeReg8(aw9523_, 0x11, 0b00010000);  // GCR P0 push-pull
    writeReg8(aw9523_, 0x12, 0xFF);        // LEDMODE_P0
    writeReg8(aw9523_, 0x13, 0xFF);        // LEDMODE_P1
    vTaskDelay(pdMS_TO_TICKS(50));
    ESP_LOGI(TAG, "AW9523 IO expander initialized");
    return ESP_OK;
}

void BoardHal::resetAudioAmp() {
    if (!aw9523_) return;
    xSemaphoreTakeRecursive(static_cast<SemaphoreHandle_t>(i2c_mutex_), portMAX_DELAY);
    writeReg8(aw9523_, 0x02, 0b00000011);
    vTaskDelay(pdMS_TO_TICKS(10));
    writeReg8(aw9523_, 0x02, 0b00000111);
    vTaskDelay(pdMS_TO_TICKS(50));
    xSemaphoreGiveRecursive(static_cast<SemaphoreHandle_t>(i2c_mutex_));
}

esp_err_t BoardHal::initFt6336() {
    i2c_device_config_t dev_cfg = {};
    dev_cfg.dev_addr_length     = I2C_ADDR_BIT_LEN_7;
    dev_cfg.device_address      = 0x38;
    dev_cfg.scl_speed_hz        = 400000;
    return i2c_master_bus_add_device(i2c_bus_, &dev_cfg, &ft6336_);
}

esp_err_t BoardHal::initDisplay() {
    spi_bus_config_t buscfg = {};
    buscfg.mosi_io_num      = k151_pins::kLcdMosi;
    buscfg.miso_io_num      = -1;
    buscfg.sclk_io_num      = k151_pins::kLcdSclk;
    buscfg.quadwp_io_num    = -1;
    buscfg.quadhd_io_num    = -1;
    buscfg.max_transfer_sz  = k151_pins::kLcdW * 40 * sizeof(uint16_t);
    ESP_ERROR_CHECK(spi_bus_initialize(SPI3_HOST, &buscfg, SPI_DMA_CH_AUTO));

    lcd_trans_done_ = xSemaphoreCreateBinary();
    lcd_dma_busy_   = false;

    esp_lcd_panel_io_spi_config_t io_cfg = {};
    io_cfg.cs_gpio_num                   = k151_pins::kLcdCs;
    io_cfg.dc_gpio_num                   = k151_pins::kLcdDc;
    io_cfg.spi_mode                      = 2;
    io_cfg.pclk_hz                       = 40 * 1000 * 1000;
    io_cfg.trans_queue_depth             = 4;
    io_cfg.on_color_trans_done           = onLcdColorTransDone;
    io_cfg.user_ctx                      = lcd_trans_done_;
    io_cfg.lcd_cmd_bits                  = 8;
    io_cfg.lcd_param_bits                = 8;
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI3_HOST, &io_cfg, &lcd_io_));

    esp_lcd_panel_dev_config_t panel_cfg = {};
    panel_cfg.reset_gpio_num             = -1;
    panel_cfg.rgb_ele_order              = LCD_RGB_ELEMENT_ORDER_BGR;
    panel_cfg.bits_per_pixel             = 16;
    ESP_ERROR_CHECK(esp_lcd_new_panel_ili9341(lcd_io_, &panel_cfg, &lcd_panel_));

    esp_lcd_panel_reset(lcd_panel_);
    // Reset ILI9342 via AW9523 P1
    writeReg8(aw9523_, 0x03, 0b10000001);
    vTaskDelay(pdMS_TO_TICKS(20));
    writeReg8(aw9523_, 0x03, 0b10000011);
    vTaskDelay(pdMS_TO_TICKS(10));

    ESP_ERROR_CHECK(esp_lcd_panel_init(lcd_panel_));

    // Auto-detect ILI9342E via FT6336 firmware/vendor ID (same logic as official K151 firmware)
    bool is_ili9342e = false;
    if (ft6336_) {
        for (int i = 0; i < 5; ++i) {
            const uint8_t wm[2] = {0x00, 0x00};
            uint8_t info[6]     = {};
            if (i2c_master_transmit(ft6336_, wm, sizeof(wm), 100) == ESP_OK &&
                readRegs(ft6336_, 0xA3, info, sizeof(info)) == ESP_OK && info[0] != 0 && info[5] != 0) {
                is_ili9342e = (info[3] == 0x12 && info[5] == 0x11);
                ESP_LOGI(TAG, "FT6336 ID cipher=0x%02X firm=0x%02X vend=0x%02X -> %s", info[0], info[3], info[5],
                         is_ili9342e ? "ILI9342E" : "ILI9342C");
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    }
    if (is_ili9342e) {
        ESP_ERROR_CHECK(applyIli9342eInit(lcd_io_));
    }

    ESP_ERROR_CHECK(esp_lcd_panel_invert_color(lcd_panel_, true));
    ESP_ERROR_CHECK(esp_lcd_panel_swap_xy(lcd_panel_, false));
    ESP_ERROR_CHECK(esp_lcd_panel_mirror(lcd_panel_, false, false));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(lcd_panel_, true));
    ESP_LOGI(TAG, "Display 320x240 initialized");
    return ESP_OK;
}

esp_err_t BoardHal::drawBitmap(int x1, int y1, int x2, int y2, const void* color_data) {
    if (!lcd_panel_) return ESP_ERR_INVALID_STATE;
    if (lcd_trans_done_) {
        // Clear any stale completion token before queuing next color DMA transfer
        xSemaphoreTake(static_cast<SemaphoreHandle_t>(lcd_trans_done_), 0);
    }
    esp_err_t err = esp_lcd_panel_draw_bitmap(lcd_panel_, x1, y1, x2, y2, color_data);
    if (err == ESP_OK) {
        lcd_dma_busy_ = true;
    }
    return err;
}

void BoardHal::waitDisplayDone() {
    if (!lcd_dma_busy_ || !lcd_trans_done_) return;
    xSemaphoreTake(static_cast<SemaphoreHandle_t>(lcd_trans_done_), pdMS_TO_TICKS(100));
    lcd_dma_busy_ = false;
}

esp_err_t BoardHal::initPy32() {
    auto* ioe = new m5::PY32IOExpander_Class(i2c_bus_);
    bool ok   = false;
    for (int i = 0; i < 6; ++i) {
        vTaskDelay(pdMS_TO_TICKS(200));
        if (ioe->begin()) {
            ok = true;
            break;
        }
        ESP_LOGW(TAG, "PY32IOExpander retry %d...", i + 1);
    }
    if (!ok) {
        ESP_LOGE(TAG, "PY32IOExpander init timeout (servos & RGB unavailable)");
        delete ioe;
        return ESP_ERR_TIMEOUT;
    }

    py32_ = ioe;
    // Pin 0: Servo VM_EN
    ioe->setDirection(0, true);
    ioe->setPullMode(0, true);
    ioe->digitalWrite(0, true);
    vTaskDelay(pdMS_TO_TICKS(200));

    // Pin 13: 12 RGB LEDs (0-5 left, 6-11 right)
    ioe->setDirection(13, true);
    ioe->setPullMode(13, true);
    ioe->setDriveMode(13, false);
    ioe->setLedCount(12);
    vTaskDelay(pdMS_TO_TICKS(150));
    setRgbAll(0, 0, 0);
    ESP_LOGI(TAG, "PY32IOExpander ready (servo VM_EN=ON, 12 RGB LEDs)");
    return ESP_OK;
}

void BoardHal::setServoPower(bool enabled) {
    if (!py32_) return;
    xSemaphoreTakeRecursive(static_cast<SemaphoreHandle_t>(i2c_mutex_), portMAX_DELAY);
    static_cast<m5::PY32IOExpander_Class*>(py32_)->digitalWrite(0, enabled);
    xSemaphoreGiveRecursive(static_cast<SemaphoreHandle_t>(i2c_mutex_));
}

void BoardHal::setRgbAll(uint8_t r, uint8_t g, uint8_t b) {
    if (!py32_) return;
    // Scale RGB to ~22% max brightness to avoid USB 5V current spikes & windshield glare
    uint8_t sr = static_cast<uint8_t>((static_cast<uint16_t>(r) * 56) >> 8);
    uint8_t sg = static_cast<uint8_t>((static_cast<uint16_t>(g) * 56) >> 8);
    uint8_t sb = static_cast<uint8_t>((static_cast<uint16_t>(b) * 56) >> 8);
    xSemaphoreTakeRecursive(static_cast<SemaphoreHandle_t>(i2c_mutex_), portMAX_DELAY);
    auto* ioe = static_cast<m5::PY32IOExpander_Class*>(py32_);
    for (uint8_t i = 0; i < 12; ++i) {
        ioe->setLedColor(i, sr, sg, sb);
    }
    ioe->refreshLeds();
    xSemaphoreGiveRecursive(static_cast<SemaphoreHandle_t>(i2c_mutex_));
}

void BoardHal::setRgbSide(bool left, uint8_t r, uint8_t g, uint8_t b) {
    if (!py32_) return;
    uint8_t sr = static_cast<uint8_t>((static_cast<uint16_t>(r) * 56) >> 8);
    uint8_t sg = static_cast<uint8_t>((static_cast<uint16_t>(g) * 56) >> 8);
    uint8_t sb = static_cast<uint8_t>((static_cast<uint16_t>(b) * 56) >> 8);
    xSemaphoreTakeRecursive(static_cast<SemaphoreHandle_t>(i2c_mutex_), portMAX_DELAY);
    auto* ioe = static_cast<m5::PY32IOExpander_Class*>(py32_);
    uint8_t start = left ? 0 : 6;
    for (uint8_t i = start; i < start + 6; ++i) {
        ioe->setLedColor(i, sr, sg, sb);
    }
    xSemaphoreGiveRecursive(static_cast<SemaphoreHandle_t>(i2c_mutex_));
}

void BoardHal::setRgbPixel(uint8_t index, uint8_t r, uint8_t g, uint8_t b) {
    if (!py32_ || index >= 12) return;
    uint8_t sr = static_cast<uint8_t>((static_cast<uint16_t>(r) * 56) >> 8);
    uint8_t sg = static_cast<uint8_t>((static_cast<uint16_t>(g) * 56) >> 8);
    uint8_t sb = static_cast<uint8_t>((static_cast<uint16_t>(b) * 56) >> 8);
    xSemaphoreTakeRecursive(static_cast<SemaphoreHandle_t>(i2c_mutex_), portMAX_DELAY);
    static_cast<m5::PY32IOExpander_Class*>(py32_)->setLedColor(index, sr, sg, sb);
    xSemaphoreGiveRecursive(static_cast<SemaphoreHandle_t>(i2c_mutex_));
}

void BoardHal::refreshRgb() {
    if (!py32_) return;
    xSemaphoreTakeRecursive(static_cast<SemaphoreHandle_t>(i2c_mutex_), portMAX_DELAY);
    static_cast<m5::PY32IOExpander_Class*>(py32_)->refreshLeds();
    xSemaphoreGiveRecursive(static_cast<SemaphoreHandle_t>(i2c_mutex_));
}

esp_err_t BoardHal::initSi12t() {
    si12t_config_t cfg = {};
    cfg.i2c_bus        = i2c_bus_;
    cfg.dev_addr       = SI12T_GND_ADDRESS;
    si12t_handle_t h   = nullptr;
    esp_err_t err      = si12t_init(&cfg, &h);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Si12T init failed: %s", esp_err_to_name(err));
        return err;
    }
    err = si12t_setup(h, SI12T_TYPE_LOW, SI12T_SENSITIVITY_LEVEL_3);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Si12T setup failed: %s", esp_err_to_name(err));
    }
    si12t_ = h;
    ESP_LOGI(TAG, "Si12T head touch initialized (addr 0x%02X)", SI12T_GND_ADDRESS);
    return ESP_OK;
}

HeadTouchEvent BoardHal::pollHeadTouch() {
    if (!si12t_) return HeadTouchEvent::None;

    uint8_t raw = 0;
    xSemaphoreTakeRecursive(static_cast<SemaphoreHandle_t>(i2c_mutex_), portMAX_DELAY);
    esp_err_t err = si12t_read_touch_result(static_cast<si12t_handle_t>(si12t_), &raw);
    xSemaphoreGiveRecursive(static_cast<SemaphoreHandle_t>(i2c_mutex_));
    if (err != ESP_OK) return HeadTouchEvent::None;

    uint8_t intensity[3] = {0, 0, 0};
    si12t_parse_touch_result_to(raw, intensity);
    uint8_t max_val = intensity[0];
    if (intensity[1] > max_val) max_val = intensity[1];
    if (intensity[2] > max_val) max_val = intensity[2];
    bool touched = (max_val >= 1);

    uint16_t total = intensity[0] + intensity[1] + intensity[2];
    int16_t pos    = total ? static_cast<int16_t>((intensity[0] * -100 + intensity[2] * 100) / total) : 0;

    HeadTouchEvent evt = HeadTouchEvent::None;
    if (touch_state_ == 0) {  // IDLE
        if (touched) {
            touch_state_  = 1;
            touch_init_x_ = pos;
            evt           = HeadTouchEvent::Press;
        }
    } else if (touch_state_ == 1) {  // TOUCHED
        if (!touched) {
            touch_state_ = 0;
            evt          = HeadTouchEvent::Release;
        } else {
            int16_t delta = pos - touch_init_x_;
            if (delta > 40) {
                touch_state_ = 2;
                evt          = HeadTouchEvent::SwipeForward;
            } else if (delta < -40) {
                touch_state_ = 2;
                evt          = HeadTouchEvent::SwipeBackward;
            }
        }
    } else {  // SWIPING
        if (!touched) {
            touch_state_ = 0;
            evt          = HeadTouchEvent::Release;
        }
    }
    return evt;
}
