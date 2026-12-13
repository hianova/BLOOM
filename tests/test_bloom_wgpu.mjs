#!/usr/bin/env node
/**
 * BLOOM Stage 3 Hardware WebGPU CI — Real Headless Chrome Metal-3 + bloom_core.wasm
 */
import assert from "node:assert/strict";
import fs from "node:fs";
import http from "node:http";
import os from "node:os";
import path from "node:path";
import { spawn } from "node:child_process";

const BLOOM_ROOT = path.resolve(import.meta.dirname, "..");
const MIME = {
  ".html": "text/html; charset=utf-8",
  ".js": "application/javascript; charset=utf-8",
  ".mjs": "application/javascript; charset=utf-8",
  ".wasm": "application/wasm",
  ".wgsl": "text/plain; charset=utf-8",
  ".json": "application/json; charset=utf-8",
  ".bobc": "application/octet-stream",
};

const TEST_HTML = `<!DOCTYPE html>
<html lang="en"><head><meta charset="utf-8"><title>BLOOM WGPU CI</title></head>
<body><script type="module">
import { BloomWgpuEngine, bloomRgba } from "/web/bloom_wgpu.mjs";

const report = async (obj) => {
  await fetch("/__report", {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify(obj),
  }).catch(() => {});
};

window.addEventListener("error", (e) => report({ ok: false, error: "window.error: " + e.message }));
window.addEventListener("unhandledrejection", (e) => report({ ok: false, error: "rejection: " + String(e.reason?.stack || e.reason) }));

try {
  const engine = await BloomWgpuEngine.create({
    width: 640,
    height: 360,
    wasmUrl: "/build/bloom_core.wasm",
    wgslBaseUrl: "/shaders/wgsl",
    headless: true,
  });

  // 1. Real BOBC load + non-black pixels check
  const bobc = new Uint8Array(await fetch("/build/imported_sample.bobc").then((r) => r.arrayBuffer()));
  const tcnt = engine.loadBobcBytes(bobc, { templatesOnly: false });
  engine.renderFrame({ width: 640, height: 360, force: true, computeChecksum: true });
  const chkBobc = await engine.readChecksum();
  const pxBobc = await engine.sampleRgbaStats();

  // 2. Real sample_stage12.bscene.json -> Shadow OFF/ON + PostFX OFF/ON + VFX motion + Idle Zero-Submit
  const bscene = await fetch("/examples/sample_stage12.bscene.json").then((r) => r.json());
  bscene.shadow.enabled = false;
  bscene.postfx.enabled = false;
  engine.loadBsceneJson(bscene);
  engine.renderFrame({ width: 640, height: 360, force: true, computeChecksum: true });
  const chkBase = await engine.readChecksum();

  engine.setShadow({ ...bscene.shadow, enabled: true });
  engine.renderFrame({ width: 640, height: 360, force: true, computeChecksum: true });
  const chkSh = await engine.readChecksum();
  const shadowActive = engine.stats.shadowActive;

  engine.setPostFx({ ...bscene.postfx, enabled: true });
  engine.renderFrame({ width: 640, height: 360, force: true, computeChecksum: true });
  const chkPfx = await engine.readChecksum();
  const postfxActive = engine.stats.postfxActive;
  const pxStage12 = await engine.sampleRgbaStats();

  engine.vfxEmitBurst({
    pos: [0.0, 2.4, 0.0],
    vel: [0.0, 2.2, 0.0],
    spread: 1.3,
    speed_min: 1.2,
    speed_max: 3.4,
    life_min: 0.25,
    life_max: 0.40,
    size_start: 0.16,
    size_end: 0.04,
    rgba_start: bloomRgba(255, 210, 90, 255),
    rgba_end: bloomRgba(56, 208, 255, 0),
    count: 96,
    gravity: -4.0,
    drag: 1.0,
    emissive_boost: 2.6,
    additive: true,
  });
  const activeBefore = engine.vfxActiveCount();
  engine.vfxStep(0.02);
  engine.renderFrame({ width: 640, height: 360, force: false, computeChecksum: true });
  const chkVfx1 = await engine.readChecksum();

  engine.vfxStep(0.12);
  engine.renderFrame({ width: 640, height: 360, force: false, computeChecksum: true });
  const chkVfx2 = await engine.readChecksum();

  for (let i = 0; i < 12; i++) engine.vfxStep(0.05);
  engine.setTimelinePlaying(false);
  const activeEnd = engine.vfxActiveCount();
  engine.renderFrame({ width: 640, height: 360, force: false, computeChecksum: true });
  await engine.readChecksum();
  const subBefore = engine.stats.submittedCbs;
  const skipBefore = engine.stats.idleSkippedFrames;
  engine.renderFrame({ width: 640, height: 360, force: false, computeChecksum: false });
  const subAfter = engine.stats.submittedCbs;
  const skipAfter = engine.stats.idleSkippedFrames;

  await report({
    ok: true,
    adapter: engine.adapter.info ? (engine.adapter.info.vendor + ":" + engine.adapter.info.architecture) : "wgpu",
    tcnt,
    chkBobc,
    nonBlackBobc: pxBobc.nonBlackRatio,
    chkBase,
    chkSh,
    chkPfx,
    shadowActive,
    postfxActive,
    nonBlackStage12: pxStage12.nonBlackRatio,
    activeBefore,
    activeEnd,
    chkVfx1,
    chkVfx2,
    subBefore,
    subAfter,
    skipBefore,
    skipAfter,
    gpuErrors: engine.errors,
  });
} catch (err) {
  await report({ ok: false, error: String(err?.stack || err) });
}
</script></body></html>`;

let reportResolve;
const reportPromise = new Promise((resolve) => { reportResolve = resolve; });

const server = http.createServer((req, res) => {
  const urlPath = decodeURIComponent((req.url || "/").split("?")[0]);
  if (urlPath === "/__report" && req.method === "POST") {
    let body = "";
    req.on("data", (c) => { body += c; });
    req.on("end", () => {
      res.writeHead(200);
      res.end("ok");
      try { reportResolve(JSON.parse(body)); }
      catch (e) { reportResolve({ ok: false, error: "Invalid JSON report: " + body }); }
    });
    return;
  }
  if (urlPath === "/test_bloom_wgpu.html") {
    res.writeHead(200, { "Content-Type": MIME[".html"] });
    res.end(TEST_HTML);
    return;
  }
  const rel = path.normalize(urlPath).replace(/^(\.\.[/\\])+/, "").replace(/^\/+/, "");
  const full = path.resolve(BLOOM_ROOT, rel);
  if (!full.startsWith(BLOOM_ROOT) || !fs.existsSync(full) || fs.statSync(full).isDirectory()) {
    res.writeHead(404);
    res.end("Not found");
    return;
  }
  const ext = path.extname(full);
  res.writeHead(200, { "Content-Type": MIME[ext] || "application/octet-stream" });
  fs.createReadStream(full).pipe(res);
});

await new Promise((resolve) => server.listen(0, "127.0.0.1", resolve));
const { port } = server.address();
const profileDir = fs.mkdtempSync(path.join(os.tmpdir(), "bloom_chrome_wgpu_"));
const chromeBin = process.env.CHROME_BIN || "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome";

const chrome = spawn(
  chromeBin,
  [
    "--headless=new",
    "--enable-unsafe-webgpu",
    "--use-angle=metal",
    "--enable-features=Vulkan,UseSkiaRenderer",
    `--user-data-dir=${profileDir}`,
    "--no-first-run",
    "--no-default-browser-check",
    `http://127.0.0.1:${port}/test_bloom_wgpu.html`,
  ],
  { stdio: ["ignore", "pipe", "pipe"] }
);

let chromeStderr = "";
chrome.stderr.on("data", (d) => { chromeStderr += d.toString(); });

try {
  const r = await Promise.race([
    reportPromise,
    new Promise((_, rej) => setTimeout(() => rej(new Error(`Timeout waiting for Chrome WebGPU report. stderr:\n${chromeStderr.slice(0, 800)}`)), 20000)),
  ]);
  assert.ok(r.ok, `WebGPU CI failed in browser: ${r.error}`);
  assert.deepEqual(r.gpuErrors, [], `Unexpected WebGPU validation errors: ${JSON.stringify(r.gpuErrors)}`);
  assert.ok(r.tcnt >= 1, `Expected >=1 BOBC template, got ${r.tcnt}`);
  assert.ok(r.chkBobc > 0 && r.nonBlackBobc > 0.01, `BOBC render empty: chk=${r.chkBobc} nonBlack=${r.nonBlackBobc}`);
  assert.ok(r.shadowActive && r.chkSh !== r.chkBase, `Shadow toggle did not affect output: ${r.chkBase} vs ${r.chkSh}`);
  assert.ok(r.postfxActive && r.chkPfx !== r.chkSh, `PostFX toggle did not affect output: ${r.chkSh} vs ${r.chkPfx}`);
  assert.ok(r.nonBlackStage12 > 0.05, `Stage12 render empty: ${r.nonBlackStage12}`);
  assert.equal(r.activeBefore, 96);
  assert.equal(r.activeEnd, 0);
  assert.notEqual(r.chkVfx1, r.chkVfx2, "VFX step did not produce temporal motion");
  assert.equal(r.subAfter, r.subBefore, "Idle Zero-Submit violated submittedCbs");
  assert.equal(r.skipAfter, r.skipBefore + 1, "Idle Zero-Submit did not increment idleSkippedFrames");

  console.log(
    `[BLOOM-WGPU-CI] PASS (${r.adapter}) | bobc_tpls=${r.tcnt} nonBlack=${(r.nonBlackStage12 * 100).toFixed(1)}% | ` +
    `shadow=[0x${r.chkBase.toString(16)}->0x${r.chkSh.toString(16)}->pfx=0x${r.chkPfx.toString(16)}] | ` +
    `vfx=[0x${r.chkVfx1.toString(16)}->0x${r.chkVfx2.toString(16)}] | IdleZeroSubmit=${r.skipAfter}`
  );
} finally {
  chrome.kill("SIGKILL");
  server.close();
  fs.rmSync(profileDir, { recursive: true, force: true });
}
