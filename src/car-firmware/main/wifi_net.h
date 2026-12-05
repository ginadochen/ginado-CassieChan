#pragma once

#include <cstddef>
#include <string>
#include <vector>
#include "esp_err.h"
#include "esp_timer.h"

class WifiNet {
public:
    static WifiNet& instance();

    esp_err_t init();
    bool isConnected() const { return connected_; }
    std::string ipAddress() const;
    std::string currentSsid() const { return ssid_; }

    // Runtime credential override stored in NVS (takes effect immediately without reflashing)
    esp_err_t setCredentials(const std::string& ssid, const std::string& password);

private:
    struct WifiCred {
        std::string ssid;
        std::string password;
    };

    WifiNet() = default;

    static void eventHandler(void* arg, const char* base, int32_t id, void* data);
    static void retryTimerCb(void* arg);
    void applyActiveConfig();
    void scheduleRetry(uint64_t delay_ms);
    void connectInternal();

    std::vector<WifiCred> creds_;
    size_t                active_idx_    = 0;
    int                   fail_count_    = 0;
    volatile bool         manual_switch_ = false;
    esp_timer_handle_t    retry_timer_   = nullptr;

    std::string   ssid_;
    std::string   password_;
    std::string   ip_str_;
    volatile bool connected_ = false;
    bool          started_   = false;
};
