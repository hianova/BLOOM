/**
 * BLOOM Non-Euclidean S^3/H^3 WebGPU & Deterministic 4D/AOI/MOSSE WASM Lab.
 * Loads ../build/bloom_core.wasm and ../shaders/wgsl/bloom_noneuclid.wgsl.
 */

const WASM_URL = "../build/bloom_core.wasm";
const WGSL_URL = "../shaders/wgsl/bloom_noneuclid.wgsl";

const tabs = document.querySelectorAll(".tab-btn");
const panels = {
  ne: document.getElementById("tab-ne"),
  cv: document.getElementById("tab-cv"),
};

let activeTab = "ne";
for (const btn of tabs) {
  btn.addEventListener("click", () => {
    for (const b of tabs) b.classList.remove("active");
    btn.classList.add("active");
    activeTab = btn.dataset.tab;
    panels.ne.classList.toggle("active", activeTab === "ne");
    panels.cv.classList.toggle("active", activeTab === "cv");
  });
}

async function boot() {
  const wasmRes = await fetch(WASM_URL);
  const wasmBytes = await wasmRes.arrayBuffer();
  const { instance } = await WebAssembly.instantiate(wasmBytes, {});
  const ex = instance.exports;

  // --- Tab 1: WebGPU S^3 / H^3 Raymarcher ---
  const neCanvas = document.getElementById("ne-canvas");
  const neStatus = document.getElementById("ne-status");
  const neModeEl = document.getElementById("ne-mode");
  const neToggleEl = document.getElementById("ne-toggle");
  let nePaused = false;
  let neTime = 0.0;
  let wgpuReady = false;
  let device = null;
  let context = null;
  let pipeline = null;
  let uBuf = null;
  let bindGroup = null;

  neToggleEl.addEventListener("click", () => {
    nePaused = !nePaused;
    neToggleEl.textContent = nePaused ? "Resume" : "Pause";
  });

  if (navigator.gpu) {
    try {
      const adapter = await navigator.gpu.requestAdapter();
      if (adapter) {
        device = await adapter.requestDevice();
        context = neCanvas.getContext("webgpu");
        const fmt = navigator.gpu.getPreferredCanvasFormat();
        context.configure({ device, format: fmt, alphaMode: "opaque" });

        const wgslSrc = await (await fetch(WGSL_URL)).text();
        const mod = device.createShaderModule({ code: wgslSrc });
        pipeline = device.createRenderPipeline({
          layout: "auto",
          vertex: { module: mod, entryPoint: "vs_main" },
          fragment: { module: mod, entryPoint: "fs_main", targets: [{ format: fmt }] },
          primitive: { topology: "triangle-list" },
        });
        const uBytes = Math.max(96, ex.bloom_wasm_noneuclid_sizeof_uniforms());
        uBuf = device.createBuffer({
          size: uBytes,
          usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST,
        });
        bindGroup = device.createBindGroup({
          layout: pipeline.getBindGroupLayout(0),
          entries: [{ binding: 0, resource: { buffer: uBuf } }],
        });
        wgpuReady = true;
        neStatus.textContent = "WebGPU ready (S3 / H3 geodesic raymarching)";
      }
    } catch (err) {
      neStatus.textContent = "WebGPU init failed: " + err.message;
    }
  } else {
    neStatus.textContent = "WebGPU unavailable in this browser; switch to Tab 2 for WASM CV.";
  }

  // --- Tab 2: 4D Spacetime + AOI + MOSSE WASM Lab ---
  const cvCanvas = document.getElementById("cv-canvas");
  const cvCtx = cvCanvas.getContext("2d");
  const cvStatus = document.getElementById("cv-status");
  const teleSt4 = document.getElementById("tele-st4");
  const teleAoi = document.getElementById("tele-aoi");
  const teleMosse = document.getElementById("tele-mosse");
  const cvResetBtn = document.getElementById("cv-reset");
  const cvPauseBtn = document.getElementById("cv-pause");

  const inW = 320, inH = 180;
  const outW = 640, outH = 360;
  let cvPaused = false;
  let frameNum = 0;

  const resetCv = () => {
    ex.bloom_wasm_st4_reset();
    frameNum = 0;
  };
  resetCv();

  cvResetBtn.addEventListener("click", resetCv);
  cvPauseBtn.addEventListener("click", () => {
    cvPaused = !cvPaused;
    cvPauseBtn.textContent = cvPaused ? "Resume" : "Pause";
  });
  cvStatus.textContent = "WASM 4D/AOI/MOSSE active";

  const drawSyntheticInput = (fIdx) => {
    const framePtr = ex.bloom_wasm_sqr_get_frame_ptr();
    const mem = new Uint8Array(ex.memory.buffer, framePtr, inW * inH * 4);
    for (let y = 0; y < inH; y++) {
      for (let x = 0; x < inW; x++) {
        const p = (y * inW + x) * 4;
        // Textured static architectural background + vertical calibration edge at x=54.35
        let lum = 28 + (((x * 11 + y * 23) ^ (x >> 2)) & 24);
        if (x >= 55) lum = Math.min(255, lum + 120);
        mem[p] = lum;
        mem[p + 1] = lum;
        mem[p + 2] = Math.min(255, lum + 10);
        mem[p + 3] = 255;
      }
    }
    // Moving textured target orb
    const cx = 85 + ((fIdx * 3.2) % 190);
    const cy = 90 + 36 * Math.sin(fIdx * 0.14);
    const r = 18;
    const x0 = Math.max(0, Math.floor(cx - r)), x1 = Math.min(inW - 1, Math.ceil(cx + r));
    const y0 = Math.max(0, Math.floor(cy - r)), y1 = Math.min(inH - 1, Math.ceil(cy + r));
    for (let y = y0; y <= y1; y++) {
      for (let x = x0; x <= x1; x++) {
        if ((x - cx) * (x - cx) + (y - cy) * (y - cy) <= r * r) {
          const p = (y * inW + x) * 4;
          const tex = ((x ^ y) & 4) ? 245 : 140;
          mem[p] = tex; mem[p + 1] = tex; mem[p + 2] = 90; mem[p + 3] = 255;
        }
      }
    }
    return { cx, cy };
  };

  let lastTs = performance.now();
  const tick = (now) => {
    const dt = Math.min(0.05, (now - lastTs) * 0.001);
    lastTs = now;

    if (activeTab === "ne" && wgpuReady) {
      if (!nePaused) neTime = (neTime + dt) % 10.0;
      const mode = Number(neModeEl.value) | 0;
      ex.bloom_wasm_noneuclid_make_uniforms(neCanvas.width, neCanvas.height, mode, neTime);
      const uPtr = ex.bloom_wasm_noneuclid_get_uniforms_ptr();
      const uLen = ex.bloom_wasm_noneuclid_sizeof_uniforms();
      device.queue.writeBuffer(uBuf, 0, ex.memory.buffer, uPtr, uLen);

      const enc = device.createCommandEncoder();
      const pass = enc.beginRenderPass({
        colorAttachments: [{
          view: context.getCurrentTexture().createView(),
          loadOp: "clear",
          storeOp: "store",
          clearValue: { r: 0.01, g: 0.015, b: 0.03, a: 1 },
        }],
      });
      pass.setPipeline(pipeline);
      pass.setBindGroup(0, bindGroup);
      pass.draw(3);
      pass.end();
      device.queue.submit([enc.finish()]);
      neStatus.textContent = `mode=${mode} t=${neTime.toFixed(2)}s fps=${dt > 0 ? Math.round(1 / dt) : 60}`;
    } else if (activeTab === "cv" && !cvPaused) {
      const target = drawSyntheticInput(frameNum);
      if (frameNum === 0) {
        ex.bloom_wasm_mosse_init(inW, inH, target.cx, target.cy, 36, 36);
      } else {
        ex.bloom_wasm_mosse_step(inW, inH);
      }
      const nEdges = ex.bloom_wasm_aoi_caliper_edge(inW, inH, 36.0, 24.0, 74.0, 24.0);
      const tNorm = Math.min(1.0, (frameNum % 90) / 89.0);
      ex.bloom_wasm_st4_push_frame(inW, inH, tNorm, (frameNum % 10) === 0 ? 1 : 0);

      const yaw = -0.75 + 1.5 * tNorm;
      const pitch = 0.28 + 0.14 * Math.sin(tNorm * 6.283);
      ex.bloom_wasm_st4_render(yaw, pitch, tNorm, inW, inH, outW, outH);

      const outPtr = ex.bloom_wasm_st4_get_out_ptr();
      const outSlice = new Uint8ClampedArray(ex.memory.buffer, outPtr, outW * outH * 4);
      cvCtx.putImageData(new ImageData(new Uint8ClampedArray(outSlice), outW, outH), 0, 0);

      const stStats = new Uint32Array(ex.memory.buffer, ex.bloom_wasm_st4_get_stats_ptr(), 4);
      const aoiOut = new Float32Array(ex.memory.buffer, ex.bloom_wasm_aoi_get_out_ptr(), 4);
      const mosseOut = new Float32Array(ex.memory.buffer, ex.bloom_wasm_mosse_get_out_ptr(), 6);

      teleSt4.textContent = `samples=${stStats[0]} fibers=${stStats[1]} slices=${stStats[2]} cpa=${stStats[3]}`;
      teleAoi.textContent = `edges=${nEdges} x=${aoiOut[0].toFixed(2)} str=${aoiOut[2].toFixed(1)}`;
      teleMosse.textContent = `cx=${mosseOut[0].toFixed(1)} psr=${mosseOut[2].toFixed(1)} lock=${mosseOut[3] > 0.5 ? "YES" : "NO"}`;

      frameNum++;
      if (frameNum % 90 === 0) resetCv();
    }
    rafId = requestAnimationFrame(tick);
  };
  let rafId = requestAnimationFrame(tick);
  window.addEventListener("pagehide", () => {
    if (rafId) {
      cancelAnimationFrame(rafId);
      rafId = 0;
    }
  });
}

boot();
