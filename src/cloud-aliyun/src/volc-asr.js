/**
 * 火山引擎（豆包语音）大模型录音文件识别极速版（Flash API v3）客户端。
 *
 * 特点：
 * - 单次同步 HTTP POST 直传 Base64 音频，免 OSS 公网 URL 与异步轮询，最适配 Serverless 短语音提问；
 * - 优先读取 VOLC_ASR_API_KEY（或 VOLC_ASR_APP_ID + VOLC_ASR_ACCESS_TOKEN），
 *   若与豆包 TTS 共用同一火山语音应用，未单配时自动复用 DOUBAO_API_KEY / DOUBAO_APP_ID + DOUBAO_ACCESS_TOKEN。
 */
import crypto from "node:crypto";

export const VOLC_ASR_FLASH_URL =
  "https://openspeech.bytedance.com/api/v3/auc/bigmodel/recognize/flash";
export const VOLC_ASR_DEFAULT_RESOURCE = "volc.bigasr.auc_turbo";

export function hasVolcAsrAuth(env) {
  if (!env) return false;
  return !!(
    env.VOLC_ASR_API_KEY ||
    (env.VOLC_ASR_APP_ID && env.VOLC_ASR_ACCESS_TOKEN) ||
    env.DOUBAO_API_KEY ||
    (env.DOUBAO_APP_ID && env.DOUBAO_ACCESS_TOKEN)
  );
}

/**
 * 通过文件魔数与 Content-Type 自动探测音频容器格式。
 * 小歌固件上传 16kHz/16-bit/mono WAV；网页端浏览器录音多为 webm / ogg / mp4 / mp3。
 */
export function detectAudioFormat(bytes, contentType = "") {
  if (bytes && bytes.byteLength >= 12) {
    // RIFF....WAVE
    if (
      bytes[0] === 0x52 &&
      bytes[1] === 0x49 &&
      bytes[2] === 0x46 &&
      bytes[3] === 0x46 &&
      bytes[8] === 0x57 &&
      bytes[9] === 0x41 &&
      bytes[10] === 0x56 &&
      bytes[11] === 0x45
    ) {
      return "wav";
    }
    // OggS
    if (bytes[0] === 0x4f && bytes[1] === 0x67 && bytes[2] === 0x67 && bytes[3] === 0x53) {
      return "ogg";
    }
    // EBML (WebM / Matroska)
    if (bytes[0] === 0x1a && bytes[1] === 0x45 && bytes[2] === 0xdf && bytes[3] === 0xa3) {
      return "webm";
    }
    // ISO BMFF (mp4 / m4a): ....ftyp
    if (bytes[4] === 0x66 && bytes[5] === 0x74 && bytes[6] === 0x79 && bytes[7] === 0x70) {
      return "mp4";
    }
    // ID3 or MPEG sync word (mp3)
    if (
      (bytes[0] === 0x49 && bytes[1] === 0x44 && bytes[2] === 0x33) ||
      (bytes[0] === 0xff && (bytes[1] & 0xe0) === 0xe0)
    ) {
      return "mp3";
    }
  }

  const ct = String(contentType || "").toLowerCase();
  if (ct.includes("wav")) return "wav";
  if (ct.includes("mpeg") || ct.includes("mp3")) return "mp3";
  if (ct.includes("ogg")) return "ogg";
  if (ct.includes("webm")) return "webm";
  if (ct.includes("mp4") || ct.includes("m4a")) return "mp4";
  return "wav";
}

export function buildVolcAsrHeaders(env, requestId = crypto.randomUUID()) {
  const resourceId = String(env.VOLC_ASR_RESOURCE_ID || VOLC_ASR_DEFAULT_RESOURCE).trim();
  const headers = {
    "Content-Type": "application/json",
    "X-Api-Resource-Id": resourceId,
    "X-Api-Request-Id": requestId,
    "X-Api-Sequence": "-1",
  };

  const apiKey = String(env.VOLC_ASR_API_KEY || "").trim();
  const appId = String(env.VOLC_ASR_APP_ID || "").trim();
  const accessToken = String(env.VOLC_ASR_ACCESS_TOKEN || "").trim();

  if (apiKey) {
    headers["X-Api-Key"] = apiKey;
  } else if (appId && accessToken) {
    headers["X-Api-App-Key"] = appId;
    headers["X-Api-Access-Key"] = accessToken;
  } else if (env.DOUBAO_API_KEY && String(env.DOUBAO_API_KEY).trim()) {
    headers["X-Api-Key"] = String(env.DOUBAO_API_KEY).trim();
  } else if (env.DOUBAO_APP_ID && env.DOUBAO_ACCESS_TOKEN) {
    headers["X-Api-App-Key"] = String(env.DOUBAO_APP_ID).trim();
    headers["X-Api-Access-Key"] = String(env.DOUBAO_ACCESS_TOKEN).trim();
  } else {
    throw new Error(
      "未配置火山引擎 ASR 凭证（请设置 VOLC_ASR_API_KEY 或 VOLC_ASR_APP_ID/VOLC_ASR_ACCESS_TOKEN，或复用 DOUBAO_API_KEY）"
    );
  }

  return headers;
}

export function buildVolcAsrPayload(bytes, opts = {}) {
  const format = detectAudioFormat(bytes, opts.contentType);
  const b64 = Buffer.from(bytes.buffer, bytes.byteOffset, bytes.byteLength).toString("base64");
  const audio = {
    data: b64,
    format,
  };
  if (format === "wav") {
    audio.rate = 16000;
    audio.bits = 16;
    audio.channel = 1;
  }
  return {
    user: { uid: String(opts.uid || "zhihu-xiaoge") },
    audio,
    request: {
      model_name: "bigmodel",
      enable_itn: true,
      enable_punc: true,
    },
  };
}

export async function transcribeWithVolcAsr(env, bytes, opts = {}) {
  const url = String(env.VOLC_ASR_URL || VOLC_ASR_FLASH_URL).trim();
  const headers = buildVolcAsrHeaders(env, opts.requestId);
  const payload = buildVolcAsrPayload(bytes, opts);

  const r = await fetch(url, {
    method: "POST",
    headers,
    body: JSON.stringify(payload),
    signal: AbortSignal.timeout(Number(opts.timeoutMs) || 20000),
  });

  const apiStatus = r.headers.get("X-Api-Status-Code") || "";
  const apiMessage = r.headers.get("X-Api-Message") || "";
  const raw = await r.text();

  if (!r.ok || (apiStatus && apiStatus !== "20000000")) {
    throw new Error(
      `火山 ASR 失败 (HTTP ${r.status}${apiStatus ? `, code=${apiStatus}` : ""}): ${
        apiMessage || raw.slice(0, 180)
      }`
    );
  }

  let data;
  try {
    data = JSON.parse(raw);
  } catch {
    throw new Error(`火山 ASR 返回非 JSON: ${raw.slice(0, 180)}`);
  }

  const text = String(
    (data && data.result && data.result.text) ||
      (data && Array.isArray(data.result && data.result.utterances)
        ? data.result.utterances.map((u) => u && u.text).filter(Boolean).join("")
        : "") ||
      ""
  ).trim();

  if (!text) {
    throw new Error("火山语音识别结果为空，请靠近麦克风重试");
  }
  return text;
}
