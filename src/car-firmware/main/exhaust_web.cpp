#include "exhaust_web.h"
#include "imu_bmi270.h"

#include <cstdio>
#include <cstring>
#include "cJSON.h"
#include "esp_http_server.h"
#include "esp_log.h"

static const char* TAG = "ExhaustWeb";

extern const uint8_t exhaust_cockpit_html_start[] asm("_binary_exhaust_cockpit_html_start");
extern const uint8_t exhaust_cockpit_html_end[] asm("_binary_exhaust_cockpit_html_end");
extern const uint8_t exhaust_samples_js_start[] asm("_binary_exhaust_samples_js_start");
extern const uint8_t exhaust_samples_js_end[] asm("_binary_exhaust_samples_js_end");
extern const uint8_t ferrari812_bank_js_start[] asm("_binary_ferrari812_bank_js_start");
extern const uint8_t ferrari812_bank_js_end[] asm("_binary_ferrari812_bank_js_end");
extern const uint8_t gt3_bank_js_start[] asm("_binary_gt3_bank_js_start");
extern const uint8_t gt3_bank_js_end[] asm("_binary_gt3_bank_js_end");
extern const uint8_t amgv8_bank_js_start[] asm("_binary_amgv8_bank_js_start");
extern const uint8_t amgv8_bank_js_end[] asm("_binary_amgv8_bank_js_end");
extern const uint8_t golfr_bank_js_start[] asm("_binary_golfr_bank_js_start");
extern const uint8_t golfr_bank_js_end[] asm("_binary_golfr_bank_js_end");

namespace {

constexpr int kMaxWsClients = 4;
int s_ws_fds[kMaxWsClients] = {-1, -1, -1, -1};
ExhaustWebServer::CombatToggleCb s_toggle_cb = nullptr;

void trackWsClient(int fd) {
    for (int i = 0; i < kMaxWsClients; ++i) {
        if (s_ws_fds[i] == fd) return;
    }
    for (int i = 0; i < kMaxWsClients; ++i) {
        if (s_ws_fds[i] < 0) {
            s_ws_fds[i] = fd;
            ESP_LOGI(TAG, "WebSocket client connected (fd=%d)", fd);
            return;
        }
    }
    // Overwrite oldest slot
    s_ws_fds[0] = fd;
}

void removeWsClient(int fd) {
    for (int i = 0; i < kMaxWsClients; ++i) {
        if (s_ws_fds[i] == fd) s_ws_fds[i] = -1;
    }
}

esp_err_t indexGetHandler(httpd_req_t* req) {
    const size_t len = static_cast<size_t>(exhaust_cockpit_html_end - exhaust_cockpit_html_start);
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    return httpd_resp_send(req, reinterpret_cast<const char*>(exhaust_cockpit_html_start), static_cast<ssize_t>(len));
}

esp_err_t samplesJsGetHandler(httpd_req_t* req) {
    const size_t len = static_cast<size_t>(exhaust_samples_js_end - exhaust_samples_js_start);
    httpd_resp_set_type(req, "application/javascript; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "max-age=86400");
    return httpd_resp_send(req, reinterpret_cast<const char*>(exhaust_samples_js_start), static_cast<ssize_t>(len));
}

esp_err_t f812BankJsGetHandler(httpd_req_t* req) {
    const size_t len = static_cast<size_t>(ferrari812_bank_js_end - ferrari812_bank_js_start);
    httpd_resp_set_type(req, "application/javascript; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "max-age=86400");
    return httpd_resp_send(req, reinterpret_cast<const char*>(ferrari812_bank_js_start), static_cast<ssize_t>(len));
}

esp_err_t gt3BankJsGetHandler(httpd_req_t* req) {
    const size_t len = static_cast<size_t>(gt3_bank_js_end - gt3_bank_js_start);
    httpd_resp_set_type(req, "application/javascript; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "max-age=86400");
    return httpd_resp_send(req, reinterpret_cast<const char*>(gt3_bank_js_start), static_cast<ssize_t>(len));
}

esp_err_t amgv8BankJsGetHandler(httpd_req_t* req) {
    const size_t len = static_cast<size_t>(amgv8_bank_js_end - amgv8_bank_js_start);
    httpd_resp_set_type(req, "application/javascript; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "max-age=86400");
    return httpd_resp_send(req, reinterpret_cast<const char*>(amgv8_bank_js_start), static_cast<ssize_t>(len));
}

esp_err_t golfrBankJsGetHandler(httpd_req_t* req) {
    const size_t len = static_cast<size_t>(golfr_bank_js_end - golfr_bank_js_start);
    httpd_resp_set_type(req, "application/javascript; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "max-age=86400");
    return httpd_resp_send(req, reinterpret_cast<const char*>(golfr_bank_js_start), static_cast<ssize_t>(len));
}

void handleClientJson(const char* payload) {
    cJSON* root = cJSON_Parse(payload);
    if (!root) return;

    cJSON* cmd = cJSON_GetObjectItem(root, "cmd");
    if (cJSON_IsString(cmd) && cmd->valuestring) {
        const char* c = cmd->valuestring;
        if (std::strcmp(c, "combat") == 0) {
            if (s_toggle_cb) s_toggle_cb(true);
            else CombatEngine::instance().enterCombat();
        } else if (std::strcmp(c, "exit") == 0) {
            if (s_toggle_cb) s_toggle_cb(false);
            else CombatEngine::instance().exitCombat();
        } else if (std::strcmp(c, "profile") == 0) {
            cJSON* v = cJSON_GetObjectItem(root, "val");
            if (cJSON_IsNumber(v)) {
                CombatEngine::instance().setProfile(static_cast<ExhaustProfile>(v->valueint));
            }
        } else if (std::strcmp(c, "gas") == 0) {
            cJSON* v = cJSON_GetObjectItem(root, "val");
            if (cJSON_IsNumber(v)) {
                int pct = v->valueint;
                if (pct <= 0) {
                    CombatEngine::instance().setManualThrottle(0.0f, 0);
                } else {
                    CombatEngine::instance().setManualThrottle(static_cast<float>(pct) / 100.0f, 600);
                }
            }
        } else if (std::strcmp(c, "pop") == 0) {
            CombatEngine::instance().triggerManualPop();
        } else if (std::strcmp(c, "tare") == 0) {
            ImuBmi270::instance().tare();
        } else if (std::strcmp(c, "flip_axis") == 0) {
            ImuBmi270::instance().flipForwardAxis(true);
        }
    }
    cJSON_Delete(root);
}

esp_err_t wsHandler(httpd_req_t* req) {
    if (req->method == HTTP_GET) {
        trackWsClient(httpd_req_to_sockfd(req));
        return ESP_OK;
    }

    httpd_ws_frame_t pkt = {};
    pkt.type             = HTTPD_WS_TYPE_TEXT;
    esp_err_t err        = httpd_ws_recv_frame(req, &pkt, 0);
    if (err != ESP_OK) return err;

    if (pkt.len > 0 && pkt.len < 256) {
        char buf[256] = {};
        pkt.payload   = reinterpret_cast<uint8_t*>(buf);
        err           = httpd_ws_recv_frame(req, &pkt, pkt.len);
        if (err == ESP_OK && pkt.type == HTTPD_WS_TYPE_TEXT) {
            buf[pkt.len] = '\0';
            handleClientJson(buf);
        }
    }
    return ESP_OK;
}

}  // namespace

ExhaustWebServer& ExhaustWebServer::instance() {
    static ExhaustWebServer inst;
    return inst;
}

esp_err_t ExhaustWebServer::start() {
    if (server_) return ESP_OK;
    s_toggle_cb = toggle_cb_;

    httpd_config_t cfg   = HTTPD_DEFAULT_CONFIG();
    cfg.max_open_sockets = 6;
    cfg.lru_purge_enable = true;
    cfg.stack_size       = 4096;

    httpd_handle_t srv = nullptr;
    esp_err_t err      = httpd_start(&srv, &cfg);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "httpd_start failed: %s", esp_err_to_name(err));
        return err;
    }

    httpd_uri_t uri_index = {};
    uri_index.uri         = "/";
    uri_index.method      = HTTP_GET;
    uri_index.handler     = indexGetHandler;
    httpd_register_uri_handler(srv, &uri_index);

    httpd_uri_t uri_samples = {};
    uri_samples.uri         = "/exhaust_samples.js";
    uri_samples.method      = HTTP_GET;
    uri_samples.handler     = samplesJsGetHandler;
    httpd_register_uri_handler(srv, &uri_samples);

    httpd_uri_t uri_f812 = {};
    uri_f812.uri         = "/ferrari812_bank.js";
    uri_f812.method      = HTTP_GET;
    uri_f812.handler     = f812BankJsGetHandler;
    httpd_register_uri_handler(srv, &uri_f812);

    httpd_uri_t uri_gt3 = {};
    uri_gt3.uri         = "/gt3_bank.js";
    uri_gt3.method      = HTTP_GET;
    uri_gt3.handler     = gt3BankJsGetHandler;
    httpd_register_uri_handler(srv, &uri_gt3);

    httpd_uri_t uri_amgv8 = {};
    uri_amgv8.uri         = "/amgv8_bank.js";
    uri_amgv8.method      = HTTP_GET;
    uri_amgv8.handler     = amgv8BankJsGetHandler;
    httpd_register_uri_handler(srv, &uri_amgv8);

    httpd_uri_t uri_golfr = {};
    uri_golfr.uri         = "/golfr_bank.js";
    uri_golfr.method      = HTTP_GET;
    uri_golfr.handler     = golfrBankJsGetHandler;
    httpd_register_uri_handler(srv, &uri_golfr);

    httpd_uri_t uri_ws = {};
    uri_ws.uri         = "/ws/exhaust";
    uri_ws.method      = HTTP_GET;
    uri_ws.handler     = wsHandler;
    uri_ws.is_websocket = true;
    httpd_register_uri_handler(srv, &uri_ws);

    server_ = srv;
    ESP_LOGI(TAG, "Plan-B Exhaust Cockpit Web Server started on port 80 (http://<IP>/ & http://192.168.4.1/)");
    return ESP_OK;
}

void ExhaustWebServer::broadcastTelemetry(const CombatTelemetry& t) {
    if (!server_) return;
    s_toggle_cb = toggle_cb_;

    bool any = false;
    for (int i = 0; i < kMaxWsClients; ++i) {
        if (s_ws_fds[i] >= 0) {
            any = true;
            break;
        }
    }
    if (!any) return;

    char json[160];
    int len = std::snprintf(
        json, sizeof(json), "{\"a\":%d,\"p\":%u,\"gr\":%u,\"rpm\":%d,\"rl\":%d,\"thr\":%d,\"g\":%d,\"ev\":%u}",
        t.active ? 1 : 0, static_cast<unsigned>(t.profile), static_cast<unsigned>(t.gear),
        static_cast<int>(t.rpm), static_cast<int>(t.redline), static_cast<int>(t.throttle * 100.0f),
        static_cast<int>(t.long_g * 1000.0f), static_cast<unsigned>(t.events));
    if (len <= 0) return;

    httpd_ws_frame_t frame = {};
    frame.type             = HTTPD_WS_TYPE_TEXT;
    frame.payload          = reinterpret_cast<uint8_t*>(json);
    frame.len              = static_cast<size_t>(len);

    auto srv = static_cast<httpd_handle_t>(server_);
    for (int i = 0; i < kMaxWsClients; ++i) {
        int fd = s_ws_fds[i];
        if (fd < 0) continue;
        if (httpd_ws_get_fd_info(srv, fd) != HTTPD_WS_CLIENT_WEBSOCKET) {
            removeWsClient(fd);
            continue;
        }
        esp_err_t err = httpd_ws_send_frame_async(srv, fd, &frame);
        if (err != ESP_OK) {
            removeWsClient(fd);
        }
    }
}
