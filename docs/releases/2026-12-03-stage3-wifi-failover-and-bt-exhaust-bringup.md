# 2026-12-03 · 阶段三：双 Wi-Fi 主备自动切换与 ATOM Lite 蓝牙声浪副卡上板联调

- **发布对象**：`car-firmware`（StackChan K151）+ `exhaust-bt-node`（M5Stack ATOM Lite）
- **版本标识**：阶段三硬件联调（`xiaoge_car_firmware.bin`，`0x2151e0` 字节，剩余 `46%`；`xiaoge_exhaust_bt_node.bin`，`0x169600` 字节，剩余 `4%`）
- **影响文件**：
  - `src/car-firmware/main/wifi_net.h` / `src/car-firmware/main/wifi_net.cpp`
  - `src/car-firmware/main/config_loader.h`
  - `src/car-firmware/main/local_config.example.h`
  - `src/car-firmware/main/main.cpp`
  - `src/exhaust-bt-node/sdkconfig.defaults`
  - `src/exhaust-bt-node/main/bt_a2dp_tx.h` / `src/exhaust-bt-node/main/bt_a2dp_tx.cpp`
  - `src/exhaust-bt-node/main/main.cpp`
  - `src/exhaust-bt-node/README.md`
  - `docs/releases/README.md`

## 核心改动

1. **新增主/备双 Wi-Fi 自动回退与持续重连机制（家/车无缝切换）**
   - 在 `local_config.example.h` 与 `config_loader.h` 中新增可选备用凭据宏 `CAR_WIFI_FALLBACK_SSID` / `CAR_WIFI_FALLBACK_PASSWORD`（默认留空，完全向后兼容已有 `local_config.h`）；
   - 重构 `WifiNet`（`wifi_net.h` / `wifi_net.cpp`）：
     - 开机优先尝试连接主 Wi-Fi（如家用 2.4G Wi-Fi）；
     - 遇到 `WIFI_REASON_NO_AP_FOUND` 或连续断连 2 次时，于 `1.2s` 后自动切换至备用网络（如车内手机热点），并在双网络间持续通过单次 `esp_timer` 轮询重连（同时修复了此前短时间内连续触发 `STA_DISCONNECTED` 时因 `5s` 节流跳过 `esp_wifi_connect()` 导致停止重连的隐患）；
     - 保持 `WIFI_MODE_APSTA` 共存模式，ESP-NOW 仍自动跟随 STA 当前 Wi-Fi 信道广播，不占用上网通道。
   - 更新 `main.cpp` 串口 `status` 输出格式为 `wifi=<0|1>(<ssid>@<ip>)`，便于一眼确认当前所连网络。

2. **M5Stack ATOM Lite 蓝牙声浪副卡上板烧录与理想车机兼容升级**
   - 针对实车反馈“可连手机但无法连接理想 L8 车机”的问题，将 `src/exhaust-bt-node` 升级为完整**智能手机蓝牙协议栈**：
     - **Smartphone CoD 后置锁定 + EIR UUID 广播**：修复先前在 `esp_a2d_source_init()` / `esp_hf_ag_init()` 之前调用 `esp_bt_gap_set_cod()` 被 Bluedroid 异步覆盖的缺陷，改为在 Profile 初始化完成回调及启动后 `1.8s` 强制写入标准智能手机设备类（实测锁定 `CoD=0x6c020c`），同时开启 `esp_bt_gap_config_eir_data(include_uuid=true, include_name=true, include_txpower=true)` 并将设备名简化为纯字母 `XiaoGeExhaust`；
     - **未绑定自动扫连理想车机（双向配对）**：新增每 `18s` 一次 `6.4s` 的经典蓝牙主动扫描（保留 `11.6s` 纯可被发现窗口），对无 EIR 名称的音频/车机设备自动发 `esp_bt_gap_read_remote_name()` 拉取远程名称，命中理想车机通用关键词（`理想 / Li Auto / Li L8` 等）后延迟 `500ms` 主动发起 `A2DP + HFP-AG` 配对（由车机直接弹出 6 位配对确认框），已绑定后若车机尚未唤醒则每 `12s` 自动重连；
     - **AVRCP Target（TG）**：替换原先反向的 AVRCP Controller，支持车机媒体控制、方向盘暂停/停止打断无线语音播报回调，并主动回报 `PLAYING` 播放状态以确保车机蓝牙音乐通道解除静音；
     - **HFP-AG（免提音频网关）**：在 `sdkconfig.defaults` 启用 `CONFIG_BT_HFP_AG_ENABLE=y`（`HCI` 路径、关闭无用 `HFP_CLIENT` 与 `WBS` 以节省内部 DRAM），完整应答车机 `CIND / IND_UPDATE / COPS / CLCC / CNUM / UNAT` 握手；当车机先建立 HFP SLC 时自动于 `1.2s` 后桥接拉起 A2DP Source；
     - **SSP 配对与清理**：将 IO 能力升级为 `ESP_BT_IO_CAP_IO`（车机弹 6 位确认码自动应答、无屏音箱自动降级 Just Works），并在 `reset` / 长按 3 秒时同步清除 Bluedroid 底层绑定密钥；
     - 音频流恢复：若车机闲时暂停 A2DP 流，进入战斗模式或试听时自动重新触发 `ESP_A2D_MEDIA_CTRL_START`。
   - 串口 `status` 新增 `hfp=<0|1>` 与实时 `cod=0x...` 校验位；FTDI 串口建议 `115200` 波特率稳定烧录。

## 验证与实测数据

- **编译与烧录**：
  - `car-firmware`：ESP-IDF 5.4 编译零警告零报错，`xiaoge_car_firmware.bin` 大小 `0x2151e0` 字节（App 分区剩余 `0x1cae20` / `46%`）；`460800` 波特率烧录 `0x20000` 耗时 `17.1s` 校验通过。
  - `exhaust-bt-node`：ESP-IDF 5.4 零警告零报错编译通过（`0x169600` 字节，分区剩余 `55 KB`）；主固件（`1,480,192` 字节）在 `115200` 波特率写入并哈希校验通过，实机确认 `cod=0x6c020c`、`EIR(uuid=1,name=1)` 生效且未绑定时自动启动 `auto_car=1` 理想车机扫描，剩余堆内存 `90~94 KB`（含无线语音播报缓冲）。
- **双 Wi-Fi 与 ESP-NOW 自动追频实测**：
  - 仅配置备用手机热点时：K151 成功连上手机热点，ATOM Lite 自动扫描并锁定至热点所在信道（`ch=11`）稳定收包；
  - 升级为主/备双 Wi-Fi 且两侧同时开启时：K151 优先连接主 Wi-Fi，ATOM Lite 自动从 `ch=11` 追回主 Wi-Fi 所在信道（`ch=1`）并持续稳定收到 `XGEX` 心跳包（`+7 pkts / 3.5s`）。

## 已知观察 / 待跟进

- 待实车验证：ATOM Lite 在理想车机「蓝牙音乐」下配对 `XiaoGe-Exhaust` 后的连接稳定性、延时与 4 套真车采样声浪的车厢实际听感与主音量标定。

## 回滚方式

- 如需回退双 Wi-Fi 自动回退改动，可执行 `git checkout -- src/car-firmware/main/wifi_net.h src/car-firmware/main/wifi_net.cpp src/car-firmware/main/config_loader.h src/car-firmware/main/local_config.example.h src/car-firmware/main/main.cpp` 后重新 `idf.py build` 并刷写 `0x20000`。
