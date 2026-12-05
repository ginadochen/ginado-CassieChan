#pragma once

// ============================================================================
// 小歌车宠固件 · 本地配置文件模板（可安全提交到 Git）
// 使用方法：复制本文件为同目录下的 `local_config.h`（已被 .gitignore 忽略）
// 并填入你的手机热点 / 车内 WiFi 与云端服务地址。
// ============================================================================

// WiFi / 手机热点凭据（优先连主 WiFi；搜不到时自动回退连备用热点；均留空时纯离线功能仍正常运行）
#define CAR_WIFI_SSID               ""
#define CAR_WIFI_PASSWORD           ""
#define CAR_WIFI_FALLBACK_SSID      ""
#define CAR_WIFI_FALLBACK_PASSWORD  ""

// 云端深度调研服务基地址与访问口令（对应云端 FC 环境变量 RESEARCH_KEY；留空时不发送鉴权头）
#define CAR_API_BASE_URL    "https://car.ginado.ai"
#define CAR_API_KEY         ""

// 音频参数
#define CAR_SPEAKER_VOLUME  80      // 喇叭音量 0~100
#define CAR_MIC_GAIN_DB     30.0f   // 麦克风增益（dB，车内环境建议 24~33）

// 阶段三预留：背面 Grove I2C 引脚与 M5Stack Unit 8Servos 地址（CoreS3 Port A 默认 SDA=2, SCL=1）
#define CAR_GROVE_I2C_SDA   2
#define CAR_GROVE_I2C_SCL   1
#define CAR_ARM_I2C_ADDR    0x25
#define CAR_ARM_LEFT_CH     0
#define CAR_ARM_RIGHT_CH    1
