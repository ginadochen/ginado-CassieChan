/**
 * 知乎早报 + 创作周报 + 随车深度调研 · 阿里云函数计算 FC 3.0 版（与 Cloudflare Worker 接口 100% 兼容）。
 *
 * 与 src/cloud-worker/src/worker.js 的核心差异：
 * 1. 存储层由 CF KV 替换为同区香港 OSS（通过 env.REPORTS 适配器，零业务入侵）；
 * 2. 语音转写由 CF Workers AI Whisper 替换为火山引擎录音文件识别极速版（volc.bigasr.auc_turbo）；
 * 3. 创作周报 AI 建议优先走可选火山方舟（ARK_API_KEY + ARK_MODEL）→ 知乎直答 → 规则建议兜底；
 * 4. CORS 支持通过 ALLOWED_ORIGINS 配置多个自定义域名（如 https://car.ginado.ai,https://zhihu.ginado.ai）。
 */
import crypto from "node:crypto";
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { gzipSync } from "node:zlib";
import { morningPage, creatorPage, researchPage, exhaustNavSnippet } from "./html.js";
import { hasVolcAsrAuth, transcribeWithVolcAsr } from "./volc-asr.js";

const __appDir = path.dirname(fileURLToPath(import.meta.url));
const EXHAUST_JS_FILES = new Set([
  "ferrari812_bank.js",
  "gt3_bank.js",
  "amgv8_bank.js",
  "golfr_bank.js",
  "exhaust_samples.js",
]);
const exhaustAssetCache = new Map();

const ZHIHU = "https://developer.zhihu.com";
const TYPES = { answer: "回答", pin: "想法" };
const DAY_MS = 86400000;
const RESEARCH_MAX_QUERY_LEN = 200;
const RESEARCH_MAX_AUDIO_BYTES = 4 * 1024 * 1024;
const RESEARCH_MAX_SPEECH_LEN = 650;
const RESEARCH_MAX_HISTORY = 50;
const RESEARCH_TTL_SEC = 30 * 86400;
const RESEARCH_DAILY_LIMIT_DEFAULT = 30;
const RESEARCH_COOKIE_NAME = "xiaoge_rk";
const RESEARCH_COOKIE_MAX_AGE_SEC = 365 * 86400;
const DEFAULT_ALLOWED_ORIGINS = ["https://car.ginado.ai", "https://zhihu.ginado.ai"];
const RATE_WINDOW_MS = 60 * 1000;
const RATE_MAX_REQ = 10;
const AUTH_RATE_MAX_REQ = 8;
const rateBuckets = new Map();
const authRateBuckets = new Map();

const bjDate = () => new Date(Date.now() + 8 * 3600000).toISOString().slice(0, 10);
const bjNow = () =>
  new Date(Date.now() + 8 * 3600000).toISOString().slice(0, 16).replace("T", " ");

function zhHeaders(env) {
  return {
    Authorization: `Bearer ${env.ZHIHU_ACCESS_SECRET}`,
    "X-Request-Timestamp": String(Math.floor(Date.now() / 1000)),
  };
}

async function zhGet(env, path) {
  const r = await fetch(ZHIHU + path, {
    headers: zhHeaders(env),
    signal: AbortSignal.timeout(15000),
  });
  const j = await r.json();
  if (j.Code !== 0) throw new Error(`知乎接口 ${path}: ${j.Message || r.status}`);
  return j.Data;
}

async function zhida(env, query, timeoutMs = 25000) {
  const r = await fetch(ZHIHU + "/v1/chat/completions", {
    method: "POST",
    headers: { ...zhHeaders(env), "Content-Type": "application/json" },
    body: JSON.stringify({
      model: "zhida-fast-1p5",
      stream: false,
      messages: [{ role: "user", content: query }],
    }),
    signal: AbortSignal.timeout(timeoutMs),
  });
  let j;
  try {
    j = await r.json();
  } catch {
    throw new Error(`知乎直答响应异常 (HTTP ${r.status})`);
  }
  if (!r.ok || j.error) {
    throw new Error((j.error && (j.error.message || j.error.code)) || `知乎直答错误 (HTTP ${r.status})`);
  }
  const content = j.choices && j.choices[0] && j.choices[0].message && j.choices[0].message.content;
  if (!content) throw new Error("知乎直答返回内容为空");
  return content.trim();
}

/* ---------- 语音合成（豆包 Seed-TTS 3.0 优先 → 2.0 回退 → EdgeTTS 兜底） ---------- */

function concatChunks(chunks) {
  const total = chunks.reduce((n, c) => n + c.byteLength, 0);
  const out = new Uint8Array(total);
  let off = 0;
  for (const c of chunks) {
    out.set(c, off);
    off += c.byteLength;
  }
  return out;
}

function splitText(text, maxLen = 1500) {
  const parts = [];
  let buf = "";
  for (const seg of text.split(/(?<=[。！？；\n])/)) {
    if ((buf + seg).length > maxLen && buf) {
      parts.push(buf);
      buf = seg;
    } else {
      buf += seg;
    }
  }
  if (buf.trim()) parts.push(buf);
  return parts.filter((p) => p.trim());
}

const MT_KEY_B64 =
  "oik6PdDdMnOXemTbwvMn9de/h9lFnfBaCWbGMMZqqoSaQaqUOqjVGm5NqsmjcBI1x+sS9ugjB55HEJWRiFXYFw==";
let tokenInfo = { token: null, expiredAt: 0, endpoint: null };

const b64ToBytes = (b64) => new Uint8Array(Buffer.from(b64, "base64"));

async function mtSign(urlStr) {
  const encodedUrl = encodeURIComponent(urlStr.split("://")[1]);
  const uuidStr = crypto.randomUUID().replace(/-/g, "");
  const date = (new Date().toUTCString().replace(/GMT/, "").trim() + " GMT").toLowerCase();
  const msg = `MSTranslatorAndroidApp${encodedUrl}${date}${uuidStr}`.toLowerCase();
  const sig = crypto
    .createHmac("sha256", Buffer.from(MT_KEY_B64, "base64"))
    .update(msg, "utf8")
    .digest("base64");
  return `MSTranslatorAndroidApp::${sig}::${date}::${uuidStr}`;
}

async function getEndpoint() {
  const now = Date.now() / 1000;
  if (tokenInfo.token && now < tokenInfo.expiredAt - 60) return tokenInfo.endpoint;
  const url = "https://dev.microsofttranslator.com/apps/endpoint?api-version=1.0";
  const r = await fetch(url, {
    method: "POST",
    headers: {
      "Accept-Language": "zh-Hans",
      "X-ClientVersion": "4.0.530a 5fe1dc6c",
      "X-UserId": "0f04d16a175c411e",
      "X-HomeGeographicRegion": "zh-Hans-CN",
      "X-ClientTraceId": crypto.randomUUID().replace(/-/g, ""),
      "X-MT-Signature": await mtSign(url),
      "User-Agent":
        "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/127.0.0.0 Safari/537.36 Edg/127.0.0.0",
      "Content-Type": "application/json; charset=utf-8",
    },
    signal: AbortSignal.timeout(15000),
  });
  if (!r.ok) throw new Error("获取 TTS token 失败: " + r.status);
  const data = await r.json();
  const exp = JSON.parse(Buffer.from(data.t.split(".")[1], "base64").toString("utf8")).exp;
  tokenInfo = { token: data.t, expiredAt: exp, endpoint: data };
  return data;
}

function ssml(text, style) {
  const esc = text
    .replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;")
    .replace(/"/g, "&quot;").replace(/'/g, "&apos;");
  return (
    `<speak xmlns="http://www.w3.org/2001/10/synthesis" xmlns:mstts="http://www.w3.org/2001/mstts" version="1.0" xml:lang="zh-CN">` +
    `<voice name="zh-CN-YunyangNeural"><mstts:express-as style="${style}" styledegree="1.0" role="default">` +
    `<prosody rate="+0%" pitch="+0Hz" volume="+0%">${esc}</prosody>` +
    `</mstts:express-as></voice></speak>`
  );
}

const delay = (ms) => new Promise((r) => setTimeout(r, ms));

async function ttsChunk(seg, style = "general") {
  for (let attempt = 0; attempt <= 3; attempt++) {
    const ep = await getEndpoint();
    const r = await fetch(`https://${ep.r}.tts.speech.microsoft.com/cognitiveservices/v1`, {
      method: "POST",
      headers: {
        Authorization: ep.t,
        "Content-Type": "application/ssml+xml",
        "User-Agent":
          "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/127.0.0.0 Safari/537.36 Edg/127.0.0.0",
        "X-Microsoft-OutputFormat": "audio-24khz-48kbitrate-mono-mp3",
      },
      body: ssml(seg, style),
      signal: AbortSignal.timeout(20000),
    });
    if (r.ok) return new Uint8Array(await r.arrayBuffer());
    if (r.status === 400 && style !== "general") return ttsChunk(seg, "general");
    if ((r.status === 429 || r.status >= 500) && attempt < 3) {
      await delay(500 * (attempt + 1));
      continue;
    }
    throw new Error(`TTS 合成失败: ${r.status} ${(await r.text()).slice(0, 120)}`);
  }
  throw new Error("TTS 重试次数用尽");
}

async function edgeTts(text, style = "general") {
  const chunks = [];
  for (const seg of splitText(text)) chunks.push(await ttsChunk(seg, style));
  if (!chunks.length) throw new Error("TTS 文本为空");
  return concatChunks(chunks);
}

const DOUBAO_TTS3_BASE = "https://voice.cn-beijing.volces.com/api/v3/text-to-speech";
const DOUBAO_TTS2_URL = "https://openspeech.bytedance.com/api/v3/tts/unidirectional";
const DOUBAO_DEFAULT_MODEL = "doubao-seed-tts-3.0";
const DOUBAO_DEFAULT_SPEAKER = "multi_female_zhixingnv_v3_uranus_bigtts";
const DOUBAO_FALLBACK_RESOURCE = "seed-tts-2.0";
const DOUBAO_FALLBACK_SPEAKER = "zh_female_cancan_uranus_bigtts";

function hasDoubaoAuth(env) {
  return !!(env && (env.DOUBAO_API_KEY || (env.DOUBAO_APP_ID && env.DOUBAO_ACCESS_TOKEN)));
}

async function doubaoTts3Chunk(env, seg, speaker) {
  if (!env.DOUBAO_API_KEY) throw new Error("Doubao TTS 3.0 需要 DOUBAO_API_KEY");
  const url = `${DOUBAO_TTS3_BASE}/${encodeURIComponent(speaker)}/streaming`;
  const r = await fetch(url, {
    method: "POST",
    headers: {
      "Content-Type": "application/json",
      "X-Api-Key": env.DOUBAO_API_KEY.trim(),
      "X-Request-Id": crypto.randomUUID(),
    },
    body: JSON.stringify({
      text: seg,
      model_id: DOUBAO_DEFAULT_MODEL,
      enable_subtitle: false,
      output_format: {
        format: "mp3",
        sample_rate: 24000,
      },
    }),
    signal: AbortSignal.timeout(25000),
  });
  const raw = await r.text();
  if (!r.ok) {
    throw new Error(`Doubao 3.0 HTTP ${r.status}: ${raw.slice(0, 180)}`);
  }
  const audioParts = [];
  let lastErr = null;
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
      audioParts.push(b64ToBytes(obj.audio));
    } else if (obj.event === "final" || obj.is_final) {
      break;
    } else if (obj.event === "error" || obj.error) {
      lastErr = `Doubao 3.0 error: ${JSON.stringify(obj.error || obj).slice(0, 180)}`;
    }
  }
  if (!audioParts.length) {
    throw new Error(lastErr || `Doubao 3.0 返回空音频: ${raw.slice(0, 180)}`);
  }
  return concatChunks(audioParts);
}

function doubao2Headers(env, resourceId) {
  const h = {
    "Content-Type": "application/json",
    "X-Api-Resource-Id": (resourceId || env.DOUBAO_RESOURCE_ID || DOUBAO_FALLBACK_RESOURCE).trim(),
  };
  if (env.DOUBAO_API_KEY) {
    h["X-Api-Key"] = env.DOUBAO_API_KEY.trim();
  } else {
    h["X-Api-App-Key"] = env.DOUBAO_APP_ID.trim();
    h["X-Api-Access-Key"] = env.DOUBAO_ACCESS_TOKEN.trim();
  }
  return h;
}

async function doubaoTts2Chunk(env, seg, speaker, resourceId) {
  const r = await fetch(DOUBAO_TTS2_URL, {
    method: "POST",
    headers: doubao2Headers(env, resourceId),
    body: JSON.stringify({
      user: { uid: "zhihu-xiaoge" },
      req_params: {
        text: seg,
        speaker,
        audio_params: {
          format: "mp3",
          sample_rate: 24000,
        },
      },
    }),
    signal: AbortSignal.timeout(25000),
  });
  const raw = await r.text();
  if (!r.ok) {
    throw new Error(`Doubao 2.0 HTTP ${r.status}: ${raw.slice(0, 180)}`);
  }
  const audioParts = [];
  let lastErr = null;
  for (const line of raw.split(/\r?\n/)) {
    const trimmed = line.replace(/^data:\s*/i, "").trim();
    if (!trimmed || trimmed === "[DONE]") continue;
    let obj;
    try {
      obj = JSON.parse(trimmed);
    } catch {
      continue;
    }
    if (obj.code === 0 && obj.data) {
      audioParts.push(b64ToBytes(obj.data));
    } else if (obj.code === 20000000) {
      break;
    } else if (obj.code && obj.code !== 0) {
      lastErr = `Doubao 2.0 code ${obj.code}: ${obj.message || "error"}`;
    }
  }
  if (!audioParts.length) {
    throw new Error(lastErr || `Doubao 2.0 返回空音频: ${raw.slice(0, 180)}`);
  }
  return concatChunks(audioParts);
}

async function doubaoTts(env, text, speakerOverride, resourceOverride) {
  const primarySpeaker = (speakerOverride || env.DOUBAO_SPEAKER || DOUBAO_DEFAULT_SPEAKER).trim();
  const useV3 = !resourceOverride && (/_v3_/i.test(primarySpeaker) || (!speakerOverride && !env.DOUBAO_RESOURCE_ID));
  const segs = splitText(text, 800);
  if (!segs.length) throw new Error("TTS 文本为空");
  try {
    const out = [];
    if (useV3) {
      for (const seg of segs) out.push(await doubaoTts3Chunk(env, seg, primarySpeaker));
      return { mp3: concatChunks(out), speaker: primarySpeaker, resourceId: DOUBAO_DEFAULT_MODEL, primaryError: null };
    }
    const resId = (resourceOverride || env.DOUBAO_RESOURCE_ID || DOUBAO_FALLBACK_RESOURCE).trim();
    for (const seg of segs) out.push(await doubaoTts2Chunk(env, seg, primarySpeaker, resId));
    return { mp3: concatChunks(out), speaker: primarySpeaker, resourceId: resId, primaryError: null };
  } catch (e) {
    const msg = String((e && e.message) || e);
    if (!speakerOverride && !resourceOverride && primarySpeaker !== DOUBAO_FALLBACK_SPEAKER) {
      const out = [];
      for (const seg of segs) out.push(await doubaoTts2Chunk(env, seg, DOUBAO_FALLBACK_SPEAKER, DOUBAO_FALLBACK_RESOURCE));
      return {
        mp3: concatChunks(out),
        speaker: DOUBAO_FALLBACK_SPEAKER,
        resourceId: DOUBAO_FALLBACK_RESOURCE,
        primaryError: msg.slice(0, 200),
      };
    }
    throw e;
  }
}

async function ttsWithMeta(env, text, opts = {}) {
  const fallbackStyle = opts.edgeStyle || "general";
  if (hasDoubaoAuth(env)) {
    try {
      const res = await doubaoTts(env, text, opts.speaker, opts.resourceId);
      return {
        mp3: res.mp3,
        provider: res.primaryError ? "doubao-2.0-fallback" : "doubao-3.0",
        speaker: res.speaker,
        resourceId: res.resourceId,
        doubaoError: res.primaryError,
      };
    } catch (e) {
      const errMsg = String((e && e.message) || e).slice(0, 200);
      console.error("Doubao TTS failed, fallback to EdgeTTS:", errMsg);
      const mp3 = await edgeTts(text, fallbackStyle);
      return {
        mp3,
        provider: "edge-fallback",
        speaker: "zh-CN-YunyangNeural",
        resourceId: (opts.resourceId || env.DOUBAO_RESOURCE_ID || DOUBAO_DEFAULT_MODEL).trim(),
        doubaoError: errMsg,
      };
    }
  }
  const mp3 = await edgeTts(text, fallbackStyle);
  return { mp3, provider: "edge", speaker: "zh-CN-YunyangNeural", doubaoError: null };
}

async function tts(text, env = null, opts = {}) {
  const res = await ttsWithMeta(env, text, opts);
  return res.mp3;
}

/* ---------- 早报流水线 ---------- */

const summaryPrompt = (title) =>
  `知乎热榜问题：「${title}」。请总结这个问题下高赞回答的主要观点，` +
  "用100字以内的口语化中文，适合语音播报，不要分点、不要链接、不要书面语。" +
  "如果检索不到回答内容，就根据问题本身用一句话介绍这件事的背景，" +
  "不要说『找不到』『建议去查看』之类的话。";

function cleanSummary(s) {
  const t = (s || "").replace(/\[图片\]|\s+/g, " ").trim();
  if (!t) return "这个问题正在知乎热议中，回答摘要暂缺，感兴趣可以看看原文。";
  return t.length > 150 ? t.slice(0, 150) + "…" : t;
}

function morningText(items, day) {
  const [, m, d] = day.split("-");
  const parts = [`早上好！今天是${Number(m)}月${Number(d)}日，来听今天的知乎早报。`];
  items.forEach((it, i) => parts.push(`第${i + 1}条，${it.title} ${it.summary}`));
  parts.push("以上就是今天的知乎早报，祝你今天顺利！");
  return parts.join("\n");
}

export async function runMorning(env) {
  const day = bjDate();
  const hot = await zhGet(env, "/api/v1/content/hot_list?Limit=5");
  const items = [];
  for (const it of hot.Items || []) {
    const ck = `mc:${day}:${it.Title}`;
    let sum = await env.REPORTS.get(ck);
    if (!sum) {
      try {
        sum = await zhida(env, summaryPrompt(it.Title));
      } catch {
        sum = cleanSummary(it.Summary);
      }
      await env.REPORTS.put(ck, sum, { expirationTtl: (2 * DAY_MS) / 1000 });
    }
    items.push({ title: it.Title, url: it.Url, summary: sum });
  }
  const text = morningText(items, day);
  const mp3 = await tts(text, env, { edgeStyle: "newscast" });
  await env.REPORTS.put(
    "morning:data",
    JSON.stringify({
      date: day,
      generated: bjNow(),
      items,
      text,
    })
  );
  await env.REPORTS.put("morning:mp3", mp3);
  return { items: items.length, audioBytes: mp3.byteLength };
}

/* ---------- 创作周报流水线 ---------- */

async function fetchRecent(env, days, maxItems) {
  const cutoff = Date.now() / 1000 - days * 86400;
  const found = [];
  let offset = "0";
  for (let page = 0; page < 10; page++) {
    const data = await zhGet(
      env,
      `/api/v1/user/contents?ContentType=all&SortField=ts&SortOrder=desc&Offset=${offset}&Limit=20`
    );
    const items = data.Items || [];
    if (!items.length) break;
    for (const it of items) {
      if ((it.CreatedAt || 0) < cutoff) return found.slice(0, maxItems);
      if (TYPES[it.ContentType]) found.push(it);
    }
    const pg = data.Paging || {};
    if (pg.IsEnd || !pg.NextOffset) break;
    offset = String(pg.NextOffset);
  }
  return found.slice(0, maxItems);
}

const pct = (x) => (x * 100).toFixed(1) + "%";

function analyze(contents, statsMap) {
  const items = [];
  const totals = { view: 0, up: 0, collect: 0, share: 0, comment: 0, followers: 0 };
  const sources = {}, ages = {}, locs = {};
  for (const c of contents) {
    const s = statsMap[c.Url] || {};
    const m = s.Metrics || {};
    const view = m.ViewCount || 0;
    const row = {
      title: c.Title || "(无标题)",
      type: TYPES[c.ContentType] || c.ContentType,
      url: c.Url,
      created: new Date(c.CreatedAt * 1000 + 8 * 3600000).toISOString().slice(5, 10),
      view,
      up: m.UpvoteCount || 0,
      collect: m.CollectCount || 0,
      share: m.ShareCount || 0,
      comment: m.CommentCount || 0,
      followers: m.NewFollowerCount || 0,
      has_stats: !!s.Metrics,
    };
    row.rate = view ? (row.up + row.collect + row.share + row.comment) / view : 0;
    items.push(row);
    for (const k of Object.keys(totals)) totals[k] += row[k];
    const aud = s.Audience || {};
    for (const x of aud.Source || []) sources[x.Name] = (sources[x.Name] || 0) + (x.Count || 0);
    for (const x of aud.Age || []) ages[x.Name] = (ages[x.Name] || 0) + (x.Count || 0);
    for (const x of aud.Location || []) locs[x.Name] = (locs[x.Name] || 0) + (x.Count || 0);
  }
  const srcTotal = Object.values(sources).reduce((a, b) => a + b, 0) || 1;
  const top = (d, n) =>
    Object.entries(d)
      .sort((a, b) => b[1] - a[1])
      .slice(0, n)
      .map(([name, count]) => ({ name, count }));
  return {
    items: items.sort((a, b) => b.view - a.view),
    totals,
    counts: {
      answer: contents.filter((c) => c.ContentType === "answer").length,
      pin: contents.filter((c) => c.ContentType === "pin").length,
    },
    sources: Object.entries(sources)
      .map(([name, count]) => ({ name, count, ratio: count / srcTotal }))
      .sort((a, b) => b.count - a.count),
    age: top(ages, 3),
    location: top(locs, 5),
  };
}

function suggest(agg, days) {
  const out = [];
  const items = agg.items.filter((r) => r.has_stats);
  const t = agg.totals;
  const n = agg.items.length;
  if (!n) return [`最近${days}天没有发布回答或想法。保持更新是获得推荐流量的前提，先从一条想法开始。`];
  const best = items[0];
  if (best)
    out.push(`浏览最高的是《${best.title.slice(0, 30)}》（${best.view}浏览、${best.up}赞同），这类选题和开头写法值得复用。`);
  const byType = {};
  for (const r of items) (byType[r.type] ||= []).push(r);
  if (Object.keys(byType).length === 2) {
    const avg = Object.fromEntries(
      Object.entries(byType).map(([k, v]) => [k, v.reduce((a, r) => a + r.view, 0) / v.length])
    );
    const better = Object.keys(avg).sort((a, b) => avg[b] - avg[a])[0];
    out.push(`${better}的平均浏览（${avg[better].toFixed(0)}）明显高于另一类，精力有限时优先写${better}。`);
  }
  const rec = (agg.sources.find((s) => s.name === "App-推荐") || {}).ratio || 0;
  const search = (agg.sources.find((s) => s.name === "App-搜索") || {}).ratio || 0;
  if (rec && rec < 0.35)
    out.push(`推荐流量只占${pct(rec)}，系统分发偏少：标题可以更直接抛出冲突或结论，并尽量蹭热榜问题作答。`);
  if (search >= 0.15)
    out.push(`搜索流量占${pct(search)}，说明内容有长尾价值，适合持续写解读/方法类题材。`);
  if (t.view) {
    const upRate = t.up / t.view;
    if (upRate < 0.01)
      out.push(`整体赞同率${pct(upRate)}（低于1%），看的人多但认同少：开头三段内给出明确观点，别先铺背景。`);
    else if (upRate > 0.03)
      out.push(`赞同率${pct(upRate)}，高于常见水平，观点共鸣强，保持这个风格。`);
    if (t.collect / t.view > 0.01)
      out.push("收藏率不错，内容实用性强，可以多做清单式、可复用的干货。");
  }
  if (n < 3) out.push(`本周只发了${n}篇，更新频率偏低，稳定更新有利于推荐权重。`);
  if (t.followers) out.push(`本周涨粉${t.followers}个，内容开始带来关注，可在文末引导关注。`);
  return out.slice(0, 5);
}

function aiPrompt(agg, days) {
  const data = {
    发布数量: agg.counts,
    总计: agg.totals,
    单篇: agg.items
      .filter((r) => r.has_stats)
      .slice(0, 8)
      .map((r) => ({
        标题: String(r.title).slice(0, 60),
        类型: r.type,
        浏览: r.view,
        赞同: r.up,
        收藏: r.collect,
        转发: r.share,
        评论: r.comment,
        互动率: r.view ? (((r.up + r.collect + r.share + r.comment) / r.view) * 100).toFixed(2) + "%" : "0%",
      })),
    流量来源: agg.sources.slice(0, 5).map((s) => ({ name: s.name, ratio: (s.ratio * 100).toFixed(1) + "%" })),
    读者年龄: agg.age,
    读者地域: agg.location,
  };
  return (
    "你是知乎创作顾问。下面是某创作者近" + days + "天的真实数据（JSON，账号级口径）。\n" +
    "先按这些基准分析，再给建议：\n" +
    "- 赞同率=赞同/浏览：低于1%偏低（看多认同少），高于3%很强；\n" +
    "- 收藏率=收藏/浏览：高于1%说明内容实用；\n" +
    "- 推荐流量占比偏低时，标题和选题要更抓人；搜索占比高说明有长尾价值，适合方法/解读类题材；\n" +
    "- 回答靠选题和开头观点，想法靠短平快和互动，两者玩法不同。\n" +
    "给出3~4条改进建议，要求：\n" +
    "1. 你只能看到标题和统计数据，看不到正文和图片：严禁对正文内容、配图、段落结构编造具体改法；建议只能围绕数据反映的问题：赞同率/收藏率高低、更新频率、流量来源占比、选题方向；\n" +
    "2. 每条不超过60字，用\"建议……\"句式，给具体动作；\n" +
    "3. 只能使用数据中已有的指标，严禁编造数据里没有的指标；\n" +
    "4. 优先引用具体数字；可提及作品标题作为例子，但只能给选题或标题写法层面的改法；不要把已回答过的问题当新选题推荐；\n" +
    "5. 不要建议把想法改写成回答；不要重复\"浏览最高的是哪篇\"；\n" +
    "6. 评论数可能未统计，不要仅凭评论为0下结论；\n" +
    "7. 更新频率建议必须对照数据中的实际发布数量，已达标就不要提；\n" +
    "8. 不要空泛套话，纯中文，只输出JSON数组，如 [\"建议1\",\"建议2\",\"建议3\"]。\n" +
    "数据：" + JSON.stringify(data)
  );
}

async function callArkChat(env, prompt) {
  const apiKey = String(env.ARK_API_KEY || "").trim();
  const model = String(env.ARK_MODEL || "").trim();
  if (!apiKey || !model) return null;
  const baseUrl = String(env.ARK_BASE_URL || "https://ark.cn-beijing.volces.com/api/v3").replace(/\/+$/, "");
  const r = await fetch(`${baseUrl}/chat/completions`, {
    method: "POST",
    headers: {
      "Content-Type": "application/json",
      Authorization: `Bearer ${apiKey}`,
    },
    body: JSON.stringify({
      model,
      messages: [{ role: "user", content: prompt }],
      max_tokens: 1200,
    }),
    signal: AbortSignal.timeout(25000),
  });
  const j = await r.json();
  if (!r.ok || j.error) {
    throw new Error((j.error && j.error.message) || `方舟接口错误 (HTTP ${r.status})`);
  }
  return String((j.choices && j.choices[0] && j.choices[0].message && j.choices[0].message.content) || "");
}

async function aiSuggest(env, agg, days) {
  const prompt = aiPrompt(agg, days);
  let raw = await callArkChat(env, prompt);
  if (!raw) {
    raw = await zhida(env, prompt, 25000);
  }
  const text = String(raw || "")
    .trim()
    .replace(/^```(?:json)?\s*/i, "")
    .replace(/\s*```$/, "")
    .trim();
  const m = text.match(/\[[\s\S]*\]/);
  if (!m) throw new Error("AI response has no JSON array");
  const arr = JSON.parse(m[0]);
  if (!Array.isArray(arr)) throw new Error("AI response not array");
  const out = arr
    .filter((s) => typeof s === "string")
    .map((s) => s.trim())
    .filter((s) => s.length >= 8 && s.length <= 120)
    .slice(0, 4);
  if (out.length < 2) throw new Error("AI suggestions too few");
  return out;
}

function creatorText(agg, suggestions, days) {
  const t = agg.totals, c = agg.counts;
  const parts = [
    `这是你的知乎创作周报。最近${days}天，你发布了${c.answer}篇回答、${c.pin}条想法。` +
      `总浏览${t.view}，赞同${t.up}，收藏${t.collect}，转发${t.share}，涨粉${t.followers}个。`,
  ];
  if (agg.items.length) {
    const b = agg.items[0];
    parts.push(`表现最好的是《${b.title.slice(0, 30)}》，${b.view}次浏览，${b.up}个赞同。`);
  }
  const tips = suggestions.filter((s) => !s.startsWith("浏览最高"));
  if (tips.length) parts.push("给你的建议：" + tips.join("；"));
  parts.push("周报完毕，继续加油！");
  return parts.join("\n");
}

async function accountStats(env, days) {
  const end = bjDate();
  const start = new Date(Date.now() + 8 * 3600000 - (days - 1) * DAY_MS).toISOString().slice(0, 10);
  try {
    const d = await zhGet(env, `/api/v1/user/creator_account_stats?StartDate=${start}&EndDate=${end}&ContentType=all`);
    const m = d.Metrics || {}, t = m.Today || {};
    const daily = (d.FollowerDetails && d.FollowerDetails.Daily) || [];
    const fans = daily
      .filter((x) => x.Date >= start && x.Date <= end)
      .reduce((s, x) => s + (x.NetIncrease || 0), 0);
    const todayFans = (daily.find((x) => x.Date === end) || {}).NetIncrease || 0;
    const aud = d.Audience || {};
    const topN = (arr, n) =>
      (arr || [])
        .slice()
        .sort((a, b) => (b.Count || 0) - (a.Count || 0))
        .slice(0, n)
        .map((x) => ({ name: x.Name, count: x.Count || 0 }));
    return {
      totals: {
        view: (m.ViewCount || 0) + (m.PlayCount || 0),
        up: m.UpvoteCount || 0,
        collect: m.CollectCount || 0,
        share: m.ShareCount || 0,
        comment: m.CommentCount || 0,
        followers: fans,
      },
      today: {
        view: (t.ViewCount || 0) + (t.PlayCount || 0),
        up: t.UpvoteCount || 0,
        collect: t.CollectCount || 0,
        share: t.ShareCount || 0,
        comment: t.CommentCount || 0,
        followers: todayFans,
      },
      sources: (aud.Source || [])
        .map((x) => ({ name: x.Name, count: x.Count || 0, ratio: x.Ratio || 0 }))
        .sort((a, b) => b.count - a.count),
      age: topN(aud.Age, 3),
      location: topN(aud.Location, 5),
    };
  } catch {
    return null;
  }
}

export async function runCreator(env, days = 7) {
  const contents = await fetchRecent(env, days, 30);
  const statsMap = {};
  for (const c of contents) {
    try {
      const data = await zhGet(
        env,
        `/api/v1/user/creator_content_stats?ContentUrl=${encodeURIComponent(c.Url)}`
      );
      statsMap[c.Url] = (data.Items || [])[0] || null;
    } catch {
      statsMap[c.Url] = null;
    }
  }
  const agg = analyze(contents, statsMap);
  const acc = await accountStats(env, days);
  if (acc) Object.assign(agg, acc);
  let suggestions, suggestBy = "ai", suggestError = null;
  try {
    suggestions = await aiSuggest(env, agg, days);
  } catch (e) {
    suggestError = String((e && e.message) || e).slice(0, 200);
    console.error("AI suggest failed, fallback to rules:", suggestError);
    suggestions = suggest(agg, days);
    suggestBy = "rules";
  }
  const text = creatorText(agg, suggestions, days);
  const mp3 = await tts(text, env, { edgeStyle: "newscast" });
  const data = {
    generated: bjNow(),
    days,
    ...agg,
    suggestions,
    suggest_by: suggestBy,
    suggest_error: suggestError,
    text,
  };
  await env.REPORTS.put("creator:data", JSON.stringify(data));
  await env.REPORTS.put("creator:mp3", mp3);
  return { items: contents.length, audioBytes: mp3.byteLength };
}

/* ---------- 随车深度调研流水线（火山极速 ASR → 知乎直答 → 豆包 TTS → OSS） ---------- */

function clientIp(req) {
  const xff = req.headers.get("X-Forwarded-For") || "";
  const first = xff.split(",")[0].trim();
  return first || req.headers.get("X-Real-IP") || req.headers.get("CF-Connecting-IP") || "local";
}

function checkBucketRate(req, buckets, maxReq) {
  const ip = clientIp(req);
  const now = Date.now();
  if (buckets.size > 500) {
    for (const [k, arr] of buckets) {
      const kept = arr.filter((t) => now - t < RATE_WINDOW_MS);
      if (kept.length) buckets.set(k, kept);
      else buckets.delete(k);
    }
  }
  const hits = (buckets.get(ip) || []).filter((t) => now - t < RATE_WINDOW_MS);
  if (hits.length >= maxReq) return false;
  hits.push(now);
  buckets.set(ip, hits);
  return true;
}

function checkRateLimit(req) {
  return checkBucketRate(req, rateBuckets, RATE_MAX_REQ);
}

function safeEqual(a, b) {
  const sa = String(a || "").trim();
  const sb = String(b || "").trim();
  if (!sa || !sb) return false;
  const ba = Buffer.from(sa, "utf8");
  const bb = Buffer.from(sb, "utf8");
  if (ba.length !== bb.length) return false;
  return crypto.timingSafeEqual(ba, bb);
}

function parseCookies(req) {
  const raw = req.headers.get("Cookie") || "";
  const out = {};
  for (const part of raw.split(";")) {
    const idx = part.indexOf("=");
    if (idx <= 0) continue;
    const k = part.slice(0, idx).trim();
    const v = part.slice(idx + 1).trim();
    try {
      out[k] = decodeURIComponent(v);
    } catch {
      out[k] = v;
    }
  }
  return out;
}

function extractResearchKey(req) {
  const hdr = req.headers.get("X-Api-Key");
  if (hdr && hdr.trim()) return hdr.trim();
  const auth = req.headers.get("Authorization") || "";
  if (/^Bearer\s+/i.test(auth)) return auth.replace(/^Bearer\s+/i, "").trim();
  const cookies = parseCookies(req);
  if (cookies[RESEARCH_COOKIE_NAME]) return cookies[RESEARCH_COOKIE_NAME].trim();
  return "";
}

function makePinCookieToken(env) {
  const pin = String((env && env.CAR_PIN) || "").trim();
  const key = String((env && env.RESEARCH_KEY) || "").trim();
  if (!pin || !key) return "";
  return "pin:" + crypto.createHmac("sha256", key).update(`car_pin:${pin}`, "utf8").digest("hex").slice(0, 32);
}

function researchAuthState(req, env) {
  if (!env || !env.RESEARCH_KEY || !String(env.RESEARCH_KEY).trim()) {
    return { ok: false, status: 503, error: "服务尚未配置访问口令（RESEARCH_KEY）" };
  }
  const provided = extractResearchKey(req);
  const pinTok = makePinCookieToken(env);
  const validKey = provided && safeEqual(provided, env.RESEARCH_KEY);
  const validPinTok = provided && pinTok && safeEqual(provided, pinTok);
  if (!validKey && !validPinTok) {
    return { ok: false, status: 401, error: "需要访问口令或车机 PIN 才能使用私人车载功能" };
  }
  return { ok: true };
}

function isAdminAuthed(req, env) {
  return !!(env && env.REFRESH_KEY && safeEqual(req.headers.get("X-Refresh-Key"), env.REFRESH_KEY));
}

function researchCookieHeader(val, maxAgeSec) {
  return `${RESEARCH_COOKIE_NAME}=${encodeURIComponent(val)}; Path=/; Max-Age=${maxAgeSec}; HttpOnly; Secure; SameSite=Lax`;
}

function dailyResearchLimit(env) {
  const n = parseInt((env && env.RESEARCH_DAILY_LIMIT) || "", 10);
  return Number.isFinite(n) && n > 0 ? Math.min(n, 300) : RESEARCH_DAILY_LIMIT_DEFAULT;
}

function dailyQuotaKey() {
  return `quota:research:${bjDate()}`;
}

async function readDailyQuota(env) {
  const limit = dailyResearchLimit(env);
  const raw = await env.REPORTS.get(dailyQuotaKey());
  const used = parseInt(raw || "0", 10);
  return { used: Number.isFinite(used) && used > 0 ? used : 0, limit };
}

async function consumeDailyQuota(env) {
  const { used, limit } = await readDailyQuota(env);
  if (used >= limit) {
    return { ok: false, used, limit };
  }
  const next = used + 1;
  await env.REPORTS.put(dailyQuotaKey(), String(next), { expirationTtl: 2 * 86400 });
  return { ok: true, used: next, limit };
}

function researchPrompt(query) {
  return (
    `用户在车内向车载 AI 伙伴「小歌」提出深度问题：「${query}」。\n` +
    "请结合知乎高赞回答与社区真实经验进行深度调研分析，并严格只输出一个合法 JSON 对象（不要任何解释文字、不要 Markdown 代码块），字段如下：\n" +
    "{\n" +
    '  "speech": "口语播报稿：260到400字（适合1到2分钟车内收听），像懂行的朋友聊天，结构清晰有结论有依据，严禁出现网址、引用编号[1]、星号、井号或书面套话",\n' +
    '  "summary": "核心结论：1到2句话精炼概括最关键结论（90字以内）",\n' +
    '  "points": ["核心要点1（含具体论据或社区共识，65字以内）", "核心要点2", "核心要点3", "核心要点4"]\n' +
    "}\n" +
    "要求：全部使用简体中文；points 提供3到5条干货要点；不要说『找不到』『建议查看原文』。"
  );
}

function stripMarkup(s) {
  return String(s || "")
    .replace(/\[([^\]]+)\]\((https?:\/\/[^)]+)\)/g, "$1")
    .replace(/https?:\/\/\S+/g, "")
    .replace(/\[\d+\]/g, "")
    .replace(/[*#`_~>]+/g, "")
    .replace(/\r/g, "")
    .replace(/[ \t]+/g, " ")
    .replace(/\n{3,}/g, "\n\n")
    .trim();
}

function capSpeech(text, maxLen = RESEARCH_MAX_SPEECH_LEN) {
  const clean = stripMarkup(text).replace(/\n+/g, " ").replace(/\s+/g, " ").trim();
  if (clean.length <= maxLen) return clean;
  const slice = clean.slice(0, maxLen);
  const lastStop = Math.max(slice.lastIndexOf("。"), slice.lastIndexOf("！"), slice.lastIndexOf("？"));
  return (lastStop > maxLen * 0.55 ? slice.slice(0, lastStop + 1) : slice + "。").trim();
}

function parseResearchResult(raw, query) {
  const cleanedRaw = String(raw || "")
    .trim()
    .replace(/^```(?:json)?\s*/i, "")
    .replace(/\s*```$/, "")
    .trim();
  let obj = null;
  const m = cleanedRaw.match(/\{[\s\S]*\}/);
  if (m) {
    try {
      obj = JSON.parse(m[0]);
    } catch {
      obj = null;
    }
  }

  let speech = "";
  let summary = "";
  let points = [];

  if (obj && typeof obj === "object") {
    speech = capSpeech(obj.speech || obj.broadcast || obj.script || "");
    summary = stripMarkup(obj.summary || obj.conclusion || "").replace(/\n+/g, " ").slice(0, 180);
    if (Array.isArray(obj.points)) {
      points = obj.points
        .map((x) => stripMarkup(x).replace(/^[-•·\d.、\s]+/, "").trim())
        .filter(Boolean)
        .slice(0, 5)
        .map((x) => (x.length > 140 ? x.slice(0, 140) + "…" : x));
    }
  }

  if (!speech) {
    const plain = stripMarkup(cleanedRaw);
    const lines = plain.split("\n").map((l) => l.trim()).filter(Boolean);
    if (!points.length) {
      const bullets = lines
        .filter((l) => /^([-•·]|\d+[.、）)])/.test(l))
        .map((l) => l.replace(/^([-•·]|\d+[.、）)])\s*/, "").trim())
        .filter((l) => l.length >= 6);
      if (bullets.length) points = bullets.slice(0, 5);
    }
    speech = capSpeech(plain);
  }

  if (!speech) {
    throw new Error("知乎直答未返回有效播报内容");
  }

  if (!summary) {
    const sents = speech.split(/(?<=[。！？])/).map((s) => s.trim()).filter(Boolean);
    summary = (sents.slice(0, 2).join("") || speech).slice(0, 120);
  }

  if (!points.length) {
    const sents = speech.split(/(?<=[。！？])/).map((s) => s.trim()).filter((s) => s.length >= 8);
    points = sents.slice(0, 4).map((s) => (s.length > 120 ? s.slice(0, 120) + "…" : s));
    if (!points.length) points = [summary];
  }

  return { query, speech, summary, points };
}

function makeResearchId() {
  const ts = Date.now().toString(36);
  const rand = crypto.randomUUID().replace(/-/g, "").slice(0, 6);
  return `r_${ts}_${rand}`;
}

async function readResearchIndex(env) {
  const raw = await env.REPORTS.get("research:index");
  if (!raw) return [];
  try {
    const arr = JSON.parse(raw);
    return Array.isArray(arr) ? arr : [];
  } catch {
    return [];
  }
}

/* ---------- 动态 CORS 与响应工具 ---------- */

function buildCorsHeaders(req, env) {
  const configured = String((env && env.ALLOWED_ORIGINS) || "")
    .split(",")
    .map((s) => s.trim())
    .filter(Boolean);
  const allowList = configured.length ? configured : DEFAULT_ALLOWED_ORIGINS;
  const reqOrigin = req && req.headers ? req.headers.get("Origin") || "" : "";
  const matched = reqOrigin && allowList.includes(reqOrigin) ? reqOrigin : allowList[0];

  return {
    "Access-Control-Allow-Origin": matched,
    "Access-Control-Allow-Credentials": "true",
    "Access-Control-Allow-Methods": "GET, POST, OPTIONS",
    "Access-Control-Allow-Headers": "Content-Type, Authorization, X-Api-Key, X-Refresh-Key, X-Zhihu-Secret",
    Vary: "Origin",
  };
}

function makeResponders(req, env) {
  const cors = buildCorsHeaders(req, env);
  const json = (obj, status = 200, extraHeaders = {}) =>
    new Response(JSON.stringify(obj), {
      status,
      headers: {
        "Content-Type": "application/json; charset=utf-8",
        "Cache-Control": "no-store",
        ...cors,
        ...extraHeaders,
      },
    });
  const html = (body) =>
    new Response(body, {
      headers: {
        "Content-Type": "text/html; charset=utf-8",
        "Cache-Control": "no-store",
      },
    });
  return { cors, json, html };
}

async function kvJson(env, key, json) {
  const v = await env.REPORTS.get(key);
  return v ? json(JSON.parse(v)) : json({ empty: true }, 404);
}

async function kvAudio(env, key, req, cors, cacheControl = "public, max-age=3600") {
  const v = await env.REPORTS.get(key, "arrayBuffer");
  if (!v) return new Response("audio not generated yet", { status: 404, headers: cors });
  const total = v.byteLength;
  const baseHeaders = {
    "Content-Type": "audio/mpeg",
    "Accept-Ranges": "bytes",
    "Cache-Control": cacheControl,
    ...cors,
  };
  const range = req && req.headers && req.headers.get("Range");
  if (range) {
    const m = /^bytes=(\d*)-(\d*)$/.exec(range.trim());
    if (m) {
      let start = m[1] === "" ? 0 : parseInt(m[1], 10);
      let end = m[2] === "" ? total - 1 : parseInt(m[2], 10);
      if (m[1] === "" && m[2] !== "") {
        const suffix = parseInt(m[2], 10);
        start = Math.max(0, total - suffix);
        end = total - 1;
      }
      if (start >= total || start > end || Number.isNaN(start) || Number.isNaN(end)) {
        return new Response("Range Not Satisfiable", {
          status: 416,
          headers: { ...baseHeaders, "Content-Range": `bytes */${total}` },
        });
      }
      end = Math.min(end, total - 1);
      const slice = v.slice(start, end + 1);
      return new Response(req.method === "HEAD" ? null : slice, {
        status: 206,
        headers: {
          ...baseHeaders,
          "Content-Range": `bytes ${start}-${end}/${total}`,
          "Content-Length": String(slice.byteLength),
        },
      });
    }
  }
  return new Response(req && req.method === "HEAD" ? null : v, {
    headers: {
      ...baseHeaders,
      "Content-Length": String(total),
    },
  });
}

async function handleResearchPost(req, env, json) {
  const auth = researchAuthState(req, env);
  if (!auth.ok) {
    return json({ ok: false, authRequired: auth.status === 401, error: auth.error }, auth.status);
  }
  if (!checkRateLimit(req)) {
    return json({ ok: false, error: "请求过于频繁，请稍等 1 分钟后再试" }, 429, { "Retry-After": "60" });
  }

  const ct = (req.headers.get("Content-Type") || "").toLowerCase();
  let query = "";
  let audioBytes = null;
  let audioContentType = ct;
  let inputType = "text";

  try {
    if (ct.includes("application/json")) {
      const body = await req.json();
      query = String((body && body.query) || "").trim();
    } else if (ct.includes("multipart/form-data")) {
      const form = await req.formData();
      const textField = form.get("query");
      if (typeof textField === "string" && textField.trim()) query = textField.trim();
      let file = form.get("audio") || form.get("file");
      if (!file || typeof file === "string") {
        for (const [, v] of form.entries()) {
          if (v && typeof v === "object" && typeof v.arrayBuffer === "function") {
            file = v;
            break;
          }
        }
      }
      if (file && typeof file === "object" && typeof file.arrayBuffer === "function") {
        const ab = await file.arrayBuffer();
        if (ab.byteLength > 0) {
          audioBytes = new Uint8Array(ab);
          audioContentType = file.type || ct;
          inputType = "audio";
        }
      }
    } else if (ct.startsWith("audio/") || ct.includes("application/octet-stream")) {
      const ab = await req.arrayBuffer();
      if (ab.byteLength > 0) {
        audioBytes = new Uint8Array(ab);
        audioContentType = ct;
        inputType = "audio";
      }
    } else {
      const rawText = (await req.text()).trim();
      if (rawText.startsWith("{")) {
        const body = JSON.parse(rawText);
        query = String((body && body.query) || "").trim();
      } else {
        query = rawText;
      }
    }
  } catch (e) {
    return json({ ok: false, error: `请求解析失败：${String((e && e.message) || e)}` }, 400);
  }

  if (audioBytes) {
    if (audioBytes.byteLength > RESEARCH_MAX_AUDIO_BYTES) {
      return json(
        { ok: false, error: `音频文件过大（最大 ${Math.round(RESEARCH_MAX_AUDIO_BYTES / 1048576)}MB，建议控制在 60 秒以内）` },
        413
      );
    }
    if (audioBytes.byteLength < 100) {
      return json({ ok: false, error: "录音时长过短或音频为空，请重新提问" }, 400);
    }
  } else {
    query = query.replace(/\s+/g, " ").trim();
    if (!query) {
      return json({ ok: false, error: "请输入问题或录制清晰的中文语音" }, 400);
    }
    if (query.length > RESEARCH_MAX_QUERY_LEN) {
      return json({ ok: false, error: `问题长度不能超过 ${RESEARCH_MAX_QUERY_LEN} 字（当前 ${query.length} 字）` }, 400);
    }
  }

  const quota = await consumeDailyQuota(env);
  if (!quota.ok) {
    return json(
      { ok: false, error: `今日全站深度调研额度（${quota.limit} 次）已用完，明日 00:00 自动重置`, quota },
      429
    );
  }

  if (audioBytes && !query) {
    try {
      query = await transcribeWithVolcAsr(env, audioBytes, { contentType: audioContentType });
    } catch (e) {
      return json({ ok: false, stage: "asr", error: String((e && e.message) || e) }, 502);
    }
  }

  query = query.replace(/\s+/g, " ").trim();
  if (!query) {
    return json({ ok: false, error: "请输入问题或录制清晰的中文语音" }, 400);
  }
  if (query.length > RESEARCH_MAX_QUERY_LEN) {
    return json({ ok: false, error: `问题长度不能超过 ${RESEARCH_MAX_QUERY_LEN} 字（当前 ${query.length} 字）` }, 400);
  }

  let zhidaRaw;
  try {
    zhidaRaw = await zhida(env, researchPrompt(query), 28000);
  } catch (e) {
    return json(
      { ok: false, stage: "zhida", query, error: `知乎直答调用失败：${String((e && e.message) || e)}` },
      502
    );
  }

  let parsed;
  try {
    parsed = parseResearchResult(zhidaRaw, query);
  } catch (e) {
    return json({ ok: false, stage: "parse", query, error: String((e && e.message) || e) }, 502);
  }

  let mp3;
  try {
    mp3 = await tts(parsed.speech, env, { edgeStyle: "general" });
  } catch (e) {
    return json(
      {
        ok: false,
        stage: "tts",
        query,
        summary: parsed.summary,
        points: parsed.points,
        error: `语音合成失败：${String((e && e.message) || e)}`,
      },
      502
    );
  }

  const id = makeResearchId();
  const createdAt = bjNow();
  const audioUrl = `/audio/research/${id}.mp3`;
  const record = {
    id,
    query: parsed.query,
    summary: parsed.summary,
    points: parsed.points,
    speech: parsed.speech,
    audioUrl,
    createdAt,
    inputType,
    audioBytes: mp3.byteLength,
  };

  await env.REPORTS.put(`research:mp3:${id}`, mp3, { expirationTtl: RESEARCH_TTL_SEC });
  await env.REPORTS.put(`research:item:${id}`, JSON.stringify(record), { expirationTtl: RESEARCH_TTL_SEC });

  const idx = await readResearchIndex(env);
  const nextIdx = [record, ...idx.filter((x) => x && x.id !== id)].slice(0, RESEARCH_MAX_HISTORY);
  await env.REPORTS.put("research:index", JSON.stringify(nextIdx));

  return json({
    id: record.id,
    query: record.query,
    summary: record.summary,
    points: record.points,
    speech: record.speech,
    audioUrl: record.audioUrl,
    createdAt: record.createdAt,
    quota: { used: quota.used, limit: quota.limit },
  });
}

async function handleResearchList(req, u, env, json) {
  const auth = researchAuthState(req, env);
  if (!auth.ok) {
    return json({ ok: false, authRequired: auth.status === 401, error: auth.error }, auth.status);
  }
  const limitRaw = parseInt(u.searchParams.get("limit") || "20", 10);
  const offsetRaw = parseInt(u.searchParams.get("offset") || "0", 10);
  const limit = Number.isFinite(limitRaw) ? Math.min(Math.max(1, limitRaw), RESEARCH_MAX_HISTORY) : 20;
  const offset = Number.isFinite(offsetRaw) ? Math.max(0, offsetRaw) : 0;
  const [all, quota] = await Promise.all([readResearchIndex(env), readDailyQuota(env)]);
  const items = all.slice(offset, offset + limit);
  return json({
    items,
    total: all.length,
    limit,
    offset,
    quota,
  });
}

async function handleResearchAuth(req, env, json) {
  if (!checkBucketRate(req, authRateBuckets, AUTH_RATE_MAX_REQ)) {
    return json({ ok: false, error: "尝试次数过多，请 1 分钟后再试" }, 429, { "Retry-After": "60" });
  }
  if (!env || !env.RESEARCH_KEY || !String(env.RESEARCH_KEY).trim()) {
    return json({ ok: false, error: "服务尚未配置访问口令（RESEARCH_KEY）" }, 503);
  }
  let provided = req.headers.get("X-Api-Key") || "";
  if (!provided) {
    const body = await req.json().catch(() => ({}));
    provided = String((body && body.key) || "").trim();
  }
  const matchKey = safeEqual(provided, env.RESEARCH_KEY);
  const carPin = String((env && env.CAR_PIN) || "").trim();
  const matchPin = !!(carPin && safeEqual(provided, carPin));
  if (!matchKey && !matchPin) {
    return json({ ok: false, authRequired: true, error: "PIN 或访问口令不正确，请重试" }, 401);
  }
  const cookieVal = matchKey ? env.RESEARCH_KEY.trim() : makePinCookieToken(env);
  const quota = await readDailyQuota(env);
  return json(
    { ok: true, quota },
    200,
    { "Set-Cookie": researchCookieHeader(cookieVal, RESEARCH_COOKIE_MAX_AGE_SEC) }
  );
}

function handleResearchLogout(json) {
  return json(
    { ok: true },
    200,
    { "Set-Cookie": researchCookieHeader("", 0) }
  );
}

function resolveExhaustWebDir(env) {
  if (env && env.EXHAUST_WEB_DIR && fs.existsSync(env.EXHAUST_WEB_DIR)) {
    return env.EXHAUST_WEB_DIR;
  }
  const bundled = path.resolve(__appDir, "../web");
  if (fs.existsSync(bundled)) return bundled;
  const repoWeb = path.resolve(__appDir, "../../car-firmware/main/web");
  if (fs.existsSync(repoWeb)) return repoWeb;
  return "";
}

function loadExhaustAsset(env, filename, injectNav = false) {
  const dir = resolveExhaustWebDir(env);
  if (!dir) return null;
  const fullPath = path.join(dir, filename);
  if (!fs.existsSync(fullPath)) return null;
  const stat = fs.statSync(fullPath);
  const cacheKey = `${fullPath}:${injectNav ? "nav" : "raw"}:${stat.mtimeMs}:${stat.size}`;
  if (exhaustAssetCache.has(cacheKey)) return exhaustAssetCache.get(cacheKey);

  let raw = fs.readFileSync(fullPath);
  if (injectNav) {
    const htmlStr = raw.toString("utf8").replace('<div class="wrap">', `<div class="wrap">\n  ${exhaustNavSnippet()}`);
    raw = Buffer.from(htmlStr, "utf8");
  }
  const gzip = gzipSync(raw, { level: 6 });
  const etag = `"${crypto.createHash("sha1").update(raw).digest("hex").slice(0, 16)}"`;
  const entry = { raw, gzip, etag };
  exhaustAssetCache.set(cacheKey, entry);
  return entry;
}

function respondStaticAsset(req, entry, contentType, cacheControl) {
  const inm = (req.headers.get("If-None-Match") || "").trim();
  if (inm && inm === entry.etag) {
    return new Response(null, {
      status: 304,
      headers: { ETag: entry.etag, "Cache-Control": cacheControl, Vary: "Accept-Encoding" },
    });
  }
  const ae = (req.headers.get("Accept-Encoding") || "").toLowerCase();
  const useGzip = ae.includes("gzip");
  const body = useGzip ? entry.gzip : entry.raw;
  const headers = {
    "Content-Type": contentType,
    "Cache-Control": cacheControl,
    ETag: entry.etag,
    Vary: "Accept-Encoding",
    "Content-Length": String(body.byteLength),
  };
  if (useGzip) headers["Content-Encoding"] = "gzip";
  return new Response(req.method === "HEAD" ? null : body, { status: 200, headers });
}

export async function handleFetch(req, env) {
  const { cors, json, html } = makeResponders(req, env);
  if (req.method === "OPTIONS") {
    return new Response(null, { status: 204, headers: cors });
  }

  const u = new URL(req.url);
  const p = u.pathname;

  if (p === "/healthz") {
    return json({
      ok: true,
      runtime: "aliyun-fc",
      storage: env.REPORTS && env.REPORTS.backend ? env.REPORTS.backend : "unknown",
      time: bjNow(),
    });
  }

  if (p === "/api/debug") {
    if (!isAdminAuthed(req, env)) return json({ error: "forbidden" }, 403);
    const step = u.searchParams.get("step") || "envinfo";
    try {
      if (step === "hot") {
        const d = await zhGet(env, "/api/v1/content/hot_list?Limit=2");
        return json({ ok: true, titles: (d.Items || []).map((i) => i.Title) });
      }
      if (step === "envinfo") {
        return json({
          ok: true,
          runtime: "aliyun-fc",
          storageBackend: env.REPORTS && env.REPORTS.backend,
          ossBucket: (env.REPORTS && env.REPORTS.bucket) || null,
          ossEndpoint: (env.REPORTS && env.REPORTS.endpoint) || null,
          hasSecret: !!env.ZHIHU_ACCESS_SECRET,
          hasDoubaoAuth: hasDoubaoAuth(env),
          hasVolcAsrAuth: hasVolcAsrAuth(env),
          hasArkLlm: !!(env.ARK_API_KEY && env.ARK_MODEL),
          hasResearchKey: !!(env.RESEARCH_KEY && String(env.RESEARCH_KEY).trim()),
          hasCarPin: !!(env.CAR_PIN && String(env.CAR_PIN).trim()),
          dailyLimit: dailyResearchLimit(env),
        });
      }
      if (step === "zhida") {
        const t = await zhida(env, "用一句话介绍知乎热榜是什么");
        return json({ ok: true, answer: t });
      }
      if (step === "tts") {
        const speaker = u.searchParams.get("speaker") || undefined;
        const resourceId = u.searchParams.get("resource") || undefined;
        const sample =
          u.searchParams.get("text") ||
          "你好，我是小歌，正在通过阿里云香港节点为你测试车载播报效果，听起来是不是顺滑多了？";
        const res = await ttsWithMeta(env, sample, { speaker, resourceId, edgeStyle: "general" });
        await env.REPORTS.put("debug:mp3", res.mp3, { expirationTtl: 3600 });
        return json({
          ok: true,
          hasDoubaoAuth: hasDoubaoAuth(env),
          provider: res.provider,
          speaker: res.speaker,
          resourceId: res.resourceId || null,
          doubaoError: res.doubaoError,
          bytes: res.mp3.byteLength,
          audioUrl: "/audio/debug.mp3",
        });
      }
      if (step === "asr") {
        if (req.method === "POST") {
          const ab = await req.arrayBuffer();
          if (ab.byteLength < 100) return json({ ok: false, error: "请 POST 上传一段 WAV 音频" }, 400);
          const text = await transcribeWithVolcAsr(env, new Uint8Array(ab), {
            contentType: req.headers.get("Content-Type") || "audio/wav",
          });
          return json({ ok: true, text });
        }
        return json({
          ok: hasVolcAsrAuth(env),
          hasVolcAsrAuth: hasVolcAsrAuth(env),
          resourceId: env.VOLC_ASR_RESOURCE_ID || "volc.bigasr.auc_turbo",
          hint: "用 POST 上传 audio/wav 到 /api/debug?step=asr 可实测火山 ASR 转写",
        });
      }
      if (step === "kv" || step === "oss") {
        await env.REPORTS.put("debug:kv", "ok");
        const v = await env.REPORTS.get("debug:kv");
        return json({ ok: true, backend: env.REPORTS && env.REPORTS.backend, read: v });
      }
      if (step === "acme" && req.method === "POST") {
        const body = await req.json().catch(() => ({}));
        const token = String((body && body.token) || "").trim();
        const content = String((body && body.content) || "").trim();
        if (!/^[a-zA-Z0-9_-]{16,128}$/.test(token) || !content || content.length > 512) {
          return json({ ok: false, error: "invalid acme challenge payload" }, 400);
        }
        await env.REPORTS.put(`acme:${token}`, content);
        return json({ ok: true, token });
      }
      return json({ error: "unknown step" }, 400);
    } catch (e) {
      return json({ ok: false, step, error: String((e && e.message) || e) }, 500);
    }
  }

  if (p === "/api/refresh" && req.method === "POST") {
    if (!isAdminAuthed(req, env)) return json({ error: "forbidden" }, 403);
    const body = await req.json().catch(() => ({}));
    const which = body.which || "all";
    const out = {};
    try {
      if (which !== "creator") out.morning = await runMorning(env);
      if (which !== "morning") out.creator = await runCreator(env);
    } catch (e) {
      return json(
        {
          ok: false,
          error: String((e && e.message) || e),
          stack: String((e && e.stack) || "").split("\n").slice(0, 4),
        },
        500
      );
    }
    return json({ ok: true, ...out });
  }

  if (p === "/api/research/auth" && req.method === "POST") return handleResearchAuth(req, env, json);
  if (p === "/api/research/logout" && req.method === "POST") return handleResearchLogout(json);
  if (p === "/api/research" && req.method === "POST") return handleResearchPost(req, env, json);
  if (p === "/api/research/list" && req.method === "GET") return handleResearchList(req, u, env, json);

  const researchItemMatch = p.match(/^\/api\/research\/([a-zA-Z0-9_-]{4,64})$/);
  if (researchItemMatch && req.method === "GET") {
    const auth = researchAuthState(req, env);
    if (!auth.ok) return json({ ok: false, authRequired: auth.status === 401, error: auth.error }, auth.status);
    return kvJson(env, `research:item:${researchItemMatch[1]}`, json);
  }

  const researchAudioMatch = p.match(/^\/audio\/research\/([a-zA-Z0-9_-]{4,64})\.mp3$/);
  if (researchAudioMatch && (req.method === "GET" || req.method === "HEAD")) {
    const auth = researchAuthState(req, env);
    if (!auth.ok) return new Response("unauthorized", { status: auth.status, headers: cors });
    return kvAudio(env, `research:mp3:${researchAudioMatch[1]}`, req, cors, "private, max-age=3600");
  }

  const acmeMatch = p.match(/^\/\.well-known\/acme-challenge\/([a-zA-Z0-9_-]{16,128})$/);
  if (acmeMatch && (req.method === "GET" || req.method === "HEAD")) {
    const val = await env.REPORTS.get(`acme:${acmeMatch[1]}`);
    if (!val) return new Response("Not found", { status: 404 });
    return new Response(req.method === "HEAD" ? null : val, {
      status: 200,
      headers: {
        "Content-Type": "text/plain; charset=utf-8",
        "Cache-Control": "no-store",
      },
    });
  }

  if (p === "/api/morning") return kvJson(env, "morning:data", json);
  if (p === "/api/creator") return kvJson(env, "creator:data", json);
  if (p === "/audio/morning.mp3") return kvAudio(env, "morning:mp3", req, cors);
  if (p === "/audio/weekly.mp3") return kvAudio(env, "creator:mp3", req, cors);
  if (p === "/audio/debug.mp3") {
    if (!isAdminAuthed(req, env)) return new Response("forbidden", { status: 403, headers: cors });
    return kvAudio(env, "debug:mp3", req, cors, "no-store");
  }
  if (p === "/exhaust") {
    return new Response(null, { status: 302, headers: { Location: "/exhaust/" } });
  }
  if ((p === "/exhaust/" || p === "/exhaust/index.html") && (req.method === "GET" || req.method === "HEAD")) {
    const entry = loadExhaustAsset(env, "exhaust_cockpit.html", true);
    if (!entry) return new Response("exhaust cockpit not bundled", { status: 404 });
    return respondStaticAsset(req, entry, "text/html; charset=utf-8", "public, no-cache");
  }
  const exhaustJsMatch = p.match(/^\/exhaust\/([a-z0-9_]+\.js)$/);
  if (exhaustJsMatch && EXHAUST_JS_FILES.has(exhaustJsMatch[1]) && (req.method === "GET" || req.method === "HEAD")) {
    const entry = loadExhaustAsset(env, exhaustJsMatch[1], false);
    if (!entry) return new Response("asset not found", { status: 404 });
    return respondStaticAsset(req, entry, "application/javascript; charset=utf-8", "public, max-age=86400");
  }
  if (p === "/research" || p === "/research/") return html(researchPage());
  if (p === "/creator" || p === "/creator/") return html(creatorPage());
  if (p === "/" || p === "/index.html") return html(morningPage());
  return new Response("Not found", { status: 404 });
}
