/**
 * 一键将 src/cloud-aliyun 最新代码打包并部署到阿里云香港 FC 3.0（无需网页手动上传 ZIP）。
 *
 * 采用阿里云 OpenAPI V3 (ACS3-HMAC-SHA256) 原生 HTTPS 直传，
 * 自动复用 `~/.aliyun/config.json` 中 `--profile xiaoge` 的凭证（全程内存签名、不输出明文），
 * 彻底规避 Windows 命令行 32KB 参数长度限制。
 *
 * 用法：node src/cloud-aliyun/scripts/deploy.mjs
 */
import crypto from "node:crypto";
import { execFileSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const rootDir = path.resolve(__dirname, "..");
const repoRoot = path.resolve(rootDir, "../..");
const exhaustWebDir = path.join(repoRoot, "src/car-firmware/main/web");
const zipPath = path.join(rootDir, "xiaoge-fc.zip");
const EXHAUST_ASSETS = [
  "exhaust_cockpit.html",
  "exhaust_samples.js",
  "ferrari812_bank.js",
  "gt3_bank.js",
  "amgv8_bank.js",
  "golfr_bank.js",
];

const PROFILE = process.env.ALIYUN_PROFILE || "xiaoge";
const REGION = "cn-hongkong";
const FUNC = "xiaoge-car-brain";
const HOST = `fcv3.${REGION}.aliyuncs.com`;
const API_VERSION = "2023-03-30";

function loadAliyunProfile(profileName) {
  const cfgPath = path.join(os.homedir(), ".aliyun", "config.json");
  if (!fs.existsSync(cfgPath)) {
    throw new Error(`找不到阿里云 CLI 配置文件: ${cfgPath}`);
  }
  const cfg = JSON.parse(fs.readFileSync(cfgPath, "utf8"));
  const prof = (cfg.profiles || []).find((p) => p && p.name === profileName);
  if (!prof || !prof.access_key_id || !prof.access_key_secret) {
    throw new Error(`未在 ${cfgPath} 中找到有效的 profile "${profileName}"`);
  }
  return {
    accessKeyId: String(prof.access_key_id).trim(),
    accessKeySecret: String(prof.access_key_secret).trim(),
  };
}

const sha256Hex = (data) => crypto.createHash("sha256").update(data).digest("hex");

async function fc3Request({ method, pathname, action, bodyObj, creds }) {
  const bodyStr = bodyObj ? JSON.stringify(bodyObj) : "";
  const payloadHash = sha256Hex(bodyStr);
  const isoDate = new Date().toISOString().replace(/\.\d{3}Z$/, "Z");
  const nonce = crypto.randomUUID();

  const headersToSign = {
    "content-type": "application/json; charset=utf-8",
    host: HOST,
    "x-acs-action": action,
    "x-acs-content-sha256": payloadHash,
    "x-acs-date": isoDate,
    "x-acs-signature-nonce": nonce,
    "x-acs-version": API_VERSION,
  };

  const sortedKeys = Object.keys(headersToSign).sort();
  const canonicalHeaders = sortedKeys.map((k) => `${k}:${headersToSign[k]}\n`).join("");
  const signedHeaders = sortedKeys.join(";");
  const canonicalRequest = [
    method.toUpperCase(),
    pathname,
    "",
    canonicalHeaders,
    signedHeaders,
    payloadHash,
  ].join("\n");

  const stringToSign = `ACS3-HMAC-SHA256\n${sha256Hex(canonicalRequest)}`;
  const signature = crypto
    .createHmac("sha256", creds.accessKeySecret)
    .update(stringToSign, "utf8")
    .digest("hex");

  const authorization =
    `ACS3-HMAC-SHA256 Credential=${creds.accessKeyId},SignedHeaders=${signedHeaders},Signature=${signature}`;

  const r = await fetch(`https://${HOST}${pathname}`, {
    method,
    headers: {
      ...headersToSign,
      Authorization: authorization,
    },
    body: bodyStr || undefined,
    signal: AbortSignal.timeout(60000),
  });
  const text = await r.text();
  if (!r.ok) {
    throw new Error(`FC3 ${action} 失败 (HTTP ${r.status}): ${text.slice(0, 300)}`);
  }
  return JSON.parse(text);
}

async function main() {
  console.log(">>> 1/2 打包 package.json + src/ + 四车无损声浪 web/ ...");
  const stageDir = fs.mkdtempSync(path.join(os.tmpdir(), "xiaoge-fc-stage-"));
  try {
    fs.copyFileSync(path.join(rootDir, "package.json"), path.join(stageDir, "package.json"));
    fs.cpSync(path.join(rootDir, "src"), path.join(stageDir, "src"), { recursive: true });

    const targetWebDir = path.join(stageDir, "web");
    fs.mkdirSync(targetWebDir, { recursive: true });
    let webCount = 0;
    for (const fn of EXHAUST_ASSETS) {
      const srcFile = path.join(exhaustWebDir, fn);
      if (!fs.existsSync(srcFile)) {
        throw new Error(`缺少声浪网页资源: ${srcFile}`);
      }
      fs.copyFileSync(srcFile, path.join(targetWebDir, fn));
      webCount++;
    }
    console.log(`    已暂存 ${webCount} 个声浪网页及 24-bit FLAC 采样文件（不污染 Git 目录）`);

    execFileSync("tar", ["-a", "-c", "-f", zipPath, "-C", stageDir, "package.json", "src", "web"], {
      stdio: "inherit",
    });
  } finally {
    fs.rmSync(stageDir, { recursive: true, force: true });
  }
  const zipBytes = fs.readFileSync(zipPath);
  console.log(`OK: ${path.basename(zipPath)} (${(zipBytes.length / 1024 / 1024).toFixed(2)} MB)`);

  console.log(`>>> 2/2 通过 ACS3 OpenAPI V3 推送代码到香港 FC (${FUNC}) ...`);
  const creds = loadAliyunProfile(PROFILE);
  const res = await fc3Request({
    method: "PUT",
    pathname: `/${API_VERSION}/functions/${encodeURIComponent(FUNC)}`,
    action: "UpdateFunction",
    bodyObj: {
      code: { zipFile: zipBytes.toString("base64") },
    },
    creds,
  });
  console.log("OK: 部署成功!", {
    functionName: res.functionName,
    codeSize: res.codeSize,
    lastModifiedTime: res.lastModifiedTime,
  });
}

main().catch((e) => {
  console.error("DEPLOY FAILED:", e.message || e);
  process.exit(1);
});
