# 方案架构（CassieChan · 陈小歌）

> **一句话定位**：让 StackChan 成为智驾时代的车载实体伙伴（陈小歌）——**车控归原车机，情绪价值、知乎深度思考与战斗声浪归小歌**。
>
> 完整产品背景、交互设计与分阶段规划见 [docs/project-plan.md](./project-plan.md)。

---

## 1. 总体架构（四端协同，零改造原车机）

系统由 **车载硬件主机（陈小歌 / StackChan K151）**、**蓝牙声浪/语音副卡（ATOM Lite，可选）**、**原车机与车主手机** 以及 **阿里云香港无服务器知乎大脑（`https://car.ginado.ai`）** 松耦合组成：

```text
【通道 1 · 情绪价值：静默旁听 & 同步动作（纯本地离线，300~500ms 零延迟）】
  你喊「陈小歌 / 理想同学，打开天窗 / 开车窗 / 放歌 / 表演全套动作」
    ├─▶ 原车机 ──▶ 执行真实车控 / 播放音乐
    └─▶ StackChan K151 本地麦克风（平时彻底闭嘴）
          ├─ ESP-SR MultiNet7（48 条离线中文词）──▶ 2 轴云台转头/仰头 + Ping-Pong DMA 屏幕表情 + Grove 控 5V 双臂
          └─ 防导航误触节拍能量检测（双频带 + IOI 门控）──▶ 随车内音乐节奏摇头、双手交替伴舞

【通道 2 · 战斗模式 & 实时声浪引擎（机内 BMI270 6 轴 IMU · 50 Hz 虚拟发动机）】
  离线语音「进入战斗模式」──▶ 闪电划屏 + 怒眉战意眼 + BMI270 实时感知纵向推背感（含坡度重力补偿）
    ├─ 方案 A（推荐）：ESP-NOW 50 Hz 推背感遥测 ──▶ M5Stack ATOM Lite（经典蓝牙 A2DP/AVRCP）──▶ 原车音响
    └─ 方案 B（零硬件）：K151 内置 WebSocket 网页座舱 / 公网免密体验页 https://car.ginado.ai/exhaust/

【通道 3 · 车载知乎大脑：语音早报 / 创作周报 / 随车深度调研（阿里云香港 FC 3.0 + OSS）】
  唤醒说「知乎早报 / 知乎周报 / 知乎深度搜索 + 问题」
    ──▶ HTTPS 请求 https://car.ginado.ai（阿里云香港 FC 3.0 · 零第三方 npm 依赖）
    ──▶ 火山引擎极速 ASR（volc.bigasr.auc_turbo）──▶ 知乎直答 ──▶ 豆包 TTS 3.0（三级兜底）
    ──▶ 双格式输出：
          ├─ 语音播报：K151 24 kHz 双核流式解码 + 片内 SRAM 64 抽头 NLMS 回声消除语音打断
          │    ├─ 连车机蓝牙时：经 ESP-NOW（24 kHz IMA-ADPCM）自动路由至 ATOM Lite 走原车音响（支持方向盘暂停打断）
          │    └─ 离车/桌面时：自动无缝回落至 K151 本机喇叭
          └─ 图文结论卡：持久化至香港 OSS ──▶ https://car.ginado.ai/research/（开车听重点，停车看详情）
```

---

## 2. 技术选型与设计考量

| 模块 | 选型 | 理由与约束 |
|---|---|---|
| **硬件主控** | M5Stack StackChan K151（CoreS3 / ESP32-S3，16MB Flash / 8MB PSRAM） | 自带屏幕、麦克风、喇叭、顶部 `Si12T` 触摸区、2 轴反馈舵机云台、BMI270 六轴 IMU、侧边乐高孔与背面 Grove 口 |
| **物理小手臂** | 2 × `MG90S`（180° 金属齿微型舵机，约 13g）+ M5Stack `Unit 8Servos`（SKU: `U165`，I2C `0x25`）+ 3D 打印件 | 借鉴 `onehumanbeing/stackchan-agent` 的侧边乐高孔 + 背面 Grove 口思路，改用 5V 轻量化方案保护原机垂直舵机；`U165` 自带螺丝供电端子，免焊接、全车统一 5V 供电 |
| **本地静默旁听** | ESP-IDF v5.4 + 乐鑫 `ESP-SR MultiNet7 (mn7_cn)` + 防导航误触节拍门控 | 纯离线、不联网、300~500ms 极速响应；双唤醒门控默认彻底闭嘴零打扰；内置 11 条豆包 3.0 同款音色离线异常提示音 |
| **无线蓝牙副卡** | M5Stack ATOM Lite（ESP32-PICO-D4）+ 经典蓝牙 `A2DP Source` / `AVRCP Target` / `HFP-AG` | 零改车机，Type-C 即插即用；同时承担 50 Hz 战斗声浪合成与 24 kHz 无线语音播报桥接，支持方向盘暂停键打断 |
| **云端知乎大脑** | 阿里云香港 FC 3.0（Node.js 20 零依赖）+ 香港内网 OSS + 火山极速 ASR + 知乎直答 + 豆包 TTS 3.0 | 独立 Serverless 隔离、最大实例限流 + `ALLOWED_HOSTS` + `X-Api-Key` / 6 位 PIN + 每日 30 次熔断；香港免备案直连低延迟 |

---

## 3. 核心云端接口（`src/cloud-aliyun`）

| 路径 | 方法 | 鉴权 | 说明 |
|---|---|---|---|
| `/`、`/creator/` | `GET` | 公开 | 知乎语音早报与创作周报车载宽屏/手机端页面 |
| `/exhaust/` | `GET` | 公开 | 免密公开四车 24-bit 无损战斗声浪座舱（支持 Gzip + ETag 304） |
| `/research/` | `GET` | 6 位 PIN / `X-Api-Key` | 随车深度调研网页（在线提问、播放语音回答、浏览历史卡片） |
| `/api/research` | `POST` | 6 位 PIN / `X-Api-Key` | 接收文字 `query` 或 16 kHz WAV 录音 → 火山极速 ASR → 知乎直答 → 豆包 TTS 3.0 → 存 OSS |
| `/api/research/list` | `GET` | 6 位 PIN / `X-Api-Key` | 获取近期深度调研历史卡片列表 |
| `/audio/morning.mp3`、`/audio/weekly.mp3` | `GET` | 公开 | 每日定时生成的早报/周报语音直链 |
| `/audio/research/:id.mp3` | `GET` | 6 位 PIN / `X-Api-Key` | 指定调研结果的语音播报 MP3 |
| `/healthz` | `GET` | 公开 | 健康检查 |

---

## 4. 仓库目录结构

- [src/car-firmware/](../src/car-firmware/README.md)：StackChan K151 自研车宠主固件（ESP-IDF v5.4）
- [src/exhaust-bt-node/](../src/exhaust-bt-node/README.md)：ATOM Lite 蓝牙 A2DP 声浪与无线语音副卡固件
- [src/cloud-aliyun/](../src/cloud-aliyun/README.md)：阿里云香港 FC 3.0 车载知乎大脑与公开声浪座舱
- [hardware/3d-models/](../hardware/3d-models/README.md)：参数化 3D 打印模型脚本、STL 与预览图
- [tools/](../tools/)：串口诊断日志录制器、声浪采样提取脚本、离线异常提示音生成脚本
- [docs/releases/](releases/README.md)：分阶段开发迭代与发布记录

> 真实凭证、ACME 私钥、构建产物与本地实车录音大采样均被 `.gitignore` 忽略，严格遵循凭证零入库原则。

---

## 5. 演进里程碑（均已完成）

- [x] **阶段一 · 云端升级与豆包 3.0 语音**：上线随车深度调研接口与网页、豆包 3.0 语音合成与三级兜底
- [x] **阶段二 · K151 车宠主固件 MVP & 安全加固**：静默旁听 MultiNet7、双轴云台、防导航伴舞、流式 MP3 边下边播与接口鉴权熔断
- [x] **阶段三 · 3D 装调、双唤醒 UX、NLMS 打断与蓝牙语音桥接**：拓竹 X2D 3D 外观与双臂上线、48 条离线语音指令、片内 SRAM NLMS 回声消除、ATOM Lite 经典蓝牙统一播报与方向盘打断
- [x] **阶段四 · 阿里云香港 FC 迁移、四车 24-bit 声浪矩阵与 L8 快拆底座**：迁移至 `https://car.ginado.ai`（零依赖 FC 3.0 + 自动 ACME HTTPS 续签）、上线法拉利 812 / 911 GT3 / AMG V8 / 高尔夫 R 四车无损声浪与免密在线座舱、迭代机器猫圆手短手臂与理想 L8 一体化低趴快拆底座

---

## 6. 上游参考与致谢

- 自有代码：MIT（见 [LICENSE](../LICENSE)）
- 硬件与官方生态：[m5stack/StackChan](https://github.com/m5stack/StackChan)、[m5stack/StackChan-BSP](https://github.com/m5stack/StackChan-BSP)
- 手臂侧边乐高孔与 Grove 扩展启发：[onehumanbeing/stackchan-agent](https://github.com/onehumanbeing/stackchan-agent)
- 语音合成兜底参考：[rany2/edge-tts](https://github.com/rany2/edge-tts)
