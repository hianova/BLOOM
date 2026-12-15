#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "bloom.h"
#include "../build/bloom_embedded_shaders.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

static float eval_vrs_rate(float u0, float u1, float gaze, float rf, float rm, float mr, float pr) {
    float uc = 0.5f * (u0 + u1);
    float d = fabsf(uc - gaze);
    if (d <= rf) return 1.0f;
    if (d <= rm) return mr;
    return pr;
}

static double median_of(std::vector<double> v) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    size_t n = v.size();
    return (n & 1u) ? v[n / 2u] : 0.5 * (v[n / 2u - 1u] + v[n / 2u]);
}

static id<MTLRasterizationRateMap> build_vrs_map(id<MTLDevice> dev, uint32_t w, uint32_t h) {
    uint32_t nx = 16u, ny = 16u;
    MTLRasterizationRateMapDescriptor *desc =
        [MTLRasterizationRateMapDescriptor rasterizationRateMapDescriptorWithScreenSize:MTLSizeMake(w, h, 1)];
    MTLRasterizationRateLayerDescriptor *layer =
        [[MTLRasterizationRateLayerDescriptor alloc] initWithSampleCount:MTLSizeMake(nx, ny, 1)];
    float aspect = (float)w / (float)h;
    float rf = 0.14f, rm = 0.34f;
    for (uint32_t i = 0u; i < nx; ++i) {
        layer.horizontalSampleStorage[i] =
            eval_vrs_rate((float)i / (float)nx, (float)(i + 1u) / (float)nx, 0.5f, rf, rm, 0.50f, 0.25f);
    }
    for (uint32_t j = 0u; j < ny; ++j) {
        layer.verticalSampleStorage[j] =
            eval_vrs_rate((float)j / (float)ny, (float)(j + 1u) / (float)ny, 0.5f, rf * aspect, rm * aspect, 0.50f, 0.25f);
    }
    [desc setLayer:layer atIndex:0];
    return [dev newRasterizationRateMapWithDescriptor:desc];
}

static bool bench_mode(id<MTLDevice> dev, id<MTLCommandQueue> queue, id<MTLRenderPipelineState> pso,
                       id<MTLRasterizationRateMap> rrm, uint32_t mode, const char *label) {
    const uint32_t W = 3840u, H = 2160u;
    MTLSize ps = [rrm physicalSizeForLayer:0];
    uint32_t pw = std::max(1u, (uint32_t)ps.width);
    uint32_t ph = std::max(1u, (uint32_t)ps.height);

    MTLTextureDescriptor *fullTd = [MTLTextureDescriptor
        texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:W height:H mipmapped:NO];
    fullTd.usage = MTLTextureUsageRenderTarget;
    fullTd.storageMode = MTLStorageModeShared;
    id<MTLTexture> fullTex = [dev newTextureWithDescriptor:fullTd];

    MTLTextureDescriptor *vrsTd = [MTLTextureDescriptor
        texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:pw height:ph mipmapped:NO];
    vrsTd.usage = MTLTextureUsageRenderTarget;
    vrsTd.storageMode = MTLStorageModeShared;
    id<MTLTexture> vrsTex = [dev newTextureWithDescriptor:vrsTd];
    if (!fullTex || !vrsTex) return false;

    BloomNonEuclidUniforms u;
    assert(bloom_noneuclid_make_frame_uniforms(W, H, mode, 2.2f, &u));

    auto run_pass = [&](id<MTLTexture> target, id<MTLRasterizationRateMap> rate_map) -> double {
        MTLRenderPassDescriptor *rpd = [MTLRenderPassDescriptor renderPassDescriptor];
        rpd.colorAttachments[0].texture = target;
        rpd.colorAttachments[0].loadAction = MTLLoadActionDontCare;
        rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
        if (rate_map) rpd.rasterizationRateMap = rate_map;

        id<MTLCommandBuffer> cb = [queue commandBuffer];
        id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rpd];
        [enc setRenderPipelineState:pso];
        [enc setVertexBytes:&u length:sizeof(u) atIndex:0];
        [enc setFragmentBytes:&u length:sizeof(u) atIndex:0];
        [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [enc endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        return ([cb GPUEndTime] - [cb GPUStartTime]) * 1000.0;
    };

    const int warmup = 3, iters = 9;
    std::vector<double> t_full, t_vrs;
    for (int i = 0; i < warmup + iters; ++i) {
        double ms = run_pass(fullTex, nil);
        if (i >= warmup) t_full.push_back(ms);
    }
    for (int i = 0; i < warmup + iters; ++i) {
        double ms = run_pass(vrsTex, rrm);
        if (i >= warmup) t_vrs.push_back(ms);
    }

    std::vector<uint8_t> full_px((size_t)W * H * 4u);
    std::vector<uint8_t> vrs_px((size_t)pw * ph * 4u);
    [fullTex getBytes:full_px.data() bytesPerRow:W * 4u fromRegion:MTLRegionMake2D(0, 0, W, H) mipmapLevel:0];
    [vrsTex  getBytes:vrs_px.data()  bytesPerRow:pw * 4u fromRegion:MTLRegionMake2D(0, 0, pw, ph) mipmapLevel:0];

    /* Check exact fovea-center accuracy via mapScreenToPhysicalCoordinates */
    double mse = 0.0;
    uint32_t cnt = 0u;
    const uint32_t rx = 180u, ry = 120u;
    for (uint32_t sy = H / 2u - ry; sy < H / 2u + ry; ++sy) {
        for (uint32_t sx = W / 2u - rx; sx < W / 2u + rx; ++sx) {
            MTLCoordinate2D pc = [rrm mapScreenToPhysicalCoordinates:MTLCoordinate2DMake((float)sx + 0.5f, (float)sy + 0.5f)
                                                          forLayer:0];
            uint32_t px = std::min(pw - 1u, (uint32_t)std::max(0.0f, pc.x));
            uint32_t py = std::min(ph - 1u, (uint32_t)std::max(0.0f, pc.y));
            size_t fi = ((size_t)sy * W + sx) * 4u;
            size_t vi = ((size_t)py * pw + px) * 4u;
            for (int c = 0; c < 3; ++c) {
                double diff = (double)full_px[fi + c] - (double)vrs_px[vi + c];
                mse += diff * diff;
            }
            cnt += 3u;
        }
    }
    mse /= std::max(1u, cnt);
    double psnr = (mse > 1e-6) ? (10.0 * log10((255.0 * 255.0) / mse)) : 99.99;

    double full_med = median_of(t_full);
    double vrs_med = median_of(t_vrs);
    double speedup = full_med / std::max(vrs_med, 1e-6);
    float px_ratio = ((float)pw * (float)ph) / ((float)W * (float)H);

    printf("  [NE-VRS-4K %s] Uniform (%ux%u): med=%.2f ms | VRS (%ux%u, %.1f%% px): med=%.2f ms | %.2fx speedup | Fovea PSNR=%.2f dB\n",
           label, W, H, full_med, pw, ph, px_ratio * 100.0f, vrs_med, speedup, psnr);

    assert(psnr >= 35.0);
    assert(speedup >= 1.15);
    return true;
}

int main() {
    @autoreleasepool {
        printf("=== BLOOM Non-Euclidean S^3 / H^3 4K Foveated VRS Benchmark ===\n");
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        assert(dev != nil);
        assert([dev supportsRasterizationRateMapWithLayerCount:1]);
        id<MTLCommandQueue> queue = [dev newCommandQueue];
        assert(queue != nil);

        const char *emb = bloom_embedded_noneuclid_shader();
        assert(emb != nullptr);
        NSError *err = nil;
        id<MTLLibrary> lib = [dev newLibraryWithSource:[NSString stringWithUTF8String:emb]
                                               options:[[MTLCompileOptions alloc] init]
                                                 error:&err];
        assert(lib != nil && "Compile bloom_noneuclid.metal failed");

        id<MTLFunction> vf = [lib newFunctionWithName:@"noneuclid_fs_vert"];
        id<MTLFunction> ff = [lib newFunctionWithName:@"noneuclid_fs_frag"];
        assert(vf && ff);

        MTLRenderPipelineDescriptor *rp = [[MTLRenderPipelineDescriptor alloc] init];
        rp.vertexFunction = vf;
        rp.fragmentFunction = ff;
        rp.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
        id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:rp error:&err];
        assert(pso != nil);

        id<MTLRasterizationRateMap> rrm = build_vrs_map(dev, 3840u, 2160u);
        assert(rrm != nil);

        assert(bench_mode(dev, queue, pso, rrm, BLOOM_NE_MODE_S3, "S3"));
        assert(bench_mode(dev, queue, pso, rrm, BLOOM_NE_MODE_H3, "H3"));
        printf("ALL NON-EUCLIDEAN 4K VRS BENCHMARKS PASSED!\n");
    }
    return 0;
}
