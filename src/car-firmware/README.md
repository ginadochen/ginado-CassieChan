# 小歌车宠固件（`src/car-firmware`）

基于 **ESP-IDF v5.4**、适配 **M5Stack StackChan K151（CoreS3 / ESP32-S3）** 的轻量独立车宠固件。遵循「**克制、借力、实体化**」原则：默认彻底闭嘴不插话，仅在车控动作呼应、听歌节拍伴舞与主动摸头深度调研时出场。

## 核心能力

1. **静默旁听模式（默认态）**：
   - 本地连续运行 `ESP-SR MultiNet7 (mn7_cn)` 离线中文命令词（300~500ms 响应、零联网依赖），不抢车机语音：
     - `打开天窗` / `关闭天窗` → 仰头看天 + 星空眼神
     - `打开主驾车窗` / `打开车窗` → 转向主驾方向 + 左看表情
     - `打开副驾车窗` → 转向副驾方向 + 右看表情
     - `打开空调` / `太热了` → 清凉吹风表情 + 摇头 + 冰蓝氛围灯
     - `播放音乐` / `放首歌` → 进入律动伴舞；`停止播放` / `关闭音乐` → 自动回正
2. **听歌节拍伴舞（防导航误触门控）**：
   - 本地 16kHz 麦克风低频（60~220Hz）与中频（450Hz+）双频带分离 + 节拍周期（IOI）一致性门控，过滤导航语音播报误触发；音乐停止 2.6 秒后平滑回正。
3. **摸头深度调研**：
   - 语音唤醒 `知乎深度搜索` 或顶部触摸 → 切换「认真倾听」表情并录 16kHz WAV（PSRAM，自适应底噪 VAD 自动判停）→ `POST ${CAR_API_BASE_URL}/api/research`（默认 `https://car.ginado.ai`）→ 拉取豆包 3.0 MP3 双核流式解码播报 + 口型动画 → 播完自动退回静默旁听态（播报中支持语音/方向盘暂停键/摸头随时打断）。
4. **阶段三物理小手即插即用预留**：
   - 背面 Grove `I2C_NUM_0`（默认 `SDA=GPIO2, SCL=GPIO1`）预留 `Unit 8Servos`（地址 `0x25`）抽象驱动 `arm_ctrl`，未接硬件时自动无感降级为纯 2 轴云台模式。
5. **战斗模式 & 实时声浪引擎（方案 A + 方案 B 双通道）**：
   - 离线语音 `进入战斗模式` / `退出战斗模式`（同步联动理想车机「任务大师」）→ 闪电划屏 + 怒眉战意表情 + 熔岩红橙灯效 + 云台锁正蓄势；
   - 启用机内自带博世 **BMI270 六轴 IMU（`0x69`）** 实时感知纵向推背感（带陀螺仪坡度重力补偿），驱动 50Hz 虚拟发动机状态机（支持 1~6 档双离合升档 + 松油门回火放炮 Pop & Bang）；
   - 内置 **4 套超跑/性能车声浪矩阵**（`0: 法拉利 812 GTS V12` / `1: 保时捷 911 GT3` / `2: 奔驰 AMG V8` / `3: 大众高尔夫 R 天蝎排气`）；
   - **方案 B（零硬件立即可用）**：内置 WebSocket 网页声浪座舱（`http://<小歌IP>/` 或直连小歌热点 `XiaoGe-Combat` 密码 `88888888` 访问 `http://192.168.4.1/`），理想车机/手机浏览器打开即走原车音响；
   - **方案 A（独立蓝牙声浪副卡）**：同步通过 **ESP-NOW** 无线推送 22 字节遥测包给 `src/exhaust-bt-node`（M5Stack ATOM Lite，经典蓝牙 A2DP 直连理想车机音响）。

## 本地配置（严守凭证零入库）

复制模板为同目录下的 `local_config.h`（已被 `.gitignore` 忽略）：

```powershell
Copy-Item src\car-firmware\main\local_config.example.h src\car-firmware\main\local_config.h
```

按需填写 `CAR_WIFI_SSID`、`CAR_WIFI_PASSWORD`、`CAR_API_BASE_URL` 与 `CAR_API_KEY`（对应云端 `src/cloud-aliyun` 的 `RESEARCH_KEY`；留空 WiFi 仍可运行全部纯离线功能，也可在串口中执行 `wifi <ssid> <password>` 热更新并存入 NVS）。

> **声浪网页采样说明**：`main/web/exhaust_samples.js` 及 `ferrari812_bank.js`、`gt3_bank.js`、`amgv8_bank.js`、`golfr_bank.js` 为本地提取的 24-bit 实车录音采样包（已 `.gitignore` 不入库）。首次构建前请使用 `tools/pack_engine_samples.py` 与 `tools/build_*_bank.py` 生成自有采样，或按需调整 `main/CMakeLists.txt` 中的 `EMBED_TXTFILES`。

## 编译与烧录

```powershell
Set-ExecutionPolicy -Scope Process -ExecutionPolicy Bypass
. <你的 ESP-IDF 路径>\export-idf.ps1
cd src\car-firmware
idf.py set-target esp32s3
idf.py build
idf.py -p COM3 flash monitor
```

## 串口联调指令（USB Serial/JTAG）

| 指令 | 作用 |
|---|---|
| `status` | 查看状态机、WiFi、MultiNet、舵机、Grove 手臂、电量与剩余 PSRAM |
| `cmd sunroof` / `left` / `right` / `ac` / `dance` / `home` | 手动触发对应车控动作与表情 |
| `touch` | 模拟一次顶部摸头唤醒录音 |
| `wifi <ssid> <pass>` | 热配置 WiFi 并持久化到 NVS |
| `research <问题>` | 直接文字触发 `/api/research` + 喇叭播报端到端测试 |
| `vol <0-100>` | 调节喇叭音量 |
| `combat` / `exit` | 手动进入 / 退出战斗模式（含闪电怒眉与声浪遥测） |
| `profile <0-3>` | 切换声浪：`0=法拉利 812 V12`、`1=保时捷 911 GT3`、`2=奔驰 AMG V8`、`3=高尔夫 R 天蝎排气` |
| `gas <0-100>` / `pop` | 桌面模拟地板油拉转（`gas 0` 松油门） / 手动触发回火放炮 |
| `imu` / `tare` / `flip` | 查看 BMI270 实时 G 值 / 校零 / 反转车辆前后加速度轴 |
