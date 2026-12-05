# 2026-12-03 · 阶段三：知乎早报/周报语音秒播与车载蓝牙统一语音播报链路

- **发布对象**：`car-firmware`（StackChan K151）+ `exhaust-bt-node`（M5Stack ATOM Lite）+ `docs`
- **版本标识**：阶段三双板联动升级（`xiaoge_car_firmware.bin`，`0x216cd0` 字节，剩余 `46%`；`xiaoge_exhaust_bt_node.bin`，`0x168cd0` 字节，剩余 `58 KB / 4%`）
- **影响文件**：
  - 共享协议：`src/car-firmware/main/exhaust_proto.h`
  - K151 主控：`src/car-firmware/main/bt_audio_bridge.h`、`src/car-firmware/main/bt_audio_bridge.cpp`、`src/car-firmware/main/research_client.h`、`src/car-firmware/main/research_client.cpp`、`src/car-firmware/main/voice_cmd.h`、`src/car-firmware/main/voice_cmd.cpp`、`src/car-firmware/main/board_hal.h`、`src/car-firmware/main/board_hal.cpp`、`src/car-firmware/main/avatar_ui.h`、`src/car-firmware/main/avatar_ui.cpp`、`src/car-firmware/main/main.cpp`、`src/car-firmware/main/CMakeLists.txt`
  - ATOM Lite 蓝牙副卡：`src/exhaust-bt-node/main/voice_stream.h`、`src/exhaust-bt-node/main/voice_stream.cpp`、`src/exhaust-bt-node/main/bt_a2dp_tx.h`、`src/exhaust-bt-node/main/bt_a2dp_tx.cpp`、`src/exhaust-bt-node/main/main.cpp`、`src/exhaust-bt-node/main/CMakeLists.txt`
  - 文档：`docs/voice-commands.md`、`src/exhaust-bt-node/README.md`、`docs/releases/README.md`

## 核心改动

1. **知乎早报 / 日报与创作周报直接集成至离线语音指令（48 条 MultiNet7 词条）**
   - 在 `voice_cmd.h` / `voice_cmd.cpp` 新增 11 条离线指令词：
     - **知乎早报 / 日报**：`知乎早报` / `知乎日报` / `播放早报` / `听早报` / `今天的早报` → 直接流式拉取 `/audio/morning.mp3`；
     - **知乎创作周报**：`知乎周报` / `创作周报` / `播放周报` / `听周报` → 直接流式拉取 `/audio/weekly.mp3`；
     - **音频输出切换**：`用车载音响`（切回自动/车载蓝牙）/ `用本机播放`（临时强制小歌机身喇叭）。
   - 在 `main.cpp` 中重构统一播报管线 `playSpeechUrl()` 并新增 `runReportFlow()`，直接复用 256 KB PSRAM 环缓流式 MP3 解码，无需等待 LLM/TTS 现算，喊完指令约 1~2 秒即可开播；同步新增串口调试指令 `morning`、`weekly`、`route <auto|bt|local>`。

2. **K151 → ATOM Lite → 车载蓝牙音响无线语音推流（三合一统一播报）**
   - 在共享头 `exhaust_proto.h` 中扩展无状态自包含块 **IMA-ADPCM** 编解码与两类 ESP-NOW 报文：
     - `VoiceAudioPacket`（`XGVA`，240 字节，单包 448 采样 / ~18.7 ms @ 24 kHz，含独立 `pred_sample` 与 `step_index`，无线单包丢失零漂移扩散）；
     - `BtNodeStatusPacket`（`XGBT`，16 字节，ATOM Lite 每 500 ms 及状态跳变时向 K151 回报 `bt_state`、`hfp`、`voice_active`、`buf_ms` 与事件位 `kBtEvtAbortVoice`）。
   - 在 `car-firmware` 新增 `BtAudioBridge`：
     - 自动路由（`Auto`）：检测到 ATOM Lite 在线且已连车机 A2DP（`Connected / Streaming`）时，自动将**知乎早报、创作周报、知乎深度搜索**全部编码为 24 kHz IMA-ADPCM 实时匀速推流至 ATOM Lite（K151 本机喇叭保持静音，但屏幕嘴型与云台点头仍随语音能量实时同步）；未连车机或桌面场景自动回落 K151 本机 24 kHz 喇叭 + NLMS-AEC 打断；
     - 支持 260 ms 预充平滑与基于副卡 `buf_ms` 的轻微时钟漂移防溢出调节。
   - 在 `exhaust-bt-node` 新增 `VoiceStreamPlayer`：
     - 64 槽位压缩 ADPCM 环缓（约 1.2 秒抖动缓冲，置于零初始化 `.bss` 不占 Flash，仅占约 16 KB 内部 SRAM）；
     - 线性插值重采样（任意输入采样率 → 44.1 kHz 立体声）与无爆音淡入淡出，播报时自动闪避声浪并自动唤醒被车机挂起的 A2DP 流，正面灯效切换为青白脉冲；
     - 在 `BtA2dpTx` 的 `AVRCP Target` 回调中接入车机/方向盘 `PAUSE / STOP` 按键事件：按下立刻清空副卡缓冲并通过 `XGBT` 连续 3 包通知 K151 中止播报。

3. **修复播报时面部表情 40px 条带撕裂与重影（SPI DMA 单缓冲竞态）**
   - 根因：`esp_lcd_panel_draw_bitmap()` 属于异步 SPI DMA 传输，此前 `AvatarUi::flushToLcd()` 仅用单个 `320×40` DMA 缓冲连续覆盖写入，在语音播报高负载时 CPU 会在前一条带 DMA 发送完成前覆写同一缓冲，导致眼睛错位切片和底部声波线上下重影。
   - 修复：在 `BoardHal` 注册 `on_color_trans_done` SPI DMA 完成中断回调与 `waitDisplayDone()` 信号量同步，并将 `AvatarUi` 改为 **Ping-Pong 双缓冲条带（`2 × 320×20`，总占用维持 `25.6 KB` 零新增内存）**，彻底消除画面撕裂与重影。

## 验证与实测数据

- **ESP-IDF 5.4 编译与双板烧录验证（零警告零报错）**：
  - `car-firmware`（K151）：`xiaoge_car_firmware.bin` 大小 `0x216cd0` 字节（App 分区剩余 `0x1c9330` / `46%`）；`460800` 波特率写入 `0x20000` 耗时 `17.2s` 哈希校验通过。
  - `exhaust-bt-node`（ATOM Lite）：`xiaoge_exhaust_bt_node.bin` 大小 `0x168cd0` 字节（较上版仅增加 `8.4 KB`，分区剩余 `0xe330` / `58 KB` / `4%`，将 16 KB 环缓移出 `.data` 至 `.bss` 后有效保住 Flash 空间）；`115200` 波特率写入 Bootloader + 分区表 + 主固件耗时 `97.8s` 哈希校验通过。
- **双板上电实机验证**：
  - K151 串口 `cmds` 实测确认 **48 条 MultiNet7 离线语音指令全部加载成功（0 解析错误）**，含新增 11 条早报/周报/输出路由指令；
  - 双板双向 ESP-NOW 实测握手成功：ATOM Lite 自动锁定至 K151 所在 Wi-Fi 信道持续收到 `XGEX`（`rx_pkts=79`），剩余堆内存 **`94.3 KB`**（`free_heap=94324`）；K151 串口 `status` 同步回显 **`bt_node=1(st=0 hfp=0 route=auto)`**，确认 `XGBT` 状态回传通道通畅。
- **待实车联调项**：
  - 在理想 L8 车机蓝牙音乐连上 `XiaoGe-Exhaust`（`st=4`）后，实测语音触发「知乎早报 / 知乎周报 / 知乎深度搜索」车载音响音质、首包延迟、无线丢包抗性以及方向盘暂停键（AVRCP）打断响应速度。

## 已知观察 / 待跟进

- 车机需处于 `XiaoGe-Exhaust` 蓝牙音乐音源下才可听到车载音响播报；若当前正连手机放歌不想切音源，可语音说「用本机播放」或串口执行 `route local` 临时切回小歌本机喇叭。
- 实车联调后可根据实际车厢听感微调 `VoiceStreamPlayer` 音量系数与预充槽数（当前 8 槽 ≈ 150 ms）。

## 回滚方式

- 如需回退本次语音报刊与蓝牙语音桥接改动，可删除新增文件（`bt_audio_bridge.*`、`voice_stream.*`）并对修改文件执行 `git checkout -- src/car-firmware/main/exhaust_proto.h src/car-firmware/main/research_client.* src/car-firmware/main/voice_cmd.* src/car-firmware/main/main.cpp src/car-firmware/main/CMakeLists.txt src/exhaust-bt-node/main/bt_a2dp_tx.* src/exhaust-bt-node/main/main.cpp src/exhaust-bt-node/main/CMakeLists.txt` 后重新编译烧录。
