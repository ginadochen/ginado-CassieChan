/**
 * 全自动 Let's Encrypt ACME v2 (HTTP-01) 证书申请 / 续签 & 一键部署到阿里云香港 FC 3.0。
 *
 * 优势：
 * - 零第三方 npm 依赖，无需 Cloudflare API Token，无需手动添加 TXT 记录；
 * - 利用已指向香港 FC 的自定义域名，通过管理员接口写入临时 HTTP-01 challenge 到 OSS（2 天自动过期）；
 * - 签发标准 2048-bit RSA 证书（90 天，ESP32 mbedTLS 与阿里云 FC 100% 兼容）并自动更新到 FC 3.0；
 * - 证书与账户私钥仅保存在被 .gitignore 忽略的 `.local/acme/` 目录，严禁入库。
 *
 * 用法：
 *   node src/cloud-aliyun/scripts/renew-ssl.mjs
 * 可选环境变量：
 *   DOMAIN=car.ginado.ai  ACME_EMAIL=you@example.com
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

const DOMAIN = String(process.env.DOMAIN || "car.ginado.ai").trim();
const REGION = "cn-hongkong";
const FUNC = "xiaoge-car-brain";
const CLI = process.env.ALIYUN_CLI || "aliyun";
const PROFILE = process.env.ALIYUN_PROFILE || "xiaoge";
const OPENSSL = process.env.OPENSSL_BIN || "openssl";
const DIRECTORY_URL =
  process.env.ACME_DIRECTORY || "https://acme-v02.api.letsencrypt.org/directory";

const acmeDir = path.join(repoRoot, ".local", "acme");
const domainDir = path.join(acmeDir, DOMAIN);
const accountKeyPath = path.join(acmeDir, "account.key.pem");

const b64u = (buf) =>
  Buffer.from(buf).toString("base64").replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/g, "");

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

function readEnvVal(key) {
  if (process.env[key]) return process.env[key].trim();
  if (!fs.existsSync(envFile)) return "";
  const m = fs.readFileSync(envFile, "utf8").match(new RegExp(`^${key}=(.*)$`, "m"));
  return m ? m[1].trim().replace(/^["']|["']$/g, "") : "";
}

function runCli(args) {
  for (let i = 1; i <= 3; i++) {
    try {
      return execFileSync(CLI, args, { encoding: "utf8", stdio: ["ignore", "pipe", "pipe"] }).trim();
    } catch (e) {
      const msg = (e.stderr || e.stdout || e.message || "").toString();
      if (i === 3) throw new Error(msg);
    }
  }
}

function loadOrCreateAccountKey() {
  fs.mkdirSync(acmeDir, { recursive: true });
  if (fs.existsSync(accountKeyPath)) {
    return crypto.createPrivateKey(fs.readFileSync(accountKeyPath, "utf8"));
  }
  const { privateKey } = crypto.generateKeyPairSync("ec", { namedCurve: "P-256" });
  fs.writeFileSync(accountKeyPath, privateKey.export({ type: "pkcs8", format: "pem" }), { mode: 0o600 });
  return privateKey;
}

function computeJwkAndThumbprint(privateKey) {
  const pub = crypto.createPublicKey(privateKey).export({ format: "jwk" });
  const jwk = { crv: pub.crv, kty: pub.kty, x: pub.x, y: pub.y };
  const thumbprint = b64u(crypto.createHash("sha256").update(JSON.stringify(jwk)).digest());
  return { jwk, thumbprint };
}

class AcmeClient {
  constructor(directory, privateKey) {
    this.directory = directory;
    this.privateKey = privateKey;
    const { jwk, thumbprint } = computeJwkAndThumbprint(privateKey);
    this.jwk = jwk;
    this.thumbprint = thumbprint;
    this.kid = null;
    this.nonce = null;
  }

  async fetchNonce() {
    const r = await fetch(this.directory.newNonce, { method: "HEAD", signal: AbortSignal.timeout(20000) });
    const n = r.headers.get("replay-nonce");
    if (!n) throw new Error("ACME newNonce missing replay-nonce header");
    this.nonce = n;
    return n;
  }

  async post(url, payload, useJwk = false) {
    for (let attempt = 0; attempt < 3; attempt++) {
      const nonce = this.nonce || (await this.fetchNonce());
      this.nonce = null;

      const protectedObj = { alg: "ES256", nonce, url };
      if (useJwk) protectedObj.jwk = this.jwk;
      else protectedObj.kid = this.kid;

      const protectedB64 = b64u(JSON.stringify(protectedObj));
      const payloadB64 = payload === "" ? "" : b64u(JSON.stringify(payload));
      const signingInput = `${protectedB64}.${payloadB64}`;
      const sig = crypto.sign("sha256", Buffer.from(signingInput, "utf8"), {
        key: this.privateKey,
        dsaEncoding: "ieee-p1363",
      });

      const r = await fetch(url, {
        method: "POST",
        headers: { "Content-Type": "application/jose+json" },
        body: JSON.stringify({
          protected: protectedB64,
          payload: payloadB64,
          signature: b64u(sig),
        }),
        signal: AbortSignal.timeout(30000),
      });

      const nextNonce = r.headers.get("replay-nonce");
      if (nextNonce) this.nonce = nextNonce;

      const raw = await r.text();
      if (r.status === 400 && raw.includes("badNonce") && attempt < 2) {
        continue;
      }
      return { status: r.status, headers: r.headers, text: raw };
    }
    throw new Error(`ACME POST ${url} exceeded retries`);
  }
}

function getExistingCustomDomain() {
  try {
    const out = runCli([
      "--profile", PROFILE,
      "fc", "GetCustomDomain",
      "--region", REGION,
      "--domainName", DOMAIN,
      "--read-timeout", "30",
    ]);
    return JSON.parse(out);
  } catch (e) {
    if (String(e.message || "").includes("DomainNameNotFound") || String(e.message || "").includes("404")) {
      return null;
    }
    throw e;
  }
}

function ensureHttpDomainBinding() {
  const existing = getExistingCustomDomain();
  const routeConfig = {
    routes: [
      {
        path: "/*",
        functionName: FUNC,
        qualifier: "LATEST",
      },
    ],
  };

  if (!existing) {
    console.log(`>>> 创建 FC 自定义域名 ${DOMAIN}（先启用 HTTP 以完成 ACME HTTP-01 验证）...`);
    runCli([
      "--profile", PROFILE,
      "fc", "CreateCustomDomain",
      "--region", REGION,
      "--read-timeout", "30",
      "--body", JSON.stringify({
        domainName: DOMAIN,
        protocol: "HTTP",
        routeConfig,
      }),
    ]);
    return;
  }

  if (!String(existing.protocol || "").includes("HTTP")) {
    console.log(`>>> 临时开启 ${DOMAIN} 的 HTTP 协议以便 HTTP-01 验证...`);
    runCli([
      "--profile", PROFILE,
      "fc", "UpdateCustomDomain",
      "--region", REGION,
      "--domainName", DOMAIN,
      "--read-timeout", "30",
      "--body", JSON.stringify({
        protocol: "HTTP,HTTPS",
        routeConfig,
      }),
    ]);
  }
}

async function uploadCertToFc(fullchainPem, privkeyPem) {
  const dateTag = new Date().toISOString().slice(0, 10).replace(/-/g, "");
  console.log(`>>> 正在上传证书到阿里云香港 FC 3.0 自定义域名 ${DOMAIN}...`);
  runCli([
    "--profile", PROFILE,
    "fc", "UpdateCustomDomain",
    "--region", REGION,
    "--domainName", DOMAIN,
    "--read-timeout", "30",
    "--body", JSON.stringify({
      protocol: "HTTP,HTTPS",
      routeConfig: {
        routes: [{ path: "/*", functionName: FUNC, qualifier: "LATEST" }],
      },
      certConfig: {
        certName: `${DOMAIN.replace(/\./g, "-")}-${dateTag}`,
        certificate: fullchainPem,
        privateKey: privkeyPem,
      },
    }),
  ]);
  console.log("OK: FC 3.0 HTTPS 证书绑定完成!");

  await sleep(3000);
  const t0 = Date.now();
  const httpsRes = await fetch(`https://${DOMAIN}/healthz`, { signal: AbortSignal.timeout(15000) });
  console.log(`>>> 实测 https://${DOMAIN}/healthz: HTTP ${httpsRes.status} (${Date.now() - t0}ms): ${await httpsRes.text()}`);
}

async function main() {
  const keyPath = path.join(domainDir, "privkey.pem");
  const fullchainPath = path.join(domainDir, "fullchain.pem");

  if (process.argv.includes("--upload-only")) {
    const fullchainPem = fs.readFileSync(fullchainPath, "utf8").trim() + "\n";
    const privkeyPem = fs.readFileSync(keyPath, "utf8").trim() + "\n";
    await uploadCertToFc(fullchainPem, privkeyPem);
    return;
  }

  const refreshKey = readEnvVal("REFRESH_KEY");
  if (!refreshKey) {
    throw new Error("未在 src/cloud-aliyun/.env.local 找到 REFRESH_KEY，请先运行 sync-env.mjs");
  }

  // 1. 确保 FC 侧已绑定自定义域名且可 HTTP 访问
  ensureHttpDomainBinding();

  let httpReady = false;
  for (let i = 0; i < 6; i++) {
    try {
      const r = await fetch(`http://${DOMAIN}/healthz`, { signal: AbortSignal.timeout(10000) });
      if (r.ok) {
        console.log(`OK: http://${DOMAIN}/healthz -> HTTP ${r.status}`);
        httpReady = true;
        break;
      }
    } catch {
      // wait for FC route propagation
    }
    await sleep(2500);
  }
  if (!httpReady) {
    throw new Error(`http://${DOMAIN}/healthz 无法访问，请检查 DNS CNAME 与 FC 域名绑定`);
  }

  // 2. 初始化 ACME v2 客户端与账户
  console.log(">>> 连接 Let's Encrypt ACME v2 目录...");
  const dirRes = await fetch(DIRECTORY_URL, { signal: AbortSignal.timeout(20000) });
  if (!dirRes.ok) throw new Error(`拉取 ACME 目录失败: HTTP ${dirRes.status}`);
  const directory = await dirRes.json();

  const accountKey = loadOrCreateAccountKey();
  const acme = new AcmeClient(directory, accountKey);

  const accPayload = { termsOfServiceAgreed: true };
  const email = String(process.env.ACME_EMAIL || "").trim();
  if (email) accPayload.contact = [`mailto:${email}`];

  const accRes = await acme.post(directory.newAccount, accPayload, true);
  if (accRes.status !== 200 && accRes.status !== 201) {
    throw new Error(`注册 ACME 账户失败 (HTTP ${accRes.status}): ${accRes.text}`);
  }
  acme.kid = accRes.headers.get("location");
  console.log("OK: Let's Encrypt 账户就绪");

  // 3. 创建证书订单
  const orderRes = await acme.post(directory.newOrder, {
    identifiers: [{ type: "dns", value: DOMAIN }],
  });
  if (orderRes.status !== 201) {
    throw new Error(`创建订单失败 (HTTP ${orderRes.status}): ${orderRes.text}`);
  }
  const orderUrl = orderRes.headers.get("location");
  let order = JSON.parse(orderRes.text);

  // 4. 完成 HTTP-01 挑战
  for (const authzUrl of order.authorizations || []) {
    const authzRes = await acme.post(authzUrl, "");
    let authz = JSON.parse(authzRes.text);
    if (authz.status === "valid") {
      console.log(`OK: 域名 ${DOMAIN} 授权已处于 valid 状态`);
      continue;
    }
    const ch = (authz.challenges || []).find((c) => c.type === "http-01");
    if (!ch) throw new Error("未找到 http-01 挑战");

    const keyAuth = `${ch.token}.${acme.thumbprint}`;
    console.log(`>>> 写入 HTTP-01 挑战令牌到香港 OSS...`);
    const putRes = await fetch(`http://${DOMAIN}/api/debug?step=acme`, {
      method: "POST",
      headers: {
        "Content-Type": "application/json",
        "X-Refresh-Key": refreshKey,
      },
      body: JSON.stringify({ token: ch.token, content: keyAuth }),
      signal: AbortSignal.timeout(15000),
    });
    if (!putRes.ok) {
      throw new Error(`写入 ACME challenge 失败 (HTTP ${putRes.status}): ${await putRes.text()}`);
    }

    // 自检挑战地址可读
    const verifySelf = await fetch(`http://${DOMAIN}/.well-known/acme-challenge/${ch.token}`, {
      signal: AbortSignal.timeout(15000),
    });
    const selfText = (await verifySelf.text()).trim();
    if (selfText !== keyAuth) {
      throw new Error(`挑战自检不匹配: got=${selfText.slice(0, 60)}`);
    }
    console.log("OK: HTTP-01 挑战地址本地自检通过，通知 Let's Encrypt 校验...");

    const trigRes = await acme.post(ch.url, {});
    if (trigRes.status >= 400) {
      throw new Error(`触发校验失败 (HTTP ${trigRes.status}): ${trigRes.text}`);
    }

    for (let i = 0; i < 25; i++) {
      await sleep(2500);
      const poll = await acme.post(authzUrl, "");
      authz = JSON.parse(poll.text);
      if (authz.status === "valid") break;
      if (authz.status === "invalid") {
        throw new Error(`Let's Encrypt 校验失败: ${JSON.stringify(authz.challenges)}`);
      }
    }
    if (authz.status !== "valid") {
      throw new Error(`Let's Encrypt 校验超时，当前状态: ${authz.status}`);
    }
    console.log("OK: Let's Encrypt 域名所有权验证通过!");
  }

  // 5. 生成 2048-bit RSA 私钥与 CSR，签发证书
  fs.mkdirSync(domainDir, { recursive: true });
  const csrDerPath = path.join(domainDir, "domain.csr.der");

  execFileSync(OPENSSL, ["genrsa", "-out", keyPath, "2048"], { stdio: "ignore" });
  execFileSync(
    OPENSSL,
    [
      "req", "-new",
      "-key", keyPath,
      "-subj", `/CN=${DOMAIN}`,
      "-addext", `subjectAltName=DNS:${DOMAIN}`,
      "-outform", "DER",
      "-out", csrDerPath,
    ],
    { stdio: "ignore" }
  );

  const csrDer = fs.readFileSync(csrDerPath);
  const finRes = await acme.post(order.finalize, { csr: b64u(csrDer) });
  if (finRes.status >= 400) {
    throw new Error(`提交 CSR 签发失败 (HTTP ${finRes.status}): ${finRes.text}`);
  }

  for (let i = 0; i < 20; i++) {
    const poll = await acme.post(orderUrl, "");
    order = JSON.parse(poll.text);
    if (order.status === "valid" && order.certificate) break;
    if (order.status === "invalid") {
      throw new Error(`证书订单失败: ${poll.text}`);
    }
    await sleep(2000);
  }
  if (!order.certificate) throw new Error("等待证书签发超时");

  const certRes = await acme.post(order.certificate, "");
  if (certRes.status !== 200 || !certRes.text.includes("BEGIN CERTIFICATE")) {
    throw new Error(`下载证书失败 (HTTP ${certRes.status})`);
  }

  const fullchainPem = certRes.text.trim() + "\n";
  const privkeyPem = fs.readFileSync(keyPath, "utf8").trim() + "\n";
  fs.writeFileSync(fullchainPath, fullchainPem, "utf8");
  fs.rmSync(csrDerPath, { force: true });

  const certInfo = execFileSync(OPENSSL, ["x509", "-in", fullchainPath, "-noout", "-issuer", "-dates"], {
    encoding: "utf8",
  }).trim();
  console.log("OK: 正式证书已签发并保存至 .local/acme/:\n" + certInfo);

  // 6. 自动绑定证书到阿里云香港 FC 3.0 自定义域名并实测 HTTPS
  await uploadCertToFc(fullchainPem, privkeyPem);
}

main().catch((e) => {
  console.error("RENEW SSL FAILED:", e.message || e);
  process.exit(1);
});
