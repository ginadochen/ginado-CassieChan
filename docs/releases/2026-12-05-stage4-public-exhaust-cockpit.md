# 2026-12-05 · 阶段四：公开免密开放云端战斗声浪座舱（`/exhaust/`）与去品牌顶栏更新

- **发布对象**：`src/cloud-aliyun`（`https://car.ginado.ai`）
- **版本标识**：`cloud-aliyun v1.2.2`（FC `xiaoge-car-brain` 代码包 `1.90 MB`，`lastModifiedTime: 2026-12-05T15:34:59Z`）
- **影响文件**：
  - [src/cloud-aliyun/src/app.js](../../src/cloud-aliyun/src/app.js)（移除 `/exhaust/` 与 `/exhaust/*.js` 的登录鉴权门槛，改为 `public, no-cache` / `public, max-age=86400` 公开可缓存直出；`/research/` 与 `/api/research*`、`/audio/research/*` 维持原有 `CAR_PIN` / `RESEARCH_KEY` 严格鉴权）
  - [src/cloud-aliyun/src/html.js](../../src/cloud-aliyun/src/html.js)（顶栏左上角展示文案统一简化为 `陈小歌`，移除旧版未注册品牌名称）
  - [src/cloud-aliyun/test/smoke.test.mjs](../../src/cloud-aliyun/test/smoke.test.mjs)（更新冒烟测试：校验 `/exhaust/` 及音频 JS 免密 200 + Gzip/ETag 304，同时校验深度调研仍强制需要 `CAR_PIN` / `RESEARCH_KEY`）
  - 新增/更新 `docs/releases/2026-12-05-stage4-public-exhaust-cockpit.md`、更新 [docs/releases/README.md](./README.md)

---

## 核心改动

1. **云端「战斗声浪」免密公开试听（配合知乎黑客松评委与公众体验）**
   - `/exhaust/` 与 5 个白名单 24-bit FLAC 采样脚本（`ferrari812_bank.js`、`gt3_bank.js`、`amgv8_bank.js`、`golfr_bank.js`、`exhaust_samples.js`）不再要求 `CAR_PIN` 登录，评委或访客打开 `https://car.ginado.ai` 点击顶栏「战斗声浪」即可直接在线试听。
   - 保留 `EXHAUST_JS_FILES` 严格文件名白名单、进程内 Gzip 预压缩（整包约 `1.81 MB`）、`ETag` `304` 协商缓存、`public, max-age=86400` 浏览器缓存及 `ALLOWED_HOSTS` 域名白名单。
2. **「深度调研」与管理接口安全边界不变**
   - `/api/research`、`/api/research/list`、`/api/research/:id`、`/audio/research/:id.mp3` 依然严格校验 `CAR_PIN`（6 位车机 PIN Cookie）或 `RESEARCH_KEY`，并保留单 IP 限流与每日 30 次全局熔断；
   - `/api/debug`、`/api/refresh`、`/audio/debug.mp3` 仍严格校验 `REFRESH_KEY`。
3. **移除网页顶栏未注册品牌名**
   - 将 `src/cloud-aliyun/src/html.js` 顶栏左上角展示文案统一简化为 `陈小歌`，并重新部署至香港 FC。

---

## 验证与实测数据

| 验证项 | 结果 | 实测现象 / 指标 |
|---|---|---|
| 本地冒烟测试 `node src/cloud-aliyun/test/smoke.test.mjs` | 通过 | `/exhaust/` 与 `/exhaust/exhaust_samples.js` 未登录 `200` + `gzip` + `304`；`/api/research/list` 未登录 `401`、正确 `CAR_PIN` 解锁 `200` |
| 香港 FC 一键部署 `node src/cloud-aliyun/scripts/deploy.mjs` | 通过 | `xiaoge-fc.zip` `1.90 MB`（`1,990,665 bytes`），推送至香港 FC `xiaoge-car-brain` 成功 |
| 线上实测（`https://car.ginado.ai`） | 通过 | 未登录 `GET /exhaust/` 返回 `200`、`GET /exhaust/ferrari812_bank.js` 返回 `200`、`GET /api/research/list` 返回 `401`；页面顶栏已验证显示 `陈小歌` 且无旧品牌字样 |

---

## 已知观察 / 待跟进

- 战斗声浪为纯前端 WebAudio 本地解码合成，不调用任何付费大模型/ASR/TTS 接口，无密钥或隐私泄露风险；仅需关注公网大流量访问情况（已启用 Gzip + 24h 浏览器缓存 + ETag 304）。
- 本次未变更固件语音指令，`docs/voice-commands.md` 保持一致。

---

## 回滚方式

- 如赛后希望恢复 `/exhaust/` 的 6 位 PIN 保护，执行 `git checkout HEAD~1 -- src/cloud-aliyun/src/app.js src/cloud-aliyun/test/smoke.test.mjs` 后重跑 `node src/cloud-aliyun/scripts/deploy.mjs` 即可（`exhaustAuthPage` 模板仍完整保留在 `src/cloud-aliyun/src/html.js` 中）。
