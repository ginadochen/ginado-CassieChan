# 2026-12-04 · 阶段四：香港云端上线四车 24-bit 战斗声浪座舱（`/exhaust/`）与车机 6 位 PIN 九宫格解锁

- **发布对象**：`src/cloud-aliyun`（`https://car.ginado.ai/exhaust/`）+ `car-firmware`（网页座舱云端模式兼容）
- **版本标识**：`cloud-aliyun v1.2.0`（FC `xiaoge-car-brain` 代码包 `1.90 MB`）
- **影响文件**：
  - 更新 `src/car-firmware/main/web/exhaust_cockpit.html`（非局域网域名下自动跳过 `/ws/exhaust` 轮询，进入「云端无损试听模式」）
  - 更新 `src/cloud-aliyun/src/html.js`（全站顶栏升级为 4 栏新增「战斗声浪」入口；新增大号触控 0–9 九宫格 6 位 PIN 解锁页 `exhaustAuthPage` 与座舱顶栏注入）
  - 更新 `src/cloud-aliyun/src/app.js`（新增 `/exhaust`、`/exhaust/` 与 5 个采样脚本 `/exhaust/*.js` 鉴权 + 内存 Gzip + ETag `304` 路由；新增 `CAR_PIN` 校验、HMAC 会话令牌、`365 天` Cookie 与 `8 次/分钟` 单 IP 防爆破限流）
  - 更新 `src/cloud-aliyun/scripts/deploy.mjs`（临时目录自动暂存并打包 `src/car-firmware/main/web/` 下的 6 个声浪资源至 `xiaoge-fc.zip`，不污染 Git）
  - 更新 `src/cloud-aliyun/scripts/sync-env.mjs`（支持将 `.env.local` 中的 `CAR_PIN` 同步至香港 FC）
  - 更新 `src/cloud-aliyun/test/smoke.test.mjs`（补齐 4 栏导航、`/exhaust/` 鉴权、6 位 PIN 换 365 天 Cookie、Gzip/ETag 缓存单测）
  - 新增 `docs/releases/2026-12-04-stage4-cloud-exhaust-cockpit-and-pin.md`、更新 `docs/releases/README.md`

---

## 核心改动

1. **云端声浪座舱与 4 栏车机顶栏**
   - 在 `https://car.ginado.ai` 顶部导航栏新增第 4 按钮 **「战斗声浪」**（指向 `/exhaust/`），在理想 L8 中控/副驾屏可一键在早报、周报、深度调研与四车声浪座舱间切换。
   - 服务端对 `/exhaust/` 与 5 个 `*_bank.js` / `exhaust_samples.js` 严格做白名单匹配、访问鉴权、进程内预压缩 Gzip 与 ETag 校验（整包压缩仅约 `1.90 MB`，二次打开走缓存秒开）。
   - `exhaust_cockpit.html` 仅在局域网地址（`192.168.x.x` / `10.x.x.x` / `172.16-31.x.x` / `.local` / `localhost`）发起 WebSocket 连接，在公网域名下静默运行于「云端无损试听模式」，零无效 404 轮询。

2. **车机大号九宫格 6 位数字 PIN + 365 天免登（兼容硬件原长口令）**
   - 原 `RESEARCH_KEY` 保持不变，小歌 K151 固件零改动不断连。
   - 新增独立环境变量 `CAR_PIN`（6 位纯数字，仅存于本地忽略文件 `.env.local` 与 FC 环境变量）：未登录访问 `/exhaust/` 时呈现大号 0–9 触控九宫格（不弹出车机系统输入法，点满 6 位自动提交），验证通过后下发 `HttpOnly; Secure; SameSite=Lax; Max-Age=31536000`（365 天）HMAC 会话 Cookie，同步打通「战斗声浪」与「深度调研」。
   - 登录接口单 IP 限流收紧至 `8 次/分钟`，未解锁前所有 `*_bank.js` 返回 `401`，防止爬虫拉大文件刷香港公网流量。

---

## 验证与实测数据

| 验证项 | 结果 | 实测现象 / 指标 |
|---|---|---|
| 本地全量冒烟测试 `node src/cloud-aliyun/test/smoke.test.mjs` | 通过 | 4 栏导航、`/exhaust` 302、未登录显示 PIN 页、音频 JS 401、错 PIN 401、正确 PIN 换 365 天 Cookie 同步解锁 `/api/research/list` 与 `/exhaust/`、Gzip 与 `304 Not Modified` 全通过 |
| 一键打包推送 `node src/cloud-aliyun/scripts/deploy.mjs` | 通过 | `xiaoge-fc.zip` `1.90 MB`（`1,990,719 bytes`），成功推送至香港 FC `xiaoge-car-brain` |
| 线上香港实测（`https://car.ginado.ai`） | 通过 | `/healthz` `200`、首页 `/` `200`（含「战斗声浪」按钮）、未登录 `/exhaust/` `200`（显示 6 位数字 PIN 九宫格，不泄露采样脚本）、未登录 `/exhaust/ferrari812_bank.js` `401` |
| `CAR_PIN` 同步与端到端解锁实测 | 通过 | `sync-env.mjs` 同步成功；`POST /api/research/auth`（6 位 PIN）返回 `200` + 365 天 `HttpOnly; Secure` Cookie；解锁后 `/exhaust/` 返回 `200`（含四栏顶栏与云端模式）、5 个音频库全部 `200` + `gzip`（合计仅 `1.81 MB` / `1850 KB`，`max-age=86400`），同一 Cookie 访问 `/api/research/list` 返回 `200` |

---

## 已知观察 / 待跟进

- 车机浏览器首次访问 `https://car.ginado.ai` 点击顶栏 **「战斗声浪」**，在九宫格点按 6 位 PIN 即可解锁并自动记住 1 年（同步打通「深度调研」与「战斗声浪」）。
- 本次未变更小歌语音指令，`docs/voice-commands.md` 保持一致。

---

## 回滚方式

- 执行 `git checkout HEAD -- src/cloud-aliyun/ src/car-firmware/main/web/exhaust_cockpit.html` 后重跑 `node src/cloud-aliyun/scripts/deploy.mjs` 即可恢复上一版香港 FC 服务。
