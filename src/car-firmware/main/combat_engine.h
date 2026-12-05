#pragma once

#include <cstdint>
#include "esp_err.h"
#include "exhaust_proto.h"

struct CombatTelemetry {
    bool           active   = false;
    ExhaustProfile profile  = ExhaustProfile::FerrariV12;
    uint8_t        gear     = 1;
    float          rpm      = 850.0f;
    float          redline  = 8800.0f;
    float          throttle = 0.0f;   // 0..1
    float          long_g   = 0.0f;   // Vehicle forward G
    float          lat_g    = 0.0f;   // Vehicle lateral G
    uint8_t        events   = 0;      // ExhaustEventBits (transient edge triggers)
    uint32_t       seq      = 0;
};

class CombatEngine {
public:
    static CombatEngine& instance();

    esp_err_t init();

    void enterCombat();
    void exitCombat();
    bool isActive() const { return active_; }

    void setProfile(ExhaustProfile profile);
    ExhaustProfile profile() const { return profile_; }

    // Manual desktop simulation (auto-expires after hold_ms, 0 = cancel manual override)
    void setManualThrottle(float throttle_0_1, uint32_t hold_ms = 2500);
    void triggerManualPop();

    // Update at ~50Hz; outputs latest packet & broadcasts via ESP-NOW
    CombatTelemetry snapshot() const { return last_snap_; }
    ExhaustPacket   latestPacket() const;

    // Optional callback invoked at ~30Hz for WebSocket push (Plan B)
    using TelemetryCb = void (*)(const CombatTelemetry& t);
    void setTelemetryCallback(TelemetryCb cb) { telemetry_cb_ = cb; }

private:
    CombatEngine() = default;

    static void taskEntry(void* arg);
    void taskLoop();
    void initEspNow();
    void broadcastEspNow(const ExhaustPacket& pkt);
    void updateVirtualEngine(float dt_sec, float long_g, float lat_g, uint8_t& out_events);

    volatile bool           active_       = false;
    volatile ExhaustProfile profile_      = ExhaustProfile::FerrariV12;
    volatile bool           espnow_ready_ = false;

    // Virtual engine state
    float    rpm_               = 850.0f;
    uint8_t  gear_              = 1;
    float    throttle_          = 0.0f;
    float    prev_throttle_     = 0.0f;
    float    peak_hold_s_       = 0.0f;
    float    shift_cooldown_s_  = 0.0f;
    float    pop_cooldown_s_    = 0.0f;
    uint8_t  pending_events_    = 0;
    uint32_t seq_               = 0;

    // Desktop manual simulation state
    volatile float   manual_throttle_ = -1.0f;
    volatile int64_t manual_until_ms_ = 0;

    CombatTelemetry last_snap_{};
    TelemetryCb     telemetry_cb_ = nullptr;
};
