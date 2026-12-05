#include "avatar_ui.h"
#include "board_hal.h"
#include "config_loader.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char* TAG = "AvatarUi";

namespace {

constexpr int W       = k151_pins::kLcdW;  // 320
constexpr int H       = k151_pins::kLcdH;  // 240
constexpr int kStripH = 20;                // 12 strips x 20px, ping-pong double-buffered (2x12.8KB DMA)
constexpr float kPi   = 3.14159265f;

// Precomputed 256-entry grayscale -> RGB565 big-endian LUT (slight warm-white OLED tint)
uint16_t s_gray_lut[256];

void initGrayLut() {
    static bool done = false;
    if (done) return;
    for (int i = 0; i < 256; ++i) {
        uint8_t r = static_cast<uint8_t>(i);
        uint8_t g = static_cast<uint8_t>(i);
        uint8_t b = static_cast<uint8_t>(i);
        uint16_t c = static_cast<uint16_t>(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
        s_gray_lut[i] = static_cast<uint16_t>((c >> 8) | (c << 8));
    }
    done = true;
}

inline uint8_t sdfToAlpha(float d, uint8_t brightness) {
    // 1.5px anti-aliased edge transition
    if (d <= -0.75f) return brightness;
    if (d >= 0.75f) return 0;
    float cov = (0.75f - d) / 1.5f;
    return static_cast<uint8_t>(cov * static_cast<float>(brightness));
}

}  // namespace

AvatarUi& AvatarUi::instance() {
    static AvatarUi inst;
    return inst;
}

esp_err_t AvatarUi::init() {
    initGrayLut();
    luma_fb_    = static_cast<uint8_t*>(heap_caps_malloc(W * H, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    dma_buf_[0] =
        static_cast<uint16_t*>(heap_caps_malloc(W * kStripH * sizeof(uint16_t), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
    dma_buf_[1] =
        static_cast<uint16_t*>(heap_caps_malloc(W * kStripH * sizeof(uint16_t), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
    if (!luma_fb_ || !dma_buf_[0] || !dma_buf_[1]) {
        ESP_LOGE(TAG, "Failed to allocate luma framebuffer / ping-pong DMA strips");
        return ESP_ERR_NO_MEM;
    }

    clearBlack();
    flushToLcd();
    xTaskCreatePinnedToCore(taskEntry, "avatar_ui", 4096, this, 3, nullptr, 1);
    ESP_LOGI(TAG, "NOMI-style monochrome Avatar UI started (320x240 @ ~30fps)");
    return ESP_OK;
}

void AvatarUi::setExpression(AvatarExpression expr) {
    if (expr != expr_) {
        expr_          = expr;
        expr_enter_ms_ = static_cast<uint32_t>(esp_timer_get_time() / 1000);
    }
}

void AvatarUi::setBadge(const char* text) {
    (void)text;  // Intentionally clean face (no debug text) in NOMI monochrome aesthetic
}

void AvatarUi::setWifiConnected(bool connected) {
    wifi_connected_ = connected;
}

void AvatarUi::setAudioLevel(float level_0_1) {
    audio_level_ = std::clamp(level_0_1, 0.0f, 1.0f);
}

void AvatarUi::pulseBeat() {
    last_beat_ms_ = static_cast<uint32_t>(esp_timer_get_time() / 1000);
}

void AvatarUi::setCombatTelemetry(float rpm_norm_0_1, float throttle_0_1, bool spark_evt) {
    combat_rpm_norm_ = std::clamp(rpm_norm_0_1, 0.0f, 1.0f);
    combat_throttle_ = std::clamp(throttle_0_1, 0.0f, 1.0f);
    if (spark_evt) {
        combat_spark_ms_ = static_cast<uint32_t>(esp_timer_get_time() / 1000);
    }
}

void AvatarUi::clearBlack() {
    std::memset(luma_fb_, 0, W * H);
}

inline void AvatarUi::blendWhite(int x, int y, uint8_t alpha) {
    if (alpha == 0 || x < 0 || x >= W || y < 0 || y >= H) return;
    uint8_t& dst = luma_fb_[y * W + x];
    if (alpha > dst) dst = alpha;
}

void AvatarUi::drawAaCircle(float cx, float cy, float r, uint8_t brightness) {
    if (r <= 0.1f || brightness == 0) return;
    int x0 = std::max(0, static_cast<int>(std::floor(cx - r - 1.5f)));
    int x1 = std::min(W - 1, static_cast<int>(std::ceil(cx + r + 1.5f)));
    int y0 = std::max(0, static_cast<int>(std::floor(cy - r - 1.5f)));
    int y1 = std::min(H - 1, static_cast<int>(std::ceil(cy + r + 1.5f)));

    for (int y = y0; y <= y1; ++y) {
        float dy = static_cast<float>(y) - cy;
        for (int x = x0; x <= x1; ++x) {
            float dx = static_cast<float>(x) - cx;
            float d  = std::sqrt(dx * dx + dy * dy) - r;
            uint8_t a = sdfToAlpha(d, brightness);
            if (a) blendWhite(x, y, a);
        }
    }
}

void AvatarUi::drawAaRing(float cx, float cy, float r, float thickness, uint8_t brightness) {
    if (r <= 0.5f || brightness == 0) return;
    float half_t = thickness * 0.5f;
    float bound  = r + half_t + 1.5f;
    int x0       = std::max(0, static_cast<int>(std::floor(cx - bound)));
    int x1       = std::min(W - 1, static_cast<int>(std::ceil(cx + bound)));
    int y0       = std::max(0, static_cast<int>(std::floor(cy - bound)));
    int y1       = std::min(H - 1, static_cast<int>(std::ceil(cy + bound)));

    for (int y = y0; y <= y1; ++y) {
        float dy = static_cast<float>(y) - cy;
        for (int x = x0; x <= x1; ++x) {
            float dx  = static_cast<float>(x) - cx;
            float d   = std::fabs(std::sqrt(dx * dx + dy * dy) - r) - half_t;
            uint8_t a = sdfToAlpha(d, brightness);
            if (a) blendWhite(x, y, a);
        }
    }
}

void AvatarUi::drawAaRoundedBox(float cx, float cy, float hw, float hh, float radius, uint8_t brightness) {
    if (hw <= 0.5f || hh <= 0.5f || brightness == 0) return;
    float r  = std::min(radius, std::min(hw, hh));
    float bx = hw - r;
    float by = hh - r;

    int x0 = std::max(0, static_cast<int>(std::floor(cx - hw - 1.5f)));
    int x1 = std::min(W - 1, static_cast<int>(std::ceil(cx + hw + 1.5f)));
    int y0 = std::max(0, static_cast<int>(std::floor(cy - hh - 1.5f)));
    int y1 = std::min(H - 1, static_cast<int>(std::ceil(cy + hh + 1.5f)));

    for (int y = y0; y <= y1; ++y) {
        float qy = std::fabs(static_cast<float>(y) - cy) - by;
        for (int x = x0; x <= x1; ++x) {
            float qx = std::fabs(static_cast<float>(x) - cx) - bx;
            float ox = std::max(qx, 0.0f);
            float oy = std::max(qy, 0.0f);
            float d  = std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.0f) - r;
            uint8_t a = sdfToAlpha(d, brightness);
            if (a) blendWhite(x, y, a);
        }
    }
}

void AvatarUi::drawAaCapsule(float x0, float y0, float x1, float y1, float half_w, uint8_t brightness) {
    if (brightness == 0) return;
    float minx = std::min(x0, x1) - half_w - 1.5f;
    float maxx = std::max(x0, x1) + half_w + 1.5f;
    float miny = std::min(y0, y1) - half_w - 1.5f;
    float maxy = std::max(y0, y1) + half_w + 1.5f;

    int ix0 = std::max(0, static_cast<int>(std::floor(minx)));
    int ix1 = std::min(W - 1, static_cast<int>(std::ceil(maxx)));
    int iy0 = std::max(0, static_cast<int>(std::floor(miny)));
    int iy1 = std::min(H - 1, static_cast<int>(std::ceil(maxy)));

    float pax = x1 - x0;
    float pay = y1 - y0;
    float len2 = pax * pax + pay * pay;

    for (int y = iy0; y <= iy1; ++y) {
        for (int x = ix0; x <= ix1; ++x) {
            float px = static_cast<float>(x) - x0;
            float py = static_cast<float>(y) - y0;
            float h  = len2 > 0.0001f ? std::clamp((px * pax + py * pay) / len2, 0.0f, 1.0f) : 0.0f;
            float dx = px - pax * h;
            float dy = py - pay * h;
            float d  = std::sqrt(dx * dx + dy * dy) - half_w;
            uint8_t a = sdfToAlpha(d, brightness);
            if (a) blendWhite(x, y, a);
        }
    }
}

void AvatarUi::drawAaHappyArc(float cx, float cy, float rx, float ry, float half_w, uint8_t brightness) {
    // Smooth thick NOMI crescent smile-eye (^), rendered as joined anti-aliased capsules
    constexpr int kSegs = 14;
    float prev_x = 0.0f, prev_y = 0.0f;
    for (int i = 0; i <= kSegs; ++i) {
        float deg = 18.0f + (144.0f * static_cast<float>(i) / static_cast<float>(kSegs));
        float rad = deg * kPi / 180.0f;
        float px  = cx - std::cos(rad) * rx;
        float py  = cy - std::sin(rad) * ry;
        if (i > 0) {
            drawAaCapsule(prev_x, prev_y, px, py, half_w, brightness);
        }
        prev_x = px;
        prev_y = py;
    }
}

void AvatarUi::drawAaStar4(float cx, float cy, float r, uint8_t brightness) {
    // Crisp 4-point concave diamond sparkle (NOMI sunroof / starry style)
    if (r < 2.0f || brightness == 0) return;
    int x0 = std::max(0, static_cast<int>(std::floor(cx - r - 1.5f)));
    int x1 = std::min(W - 1, static_cast<int>(std::ceil(cx + r + 1.5f)));
    int y0 = std::max(0, static_cast<int>(std::floor(cy - r - 1.5f)));
    int y1 = std::min(H - 1, static_cast<int>(std::ceil(cy + r + 1.5f)));

    for (int y = y0; y <= y1; ++y) {
        float ay = std::fabs(static_cast<float>(y) - cy) / r;
        for (int x = x0; x <= x1; ++x) {
            float ax = std::fabs(static_cast<float>(x) - cx) / r;
            // Superellipse p=0.55 creates a sleek 4-point star
            float v = std::pow(ax, 0.55f) + std::pow(ay, 0.55f);
            float d = (v - 1.0f) * r * 0.65f;
            uint8_t a = sdfToAlpha(d, brightness);
            if (a) blendWhite(x, y, a);
        }
    }
}

void AvatarUi::drawAaWindRibbon(float x_head, float y_base, float len, float phase, uint8_t brightness) {
    constexpr int kSteps = 10;
    float prev_x = x_head;
    float prev_y = y_base + std::sin(phase) * 4.0f;
    for (int i = 1; i <= kSteps; ++i) {
        float u   = static_cast<float>(i) / static_cast<float>(kSteps);
        float nx  = x_head + u * len;
        float ny  = y_base + std::sin(phase + u * 3.6f) * 4.5f;
        uint8_t b = static_cast<uint8_t>(static_cast<float>(brightness) * (1.0f - u * 0.78f));
        float hw  = 2.1f * (1.0f - u * 0.45f);
        drawAaCapsule(prev_x, prev_y, nx, ny, hw, b);
        prev_x = nx;
        prev_y = ny;
    }
}

void AvatarUi::drawAaMusicNote(float cx, float cy, float scale, uint8_t brightness) {
    float r = 6.2f * scale;
    drawAaCircle(cx, cy, r, brightness);
    float sx = cx + r * 0.75f;
    float sy = cy - 22.0f * scale;
    drawAaCapsule(sx, cy - 1.0f, sx, sy, 1.9f * scale, brightness);
    drawAaCapsule(sx, sy, sx + 10.5f * scale, sy + 4.5f * scale, 2.2f * scale, brightness);
}

void AvatarUi::drawAaWaveLine(float cx, float cy, float half_span, float amp, float freq, float phase,
                              float half_w, uint8_t brightness) {
    // Sleek NOMI-style tapered single-line flowing wave at bottom edge (never looks like a mouth/teeth)
    constexpr int kSegs = 28;
    float prev_x = 0.0f, prev_y = 0.0f;
    for (int i = 0; i <= kSegs; ++i) {
        float u   = static_cast<float>(i) / static_cast<float>(kSegs);  // 0..1
        float env = std::sin(u * kPi);                                  // Smooth bell envelope (0 at both ends)
        float env2 = env * env;
        float px  = (cx - half_span) + u * (half_span * 2.0f);
        float py  = cy + std::sin(u * freq * 2.0f * kPi + phase) * amp * env2;
        if (i > 0) {
            float mid_env = std::sin((u - 0.5f / kSegs) * kPi);
            uint8_t br    = static_cast<uint8_t>(static_cast<float>(brightness) * (0.20f + 0.80f * mid_env));
            drawAaCapsule(prev_x, prev_y, px, py, half_w, br);
        }
        prev_x = px;
        prev_y = py;
    }
}

void AvatarUi::eraseHalfPlane(float x0, float y0, float x1, float y1) {
    // Carve an anti-aliased slanted black brow line over white eyes (erases pixels on the left/upper side of p0->p1)
    float dx  = x1 - x0;
    float dy  = y1 - y0;
    float len = std::sqrt(dx * dx + dy * dy);
    if (len < 0.001f) return;
    // Outward normal pointing toward the erased (upper) region
    float nx = dy / len;
    float ny = -dx / len;

    int ix0 = std::max(0, static_cast<int>(std::floor(std::min(x0, x1) - 30.0f)));
    int ix1 = std::min(W - 1, static_cast<int>(std::ceil(std::max(x0, x1) + 30.0f)));
    int iy0 = std::max(0, static_cast<int>(std::floor(std::min(y0, y1) - 48.0f)));
    int iy1 = std::min(H - 1, static_cast<int>(std::ceil(std::max(y0, y1) + 12.0f)));

    for (int y = iy0; y <= iy1; ++y) {
        for (int x = ix0; x <= ix1; ++x) {
            uint8_t& dst = luma_fb_[y * W + x];
            if (dst == 0) continue;
            float dist = (static_cast<float>(x) - x0) * nx + (static_cast<float>(y) - y0) * ny;
            if (dist >= 0.75f) {
                dst = 0;
            } else if (dist > -0.75f) {
                float keep = (0.75f - dist) / 1.5f;
                dst        = static_cast<uint8_t>(static_cast<float>(dst) * keep);
            }
        }
    }
}

void AvatarUi::drawAaLightningBolt(float x_top, float y_top, float scale, uint8_t brightness, float jitter) {
    // Sharp iconic zigzag lightning bolt slashing diagonally down across the face
    const float pts[6][2] = {
        {x_top + 26.0f * scale, y_top},
        {x_top - 10.0f * scale + jitter, y_top + 68.0f * scale},
        {x_top + 18.0f * scale - jitter, y_top + 74.0f * scale},
        {x_top - 22.0f * scale + jitter * 0.7f, y_top + 150.0f * scale},
        {x_top + 6.0f * scale, y_top + 154.0f * scale},
        {x_top - 28.0f * scale, y_top + 226.0f * scale},
    };
    const float widths[5] = {6.8f, 5.4f, 6.0f, 4.4f, 3.2f};
    for (int i = 0; i < 5; ++i) {
        // Outer glow halo
        drawAaCapsule(pts[i][0], pts[i][1], pts[i + 1][0], pts[i + 1][1], widths[i] * scale * 1.9f,
                      static_cast<uint8_t>(brightness / 4));
        // Razor bright core
        drawAaCapsule(pts[i][0], pts[i][1], pts[i + 1][0], pts[i + 1][1], widths[i] * scale, brightness);
    }
}

void AvatarUi::flushToLcd() {
    auto& hal   = BoardHal::instance();
    int buf_idx = 0;
    bool first  = true;
    for (int y = 0; y < H; y += kStripH) {
        int h              = std::min(kStripH, H - y);
        const uint8_t* src = &luma_fb_[y * W];
        uint16_t* dst      = dma_buf_[buf_idx];
        const int count    = W * h;
        for (int i = 0; i < count; ++i) {
            dst[i] = s_gray_lut[src[i]];
        }
        // Wait for the OTHER ping-pong buffer's SPI DMA transfer to finish before queuing this strip
        if (!first) {
            hal.waitDisplayDone();
        }
        hal.drawBitmap(0, y, W, y + h, dst);
        first   = false;
        buf_idx ^= 1;
    }
    hal.waitDisplayDone();
}

void AvatarUi::renderFrame(uint32_t tick_ms) {
    const AvatarExpression expr = expr_;
    const float t               = static_cast<float>(tick_ms) / 1000.0f;

    clearBlack();

    // Smooth audio envelope for Listening / Speaking
    smooth_audio_ += (audio_level_ - smooth_audio_) * 0.35f;

    // 1. Organic idle micro-gaze schedule
    if (expr == AvatarExpression::Idle && tick_ms >= next_gaze_ms_) {
        uint32_t rnd = esp_random();
        int pick     = rnd % 5;
        if (pick == 0) {
            idle_gaze_x_ = -14.0f;
            idle_gaze_y_ = -2.0f;
        } else if (pick == 1) {
            idle_gaze_x_ = 14.0f;
            idle_gaze_y_ = -2.0f;
        } else {
            idle_gaze_x_ = 0.0f;
            idle_gaze_y_ = 0.0f;
        }
        next_gaze_ms_ = tick_ms + 2400 + (rnd % 2800);
    }

    // 2. Organic single & double blink schedule
    float blink_scale = 1.0f;
    bool allow_blink  = (expr == AvatarExpression::Idle || expr == AvatarExpression::WakeXiaoGe ||
                         expr == AvatarExpression::WakeLixiang || expr == AvatarExpression::LookLeft ||
                         expr == AvatarExpression::LookRight || expr == AvatarExpression::Speaking);
    if (allow_blink) {
        if (blink_start_ms_ == 0 && tick_ms >= next_blink_ms_) {
            blink_start_ms_ = tick_ms;
            blink_double_   = ((esp_random() % 4) == 0);  // 25% chance of cute double-blink
        }
        if (blink_start_ms_ > 0) {
            uint32_t dt = tick_ms - blink_start_ms_;
            auto evalBlink = [](uint32_t local_ms) -> float {
                if (local_ms < 75) return 1.0f - static_cast<float>(local_ms) / 75.0f * 0.88f;
                if (local_ms < 165) return 0.12f + static_cast<float>(local_ms - 75) / 90.0f * 0.88f;
                return 1.0f;
            };
            if (dt < 165) {
                blink_scale = evalBlink(dt);
            } else if (blink_double_ && dt >= 220 && dt < 385) {
                blink_scale = evalBlink(dt - 220);
            } else if ((!blink_double_ && dt >= 165) || dt >= 385) {
                blink_start_ms_ = 0;
                next_blink_ms_  = tick_ms + 2800 + (esp_random() % 2600);
            }
        }
    } else {
        blink_start_ms_ = 0;
    }

    // 3. Target eye rig parameters per car scenario
    float tgt_gx    = 0.0f;
    float tgt_gy    = 0.0f;
    float tgt_lw    = 24.0f;
    float tgt_lh    = 31.0f;
    float tgt_rw    = 24.0f;
    float tgt_rh    = 31.0f;
    float tgt_happy = 0.0f;

    switch (expr) {
        case AvatarExpression::Idle:
            tgt_gx = idle_gaze_x_;
            tgt_gy = idle_gaze_y_ + std::sin(t * 1.4f) * 2.0f;
            break;

        case AvatarExpression::WakeXiaoGe: {
            // Scheme A + easter egg: instant bouncy wide attentive pop (+22%) -> warm round focused eyes
            uint32_t since_ms = tick_ms - expr_enter_ms_;
            float pop         = (since_ms < 240) ? std::sin(static_cast<float>(since_ms) / 240.0f * 3.14159f) : 0.0f;
            float breathe     = smooth_audio_ * 2.0f;
            tgt_gx            = 0.0f;
            tgt_gy            = -9.0f - pop * 4.0f;
            tgt_lw = tgt_rw   = 28.5f + pop * 3.0f + breathe * 0.45f;
            tgt_lh = tgt_rh   = 36.5f + pop * 3.0f + breathe;
            break;
        }

        case AvatarExpression::WakeLixiang: {
            // Scheme A clean: crisp OEM-style enlarged attentive focus (+20%)
            uint32_t since_ms = tick_ms - expr_enter_ms_;
            float pop         = (since_ms < 200) ? std::sin(static_cast<float>(since_ms) / 200.0f * 3.14159f) : 0.0f;
            float breathe     = smooth_audio_ * 1.8f;
            tgt_gx            = 0.0f;
            tgt_gy            = -10.0f - pop * 3.0f;
            tgt_lw = tgt_rw   = 28.0f + pop * 2.5f + breathe * 0.4f;
            tgt_lh = tgt_rh   = 36.0f + pop * 2.5f + breathe;
            break;
        }

        case AvatarExpression::Sunroof:
            tgt_gy = -22.0f;
            tgt_lw = tgt_rw = 27.0f;
            tgt_lh = tgt_rh = 36.0f;
            break;

        case AvatarExpression::LookLeft:
            // Looking toward driver side (+x on screen) with NOMI 2.5D perspective
            tgt_gx = 30.0f;
            tgt_gy = -2.0f;
            tgt_lw = 21.5f;
            tgt_lh = 28.0f;
            tgt_rw = 27.5f;
            tgt_rh = 35.0f;
            break;

        case AvatarExpression::LookRight:
            tgt_gx = -30.0f;
            tgt_gy = -2.0f;
            tgt_lw = 27.5f;
            tgt_lh = 35.0f;
            tgt_rw = 21.5f;
            tgt_rh = 28.0f;
            break;

        case AvatarExpression::CoolAc:
            tgt_gy    = 4.0f;
            tgt_happy = 1.0f;
            break;

        case AvatarExpression::Dance: {
            uint32_t dt_beat = tick_ms - last_beat_ms_;
            float pulse      = dt_beat < 240 ? (1.0f - static_cast<float>(dt_beat) / 240.0f) : 0.0f;
            tgt_gx           = std::sin(t * 4.8f) * 10.0f;
            tgt_gy           = -pulse * 12.0f + std::sin(t * 7.2f) * 3.0f;
            tgt_happy        = 1.0f;
            break;
        }

        case AvatarExpression::Listening: {
            // Brief 420ms cozy head-pet happy squint (^ ^), then open into attentive wide eyes
            uint32_t since_ms = tick_ms - expr_enter_ms_;
            if (since_ms < 420) {
                tgt_gy    = -4.0f;
                tgt_happy = 1.0f;
            } else {
                tgt_gy = -10.0f;
                float breathe = smooth_audio_ * 2.2f;
                tgt_lw = tgt_rw = 26.0f + breathe * 0.4f;
                tgt_lh = tgt_rh = 32.0f + breathe;
            }
            break;
        }

        case AvatarExpression::Thinking:
            tgt_gx = std::sin(t * 2.0f) * 20.0f;
            tgt_gy = -10.0f;
            tgt_lw = tgt_rw = 23.0f;
            tgt_lh = tgt_rh = 21.0f;
            break;

        case AvatarExpression::Speaking:
            tgt_gy = -6.0f;
            tgt_lw = tgt_rw = 25.0f;
            tgt_lh = tgt_rh = 29.0f;
            break;

        case AvatarExpression::Combat: {
            float rpm_n = combat_rpm_norm_;
            float thr   = combat_throttle_;
            // Intense focused glare: slightly narrowed wide eyes that vibrate subtly at high RPM
            float shake_x = (rpm_n > 0.35f) ? std::sin(t * 58.0f) * (1.2f + rpm_n * 2.4f) : 0.0f;
            float shake_y = (rpm_n > 0.35f) ? std::cos(t * 67.0f) * (0.8f + rpm_n * 1.6f) : 0.0f;
            tgt_gx        = shake_x;
            tgt_gy        = -4.0f + shake_y;
            tgt_lw = tgt_rw = 28.5f + thr * 3.5f;
            tgt_lh = tgt_rh = 25.0f - thr * 2.5f + rpm_n * 2.0f;
            break;
        }

        case AvatarExpression::Error:
            tgt_lw = tgt_rw = 22.0f;
            tgt_lh = tgt_rh = 22.0f;
            break;
    }

    // Smooth critically-damped interpolation
    constexpr float kLerp = 0.22f;
    cur_gx_ += (tgt_gx - cur_gx_) * kLerp;
    cur_gy_ += (tgt_gy - cur_gy_) * kLerp;
    cur_lw_ += (tgt_lw - cur_lw_) * kLerp;
    cur_lh_ += (tgt_lh - cur_lh_) * kLerp;
    cur_rw_ += (tgt_rw - cur_rw_) * kLerp;
    cur_rh_ += (tgt_rh - cur_rh_) * kLerp;
    cur_happy_ += (tgt_happy - cur_happy_) * 0.28f;

    const float base_y = 114.0f + cur_gy_;
    const float lx     = 102.0f + cur_gx_;
    const float rx     = 218.0f + cur_gx_;

    // 4. Render eyes
    if (expr == AvatarExpression::Error) {
        // Minimalist monochrome hollow rings + subtle center dot
        drawAaRing(lx, base_y, 21.0f, 5.5f, 235);
        drawAaRing(rx, base_y, 21.0f, 5.5f, 235);
        drawAaCircle(lx, base_y, 4.5f, 180);
        drawAaCircle(rx, base_y, 4.5f, 180);
    } else if (cur_happy_ > 0.5f) {
        uint32_t dt_beat = tick_ms - last_beat_ms_;
        float pulse      = (expr == AvatarExpression::Dance && dt_beat < 240)
                               ? (1.0f - static_cast<float>(dt_beat) / 240.0f)
                               : 0.0f;
        float arc_rx     = 28.0f + pulse * 4.5f;
        float arc_ry     = 19.0f - pulse * 2.5f;
        float half_w     = 6.2f + pulse * 1.0f;
        uint8_t br       = static_cast<uint8_t>(std::min(255.0f, cur_happy_ * 255.0f));
        drawAaHappyArc(lx, base_y + 12.0f, arc_rx, arc_ry, half_w, br);
        drawAaHappyArc(rx, base_y + 12.0f, arc_rx, arc_ry, half_w, br);
    } else {
        float lh = std::max(3.5f, cur_lh_ * blink_scale);
        float rh = std::max(3.5f, cur_rh_ * blink_scale);
        // Subtle horizontal widening on blink squash
        float lw = cur_lw_ + (1.0f - blink_scale) * 4.5f;
        float rw = cur_rw_ + (1.0f - blink_scale) * 4.5f;
        uint8_t br = static_cast<uint8_t>(std::min(255.0f, (1.0f - cur_happy_) * 255.0f));
        drawAaRoundedBox(lx, base_y, lw, lh, std::min(lw, lh), br);
        drawAaRoundedBox(rx, base_y, rw, rh, std::min(rw, rh), br);
    }

    // 5. Minimalist monochrome context accents (strictly pure white/gray, zero text)
    switch (expr) {
        case AvatarExpression::WakeXiaoGe: {
            // Easter egg: twin subtle twinkling corner sparkles (bright burst on wake -> soft breathing glow)
            uint32_t since_ms = tick_ms - expr_enter_ms_;
            float burst       = (since_ms < 900) ? (1.0f - static_cast<float>(since_ms) / 900.0f * 0.35f) : 0.65f;
            float tw1         = (0.65f + 0.35f * std::sin(t * 6.5f)) * burst;
            float tw2         = (0.65f + 0.35f * std::cos(t * 5.8f + 1.0f)) * burst;
            drawAaStar4(lx - 38.0f, base_y - 34.0f + std::sin(t * 3.2f) * 2.0f, 10.5f * tw1 + 3.0f,
                        static_cast<uint8_t>(250 * tw1));
            drawAaStar4(rx + 38.0f, base_y - 26.0f + std::cos(t * 3.5f) * 2.0f, 7.5f * tw2 + 2.2f,
                        static_cast<uint8_t>(225 * tw2));
            // Sleek pure-white live bottom voice wave
            float amp  = 1.8f + std::min(1.0f, smooth_audio_ * 2.2f) * 10.5f;
            uint8_t br = static_cast<uint8_t>(145 + std::min(1.0f, smooth_audio_ * 2.2f) * 105);
            drawAaWaveLine(160.0f, 214.0f, 76.0f, amp, 2.2f, -t * 7.2f, 1.5f, br);
            break;
        }

        case AvatarExpression::WakeLixiang: {
            // Clean crisp live bottom voice wave with subtle initial wake glow
            uint32_t since_ms = tick_ms - expr_enter_ms_;
            float intro_glow  = (since_ms < 450) ? (1.0f - static_cast<float>(since_ms) / 450.0f) : 0.0f;
            float amp         = 1.8f + intro_glow * 4.5f + std::min(1.0f, smooth_audio_ * 2.2f) * 10.5f;
            uint8_t br        = static_cast<uint8_t>(
                std::min(255.0f, 145.0f + intro_glow * 90.0f + std::min(1.0f, smooth_audio_ * 2.2f) * 105.0f));
            drawAaWaveLine(160.0f, 214.0f, 78.0f, amp, 2.4f, -t * 7.5f, 1.55f, br);
            break;
        }

        case AvatarExpression::Sunroof: {
            float p1 = 0.55f + 0.45f * std::sin(t * 5.0f);
            float p2 = 0.55f + 0.45f * std::cos(t * 4.2f);
            float p3 = 0.55f + 0.45f * std::sin(t * 6.0f + 1.8f);
            drawAaStar4(64.0f, 44.0f + std::sin(t * 3.0f) * 3.0f, 11.0f * p1 + 3.0f, static_cast<uint8_t>(240 * p1));
            drawAaStar4(160.0f, 34.0f + std::cos(t * 3.5f) * 3.0f, 14.0f * p2 + 4.0f, static_cast<uint8_t>(255 * p2));
            drawAaStar4(256.0f, 46.0f + std::sin(t * 3.2f + 1.2f) * 3.0f, 11.0f * p3 + 3.0f,
                        static_cast<uint8_t>(240 * p3));
            break;
        }

        case AvatarExpression::CoolAc: {
            float speed = static_cast<float>(tick_ms % 1400) / 1400.0f;
            for (int i = 0; i < 3; ++i) {
                float u  = std::fmod(speed + i * 0.34f, 1.0f);
                float xh = 330.0f - u * 410.0f;
                float yb = 44.0f + i * 74.0f;
                drawAaWindRibbon(xh, yb, 72.0f, t * 8.0f + i * 2.1f, 210);
            }
            break;
        }

        case AvatarExpression::Dance: {
            uint32_t dt_beat = tick_ms - last_beat_ms_;
            float pulse      = dt_beat < 260 ? (1.0f - static_cast<float>(dt_beat) / 260.0f) : 0.0f;
            float note_sc    = 1.0f + pulse * 0.35f;
            float ny1        = 74.0f + std::sin(t * 6.2f) * 15.0f - pulse * 8.0f;
            float ny2        = 74.0f + std::cos(t * 6.2f) * 15.0f - pulse * 8.0f;
            drawAaMusicNote(34.0f, ny1, note_sc, 245);
            drawAaMusicNote(278.0f, ny2, note_sc, 245);
            break;
        }

        case AvatarExpression::Listening: {
            // Sleek bottom-edge single-line flowing white wave (clean mouthless NOMI listening feel)
            float amp  = 2.2f + std::min(1.0f, smooth_audio_ * 2.2f) * 11.5f;
            uint8_t br = static_cast<uint8_t>(145 + std::min(1.0f, smooth_audio_ * 2.2f) * 105);
            drawAaWaveLine(160.0f, 214.0f, 78.0f, amp, 2.2f, -t * 7.5f, 1.55f, br);
            break;
        }

        case AvatarExpression::Thinking: {
            // 3 delicate small white breathing dots well separated near the bottom edge
            for (int i = 0; i < 3; ++i) {
                float wave = 0.5f + 0.5f * std::sin(t * 4.5f - i * 1.15f);
                float r    = 2.6f + wave * 2.6f;
                uint8_t br = static_cast<uint8_t>(90 + wave * 155);
                drawAaCircle(138.0f + i * 22.0f, 212.0f, r, br);
            }
            break;
        }

        case AvatarExpression::Speaking: {
            // Smooth bottom-edge flowing voice wave synced to Doubao 3.0 output level
            float amp  = 1.8f + smooth_audio_ * 12.5f;
            uint8_t br = static_cast<uint8_t>(155 + smooth_audio_ * 100);
            drawAaWaveLine(160.0f, 214.0f, 84.0f, amp, 2.8f, -t * 9.5f, 1.65f, br);
            break;
        }

        case AvatarExpression::Combat: {
            uint32_t since_ms = tick_ms - expr_enter_ms_;
            float rpm_n       = combat_rpm_norm_;
            float thr         = combat_throttle_;

            // 1. Furrow the brows: razor-sharp V-angled cut across inner upper eyes + sleek brow blades
            float furrow_depth = (since_ms < 220) ? 0.0f : std::min(1.0f, static_cast<float>(since_ms - 220) / 180.0f);
            if (furrow_depth > 0.05f) {
                float drop = (10.0f + thr * 6.0f) * furrow_depth;
                // Left eye inner brow slant (down toward nose center)
                eraseHalfPlane(lx - 36.0f, base_y - 32.0f + drop * 0.25f, lx + 34.0f, base_y - 10.0f + drop);
                // Right eye inner brow slant (mirrored)
                eraseHalfPlane(rx - 34.0f, base_y - 10.0f + drop, rx + 36.0f, base_y - 32.0f + drop * 0.25f);

                // Crisp white angled eyebrow blades hovering above the furrowed eyes
                uint8_t brow_br = static_cast<uint8_t>(220.0f * furrow_depth);
                drawAaCapsule(lx - 26.0f, base_y - 36.0f + drop * 0.2f, lx + 26.0f, base_y - 17.0f + drop, 3.0f,
                              brow_br);
                drawAaCapsule(rx - 26.0f, base_y - 17.0f + drop, rx + 26.0f, base_y - 36.0f + drop * 0.2f, 3.0f,
                              brow_br);
            }

            // 2. Dramatic lightning slash across the face upon entering Combat Mode (0..540ms)
            if (since_ms < 540) {
                if (since_ms < 95) {
                    // Brief electric impact flash
                    uint8_t flash = static_cast<uint8_t>(110 - since_ms);
                    for (int i = 0; i < W * H; ++i) {
                        uint16_t v = static_cast<uint16_t>(luma_fb_[i]) + flash;
                        luma_fb_[i] = static_cast<uint8_t>(v > 255 ? 255 : v);
                    }
                }
                float bolt_env = (since_ms < 240) ? 1.0f : (1.0f - static_cast<float>(since_ms - 240) / 300.0f);
                uint8_t bolt_br = static_cast<uint8_t>(std::clamp(bolt_env * 255.0f, 0.0f, 255.0f));
                float jitter    = std::sin(t * 95.0f) * 6.5f;
                drawAaLightningBolt(160.0f, 6.0f, 1.0f, bolt_br, jitter);
            }

            // 3. Electric side sparks on upshift / Pop & Bang backfire!
            uint32_t dt_spark = tick_ms - combat_spark_ms_;
            if (combat_spark_ms_ > 0 && dt_spark < 240) {
                float sp_env = 1.0f - static_cast<float>(dt_spark) / 240.0f;
                uint8_t sbr  = static_cast<uint8_t>(sp_env * 255.0f);
                drawAaLightningBolt(38.0f, 62.0f, 0.42f, sbr, std::sin(t * 80.0f) * 4.0f);
                drawAaLightningBolt(282.0f, 62.0f, 0.42f, sbr, std::cos(t * 80.0f) * 4.0f);
            }

            // 4. Bottom minimalist pure-white tachometer RPM bar (center-outward expansion)
            float bar_half = 18.0f + rpm_n * 116.0f;
            float bar_hw   = 2.0f + rpm_n * 2.2f;
            uint8_t bar_br = static_cast<uint8_t>(115.0f + rpm_n * 140.0f);
            drawAaCapsule(160.0f - bar_half, 216.0f, 160.0f + bar_half, 216.0f, bar_hw, bar_br);
            // Redline high-RPM energetic pulse ticks at both ends
            if (rpm_n > 0.72f) {
                float pulse_len = (rpm_n - 0.72f) / 0.28f * 14.0f;
                drawAaCapsule(160.0f - bar_half - 6.0f, 216.0f - pulse_len, 160.0f - bar_half - 6.0f,
                              216.0f + pulse_len * 0.4f, 2.2f, 255);
                drawAaCapsule(160.0f + bar_half + 6.0f, 216.0f - pulse_len, 160.0f + bar_half + 6.0f,
                              216.0f + pulse_len * 0.4f, 2.2f, 255);
            }
            break;
        }

        default:
            break;
    }
}

void AvatarUi::taskEntry(void* arg) {
    static_cast<AvatarUi*>(arg)->renderLoop();
}

void AvatarUi::renderLoop() {
    while (true) {
        int64_t t0 = esp_timer_get_time();
        renderFrame(static_cast<uint32_t>(t0 / 1000));
        flushToLcd();
        int64_t elapsed_ms = (esp_timer_get_time() - t0) / 1000;
        int delay_ms       = std::max<int>(5, 36 - static_cast<int>(elapsed_ms));
        vTaskDelay(pdMS_TO_TICKS(delay_ms));  // Steady ~27 fps with >=5ms Core 1 breathing room
    }
}
