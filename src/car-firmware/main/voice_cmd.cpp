#include "voice_cmd.h"

#include <algorithm>
#include "esp_log.h"
#include "esp_mn_iface.h"
#include "esp_mn_models.h"
#include "esp_mn_speech_commands.h"
#include "esp_timer.h"
#include "model_path.h"

static const char* TAG = "VoiceCmd";

const char* carCommandName(CarCommand cmd) {
    switch (cmd) {
        case CarCommand::WakeXiaoGe:          return "WAKE_XIAOGE";
        case CarCommand::WakeLixiang:         return "WAKE_LIXIANG";
        case CarCommand::OpenSunroof:         return "OPEN_SUNROOF";
        case CarCommand::CloseSunroof:        return "CLOSE_SUNROOF";
        case CarCommand::OpenDriverWindow:    return "OPEN_DRIVER_WIN";
        case CarCommand::OpenPassengerWindow: return "OPEN_PASSENGER_WIN";
        case CarCommand::CoolAc:              return "COOL_AC";
        case CarCommand::StartMusic:          return "START_MUSIC";
        case CarCommand::StopMusic:           return "STOP_MUSIC";
        case CarCommand::EnterCombat:         return "ENTER_COMBAT";
        case CarCommand::ExitCombat:          return "EXIT_COMBAT";
        case CarCommand::DeepSearch:          return "DEEP_SEARCH";
        case CarCommand::StopSpeaking:        return "STOP_SPEAKING";
        case CarCommand::FullShow:            return "FULL_SHOW";
        case CarCommand::PlayMorning:         return "PLAY_MORNING";
        case CarCommand::PlayWeekly:          return "PLAY_WEEKLY";
        case CarCommand::RouteBt:             return "ROUTE_BT";
        case CarCommand::RouteLocal:          return "ROUTE_LOCAL";
        default:                              return "NONE";
    }
}

VoiceCmdEngine& VoiceCmdEngine::instance() {
    static VoiceCmdEngine inst;
    return inst;
}

esp_err_t VoiceCmdEngine::init() {
    srmodel_list_t* models = esp_srmodel_init("model");
    if (!models) {
        ESP_LOGE(TAG, "Failed to load ESP-SR models from 'model' partition");
        return ESP_ERR_NOT_FOUND;
    }
    models_ = models;

    char* mn_name = esp_srmodel_filter(models, ESP_MN_PREFIX, ESP_MN_CHINESE);
    if (!mn_name) {
        ESP_LOGE(TAG, "No Chinese MultiNet model found in partition");
        return ESP_ERR_NOT_FOUND;
    }

    const esp_mn_iface_t* multinet = esp_mn_handle_from_name(mn_name);
    if (!multinet) {
        ESP_LOGE(TAG, "esp_mn_handle_from_name failed for %s", mn_name);
        return ESP_FAIL;
    }

    // Create MultiNet instance with 5.5s continuous timeout window (auto-cleaned on timeout)
    model_iface_data_t* data = multinet->create(mn_name, 5500);
    if (!data) {
        ESP_LOGE(TAG, "MultiNet create failed");
        return ESP_ERR_NO_MEM;
    }

    // Allocate & bind command list to MultiNet7 BEFORE adding custom Chinese car commands!
    esp_err_t alloc_err = esp_mn_commands_alloc(multinet, data);
    if (alloc_err != ESP_OK && alloc_err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "esp_mn_commands_alloc failed: %s", esp_err_to_name(alloc_err));
        return alloc_err;
    }

    // Register custom Chinese car-control commands (pinyin without tone marks)
    esp_mn_commands_clear();
    esp_mn_commands_add(1, "da kai tian chuang");
    esp_mn_commands_add(2, "guan bi tian chuang");
    esp_mn_commands_add(3, "da kai zhu jia che chuang");
    esp_mn_commands_add(4, "da kai che chuang");
    esp_mn_commands_add(5, "da kai fu jia che chuang");
    esp_mn_commands_add(6, "da kai kong tiao");
    esp_mn_commands_add(7, "tai re le");
    esp_mn_commands_add(8, "bo fang yin yue");
    esp_mn_commands_add(9, "fang shou ge");
    esp_mn_commands_add(10, "ting zhi bo fang");
    esp_mn_commands_add(11, "guan bi yin yue");
    esp_mn_commands_add(12, "jin ru zhan dou mo shi");
    esp_mn_commands_add(13, "zhan dou mo shi");
    esp_mn_commands_add(14, "tui chu zhan dou mo shi");
    esp_mn_commands_add(15, "guan bi zhan dou mo shi");
    esp_mn_commands_add(16, "chen xiao ge");
    esp_mn_commands_add(17, "li xiang tong xue");
    esp_mn_commands_add(18, "tiao wu");
    esp_mn_commands_add(19, "zhi hu shen du sou suo");
    esp_mn_commands_add(20, "shen du sou suo");
    esp_mn_commands_add(21, "yong zhi hu sou suo");
    esp_mn_commands_add(22, "bang wo cha yi xia");
    esp_mn_commands_add(23, "zhi hu cha yi xia");
    esp_mn_commands_add(24, "ting zhi");
    esp_mn_commands_add(25, "bie shuo le");
    esp_mn_commands_add(26, "bu yao shuo le");
    esp_mn_commands_add(27, "ting yi xia");
    esp_mn_commands_add(28, "bi zui");
    esp_mn_commands_add(29, "hao le hao le");
    esp_mn_commands_add(30, "biao yan quan tao dong zuo");
    esp_mn_commands_add(31, "biao yan yi xia");
    esp_mn_commands_add(32, "zhan shi quan tao dong zuo");
    // Phonetic tolerance aliases for "理想同学" (trailing "xue" & fast "xiang" soften in natural speech)
    esp_mn_commands_add(33, "li xiang tong xie");
    esp_mn_commands_add(34, "li xiang tong xu");
    esp_mn_commands_add(35, "li xian tong xue");
    esp_mn_commands_add(36, "ni xiang tong xue");
    esp_mn_commands_add(37, "li shang tong xue");
    // Zhihu Morning / Weekly direct voice briefings
    esp_mn_commands_add(38, "zhi hu zao bao");
    esp_mn_commands_add(39, "zhi hu ri bao");
    esp_mn_commands_add(40, "bo fang zao bao");
    esp_mn_commands_add(41, "ting zao bao");
    esp_mn_commands_add(42, "jin tian de zao bao");
    esp_mn_commands_add(43, "zhi hu zhou bao");
    esp_mn_commands_add(44, "chuang zuo zhou bao");
    esp_mn_commands_add(45, "bo fang zhou bao");
    esp_mn_commands_add(46, "ting zhou bao");
    // Audio output route override (car BT speakers vs K151 local speaker)
    esp_mn_commands_add(47, "yong che zai yin xiang");
    esp_mn_commands_add(48, "yong ben ji bo fang");
    esp_mn_error_t* err_cmds = esp_mn_commands_update();
    if (err_cmds && err_cmds->num > 0) {
        ESP_LOGW(TAG, "MultiNet failed to parse %d command(s)", err_cmds->num);
    }
    esp_mn_active_commands_print();

    multinet->set_det_threshold(data, 0.13f);
    chunk_samples_ = multinet->get_samp_chunksize(data);
    mn_if_         = multinet;
    mn_data_       = data;
    ready_         = true;

    ESP_LOGI(TAG, "ESP-SR MultiNet ready: model=%s chunk=%d samples (%.1f ms)", mn_name, chunk_samples_,
             chunk_samples_ * 1000.0f / 16000.0f);
    return ESP_OK;
}

namespace {
int g_quiet_frames    = 0;
int g_active_frames   = 0;
int g_win_peak        = 0;
int g_win_raw_peak    = 0;
int g_win_clip_cnt    = 0;
int g_win_speech_frms = 0;
float g_ambient_raw   = 1200.0f;

void resetWindowStats() {
    g_active_frames   = 0;
    g_quiet_frames    = 0;
    g_win_peak        = 0;
    g_win_raw_peak    = 0;
    g_win_clip_cnt    = 0;
    g_win_speech_frms = 0;
}
}  // namespace

void VoiceCmdEngine::reset() {
    if (!ready_) return;
    auto mn   = static_cast<const esp_mn_iface_t*>(mn_if_);
    auto data = static_cast<model_iface_data_t*>(mn_data_);
    mn->clean(data);
    resetWindowStats();
}

CarCommand VoiceCmdEngine::feed(const int16_t* pcm_16k_mono, size_t sample_count) {
    if (!ready_ || !pcm_16k_mono || static_cast<int>(sample_count) < chunk_samples_) {
        return CarCommand::None;
    }

    auto mn   = static_cast<const esp_mn_iface_t*>(mn_if_);
    auto data = static_cast<model_iface_data_t*>(mn_data_);

    // Apply clean 5x soft-clamped digital gain (calibrated from real desktop logs:
    // speech raw_peak 3000..5500 -> 15000..27500 with 0% clip and clean SNR!)
    static int16_t boosted[1024];
    int n            = std::min<int>(chunk_samples_, 1024);
    int peak         = 0;
    int raw_peak     = 0;
    int clip_samples = 0;
    for (int i = 0; i < n; ++i) {
        int32_t raw = static_cast<int32_t>(pcm_16k_mono[i]);
        int ra      = raw < 0 ? -raw : raw;
        if (ra > raw_peak) raw_peak = ra;
        int32_t v = raw * 5;
        if (v >= 32767) {
            v = 32767;
            clip_samples++;
        } else if (v <= -32768) {
            v = -32768;
            clip_samples++;
        }
        boosted[i] = static_cast<int16_t>(v);
        int a      = v < 0 ? -v : v;
        if (a > peak) peak = a;
    }

    // Adaptive ambient noise tracker (raw PCM domain) so silence refresh works in any room!
    float raw_f = static_cast<float>(raw_peak);
    if (raw_f < g_ambient_raw) {
        g_ambient_raw = g_ambient_raw * 0.92f + raw_f * 0.08f;
    } else {
        g_ambient_raw = g_ambient_raw * 0.996f + raw_f * 0.004f;
    }
    g_ambient_raw = std::clamp(g_ambient_raw, 400.0f, 3500.0f);

    float speech_raw_thresh = std::max(1200.0f, g_ambient_raw * 1.55f);
    bool is_quiet           = (raw_f < speech_raw_thresh);

    if (peak > g_win_peak) g_win_peak = peak;
    if (raw_peak > g_win_raw_peak) g_win_raw_peak = raw_peak;
    if (!is_quiet) {
        g_win_clip_cnt += clip_samples;
        g_win_speech_frms++;
    }

    auto clipPct = [&]() -> float {
        int total = std::max(1, g_win_speech_frms * n);
        return static_cast<float>(g_win_clip_cnt) * 100.0f / static_cast<float>(total);
    };

    // IMPORTANT: MultiNet7 needs ~0.6-1.0s of trailing silence AFTER speech to finalize CTC decoding!
    // - After real speech: wait >= ~1.6s (50 quiet frames) before cleaning as NO_MATCH so we NEVER wipe a valid hit!
    // - During pure silence (!had_speech): silently refresh every ~2.4s (75 frames) so the 5.5s timeout never chops speech.
    if (is_quiet) {
        g_quiet_frames++;
        bool had_speech = (g_win_speech_frms >= 3);
        if (had_speech && g_quiet_frames >= 50) {
            ESP_LOGI(TAG, "[VOICE] NO_MATCH (speech_end) speech_ms=%d raw_peak=%d amb=%.0f boost_peak=%d clip=%.1f%%",
                     g_win_speech_frms * 32, g_win_raw_peak, g_ambient_raw, g_win_peak, clipPct());
            mn->clean(data);
            resetWindowStats();
        } else if (!had_speech && g_active_frames >= 75 && g_quiet_frames >= 25) {
            mn->clean(data);
            resetWindowStats();
        }
    } else {
        g_quiet_frames = 0;
    }
    g_active_frames++;

    esp_mn_state_t state = mn->detect(data, boosted);
    if (state == ESP_MN_STATE_TIMEOUT) {
        if (g_win_speech_frms >= 5) {
            ESP_LOGI(TAG, "[VOICE] NO_MATCH (timeout) speech_ms=%d raw_peak=%d amb=%.0f boost_peak=%d clip=%.1f%%",
                     g_win_speech_frms * 32, g_win_raw_peak, g_ambient_raw, g_win_peak, clipPct());
        }
        mn->clean(data);
        resetWindowStats();
        return CarCommand::None;
    }

    if (state == ESP_MN_STATE_DETECTED) {
        esp_mn_results_t* res = mn->get_results(data);
        CarCommand cmd        = CarCommand::None;
        int64_t now_ms        = esp_timer_get_time() / 1000;
        float clip_p          = clipPct();

        if (res && res->num > 0) {
            int cid            = res->command_id[0];
            float prob         = res->prob[0];
            const char* phrase = res->string;
            bool is_wake_cid   = (cid == 16 || cid == 17 || (cid >= 33 && cid <= 37));
            bool is_short_stop = (cid == 24 || cid == 28);
            bool is_long_stop  = (cid == 10 || cid == 25 || cid == 26 || cid == 27 || cid == 29);
            float min_prob     = is_short_stop ? 0.22f
                                               : (is_wake_cid ? 0.14f : (is_long_stop ? 0.17f : 0.19f));

            if (now_ms < cooldown_until_ms_) {
                ESP_LOGI(TAG, "[VOICE] COOLDOWN cid=%d phrase=\"%s\" prob=%.2f rem_ms=%lld raw_peak=%d amb=%.0f clip=%.1f%%",
                         cid, phrase, prob, static_cast<long long>(cooldown_until_ms_ - now_ms), g_win_raw_peak,
                         g_ambient_raw, clip_p);
            } else if (prob < min_prob) {
                ESP_LOGI(TAG, "[VOICE] REJECT cid=%d phrase=\"%s\" prob=%.2f < min=%.2f raw_peak=%d amb=%.0f boost_peak=%d clip=%.1f%%",
                         cid, phrase, prob, min_prob, g_win_raw_peak, g_ambient_raw, g_win_peak, clip_p);
            } else {
                switch (cid) {
                    case 1:  cmd = CarCommand::OpenSunroof; break;
                    case 2:  cmd = CarCommand::CloseSunroof; break;
                    case 3:
                    case 4:  cmd = CarCommand::OpenDriverWindow; break;
                    case 5:  cmd = CarCommand::OpenPassengerWindow; break;
                    case 6:
                    case 7:  cmd = CarCommand::CoolAc; break;
                    case 8:
                    case 9:
                    case 18: cmd = CarCommand::StartMusic; break;
                    case 10:
                    case 11: cmd = CarCommand::StopMusic; break;
                    case 12:
                    case 13: cmd = CarCommand::EnterCombat; break;
                    case 14:
                    case 15: cmd = CarCommand::ExitCombat; break;
                    case 16: cmd = CarCommand::WakeXiaoGe; break;
                    case 17:
                    case 33:
                    case 34:
                    case 35:
                    case 36:
                    case 37: cmd = CarCommand::WakeLixiang; break;
                    case 19:
                    case 20:
                    case 21:
                    case 22:
                    case 23: cmd = CarCommand::DeepSearch; break;
                    case 24:
                    case 25:
                    case 26:
                    case 27:
                    case 28:
                    case 29: cmd = CarCommand::StopSpeaking; break;
                    case 30:
                    case 31:
                    case 32: cmd = CarCommand::FullShow; break;
                    case 38:
                    case 39:
                    case 40:
                    case 41:
                    case 42: cmd = CarCommand::PlayMorning; break;
                    case 43:
                    case 44:
                    case 45:
                    case 46: cmd = CarCommand::PlayWeekly; break;
                    case 47: cmd = CarCommand::RouteBt; break;
                    case 48: cmd = CarCommand::RouteLocal; break;
                    default: break;
                }
                if (cmd != CarCommand::None) {
                    ESP_LOGI(TAG, "[VOICE] HIT cid=%d cmd=%s phrase=\"%s\" prob=%.2f (min=%.2f) raw_peak=%d amb=%.0f boost_peak=%d clip=%.1f%%",
                             cid, carCommandName(cmd), phrase, prob, min_prob, g_win_raw_peak, g_ambient_raw,
                             g_win_peak, clip_p);
                    // Short 350ms cooldown after wake word so chained phrases like "理想同学，打开天窗" work smoothly
                    cooldown_until_ms_ = now_ms + (is_wake_cid ? 350 : 1200);
                }
            }
        }
        mn->clean(data);
        resetWindowStats();
        return cmd;
    }

    return CarCommand::None;
}
