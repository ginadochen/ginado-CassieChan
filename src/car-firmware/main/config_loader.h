#pragma once

#if defined(__has_include)
#if __has_include("local_config.h")
#include "local_config.h"
#else
#include "local_config.example.h"
#endif
#else
#include "local_config.example.h"
#endif

// Fallback defaults in case user omits fields in local_config.h
#ifndef CAR_WIFI_SSID
#define CAR_WIFI_SSID ""
#endif
#ifndef CAR_WIFI_PASSWORD
#define CAR_WIFI_PASSWORD ""
#endif
#ifndef CAR_WIFI_FALLBACK_SSID
#define CAR_WIFI_FALLBACK_SSID ""
#endif
#ifndef CAR_WIFI_FALLBACK_PASSWORD
#define CAR_WIFI_FALLBACK_PASSWORD ""
#endif
#ifndef CAR_API_BASE_URL
#define CAR_API_BASE_URL "https://car.ginado.ai"
#endif
#ifndef CAR_API_KEY
#define CAR_API_KEY ""
#endif
#ifndef CAR_SPEAKER_VOLUME
#define CAR_SPEAKER_VOLUME 80
#endif
#ifndef CAR_MIC_GAIN_DB
#define CAR_MIC_GAIN_DB 30.0f
#endif
#ifndef CAR_GROVE_I2C_SDA
#define CAR_GROVE_I2C_SDA 2
#endif
#ifndef CAR_GROVE_I2C_SCL
#define CAR_GROVE_I2C_SCL 1
#endif
#ifndef CAR_ARM_I2C_ADDR
#define CAR_ARM_I2C_ADDR 0x25
#endif
#ifndef CAR_ARM_LEFT_CH
#define CAR_ARM_LEFT_CH 0
#endif
#ifndef CAR_ARM_RIGHT_CH
#define CAR_ARM_RIGHT_CH 1
#endif

// M5Stack StackChan K151 (CoreS3 / ESP32-S3) hardware pin map
namespace k151_pins {
constexpr int kI2cPortInternal = 1;
constexpr int kI2cSdaInternal  = 12;
constexpr int kI2cSclInternal  = 11;

constexpr int kI2sMclk = 0;
constexpr int kI2sWs   = 33;
constexpr int kI2sBclk = 34;
constexpr int kI2sDin  = 14;
constexpr int kI2sDout = 13;

constexpr int kLcdMosi = 37;
constexpr int kLcdSclk = 36;
constexpr int kLcdCs   = 3;
constexpr int kLcdDc   = 35;
constexpr int kLcdW    = 320;
constexpr int kLcdH    = 240;

constexpr int kServoUartPort = 1;
constexpr int kServoTx       = 6;
constexpr int kServoRx       = 7;
constexpr int kServoBaud     = 1000000;
}  // namespace k151_pins
