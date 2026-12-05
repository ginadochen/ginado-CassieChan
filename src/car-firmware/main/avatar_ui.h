#pragma once

#include <cstdint>
#include "esp_err.h"

enum class AvatarExpression {
    Idle = 0,     // Pure black + large soft white rounded-capsule eyes, organic blink & micro-gaze
    WakeXiaoGe,   // Scheme A + easter egg: bright enlarged attentive eyes + corner stars + live wave line
    WakeLixiang,  // Scheme A clean: crisp enlarged attentive eyes + live bottom wave line
    Sunroof,      // Eyes glide up & widen + twinkling white 4-point sparkles
    LookLeft,     // Eyes glide toward driver side with 2.5D perspective scale
    LookRight,    // Eyes glide toward passenger side with 2.5D perspective scale
    CoolAc,       // Crisp white happy crescent eyes (^ ^) + flowing minimalist wind ribbons
    Dance,        // Bouncy squash-and-stretch crescent eyes + floating white music notes
    Listening,    // Focused wide eyes + 5 smooth white audio waveform bars at bottom
    Thinking,     // Slightly narrowed glancing eyes + 3 pulsing white dots below
    Speaking,     // Warm eyes + smooth live white voice waveform bar
    Combat,       // Lightning slash intro -> fierce furrowed angry eyes + live RPM arc
    Error,        // Brief minimalist white ring / question eyes (no color clutter)
};

class AvatarUi {
public:
    static AvatarUi& instance();

    esp_err_t init();

    void setExpression(AvatarExpression expr);
    void setBadge(const char* text);      // Kept for API compatibility (not drawn on face in NOMI mode)
    void setWifiConnected(bool connected);
    void setAudioLevel(float level_0_1);
    void setCombatTelemetry(float rpm_norm_0_1, float throttle_0_1, bool spark_evt);
    void pulseBeat();

private:
    AvatarUi() = default;

    static void taskEntry(void* arg);
    void renderLoop();
    void renderFrame(uint32_t tick_ms);
    void flushToLcd();

    // Anti-aliased pure monochrome (white-on-black) SDF primitives
    void clearBlack();
    void blendWhite(int x, int y, uint8_t alpha);
    void drawAaCircle(float cx, float cy, float r, uint8_t brightness = 255);
    void drawAaRing(float cx, float cy, float r, float thickness, uint8_t brightness = 255);
    void drawAaRoundedBox(float cx, float cy, float hw, float hh, float radius, uint8_t brightness = 255);
    void drawAaCapsule(float x0, float y0, float x1, float y1, float half_w, uint8_t brightness = 255);
    void drawAaHappyArc(float cx, float cy, float rx, float ry, float half_w, uint8_t brightness = 255);
    void drawAaStar4(float cx, float cy, float r, uint8_t brightness = 255);
    void drawAaWindRibbon(float x_head, float y_base, float len, float phase, uint8_t brightness = 255);
    void drawAaMusicNote(float cx, float cy, float scale, uint8_t brightness = 255);
    void drawAaWaveLine(float cx, float cy, float half_span, float amp, float freq, float phase,
                        float half_w, uint8_t brightness = 255);
    void eraseHalfPlane(float x0, float y0, float x1, float y1);
    void drawAaLightningBolt(float x_top, float y_top, float scale, uint8_t brightness, float jitter);

    uint8_t*  luma_fb_    = nullptr;            // 320x240 8-bit grayscale canvas in PSRAM
    uint16_t* dma_buf_[2] = {nullptr, nullptr}; // Ping-pong 320x20 internal DMA RGB565 strip buffers (zero-tear)

    volatile AvatarExpression expr_   = AvatarExpression::Idle;
    volatile uint32_t expr_enter_ms_  = 0;
    volatile bool wifi_connected_     = false;
    volatile float audio_level_     = 0.0f;
    volatile uint32_t last_beat_ms_ = 0;
    volatile float combat_rpm_norm_ = 0.0f;
    volatile float combat_throttle_ = 0.0f;
    volatile uint32_t combat_spark_ms_ = 0;

    // Continuous interpolated eye rig state (for silky transitions)
    float cur_gx_         = 0.0f;
    float cur_gy_         = 0.0f;
    float cur_lw_         = 24.0f;
    float cur_lh_         = 31.0f;
    float cur_rw_         = 24.0f;
    float cur_rh_         = 31.0f;
    float cur_happy_      = 0.0f;   // 0 = capsule eye, 1 = crescent ^ eye
    float smooth_audio_   = 0.0f;
    float idle_gaze_x_    = 0.0f;
    float idle_gaze_y_    = 0.0f;
    uint32_t next_gaze_ms_  = 2500;
    uint32_t next_blink_ms_ = 2800;
    uint32_t blink_start_ms_ = 0;
    bool blink_double_      = false;
};
