# 2026-11-24 · 阶段一优化：语音合成升级为豆包大模型 3.0（Seed-TTS 3.0）

- **发布对象**：`zhihu-daily`（`https://zhihu.ginado.ai`）
- **版本标识**：Cloudflare Worker Version ID `8e179977-0d14-4948-bada-3ce256aa08c3`
- **构建产物**：Upload `163.60 KiB`（gzip `57.99 KiB`），Startup `5 ms`
- **影响文件**：`src/cloud-worker/src/worker.js`

---

## 核心改动

1. **接入火山引擎豆包语音合成大模型 3.0（官方新版 HTTP 流式接口）**
   - 接口：`POST https://voice.cn-beijing.volces.com/api/v3/text-to-speech/{voice_id}/streaming`
   - 鉴权：读取 Worker Secret `DOUBAO_API_KEY`（请求头 `X-Api-Key`），模型 `doubao-seed-tts-3.0`。
   - 默认音色：`multi_female_zhixingnv_v3_uranus_bigtts`（**知性女声 3.0**），解析流式 JSONL 音频分片（`event: "audio"` 拼接 Base64，`event: "final"` 结束）输出 24kHz MP3。
   - **全链路生效**：知乎早报、创作周报、随车深度调研三路音频统一升级为豆包 3.0「知性女声 3.0」。
2. **三级高可用自动兜底与诊断增强**
   - 降级链：**豆包 3.0（`multi_female_zhixingnv_v3_uranus_bigtts`） → 豆包 2.0（`seed-tts-2.0` / `zh_female_cancan_uranus_bigtts`） → EdgeTTS（已调轻 `styledegree="1.0"`）**，任一上游波动或额度耗尽均无感回退，保证站点不断服。
   - 升级 `/api/debug?step=tts` 支持 `?speaker=...&resource=...` 实时试听与诊断，并新增 `/audio/debug.mp3` 直链。

---

## 线上实测数据

| 测试项 | 结果 | 实测指标 |
|---|---|---|
| `GET /api/debug?step=tts` | 通过 | `provider: doubao-3.0`，`speaker: multi_female_zhixingnv_v3_uranus_bigtts`，`resourceId: doubao-seed-tts-3.0`，`doubaoError: null`，输出 **64,365 字节** |
| 豆包 2.0 兜底通道 | 通过 | `provider: doubao-2.0-fallback`，`speaker: zh_female_cancan_uranus_bigtts`，全链路调研生成 MP3 485,421 字节 |

---

## 已知观察与说明

- 账号下「语音合成 3.0」与「语音合成 2.0」均已开通，各带 20,000 字免费体验额度，调用优先扣除免费额度。
- 下次定时早报（07:30）/ 周报（08:00）自动生成时将直接切换为「知性女声 3.0」；深度调研页 `/research/` 新提问题即刻生效。

---

## 回滚方式

1. Cloudflare Dashboard → Workers & Pages → `zhihu-daily` → Deployments 中回切至上一版本 `46e7e5a4-4257-4bc2-b31a-837ab4ac9166`；
2. 或删除 Worker Secret `DOUBAO_API_KEY`，代码将自动无感切回 EdgeTTS。
