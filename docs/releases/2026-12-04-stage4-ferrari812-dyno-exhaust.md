# 2026-12-04 · 阶段四：法拉利 812 GTS 真马力机 9 段 24-bit 无损立体声声浪引擎（方案 A + 方案 B 双端升级）

- **发布对象**：`car-firmware`（StackChan K151）+ `exhaust-bt-node`（M5Stack ATOM Lite）+ `tools`
- **影响文件**：
  - 新增 `tools/build_ferrari812_bank.py`（从 `.local/f812_sources/` 原始 48 kHz 立体声马力机与冷启动母带经 `soxr` 高精度重采样至 `44.1 kHz` 立体声，反拉斜率 De-chirp + 双声道同步相位锁定提取 9 段无缝循环层，输出 Web **24-bit 44.1 kHz 无损立体声 FLAC** 与 ATOM Lite **原生 44.1 kHz 立体声未压缩 16-bit PCM**）
  - 更新 `src/car-firmware/main/web/exhaust_cockpit.html`、`src/car-firmware/main/exhaust_web.cpp`、`src/car-firmware/main/CMakeLists.txt`、`src/car-firmware/main/exhaust_proto.h`（升级为 9 段 24-bit 44.1 kHz 无损立体声 FLAC 原生解码 + 32-bit Float 混音，排气阀门低通上限提至 `18.5 kHz` 完整保留高转金属空气感）
  - 新增 `src/exhaust-bt-node/partitions.csv` 并更新 `src/exhaust-bt-node/sdkconfig.defaults`、`src/exhaust-bt-node/main/exhaust_synth.h`、`src/exhaust-bt-node/main/exhaust_synth.cpp`（ATOM Lite 分区扩至 `3.5 MB` 并升级为原生 44.1 kHz 立体声未压缩 16-bit PCM 双声道独立滤波直推经典蓝牙 A2DP）
  - 更新 `.gitignore`（忽略本地生成的 `ferrari812_bank.js` 与 `ferrari812_bank.h`，保持公开仓库零第三方音频入库）

---

## 核心改动

1. **彻底淘汰 8-bit / 22 kHz 压缩切片，升级为 Forza 地平线 / FMOD Studio 同款「9 段真马力机全频立体声母带」**
   - 从同一段 20 秒纯净无旁白的法拉利 812 GTS 真车马力机 48 kHz 立体声连续拉转录音（`2380 → 8620 RPM`）中，提取 8 个密集立体声转速切片（`2440 / 3330 / 4360 / 5380 / 6400 / 7495 / 8230 / 8590 RPM`），叠加法拉利 812 真实立体声冷启动（`1.55s`）与 `1050 RPM` 真实怠速构成 9 段声浪库。
   - 每段均经双声道同步逆时间重采样（De-chirp 消除加速斜率漂移）+ 自相关波形相位锁合 + 等功率交叉拼接 + 立体声 RMS 响度拉齐；相邻转速层变调仅约 `±7%~13%`，彻底消除电子味与倍速发尖失真。
2. **方案 B（车机 / 手机浏览器网页座舱）真 24-bit 无损立体声 FLAC**
   - 直接采用 **24-bit / 44.1 kHz 无损立体声 FLAC**（`ferrari812_bank.js` 约 `948 KB`），彻底移除有损 4-bit IMA-ADPCM 压缩底噪；浏览器经原生 `decodeAudioData` 解码为 32-bit Float 立体声 `AudioBuffer` 并行恒功率混音，排气阀门低通开放至 `18.5 kHz` 完整还原 `11~18 kHz` 高转金属泛音。
3. **方案 A（M5Stack ATOM Lite 经典蓝牙 A2DP 副卡）原生 44.1 kHz 立体声无压缩直推**
   - 新增自定义分区表 `partitions.csv`（`factory` 分区扩至 `3.5 MB`），直接驻留 **原生 44.1 kHz 立体声未压缩 16-bit PCM**（`663.8 KB`，与经典蓝牙 A2DP 44.1 kHz / 16-bit 1:1 零重采样匹配），升级双声道独立低通与低音滤波（上限 `17.5 kHz`），兼容既有无线语音桥接 `voice_stream`。

---

## 验证与实测数据

| 验证项 | 结果 | 实测现象 / 指标 |
|---|---|---|
| 9 段法拉利 812 模拟全油门/换挡/收油实听验收 | 通过 | 14 秒冷启动 → 1/2/3 档 8900 转升档 → 收油滑行实听验收，全程音色连贯无接缝、无高转电子味 |
| `src/car-firmware` 编译（ESP-IDF v5.4.4） | 通过 | `xiaoge_car_firmware.bin` `3.42 MB`（`0x342440`，`3.875 MB` 分区剩余 `16%` / `646 KB`），内嵌 24-bit 立体声 FLAC 声浪库 |
| `src/exhaust-bt-node` 编译（ESP-IDF v5.4.4） | 通过 | `xiaoge_exhaust_bt_node.bin` `2.16 MB`（`0x20fe90`，`3.5 MB` 分区剩余 `41%` / `1.50 MB`），零报错 |

---

## 已知观察 / 待跟进

- 如需继续为其他车型（如兰博基尼 V10 / 保时捷 GT3 水平对置）制作同水准声浪，只需将纯净马力机拉转录音放入 `.local/` 并复用 `tools/build_ferrari812_bank.py` 流程即可扩展。
- 本次未变更语音唤醒词或 MultiNet7 指令列表，`docs/voice-commands.md` 保持一致。

---

## 回滚方式

- 代码回滚：`git checkout <上一个commit> -- src/car-firmware/ src/exhaust-bt-node/ tools/build_ferrari812_bank.py .gitignore`。
- 重新烧录回滚后的 `car-firmware` 与 `exhaust-bt-node`（注意 `exhaust-bt-node` 变更了分区表，回滚或升级均建议使用 `idf.py -p COMx flash` 完整烧录）。
