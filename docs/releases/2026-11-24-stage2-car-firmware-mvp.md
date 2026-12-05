# 2026-11-24 · 阶段二：小歌车宠固件 MVP 上板跑通（StackChan K151）

- **发布对象**：`car-firmware`（M5Stack StackChan K151 / CoreS3 / ESP32-S3）
- **版本标识**：`xiaoge_car_firmware` v0.2.0-stage2（ESP-IDF `v5.4.4`）
- **产物规格**：
  - 应用镜像 `xiaoge_car_firmware.bin`：`1,826,848 B`（`0x1be020`，3.875 MB `factory` 分区剩余 55%）
  - 离线声学模型 `srmodels.bin`：`2,681,352 B`（驻留 `0x400000` 6 MB `model` 分区）
- **影响文件**：
  - 新增 `src/car-firmware/`（独立轻量 ESP-IDF 工程，含 K151 硬件驱动、动态表情、MultiNet7、节拍伴舞、WiFi/深度调研客户端与 MP3 解码）
  - 更新 `.gitignore`（忽略 `local_config.h`、`managed_components/` 与构建产物，确保凭证零入库）

---

## 核心改动

1. **K151 原装硬件驱动精简移植（零重型框架耦合）**
   - `board_hal`：复现 `AXP2101`（`0x34`）供电与背光、`AW9523`（`0x58`）复位、`FT6336`（`0x38`）版本探测自动适配 `ILI9342C/E`（320×240）、`PY32IOExpander`（`0x6F`）舵机供电 `VM_EN` 与 12 颗 RGB 氛围灯（亮度限流至 22% 防 5V 瞬时拉低与前挡反光）、`Si12T`（`0x68`）顶部摸头电容传感。
   - `gimbal_ctrl`：飞特 `SCSCL` 串口总线 2 轴云台（UART1 1 Mbps，TX=6/RX=7），自动兼容读取 NVS 出厂零点校准（`servo/zero_pos_1|2`），50 Hz 平滑插值与柔速限幅（`Speed=320`）。
   - `audio_hal`：基于 `esp_codec_dev` 的 `ES7210` 双麦（16 kHz 单声道）+ `AW88298` 功放（按 MP3 原生采样率如 24 kHz 动态切换，半双工防自激）。
   - `arm_ctrl`：预留背面 Grove `I2C_NUM_0`（默认 `SDA=GPIO2, SCL=GPIO1`）上的 `M5Stack Unit 8Servos`（地址 `0x25`）抽象接口与驱动；开机自动探测，阶段二未接手臂时无感降级为纯 2 轴云台模式。

2. **三大车宠核心能力闭环与 NOMI 风纯黑白表情升级**
   - **静默旁听 + ESP-SR MultiNet7（`mn7_cn`）离线车控**：默认彻底闭嘴不插话，通过 `esp_mn_commands_alloc` 绑定 11 条中文车控指令 + 4× 软限幅数字增益 + 静音自动清窗，300~500ms 触发 2 轴云台与屏幕呼应。
   - **NOMI 风纯黑白极简 SDF 表情（`avatar_ui`）**：纯黑底 `#000000` + 纯白 `#FFFFFF` 抗锯齿距离场矢量渲染（~30 fps 连续参数插值），去除彩色背景与文字标签；平时无嘴仅靠大圆角胶囊眼（偶发自然单/双眨眼 + 微张望），转头带 2.5D 球面透视比例；摸头触发 0.4 s 惬意微眯再睁大专注看人，倾听/播报均采用屏幕最底边纤细单线流动声波，思考态 3 点精致呼吸；机身 12 颗灯珠静默态全灭、交互态柔白微光。
   - **听歌节拍伴舞（防导航误触门控）**：`beat_dance` 采用 4× 数字增益 + 自适应底噪跟踪，结合 100~520 Hz 律动频段与全频能量跳变，叠加持续声学占比 + 节拍周期一致性门控过滤导航播报；伴舞驱动 `±26°~36°` 左右摇摆与弹性点头，停歌 2.5 秒自动平滑回正。
   - **摸头深度调研 + 豆包 3.0 MP3 播报**：`Si12T` 摸头唤醒 → 切「认真倾听」表情录音 16 kHz WAV 存 8 MB PSRAM（自动 VAD 静音判停或再摸提前结束）→ `HTTPS POST ${CAR_API_BASE_URL}/api/research`（默认 `https://zhihu.ginado.ai`）→ 拉取 `audioUrl` 并通过 `esp_audio_codec` 解码输出至 `AW88298`（带口型同步与摸头打断）→ 播完自动退回静默旁听态。

3. **凭证零入库与串口联调 CLI**
   - 仅提交 `src/car-firmware/main/local_config.example.h`，真实凭据放 `.gitignore` 忽略的 `local_config.h`，并支持串口 `wifi <ssid> <pass>` 热写入 NVS。

---

## 验证与实测数据（COM3 实机）

| 验证项 | 结果 | 实测现象 / 指标 |
|---|---|---|
| 工程编译（ESP-IDF v5.4.4） | 通过 | 1228/1228 零报错，`xiaoge_car_firmware.bin` 1.82 MB（55% 余量） |
| 整机烧录与硬件自检 | 通过 | `ILI9342E` 自动识别、`PY32IOExpander v0x41`、`Si12T v0.0.2`、`ES7210` 16 kHz 双麦、`batt=100%` |
| ESP-SR MultiNet7 加载与语音实测 | 通过 | `model=mn7_cn` 11 条中文指令全部激活，实机人声车控识别生效 |
| NOMI 风纯黑白 SDF 表情与云台联动 | 通过 | `servos=1`，全黑底 + 纯白抗锯齿眼与 `sunroof / left / right / ac / dance / home` 丝滑联动，PSRAM 剩余 `4,881,996 B` |
| 阶段三 Grove 手臂自动降级 | 通过 | `Unit 8Servos (0x25)` 未接时正常输出 `arms=0` 降级日志，无 I2C 阻塞 |
| 2.4 GHz WiFi 联网与 HTTPS 校验 | 通过 | 开机自动接入 2.4 GHz WiFi 获取内网 IP，`esp-x509-crt-bundle` 正常校验 `https://zhihu.ginado.ai` TLS 证书 |
| 摸头录音 → `/api/research` → 豆包 3.0 播报 | 通过 | 实机 `Si12T` 摸头录制 16 kHz 中文语音上传返回 `HTTP 200 (1,822 B)` 且中文 ASR 准确识别；拉取 `538,605 B` MP3（`24000 Hz / 1 ch`），动态重配 I2S 至 24 kHz 由 `AW88298`（`vol=80`）完整播报 `67.3 s`（音量与音质验收通过），播完自动切回 16 kHz 双麦并退回 `SILENT_LISTEN` |
| 播报中物理摸头打断 | 通过 | 播报 `658,605 B` MP3 期间轻摸头顶，`10 ms` 内响应 `MP3 playback interrupted by user`，`50 ms` 内关闭功放、恢复 16 kHz 双麦并退回 `SILENT_LISTEN` |
| 云端异常兜底恢复 | 通过 | 空问题触发 `HTTP 400` 后展示 Error 表情 `2.5 s`，随后自动重开 `ES7210` 麦克风并退回 `SILENT_LISTEN`（`free_psram=4,882,008 B`） |
| 内存与稳定性 | 通过 | 多轮离线动作 + 完整云端播报 + 播报中途打断前后 PSRAM 稳定在 `4,881,988 B`（逐字节归还、零泄漏），修复了初版 USB-JTAG VFS 接管冲突与 RGB 限流问题 |

---

## 已知观察与后续跟进

- [x] 配置本地 2.4 GHz WiFi 后，端到端实测「摸头录音 → `https://zhihu.ginado.ai/api/research` → 豆包 3.0 MP3 喇叭播报 → 摸头打断 / 播完退回静默态」及异常兜底（已全部实机验收通过）
- [ ] **实车环境微调**：进入真实车内环境后，按实际收音距离与胎噪/音乐声压微调 `CAR_MIC_GAIN_DB`、MultiNet7 阈值与 `beat_dance` 防导航门控阈值
- [x] **MP3 首字延迟优化**：已将 `downloadAndPlayMp3` 升级为双核生产者-消费者流式解码（Core 1 HTTP 拉流写入 `256 KB` PSRAM 环形缓冲 + Core 0 预缓冲 `56 KB` 边下边播 + `24 KB` 断流重缓冲），实测 `557,613 B` MP3 首字开口延迟由 `74.3 s` 降至 **`4.89 s`**（`rebuffers=0`，播后 PSRAM `4,881,980 B` 零泄漏）
- [ ] **日志清理**：`AudioHal` 在半双工 16 kHz / 24 kHz 切换时会打印一条无害的 `i2s_channel_disable: the channel has not been enabled yet` 提示，后续可顺手优化掉重复 disable 调用

---

## 回滚方式

- 刷回上游 M5Stack 官方固件或备份镜像：使用 `esptool` 或 `.local/tools/M5Burner` 重新烧录至 `COM3`；
- 代码回滚：`git checkout <上一个commit> -- src/car-firmware/ .gitignore`。
