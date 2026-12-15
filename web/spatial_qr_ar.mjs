/**
 * BLOOM Spatial-QR (SQR1) — 6-DoF AR Web Application Engine
 * Powered by freestanding bloom_core.wasm + WebGPU / Canvas2D AR Overlay.
 */

export const SQR_MAGIC_VER = 0x51;
export const SQR_MATRIX_DIM = 16;
export const SQR_QUIET_DIM = 1;
export const SQR_RENDER_DIM = 18;
export const SQR_DETECTION_BYTES = 96;
export const SQR_PAYLOAD_BYTES = 16;

export const ENV_KIND_LABELS = [
  "Indoor Lab",
  "Warehouse",
  "Robotics Cell",
  "Outdoor Field",
  "Cleanroom",
  "Assembly Bay",
  "Docking Pad",
  "Subsea / Harsh",
];

export const POLICY_ACTION_LABELS = [
  "Inspect",
  "Actuate",
  "Dock",
  "Gate Open",
  "Safe Halt",
  "Calibrate",
  "Transfer",
  "Telemetry",
];

export const AFFORDANCE_DEFS = [
  { bit: 0x0001, key: "actuator", label: "Actuator", onText: "ACTIVE", offText: "STANDBY" },
  { bit: 0x0002, key: "gate", label: "Gate", onText: "OPEN", offText: "LOCKED" },
  { bit: 0x0004, key: "stream", label: "Telemetry", onText: "STREAMING", offText: "MUTED" },
  { bit: 0x0008, key: "gripper", label: "Gripper", onText: "CLAMPED", offText: "OPEN" },
  { bit: 0x0010, key: "safety", label: "Safety Zone", onText: "ARMED", offText: "BYPASS" },
  { bit: 0x0020, key: "beacon", label: "Beacon", onText: "LIT", offText: "OFF" },
];

/**
 * Load and instantiate bloom_core.wasm, verifying Spatial-QR ABI invariants.
 */
export async function loadBloomSqrWasm(wasmInput = "../build/bloom_core.wasm") {
  let bytes;
  if (wasmInput instanceof ArrayBuffer || ArrayBuffer.isView(wasmInput)) {
    bytes = wasmInput;
  } else {
    const resp = await fetch(wasmInput);
    if (!resp.ok) throw new Error(`Failed to fetch ${wasmInput}: ${resp.status}`);
    bytes = await resp.arrayBuffer();
  }
  const { instance } = await WebAssembly.instantiate(bytes, {});
  const ex = instance.exports;

  const required = [
    "bloom_wasm_sqr_sizeof_payload",
    "bloom_wasm_sqr_sizeof_detection",
    "bloom_wasm_sqr_max_detections",
    "bloom_wasm_sqr_get_frame_cap",
    "bloom_wasm_sqr_get_frame_ptr",
    "bloom_wasm_sqr_get_matrix_ptr",
    "bloom_wasm_sqr_get_tag_rgba_ptr",
    "bloom_wasm_sqr_get_det_ptr",
    "bloom_wasm_sqr_get_det_count",
    "bloom_wasm_sqr_encode",
    "bloom_wasm_sqr_render_rgba8",
    "bloom_wasm_sqr_detect",
  ];
  for (const name of required) {
    if (typeof ex[name] !== "function") {
      throw new Error(`Missing WASM export: ${name}`);
    }
  }
  if ((ex.bloom_wasm_sqr_sizeof_payload() >>> 0) !== SQR_PAYLOAD_BYTES) {
    throw new Error("ABI mismatch: BloomSpatialQrPayload != 16 bytes");
  }
  if ((ex.bloom_wasm_sqr_sizeof_detection() >>> 0) !== SQR_DETECTION_BYTES) {
    throw new Error("ABI mismatch: BloomSpatialQrDetection != 96 bytes");
  }
  return ex;
}

/**
 * Decode up to count BloomSpatialQrDetection structs directly from WASM linear memory.
 */
export function readSqrDetections(ex, count = ex.bloom_wasm_sqr_get_det_count()) {
  const n = Math.min(count >>> 0, ex.bloom_wasm_sqr_max_detections() >>> 0);
  const basePtr = ex.bloom_wasm_sqr_get_det_ptr() >>> 0;
  const dv = new DataView(ex.memory.buffer, basePtr, n * SQR_DETECTION_BYTES);
  const out = [];

  for (let i = 0; i < n; i++) {
    const off = i * SQR_DETECTION_BYTES;
    const found = dv.getUint8(off + 0) !== 0;
    if (!found) continue;
    const eccErrors = dv.getUint8(off + 1);
    const magicVer = dv.getUint8(off + 4);
    const envPolicy = dv.getUint8(off + 5);
    const payload = {
      magic_ver: magicVer,
      env_kind: envPolicy & 0x0f,
      policy_action: (envPolicy >> 4) & 0x0f,
      tag_id: dv.getUint16(off + 6, true),
      phys_size_mm: dv.getUint16(off + 8, true),
      affordance_flags: dv.getUint16(off + 10, true),
      bbox_half_mm: [
        dv.getUint16(off + 12, true),
        dv.getUint16(off + 14, true),
        dv.getUint16(off + 16, true),
      ],
      crc16: dv.getUint16(off + 18, true),
    };
    const pos_m = [
      dv.getFloat32(off + 20, true),
      dv.getFloat32(off + 24, true),
      dv.getFloat32(off + 28, true),
    ];
    const quat = [
      dv.getFloat32(off + 32, true),
      dv.getFloat32(off + 36, true),
      dv.getFloat32(off + 40, true),
      dv.getFloat32(off + 44, true),
    ];
    const euler_ypr = [
      dv.getFloat32(off + 48, true),
      dv.getFloat32(off + 52, true),
      dv.getFloat32(off + 56, true),
    ];
    const corners_px = [
      dv.getFloat32(off + 60, true),
      dv.getFloat32(off + 64, true),
      dv.getFloat32(off + 68, true),
      dv.getFloat32(off + 72, true),
      dv.getFloat32(off + 76, true),
      dv.getFloat32(off + 80, true),
      dv.getFloat32(off + 84, true),
      dv.getFloat32(off + 88, true),
    ];
    const reproj_err_px = dv.getFloat32(off + 92, true);
    out.push({
      found,
      ecc_errors_corrected: eccErrors,
      payload,
      pos_m,
      quat,
      euler_ypr,
      corners_px,
      reproj_err_px,
    });
  }
  return out;
}

/** Convert [x, y, z, w] quaternion to row-major 3x3 rotation matrix. */
export function quatToMat3(q) {
  const [x, y, z, w] = q;
  const xx = x * x, yy = y * y, zz = z * z;
  const xy = x * y, xz = x * z, yz = y * z;
  const wx = w * x, wy = w * y, wz = w * z;
  return [
    1 - 2 * (yy + zz), 2 * (xy - wz),     2 * (xz + wy),
    2 * (xy + wz),     1 - 2 * (xx + zz), 2 * (yz - wx),
    2 * (xz - wy),     2 * (yz + wx),     1 - 2 * (xx + yy),
  ];
}

/** Build rotation matrix R = Rz(roll) * Ry(yaw) * Rx(pitch) from radians. */
export function eulerToMat3(pitchRad, yawRad, rollRad) {
  const cp = Math.cos(pitchRad), sp = Math.sin(pitchRad);
  const cy = Math.cos(yawRad), sy = Math.sin(yawRad);
  const cr = Math.cos(rollRad), sr = Math.sin(rollRad);
  return [
    cr * cy, cr * sy * sp - sr * cp, cr * sy * cp + sr * sp,
    sr * cy, sr * sy * sp + cr * cp, sr * sy * cp - cr * sp,
    -sy,     cy * sp,                cy * cp,
  ];
}

/** Project a tag-local 3D point (meters) into screen pixel coordinates. */
export function projectTagLocalPoint(pt, R, pos, intr) {
  const X = R[0] * pt[0] + R[1] * pt[1] + R[2] * pt[2] + pos[0];
  const Y = R[3] * pt[0] + R[4] * pt[1] + R[5] * pt[2] + pos[1];
  const Z = R[6] * pt[0] + R[7] * pt[1] + R[8] * pt[2] + pos[2];
  if (Z <= 0.03) return null;
  return [intr.fx * (X / Z) + intr.cx, intr.fy * (Y / Z) + intr.cy, Z];
}

/** Generate clean printable SVG string from 16x16 WASM matrix (with 1-cell quiet zone). */
export function matrixToSvg(matrixU8, physSizeMm, tagId) {
  const totalMm = ((physSizeMm * SQR_RENDER_DIM) / SQR_MATRIX_DIM).toFixed(2);
  const rects = [];
  for (let r = 0; r < SQR_MATRIX_DIM; r++) {
    for (let c = 0; c < SQR_MATRIX_DIM; c++) {
      if (matrixU8[r * SQR_MATRIX_DIM + c] !== 0) {
        rects.push(`<rect x="${c + SQR_QUIET_DIM}" y="${r + SQR_QUIET_DIM}" width="1" height="1"/>`);
      }
    }
  }
  return [
    `<?xml version="1.0" encoding="UTF-8"?>`,
    `<svg xmlns="http://www.w3.org/2000/svg" width="${totalMm}mm" height="${totalMm}mm" viewBox="0 0 ${SQR_RENDER_DIM} ${SQR_RENDER_DIM}" shape-rendering="crispEdges">`,
    `  <title>BLOOM SQR1 Tag #${tagId} (${physSizeMm}mm active)</title>`,
    `  <rect width="${SQR_RENDER_DIM}" height="${SQR_RENDER_DIM}" fill="#ffffff"/>`,
    `  <g fill="#0a0d14">`,
    `    ${rects.join("\n    ")}`,
    `  </g>`,
    `</svg>`,
  ].join("\n");
}

/** Build cached dark laboratory studio background RGBA buffer for Synthetic Camera Mode. */
function createStudioBackdrop(w, h) {
  const buf = new Uint8ClampedArray(w * h * 4);
  const cx = w * 0.5;
  const horizon = h * 0.62;
  for (let y = 0; y < h; y++) {
    for (let x = 0; x < w; x++) {
      const idx = (y * w + x) * 4;
      const dx = (x - cx) / w;
      const dy = (y - h * 0.45) / h;
      const vig = Math.max(0.25, 1.0 - (dx * dx * 1.4 + dy * dy * 1.5));
      let r = 13 * vig;
      let g = 20 * vig;
      let b = 34 * vig;
      if (y > horizon) {
        const t = (y - horizon) / Math.max(1, h - horizon);
        const gx = ((x - cx) / (0.18 + t * 1.35)) * 0.04;
        const gz = 1.0 / (t + 0.06);
        const gridLine = (Math.abs(gx - Math.round(gx)) < 0.025 || Math.abs(gz - Math.round(gz)) < 0.06);
        if (gridLine) {
          const glow = Math.min(1.0, t * 1.2) * 0.55;
          r += 32 * glow;
          g += 110 * glow;
          b += 165 * glow;
        }
      }
      buf[idx + 0] = r;
      buf[idx + 1] = g;
      buf[idx + 2] = b;
      buf[idx + 3] = 255;
    }
  }
  return buf;
}

/**
 * Render a perspective-accurate 3D Spatial-QR tag into dstRgba (w x h x 4).
 * Uses exact projective inverse homography over the card's projected screen bounding box.
 */
export function renderSyntheticCameraFrame({
  dstRgba,
  width,
  height,
  matrixU8,
  physSizeMm,
  pose,
  intr,
  noisePct = 0,
  rngState = 0x12345678,
}) {
  const R = eulerToMat3(pose.pitchRad, pose.yawRad, pose.rollRad);
  const pos = [pose.x, pose.y, pose.z];
  const activeHalf = Math.max(0.02, physSizeMm * 0.0005);
  const cardHalf = activeHalf * (SQR_RENDER_DIM / SQR_MATRIX_DIM);

  const p0 = projectTagLocalPoint([-cardHalf, -cardHalf, 0], R, pos, intr);
  const p1 = projectTagLocalPoint([ cardHalf, -cardHalf, 0], R, pos, intr);
  const p2 = projectTagLocalPoint([ cardHalf,  cardHalf, 0], R, pos, intr);
  const p3 = projectTagLocalPoint([-cardHalf,  cardHalf, 0], R, pos, intr);
  if (!p0 || !p1 || !p2 || !p3) return rngState;

  // Backface check in screen space (shoelace signed area; +Y is down so front-facing > 0)
  const area2 =
    (p1[0] - p0[0]) * (p2[1] - p0[1]) - (p1[1] - p0[1]) * (p2[0] - p0[0]) +
    (p2[0] - p0[0]) * (p3[1] - p0[1]) - (p2[1] - p0[1]) * (p3[0] - p0[0]);
  if (area2 <= 16) return rngState;

  // Compute projective square-to-quad matrix M: [a b c; d e f; g h 1]
  const x0 = p0[0], y0 = p0[1];
  const x1 = p1[0], y1 = p1[1];
  const x2 = p2[0], y2 = p2[1];
  const x3 = p3[0], y3 = p3[1];
  const dx1 = x1 - x2, dy1 = y1 - y2;
  const dx2 = x3 - x2, dy2 = y3 - y2;
  const dx3 = x0 - x1 + x2 - x3, dy3 = y0 - y1 + y2 - y3;
  const det = dx1 * dy2 - dx2 * dy1;
  if (Math.abs(det) < 1e-6) return rngState;

  const g = (dx3 * dy2 - dx2 * dy3) / det;
  const h = (dx1 * dy3 - dx3 * dy1) / det;
  const a = x1 - x0 + g * x1;
  const b = x3 - x0 + h * x3;
  const c = x0;
  const d = y1 - y0 + g * y1;
  const e = y3 - y0 + h * y3;
  const f = y0;

  // Adjugate(M) maps screen (px, py, 1) -> homogeneous card UV (U, V, W)
  const i00 = e - f * h, i01 = c * h - b, i02 = b * f - c * e;
  const i10 = f * g - d, i11 = a - c * g, i12 = c * d - a * f;
  const i20 = d * h - e * g, i21 = b * g - a * h, i22 = a * e - b * d;

  // Subtle Lambertian shading from tag surface normal (-R[2], -R[5], -R[8])
  const nDotL = Math.max(0.55, Math.min(1.0, 0.78 - 0.18 * R[2] - 0.22 * R[5] + 0.18 * Math.abs(R[8])));
  const whiteVal = Math.round(244 * nDotL);
  const blackVal = Math.round(14 * nDotL);

  const minX = Math.max(0, Math.floor(Math.min(x0, x1, x2, x3)));
  const maxX = Math.min(width - 1, Math.ceil(Math.max(x0, x1, x2, x3)));
  const minY = Math.max(0, Math.floor(Math.min(y0, y1, y2, y3)));
  const maxY = Math.min(height - 1, Math.ceil(Math.max(y0, y1, y2, y3)));

  let rng = rngState >>> 0;
  const noiseAmp = Math.max(0, Math.min(80, noisePct * 5.0));

  for (let py = minY; py <= maxY; py++) {
    const sy = py + 0.5;
    let U = i01 * sy + i02 + i00 * (minX + 0.5);
    let V = i11 * sy + i12 + i10 * (minX + 0.5);
    let W = i21 * sy + i22 + i20 * (minX + 0.5);
    let idx = (py * width + minX) * 4;

    for (let px = minX; px <= maxX; px++) {
      if (Math.abs(W) > 1e-8) {
        const u = U / W;
        const v = V / W;
        if (u >= 0.0 && u < 1.0 && v >= 0.0 && v < 1.0) {
          const mc = Math.min(SQR_RENDER_DIM - 1, Math.floor(u * SQR_RENDER_DIM));
          const mr = Math.min(SQR_RENDER_DIM - 1, Math.floor(v * SQR_RENDER_DIM));
          let isBlack = false;
          if (
            mc >= SQR_QUIET_DIM &&
            mc < SQR_QUIET_DIM + SQR_MATRIX_DIM &&
            mr >= SQR_QUIET_DIM &&
            mr < SQR_QUIET_DIM + SQR_MATRIX_DIM
          ) {
            isBlack = matrixU8[(mr - SQR_QUIET_DIM) * SQR_MATRIX_DIM + (mc - SQR_QUIET_DIM)] !== 0;
          }
          let val = isBlack ? blackVal : whiteVal;
          if (noiseAmp > 0) {
            rng = (Math.imul(rng, 1664525) + 1013904223) >>> 0;
            const rn = ((rng & 0xffff) / 32768.0) - 1.0;
            val = Math.max(0, Math.min(255, Math.round(val + rn * noiseAmp)));
          }
          dstRgba[idx + 0] = val;
          dstRgba[idx + 1] = val;
          dstRgba[idx + 2] = val;
          dstRgba[idx + 3] = 255;
        }
      }
      U += i00;
      V += i10;
      W += i20;
      idx += 4;
    }
  }
  return rng;
}

/**
 * Optional WebGPU 3D AR Wireframe & Pose Axes Renderer (when navigator.gpu is available).
 */
export class WebGpuArOverlay {
  static async tryCreate(canvas) {
    if (typeof navigator === "undefined" || !navigator.gpu || !canvas) return null;
    try {
      const adapter = await navigator.gpu.requestAdapter({ powerPreference: "high-performance" });
      if (!adapter) return null;
      const device = await adapter.requestDevice();
      const ctx = canvas.getContext("webgpu");
      if (!ctx) return null;
      const format = navigator.gpu.getPreferredCanvasFormat();
      ctx.configure({ device, format, alphaMode: "premultiplied" });

      const wgsl = /* wgsl */ `
        struct VIn { @location(0) pos: vec2<f32>, @location(1) col: vec4<f32> };
        struct VOut { @builtin(position) pos: vec4<f32>, @location(0) col: vec4<f32> };
        @vertex fn vs(v: VIn) -> VOut {
          var o: VOut;
          o.pos = vec4<f32>(v.pos, 0.0, 1.0);
          o.col = v.col;
          return o;
        }
        @fragment fn fs(v: VOut) -> @location(0) vec4<f32> {
          return vec4<f32>(v.col.rgb * v.col.a, v.col.a);
        }
      `;
      const mod = device.createShaderModule({ code: wgsl });
      const pipe = device.createRenderPipeline({
        layout: "auto",
        vertex: {
          module: mod,
          entryPoint: "vs",
          buffers: [{
            arrayStride: 24,
            attributes: [
              { shaderLocation: 0, offset: 0, format: "float32x2" },
              { shaderLocation: 1, offset: 8, format: "float32x4" },
            ],
          }],
        },
        fragment: {
          module: mod,
          entryPoint: "fs",
          targets: [{
            format,
            blend: {
              color: { srcFactor: "one", dstFactor: "one-minus-src-alpha", operation: "add" },
              alpha: { srcFactor: "one", dstFactor: "one-minus-src-alpha", operation: "add" },
            },
          }],
        },
        primitive: { topology: "line-list" },
      });
      const maxSegments = 256;
      const vbuf = device.createBuffer({
        size: maxSegments * 2 * 24,
        usage: GPUBufferUsage.VERTEX | GPUBufferUsage.COPY_DST,
      });
      return new WebGpuArOverlay({ adapter, device, ctx, pipe, vbuf, maxSegments });
    } catch {
      return null;
    }
  }

  constructor({ adapter, device, ctx, pipe, vbuf, maxSegments }) {
    this.adapter = adapter;
    this.device = device;
    this.ctx = ctx;
    this.pipe = pipe;
    this.vbuf = vbuf;
    this.maxSegments = maxSegments;
    this.floats = new Float32Array(maxSegments * 2 * 6);
  }

  renderLines(width, height, segments) {
    const count = Math.min(segments.length, this.maxSegments);
    let k = 0;
    for (let i = 0; i < count; i++) {
      const s = segments[i];
      const x0 = (s.x0 / width) * 2 - 1;
      const y0 = 1 - (s.y0 / height) * 2;
      const x1 = (s.x1 / width) * 2 - 1;
      const y1 = 1 - (s.y1 / height) * 2;
      this.floats[k++] = x0; this.floats[k++] = y0;
      this.floats[k++] = s.r; this.floats[k++] = s.g; this.floats[k++] = s.b; this.floats[k++] = s.a;
      this.floats[k++] = x1; this.floats[k++] = y1;
      this.floats[k++] = s.r; this.floats[k++] = s.g; this.floats[k++] = s.b; this.floats[k++] = s.a;
    }
    if (count > 0) {
      this.device.queue.writeBuffer(this.vbuf, 0, this.floats, 0, k);
    }
    const enc = this.device.createCommandEncoder();
    const pass = enc.beginRenderPass({
      colorAttachments: [{
        view: this.ctx.getCurrentTexture().createView(),
        clearValue: { r: 0, g: 0, b: 0, a: 0 },
        loadOp: "clear",
        storeOp: "store",
      }],
    });
    if (count > 0) {
      pass.setPipeline(this.pipe);
      pass.setVertexBuffer(0, this.vbuf);
      pass.draw(count * 2);
    }
    pass.end();
    this.device.queue.submit([enc.finish()]);
  }
}

/** Build 3D wireframe box + RGB pose axis line segments for a detection. */
export function buildArOverlaySegments(det, intr, isEnergized = false) {
  const R = quatToMat3(det.quat);
  const pos = det.pos_m;
  const p = det.payload;
  const sM = Math.max(0.02, p.phys_size_mm * 0.001);
  const hx = Math.max(0.015, (p.bbox_half_mm[0] || p.phys_size_mm * 0.5) * 0.001);
  const hy = Math.max(0.015, (p.bbox_half_mm[1] || p.phys_size_mm * 0.5) * 0.001);
  const hz = Math.max(0.015, (p.bbox_half_mm[2] || p.phys_size_mm * 0.5) * 0.001);

  // Box spans [-hx, hx] x [-hy, hy] x [-2*hz, 0] or centered [-hz, +hz]; centered around tag
  const corners3d = [
    [-hx, -hy, -hz], [ hx, -hy, -hz], [ hx,  hy, -hz], [-hx,  hy, -hz],
    [-hx, -hy,  hz], [ hx, -hy,  hz], [ hx,  hy,  hz], [-hx,  hy,  hz],
  ];
  const pts = corners3d.map((c) => projectTagLocalPoint(c, R, pos, intr));
  const frontCol = isEnergized ? [0.18, 0.90, 0.62, 0.96] : [0.22, 0.82, 1.0, 0.96];
  const backCol = isEnergized ? [0.15, 0.72, 0.55, 0.58] : [0.22, 0.82, 1.0, 0.48];
  const edges = [
    [0, 1, frontCol], [1, 2, frontCol], [2, 3, frontCol], [3, 0, frontCol],
    [4, 5, backCol],  [5, 6, backCol],  [6, 7, backCol],  [7, 4, backCol],
    [0, 4, backCol],  [1, 5, backCol],  [2, 6, backCol],  [3, 7, backCol],
  ];
  const lines = [];
  for (const [i0, i1, col] of edges) {
    if (pts[i0] && pts[i1]) {
      lines.push({
        x0: pts[i0][0], y0: pts[i0][1],
        x1: pts[i1][0], y1: pts[i1][1],
        r: col[0], g: col[1], b: col[2], a: col[3],
        kind: "box",
      });
    }
  }

  // RGB XYZ pose axes anchored at tag origin
  const axLen = Math.max(0.04, sM * 0.72);
  const o2 = projectTagLocalPoint([0, 0, 0], R, pos, intr);
  const x2 = projectTagLocalPoint([axLen, 0, 0], R, pos, intr);
  const y2 = projectTagLocalPoint([0, axLen, 0], R, pos, intr);
  const z2 = projectTagLocalPoint([0, 0, -axLen], R, pos, intr);
  if (o2 && x2) lines.push({ x0: o2[0], y0: o2[1], x1: x2[0], y1: x2[1], r: 1.0, g: 0.30, b: 0.42, a: 1.0, kind: "axis", label: "X" });
  if (o2 && y2) lines.push({ x0: o2[0], y0: o2[1], x1: y2[0], y1: y2[1], r: 0.18, g: 0.92, b: 0.58, a: 1.0, kind: "axis", label: "Y" });
  if (o2 && z2) lines.push({ x0: o2[0], y0: o2[1], x1: z2[0], y1: z2[1], r: 0.25, g: 0.65, b: 1.0, a: 1.0, kind: "axis", label: "Z" });

  // Anchor point for 3D Affordance HUD above front top edge
  const hudAnchor = projectTagLocalPoint([0, -hy * 1.18, -hz * 0.55], R, pos, intr) || o2;
  return { lines, hudAnchor, originPx: o2 };
}

/** Draw Canvas2D AR overlay (wireframe, axes, corners, labels). */
export function drawArOverlay2D(ctx, width, height, detections, intr, tagStateMap, drawLines = true) {
  ctx.clearRect(0, 0, width, height);
  const anchors = [];

  for (const det of detections) {
    const state = tagStateMap.get(det.payload.tag_id) || {};
    const energized = Object.values(state).some(Boolean);
    const { lines, hudAnchor } = buildArOverlaySegments(det, intr, energized);

    if (drawLines) {
      // Detected quad corners outline
      const c = det.corners_px;
      ctx.save();
      ctx.strokeStyle = energized ? "rgba(46, 229, 157, 0.85)" : "rgba(250, 204, 21, 0.85)";
      ctx.lineWidth = 1.75;
      ctx.setLineDash([4, 3]);
      ctx.beginPath();
      ctx.moveTo(c[0], c[1]);
      ctx.lineTo(c[2], c[3]);
      ctx.lineTo(c[4], c[5]);
      ctx.lineTo(c[6], c[7]);
      ctx.closePath();
      ctx.stroke();
      ctx.restore();

      for (const ln of lines) {
        ctx.strokeStyle = `rgba(${Math.round(ln.r * 255)},${Math.round(ln.g * 255)},${Math.round(ln.b * 255)},${ln.a})`;
        ctx.lineWidth = ln.kind === "axis" ? 2.6 : 1.8;
        ctx.beginPath();
        ctx.moveTo(ln.x0, ln.y0);
        ctx.lineTo(ln.x1, ln.y1);
        ctx.stroke();
      }
    }

    // Corner dots + axis tip labels
    const cornerLabels = ["TL", "TR", "BR", "BL"];
    ctx.font = "600 10px ui-monospace, monospace";
    for (let k = 0; k < 4; k++) {
      const cx = det.corners_px[k * 2];
      const cy = det.corners_px[k * 2 + 1];
      ctx.fillStyle = k === 0 ? "#f43f5e" : "#38bdf8";
      ctx.beginPath();
      ctx.arc(cx, cy, 3.2, 0, Math.PI * 2);
      ctx.fill();
      ctx.fillStyle = "rgba(226, 232, 240, 0.85)";
      ctx.fillText(cornerLabels[k], cx + 5, cy - 4);
    }

    for (const ln of lines) {
      if (ln.kind === "axis" && ln.label) {
        ctx.fillStyle = `rgb(${Math.round(ln.r * 255)},${Math.round(ln.g * 255)},${Math.round(ln.b * 255)})`;
        ctx.font = "700 11px ui-monospace, monospace";
        ctx.fillText(ln.label, ln.x1 + 4, ln.y1 + 4);
      }
    }

    if (hudAnchor) {
      anchors.push({ det, x: hudAnchor[0], y: hudAnchor[1], energized });
    }
  }
  return anchors;
}

/** Main browser UI bootstrap (no-op when imported under Node). */
export async function initSpatialQrApp() {
  if (typeof document === "undefined") return null;

  const els = {
    statusBadge: document.getElementById("status-badge"),
    backendBadge: document.getElementById("backend-badge"),
    modeCamBtn: document.getElementById("mode-cam"),
    modeSimBtn: document.getElementById("mode-sim"),
    overlayModeSel: document.getElementById("overlay-mode"),
    wasmOverlayChk: document.getElementById("wasm-overlay-chk"),
    videoCanvas: document.getElementById("video-canvas"),
    wgpuCanvas: document.getElementById("wgpu-canvas"),
    arCanvas: document.getElementById("ar-canvas"),
    hudLayer: document.getElementById("hud-layer"),
    webcamVideo: document.getElementById("webcam-video"),
    simControls: document.getElementById("sim-controls"),
    camControls: document.getElementById("cam-controls"),
    simAutoOrbit: document.getElementById("sim-auto-orbit"),
    simResetBtn: document.getElementById("sim-reset"),
    telemetryBox: document.getElementById("telemetry-box"),
    actionLog: document.getElementById("action-log"),
    clearLogBtn: document.getElementById("clear-log"),
    survHudChk: document.getElementById("surv-hud-chk"),
    calibFocalBtn: document.getElementById("calib-focal-btn"),
    fpsReadout: document.getElementById("fps-readout"),
    // Panel C Generator
    genId: document.getElementById("gen-id"),
    genSizeMm: document.getElementById("gen-size-mm"),
    genEnv: document.getElementById("gen-env"),
    genPolicy: document.getElementById("gen-policy"),
    genAffHex: document.getElementById("gen-aff-hex"),
    genAffChecks: document.getElementById("gen-aff-checks"),
    genBx: document.getElementById("gen-bx"),
    genBy: document.getElementById("gen-by"),
    genBz: document.getElementById("gen-bz"),
    genModPx: document.getElementById("gen-mod-px"),
    genPreview: document.getElementById("gen-preview"),
    genMeta: document.getElementById("gen-meta"),
    genDlPng: document.getElementById("gen-dl-png"),
    genDlSvg: document.getElementById("gen-dl-svg"),
    genApplySim: document.getElementById("gen-apply-sim"),
  };

  const simSliders = ["pitch", "yaw", "roll", "x", "y", "z", "noise"].reduce((acc, k) => {
    acc[k] = document.getElementById(`sim-${k}`);
    acc[`${k}Val`] = document.getElementById(`sim-${k}-val`);
    return acc;
  }, {});

  const VIEW_W = 800;
  const VIEW_H = 520;
  els.videoCanvas.width = VIEW_W;
  els.videoCanvas.height = VIEW_H;
  els.wgpuCanvas.width = VIEW_W;
  els.wgpuCanvas.height = VIEW_H;
  els.arCanvas.width = VIEW_W;
  els.arCanvas.height = VIEW_H;

  const videoCtx = els.videoCanvas.getContext("2d", { willReadFrequently: true });
  const arCtx = els.arCanvas.getContext("2d");
  const studioBg = createStudioBackdrop(VIEW_W, VIEW_H);

  const setStatus = (msg, kind = "info") => {
    els.statusBadge.textContent = msg;
    els.statusBadge.dataset.kind = kind;
  };

  const appendLog = (msg) => {
    const t = new Date().toLocaleTimeString([], { hour12: false });
    const row = document.createElement("div");
    row.className = "log-entry";
    row.textContent = `[${t}] ${msg}`;
    els.actionLog.prepend(row);
    while (els.actionLog.children.length > 40) {
      els.actionLog.removeChild(els.actionLog.lastChild);
    }
  };

  els.clearLogBtn.addEventListener("click", () => {
    els.actionLog.innerHTML = "";
  });

  // Populate Env & Policy selectors & Affordance checkboxes
  ENV_KIND_LABELS.forEach((lbl, idx) => {
    const opt = document.createElement("option");
    opt.value = String(idx);
    opt.textContent = `${idx}: ${lbl}`;
    els.genEnv.appendChild(opt);
  });
  POLICY_ACTION_LABELS.forEach((lbl, idx) => {
    const opt = document.createElement("option");
    opt.value = String(idx);
    opt.textContent = `${idx}: ${lbl}`;
    els.genPolicy.appendChild(opt);
  });
  els.genEnv.value = "2";
  els.genPolicy.value = "1";

  AFFORDANCE_DEFS.forEach((def) => {
    const lbl = document.createElement("label");
    lbl.className = "aff-chip";
    const cb = document.createElement("input");
    cb.type = "checkbox";
    cb.dataset.bit = String(def.bit);
    cb.checked = (def.bit & 0x05) !== 0;
    lbl.appendChild(cb);
    lbl.appendChild(document.createTextNode(`${def.label} (0x${def.bit.toString(16).padStart(2, "0")})`));
    els.genAffChecks.appendChild(lbl);
  });

  const syncAffChecksFromHex = () => {
    const val = parseInt(els.genAffHex.value, 16) || 0;
    for (const cb of els.genAffChecks.querySelectorAll("input[type=checkbox]")) {
      const bit = Number(cb.dataset.bit);
      cb.checked = (val & bit) !== 0;
    }
  };
  const syncAffHexFromChecks = () => {
    let val = (parseInt(els.genAffHex.value, 16) || 0) & ~0x3f;
    for (const cb of els.genAffChecks.querySelectorAll("input[type=checkbox]")) {
      if (cb.checked) val |= Number(cb.dataset.bit);
    }
    els.genAffHex.value = `0x${(val & 0xffff).toString(16).padStart(4, "0")}`;
  };

  let ex = null;
  let wgpuOverlay = null;
  try {
    setStatus("Loading bloom_core.wasm...", "warn");
    ex = await loadBloomSqrWasm("../build/bloom_core.wasm");
    wgpuOverlay = await WebGpuArOverlay.tryCreate(els.wgpuCanvas);
    els.backendBadge.textContent = wgpuOverlay
      ? `WASM + WebGPU (${wgpuOverlay.adapter.info?.architecture || "GPU"})`
      : "WASM + Canvas2D";
    setStatus("bloom_core.wasm ready", "ok");
    appendLog(`Initialized bloom_core.wasm (frameCap=${ex.bloom_wasm_sqr_get_frame_cap()} B)`);
  } catch (err) {
    setStatus(`WASM Error: ${err.message}`, "err");
    appendLog(`ERROR: ${err.message}`);
    return null;
  }

  // State
  let activeMode = "sim"; // "sim" | "camera"
  let camStream = null;
  let calibFocalPx = 640;
  try {
    const savedF = Number(localStorage.getItem("bloom_sqr_focal_px") || "0");
    if (savedF >= 200 && savedF <= 4000) calibFocalPx = savedF;
  } catch (_) {}
  let simMatrix = new Uint8Array(256);
  let simPhysMm = 120;
  let genMatrix = new Uint8Array(256);
  let genPhysMm = 120;
  let genTagId = 42;
  let rngState = 0x51a71a1;
  const tagStateMap = new Map(); // tag_id -> { [key]: boolean }
  const hudNodes = new Map();    // tag_id -> DOM element

  const framePtr = ex.bloom_wasm_sqr_get_frame_ptr() >>> 0;
  const matrixPtr = ex.bloom_wasm_sqr_get_matrix_ptr() >>> 0;
  const frameImgData = videoCtx.createImageData(VIEW_W, VIEW_H);

  // Encode & render tag in Panel C
  const regenerateTag = (alsoApplyToSim = false) => {
    const tagId = Math.max(0, Math.min(65535, Number(els.genId.value) | 0));
    const physMm = Math.max(20, Math.min(2000, Number(els.genSizeMm.value) | 0));
    const envKind = Number(els.genEnv.value) & 0x0f;
    const policy = Number(els.genPolicy.value) & 0x0f;
    const aff = (parseInt(els.genAffHex.value, 16) || 0) & 0xffff;
    const bx = Math.max(10, Math.min(5000, Number(els.genBx.value) | 0));
    const by = Math.max(10, Math.min(5000, Number(els.genBy.value) | 0));
    const bz = Math.max(10, Math.min(5000, Number(els.genBz.value) | 0));
    const modPx = Math.max(4, Math.min(32, Number(els.genModPx.value) | 0));

    const ok = ex.bloom_wasm_sqr_encode(tagId, physMm, aff, bx, by, bz, envKind, policy);
    if (!ok) {
      setStatus("Tag encode failed", "err");
      return;
    }
    const sidePx = ex.bloom_wasm_sqr_render_rgba8(modPx) >>> 0;
    const tagRgbaPtr = ex.bloom_wasm_sqr_get_tag_rgba_ptr() >>> 0;
    const crc16 = ex.bloom_wasm_sqr_get_last_crc16 ? (ex.bloom_wasm_sqr_get_last_crc16() >>> 0) : 0;

    genMatrix.set(new Uint8Array(ex.memory.buffer, matrixPtr, 256));
    genPhysMm = physMm;
    genTagId = tagId;

    els.genPreview.width = sidePx;
    els.genPreview.height = sidePx;
    const pCtx = els.genPreview.getContext("2d");
    const pImg = pCtx.createImageData(sidePx, sidePx);
    pImg.data.set(new Uint8Array(ex.memory.buffer, tagRgbaPtr, sidePx * sidePx * 4));
    pCtx.putImageData(pImg, 0, 0);

    els.genMeta.textContent = `SQR1 #${tagId} • ${sidePx}×${sidePx}px • active ${physMm}mm • env=${ENV_KIND_LABELS[envKind] || envKind} • crc=0x${crc16.toString(16).padStart(4, "0")}`;

    if (alsoApplyToSim) {
      simMatrix.set(genMatrix);
      simPhysMm = genPhysMm;
    }
  };

  for (const inp of [els.genId, els.genSizeMm, els.genEnv, els.genPolicy, els.genBx, els.genBy, els.genBz, els.genModPx]) {
    inp.addEventListener("input", () => regenerateTag(true));
  }
  els.genAffHex.addEventListener("change", () => {
    syncAffChecksFromHex();
    regenerateTag(true);
  });
  els.genAffChecks.addEventListener("change", () => {
    syncAffHexFromChecks();
    regenerateTag(true);
  });
  els.genApplySim.addEventListener("click", () => {
    simMatrix.set(genMatrix);
    simPhysMm = genPhysMm;
    appendLog(`Applied SQR1 Tag #${genTagId} (${genPhysMm}mm) to Synthetic Camera`);
  });

  els.genDlPng.addEventListener("click", () => {
    els.genPreview.toBlob((blob) => {
      if (!blob) return;
      const url = URL.createObjectURL(blob);
      const a = document.createElement("a");
      a.href = url;
      a.download = `sqr_tag_${genTagId}.png`;
      a.click();
      URL.revokeObjectURL(url);
      appendLog(`Exported sqr_tag_${genTagId}.png`);
    }, "image/png");
  });

  els.genDlSvg.addEventListener("click", () => {
    const svg = matrixToSvg(genMatrix, genPhysMm, genTagId);
    const blob = new Blob([svg], { type: "image/svg+xml" });
    const url = URL.createObjectURL(blob);
    const a = document.createElement("a");
    a.href = url;
    a.download = `sqr_tag_${genTagId}.svg`;
    a.click();
    URL.revokeObjectURL(url);
    appendLog(`Exported sqr_tag_${genTagId}.svg`);
  });

  // Initial tag encode & sync to synthetic sim
  regenerateTag(true);

  // Slider display sync
  const updateSimLabels = () => {
    simSliders.pitchVal.textContent = `${simSliders.pitch.value}°`;
    simSliders.yawVal.textContent = `${simSliders.yaw.value}°`;
    simSliders.rollVal.textContent = `${simSliders.roll.value}°`;
    simSliders.xVal.textContent = `${Number(simSliders.x.value).toFixed(2)}m`;
    simSliders.yVal.textContent = `${Number(simSliders.y.value).toFixed(2)}m`;
    simSliders.zVal.textContent = `${Number(simSliders.z.value).toFixed(2)}m`;
    simSliders.noiseVal.textContent = `${simSliders.noise.value}%`;
  };
  Object.values(simSliders).forEach((el) => {
    if (el && el.tagName === "INPUT") el.addEventListener("input", updateSimLabels);
  });
  els.simResetBtn.addEventListener("click", () => {
    simSliders.pitch.value = "-18";
    simSliders.yaw.value = "22";
    simSliders.roll.value = "8";
    simSliders.x.value = "0.00";
    simSliders.y.value = "0.00";
    simSliders.z.value = "0.52";
    simSliders.noise.value = "0";
    els.simAutoOrbit.checked = true;
    updateSimLabels();
  });
  updateSimLabels();

  // Camera Mode A management
  const stopCamera = () => {
    if (camStream) {
      camStream.getTracks().forEach((t) => t.stop());
      camStream = null;
    }
    els.webcamVideo.srcObject = null;
  };

  const switchMode = async (mode) => {
    activeMode = mode;
    els.modeCamBtn.classList.toggle("active", mode === "camera");
    els.modeSimBtn.classList.toggle("active", mode === "sim");
    els.simControls.hidden = mode !== "sim";
    els.camControls.hidden = mode !== "camera";

    if (mode === "camera") {
      if (!navigator.mediaDevices?.getUserMedia) {
        setStatus("Camera API unavailable — switched to Synthetic 3D", "warn");
        appendLog("getUserMedia unavailable in this browser context; fallback to Synthetic 3D.");
        return switchMode("sim");
      }
      try {
        setStatus("Requesting environment camera...", "warn");
        camStream = await navigator.mediaDevices.getUserMedia({
          video: { facingMode: "environment", width: { ideal: 1280 }, height: { ideal: 720 } },
          audio: false,
        });
        els.webcamVideo.srcObject = camStream;
        await els.webcamVideo.play();
        setStatus("Live Camera AR active", "ok");
        appendLog("Live camera stream started.");
      } catch (err) {
        setStatus(`Camera denied (${err.name}) — Synthetic 3D active`, "warn");
        appendLog(`Camera unavailable: ${err.message}. Fallback to Synthetic 3D.`);
        return switchMode("sim");
      }
    } else {
      stopCamera();
      setStatus("3D Synthetic Camera active", "ok");
    }
  };

  els.modeCamBtn.addEventListener("click", () => switchMode("camera"));
  els.modeSimBtn.addEventListener("click", () => switchMode("sim"));

  if (els.calibFocalBtn) {
    els.calibFocalBtn.addEventListener("click", () => {
      if (typeof ex.bloom_wasm_sqr_calibrate_focal === "function") {
        const est = ex.bloom_wasm_sqr_calibrate_focal(0, 0.50);
        if (est >= 200 && est <= 4000) {
          calibFocalPx = est;
          try { localStorage.setItem("bloom_sqr_focal_px", est.toFixed(1)); } catch (_) {}
          appendLog(`Calibrated focal length f=${est.toFixed(1)} px (@ 0.50m reference)`);
          return;
        }
      }
      appendLog("Calibration needs an active SQR1 tag held at ~0.50m.");
    });
  }

  // Anchored 3D Affordance HUD reconciler
  const updateAnchoredHud = (anchors) => {
    const seenIds = new Set();
    const rect = els.arCanvas.getBoundingClientRect();
    const scaleX = rect.width / VIEW_W || 1;
    const scaleY = rect.height / VIEW_H || 1;

    for (const a of anchors) {
      const p = a.det.payload;
      const tid = p.tag_id;
      seenIds.add(tid);

      if (!tagStateMap.has(tid)) tagStateMap.set(tid, {});
      const state = tagStateMap.get(tid);

      let card = hudNodes.get(tid);
      if (!card) {
        card = document.createElement("div");
        card.className = "ar-anchor-hud";
        hudNodes.set(tid, card);
        els.hudLayer.appendChild(card);
      }

      // Build buttons for active affordance flags (plus Policy fallback if flags==0)
      const defs = AFFORDANCE_DEFS.filter((d) => (p.affordance_flags & d.bit) !== 0);
      const btns = defs.length > 0
        ? defs
        : [{ bit: 0, key: "policy", label: POLICY_ACTION_LABELS[p.policy_action] || "Trigger", onText: "ENGAGED", offText: "READY" }];

      const sig = `${tid}:${p.affordance_flags}:${p.env_policy}:${btns.map((b) => (state[b.key] ? 1 : 0)).join("")}`;
      if (card.dataset.sig !== sig) {
        card.dataset.sig = sig;
        card.innerHTML = "";
        const head = document.createElement("div");
        head.className = "hud-title";
        head.textContent = `TAG #${tid} • ${ENV_KIND_LABELS[p.env_kind] || `ENV ${p.env_kind}`}`;
        card.appendChild(head);

        const row = document.createElement("div");
        row.className = "hud-btns";
        for (const b of btns) {
          const on = Boolean(state[b.key]);
          const btn = document.createElement("button");
          btn.type = "button";
          btn.className = `hud-btn ${on ? "on" : ""}`;
          btn.textContent = `${b.label}: ${on ? b.onText : b.offText}`;
          btn.addEventListener("click", (ev) => {
            ev.stopPropagation();
            state[b.key] = !state[b.key];
            const nextTxt = state[b.key] ? b.onText : b.offText;
            appendLog(`Tag #${tid} [${b.label}] -> ${nextTxt} (pos=[${a.det.pos_m.map((v) => v.toFixed(2)).join(", ")}]m)`);
            card.dataset.sig = ""; // trigger refresh
          });
          row.appendChild(btn);
        }
        card.appendChild(row);
      }

      const sx = Math.max(85, Math.min(rect.width - 85, a.x * scaleX));
      const sy = Math.max(46, Math.min(rect.height - 32, a.y * scaleY));
      card.style.transform = `translate3d(${sx.toFixed(1)}px, ${sy.toFixed(1)}px, 0) translate(-50%, -100%)`;
      card.classList.toggle("energized", a.energized);
    }

    for (const [tid, node] of hudNodes.entries()) {
      if (!seenIds.has(tid)) {
        node.remove();
        hudNodes.delete(tid);
      }
    }
  };

  // Telemetry panel updater
  const renderTelemetry = (detections, detectMs) => {
    if (detections.length === 0) {
      els.telemetryBox.innerHTML = `<div class="tel-empty">No SQR1 tag locked in frame (${detectMs.toFixed(1)} ms WASM scan)</div>`;
      return;
    }
    const d2deg = 180 / Math.PI;
    els.telemetryBox.innerHTML = detections.map((det) => {
      const p = det.payload;
      return `
        <div class="tel-card">
          <div class="tel-row"><strong>TAG #${p.tag_id}</strong><span class="pill">ECC fixed: ${det.ecc_errors_corrected}</span></div>
          <div class="tel-grid">
            <span>Size</span><span>${p.phys_size_mm} mm</span>
            <span>Env / Policy</span><span>${ENV_KIND_LABELS[p.env_kind] || p.env_kind} / ${POLICY_ACTION_LABELS[p.policy_action] || p.policy_action}</span>
            <span>Affordance</span><span>0x${p.affordance_flags.toString(16).padStart(4, "0")}</span>
            <span>BBox Half</span><span>[${p.bbox_half_mm.join(", ")}] mm</span>
            <span>Pos (m)</span><span>[${det.pos_m.map((v) => v.toFixed(3)).join(", ")}]</span>
            <span>Quat</span><span>[${det.quat.map((v) => v.toFixed(3)).join(", ")}]</span>
            <span>YPR (deg)</span><span>[${det.euler_ypr.map((v) => (v * d2deg).toFixed(1)).join(", ")}]</span>
            <span>Reproj Err</span><span>${det.reproj_err_px.toFixed(2)} px</span>
          </div>
        </div>
      `;
    }).join("");
  };

  // Main real-time loop
  let rafId = null;
  let stopped = false;
  let lastT = performance.now();
  let simTime = 0;
  let fpsSmooth = 60;

  const tick = (now) => {
    if (stopped) return;
    const dt = Math.min(0.05, Math.max(0.001, (now - lastT) / 1000));
    lastT = now;

    const intr = { fx: calibFocalPx, fy: calibFocalPx, cx: VIEW_W * 0.5, cy: VIEW_H * 0.5 };
    let frameReady = false;

    if (activeMode === "camera" && els.webcamVideo.readyState >= 2) {
      const vw = els.webcamVideo.videoWidth || VIEW_W;
      const vh = els.webcamVideo.videoHeight || VIEW_H;
      const scale = Math.max(VIEW_W / vw, VIEW_H / vh);
      const dw = vw * scale;
      const dh = vh * scale;
      videoCtx.drawImage(els.webcamVideo, (VIEW_W - dw) * 0.5, (VIEW_H - dh) * 0.5, dw, dh);
      const img = videoCtx.getImageData(0, 0, VIEW_W, VIEW_H);
      new Uint8Array(ex.memory.buffer, framePtr, VIEW_W * VIEW_H * 4).set(img.data);
      frameReady = true;
    } else if (activeMode === "sim") {
      if (els.simAutoOrbit.checked) {
        simTime += dt;
        const yawDeg = Math.sin(simTime * 0.85) * 32;
        const pitchDeg = Math.cos(simTime * 0.65) * 20;
        const rollDeg = Math.sin(simTime * 0.45) * 14;
        simSliders.yaw.value = yawDeg.toFixed(0);
        simSliders.pitch.value = pitchDeg.toFixed(0);
        simSliders.roll.value = rollDeg.toFixed(0);
        updateSimLabels();
      }
      const d2r = Math.PI / 180;
      const pose = {
        pitchRad: Number(simSliders.pitch.value) * d2r,
        yawRad: Number(simSliders.yaw.value) * d2r,
        rollRad: Number(simSliders.roll.value) * d2r,
        x: Number(simSliders.x.value),
        y: Number(simSliders.y.value),
        z: Number(simSliders.z.value),
      };
      frameImgData.data.set(studioBg);
      rngState = renderSyntheticCameraFrame({
        dstRgba: frameImgData.data,
        width: VIEW_W,
        height: VIEW_H,
        matrixU8: simMatrix,
        physSizeMm: simPhysMm,
        pose,
        intr,
        noisePct: Number(simSliders.noise.value),
        rngState,
      });
      new Uint8Array(ex.memory.buffer, framePtr, VIEW_W * VIEW_H * 4).set(frameImgData.data);
      frameReady = true;
    }

    if (frameReady) {
      const drawCOverlay = els.wasmOverlayChk.checked ? 1 : 0;
      const survOn = els.survHudChk ? els.survHudChk.checked : false;
      const t0 = performance.now();
      const detCnt = (typeof ex.bloom_wasm_sqr_detect_tracked === "function")
        ? ex.bloom_wasm_sqr_detect_tracked(VIEW_W, VIEW_H, intr.fx, intr.fy, intr.cx, intr.cy, drawCOverlay)
        : ex.bloom_wasm_sqr_detect(VIEW_W, VIEW_H, intr.fx, intr.fy, intr.cx, intr.cy, drawCOverlay);
      let survActive = 0, survIn = 0, survOut = 0, survAlerts = 0;
      if (survOn && typeof ex.bloom_wasm_surv_step === "function") {
        survActive = ex.bloom_wasm_surv_step(VIEW_W, VIEW_H, 1) >>> 0;
        if (typeof ex.bloom_wasm_surv_get_stats_ptr === "function") {
          const sp = ex.bloom_wasm_surv_get_stats_ptr() >>> 0;
          const sv = new Uint32Array(ex.memory.buffer, sp, 8);
          survIn = sv[2];
          survOut = sv[3];
          survAlerts = sv[4];
        }
      }
      const detectMs = performance.now() - t0;

      if (activeMode === "sim" || drawCOverlay || survOn) {
        frameImgData.data.set(new Uint8Array(ex.memory.buffer, framePtr, VIEW_W * VIEW_H * 4));
        videoCtx.putImageData(frameImgData, 0, 0);
      }

      const detections = readSqrDetections(ex, detCnt);
      const ovMode = els.overlayModeSel.value;
      const useWgpu = Boolean(wgpuOverlay && (ovMode === "auto" || ovMode === "webgpu"));

      const allLines = [];
      for (const det of detections) {
        const st = tagStateMap.get(det.payload.tag_id) || {};
        const energized = Object.values(st).some(Boolean);
        allLines.push(...buildArOverlaySegments(det, intr, energized).lines);
      }

      if (useWgpu) {
        els.wgpuCanvas.hidden = false;
        wgpuOverlay.renderLines(VIEW_W, VIEW_H, allLines);
      } else {
        els.wgpuCanvas.hidden = true;
      }

      const anchors = drawArOverlay2D(arCtx, VIEW_W, VIEW_H, detections, intr, tagStateMap, !useWgpu);
      updateAnchoredHud(anchors);
      renderTelemetry(detections, detectMs);

      const instFps = 1000 / Math.max(1, dt * 1000);
      fpsSmooth = fpsSmooth * 0.9 + instFps * 0.1;
      els.fpsReadout.textContent = `${fpsSmooth.toFixed(0)} FPS • WASM ${detectMs.toFixed(1)} ms • tags=${detections.length} • trk=${survActive} in=${survIn}/out=${survOut} al=${survAlerts}`;
    }

    rafId = requestAnimationFrame(tick);
  };

  const stop = () => {
    stopped = true;
    if (rafId !== null) cancelAnimationFrame(rafId);
    stopCamera();
  };
  window.addEventListener("pagehide", stop);
  window.addEventListener("beforeunload", stop);

  await switchMode("sim");
  rafId = requestAnimationFrame(tick);
  return { ex, stop };
}

if (typeof document !== "undefined") {
  window.addEventListener("DOMContentLoaded", () => {
    initSpatialQrApp();
  });
}
