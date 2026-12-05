# 2026-11-24 · 阶段一：云端深度调研上线与三合一车载站点升级

- **发布对象**：`zhihu-daily`（`https://zhihu.ginado.ai`）
- **版本标识**：Cloudflare Worker Version ID `46e7e5a4-4257-4bc2-b31a-837ab4ac9166`
- **构建产物**：Upload `155.99 KiB`（gzip `56.15 KiB`），Startup `13 ms`
- **主要变更文件**：
  - `src/cloud-worker/src/worker.js`
  - `src/cloud-worker/src/html.js`
  - `src/cloud-worker/wrangler.toml`（清理重复的 `[ai]` 配置块）

---

## 核心改动

1. **新增随车深度调研后端接口**
   - `POST /api/research`：同时支持 JSON 文字（`{ query }`）、`multipart/form-data` 音频与二进制音频直传；收到音频时调用 Workers AI Whisper 转写中文，复用 `zhida-fast-1p5` 一次产出「口语播报稿 + 图文结论卡（核心结论与要点）」，复用 EdgeTTS 合成 MP3 并持久化至 `REPORTS` KV，返回标准 REST JSON `{ id, query, summary, points, speech, audioUrl, createdAt }`。
   - `GET /api/research/list`：倒序返回近期调研历史卡片列表（支持 `limit` / `offset` 分页，索引上限 50 条）。
   - `GET /api/research/:id` & `GET /audio/research/:id.mp3`：单条详情与调研 MP3 音频接口（带 `Content-Type: audio/mpeg`、`Cache-Control: public, max-age=86400, immutable`、`Content-Length` 与 `Range` 206 分片响应，同时为早报/周报 MP3 补充 `Range` 支持）。
   - **限流与防超时兜底**：单条提问上限 200 字、音频上限 4 MB、播报稿上限 650 字；按 IP 内存滑动窗口限流（10 次/分钟）；Whisper / 知乎直答 / TTS 异常均返回明确中文错误与阶段标识。

2. **升级为三合一车载知乎音频站**
   - 顶部打通「知乎早报 `/`」「创作周报 `/creator/`」「深度调研 `/research/`」三合一导航与播放列表切换。
   - 新增 `GET /research/` 随车深度调研页：支持文字提问、一键示例问题、浏览器录音提问（`MediaRecorder`）、大号播控台、图文结论卡与历史卡片流。
   - 理想 L8 副驾屏常驻优化：全站三页增加 `visibilitychange` / `focus` 切回前台自动同步最新数据，放大车内盲操友好的高对比度播放/暂停主按钮。

---

## 线上端到端自测结果

| 测试项 | 结果 | 实测指标 |
|---|---|---|
| `GET /`、`/creator/`、`/research/` | 通过 | HTTP 200，三合一导航与 `visibilitychange` 完整 |
| `GET /audio/morning.mp3`（Range） | 通过 | HTTP 206，`bytes 0-1023/737280` |
| `POST /api/research`（空文本校验） | 通过 | HTTP 400，返回清晰错误提示 |
| `POST /api/research`（文字提问） | 通过 | HTTP 200，总耗时 **13.08s**，`id: r_mwu1ajye_6eb0d4`，4 条要点 + 284 字口语稿 |
| `GET /api/research/list` | 通过 | HTTP 200，最新记录倒序置顶 |
| `GET /audio/research/r_mwu1ajye_6eb0d4.mp3` | 通过 | HTTP 200（**344,016 字节 / 约 57 秒**），Range 请求返回 HTTP 206 |
| `POST /api/research`（音频 + Whisper） | 通过 | HTTP 200，总耗时 **14.37s**，`id: r_mwu1awwi_8a305d` |

---

## 已知观察与待跟进

- **Whisper 中文专有名词精度**：Workers AI Whisper 仅增加约 1.3s 开销，但对「L8 / 智驾」等车圈专有名词存在轻微同音误差（如「艾奥8 / 制驾」）。待实车手机热点测速完成后，结合延迟与识别率决定阶段二固件 `API_BASE_URL` 留在 Cloudflare 还是切换至国内自有服务器。
- **实车基线待回填（理想 L8）**：
  - [ ] iPhone 快捷指令蓝牙直连播早报（`https://zhihu.ginado.ai/audio/morning.mp3`）：待测
  - [ ] 理想 L8 副驾屏书签常驻 + 切回前台自动刷新：待测
  - [ ] 车内手机热点 `/api/research` 实测耗时（文字 / 语音）：待测

---

## 回滚方式

1. **云端秒级回滚**：在 Cloudflare Dashboard → Workers & Pages → `zhihu-daily` → Deployments 中直接回切至 `46e7e5a4-4257-4bc2-b31a-837ab4ac9166` 之前的上一版本。
2. **代码回滚重部署**：`git checkout <上一个commit> -- src/cloud-worker/` 后执行 `npx.cmd wrangler deploy -c wrangler.local.toml`。
