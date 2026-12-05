import assert from "node:assert/strict";
import { EventEmitter } from "node:events";
import fs from "node:fs/promises";
import os from "node:os";
import path from "node:path";
import { createRequestHandler } from "../src/server.js";
import { buildOssV1Auth, mapKeyToObjectPath } from "../src/oss-kv.js";
import { buildVolcAsrHeaders, buildVolcAsrPayload, detectAudioFormat } from "../src/volc-asr.js";

function invokeHandler(handler, { method = "GET", url = "/", headers = {}, body = null }) {
  return new Promise((resolve, reject) => {
    const req = new EventEmitter();
    req.method = method;
    req.url = url;
    req.headers = Object.fromEntries(
      Object.entries({ host: "car.ginado.ai", ...headers }).map(([k, v]) => [k.toLowerCase(), v])
    );
    req.destroy = () => {};

    let statusCode = 200;
    let resHeaders = {};
    const outChunks = [];
    const res = {
      headersSent: false,
      writeHead(code, hdrs = {}) {
        statusCode = code;
        resHeaders = Object.fromEntries(
          Object.entries(hdrs).map(([k, v]) => [k.toLowerCase(), v])
        );
        this.headersSent = true;
      },
      end(chunk) {
        if (chunk) outChunks.push(Buffer.isBuffer(chunk) ? chunk : Buffer.from(chunk));
        const buf = Buffer.concat(outChunks);
        resolve({
          status: statusCode,
          headers: resHeaders,
          body: buf,
          text: () => buf.toString("utf8"),
          json: () => JSON.parse(buf.toString("utf8")),
        });
      },
    };

    Promise.resolve(handler(req, res)).catch(reject);

    queueMicrotask(() => {
      if (body !== null) {
        req.emit("data", Buffer.isBuffer(body) ? body : Buffer.from(body));
      }
      req.emit("end");
    });
  });
}

async function run() {
  // 1. OSS Key 映射与生命周期前缀校验
  assert.equal(mapKeyToObjectPath("morning:data"), "morning/data.json");
  assert.equal(mapKeyToObjectPath("research:index"), "research/index.json");
  assert.equal(mapKeyToObjectPath("research:item:r_abc123"), "research/items/r_abc123.json");
  assert.equal(mapKeyToObjectPath("research:mp3:r_abc123"), "research/mp3/r_abc123.mp3");
  const cnKey = mapKeyToObjectPath("mc:2026-12-03:为什么理想L8这么受欢迎？");
  assert.match(cnKey, /^cache\/mc\/2026-12-03_[a-f0-9]{20}\.txt$/);

  // 2. OSS V1 签名格式（含 STS Token）
  const auth = buildOssV1Auth({
    method: "PUT",
    bucket: "xiaoge-car-data",
    objectKey: "morning/data.json",
    contentType: "application/json; charset=utf-8",
    date: "Thu, 03 Dec 2026 10:00:00 GMT",
    stsToken: "STS.TESTTOKEN",
    accessKeyId: "STS.KEYID",
    accessKeySecret: "TESTSECRET",
  });
  assert.ok(auth.authorization.startsWith("OSS STS.KEYID:"));
  assert.ok(auth.stringToSign.includes("x-oss-security-token:STS.TESTTOKEN\n/xiaoge-car-data/morning/data.json"));

  // 3. 火山引擎极速 ASR 请求头（复用 DOUBAO_API_KEY + 专属覆盖）与格式魔数探测
  const reusedHeaders = buildVolcAsrHeaders({ DOUBAO_API_KEY: "demo-doubao-key" }, "req-1");
  assert.equal(reusedHeaders["X-Api-Key"], "demo-doubao-key");
  assert.equal(reusedHeaders["X-Api-Resource-Id"], "volc.bigasr.auc_turbo");
  assert.equal(reusedHeaders["X-Api-Sequence"], "-1");

  const appPairHeaders = buildVolcAsrHeaders(
    { VOLC_ASR_APP_ID: "app123", VOLC_ASR_ACCESS_TOKEN: "tok456", DOUBAO_API_KEY: "ignored" },
    "req-2"
  );
  assert.equal(appPairHeaders["X-Api-App-Key"], "app123");
  assert.equal(appPairHeaders["X-Api-Access-Key"], "tok456");
  assert.equal(appPairHeaders["X-Api-Key"], undefined);

  const wavStub = new Uint8Array([
    0x52, 0x49, 0x46, 0x46, 0x24, 0x00, 0x00, 0x00,
    0x57, 0x41, 0x56, 0x45, 0x66, 0x6d, 0x74, 0x20,
  ]);
  assert.equal(detectAudioFormat(wavStub), "wav");
  const webmStub = new Uint8Array([0x1a, 0x45, 0xdf, 0xa3, 0, 0, 0, 0, 0, 0, 0, 0]);
  assert.equal(detectAudioFormat(webmStub), "webm");
  const payload = buildVolcAsrPayload(wavStub);
  assert.equal(payload.audio.format, "wav");
  assert.equal(payload.audio.rate, 16000);
  assert.equal(payload.request.model_name, "bigmodel");
  assert.ok(payload.audio.data.length > 0);

  // 4. 测试完整 HTTP 处理器路由、鉴权、Range 音频流、Host 拦截、定时触发防伪造与超大包体拦截
  const tmpDir = await fs.mkdtemp(path.join(os.tmpdir(), "xiaoge-aliyun-test-"));
  const testEnv = {
    STORAGE_MODE: "local",
    LOCAL_STORE_DIR: tmpDir,
    RESEARCH_KEY: "test-research-key-32chars-000001",
    CAR_PIN: "246810",
    REFRESH_KEY: "test-refresh-key-32chars-000002",
    DOUBAO_API_KEY: "test-doubao-key",
    ALLOWED_ORIGINS: "https://car.ginado.ai,https://zhihu.ginado.ai",
    ALLOWED_HOSTS: "car.ginado.ai,zhihu.ginado.ai",
  };
  const handler = createRequestHandler(testEnv);

  try {
    // /healthz
    const hz = await invokeHandler(handler, { url: "/healthz" });
    assert.equal(hz.status, 200);
    assert.equal(hz.json().ok, true);
    assert.equal(hz.json().storage, "local");

    // 首页 HTML（含 4 栏导航与战斗声浪入口）
    const home = await invokeHandler(handler, { url: "/" });
    assert.equal(home.status, 200);
    assert.ok(home.text().includes("知乎早报"));
    assert.ok(home.text().includes("战斗声浪"));
    assert.ok(home.text().includes("/exhaust/"));

    // 未鉴权 /api/debug 必须 403
    const dbg403 = await invokeHandler(handler, { url: "/api/debug?step=envinfo" });
    assert.equal(dbg403.status, 403);

    // 鉴权 /api/debug?step=envinfo & step=oss & step=asr
    const dbgEnv = await invokeHandler(handler, {
      url: "/api/debug?step=envinfo",
      headers: { "X-Refresh-Key": testEnv.REFRESH_KEY },
    });
    assert.equal(dbgEnv.status, 200);
    assert.equal(dbgEnv.json().hasVolcAsrAuth, true);
    assert.equal(dbgEnv.json().hasDoubaoAuth, true);

    const dbgOss = await invokeHandler(handler, {
      url: "/api/debug?step=oss",
      headers: { "X-Refresh-Key": testEnv.REFRESH_KEY },
    });
    assert.equal(dbgOss.status, 200);
    assert.equal(dbgOss.json().read, "ok");

    const dbgAsr = await invokeHandler(handler, {
      url: "/api/debug?step=asr",
      headers: { "X-Refresh-Key": testEnv.REFRESH_KEY },
    });
    assert.equal(dbgAsr.status, 200);
    assert.equal(dbgAsr.json().resourceId, "volc.bigasr.auc_turbo");

    // 音频 Range 206 测试
    await fs.mkdir(path.join(tmpDir, "morning"), { recursive: true });
    await fs.writeFile(path.join(tmpDir, "morning", "morning.mp3"), Buffer.from("0123456789ABCDEF"));
    const rangeRes = await invokeHandler(handler, {
      url: "/audio/morning.mp3",
      headers: { Range: "bytes=4-7" },
    });
    assert.equal(rangeRes.status, 206);
    assert.equal(rangeRes.headers["content-range"], "bytes 4-7/16");
    assert.equal(rangeRes.text(), "4567");

    // 未带 RESEARCH_KEY 访问调研接口必须 401
    const res401 = await invokeHandler(handler, { url: "/api/research/list" });
    assert.equal(res401.status, 401);

    // 登录换 Cookie + 动态 CORS
    const loginRes = await invokeHandler(handler, {
      method: "POST",
      url: "/api/research/auth",
      headers: { "Content-Type": "application/json", Origin: "https://car.ginado.ai" },
      body: JSON.stringify({ key: testEnv.RESEARCH_KEY }),
    });
    assert.equal(loginRes.status, 200);
    assert.equal(loginRes.headers["access-control-allow-origin"], "https://car.ginado.ai");
    assert.ok(Array.isArray(loginRes.headers["set-cookie"]) && loginRes.headers["set-cookie"][0].includes("xiaoge_rk="));

    // 带 X-Api-Key 访问调研列表 200
    const resList = await invokeHandler(handler, {
      url: "/api/research/list",
      headers: { "X-Api-Key": testEnv.RESEARCH_KEY, Origin: "https://zhihu.ginado.ai" },
    });
    assert.equal(resList.status, 200);
    assert.equal(resList.headers["access-control-allow-origin"], "https://zhihu.ginado.ai");
    assert.deepEqual(resList.json().items, []);

    // 公网直接 POST /invoke（无 FC 内部控制头 x-fc-control-path: /invoke）必须 404
    const fakeInvoke = await invokeHandler(handler, {
      method: "POST",
      url: "/invoke",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ payload: '{"which":"morning"}' }),
    });
    assert.equal(fakeInvoke.status, 404);

    // 非法 Host 必须被 403 拦截
    const badHost = await invokeHandler(handler, {
      url: "/api/morning",
      headers: { Host: "evil-scanner.fcapp.run" },
    });
    assert.equal(badHost.status, 403);

    // 超大包体（> 4.5MB）必须被 413 拦截
    const tooBig = await invokeHandler(handler, {
      method: "POST",
      url: "/api/research",
      headers: { "X-Api-Key": testEnv.RESEARCH_KEY, "Content-Type": "audio/wav" },
      body: Buffer.alloc(5 * 1024 * 1024),
    });
    assert.equal(tooBig.status, 413);

    // ACME HTTP-01 challenge 写入（需管理员口令）与公开读取
    const acmeToken = "abcDEF0123456789_test_token";
    const acmeContent = `${acmeToken}.thumbprint123`;
    const acmePut = await invokeHandler(handler, {
      method: "POST",
      url: "/api/debug?step=acme",
      headers: { "X-Refresh-Key": testEnv.REFRESH_KEY, "Content-Type": "application/json" },
      body: JSON.stringify({ token: acmeToken, content: acmeContent }),
    });
    assert.equal(acmePut.status, 200);
    const acmeGet = await invokeHandler(handler, {
      url: `/.well-known/acme-challenge/${acmeToken}`,
    });
    assert.equal(acmeGet.status, 200);
    assert.equal(acmeGet.text(), acmeContent);

    // /exhaust 重定向、战斗声浪与音频 JS 公开免密试听（含 Gzip/ETag），深度调研保持 PIN 保护
    const exRedir = await invokeHandler(handler, { url: "/exhaust" });
    assert.equal(exRedir.status, 302);
    assert.equal(exRedir.headers.location, "/exhaust/");

    const exPublicPage = await invokeHandler(handler, { url: "/exhaust/" });
    assert.equal(exPublicPage.status, 200);
    assert.ok(exPublicPage.text().includes("ForzaDynoEngine"));
    assert.ok(exPublicPage.text().includes("siteNav"));

    const exPublicJsGz = await invokeHandler(handler, {
      url: "/exhaust/exhaust_samples.js",
      headers: { "Accept-Encoding": "gzip" },
    });
    if (exPublicJsGz.status === 200) {
      assert.equal(exPublicJsGz.headers["content-encoding"], "gzip");
      assert.ok(exPublicJsGz.headers.etag);

      const exPublicJs304 = await invokeHandler(handler, {
        url: "/exhaust/exhaust_samples.js",
        headers: { "If-None-Match": exPublicJsGz.headers.etag },
      });
      assert.equal(exPublicJs304.status, 304);
    } else {
      // 公开克隆仓库不含本地实车录音大采样文件，此时合法返回 404
      assert.equal(exPublicJsGz.status, 404);
    }

    // 深度调研仍强制需要 PIN / RESEARCH_KEY 鉴权
    const badPin = await invokeHandler(handler, {
      method: "POST",
      url: "/api/research/auth",
      headers: { "Content-Type": "application/json", "X-Forwarded-For": "198.51.100.11" },
      body: JSON.stringify({ key: "000000" }),
    });
    assert.equal(badPin.status, 401);

    const pinLogin = await invokeHandler(handler, {
      method: "POST",
      url: "/api/research/auth",
      headers: { "Content-Type": "application/json", "X-Forwarded-For": "198.51.100.12" },
      body: JSON.stringify({ key: testEnv.CAR_PIN }),
    });
    assert.equal(pinLogin.status, 200);
    const pinSetCookie = pinLogin.headers["set-cookie"][0];
    assert.ok(pinSetCookie.includes("Max-Age=31536000"));
    const cookiePair = pinSetCookie.split(";")[0];

    const listByPin = await invokeHandler(handler, {
      url: "/api/research/list",
      headers: { Cookie: cookiePair },
    });
    assert.equal(listByPin.status, 200);

    console.log("ALL SMOKE TESTS PASSED");
  } finally {
    await fs.rm(tmpDir, { recursive: true, force: true });
  }
}

run().catch((err) => {
  console.error("SMOKE TEST FAILED:", err);
  process.exit(1);
});
