# 2026-12-04 · 阶段四：修复网页声浪座舱（`exhaust_cockpit.html`）冷启动轰鸣与高怠速交接状态机

- **发布对象**：`car-firmware`（StackChan K151 方案 B 网页声浪座舱）
- **版本标识**：工作区本地演进版（基于阶段四四车 24-bit 无损立体声声浪矩阵）
- **影响文件**：
  - 更新 `src/car-firmware/main/web/exhaust_cockpit.html`（重构冷启动独立音频总线与限幅器、四阶段启动状态机、四车怠速基频对齐、40ms 切车平滑淡出及单次触发去重；未改动 `*_bank.js` 采样库与 C++ 固件代码）
  - 新增 `docs/releases/2026-12-04-stage4-exhaust-start-roar-fix.md`
  - 更新 `docs/releases/README.md`

---

## 核心改动

1. **独立冷启动总线（`startBus`）与末级砖墙限幅器（`DynamicsCompressorNode`）**
   - 新增 `this.startBus`（`GainNode`），冷启动采样直连 `startSrc → startGain → startBus → limiter → destination`，完全绕过 `bassShelf`（避免 `+7dB` 低频搁架把起动机低频糊成一团）、`valveLp` 与 `masterGain`。
   - 启动声增益仅在 `startBus` 乘一次 `this.volume`（包络节点保持归一化），彻底消除音量双重相乘与旧版 `startDuck = 0.30` 压低 `masterGain` 导致的 `0.95s` 处 `+10dB` 突跳。
   - 在 `masterGain` 与 `startBus` 汇合处接入 `DynamicsCompressorNode` 限幅器（`threshold = -3`、`knee = 0`、`ratio = 20`、`attack = 0.002`、`release = 0.12`），并对 `> +7dB` 极限低音增益做前级动态余量补偿，确保 `100%` 音量 + `+16dB` 低音 + 地板油回火放炮叠加时不削波破音。

2. **四阶段冷启动状态机（`off | crank | handover | run`）替代 `startMaskUntil / startDuck`**
   - **`crank`（起动机与初爆独奏）**：进入冷启动时将全部多段循环与 `auxGain` 置 `0`（不压低 `masterGain`），`update()` 在 `crank` 阶段保持循环静音并直接返回；本地 `35ms` 物理模拟在 `crank` 阶段忽略油门踏板输入。
   - **`handover`（等功率交接，`tHand = startT0 + max(0.3, startDur - 0.35)`）**：启动采样在最后 `0.35s` 按余弦等功率曲线（`setValueCurveAtTime`）平滑淡出，多段循环按互补正弦等功率曲线同步淡入；虚拟转速同步拉升至高怠速 `idle × 1.4`；若在 `handover` 阶段踩下油门，立即提前结束高怠速衰减并切入正常拉转逻辑。
   - **`run`（高怠速与排气阀门回落）**：自 `tHand` 起 `3s` 内，虚拟转速 `rpmEff` 按 `idle + (idle × 0.4) × exp(-(now - tHand) / 1.5)` 与外部转速取较大值自然回落至热车怠速；同时 `valveLp` 截止频率从全开 `onLoadCutoff`（`17.5~18.5 kHz`）按时间常数 `1.2s` 指数回落至常态开度，还原实车冷启动开阀轰鸣后缓关阀门的声学过程。
   - **重触发与防抖保护**：`playStartRoar()` 内置 `1.2s` 同车防抖（连点「重新冷启动」不叠音）；若防抖期后或切车时上一段 `startSrc` 仍在播放，先做 `40ms` 线性淡出并停止，再无缝启动新采样。

3. **修正四车怠速音调对齐与低转倍率兜底**
   - 将 `CAR_SPECS` 的 `idle` 与各车 24-bit FLAC 音色库第 0 段采样转速严格对齐：法拉利 812 GTS `1050 RPM`、保时捷 911 GT3 `1320 RPM`（原 `1000`）、奔驰 AMG V8 `1100 RPM`（原 `820`）、大众高尔夫 R `1110 RPM`（原 `880`），消除交接瞬间约 `24%` 的音调骤降。
   - 多段交叉淡化新增兜底：当 `rpmEff <= bands[0].rpm`（如 WebSocket 模式下接收固件低怠速帧）时，第 0 段 `playbackRate` 锁定为 `1.0`。
   - 页面初始 `state.rpm`、切车重置与待机更新全部改为从 `CAR_SPECS[profile].idle` 动态读取。

4. **切车无爆音淡出（`stopAllLoops`）与全入口去重**
   - `stopAllLoops()` 改为对旧循环增益节点执行 `setTargetAtTime(0, now, 0.010)`（约 `40ms` 衰减逾 `98%`），于 `ctx.currentTime + 0.06` 停止并在 `onended` 断开连接；新车型循环立即创建无需阻塞等待。
   - 梳理首次异步 FLAC 解码完成、车型卡片点击、战斗模式开关、重新冷启动按钮与 WebSocket `ev & 1` 全部入口：通过 `pendingIgnition` 保证解码未完成时首次点火仅在解码完成后响一次；WS 收到固件切车且同帧携带 `ev & 1` 时自动清除重复点火位，确保「一次动作只出一次启动声」。

---

## 验证与实测数据

通过本地 Chrome 打开 `src/car-firmware/main/web/exhaust_cockpit.html` 挂载双路 `AnalyserNode`（分别监测 `masterGain` 循环总线与 `limiter` 最终输出）对全部 4 台车进行实测：

| 验证项 | 结果 | 实测指标 |
|---|---|---|
| 四车 `crank` 阶段起动机纯净度与油门屏蔽 | 通过 | 四车 `crank` 期间 `bands[0].gain = 0`、`auxGain = 0`，踏板按下时 `state.thr = 0` 被完全忽略，无怠速底噪混叠 |
| 四车高怠速冲起回落、阀门开闭与怠速音调锁定 | 通过 | 812（`1468 → 1050 RPM`，阀门 `18500 → 3400 Hz`）、GT3（`1834 → 1320 RPM`，阀门 `18490 → 3600 Hz`）、AMG V8（`1537 → 1100 RPM`，阀门 `17451 → 2400 Hz`）、Golf R（`1548 → 1110 RPM`，阀门 `17950 → 2600 Hz`），回落稳态 `bands[0].playbackRate` 全部精确为 `1.0` |
| `handover` 阶段踩油门提前接管 | 通过 | `handover` 期间踩下踏板立即将 `highIdleActive` 置 `false`、切入 `run` 并正常爬升转速 |
| 连点「重新冷启动」防抖与冷却后重触发 | 通过 | `600ms` 内连点 6 次仅触发 `1` 次启动采样；等待 `> 1.2s` 后再次点击先 `40ms` 淡出旧源再干净重触发 |
| 快速连续切车（`0 → 1 → 2 → 3 → 0`） | 通过 | 全程相邻采样最大差分 `0.375`（正常连续波形斜率），零咔哒爆音 |
| 极限工况（音量 `100%` + 低音 `+16dB` + 地板油 + 手动放炮） | 通过 | 限幅器最大增益衰减 `-6.78 dB`，最终输出最大绝对幅值 `0.9931 < 1.0`，零削波破音 |
| WS 同帧切车 + `ev & 1` 去重与低转兜底 | 通过 | 模拟固件下发 `{a:1, p:2, rpm:820, ev:1}` 仅触发 `1` 次启动声；`820 RPM < 1100 RPM` 时第 0 段 `playbackRate` 稳定锁在 `1.0` |
| 浏览器控制台异常与告警检查 | 通过 | `0` 报错、`0` 警告 |

---

## 已知观察 / 待跟进

- 如需将更新后的 `exhaust_cockpit.html` 固化进 K151 板载 HTTP 服务，重新编译并刷入应用分区（`idf.py app-flash`，分区表未变无需全擦）即可生效。
- 本次未涉及语音唤醒词与语音指令变更，`docs/voice-commands.md` 无需改动。

---

## 回滚方式

- 执行 `git checkout HEAD -- src/car-firmware/main/web/exhaust_cockpit.html`（或恢复上一版本备份文件），若已刷入 K151 则重新执行 `idf.py app-flash` 即可回滚。
