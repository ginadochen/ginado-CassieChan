# 2026-12-04 · 阶段四：四大天王全 24-bit 无损立体声声浪矩阵（812 + 911 GT3 + AMG V8 + 高尔夫 R）

- **发布对象**：`car-firmware`（StackChan K151）+ `exhaust-bt-node`（M5Stack ATOM Lite）+ `tools`
- **影响文件**：
  - 新增 `tools/build_gt3_bank.py`（提取保时捷 992 GT3 4.0L 水平对置六缸 + Akrapovič 天蝎排气 19 秒连续马力机 9000 转母带，输出 8 段 **24-bit 44.1 kHz 立体声无损 FLAC** `gt3_bank.js` 与 **原生 44.1 kHz 立体声 16-bit PCM** `gt3_bank.h`）
  - 新增 `tools/build_amgv8_bank.py`（提取奔驰 AMG C63 S / GT V8 实车全油门母带与机关枪式回火放炮，输出 7 段 **24-bit 44.1 kHz 立体声无损 FLAC** `amgv8_bank.js` 与 **原生 44.1 kHz 立体声 16-bit PCM** `amgv8_bank.h`）
  - 更新 `tools/pack_engine_samples.py`（完全淘汰旧 8-bit V8 采样，仅保留 `22.5 KB` 涡轮起压/泄压辅助音效）
  - 更新 `src/car-firmware/partitions.csv`（充分利用 CoreS3 16 MB Flash，将 `factory` 分区从 `3.875 MB` 扩至 `7.875 MB` / `0x7E0000`，`model` SPIFFS 分区顺延至 `0x800000` / `6 MB`）
  - 更新 `src/car-firmware/main/web/exhaust_cockpit.html`、`src/car-firmware/main/exhaust_web.cpp`、`src/car-firmware/main/CMakeLists.txt`、`src/car-firmware/main/exhaust_proto.h`、`src/car-firmware/main/combat_engine.cpp`（全 4 槽位统一接入 24-bit 44.1 kHz 立体声无损 FLAC 多段引擎并按实车红线标定转速/放炮策略）
  - 更新 `src/exhaust-bt-node/main/exhaust_synth.cpp`（全 4 槽位统一接入原生 44.1 kHz 立体声未压缩 16-bit PCM 多段回放 + 双声道独立滤波）
  - 更新 `.gitignore`（忽略本地生成的 `gt3_bank.*` 与 `amgv8_bank.*`）

---

## 核心改动

1. **终极四大名车声浪阵容（双端彻底告别 8-bit / 22 kHz 旧采样）**
   - **① 法拉利 812 GTS（6.5L 自吸 V12 · 8900 转）**：9 段真马力机（Web 24-bit FLAC `948.2 KB` / ATOM Lite 16-bit 立体声 PCM `663.8 KB`）。
   - **② 保时捷 911 GT3（4.0L 水平对置六缸 · 9000 转）**：8 段 992 GT3 天蝎排气真马力机连续拉转母带（`1320~8600 RPM`，Web 24-bit FLAC `552.4 KB` / ATOM Lite 16-bit 立体声 PCM `418.5 KB`），完整还原 9000 转勒芒赛车式精密电锯高转尖啸与 PDK 换挡爆音。
   - **③ 奔驰 AMG C63 / GT V8（4.0T / 6.2L 暴力 V8 · 7000 转）**：7 段实车全油门 V8 母带 + 标志性 C63 冷启动轰鸣 + AMG 机关枪式 3 连发收油放炮（`1100~6340 RPM`，Web 24-bit FLAC `656.2 KB` / ATOM Lite 16-bit 立体声 PCM `393.6 KB`）。
   - **④ 大众高尔夫 R 天蝎排气（EA888 2.0T · 6800 转）**：7 段实车近场全油门母带 + DSG 换挡回火 + 4 连发清脆收油放炮（Web 24-bit FLAC `695.7 KB` / ATOM Lite 16-bit 立体声 PCM `470.9 KB`）。
2. **K151 16 MB Flash 分区扩容**
   - `factory` 应用分区扩至 `0x7E0000`（`7.875 MB`），`model`（ESP-SR 语音模型）顺延至 `0x800000`（`6 MB`，固件通过分区标签 `"model"` 动态寻址无硬编码），装下全部 4 台 24-bit 无损立体声 FLAC 后仍剩余 `38%`（`2.97 MB`）空间。

---

## 验证与实测数据

| 验证项 | 结果 | 实测现象 / 指标 |
|---|---|---|
| 保时捷 911 GT3 8 段（9000 转）与奔驰 AMG V8 7 段实听验收 | 通过 | 分别渲染 10 秒级冷启动 → 1/2/3 档全油门升档 → 收油放炮实听验收，全程音色连贯无接缝，GT3 高转电锯感与 AMG 低吼/炮声还原度高 |
| `src/car-firmware` 编译（ESP-IDF v5.4.4） | 通过 | `xiaoge_car_firmware.bin` `4.91 MB`（`0x4e87e0`，`7.875 MB` 分区剩余 `38%` / `2.97 MB`），零报错 |
| `src/exhaust-bt-node` 编译（ESP-IDF v5.4.4） | 通过 | `xiaoge_exhaust_bt_node.bin` `3.15 MB`（`0x327ac0`，`3.50 MB` 分区剩余 `10%` / `353 KB`），零报错 |

---

## 烧录与回滚提示

- **K151 烧录必读**：因本次调整了 `src/car-firmware/partitions.csv`（`model` 分区移至 `0x800000`），升级刷机务必执行完整烧录 `idf.py -p COM3 flash`（让新分区表、固件与 `srmodels.bin` 同步写入），切勿仅刷 `app-flash`。
- **ATOM Lite 烧录**：分区表未变（仍为 `3.5 MB`），首次刷入建议完整 `idf.py -p COMx flash`。
- **语音指令**：本次未变更语音唤醒词或 MultiNet7 指令列表，`docs/voice-commands.md` 保持一致。
- **回滚方式**：`git checkout <上一个commit> -- src/car-firmware/ src/exhaust-bt-node/ tools/ .gitignore` 后重跑打包脚本并完整烧录。
