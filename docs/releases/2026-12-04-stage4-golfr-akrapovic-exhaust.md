# 2026-12-04 · 阶段四：第 4 声浪替换为大众高尔夫 R（天蝎排气 7 段 24-bit 无损立体声 + DSG 放炮）

- **发布对象**：`car-firmware`（StackChan K151）+ `exhaust-bt-node`（M5Stack ATOM Lite）+ `tools`
- **影响文件**：
  - 新增 `tools/build_golfr_bank.py`（从 `.local/golfr_sources/` 原始立体声高尔夫 7.5R / 8R 天蝎排气纯声浪母带经 `soxr` 重采样至 `44.1 kHz` 立体声，反拉斜率 De-chirp + 双声道相位锁定提取 7 段全油门无缝循环层 + 实车冷启动 + 实车回火放炮，生成 Web **24-bit 44.1 kHz 无损立体声 FLAC** 与 ATOM Lite **原生 44.1 kHz 立体声未压缩 16-bit PCM**）
  - 更新 `tools/pack_engine_samples.py`（移除已由高精度多段库替代的旧 `laferrari_*`、`ferrari812_high` 与 `ls3_*` 采样，保留 V8 组合与涡轮泄压辅助采样，释放 K151 约 `108 KB` 与 ATOM Lite 约 `100 KB` 空间）
  - 更新 `src/car-firmware/main/web/exhaust_cockpit.html`、`src/car-firmware/main/exhaust_web.cpp`、`src/car-firmware/main/CMakeLists.txt`、`src/car-firmware/main/exhaust_proto.h`、`src/car-firmware/main/combat_engine.cpp`（将第 4 槽位由科尔维特 LS3 替换为大众高尔夫 R 天蝎排气，多段 24-bit 无损立体声引擎通用化同时支撑 0 号法拉利 812 与 3 号高尔夫 R，并开放 `/golfr_bank.js` 路由）
  - 更新 `src/exhaust-bt-node/main/exhaust_synth.cpp`（通用化双声道 44.1 kHz 16-bit 多段声浪回放，同时支持法拉利 812 9 段与高尔夫 R 7 段无压缩立体声 + 天蝎冷启动/放炮 + 涡轮泄压）
  - 更新 `.gitignore`（忽略本地生成的 `golfr_bank.js` 与 `golfr_bank.h`，保持公开仓库零第三方音频入库）

---

## 核心改动

1. **高尔夫 R（EA888 2.0T + Akrapovič 天蝎排气）7 段全油门立体声母带**
   - 精选 7 段实车近场全油门立体声转速层（`1110 / 2010 / 2850 / 3960 / 4755 / 5325 / 5720 RPM`，覆盖 `880~6800 RPM` 红线区），叠加高尔夫 R 真实马达点火冷启动轰鸣（`1.20s`）与清脆天蝎排气爆裂回火切片（`0.19s`）。
   - 方案 B 网页驾驶舱内嵌 **24-bit / 44.1 kHz 无损立体声 FLAC**（`golfr_bank.js` `695.7 KB`），配合 32-bit Float 混音、微弱涡轮起压哨声与 DSG 换挡断油回火及 4 连发收油放炮。
   - 方案 A ATOM Lite 内嵌 **原生 44.1 kHz 立体声未压缩 16-bit PCM**（`golfr_bank.h` `470.9 KB`），双声道独立滤波（低通上限 `17.5 kHz`）直推经典蓝牙 A2DP。
2. **精简冗余旧采样，无需改动 K151 分区表**
   - 清理 `exhaust_samples.js` 与 `engine_samples_real.h` 中已被 24-bit/16-bit 多段库替代的旧采样后，K151 在既有 `3.875 MB` app 分区内同时完整容纳法拉利 812（9 段 24-bit FLAC）与高尔夫 R（7 段 24-bit FLAC）。

---

## 验证与实测数据

| 验证项 | 结果 | 实测现象 / 指标 |
|---|---|---|
| 高尔夫 R 7 段全油门/DSG 换挡/收油放炮实听验收 | 通过 | 9.5 秒冷启动 → 1/2/3 档全油门 6800 转 DSG 换挡 → 收油 4 连发天蝎放炮实听验收，全程音色连贯无接缝、无周期抖动 |
| `src/car-firmware` 编译（ESP-IDF v5.4.4） | 通过 | `xiaoge_car_firmware.bin` `3.84 MB`（`0x3d6e20`，`3.875 MB` 分区剩余 `1%` / `37.3 KB`），零报错 |
| `src/exhaust-bt-node` 编译（ESP-IDF v5.4.4） | 通过 | `xiaoge_exhaust_bt_node.bin` `2.45 MB`（`0x272810`，`3.5 MB` 分区剩余 `30%` / `1.05 MB`），零报错 |

---

## 已知观察 / 待跟进

- K151 `factory` 分区当前剩余 `37.3 KB`（`1%`），后续若要继续在 K151 本地新增第 3 台 24-bit FLAC 车型（如 LFA V10 / 保时捷 911 GT3 / AMG V8），建议将 `src/car-firmware/partitions.csv` 的 `factory` 分区从 `3.875 MB` 扩充（CoreS3 具备 16 MB Flash，空间充裕）或改用 16-bit 无损 FLAC（单车仅约 `430 KB`）。
- 本次未变更语音唤醒词或 MultiNet7 指令列表，`docs/voice-commands.md` 保持一致。

---

## 回滚方式

- 代码回滚：`git checkout <上一个commit> -- src/car-firmware/ src/exhaust-bt-node/ tools/pack_engine_samples.py tools/build_golfr_bank.py .gitignore`。
- 重新执行 `python tools/pack_engine_samples.py` 并重新编译烧录 `car-firmware` 与 `exhaust-bt-node`。
