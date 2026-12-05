#pragma once

#include <cstdint>
#include "esp_err.h"

class GimbalCtrl {
public:
    static GimbalCtrl& instance();

    esp_err_t init();

    // Target angles in degrees:
    //   yaw_deg:   -90.0 .. +90.0 (0 = front center)
    //   pitch_deg:   3.0 ..  75.0 (10 = neutral look-forward, 62 = look up at sunroof)
    void setTarget(float yaw_deg, float pitch_deg, float speed = 0.22f);
    void goHome(float speed = 0.16f);

    // High-level car companion choreography
    void lookSunroof();
    void lookDriverWindow();
    void lookPassengerWindow();
    void shakeCool();
    void listenPose();
    void thinkPose(float phase_rad);
    void danceStep(int beat_index, float intensity);
    void speakNod(float audio_level);
    void combatStance();

    void setTorque(bool enabled);

    float currentYaw() const { return cur_yaw_; }
    float currentPitch() const { return cur_pitch_; }
    bool servosOnline() const { return servos_online_; }

private:
    GimbalCtrl() = default;

    static void taskEntry(void* arg);
    void taskLoop();
    void writeServoRaw(int id, int zero_pos, float angle_deg, int min_raw, int max_raw);

    int zero_yaw_   = 460;
    int zero_pitch_ = 620;

    volatile float cur_yaw_      = 0.0f;
    volatile float cur_pitch_    = 10.0f;
    volatile float tgt_yaw_      = 0.0f;
    volatile float tgt_pitch_    = 10.0f;
    volatile float smooth_alpha_ = 0.18f;
    volatile bool shake_active_  = false;
    int64_t shake_end_ms_        = 0;

    bool servos_online_ = false;
    void* mutex_        = nullptr;
};
