#include "imu_bmi270.h"
#include "board_hal.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include "drivers/bmi270/bmi270.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"

static const char* TAG = "ImuBmi270";

namespace {

constexpr float kDegToRad = 0.0174532925f;

BMI2_INTF_RETURN_TYPE bmiI2cRead(uint8_t reg_addr, uint8_t* reg_data, uint32_t len, void* intf_ptr) {
    auto dev = *static_cast<i2c_master_dev_handle_t*>(intf_ptr);
    BoardHal::instance().lockI2c();
    esp_err_t err = i2c_master_transmit_receive(dev, &reg_addr, 1, reg_data, len, 500);
    BoardHal::instance().unlockI2c();
    return (err == ESP_OK) ? BMI2_OK : BMI2_E_COM_FAIL;
}

BMI2_INTF_RETURN_TYPE bmiI2cWrite(uint8_t reg_addr, const uint8_t* reg_data, uint32_t len, void* intf_ptr) {
    auto dev = *static_cast<i2c_master_dev_handle_t*>(intf_ptr);
    uint8_t stack_buf[64];
    uint8_t* buf = (len + 1 <= sizeof(stack_buf)) ? stack_buf : static_cast<uint8_t*>(std::malloc(len + 1));
    if (!buf) return BMI2_E_COM_FAIL;

    buf[0] = reg_addr;
    std::memcpy(buf + 1, reg_data, len);

    BoardHal::instance().lockI2c();
    esp_err_t err = i2c_master_transmit(dev, buf, len + 1, 500);
    BoardHal::instance().unlockI2c();

    if (buf != stack_buf) {
        std::free(buf);
    }
    return (err == ESP_OK) ? BMI2_OK : BMI2_E_COM_FAIL;
}

void bmiDelayUs(uint32_t period, void*) {
    uint64_t start = static_cast<uint64_t>(esp_timer_get_time());
    while ((static_cast<uint64_t>(esp_timer_get_time()) - start) < period) {
        asm volatile("nop");
    }
}

inline float lsbToG(int16_t val, float g_range) {
    return (static_cast<float>(val) * g_range) / 32768.0f;
}

inline float lsbToDps(int16_t val, float dps_range) {
    return (static_cast<float>(val) * dps_range) / 32768.0f;
}

}  // namespace

ImuBmi270& ImuBmi270::instance() {
    static ImuBmi270 inst;
    return inst;
}

void ImuBmi270::loadAxisFromNvs() {
    nvs_handle_t h;
    if (nvs_open("car_imu", NVS_READONLY, &h) != ESP_OK) return;
    int8_t axis = 2, sign = 1;
    if (nvs_get_i8(h, "fwd_axis", &axis) == ESP_OK && axis >= 0 && axis <= 2) {
        fwd_axis_ = axis;
    }
    if (nvs_get_i8(h, "fwd_sign", &sign) == ESP_OK && (sign == 1 || sign == -1)) {
        fwd_sign_ = sign;
    }
    nvs_close(h);
}

void ImuBmi270::saveAxisToNvs() {
    nvs_handle_t h;
    if (nvs_open("car_imu", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_i8(h, "fwd_axis", static_cast<int8_t>(fwd_axis_));
    nvs_set_i8(h, "fwd_sign", static_cast<int8_t>(fwd_sign_));
    nvs_commit(h);
    nvs_close(h);
}

esp_err_t ImuBmi270::init(i2c_master_bus_handle_t i2c_bus, uint8_t addr) {
    loadAxisFromNvs();

    i2c_device_config_t dev_cfg = {};
    dev_cfg.dev_addr_length     = I2C_ADDR_BIT_LEN_7;
    dev_cfg.device_address      = addr;
    dev_cfg.scl_speed_hz        = 400000;

    esp_err_t err = i2c_master_bus_add_device(i2c_bus, &dev_cfg, &i2c_dev_);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to add BMI270 device at 0x%02X: %s", addr, esp_err_to_name(err));
        return err;
    }

    auto* dev = new struct bmi2_dev();
    std::memset(dev, 0, sizeof(struct bmi2_dev));
    dev->intf            = BMI2_I2C_INTF;
    dev->read            = bmiI2cRead;
    dev->write           = bmiI2cWrite;
    dev->delay_us        = bmiDelayUs;
    dev->read_write_len  = 32;
    dev->config_file_ptr = nullptr;
    dev->intf_ptr        = &i2c_dev_;
    bmi_dev_             = dev;

    int8_t rslt = bmi270_init(dev);
    if (rslt != BMI2_OK) {
        ESP_LOGW(TAG, "bmi270_init(0x%02X) failed: %d (IMU offline)", addr, rslt);
        online_ = false;
        return ESP_FAIL;
    }

    // Configure 4G accel @ 100Hz (handles spirited driving + bumps without clipping)
    struct bmi2_sens_config cfg = {};
    cfg.type                    = BMI2_ACCEL;
    rslt                        = bmi2_get_sensor_config(&cfg, 1, dev);
    if (rslt == BMI2_OK) {
        cfg.cfg.acc.odr         = BMI2_ACC_ODR_100HZ;
        cfg.cfg.acc.range       = BMI2_ACC_RANGE_4G;
        cfg.cfg.acc.bwp         = BMI2_ACC_NORMAL_AVG4;
        cfg.cfg.acc.filter_perf = BMI2_PERF_OPT_MODE;
        rslt                    = bmi2_set_sensor_config(&cfg, 1, dev);
    }
    if (rslt != BMI2_OK) {
        ESP_LOGW(TAG, "BMI270 accel config failed: %d", rslt);
        return ESP_FAIL;
    }

    // Configure 500 dps gyro @ 100Hz (high precision for pitch/slope tracking)
    std::memset(&cfg, 0, sizeof(cfg));
    cfg.type = BMI2_GYRO;
    rslt     = bmi2_get_sensor_config(&cfg, 1, dev);
    if (rslt == BMI2_OK) {
        cfg.cfg.gyr.odr         = BMI2_GYR_ODR_100HZ;
        cfg.cfg.gyr.range       = BMI2_GYR_RANGE_500;
        cfg.cfg.gyr.bwp         = BMI2_GYR_NORMAL_MODE;
        cfg.cfg.gyr.filter_perf = BMI2_PERF_OPT_MODE;
        cfg.cfg.gyr.noise_perf  = BMI2_PERF_OPT_MODE;
        rslt                    = bmi2_set_sensor_config(&cfg, 1, dev);
    }
    if (rslt != BMI2_OK) {
        ESP_LOGW(TAG, "BMI270 gyro config failed: %d", rslt);
        return ESP_FAIL;
    }

    uint8_t sensors[2] = {BMI2_ACCEL, BMI2_GYRO};
    rslt               = bmi2_sensor_enable(sensors, 2, dev);
    if (rslt != BMI2_OK) {
        ESP_LOGW(TAG, "BMI270 sensor enable failed: %d", rslt);
        return ESP_FAIL;
    }

    online_    = true;
    grav_init_ = false;
    ESP_LOGI(TAG, "BMI270 6-axis IMU online (addr=0x%02X, 4G/500dps @ 100Hz, fwd=%c%c)", addr,
             fwd_sign_ > 0 ? '+' : '-', "XYZ"[fwd_axis_]);
    return ESP_OK;
}

void ImuBmi270::tare() {
    if (!online_) return;
    if (sample_.valid) {
        grav_x_    = sample_.ax_g;
        grav_y_    = sample_.ay_g;
        grav_z_    = sample_.az_g;
        grav_init_ = true;
    } else {
        grav_init_ = false;
    }
    filt_long_g_ = 0.0f;
    filt_lat_g_  = 0.0f;
    ESP_LOGI(TAG, "IMU tared: grav=(%.3f, %.3f, %.3f)G", grav_x_, grav_y_, grav_z_);
}

void ImuBmi270::setForwardAxis(int axis, int sign, bool save_nvs) {
    if (axis >= 0 && axis <= 2) fwd_axis_ = axis;
    fwd_sign_ = (sign >= 0) ? 1 : -1;
    if (save_nvs) saveAxisToNvs();
    ESP_LOGI(TAG, "IMU forward axis set to %c%c", fwd_sign_ > 0 ? '+' : '-', "XYZ"[fwd_axis_]);
}

void ImuBmi270::flipForwardAxis(bool save_nvs) {
    setForwardAxis(fwd_axis_, -fwd_sign_, save_nvs);
}

bool ImuBmi270::update(float dt_sec) {
    if (!online_ || !bmi_dev_) return false;
    dt_sec = std::clamp(dt_sec, 0.002f, 0.1f);

    struct bmi2_sens_data raw = {};
    int8_t rslt = bmi2_get_sensor_data(&raw, static_cast<struct bmi2_dev*>(bmi_dev_));
    if (rslt != BMI2_OK) return false;

    ImuSample s = {};
    s.ax_g   = lsbToG(raw.acc.x, 4.0f);
    s.ay_g   = lsbToG(raw.acc.y, 4.0f);
    s.az_g   = lsbToG(raw.acc.z, 4.0f);
    s.gx_dps = lsbToDps(raw.gyr.x, 500.0f);
    s.gy_dps = lsbToDps(raw.gyr.y, 500.0f);
    s.gz_dps = lsbToDps(raw.gyr.z, 500.0f);

    if (!grav_init_) {
        grav_x_    = s.ax_g;
        grav_y_    = s.ay_g;
        grav_z_    = s.az_g;
        grav_init_ = true;
    } else {
        // 1. Rotate tracked gravity vector by gyro angular velocity (handles road slopes & chassis pitch)
        float wx = s.gx_dps * kDegToRad * dt_sec;
        float wy = s.gy_dps * kDegToRad * dt_sec;
        float wz = s.gz_dps * kDegToRad * dt_sec;

        // Small-angle rotation: g' = g - omega x g
        float nx = grav_x_ - (wy * grav_z_ - wz * grav_y_);
        float ny = grav_y_ - (wz * grav_x_ - wx * grav_z_);
        float nz = grav_z_ - (wx * grav_y_ - wy * grav_x_);

        // 2. Slow complementary pull toward accelerometer (tau ~ 2.8s), reduced during hard accel
        float acc_mag  = std::sqrt(s.ax_g * s.ax_g + s.ay_g * s.ay_g + s.az_g * s.az_g);
        float mag_dev  = std::fabs(acc_mag - 1.0f);
        float alpha_lp = (mag_dev < 0.08f) ? (dt_sec / 2.8f) : (dt_sec / 12.0f);
        grav_x_        = nx + (s.ax_g - nx) * alpha_lp;
        grav_y_        = ny + (s.ay_g - ny) * alpha_lp;
        grav_z_        = nz + (s.az_g - nz) * alpha_lp;

        // Re-normalize tracked gravity magnitude softly toward 1.0G to prevent drift
        float g_mag = std::sqrt(grav_x_ * grav_x_ + grav_y_ * grav_y_ + grav_z_ * grav_z_);
        if (g_mag > 0.2f) {
            float corr = 1.0f / g_mag;
            grav_x_ *= corr;
            grav_y_ *= corr;
            grav_z_ *= corr;
        }
    }

    s.lin_x_g = s.ax_g - grav_x_;
    s.lin_y_g = s.ay_g - grav_y_;
    s.lin_z_g = s.az_g - grav_z_;

    // Map linear accel into vehicle longitudinal & lateral axes
    const float lin[3] = {s.lin_x_g, s.lin_y_g, s.lin_z_g};
    float raw_long     = lin[fwd_axis_] * static_cast<float>(fwd_sign_);
    int lat_axis       = (fwd_axis_ == 0) ? 2 : 0;
    float raw_lat      = lin[lat_axis];

    // Smooth road vibration with fast-response low-pass (~60ms time constant)
    float smooth_a = std::clamp(dt_sec / 0.06f, 0.05f, 0.5f);
    filt_long_g_ += (raw_long - filt_long_g_) * smooth_a;
    filt_lat_g_ += (raw_lat - filt_lat_g_) * smooth_a;

    // Gentle deadzone for cabin micro-vibration
    s.long_g = (std::fabs(filt_long_g_) < 0.025f) ? 0.0f : filt_long_g_;
    s.lat_g  = (std::fabs(filt_lat_g_) < 0.025f) ? 0.0f : filt_lat_g_;
    s.valid  = true;

    sample_ = s;
    return true;
}
