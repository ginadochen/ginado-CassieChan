#include "combat_engine.h"
#include "avatar_ui.h"
#include "board_hal.h"
#include "imu_bmi270.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include "esp_log.h"
#include "esp_now.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char* TAG = "CombatEngine";

namespace {

constexpr uint8_t kBroadcastMac[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

struct ProfileSpec {
    float idle_rpm;
    float redline_rpm;
    float shift_rpm;
    float shift_drop_ratio;
    float rev_up_rate;
    float rev_down_rate;
    float pop_min_rpm;
};

constexpr ProfileSpec kProfileSpecs[4] = {
    // 0: Ferrari 812 GTS 6.5L NA V12 — long soaring 8900 RPM F1 peak scream
    {1050.0f, 8900.0f, 8800.0f, 0.68f, 3350.0f, 2200.0f, 4000.0f},
    // 1: Porsche 911 GT3 4.0L NA Flat-6 — razor-sharp 9000 RPM motorsport scream + crisp PDK shift
    {1000.0f, 9000.0f, 8920.0f, 0.69f, 3500.0f, 2400.0f, 4200.0f},
    // 2: Mercedes-AMG C63 / GT V8 — brutal Affalterbach cross-plane V8 rumble + cannon pops
    {820.0f, 7000.0f, 6920.0f, 0.67f, 2650.0f, 1900.0f, 2800.0f},
    // 3: VW Golf R (EA888 2.0T Akrapovic) — punchy 6800 RPM turbo pull + DSG bark + eager Race-mode pops
    {880.0f, 6800.0f, 6720.0f, 0.68f, 2850.0f, 2000.0f, 2600.0f},
};

constexpr float kGearLoadScale[6] = {1.00f, 0.68f, 0.48f, 0.35f, 0.26f, 0.20f};
constexpr float kGearDropRatio[6] = {0.64f, 0.69f, 0.73f, 0.77f, 0.80f, 0.80f};

const ProfileSpec& specFor(ExhaustProfile p) {
    uint8_t idx = static_cast<uint8_t>(p);
    if (idx >= 4) idx = 0;
    return kProfileSpecs[idx];
}

}  // namespace

CombatEngine& CombatEngine::instance() {
    static CombatEngine inst;
    return inst;
}

void CombatEngine::initEspNow() {
    if (espnow_ready_) return;

    wifi_mode_t mode = WIFI_MODE_NULL;
    if (esp_wifi_get_mode(&mode) != ESP_OK || mode == WIFI_MODE_NULL) {
        ESP_LOGW(TAG, "WiFi not started yet; ESP-NOW deferred");
        return;
    }

    esp_err_t err = esp_now_init();
    if (err != ESP_OK && err != ESP_ERR_ESPNOW_EXIST) {
        ESP_LOGW(TAG, "esp_now_init failed: %s", esp_err_to_name(err));
        return;
    }

    if (!esp_now_is_peer_exist(kBroadcastMac)) {
        esp_now_peer_info_t peer = {};
        std::memcpy(peer.peer_addr, kBroadcastMac, 6);
        peer.channel = 0;  // Use current Wi-Fi channel automatically
        peer.encrypt = false;
        peer.ifidx   = WIFI_IF_STA;
        err          = esp_now_add_peer(&peer);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "esp_now_add_peer(broadcast) failed: %s", esp_err_to_name(err));
            return;
        }
    }

    espnow_ready_ = true;
    ESP_LOGI(TAG, "ESP-NOW telemetry broadcast ready (22-byte XGEX packets -> ATOM Lite)");
}

esp_err_t CombatEngine::init() {
    initEspNow();
    xTaskCreatePinnedToCore(taskEntry, "combat_eng", 4096, this, 4, nullptr, 1);
    return ESP_OK;
}

void CombatEngine::enterCombat() {
    const auto& sp = specFor(profile_);
    ImuBmi270::instance().tare();

    gear_            = 1;
    rpm_             = sp.idle_rpm + 1900.0f;  // Dramatic ignition flare!
    throttle_        = 0.35f;
    prev_throttle_   = 0.35f;
    peak_hold_s_     = 0.0f;
    shift_cooldown_s_ = 0.6f;
    pop_cooldown_s_   = 0.5f;
    pending_events_ |= kExhaustEvtIgnition;
    active_          = true;

    ESP_LOGI(TAG, ">>> COMBAT MODE ENGAGED! profile=%s redline=%.0f", exhaustProfileName(profile_), sp.redline_rpm);
}

void CombatEngine::exitCombat() {
    if (!active_) return;
    active_          = false;
    manual_throttle_ = -1.0f;
    manual_until_ms_ = 0;
    throttle_        = 0.0f;
    gear_            = 1;
    rpm_             = specFor(profile_).idle_rpm;
    ESP_LOGI(TAG, "<<< COMBAT MODE DISENGAGED (standby)");

    // Immediately broadcast standby mute packet to ATOM Lite
    ExhaustPacket pkt = latestPacket();
    pkt.active        = 0;
    pkt.events        = 0;
    exhaustFinalizePacket(pkt);
    broadcastEspNow(pkt);
}

void CombatEngine::setProfile(ExhaustProfile profile) {
    if (static_cast<uint8_t>(profile) >= static_cast<uint8_t>(ExhaustProfile::Count)) return;
    profile_ = profile;
    ESP_LOGI(TAG, "Exhaust profile switched -> %s", exhaustProfileName(profile_));
    if (active_) {
        pending_events_ |= kExhaustEvtIgnition;
        rpm_ = std::max(rpm_, specFor(profile_).idle_rpm + 1400.0f);
    }
}

void CombatEngine::setManualThrottle(float throttle_0_1, uint32_t hold_ms) {
    if (hold_ms == 0 || throttle_0_1 < 0.0f) {
        manual_throttle_ = -1.0f;
        manual_until_ms_ = 0;
        return;
    }
    manual_throttle_ = std::clamp(throttle_0_1, 0.0f, 1.0f);
    manual_until_ms_ = (esp_timer_get_time() / 1000) + static_cast<int64_t>(hold_ms);
    if (!active_) {
        enterCombat();
    }
}

void CombatEngine::triggerManualPop() {
    pending_events_ |= kExhaustEvtBackfire;
    if (profile_ == ExhaustProfile::TurboPopBang) {
        pending_events_ |= kExhaustEvtTurboBov;
    }
}

ExhaustPacket CombatEngine::latestPacket() const {
    ExhaustPacket pkt = {};
    pkt.active        = last_snap_.active ? 1 : 0;
    pkt.profile       = static_cast<uint8_t>(last_snap_.profile);
    pkt.gear          = last_snap_.gear;
    pkt.rpm           = static_cast<uint16_t>(std::clamp(last_snap_.rpm, 600.0f, 9500.0f));
    pkt.throttle      = static_cast<uint8_t>(std::clamp(last_snap_.throttle * 100.0f, 0.0f, 100.0f));
    pkt.events        = last_snap_.events;
    pkt.long_mg       = static_cast<int16_t>(std::clamp(last_snap_.long_g * 1000.0f, -4000.0f, 4000.0f));
    pkt.lat_mg        = static_cast<int16_t>(std::clamp(last_snap_.lat_g * 1000.0f, -4000.0f, 4000.0f));
    pkt.seq           = last_snap_.seq;
    exhaustFinalizePacket(pkt);
    return pkt;
}

void CombatEngine::broadcastEspNow(const ExhaustPacket& pkt) {
    if (!espnow_ready_) {
        initEspNow();
        if (!espnow_ready_) return;
    }
    esp_now_send(kBroadcastMac, reinterpret_cast<const uint8_t*>(&pkt), sizeof(pkt));
}

void CombatEngine::updateVirtualEngine(float dt_sec, float long_g, float lat_g, uint8_t& out_events) {
    const auto& sp = specFor(profile_);
    out_events     = pending_events_;
    pending_events_ = 0;

    int64_t now_ms = esp_timer_get_time() / 1000;
    float target_thr = 0.0f;

    if (manual_throttle_ >= 0.0f && now_ms < manual_until_ms_) {
        target_thr = manual_throttle_;
    } else {
        manual_throttle_ = -1.0f;
        // Map forward vehicle G (0.04G .. 0.55G) into virtual throttle (0.0 .. 1.0)
        // Li Auto dual-motor flooring easily hits 0.45G ~ 0.65G!
        if (long_g > 0.035f) {
            float norm = (long_g - 0.035f) / 0.48f;
            target_thr = std::clamp(std::pow(norm, 0.82f), 0.0f, 1.0f);
        } else {
            target_thr = 0.0f;
        }
    }

    // Fast throttle attack, slightly softer release
    float thr_rate = (target_thr > throttle_) ? 10.5f : 6.5f;
    throttle_ += (target_thr - throttle_) * std::min(1.0f, thr_rate * dt_sec);

    if (shift_cooldown_s_ > 0.0f) shift_cooldown_s_ -= dt_sec;
    if (pop_cooldown_s_ > 0.0f) pop_cooldown_s_ -= dt_sec;

    // 1. Virtual RPM integration (progressive supercar gear load + lingering top-end peak pull)
    int   g_idx      = std::clamp(static_cast<int>(gear_) - 1, 0, 5);
    float gear_load  = kGearLoadScale[g_idx];
    float rpm_norm   = std::clamp((rpm_ - sp.idle_rpm) / (sp.redline_rpm - sp.idle_rpm), 0.0f, 1.0f);
    float top_drag   = (rpm_norm > 0.82f) ? std::max(0.32f, 1.0f - (rpm_norm - 0.82f) * 2.4f) : 1.0f;

    if (throttle_ > 0.05f) {
        float climb = sp.rev_up_rate * (0.28f + 0.92f * throttle_) * gear_load * top_drag;
        // Floor target RPM smoothly scales with throttle so half-throttle cruises mid-rev
        float rpm_ceil = sp.idle_rpm + (sp.redline_rpm - sp.idle_rpm) * (0.28f + 0.72f * throttle_);
        if (rpm_ < rpm_ceil) {
            rpm_ = std::min(rpm_ceil, rpm_ + climb * dt_sec);
        } else {
            rpm_ = std::max(rpm_ceil, rpm_ - sp.rev_down_rate * 0.45f * dt_sec);
        }
    } else {
        peak_hold_s_ = 0.0f;
        // Off-throttle engine braking deceleration (stronger if car is braking / regen)
        float decel_mult = (long_g < -0.10f) ? (1.25f + std::min(1.0f, -long_g * 2.0f)) : 0.85f;
        rpm_ -= sp.rev_down_rate * decel_mult * dt_sec;
        if (rpm_ < sp.idle_rpm) rpm_ = sp.idle_rpm;
    }

    // 2. Peak-redline sustain (~0.38s screaming at peak RPM) followed by crisp DCT upshift
    if (throttle_ > 0.42f && rpm_ >= sp.shift_rpm && gear_ < 6 && shift_cooldown_s_ <= 0.0f) {
        peak_hold_s_ += dt_sec;
        if (peak_hold_s_ >= 0.38f) {
            rpm_              = sp.redline_rpm * kGearDropRatio[g_idx];
            gear_++;
            peak_hold_s_      = 0.0f;
            shift_cooldown_s_ = 1.20f;
            out_events |= kExhaustEvtUpshift;
            ESP_LOGI(TAG, "DCT UPSHIFT -> Gear %u (RPM=%.0f)", gear_, rpm_);
        }
    } else {
        peak_hold_s_ = 0.0f;
    }

    // 3. Automatic downshift when RPM drops low (with subtle rev-match blip on hard braking)
    if (gear_ > 1 && rpm_ < (sp.idle_rpm + 1150.0f) && throttle_ < 0.20f) {
        gear_--;
        if (long_g < -0.15f) {
            rpm_ = std::min(sp.redline_rpm * 0.65f, rpm_ + 1150.0f);  // Sport downshift rev-match!
            if (pop_cooldown_s_ <= 0.0f) {
                out_events |= kExhaustEvtBackfire;
                pop_cooldown_s_ = 0.75f;
            }
        }
    }

    // 4. Off-throttle Pop & Bang backfire + Turbo BOV detection
    bool sudden_lift = (prev_throttle_ - throttle_) > 0.06f && throttle_ < 0.20f;
    bool regen_drop  = (long_g < -0.12f) && (throttle_ < 0.10f);
    if ((sudden_lift || regen_drop) && rpm_ >= sp.pop_min_rpm && pop_cooldown_s_ <= 0.0f) {
        out_events |= kExhaustEvtBackfire;
        if (profile_ == ExhaustProfile::TurboPopBang) {
            out_events |= kExhaustEvtTurboBov;
        }
        pop_cooldown_s_ = (profile_ == ExhaustProfile::TurboPopBang) ? 0.55f : 0.95f;
        ESP_LOGI(TAG, "POP & BANG! RPM=%.0f long_g=%.2fG", rpm_, long_g);
    }

    prev_throttle_ = throttle_;

    // Subtle natural idle lope (+/- 28 RPM organic breathing)
    float t_sec = static_cast<float>(now_ms) * 0.001f;
    float lope  = (profile_ == ExhaustProfile::MuscleAmgV8 ? 36.0f : 22.0f) * std::sin(t_sec * 11.0f);
    float out_rpm = std::clamp(rpm_ + ((throttle_ < 0.08f) ? lope : 0.0f), sp.idle_rpm * 0.92f, sp.redline_rpm);

    last_snap_.active   = true;
    last_snap_.profile  = profile_;
    last_snap_.gear     = gear_;
    last_snap_.rpm      = out_rpm;
    last_snap_.redline  = sp.redline_rpm;
    last_snap_.throttle = throttle_;
    last_snap_.long_g   = long_g;
    last_snap_.lat_g    = lat_g;
    last_snap_.events   = out_events;
    last_snap_.seq      = ++seq_;
}

void CombatEngine::taskEntry(void* arg) {
    static_cast<CombatEngine*>(arg)->taskLoop();
}

void CombatEngine::taskLoop() {
    auto& imu = ImuBmi270::instance();
    int64_t prev_us          = esp_timer_get_time();
    int64_t last_idle_tx_ms  = 0;
    int64_t last_led_ms      = 0;
    uint32_t tick_count      = 0;

    while (true) {
        int64_t now_us = esp_timer_get_time();
        float dt_sec   = static_cast<float>(now_us - prev_us) * 1e-6f;
        prev_us        = now_us;
        int64_t now_ms = now_us / 1000;

        // Always keep IMU gravity tracker warm at 50Hz
        imu.update(dt_sec);
        ImuSample s = imu.latest();

        if (active_) {
            uint8_t evts = 0;
            updateVirtualEngine(dt_sec, s.valid ? s.long_g : 0.0f, s.valid ? s.lat_g : 0.0f, evts);

            // Feed live telemetry to Avatar UI (bottom electric RPM arc + angry eye intensity)
            float rpm_norm = std::clamp((last_snap_.rpm - 800.0f) / (last_snap_.redline - 800.0f), 0.0f, 1.0f);
            AvatarUi::instance().setCombatTelemetry(rpm_norm, last_snap_.throttle, (evts != 0));

            // Dynamic lava-red / amber body LEDs synced to RPM (capped safely in BoardHal)
            if (now_ms - last_led_ms >= 50) {
                last_led_ms = now_ms;
                if (evts & (kExhaustEvtIgnition | kExhaustEvtBackfire | kExhaustEvtUpshift)) {
                    BoardHal::instance().setRgbAll(255, 220, 180);  // Brief electric spark flash
                } else {
                    float pulse = 0.65f + 0.35f * std::sin(static_cast<float>(now_ms) * 0.006f);
                    uint8_t r   = static_cast<uint8_t>(110.0f + 145.0f * std::max(rpm_norm, pulse * 0.45f));
                    uint8_t g   = static_cast<uint8_t>(14.0f + 65.0f * rpm_norm * rpm_norm);
                    uint8_t b   = static_cast<uint8_t>(rpm_norm > 0.85f ? 30 : 0);
                    BoardHal::instance().setRgbAll(r, g, b);
                }
            }

            // Broadcast ESP-NOW every tick (~33Hz, skip every 3rd if needed, 50Hz is fine for 22B packet)
            if ((tick_count % 2) == 0 || evts != 0) {
                ExhaustPacket pkt = latestPacket();
                broadcastEspNow(pkt);
            }

            // Push to WebSocket (Plan B) at ~25Hz or immediately on discrete events
            if (telemetry_cb_ && ((tick_count % 2) == 0 || evts != 0)) {
                telemetry_cb_(last_snap_);
            }
        } else {
            last_snap_.active   = false;
            last_snap_.profile  = profile_;
            last_snap_.rpm      = specFor(profile_).idle_rpm;
            last_snap_.redline  = specFor(profile_).redline_rpm;
            last_snap_.throttle = 0.0f;
            last_snap_.long_g   = s.valid ? s.long_g : 0.0f;
            last_snap_.lat_g    = s.valid ? s.lat_g : 0.0f;
            last_snap_.events   = 0;

            // Gentle 2Hz standby heartbeat to ATOM Lite + WebSocket
            if (now_ms - last_idle_tx_ms >= 500) {
                last_idle_tx_ms = now_ms;
                last_snap_.seq  = ++seq_;
                ExhaustPacket pkt = latestPacket();
                broadcastEspNow(pkt);
                if (telemetry_cb_) {
                    telemetry_cb_(last_snap_);
                }
            }
        }

        ++tick_count;
        vTaskDelay(pdMS_TO_TICKS(20));  // 50 Hz loop
    }
}
