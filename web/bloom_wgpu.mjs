/**
 * BLOOM Stage 3 — Zero-Dependency WebGPU + WASM Layer 2 Backend
 * Matches Desktop Metal 3 POD ABI (bloom_abi.h) & Single-Encoder Render Graph.
 */

const VFX_MAX_PARTICLES = 4096;
const VTX12_BYTES = 12;
const MH32_BYTES = 32;
const STATE48_BYTES = 48;
const MAT32_BYTES = 32;
const LT32_BYTES = 32;
const QUAD32_BYTES = 32;
const CLIP16_BYTES = 16;
const PARTICLE48_BYTES = 48;

export function bloomRgba(r, g, b, a = 255) {
  return (((a & 0xff) << 24) | ((b & 0xff) << 16) | ((g & 0xff) << 8) | (r & 0xff)) >>> 0;
}

export function parseRgbaColor(val, fallback = 0xffffffff) {
  if (val == null) return fallback >>> 0;
  if (typeof val === "number") return val >>> 0;
  if (Array.isArray(val) && val.length >= 4) {
    const ch = (v) => {
      const f = Number(v);
      return Math.max(0, Math.min(255, Math.round(f <= 1.0 ? f * 255.0 : f)));
    };
    return bloomRgba(ch(val[0]), ch(val[1]), ch(val[2]), ch(val[3]));
  }
  if (typeof val === "string") {
    let s = val.trim();
    if (s.startsWith("#")) s = s.slice(1);
    if (s.length === 6) s += "FF";
    if (s.length === 8) {
      const n = parseInt(s, 16);
      return bloomRgba((n >>> 24) & 0xff, (n >>> 16) & 0xff, (n >>> 8) & 0xff, n & 0xff);
    }
  }
  return fallback >>> 0;
}

function alignUp4(n) {
  return (n + 3) & ~3;
}

function buildDirShadowUniforms(cfg, ltWords, ltCnt, outF32) {
  outF32.fill(0);
  let dx = -0.45, dy = -0.78, dz = 0.43;
  for (let i = 0; i < ltCnt; i++) {
    const b = i * 8;
    if ((ltWords[b + 6] >>> 0) === 0) {
      const dv = new DataView(ltWords.buffer, ltWords.byteOffset + b * 4, 32);
      dx = dv.getFloat32(0, true);
      dy = dv.getFloat32(4, true);
      dz = dv.getFloat32(8, true);
      break;
    }
  }
  let dl = Math.hypot(dx, dy, dz);
  if (dl < 1e-5) { dx = 0; dy = -1; dz = 0; dl = 1; }
  const fx = dx / dl, fy = dy / dl, fz = dz / dl;
  const upRef = Math.abs(fy) > 0.96 ? [0, 0, 1] : [0, 1, 0];
  let rx = fy * upRef[2] - fz * upRef[1];
  let ry = fz * upRef[0] - fx * upRef[2];
  let rz = fx * upRef[1] - fy * upRef[0];
  let rl = Math.hypot(rx, ry, rz) || 1.0;
  rx /= rl; ry /= rl; rz /= rl;
  const ux = ry * fz - rz * fy;
  const uy = rz * fx - rx * fz;
  const uz = rx * fy - ry * fx;

  const halfExt = Math.max(cfg.orthoExtent, 1.0) * 0.5;
  const depthSpan = Math.max(halfExt * 6.0, 40.0);
  const foc = cfg.focus || [0, 0, 0];
  const ex = foc[0] - fx * (depthSpan * 0.5);
  const ey = foc[1] - fy * (depthSpan * 0.5);
  const ez = foc[2] - fz * (depthSpan * 0.5);
  const invE = 1.0 / halfExt;
  const invD = 1.0 / depthSpan;

  outF32[0] = rx * invE; outF32[1] = ux * invE; outF32[2] = fx * invD; outF32[3] = 0;
  outF32[4] = ry * invE; outF32[5] = uy * invE; outF32[6] = fy * invD; outF32[7] = 0;
  outF32[8] = rz * invE; outF32[9] = uz * invE; outF32[10] = fz * invD; outF32[11] = 0;
  outF32[12] = -(rx * ex + ry * ey + rz * ez) * invE;
  outF32[13] = -(ux * ex + uy * ey + uz * ez) * invE;
  outF32[14] = -(fx * ex + fy * ey + fz * ez) * invD;
  outF32[15] = 1.0;
  outF32[16] = cfg.bias;
  outF32[17] = cfg.normalBias;
  outF32[18] = 1.0 / Math.min(4096, Math.max(256, cfg.resolution | 0));
  outF32[19] = Math.min(1.0, Math.max(0.0, cfg.strength));
}

export class BloomWgpuEngine {
  static async create({
    canvas = null,
    width = 1280,
    height = 720,
    wasmUrl = "../build/bloom_core.wasm",
    wgslBaseUrl = "../shaders/wgsl",
    headless = false,
  } = {}) {
    if (typeof navigator === "undefined" || !navigator.gpu) {
      throw new Error("WebGPU navigator.gpu unavailable");
    }
    const adapter = await navigator.gpu.requestAdapter({ powerPreference: "high-performance" });
    if (!adapter) throw new Error("No WebGPU GPUAdapter available");
    const device = await adapter.requestDevice();
    const errors = [];
    device.addEventListener("uncapturederror", (ev) => {
      errors.push(String(ev.error?.message || ev.error || "uncapturederror"));
    });

    const wasmBytes = await fetch(wasmUrl).then((r) => {
      if (!r.ok) throw new Error(`Failed loading WASM ${wasmUrl}: ${r.status}`);
      return r.arrayBuffer();
    });
    const { instance } = await WebAssembly.instantiate(wasmBytes, {});
    const ex = instance.exports;

    const abiChecks = [
      [ex.bloom_w_sizeof_vtx12(), VTX12_BYTES, "BloomVtx12"],
      [ex.bloom_w_sizeof_mh32(), MH32_BYTES, "BloomMeshletHeader32"],
      [ex.bloom_w_sizeof_state48(), STATE48_BYTES, "BloomObjectState48"],
      [ex.bloom_w_sizeof_mat32(), MAT32_BYTES, "BloomMaterial32"],
      [ex.bloom_w_sizeof_light32(), LT32_BYTES, "BloomLight32"],
      [ex.bloom_w_sizeof_uniforms80(), 80, "BloomFrameUniforms"],
      [ex.bloom_w_sizeof_env64(), 64, "BloomEnvironment"],
      [ex.bloom_w_sizeof_shadow80(), 80, "BloomShadowUniforms"],
      [ex.bloom_w_sizeof_particle48(), PARTICLE48_BYTES, "BloomParticle48"],
      [ex.bloom_w_sizeof_vfx32(), 32, "BloomVfxParams"],
      [ex.bloom_w_sizeof_quad32(), QUAD32_BYTES, "BloomQuadHot"],
      [ex.bloom_w_sizeof_clip16(), CLIP16_BYTES, "BloomClipRect"],
    ];
    for (const [got, want, name] of abiChecks) {
      if ((got >>> 0) !== want) {
        throw new Error(`WASM ABI mismatch for ${name}: got ${got}, expected ${want}`);
      }
    }

    const shaderNames = ["bloom_cull.wgsl", "bloom_shadow.wgsl", "bloom_pbr.wgsl", "bloom_vfx.wgsl", "bloom_postfx.wgsl", "bloom_hud.wgsl"];
    const wgslSrc = {};
    await Promise.all(shaderNames.map(async (name) => {
      const resp = await fetch(`${wgslBaseUrl}/${name}`);
      if (!resp.ok) throw new Error(`Failed loading WGSL ${name}: ${resp.status}`);
      wgslSrc[name] = await resp.text();
    }));

    const mods = {};
    for (const name of shaderNames) {
      mods[name] = device.createShaderModule({ label: name, code: wgslSrc[name] });
    }

    const colorFmt = canvas && !headless ? navigator.gpu.getPreferredCanvasFormat() : "bgra8unorm";
    let context = null;
    if (canvas && !headless) {
      context = canvas.getContext("webgpu");
      if (!context) throw new Error("canvas.getContext('webgpu') returned null");
      context.configure({
        device,
        format: colorFmt,
        alphaMode: "opaque",
        usage: GPUTextureUsage.RENDER_ATTACHMENT | GPUTextureUsage.COPY_SRC,
      });
    }

    const engine = new BloomWgpuEngine({ adapter, device, ex, mods, colorFmt, canvas, context, width, height, headless, errors });
    engine._initResources();
    return engine;
  }

  constructor({ adapter, device, ex, mods, colorFmt, canvas, context, width, height, headless, errors }) {
    this.adapter = adapter;
    this.device = device;
    this.ex = ex;
    this.mods = mods;
    this.colorFmt = colorFmt;
    this.canvas = canvas;
    this.context = context;
    this.vpW = Math.max(64, width | 0);
    this.vpH = Math.max(64, height | 0);
    this.headless = headless;
    this.errors = errors;

    this.sc = ex.bloom_w_scene_create();
    this.frameDescPtr = ex.bloom_w_alloc(ex.bloom_w_sizeof_framedesc());
    this.cstrBuf = ex.bloom_w_alloc(256);
    this.cstrCap = 256;
    this.scratchF6 = ex.bloom_w_alloc(24);
    this.scratchEnv = ex.bloom_w_alloc(64);
    this.enc = new TextEncoder();

    this.shadowCfg = {
      enabled: false, resolution: 2048, orthoExtent: 14.0,
      bias: 0.0018, normalBias: 0.025, strength: 0.85, focus: [0, 0, 0],
    };
    this.postfxCfg = {
      enabled: false, bloomThreshold: 0.85, bloomIntensity: 0.45, vignette: 0.22, exposureOverride: 0.0,
    };
    this.shadowDirty = false;
    this.postfxDirty = false;
    this.vfxDirty = false;
    this.camCtrl = null;
    this.orbitDegPerSec = 0;
    this.vfxCues = [];

    this.vfxCpuLife = new Float32Array(VFX_MAX_PARTICLES);
    this.vfxRaw = new ArrayBuffer(VFX_MAX_PARTICLES * PARTICLE48_BYTES);
    this.vfxF32 = new Float32Array(this.vfxRaw);
    this.vfxU32 = new Uint32Array(this.vfxRaw);
    this.vfxCursor = 0;
    this.vfxActiveCnt = 0;
    this.vfxRng = 0x9e3779b9 >>> 0;
    this.vfxPendingDt = 0;
    this.vfxGravity = -6.0;
    this.vfxDrag = 1.2;
    this.vfxEmissive = 2.0;
    this.vfxAdditive = true;

    this.stats = {
      submittedCbs: 0,
      idleSkippedFrames: 0,
      shadowActive: false,
      shadowRes: 0,
      postfxActive: false,
      vfxActiveCount: 0,
      totalMeshlets: 0,
      lastChecksum: 0,
    };
  }

  _initResources() {
    const d = this.device;
    const mkStorage = (bytes) => d.createBuffer({ size: Math.max(64, alignUp4(bytes)), usage: GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_DST });
    const mkUniform = (bytes) => d.createBuffer({ size: Math.max(16, alignUp4(bytes)), usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST });

    this.vtxBuf = mkStorage(64);
    this.lidxBuf = mkStorage(64);
    this.mhBuf = mkStorage(64);
    this.stBuf = mkStorage(64);
    this.survBuf = mkStorage(64);
    this.matBuf = mkStorage(64);
    this.ltBuf = mkStorage(64);
    this.oqBuf = mkStorage(64);
    this.aqBuf = mkStorage(64);
    this.clipBuf = mkStorage(64);
    this.vfxBuf = mkStorage(VFX_MAX_PARTICLES * PARTICLE48_BYTES);
    this.indBuf = d.createBuffer({ size: 20, usage: GPUBufferUsage.STORAGE | GPUBufferUsage.INDIRECT | GPUBufferUsage.COPY_DST });
    this.chkAccBuf = d.createBuffer({ size: 16, usage: GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_SRC | GPUBufferUsage.COPY_DST });
    this.chkReadBuf = d.createBuffer({ size: 16, usage: GPUBufferUsage.MAP_READ | GPUBufferUsage.COPY_DST });

    const idxArr = new Uint16Array(288);
    for (let i = 0; i < 288; i++) idxArr[i] = i;
    this.idIdx16Buf = d.createBuffer({ size: 576, usage: GPUBufferUsage.INDEX | GPUBufferUsage.COPY_DST });
    d.queue.writeBuffer(this.idIdx16Buf, 0, idxArr);

    this.uFrameBuf = mkUniform(80);
    this.uLightMetaBuf = mkUniform(16);
    this.uEnvBuf = mkUniform(64);
    this.uShadowBuf = mkUniform(80);
    this.uVfxParamsBuf = mkUniform(32);
    this.uPostBrightBuf = mkUniform(32);
    this.uPostBlurHBuf = mkUniform(32);
    this.uPostBlurVBuf = mkUniform(32);
    this.uPostCompBuf = mkUniform(32);

    this.sLin = d.createSampler({ magFilter: "linear", minFilter: "linear", addressModeU: "clamp-to-edge", addressModeV: "clamp-to-edge" });
    this.sShadow = d.createSampler({ compare: "less-equal", magFilter: "linear", minFilter: "linear", addressModeU: "clamp-to-edge", addressModeV: "clamp-to-edge" });

    this.dummyShadowTex = d.createTexture({
      size: [1, 1, 1], format: "depth32float",
      usage: GPUTextureUsage.RENDER_ATTACHMENT | GPUTextureUsage.TEXTURE_BINDING,
    });
    const initCmd = d.createCommandEncoder();
    const dp = initCmd.beginRenderPass({
      colorAttachments: [],
      depthStencilAttachment: { view: this.dummyShadowTex.createView(), depthClearValue: 1.0, depthLoadOp: "clear", depthStoreOp: "store" },
    });
    dp.end();
    d.queue.submit([initCmd.finish()]);

    this.cullPipe = d.createComputePipeline({ layout: "auto", compute: { module: this.mods["bloom_cull.wgsl"], entryPoint: "k_cull_meshlets" } });
    this.chkPipe = d.createComputePipeline({ layout: "auto", compute: { module: this.mods["bloom_cull.wgsl"], entryPoint: "k_tex_checksum" } });
    this.vfxStepPipe = d.createComputePipeline({ layout: "auto", compute: { module: this.mods["bloom_vfx.wgsl"], entryPoint: "k_vfx_step" } });

    this.shadowPipe = d.createRenderPipeline({
      layout: "auto",
      vertex: { module: this.mods["bloom_shadow.wgsl"], entryPoint: "v_meshlet_shadow" },
      primitive: { topology: "triangle-list", cullMode: "none" },
      depthStencil: { format: "depth32float", depthWriteEnabled: true, depthCompare: "less" },
    });

    const mkPbr = (fmt) => d.createRenderPipeline({
      layout: "auto",
      vertex: { module: this.mods["bloom_pbr.wgsl"], entryPoint: "v_meshlet_pbr" },
      fragment: { module: this.mods["bloom_pbr.wgsl"], entryPoint: "f_meshlet_pbr", targets: [{ format: fmt }] },
      primitive: { topology: "triangle-list", cullMode: "none" },
      depthStencil: { format: "depth32float", depthWriteEnabled: true, depthCompare: "less" },
    });
    this.pbrSdrPipe = mkPbr(this.colorFmt);
    this.pbrHdrPipe = mkPbr("rgba16float");

    const mkVfx = (fmt, add) => d.createRenderPipeline({
      layout: "auto",
      vertex: { module: this.mods["bloom_vfx.wgsl"], entryPoint: "v_vfx_billboard" },
      fragment: {
        module: this.mods["bloom_vfx.wgsl"], entryPoint: "f_vfx_billboard",
        targets: [{
          format: fmt,
          blend: {
            color: { srcFactor: "one", dstFactor: add ? "one" : "one-minus-src-alpha", operation: "add" },
            alpha: { srcFactor: "one", dstFactor: "one-minus-src-alpha", operation: "add" },
          },
        }],
      },
      primitive: { topology: "triangle-strip", cullMode: "none" },
      depthStencil: { format: "depth32float", depthWriteEnabled: false, depthCompare: "less" },
    });
    this.vfxAlphaSdrPipe = mkVfx(this.colorFmt, false);
    this.vfxAddSdrPipe = mkVfx(this.colorFmt, true);
    this.vfxAlphaHdrPipe = mkVfx("rgba16float", false);
    this.vfxAddHdrPipe = mkVfx("rgba16float", true);

    const mkPost = (fn, fmt) => d.createRenderPipeline({
      layout: "auto",
      vertex: { module: this.mods["bloom_postfx.wgsl"], entryPoint: "v_postfx_tri" },
      fragment: { module: this.mods["bloom_postfx.wgsl"], entryPoint: fn, targets: [{ format: fmt }] },
      primitive: { topology: "triangle-list", cullMode: "none" },
    });
    this.postBrightPipe = mkPost("f_postfx_bright", "rgba16float");
    this.postBlurPipe = mkPost("f_postfx_blur", "rgba16float");
    this.postCompPipe = mkPost("f_postfx_composite", this.colorFmt);

    const mkHud = (blend) => d.createRenderPipeline({
      layout: "auto",
      vertex: { module: this.mods["bloom_hud.wgsl"], entryPoint: "v_hud_quad" },
      fragment: {
        module: this.mods["bloom_hud.wgsl"], entryPoint: "f_hud_quad",
        targets: [{
          format: this.colorFmt,
          blend: blend ? {
            color: { srcFactor: "src-alpha", dstFactor: "one-minus-src-alpha", operation: "add" },
            alpha: { srcFactor: "one", dstFactor: "one-minus-src-alpha", operation: "add" },
          } : undefined,
        }],
      },
      primitive: { topology: "triangle-strip", cullMode: "none" },
      depthStencil: { format: "depth32float", depthWriteEnabled: !blend, depthCompare: "less-equal" },
    });
    this.hudOpqPipe = mkHud(false);
    this.hudAlpPipe = mkHud(true);
  }

  _withCstr(str, fn) {
    const bytes = this.enc.encode(str || "");
    if (bytes.length + 1 > this.cstrCap) {
      this.ex.bloom_w_free(this.cstrBuf);
      this.cstrCap = Math.max(bytes.length + 1, this.cstrCap * 2);
      this.cstrBuf = this.ex.bloom_w_alloc(this.cstrCap);
    }
    const u8 = new Uint8Array(this.ex.memory.buffer, this.cstrBuf, bytes.length + 1);
    u8.set(bytes);
    u8[bytes.length] = 0;
    return fn(this.cstrBuf);
  }

  setShadow(cfg) {
    this.shadowCfg = {
      enabled: Boolean(cfg?.enabled),
      resolution: Math.min(4096, Math.max(256, (cfg?.resolution ?? 2048) | 0)),
      orthoExtent: Math.min(512, Math.max(1, Number(cfg?.orthoExtent ?? cfg?.ortho_extent ?? 14.0))),
      bias: Math.min(0.1, Math.max(0, Number(cfg?.bias ?? 0.0018))),
      normalBias: Math.min(1, Math.max(0, Number(cfg?.normalBias ?? cfg?.normal_bias ?? 0.025))),
      strength: Math.min(1, Math.max(0, Number(cfg?.strength ?? 0.85))),
      focus: Array.isArray(cfg?.focus) ? cfg.focus.slice(0, 3).map(Number) : [0, 0, 0],
    };
    this.shadowDirty = true;
  }

  setPostFx(cfg) {
    this.postfxCfg = {
      enabled: Boolean(cfg?.enabled),
      bloomThreshold: Number(cfg?.bloomThreshold ?? cfg?.bloom_threshold ?? 0.85),
      bloomIntensity: Number(cfg?.bloomIntensity ?? cfg?.bloom_intensity ?? 0.45),
      vignette: Number(cfg?.vignette ?? 0.22),
      exposureOverride: Number(cfg?.exposureOverride ?? cfg?.exposure_override ?? 0.0),
    };
    this.postfxDirty = true;
  }

  _vfxRand01() {
    let x = this.vfxRng >>> 0;
    x ^= x << 13; x >>>= 0;
    x ^= x >>> 17;
    x ^= x << 5; x >>>= 0;
    this.vfxRng = x || 0x6d2b79f5;
    return (this.vfxRng & 0x00ffffff) / 16777216.0;
  }

  vfxEmitBurst(desc) {
    if (!desc || !desc.count) return;
    this.vfxGravity = Number(desc.gravity ?? -6.0);
    this.vfxDrag = Math.max(0, Number(desc.drag ?? 1.2));
    this.vfxEmissive = Math.min(32, Math.max(0.1, Number(desc.emissiveBoost ?? desc.emissive_boost ?? 2.0)));
    this.vfxAdditive = desc.additive !== undefined ? Boolean(desc.additive) : true;

    const cnt = Math.min(VFX_MAX_PARTICLES, desc.count | 0);
    const pos = desc.pos || [0, 1, 0];
    const vel = desc.vel || [0, 2, 0];
    const spread = Number(desc.spread ?? 1.2);
    const smin = Math.min(Number(desc.speedMin ?? desc.speed_min ?? 1.0), Number(desc.speedMax ?? desc.speed_max ?? 3.5));
    const smax = Math.max(Number(desc.speedMin ?? desc.speed_min ?? 1.0), Number(desc.speedMax ?? desc.speed_max ?? 3.5));
    const lmin = Math.max(0.05, Math.min(Number(desc.lifeMin ?? desc.life_min ?? 0.5), Number(desc.lifeMax ?? desc.life_max ?? 1.2)));
    const lmax = Math.max(lmin, Number(desc.lifeMax ?? desc.life_max ?? 1.2));
    const ss = Math.max(0.005, Number(desc.sizeStart ?? desc.size_start ?? 0.12));
    const se = Math.max(0.002, Number(desc.sizeEnd ?? desc.size_end ?? 0.02));
    const c0 = parseRgbaColor(desc.rgbaStart ?? desc.rgba_start, bloomRgba(255, 220, 120, 255));
    const c1 = parseRgbaColor(desc.rgbaEnd ?? desc.rgba_end, bloomRgba(56, 208, 255, 0));

    for (let i = 0; i < cnt; i++) {
      const idx = this.vfxCursor % VFX_MAX_PARTICLES;
      this.vfxCursor++;
      const dx = (this._vfxRand01() * 2 - 1) * spread;
      const dy = this._vfxRand01() * spread + 0.25;
      const dz = (this._vfxRand01() * 2 - 1) * spread;
      const dl = Math.hypot(dx, dy, dz) || 1.0;
      const sp = smin + (smax - smin) * this._vfxRand01();
      const lf = lmin + (lmax - lmin) * this._vfxRand01();
      const w = idx * 12;
      this.vfxF32[w + 0] = pos[0]; this.vfxF32[w + 1] = pos[1]; this.vfxF32[w + 2] = pos[2]; this.vfxF32[w + 3] = lf;
      this.vfxF32[w + 4] = vel[0] + (dx / dl) * sp;
      this.vfxF32[w + 5] = vel[1] + (dy / dl) * sp;
      this.vfxF32[w + 6] = vel[2] + (dz / dl) * sp;
      this.vfxF32[w + 7] = lf;
      this.vfxF32[w + 8] = ss;
      this.vfxF32[w + 9] = se;
      this.vfxU32[w + 10] = c0;
      this.vfxU32[w + 11] = c1;
      this.device.queue.writeBuffer(this.vfxBuf, idx * PARTICLE48_BYTES, this.vfxRaw, idx * PARTICLE48_BYTES, PARTICLE48_BYTES);
      if (this.vfxCpuLife[idx] <= 0) this.vfxActiveCnt++;
      this.vfxCpuLife[idx] = lf;
    }
    this.stats.vfxActiveCount = this.vfxActiveCnt;
    this.vfxDirty = true;
  }

  vfxStep(dtSec) {
    if (!(dtSec > 0) || this.vfxActiveCnt === 0) return;
    this.vfxPendingDt = Math.min(0.25, Math.max(0, this.vfxPendingDt + dtSec));
    let alive = 0;
    for (let i = 0; i < VFX_MAX_PARTICLES; i++) {
      if (this.vfxCpuLife[i] > 0) {
        const nl = this.vfxCpuLife[i] - dtSec;
        if (nl > 0) { this.vfxCpuLife[i] = nl; alive++; }
        else { this.vfxCpuLife[i] = 0; }
      }
    }
    this.vfxActiveCnt = alive;
    this.stats.vfxActiveCount = alive;
    this.vfxDirty = true;
  }

  vfxClear() {
    this.vfxCpuLife.fill(0);
    this.vfxF32.fill(0);
    this.device.queue.writeBuffer(this.vfxBuf, 0, this.vfxRaw);
    this.vfxActiveCnt = 0;
    this.vfxPendingDt = 0;
    this.stats.vfxActiveCount = 0;
    this.vfxDirty = true;
  }

  vfxActiveCount() {
    return this.vfxActiveCnt;
  }

  loadBobcBytes(u8Bytes, { preserveState = true, templatesOnly = false } = {}) {
    const ptr = this.ex.bloom_w_alloc(u8Bytes.length);
    new Uint8Array(this.ex.memory.buffer, ptr, u8Bytes.length).set(u8Bytes);
    const tcnt = this.ex.bloom_w_load_bobc(this.sc, ptr, u8Bytes.length, preserveState ? 1 : 0, templatesOnly ? 1 : 0);
    this.ex.bloom_w_free(ptr);
    if (tcnt < 0) throw new Error("bloom_w_load_bobc failed");
    return tcnt;
  }

  loadBsceneJson(spec) {
    const ex = this.ex;
    ex.bloom_w_scene_destroy(this.sc);
    this.sc = ex.bloom_w_scene_create();
    this.vfxClear();
    this.vfxCues = [];

    if (spec.viewport) {
      if (spec.viewport.width) this.vpW = spec.viewport.width | 0;
      if (spec.viewport.height) this.vpH = spec.viewport.height | 0;
    }

    const env = spec.environment || {};
    const f16 = new Float32Array(ex.memory.buffer, this.scratchEnv, 16);
    const cRgba = env.clear_rgba || [0.03, 0.05, 0.09, 1.0];
    const sz = env.sky_zenith || [0.42, 0.54, 0.72];
    const sg = env.sky_ground || [0.10, 0.12, 0.16];
    const fg = env.fog_color || cRgba;
    f16.set([cRgba[0], cRgba[1], cRgba[2], cRgba[3], sz[0], sz[1], sz[2], sg[0], sg[1], sg[2], fg[0], fg[1], fg[2]]);
    ex.bloom_w_set_environment(
      this.sc,
      this.scratchEnv, this.scratchEnv + 16, this.scratchEnv + 28, this.scratchEnv + 40,
      Number(env.fog_density ?? 0.0), Number(env.exposure ?? 1.0), Number(env.env_intensity ?? 1.0)
    );

    this.setPostFx(spec.postfx || { enabled: false });
    this.setShadow(spec.shadow || { enabled: false });

    const cd = spec.camera || {};
    const tgt = cd.target || [0, 0.8, 0];
    const d2r = Math.PI / 180.0;
    this.camCtrl = {
      tgt: [Number(tgt[0]), Number(tgt[1]), Number(tgt[2])],
      yaw: Number(cd.yaw_deg ?? 30) * d2r,
      pitch: Number(cd.pitch_deg ?? 24) * d2r,
      dist: Number(cd.dist ?? 8.5),
      focal: Number(cd.focal ?? 1.65),
    };
    this.orbitDegPerSec = Number(cd.orbit_deg_per_sec ?? 0);
    ex.bloom_w_set_camera_orbit(this.sc, ...this.camCtrl.tgt, this.camCtrl.yaw, this.camCtrl.pitch, this.camCtrl.dist, this.camCtrl.focal);

    ex.bloom_w_clear_lights(this.sc);
    for (const lt of spec.lights || []) {
      const p = lt.pos_or_dir || [-0.45, -0.78, 0.43];
      ex.bloom_w_add_light(
        this.sc, lt.kind === "point" ? 1 : 0, p[0], p[1], p[2],
        Number(lt.range ?? 18.0), parseRgbaColor(lt.rgba ?? lt.color, 0xffffffff), Number(lt.intensity ?? 2.2)
      );
    }

    const matMap = new Map();
    for (const md of spec.materials || []) {
      let flags = md.unlit ? 4 : 1;
      if (md.double_sided) flags |= 2;
      if (md.no_fog) flags |= 8;
      const mid = ex.bloom_w_add_material(
        this.sc,
        parseRgbaColor(md.base_rgba, 0xffeeddcc),
        parseRgbaColor(md.emissive_rgba, 0xff000000),
        Number(md.metallic ?? 0.15), Number(md.roughness ?? 0.45), Number(md.ao ?? 1.0), flags
      );
      if (md.id) matMap.set(md.id, mid);
    }

    const assetMap = new Map();
    for (const ad of spec.assets || []) {
      if (!ad.id) continue;
      let kind = 1, p0 = 1, p1 = 1, p2 = 1, s0 = 4, s1 = 4;
      if (ad.kind === "plane") {
        kind = 0; p0 = Number(ad.width ?? 12); p1 = Number(ad.depth ?? 12); s0 = (ad.seg_x ?? 4) | 0; s1 = (ad.seg_z ?? 4) | 0;
      } else if (ad.kind === "sphere") {
        kind = 2; p0 = Number(ad.radius ?? 0.7); s0 = (ad.seg_u ?? 20) | 0; s1 = (ad.seg_v ?? 12) | 0;
      } else if (ad.kind === "cylinder") {
        kind = 3; p0 = Number(ad.r_top ?? 0.45); p1 = Number(ad.r_bot ?? 0.45); p2 = Number(ad.height ?? 1.5); s0 = (ad.segs ?? 20) | 0;
      } else {
        const szA = ad.size || [1, 1, 1];
        kind = 1; p0 = Number(szA[0]); p1 = Number(szA[1]); p2 = Number(szA[2]);
      }
      const defMat = ad.material && matMap.has(ad.material) ? matMap.get(ad.material) : ((ad.mat_id ?? 0) | 0);
      const tid = this._withCstr(ad.id, (ptr) => ex.bloom_w_mb_primitive(this.sc, ptr, kind, p0, p1, p2, s0, s1, defMat, this.scratchF6));
      if (tid !== 0xffff) {
        const cs = new Float32Array(ex.memory.buffer, this.scratchF6, 6);
        assetMap.set(ad.id, { tid, center: [cs[0], cs[1], cs[2]], scale: [cs[3], cs[4], cs[5]] });
      }
    }

    for (const od of spec.objects || []) {
      const tpl = assetMap.get(od.asset);
      if (!od.id || !tpl) continue;
      const pos = od.pos || [0, 0, 0];
      const rot = od.rot_deg || [0, 0, 0];
      const usc = od.scale || [1, 1, 1];
      const ok = this._withCstr(od.id, (ptr) => ex.bloom_w_spawn_object(
        this.sc, ptr, tpl.tid,
        pos[0] + tpl.center[0] * usc[0], pos[1] + tpl.center[1] * usc[1], pos[2] + tpl.center[2] * usc[2],
        rot[0], rot[1], rot[2],
        tpl.scale[0] * usc[0], tpl.scale[1] * usc[1], tpl.scale[2] * usc[2],
        parseRgbaColor(od.rgba, 0xffffffff)
      ));
      if (ok && od.material && matMap.has(od.material)) {
        ex.bloom_w_set_last_object_material(this.sc, matMap.get(od.material));
      }
    }

    const chMap = { pos_x: 0, pos_y: 1, pos_z: 2, rot_y: 3, scale: 4, dof_0: 5, dof_1: 6, dof_2: 7, clip_d: 8 };
    const easeMap = { linear: 0, cubic: 1, spring: 2 };
    const loopMap = { once: 0, repeat: 1, ping_pong: 2 };
    for (const an of spec.animations || []) {
      if (!an.target) continue;
      this._withCstr(an.target, (ptr) => ex.bloom_w_add_anim_track(
        this.sc, ptr, chMap[an.channel] ?? 1,
        Number(an.t_start ?? 0), Number(an.t_end ?? 2),
        Number(an.v_start ?? 0), Number(an.v_end ?? 1),
        easeMap[an.easing] ?? 1, loopMap[an.loop] ?? 0
      ));
    }

    for (const vc of spec.vfx_bursts || []) {
      this.vfxCues.push({ atSec: Number(vc.at_sec ?? 0), fired: false, desc: vc });
    }

    for (const ui of spec.ui_a2ui || []) {
      if (ui.kind === "Panel" || ui.kind === "Card") {
        this._withCstr(ui.id || "panel", (ptr) => ex.bloom_w_add_ui_panel(
          this.sc, ptr, Number(ui.x ?? 24), Number(ui.y ?? 24),
          Number(ui.w ?? 320), Number(ui.h ?? 96), Number(ui.radius ?? 8),
          Number(ui.border_px ?? 1.5), parseRgbaColor(ui.fill_rgba, bloomRgba(16, 22, 34, 218)),
          parseRgbaColor(ui.border_rgba, bloomRgba(56, 208, 255, 190))
        ));
      }
    }
  }

  setTimelinePlaying(playing) {
    this.ex.bloom_w_timeline_set_playing(this.sc, playing ? 1 : 0);
  }

  stepBscene(dtSec, elapsedSec) {
    this.ex.bloom_w_timeline_step(this.sc, dtSec);
    if (this.camCtrl && Math.abs(this.orbitDegPerSec) > 1e-4) {
      this.camCtrl.yaw += this.orbitDegPerSec * (Math.PI / 180.0) * dtSec;
      this.ex.bloom_w_set_camera_orbit(
        this.sc, ...this.camCtrl.tgt, this.camCtrl.yaw, this.camCtrl.pitch, this.camCtrl.dist, this.camCtrl.focal
      );
    }
    this.vfxStep(dtSec);
    for (const vc of this.vfxCues) {
      if (!vc.fired && elapsedSec + 1e-4 >= vc.atSec) {
        this.vfxEmitBurst(vc.desc);
        vc.fired = true;
      }
    }
  }

  _ensureSizeBuf(cur, needed) {
    const req = Math.max(64, alignUp4(needed));
    if (cur && cur.size >= req) return cur;
    if (cur) cur.destroy();
    return this.device.createBuffer({ size: req, usage: GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_DST });
  }

  _ensureTargets(w, h, needOffscreen, needPostfx, shadowRes) {
    const d = this.device;
    if (!this.depthTex || this.depthW !== w || this.depthH !== h) {
      if (this.depthTex) this.depthTex.destroy();
      this.depthTex = d.createTexture({ size: [w, h, 1], format: "depth32float", usage: GPUTextureUsage.RENDER_ATTACHMENT });
      this.depthW = w; this.depthH = h;
    }
    if (needOffscreen && (!this.offscreenTex || this.offW !== w || this.offH !== h)) {
      if (this.offscreenTex) this.offscreenTex.destroy();
      this.offscreenTex = d.createTexture({
        size: [w, h, 1], format: this.colorFmt,
        usage: GPUTextureUsage.RENDER_ATTACHMENT | GPUTextureUsage.TEXTURE_BINDING | GPUTextureUsage.COPY_SRC,
      });
      this.offW = w; this.offH = h;
    }
    if (needPostfx && (!this.hdrTex || this.hdrW !== w || this.hdrH !== h)) {
      if (this.hdrTex) this.hdrTex.destroy();
      if (this.bloomA) this.bloomA.destroy();
      if (this.bloomB) this.bloomB.destroy();
      this.hdrTex = d.createTexture({
        size: [w, h, 1], format: "rgba16float",
        usage: GPUTextureUsage.RENDER_ATTACHMENT | GPUTextureUsage.TEXTURE_BINDING,
      });
      const bw = Math.max(4, w >> 1), bh = Math.max(4, h >> 1);
      this.bloomA = d.createTexture({ size: [bw, bh, 1], format: "rgba16float", usage: GPUTextureUsage.RENDER_ATTACHMENT | GPUTextureUsage.TEXTURE_BINDING });
      this.bloomB = d.createTexture({ size: [bw, bh, 1], format: "rgba16float", usage: GPUTextureUsage.RENDER_ATTACHMENT | GPUTextureUsage.TEXTURE_BINDING });
      this.hdrW = w; this.hdrH = h; this.bloomW = bw; this.bloomH = bh;
    }
    if (shadowRes > 0 && (!this.shadowTex || this.curShadowRes !== shadowRes)) {
      if (this.shadowTex) this.shadowTex.destroy();
      this.shadowTex = d.createTexture({
        size: [shadowRes, shadowRes, 1], format: "depth32float",
        usage: GPUTextureUsage.RENDER_ATTACHMENT | GPUTextureUsage.TEXTURE_BINDING,
      });
      this.curShadowRes = shadowRes;
    }
  }

  renderFrame({ width = this.vpW, height = this.vpH, force = false, computeChecksum = false } = {}) {
    const w = Math.max(64, width | 0);
    const h = Math.max(64, height | 0);
    const ex = this.ex;

    ex.bloom_w_sync_frame(this.sc, w, h, this.frameDescPtr);
    const fd = new Uint32Array(ex.memory.buffer, this.frameDescPtr, 25);
    const [
      vtxPtr, vtxCnt, lidxPtr, lidxBytes, mhPtr, mhCnt, stPtr, stCnt,
      matPtr, matCnt, ltPtr, ltCnt, oqPtr, oqCnt, aqPtr, aqCnt,
      clipPtr, clipCnt, envPtr, uniPtr, hasPbr, sceneDirty, geomDirty,
    ] = fd;

    if (!sceneDirty && !this.shadowDirty && !this.postfxDirty && !this.vfxDirty && !force) {
      this.stats.idleSkippedFrames++;
      return this.stats;
    }

    const d = this.device;
    const memU8 = new Uint8Array(ex.memory.buffer);
    if (vtxCnt > 0 && vtxPtr) {
      this.vtxBuf = this._ensureSizeBuf(this.vtxBuf, vtxCnt * VTX12_BYTES);
      d.queue.writeBuffer(this.vtxBuf, 0, memU8, vtxPtr, vtxCnt * VTX12_BYTES);
    }
    if (lidxBytes > 0 && lidxPtr) {
      this.lidxBuf = this._ensureSizeBuf(this.lidxBuf, lidxBytes);
      d.queue.writeBuffer(this.lidxBuf, 0, memU8, lidxPtr, lidxBytes);
    }
    if (mhCnt > 0 && mhPtr) {
      this.mhBuf = this._ensureSizeBuf(this.mhBuf, mhCnt * MH32_BYTES);
      this.survBuf = this._ensureSizeBuf(this.survBuf, mhCnt * 4);
      d.queue.writeBuffer(this.mhBuf, 0, memU8, mhPtr, mhCnt * MH32_BYTES);
    }
    if (stCnt > 0 && stPtr) {
      this.stBuf = this._ensureSizeBuf(this.stBuf, stCnt * STATE48_BYTES);
      d.queue.writeBuffer(this.stBuf, 0, memU8, stPtr, stCnt * STATE48_BYTES);
    }
    if (matCnt > 0 && matPtr) {
      this.matBuf = this._ensureSizeBuf(this.matBuf, matCnt * MAT32_BYTES);
      d.queue.writeBuffer(this.matBuf, 0, memU8, matPtr, matCnt * MAT32_BYTES);
    }
    if (ltCnt > 0 && ltPtr) {
      this.ltBuf = this._ensureSizeBuf(this.ltBuf, ltCnt * LT32_BYTES);
      d.queue.writeBuffer(this.ltBuf, 0, memU8, ltPtr, ltCnt * LT32_BYTES);
    }
    if (oqCnt > 0 && oqPtr) {
      this.oqBuf = this._ensureSizeBuf(this.oqBuf, oqCnt * QUAD32_BYTES);
      d.queue.writeBuffer(this.oqBuf, 0, memU8, oqPtr, oqCnt * QUAD32_BYTES);
    }
    if (aqCnt > 0 && aqPtr) {
      this.aqBuf = this._ensureSizeBuf(this.aqBuf, aqCnt * QUAD32_BYTES);
      d.queue.writeBuffer(this.aqBuf, 0, memU8, aqPtr, aqCnt * QUAD32_BYTES);
    }
    if (clipCnt > 0 && clipPtr) {
      this.clipBuf = this._ensureSizeBuf(this.clipBuf, clipCnt * CLIP16_BYTES);
      d.queue.writeBuffer(this.clipBuf, 0, memU8, clipPtr, clipCnt * CLIP16_BYTES);
    }

    const useOffscreen = this.headless || computeChecksum || !this.context;
    const usePostfx = Boolean(this.postfxCfg.enabled && hasPbr);
    const useShadow = Boolean(this.shadowCfg.enabled && hasPbr && mhCnt > 0 && ltCnt > 0);
    const shRes = useShadow ? this.shadowCfg.resolution : 0;
    this._ensureTargets(w, h, useOffscreen, usePostfx, shRes);

    d.queue.writeBuffer(this.uFrameBuf, 0, memU8, uniPtr, 80);
    d.queue.writeBuffer(this.uEnvBuf, 0, memU8, envPtr, 64);

    const envF32 = new Float32Array(ex.memory.buffer, envPtr, 16);
    const clearColor = { r: envF32[0], g: envF32[1], b: envF32[2], a: envF32[3] };
    const envExposure = envF32[11] > 0 ? envF32[11] : 1.0;

    const lmeta = new Uint32Array([ltCnt, (usePostfx ? 1 : 0) | (useShadow ? 2 : 0), 0, 0]);
    d.queue.writeBuffer(this.uLightMetaBuf, 0, lmeta);

    const shArr = new Float32Array(20);
    if (useShadow) {
      const ltWords = new Uint32Array(ex.memory.buffer, ltPtr, ltCnt * 8);
      buildDirShadowUniforms(this.shadowCfg, ltWords, ltCnt, shArr);
    }
    d.queue.writeBuffer(this.uShadowBuf, 0, shArr);

    if (mhCnt > 0) {
      d.queue.writeBuffer(this.indBuf, 0, new Uint32Array([288, 0, 0, 0, 0]));
    }

    const useVfx = this.vfxActiveCnt > 0;
    const vfxBufArr = new ArrayBuffer(32);
    const vfxF = new Float32Array(vfxBufArr);
    const vfxU = new Uint32Array(vfxBufArr);
    vfxF[0] = this.vfxPendingDt; vfxF[1] = this.vfxGravity; vfxF[2] = this.vfxDrag; vfxF[3] = this.vfxEmissive;
    vfxU[4] = VFX_MAX_PARTICLES; vfxU[5] = (this.vfxAdditive ? 1 : 0) | (usePostfx ? 2 : 0);
    d.queue.writeBuffer(this.uVfxParamsBuf, 0, vfxBufArr);

    let colorTex;
    if (useOffscreen) {
      colorTex = this.offscreenTex;
    } else {
      colorTex = this.context.getCurrentTexture();
    }
    const colorView = colorTex.createView();
    const depthView = this.depthTex.createView();

    const enc = d.createCommandEncoder();
    if (mhCnt > 0 || (useVfx && this.vfxPendingDt > 0)) {
      const cpass = enc.beginComputePass();
      if (mhCnt > 0) {
        cpass.setPipeline(this.cullPipe);
        cpass.setBindGroup(0, d.createBindGroup({
          layout: this.cullPipe.getBindGroupLayout(0),
          entries: [
            { binding: 0, resource: { buffer: this.mhBuf } },
            { binding: 1, resource: { buffer: this.stBuf } },
            { binding: 2, resource: { buffer: this.uFrameBuf } },
            { binding: 3, resource: { buffer: this.survBuf } },
            { binding: 4, resource: { buffer: this.indBuf } },
          ],
        }));
        cpass.dispatchWorkgroups(Math.ceil(mhCnt / 64));
      }
      if (useVfx && this.vfxPendingDt > 0) {
        cpass.setPipeline(this.vfxStepPipe);
        cpass.setBindGroup(0, d.createBindGroup({
          layout: this.vfxStepPipe.getBindGroupLayout(0),
          entries: [
            { binding: 0, resource: { buffer: this.vfxBuf } },
            { binding: 1, resource: { buffer: this.uVfxParamsBuf } },
          ],
        }));
        cpass.dispatchWorkgroups(Math.ceil(VFX_MAX_PARTICLES / 64));
        this.vfxPendingDt = 0;
      }
      cpass.end();
    }

    if (useShadow) {
      const sp = enc.beginRenderPass({
        colorAttachments: [],
        depthStencilAttachment: { view: this.shadowTex.createView(), depthClearValue: 1.0, depthLoadOp: "clear", depthStoreOp: "store" },
      });
      sp.setPipeline(this.shadowPipe);
      sp.setBindGroup(0, d.createBindGroup({
        layout: this.shadowPipe.getBindGroupLayout(0),
        entries: [
          { binding: 0, resource: { buffer: this.mhBuf } },
          { binding: 1, resource: { buffer: this.vtxBuf } },
          { binding: 2, resource: { buffer: this.lidxBuf } },
          { binding: 3, resource: { buffer: this.stBuf } },
          { binding: 4, resource: { buffer: this.uShadowBuf } },
        ],
      }));
      sp.setIndexBuffer(this.idIdx16Buf, "uint16");
      sp.drawIndexed(288, mhCnt, 0, 0, 0);
      sp.end();
    }

    const mainView = usePostfx ? this.hdrTex.createView() : colorView;
    const mainPass = enc.beginRenderPass({
      colorAttachments: [{ view: mainView, clearValue: clearColor, loadOp: "clear", storeOp: "store" }],
      depthStencilAttachment: { view: depthView, depthClearValue: 1.0, depthLoadOp: "clear", depthStoreOp: "store" },
    });

    if (mhCnt > 0) {
      const pbrPipe = usePostfx ? this.pbrHdrPipe : this.pbrSdrPipe;
      mainPass.setPipeline(pbrPipe);
      mainPass.setBindGroup(0, d.createBindGroup({
        layout: pbrPipe.getBindGroupLayout(0),
        entries: [
          { binding: 0, resource: { buffer: this.survBuf } },
          { binding: 1, resource: { buffer: this.mhBuf } },
          { binding: 2, resource: { buffer: this.vtxBuf } },
          { binding: 3, resource: { buffer: this.lidxBuf } },
          { binding: 4, resource: { buffer: this.stBuf } },
          { binding: 5, resource: { buffer: this.uFrameBuf } },
        ],
      }));
      mainPass.setBindGroup(1, d.createBindGroup({
        layout: pbrPipe.getBindGroupLayout(1),
        entries: [
          { binding: 0, resource: { buffer: this.matBuf } },
          { binding: 1, resource: { buffer: this.ltBuf } },
          { binding: 2, resource: { buffer: this.uLightMetaBuf } },
          { binding: 3, resource: { buffer: this.uEnvBuf } },
          { binding: 4, resource: { buffer: this.uShadowBuf } },
          { binding: 5, resource: (useShadow ? this.shadowTex : this.dummyShadowTex).createView() },
          { binding: 6, resource: this.sShadow },
        ],
      }));
      mainPass.setIndexBuffer(this.idIdx16Buf, "uint16");
      mainPass.drawIndexedIndirect(this.indBuf, 0);
    }

    if (useVfx) {
      const vpso = usePostfx
        ? (this.vfxAdditive ? this.vfxAddHdrPipe : this.vfxAlphaHdrPipe)
        : (this.vfxAdditive ? this.vfxAddSdrPipe : this.vfxAlphaSdrPipe);
      mainPass.setPipeline(vpso);
      mainPass.setBindGroup(0, d.createBindGroup({
        layout: vpso.getBindGroupLayout(0),
        entries: [
          { binding: 2, resource: { buffer: this.vfxBuf } },
          { binding: 3, resource: { buffer: this.uFrameBuf } },
          { binding: 4, resource: { buffer: this.uVfxParamsBuf } },
        ],
      }));
      mainPass.draw(4, VFX_MAX_PARTICLES, 0, 0);
    }

    const drawHud = (pass) => {
      if (oqCnt > 0) {
        pass.setPipeline(this.hudOpqPipe);
        pass.setBindGroup(0, d.createBindGroup({
          layout: this.hudOpqPipe.getBindGroupLayout(0),
          entries: [
            { binding: 0, resource: { buffer: this.oqBuf } },
            { binding: 1, resource: { buffer: this.clipBuf } },
            { binding: 2, resource: { buffer: this.uFrameBuf } },
          ],
        }));
        pass.draw(4, oqCnt, 0, 0);
      }
      if (aqCnt > 0) {
        pass.setPipeline(this.hudAlpPipe);
        pass.setBindGroup(0, d.createBindGroup({
          layout: this.hudAlpPipe.getBindGroupLayout(0),
          entries: [
            { binding: 0, resource: { buffer: this.aqBuf } },
            { binding: 1, resource: { buffer: this.clipBuf } },
            { binding: 2, resource: { buffer: this.uFrameBuf } },
          ],
        }));
        pass.draw(4, aqCnt, 0, 0);
      }
    };

    if (!usePostfx) {
      drawHud(mainPass);
      mainPass.end();
    } else {
      mainPass.end();
      const exp = this.postfxCfg.exposureOverride > 0 ? this.postfxCfg.exposureOverride : envExposure;
      const bw = this.bloomW, bh = this.bloomH;
      const mkPostData = (dx, dy, iw, ih) => new Float32Array([
        this.postfxCfg.bloomThreshold, this.postfxCfg.bloomIntensity, this.postfxCfg.vignette, exp,
        dx, dy, iw, ih,
      ]);
      d.queue.writeBuffer(this.uPostBrightBuf, 0, mkPostData(0, 0, 1 / w, 1 / h));
      d.queue.writeBuffer(this.uPostBlurHBuf, 0, mkPostData(1, 0, 1 / bw, 1 / bh));
      d.queue.writeBuffer(this.uPostBlurVBuf, 0, mkPostData(0, 1, 1 / bw, 1 / bh));
      d.queue.writeBuffer(this.uPostCompBuf, 0, mkPostData(0, 0, 1 / w, 1 / h));

      const pBright = enc.beginRenderPass({ colorAttachments: [{ view: this.bloomA.createView(), loadOp: "clear", storeOp: "store" }] });
      pBright.setPipeline(this.postBrightPipe);
      pBright.setBindGroup(0, d.createBindGroup({
        layout: this.postBrightPipe.getBindGroupLayout(0),
        entries: [{ binding: 0, resource: { buffer: this.uPostBrightBuf } }, { binding: 1, resource: this.hdrTex.createView() }, { binding: 3, resource: this.sLin }],
      }));
      pBright.draw(3, 1, 0, 0);
      pBright.end();

      const pBlurH = enc.beginRenderPass({ colorAttachments: [{ view: this.bloomB.createView(), loadOp: "clear", storeOp: "store" }] });
      pBlurH.setPipeline(this.postBlurPipe);
      pBlurH.setBindGroup(0, d.createBindGroup({
        layout: this.postBlurPipe.getBindGroupLayout(0),
        entries: [{ binding: 0, resource: { buffer: this.uPostBlurHBuf } }, { binding: 1, resource: this.bloomA.createView() }, { binding: 3, resource: this.sLin }],
      }));
      pBlurH.draw(3, 1, 0, 0);
      pBlurH.end();

      const pBlurV = enc.beginRenderPass({ colorAttachments: [{ view: this.bloomA.createView(), loadOp: "clear", storeOp: "store" }] });
      pBlurV.setPipeline(this.postBlurPipe);
      pBlurV.setBindGroup(0, d.createBindGroup({
        layout: this.postBlurPipe.getBindGroupLayout(0),
        entries: [{ binding: 0, resource: { buffer: this.uPostBlurVBuf } }, { binding: 1, resource: this.bloomB.createView() }, { binding: 3, resource: this.sLin }],
      }));
      pBlurV.draw(3, 1, 0, 0);
      pBlurV.end();

      const pComp = enc.beginRenderPass({ colorAttachments: [{ view: colorView, loadOp: "clear", storeOp: "store" }] });
      pComp.setPipeline(this.postCompPipe);
      pComp.setBindGroup(0, d.createBindGroup({
        layout: this.postCompPipe.getBindGroupLayout(0),
        entries: [
          { binding: 0, resource: { buffer: this.uPostCompBuf } },
          { binding: 1, resource: this.hdrTex.createView() },
          { binding: 2, resource: this.bloomA.createView() },
          { binding: 3, resource: this.sLin },
        ],
      }));
      pComp.draw(3, 1, 0, 0);
      pComp.end();

      if (oqCnt > 0 || aqCnt > 0) {
        const hudPass = enc.beginRenderPass({
          colorAttachments: [{ view: colorView, loadOp: "load", storeOp: "store" }],
          depthStencilAttachment: { view: depthView, depthClearValue: 1.0, depthLoadOp: "clear", depthStoreOp: "store" },
        });
        drawHud(hudPass);
        hudPass.end();
      }
    }

    if (useOffscreen && computeChecksum) {
      d.queue.writeBuffer(this.chkAccBuf, 0, new Uint32Array([0, 0, 0, 0]));
      const cp = enc.beginComputePass();
      cp.setPipeline(this.chkPipe);
      cp.setBindGroup(0, d.createBindGroup({
        layout: this.chkPipe.getBindGroupLayout(0),
        entries: [
          { binding: 5, resource: colorView },
          { binding: 6, resource: { buffer: this.chkAccBuf } },
        ],
      }));
      cp.dispatchWorkgroups(Math.ceil(w / 64), Math.ceil(h / 64));
      cp.end();
      enc.copyBufferToBuffer(this.chkAccBuf, 0, this.chkReadBuf, 0, 16);
    }

    d.queue.submit([enc.finish()]);

    ex.bloom_w_clear_dirty(this.sc);
    this.shadowDirty = false;
    this.postfxDirty = false;
    this.vfxDirty = false;

    this.stats.submittedCbs++;
    this.stats.shadowActive = useShadow;
    this.stats.shadowRes = useShadow ? shRes : 0;
    this.stats.postfxActive = usePostfx;
    this.stats.totalMeshlets = mhCnt;
    this.stats.vfxActiveCount = this.vfxActiveCnt;
    return this.stats;
  }

  async readChecksum() {
    await this.chkReadBuf.mapAsync(GPUMapMode.READ);
    const val = new Uint32Array(this.chkReadBuf.getMappedRange())[0] >>> 0;
    this.chkReadBuf.unmap();
    this.stats.lastChecksum = val;
    return val;
  }

  async sampleRgbaStats() {
    if (!this.offscreenTex) throw new Error("sampleRgbaStats requires offscreen target");
    const w = this.offW, h = this.offH;
    const bpr = Math.ceil((w * 4) / 256) * 256;
    const rb = this.device.createBuffer({ size: bpr * h, usage: GPUBufferUsage.COPY_DST | GPUBufferUsage.MAP_READ });
    const enc = this.device.createCommandEncoder();
    enc.copyTextureToBuffer({ texture: this.offscreenTex }, { buffer: rb, bytesPerRow: bpr, rowsPerImage: h }, { width: w, height: h, depthOrArrayLayers: 1 });
    this.device.queue.submit([enc.finish()]);
    await rb.mapAsync(GPUMapMode.READ);
    const u8 = new Uint8Array(rb.getMappedRange());
    let nonBlack = 0, total = 0;
    for (let y = 0; y < h; y += 4) {
      const row = y * bpr;
      for (let x = 0; x < w; x += 4) {
        const i = row + x * 4;
        if (u8[i] > 18 || u8[i + 1] > 18 || u8[i + 2] > 18) nonBlack++;
        total++;
      }
    }
    rb.unmap();
    rb.destroy();
    return { nonBlackRatio: total > 0 ? nonBlack / total : 0, width: w, height: h };
  }
}
