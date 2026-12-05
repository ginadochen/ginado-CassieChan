# 2026-11-24 · 安全加固：深度调研口令保护、锁死 Debug 接口与每日额度熔断

- **发布对象**：`zhihu-daily`（`https://zhihu.ginado.ai`）+ `car-firmware`（StackChan K151）
- **版本标识**：Worker Version ID `b7d50d52-62eb-4554-bfc3-acaa92412b65` / 固件 `xiaoge_car_firmware.bin`（`0x1be0f0`，55% 余量）
- **影响文件**：
  - `src/cloud-worker/src/worker.js`
  - `src/cloud-worker/src/html.js`
  - `src/car-firmware/main/local_config.example.h`
  - `src/car-firmware/main/config_loader.h`
  - `src/car-firmware/main/research_client.cpp`
  - `src/car-firmware/README.md`

---

## 核心改动

1. **锁死诊断遗留接口（`/api/debug`、`/audio/debug.mp3`）**
   - 全部要求与 `/api/refresh` 同权的 `X-Refresh-Key` 管理员鉴权（常量时间比对），未授权一律返回 `403`。
   - 清理 `step=envinfo` 对 `ZHIHU_ACCESS_SECRET` 长度与首尾字符的回显，仅返回布尔配置状态与每日配额上限。

2. **深度调研全链路口令保护（提问 + 历史记录 + 音频）**
   - 新增 Cloudflare Worker Secret `RESEARCH_KEY`（未配置时默认拒绝 `503`），保护 `POST /api/research`、`GET /api/research/list`、`GET /api/research/:id` 与 `GET/HEAD /audio/research/:id.mp3`。
   - 支持双鉴权通道：
     - 硬件固件 / API 客户端：请求头携带 `X-Api-Key`（或 `Authorization: Bearer`）；
     - 车机 / 手机浏览器：通过 `POST /api/research/auth` 验证口令后下发 30 天 `HttpOnly; Secure; SameSite=Lax` Cookie（`xiaoge_rk`），支持 `<audio>` 原生 Range 播放而不在 URL 暴露口令；支持 `POST /api/research/logout` 一键锁定。
   - `/audio/research/:id.mp3` 缓存头由 `public` 收紧为 `private, max-age=3600`，避免公共 CDN 缓存私有语音。
   - 收紧 `CORS`：`Access-Control-Allow-Origin` 由 `*` 改为 `https://zhihu.ginado.ai`。

3. **全站每日硬熔断 + 车机解锁体验 + K151 固件透传**
   - 在 KV 维护按北京时间切分的每日全站计数器 `quota:research:YYYY-MM-DD`（默认上限 `30` 次/天，可在 `RESEARCH_DAILY_LIMIT` 调整），在调用 Whisper / 知乎直答 / 豆包 3.0 TTS 前先扣减，超限返回 `429` 防止刷爆账单与 KV 写配额。
   - `/research/` 页面新增暗色毛玻璃口令解锁遮罩、今日用量徽标（`今日 X/30`）、右上角「锁定」按钮，并支持 `?k=<口令>` 专属书签一键解锁（进入后立即通过 `history.replaceState` 擦除地址栏参数）。
   - K151 固件在 `local_config.h`（已被 `.gitignore` 忽略）新增 `CAR_API_KEY`，`ResearchClient` 仅在请求同源 `CAR_API_BASE_URL` 时自动附带 `X-Api-Key` 请求头。

---

## 验证与实测数据（线上 `https://zhihu.ginado.ai`）

| 验证项 | 预期 | 实测结果 |
|---|---|---|
| 无鉴权 `GET /api/debug?step=envinfo` / `step=tts` | `403` | 通过（`HTTP 403`，CORS 仅 `https://zhihu.ginado.ai`） |
| 无口令 `GET /api/research/list` / `POST /api/research` / `HEAD /audio/research/*.mp3` | `401` | 通过（全部拦截返回 `HTTP 401`） |
| 错误口令 `POST /api/research/auth` | `401` | 通过（`HTTP 401`） |
| 正确口令 `POST /api/research/auth` | `200` + `HttpOnly; Secure` Cookie | 通过（`HTTP 200`，`quota={"used":0,"limit":30}`） |
| 带 `X-Api-Key` 拉取历史与音频 | `200` + `private` 缓存 | 通过（`HTTP 200`，`Cache-Control: private, max-age=3600`） |
| 公开页面 `GET /api/morning` | `200` | 通过（早报/周报公开访问不受影响） |
| K151 固件增量编译（ESP-IDF v5.4.4） | 零报错 | 通过（`xiaoge_car_firmware.bin` `0x1be0f0`，待重连 `COM3` 后 `app-flash`） |

---

## 配套 Cloudflare 免费边缘限流建议（Dashboard）

在 Cloudflare Dashboard → **Security → WAF → Rate limiting rules** 添加 1 条免费规则：
- 匹配条件：`Hostname equals zhihu.ginado.ai` 且 `URI Path starts with /api/research`
- 触发阈值：同一 IP 每 `10 seconds` 超过 `10` 次请求（或按套餐支持窗口设为 `1 minute` 内 `15` 次）→ 动作 `Block`。

---

## 回滚方式

- Worker 回滚：`npx wrangler rollback --config wrangler.local.toml`；
- 代码回滚：`git revert <本提交>`。
