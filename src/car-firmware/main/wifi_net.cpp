#include "wifi_net.h"
#include "avatar_ui.h"
#include "config_loader.h"

#include <cstring>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

static const char* TAG = "WifiNet";

namespace {

std::string readNvsStr(const char* key, const char* fallback) {
    nvs_handle_t h;
    if (nvs_open("car_wifi", NVS_READONLY, &h) != ESP_OK) return fallback ? fallback : "";
    size_t len = 0;
    if (nvs_get_str(h, key, nullptr, &len) != ESP_OK || len <= 1) {
        nvs_close(h);
        return fallback ? fallback : "";
    }
    std::string out(len - 1, '\0');
    nvs_get_str(h, key, out.data(), &len);
    nvs_close(h);
    return out;
}

}  // namespace

WifiNet& WifiNet::instance() {
    static WifiNet inst;
    return inst;
}

void WifiNet::applyActiveConfig() {
    if (creds_.empty()) return;
    if (active_idx_ >= creds_.size()) active_idx_ = 0;

    ssid_     = creds_[active_idx_].ssid;
    password_ = creds_[active_idx_].password;

    wifi_config_t wcfg = {};
    std::strncpy(reinterpret_cast<char*>(wcfg.sta.ssid), ssid_.c_str(), sizeof(wcfg.sta.ssid) - 1);
    std::strncpy(reinterpret_cast<char*>(wcfg.sta.password), password_.c_str(), sizeof(wcfg.sta.password) - 1);
    wcfg.sta.threshold.authmode = password_.empty() ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA2_PSK;
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wcfg));
}

void WifiNet::scheduleRetry(uint64_t delay_ms) {
    if (!retry_timer_) return;
    esp_timer_stop(retry_timer_);
    esp_timer_start_once(retry_timer_, delay_ms * 1000ULL);
}

void WifiNet::retryTimerCb(void* arg) {
    auto* self = static_cast<WifiNet*>(arg);
    if (!self || self->connected_ || self->creds_.empty()) return;
    self->applyActiveConfig();
    ESP_LOGI(TAG, "Connecting STA to '%s' (%u/%u)...", self->ssid_.c_str(),
             static_cast<unsigned>(self->active_idx_ + 1), static_cast<unsigned>(self->creds_.size()));
    esp_wifi_connect();
}

void WifiNet::eventHandler(void* arg, esp_event_base_t base, int32_t id, void* data) {
    auto* self = static_cast<WifiNet*>(arg);
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        if (!self->creds_.empty()) {
            esp_wifi_connect();
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        self->connected_ = false;
        self->ip_str_.clear();
        AvatarUi::instance().setWifiConnected(false);

        if (self->manual_switch_ || self->creds_.empty()) {
            return;
        }

        uint8_t reason = data ? static_cast<const wifi_event_sta_disconnected_t*>(data)->reason : 0;
        self->fail_count_++;

        bool should_failover =
            (self->creds_.size() > 1) && (reason == WIFI_REASON_NO_AP_FOUND || self->fail_count_ >= 2);
        if (should_failover) {
            std::string prev_ssid = self->ssid_;
            self->active_idx_     = (self->active_idx_ + 1) % self->creds_.size();
            self->fail_count_     = 0;
            self->ssid_           = self->creds_[self->active_idx_].ssid;
            self->password_       = self->creds_[self->active_idx_].password;
            ESP_LOGW(TAG, "WiFi '%s' unavailable (reason=%u) -> switching to '%s'", prev_ssid.c_str(), reason,
                     self->ssid_.c_str());
            self->scheduleRetry(1200);
        } else {
            ESP_LOGW(TAG, "WiFi '%s' disconnected (reason=%u, retry #%d)...", self->ssid_.c_str(), reason,
                     self->fail_count_);
            self->scheduleRetry(3500);
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        if (self->retry_timer_) {
            esp_timer_stop(self->retry_timer_);
        }
        auto* evt = static_cast<ip_event_got_ip_t*>(data);
        char buf[20];
        snprintf(buf, sizeof(buf), IPSTR, IP2STR(&evt->ip_info.ip));
        self->ip_str_     = buf;
        self->connected_  = true;
        self->fail_count_ = 0;
        AvatarUi::instance().setWifiConnected(true);
        ESP_LOGI(TAG, "WiFi connected! SSID='%s' IP=%s (Plan-B Cockpit: http://%s/)", self->ssid_.c_str(), buf, buf);
    }
}

esp_err_t WifiNet::init() {
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
    esp_netif_create_default_wifi_ap();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    esp_timer_create_args_t targs = {};
    targs.callback                = &WifiNet::retryTimerCb;
    targs.arg                     = this;
    targs.name                    = "wifi_retry";
    ESP_ERROR_CHECK(esp_timer_create(&targs, &retry_timer_));

    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &WifiNet::eventHandler, this));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &WifiNet::eventHandler, this));

    // Build ordered credential list:
    //   1. Primary Wi-Fi (CAR_WIFI_SSID from local_config.h, or NVS if primary is empty)
    //   2. Fallback Wi-Fi (CAR_WIFI_FALLBACK_SSID from local_config.h, e.g. car phone hotspot)
    creds_.clear();
    std::string primary_ssid = CAR_WIFI_SSID;
    std::string primary_pass = CAR_WIFI_PASSWORD;
    if (primary_ssid.empty()) {
        primary_ssid = readNvsStr("ssid", "");
        primary_pass = readNvsStr("pass", "");
    }
    if (!primary_ssid.empty()) {
        creds_.push_back({primary_ssid, primary_pass});
    }

    std::string fallback_ssid = CAR_WIFI_FALLBACK_SSID;
    std::string fallback_pass = CAR_WIFI_FALLBACK_PASSWORD;
    if (!fallback_ssid.empty() && fallback_ssid != primary_ssid) {
        creds_.push_back({fallback_ssid, fallback_pass});
    }
    active_idx_ = 0;
    fail_count_ = 0;

    // APSTA mode: keeps STA for cloud research + SoftAP "XiaoGe-Combat" (192.168.4.1) & ESP-NOW always ready offline!
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));  // Low latency for voice upload, WebSocket & ESP-NOW

    wifi_config_t ap_cfg = {};
    std::strncpy(reinterpret_cast<char*>(ap_cfg.ap.ssid), "XiaoGe-Combat", sizeof(ap_cfg.ap.ssid) - 1);
    std::strncpy(reinterpret_cast<char*>(ap_cfg.ap.password), "88888888", sizeof(ap_cfg.ap.password) - 1);
    ap_cfg.ap.ssid_len       = static_cast<uint8_t>(std::strlen("XiaoGe-Combat"));
    ap_cfg.ap.channel        = 1;
    ap_cfg.ap.max_connection = 4;
    ap_cfg.ap.authmode       = WIFI_AUTH_WPA2_PSK;
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap_cfg));

    connectInternal();
    return ESP_OK;
}

void WifiNet::connectInternal() {
    if (!creds_.empty()) {
        applyActiveConfig();
    } else {
        ESP_LOGI(TAG, "No STA WiFi configured; SoftAP 'XiaoGe-Combat' (192.168.4.1) & ESP-NOW active");
    }

    if (!started_) {
        ESP_ERROR_CHECK(esp_wifi_start());
        started_ = true;
    } else if (!creds_.empty()) {
        if (retry_timer_) esp_timer_stop(retry_timer_);
        manual_switch_ = true;
        esp_wifi_disconnect();
        vTaskDelay(pdMS_TO_TICKS(100));
        manual_switch_ = false;
        applyActiveConfig();
        esp_wifi_connect();
    }
    if (!creds_.empty()) {
        ESP_LOGI(TAG, "Connecting STA to '%s' (%u configured network%s; SoftAP 'XiaoGe-Combat' ready at 192.168.4.1)...",
                 ssid_.c_str(), static_cast<unsigned>(creds_.size()), creds_.size() > 1 ? "s" : "");
    }
}

esp_err_t WifiNet::setCredentials(const std::string& ssid, const std::string& password) {
    nvs_handle_t h;
    if (nvs_open("car_wifi", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_str(h, "ssid", ssid.c_str());
        nvs_set_str(h, "pass", password.c_str());
        nvs_commit(h);
        nvs_close(h);
    }
    if (creds_.empty()) {
        creds_.push_back({ssid, password});
    } else {
        creds_[0] = {ssid, password};
    }
    active_idx_ = 0;
    fail_count_ = 0;
    connectInternal();
    return ESP_OK;
}

std::string WifiNet::ipAddress() const {
    return ip_str_;
}
