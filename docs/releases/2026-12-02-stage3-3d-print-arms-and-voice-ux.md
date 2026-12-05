# 2026-12-02 · 阶段三：拓竹 X2D 3D 打印装调与小歌语音交互全面升级

- **发布对象**：`hardware/3d-models`（拓竹 Bambu Lab X2D 打印件） + `car-firmware`（StackChan K151 车宠固件） + 项目文档与规则
- **影响文件**：
  - `hardware/3d-models/generate_models.py` 及 `hardware/3d-models/stl/*.stl`
  - `src/car-firmware/main/voice_cmd.h`、`src/car-firmware/main/voice_cmd.cpp`
  - `src/car-firmware/main/avatar_ui.h`、`src/car-firmware/main/avatar_ui.cpp`
  - `src/car-firmware/main/beat_dance.cpp`
  - `src/car-firmware/main/audio_hal.h`、`src/car-firmware/main/audio_hal.cpp`
  - `src/car-firmware/main/research_client.cpp`
  - `src/car-firmware/main/main.cpp`
  - `tools/xiaoge_logger.py`、`tools/start_logger.bat`
  - `docs/voice-commands.md`、`docs/troubleshooting.md`、`docs/releases/README.md`、`AGENTS.md`

---

## 核心改动

### 1. 硬件 3D 打印与装调（拓竹 Bambu Lab X2D + PLA Matte）
- **公差实测与模型迭代**：通过 `tolerance_test.stl` 实测并结合 K151 裸机侧面照优化了参数化模型 [generate_models.py](../../hardware/3d-models/generate_models.py)：
  - 侧边支架乐高孔径从 `4.95 mm` 精调为实测最顺手的 **`5.05 mm`**（匹配乐高 2780 黑色摩擦销）；
  - MG90S 舵机仓深加厚至 **`16.8 mm`**（完美包覆 TowerPro MG90S 后部），并将左右两端穿线口对称拓宽至 **`9.6 × 6.5 mm`**，3-pin 黑色舵机插头免拆直穿；
  - Q 版小手臂（左/右对称）单臂舵盘凹槽扩至 `Ø 8.6 mm` 轴套 + 宽 `7.4→5.5 mm` 渐变长槽，适配黑色单臂舵盘无损扣装。
- **整机装机完成**：完成拿铁褐 `11800` + 暗夜棕 `11801` 双色牛仔帽、象牙白 `11100` 侧边支架 ×2 与 Q 版小手臂 ×2 打印，完成 `arm mid`（`90°` 水平向前）机械零位对齐，零遮挡侧面电源键 / Type-C / Grove 接口，抬头与挥手零碰撞。

### 2. 语音交互克制升级：双唤醒词门控 + 方案 A 纯表情反馈
- **平时彻底零触发**：在 `SilentListen` 待机态彻底关闭自动音乐跳舞检测，并屏蔽所有未唤醒的离线车控词；平时聊天、敲键盘、舵机声均零误触。
- **双唤醒词 8 秒监听窗口（`ArmedListen`）**：仅当听到 **`陈小歌`**（`chen xiao ge`）或 **`理想同学`**（`li xiang tong xue`）时进入 8 秒监听窗口，**纯表情反馈**（不动头、不动手、不发声、不闪刺眼灯）：
  - `WakeXiaoGe`（陈小歌）：双眼弹跳放大变圆 + **眼角双小白星彩蛋** + 底部纯白实时微动声波线；
  - `WakeLixiang`（理想同学）：干脆聚焦大圆眼 + 底部纯白实时微动声波线。
- **灵敏度与唤醒稳定性调优**：基于实测日志（底噪 `raw_peak≈750~1500`、正常人声 `raw_peak≈3200~5500`），将 MultiNet7 输入数字放大校准为干净无削波的 **`5x`**，新增**自适应底噪跟踪与安全静音窗口刷新**（纯静音时自动保鲜防 5.5 秒腰斩，说完话后留足 `1.6 秒` 尾音供 MultiNet7 完成解码不抢跑），全局检测门槛设为 `0.13`、唤醒词触发门槛设为 **`0.14`**；并为 `理想同学` 增补 5 组常见口语近音容错词条（`li xiang tong xie/xu`、`li xian/shang tong xue`、`ni xiang tong xue`）大幅提升唤醒命中率。

### 3. 语音知乎深度搜索 + 全双工播报喊停
- **屏蔽误触摸头提问**：在 `headTouchTask` 暂时关闭待机态摸头触发录音（保留播报中途摸头打断），避免手扶机身调装时误触发。
- **语音触发知乎深度调研**：唤醒后说 `知乎深度搜索` / `深度搜索` / `用知乎搜索` / `帮我查一下` / `知乎查一下`，立刻无缝接入原摸头录音 + `/api/research` 云端知乎直答与语音播报流水线。
- **原生 24 kHz 音质 + 纯 C++ 自适应 NLMS 回声消除语音打断（Barge-in）**：
  - 将全双工 I2S 硬件总线提升至 **原生 `24 kHz`**（`AudioHal::startFullDuplex(24000, 12.0f)`），喇叭播放豆包 3.0 MP3 **零重采样 100% 恢复原声清脆度**；
  - 麦克风模拟增益在播报期间降至 `12 dB` 消除近场削波，以 `3:2` 抗混叠降采样至 `16 kHz`，配合自研 **96 抽头纯 C++ NLMS 回声消除 + 自动声学延迟锁定**（避开 `espressif__dl_fft` 预编译库在 ESP32-S3 上的 `dl_bitrev2r_sc16_ansi` 死循环 Bug，仅占 4 KB 内存且零看门狗风险）抵消喇叭回声，实现开车双手不离方向盘直接说 `停止` / `别说了` / `不要说了` / `停一下` / `闭嘴` / `好了好了` / `停止播放` 打断播报。

### 4. 新增「表演全套动作」& 修复「跳舞只跳一次」
- **新增 7 段全套表演（`FullShow` / 串口 `cmd show`）**：支持 `表演全套动作` / `表演一下` / `展示全套动作`，独立非阻塞任务连演「自然垂手 → 双手高举指天 → 左手指窗 → 右手指窗 → 6 拍挥手跳舞 → 抬头看天窗完整联动 → 乖乖回正」（中途可语音喊停）。
- **修复跳舞只跳一次**：在 `BeatDanceDetector::forceStart()` 将宽限期设为 10 秒并立即触发首拍，允许宽限期内以内置 ~115 BPM 节拍持续舞动（无音乐也能开心连跳 10 秒），同时将跳舞态续拍门槛回调至灵敏档 `0.032`（有放歌则持续跟拍直至音乐停止 2 秒后自动回正）。

### 5. 全链路诊断日志与电脑一键录制工具
- **固件语音与调研埋点**：在 `voice_cmd.cpp` 新增结构化 `[VOICE]` 诊断日志，完整记录每次 `HIT / REJECT / COOLDOWN / NO_MATCH` 时的词条、`prob` 得分、原始峰值 `raw_peak`、放大后峰值 `boost_peak` 与削波率 `clip%`；在 `research_client.cpp` 新增 `[RESEARCH]` 日志打印云端识别原话 `query`、TTS 来源 `tts` 与音频地址。
- **电脑端本地日志录制器**：新增 [tools/xiaoge_logger.py](../../tools/xiaoge_logger.py) 及双击启动脚本 [tools/start_logger.bat](../../tools/start_logger.bat)，自动识别 ESP32-S3 串口（不断电复位）、彩色高亮终端显示并按日落盘至本机 `.local/logs/xiaoge-YYYY-MM-DD.log`（`.local/` 已 gitignore，严保隐私不入库）。

### 6. 文档与项目协作规范
- 新建 [docs/voice-commands.md](../voice-commands.md)《陈小歌语音与交互指令手册》；
- 新建 [docs/troubleshooting.md](../troubleshooting.md)《陈小歌故障排查与日志诊断手册》（含一键录日志方法、6 大日志标签释义、声学削波指标与 7 大常见问题自查表）；
- 在仓库根目录新增 [AGENTS.md](../../AGENTS.md)，固化「任何实质性改动完成后必须同步更新变更记录与指令手册」的项目级强制规则。

---

## 验证与实测数据
- 拓竹 X2D 打印件实测：`5.05 mm` 乐高孔、`23.2 × 12.6 × 16.8 mm` MG90S 仓位、`9.6 × 6.5 mm` 穿线口与 Q 版小手臂装配均一次贴合；
- ESP-IDF 5.4 编译通过（App 分区剩余约 46%），烧录至 StackChan K151（`COM3`）并实测：
  - `cmds` 确认 32 条 MultiNet7 离线中文语音词条零解析错误；
  - `Unit 8Servos (0x25)` 在线（`L=ch0, R=ch1`），`arm mid` / 全套 `arm pose` / `cmd show` 动作丝滑完整；
  - 静默待机零误触，轻声唤醒、跳舞连拍、全双工播报打断就位。

---

## 回滚方式
- 固件回滚：使用 `git checkout` 回退至上一提交后在 `src/car-firmware` 执行 `idf.py build` 与 `esptool` 刷写 `0x20000`；
- 3D 模型回滚：在 `hardware/3d-models/generate_models.py` 恢复参数后运行 `python generate_models.py` 即可重新生成全部 STL。
