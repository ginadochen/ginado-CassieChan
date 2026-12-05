#include "arm_ctrl.h"
#include "audio_hal.h"
#include "avatar_ui.h"
#include "beat_dance.h"
#include "board_hal.h"
#include "bt_audio_bridge.h"
#include "combat_engine.h"
#include "config_loader.h"
#include "exhaust_web.h"
#include "gimbal_ctrl.h"
#include "imu_bmi270.h"
#include "research_client.h"
#include "voice_cmd.h"
#include "voice_prompt.h"
#include "wifi_net.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include "esp_mn_speech_commands.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs_flash.h"

static const char* TAG = "XiaoGeCar";

namespace {

enum class CarState {
    SilentListen = 0,
    ArmedListen,
    CmdReact,
    Dancing,
    Showing,
    Combat,
    Recording,
    Researching,
    Speaking,
};

constexpr size_t kRecordRate       = 16000;
constexpr size_t kRecordMaxSec     = 20;
constexpr size_t kRecordMaxSamples = kRecordRate * kRecordMaxSec;
constexpr size_t kWavHeaderBytes   = 44;
constexpr int64_t kArmedWindowMs   = 8000;

std::atomic<CarState> g_state{CarState::SilentListen};
std::atomic<bool> g_head_tap_flag{false};
std::atomic<int> g_pending_report{0};  // 1 = Zhihu Morning, 2 = Zhihu Weekly
std::atomic<int> g_pending_prompt{0};  // 1..11 = debug test offline error prompt
std::atomic<bool> g_abort_speak{false};
std::atomic<bool> g_abort_show{false};
int64_t g_cmd_react_until_ms = 0;
int64_t g_armed_until_ms     = 0;

BeatDanceDetector g_beat;
uint8_t* g_wav_buf = nullptr;  // 44-byte WAV header + up to 15s 16kHz mono PCM in PSRAM

void enterSilentListen() {
    g_abort_show.store(true);
    if (CombatEngine::instance().isActive()) {
        CombatEngine::instance().exitCombat();
    }
    g_state.store(CarState::SilentListen);
    g_armed_until_ms = 0;
    g_beat.forceStop();
    AvatarUi::instance().setExpression(AvatarExpression::Idle);
    GimbalCtrl::instance().goHome(0.16f);
    Unit8ServosArmController::instance().performPose(ArmPose::Relax);
    BoardHal::instance().setRgbAll(0, 0, 0);  // Pure restraint: zero LED glare while passively listening
    ESP_LOGI(TAG, "State -> SILENT_LISTEN (mute, wake-word only)");
}

void enterArmedListen(bool is_xiaoge) {
    int64_t now_ms = esp_timer_get_time() / 1000;
    g_abort_show.store(true);
    if (CombatEngine::instance().isActive()) {
        CombatEngine::instance().exitCombat();
    }
    g_beat.forceStop();
    g_state.store(CarState::ArmedListen);
    g_armed_until_ms = now_ms + kArmedWindowMs;
    // Pure expression feedback ONLY: zero head/arm movement, zero voice, zero LED glare
    AvatarUi::instance().setExpression(is_xiaoge ? AvatarExpression::WakeXiaoGe : AvatarExpression::WakeLixiang);
    ESP_LOGI(TAG, "State -> ARMED_LISTEN (8s window, wake=%s, expression-only)", is_xiaoge ? "陈小歌" : "理想同学");
}

void startFullShow() {
    g_abort_show.store(false);
    g_armed_until_ms = 0;
    g_beat.forceStop();
    if (CombatEngine::instance().isActive()) {
        CombatEngine::instance().exitCombat();
    }
    g_state.store(CarState::Showing);
    ESP_LOGI(TAG, "State -> SHOWING (7-stage full choreography)");

    auto show_fn = [](void*) {
        auto& ui   = AvatarUi::instance();
        auto& gimb = GimbalCtrl::instance();
        auto& arm  = Unit8ServosArmController::instance();
        auto& hal  = BoardHal::instance();

        auto sleepCheck = [](int total_ms) -> bool {
            for (int t = 0; t < total_ms; t += 50) {
                if (g_abort_show.load() || g_state.load() != CarState::Showing) return false;
                vTaskDelay(pdMS_TO_TICKS(50));
            }
            return !g_abort_show.load() && g_state.load() == CarState::Showing;
        };

        // 1. 自然垂手
        ui.setExpression(AvatarExpression::Idle);
        gimb.goHome(0.22f);
        arm.performPose(ArmPose::Relax);
        hal.setRgbAll(0, 0, 0);
        if (!sleepCheck(1200)) { vTaskDelete(nullptr); return; }

        // 2. 双手高举指天
        ui.setExpression(AvatarExpression::Sunroof);
        arm.performPose(ArmPose::PointSky);
        hal.setRgbAll(180, 180, 180);
        if (!sleepCheck(2000)) { vTaskDelete(nullptr); return; }

        // 3. 左手指窗
        ui.setExpression(AvatarExpression::LookLeft);
        gimb.lookDriverWindow();
        arm.performPose(ArmPose::PointLeft);
        hal.setRgbSide(true, 220, 220, 220);
        hal.setRgbSide(false, 0, 0, 0);
        hal.refreshRgb();
        if (!sleepCheck(1800)) { vTaskDelete(nullptr); return; }

        // 4. 右手指窗
        ui.setExpression(AvatarExpression::LookRight);
        gimb.lookPassengerWindow();
        arm.performPose(ArmPose::PointRight);
        hal.setRgbSide(false, 220, 220, 220);
        hal.setRgbSide(true, 0, 0, 0);
        hal.refreshRgb();
        if (!sleepCheck(1800)) { vTaskDelete(nullptr); return; }

        // 5. 挥手跳舞 (6拍)
        ui.setExpression(AvatarExpression::Dance);
        for (int b = 0; b < 6; ++b) {
            ui.pulseBeat();
            gimb.danceStep(b, 0.85f);
            arm.performPose((b % 2 == 0) ? ArmPose::DanceBeatA : ArmPose::DanceBeatB);
            hal.setRgbSide(true, b % 2 == 0 ? 220 : 40, b % 2 == 0 ? 220 : 40, b % 2 == 0 ? 220 : 40);
            hal.setRgbSide(false, b % 2 == 0 ? 40 : 220, b % 2 == 0 ? 40 : 220, b % 2 == 0 ? 40 : 220);
            hal.refreshRgb();
            if (!sleepCheck(560)) { vTaskDelete(nullptr); return; }
        }

        // 6. 抬头看天窗完整联动
        ui.setExpression(AvatarExpression::Sunroof);
        gimb.lookSunroof();
        arm.performPose(ArmPose::PointSky);
        hal.setRgbAll(220, 220, 220);
        if (!sleepCheck(2400)) { vTaskDelete(nullptr); return; }

        // 7. 乖乖回正
        enterSilentListen();
        vTaskDelete(nullptr);
    };
    xTaskCreatePinnedToCore(show_fn, "full_show", 4096, nullptr, 3, nullptr, 0);
}

void enterCombatMode() {
    g_beat.forceStop();
    g_state.store(CarState::Combat);
    AvatarUi::instance().setExpression(AvatarExpression::Combat);
    GimbalCtrl::instance().combatStance();
    Unit8ServosArmController::instance().performPose(ArmPose::CombatReady);
    BoardHal::instance().setRgbAll(255, 255, 255);  // Lightning flash
    CombatEngine::instance().enterCombat();
    ESP_LOGI(TAG, "State -> COMBAT_MODE (lightning + angry brows + live exhaust telemetry)");
}

void onWebCombatToggle(bool enter) {
    if (enter) enterCombatMode();
    else enterSilentListen();
}

void onBtAbortVoice() {
    if (g_state.load() == CarState::Speaking) {
        ESP_LOGI(TAG, ">>> Car steering-wheel AVRCP PAUSE/STOP -> aborting speech!");
        g_abort_speak.store(true);
    }
}

void triggerCarCommand(CarCommand cmd) {
    int64_t now_ms = esp_timer_get_time() / 1000;
    ESP_LOGI(TAG, ">>> Executing CarCommand: %s", carCommandName(cmd));

    auto& ui   = AvatarUi::instance();
    auto& gimb = GimbalCtrl::instance();
    auto& arm  = Unit8ServosArmController::instance();
    auto& hal  = BoardHal::instance();

    switch (cmd) {
        case CarCommand::OpenSunroof:
            g_state.store(CarState::CmdReact);
            g_cmd_react_until_ms = now_ms + 3200;
            ui.setExpression(AvatarExpression::Sunroof);
            gimb.lookSunroof();
            arm.performPose(ArmPose::PointSky);
            hal.setRgbAll(220, 220, 220);  // Soft pure white halo
            break;

        case CarCommand::CloseSunroof:
            g_state.store(CarState::CmdReact);
            g_cmd_react_until_ms = now_ms + 2200;
            ui.setExpression(AvatarExpression::Idle);
            gimb.goHome(0.24f);
            arm.performPose(ArmPose::Relax);
            hal.setRgbAll(0, 0, 0);
            break;

        case CarCommand::OpenDriverWindow:
            g_state.store(CarState::CmdReact);
            g_cmd_react_until_ms = now_ms + 3000;
            ui.setExpression(AvatarExpression::LookLeft);
            gimb.lookDriverWindow();
            arm.performPose(ArmPose::PointLeft);
            hal.setRgbSide(true, 220, 220, 220);
            hal.setRgbSide(false, 0, 0, 0);
            hal.refreshRgb();
            break;

        case CarCommand::OpenPassengerWindow:
            g_state.store(CarState::CmdReact);
            g_cmd_react_until_ms = now_ms + 3000;
            ui.setExpression(AvatarExpression::LookRight);
            gimb.lookPassengerWindow();
            arm.performPose(ArmPose::PointRight);
            hal.setRgbSide(false, 220, 220, 220);
            hal.setRgbSide(true, 0, 0, 0);
            hal.refreshRgb();
            break;

        case CarCommand::CoolAc:
            g_state.store(CarState::CmdReact);
            g_cmd_react_until_ms = now_ms + 3000;
            ui.setExpression(AvatarExpression::CoolAc);
            gimb.shakeCool();
            arm.performPose(ArmPose::CoolFan);
            hal.setRgbAll(180, 210, 220);  // Subtle cool-white mist
            break;

        case CarCommand::StartMusic:
            g_beat.forceStart(now_ms);
            g_state.store(CarState::Dancing);
            ui.setExpression(AvatarExpression::Dance);
            hal.setRgbAll(160, 160, 160);
            break;

        case CarCommand::StopMusic:
            enterSilentListen();
            break;

        case CarCommand::EnterCombat:
            enterCombatMode();
            break;

        case CarCommand::ExitCombat:
            enterSilentListen();
            break;

        case CarCommand::DeepSearch:
            g_armed_until_ms = 0;
            g_head_tap_flag.store(true);
            ESP_LOGI(TAG, "Voice trigger -> starting Zhihu deep research recording!");
            break;

        case CarCommand::FullShow:
            startFullShow();
            break;

        case CarCommand::PlayMorning:
            g_armed_until_ms = 0;
            g_pending_report.store(1);
            ESP_LOGI(TAG, "Voice trigger -> playing Zhihu Morning Briefing (/audio/morning.mp3)");
            break;

        case CarCommand::PlayWeekly:
            g_armed_until_ms = 0;
            g_pending_report.store(2);
            ESP_LOGI(TAG, "Voice trigger -> playing Zhihu Weekly Briefing (/audio/weekly.mp3)");
            break;

        case CarCommand::RouteBt:
            BtAudioBridge::instance().setRouteMode(AudioRouteMode::Auto);
            g_state.store(CarState::CmdReact);
            g_cmd_react_until_ms = now_ms + 1200;
            ui.setExpression(AvatarExpression::WakeXiaoGe);
            hal.setRgbAll(80, 200, 220);
            break;

        case CarCommand::RouteLocal:
            BtAudioBridge::instance().setRouteMode(AudioRouteMode::ForceLocal);
            g_state.store(CarState::CmdReact);
            g_cmd_react_until_ms = now_ms + 1200;
            ui.setExpression(AvatarExpression::WakeLixiang);
            hal.setRgbAll(200, 200, 200);
            break;

        default:
            break;
    }
}

// Play an offline embedded Doubao-3.0 error prompt (caller must have stopped local mic beforehand).
void playErrorFeedback(ErrorPromptId id, const char* context) {
    auto& ui  = AvatarUi::instance();
    auto& hal = BoardHal::instance();

    bool use_bt = BtAudioBridge::instance().shouldUseCarBt();
    ESP_LOGW(TAG, "[ERR-VOICE] (%s) -> [%s] %s", context ? context : "-", VoicePrompt::name(id), VoicePrompt::text(id));

    g_abort_speak.store(false);
    g_state.store(CarState::Speaking);
    ui.setExpression(AvatarExpression::Error);
    hal.setRgbAll(140, 65, 35);

    esp_err_t err = VoicePrompt::play(id, g_abort_speak, use_bt);
    if (err != ESP_OK && !g_abort_speak.load()) {
        vTaskDelay(pdMS_TO_TICKS(1600));
    }
}

// Unified MP3 speech playback: routes to car Bluetooth speakers (via ATOM Lite ESP-NOW ADPCM)
// when car BT is connected, or falls back seamlessly to K151's native 24kHz speaker + NLMS-AEC barge-in.
// Caller must have stopped mic beforehand; this function always restores 16kHz mic + SILENT_LISTEN on exit.
void playSpeechUrl(const std::string& audio_url, const char* label) {
    auto& ui  = AvatarUi::instance();
    auto& arm = Unit8ServosArmController::instance();
    auto& hal = BoardHal::instance();

    bool use_bt = BtAudioBridge::instance().shouldUseCarBt();
    ESP_LOGI(TAG, "=== Playing [%s] via %s: %s ===", label, use_bt ? "CAR_BT(ATOM Lite)" : "LOCAL_SPEAKER",
             audio_url.c_str());

    g_abort_speak.store(false);
    g_state.store(CarState::Speaking);
    ui.setExpression(AvatarExpression::Speaking);
    arm.performPose(ArmPose::ListenAttentive);
    hal.setRgbAll(use_bt ? 120 : 210, 210, 210);

    struct BargeInCtx {
        std::atomic<bool> stop{false};
        SemaphoreHandle_t done{nullptr};
    } barge_ctx;

    esp_err_t play_err = ESP_OK;

    if (use_bt) {
        // Car Bluetooth path: K151 local speaker stays silent; keep 16kHz mic running for voice stop + head tap + AVRCP pause
        bool mic_ok = (AudioHal::instance().startMic(16000) == ESP_OK);
        if (mic_ok && VoiceCmdEngine::instance().isReady()) {
            VoiceCmdEngine::instance().reset();
            barge_ctx.done = xSemaphoreCreateBinary();
            auto bt_barge_fn = [](void* arg) {
                auto* ctx   = static_cast<BargeInCtx*>(arg);
                auto& audio = AudioHal::instance();
                auto& voice = VoiceCmdEngine::instance();
                int   n16   = voice.chunkSamples();
                auto* pcm   = static_cast<int16_t*>(heap_caps_malloc(n16 * sizeof(int16_t), MALLOC_CAP_8BIT));
                while (pcm && !ctx->stop.load() && !g_abort_speak.load()) {
                    int got = audio.readMicMono(pcm, n16);
                    if (got < n16) {
                        vTaskDelay(pdMS_TO_TICKS(10));
                        continue;
                    }
                    CarCommand cmd = voice.feed(pcm, got);
                    if (cmd == CarCommand::StopSpeaking || cmd == CarCommand::StopMusic) {
                        ESP_LOGI(TAG, ">>> Voice barge-in '%s' (car-BT mode) -> stopping speech!", carCommandName(cmd));
                        g_abort_speak.store(true);
                        break;
                    }
                }
                if (pcm) heap_caps_free(pcm);
                if (ctx->done) xSemaphoreGive(ctx->done);
                vTaskDelete(nullptr);
            };
            xTaskCreatePinnedToCore(bt_barge_fn, "bt_bargein", 6144, &barge_ctx, 4, nullptr, 1);
        }

        play_err = ResearchClient::instance().downloadAndPlayMp3(audio_url, g_abort_speak, true);

        if (barge_ctx.done) {
            barge_ctx.stop.store(true);
            xSemaphoreTake(barge_ctx.done, pdMS_TO_TICKS(1500));
            vSemaphoreDelete(barge_ctx.done);
        }
        if (mic_ok) {
            AudioHal::instance().stopMic();
        }
    } else {
        // Local speaker path: native 24kHz AW88298 + Core 1 internal-SRAM NLMS echo cancellation for voice barge-in
        bool duplex_ok = (AudioHal::instance().startFullDuplex(24000, 9.0f) == ESP_OK);
        if (duplex_ok && VoiceCmdEngine::instance().isReady()) {
            VoiceCmdEngine::instance().reset();
            barge_ctx.done = xSemaphoreCreateBinary();
            auto barge_fn  = [](void* arg) {
                auto* ctx   = static_cast<BargeInCtx*>(arg);
                auto& audio = AudioHal::instance();
                auto& voice = VoiceCmdEngine::instance();

                const int n16 = voice.chunkSamples();  // 512 samples @ 16kHz = 32.0ms
                const int n24 = (n16 * 3) / 2;         // 768 samples @ 24kHz = 32.0ms exact!

                // Fast internal-SRAM NLMS echo canceller on Core 1 (<1ms/frame so ZERO I2S frames drop!)
                constexpr int kRefHistLen  = 2048;  // 128ms reference history @ 16kHz (8KB internal SRAM)
                constexpr int kRefHistMask = kRefHistLen - 1;
                constexpr int kNlmsTaps    = 64;    // 4ms adaptive acoustic path around locked lag
                constexpr int kMicDelay    = 256;   // 16ms causal alignment buffer (guarantees positive lag)
                auto allocFast = [](size_t bytes, bool zero) -> void* {
                    void* p = zero ? heap_caps_calloc(1, bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)
                                   : heap_caps_malloc(bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
                    if (!p) {
                        p = zero ? heap_caps_calloc(1, bytes, MALLOC_CAP_8BIT)
                                 : heap_caps_malloc(bytes, MALLOC_CAP_8BIT);
                    }
                    return p;
                };
                auto* mic_24k     = static_cast<int16_t*>(allocFast(n24 * sizeof(int16_t), false));
                auto* mic_16k     = static_cast<int16_t*>(allocFast(n16 * sizeof(int16_t), false));
                auto* mic_dly     = static_cast<int16_t*>(allocFast(kMicDelay * sizeof(int16_t), true));
                auto* mic_aligned = static_cast<int16_t*>(allocFast(n16 * sizeof(int16_t), false));
                auto* ref_16k     = static_cast<int16_t*>(allocFast(n16 * sizeof(int16_t), false));
                auto* clean_16k   = static_cast<int16_t*>(allocFast(n16 * sizeof(int16_t), false));
                auto* err_buf     = static_cast<float*>(allocFast(n16 * sizeof(float), false));
                auto* ref_hist    = static_cast<float*>(allocFast(kRefHistLen * sizeof(float), true));
                auto* nlms_w      = static_cast<float*>(allocFast(kNlmsTaps * sizeof(float), true));

                int hist_pos          = 0;
                int est_lag           = 384;
                bool lag_locked       = false;
                int silent_ref_frames = 0;
                int16_t prev24        = 0;
                int log_frame_cnt     = 0;
                int dbg_mic_pk        = 0;
                int dbg_ref_pk        = 0;
                int dbg_out_pk        = 0;
                double dbg_mic_e      = 0.0;
                double dbg_out_e      = 0.0;
                int64_t win_start_us  = esp_timer_get_time();
                int64_t proc_sum_us   = 0;

                ESP_LOGI(TAG, "[NLMS-AEC] ready (Core1 SRAM, native 24kHz duplex, mic=9dB, taps=%d)", kNlmsTaps);
                bool alloc_ok = (mic_24k && mic_16k && mic_dly && mic_aligned && ref_16k && clean_16k && err_buf &&
                                 ref_hist && nlms_w);
                while (alloc_ok && !ctx->stop.load() && !g_abort_speak.load()) {
                    int64_t t_read_start = esp_timer_get_time();
                    int got              = audio.readMicMono(mic_24k, n24);
                    int64_t t_proc_start = esp_timer_get_time();
                    if (got < n24) {
                        vTaskDelay(pdMS_TO_TICKS(10));
                        continue;
                    }

                    // Exact 3:2 anti-aliased downsample: 768 samples @ 24kHz -> 512 samples @ 16kHz
                    int o = 0;
                    for (int i = 0; i + 2 < n24 && o + 1 < n16; i += 3) {
                        int32_t x_prev = (i == 0) ? prev24 : mic_24k[i - 1];
                        int32_t x0     = mic_24k[i];
                        int32_t x1     = mic_24k[i + 1];
                        int32_t x2     = mic_24k[i + 2];
                        mic_16k[o++]   = static_cast<int16_t>((x_prev + 2 * x0 + x1) >> 2);
                        mic_16k[o++]   = static_cast<int16_t>((x1 + x2) >> 1);
                    }
                    prev24 = mic_24k[n24 - 1];

                    // Apply tiny 16ms (256-sample) causal delay to mic so ref is always strictly ahead of mic
                    std::memcpy(mic_aligned, mic_dly, kMicDelay * sizeof(int16_t));
                    std::memcpy(mic_aligned + kMicDelay, mic_16k, (n16 - kMicDelay) * sizeof(int16_t));
                    std::memcpy(mic_dly, mic_16k + (n16 - kMicDelay), kMicDelay * sizeof(int16_t));

                    // Pop 16kHz speaker reference & push into circular history BEFORE correlation/filtering
                    audio.popAecRef16k(ref_16k, n16);
                    int frame_start = hist_pos;
                    int frm_ref_pk = 0, frm_mic_pk = 0;
                    double frm_mic_e = 0.0;
                    for (int i = 0; i < n16; ++i) {
                        int am = mic_aligned[i] < 0 ? -mic_aligned[i] : mic_aligned[i];
                        int ar = ref_16k[i] < 0 ? -ref_16k[i] : ref_16k[i];
                        if (am > frm_mic_pk) frm_mic_pk = am;
                        if (ar > frm_ref_pk) frm_ref_pk = ar;
                        float mf = static_cast<float>(mic_aligned[i]) * (1.0f / 32768.0f);
                        frm_mic_e += static_cast<double>(mf) * static_cast<double>(mf);
                        ref_hist[(frame_start + i) & kRefHistMask] =
                            static_cast<float>(ref_16k[i]) * (1.0f / 32768.0f);
                    }

                    // Re-acquire lag cleanly after MP3 re-buffering or long pauses
                    if (frm_ref_pk < 300) {
                        if (++silent_ref_frames == 16 && lag_locked) {
                            lag_locked = false;
                            std::memset(nlms_w, 0, kNlmsTaps * sizeof(float));
                        }
                    } else {
                        silent_ref_frames = 0;
                    }

                    // 2-stage signed normalized cross-correlation to lock exact DMA + speaker acoustic lag
                    if (!lag_locked && frm_ref_pk > 2000 && frm_mic_pk > 600) {
                        auto evalCorr = [&](int lag) -> float {
                            float dot = 0.0f, er = 0.0f, em = 0.0f;
                            for (int i = 0; i < n16; i += 2) {
                                float m = static_cast<float>(mic_aligned[i]) * (1.0f / 32768.0f);
                                float r = ref_hist[(frame_start + i - lag + kRefHistLen * 2) & kRefHistMask];
                                dot += m * r;
                                er += r * r;
                                em += m * m;
                            }
                            if (er < 1e-4f || em < 1e-4f) return 0.0f;
                            return std::fabs(dot) / std::sqrt(er * em);
                        };

                        float best_r = 0.0f;
                        int best_lag = est_lag;
                        for (int lag = 32; lag <= 1280; lag += 8) {
                            float r = evalCorr(lag);
                            if (r > best_r) {
                                best_r   = r;
                                best_lag = lag;
                            }
                        }
                        int fine_lo = std::max(24, best_lag - 10);
                        int fine_hi = std::min(1300, best_lag + 10);
                        for (int lag = fine_lo; lag <= fine_hi; ++lag) {
                            float r = evalCorr(lag);
                            if (r > best_r) {
                                best_r   = r;
                                best_lag = lag;
                            }
                        }
                        if (best_r >= 0.25f) {
                            est_lag    = std::clamp(best_lag, 24, kRefHistLen - kNlmsTaps - 32);
                            lag_locked = true;
                            std::memset(nlms_w, 0, kNlmsTaps * sizeof(float));
                            ESP_LOGI(TAG, "[NLMS-AEC] locked acoustic lag=%d samples (%.1f ms, corr=%.2f)", est_lag,
                                     est_lag / 16.0f, best_r);
                        }
                    }

                    // Run fast internal-SRAM leaky NLMS echo cancellation (adapt every 2nd sample -> <1ms/frame)
                    constexpr float kMu     = 0.18f;
                    constexpr float kEps    = 0.02f;
                    double frm_err_e        = 0.0;
                    bool active_cancel      = (lag_locked && frm_ref_pk > 400);
                    if (active_cancel) {
                        int pre          = std::max(0, est_lag - 16);
                        bool allow_adapt = (frm_ref_pk > 800);
                        for (int i = 0; i < n16; ++i) {
                            int pos_i  = (frame_start + i) & kRefHistMask;
                            float d    = static_cast<float>(mic_aligned[i]) * (1.0f / 32768.0f);
                            float y    = 0.0f;
                            float norm = kEps;
                            int base   = pos_i - pre;
                            for (int k = 0; k < kNlmsTaps; ++k) {
                                int idx = (base - k + kRefHistLen * 2) & kRefHistMask;
                                float x = ref_hist[idx];
                                y += nlms_w[k] * x;
                                norm += x * x;
                            }
                            float err  = d - y;
                            err_buf[i] = err;
                            frm_err_e += static_cast<double>(err) * static_cast<double>(err);
                            if (allow_adapt && ((i & 1) == 0) && norm > 0.04f) {
                                float step = (kMu * err) / norm;
                                for (int k = 0; k < kNlmsTaps; ++k) {
                                    int idx = (base - k + kRefHistLen * 2) & kRefHistMask;
                                    float w = nlms_w[k] + step * ref_hist[idx];
                                    if (w > 2.5f) w = 2.5f;
                                    else if (w < -2.5f) w = -2.5f;
                                    nlms_w[k] = w;
                                }
                            }
                        }
                        // Gentle per-frame weight leakage keeps filter bounded over long speech
                        for (int k = 0; k < kNlmsTaps; ++k) nlms_w[k] *= 0.998f;

                        // Divergence guard: never allow NLMS output energy to exceed raw mic energy
                        if (frm_err_e > frm_mic_e * 1.15) {
                            for (int k = 0; k < kNlmsTaps; ++k) nlms_w[k] *= 0.5f;
                            frm_err_e = frm_mic_e;
                            for (int i = 0; i < n16; ++i) {
                                err_buf[i] = static_cast<float>(mic_aligned[i]) * (1.0f / 32768.0f);
                            }
                        }
                    } else {
                        frm_err_e = frm_mic_e;
                        for (int i = 0; i < n16; ++i) {
                            err_buf[i] = static_cast<float>(mic_aligned[i]) * (1.0f / 32768.0f);
                        }
                    }
                    hist_pos = (frame_start + n16) & kRefHistMask;

                    // Convert 1x clean residual straight to PCM (VoiceCmdEngine::feed() already applies 5x gain!)
                    for (int i = 0; i < n16; ++i) {
                        int32_t out_s = static_cast<int32_t>(err_buf[i] * 32768.0f);
                        if (out_s > 32767) out_s = 32767;
                        else if (out_s < -32768) out_s = -32768;
                        int ao = out_s < 0 ? -out_s : out_s;
                        if (ao > dbg_out_pk) dbg_out_pk = ao;
                        clean_16k[i] = static_cast<int16_t>(out_s);
                    }
                    if (frm_mic_pk > dbg_mic_pk) dbg_mic_pk = frm_mic_pk;
                    if (frm_ref_pk > dbg_ref_pk) dbg_ref_pk = frm_ref_pk;
                    dbg_mic_e += frm_mic_e;
                    dbg_out_e += frm_err_e;

                    CarCommand cmd = voice.feed(clean_16k, n16);
                    proc_sum_us += (esp_timer_get_time() - t_proc_start);

                    if (++log_frame_cnt >= 94) {  // Exact 3.01s real-time window when zero frames drop
                        int64_t now_us = esp_timer_get_time();
                        float dt_s     = static_cast<float>(now_us - win_start_us) * 1e-6f;
                        float cpu_ms   = static_cast<float>(proc_sum_us) / (94.0f * 1000.0f);
                        float erle_db  = 0.0f;
                        if (dbg_mic_e > 1e-6 && dbg_out_e > 1e-9) {
                            erle_db = 10.0f * static_cast<float>(std::log10(dbg_mic_e / dbg_out_e));
                        }
                        ESP_LOGI(TAG, "[NLMS-AEC] dt=%.2fs cpu=%.1fms lag=%d locked=%d mic_raw=%d ref=%d aec_out=%d erle=%.1fdB",
                                 dt_s, cpu_ms, est_lag, lag_locked ? 1 : 0, dbg_mic_pk, dbg_ref_pk, dbg_out_pk, erle_db);
                        if (lag_locked && dbg_ref_pk > 2500 && erle_db < 2.0f) {
                            lag_locked = false;
                            std::memset(nlms_w, 0, kNlmsTaps * sizeof(float));
                        }
                        log_frame_cnt = 0;
                        dbg_mic_pk = dbg_ref_pk = dbg_out_pk = 0;
                        dbg_mic_e = dbg_out_e = 0.0;
                        win_start_us          = now_us;
                        proc_sum_us           = 0;
                    }

                    if (cmd == CarCommand::StopSpeaking || cmd == CarCommand::StopMusic) {
                        ESP_LOGI(TAG, ">>> Voice barge-in '%s' -> stopping speech immediately!", carCommandName(cmd));
                        g_abort_speak.store(true);
                        break;
                    }
                    if ((t_proc_start - t_read_start) < 2000) {
                        vTaskDelay(1);
                    }
                }

                if (mic_24k) heap_caps_free(mic_24k);
                if (mic_16k) heap_caps_free(mic_16k);
                if (mic_dly) heap_caps_free(mic_dly);
                if (mic_aligned) heap_caps_free(mic_aligned);
                if (ref_16k) heap_caps_free(ref_16k);
                if (clean_16k) heap_caps_free(clean_16k);
                if (err_buf) heap_caps_free(err_buf);
                if (ref_hist) heap_caps_free(ref_hist);
                if (nlms_w) heap_caps_free(nlms_w);
                if (ctx->done) xSemaphoreGive(ctx->done);
                vTaskDelete(nullptr);
            };
            // Pin to Core 1 (away from Core 0 Wi-Fi/TLS/MP3) so 32ms audio frames NEVER drop!
            xTaskCreatePinnedToCore(barge_fn, "voice_bargein", 8192, &barge_ctx, 5, nullptr, 1);
        }

        play_err = ResearchClient::instance().downloadAndPlayMp3(audio_url, g_abort_speak, false);

        if (barge_ctx.done) {
            barge_ctx.stop.store(true);
            xSemaphoreTake(barge_ctx.done, pdMS_TO_TICKS(1500));
            vSemaphoreDelete(barge_ctx.done);
        }
        if (duplex_ok) {
            AudioHal::instance().stopFullDuplex();
        }
    }

    if (play_err != ESP_OK && !g_abort_speak.load()) {
        ESP_LOGE(TAG, "[%s] playback failed (err=%s)!", label, esp_err_to_name(play_err));
        playErrorFeedback(ErrorPromptId::StreamBroken, label);
    }

    // Automatically return to silent-listen mode after speaking
    AudioHal::instance().startMic(16000);
    VoiceCmdEngine::instance().reset();
    enterSilentListen();
}

void runReportFlow(bool is_weekly) {
    auto& ui  = AvatarUi::instance();
    auto& hal = BoardHal::instance();

    if (CombatEngine::instance().isActive()) {
        CombatEngine::instance().exitCombat();
    }
    g_beat.forceStop();
    g_state.store(CarState::Researching);
    ui.setExpression(AvatarExpression::Thinking);
    hal.setRgbAll(160, 160, 160);

    AudioHal::instance().stopMic();

    if (!WifiNet::instance().isConnected()) {
        ESP_LOGW(TAG, "Cannot play %s: WiFi not connected", is_weekly ? "weekly" : "morning");
        playErrorFeedback(ErrorPromptId::WifiDisconnected, is_weekly ? "知乎周报" : "知乎早报");
        AudioHal::instance().startMic(16000);
        VoiceCmdEngine::instance().reset();
        enterSilentListen();
        return;
    }

    std::string url = ResearchClient::resolveUrl(is_weekly ? "/audio/weekly.mp3" : "/audio/morning.mp3");
    playSpeechUrl(url, is_weekly ? "知乎周报" : "知乎早报");
}

void runResearchFlow(size_t wav_len, const std::string* text_query = nullptr) {
    auto& ui  = AvatarUi::instance();
    auto& hal = BoardHal::instance();

    g_state.store(CarState::Researching);
    ui.setExpression(AvatarExpression::Thinking);
    hal.setRgbAll(160, 160, 160);

    // Stop mic while calling cloud & playing speaker
    AudioHal::instance().stopMic();

    if (!WifiNet::instance().isConnected()) {
        ESP_LOGW(TAG, "Cannot call /api/research: WiFi not connected");
        playErrorFeedback(ErrorPromptId::WifiDisconnected, "知乎深度搜索");
        AudioHal::instance().startMic(16000);
        VoiceCmdEngine::instance().reset();
        enterSilentListen();
        return;
    }

    // Background gentle thinking sway while waiting for HTTPS response
    std::atomic<bool> req_done{false};
    auto sway_fn = [](void* p) {
        auto* done  = static_cast<std::atomic<bool>*>(p);
        float phase = 0.0f;
        while (!done->load()) {
            GimbalCtrl::instance().thinkPose(phase);
            phase += 0.22f;
            vTaskDelay(pdMS_TO_TICKS(80));
        }
        vTaskDelete(nullptr);
    };
    xTaskCreatePinnedToCore(sway_fn, "think_sway", 2048, &req_done, 2, nullptr, 0);

    ResearchResult res;
    esp_err_t err = text_query
                        ? ResearchClient::instance().postTextQuery(*text_query, res)
                        : ResearchClient::instance().postAudioWav(g_wav_buf, wav_len, res);
    req_done.store(true);
    vTaskDelay(pdMS_TO_TICKS(100));

    if (err != ESP_OK || !res.ok) {
        ESP_LOGE(TAG, "Deep research failed (code=%d, http=%d, stage=%s): %s",
                 static_cast<int>(res.err_code), res.http_status, res.stage.c_str(), res.error.c_str());
        playErrorFeedback(VoicePrompt::mapResearchError(res.err_code), res.error.c_str());
        AudioHal::instance().startMic(16000);
        VoiceCmdEngine::instance().reset();
        enterSilentListen();
        return;
    }

    playSpeechUrl(res.audio_url, "知乎深度搜索");
}

void headTouchTask(void*) {
    int64_t last_press_ms = 0;
    while (true) {
        HeadTouchEvent evt = BoardHal::instance().pollHeadTouch();
        if (evt == HeadTouchEvent::Press) {
            int64_t now_ms = esp_timer_get_time() / 1000;
            if (now_ms - last_press_ms > 500) {
                last_press_ms = now_ms;
                CarState st   = g_state.load();
                if (st == CarState::Speaking) {
                    ESP_LOGI(TAG, "Head touch PRESS during Speaking -> abort playback");
                    g_abort_speak.store(true);
                } else {
                    // Temporarily disabled to prevent accidental trigger while holding/mounting head & arms
                    ESP_LOGI(TAG, "Head touch ignored (state=%d; use voice wake + 知乎深度搜索)", static_cast<int>(st));
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(45));
    }
}

void audioMainTask(void*) {
    auto& audio = AudioHal::instance();
    auto& voice = VoiceCmdEngine::instance();
    auto& ui    = AvatarUi::instance();
    auto& gimb  = GimbalCtrl::instance();
    auto& arm   = Unit8ServosArmController::instance();
    auto& hal   = BoardHal::instance();

    audio.startMic(16000);
    g_beat.reset();

    int chunk_samples = voice.isReady() ? voice.chunkSamples() : 512;
    auto* pcm_chunk   = static_cast<int16_t*>(heap_caps_malloc(chunk_samples * sizeof(int16_t), MALLOC_CAP_8BIT));

    while (true) {
        int64_t now_ms = esp_timer_get_time() / 1000;

        // 0. Check pending serial debug offline error prompt
        int pending_prompt = g_pending_prompt.exchange(0);
        if (pending_prompt >= 1 && pending_prompt <= 11) {
            audio.stopMic();
            playErrorFeedback(static_cast<ErrorPromptId>(pending_prompt), "cli prompt");
            audio.startMic(16000);
            voice.reset();
            enterSilentListen();
            continue;
        }

        // 1. Check pending Zhihu Morning / Weekly direct report playback
        int pending_rpt = g_pending_report.exchange(0);
        if (pending_rpt == 1 || pending_rpt == 2) {
            runReportFlow(pending_rpt == 2);
            continue;
        }

        // 1.5 Check head-touch / voice deep-research trigger
        if (g_head_tap_flag.exchange(false)) {
            ESP_LOGI(TAG, "=== Head-touch wake: RECORDING for deep research ===");
            if (CombatEngine::instance().isActive()) {
                CombatEngine::instance().exitCombat();
            }
            g_state.store(CarState::Recording);
            g_beat.forceStop();
            ui.setExpression(AvatarExpression::Listening);
            gimb.listenPose();
            arm.performPose(ArmPose::ListenAttentive);
            hal.setRgbAll(220, 220, 220);

            // Flush 1 frame (~32ms) so voice-triggered "知乎深度搜索 + xxxx" doesn't clip the question start
            audio.readMicMono(pcm_chunk, chunk_samples);

            int16_t* rec_pcm       = reinterpret_cast<int16_t*>(g_wav_buf + kWavHeaderBytes);
            size_t recorded        = 0;
            bool speech_started    = false;
            float rec_floor        = 0.0055f;
            float rec_max_rms      = 0.0f;
            int rec_max_peak       = 0;
            int64_t rec_start_ms   = esp_timer_get_time() / 1000;
            int64_t last_voice_ms  = rec_start_ms;

            while (recorded + chunk_samples <= kRecordMaxSamples) {
                if (g_head_tap_flag.exchange(false)) {
                    ESP_LOGI(TAG, "Second head tap -> stop recording early");
                    break;
                }
                int got = audio.readMicMono(pcm_chunk, chunk_samples);
                if (got <= 0) {
                    vTaskDelay(pdMS_TO_TICKS(10));
                    continue;
                }

                // Compute frame RMS & peak on raw audio, and store clean 3x soft-clamped PCM for crisp cloud ASR
                double sum_sq  = 0.0;
                int frame_peak = 0;
                for (int i = 0; i < got; ++i) {
                    int16_t raw = pcm_chunk[i];
                    int a       = raw < 0 ? -raw : raw;
                    if (a > frame_peak) frame_peak = a;
                    double v = static_cast<double>(raw) / 32768.0;
                    sum_sq += v * v;

                    int32_t boosted = static_cast<int32_t>(raw) * 3;
                    if (boosted > 32767) boosted = 32767;
                    else if (boosted < -32768) boosted = -32768;
                    rec_pcm[recorded + i] = static_cast<int16_t>(boosted);
                }
                recorded += static_cast<size_t>(got);

                float rms = static_cast<float>(std::sqrt(sum_sq / got));
                if (rms > rec_max_rms) rec_max_rms = rms;
                if (frame_peak > rec_max_peak) rec_max_peak = frame_peak;

                // Track quiet ambient floor slowly so normal/soft conversational speech is always detected
                if (rms < rec_floor) {
                    rec_floor = rec_floor * 0.88f + rms * 0.12f;
                } else if (!speech_started) {
                    rec_floor = rec_floor * 0.992f + rms * 0.008f;
                }
                rec_floor = std::clamp(rec_floor, 0.003f, 0.011f);

                ui.setAudioLevel(std::min(1.0f, rms * 12.0f));

                int64_t t_ms      = esp_timer_get_time() / 1000;
                float vad_thresh  = std::max(0.0085f, rec_floor * 1.75f);
                int peak_thresh   = std::max(1400, static_cast<int>(rec_floor * 32768.0f * 6.5f));
                if (rms > vad_thresh || frame_peak > peak_thresh) {
                    speech_started = true;
                    last_voice_ms  = t_ms;
                }
                // Stop after 2.2s continuous silence once user has spoken (gives comfortable breathing room for long questions!)
                if (speech_started && (t_ms - rec_start_ms) > 1800 && (t_ms - last_voice_ms) > 2200) {
                    ESP_LOGI(TAG, "[REC] End-of-speech silence detected (%.1fs recorded, max_rms=%.4f max_peak=%d floor=%.4f)",
                             static_cast<float>(recorded) / kRecordRate, rec_max_rms, rec_max_peak, rec_floor);
                    break;
                }
                // Timeout if user stayed completely silent for 8s
                if (!speech_started && (t_ms - rec_start_ms) > 8000) {
                    ESP_LOGW(TAG, "[REC] No speech detected after 8s, cancelling (max_rms=%.4f max_peak=%d floor=%.4f)",
                             rec_max_rms, rec_max_peak, rec_floor);
                    recorded = 0;
                    break;
                }
            }

            ui.setAudioLevel(0.0f);
            if (recorded >= kRecordRate / 2) {  // >= 0.5s audio
                uint32_t pcm_bytes = static_cast<uint32_t>(recorded * sizeof(int16_t));
                ResearchClient::writeWavHeader(g_wav_buf, pcm_bytes, kRecordRate);
                runResearchFlow(kWavHeaderBytes + pcm_bytes, nullptr);
            } else {
                audio.stopMic();
                playErrorFeedback(ErrorPromptId::NoSpeech, "recording too short or 8s silence");
                audio.startMic(16000);
                voice.reset();
                enterSilentListen();
            }
            continue;
        }

        // 2. Read 16kHz mono mic chunk for continuous silent-listen + beat dance
        int got = audio.readMicMono(pcm_chunk, chunk_samples);
        if (got < chunk_samples) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }

        CarState st = g_state.load();
        if (st == CarState::CmdReact && now_ms >= g_cmd_react_until_ms) {
            enterSilentListen();
            st = CarState::SilentListen;
        } else if (st == CarState::ArmedListen) {
            // Feed subtle live mic level to bottom wake waveform
            ui.setAudioLevel(std::min(1.0f, audio.lastMicRms() * 14.0f));
            if (now_ms >= g_armed_until_ms) {
                // Return gently to Idle eyes without twitching head/arm servos
                g_state.store(CarState::SilentListen);
                g_armed_until_ms = 0;
                ui.setExpression(AvatarExpression::Idle);
                ESP_LOGI(TAG, "Armed 8s window expired -> SILENT_LISTEN");
                st = CarState::SilentListen;
            }
        }

        // 3. Offline ESP-SR MultiNet7: strictly gated behind wake words ("陈小歌" / "理想同学")
        if (voice.isReady() && st != CarState::Speaking && st != CarState::Researching) {
            CarCommand cmd = voice.feed(pcm_chunk, got);
            if (cmd == CarCommand::WakeXiaoGe) {
                enterArmedListen(true);
                continue;
            } else if (cmd == CarCommand::WakeLixiang) {
                enterArmedListen(false);
                continue;
            } else if (cmd != CarCommand::None) {
                bool allow_cmd = (st == CarState::ArmedListen) ||
                                 ((st == CarState::Dancing || st == CarState::Showing) &&
                                  (cmd == CarCommand::StopMusic || cmd == CarCommand::StopSpeaking)) ||
                                 (st == CarState::Combat && cmd == CarCommand::ExitCombat);
                if (allow_cmd) {
                    if (cmd == CarCommand::StopSpeaking) {
                        enterSilentListen();
                    } else {
                        triggerCarCommand(cmd);
                    }
                    continue;
                } else {
                    ESP_LOGI(TAG, "Ignored unarmed voice cmd: %s (say 陈小歌 / 理想同学 first)", carCommandName(cmd));
                }
            }
        }

        // 4. Music beat dance detector: ONLY active after waking & requesting music/dance!
        // Zero false triggers during SilentListen or ArmedListen.
        if (st == CarState::Dancing) {
            BeatUpdate bu = g_beat.processFrame(pcm_chunk, got, now_ms);
            if (bu.beat_triggered && g_state.load() == CarState::Dancing) {
                ui.pulseBeat();
                gimb.danceStep(bu.beat_count, bu.intensity);
                arm.performPose((bu.beat_count % 2 == 0) ? ArmPose::DanceBeatA : ArmPose::DanceBeatB);
                if (bu.beat_count % 2 == 0) {
                    hal.setRgbSide(true, 220, 220, 220);
                    hal.setRgbSide(false, 40, 40, 40);
                } else {
                    hal.setRgbSide(true, 40, 40, 40);
                    hal.setRgbSide(false, 220, 220, 220);
                }
                hal.refreshRgb();
            }
            if (bu.exited_dance) {
                ESP_LOGI(TAG, "Music stopped -> auto re-centering to SILENT_LISTEN");
                enterSilentListen();
            }
        }
    }
}

void serialCliTask(void*) {
    usb_serial_jtag_driver_config_t cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    cfg.rx_buffer_size                  = 1024;
    cfg.tx_buffer_size                  = 2048;
    if (usb_serial_jtag_driver_install(&cfg) == ESP_OK) {
        usb_serial_jtag_vfs_use_driver();
    }

    std::string line;
    uint8_t ch = 0;

    while (true) {
        int n = usb_serial_jtag_read_bytes(&ch, 1, pdMS_TO_TICKS(50));
        if (n <= 0) continue;
        if (ch == '\r' || ch == '\n') {
            if (line.empty()) continue;
            ESP_LOGI(TAG, "CLI> %s", line.c_str());

            if (line == "status") {
                auto snap = CombatEngine::instance().snapshot();
                auto bts  = BtAudioBridge::instance().snapshot();
                ESP_LOGI(TAG, "STATUS: state=%d wifi=%d(%s@%s) bt_node=%d(st=%u hfp=%d route=%s) imu=%d combat=%d(p=%s rpm=%.0f g=%.2fG) sr=%d servos=%d arms=%d batt=%d%% free_psram=%u",
                         static_cast<int>(g_state.load()), WifiNet::instance().isConnected(),
                         WifiNet::instance().currentSsid().c_str(), WifiNet::instance().ipAddress().c_str(),
                         bts.online ? 1 : 0, bts.bt_state, bts.hfp_connected ? 1 : 0,
                         audioRouteModeName(BtAudioBridge::instance().routeMode()),
                         ImuBmi270::instance().isOnline(),
                         snap.active, exhaustProfileName(snap.profile), snap.rpm, snap.long_g,
                         VoiceCmdEngine::instance().isReady(), GimbalCtrl::instance().servosOnline(),
                         Unit8ServosArmController::instance().isConnected(), BoardHal::instance().getBatteryPercent(),
                         static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)));
            } else if (line == "morning" || line == "cmd morning") {
                g_pending_report.store(1);
            } else if (line == "weekly" || line == "cmd weekly") {
                g_pending_report.store(2);
            } else if (line.rfind("route ", 0) == 0) {
                std::string m = line.substr(6);
                if (m == "auto") BtAudioBridge::instance().setRouteMode(AudioRouteMode::Auto);
                else if (m == "bt") BtAudioBridge::instance().setRouteMode(AudioRouteMode::ForceBt);
                else if (m == "local") BtAudioBridge::instance().setRouteMode(AudioRouteMode::ForceLocal);
                else ESP_LOGW(TAG, "Usage: route <auto|bt|local>");
            } else if (line == "combat" || line == "cmd combat") {
                enterCombatMode();
            } else if (line == "exit" || line == "cmd exit") {
                enterSilentListen();
            } else if (line.rfind("profile ", 0) == 0) {
                int p = std::atoi(line.c_str() + 8);
                if (p >= 0 && p < static_cast<int>(ExhaustProfile::Count)) {
                    CombatEngine::instance().setProfile(static_cast<ExhaustProfile>(p));
                } else {
                    ESP_LOGW(TAG, "Usage: profile <0:FerrariV12 | 1:Ferrari458V8 | 2:AMG_V8 | 3:TurboPopBang>");
                }
            } else if (line.rfind("gas ", 0) == 0) {
                int pct = std::atoi(line.c_str() + 4);
                if (pct <= 0) {
                    CombatEngine::instance().setManualThrottle(0.0f, 0);
                } else {
                    if (!CombatEngine::instance().isActive()) enterCombatMode();
                    CombatEngine::instance().setManualThrottle(static_cast<float>(pct) / 100.0f, 3000);
                }
            } else if (line == "pop") {
                CombatEngine::instance().triggerManualPop();
            } else if (line == "imu") {
                for (int i = 0; i < 10; ++i) {
                    ImuSample s = ImuBmi270::instance().latest();
                    ESP_LOGI(TAG, "IMU[%d]: raw=(%.2f,%.2f,%.2f)G lin=(%.2f,%.2f,%.2f)G long=%.2fG lat=%.2fG axis=%c%c",
                             i, s.ax_g, s.ay_g, s.az_g, s.lin_x_g, s.lin_y_g, s.lin_z_g, s.long_g, s.lat_g,
                             ImuBmi270::instance().forwardSign() > 0 ? '+' : '-',
                             "XYZ"[ImuBmi270::instance().forwardAxis()]);
                    vTaskDelay(pdMS_TO_TICKS(250));
                }
            } else if (line == "tare") {
                ImuBmi270::instance().tare();
            } else if (line == "flip") {
                ImuBmi270::instance().flipForwardAxis(true);
            } else if (line.rfind("axis ", 0) == 0) {
                char ax = 'z';
                int sg  = 1;
                if (std::sscanf(line.c_str() + 5, "%c %d", &ax, &sg) >= 1) {
                    int idx = (ax == 'x' || ax == 'X') ? 0 : ((ax == 'y' || ax == 'Y') ? 1 : 2);
                    ImuBmi270::instance().setForwardAxis(idx, sg >= 0 ? 1 : -1, true);
                }
            } else if (line == "mic") {
                for (int i = 0; i < 10; ++i) {
                    ESP_LOGI(TAG, "MIC[%d]: ch0_peak=%d ch1_peak=%d rms=%.4f", i,
                             AudioHal::instance().lastMicCh0Peak(), AudioHal::instance().lastMicCh1Peak(),
                             AudioHal::instance().lastMicRms());
                    vTaskDelay(pdMS_TO_TICKS(300));
                }
            } else if (line == "cmds") {
                esp_mn_active_commands_print();
            } else if (line == "beat") {
                for (int i = 0; i < 12; ++i) {
                    auto d = g_beat.debugStats();
                    ESP_LOGI(TAG, "BEAT[%d]: rms=%.3f floor=%.3f rhy=%.3f/%.3f active=%d beats=%d dance=%d", i,
                             d.rms_boosted, d.noise_floor, d.rhythm_rms, d.rhythm_avg, d.active_frames,
                             d.consistent_beats, d.dancing);
                    vTaskDelay(pdMS_TO_TICKS(300));
                }
            } else if (line == "cmd wake1") {
                enterArmedListen(true);
            } else if (line == "cmd wake2") {
                enterArmedListen(false);
            } else if (line == "cmd show") {
                startFullShow();
            } else if (line == "cmd sunroof") {
                triggerCarCommand(CarCommand::OpenSunroof);
            } else if (line == "cmd left") {
                triggerCarCommand(CarCommand::OpenDriverWindow);
            } else if (line == "cmd right") {
                triggerCarCommand(CarCommand::OpenPassengerWindow);
            } else if (line == "cmd ac") {
                triggerCarCommand(CarCommand::CoolAc);
            } else if (line == "cmd dance") {
                triggerCarCommand(CarCommand::StartMusic);
            } else if (line == "cmd home" || line == "cmd stop") {
                triggerCarCommand(CarCommand::StopMusic);
            } else if (line == "touch") {
                g_head_tap_flag.store(true);
            } else if (line.rfind("wifi ", 0) == 0) {
                auto rest  = line.substr(5);
                auto space = rest.find(' ');
                if (space != std::string::npos) {
                    WifiNet::instance().setCredentials(rest.substr(0, space), rest.substr(space + 1));
                }
            } else if (line.rfind("research ", 0) == 0) {
                auto* q = new std::string(line.substr(9));
                auto fn = [](void* p) {
                    auto* qs = static_cast<std::string*>(p);
                    runResearchFlow(0, qs);
                    delete qs;
                    vTaskDelete(nullptr);
                };
                xTaskCreatePinnedToCore(fn, "cli_research", 12288, q, 4, nullptr, 1);
            } else if (line == "i2cscan") {
                Unit8ServosArmController::instance().scanI2cBus();
            } else if (line == "arm init") {
                Unit8ServosArmController::instance().reprobe();
            } else if (line == "arm mid") {
                Unit8ServosArmController::instance().setAngles(90, 90);
                ESP_LOGI(TAG, "ARM -> mid (L=90, R=90)");
            } else if (line.rfind("arm pose ", 0) == 0) {
                std::string p = line.substr(9);
                auto& arm     = Unit8ServosArmController::instance();
                if (p == "relax") arm.performPose(ArmPose::Relax);
                else if (p == "sky") arm.performPose(ArmPose::PointSky);
                else if (p == "left") arm.performPose(ArmPose::PointLeft);
                else if (p == "right") arm.performPose(ArmPose::PointRight);
                else if (p == "cool") arm.performPose(ArmPose::CoolFan);
                else if (p == "dancea") arm.performPose(ArmPose::DanceBeatA);
                else if (p == "danceb") arm.performPose(ArmPose::DanceBeatB);
                else if (p == "listen") arm.performPose(ArmPose::ListenAttentive);
                else ESP_LOGW(TAG, "Unknown pose: %s (relax|sky|left|right|cool|dancea|danceb|listen)", p.c_str());
                ESP_LOGI(TAG, "ARM pose '%s' -> (L=%u, R=%u) connected=%d", p.c_str(), arm.lastLeftAngle(),
                         arm.lastRightAngle(), arm.isConnected());
            } else if (line.rfind("arm ", 0) == 0) {
                int l = -1, r = -1;
                if (std::sscanf(line.c_str() + 4, "%d %d", &l, &r) == 2 && l >= 0 && l <= 180 && r >= 0 && r <= 180) {
                    Unit8ServosArmController::instance().setAngles(static_cast<uint8_t>(l), static_cast<uint8_t>(r));
                    ESP_LOGI(TAG, "ARM -> (L=%d, R=%d) connected=%d", l, r,
                             Unit8ServosArmController::instance().isConnected());
                } else {
                    ESP_LOGW(TAG, "Usage: arm <L 0-180> <R 0-180> | arm mid | arm init | arm pose <name>");
                }
            } else if (line == "prompt list") {
                for (int i = 1; i <= 11; ++i) {
                    auto pid = static_cast<ErrorPromptId>(i);
                    ESP_LOGI(TAG, "  prompt %2d -> [%s] %s", i, VoicePrompt::name(pid), VoicePrompt::text(pid));
                }
            } else if (line.rfind("prompt ", 0) == 0) {
                int id = std::atoi(line.c_str() + 7);
                if (id >= 1 && id <= 11) {
                    g_pending_prompt.store(id);
                } else {
                    ESP_LOGW(TAG, "Usage: prompt <1-11> | prompt list");
                }
            } else if (line.rfind("vol ", 0) == 0) {
                AudioHal::instance().setVolume(std::atoi(line.c_str() + 4));
            } else {
                ESP_LOGI(TAG, "Commands: status | morning | weekly | prompt <1-11|list> | route <auto|bt|local> | combat | exit | profile <0-3> | gas <0-100> | pop | imu | tare | flip | axis <x|y|z> <1|-1> | cmd sunroof|left|right|ac|dance|home | touch | wifi <ssid> <pass> | research <q> | vol <0-100>");
            }
            line.clear();
        } else if (ch >= 32 && ch < 127 && line.size() < 200) {
            line.push_back(static_cast<char>(ch));
        }
    }
}

}  // namespace

extern "C" void app_main(void) {
    ESP_LOGI(TAG, "==========================================");
    ESP_LOGI(TAG, "  XiaoGe Car Companion Firmware (Stage 2) ");
    ESP_LOGI(TAG, "  API_BASE_URL: %s", CAR_API_BASE_URL);
    ESP_LOGI(TAG, "==========================================");

    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    // Allocate PSRAM WAV recording buffer once (44B + 480KB)
    g_wav_buf = static_cast<uint8_t*>(
        heap_caps_malloc(kWavHeaderBytes + kRecordMaxSamples * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    ESP_ERROR_CHECK(g_wav_buf ? ESP_OK : ESP_ERR_NO_MEM);

    // 1. Bring up K151 board hardware (PMIC, LCD, PY32 servo power + RGB, Si12T touch)
    ESP_ERROR_CHECK(BoardHal::instance().init());

    // 2. Start 320x240 Avatar UI immediately so screen comes alive fast
    ESP_ERROR_CHECK(AvatarUi::instance().init());

    // 3. Init 2-axis Feetech SCSCL gimbal, Phase 3 Grove arm controller, and onboard BMI270 IMU (0x69)
    GimbalCtrl::instance().init();
    Unit8ServosArmController::instance().init();
    ImuBmi270::instance().init(BoardHal::instance().internalI2cBus(), 0x69);

    // 4. Init CoreS3 ES7210 mic + AW88298 speaker
    ESP_ERROR_CHECK(AudioHal::instance().init(BoardHal::instance().internalI2cBus()));

    // 5. Init ESP-SR MultiNet7 Chinese offline car commands
    VoiceCmdEngine::instance().init();

    // 6. Start APSTA WiFi (STA for cloud research + SoftAP "XiaoGe-Combat" 192.168.4.1 & ESP-NOW)
    WifiNet::instance().init();

    // 6.5 Start Plan-B Exhaust Cockpit WebSocket Server & Plan-A/B Combat Virtual Engine
    ExhaustWebServer::instance().setCombatToggleCallback(onWebCombatToggle);
    ExhaustWebServer::instance().start();
    CombatEngine::instance().setTelemetryCallback([](const CombatTelemetry& t) {
        ExhaustWebServer::instance().broadcastTelemetry(t);
    });
    CombatEngine::instance().init();
    BtAudioBridge::instance().setAbortCallback(onBtAbortVoice);
    BtAudioBridge::instance().init();

    // 7. Enter default SILENT_LISTEN mode (mute!)
    enterSilentListen();

    // 8. Spawn head-touch monitor, main audio/SR/beat/research task, and USB-Serial debug CLI
    xTaskCreatePinnedToCore(headTouchTask, "head_touch", 4096, nullptr, 4, nullptr, 1);
    xTaskCreatePinnedToCore(audioMainTask, "audio_main", 16384, nullptr, 5, nullptr, 0);
    xTaskCreatePinnedToCore(serialCliTask, "serial_cli", 4096, nullptr, 2, nullptr, 1);
}
