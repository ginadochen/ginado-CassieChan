#include "research_client.h"
#include "audio_hal.h"
#include "avatar_ui.h"
#include "bt_audio_bridge.h"
#include "config_loader.h"
#include "gimbal_ctrl.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include "cJSON.h"
#include "esp_audio_dec_default.h"
#include "esp_audio_simple_dec.h"
#include "esp_audio_simple_dec_default.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char* TAG = "ResearchClient";

namespace {

constexpr size_t kMaxMp3Bytes       = 2 * 1024 * 1024;  // Fallback cap in 8MB PSRAM
constexpr size_t kStreamRingBytes   = 256 * 1024;       // 256 KB streaming ring buffer in PSRAM (~32s @ 64kbps)
constexpr size_t kPrebufferBytes    = 56 * 1024;        // 56 KB initial pre-buffer (~7s audio)
constexpr size_t kRebufferBytes     = 24 * 1024;        // 24 KB mid-stream re-buffer (~3s audio)

struct Mp3StreamCtx {
    std::string url;
    uint8_t* ring                  = nullptr;
    size_t cap                     = 0;
    size_t head                    = 0;
    size_t tail                    = 0;
    size_t count                   = 0;
    SemaphoreHandle_t mu           = nullptr;
    SemaphoreHandle_t prod_done    = nullptr;
    const std::atomic<bool>* abort = nullptr;
    std::atomic<bool> stop_prod{false};
    std::atomic<bool> done{false};
    std::atomic<bool> ok{false};
    std::atomic<size_t> total_bytes{0};
    int http_status                = 0;
    int64_t content_len            = -1;

    size_t available() {
        xSemaphoreTake(mu, portMAX_DELAY);
        size_t n = count;
        xSemaphoreGive(mu);
        return n;
    }

    size_t freeSpace() {
        xSemaphoreTake(mu, portMAX_DELAY);
        size_t n = cap - count;
        xSemaphoreGive(mu);
        return n;
    }

    size_t push(const uint8_t* src, size_t len) {
        xSemaphoreTake(mu, portMAX_DELAY);
        size_t to_write = std::min(len, cap - count);
        size_t first    = std::min(to_write, cap - head);
        if (first > 0) std::memcpy(ring + head, src, first);
        size_t second = to_write - first;
        if (second > 0) std::memcpy(ring, src + first, second);
        head = (head + to_write) % cap;
        count += to_write;
        xSemaphoreGive(mu);
        return to_write;
    }

    size_t pop(uint8_t* dst, size_t max_len) {
        xSemaphoreTake(mu, portMAX_DELAY);
        size_t to_read = std::min(max_len, count);
        size_t first   = std::min(to_read, cap - tail);
        if (first > 0) std::memcpy(dst, ring + tail, first);
        size_t second = to_read - first;
        if (second > 0) std::memcpy(dst + first, ring, second);
        tail = (tail + to_read) % cap;
        count -= to_read;
        xSemaphoreGive(mu);
        return to_read;
    }
};

struct HttpBuf {
    uint8_t* data   = nullptr;
    size_t len      = 0;
    size_t cap      = 0;
    bool use_psram  = false;
    bool overflowed = false;
};

esp_err_t httpCollectHandler(esp_http_client_event_t* evt) {
    auto* buf = static_cast<HttpBuf*>(evt->user_data);
    if (!buf) return ESP_OK;

    if (evt->event_id == HTTP_EVENT_ON_DATA && evt->data_len > 0) {
        size_t need = buf->len + static_cast<size_t>(evt->data_len);
        if (need > buf->cap) {
            size_t max_cap = buf->use_psram ? kMaxMp3Bytes : 65536;
            if (need > max_cap) {
                buf->overflowed = true;
                return ESP_FAIL;
            }
            size_t new_cap = std::min(max_cap, std::max(need, buf->cap ? buf->cap * 2 : static_cast<size_t>(16384)));
            uint32_t caps  = buf->use_psram ? (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : MALLOC_CAP_8BIT;
            auto* next     = static_cast<uint8_t*>(heap_caps_realloc(buf->data, new_cap, caps));
            if (!next) return ESP_ERR_NO_MEM;
            buf->data = next;
            buf->cap  = new_cap;
        }
        std::memcpy(buf->data + buf->len, evt->data, evt->data_len);
        buf->len += static_cast<size_t>(evt->data_len);
    }
    return ESP_OK;
}

void ensureSimpleDecRegistered() {
    static bool registered = false;
    if (!registered) {
        esp_audio_dec_register_default();
        esp_audio_simple_dec_register_default();
        registered = true;
    }
}

void attachApiKeyIfSameOrigin(esp_http_client_handle_t client, const std::string& url) {
    if (!client || CAR_API_KEY[0] == '\0') return;
    std::string base = CAR_API_BASE_URL;
    while (!base.empty() && base.back() == '/') base.pop_back();
    if (!base.empty() && url.rfind(base, 0) == 0) {
        esp_http_client_set_header(client, "X-Api-Key", CAR_API_KEY);
    }
}

void classifyHttpError(esp_err_t err, int status, const std::string& body, ResearchResult& out) {
    out.http_status = status;

    if (err != ESP_OK) {
        out.error = std::string("HTTP error: ") + esp_err_to_name(err);
        if (err == ESP_ERR_HTTP_EAGAIN || err == ESP_ERR_TIMEOUT) {
            out.err_code = ResearchErrCode::Timeout;
        } else if (err == ESP_ERR_NO_MEM) {
            out.err_code = ResearchErrCode::InternalError;
        } else {
            out.err_code = ResearchErrCode::ConnectFailed;
        }
        return;
    }

    // Try extracting structured { stage, error } from backend JSON response
    std::string parsed_err;
    cJSON* root = body.empty() ? nullptr : cJSON_Parse(body.c_str());
    if (root) {
        cJSON* j_stage = cJSON_GetObjectItem(root, "stage");
        cJSON* j_err   = cJSON_GetObjectItem(root, "error");
        if (cJSON_IsString(j_stage) && j_stage->valuestring) out.stage = j_stage->valuestring;
        if (cJSON_IsString(j_err) && j_err->valuestring) parsed_err = j_err->valuestring;
        cJSON_Delete(root);
    }

    out.error = "HTTP " + std::to_string(status) +
                (out.stage.empty() ? "" : " [" + out.stage + "]") +
                ": " + (parsed_err.empty() ? body.substr(0, 140) : parsed_err);

    if (status == 401 || status == 403) {
        out.err_code = ResearchErrCode::AuthFailed;
    } else if (status == 429) {
        out.err_code = ResearchErrCode::RateOrQuota;
    } else if (status == 408 || status == 504) {
        out.err_code = ResearchErrCode::Timeout;
    } else if (out.stage == "asr" || out.stage == "whisper") {
        out.err_code = ResearchErrCode::AsrFailed;
    } else if (out.stage == "zhida" || out.stage == "parse") {
        out.err_code = ResearchErrCode::ZhidaFailed;
    } else if (out.stage == "tts") {
        out.err_code = ResearchErrCode::TtsFailed;
    } else if (status == 400) {
        out.err_code = ResearchErrCode::AsrFailed;
    } else {
        out.err_code = ResearchErrCode::InternalError;
    }
}

void mp3DownloadProducerTask(void* arg) {
    auto* ctx = static_cast<Mp3StreamCtx*>(arg);

    esp_http_client_config_t cfg = {};
    cfg.url                      = ctx->url.c_str();
    cfg.method                   = HTTP_METHOD_GET;
    cfg.timeout_ms               = 2500;  // Short per-read timeout for responsive abort; multi-retry below
    cfg.buffer_size              = 8192;
    cfg.crt_bundle_attach        = esp_crt_bundle_attach;

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) {
        ESP_LOGE(TAG, "MP3 stream init failed (OOM)");
        ctx->done.store(true);
        xSemaphoreGive(ctx->prod_done);
        vTaskDelete(nullptr);
        return;
    }
    attachApiKeyIfSameOrigin(client, ctx->url);

    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "MP3 stream open failed: %s", esp_err_to_name(err));
        esp_http_client_cleanup(client);
        ctx->done.store(true);
        xSemaphoreGive(ctx->prod_done);
        vTaskDelete(nullptr);
        return;
    }

    ctx->content_len = esp_http_client_fetch_headers(client);
    ctx->http_status = esp_http_client_get_status_code(client);
    if (ctx->http_status != 200) {
        ESP_LOGE(TAG, "MP3 stream HTTP %d (content_len=%lld)", ctx->http_status,
                 static_cast<long long>(ctx->content_len));
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        ctx->done.store(true);
        xSemaphoreGive(ctx->prod_done);
        vTaskDelete(nullptr);
        return;
    }

    ESP_LOGI(TAG, "MP3 stream HTTP 200 (content_len=%lld bytes), buffering...",
             static_cast<long long>(ctx->content_len));

    uint8_t tmp[2048];
    int empty_reads = 0;
    while (!ctx->stop_prod.load() && !ctx->abort->load()) {
        // Backpressure when PSRAM ring buffer is nearly full
        if (ctx->freeSpace() < sizeof(tmp)) {
            vTaskDelay(pdMS_TO_TICKS(15));
            continue;
        }

        int n = esp_http_client_read(client, reinterpret_cast<char*>(tmp), sizeof(tmp));
        if (n > 0) {
            empty_reads = 0;
            size_t off  = 0;
            while (off < static_cast<size_t>(n) && !ctx->stop_prod.load() && !ctx->abort->load()) {
                size_t pushed = ctx->push(tmp + off, static_cast<size_t>(n) - off);
                off += pushed;
                if (off < static_cast<size_t>(n)) {
                    vTaskDelay(pdMS_TO_TICKS(10));
                }
            }
            ctx->total_bytes.fetch_add(off);
        } else if (n == 0) {
            bool eof = esp_http_client_is_complete_data_received(client) ||
                       (ctx->content_len > 0 && static_cast<int64_t>(ctx->total_bytes.load()) >= ctx->content_len);
            if (eof) {
                ctx->ok.store(ctx->total_bytes.load() >= 64);
                break;
            }
            if (++empty_reads >= 10) {
                ESP_LOGW(TAG, "MP3 stream stalled after %u bytes",
                         static_cast<unsigned>(ctx->total_bytes.load()));
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(20));
        } else {
            if (n == -ESP_ERR_HTTP_EAGAIN && ++empty_reads < 10) {
                vTaskDelay(pdMS_TO_TICKS(20));
                continue;
            }
            ESP_LOGE(TAG, "MP3 stream read error: %d (got %u bytes)", n,
                     static_cast<unsigned>(ctx->total_bytes.load()));
            break;
        }
    }

    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    ctx->done.store(true);
    xSemaphoreGive(ctx->prod_done);
    vTaskDelete(nullptr);
}

}  // namespace

ResearchClient& ResearchClient::instance() {
    static ResearchClient inst;
    return inst;
}

void ResearchClient::writeWavHeader(uint8_t* dst44, uint32_t pcm_bytes, uint32_t sample_rate) {
    uint32_t riff_size = 36 + pcm_bytes;
    uint32_t byte_rate = sample_rate * 2;  // 16-bit mono
    uint16_t block_aln = 2;
    uint16_t bits      = 16;
    uint16_t channels  = 1;
    uint16_t pcm_fmt   = 1;
    uint32_t fmt_size  = 16;

    std::memcpy(dst44 + 0, "RIFF", 4);
    std::memcpy(dst44 + 4, &riff_size, 4);
    std::memcpy(dst44 + 8, "WAVEfmt ", 8);
    std::memcpy(dst44 + 16, &fmt_size, 4);
    std::memcpy(dst44 + 20, &pcm_fmt, 2);
    std::memcpy(dst44 + 22, &channels, 2);
    std::memcpy(dst44 + 24, &sample_rate, 4);
    std::memcpy(dst44 + 28, &byte_rate, 4);
    std::memcpy(dst44 + 32, &block_aln, 2);
    std::memcpy(dst44 + 34, &bits, 2);
    std::memcpy(dst44 + 36, "data", 4);
    std::memcpy(dst44 + 40, &pcm_bytes, 4);
}

std::string ResearchClient::resolveUrl(const std::string& path_or_url) {
    if (path_or_url.rfind("http://", 0) == 0 || path_or_url.rfind("https://", 0) == 0) {
        return path_or_url;
    }
    std::string base = CAR_API_BASE_URL;
    while (!base.empty() && base.back() == '/') base.pop_back();
    if (!path_or_url.empty() && path_or_url.front() == '/') return base + path_or_url;
    return base + "/" + path_or_url;
}

esp_err_t ResearchClient::parseResearchJson(const std::string& body, ResearchResult& out) {
    cJSON* root = cJSON_Parse(body.c_str());
    if (!root) {
        out.error    = "Invalid JSON response";
        out.err_code = ResearchErrCode::InternalError;
        return ESP_FAIL;
    }

    cJSON* j_stage = cJSON_GetObjectItem(root, "stage");
    if (cJSON_IsString(j_stage) && j_stage->valuestring) {
        out.stage = j_stage->valuestring;
    }

    cJSON* j_err = cJSON_GetObjectItem(root, "error");
    if (cJSON_IsString(j_err) && j_err->valuestring && j_err->valuestring[0] != '\0') {
        out.error = j_err->valuestring;
        if (out.stage == "asr" || out.stage == "whisper") out.err_code = ResearchErrCode::AsrFailed;
        else if (out.stage == "zhida" || out.stage == "parse") out.err_code = ResearchErrCode::ZhidaFailed;
        else if (out.stage == "tts") out.err_code = ResearchErrCode::TtsFailed;
        else out.err_code = ResearchErrCode::InternalError;
        cJSON_Delete(root);
        return ESP_FAIL;
    }

    cJSON* j_id    = cJSON_GetObjectItem(root, "id");
    cJSON* j_query = cJSON_GetObjectItem(root, "query");
    cJSON* j_sum   = cJSON_GetObjectItem(root, "summary");
    cJSON* j_audio = cJSON_GetObjectItem(root, "audioUrl");
    cJSON* j_tts   = cJSON_GetObjectItem(root, "ttsProvider");

    if (cJSON_IsString(j_id)) out.id = j_id->valuestring;
    if (cJSON_IsString(j_query)) out.query = j_query->valuestring;
    if (cJSON_IsString(j_sum)) out.summary = j_sum->valuestring;
    if (cJSON_IsString(j_audio)) out.audio_url = resolveUrl(j_audio->valuestring);
    std::string tts_prov = cJSON_IsString(j_tts) ? j_tts->valuestring : "unknown";

    cJSON_Delete(root);
    if (out.audio_url.empty()) {
        out.error    = "Missing audioUrl in response";
        out.err_code = ResearchErrCode::TtsFailed;
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "[RESEARCH] id=%s tts=%s query=\"%s\" audio=%s",
             out.id.c_str(), tts_prov.c_str(), out.query.c_str(), out.audio_url.c_str());
    out.err_code = ResearchErrCode::None;
    out.ok       = true;
    return ESP_OK;
}

esp_err_t ResearchClient::postAudioWav(const uint8_t* wav_data, size_t wav_len, ResearchResult& out) {
    out = {};
    if (!wav_data || wav_len < 100) {
        out.error    = "Audio buffer too short";
        out.err_code = ResearchErrCode::AudioTooShort;
        return ESP_ERR_INVALID_ARG;
    }

    std::string url = resolveUrl("/api/research");
    ESP_LOGI(TAG, "POST %s (audio/wav, %u bytes)...", url.c_str(), static_cast<unsigned>(wav_len));

    HttpBuf resp;
    esp_http_client_config_t cfg = {};
    cfg.url                      = url.c_str();
    cfg.method                   = HTTP_METHOD_POST;
    cfg.timeout_ms               = 45000;
    cfg.buffer_size              = 4096;
    cfg.buffer_size_tx           = 4096;
    cfg.crt_bundle_attach        = esp_crt_bundle_attach;
    cfg.event_handler            = httpCollectHandler;
    cfg.user_data                = &resp;

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) {
        out.error    = "HTTP client init OOM";
        out.err_code = ResearchErrCode::InternalError;
        return ESP_ERR_NO_MEM;
    }

    esp_http_client_set_header(client, "Content-Type", "audio/wav");
    attachApiKeyIfSameOrigin(client, url);
    esp_http_client_set_post_field(client, reinterpret_cast<const char*>(wav_data), static_cast<int>(wav_len));

    esp_err_t err = esp_http_client_perform(client);
    int status    = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);

    std::string body;
    if (resp.data && resp.len > 0) {
        body.assign(reinterpret_cast<const char*>(resp.data), resp.len);
    }
    if (resp.data) free(resp.data);

    if (err != ESP_OK) {
        classifyHttpError(err, status, body, out);
        ESP_LOGE(TAG, "%s", out.error.c_str());
        return err;
    }

    ESP_LOGI(TAG, "POST /api/research HTTP %d (%u bytes)", status, static_cast<unsigned>(body.size()));
    if (status < 200 || status >= 300) {
        classifyHttpError(ESP_OK, status, body, out);
        ESP_LOGE(TAG, "%s", out.error.c_str());
        return ESP_FAIL;
    }

    esp_err_t perr = parseResearchJson(body, out);
    if (perr == ESP_OK) {
        ESP_LOGI(TAG, "Research OK id=%s query='%s' audioUrl=%s", out.id.c_str(), out.query.c_str(),
                 out.audio_url.c_str());
    }
    return perr;
}

esp_err_t ResearchClient::postTextQuery(const std::string& query, ResearchResult& out) {
    out = {};
    cJSON* req = cJSON_CreateObject();
    cJSON_AddStringToObject(req, "query", query.c_str());
    char* payload = cJSON_PrintUnformatted(req);
    cJSON_Delete(req);
    if (!payload) {
        out.error    = "JSON payload OOM";
        out.err_code = ResearchErrCode::InternalError;
        return ESP_ERR_NO_MEM;
    }

    std::string url = resolveUrl("/api/research");
    ESP_LOGI(TAG, "POST %s (text query='%s')...", url.c_str(), query.c_str());

    HttpBuf resp;
    esp_http_client_config_t cfg = {};
    cfg.url                      = url.c_str();
    cfg.method                   = HTTP_METHOD_POST;
    cfg.timeout_ms               = 45000;
    cfg.buffer_size              = 4096;
    cfg.crt_bundle_attach        = esp_crt_bundle_attach;
    cfg.event_handler            = httpCollectHandler;
    cfg.user_data                = &resp;

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) {
        cJSON_free(payload);
        out.error    = "HTTP client init OOM";
        out.err_code = ResearchErrCode::InternalError;
        return ESP_ERR_NO_MEM;
    }
    esp_http_client_set_header(client, "Content-Type", "application/json");
    attachApiKeyIfSameOrigin(client, url);
    esp_http_client_set_post_field(client, payload, static_cast<int>(std::strlen(payload)));

    esp_err_t err = esp_http_client_perform(client);
    int status    = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    cJSON_free(payload);

    std::string body;
    if (resp.data && resp.len > 0) {
        body.assign(reinterpret_cast<const char*>(resp.data), resp.len);
    }
    if (resp.data) free(resp.data);

    if (err != ESP_OK || status < 200 || status >= 300) {
        classifyHttpError(err, status, body, out);
        ESP_LOGE(TAG, "Text research failed: %s", out.error.c_str());
        return err != ESP_OK ? err : ESP_FAIL;
    }
    return parseResearchJson(body, out);
}

esp_err_t ResearchClient::downloadAndPlayMp3(const std::string& url, const std::atomic<bool>& abort_flag,
                                             bool use_bt_audio) {
    int64_t t_start_ms = esp_timer_get_time() / 1000;
    ESP_LOGI(TAG, "Streaming MP3 (%s): %s", use_bt_audio ? "car-BT" : "local-spk", url.c_str());

    Mp3StreamCtx ctx;
    ctx.url       = url;
    ctx.cap       = kStreamRingBytes;
    ctx.abort     = &abort_flag;
    ctx.ring      = static_cast<uint8_t*>(heap_caps_malloc(ctx.cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    ctx.mu        = xSemaphoreCreateMutex();
    ctx.prod_done = xSemaphoreCreateBinary();
    if (!ctx.ring || !ctx.mu || !ctx.prod_done) {
        if (ctx.ring) heap_caps_free(ctx.ring);
        if (ctx.mu) vSemaphoreDelete(ctx.mu);
        if (ctx.prod_done) vSemaphoreDelete(ctx.prod_done);
        return ESP_ERR_NO_MEM;
    }

    BaseType_t created = xTaskCreatePinnedToCore(mp3DownloadProducerTask, "mp3_dl", 8192, &ctx, 4, nullptr, 1);
    if (created != pdPASS) {
        ESP_LOGE(TAG, "Failed to spawn mp3_dl task");
        heap_caps_free(ctx.ring);
        vSemaphoreDelete(ctx.mu);
        vSemaphoreDelete(ctx.prod_done);
        return ESP_ERR_NO_MEM;
    }

    auto cleanupProducer = [&]() {
        ctx.stop_prod.store(true);
        xSemaphoreTake(ctx.prod_done, portMAX_DELAY);
        vSemaphoreDelete(ctx.prod_done);
        vSemaphoreDelete(ctx.mu);
        heap_caps_free(ctx.ring);
    };

    // Wait for initial pre-buffer (or small-file EOF) so playback starts fast without jitter
    while (!abort_flag.load() && !ctx.done.load() && ctx.available() < kPrebufferBytes) {
        vTaskDelay(pdMS_TO_TICKS(20));
    }

    if (abort_flag.load()) {
        ESP_LOGI(TAG, "MP3 playback interrupted during pre-buffer (%u B received)",
                 static_cast<unsigned>(ctx.total_bytes.load()));
        cleanupProducer();
        return ESP_OK;
    }

    if (ctx.done.load() && ctx.total_bytes.load() < 64) {
        ESP_LOGE(TAG, "MP3 stream failed: status=%d bytes=%u", ctx.http_status,
                 static_cast<unsigned>(ctx.total_bytes.load()));
        cleanupProducer();
        return ESP_FAIL;
    }

    ensureSimpleDecRegistered();

    esp_audio_simple_dec_cfg_t dec_cfg = {};
    dec_cfg.dec_type                   = ESP_AUDIO_SIMPLE_DEC_TYPE_MP3;
    esp_audio_simple_dec_handle_t dec  = nullptr;
    if (esp_audio_simple_dec_open(&dec_cfg, &dec) != ESP_AUDIO_ERR_OK || !dec) {
        ESP_LOGE(TAG, "esp_audio_simple_dec_open(MP3) failed");
        cleanupProducer();
        return ESP_FAIL;
    }

    constexpr size_t kDecInBytes  = 4096;
    constexpr size_t kOutBufBytes = 8192;
    auto* dec_in  = static_cast<uint8_t*>(heap_caps_malloc(kDecInBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    auto* pcm_out = static_cast<uint8_t*>(heap_caps_malloc(kOutBufBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!dec_in || !pcm_out) {
        if (dec_in) heap_caps_free(dec_in);
        if (pcm_out) heap_caps_free(pcm_out);
        esp_audio_simple_dec_close(dec);
        cleanupProducer();
        return ESP_ERR_NO_MEM;
    }

    bool full_duplex_mode = !use_bt_audio && AudioHal::instance().isFullDuplex();
    bool speaker_started  = full_duplex_mode;
    bool bt_started       = false;
    int cur_rate          = (!use_bt_audio && AudioHal::instance().currentSampleRate() > 0)
                                ? AudioHal::instance().currentSampleRate()
                                : 24000;
    int cur_ch            = 1;
    bool info_parsed      = false;
    int rebuffers         = 0;
    size_t dec_fill       = 0;

    while (!abort_flag.load()) {
        // Top up staging buffer from PSRAM ring buffer
        if (dec_fill < kDecInBytes) {
            dec_fill += ctx.pop(dec_in + dec_fill, kDecInBytes - dec_fill);
        }

        // Mid-stream re-buffer if network falls temporarily behind playback rate
        if (dec_fill < 512 && !ctx.done.load()) {
            ++rebuffers;
            AvatarUi::instance().setAudioLevel(0.0f);
            ESP_LOGW(TAG, "MP3 stream re-buffering (#%d)...", rebuffers);
            while (!abort_flag.load() && !ctx.done.load() && ctx.available() < kRebufferBytes) {
                vTaskDelay(pdMS_TO_TICKS(20));
            }
            if (abort_flag.load()) break;
            if (dec_fill < kDecInBytes) {
                dec_fill += ctx.pop(dec_in + dec_fill, kDecInBytes - dec_fill);
            }
        }

        if (dec_fill == 0) {
            if (ctx.done.load()) break;
            vTaskDelay(pdMS_TO_TICKS(15));
            continue;
        }

        bool eos = (ctx.done.load() && ctx.available() == 0);
        esp_audio_simple_dec_raw_t raw = {};
        raw.buffer                     = dec_in;
        raw.len                        = static_cast<uint32_t>(dec_fill);
        raw.eos                        = eos;

        esp_audio_simple_dec_out_t out_frame = {};
        out_frame.buffer                     = pcm_out;
        out_frame.len                        = kOutBufBytes;

        esp_audio_err_t ret = esp_audio_simple_dec_process(dec, &raw, &out_frame);

        if (raw.consumed > 0) {
            size_t consumed = std::min<size_t>(raw.consumed, dec_fill);
            size_t rem      = dec_fill - consumed;
            if (rem > 0) std::memmove(dec_in, dec_in + consumed, rem);
            dec_fill = rem;
        }

        if (out_frame.decoded_size > 0) {
            if (!info_parsed) {
                esp_audio_simple_dec_info_t info = {};
                if (esp_audio_simple_dec_get_info(dec, &info) == ESP_AUDIO_ERR_OK && info.sample_rate > 0) {
                    cur_rate = static_cast<int>(info.sample_rate);
                    cur_ch   = std::max<int>(1, static_cast<int>(info.channel));
                }
                int64_t ttfa_ms = (esp_timer_get_time() / 1000) - t_start_ms;
                ESP_LOGI(TAG, "Streaming MP3 started: TTFA=%lld ms (prebuf=%u B), format=%d Hz %d ch (out=%s)",
                         static_cast<long long>(ttfa_ms), static_cast<unsigned>(ctx.total_bytes.load()),
                         cur_rate, cur_ch,
                         use_bt_audio ? "car-BT" : (full_duplex_mode ? "local-duplex" : "local"));
                if (use_bt_audio) {
                    BtAudioBridge::instance().beginStream(cur_rate);
                    bt_started = true;
                } else if (!speaker_started) {
                    if (AudioHal::instance().startSpeaker(cur_rate, cur_ch) != ESP_OK) {
                        break;
                    }
                    speaker_started = true;
                }
                info_parsed = true;
            }

            size_t sample_cnt = out_frame.decoded_size / sizeof(int16_t);
            float lv          = 0.0f;
            if (use_bt_audio) {
                BtAudioBridge::instance().pushPcm(reinterpret_cast<const int16_t*>(pcm_out), sample_cnt, cur_ch,
                                                  cur_rate, abort_flag);
                lv = BtAudioBridge::instance().outputLevel();
            } else {
                // Bit-exact native 24kHz playback directly to AW88298 (zero resampling distortion!)
                AudioHal::instance().writeSpeakerPcm(reinterpret_cast<const int16_t*>(pcm_out), sample_cnt, cur_ch);
                lv = AudioHal::instance().outputLevel();
            }
            AvatarUi::instance().setAudioLevel(lv);
            GimbalCtrl::instance().speakNod(lv);
        }

        if (ret == ESP_AUDIO_ERR_BUFF_NOT_ENOUGH) {
            if (eos) break;
            if (ctx.available() == 0) vTaskDelay(pdMS_TO_TICKS(15));
            continue;
        }

        if (ret != ESP_AUDIO_ERR_OK) {
            // Skip invalid/corrupt byte gracefully
            if (raw.consumed == 0 && dec_fill > 0) {
                if (dec_fill > 1) std::memmove(dec_in, dec_in + 1, dec_fill - 1);
                dec_fill--;
            }
            continue;
        }

        if (raw.consumed == 0 && out_frame.decoded_size == 0) {
            if (eos) break;
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }

    // Mute & stop audio output cleanly
    if (bt_started) {
        BtAudioBridge::instance().endStream(abort_flag.load(), abort_flag);
    } else if (!use_bt_audio && !full_duplex_mode) {
        AudioHal::instance().stopSpeaker();
    }
    AvatarUi::instance().setAudioLevel(0.0f);
    esp_audio_simple_dec_close(dec);
    heap_caps_free(pcm_out);
    heap_caps_free(dec_in);

    size_t final_bytes = ctx.total_bytes.load();
    bool download_ok   = ctx.ok.load();
    int64_t expected   = ctx.content_len;
    cleanupProducer();
    final_bytes = std::max(final_bytes, ctx.total_bytes.load());

    int64_t elapsed_ms = (esp_timer_get_time() / 1000) - t_start_ms;
    if (!abort_flag.load() && !download_ok) {
        ESP_LOGW(TAG, "MP3 stream cut short mid-playback (out=%s, got=%u / %lld B, rebuffers=%d, elapsed=%lld ms)",
                 use_bt_audio ? "car-BT" : "local-spk", static_cast<unsigned>(final_bytes),
                 static_cast<long long>(expected), rebuffers, static_cast<long long>(elapsed_ms));
        return ESP_ERR_INVALID_RESPONSE;
    }

    ESP_LOGI(TAG, "MP3 playback %s (out=%s, streamed=%u B, rebuffers=%d, elapsed=%lld ms)",
             abort_flag.load() ? "interrupted by user" : "completed",
             use_bt_audio ? "car-BT" : "local-spk",
             static_cast<unsigned>(final_bytes), rebuffers, static_cast<long long>(elapsed_ms));
    return speaker_started || bt_started || abort_flag.load() ? ESP_OK : ESP_FAIL;
}

esp_err_t ResearchClient::playMp3Buffer(const uint8_t* mp3_data, size_t mp3_len,
                                        const std::atomic<bool>& abort_flag, bool use_bt_audio) {
    if (!mp3_data || mp3_len < 64) return ESP_ERR_INVALID_ARG;

    ensureSimpleDecRegistered();

    esp_audio_simple_dec_cfg_t dec_cfg = {};
    dec_cfg.dec_type                   = ESP_AUDIO_SIMPLE_DEC_TYPE_MP3;
    esp_audio_simple_dec_handle_t dec  = nullptr;
    if (esp_audio_simple_dec_open(&dec_cfg, &dec) != ESP_AUDIO_ERR_OK || !dec) {
        ESP_LOGE(TAG, "playMp3Buffer: esp_audio_simple_dec_open failed");
        return ESP_FAIL;
    }

    constexpr size_t kOutBufBytes = 8192;
    auto* pcm_out = static_cast<uint8_t*>(heap_caps_malloc(kOutBufBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!pcm_out) {
        esp_audio_simple_dec_close(dec);
        return ESP_ERR_NO_MEM;
    }

    bool speaker_started = false;
    bool bt_started      = false;
    int cur_rate         = 24000;
    int cur_ch           = 1;
    bool info_parsed     = false;
    size_t offset        = 0;

    while (!abort_flag.load() && offset < mp3_len) {
        size_t chunk = std::min<size_t>(4096, mp3_len - offset);
        bool eos     = (offset + chunk >= mp3_len);

        esp_audio_simple_dec_raw_t raw = {};
        raw.buffer                     = const_cast<uint8_t*>(mp3_data + offset);
        raw.len                        = static_cast<uint32_t>(chunk);
        raw.eos                        = eos;

        esp_audio_simple_dec_out_t out_frame = {};
        out_frame.buffer                     = pcm_out;
        out_frame.len                        = kOutBufBytes;

        esp_audio_err_t ret = esp_audio_simple_dec_process(dec, &raw, &out_frame);

        if (raw.consumed > 0) {
            offset += std::min<size_t>(raw.consumed, chunk);
        } else if (ret != ESP_AUDIO_ERR_OK) {
            offset += 1;
        } else if (out_frame.decoded_size == 0) {
            if (eos) break;
            offset += chunk;
        }

        if (out_frame.decoded_size > 0) {
            if (!info_parsed) {
                esp_audio_simple_dec_info_t info = {};
                if (esp_audio_simple_dec_get_info(dec, &info) == ESP_AUDIO_ERR_OK && info.sample_rate > 0) {
                    cur_rate = static_cast<int>(info.sample_rate);
                    cur_ch   = std::max<int>(1, static_cast<int>(info.channel));
                }
                if (use_bt_audio) {
                    BtAudioBridge::instance().beginStream(cur_rate);
                    bt_started = true;
                } else {
                    if (AudioHal::instance().startSpeaker(cur_rate, cur_ch) != ESP_OK) {
                        break;
                    }
                    speaker_started = true;
                }
                info_parsed = true;
            }

            size_t sample_cnt = out_frame.decoded_size / sizeof(int16_t);
            float lv          = 0.0f;
            if (use_bt_audio) {
                BtAudioBridge::instance().pushPcm(reinterpret_cast<const int16_t*>(pcm_out), sample_cnt, cur_ch,
                                                  cur_rate, abort_flag);
                lv = BtAudioBridge::instance().outputLevel();
            } else {
                AudioHal::instance().writeSpeakerPcm(reinterpret_cast<const int16_t*>(pcm_out), sample_cnt, cur_ch);
                lv = AudioHal::instance().outputLevel();
            }
            AvatarUi::instance().setAudioLevel(lv);
            GimbalCtrl::instance().speakNod(lv);
        }
    }

    if (bt_started) {
        BtAudioBridge::instance().endStream(abort_flag.load(), abort_flag);
    } else if (speaker_started) {
        AudioHal::instance().stopSpeaker();
    }
    AvatarUi::instance().setAudioLevel(0.0f);
    esp_audio_simple_dec_close(dec);
    heap_caps_free(pcm_out);

    return (speaker_started || bt_started || abort_flag.load()) ? ESP_OK : ESP_FAIL;
}
