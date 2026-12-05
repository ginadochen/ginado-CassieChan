# 2026-12-03 · 阶段四：阿里云香港 FC 3.0 + OSS + 火山引擎极速 ASR 云端迁移方案

- **发布对象**：`src/cloud-aliyun/`（陈小歌云端大脑独立无服务器版，与原 Cloudflare Worker `src/cloud-worker/` 100% 接口兼容）
- **版本标识**：`cloud-aliyun v1.0.0`（零第三方 npm 依赖，Node.js 20+ 原生）
- **影响文件**：
  - [src/cloud-aliyun/package.json](../../src/cloud-aliyun/package.json)
  - [src/cloud-aliyun/src/server.js](../../src/cloud-aliyun/src/server.js)
  - [src/cloud-aliyun/src/app.js](../../src/cloud-aliyun/src/app.js)
  - [src/cloud-aliyun/src/oss-kv.js](../../src/cloud-aliyun/src/oss-kv.js)
  - [src/cloud-aliyun/src/volc-asr.js](../../src/cloud-aliyun/src/volc-asr.js)
  - [src/cloud-aliyun/src/html.js](../../src/cloud-aliyun/src/html.js)
  - [src/cloud-aliyun/s.yaml](../../src/cloud-aliyun/s.yaml)
  - [src/cloud-aliyun/scripts/deploy.mjs](../../src/cloud-aliyun/scripts/deploy.mjs)
  - [src/cloud-aliyun/scripts/sync-env.mjs](../../src/cloud-aliyun/scripts/sync-env.mjs)
  - [src/cloud-aliyun/README.md](../../src/cloud-aliyun/README.md)
  - [src/cloud-aliyun/test/smoke.test.mjs](../../src/cloud-aliyun/test/smoke.test.mjs)
  - [.gitignore](../../.gitignore)

## 核心改动
- **彻底解决车载跨境卡顿与业务隔离**：新增独立阿里云函数计算 FC 3.0（中国香港 `cn-hongkong`，免 ICP 备案）Web 函数实现，不复用任何现有生产 ECS，实现计算、网络、公网 IP、域名与 RAM 权限的全方位物理隔离。
- **零依赖 OSS 存储适配（`oss-kv.js`）**：用 Node.js 原生 `crypto` 实现阿里云 OSS V1 签名（支持香港内网 Endpoint `oss-cn-hongkong-internal.aliyuncs.com` 与 FC 请求头动态 STS Token `x-fc-access-key-*`），将原有 KV Key 映射为规范 ASCII 路径（`research/items/` 与 `research/mp3/` 独立前缀，避免 OSS 30 天生命周期误删 `research/index.json`）；未配置 `OSS_BUCKET` 时自动回退本地文件系统便于本机调试。
- **火山引擎极速 ASR 接入（`volc-asr.js`）**：用火山引擎大模型录音文件识别极速版（`https://openspeech.bytedance.com/api/v3/auc/bigmodel/recognize/flash`，`volc.bigasr.auc_turbo`）替换 Cloudflare Workers AI Whisper；支持 WAV/MP3/OGG/WebM/MP4 文件魔数自动探测，并支持自动复用 `DOUBAO_API_KEY`（或独立 `VOLC_ASR_API_KEY` / `VOLC_ASR_APP_ID` + `VOLC_ASR_ACCESS_TOKEN`）。
- **多层防攻击与防刷加固（`server.js` + `app.js`）**：
  - 公网请求体硬上限 `4.5 MB`（413 拦截）；
  - 可选 `ALLOWED_HOSTS` 白名单，拦截针对 FC 默认域名的公网扫描；
  - FC 定时触发器 `/invoke` 严格校验网关控制头 `x-fc-control-path: /invoke`，公网不可伪造；
  - 保留原有 `RESEARCH_KEY` 口令校验、单 IP 频控与每日 30 次全局硬熔断；配合 FC 控制台「最大实例数 = 3」与最小权限 RAM 角色防止 CC 攻击刷爆账单。
- **双线平滑切流**：支持通过 `ALLOWED_ORIGINS` 动态适配新子域名（如 `https://car.ginado.ai`）与原域名，原 `src/cloud-worker/` 保持不动可随时回退。

## 验证与实测数据
- 本地冒烟测试 `node src/cloud-aliyun/test/smoke.test.mjs` 全部通过（`ALL SMOKE TESTS PASSED`）：
  - OSS 路径映射（含中文热榜标题 SHA-256 哈希映射）与含 STS Token 的 V1 签名校验通过；
  - 火山极速 ASR 请求头复用/覆盖逻辑与 WAV/WebM 魔数识别通过；
  - `/healthz`、首页 HTML、`/api/debug`（`envinfo` / `oss` / `asr`）、MP3 `Range 206`、登录 Cookie + 动态 CORS、401/403 鉴权、非法 Host 403、公网伪造 `/invoke` 404 及 >4.5MB 413 拦截全部验证通过。
- 阿里云香港 FC 3.0 线上全链路真机级验收全部通过（已配置最大实例数 `reservedConcurrency=3`、HTTP 触发器 `anonymous` 收敛、两条定时触发器 `daily-morning`/`daily-creator`、OSS 5 条自动清理生命周期规则）：
  - `/healthz`：`HTTP 200`，`storage: "oss"`；
  - `/api/debug?step=oss`：`HTTP 200`，香港内网 `oss-cn-hongkong-internal.aliyuncs.com` STS 读写一次通过；
  - `/api/debug?step=zhida`：`HTTP 200`（`2.7s`）；
  - `/api/debug?step=tts`：`HTTP 200`（`1.2s`），豆包语音合成 3.0（`doubao-seed-tts-3.0`）正常输出 `61 KB` MP3；
  - `POST /api/debug?step=asr`：`HTTP 200`，火山极速 ASR（`volc.bigasr.auc_turbo`）对中文测试音频转写一字不差（100% 准确）；
  - `POST /api/refresh`（`morning`）：`HTTP 200`（`22.5s`），成功生成 5 条热榜与 `1.14 MB` 早报音频并存入香港 OSS。

## 已知观察 / 待跟进
- 如需进一步提升稳定性与防扫描，可在 FC 域名管理绑定自定义域名（如 `car.ginado.ai`，若 DNS 在 Cloudflare 须设灰云「仅 DNS」）并开启 `ALLOWED_HOSTS` 白名单，随后修改固件 `local_config.h` 中的 `CAR_API_BASE_URL` 进行实车热点验收。

## 回滚方式
- 原 `src/cloud-worker/`（`https://zhihu.ginado.ai`）未做任何修改；如香港节点异常，仅需把固件 `src/car-firmware/main/local_config.h` 中的 `CAR_API_BASE_URL` 改回原地址即可秒级回滚。
