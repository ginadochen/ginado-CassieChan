# 2026-12-02 · 阶段三：仓库瘦身、无用依赖清理与文档对齐

- **发布对象**：全仓库（`src/cloud-worker`、`hardware/3d-models`、根目录与本地工作区）
- **影响文件**：
  - 删除无用依赖与冗余文件：`src/cloud-worker/package.json`、`src/cloud-worker/package-lock.json`、`config.example.json`、`hardware/3d-models/stl/cowboy_hat_band.3mf`、`src/.gitkeep`、`tools/.gitkeep`、`assets/.gitkeep`、`docs/images/.gitkeep`
  - 移除早期桌宠/本地脚本遗留目录：`src/qwen-bridge/`、`src/morning-news/`、`src/creator-analytics/`
  - 清理本地忽略目录缓存与废弃上游仓库（约 2.55 GB）：`.qoder-input-images/`、`.wrangler/`、`.local/xiaozhi-esp32-server-main/`、`.local/stackchan-claude-bridge/`、`.local/opus/`、`.local/StackChan/`、`.local/StackChan-BSP/`、`.local/tools/M5Burner-v3-beta-win-x64.zip`、`.local/releases/stackchan-xiaozhi-v1.0.0-merged.bin` 及音频剪辑中间文件
  - 更新文档与规则：[README.md](../../README.md)、[src/cloud-worker/README.md](../../src/cloud-worker/README.md)、[.gitignore](../../.gitignore)、[docs/releases/README.md](./README.md)

---

## 核心改动

1. **移除未使用开源依赖**：`src/cloud-worker/src/worker.js` 未引用 `ws`，移除 `package.json`、`package-lock.json` 及 `node_modules/`，Cloudflare Worker 保持零外部 npm 运行时依赖。
2. **清理仓库冗余与早期遗留模块**：删除早已被自研 `car-firmware` 与 `cloud-worker` 取代的 `qwen-bridge`、`morning-news`、`creator-analytics`、未使用的 `config.example.json`、旧版切片 `cowboy_hat_band.3mf` 与多余 `.gitkeep`。
3. **释放本地磁盘空间**：清除对话截图缓存与已弃用的小智服务端/参考仓库（约 2.55 GB），完整保留 `car-firmware`/`exhaust-bt-node` 构建目录、`managed_components/`、`drivers/`、原机出厂固件备份 `factory-firmware-backup.bin` 及声浪采样源 `Rc_Engine_Sound_ESP32` + `ferrari812_high.wav`。
4. **文档同步**：更新根目录 `README.md`、`src/cloud-worker/README.md` 与 `.gitignore`，与当前车宠主线结构保持一致。

---

## 验证与实测数据

- 核查 `src/car-firmware/main/idf_component.yml`（4 个直接组件）与 `src/car-firmware/main/drivers/`（`py32` / `si12t` / `ftservo` / `bmi270`）全部在代码中实际使用，未误删任何在用依赖；
- 核查 `src/car-firmware/build/`、`src/exhaust-bt-node/build/`、`bp/`、`.local/releases/factory-firmware-backup.bin`、`.local/Rc_Engine_Sound_ESP32/`、`.local/ferrari812_high.wav` 均完好保留；
- `git status` 检查变更清晰、无敏感凭证暴露。

---

## 回滚方式

- Git 已跟踪文件（如 `src/qwen-bridge/`、`src/morning-news/`、`src/creator-analytics/`、`config.example.json` 等）均可通过 `git checkout HEAD -- <path>` 从历史提交恢复；
- 本地忽略的参考上游仓库如有需要，可随时从对应 GitHub 上游重新 clone 至 `.local/`。
