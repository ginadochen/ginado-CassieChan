#include "atom_io.h"
#include "bt_a2dp_tx.h"
#include "exhaust_proto.h"
#include "exhaust_synth.h"
#include "voice_stream.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include "driver/uart.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_now.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

static const char* TAG = "ExhaustBtNode";

namespace {

constexpr uint8_t kBroadcastMac[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

ExhaustSynth      g_synth;
VoiceStreamPlayer g_voice;

volatile bool           g_rx_active        = false;
volatile ExhaustProfile g_profile          = ExhaustProfile::FerrariV12;
volatile uint16_t       g_rx_rpm           = 950;
volatile uint8_t        g_rx_thr           = 0;
volatile int64_t        g_last_rx_ms       = 0;
volatile uint32_t       g_rx_count         = 0;
volatile uint8_t        g_wifi_channel     = 1;
volatile bool           g_demo_sweep       = false;
volatile bool           g_profile_override = false;
std::atomic<int>        g_abort_tx_burst{0};

void onAvrcpPauseStop() {
    if (g_voice.isActive()) {
        ESP_LOGI(TAG, ">>> Car AVRCP PAUSE/STOP -> aborting voice stream & notifying K151!");
        g_voice.abort();
        g_abort_tx_burst.store(3, std::memory_order_release);
    }
}

void sendBtStatusPacket(uint8_t events) {
    BtNodeStatusPacket pkt = {};
    pkt.bt_state           = static_cast<uint8_t>(BtA2dpTx::instance().state());
    pkt.hfp_connected      = BtA2dpTx::instance().hfpConnected() ? 1 : 0;
    pkt.voice_active       = g_voice.isActive() ? 1 : 0;
    pkt.events             = events;
    pkt.buf_ms             = g_voice.bufferedMs();
    pkt.rx_voice_pkts      = g_voice.rxPackets();
    btStatusFinalizePacket(pkt);
    esp_now_send(kBroadcastMac, reinterpret_cast<const uint8_t*>(&pkt), sizeof(pkt));
}

void onEspNowRecv(const esp_now_recv_info_t* info, const uint8_t* data, int len) {
    (void)info;
    if (!data || len < 4) return;

    uint32_t magic = 0;
    std::memcpy(&magic, data, sizeof(magic));
    int64_t now_ms = esp_timer_get_time() / 1000;

    if (magic == kVoicePacketMagic && len >= static_cast<int>(kVoiceHeaderBytes) &&
        len <= static_cast<int>(sizeof(VoiceAudioPacket))) {
        VoiceAudioPacket vpkt = {};
        std::memcpy(&vpkt, data, static_cast<size_t>(len));
        size_t need_len = voicePacketWireSize(vpkt.sample_count);
        if (vpkt.version == kVoicePacketVersion && static_cast<size_t>(len) >= need_len) {
            g_last_rx_ms = now_ms;
            g_voice.onVoicePacket(vpkt, now_ms);
        }
        return;
    }

    if (magic != kExhaustPacketMagic || len != sizeof(ExhaustPacket)) return;

    ExhaustPacket pkt;
    std::memcpy(&pkt, data, sizeof(pkt));
    if (!exhaustValidatePacket(pkt)) return;

    g_last_rx_ms = now_ms;
    g_rx_count   = g_rx_count + 1;
    g_rx_active = (pkt.active != 0);
    g_rx_rpm    = pkt.rpm;
    g_rx_thr    = pkt.throttle;

    // Follow K151 profile unless user just manually selected one with ATOM button
    ExhaustProfile use_prof =
        g_profile_override ? g_profile : static_cast<ExhaustProfile>(pkt.profile < 4 ? pkt.profile : 0);
    if (!g_profile_override) {
        g_profile = use_prof;
    }

    if (!g_demo_sweep) {
        g_synth.setTargetState(g_rx_active, use_prof, static_cast<float>(pkt.rpm),
                               static_cast<float>(pkt.throttle) * 0.01f, pkt.events);
    }
}

void initEspNowReceiver() {
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_channel(g_wifi_channel, WIFI_SECOND_CHAN_NONE));

    ESP_ERROR_CHECK(esp_now_init());
    ESP_ERROR_CHECK(esp_now_register_recv_cb(onEspNowRecv));

    esp_now_peer_info_t peer = {};
    std::memcpy(peer.peer_addr, kBroadcastMac, 6);
    peer.channel = 0;  // Follow current STA Wi-Fi channel automatically
    peer.encrypt = false;
    peer.ifidx   = WIFI_IF_STA;
    ESP_ERROR_CHECK(esp_now_add_peer(&peer));

    ESP_LOGI(TAG, "ESP-NOW transceiver online (RX: XGEX+XGVA, TX: XGBT status/AVRCP, auto-channel scan)");
}

bool parseMac(const char* str, uint8_t out[6]) {
    unsigned int b[6];
    if (std::sscanf(str, "%x:%x:%x:%x:%x:%x", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6) return false;
    for (int i = 0; i < 6; ++i) out[i] = static_cast<uint8_t>(b[i]);
    return true;
}

void uartCliTask(void*) {
    uart_config_t ucfg = {};
    ucfg.baud_rate     = 115200;
    ucfg.data_bits     = UART_DATA_8_BITS;
    ucfg.parity        = UART_PARITY_DISABLE;
    ucfg.stop_bits     = UART_STOP_BITS_1;
    ucfg.flow_ctrl     = UART_HW_FLOWCTRL_DISABLE;
    uart_param_config(UART_NUM_0, &ucfg);
    uart_driver_install(UART_NUM_0, 512, 0, 0, nullptr, 0);

    std::string line;
    uint8_t ch = 0;

    while (true) {
        int n = uart_read_bytes(UART_NUM_0, &ch, 1, pdMS_TO_TICKS(50));
        if (n <= 0) continue;
        if (ch == '\r' || ch == '\n') {
            if (line.empty()) continue;
            ESP_LOGI(TAG, "CLI> %s", line.c_str());

            if (line == "status") {
                ESP_LOGI(TAG,
                         "STATUS: bt=%d hfp=%d cod=0x%06lx ch=%u rx_pkts=%lu combat=%d profile=%s rpm=%u voice=%d(buf=%ums rx=%u drop=%lu) demo=%d free_heap=%lu",
                         static_cast<int>(BtA2dpTx::instance().state()),
                         BtA2dpTx::instance().hfpConnected() ? 1 : 0,
                         static_cast<unsigned long>(BtA2dpTx::instance().codHex()), g_wifi_channel,
                         static_cast<unsigned long>(g_rx_count), g_rx_active, exhaustProfileName(g_profile), g_rx_rpm,
                         g_voice.isActive() ? 1 : 0, static_cast<unsigned>(g_voice.bufferedMs()),
                         static_cast<unsigned>(g_voice.rxPackets()), static_cast<unsigned long>(g_voice.dropCount()),
                         g_demo_sweep, static_cast<unsigned long>(esp_get_free_heap_size()));
            } else if (line == "scan") {
                BtA2dpTx::instance().startScan("");
            } else if (line.rfind("target ", 0) == 0) {
                BtA2dpTx::instance().setTargetName(line.substr(7));
            } else if (line.rfind("connect ", 0) == 0) {
                uint8_t mac[6];
                if (parseMac(line.c_str() + 8, mac)) {
                    BtA2dpTx::instance().connectMac(mac);
                } else {
                    ESP_LOGW(TAG, "Usage: connect AA:BB:CC:DD:EE:FF");
                }
            } else if (line == "reset") {
                BtA2dpTx::instance().resetPairing();
            } else if (line.rfind("profile ", 0) == 0) {
                int p = std::atoi(line.c_str() + 8);
                if (p >= 0 && p < 4) {
                    g_profile          = static_cast<ExhaustProfile>(p);
                    g_profile_override = true;
                    g_synth.triggerTestBlip(g_profile);
                    ESP_LOGI(TAG, "Profile -> %s (playing 1.15s blip)", exhaustProfileName(g_profile));
                }
            } else if (line == "demo") {
                g_demo_sweep = !g_demo_sweep;
                if (!g_demo_sweep) {
                    g_synth.setTargetState(false, g_profile, 950.0f, 0.0f, 0);
                }
                ESP_LOGI(TAG, "Standalone rev-sweep demo = %d", g_demo_sweep);
            } else if (line.rfind("vol ", 0) == 0) {
                int v = std::clamp(std::atoi(line.c_str() + 4), 0, 100);
                g_synth.setMasterVolume(static_cast<float>(v) * 0.01f);
                g_voice.setVolume(static_cast<float>(v) * 0.01f);
                ESP_LOGI(TAG, "Master volume (exhaust + voice) = %d%%", v);
            } else {
                ESP_LOGI(TAG, "Commands: status | scan | target <CarBTName> | connect <MAC> | reset | profile <0-3> | demo | vol <0-100>");
            }
            line.clear();
        } else if (ch >= 32 && ch < 127 && line.size() < 160) {
            line.push_back(static_cast<char>(ch));
        }
    }
}

}  // namespace

extern "C" void app_main(void) {
    ESP_LOGI(TAG, "================================================");
    ESP_LOGI(TAG, "  XiaoGe Bluetooth Exhaust Node (M5 ATOM Lite)  ");
    ESP_LOGI(TAG, "  Classic BT A2DP Source + ESP-NOW 4-Engine DSP ");
    ESP_LOGI(TAG, "================================================");

    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    AtomIo::instance().init();
    initEspNowReceiver();
    BtA2dpTx::instance().setPauseCallback(onAvrcpPauseStop);
    BtA2dpTx::instance().init(&g_synth, &g_voice);

    xTaskCreatePinnedToCore(uartCliTask, "cli", 4096, nullptr, 2, nullptr, 0);

    int64_t      last_hop_ms    = 0;
    int64_t      last_status_ms = 0;
    BtAudioState last_bt_state  = BtAudioState::Disconnected;
    float        demo_phase     = 0.0f;

    while (true) {
        int64_t now_ms = esp_timer_get_time() / 1000;

        // 1. Handle ATOM Lite front button
        AtomBtnEvent btn = AtomIo::instance().pollButton();
        if (btn == AtomBtnEvent::ShortPress) {
            uint8_t next       = (static_cast<uint8_t>(g_profile) + 1) % 4;
            g_profile          = static_cast<ExhaustProfile>(next);
            g_profile_override = true;
            g_synth.triggerTestBlip(g_profile);
            ESP_LOGI(TAG, "Button SHORT -> Profile: %s", exhaustProfileName(g_profile));
        } else if (btn == AtomBtnEvent::DoublePress) {
            g_demo_sweep = !g_demo_sweep;
            if (!g_demo_sweep) {
                g_synth.setTargetState(false, g_profile, 950.0f, 0.0f, 0);
            }
            ESP_LOGI(TAG, "Button DOUBLE -> Standalone rev-sweep demo: %s", g_demo_sweep ? "ON" : "OFF");
        } else if (btn == AtomBtnEvent::LongPress) {
            ESP_LOGI(TAG, "Button LONG -> Resetting Bluetooth pairing!");
            BtA2dpTx::instance().resetPairing();
        }

        // 2. Failsafe mute if K151 packets stop for >1.5s, and auto-scan Wi-Fi channels 1..13
        bool link_alive = (g_last_rx_ms > 0) && ((now_ms - g_last_rx_ms) < 2500);
        if (!link_alive && !g_demo_sweep) {
            if (g_rx_active) {
                g_rx_active = false;
                g_synth.setTargetState(false, g_profile, 950.0f, 0.0f, 0);
            }
            if ((now_ms - last_hop_ms) >= 220) {
                last_hop_ms    = now_ms;
                g_wifi_channel = static_cast<uint8_t>((g_wifi_channel % 13) + 1);
                esp_wifi_set_channel(g_wifi_channel, WIFI_SECOND_CHAN_NONE);
            }
        }

        // 3. Standalone rev-sweep demo mode (for quick BT speaker / car sound check)
        if (g_demo_sweep) {
            demo_phase += 0.04f;
            float s    = 0.5f - 0.5f * std::cos(demo_phase);  // 0..1 smooth rev cycle
            uint8_t ev = 0;
            if (demo_phase > 6.283185f) {
                demo_phase = 0.0f;
                ev         = kExhaustEvtBackfire | (g_profile == ExhaustProfile::TurboPopBang ? kExhaustEvtTurboBov : 0);
            }
            float rpm = 1000.0f + s * 6800.0f;
            g_synth.setTargetState(true, g_profile, rpm, s > 0.25f ? s : 0.0f, ev);
        }

        // 4. Keep voice failsafe & BT state healthy (bridge HFP->A2DP & resume suspended stream when audio plays)
        g_voice.tick(now_ms);
        bool voice_on = g_voice.isActive();
        BtA2dpTx::instance().tick(now_ms, g_rx_active || g_demo_sweep || g_synth.isAudible() || voice_on);

        // 4.5 Report BT status / steering-wheel AVRCP abort back to K151 over ESP-NOW
        BtAudioState bts = BtA2dpTx::instance().state();
        if (link_alive) {
            int abort_rem = g_abort_tx_burst.load(std::memory_order_acquire);
            if (abort_rem > 0) {
                g_abort_tx_burst.fetch_sub(1, std::memory_order_acq_rel);
                sendBtStatusPacket(kBtEvtAbortVoice);
                last_status_ms = now_ms;
            } else if (bts != last_bt_state || (now_ms - last_status_ms) >= 500) {
                sendBtStatusPacket(kBtEvtNone);
                last_status_ms = now_ms;
                last_bt_state  = bts;
            }
        }

        // 5. Update ATOM Lite status LED:
        //    - Flashing BLUE   = Waiting for car Bluetooth pairing
        //    - Solid GREEN     = Connected to car Bluetooth, standby mute
        //    - Pulsing CYAN    = Voice broadcast active (早报 / 周报 / 深度调研)
        //    - Pulsing RED     = Combat Mode active (exhaust audio roaring!)
        if (voice_on) {
            float   p = 0.50f + 0.50f * std::sin(static_cast<float>(now_ms) * 0.010f);
            uint8_t c = static_cast<uint8_t>(110.0f + 130.0f * p);
            AtomIo::instance().setLed(static_cast<uint8_t>(40.0f * p), c, c);
        } else if (g_rx_active || g_demo_sweep) {
            float   p = 0.55f + 0.45f * std::sin(static_cast<float>(now_ms) * 0.012f);
            uint8_t r = static_cast<uint8_t>(160.0f + 95.0f * p);
            uint8_t g = static_cast<uint8_t>(30.0f * p);
            AtomIo::instance().setLed(r, g, 0);
        } else if (bts == BtAudioState::Streaming || bts == BtAudioState::Connected) {
            AtomIo::instance().setLed(0, 210, 40);  // Solid green: paired & ready
        } else {
            bool on = ((now_ms / 400) % 2) == 0;
            AtomIo::instance().setLed(0, 40, on ? 220 : 20);  // Blinking blue: pairing/waiting
        }

        vTaskDelay(pdMS_TO_TICKS(30));
    }
}
