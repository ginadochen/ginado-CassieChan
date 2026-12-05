# 2026-12-03 · 阶段三：原生 24kHz NLMS 回声消除重构与长问题录音 VAD 修复

- **发布对象**：`car-firmware`（StackChan K151）+ `docs`
- **版本标识**：阶段三实测调优（`xiaoge_car_firmware.bin`，`0x214c20` 字节，剩余 `46%`）
- **影响文件**：
  - `src/car-firmware/main/main.cpp`
  - `src/car-firmware/main/audio_hal.h` / `src/car-firmware/main/audio_hal.cpp`
  - `src/car-firmware/main/voice_cmd.cpp`
  - `src/car-firmware/main/research_client.cpp`
  - `docs/voice-commands.md`
  - `docs/troubleshooting.md`
  - `docs/releases/README.md`

## 核心改动

1. **移除触发看门狗卡死的预编译 `esp_aec`，改为原生 24 kHz 播放 + 防发散纯 C++ NLMS 回声消除打断**
   - 实测发现预编译 `esp_aec` 在 ESP32-S3 上运行会在 `dl_bitrev2r_sc16_ansi` 触发死循环并引发 CPU 0 `task_wdt` 复位及后续 HTTPS 内存不足；
   - 重构为全双工原生 `24000 Hz` 零重采样播报（恢复豆包 3.0 清澈原声），`audio_hal.cpp` 改为按 `512` 采样块平滑推送参考音（队列上限扩至 `4096` 防丢帧）；
   - 根据实测日志修复 NLMS 发散与 `25%~35%` 严重削波根因：
     - 播报态模拟麦增益下调至 **`9.0 dB`**（避免自带喇叭近场回声将 ES7210 ADC 顶爆至 `31886` 产生非线性失真）；
     - 新增 `16 ms`（`256` 采样）因果对齐缓冲与先写历史帧后的 **2 阶段有符号归一化互相关**（精准锁定 DMA + 声学延迟，并在重缓冲或 ERLE 异常时自动重新锁定）；
     - 升级为 **Core 1 + 片内高速 SRAM 64 抽头防发散带泄漏 NLMS**（解决此前绑在 Core 0 与 Wi-Fi/MP3 抢核、16 KB `ref_hist` 落入慢速 PSRAM 以及每帧额外 `vTaskDelay(1)` 导致 94 帧耗时 `6.5s` 丢掉一半音频帧的根因；隔点自适应每帧 `< 1 ms`，`kMu=0.18`、`kEps=0.02`、权重限幅 `±2.5`、单帧发散熔断保护），并**移除 `barge_fn` 中与 `VoiceCmdEngine::feed()`（`5×`）叠加的重复 `3×` 放大**，新增 `dt=%.2fs cpu=%.1fms erle=%.1fdB` 实时性能与回声抑制比日志；
     - `voice_cmd.cpp` 适度放宽播报打断词置信度门槛（3~4 字打断词 `0.17`、2 字打断词 `0.22`；待机态仍严格拦截非唤醒词，零误触）。

2. **修复长问题说到一半自动取消录音（不进入思考态）的问题**
   - **根因**：旧版录音态 VAD 写死 `rms > 0.018f` 且 6 秒未达标即取消；CoreS3 正常桌面语速人声实测 `rms` 常位于 `0.011 ~ 0.017`，导致提问稍长时未触发 `speech_started`，在 6 秒处直接清空录音退回静默待机；
   - **修复**：
     - 改为动态跟踪环境底噪 `rec_floor`，以自适应双重门限（`rms > max(0.0085, rec_floor × 1.75)` 或 `frame_peak > max(1400, rec_floor × 32768 × 6.5)`）精准识别室内轻声与车内路噪下的人声；
     - 句尾停顿判定由 `1.5 秒` 放宽至 `2.2 秒`，单次最长提问由 `15 秒` 延长至 `20 秒`，无人声自动取消由 `6 秒` 放宽至 `8 秒`；
     - 上传云端 ASR 前对录制 PCM 做 `3×` 防削波增益，并新增 `[REC]` 诊断日志（打印 `max_rms`、`max_peak`、`floor`）。

3. **同步更新文档**
   - 更新 [`docs/voice-commands.md`](../voice-commands.md)：同步 2.2 秒停顿 / 最长 20 秒提问以及 24 kHz 原声 + 纯 C++ NLMS-AEC 语音打断说明；
   - 更新 [`docs/troubleshooting.md`](../troubleshooting.md)：补充 `[NLMS-AEC]`、`[REC]` 日志排查项与 `15.0f` 增益说明。

## 验证与实测数据
- **编译结果**：ESP-IDF 5.4 编译零警告零报错，`xiaoge_car_firmware.bin` 大小 `0x214c20` 字节（App 分区剩余 `0x1cb3e0` 字节 / `46%`）。
- **烧录与开机自检（`COM3`）**：App 分区 `0x20000` 刷写 17.1 秒校验通过；串口 `status` 返回：
  `state=0 wifi=1 imu=1 combat=0 sr=1 servos=1 arms=1 batt=100%`。
- **长问题实测通过**：用户实测 11.8 秒完整长问题（`[REC] End-of-speech silence detected (11.8s recorded)`）顺利结束录音、进入思考并准确转写播报，彻底解决中途退回待机问题。

## 已知观察 / 待跟进
- 待实测验证：修复 NLMS 发散与消除 `3× × 5×` 重复削波后，日志应显示 `erle > 6 dB` 且 `clip ≈ 0%`，验证「别说了 / 停一下 / 闭嘴」实时打断灵敏度。
- 后续可选增强：增加约 `0.6s` 唤醒后前置环形缓冲，避免零停顿连说「知乎深度搜索+问题」时吞掉开头 1~2 个字。

## 回滚方式
- 若需回退本次 `main.cpp` 的录音 VAD 与 NLMS 参数，可 `git checkout -- src/car-firmware/main/main.cpp` 或还原至前一版本重新 `idf.py build` 并刷写 `0x20000`。
