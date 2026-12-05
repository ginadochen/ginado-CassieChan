#include "gimbal_ctrl.h"
#include "config_loader.h"
#include "drivers/ftservo/SCSCL.h"

#include <algorithm>
#include <cmath>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

static const char* TAG = "GimbalCtrl";

namespace {
SCSCL s_scs_bus;
constexpr int kYawServoId   = 1;
constexpr int kPitchServoId = 2;
constexpr float kHomeYaw    = 0.0f;
constexpr float kHomePitch  = 10.0f;

int readNvsZeroPos(const char* key, int fallback) {
    nvs_handle_t h;
    if (nvs_open("servo", NVS_READONLY, &h) != ESP_OK) return fallback;
    int32_t val = fallback;
    esp_err_t e = nvs_get_i32(h, key, &val);
    nvs_close(h);
    if (e == ESP_OK && val >= 0 && val <= 1000) return static_cast<int>(val);
    return fallback;
}
}  // namespace

GimbalCtrl& GimbalCtrl::instance() {
    static GimbalCtrl inst;
    return inst;
}

esp_err_t GimbalCtrl::init() {
    mutex_ = xSemaphoreCreateMutex();

    if (!s_scs_bus.begin(static_cast<uart_port_t>(k151_pins::kServoUartPort), k151_pins::kServoBaud,
                         k151_pins::kServoTx, k151_pins::kServoRx)) {
        ESP_LOGE(TAG, "Failed to open servo UART%d", k151_pins::kServoUartPort);
        return ESP_FAIL;
    }

    zero_yaw_   = readNvsZeroPos("zero_pos_1", 460);
    zero_pitch_ = readNvsZeroPos("zero_pos_2", 620);

    vTaskDelay(pdMS_TO_TICKS(50));
    int pos_y = s_scs_bus.ReadPos(kYawServoId);
    int pos_p = s_scs_bus.ReadPos(kPitchServoId);
    servos_online_ = (pos_y >= 0 && pos_y <= 1023) || (pos_p >= 0 && pos_p <= 1023);

    ESP_LOGI(TAG, "Servos init: online=%d zero=(%d,%d) raw=(%d,%d)", servos_online_, zero_yaw_, zero_pitch_, pos_y,
             pos_p);

    if (pos_y >= 0 && pos_y <= 1000) {
        cur_yaw_ = std::clamp((pos_y - zero_yaw_) * 5.0f / 16.0f, -90.0f, 90.0f);
    }
    if (pos_p >= 0 && pos_p <= 1000) {
        cur_pitch_ = std::clamp((pos_p - zero_pitch_) * 5.0f / 16.0f, 3.0f, 75.0f);
    }

    s_scs_bus.EnableTorque(kYawServoId, 1);
    s_scs_bus.EnableTorque(kPitchServoId, 1);
    goHome(0.18f);

    xTaskCreatePinnedToCore(taskEntry, "gimbal", 4096, this, 4, nullptr, 0);
    return ESP_OK;
}

void GimbalCtrl::setTarget(float yaw_deg, float pitch_deg, float speed) {
    xSemaphoreTake(static_cast<SemaphoreHandle_t>(mutex_), portMAX_DELAY);
    shake_active_ = false;
    tgt_yaw_      = std::clamp(yaw_deg, -90.0f, 90.0f);
    tgt_pitch_    = std::clamp(pitch_deg, 3.0f, 75.0f);
    smooth_alpha_ = std::clamp(speed, 0.05f, 0.65f);
    xSemaphoreGive(static_cast<SemaphoreHandle_t>(mutex_));
}

void GimbalCtrl::goHome(float speed) {
    setTarget(kHomeYaw, kHomePitch, speed);
}

void GimbalCtrl::lookSunroof() {
    setTarget(0.0f, 48.0f, 0.18f);
}

void GimbalCtrl::lookDriverWindow() {
    // From passenger/dashboard perspective facing cabin: driver (left seat) is to StackChan's right (+yaw)
    setTarget(48.0f, 16.0f, 0.20f);
}

void GimbalCtrl::lookPassengerWindow() {
    setTarget(-48.0f, 16.0f, 0.20f);
}

void GimbalCtrl::shakeCool() {
    xSemaphoreTake(static_cast<SemaphoreHandle_t>(mutex_), portMAX_DELAY);
    shake_active_ = true;
    shake_end_ms_ = (esp_timer_get_time() / 1000) + 1800;
    tgt_pitch_    = 14.0f;
    smooth_alpha_ = 0.30f;
    xSemaphoreGive(static_cast<SemaphoreHandle_t>(mutex_));
}

void GimbalCtrl::listenPose() {
    setTarget(0.0f, 24.0f, 0.24f);
}

void GimbalCtrl::thinkPose(float phase_rad) {
    float yaw   = std::sin(phase_rad) * 14.0f;
    float pitch = 20.0f + std::cos(phase_rad * 0.7f) * 6.0f;
    setTarget(yaw, pitch, 0.12f);
}

void GimbalCtrl::danceStep(int beat_index, float intensity) {
    float amp   = std::clamp(intensity, 0.55f, 1.0f);
    // Expressive left-right groove sway (+/- 26..36 deg) + rhythmic upward head bop
    float yaw   = (beat_index % 2 == 0 ? 1.0f : -1.0f) * (20.0f + 16.0f * amp);
    float pitch = (beat_index % 2 == 0) ? (12.0f + 16.0f * amp) : (8.0f + 10.0f * amp);
    setTarget(yaw, pitch, 0.34f);
}

void GimbalCtrl::speakNod(float audio_level) {
    float pitch = 14.0f + std::clamp(audio_level, 0.0f, 1.0f) * 12.0f;
    xSemaphoreTake(static_cast<SemaphoreHandle_t>(mutex_), portMAX_DELAY);
    shake_active_ = false;
    tgt_yaw_      = 0.0f;
    tgt_pitch_    = pitch;
    smooth_alpha_ = 0.22f;
    xSemaphoreGive(static_cast<SemaphoreHandle_t>(mutex_));
}

void GimbalCtrl::combatStance() {
    // Lock yaw straight ahead (0 deg = aligned with car longitudinal axis for clean BMI270 sensing)
    // and lower pitch slightly to a focused, aggressive stance.
    setTarget(0.0f, 5.0f, 0.35f);
}

void GimbalCtrl::setTorque(bool enabled) {
    xSemaphoreTake(static_cast<SemaphoreHandle_t>(mutex_), portMAX_DELAY);
    s_scs_bus.EnableTorque(kYawServoId, enabled ? 1 : 0);
    s_scs_bus.EnableTorque(kPitchServoId, enabled ? 1 : 0);
    xSemaphoreGive(static_cast<SemaphoreHandle_t>(mutex_));
}

void GimbalCtrl::writeServoRaw(int id, int zero_pos, float angle_deg, int min_raw, int max_raw) {
    // 1 raw step = 0.3125 deg = 5/16 deg -> steps = angle_deg * 16 / 5
    int raw = zero_pos + static_cast<int>(std::lround(angle_deg * 16.0f / 5.0f));
    raw     = std::clamp(raw, min_raw, max_raw);
    // Official StackChan responsive servo command (smoothness handled by 50Hz easing loop)
    s_scs_bus.WritePos(static_cast<u8>(id), static_cast<u16>(raw), 20, 0);
}

void GimbalCtrl::taskEntry(void* arg) {
    static_cast<GimbalCtrl*>(arg)->taskLoop();
}

void GimbalCtrl::taskLoop() {
    float last_sent_yaw   = 999.0f;
    float last_sent_pitch = 999.0f;

    while (true) {
        int64_t now_ms = esp_timer_get_time() / 1000;

        xSemaphoreTake(static_cast<SemaphoreHandle_t>(mutex_), portMAX_DELAY);
        if (shake_active_) {
            if (now_ms >= shake_end_ms_) {
                shake_active_ = false;
                tgt_yaw_      = kHomeYaw;
                tgt_pitch_    = kHomePitch;
                smooth_alpha_ = 0.16f;
            } else {
                float t  = static_cast<float>(now_ms % 600) / 600.0f * 6.283185f;
                tgt_yaw_ = std::sin(t) * 26.0f;
            }
        }
        float ty    = tgt_yaw_;
        float tp    = tgt_pitch_;
        float alpha = smooth_alpha_;
        xSemaphoreGive(static_cast<SemaphoreHandle_t>(mutex_));

        cur_yaw_ += (ty - cur_yaw_) * alpha;
        cur_pitch_ += (tp - cur_pitch_) * alpha;

        if (std::fabs(cur_yaw_ - last_sent_yaw) > 0.25f) {
            writeServoRaw(kYawServoId, zero_yaw_, cur_yaw_, 20, 980);
            last_sent_yaw = cur_yaw_;
        }
        if (std::fabs(cur_pitch_ - last_sent_pitch) > 0.25f) {
            writeServoRaw(kPitchServoId, zero_pitch_, cur_pitch_, 20, 980);
            last_sent_pitch = cur_pitch_;
        }

        vTaskDelay(pdMS_TO_TICKS(20));  // 50 Hz smooth interpolation
    }
}
