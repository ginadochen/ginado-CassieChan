/**
 * 一次性离线语音提示音生成工具：调用豆包 Seed-TTS 3.0（与小歌线上完全相同的知性女声音色）
 * 生成固件内嵌的 11 条全链路异常播报短 MP3，输出到 src/car-firmware/main/prompts/。
 *
 * 凭证从已被 .gitignore 忽略的 src/cloud-aliyun/.env.local 读取（严禁入库）。
 * 用法：node tools/gen_error_prompts.mjs
 */
import crypto from "node:crypto";
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const repoRoot = path.resolve(__dirname, "..");
const envFile = path.join(repoRoot, "src/cloud-aliyun/.env.local");
const outDir = path.join(repoRoot, "src/car-firmware/main/prompts");

const DOUBAO_TTS3_BASE = "https://voice.cn-beijing.volces.com/api/v3/text-to-speech";
const DOUBAO_MODEL = "doubao-seed-tts-3.0";
const DOUBAO_SPEAKER = "multi_female_zhixingnv_v3_uranus_bigtts";

const PROMPTS = [
  { id: "err_no_speech", text: "没听清你的问题，再说一次吧。" },
  { id: "err_wifi", text: "网络还没连上，检查一下热点吧。" },
  { id: "err_connect", text: "连不上服务器，看看信号好不好。" },
  { id: "err_timeout", text: "这次等太久超时了，稍后再试试。" },
  { id: "err_asr", text: "语音识别没成功，靠近一点再问吧。" },
  { id: "err_zhida", text: "知乎大脑有点忙，稍后再问我吧。" },
  { id: "err_tts", text: "答案查到了，但语音合成出错了。" },
  { id: "err_auth", text: "访问口令不对，检查一下配置。" },
  { id: "err_quota", text: "提问太频繁，或者今天额度用完啦。" },
  { id: "err_stream", text: "音频加载断开了，网络不太稳。" },
  { id: "err_generic", text: "出了点小故障，再试一次吧。" },
];

function readDoubaoKey() {
  if (process.env.DOUBAO_API_KEY) return process.env.DOUBAO_API_KEY.trim();
  if (!fs.existsSync(envFile)) {
    throw new Error(`找不到 ${envFile}，请先配置 DOUBAO_API_KEY`);
  }
  const m = fs.readFileSync(envFile, "utf8").match(/^DOUBAO_API_KEY=(.*)$/m);
  if (!m || !m[1].trim()) throw new Error("未找到 DOUBAO_API_KEY");
  return m[1].trim().replace(/^["']|["']$/g, "");
}

async function synthDoubao3(apiKey, text) {
  const url = `${DOUBAO_TTS3_BASE}/${encodeURIComponent(DOUBAO_SPEAKER)}/streaming`;
  const r = await fetch(url, {
    method: "POST",
    headers: {
      "Content-Type": "application/json",
      "X-Api-Key": apiKey,
      "X-Request-Id": crypto.randomUUID(),
    },
    body: JSON.stringify({
      text,
      model_id: DOUBAO_MODEL,
      enable_subtitle: false,
      output_format: {
        format: "mp3",
        sample_rate: 24000,
      },
    }),
    signal: AbortSignal.timeout(25000),
  });
  const raw = await r.text();
  if (!r.ok) throw new Error(`Doubao 3.0 HTTP ${r.status}: ${raw.slice(0, 180)}`);

  const chunks = [];
  for (const line of raw.split(/\r?\n/)) {
    const trimmed = line.replace(/^data:\s*/i, "").trim();
    if (!trimmed || trimmed === "[DONE]") continue;
    let obj;
    try {
      obj = JSON.parse(trimmed);
    } catch {
      continue;
    }
    if (obj.event === "audio" && obj.audio) {
      chunks.push(Buffer.from(obj.audio, "base64"));
    } else if (obj.event === "final" || obj.is_final) {
      break;
    } else if (obj.event === "error" || obj.error) {
      throw new Error(`Doubao 3.0 error: ${JSON.stringify(obj.error || obj).slice(0, 180)}`);
    }
  }
  if (!chunks.length) throw new Error(`Doubao 3.0 返回空音频`);
  return Buffer.concat(chunks);
}

async function main() {
  const apiKey = readDoubaoKey();
  fs.mkdirSync(outDir, { recursive: true });
  let totalBytes = 0;

  for (const item of PROMPTS) {
    const outPath = path.join(outDir, `${item.id}.mp3`);
    const buf = await synthDoubao3(apiKey, item.text);
    fs.writeFileSync(outPath, buf);
    totalBytes += buf.length;
    console.log(`OK: ${item.id}.mp3 (${buf.length} bytes) <- "${item.text}"`);
  }
  console.log(`\nALL ${PROMPTS.length} PROMPTS GENERATED! Total size: ${(totalBytes / 1024).toFixed(1)} KB`);
}

main().catch((e) => {
  console.error("FAILED:", e.message || e);
  process.exit(1);
});
