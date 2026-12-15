#ifndef BLOOM_UMBRELLA_H
#define BLOOM_UMBRELLA_H

/* Single-include public entry point for BLOOM (link against libbloom.a). */
#include "bloom_abi.h"
#include "bloom_bobj.h"
#include "bloom_scene.h"
#include "bloom_atlas.h"
#include "bloom_gpu.h"
#include "bloom_host.h"
#include "bloom_sdk.h"
#include "bloom_vision.h"
#include "bloom_analyze.h"
#include "bloom_ui_kit.h"
#include "bloom_gesture.h"
#include "bloom_camera.h"
#include "bloom_stream.h"
#include "bloom_wire.h"
#include "bloom_mesh_builder.h"
#include "bloom_audio.h"
#include "bloom_script.h"
#include "bloom_spatial_qr.h"
#include "bloom_surveil.h"
#include "bloom_flow_track.h"
#include "bloom_aoi.h"
#include "bloom_stereo.h"
#include "bloom_noneuclid.h"
#include "bloom_spacetime4d.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Run live macOS AVFoundation + Metal/Cocoa Spatial-QR AR preview (headless smoke supported). */
int bloom_sqr_live_mac(uint32_t width, uint32_t height, uint32_t max_frames,
                       bool headless, float fx, float fy);

#ifdef __cplusplus
}
#endif

#endif /* BLOOM_UMBRELLA_H */
