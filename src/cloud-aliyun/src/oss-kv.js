/**
 * 零依赖存储适配层：与 Cloudflare KV 的 `.get(key, type)` / `.put(key, val, opts)` 接口保持 100% 兼容。
 *
 * 1. 生产模式（已配置 OSS_BUCKET）：直连阿里云 OSS REST API（HMAC-SHA1 V1 签名 + STS Token 支持）。
 *    - 在阿里云函数计算 FC 3.0（中国香港）运行时，默认走内网 Endpoint（oss-cn-hongkong-internal.aliyuncs.com），
 *      零公网流量费、延迟个位数毫秒；
 *    - 优先使用 FC 每次请求头注入的最新临时凭证（x-fc-access-key-*），避免 Web 函数实例长驻后 STS 过期。
 * 2. 本地开发模式（未配置 OSS_BUCKET 或 STORAGE_MODE=local）：落盘到 `.local-store/`，便于本机零成本调试与单测。
 */
import crypto from "node:crypto";
import fs from "node:fs/promises";
import path from "node:path";

const PREFIX_SAFE_RE = /^[a-zA-Z0-9._-]+$/;

function shortHash(input) {
  return crypto.createHash("sha256").update(String(input)).digest("hex").slice(0, 20);
}

/**
 * 将原有逻辑 KV Key 规范化为纯 ASCII、支持 OSS 生命周期分前缀清理的对象路径。
 * 注意：research:index 放在 research/index.json，单条记录与音频放在 research/items/ 与 research/mp3/，
 * 以便 OSS 生命周期规则只自动清理单条记录与音频（30天），绝不误删索引文件。
 */
export function mapKeyToObjectPath(key, prefix = "") {
  const cleanPrefix = String(prefix || "").replace(/^\/+|\/+$/g, "");
  let rel;

  if (key === "morning:data") {
    rel = "morning/data.json";
  } else if (key === "morning:mp3") {
    rel = "morning/morning.mp3";
  } else if (key === "creator:data") {
    rel = "creator/data.json";
  } else if (key === "creator:mp3") {
    rel = "creator/weekly.mp3";
  } else if (key === "research:index") {
    rel = "research/index.json";
  } else if (key.startsWith("research:item:")) {
    const id = key.slice("research:item:".length);
    rel = `research/items/${PREFIX_SAFE_RE.test(id) ? id : shortHash(id)}.json`;
  } else if (key.startsWith("research:mp3:")) {
    const id = key.slice("research:mp3:".length);
    rel = `research/mp3/${PREFIX_SAFE_RE.test(id) ? id : shortHash(id)}.mp3`;
  } else if (key.startsWith("quota:research:")) {
    const day = key.slice("quota:research:".length);
    rel = `quota/research/${PREFIX_SAFE_RE.test(day) ? day : shortHash(day)}.txt`;
  } else if (key.startsWith("mc:")) {
    const parts = key.split(":");
    const day = PREFIX_SAFE_RE.test(parts[1] || "") ? parts[1] : "d";
    rel = `cache/mc/${day}_${shortHash(key)}.txt`;
  } else if (key.startsWith("debug:")) {
    const name = key.slice("debug:".length);
    const safe = PREFIX_SAFE_RE.test(name) ? name : shortHash(name);
    rel = `debug/${safe}`;
  } else if (key.startsWith("acme:")) {
    const token = key.slice("acme:".length);
    const safe = PREFIX_SAFE_RE.test(token) ? token : shortHash(token);
    rel = `debug/acme/${safe}.txt`;
  } else {
    rel = `misc/${shortHash(key)}.dat`;
  }

  return cleanPrefix ? `${cleanPrefix}/${rel}` : rel;
}

function guessContentType(objectKey, value) {
  if (objectKey.endsWith(".mp3")) return "audio/mpeg";
  if (objectKey.endsWith(".json")) return "application/json; charset=utf-8";
  if (typeof value === "string") return "text/plain; charset=utf-8";
  return "application/octet-stream";
}

export function buildOssV1Auth({
  method,
  bucket,
  objectKey,
  contentType = "",
  contentMd5 = "",
  date,
  stsToken = "",
  accessKeyId,
  accessKeySecret,
}) {
  const canonicalOssHeaders = stsToken ? `x-oss-security-token:${stsToken}\n` : "";
  const canonicalResource = `/${bucket}/${objectKey}`;
  const stringToSign = [
    method.toUpperCase(),
    contentMd5,
    contentType,
    date,
    `${canonicalOssHeaders}${canonicalResource}`,
  ].join("\n");

  const signature = crypto
    .createHmac("sha1", accessKeySecret)
    .update(stringToSign, "utf8")
    .digest("base64");

  return {
    authorization: `OSS ${accessKeyId}:${signature}`,
    stringToSign,
  };
}

function resolveOssEndpoint(env) {
  if (env.OSS_ENDPOINT && String(env.OSS_ENDPOINT).trim()) {
    return String(env.OSS_ENDPOINT).trim().replace(/^https?:\/\//i, "").replace(/\/+$/, "");
  }
  const region = String(env.OSS_REGION || "oss-cn-hongkong").trim();
  const useInternal = String(env.OSS_INTERNAL ?? "true").toLowerCase() !== "false";
  return useInternal ? `${region}-internal.aliyuncs.com` : `${region}.aliyuncs.com`;
}

export function createOssStore(env, reqCreds = null) {
  const bucket = String(env.OSS_BUCKET || "").trim();
  const prefix = String(env.OSS_PREFIX || "").trim();
  const endpoint = resolveOssEndpoint(env);
  const protocol = String(env.OSS_SECURE ?? "true").toLowerCase() === "false" ? "http" : "https";

  function getCredentials() {
    const fromHeader =
      reqCreds && reqCreds.accessKeyId && reqCreds.accessKeySecret ? reqCreds : null;
    if (fromHeader) return fromHeader;

    const accessKeyId =
      env.OSS_ACCESS_KEY_ID ||
      env.ALIBABA_CLOUD_ACCESS_KEY_ID ||
      env.FC_ACCESS_KEY_ID ||
      "";
    const accessKeySecret =
      env.OSS_ACCESS_KEY_SECRET ||
      env.ALIBABA_CLOUD_ACCESS_KEY_SECRET ||
      env.FC_ACCESS_KEY_SECRET ||
      "";
    const stsToken =
      env.OSS_SECURITY_TOKEN ||
      env.ALIBABA_CLOUD_SECURITY_TOKEN ||
      env.FC_SECURITY_TOKEN ||
      "";

    if (!accessKeyId || !accessKeySecret) {
      throw new Error(
        "未获取到 OSS 访问凭证：请给 FC 函数绑定最小权限 RAM 角色，或配置 OSS_ACCESS_KEY_ID / OSS_ACCESS_KEY_SECRET"
      );
    }
    return {
      accessKeyId: String(accessKeyId).trim(),
      accessKeySecret: String(accessKeySecret).trim(),
      stsToken: String(stsToken || "").trim(),
    };
  }

  async function requestOss(method, objectKey, body = null, contentType = "") {
    const creds = getCredentials();
    const date = new Date().toUTCString();
    const { authorization } = buildOssV1Auth({
      method,
      bucket,
      objectKey,
      contentType,
      date,
      stsToken: creds.stsToken,
      accessKeyId: creds.accessKeyId,
      accessKeySecret: creds.accessKeySecret,
    });

    const headers = {
      Date: date,
      Authorization: authorization,
    };
    if (contentType) headers["Content-Type"] = contentType;
    if (creds.stsToken) headers["x-oss-security-token"] = creds.stsToken;

    const url = `${protocol}://${bucket}.${endpoint}/${objectKey}`;
    const init = {
      method,
      headers,
      signal: AbortSignal.timeout(15000),
    };
    if (body !== null) init.body = body;

    return fetch(url, init);
  }

  return {
    backend: "oss",
    bucket,
    endpoint,

    async get(key, type = "text") {
      const objectKey = mapKeyToObjectPath(key, prefix);
      const r = await requestOss("GET", objectKey);
      if (r.status === 404) return null;
      if (!r.ok) {
        const msg = (await r.text().catch(() => "")).slice(0, 200);
        throw new Error(`OSS GET ${objectKey} 失败 (HTTP ${r.status}): ${msg}`);
      }
      if (type === "arrayBuffer") return r.arrayBuffer();
      if (type === "json") return r.json();
      return r.text();
    },

    async put(key, value) {
      const objectKey = mapKeyToObjectPath(key, prefix);
      const contentType = guessContentType(objectKey, value);
      const body =
        typeof value === "string"
          ? Buffer.from(value, "utf8")
          : value instanceof ArrayBuffer
            ? Buffer.from(value)
            : Buffer.from(value.buffer, value.byteOffset, value.byteLength);

      const r = await requestOss("PUT", objectKey, body, contentType);
      if (!r.ok) {
        const msg = (await r.text().catch(() => "")).slice(0, 200);
        throw new Error(`OSS PUT ${objectKey} 失败 (HTTP ${r.status}): ${msg}`);
      }
    },
  };
}

export function createLocalFileStore(baseDir) {
  const root = path.resolve(baseDir || path.join(process.cwd(), ".local-store"));

  return {
    backend: "local",
    root,

    async get(key, type = "text") {
      const objectKey = mapKeyToObjectPath(key);
      const fullPath = path.join(root, objectKey);
      try {
        const buf = await fs.readFile(fullPath);
        if (type === "arrayBuffer") {
          return buf.buffer.slice(buf.byteOffset, buf.byteOffset + buf.byteLength);
        }
        const str = buf.toString("utf8");
        if (type === "json") return JSON.parse(str);
        return str;
      } catch (e) {
        if (e && e.code === "ENOENT") return null;
        throw e;
      }
    },

    async put(key, value) {
      const objectKey = mapKeyToObjectPath(key);
      const fullPath = path.join(root, objectKey);
      await fs.mkdir(path.dirname(fullPath), { recursive: true });
      const buf =
        typeof value === "string"
          ? Buffer.from(value, "utf8")
          : value instanceof ArrayBuffer
            ? Buffer.from(value)
            : Buffer.from(value.buffer, value.byteOffset, value.byteLength);
      await fs.writeFile(fullPath, buf);
    },
  };
}

export function createStore(env, reqCreds = null) {
  const mode = String(env.STORAGE_MODE || "").trim().toLowerCase();
  if (mode === "local" || !String(env.OSS_BUCKET || "").trim()) {
    return createLocalFileStore(env.LOCAL_STORE_DIR);
  }
  return createOssStore(env, reqCreds);
}
