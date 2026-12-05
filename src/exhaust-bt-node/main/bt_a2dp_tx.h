#pragma once

#include <cstdint>
#include <string>
#include "esp_err.h"

class ExhaustSynth;
class VoiceStreamPlayer;

enum class BtAudioState {
    Disconnected = 0,
    Scanning,
    Connecting,
    Connected,
    Streaming,
};

class BtA2dpTx {
public:
    using PauseCb = void (*)();

    static BtA2dpTx& instance();

    void      setPauseCallback(PauseCb cb);
    esp_err_t init(ExhaustSynth* synth, VoiceStreamPlayer* voice = nullptr);

    // Periodic housekeeping called from main loop (~30ms):
    // - Enforces Smartphone CoD + EIR UUIDs after async profile initialization
    // - Auto-scans for Li Auto head units when unpaired, or auto-retries saved peer MAC
    // - Auto-bridges A2DP Source after HFP-AG SLC connects from car head unit
    // - Re-starts A2DP media stream if car suspended it and audio is now active
    void tick(int64_t now_ms, bool want_audio);

    // Start classic BT inquiry to find a head unit whose name contains `name_filter`.
    // Empty string prints all discovered devices (or uses built-in Li Auto auto-match if auto_car=true).
    void startScan(const std::string& name_filter = "", bool auto_car = false);

    // Connect directly to a 6-byte BT MAC address (and persist to NVS)
    void connectMac(const uint8_t bda[6]);

    // Save a target BT name substring to NVS for auto-scan/connect on boot
    void setTargetName(const std::string& name_substr);

    // Clear saved peer MAC & Bluedroid bond keys, re-enter discoverable + auto-scan pairing mode
    void resetPairing();

    BtAudioState state() const { return state_; }
    bool         hfpConnected() const { return hfp_connected_; }
    uint32_t     codHex() const;
    std::string  targetName() const { return target_name_; }
    bool         hasSavedPeer() const { return has_saved_bda_; }

private:
    BtA2dpTx() = default;
    void loadNvs();
    void savePeerMac(const uint8_t bda[6]);

    volatile BtAudioState state_         = BtAudioState::Disconnected;
    volatile bool         hfp_connected_ = false;
    ExhaustSynth*         synth_         = nullptr;
    VoiceStreamPlayer*    voice_         = nullptr;
    uint8_t               saved_bda_[6]  = {};
    bool                  has_saved_bda_ = false;
    std::string           target_name_;
};
