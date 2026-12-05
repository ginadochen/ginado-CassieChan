#include "bt_a2dp_tx.h"
#include "exhaust_synth.h"
#include "voice_stream.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include "esp_a2dp_api.h"
#include "esp_avrc_api.h"
#include "esp_bt.h"
#include "esp_bt_device.h"
#include "esp_bt_main.h"
#include "esp_gap_bt_api.h"
#include "esp_hf_ag_api.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"

static const char* TAG = "BtA2dpTx";

namespace {

// Built-in Li Auto head-unit name keywords (generic, no personal identifiers)
constexpr const char* kDefaultCarKeywords[] = {
    "\xE7\x90\x86\xE6\x83\xB3",  // "理想" (UTF-8)
    "li auto",
    "lixiang",
    "li l8",
    "li l7",
    "li l9",
    "li mega",
    "li l6",
};

ExhaustSynth*          s_synth              = nullptr;
VoiceStreamPlayer*     s_voice              = nullptr;
BtA2dpTx::PauseCb      s_pause_cb           = nullptr;
volatile BtAudioState* s_state_ptr          = nullptr;
volatile bool*         s_hfp_conn_ptr       = nullptr;
std::string            s_scan_filter;
bool                   s_auto_connect       = false;
bool                   s_auto_car_mode      = false;
uint8_t                s_peer_bda[6]        = {};
bool                   s_has_peer_bda       = false;
volatile int64_t       s_pending_a2dp_ms    = 0;  // Deferred A2DP connect after car opens HFP-AG SLC first
int64_t                s_last_resume_ms     = 0;
volatile bool          s_identity_verified  = false;
int64_t                s_last_auto_scan_ms  = 0;
int64_t                s_last_reconn_ms     = 0;
uint8_t                s_matched_bda[6]     = {};
volatile int64_t       s_matched_connect_ms = 0;  // Deferred connect after cancel_discovery settles
int                    s_rmt_name_budget    = 0;

std::string toLowerCopy(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        if (static_cast<unsigned char>(c) < 128) {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
    }
    return out;
}

void formatBda(const uint8_t bda[6], char out[18]) {
    std::snprintf(out, 18, "%02X:%02X:%02X:%02X:%02X:%02X", bda[0], bda[1], bda[2], bda[3], bda[4], bda[5]);
}

uint32_t packCod(const esp_bt_cod_t& cod) {
    return (static_cast<uint32_t>(cod.service) << ESP_BT_COD_SRVC_BIT_OFFSET) |
           (static_cast<uint32_t>(cod.major) << ESP_BT_COD_MAJOR_DEV_BIT_OFFSET) |
           (static_cast<uint32_t>(cod.minor) << ESP_BT_COD_MINOR_DEV_BIT_OFFSET);
}

// Must be called AFTER A2DP/AVRCP/HFP profiles finish initializing, otherwise Bluedroid overwrites CoD!
void applySmartphoneIdentity(const char* reason) {
    esp_bt_cod_t cod = {};
    cod.major        = ESP_BT_COD_MAJOR_DEV_PHONE;  // 0x02: Phone
    cod.minor        = 0x03;                        // 0x03: Smartphone
    cod.service      = ESP_BT_COD_SRVC_AUDIO | ESP_BT_COD_SRVC_TELEPHONY | ESP_BT_COD_SRVC_RENDERING |
                       ESP_BT_COD_SRVC_CAPTURING;
    esp_err_t e1 = esp_bt_gap_set_cod(cod, ESP_BT_INIT_COD);

    esp_bt_eir_data_t eir = {};
    eir.fec_required      = true;
    eir.include_txpower   = true;
    eir.include_uuid      = true;  // Critical: include A2DP-SRC / AVRCP-TG / HFP-AG UUIDs in EIR!
    eir.include_name      = true;
    esp_err_t e2          = esp_bt_gap_config_eir_data(&eir);

    esp_bt_gap_set_scan_mode(ESP_BT_CONNECTABLE, ESP_BT_GENERAL_DISCOVERABLE);
    ESP_LOGI(TAG, "Applied Smartphone CoD=0x%06lx + EIR(uuid=1,name=1) [%s] (err=%d/%d)",
             static_cast<unsigned long>(packCod(cod)), reason, static_cast<int>(e1), static_cast<int>(e2));
}

bool extractEirName(uint8_t* eir, char* out_name, size_t max_len) {
    if (!eir || !out_name || max_len == 0) return false;
    uint8_t len = 0;
    uint8_t* p  = esp_bt_gap_resolve_eir_data(eir, ESP_BT_EIR_TYPE_CMPL_LOCAL_NAME, &len);
    if (!p) {
        p = esp_bt_gap_resolve_eir_data(eir, ESP_BT_EIR_TYPE_SHORT_LOCAL_NAME, &len);
    }
    if (!p || len == 0) return false;
    size_t n = std::min<size_t>(len, max_len - 1);
    std::memcpy(out_name, p, n);
    out_name[n] = '\0';
    return true;
}

bool matchesTargetName(const char* dev_name) {
    if (!dev_name || dev_name[0] == '\0') return false;
    std::string low_dev = toLowerCopy(dev_name);

    if (!s_scan_filter.empty()) {
        std::string low_flt = toLowerCopy(s_scan_filter);
        return low_dev.find(low_flt) != std::string::npos;
    }

    if (s_auto_car_mode) {
        for (const char* kw : kDefaultCarKeywords) {
            if (low_dev.find(kw) != std::string::npos) {
                return true;
            }
        }
    }
    return false;
}

void checkAndScheduleMatch(const uint8_t bda[6], const char* dev_name) {
    if (!s_auto_connect || s_matched_connect_ms > 0) return;
    if (!matchesTargetName(dev_name)) return;

    char mac[18];
    formatBda(bda, mac);
    ESP_LOGI(TAG, ">>> Matched car/target '%s' [%s] -> stopping scan & initiating pairing!", dev_name, mac);
    s_auto_connect = false;
    std::memcpy(s_matched_bda, bda, 6);
    s_matched_connect_ms = (esp_timer_get_time() / 1000) + 500;
    esp_bt_gap_cancel_discovery();
}

int32_t a2dpAudioDataCb(uint8_t* data, int32_t len) {
    if (!data || len <= 0) return 0;
    if (s_voice && s_voice->isActive()) {
        return s_voice->renderStereoPcm(data, len);
    }
    if (!s_synth) {
        std::memset(data, 0, static_cast<size_t>(len));
        return len;
    }
    return s_synth->renderStereoPcm(data, len);
}

void gapCb(esp_bt_gap_cb_event_t event, esp_bt_gap_cb_param_t* param) {
    switch (event) {
        case ESP_BT_GAP_DISC_RES_EVT: {
            char mac[18];
            formatBda(param->disc_res.bda, mac);
            char dev_name[96] = {};
            uint32_t cod_val  = 0;
            for (int i = 0; i < param->disc_res.num_prop; ++i) {
                auto& prop = param->disc_res.prop[i];
                if (prop.type == ESP_BT_GAP_DEV_PROP_EIR && prop.val) {
                    extractEirName(static_cast<uint8_t*>(prop.val), dev_name, sizeof(dev_name));
                } else if (prop.type == ESP_BT_GAP_DEV_PROP_BDNAME && prop.val && dev_name[0] == '\0') {
                    size_t n = std::min<size_t>(prop.len, sizeof(dev_name) - 1);
                    std::memcpy(dev_name, prop.val, n);
                    dev_name[n] = '\0';
                } else if (prop.type == ESP_BT_GAP_DEV_PROP_COD && prop.val && prop.len >= 4) {
                    cod_val = *static_cast<uint32_t*>(prop.val);
                }
            }
            if (dev_name[0] != '\0') {
                ESP_LOGI(TAG, "BT Found: [%s] '%s' (cod=0x%06lx)", mac, dev_name,
                         static_cast<unsigned long>(cod_val));
                checkAndScheduleMatch(param->disc_res.bda, dev_name);
            } else if (s_auto_connect && s_rmt_name_budget > 0) {
                // Car head units are typically Major=Audio/Video (4) and may omit UTF-8 name in EIR
                uint32_t major = esp_bt_gap_get_cod_major_dev(cod_val);
                if (major == ESP_BT_COD_MAJOR_DEV_AV || major == ESP_BT_COD_MAJOR_DEV_MISC || cod_val == 0) {
                    s_rmt_name_budget--;
                    ESP_LOGI(TAG, "BT Found (no EIR name, cod=0x%06lx): [%s] -> requesting remote name...",
                             static_cast<unsigned long>(cod_val), mac);
                    esp_bt_gap_read_remote_name(param->disc_res.bda);
                }
            }
            break;
        }

        case ESP_BT_GAP_READ_REMOTE_NAME_EVT: {
            if (param->read_rmt_name.stat == ESP_BT_STATUS_SUCCESS) {
                char mac[18];
                formatBda(param->read_rmt_name.bda, mac);
                const char* rname = reinterpret_cast<const char*>(param->read_rmt_name.rmt_name);
                ESP_LOGI(TAG, "BT Remote Name: [%s] '%s'", mac, rname);
                checkAndScheduleMatch(param->read_rmt_name.bda, rname);
            }
            break;
        }

        case ESP_BT_GAP_DISC_STATE_CHANGED_EVT:
            if (param->disc_st_chg.state == ESP_BT_GAP_DISCOVERY_STOPPED) {
                ESP_LOGI(TAG, "BT discovery stopped");
                if (s_state_ptr && *s_state_ptr == BtAudioState::Scanning) {
                    *s_state_ptr = BtAudioState::Disconnected;
                }
                esp_bt_gap_set_scan_mode(ESP_BT_CONNECTABLE, ESP_BT_GENERAL_DISCOVERABLE);
            }
            break;

        case ESP_BT_GAP_AUTH_CMPL_EVT:
            if (param->auth_cmpl.stat == ESP_BT_STATUS_SUCCESS) {
                char mac[18];
                formatBda(param->auth_cmpl.bda, mac);
                ESP_LOGI(TAG, "BT auth success: '%s' (%s)", param->auth_cmpl.device_name, mac);
            } else {
                ESP_LOGW(TAG, "BT auth failed, status=%d", param->auth_cmpl.stat);
            }
            break;

        case ESP_BT_GAP_CFM_REQ_EVT:
            // Auto-accept SSP numeric comparison (car head unit shows 6-digit confirm popup, user taps Pair)
            ESP_LOGI(TAG, "SSP numeric confirm (code=%06lu) -> auto-accepting",
                     static_cast<unsigned long>(param->cfm_req.num_val));
            esp_bt_gap_ssp_confirm_reply(param->cfm_req.bda, true);
            break;

        case ESP_BT_GAP_KEY_NOTIF_EVT:
            ESP_LOGI(TAG, "SSP passkey notif: %06lu", static_cast<unsigned long>(param->key_notif.passkey));
            break;

        case ESP_BT_GAP_PIN_REQ_EVT: {
            ESP_LOGI(TAG, "Legacy PIN request -> replying 0000");
            esp_bt_pin_code_t pin = {'0', '0', '0', '0'};
            esp_bt_gap_pin_reply(param->pin_req.bda, true, 4, pin);
            break;
        }

        case ESP_BT_GAP_ACL_CONN_CMPL_STAT_EVT: {
            char mac[18];
            formatBda(param->acl_conn_cmpl_stat.bda, mac);
            ESP_LOGI(TAG, "ACL connected: %s (stat=%d)", mac, param->acl_conn_cmpl_stat.stat);
            break;
        }

        case ESP_BT_GAP_ACL_DISCONN_CMPL_STAT_EVT: {
            char mac[18];
            formatBda(param->acl_disconn_cmpl_stat.bda, mac);
            ESP_LOGI(TAG, "ACL disconnected: %s (reason=0x%02x)", mac, param->acl_disconn_cmpl_stat.reason);
            break;
        }

        default:
            break;
    }
}

void avrcTgCb(esp_avrc_tg_cb_event_t event, esp_avrc_tg_cb_param_t* param) {
    switch (event) {
        case ESP_AVRC_TG_CONNECTION_STATE_EVT: {
            char mac[18];
            formatBda(param->conn_stat.remote_bda, mac);
            ESP_LOGI(TAG, "AVRCP-TG %s (%s)", param->conn_stat.connected ? "CONNECTED" : "disconnected", mac);
            break;
        }

        case ESP_AVRC_TG_REMOTE_FEATURES_EVT:
            ESP_LOGI(TAG, "AVRCP-TG remote features=0x%lx ct_flag=0x%x",
                     static_cast<unsigned long>(param->rmt_feats.feat_mask), param->rmt_feats.ct_feat_flag);
            break;

        case ESP_AVRC_TG_PASSTHROUGH_CMD_EVT:
            ESP_LOGI(TAG, "AVRCP-TG passthrough key=0x%02x state=%u", param->psth_cmd.key_code,
                     param->psth_cmd.key_state);
            if (param->psth_cmd.key_state == ESP_AVRC_PT_CMD_STATE_PRESSED) {
                if (param->psth_cmd.key_code == ESP_AVRC_PT_CMD_PLAY) {
                    if (s_state_ptr && *s_state_ptr == BtAudioState::Connected) {
                        esp_a2d_media_ctrl(ESP_A2D_MEDIA_CTRL_START);
                    }
                } else if (param->psth_cmd.key_code == ESP_AVRC_PT_CMD_PAUSE ||
                           param->psth_cmd.key_code == ESP_AVRC_PT_CMD_STOP) {
                    if (s_pause_cb) s_pause_cb();
                }
            }
            break;

        case ESP_AVRC_TG_REGISTER_NOTIFICATION_EVT: {
            esp_avrc_rn_param_t rn_param = {};
            if (param->reg_ntf.event_id == ESP_AVRC_RN_PLAY_STATUS_CHANGE) {
                rn_param.playback = ESP_AVRC_PLAYBACK_PLAYING;
                esp_avrc_tg_send_rn_rsp(ESP_AVRC_RN_PLAY_STATUS_CHANGE, ESP_AVRC_RN_RSP_INTERIM, &rn_param);
            } else if (param->reg_ntf.event_id == ESP_AVRC_RN_BATTERY_STATUS_CHANGE) {
                rn_param.batt = ESP_AVRC_BATT_FULL_CHARGE;
                esp_avrc_tg_send_rn_rsp(ESP_AVRC_RN_BATTERY_STATUS_CHANGE, ESP_AVRC_RN_RSP_INTERIM, &rn_param);
            }
            break;
        }

        case ESP_AVRC_TG_SET_ABSOLUTE_VOLUME_CMD_EVT:
            ESP_LOGI(TAG, "AVRCP-TG set absolute volume=%u", param->set_abs_vol.volume);
            break;

        case ESP_AVRC_TG_PROF_STATE_EVT:
            ESP_LOGI(TAG, "AVRCP-TG init state=%d", param->avrc_tg_init_stat.state);
            break;

        default:
            break;
    }
}

void hfAgCb(esp_hf_cb_event_t event, esp_hf_cb_param_t* param) {
    switch (event) {
        case ESP_HF_CONNECTION_STATE_EVT: {
            char mac[18];
            formatBda(param->conn_stat.remote_bda, mac);
            ESP_LOGI(TAG, "HFP-AG state=%d peer=%s (feat=0x%lx)", static_cast<int>(param->conn_stat.state), mac,
                     static_cast<unsigned long>(param->conn_stat.peer_feat));
            if (param->conn_stat.state == ESP_HF_CONNECTION_STATE_SLC_CONNECTED) {
                ESP_LOGI(TAG, ">>> HFP-AG SLC CONNECTED to car head unit %s!", mac);
                std::memcpy(s_peer_bda, param->conn_stat.remote_bda, 6);
                s_has_peer_bda = true;
                if (s_hfp_conn_ptr) *s_hfp_conn_ptr = true;
                if (s_state_ptr && *s_state_ptr != BtAudioState::Connected &&
                    *s_state_ptr != BtAudioState::Streaming && *s_state_ptr != BtAudioState::Connecting) {
                    s_pending_a2dp_ms = (esp_timer_get_time() / 1000) + 1200;
                }
            } else if (param->conn_stat.state == ESP_HF_CONNECTION_STATE_DISCONNECTED) {
                if (s_hfp_conn_ptr) *s_hfp_conn_ptr = false;
                s_pending_a2dp_ms = 0;
            }
            break;
        }

        case ESP_HF_CIND_RESPONSE_EVT:
            esp_hf_ag_cind_response(param->cind_rep.remote_addr, ESP_HF_CALL_STATUS_NO_CALLS,
                                    ESP_HF_CALL_SETUP_STATUS_IDLE, ESP_HF_NETWORK_STATE_AVAILABLE, 5,
                                    ESP_HF_ROAMING_STATUS_INACTIVE, 5, ESP_HF_CALL_HELD_STATUS_NONE);
            break;

        case ESP_HF_IND_UPDATE_EVT:
            esp_hf_ag_ciev_report(param->ind_upd.remote_addr, ESP_HF_IND_TYPE_CALL, ESP_HF_CALL_STATUS_NO_CALLS);
            esp_hf_ag_ciev_report(param->ind_upd.remote_addr, ESP_HF_IND_TYPE_CALLSETUP,
                                  ESP_HF_CALL_SETUP_STATUS_IDLE);
            esp_hf_ag_ciev_report(param->ind_upd.remote_addr, ESP_HF_IND_TYPE_SERVICE,
                                  ESP_HF_NETWORK_STATE_AVAILABLE);
            esp_hf_ag_ciev_report(param->ind_upd.remote_addr, ESP_HF_IND_TYPE_SIGNAL, 5);
            esp_hf_ag_ciev_report(param->ind_upd.remote_addr, ESP_HF_IND_TYPE_BATTCHG, 5);
            break;

        case ESP_HF_COPS_RESPONSE_EVT:
            esp_hf_ag_cops_response(param->cops_rep.remote_addr, const_cast<char*>("XiaoGe"));
            break;

        case ESP_HF_CLCC_RESPONSE_EVT:
            esp_hf_ag_clcc_response(param->clcc_rep.remote_addr, 0, ESP_HF_CURRENT_CALL_DIRECTION_OUTGOING,
                                    ESP_HF_CURRENT_CALL_STATUS_ACTIVE, ESP_HF_CURRENT_CALL_MODE_VOICE,
                                    ESP_HF_CURRENT_CALL_MPTY_TYPE_SINGLE, const_cast<char*>(""),
                                    ESP_HF_CALL_ADDR_TYPE_UNKNOWN);
            break;

        case ESP_HF_CNUM_RESPONSE_EVT:
            esp_hf_ag_cnum_response(s_peer_bda, const_cast<char*>("000000"), 129,
                                    ESP_HF_SUBSCRIBER_SERVICE_TYPE_VOICE);
            break;

        case ESP_HF_UNAT_RESPONSE_EVT:
            ESP_LOGI(TAG, "HFP-AG AT cmd: %s", param->unat_rep.unat ? param->unat_rep.unat : "");
            esp_hf_ag_unknown_at_send(param->unat_rep.remote_addr, nullptr);
            break;

        case ESP_HF_PROF_STATE_EVT:
            ESP_LOGI(TAG, "HFP-AG init state=%d", param->prof_stat.state);
            if (param->prof_stat.state == ESP_HF_INIT_SUCCESS) {
                applySmartphoneIdentity("after_hfp_init");
            }
            break;

        default:
            break;
    }
}

void a2dpCb(esp_a2d_cb_event_t event, esp_a2d_cb_param_t* param) {
    switch (event) {
        case ESP_A2D_PROF_STATE_EVT:
            ESP_LOGI(TAG, "A2DP-SRC init state=%d", param->a2d_prof_stat.init_state);
            if (param->a2d_prof_stat.init_state == ESP_A2D_INIT_SUCCESS) {
                applySmartphoneIdentity("after_a2dp_init");
            }
            break;

        case ESP_A2D_CONNECTION_STATE_EVT: {
            char mac[18];
            formatBda(param->conn_stat.remote_bda, mac);
            if (param->conn_stat.state == ESP_A2D_CONNECTION_STATE_CONNECTED) {
                ESP_LOGI(TAG, ">>> A2DP CONNECTED to car/speaker %s! Starting audio stream...", mac);
                std::memcpy(s_peer_bda, param->conn_stat.remote_bda, 6);
                s_has_peer_bda    = true;
                s_pending_a2dp_ms = 0;
                if (s_state_ptr) *s_state_ptr = BtAudioState::Connected;
                nvs_handle_t h;
                if (nvs_open("bt_exhaust", NVS_READWRITE, &h) == ESP_OK) {
                    nvs_set_blob(h, "peer_bda", s_peer_bda, 6);
                    nvs_commit(h);
                    nvs_close(h);
                }
                esp_a2d_media_ctrl(ESP_A2D_MEDIA_CTRL_CHECK_SRC_RDY);
            } else if (param->conn_stat.state == ESP_A2D_CONNECTION_STATE_DISCONNECTED) {
                ESP_LOGW(TAG, "<<< A2DP disconnected from %s (reason=%d)", mac, param->conn_stat.disc_rsn);
                if (s_state_ptr) *s_state_ptr = BtAudioState::Disconnected;
                esp_bt_gap_set_scan_mode(ESP_BT_CONNECTABLE, ESP_BT_GENERAL_DISCOVERABLE);
            } else if (param->conn_stat.state == ESP_A2D_CONNECTION_STATE_CONNECTING) {
                if (s_state_ptr) *s_state_ptr = BtAudioState::Connecting;
            }
            break;
        }

        case ESP_A2D_MEDIA_CTRL_ACK_EVT:
            if (param->media_ctrl_stat.cmd == ESP_A2D_MEDIA_CTRL_CHECK_SRC_RDY &&
                param->media_ctrl_stat.status == ESP_A2D_MEDIA_CTRL_ACK_SUCCESS) {
                ESP_LOGI(TAG, "A2DP source ready -> starting 44.1kHz stereo media stream");
                esp_a2d_media_ctrl(ESP_A2D_MEDIA_CTRL_START);
            } else if (param->media_ctrl_stat.cmd == ESP_A2D_MEDIA_CTRL_START &&
                       param->media_ctrl_stat.status == ESP_A2D_MEDIA_CTRL_ACK_SUCCESS) {
                ESP_LOGI(TAG, "A2DP media stream LIVE!");
                if (s_state_ptr) *s_state_ptr = BtAudioState::Streaming;
            }
            break;

        case ESP_A2D_AUDIO_STATE_EVT:
            if (param->audio_stat.state == ESP_A2D_AUDIO_STATE_STARTED) {
                if (s_state_ptr) *s_state_ptr = BtAudioState::Streaming;
            } else if (param->audio_stat.state == ESP_A2D_AUDIO_STATE_STOPPED ||
                       param->audio_stat.state == ESP_A2D_AUDIO_STATE_SUSPEND) {
                ESP_LOGI(TAG, "A2DP audio suspended/stopped by peer (state=%d)", param->audio_stat.state);
                if (s_state_ptr && *s_state_ptr == BtAudioState::Streaming) {
                    *s_state_ptr = BtAudioState::Connected;
                }
            }
            break;

        default:
            break;
    }
}

}  // namespace

BtA2dpTx& BtA2dpTx::instance() {
    static BtA2dpTx inst;
    return inst;
}

uint32_t BtA2dpTx::codHex() const {
    esp_bt_cod_t cod = {};
    if (esp_bt_gap_get_cod(&cod) != ESP_OK) return 0;
    return packCod(cod);
}

void BtA2dpTx::loadNvs() {
    nvs_handle_t h;
    if (nvs_open("bt_exhaust", NVS_READONLY, &h) != ESP_OK) return;

    size_t sz = sizeof(saved_bda_);
    if (nvs_get_blob(h, "peer_bda", saved_bda_, &sz) == ESP_OK && sz == 6) {
        has_saved_bda_ = true;
    }
    size_t len = 0;
    if (nvs_get_str(h, "tgt_name", nullptr, &len) == ESP_OK && len > 1) {
        target_name_.resize(len - 1);
        nvs_get_str(h, "tgt_name", target_name_.data(), &len);
    }
    nvs_close(h);
}

void BtA2dpTx::savePeerMac(const uint8_t bda[6]) {
    std::memcpy(saved_bda_, bda, 6);
    has_saved_bda_ = true;
    nvs_handle_t h;
    if (nvs_open("bt_exhaust", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_blob(h, "peer_bda", bda, 6);
        nvs_commit(h);
        nvs_close(h);
    }
}

void BtA2dpTx::setPauseCallback(PauseCb cb) {
    s_pause_cb = cb;
}

esp_err_t BtA2dpTx::init(ExhaustSynth* synth, VoiceStreamPlayer* voice) {
    synth_         = synth;
    voice_         = voice;
    s_synth        = synth;
    s_voice        = voice;
    s_state_ptr    = &state_;
    s_hfp_conn_ptr = &hfp_connected_;
    loadNvs();

    // Release unused BLE memory (we only use Classic BT + ESP-NOW)
    ESP_ERROR_CHECK(esp_bt_controller_mem_release(ESP_BT_MODE_BLE));

    esp_bt_controller_config_t bt_cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_bt_controller_init(&bt_cfg));
    ESP_ERROR_CHECK(esp_bt_controller_enable(ESP_BT_MODE_CLASSIC_BT));

    esp_bluedroid_config_t bluedroid_cfg = BT_BLUEDROID_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_bluedroid_init_with_cfg(&bluedroid_cfg));
    ESP_ERROR_CHECK(esp_bluedroid_enable());

    // 1. Clean alphanumeric device name (no hyphen/special chars that some car head units reject)
    esp_bt_gap_set_device_name("XiaoGeExhaust");
    esp_bt_gap_register_callback(gapCb);

    // DisplayYesNo SSP IO capability: negotiates MITM Numeric Comparison on car touchscreens (auto-accepted here)
    // and automatically falls back to Just Works on headless speakers.
    esp_bt_sp_param_t param_type = ESP_BT_SP_IOCAP_MODE;
    esp_bt_io_cap_t   iocap      = ESP_BT_IO_CAP_IO;
    esp_bt_gap_set_security_param(param_type, &iocap, sizeof(uint8_t));

    // 2. Init AVRCP Target BEFORE A2DP Source
    ESP_ERROR_CHECK(esp_avrc_tg_init());
    ESP_ERROR_CHECK(esp_avrc_tg_register_callback(avrcTgCb));

    esp_avrc_psth_bit_mask_t cmd_set = {};
    esp_avrc_psth_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_SET, &cmd_set, ESP_AVRC_PT_CMD_PLAY);
    esp_avrc_psth_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_SET, &cmd_set, ESP_AVRC_PT_CMD_PAUSE);
    esp_avrc_psth_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_SET, &cmd_set, ESP_AVRC_PT_CMD_STOP);
    esp_avrc_psth_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_SET, &cmd_set, ESP_AVRC_PT_CMD_FORWARD);
    esp_avrc_psth_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_SET, &cmd_set, ESP_AVRC_PT_CMD_BACKWARD);
    esp_avrc_tg_set_psth_cmd_filter(ESP_AVRC_PSTH_FILTER_SUPPORTED_CMD, &cmd_set);

    esp_avrc_rn_evt_cap_mask_t evt_set = {};
    esp_avrc_rn_evt_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_SET, &evt_set, ESP_AVRC_RN_PLAY_STATUS_CHANGE);
    esp_avrc_rn_evt_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_SET, &evt_set, ESP_AVRC_RN_BATTERY_STATUS_CHANGE);
    esp_avrc_tg_set_rn_evt_cap(&evt_set);

    // 3. Init Classic BT A2DP Source & HFP-AG (CoD + EIR will be enforced AFTER their init callbacks complete!)
    esp_a2d_register_callback(a2dpCb);
    esp_a2d_source_register_data_callback(a2dpAudioDataCb);
    ESP_ERROR_CHECK(esp_a2d_source_init());

    ESP_ERROR_CHECK(esp_hf_ag_register_callback(hfAgCb));
    ESP_ERROR_CHECK(esp_hf_ag_init());

    ESP_LOGI(TAG, "Smartphone BT stack initializing: 'XiaoGeExhaust' (A2DP-SRC + AVRCP-TG + HFP-AG + Auto-Car-Scan)");
    return ESP_OK;
}

void BtA2dpTx::tick(int64_t now_ms, bool want_audio) {
    // 1. One-shot enforcement 1.8s after boot so Smartphone CoD + EIR UUIDs are guaranteed never overwritten
    if (!s_identity_verified && now_ms >= 1800) {
        s_identity_verified = true;
        applySmartphoneIdentity("post_boot_lock");
        ESP_LOGI(TAG, "Verified live CoD = 0x%06lx", static_cast<unsigned long>(codHex()));

        if (has_saved_bda_) {
            char mac[18];
            formatBda(saved_bda_, mac);
            ESP_LOGI(TAG, "Auto-reconnecting to saved car/speaker MAC: %s", mac);
            s_last_reconn_ms = now_ms;
            connectMac(saved_bda_);
        } else if (!target_name_.empty()) {
            s_last_auto_scan_ms = now_ms;
            startScan(target_name_, false);
        } else {
            // Schedule first automatic Li Auto car head-unit scan at boot + 4.5s
            s_last_auto_scan_ms = now_ms - 15500;
        }
    }

    // 2. Execute deferred connect after discovery cancel settles cleanly
    if (s_matched_connect_ms > 0 && now_ms >= s_matched_connect_ms) {
        s_matched_connect_ms = 0;
        connectMac(s_matched_bda);
    }

    // 3. If car head unit connected HFP-AG first without opening A2DP, auto-open A2DP Source
    if (s_pending_a2dp_ms > 0 && now_ms >= s_pending_a2dp_ms) {
        s_pending_a2dp_ms = 0;
        if (s_has_peer_bda && state_ != BtAudioState::Connected && state_ != BtAudioState::Streaming &&
            state_ != BtAudioState::Connecting) {
            char mac[18];
            formatBda(s_peer_bda, mac);
            ESP_LOGI(TAG, "HFP-AG is up -> auto-connecting A2DP Source to %s...", mac);
            state_ = BtAudioState::Connecting;
            esp_a2d_source_connect(s_peer_bda);
        }
    }

    // 4. Periodic auto-scan for Li Auto head unit when unpaired & idle (6.4s scan every 18s -> leaves 11.6s discoverable)
    if (s_identity_verified && !has_saved_bda_ && state_ == BtAudioState::Disconnected && !hfp_connected_ &&
        s_matched_connect_ms == 0 && (now_ms - s_last_auto_scan_ms) >= 18000) {
        s_last_auto_scan_ms = now_ms;
        if (!target_name_.empty()) {
            startScan(target_name_, false);
        } else {
            startScan("", true);
        }
    }

    // 5. Periodic auto-reconnect if we have a saved car MAC and it wasn't awake yet at boot
    if (s_identity_verified && has_saved_bda_ && state_ == BtAudioState::Disconnected && !hfp_connected_ &&
        (now_ms - s_last_reconn_ms) >= 12000) {
        s_last_reconn_ms = now_ms;
        char mac[18];
        formatBda(saved_bda_, mac);
        ESP_LOGI(TAG, "Retrying saved car/speaker MAC: %s ...", mac);
        connectMac(saved_bda_);
    }

    // 6. If audio is needed while A2DP is connected but suspended by the head unit, wake the stream
    if (want_audio && state_ == BtAudioState::Connected && (now_ms - s_last_resume_ms) >= 1500) {
        s_last_resume_ms = now_ms;
        ESP_LOGI(TAG, "Audio active while A2DP suspended -> requesting MEDIA_CTRL_START");
        esp_a2d_media_ctrl(ESP_A2D_MEDIA_CTRL_START);
    }
}

void BtA2dpTx::startScan(const std::string& name_filter, bool auto_car) {
    s_scan_filter     = name_filter;
    s_auto_car_mode   = auto_car;
    s_auto_connect    = !name_filter.empty() || auto_car;
    s_rmt_name_budget = 6;
    state_            = BtAudioState::Scanning;
    // 5 * 1.28s = 6.4s inquiry window
    esp_bt_gap_start_discovery(ESP_BT_INQ_MODE_GENERAL_INQUIRY, 5, 0);
    ESP_LOGI(TAG, "Started Classic BT scan (filter='%s', auto_car=%d)", name_filter.c_str(), auto_car ? 1 : 0);
}

void BtA2dpTx::connectMac(const uint8_t bda[6]) {
    savePeerMac(bda);
    std::memcpy(s_peer_bda, bda, 6);
    s_has_peer_bda = true;
    state_         = BtAudioState::Connecting;
    esp_a2d_source_connect(const_cast<uint8_t*>(bda));
    esp_hf_ag_slc_connect(const_cast<uint8_t*>(bda));
}

void BtA2dpTx::setTargetName(const std::string& name_substr) {
    target_name_ = name_substr;
    nvs_handle_t h;
    if (nvs_open("bt_exhaust", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_str(h, "tgt_name", target_name_.c_str());
        nvs_commit(h);
        nvs_close(h);
    }
    ESP_LOGI(TAG, "Saved target BT name filter: '%s'", target_name_.c_str());
    startScan(target_name_, false);
}

void BtA2dpTx::resetPairing() {
    has_saved_bda_       = false;
    s_has_peer_bda       = false;
    s_pending_a2dp_ms    = 0;
    s_matched_connect_ms = 0;
    s_last_auto_scan_ms  = (esp_timer_get_time() / 1000) - 14000;  // Start fresh car scan in ~4s
    std::memset(saved_bda_, 0, sizeof(saved_bda_));

    nvs_handle_t h;
    if (nvs_open("bt_exhaust", NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_key(h, "peer_bda");
        nvs_erase_key(h, "tgt_name");
        nvs_commit(h);
        nvs_close(h);
    }
    target_name_.clear();

    esp_bt_gap_cancel_discovery();
    esp_a2d_source_disconnect(s_peer_bda);
    esp_hf_ag_slc_disconnect(s_peer_bda);

    int dev_num = esp_bt_gap_get_bond_device_num();
    if (dev_num > 0) {
        esp_bd_addr_t dev_list[8];
        int           cnt = std::min(dev_num, 8);
        if (esp_bt_gap_get_bond_device_list(&cnt, dev_list) == ESP_OK) {
            for (int i = 0; i < cnt; ++i) {
                esp_bt_gap_remove_bond_device(dev_list[i]);
            }
            ESP_LOGI(TAG, "Removed %d bonded BT device(s)", cnt);
        }
    }

    applySmartphoneIdentity("after_reset");
    state_         = BtAudioState::Disconnected;
    hfp_connected_ = false;
    ESP_LOGI(TAG, "Pairing & bond keys cleared! 'XiaoGeExhaust' ready (discoverable + auto-scan for Li Auto).");
}
