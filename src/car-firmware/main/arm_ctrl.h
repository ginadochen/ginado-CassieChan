#pragma once

#include <cstdint>
#include "esp_err.h"

// ============================================================================
// Phase 3 Reserved Arm Controller Abstraction
// Hardware target: M5Stack Unit 8Servos (SKU: U165, I2C addr 0x25) on back Grove
//                  + 2x MG90S 180-deg micro servos (left & right cute arms)
// In Phase 2 (no arm attached), auto-probe cleanly enters no-op fallback mode.
// ============================================================================

enum class ArmPose {
    Relax = 0,       // Arms gently down by sides
    PointSky,        // Both arms raised high (sunroof)
    PointLeft,       // Left arm raised horizontally (driver window)
    PointRight,      // Right arm raised horizontally (passenger window)
    CoolFan,         // Alternating gentle fan motion (A/C)
    DanceBeatA,      // Left up, right mid (music beat even)
    DanceBeatB,      // Left mid, right up (music beat odd)
    ListenAttentive, // Slight attentive raise (head-touch research)
    CombatReady,     // Both arms raised forward in fierce battle stance
};

class IArmController {
public:
    virtual ~IArmController() = default;
    virtual esp_err_t init() = 0;
    virtual bool isConnected() const = 0;
    virtual void setAngles(uint8_t left_deg, uint8_t right_deg) = 0;
    virtual void performPose(ArmPose pose) = 0;
};

class Unit8ServosArmController : public IArmController {
public:
    static Unit8ServosArmController& instance();

    esp_err_t init() override;
    esp_err_t reprobe();
    void scanI2cBus();
    bool isConnected() const override { return connected_; }
    void setAngles(uint8_t left_deg, uint8_t right_deg) override;
    void performPose(ArmPose pose) override;
    uint8_t lastLeftAngle() const { return last_left_deg_; }
    uint8_t lastRightAngle() const { return last_right_deg_; }

private:
    Unit8ServosArmController() = default;

    esp_err_t setChannelServoMode(uint8_t ch);
    esp_err_t writeChannelAngle(uint8_t ch, uint8_t angle_deg);

    void* i2c_bus_         = nullptr;
    void* i2c_dev_         = nullptr;
    bool connected_        = false;
    ArmPose pose_          = ArmPose::Relax;
    uint8_t last_left_deg_  = 90;
    uint8_t last_right_deg_ = 90;
};
