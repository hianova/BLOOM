#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "bloom_noneuclid.h"
#include "../build/bloom_embedded_shaders.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

bool bloom_noneuclid_export_mp4_mac(uint32_t mode, uint32_t width, uint32_t height,
                                   uint32_t frames, uint32_t fps, const char *out_mp4) {
    if (!out_mp4 || !out_mp4[0] || width == 0u || height == 0u ||
        width > 4096u || height > 4096u || frames == 0u || fps == 0u) {
        return false;
    }

    @autoreleasepool {
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        if (!dev) return false;
        id<MTLCommandQueue> queue = [dev newCommandQueue];
        if (!queue) return false;

        NSString *src = nil;
        const char *paths[] = {"shaders/bloom_noneuclid.metal", "BLOOM/shaders/bloom_noneuclid.metal"};
        for (size_t i = 0; i < 2 && !src; ++i) {
            NSString *p = [NSString stringWithUTF8String:paths[i]];
            src = [NSString stringWithContentsOfFile:p encoding:NSUTF8StringEncoding error:nil];
        }
        if (!src) {
            const char *emb = bloom_embedded_noneuclid_shader();
            if (emb) src = [NSString stringWithUTF8String:emb];
        }
        if (!src) return false;

        NSError *err = nil;
        MTLCompileOptions *opts = [[MTLCompileOptions alloc] init];
        id<MTLLibrary> lib = [dev newLibraryWithSource:src options:opts error:&err];
        if (!lib) {
            fprintf(stderr, "[BLOOM noneuclid] Metal compile error: %s\n",
                    err ? [[err localizedDescription] UTF8String] : "unknown");
            return false;
        }
        id<MTLFunction> fn = [lib newFunctionWithName:@"noneuclid_render_kernel"];
        if (!fn) return false;

        id<MTLComputePipelineState> pso = [dev newComputePipelineStateWithFunction:fn error:&err];
        if (!pso) {
            fprintf(stderr, "[BLOOM noneuclid] Pipeline error: %s\n",
                    err ? [[err localizedDescription] UTF8String] : "unknown");
            return false;
        }

        MTLTextureDescriptor *td = [MTLTextureDescriptor
            texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                       width:width
                                      height:height
                                   mipmapped:NO];
        td.usage = MTLTextureUsageShaderWrite;
        td.storageMode = MTLStorageModeShared;
        id<MTLTexture> tex = [dev newTextureWithDescriptor:td];
        if (!tex) return false;

        size_t row_bytes = (size_t)width * 4u;
        size_t frame_bytes = row_bytes * (size_t)height;
        uint8_t *rgba = (uint8_t *)malloc(frame_bytes);
        if (!rgba) return false;

        char dim_arg[64], fps_arg[32];
        snprintf(dim_arg, sizeof(dim_arg), "%ux%u", width, height);
        snprintf(fps_arg, sizeof(fps_arg), "%u", fps);

        int pipefd[2];
        if (pipe(pipefd) != 0) {
            free(rgba);
            return false;
        }
        pid_t pid = fork();
        if (pid < 0) {
            close(pipefd[0]);
            close(pipefd[1]);
            free(rgba);
            return false;
        }
        if (pid == 0) {
            close(pipefd[1]);
            dup2(pipefd[0], STDIN_FILENO);
            close(pipefd[0]);
            const char *args[] = {
                "ffmpeg", "-y", "-v", "error",
                "-f", "rawvideo", "-pix_fmt", "rgba",
                "-s", dim_arg, "-r", fps_arg, "-i", "-",
                "-c:v", "libx264", "-pix_fmt", "yuv420p",
                "-crf", "18", "-movflags", "+faststart",
                out_mp4, NULL
            };
            execvp("ffmpeg", (char *const *)args);
            _exit(127);
        }
        close(pipefd[0]);

        bool io_ok = true;
        MTLRegion region = MTLRegionMake2D(0, 0, width, height);
        MTLSize grid = MTLSizeMake(width, height, 1);
        MTLSize tg = MTLSizeMake(16, 16, 1);

        for (uint32_t f = 0u; f < frames; ++f) {
            float t = (float)f / (float)fps;
            BloomNonEuclidUniforms u;
            if (!bloom_noneuclid_make_frame_uniforms(width, height, mode, t, &u)) {
                io_ok = false;
                break;
            }
            id<MTLCommandBuffer> cb = [queue commandBuffer];
            id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoder];
            [enc setComputePipelineState:pso];
            [enc setTexture:tex atIndex:0];
            [enc setBytes:&u length:sizeof(u) atIndex:0];
            [enc dispatchThreads:grid threadsPerThreadgroup:tg];
            [enc endEncoding];
            [cb commit];
            [cb waitUntilCompleted];

            [tex getBytes:rgba bytesPerRow:row_bytes fromRegion:region mipmapLevel:0];

            size_t sent = 0u;
            while (sent < frame_bytes) {
                ssize_t w = write(pipefd[1], rgba + sent, frame_bytes - sent);
                if (w <= 0) {
                    io_ok = false;
                    break;
                }
                sent += (size_t)w;
            }
            if (!io_ok) break;
        }

        close(pipefd[1]);
        int st = 0;
        waitpid(pid, &st, 0);
        free(rgba);
        return io_ok && WIFEXITED(st) && (WEXITSTATUS(st) == 0);
    }
}
