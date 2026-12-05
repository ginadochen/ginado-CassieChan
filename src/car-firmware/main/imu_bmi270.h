#pragma once

#include <cstdint>
#include "driver/i2c_master.h"
#include "esp_err.h"

struct ImuSample {
    // Raw accelerometer in G (includes gravity)
    float ax_g = 0.0f;
    float ay_g = 0.0f;
    float az_g = 0.0f;
    // Raw gyroscope in deg/s
    float gx_dps = 0.0f;
    float gy_dps = 0.0f;
    float gz_dps = 0.0f;
    // Gravity-compensated dynamic acceleration in G
    float lin_x_g = 0.0f;
    float lin_y_g = 0.0f;
    float lin_z_g = 0.0f;
    // Mapped vehicle-frame acceleration in G
    //   long_g > 0 : forward acceleration (flooring the throttle)
    //   long_g < 0 : braking / regen deceleration
    //   lat_g      : cornering lateral G
    float long_g = 0.0f;
    float lat_g  = 0.0f;
    bool  valid  = false;
};

class ImuBmi270 {
public:
    static ImuBmi270& instance();

    // Probe and initialize CoreS3 onboard Bosch BMI270 (default I2C addr 0x69)
    esp_err_t init(i2c_master_bus_handle_t i2c_bus, uint8_t addr = 0x69);

    // Poll fresh accel + gyro sample (call at ~50..100 Hz)
    bool update(float dt_sec);

    // Capture current static gravity vector as zero reference (call on Combat Mode entry)
    void tare();

    // Configure which IMU axis corresponds to vehicle forward acceleration:
    //   axis: 0=X, 1=Y, 2=Z (default Z for StackChan facing cabin center)
    //   sign: +1 or -1
    void setForwardAxis(int axis, int sign, bool save_nvs = true);
    void flipForwardAxis(bool save_nvs = true);

    int forwardAxis() const { return fwd_axis_; }
    int forwardSign() const { return fwd_sign_; }
    bool isOnline() const { return online_; }
    ImuSample latest() const { return sample_; }

private:
    ImuBmi270() = default;
    void loadAxisFromNvs();
    void saveAxisToNvs();

    i2c_master_dev_handle_t i2c_dev_ = nullptr;
    void* bmi_dev_                   = nullptr;  // struct bmi2_dev*
    bool online_                     = false;

    // Gravity tracker in sensor frame (G) with slow low-pass + gyro rotation compensation
    float grav_x_ = 0.0f;
    float grav_y_ = 0.0f;
    float grav_z_ = 0.0f;
    bool  grav_init_ = false;

    // Smoothed linear acceleration
    float filt_long_g_ = 0.0f;
    float filt_lat_g_  = 0.0f;

    // Center-console mount default: screen faces cabin center (rear), back faces windshield.
    // Forward vehicle acceleration produces inertial force along sensor Z axis.
    int fwd_axis_ = 2;   // 0=X, 1=Y, 2=Z
    int fwd_sign_ = 1;   // +1 or -1

    ImuSample sample_{};
};
