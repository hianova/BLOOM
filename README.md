# BLOOM vNext — Pure-GPU Constraint-Native 3D + UI Substrate

Clean-slate Metal-First graphics and UI architecture built directly on Apple M1 silicon limits and algorithmic information density proofs (`./research`). **Zero `FLOW` / `SDL` / third-party library dependencies.**

---

## Architecture Stack

| Layer | Module | Responsibility |
| :--- | :--- | :--- |
| **Layer 0** | [`include/bloom.h`](include/bloom.h), [`include/bloom_abi.h`](include/bloom_abi.h), [`include/bloom_host.h`](include/bloom_host.h), [`src/bloom_host_mac.mm`](src/bloom_host_mac.mm) | Single umbrella header `bloom.h`, zero-coupling external simulation projection bridge (`BloomStateProjection` preserving `mat_id` on `BLOOM_PROJ_FLAGS`), Cocoa `NSWindow` / `CAMetalLayer` / `NSTextInputClient` (CJK IME, pinch, keyup, clipboard) |
| **Layer 1** | [`include/bloom_bobj.h`](include/bloom_bobj.h), [`src/bloom_bobj.c`](src/bloom_bobj.c), [`include/bloom_scene.h`](include/bloom_scene.h), [`src/bloom_scene.c`](src/bloom_scene.c) | 3C Dual-Form Binary SSOT (`BOBC`/`BOBR`), Generational SlotMap object manager, automatic Front-to-Back Early-Z meshlet sorting, extended Flexbox, interactive widgets, `fnv1a64(id)` hot-reload state preservation, PBR material/light registry, Timeline & Idle Zero-Submit |
| **Layer 2** | [`include/bloom_gpu.h`](include/bloom_gpu.h), [`include/bloom_atlas.h`](include/bloom_atlas.h), [`include/bloom_audio.h`](include/bloom_audio.h), [`src/bloom_atlas_mac.m`](src/bloom_atlas_mac.m), [`src/bloom_metal.mm`](src/bloom_metal.mm), [`src/bloom_audio_mac.c`](src/bloom_audio_mac.c), [`tools/embed_shaders.py`](tools/embed_shaders.py) | Single-CommandBuffer TBDR Render Graph (`Blit -> Compute Cull -> Optional Shadow/VFX -> Single RenderPass -> Optional HDR PostFX`), Triple-Buffered `Shared\|WriteCombined` rings, opt-in 2K PCF 3x3 Directional Shadow Map + `k_vfx_step` GPU Particle VFX, C17 `AudioToolbox`/headless PCM spatial audio, embedded Metal shaders (`bloom_gpu_create(layer, NULL)` zero-path init), mipmapped PBR `texture2d_array`, `MTLStorageModeMemoryless` `Depth32Float` |
| **Layer 3** | [`shaders/bloom_core.metal`](shaders/bloom_core.metal), [`shaders/bloom_grounding.metal`](shaders/bloom_grounding.metal), [`shaders/bloom_pbr.metal`](shaders/bloom_pbr.metal), [`shaders/bloom_shadow.metal`](shaders/bloom_shadow.metal), [`shaders/bloom_vfx.metal`](shaders/bloom_vfx.metal), [`shaders/bloom_sprite.metal`](shaders/bloom_sprite.metal), [`shaders/bloom_vision.metal`](shaders/bloom_vision.metal) | Compact specialized `fp16` Metal 3 shaders (`<= 400` lines each, `maxTotalThreadsPerThreadgroup == 1024`): Compute cluster cull, Track A `BloomVtx12` + HW `[[clip_distance]]`, Cook-Torrance metallic-roughness PBR + PCF shadow sampling, GPU particle physics & HDR billboards, Track B analytic proxies, `Refetch20B` UI quads / shadows / glyphs / RGBA8 sprites, adaptive half-res ID grounding/reduction, and TBDR `16x8` vision atlas scoring |
| **Stage 1 CLI** | [`include/bloom_script.h`](include/bloom_script.h), [`include/bloom_analyze.h`](include/bloom_analyze.h), [`src/bloom_script_mac.mm`](src/bloom_script_mac.mm), [`src/bloom_analyze.c`](src/bloom_analyze.c), [`tools/bloom_cli.c`](tools/bloom_cli.c), [`examples/sample_stage12.bscene.json`](examples/sample_stage12.bscene.json) | Declarative `.bscene.json` runtime + allowlisted A2UI tree, `bloom render` offline exporter (`PNG` including 4-view `--view quad` / `PPM` / `H.264 MP4` via `ffmpeg` pipe / `WAV` / Grounded QA JSON), `bloom track` GPU `BloomVision` video tracker (`MP4` $\to$ Q16.16 `video_trace.json`), `bloom analyze` real-time template-free open-scene environment/behavior analyzer + Lean 4 reactive policy emitter, `bloom lint` GPU-grounded UI/3D verifier (`0`-token stdout on clean scenes), and `bloom preview` live hot-reload Cocoa window |
| **Stage 3 WebGPU** | [`web/bloom_wasm_rt.c`](web/bloom_wasm_rt.c), [`web/bloom_wasm_bridge.c`](web/bloom_wasm_bridge.c), [`shaders/wgsl/`](shaders/wgsl/), [`web/bloom_wgpu.mjs`](web/bloom_wgpu.mjs), [`web/demo.html`](web/demo.html), [`web/bloom_cv_lab.html`](web/bloom_cv_lab.html) | Freestanding `wasm32` compile of Layer 0/1 + CV C17 core (`build/bloom_core.wasm`: SQR1, surveillance, 4D spacetime fibers, AOI caliper, MOSSE gimbal, non-Euclidean uniforms) + zero-extension WGSL backend (`naga` & `auditor gpu` verified: compute cull, 2K PCF shadows, PBR, HDR PostFX, VFX particles, HUD, $S^3$/$H^3$ non-Euclidean raymarcher, Idle Zero-Submit) |
| **M2 Packages** | [`include/bloom_ui_kit.h`](include/bloom_ui_kit.h), [`src/bloom_ui_kit.c`](src/bloom_ui_kit.c), [`include/bloom_gesture.h`](include/bloom_gesture.h), [`src/bloom_gesture.c`](src/bloom_gesture.c), [`include/bloom_camera.h`](include/bloom_camera.h), [`src/bloom_camera.c`](src/bloom_camera.c) | Track 2A Dark/Light `BloomTheme` tokens + 12 UI kit builders & zero-alloc Gesture/Keymap state machine (`Click/DoubleClick/LongPress/Drag/Pinch/Wheel/Action`); Track 2B Orbit/Fly/Follow/Trauma camera controller + screen raycast (`Sphere`/`AABB`) |
| **SDK / Vision** | [`include/bloom_sdk.h`](include/bloom_sdk.h), [`src/bloom_sdk.c`](src/bloom_sdk.c), [`include/bloom_vision.h`](include/bloom_vision.h), [`src/bloom_vision_mac.mm`](src/bloom_vision_mac.mm), [`include/bloom_spatial_qr.h`](include/bloom_spatial_qr.h), [`src/bloom_spatial_qr.c`](src/bloom_spatial_qr.c), [`include/bloom_surveil.h`](include/bloom_surveil.h), [`src/bloom_surveil.c`](src/bloom_surveil.c), [`include/bloom_flow_track.h`](include/bloom_flow_track.h), [`src/bloom_flow_track.c`](src/bloom_flow_track.c), [`include/bloom_aoi.h`](include/bloom_aoi.h), [`src/bloom_aoi.c`](src/bloom_aoi.c), [`include/bloom_stereo.h`](include/bloom_stereo.h), [`src/bloom_stereo.c`](src/bloom_stereo.c), [`include/bloom_noneuclid.h`](include/bloom_noneuclid.h), [`src/bloom_noneuclid.c`](src/bloom_noneuclid.c), [`src/bloom_noneuclid_mac.mm`](src/bloom_noneuclid_mac.mm), [`shaders/bloom_noneuclid.metal`](shaders/bloom_noneuclid.metal), [`include/bloom_spacetime4d.h`](include/bloom_spacetime4d.h), [`src/bloom_spacetime4d.c`](src/bloom_spacetime4d.c), [`src/bloom_ar_mac.mm`](src/bloom_ar_mac.mm), [`tests/test_bloom_sdk.mm`](tests/test_bloom_sdk.mm), [`tests/test_bloom_m2.mm`](tests/test_bloom_m2.mm), [`tests/test_spatial_qr.c`](tests/test_spatial_qr.c), [`tests/test_surveil.c`](tests/test_surveil.c), [`tests/test_flow_track.c`](tests/test_flow_track.c), [`tests/test_aoi.c`](tests/test_aoi.c), [`tests/test_stereo.c`](tests/test_stereo.c), [`tests/test_noneuclid.c`](tests/test_noneuclid.c), [`tests/test_spacetime4d.c`](tests/test_spacetime4d.c) | Unified Embodied UI & 3D Grounding SDK + GPU TBDR `16x8` 6-DoF visual localization + freestanding SQR1 Spatial-QR RS(24,16) SE(3) tracker + Kalman surveillance + Industrial/Tactical C17 CV Suite + Non-Euclidean Metal 3 ($S^3$/$H^3$) + 4D Spacetime $(x,y,z,t)$ Surveillance Visualizer + Milestone 2 4K hardware CI suite |
| **Tools** | [`tools/bloom_import.py`](tools/bloom_import.py) | Optional build-time compiler turning multi-node glTF 2.0 `.glb` (world TRS propagation, Morton-sorted meshlets, PBR base color) + `.svg` into `.bobc` / `.bobr` (`0` runtime XML/JSON tax) |
| **Design Domains** | [`domains/design/`](domains/design/), [`domains/design/domains/art/`](domains/design/domains/art/), [`domains/design/domains/music/`](domains/design/domains/music/) | Pure-`Init` Lean 4 aesthetic & structural theory proofs (`Design.DesignTheory`, `Art.ArtTheory`, `Music.MusicTheory`: `28` theorems, `0 sorry / 0 axiom`), lightweight prototype checks ([`design_proto.py`](domains/design/prototypes/design_proto.py)), and `INFO × BLOOM` empirical studies |

---

## Build, 7-Gate Hardware CI & Demo

```sh
make clean && make verify    # Builds libbloom.a, runs gate-ci, gate-lean, design-verify, and auditor strict scan
make clean && make gate-ci   # Builds build/libbloom.a, runs M1/SDK/M2 4K CI, zero-coupling & shader checks
make design-verify           # Verifies Design.DesignTheory, Art.ArtTheory, Music.MusicTheory & design_proto.py
make lib                     # Emits self-contained build/libbloom.a with embedded Metal 3 shaders
make demo                    # Opens native Retina Cocoa + Metal 3 Studio Demo
build/bloom render examples/sample_stage12.bscene.json --out-ppm build/stage12.ppm --out-mp4 build/stage12.mp4 --out-wav build/stage12.wav --out-grounded build/stage12_qa.json --frames 45 --fps 30
build/bloom render examples/sample_stage12.bscene.json --view quad --out-png build/stage12_quad.png --frames 1
build/bloom track build/stage12.mp4 --scene examples/sample_stage12.bscene.json --out-trace build/stage12_trace.json
build/bloom analyze build/stage12.mp4 --out-json build/analysis.json --out-trace build/analyzed_trace.json --out-lean build/SceneCert.lean
build/bloom lint examples/sample_stage12.bscene.json --strict    # 0 bytes stdout when clean; --json for full report
build/bloom preview examples/sample_stage12.bscene.json --width 1280 --height 720
build/bloom sqr encode --id 42 --size-mm 120 --affordance 0x05 --bbox 60,60,60 --out-ppm build/sqr42.ppm --out-svg build/sqr42.svg
build/bloom sqr decode build/sqr42.ppm --out-json build/sqr42.json --out-overlay-ppm build/sqr42_overlay.ppm
build/bloom sqr live --width 1280 --height 720               # Live macOS AVFoundation + Metal/Cocoa 6-DoF AR + Surveillance HUD (--headless --frames N for CI)
build/bloom surveil build/stage12.mp4 --zone 0.25,0.65,0.75,0.98 --tripwire 0.05,0.55,0.95,0.55 --out-json build/surveil.json --out-overlay-ppm build/surveil_hud.ppm
build/bloom noneuclid --mode showcase --w 1280 --h 720 --frames 300 --fps 30 --out-mp4 build/videos/bloom_noneuclid_s3_h3.mp4
build/bloom spacetime build/stage12.mp4 --zone 0.25,0.65,0.75,0.98 --tripwire 0.05,0.55,0.95,0.55 --out-mp4 build/videos/bloom_spacetime4d.mp4
make test-noneuclid-vrs      # Hardware Apple Silicon 4K MTLRasterizationRateMap VRS benchmark for S^3 & H^3
make test-sqr                # Verifies SQR1 RS(24,16) encoding, perspective warp, ECC recovery, SE(3) coasting & rigidity check
make test-surveil            # Verifies multi-object Kalman tracking, B4_BOT occlusion coasting, tripwire & perimeter alerts
make test-cv                 # Verifies all 7 freestanding C17 CV/4D suites (sqr, surveil, flow-track, aoi, stereo, noneuclid, spacetime4d)
make gate-wgpu              # Builds bloom_core.wasm, validates shaders/wgsl/*.wgsl with naga + auditor gpu, runs headless Chrome WebGPU CI
```

### Pure-C17 Industrial & Tactical CV Suite (`make test-cv`)

All modules compile under `-std=c17 -O3 -Wall -Wextra -Werror` and freestanding `wasm32` (`-DBLOOM_WASM_FREESTANDING`, zero heap allocation in core step loops, stack `<= 8192 B`, zero external coupling):

- **`bloom_flow_track` (`include/bloom_flow_track.h`, `src/bloom_flow_track.c`)**: Shi-Tomasi / FAST-9 corner selector, 3-level pyramidal Lucas-Kanade sparse optical flow (`bloom_klt_*`), deterministic 2D rigid/similarity RANSAC + EIS affine stabilization warp (`bloom_eis_*`), 64x64 2D radix-2 FFT MOSSE single-target gimbal tracker (`bloom_mosse_*`), and Laplacian/edge/histogram camera tamper & defocus monitor (`bloom_cam_health_*`).
- **`bloom_aoi` (`include/bloom_aoi.h`, `src/bloom_aoi.c`)**: Sub-pixel 1D/2D/radial caliper edge detector (`bloom_aoi_caliper_*`), deterministic MSAC RANSAC line/circle metrology with tolerance flags (`bloom_aoi_fit_*`), 4-level coarse-to-fine pyramid gradient/ZNCC template matcher (`bloom_aoi_match_template`), and LK-aligned golden-reference residual defect extraction (`bloom_aoi_golden_diff`).
- **`bloom_stereo` (`include/bloom_stereo.h`, `src/bloom_stereo.c`)**: Brown-Conrady radial/tangential lens undistortion (`bloom_cam_undistort_rgba8`), 5x5 Census + 4-path Semi-Global Matching (SGM) disparity with LR consistency & sub-pixel refinement (`bloom_stereo_sgm_step`), and 2.5D free-space / obstacle occupancy grid + safe corridor steering (`bloom_stereo_occupancy_grid`).
- **`bloom_noneuclid` (`include/bloom_noneuclid.h`, `src/bloom_noneuclid.c`, `shaders/bloom_noneuclid.metal`, `shaders/wgsl/bloom_noneuclid.wgsl`)**: Pure-C17 $S^3$ hypersphere & $H^3$ Minkowski hyperboloid geodesic math (`{4,3,5}` cubic honeycomb reflections, $SO(4)$ double rotation) paired with Metal 3 (Compute + hardware 4K Foveated VRS RenderPass) & WebGPU WGSL geodesic raymarching & H.264 MP4 export (`bloom noneuclid`).
- **`bloom_spacetime4d` (`include/bloom_spacetime4d.h`, `src/bloom_spacetime4d.c`)**: Lifts `bloom_surveil` tracks (with optional true metric depth fusion from `bloom_stereo_sgm_step` via `bloom_st4_push_surv_stereo_frame`) and `bloom_klt_step_gray8` worldline fibers + 64x64 edge foliation slices into a 4D $(x,y,z,t)$ manifold with oblique hyperplane slicing, Closest-Point-of-Approach (`CPA`) convergence detection, metric-pluck ripples, and PiP HUD MP4 rendering (`bloom spacetime`).

External zero-path consumers only need `#include "bloom.h"`, link against `build/libbloom.a`, and call `bloom_gpu_create(layer, NULL)`.

---

## External Conformance & Open-Source Drop-In Swaps

```sh
make gate-conformance   # Downloads upstream assets into gitignored build/conformance_deps/ and verifies all suites
```

- **Khronos `glTF-Sample-Assets` (`conformance/test_khronos_gltf.mm`)**: Tests 8 official `.glb` models (`Box`, `BoxTextured`, `BoxInterleaved`, `CesiumMilkTruck`, `DamagedHelmet`, `MetalRoughSpheres`, `NegativeScaleTest`, `Avocado`) with 4x4 matrix TRS decomposition, sparse/normalized accessors, PBR albedo/MR/normal/AO/emissive maps, negative-scale winding preservation, GPU grounding, determinism, Idle Zero-Submit, and `4K DamagedHelmet` (`med = 1.723 ms`).
- **`nicbarker/clay` UI Swap (`conformance/clay_bloom_swap.mm`)**: Swaps Clay's renderer directly onto `libbloom.a` (`pos_absolute`, nested scissor containers, CJK+ASCII CoreText measuring, hover/click state changes, dynamic resize, 300-frame soak `med = 0.916 ms` at 102+ commands/frame).
- **`deltabeard/Peanut-GB` + `dmg-acid2.gb` Swap (`conformance/peanut_gb_bloom_swap.mm`)**: Runs unmodified `peanut_gb.h` Game Boy PPU output onto `libbloom.a` (`Zero SDL2`), streaming `160x144` RGBA8 via single in-place `bloom_atlas_update_sprite_rgba8` slot (`sprite_nearest = true`, 4 DMG shades verified, 1,000-frame live soak `med = 0.806 ms`, zero atlas leakage).
- **Google A2UI Protocol Swap (`conformance/a2ui_bloom_swap.mm` + `conformance/a2ui_sample.jsonl`)**: Streams declarative A2UI JSONL (`surfaceUpdate`, `dataModelUpdate`, `beginRendering`, `deleteSurface`) via flat adjacency list lookup and strict Component Catalog allowlisting (`RawScript` rejected) onto `bloom_ui_kit.h` + `libbloom.a`, verifies GPU occlusion-aware anchoring (`confirm_btn` `11,428 px`) & `userAction` roundtrip, and sustains 300 dynamic rebuild+render frames at `med = 0.506 ms`, `p99 = 0.533 ms` (`make a2ui-swap`).

- **Silicon, Architecture & Ecosystem Research**: [`research/README.md`](research/README.md) (`01`–`11`: M1 limits, GPUI comparison, Tri-Layer SSOT, 3D Constraint-Native SSOT, `../INFO` Hutter MDL format density proofs, frontend/3D package inventory, and Embodied UI SDK / Pixel Grounding M1 benchmarks).
- **Consumer Boundary**: Stable C ABI host contract (`ge_host_if.h`, decoupled across repo boundaries).
