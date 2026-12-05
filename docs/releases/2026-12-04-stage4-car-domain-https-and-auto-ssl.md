# 2026-12-04 · 阶段四：`car.ginado.ai` 自定义域名 HTTPS 上线、全自动 ACME 续签与一键部署脚本

- **发布对象**：`src/cloud-aliyun`（`https://car.ginado.ai`）+ 本地固件配置切换
- **版本标识**：`cloud-aliyun v1.1.0`
- **影响文件**：
  - [src/cloud-aliyun/src/app.js](../../src/cloud-aliyun/src/app.js)
  - [src/cloud-aliyun/src/oss-kv.js](../../src/cloud-aliyun/src/oss-kv.js)
  - [src/cloud-aliyun/scripts/deploy.mjs](../../src/cloud-aliyun/scripts/deploy.mjs)
  - [src/cloud-aliyun/scripts/renew-ssl.mjs](../../src/cloud-aliyun/scripts/renew-ssl.mjs)
  - [src/cloud-aliyun/package.json](../../src/cloud-aliyun/package.json)
  - [src/cloud-aliyun/test/smoke.test.mjs](../../src/cloud-aliyun/test/smoke.test.mjs)
  - [src/cloud-aliyun/README.md](../../src/cloud-aliyun/README.md)

## 核心改动
- **零依赖 ACME v2（HTTP-01）全自动签发与续签**：
  - 在 `oss-kv.js` 与 `app.js` 新增受 `X-Refresh-Key` 保护的 `POST /api/debug?step=acme` 与公开 `GET /.well-known/acme-challenge/:token`（挑战文件落入 OSS `debug/acme/`，2 天自动过期清理）；
  - 新增 [renew-ssl.mjs](../../src/cloud-aliyun/scripts/renew-ssl.mjs)，无需 Cloudflare API Token 或手动添加 TXT 记录，一行命令自动向 Let's Encrypt 签发 2048-bit RSA 正式证书（90 天）并通过阿里云 FC 3.0 CLI 自动更新绑定至 `car.ginado.ai`（私钥与证书仅落盘至被忽略的 `.local/acme/` 目录）。
- **突破 Windows 32KB 命令行限制的一键代码推送**：
  - 升级 [deploy.mjs](../../src/cloud-aliyun/scripts/deploy.mjs) 为原生 `ACS3-HMAC-SHA256`（OpenAPI V3）HTTPS 直传，自动复用本地独立最小权限 Profile，3 秒完成打包并推送至香港 FC。
- **防扫描加固与固件切流**：
  - 已在香港 FC 锁死 `ALLOWED_HOSTS=car.ginado.ai,zhihu.ginado.ai`，拦截针对 FC 默认 `*.fcapp.run` 域名的公网探测；
  - 已将本地 `src/car-firmware/main/local_config.h` 的 `CAR_API_BASE_URL` 切换至 `https://car.ginado.ai`（`CAR_API_KEY` 保持无缝兼容，待重新编译烧录上车）。

## 验证与实测数据
- 本地冒烟测试 `node src/cloud-aliyun/test/smoke.test.mjs` 全部通过（含新增 ACME HTTP-01 用例）。
- 线上真机级验收（2026-12-04）：
  - Let's Encrypt 正式证书已签发（有效期 `2026-12-04` ~ `2027-03-04`）并绑定至 `https://car.ginado.ai`；
  - `https://car.ginado.ai/healthz`：`HTTP 200`（`438ms`）；
  - `https://car.ginado.ai/api/morning`：`HTTP 200`（`567ms`，`date=2026-12-04`，验证每日 07:30 定时触发器 `daily-morning` 已按时自动生成新一期早报）；
  - `https://car.ginado.ai/audio/morning.mp3`（`HEAD`）：`HTTP 200`（`555ms`，`1.01 MB`）；
  - 直扫默认 `*.fcapp.run/api/morning`：`HTTP 403 Forbidden host`（Host 白名单生效）。

## 已知观察 / 待跟进
- 证书有效期至 `2027-03-04`，到期前一周运行一行 `node src/cloud-aliyun/scripts/renew-ssl.mjs` 即可 15 秒全自动续签并部署。
- 小歌固件重新编译烧录后即可在车上实测新香港直连链路延迟。

## 回滚方式
- 原 `https://zhihu.ginado.ai`（Cloudflare Worker）保持完好未改动；如需回退，仅需将 `local_config.h` 的 `CAR_API_BASE_URL` 改回 `https://zhihu.ginado.ai` 重新烧录即可。
