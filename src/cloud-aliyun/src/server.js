/**
 * 阿里云函数计算 FC 3.0 Web 函数 HTTP 服务入口（Node.js 20+ 原生，零外部依赖）。
 *
 * 安全与运行特性：
 * 1. 动态读取 FC 每次请求头注入的最新 STS 临时凭证（x-fc-access-key-*），防止长驻实例 STS 过期；
 * 2. 请求体硬上限（默认 4.5MB），防大包耗尽内存与带宽；
 * 3. 可选 Host 白名单（ALLOWED_HOSTS，例如 car.ginado.ai,zhihu.ginado.ai），屏蔽对 FC 默认域名的公网扫描；
 * 4. 原生适配 FC 3.0 定时触发器：仅当 x-fc-control-path === "/invoke" 时执行定时早报/周报任务，公网不可伪造。
 */
import http from "node:http";
import { handleFetch, runCreator, runMorning } from "./app.js";
import { createStore } from "./oss-kv.js";

const MAX_BODY_BYTES = Number(process.env.MAX_BODY_BYTES) || Math.floor(4.5 * 1024 * 1024);

function extractFcCreds(nodeReq) {
  const id = nodeReq.headers["x-fc-access-key-id"];
  const secret = nodeReq.headers["x-fc-access-key-secret"];
  const token = nodeReq.headers["x-fc-security-token"];
  if (id && secret) {
    return {
      accessKeyId: String(id).trim(),
      accessKeySecret: String(secret).trim(),
      stsToken: String(token || "").trim(),
    };
  }
  return null;
}

function isAllowedHost(nodeReq, env) {
  const raw = String(env.ALLOWED_HOSTS || "").trim();
  if (!raw) return true;
  const allow = raw
    .split(",")
    .map((h) => h.trim().toLowerCase())
    .filter(Boolean);
  if (!allow.length) return true;

  const hostHeader = String(nodeReq.headers.host || "").trim().toLowerCase();
  const hostNoPort = hostHeader.replace(/:\d+$/, "");
  if (hostNoPort === "localhost" || hostNoPort === "127.0.0.1") return true;
  return allow.includes(hostHeader) || allow.includes(hostNoPort);
}

function readNodeBody(nodeReq, maxBytes) {
  return new Promise((resolve, reject) => {
    const chunks = [];
    let total = 0;
    let aborted = false;

    nodeReq.on("data", (chunk) => {
      if (aborted) return;
      total += chunk.length;
      if (total > maxBytes) {
        aborted = true;
        const err = new Error("Payload Too Large");
        err.statusCode = 413;
        reject(err);
        nodeReq.destroy();
        return;
      }
      chunks.push(chunk);
    });

    nodeReq.on("end", () => {
      if (!aborted) resolve(Buffer.concat(chunks));
    });
    nodeReq.on("error", (err) => {
      if (!aborted) reject(err);
    });
  });
}

async function handleTimerInvoke(nodeReq, nodeRes, baseEnv) {
  const bodyBuf = await readNodeBody(nodeReq, 256 * 1024);
  const rawText = bodyBuf.toString("utf8").trim();
  let event = {};
  try {
    event = rawText ? JSON.parse(rawText) : {};
  } catch {
    event = { payload: rawText };
  }

  let payload = event.payload !== undefined ? event.payload : event;
  if (typeof payload === "string") {
    try {
      payload = JSON.parse(payload);
    } catch {
      payload = { which: payload.trim() };
    }
  }
  const which = String((payload && payload.which) || "morning").trim().toLowerCase();
  const reqEnv = {
    ...baseEnv,
    REPORTS: createStore(baseEnv, extractFcCreds(nodeReq)),
  };

  const out = {};
  if (which === "creator" || which === "weekly") {
    out.creator = await runCreator(reqEnv);
  } else if (which === "all") {
    out.morning = await runMorning(reqEnv);
    out.creator = await runCreator(reqEnv);
  } else {
    out.morning = await runMorning(reqEnv);
  }

  const resBody = JSON.stringify({ ok: true, trigger: event.triggerName || "timer", which, ...out });
  nodeRes.writeHead(200, { "Content-Type": "application/json; charset=utf-8" });
  nodeRes.end(resBody);
}

export function createRequestHandler(envOverride = null) {
  return async (nodeReq, nodeRes) => {
    const baseEnv = envOverride || process.env;
    try {
      const controlPath = String(nodeReq.headers["x-fc-control-path"] || "").trim();
      const rawUrl = nodeReq.url || "/";

      // 1. FC 3.0 事件/定时触发器入口（只有 FC 底层控制路径为 /invoke 时才放行，公网无法伪造）
      if (controlPath === "/invoke" && nodeReq.method === "POST") {
        await handleTimerInvoke(nodeReq, nodeRes, baseEnv);
        return;
      }

      // 2. Host 白名单校验（防扫描器通过 FC 默认域名扫接口；/healthz 豁免供健康检查）
      if (rawUrl !== "/healthz" && !isAllowedHost(nodeReq, baseEnv)) {
        nodeRes.writeHead(403, { "Content-Type": "text/plain; charset=utf-8" });
        nodeRes.end("Forbidden host");
        return;
      }

      // 3. 构造标准 Web Request 并交给业务处理
      const proto = String(nodeReq.headers["x-forwarded-proto"] || "https").split(",")[0].trim();
      const host = String(nodeReq.headers.host || "127.0.0.1");
      const fullUrl = `${proto}://${host}${rawUrl}`;

      const method = (nodeReq.method || "GET").toUpperCase();
      let bodyBuf = null;
      if (method !== "GET" && method !== "HEAD" && method !== "OPTIONS") {
        bodyBuf = await readNodeBody(nodeReq, MAX_BODY_BYTES);
      }

      const headers = new Headers();
      for (const [k, v] of Object.entries(nodeReq.headers)) {
        if (v === undefined) continue;
        // 剥离 FC 内部敏感凭证头，不向业务 Request 透传
        if (k.startsWith("x-fc-access-key") || k === "x-fc-security-token") continue;
        if (Array.isArray(v)) {
          for (const item of v) headers.append(k, item);
        } else {
          headers.set(k, v);
        }
      }

      const webReq = new Request(fullUrl, {
        method,
        headers,
        body: bodyBuf && bodyBuf.length > 0 ? bodyBuf : undefined,
      });

      const reqEnv = {
        ...baseEnv,
        REPORTS: createStore(baseEnv, extractFcCreds(nodeReq)),
      };

      const webRes = await handleFetch(webReq, reqEnv);

      const outHeaders = {};
      const setCookies = typeof webRes.headers.getSetCookie === "function" ? webRes.headers.getSetCookie() : [];
      webRes.headers.forEach((value, key) => {
        if (key.toLowerCase() === "set-cookie") return;
        outHeaders[key] = value;
      });
      if (setCookies.length) {
        outHeaders["set-cookie"] = setCookies;
      }

      nodeRes.writeHead(webRes.status, outHeaders);
      if (method === "HEAD" || !webRes.body) {
        nodeRes.end();
        return;
      }
      const resBuf = Buffer.from(await webRes.arrayBuffer());
      nodeRes.end(resBuf);
    } catch (e) {
      const status = e && e.statusCode ? e.statusCode : 500;
      console.error("[xiaoge-fc] request error:", e && e.message ? e.message : e);
      if (!nodeRes.headersSent) {
        nodeRes.writeHead(status, { "Content-Type": "application/json; charset=utf-8" });
      }
      nodeRes.end(
        JSON.stringify({
          ok: false,
          error: status === 413 ? "请求体过大（上限 4.5MB）" : String((e && e.message) || e),
        })
      );
    }
  };
}

export function createAppServer(envOverride = null) {
  return http.createServer(createRequestHandler(envOverride));
}

// 直接运行时启动监听（单测 import 时不自动监听）
const isMain =
  process.argv[1] &&
  import.meta.url.endsWith(process.argv[1].replace(/\\/g, "/").replace(/^([A-Za-z]:)/, "/$1"));

if (isMain || process.env.FC_SERVER_PORT) {
  const port = Number(process.env.FC_SERVER_PORT || process.env.PORT || 9000);
  const server = createAppServer();
  server.listen(port, "0.0.0.0", () => {
    const mode = process.env.OSS_BUCKET ? `oss(${process.env.OSS_BUCKET})` : "local-store";
    console.log(`[xiaoge-fc] listening on 0.0.0.0:${port}, storage=${mode}`);
  });
}
