# 发布记录（Releases）

本目录按「**一版一篇**」记录项目在云端、固件、硬件与实车联调中的每次关键发布，便于故障排查、版本回滚与最终黑客松材料整理。

> **安全底线**：本仓库公开开源，发布记录严禁写入任何凭证、KV Namespace ID、Cloudflare Account ID、Access Secret、热点/WiFi 密码或个人隐私信息。

## 发布索引（按时间倒序）

| 日期 | 阶段 / 版本 | 发布对象 | 摘要 | 详情 |
|---|---|---|---|---|
| 2026-12-05 | 阶段四 · 公开免密开放战斗声浪座舱与顶栏去品牌更新 | `src/cloud-aliyun`（`https://car.ginado.ai`） | 配合知乎黑客松在线体验，移除 `/exhaust/` 与 5 个白名单 24-bit 采样脚本的 PIN 鉴权门槛，改为公开可缓存直出（保留 Gzip + ETag 304 + `ALLOWED_HOSTS` 白名单）；深度调研接口（`/api/research*`）与管理接口维持原有 `CAR_PIN` / `RESEARCH_KEY` / 每日 30 次熔断保护；同步将网页顶栏品牌文案统一简化为 `陈小歌`，单测与香港线上验证全通过 | [2026-12-05-stage4-public-exhaust-cockpit.md](2026-12-05-stage4-public-exhaust-cockpit.md) |
| 2026-12-04 | 阶段四 · 香港云端上线战斗声浪座舱与车机 6 位 PIN 解锁 | `src/cloud-aliyun` + `car-firmware`（网页座舱） | 在 `https://car.ginado.ai` 顶栏新增第 4 按钮「战斗声浪」（`/exhaust/`），打包推送四车 24-bit 无损立体声声浪库至阿里云香港 FC 3.0（整包仅 `1.90 MB`，支持 Gzip + ETag 缓存）；新增大号触控 0–9 九宫格 6 位 `CAR_PIN` 解锁（不弹车机输入法，一次解锁种下 365 天 Cookie 同步打通深度调研与战斗声浪，保留原 `RESEARCH_KEY` 硬件兼容，未解锁前音频库严格返回 `401` 防刷流量）；公网域名下自动进入云端无损试听模式不轮询 WS，本地单测与香港线上验证全通过 | [2026-12-04-stage4-cloud-exhaust-cockpit-and-pin.md](2026-12-04-stage4-cloud-exhaust-cockpit-and-pin.md) |
| 2026-12-04 | 阶段四 · 网页声浪座舱冷启动轰鸣与高怠速交接状态机修复 | `car-firmware`（网页座舱） | 重构 `exhaust_cockpit.html` 冷启动链路：新增独立 `startBus` 与 `-3dB` 砖墙限幅器（绕过 `bassShelf` / `valveLp` / `masterGain`，音量仅乘一次，`100%` 音量 + `+16dB` 低音零削波）；用 `off/crank/handover/run` 四阶段状态机替代 `startDuck`，实现起动机纯净独奏、`0.35s` 等功率交接、`1.4×` 高怠速与开阀（`18kHz`）3 秒指数回落、`1.2s` 防抖、四车怠速基频 1:1 对齐（`1050/1320/1100/1110 RPM`）、`40ms` 切车无爆音淡出及 WS/首次点火去重，`file://` 实测四车全部通过且控制台零报错 | [2026-12-04-stage4-exhaust-start-roar-fix.md](2026-12-04-stage4-exhaust-start-roar-fix.md) |
| 2026-12-04 | 阶段四 · 四大天王全 24-bit 无损立体声声浪矩阵 | `car-firmware` + `exhaust-bt-node` + `tools` | 彻底淘汰全部旧 8-bit/22kHz 采样，上线「① 法拉利 812 GTS（9段 V12 8900转）· ② 保时捷 911 GT3（8段水平对置 9000转）· ③ 奔驰 AMG C63/GT V8（7段暴力 V8 + 机关枪放炮）· ④ 大众高尔夫 R 天蝎排气（7段 EA888 + DSG 放炮）」全无损四车矩阵：方案 B 全部为 **24-bit 44.1 kHz 立体声无损 FLAC**（K151 `factory` 分区扩至 `7.875 MB`，编译 `4.91 MB` 剩余 `38%`），方案 A ATOM Lite 全部为 **原生 44.1 kHz 立体声未压缩 16-bit PCM**（`3.15 MB` 剩余 `10%`），双端零报错编译通过 | [2026-12-04-stage4-four-car-24bit-exhaust-lineup.md](2026-12-04-stage4-four-car-24bit-exhaust-lineup.md) |
| 2026-12-04 | 阶段四 · 第 4 声浪替换为大众高尔夫 R（天蝎 7 段 24-bit 无损立体声） | `car-firmware` + `exhaust-bt-node` + `tools` | 将第 4 槽位由科尔维特 LS3 替换为大众高尔夫 R（EA888 2.0T + Akrapovič 天蝎排气）7 段全油门实车母带（`1110~5720 RPM` 覆盖 `880~6800 RPM` + 实车冷启动 + DSG 换挡回火 & 4 连发收油放炮）：方案 B 为 **24-bit 44.1 kHz 无损立体声 FLAC**（`695.7 KB`），方案 A 为 **原生 44.1 kHz 立体声未压缩 16-bit PCM**（`470.9 KB`），精简旧采样后 K151 无需改分区表双端零报错编译通过 | [2026-12-04-stage4-golfr-akrapovic-exhaust.md](2026-12-04-stage4-golfr-akrapovic-exhaust.md) |
| 2026-12-04 | 阶段四 · 法拉利 812 GTS 真马力机 9 段 24-bit 无损立体声声浪引擎 | `car-firmware` + `exhaust-bt-node` + `tools` | 淘汰 8-bit/22kHz 压缩切片，升级为 Forza 地平线 / FMOD 同款全频立体声 9 段真马力机声浪银行（`1050~8590 RPM`）：方案 B 网页采用 **24-bit 44.1 kHz 无损立体声 FLAC**（`948 KB`）+ 32-bit Float 混音（阀门低通开放至 `18.5 kHz`）；方案 A ATOM Lite 扩至 `3.5 MB` 分区直跑 **原生 44.1 kHz 立体声未压缩 16-bit PCM**（零重采样直推蓝牙 A2DP），双端零报错编译通过（分区分别剩余 `16%` / `41%`） | [2026-12-04-stage4-ferrari812-dyno-exhaust.md](2026-12-04-stage4-ferrari812-dyno-exhaust.md) |
| 2026-12-04 | 阶段四 · 全链路离线异常语音播报模块（豆包 3.0 同款音色）与中途断流检测 | `car-firmware` + `tools` + `docs` | 新增独立模块 `voice_prompt` 及 11 条豆包 TTS 3.0 预合成 24kHz 离线短提示音（总 `247 KB`），覆盖录音无声、Wi-Fi 未连、建连失败、超时、火山 ASR 失败、知乎直答忙、TTS 失败、口令错、限流/额度尽、拉流/中途断流及通用兜底；修复 MP3 播报中途断流静默退出的盲区，新增串口 `prompt <1-11\|list>` 试听指令并同步更新语音手册 | [2026-12-04-stage4-offline-error-voice-prompts.md](2026-12-04-stage4-offline-error-voice-prompts.md) |
| 2026-12-04 | 阶段四 · `car.ginado.ai` 自定义域名 HTTPS 上线、全自动 ACME 续签与一键部署 | `src/cloud-aliyun` + `docs` | 新增零依赖 Let's Encrypt HTTP-01 自动签发/续签脚本 `renew-ssl.mjs`（无需 Cloudflare Token）与 ACS3 OpenAPI V3 一键部署脚本 `deploy.mjs`；已成功签发 `car.ginado.ai` 90 天正式证书并绑定香港 FC 3.0，锁死 `ALLOWED_HOSTS` 封堵默认域名扫描（403），实测 `https://car.ginado.ai` 响应 `438~567ms` 且 07:30 定时早报已准时自动生成，本地固件地址已切至 `https://car.ginado.ai` | [2026-12-04-stage4-car-domain-https-and-auto-ssl.md](2026-12-04-stage4-car-domain-https-and-auto-ssl.md) |
| 2026-12-03 | 阶段四 · 阿里云香港 FC 3.0 + OSS + 火山引擎极速 ASR 云端迁移方案 | `src/cloud-aliyun` + `docs` | 新增零依赖阿里云函数计算 FC 3.0（香港免备案）Web 函数后端，与生产 ECS 100% 物理/权限隔离：内置香港内网 OSS V1 签名与动态 STS 适配、火山引擎大模型录音文件识别极速版（`volc.bigasr.auc_turbo`，支持复用 `DOUBAO_API_KEY`）、Host 白名单与 4.5MB 包体硬上限、FC `/invoke` 定时早报/周报防伪造入口；与原 `cloud-worker` 接口 100% 兼容且本地冒烟测试全通过 | [2026-12-03-stage4-aliyun-hk-fc-volc-asr.md](2026-12-03-stage4-aliyun-hk-fc-volc-asr.md) |
| 2026-12-03 | 阶段四 · 新版机器猫圆手短手臂与大沉孔防脱落锁紧 3D 模型 | `hardware/3d-models` + `docs` | 新增左右对称水密模型 `doraemon_arm.stl`（`Ø12.8 mm` 短圆柱臂 + `Ø17.0 mm` 圆球手，轴心到手尖 `32.9 mm`，约 `3.3 g`），外侧螺丝刀开孔扩至 `Ø7.8 mm` 并内置 `1.0 mm` M2 阶梯锁紧台彻底告别双面胶；同步提供拓竹 X2D 双色拆分件（`doraemon_arm_shaft.stl` + `doraemon_arm_hand.stl`）、可选卡扣圆盖（`doraemon_arm_cap.stl`）及新版定向光渲染图 | [2026-12-03-stage4-doraemon-arm-3d-model.md](2026-12-03-stage4-doraemon-arm-3d-model.md) |
| 2026-12-03 | 阶段四 · 理想 L8 专用一体化快拆中控台底座 3D 模型（v2 低趴版） | `hardware/3d-models` + `docs` | 基于 v1 实物上车试装反馈（4 孔乐高销、`Unit 8Servos` 后舱与 8 cm 底面均严丝合缝，实测底座真宽 `48.0 × 56.0 mm` 且高度可更低趴），迭代 v2 免支撑水密模型 `l8_dash_pedestal.stl`：内仓放宽至 `49.2 × 57.2 mm` 顺滑直落、承台降至 `11.0 mm`（总高 `13.5 mm`、减重至 `22.7 g`）、后舱底板同步下沉至 `1.6 mm` 保持错层避让背部 Type-C 弯头、底面维持 `79.8 mm` 精确贴合 | [2026-12-03-stage4-l8-dash-pedestal-3d-model.md](2026-12-03-stage4-l8-dash-pedestal-3d-model.md) |
| 2026-12-03 | 阶段三 · 知乎早报/周报语音秒播与车载蓝牙统一语音播报 | `car-firmware` + `exhaust-bt-node` + `docs` | MultiNet7 扩充至 48 条指令，新增「知乎早报/日报」「知乎周报/创作周报」语音 1~2 秒秒播与「用车载音响/用本机播放」切换；在 ESP-NOW 扩展 24 kHz IMA-ADPCM 无线语音流（`XGVA`）与蓝牙状态/方向盘 AVRCP 暂停回传（`XGBT`），实现早报/周报/深度搜索三合一自动走车载蓝牙音响、离车自动回落小歌本机喇叭；同步将 LCD 刷屏升级为 Ping-Pong 双缓冲 + SPI DMA 中断同步，根治播报时面部 40px 条带撕裂与声波重影，双板上电实测握手稳定 | [2026-12-03-stage3-voice-reports-and-bt-audio-bridge.md](2026-12-03-stage3-voice-reports-and-bt-audio-bridge.md) |
| 2026-12-03 | 阶段三 · 双 Wi-Fi 自动回退与蓝牙声浪副卡上板联调 | `car-firmware` + `exhaust-bt-node` | 新增主/备双 Wi-Fi 自动切换与持续定时重连（主 Wi-Fi 优先，离家自动回退车内手机热点）；将 M5Stack ATOM Lite 升级为完整智能手机蓝牙协议栈（后置锁定 `CoD=0x6c020c` + `EIR UUID` + `A2DP-SRC` + `AVRCP-TG` + `HFP-AG` + 未绑定自动主动扫连理想车机并保留无线语音桥接），实测 CoD 稳定生效、剩余内存 `90~94 KB` 且跨信道（`ch=11 ↔ ch=1`）ESP-NOW 自动追频稳定 | [2026-12-03-stage3-wifi-failover-and-bt-exhaust-bringup.md](2026-12-03-stage3-wifi-failover-and-bt-exhaust-bringup.md) |
| 2026-12-03 | 阶段三 · NLMS 回声消除重构与长问题录音修复 | `car-firmware` + `docs` | 移除死循环卡死的 `esp_aec`，改为原生 24 kHz 零重采样播报 + Core 1 片内 SRAM 64 抽头防发散 NLMS 回声消除打断（`9 dB` 线性输入、有符号互相关锁延迟、零丢帧实时性优化与去重复削波）；将知乎提问录音升级为自适应底噪 VAD（`2.2s` 停顿 / 最长 `20s` / `3×` 增益），已实测解决 11.8s 长问题中途退回待机 | [2026-12-03-stage3-recording-vad-and-bargein-tuning.md](2026-12-03-stage3-recording-vad-and-bargein-tuning.md) |
| 2026-12-02 | 阶段三 · 仓库瘦身与依赖清理 | 全仓库 + `cloud-worker` + 文档 | 移除未使用的 `ws` 依赖、早期桌宠/本地脚本遗留目录、冗余切片与占位符；清理约 2.55 GB 本地废弃上游与截图缓存；同步更新根 README 与 `.gitignore` | [2026-12-02-stage3-repo-cleanup.md](2026-12-02-stage3-repo-cleanup.md) |
| 2026-12-02 | 阶段三 · 3D 装调与语音交互升级 | `hardware/3d-models` + `car-firmware` + `tools` | 拓竹 X2D 牛仔帽/支架/双臂装调完工；上线陈小歌/理想同学双唤醒门控与方案 A 表情、语音知乎深度搜索、原生 24kHz 播放 + ESP-SR AEC 语音打断、表演全套动作、跳舞连拍修复与唤醒稳定性调优；新增语音诊断日志与电脑一键录制工具；补全指令手册、排障手册与变更记录规则 | [2026-12-02-stage3-3d-print-arms-and-voice-ux.md](2026-12-02-stage3-3d-print-arms-and-voice-ux.md) |
| 2026-11-24 | 阶段二 · 安全加固 | `zhihu-daily` + `car-firmware` | 锁死 `/api/debug`、深度调研提问与历史/音频全链路 `RESEARCH_KEY` 口令保护、每日 30 次全局熔断与 K151 请求头透传 | [2026-11-24-stage2-security-hardening.md](2026-11-24-stage2-security-hardening.md) |
| 2026-11-24 | 阶段二 · 固件 MVP | `car-firmware`（StackChan K151） | 独立轻量车宠固件上板跑通：静默旁听 MultiNet7、双轴云台与定制表情、防导航节拍伴舞、摸头调研 MP3 播报及 Grove 手臂预留 | [2026-11-24-stage2-car-firmware-mvp.md](2026-11-24-stage2-car-firmware-mvp.md) |
| 2026-11-24 | 阶段一 · 语音升级 | `zhihu-daily`（`https://zhihu.ginado.ai`） | 语音合成升级为豆包大模型 3.0（知性女声 3.0），保留 2.0 与 EdgeTTS 自动兜底 | [2026-11-24-stage1-doubao-tts.md](2026-11-24-stage1-doubao-tts.md) |
| 2026-11-24 | 阶段一 · 云端升级 | `zhihu-daily`（`https://zhihu.ginado.ai`） | 上线随车深度调研接口与 `/research/` 页面，升级三合一导航与理想 L8 副驾屏常驻体验 | [2026-11-24-stage1-cloud-research.md](2026-11-24-stage1-cloud-research.md) |

---

## 新建发布记录模板

命名约定：`YYYY-MM-DD-<stage>-<short-topic>.md`

```markdown
# YYYY-MM-DD · <阶段>：<一句话标题>

- **发布对象**：如 `zhihu-daily`（`https://zhihu.ginado.ai`） / `car-firmware`（StackChan K151）
- **版本标识**：Worker Version ID / Git Commit / 固件版本号
- **影响文件**：列出主要变更文件

## 核心改动
- ...

## 验证与实测数据
- ...

## 已知观察 / 待跟进
- ...

## 回滚方式
- ...
```
