# 2026-12-04 · 阶段四：全链路离线异常语音播报模块（豆包 3.0 同款音色）与中途断流检测

- **发布对象**：`src/car-firmware`（StackChan K151）+ `tools` + `docs`
- **版本标识**：`car-firmware`（`voice_prompt` v1.0，固件体积 `0x2556c0`，剩余 app 空间 `40%`）
- **影响文件**：
  - [tools/gen_error_prompts.mjs](../../tools/gen_error_prompts.mjs)
  - [src/car-firmware/main/prompts/](../../src/car-firmware/main/prompts)（11 条预合成 24kHz 豆包 3.0 离线 MP3，总计 `247 KB`）
  - [src/car-firmware/main/voice_prompt.h](../../src/car-firmware/main/voice_prompt.h)
  - [src/car-firmware/main/voice_prompt.cpp](../../src/car-firmware/main/voice_prompt.cpp)
  - [src/car-firmware/main/research_client.h](../../src/car-firmware/main/research_client.h)
  - [src/car-firmware/main/research_client.cpp](../../src/car-firmware/main/research_client.cpp)
  - [src/car-firmware/main/main.cpp](../../src/car-firmware/main/main.cpp)
  - [src/car-firmware/main/CMakeLists.txt](../../src/car-firmware/main/CMakeLists.txt)
  - [docs/voice-commands.md](../voice-commands.md)

## 核心改动
- **彻底告别“沉默退出”**：新增独立离线语音反馈模块 `voice_prompt`，内嵌 11 条由豆包 Seed-TTS 3.0（与小歌线上完全相同的 `multi_female_zhixingnv_v3_uranus_bigtts` 知性女声音色）预合成的 24kHz 短 MP3，断网/进地库/云端异常时均可 0 延迟本地播报，并自动沿用当前音频通道（车机蓝牙音响或本机喇叭）与口型动画。
- **结构化全链路错误分类（`ResearchErrCode`）**：在 `research_client` 精确区分 11 类异常——录音静音/过短、Wi-Fi 未连、DNS/TLS 建连失败、45s 超时、火山 ASR 失败（`stage=asr`）、知乎直答/解析失败（`stage=zhida/parse`）、TTS 失败（`stage=tts`）、401/403 鉴权失败、429 频控/额度用尽、拉流/中途断流及兜底异常。
- **修复播报中途断流盲区**：`downloadAndPlayMp3` 改为严格校验下载线程完整 `EOF`（`ctx.ok`）；若非用户主动打断而中途断流，返回 `ESP_ERR_INVALID_RESPONSE` 并自动触发「音频加载断开了，网络不太稳」播报；用户主动打断（摸头/方向盘暂停/语音「别说了」）绝不误报。
- **串口试听与生成脚本**：新增串口指令 `prompt <1-11|list>` 随时试听 11 条提示音，新增 `tools/gen_error_prompts.mjs` 便于日后一键重新生成提示音；同步更新《陈小歌语音与交互指令手册》。

## 验证与实测数据
- `node tools/gen_error_prompts.mjs` 一次性生成全部 11 条豆包 3.0 MP3（总大小 `247.0 KB`）。
- ESP-IDF v5.4.4 `idf.py build` 零警告一次编译通过，`xiaoge_car_firmware.bin` 大小 `0x2556c0`（App 分区剩余 `1.54 MB` / `40%`）。
- 烧录至 StackChan K151（`COM3`）校验通过。

## 已知观察 / 待跟进
- 建议实车测试时依次试听 `prompt 1` ~ `prompt 11` 确认音量与语速舒适，后续如需调整文案仅需修改 `tools/gen_error_prompts.mjs` 重新生成并增量烧录。

## 回滚方式
- 回滚本提交或注释 `main.cpp` 中的 `playErrorFeedback` 调用即可恢复为静默 Error 表情退回待机。
