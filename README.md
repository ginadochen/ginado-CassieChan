# CassieChan（陈小歌）· 智驾时代的开源车载实体 AI 伙伴

> **车控归原车机，情绪价值、知乎深度思考与战斗声浪归小歌。**  
> 基于 **M5Stack StackChan (K151 / CoreS3)** 自研的开源车载实体 AI 车宠——平时「静默旁听」零打扰，听见车控同步表情与小手动作，放歌自动律动伴舞，语音唤醒直连知乎早报/创作周报/随车深度调研，切入战斗模式则通过机内六轴 IMU 感知推背感并驱动 24-bit 实时引擎声浪。

- **在线体验站点（知乎早报 / 创作周报 / 随车深度调研 / 免密战斗声浪座舱）**：<https://car.ginado.ai>
- **公开战斗声浪座舱直达**：<https://car.ginado.ai/exhaust/>

![陈小歌 3D 装配预览](hardware/3d-models/previews/xiaoge_assembly_preview.png)

---

## 核心亮点

1. **极致克制的「静默旁听」双唤醒车宠固件（`src/car-firmware`）**
   - 基于 **ESP-IDF v5.4** + **ESP-SR MultiNet7 (`mn7_cn`)**，本地离线运行 48 条中文命令词（300~500ms 响应、零联网依赖），**平时彻底闭嘴零打扰**。
   - 支持 **「陈小歌」/「理想同学」** 双唤醒词纯表情反馈，自然连读同步响应车控动作（开天窗、主/副驾车窗、开空调、全套 7 段表演），联动原装双轴云台 + 侧边双臂舵机（`Unit 8Servos` + `2 × MG90S`）。
   - **防导航误触听歌伴舞**：本地 16 kHz 双频带能量分离 + 节拍周期（IOI）门控，过滤导航播报误触；无音乐时也可按内置节拍开心挥手跳舞。
   - **全链路语音体验**：自适应底噪 VAD 长问题录音（最长 20s）+ 24 kHz 双核流式边下边播 + 片内 SRAM 64 抽头 NLMS 回声消除语音打断 + 11 条豆包 3.0 同款音色离线异常语音提示。

2. **战斗模式 & 四车 24-bit 实时声浪引擎（`src/car-firmware` + `src/exhaust-bt-node`）**
   - 启用机内 **博世 BMI270 六轴 IMU** 实时感知纵向推背感（带坡度重力补偿），驱动 50 Hz 虚拟发动机与 1~6 档双离合换挡/收油放炮（Pop & Bang）状态机。
   - 支持 **4 款性能车声浪矩阵**：法拉利 812 GTS（V12 8900 RPM）、保时捷 911 GT3（水平对置 9000 RPM）、奔驰 AMG V8、大众高尔夫 R（EA888 + 天蝎排气）。
   - **双通道车载音响输出（零改车机）**：
     - **方案 A（无线蓝牙声浪 & 语音副卡 `src/exhaust-bt-node`）**：M5Stack ATOM Lite 模拟完整智能手机经典蓝牙协议栈（`A2DP Source` + `AVRCP Target` + `HFP-AG`），通过 ESP-NOW 接收 50 Hz 推背感转速包与 24 kHz IMA-ADPCM 语音播报流，直连车机原车音响，且支持方向盘暂停键打断播报；
     - **方案 B（内置 WebSocket 声浪座舱）**：K151 内置 Web 声浪座舱与云端在线体验页（<https://car.ginado.ai/exhaust/>），车机/手机浏览器打开即走原车音响。

3. **阿里云香港 FC 3.0 无服务器车载知乎大脑（`src/cloud-aliyun`）**
   - **零第三方 npm 依赖**（原生 Node.js 20+），采用阿里云香港函数计算 FC 3.0 + 香港内网 OSS + 火山引擎大模型录音文件识别极速版（`volc.bigasr.auc_turbo`）+ 知乎直答 + 豆包 TTS 3.0（三级语音兜底）。
   - 统一提供 **知乎语音早报**、**创作周报**、**随车深度调研（`/research/`）** 与 **公开战斗声浪座舱（`/exhaust/`）**，内置最大实例限流、Host 白名单、`X-Api-Key` / 6 位 PIN 保护与每日额度熔断。

4. **全参数化 3D 打印外观与车载快拆结构（`hardware/3d-models`）**
   - Python 参数化脚本一键生成 100% 水密 STL，包含双色牛仔帽、侧边乐高孔 MG90S 支架、机器猫圆手短手臂（单螺丝锁紧免双面胶）以及理想 L8 中控台一体快拆底座（内置 `Unit 8Servos` 隐形舱）。

![3D 打印零件总览](hardware/3d-models/previews/parts_overview.png)

---

## 系统架构

```text
┌────────────────────────────────────────────────────────────────────────────┐
│  1. 静默旁听 & 肢体表达（StackChan K151 · 纯离线 300~500ms）               │
│     「陈小歌 / 理想同学」─▶ ESP-SR MultiNet7 ─▶ 2轴云台 + 双臂舵机 + 表情  │
│     车内音乐             ─▶ 防导航误触节拍门控 ─▶ 随鼓点摇头挥手伴舞       │
├────────────────────────────────────────────────────────────────────────────┤
│  2. 战斗模式 & 实时声浪（BMI270 6轴 IMU · 50 Hz 推背感引擎状态机）         │
│     ├─ 方案 A：ESP-NOW ─▶ ATOM Lite 蓝牙副卡 (A2DP/AVRCP) ─▶ 原车音响      │
│     └─ 方案 B：K151 内置 WebSocket 座舱 / https://car.ginado.ai/exhaust/   │
├────────────────────────────────────────────────────────────────────────────┤
│  3. 车载知乎大脑（阿里云香港 FC 3.0 + OSS + 火山 ASR + 知乎直答 + 豆包3.0） │
│     语音唤醒「知乎早报 / 知乎周报 / 知乎深度搜索」                         │
│     ─▶ HTTPS (https://car.ginado.ai) ─▶ 流式 MP3 解码                      │
│     ─▶ 自动路由：连车机蓝牙走 ATOM Lite 车载音响 / 离车走 K151 本机喇叭     │
│     ─▶ 图文卡片同步沉淀至 https://car.ginado.ai/research/                  │
└────────────────────────────────────────────────────────────────────────────┘
```

详细架构与交互设计见：[docs/architecture.md](docs/architecture.md) ｜ [docs/project-plan.md](docs/project-plan.md)

---

## 硬件清单（BOM）

| 部件 | 型号 | 说明 |
|---|---|---|
| 主机 | **M5Stack StackChan (K151)** | CoreS3 主控（ESP32-S3，16MB Flash / 8MB PSRAM）、双轴反馈舵机、BMI270 六轴 IMU、Si12T 顶触 |
| 双臂扩展 | **M5Stack Unit 8Servos (U165) + 2 × MG90S（180°）** | I2C 接背面 Grove 口，外部 5V 供电免焊接，搭配 3D 打印侧边支架与圆手短手臂 |
| 蓝牙声浪/语音副卡（可选） | **M5Stack ATOM Lite (C008)** | Type-C 供电即插即用，经典蓝牙 A2DP Source 直连车机音响，与 K151 通过 ESP-NOW 双向通信 |
| 3D 打印定制件 | 拓竹 PLA Matte / ASA | 牛仔帽、侧边支架、机器猫圆手短手臂、中控台快拆底座（见 [hardware/3d-models/README.md](hardware/3d-models/README.md)） |

---

## 快速开始

> **安全说明**：本仓库遵循凭证零入库原则，真实 Wi-Fi、API Key、密钥与本地实车音频大采样均被 `.gitignore` 忽略。

1. **K151 车宠主固件编译与烧录**：见 [src/car-firmware/README.md](src/car-firmware/README.md)
   - 复制 `src/car-firmware/main/local_config.example.h` 为 `local_config.h` 并填入 Wi-Fi 与云端配置。
   - **声浪采样说明**：为控制仓库体积并规避第三方实车录音版权风险，4 套 24-bit 采样数据文件（`web/*_bank.js`、`web/exhaust_samples.js` 与 `exhaust-bt-node/main/*_bank.h`）未随仓库提交；可使用 `tools/pack_engine_samples.py` 与 `tools/build_*_bank.py` 从自有录音生成，或使用副卡内置合成引擎。
2. **ATOM Lite 蓝牙声浪/语音副卡**：见 [src/exhaust-bt-node/README.md](src/exhaust-bt-node/README.md)
3. **阿里云香港 FC 3.0 云端部署**：见 [src/cloud-aliyun/README.md](src/cloud-aliyun/README.md)
   - 本地可运行零依赖冒烟测试：`node src/cloud-aliyun/test/smoke.test.mjs`
4. **3D 打印装调指南**：见 [hardware/3d-models/README.md](hardware/3d-models/README.md)
5. **语音指令与排障手册**：[docs/voice-commands.md](docs/voice-commands.md) ｜ [docs/troubleshooting.md](docs/troubleshooting.md)

---

## 目录结构

```text
├── docs/                      # 方案架构、产品设计、语音指令手册、排障指南与迭代日志
│   └── releases/              # 按阶段记录的开发与发布日志
├── hardware/
│   └── 3d-models/             # 参数化 3D 模型生成脚本、STL 文件与渲染预览图
├── src/
│   ├── car-firmware/          # StackChan K151 自研车宠主固件（ESP-IDF v5.4）
│   ├── exhaust-bt-node/       # ATOM Lite 蓝牙 A2DP 声浪与无线语音副卡固件（ESP-IDF）
│   └── cloud-aliyun/          # 阿里云香港 FC 3.0 车载知乎大脑与公开声浪座舱（零依赖 Node.js 20+）
├── tools/                     # 串口诊断日志录制器、声浪采样提取脚本、离线提示音生成工具
├── LICENSE                    # MIT 开源许可证
└── README.md
```

---

## 上游项目与致谢

- 官方硬件与驱动参考：[m5stack/StackChan](https://github.com/m5stack/StackChan) / [m5stack/StackChan-BSP](https://github.com/m5stack/StackChan-BSP)
- 社区项目灵感：[meganetaaan/stack-chan](https://github.com/meganetaaan/stack-chan)、[onehumanbeing/stackchan-agent](https://github.com/onehumanbeing/stackchan-agent)
- 语音识别与编解码组件：[espressif/esp-sr](https://github.com/espressif/esp-sr)、`esp_codec_dev`、`esp_audio_codec`、`esp_lcd_ili9341`
- IMU 传感器驱动：Bosch Sensortec BMI270 Sensor API
- 语音合成兜底参考：[rany2/edge-tts](https://github.com/rany2/edge-tts)

---

## 许可证

本项目自有代码采用 [MIT License](LICENSE)（Copyright (c) 2026 ginadochen）。  
引用的上游驱动与开源组件遵循其各自许可证。
