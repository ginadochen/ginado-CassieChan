/**
 * 读取本地 src/cloud-aliyun/.env.local（已被 .gitignore 忽略），
 * 安全合并并同步到阿里云香港 FC 3.0 函数 xiaoge-car-brain，随后自动执行云端全链路验收。
 * 全程不在控制台输出任何密钥明文。
 */
import crypto from "node:crypto";
import { execFileSync } from "node:child_process";
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const rootDir = path.resolve(__dirname, "..");
const repoRoot = path.resolve(rootDir, "../..");
const envFile = path.join(rootDir, ".env.local");
const localConfigH = path.join(repoRoot, "src/car-firmware/main/local_config.h");

const CLI = process.env.ALIYUN_CLI || "aliyun";
const PROFILE = process.env.ALIYUN_PROFILE || "xiaoge";
const REGION = "cn-hongkong";
const FUNC = "xiaoge-car-brain";

function runCli(args) {
  for (let i = 1; i <= 3; i++) {
    try {
      return execFileSync(CLI, args, { encoding: "utf8", stdio: ["ignore", "pipe", "pipe"] }).trim();
    } catch (e) {
      if (i === 3) throw new Error((e.stderr || e.stdout || e.message || "").toString());
    }
  }
}

function parseEnvFile(filePath) {
  if (!fs.existsSync(filePath)) {
    throw new Error(`找不到 ${filePath}，请先创建并填写密钥`);
  }
  const map = {};
  for (const line of fs.readFileSync(filePath, "utf8").split(/\r?\n/)) {
    const trimmed = line.trim();
    if (!trimmed || trimmed.startsWith("#")) continue;
    const eq = trimmed.indexOf("=");
    if (eq <= 0) continue;
    const k = trimmed.slice(0, eq).trim();
    let v = trimmed.slice(eq + 1).trim();
    if ((v.startsWith('"') && v.endsWith('"')) || (v.startsWith("'") && v.endsWith("'"))) {
      v = v.slice(1, -1);
    }
    map[k] = v;
  }
  return map;
}

function upsertEnvLine(filePath, key, val) {
  const raw = fs.readFileSync(filePath, "utf8");
  const re = new RegExp(`^${key}=.*$`, "m");
  const next = re.test(raw) ? raw.replace(re, `${key}=${val}`) : `${raw.trimEnd()}\n${key}=${val}\n`;
  fs.writeFileSync(filePath, next, "utf8");
}

function readCarApiKeyFromLocalConfig() {
  if (!fs.existsSync(localConfigH)) return "";
  const txt = fs.readFileSync(localConfigH, "utf8");
  const m = txt.match(/#define\s+CAR_API_KEY\s+"([^"]*)"/);
  return m && m[1] ? m[1].trim() : "";
}

async function main() {
  const local = parseEnvFile(envFile);

  if (!local.RESEARCH_KEY) {
    const existing = readCarApiKeyFromLocalConfig();
    if (existing) {
      local.RESEARCH_KEY = existing;
      console.log("INFO: RESEARCH_KEY 留空，已自动复用 local_config.h 中的 CAR_API_KEY");
    } else {
      local.RESEARCH_KEY = crypto.randomBytes(16).toString("hex");
      upsertEnvLine(envFile, "RESEARCH_KEY", local.RESEARCH_KEY);
      console.log("INFO: RESEARCH_KEY 已自动生成并写入 .env.local");
    }
  }

  if (!local.REFRESH_KEY) {
    local.REFRESH_KEY = crypto.randomBytes(16).toString("hex");
    upsertEnvLine(envFile, "REFRESH_KEY", local.REFRESH_KEY);
    console.log("INFO: REFRESH_KEY 已自动生成并写入 .env.local");
  }

  const required = ["ZHIHU_ACCESS_SECRET", "DOUBAO_API_KEY", "VOLC_ASR_APP_ID", "VOLC_ASR_ACCESS_TOKEN"];
  const missing = required.filter((k) => !local[k]);
  if (missing.length) {
    console.error("ERROR: 以下必填项在 src/cloud-aliyun/.env.local 中尚未填写：", missing.join(", "));
    process.exit(1);
  }

  const fn = JSON.parse(
    runCli(["--profile", PROFILE, "fc", "GetFunction", "--region", REGION, "--functionName", FUNC, "--read-timeout", "30"])
  );

  const mergedEnv = {
    ...(fn.environmentVariables || {}),
    OSS_BUCKET: "xiaoge-car-data",
    OSS_REGION: "oss-cn-hongkong",
    OSS_INTERNAL: "true",
    RESEARCH_DAILY_LIMIT: local.RESEARCH_DAILY_LIMIT || "30",
    ALLOWED_ORIGINS: local.ALLOWED_ORIGINS || "https://car.ginado.ai,https://zhihu.ginado.ai",
    ZHIHU_ACCESS_SECRET: local.ZHIHU_ACCESS_SECRET,
    DOUBAO_API_KEY: local.DOUBAO_API_KEY,
    VOLC_ASR_APP_ID: local.VOLC_ASR_APP_ID,
    VOLC_ASR_ACCESS_TOKEN: local.VOLC_ASR_ACCESS_TOKEN,
    RESEARCH_KEY: local.RESEARCH_KEY,
    REFRESH_KEY: local.REFRESH_KEY,
  };
  if (local.ALLOWED_HOSTS) mergedEnv.ALLOWED_HOSTS = local.ALLOWED_HOSTS;
  if (local.CAR_PIN) mergedEnv.CAR_PIN = local.CAR_PIN;

  console.log(">>> 正在同步环境变量到阿里云香港 FC 3.0 ...");
  runCli([
    "--profile", PROFILE,
    "fc", "UpdateFunction",
    "--region", REGION,
    "--functionName", FUNC,
    "--read-timeout", "30",
    "--body", JSON.stringify({ environmentVariables: mergedEnv }),
  ]);
  console.log("OK: 环境变量已更新（已保留系统 PATH/NODE_PATH/LD_LIBRARY_PATH）");

  const list = JSON.parse(
    runCli(["--profile", PROFILE, "fc", "ListTriggers", "--region", REGION, "--functionName", FUNC, "--read-timeout", "30"])
  );
  const httpTrig = (list.triggers || []).find((t) => t.triggerType === "http");
  const baseUrl = httpTrig && httpTrig.httpTrigger && httpTrig.httpTrigger.urlInternet;
  if (!baseUrl) {
    console.log("WARN: 未获取到 HTTP 触发器公网地址，跳过在线验收");
    return;
  }

  console.log(`>>> 正在验收香港节点：${baseUrl}`);
  const hdrs = { "X-Refresh-Key": local.REFRESH_KEY };

  for (const step of ["envinfo", "oss", "asr", "zhida", "tts"]) {
    const t0 = Date.now();
    const r = await fetch(`${baseUrl}/api/debug?step=${step}`, {
      headers: hdrs,
      signal: AbortSignal.timeout(35000),
    });
    const text = await r.text();
    console.log(`[验收 ${step}] HTTP ${r.status} (${Date.now() - t0}ms): ${text.slice(0, 260)}`);
  }
}

main().catch((e) => {
  console.error("FAILED:", e.message || e);
  process.exit(1);
});
