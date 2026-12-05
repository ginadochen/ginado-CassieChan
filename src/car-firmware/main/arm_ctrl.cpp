#include "arm_ctrl.h"
#include "config_loader.h"

#include <algorithm>
#include "driver/i2c_master.h"
#include "esp_log.h"

static const char* TAG = "ArmCtrl";

namespace {
// M5Stack Unit 8Servos (U165, I2C 0x25) official register map
constexpr uint8_t kRegModeBase       = 0x00;  // ch 0..7 mode register
constexpr uint8_t kModeServoCtl      = 0x03;  // SERVO_CTL_MODE
constexpr uint8_t kRegServoAngleBase = 0x50;  // ch 0..7 angle (0..180 deg)
}  // namespace

Unit8ServosArmController& Unit8ServosArmController::instance() {
    static Unit8ServosArmController inst;
    return inst;
}

esp_err_t Unit8ServosArmController::init() {
    if (!i2c_bus_) {
        // External Grove port uses I2C_NUM_0 (internal StackChan bus uses I2C_NUM_1)
        i2c_master_bus_config_t bus_cfg      = {};
        bus_cfg.i2c_port                     = I2C_NUM_0;
        bus_cfg.sda_io_num                   = static_cast<gpio_num_t>(CAR_GROVE_I2C_SDA);
        bus_cfg.scl_io_num                   = static_cast<gpio_num_t>(CAR_GROVE_I2C_SCL);
        bus_cfg.clk_source                   = I2C_CLK_SRC_DEFAULT;
        bus_cfg.glitch_ignore_cnt            = 7;
        bus_cfg.flags.enable_internal_pullup = 1;

        i2c_master_bus_handle_t bus = nullptr;
        esp_err_t err               = i2c_new_master_bus(&bus_cfg, &bus);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Grove I2C_0 init skipped (%s); running in 2-axis mode", esp_err_to_name(err));
            return err;
        }
        i2c_bus_ = bus;
    }

    return reprobe();
}

esp_err_t Unit8ServosArmController::reprobe() {
    if (!i2c_bus_) return ESP_ERR_INVALID_STATE;
    auto bus = static_cast<i2c_master_bus_handle_t>(i2c_bus_);

    // Probe M5Stack Unit 8Servos @ CAR_ARM_I2C_ADDR (default 0x25)
    esp_err_t err = i2c_master_probe(bus, CAR_ARM_I2C_ADDR, 100);
    if (err != ESP_OK) {
        ESP_LOGI(TAG, "Unit 8Servos (0x%02X on SDA=%d SCL=%d) not detected -> 2-axis fallback active",
                 CAR_ARM_I2C_ADDR, CAR_GROVE_I2C_SDA, CAR_GROVE_I2C_SCL);
        connected_ = false;
        return ESP_OK;
    }

    if (!i2c_dev_) {
        i2c_device_config_t dev_cfg = {};
        dev_cfg.dev_addr_length     = I2C_ADDR_BIT_LEN_7;
        dev_cfg.device_address      = CAR_ARM_I2C_ADDR;
        dev_cfg.scl_speed_hz        = 100000;
        i2c_master_dev_handle_t dev = nullptr;
        err                         = i2c_master_bus_add_device(bus, &dev_cfg, &dev);
        if (err != ESP_OK) {
            connected_ = false;
            return err;
        }
        i2c_dev_ = dev;
    }

    connected_ = true;
    setChannelServoMode(CAR_ARM_LEFT_CH);
    setChannelServoMode(CAR_ARM_RIGHT_CH);
    performPose(ArmPose::Relax);
    ESP_LOGI(TAG, "Unit 8Servos (0x%02X) ONLINE! Dual MG90S arms ready (L=ch%d, R=ch%d)", CAR_ARM_I2C_ADDR,
             CAR_ARM_LEFT_CH, CAR_ARM_RIGHT_CH);
    return ESP_OK;
}

void Unit8ServosArmController::scanI2cBus() {
    if (!i2c_bus_) {
        ESP_LOGW(TAG, "I2C_0 bus not initialized");
        return;
    }
    auto bus  = static_cast<i2c_master_bus_handle_t>(i2c_bus_);
    int found = 0;
    ESP_LOGI(TAG, "Scanning Grove I2C_0 (SDA=GPIO%d, SCL=GPIO%d)...", CAR_GROVE_I2C_SDA, CAR_GROVE_I2C_SCL);
    for (uint8_t addr = 0x08; addr <= 0x77; ++addr) {
        if (i2c_master_probe(bus, addr, 30) == ESP_OK) {
            ESP_LOGI(TAG, "  -> Found I2C device at 0x%02X%s", addr,
                     addr == CAR_ARM_I2C_ADDR ? " (Unit 8Servos)" : "");
            ++found;
        }
    }
    if (found == 0) {
        ESP_LOGW(TAG, "No I2C devices found on Grove I2C_0");
    }
}

esp_err_t Unit8ServosArmController::setChannelServoMode(uint8_t ch) {
    if (!connected_ || !i2c_dev_ || ch > 7) return ESP_ERR_INVALID_STATE;
    uint8_t buf[2] = {static_cast<uint8_t>(kRegModeBase + ch), kModeServoCtl};
    return i2c_master_transmit(static_cast<i2c_master_dev_handle_t>(i2c_dev_), buf, sizeof(buf), 50);
}

esp_err_t Unit8ServosArmController::writeChannelAngle(uint8_t ch, uint8_t angle_deg) {
    if (!connected_ || !i2c_dev_ || ch > 7) return ESP_ERR_INVALID_STATE;
    uint8_t clamped = std::min<uint8_t>(angle_deg, 180);
    uint8_t buf[2]  = {static_cast<uint8_t>(kRegServoAngleBase + ch), clamped};
    return i2c_master_transmit(static_cast<i2c_master_dev_handle_t>(i2c_dev_), buf, sizeof(buf), 50);
}

void Unit8ServosArmController::setAngles(uint8_t left_deg, uint8_t right_deg) {
    last_left_deg_  = std::min<uint8_t>(left_deg, 180);
    last_right_deg_ = std::min<uint8_t>(right_deg, 180);
    if (!connected_) {
        ESP_LOGW(TAG, "setAngles(%u, %u) ignored: Unit 8Servos not connected", last_left_deg_, last_right_deg_);
        return;
    }
    esp_err_t e1 = writeChannelAngle(CAR_ARM_LEFT_CH, last_left_deg_);
    esp_err_t e2 = writeChannelAngle(CAR_ARM_RIGHT_CH, last_right_deg_);
    if (e1 != ESP_OK || e2 != ESP_OK) {
        ESP_LOGW(TAG, "setAngles(%u, %u) I2C write err: L=%s R=%s", last_left_deg_, last_right_deg_,
                 esp_err_to_name(e1), esp_err_to_name(e2));
    }
}

void Unit8ServosArmController::performPose(ArmPose pose) {
    pose_ = pose;
    if (!connected_) return;

    // Symmetric mirrored angles for left/right MG90S 180-deg servos
    switch (pose) {
        case ArmPose::Relax:
            setAngles(25, 155);
            break;
        case ArmPose::PointSky:
            setAngles(160, 20);
            break;
        case ArmPose::PointLeft:
            setAngles(105, 155);
            break;
        case ArmPose::PointRight:
            setAngles(25, 75);
            break;
        case ArmPose::CoolFan:
            setAngles(85, 95);
            break;
        case ArmPose::DanceBeatA:
            setAngles(140, 120);
            break;
        case ArmPose::DanceBeatB:
            setAngles(60, 40);
            break;
        case ArmPose::ListenAttentive:
            setAngles(55, 125);
            break;
        case ArmPose::CombatReady:
            setAngles(125, 55);
            break;
    }
}
