#pragma once

#include "combat_engine.h"
#include "esp_err.h"

class ExhaustWebServer {
public:
    static ExhaustWebServer& instance();

    // Start HTTP + WebSocket server on port 80 (Plan B car/phone browser exhaust synth)
    esp_err_t start();

    // Push live combat telemetry to all connected WebSocket clients
    void broadcastTelemetry(const CombatTelemetry& t);

    // Callback hooks into main.cpp state machine
    using CombatToggleCb = void (*)(bool enter);
    void setCombatToggleCallback(CombatToggleCb cb) { toggle_cb_ = cb; }

private:
    ExhaustWebServer() = default;

    void* server_             = nullptr;
    CombatToggleCb toggle_cb_ = nullptr;
};
