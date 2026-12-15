export PATH := $(HOME)/.elan/bin:$(HOME)/.mozbuild/clang/bin:/opt/homebrew/opt/llvm/bin:$(HOME)/.local/bin:/opt/homebrew/bin:/usr/local/bin:$(PATH)

CC ?= clang
CXX ?= clang++
LEAN_BIN ?= lean
LEANCHECKER ?= leanchecker
AUDITOR ?= $(shell command -v auditor || echo $(HOME)/.local/bin/auditor)

CFLAGS = -std=c17 -O3 -Wall -Wextra -Werror -Iinclude
OBJCFLAGS = -std=c17 -O3 -Wall -Wextra -Werror -fobjc-arc -Iinclude
CXXFLAGS = -std=c++17 -ObjC++ -O3 -Wall -Wextra -Werror -fobjc-arc -Iinclude
FRAMEWORKS = -framework Metal -framework QuartzCore -framework Cocoa -framework CoreText -framework CoreGraphics -framework Foundation -framework IOSurface -framework AudioToolbox -framework AVFoundation -framework CoreMedia -framework CoreVideo

BUILD_DIR = build
LEAN_DIR = $(BUILD_DIR)/lean
LEAN_MOD = $(LEAN_DIR)/BloomInvariants.olean
CORE_OBJS = $(BUILD_DIR)/bloom_bobj.o $(BUILD_DIR)/bloom_scene.o $(BUILD_DIR)/bloom_sdk.o $(BUILD_DIR)/bloom_ui_kit.o $(BUILD_DIR)/bloom_gesture.o $(BUILD_DIR)/bloom_camera.o $(BUILD_DIR)/bloom_stream.o $(BUILD_DIR)/bloom_wire.o $(BUILD_DIR)/bloom_mesh_builder.o $(BUILD_DIR)/bloom_audio_mac.o $(BUILD_DIR)/bloom_analyze.o $(BUILD_DIR)/bloom_spatial_qr.o $(BUILD_DIR)/bloom_surveil.o $(BUILD_DIR)/bloom_flow_track.o $(BUILD_DIR)/bloom_aoi.o $(BUILD_DIR)/bloom_stereo.o $(BUILD_DIR)/bloom_extreme_vision.o $(BUILD_DIR)/bloom_noneuclid.o $(BUILD_DIR)/bloom_spacetime4d.o
MAC_OBJS = $(BUILD_DIR)/bloom_atlas_mac.o $(BUILD_DIR)/bloom_metal.o $(BUILD_DIR)/bloom_vision_mac.o $(BUILD_DIR)/bloom_host_mac.o $(BUILD_DIR)/bloom_script_mac.o $(BUILD_DIR)/bloom_ar_mac.o $(BUILD_DIR)/bloom_noneuclid_mac.o
EMBED_HDR = $(BUILD_DIR)/bloom_embedded_shaders.h
LIB_BLOOM = $(BUILD_DIR)/libbloom.a

BIN_CORE_TEST = $(BUILD_DIR)/test_bloom_core
BIN_METAL_TEST = $(BUILD_DIR)/test_bloom_metal
BIN_SDK_TEST = $(BUILD_DIR)/test_bloom_sdk
BIN_M2_TEST = $(BUILD_DIR)/test_bloom_m2
BIN_VRS_TEST = $(BUILD_DIR)/test_bloom_vrs
BIN_STREAM_TEST = $(BUILD_DIR)/test_bloom_stream_gpu
BIN_V3_TEST = $(BUILD_DIR)/test_bloom_v3
BIN_STAGE12_TEST = $(BUILD_DIR)/test_bloom_stage12
BIN_DEMO = $(BUILD_DIR)/bloom_studio_demo
BIN_DEEP_SEA = $(BUILD_DIR)/bloom_deep_sea_demo
BIN_CLI = $(BUILD_DIR)/bloom
BIN_SQR_TEST = $(BUILD_DIR)/test_spatial_qr
BIN_SURV_TEST = $(BUILD_DIR)/test_surveil
BIN_FLOW_TRACK_TEST = $(BUILD_DIR)/test_flow_track
BIN_AOI_TEST = $(BUILD_DIR)/test_aoi
BIN_STEREO_TEST = $(BUILD_DIR)/test_stereo
BIN_NE_TEST = $(BUILD_DIR)/test_noneuclid
BIN_NE_VRS_TEST = $(BUILD_DIR)/test_noneuclid_vrs
BIN_ST4_TEST = $(BUILD_DIR)/test_spacetime4d
BIN_EXT_TEST = $(BUILD_DIR)/test_extreme_vision
BIN_KH_TEST = $(BUILD_DIR)/test_khronos_gltf
BIN_CLAY_SWAP = $(BUILD_DIR)/clay_bloom_swap
BIN_PEANUT_SWAP = $(BUILD_DIR)/peanut_gb_bloom_swap
BIN_A2UI_SWAP = $(BUILD_DIR)/a2ui_bloom_swap
WASM_CORE = $(BUILD_DIR)/bloom_core.wasm
WASM_SRCS = web/bloom_wasm_rt.c web/bloom_wasm_bridge.c src/bloom_bobj.c src/bloom_scene.c src/bloom_camera.c src/bloom_mesh_builder.c src/bloom_ui_kit.c src/bloom_gesture.c src/bloom_spatial_qr.c src/bloom_surveil.c src/bloom_flow_track.c src/bloom_aoi.c src/bloom_stereo.c src/bloom_extreme_vision.c src/bloom_noneuclid.c src/bloom_spacetime4d.c
WASM_INCS = -DBLOOM_WASM_FREESTANDING -Iweb/wasm_sysroot -Iinclude
WASM_FLAGS = --target=wasm32 -O3 -std=c17 -ffreestanding -nostdlib -fno-builtin -Wall -Wextra -Werror $(WASM_INCS) -Wl,--no-entry -Wl,--export-all -Wl,-z,stack-size=65536

.PHONY: all lib cli wasm gate-wgpu test test-core test-sqr test-surveil test-flow-track test-aoi test-stereo test-extreme-vision test-noneuclid test-noneuclid-vrs test-spacetime4d test-cv gate-ci gate-conformance a2ui-swap gate-lean design-verify audit verify demo demo-deep-sea clean

all: $(LIB_BLOOM) $(BIN_CLI) $(BIN_CORE_TEST) $(BIN_SQR_TEST) $(BIN_SURV_TEST) $(BIN_FLOW_TRACK_TEST) $(BIN_AOI_TEST) $(BIN_STEREO_TEST) $(BIN_EXT_TEST) $(BIN_NE_TEST) $(BIN_NE_VRS_TEST) $(BIN_ST4_TEST) $(BIN_METAL_TEST) $(BIN_SDK_TEST) $(BIN_M2_TEST) $(BIN_VRS_TEST) $(BIN_STREAM_TEST) $(BIN_V3_TEST) $(BIN_STAGE12_TEST) $(BIN_DEMO) $(BIN_DEEP_SEA)

lib: $(LIB_BLOOM)

cli: $(BIN_CLI)

wasm: $(WASM_CORE)

$(WASM_CORE): $(WASM_SRCS) web/wasm_sysroot/*.h include/*.h Makefile
	@mkdir -p $(BUILD_DIR)
	$(CC) $(WASM_FLAGS) $(WASM_SRCS) -o $@

gate-wgpu: $(WASM_CORE) shaders/wgsl/*.wgsl web/bloom_wgpu.mjs tests/test_bloom_wgpu.mjs
	@echo "=== Stage 3 WebGPU + WASM Verification (naga + auditor gpu + Chrome Metal-3 WebGPU) ==="
	@mkdir -p $(BUILD_DIR)
	@test -s $(BUILD_DIR)/imported_sample.bobc || ( \
		python3 tools/bloom_import.py emit-sample-glb $(BUILD_DIR)/sample_mesh.glb && \
		python3 tools/bloom_import.py import --glb $(BUILD_DIR)/sample_mesh.glb --format bobc --out $(BUILD_DIR)/imported_sample.bobc )
	@for f in shaders/wgsl/*.wgsl; do n=$$(wc -l < "$$f" | tr -d ' '); echo "  $$f: $$n lines"; test $$n -le 400; naga "$$f" || exit 1; done
	$(AUDITOR) gpu shaders/wgsl --strict
	node tests/test_bloom_wgpu.mjs

$(EMBED_HDR): tools/embed_shaders.py shaders/*.metal Makefile
	@mkdir -p $(BUILD_DIR)
	python3 tools/embed_shaders.py --out $@

$(LIB_BLOOM): $(CORE_OBJS) $(MAC_OBJS) Makefile
	@mkdir -p $(BUILD_DIR)
	ar rcs $@ $(CORE_OBJS) $(MAC_OBJS)

$(BUILD_DIR)/bloom_bobj.o: src/bloom_bobj.c include/bloom_bobj.h include/bloom_abi.h Makefile
	@mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/bloom_scene.o: src/bloom_scene.c include/bloom_scene.h include/bloom_bobj.h include/bloom_abi.h Makefile
	@mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/bloom_sdk.o: src/bloom_sdk.c include/bloom_sdk.h include/bloom_gpu.h include/bloom_scene.h include/bloom_abi.h Makefile
	@mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/bloom_ui_kit.o: src/bloom_ui_kit.c include/bloom_ui_kit.h include/bloom_scene.h include/bloom_abi.h Makefile
	@mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/bloom_gesture.o: src/bloom_gesture.c include/bloom_gesture.h include/bloom_abi.h Makefile
	@mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/bloom_camera.o: src/bloom_camera.c include/bloom_camera.h include/bloom_abi.h Makefile
	@mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/bloom_stream.o: src/bloom_stream.c include/bloom_stream.h include/bloom_scene.h include/bloom_abi.h Makefile
	@mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/bloom_wire.o: src/bloom_wire.c include/bloom_wire.h include/bloom_sdk.h include/bloom_gpu.h include/bloom_scene.h include/bloom_bobj.h include/bloom_abi.h Makefile
	@mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/bloom_mesh_builder.o: src/bloom_mesh_builder.c include/bloom_mesh_builder.h include/bloom_scene.h include/bloom_abi.h Makefile
	@mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/bloom_audio_mac.o: src/bloom_audio_mac.c include/bloom_audio.h Makefile
	@mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/bloom_analyze.o: src/bloom_analyze.c include/bloom_analyze.h Makefile
	@mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/bloom_spatial_qr.o: src/bloom_spatial_qr.c include/bloom_spatial_qr.h Makefile
	@mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/bloom_surveil.o: src/bloom_surveil.c include/bloom_surveil.h Makefile
	@mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/bloom_flow_track.o: src/bloom_flow_track.c include/bloom_flow_track.h Makefile
	@mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/bloom_aoi.o: src/bloom_aoi.c include/bloom_aoi.h Makefile
	@mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/bloom_stereo.o: src/bloom_stereo.c include/bloom_stereo.h Makefile
	@mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/bloom_extreme_vision.o: src/bloom_extreme_vision.c include/bloom_extreme_vision.h Makefile
	@mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/bloom_noneuclid.o: src/bloom_noneuclid.c include/bloom_noneuclid.h Makefile
	@mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/bloom_spacetime4d.o: src/bloom_spacetime4d.c include/bloom_spacetime4d.h include/bloom_surveil.h include/bloom_flow_track.h include/bloom_stereo.h Makefile
	@mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/bloom_noneuclid_mac.o: src/bloom_noneuclid_mac.mm include/bloom_noneuclid.h $(EMBED_HDR) Makefile
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD_DIR)/bloom_atlas_mac.o: src/bloom_atlas_mac.m include/bloom_atlas.h include/bloom_scene.h Makefile
	@mkdir -p $(BUILD_DIR)
	$(CC) $(OBJCFLAGS) -c $< -o $@

$(BUILD_DIR)/bloom_metal.o: src/bloom_metal.mm include/bloom_gpu.h include/bloom_atlas.h include/bloom_scene.h $(EMBED_HDR) Makefile
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) -I$(BUILD_DIR) -c $< -o $@

$(BUILD_DIR)/bloom_vision_mac.o: src/bloom_vision_mac.mm include/bloom_vision.h include/bloom_scene.h include/bloom_abi.h $(EMBED_HDR) Makefile
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) -I$(BUILD_DIR) -c $< -o $@

$(BUILD_DIR)/bloom_host_mac.o: src/bloom_host_mac.mm include/bloom_host.h include/bloom_gpu.h include/bloom_scene.h Makefile
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD_DIR)/bloom_script_mac.o: src/bloom_script_mac.mm include/bloom_script.h include/bloom_audio.h include/bloom_gpu.h include/bloom_host.h include/bloom_scene.h include/bloom_sdk.h include/bloom_mesh_builder.h Makefile
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD_DIR)/bloom_ar_mac.o: src/bloom_ar_mac.mm include/bloom.h include/bloom_spatial_qr.h include/bloom_host.h include/bloom_gpu.h include/bloom_scene.h include/bloom_ui_kit.h Makefile
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BIN_CORE_TEST): tests/test_bloom_core.c $(BUILD_DIR)/bloom_bobj.o $(BUILD_DIR)/bloom_scene.o $(BUILD_DIR)/bloom_stream.o $(BUILD_DIR)/bloom_wire.o Makefile
	@mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) tests/test_bloom_core.c $(BUILD_DIR)/bloom_bobj.o $(BUILD_DIR)/bloom_scene.o $(BUILD_DIR)/bloom_stream.o $(BUILD_DIR)/bloom_wire.o -lm -o $@

$(BIN_SQR_TEST): tests/test_spatial_qr.c $(BUILD_DIR)/bloom_spatial_qr.o include/bloom_spatial_qr.h Makefile
	@mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) tests/test_spatial_qr.c $(BUILD_DIR)/bloom_spatial_qr.o -lm -o $@

$(BIN_SURV_TEST): tests/test_surveil.c $(BUILD_DIR)/bloom_surveil.o include/bloom_surveil.h Makefile
	@mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) tests/test_surveil.c $(BUILD_DIR)/bloom_surveil.o -lm -o $@

$(BIN_FLOW_TRACK_TEST): tests/test_flow_track.c $(BUILD_DIR)/bloom_flow_track.o include/bloom_flow_track.h Makefile
	@mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) tests/test_flow_track.c $(BUILD_DIR)/bloom_flow_track.o -lm -o $@

$(BIN_AOI_TEST): tests/test_aoi.c $(BUILD_DIR)/bloom_aoi.o include/bloom_aoi.h Makefile
	@mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) tests/test_aoi.c $(BUILD_DIR)/bloom_aoi.o -lm -o $@

$(BIN_STEREO_TEST): tests/test_stereo.c $(BUILD_DIR)/bloom_stereo.o include/bloom_stereo.h Makefile
	@mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) tests/test_stereo.c $(BUILD_DIR)/bloom_stereo.o -lm -o $@

$(BIN_EXT_TEST): tests/test_extreme_vision.c $(BUILD_DIR)/bloom_extreme_vision.o include/bloom_extreme_vision.h Makefile
	@mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) tests/test_extreme_vision.c $(BUILD_DIR)/bloom_extreme_vision.o -lm -o $@

$(BIN_NE_TEST): tests/test_noneuclid.c $(BUILD_DIR)/bloom_noneuclid.o include/bloom_noneuclid.h Makefile
	@mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) tests/test_noneuclid.c $(BUILD_DIR)/bloom_noneuclid.o -lm -o $@

$(BIN_NE_VRS_TEST): tests/test_noneuclid_vrs.mm include/bloom.h $(LIB_BLOOM) Makefile
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) tests/test_noneuclid_vrs.mm $(LIB_BLOOM) $(FRAMEWORKS) -lm -o $@

$(BIN_ST4_TEST): tests/test_spacetime4d.c $(BUILD_DIR)/bloom_spacetime4d.o $(BUILD_DIR)/bloom_surveil.o $(BUILD_DIR)/bloom_flow_track.o $(BUILD_DIR)/bloom_stereo.o include/bloom_spacetime4d.h include/bloom_surveil.h include/bloom_flow_track.h include/bloom_stereo.h Makefile
	@mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) tests/test_spacetime4d.c $(BUILD_DIR)/bloom_spacetime4d.o $(BUILD_DIR)/bloom_surveil.o $(BUILD_DIR)/bloom_flow_track.o $(BUILD_DIR)/bloom_stereo.o -lm -o $@

$(BIN_METAL_TEST): tests/test_bloom_metal.mm $(BUILD_DIR)/bloom_bobj.o $(BUILD_DIR)/bloom_scene.o $(BUILD_DIR)/bloom_atlas_mac.o $(BUILD_DIR)/bloom_metal.o Makefile
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) tests/test_bloom_metal.mm $(BUILD_DIR)/bloom_bobj.o $(BUILD_DIR)/bloom_scene.o $(BUILD_DIR)/bloom_atlas_mac.o $(BUILD_DIR)/bloom_metal.o $(FRAMEWORKS) -o $@

$(BIN_SDK_TEST): tests/test_bloom_sdk.mm $(LIB_BLOOM) Makefile
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) tests/test_bloom_sdk.mm $(LIB_BLOOM) $(FRAMEWORKS) -lm -o $@

$(BIN_M2_TEST): tests/test_bloom_m2.mm include/bloom.h $(LIB_BLOOM) Makefile
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) tests/test_bloom_m2.mm $(LIB_BLOOM) $(FRAMEWORKS) -lm -o $@

$(BIN_VRS_TEST): tests/test_bloom_vrs.mm include/bloom.h $(LIB_BLOOM) Makefile
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) tests/test_bloom_vrs.mm $(LIB_BLOOM) $(FRAMEWORKS) -lm -o $@

$(BIN_STREAM_TEST): tests/test_bloom_stream_gpu.mm include/bloom.h $(LIB_BLOOM) Makefile
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) tests/test_bloom_stream_gpu.mm $(LIB_BLOOM) $(FRAMEWORKS) -lm -o $@

$(BIN_V3_TEST): tests/test_bloom_v3.mm include/bloom.h $(LIB_BLOOM) Makefile
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) tests/test_bloom_v3.mm $(LIB_BLOOM) $(FRAMEWORKS) -lm -o $@

$(BIN_STAGE12_TEST): tests/test_bloom_stage12.mm include/bloom.h $(LIB_BLOOM) Makefile
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) tests/test_bloom_stage12.mm $(LIB_BLOOM) $(FRAMEWORKS) -lm -o $@

$(BIN_DEMO): examples/bloom_studio_demo.mm $(LIB_BLOOM) Makefile
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) examples/bloom_studio_demo.mm $(LIB_BLOOM) $(FRAMEWORKS) -o $@

$(BIN_DEEP_SEA): examples/bloom_deep_sea_demo.mm $(LIB_BLOOM) Makefile
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) examples/bloom_deep_sea_demo.mm $(LIB_BLOOM) $(FRAMEWORKS) -o $@

$(BIN_CLI): tools/bloom_cli.c include/bloom.h $(LIB_BLOOM) Makefile
	@mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) tools/bloom_cli.c $(LIB_BLOOM) $(FRAMEWORKS) -lm -lc++ -o $@

test-core: $(BIN_CORE_TEST)
	@mkdir -p $(BUILD_DIR)
	python3 tools/bloom_import.py emit-sample-glb $(BUILD_DIR)/sample_mesh.glb
	printf '<svg xmlns="http://www.w3.org/2000/svg"><g id="h_0" data-kind="slider" data-bind="0:0"><rect x="16" y="16" width="240" height="44" rx="6" fill="#22344CEB" stroke="#38D0FFFF"/><text x="20" y="34">ImportedSlider</text></g></svg>\n' > $(BUILD_DIR)/sample_ui.svg
	python3 tools/bloom_import.py import --glb $(BUILD_DIR)/sample_mesh.glb --svg $(BUILD_DIR)/sample_ui.svg --format bobc --out $(BUILD_DIR)/imported_sample.bobc --pbr-manifest $(BUILD_DIR)/imported_sample_pbr.blmw
	python3 tools/bloom_import.py inspect $(BUILD_DIR)/imported_sample.bobc
	python3 tools/bloom_import.py inspect $(BUILD_DIR)/imported_sample_pbr.blmw
	$(BIN_CORE_TEST) --imported-bobc $(BUILD_DIR)/imported_sample.bobc --imported-blmw $(BUILD_DIR)/imported_sample_pbr.blmw
	@echo "=== Gate 1: Zero Coupling Audit (Zero FLOW/INFO/SDL/ge_host_if) ==="
	! grep -rnE '#include[[:space:]]*["<]([^">]*/)?(flow|searu|ge_host_if|SDL|info\.h)' include/ src/ shaders/ tests/ examples/
	@echo "=== Gate 2b: Shader Line Budget <= 400 per file ==="
	@for f in shaders/*.metal; do n=$$(wc -l < "$$f" | tr -d ' '); echo "  $$f: $$n lines"; test $$n -le 400; done

test-sqr: $(BIN_SQR_TEST)
	$(BIN_SQR_TEST)

test-surveil: $(BIN_SURV_TEST)
	$(BIN_SURV_TEST)

test-flow-track: $(BIN_FLOW_TRACK_TEST)
	$(BIN_FLOW_TRACK_TEST)

test-aoi: $(BIN_AOI_TEST)
	$(BIN_AOI_TEST)

test-stereo: $(BIN_STEREO_TEST)
	$(BIN_STEREO_TEST)

test-extreme-vision: $(BIN_EXT_TEST)
	$(BIN_EXT_TEST)

test-noneuclid: $(BIN_NE_TEST)
	$(BIN_NE_TEST)

test-noneuclid-vrs: $(BIN_NE_VRS_TEST)
	$(BIN_NE_VRS_TEST)

test-spacetime4d: $(BIN_ST4_TEST)
	$(BIN_ST4_TEST)

test-cv: test-sqr test-surveil test-flow-track test-aoi test-stereo test-extreme-vision test-noneuclid test-spacetime4d

test: all
	@mkdir -p $(BUILD_DIR)
	python3 tools/bloom_import.py emit-sample-glb $(BUILD_DIR)/sample_mesh.glb
	printf '<svg xmlns="http://www.w3.org/2000/svg"><g id="h_0" data-kind="slider" data-bind="0:0"><rect x="16" y="16" width="240" height="44" rx="6" fill="#22344CEB" stroke="#38D0FFFF"/><text x="20" y="34">ImportedSlider</text></g></svg>\n' > $(BUILD_DIR)/sample_ui.svg
	python3 tools/bloom_import.py import --glb $(BUILD_DIR)/sample_mesh.glb --svg $(BUILD_DIR)/sample_ui.svg --format bobc --out $(BUILD_DIR)/imported_sample.bobc --pbr-manifest $(BUILD_DIR)/imported_sample_pbr.blmw
	python3 tools/bloom_import.py inspect $(BUILD_DIR)/imported_sample.bobc
	python3 tools/bloom_import.py inspect $(BUILD_DIR)/imported_sample_pbr.blmw
	$(BIN_CORE_TEST) --imported-bobc $(BUILD_DIR)/imported_sample.bobc --imported-blmw $(BUILD_DIR)/imported_sample_pbr.blmw
	$(BIN_SQR_TEST)
	$(BIN_SURV_TEST)
	$(BIN_FLOW_TRACK_TEST)
	$(BIN_AOI_TEST)
	$(BIN_STEREO_TEST)
	$(BIN_METAL_TEST)
	$(BIN_SDK_TEST)
	python3 tools/bloom_import.py emit-multi-glb $(BUILD_DIR)/multi_sample.glb
	python3 tools/bloom_import.py import --glb $(BUILD_DIR)/multi_sample.glb --format bobc --out $(BUILD_DIR)/multi_sample.bobc
	python3 tools/bloom_import.py inspect $(BUILD_DIR)/multi_sample.bobc
	$(BIN_M2_TEST) --multi-bobc $(BUILD_DIR)/multi_sample.bobc
	$(BIN_VRS_TEST)
	$(BIN_STREAM_TEST)
	$(BIN_V3_TEST)
	$(BIN_STAGE12_TEST)
	$(BIN_CLI) --help >/dev/null
	$(BIN_CLI) info >/dev/null
	$(BIN_CLI) status >/dev/null
	$(BIN_CLI) selftest

gate-ci: test
	@echo "=== Gate 1: Zero Coupling Audit (Zero FLOW/INFO/SDL/ge_host_if) ==="
	! grep -rnE '#include[[:space:]]*["<]([^">]*/)?(flow|searu|ge_host_if|SDL|info\.h)' include/ src/ shaders/ tests/ examples/
	@echo "=== Gate 2b: Shader Line Budget <= 400 per file ==="
	@for f in shaders/*.metal; do n=$$(wc -l < "$$f" | tr -d ' '); echo "  $$f: $$n lines"; test $$n -le 400; done
	@echo "=== Gate 7b: Headless Studio Demo Sanity Snapshot ==="
	$(BIN_DEMO) --headless-frames 5 --w 1920 --h 1080 --ppm $(BUILD_DIR)/studio_demo.ppm
	test -s $(BUILD_DIR)/studio_demo.ppm
	@echo "ALL MILESTONE-1 & MILESTONE-2 CI GATES PASSED!"

$(BIN_A2UI_SWAP): conformance/a2ui_bloom_swap.mm include/bloom.h $(LIB_BLOOM) Makefile
	@mkdir -p $(BUILD_DIR)
	$(CXX) -std=c++20 -ObjC++ -O3 -Wall -Wextra -Werror -fobjc-arc -Iinclude conformance/a2ui_bloom_swap.mm $(LIB_BLOOM) $(FRAMEWORKS) -lm -o $@

a2ui-swap: $(BIN_A2UI_SWAP)
	@mkdir -p $(BUILD_DIR)/conformance_deps/renders
	$(BIN_A2UI_SWAP) --headless --jsonl conformance/a2ui_sample.jsonl --ppm $(BUILD_DIR)/conformance_deps/renders/a2ui_bloom_swap.ppm

gate-conformance: $(LIB_BLOOM)
	@echo "=== External Conformance: Fetching Khronos glTF + Clay + Peanut-GB into $(BUILD_DIR)/conformance_deps ==="
	python3 conformance/fetch_conformance.py --import-bobc
	@echo "=== Compiling Conformance & OSS Backend Swap Harnesses ==="
	$(CXX) $(CXXFLAGS) conformance/test_khronos_gltf.mm $(LIB_BLOOM) $(FRAMEWORKS) -framework ImageIO -lm -o $(BIN_KH_TEST)
	$(CXX) -std=c++20 -ObjC++ -O3 -Wall -Wextra -Werror -fobjc-arc -Iinclude conformance/clay_bloom_swap.mm $(LIB_BLOOM) $(FRAMEWORKS) -lm -o $(BIN_CLAY_SWAP)
	$(CXX) -std=c++20 -ObjC++ -O3 -Wall -Wextra -Werror -fobjc-arc -Iinclude conformance/peanut_gb_bloom_swap.mm $(LIB_BLOOM) $(FRAMEWORKS) -lm -o $(BIN_PEANUT_SWAP)
	$(CXX) -std=c++20 -ObjC++ -O3 -Wall -Wextra -Werror -fobjc-arc -Iinclude conformance/a2ui_bloom_swap.mm $(LIB_BLOOM) $(FRAMEWORKS) -lm -o $(BIN_A2UI_SWAP)
	$(BIN_KH_TEST) --out-dir $(BUILD_DIR)/conformance_deps/renders
	$(BIN_CLAY_SWAP) --headless --ppm $(BUILD_DIR)/conformance_deps/renders/clay_bloom_swap.ppm
	$(BIN_PEANUT_SWAP) --headless --rom $(BUILD_DIR)/conformance_deps/dmg-acid2.gb --ppm $(BUILD_DIR)/conformance_deps/renders/peanut_gb_dmg_acid2.ppm
	$(BIN_A2UI_SWAP) --headless --jsonl conformance/a2ui_sample.jsonl --ppm $(BUILD_DIR)/conformance_deps/renders/a2ui_bloom_swap.ppm
	@echo "ALL EXTERNAL CONFORMANCE & OSS SWAP GATES PASSED!"

$(LEAN_MOD): lean/BloomInvariants.lean Makefile
	@mkdir -p $(LEAN_DIR)
	$(LEAN_BIN) -DwarningAsError=true --root=lean -o $@ $<

gate-lean: $(LEAN_MOD)
	@echo "=== Gate Lean: Pure-Init Lean 4 + leanchecker + Axiom Audit ==="
	LEAN_PATH=$(LEAN_DIR) $(LEANCHECKER) BloomInvariants
	@! grep -Eq '\bsorry\b|\bnative_decide\b|\baxiom\b' lean/BloomInvariants.lean
	@python3 -c 'import re; txt=open("lean/BloomInvariants.lean").read(); thms=re.findall(r"^\s*theorem\s+(\S+)", txt, re.M); assert len(thms)>=12, f"Too few theorems: {len(thms)}"; open("$(BUILD_DIR)/AxiomAudit.lean","w").write("import BloomInvariants\n" + "".join(f"#print axioms BloomInvariants.{t}\n" for t in thms)); print(f"  [LEAN4] Auditing {len(thms)} theorems...")'
	@ax_out="$$(LEAN_PATH=$(LEAN_DIR) $(LEAN_BIN) -DwarningAsError=true $(BUILD_DIR)/AxiomAudit.lean)" && \
		! printf '%s\n' "$$ax_out" | grep -Eq 'sorryAx|Lean\.ofReduceBool|Lean\.trustCompiler'
	@echo "  [PASS] lean/BloomInvariants.lean verified with lean + leanchecker (0 sorryAx, 0 ofReduceBool, 0 native_decide)"

design-verify:
	$(MAKE) -C domains/design verify

audit:
	$(AUDITOR) scan -C . --bugs --strict

verify: gate-ci gate-wgpu gate-lean design-verify audit
	@echo "BLOOM_VERIFY_ALL_PASS"

demo: $(BIN_DEMO)
	$(BIN_DEMO)

demo-deep-sea: $(BIN_DEEP_SEA)
	$(BIN_DEEP_SEA)

clean:
	rm -rf $(BUILD_DIR)
	$(MAKE) -C domains/design clean
