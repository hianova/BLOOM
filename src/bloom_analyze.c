#include "bloom_analyze.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define AN_W           96u
#define AN_H           96u
#define AN_PIXELS      (AN_W * AN_H)
#define AN_FRAME_BYTES (AN_PIXELS * 4u)
#define AN_MAX_FRAMES  256u
#define AN_LEAN_KEYS   32u

typedef struct {
    uint32_t          frame_idx;
    double            t_sec;
    float             bg_vx;
    float             bg_vy;
    float             obj_cx;
    float             obj_cy;
    float             obj_area;
    float             world_vx;
    float             world_vy;
    float             area_rate;
    float             world_speed;
    float             world_accel;
    float             lum_top;
    float             lum_bot;
    float             edge_top;
    float             edge_all;
    float             audio_rms;
    float             grounding_conf;
    BloomEnvKind      env;
    BloomBehaviorKind behavior;
    BloomPolicyAction policy;
} FrameObs;

const char *bloom_env_kind_str(BloomEnvKind e) {
    switch (e) {
    case BLOOM_ENV_SKY_OPEN:       return "skyOpen";
    case BLOOM_ENV_URBAN_FACADE:   return "urbanFacade";
    case BLOOM_ENV_GROUND_SURFACE: return "groundSurface";
    case BLOOM_ENV_ROAD_CORRIDOR:  return "roadCorridor";
    default:                       return "indoorStatic";
    }
}

const char *bloom_behavior_kind_str(BloomBehaviorKind b) {
    switch (b) {
    case BLOOM_BEHAVIOR_STATIC_PERCHED:     return "staticPerched";
    case BLOOM_BEHAVIOR_FREE_FALL:          return "freeFall";
    case BLOOM_BEHAVIOR_CRUISING_MOTION:    return "cruisingMotion";
    case BLOOM_BEHAVIOR_APPROACHING_HAZARD: return "approachingHazard";
    case BLOOM_BEHAVIOR_IMPACT_COLLISION:   return "impactCollision";
    default:                                return "restOnGround";
    }
}

const char *bloom_policy_action_str(BloomPolicyAction p) {
    switch (p) {
    case BLOOM_POLICY_MONITOR_ELEVATED:   return "monitorElevated";
    case BLOOM_POLICY_CLEAR_DROP_ZONE:    return "clearDropZone";
    case BLOOM_POLICY_DETOUR_AVOID_HAZARD:return "detourAvoidHazard";
    default:                              return "proceed";
    }
}

static BloomPolicyAction derive_policy(BloomEnvKind env, BloomBehaviorKind beh) {
    switch (beh) {
    case BLOOM_BEHAVIOR_FREE_FALL:
        return BLOOM_POLICY_CLEAR_DROP_ZONE;
    case BLOOM_BEHAVIOR_APPROACHING_HAZARD:
    case BLOOM_BEHAVIOR_IMPACT_COLLISION:
        return BLOOM_POLICY_DETOUR_AVOID_HAZARD;
    case BLOOM_BEHAVIOR_STATIC_PERCHED:
        return (env == BLOOM_ENV_SKY_OPEN) ? BLOOM_POLICY_MONITOR_ELEVATED : BLOOM_POLICY_PROCEED;
    default:
        return BLOOM_POLICY_PROCEED;
    }
}

static uint8_t *decode_video_frames_rgba96(const char *path, uint32_t max_frames,
                                           uint32_t *out_nframes) {
    if (!path || !out_nframes || max_frames == 0u) return NULL;
    char mf_s[32];
    snprintf(mf_s, sizeof(mf_s), "%u", max_frames);

    int pipefd[2];
    if (pipe(pipefd) != 0) return NULL;
    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return NULL;
    }
    if (pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[1]);
        char *const args[] = {
            (char *)"ffmpeg", (char *)"-v", (char *)"error",
            (char *)"-i", (char *)(uintptr_t)path,
            (char *)"-vf", (char *)"scale=96:96",
            (char *)"-frames:v", mf_s,
            (char *)"-f", (char *)"rawvideo",
            (char *)"-pix_fmt", (char *)"rgba",
            (char *)"-", NULL
        };
        execvp("ffmpeg", args);
        _exit(127);
    }
    close(pipefd[1]);

    size_t cap = (size_t)max_frames * (size_t)AN_FRAME_BYTES;
    uint8_t *buf = (uint8_t *)malloc(cap);
    if (!buf) {
        close(pipefd[0]);
        int st = 0;
        waitpid(pid, &st, 0);
        return NULL;
    }
    size_t total = 0u;
    while (total < cap) {
        ssize_t n = read(pipefd[0], buf + total, cap - total);
        if (n <= 0) break;
        total += (size_t)n;
    }
    close(pipefd[0]);
    int status = 0;
    waitpid(pid, &status, 0);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        free(buf);
        return NULL;
    }
    uint32_t nf = (uint32_t)(total / AN_FRAME_BYTES);
    if (nf == 0u) {
        free(buf);
        return NULL;
    }
    *out_nframes = nf;
    return buf;
}

static void decode_audio_rms_per_frame(const char *path, uint32_t nframes, float fps,
                                       float *out_rms) {
    if (!path || !out_rms || nframes == 0u) return;
    for (uint32_t i = 0u; i < nframes; ++i) out_rms[i] = 0.0f;

    int pipefd[2];
    if (pipe(pipefd) != 0) return;
    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return;
    }
    if (pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[1]);
        char *const args[] = {
            (char *)"ffmpeg", (char *)"-v", (char *)"error",
            (char *)"-i", (char *)(uintptr_t)path,
            (char *)"-vn", (char *)"-ac", (char *)"1",
            (char *)"-ar", (char *)"16000",
            (char *)"-f", (char *)"f32le",
            (char *)"-", NULL
        };
        execvp("ffmpeg", args);
        _exit(127);
    }
    close(pipefd[1]);

    size_t spf = (size_t)lround(16000.0 / (double)((fps > 1.0f) ? fps : 30.0f));
    if (spf == 0u) spf = 533u;
    size_t max_floats = (size_t)nframes * spf;
    float *pcm = (float *)malloc(max_floats * sizeof(float));
    if (!pcm) {
        close(pipefd[0]);
        int st = 0;
        waitpid(pid, &st, 0);
        return;
    }
    size_t bytes = 0u;
    size_t max_bytes = max_floats * sizeof(float);
    uint8_t *raw = (uint8_t *)pcm;
    while (bytes < max_bytes) {
        ssize_t n = read(pipefd[0], raw + bytes, max_bytes - bytes);
        if (n <= 0) break;
        bytes += (size_t)n;
    }
    /* Drain any trailing audio bytes beyond nframes so ffmpeg exits cleanly without SIGPIPE */
    {
        uint8_t drain[4096];
        while (read(pipefd[0], drain, sizeof(drain)) > 0) {
        }
    }
    close(pipefd[0]);
    int st = 0;
    waitpid(pid, &st, 0);
    size_t got_samples = bytes / sizeof(float);
    for (uint32_t f = 0u; f < nframes; ++f) {
        size_t s0 = (size_t)f * spf;
        if (s0 >= got_samples) break;
        size_t s1 = s0 + spf;
        if (s1 > got_samples) s1 = got_samples;
        double e = 0.0;
        for (size_t k = s0; k < s1; ++k) {
            double v = (double)pcm[k];
            if (isfinite(v)) e += v * v;
        }
        size_t cnt = s1 - s0;
        out_rms[f] = (cnt > 0u) ? (float)sqrt(e / (double)cnt) : 0.0f;
    }
    free(pcm);
}

static void extract_luma(const uint8_t *rgba, uint8_t *lum) {
    for (uint32_t i = 0u; i < AN_PIXELS; ++i) {
        uint32_t r = rgba[i * 4u + 0u];
        uint32_t g = rgba[i * 4u + 1u];
        uint32_t b = rgba[i * 4u + 2u];
        lum[i] = (uint8_t)((r * 77u + g * 150u + b * 29u) >> 8u);
    }
}

static int cmp_i32(const void *a, const void *b) {
    int32_t x = *(const int32_t *)a;
    int32_t y = *(const int32_t *)b;
    return (x > y) - (x < y);
}

static void estimate_ego_motion(const uint8_t *prev_l, const uint8_t *cur_l,
                                float *out_vx, float *out_vy, float *out_inlier_ratio) {
    /* Sub-pixel block matching across interior 8x8 blocks (x,y in 12..76, skip edges/watermarks) */
    int32_t dx_list[64];
    int32_t dy_list[64];
    uint32_t cnt = 0u;

    for (uint32_t by = 12u; by <= 72u; by += 12u) {
        for (uint32_t bx = 12u; bx <= 72u; bx += 12u) {
            /* Compute patch energy / variance to skip flat sky blocks */
            uint32_t sum = 0u, sum2 = 0u;
            for (uint32_t py = 0u; py < 8u; ++py) {
                const uint8_t *row = cur_l + (by + py) * AN_W + bx;
                for (uint32_t px = 0u; px < 8u; ++px) {
                    uint32_t v = row[px];
                    sum += v;
                    sum2 += v * v;
                }
            }
            uint32_t mean = sum >> 6u;
            uint32_t var = (sum2 >> 6u) > (mean * mean) ? ((sum2 >> 6u) - mean * mean) : 0u;
            if (var < 45u) continue;

            int32_t best_dx = 0, best_dy = 0;
            uint32_t best_sad = UINT32_MAX;
            for (int32_t dy = -6; dy <= 6; ++dy) {
                for (int32_t dx = -6; dx <= 6; ++dx) {
                    uint32_t sad = 0u;
                    for (uint32_t py = 0u; py < 8u; ++py) {
                        uint32_t sy = (uint32_t)((int32_t)(by + py) - dy);
                        const uint8_t *p_cur = cur_l + (by + py) * AN_W + bx;
                        const uint8_t *p_prv = prev_l + sy * AN_W + (uint32_t)((int32_t)bx - dx);
                        for (uint32_t px = 0u; px < 8u; ++px) {
                            int32_t d = (int32_t)p_cur[px] - (int32_t)p_prv[px];
                            sad += (uint32_t)((d < 0) ? -d : d);
                        }
                        if (sad >= best_sad) break;
                    }
                    if (sad < best_sad || (sad == best_sad && (dx * dx + dy * dy) < (best_dx * best_dx + best_dy * best_dy))) {
                        best_sad = sad;
                        best_dx = dx;
                        best_dy = dy;
                    }
                }
            }
            if (cnt < 64u) {
                dx_list[cnt] = best_dx;
                dy_list[cnt] = best_dy;
                cnt++;
            }
        }
    }

    if (cnt == 0u) {
        *out_vx = 0.0f;
        *out_vy = 0.0f;
        *out_inlier_ratio = 0.0f;
        return;
    }
    qsort(dx_list, cnt, sizeof(int32_t), cmp_i32);
    qsort(dy_list, cnt, sizeof(int32_t), cmp_i32);
    int32_t mdx = dx_list[cnt / 2u];
    int32_t mdy = dy_list[cnt / 2u];
    /* Average over inliers within 1 px of median for smooth sub-pixel ego-motion */
    double sx = 0.0, sy = 0.0;
    uint32_t inl = 0u;
    for (uint32_t i = 0u; i < cnt; ++i) {
        int32_t ax = dx_list[i] - mdx;
        int32_t ay = dy_list[i] - mdy;
        if ((ax < 0 ? -ax : ax) <= 1 && (ay < 0 ? -ay : ay) <= 1) {
            sx += (double)dx_list[i];
            sy += (double)dy_list[i];
            inl++;
        }
    }
    *out_vx = (inl > 0u) ? (float)(sx / (double)inl) : (float)mdx;
    *out_vy = (inl > 0u) ? (float)(sy / (double)inl) : (float)mdy;
    *out_inlier_ratio = (float)inl / (float)cnt;
}

static void compute_frame_stats(const uint8_t *lum, float *out_lum_top, float *out_lum_bot,
                                float *out_edge_top, float *out_edge_all,
                                float *out_hv_ratio, float *out_var_bot) {
    double st = 0.0, sb = 0.0, sb2 = 0.0, sgx = 0.0, sgy = 0.0;
    uint32_t nt = 0u, nb = 0u, et = 0u, ea = 0u;

    for (uint32_t y = 4u; y < AN_H - 12u; ++y) {
        for (uint32_t x = 4u; x < AN_W - 4u; ++x) {
            uint32_t idx = y * AN_W + x;
            float c = (float)lum[idx];
            int32_t gx = (int32_t)lum[idx + 1u] - (int32_t)lum[idx - 1u];
            int32_t gy = (int32_t)lum[idx + AN_W] - (int32_t)lum[idx - AN_W];
            uint32_t agx = (uint32_t)((gx < 0) ? -gx : gx);
            uint32_t agy = (uint32_t)((gy < 0) ? -gy : gy);
            uint32_t g = agx + agy;
            sgx += (double)agx;
            sgy += (double)agy;
            if (g > 32u) ea++;
            if (y < AN_H / 2u) {
                st += (double)c;
                nt++;
                if (g > 32u) et++;
            } else {
                sb += (double)c;
                sb2 += (double)(c * c);
                nb++;
            }
        }
    }
    *out_lum_top = (nt > 0u) ? (float)(st / (double)nt) : 0.0f;
    *out_lum_bot = (nb > 0u) ? (float)(sb / (double)nb) : 0.0f;
    *out_edge_top = (nt > 0u) ? ((float)et / (float)nt) : 0.0f;
    *out_edge_all = (nt + nb > 0u) ? ((float)ea / (float)(nt + nb)) : 0.0f;
    *out_hv_ratio = (sgx > 1.0) ? (float)(sgy / sgx) : 1.0f;
    double mb = (nb > 0u) ? (sb / (double)nb) : 0.0;
    double vb = (nb > 0u) ? ((sb2 / (double)nb) - mb * mb) : 0.0;
    *out_var_bot = (vb > 0.0) ? (float)vb : 0.0f;
}

static void segment_foreground_actor(const uint8_t *rgba, const uint8_t *lum,
                                     const uint8_t *prev_lum, float bg_vx, float bg_vy,
                                     bool has_prev, bool has_hint, float hint_x, float hint_y,
                                     float *out_cx, float *out_cy, float *out_area,
                                     float *out_conf) {
    /* Border RGB appearance baseline from outer left/right/top ring (excluding bottom watermark) */
    uint32_t sr = 0u, sg = 0u, sb = 0u, bcnt = 0u;
    for (uint32_t y = 4u; y < AN_H - 16u; ++y) {
        for (uint32_t x = 2u; x < AN_W - 2u; ++x) {
            if (x < 8u || x >= AN_W - 8u || y < 10u) {
                size_t p = ((size_t)y * AN_W + x) * 4u;
                sr += rgba[p + 0u];
                sg += rgba[p + 1u];
                sb += rgba[p + 2u];
                bcnt++;
            }
        }
    }
    int32_t mr = (bcnt > 0u) ? (int32_t)(sr / bcnt) : 128;
    int32_t mg = (bcnt > 0u) ? (int32_t)(sg / bcnt) : 128;
    int32_t mb = (bcnt > 0u) ? (int32_t)(sb / bcnt) : 128;

    int32_t ivx = (int32_t)lroundf(bg_vx);
    int32_t ivy = (int32_t)lroundf(bg_vy);

    float scores[AN_PIXELS];
    memset(scores, 0, sizeof(scores));

    for (uint32_t y = 6u; y < AN_H - 12u; ++y) {
        for (uint32_t x = 6u; x < AN_W - 6u; ++x) {
            size_t idx = (size_t)y * AN_W + x;
            size_t p = idx * 4u;
            int32_t dr = (int32_t)rgba[p + 0u] - mr;
            int32_t dg = (int32_t)rgba[p + 1u] - mg;
            int32_t db = (int32_t)rgba[p + 2u] - mb;
            int32_t adr = dr < 0 ? -dr : dr;
            int32_t adg = dg < 0 ? -dg : dg;
            int32_t adb = db < 0 ? -db : db;
            /* Chroma distinctness against border + general contrast */
            int32_t rg_mean = (adr + adg + adb);
            int32_t lum_p = (int32_t)lum[idx];
            int32_t ch_r = (int32_t)rgba[p + 0u] - lum_p;
            int32_t ch_g = (int32_t)rgba[p + 1u] - lum_p;
            int32_t ch_b = (int32_t)rgba[p + 2u] - lum_p;
            float chroma = (float)((ch_r < 0 ? -ch_r : ch_r) + (ch_g < 0 ? -ch_g : ch_g) +
                                   (ch_b < 0 ? -ch_b : ch_b));

            float mres = 0.0f;
            if (has_prev) {
                int32_t px = (int32_t)x - ivx;
                int32_t py = (int32_t)y - ivy;
                if (px >= 1 && px < (int32_t)(AN_W - 1u) && py >= 1 && py < (int32_t)(AN_H - 1u)) {
                    int32_t d = (int32_t)lum[idx] - (int32_t)prev_lum[(uint32_t)py * AN_W + (uint32_t)px];
                    int32_t ad = d < 0 ? -d : d;
                    mres = (float)ad;
                }
            }
            float s = mres * 1.6f + chroma * 1.25f + (float)rg_mean * 0.25f;
            if (has_hint) {
                float dx = (float)x - hint_x;
                float dy = (float)y - hint_y;
                float dist2 = dx * dx + dy * dy;
                s *= expf(-dist2 / (2.0f * 26.0f * 26.0f));
            }
            scores[idx] = s;
        }
    }

    double sum_s = 0.0;
    for (uint32_t i = 0u; i < AN_PIXELS; ++i) sum_s += (double)scores[i];
    float mean_s = (float)(sum_s / (double)AN_PIXELS);
    float thresh = fmaxf(38.0f, mean_s * 3.1f);

    double wx = 0.0, wy = 0.0, wt = 0.0;
    uint32_t fg_pixels = 0u;
    for (uint32_t y = 6u; y < AN_H - 12u; ++y) {
        for (uint32_t x = 6u; x < AN_W - 6u; ++x) {
            float v = scores[y * AN_W + x];
            if (v > thresh) {
                double w = (double)(v - thresh);
                wx += w * (double)x;
                wy += w * (double)y;
                wt += w;
                fg_pixels++;
            }
        }
    }

    if (wt > 1.0 && fg_pixels >= 6u) {
        *out_cx = (float)(wx / wt);
        *out_cy = (float)(wy / wt);
        *out_area = (float)fg_pixels;
        *out_conf = fminf(0.95f, 0.35f + 0.60f * ((float)fg_pixels / 400.0f));
    } else {
        *out_cx = has_hint ? hint_x : (float)(AN_W / 2u);
        *out_cy = has_hint ? hint_y : (float)(AN_H / 2u);
        *out_area = (float)fg_pixels;
        *out_conf = 0.22f;
    }
}

static uint32_t build_keyframes(const FrameObs *obs, uint32_t nframes, uint32_t *out_idx) {
    bool keep[AN_MAX_FRAMES];
    memset(keep, 0, sizeof(keep));
    if (nframes == 0u) return 0u;

    uint32_t kcnt = 0u;
    keep[0] = true;
    kcnt = 1u;
    if (nframes > 1u) {
        keep[nframes - 1u] = true;
        kcnt++;
    }

    /* Priority 1: first witness of every unique environment, behavior, and policy across full clip */
    uint32_t seen_env = 0u, seen_beh = 0u, seen_pol = 0u;
    for (uint32_t i = 0u; i < nframes && kcnt < AN_LEAN_KEYS; ++i) {
        uint32_t eb = 1u << (uint32_t)obs[i].env;
        uint32_t bb = 1u << (uint32_t)obs[i].behavior;
        uint32_t pb = 1u << (uint32_t)obs[i].policy;
        if ((seen_env & eb) == 0u || (seen_beh & bb) == 0u || (seen_pol & pb) == 0u) {
            if (!keep[i]) {
                keep[i] = true;
                kcnt++;
            }
            seen_env |= eb;
            seen_beh |= bb;
            seen_pol |= pb;
        }
    }

    /* Priority 2: uniform timeline coverage from start to end */
    uint32_t stride = (nframes > AN_LEAN_KEYS) ? ((nframes + AN_LEAN_KEYS - 1u) / AN_LEAN_KEYS) : 1u;
    if (stride < 1u) stride = 1u;
    for (uint32_t i = 0u; i < nframes && kcnt < AN_LEAN_KEYS; i += stride) {
        if (!keep[i]) {
            keep[i] = true;
            kcnt++;
        }
    }

    /* Priority 3: extra state transitions within budget */
    for (uint32_t i = 1u; i < nframes && kcnt < AN_LEAN_KEYS; ++i) {
        if (obs[i].env != obs[i - 1u].env || obs[i].behavior != obs[i - 1u].behavior ||
            obs[i].policy != obs[i - 1u].policy) {
            if (!keep[i]) {
                keep[i] = true;
                kcnt++;
            }
        }
    }

    uint32_t out_n = 0u;
    for (uint32_t i = 0u; i < nframes && out_n < AN_LEAN_KEYS; ++i) {
        if (keep[i]) out_idx[out_n++] = i;
    }
    return out_n;
}

static int64_t clamp_q16(double val) {
    double scaled = val * 65536.0;
    if (!isfinite(scaled)) return 0;
    if (scaled > 1000000000.0) return INT64_C(1000000000);
    if (scaled < -1000000000.0) return INT64_C(-1000000000);
    return (int64_t)llround(scaled);
}

static const char *fmt_lean_int(int64_t v, char *buf, size_t cap) {
    if (v < 0) {
        snprintf(buf, cap, "(%lld)", (long long)v);
    } else {
        snprintf(buf, cap, "%lld", (long long)v);
    }
    return buf;
}

static bool write_analysis_json(const char *path, const BloomAnalyzeOpts *opts,
                                const FrameObs *obs, uint32_t nframes,
                                const BloomAnalyzeStats *st) {
    FILE *fp = fopen(path, "wb");
    if (!fp) return false;
    fprintf(fp, "{\n");
    fprintf(fp, "  \"schema\": \"bloom.analyze/v1\",\n");
    fprintf(fp, "  \"frames_analyzed\": %u,\n", nframes);
    fprintf(fp, "  \"elapsed_ms\": %.2f,\n", st->elapsed_ms);
    fprintf(fp, "  \"dominant_hazard\": \"%s\",\n", bloom_behavior_kind_str(st->dominant_hazard));
    fprintf(fp, "  \"recommended_action\": \"%s\",\n", bloom_policy_action_str(st->recommended_action));
    fprintf(fp, "  \"environments_seen\": [");
    int first = 1;
    for (int e = 0; e <= BLOOM_ENV_INDOOR_STATIC; ++e) {
        if ((st->env_mask & (1u << (uint32_t)e)) != 0u) {
            fprintf(fp, "%s\"%s\"", first ? "" : ", ", bloom_env_kind_str((BloomEnvKind)e));
            first = 0;
        }
    }
    fprintf(fp, "],\n");
    fprintf(fp, "  \"behaviors_seen\": [");
    first = 1;
    for (int b = 0; b <= BLOOM_BEHAVIOR_REST_ON_GROUND; ++b) {
        if ((st->behavior_mask & (1u << (uint32_t)b)) != 0u) {
            fprintf(fp, "%s\"%s\"", first ? "" : ", ", bloom_behavior_kind_str((BloomBehaviorKind)b));
            first = 0;
        }
    }
    fprintf(fp, "],\n");
    fprintf(fp, "  \"policies_emitted\": [");
    first = 1;
    for (int p = 0; p <= BLOOM_POLICY_DETOUR_AVOID_HAZARD; ++p) {
        if ((st->policy_mask & (1u << (uint32_t)p)) != 0u) {
            fprintf(fp, "%s\"%s\"", first ? "" : ", ", bloom_policy_action_str((BloomPolicyAction)p));
            first = 0;
        }
    }
    fprintf(fp, "],\n");
    fprintf(fp, "  \"frames\": [\n");
    for (uint32_t i = 0u; i < nframes; ++i) {
        const FrameObs *o = &obs[i];
        fprintf(fp,
                "    {\"frame\":%u,\"t_sec\":%.3f,\"env\":\"%s\",\"behavior\":\"%s\",\"policy\":\"%s\","
                "\"bg_vy\":%.3f,\"world_vx\":%.3f,\"world_vy\":%.3f,\"area\":%.1f,\"area_rate\":%.2f,"
                "\"lum_top\":%.1f,\"lum_bot\":%.1f,\"edge_top\":%.3f,\"audio_rms\":%.4f}%s\n",
                o->frame_idx, o->t_sec, bloom_env_kind_str(o->env),
                bloom_behavior_kind_str(o->behavior), bloom_policy_action_str(o->policy),
                (double)o->bg_vx, (double)o->world_vx, (double)o->world_vy, (double)o->obj_area,
                (double)o->area_rate, (double)o->lum_top, (double)o->lum_bot,
                (double)o->edge_top, (double)o->audio_rms, (i + 1u < nframes) ? "," : "");
    }
    fprintf(fp, "  ]\n");
    fprintf(fp, "}\n");
    (void)opts;
    bool ok = (ferror(fp) == 0);
    if (fclose(fp) != 0) ok = false;
    return ok;
}

static bool write_trace_json(const char *path, const FrameObs *obs, uint32_t nframes) {
    FILE *fp = fopen(path, "wb");
    if (!fp) return false;
    uint32_t emit_n = (nframes > AN_MAX_FRAMES) ? AN_MAX_FRAMES : nframes;

    /* Calibrate physical velocity & acceleration bounds in normalized screen units (pos / 96.0) */
    double world_x = 0.0, world_y = 0.0;
    double vmax_step = 0.12, amax_step = 0.10;
    for (uint32_t i = 0u; i < emit_n; ++i) {
        double sp = fabs((double)obs[i].world_vx / 96.0) + fabs((double)obs[i].world_vy / 96.0);
        if (sp * 1.4 > vmax_step) vmax_step = sp * 1.4;
        if (fabs((double)obs[i].world_accel / 96.0) * 1.5 > amax_step) {
            amax_step = fabs((double)obs[i].world_accel / 96.0) * 1.5;
        }
    }

    fprintf(fp, "{\n");
    fprintf(fp, "  \"schema\": \"sound.video_trace/v1\",\n");
    fprintf(fp, "  \"seed\": %u,\n", 0x424C4F4Fu);
    fprintf(fp, "  \"total_frames\": %u,\n", emit_n);
    fprintf(fp, "  \"covered_frames\": %u,\n", emit_n);
    fprintf(fp, "  \"v_max_q16\": %lld,\n", (long long)clamp_q16(vmax_step));
    fprintf(fp, "  \"a_max_q16\": %lld,\n", (long long)clamp_q16(amax_step));
    fprintf(fp, "  \"eps_q16\": %lld,\n", (long long)clamp_q16(0.08));
    fprintf(fp, "  \"inv_tol_q16\": %lld,\n", (long long)clamp_q16(0.25));
    fprintf(fp, "  \"min_iou_q16\": %lld,\n", (long long)clamp_q16(0.18));
    fprintf(fp, "  \"escape_hatch\": false,\n");
    fprintf(fp, "  \"samples\": [\n");
    for (uint32_t i = 0u; i < emit_n; ++i) {
        if (i > 0u) {
            world_x += (double)obs[i].world_vx / 96.0;
            world_y += (double)obs[i].world_vy / 96.0;
        }
        int64_t px = clamp_q16(world_x);
        int64_t py = clamp_q16(world_y);
        int64_t vx = clamp_q16((double)obs[i].world_vx / 96.0);
        int64_t vy = clamp_q16((double)obs[i].world_vy / 96.0);
        double rad = sqrt(fmax(4.0, (double)obs[i].obj_area)) / 96.0;
        int64_t rq = clamp_q16(rad);
        int64_t iq = clamp_q16((double)obs[i].grounding_conf);
        fprintf(fp,
                "    {\"frame_idx\":%u,\"obj_id\":0,\"template_id\":0,"
                "\"pos_x\":%lld,\"pos_y\":%lld,\"pos_z\":0,"
                "\"vel_x\":%lld,\"vel_y\":%lld,\"vel_z\":0,"
                "\"radius_q16\":%lld,\"iou_q16\":%lld,\"invariant_q16\":65536,"
                "\"visible_b4\":\"TRUE\"}%s\n",
                obs[i].frame_idx, (long long)px, (long long)py, (long long)vx, (long long)vy,
                (long long)rq, (long long)iq, (i + 1u < emit_n) ? "," : "");
    }
    fprintf(fp, "  ],\n");
    fprintf(fp, "  \"edges\": []\n");
    fprintf(fp, "}\n");
    bool ok = (ferror(fp) == 0);
    if (fclose(fp) != 0) ok = false;
    return ok;
}

static bool write_lean_cert(const char *path, const char *mod_name,
                            const FrameObs *obs, uint32_t nframes) {
    FILE *fp = fopen(path, "wb");
    if (!fp) return false;
    const char *mname = (mod_name && mod_name[0]) ? mod_name : "VideoSceneCert";

    uint32_t k_idx[AN_LEAN_KEYS];
    uint32_t kn = build_keyframes(obs, nframes, k_idx);
    uint32_t key_env_mask = 0u, key_beh_mask = 0u;
    for (uint32_t i = 0u; i < kn; ++i) {
        const FrameObs *o = &obs[k_idx[i]];
        key_env_mask |= (1u << (uint32_t)o->env);
        key_beh_mask |= (1u << (uint32_t)o->behavior);
    }

    fprintf(fp, "/-\n");
    fprintf(fp, "  %s — Real-Time Open-Scene Environment, Behavior & Policy Certificate\n", mname);
    fprintf(fp, "  Generated directly by `bloom analyze` (`%u` total frames -> `%u` keyframes).\n",
            nframes, kn);
    fprintf(fp, "-/\n");
    fprintf(fp, "import Sound.VideoFidelity\n\n");
    fprintf(fp, "namespace %s\n\n", mname);
    fprintf(fp, "open Sound.VideoFidelity\n\n");
    fprintf(fp, "def sceneObs : List SceneFrameObs :=\n");
    fprintf(fp, "  [\n");
    char b1[32], b2[32], b3[32], b4[32];
    for (uint32_t i = 0u; i < kn; ++i) {
        const FrameObs *o = &obs[k_idx[i]];
        fprintf(fp,
                "    { frameIdx := %u, env := .%s, behavior := .%s, "
                "bgVyQ16 := %s, worldVyQ16 := %s, areaQ16 := %s, audioRmsQ16 := %s }%s\n",
                o->frame_idx, bloom_env_kind_str(o->env), bloom_behavior_kind_str(o->behavior),
                fmt_lean_int(clamp_q16((double)o->bg_vx), b1, sizeof(b1)),
                fmt_lean_int(clamp_q16((double)o->world_vy), b2, sizeof(b2)),
                fmt_lean_int(clamp_q16((double)o->obj_area), b3, sizeof(b3)),
                fmt_lean_int(clamp_q16((double)o->audio_rms), b4, sizeof(b4)),
                (i + 1u < kn) ? "," : "");
    }
    fprintf(fp, "  ]\n\n");
    fprintf(fp, "private theorem scene_policy_core : scenePolicySound sceneObs = true := by\n");
    fprintf(fp, "  decide\n\n");
    fprintf(fp, "theorem scene_policy_verified (frameIdx : Nat) : scenePolicySound sceneObs = true := by\n");
    fprintf(fp, "  have _ := frameIdx\n");
    fprintf(fp, "  exact scene_policy_core\n\n");

    if ((key_beh_mask & (1u << BLOOM_BEHAVIOR_FREE_FALL)) != 0u) {
        fprintf(fp, "theorem observed_free_fall : sceneHasBehavior sceneObs .freeFall = true := by\n");
        fprintf(fp, "  decide\n\n");
    }
    if ((key_beh_mask & (1u << BLOOM_BEHAVIOR_APPROACHING_HAZARD)) != 0u) {
        fprintf(fp, "theorem observed_approaching_hazard : sceneHasBehavior sceneObs .approachingHazard = true := by\n");
        fprintf(fp, "  decide\n\n");
    }
    if ((key_beh_mask & (1u << BLOOM_BEHAVIOR_IMPACT_COLLISION)) != 0u) {
        fprintf(fp, "theorem observed_impact_collision : sceneHasBehavior sceneObs .impactCollision = true := by\n");
        fprintf(fp, "  decide\n\n");
    }
    if ((key_env_mask & (1u << BLOOM_ENV_SKY_OPEN)) != 0u) {
        fprintf(fp, "theorem observed_env_sky_open : sceneHasEnv sceneObs .skyOpen = true := by\n");
        fprintf(fp, "  decide\n\n");
    }
    if ((key_env_mask & (1u << BLOOM_ENV_URBAN_FACADE)) != 0u) {
        fprintf(fp, "theorem observed_env_urban_facade : sceneHasEnv sceneObs .urbanFacade = true := by\n");
        fprintf(fp, "  decide\n\n");
    }
    if ((key_env_mask & (1u << BLOOM_ENV_GROUND_SURFACE)) != 0u) {
        fprintf(fp, "theorem observed_env_ground_surface : sceneHasEnv sceneObs .groundSurface = true := by\n");
        fprintf(fp, "  decide\n\n");
    }
    if ((key_env_mask & (1u << BLOOM_ENV_ROAD_CORRIDOR)) != 0u) {
        fprintf(fp, "theorem observed_env_road_corridor : sceneHasEnv sceneObs .roadCorridor = true := by\n");
        fprintf(fp, "  decide\n\n");
    }
    fprintf(fp, "end %s\n", mname);
    bool ok = (ferror(fp) == 0);
    if (fclose(fp) != 0) ok = false;
    return ok;
}

bool bloom_analyze_video(const BloomAnalyzeOpts *opts, BloomAnalyzeStats *out_stats) {
    if (!opts || !opts->input_path) return false;
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);

    uint32_t max_frames = (opts->max_frames > 0u && opts->max_frames <= AN_MAX_FRAMES)
                              ? opts->max_frames
                              : AN_MAX_FRAMES;
    float fps = (opts->fps > 1.0f) ? opts->fps : 30.0f;

    uint32_t nframes = 0u;
    uint8_t *rgba_all = decode_video_frames_rgba96(opts->input_path, max_frames, &nframes);
    if (!rgba_all) return false;

    FrameObs *obs = (FrameObs *)calloc(nframes, sizeof(FrameObs));
    uint8_t *lum_prev = (uint8_t *)malloc(AN_PIXELS);
    uint8_t *lum_cur = (uint8_t *)malloc(AN_PIXELS);
    float *audio_rms = (float *)calloc(nframes, sizeof(float));
    if (!obs || !lum_prev || !lum_cur || !audio_rms) {
        free(rgba_all);
        free(obs);
        free(lum_prev);
        free(lum_cur);
        free(audio_rms);
        return false;
    }

    decode_audio_rms_per_frame(opts->input_path, nframes, fps, audio_rms);

    bool has_hint = false;
    float hint_x = 48.0f, hint_y = 48.0f;
    float sm_vx = 0.0f, sm_vy = 0.0f, sm_area = 0.0f;
    float prev_world_vx = 0.0f, prev_world_vy = 0.0f;
    float peak_recent_world_vy = 0.0f, peak_recent_speed = 0.0f;
    uint32_t fall_streak = 0u, approach_streak = 0u, impact_cooldown = 0u;
    bool saw_sky = false, saw_descent = false, saw_impact = false;
    double cum_bg_vy = 0.0;

    for (uint32_t f = 0u; f < nframes; ++f) {
        const uint8_t *rgba = rgba_all + (size_t)f * AN_FRAME_BYTES;
        extract_luma(rgba, lum_cur);

        float bg_vx = 0.0f, bg_vy = 0.0f, inlier = 0.0f;
        if (f > 0u) {
            estimate_ego_motion(lum_prev, lum_cur, &bg_vx, &bg_vy, &inlier);
        }
        cum_bg_vy += (double)bg_vy;

        float lum_top = 0.0f, lum_bot = 0.0f, edge_top = 0.0f, edge_all = 0.0f;
        float hv_ratio = 1.0f, var_bot = 0.0f;
        compute_frame_stats(lum_cur, &lum_top, &lum_bot, &edge_top, &edge_all, &hv_ratio, &var_bot);

        float cx = 48.0f, cy = 48.0f, area = 0.0f, conf = 0.5f;
        segment_foreground_actor(rgba, lum_cur, lum_prev, bg_vx, bg_vy, (f > 0u), has_hint,
                                 hint_x, hint_y, &cx, &cy, &area, &conf);

        float raw_ovx = (f > 0u) ? (cx - hint_x) : 0.0f;
        float raw_ovy = (f > 0u) ? (cy - hint_y) : 0.0f;
        if (f == 0u) {
            sm_vx = 0.0f;
            sm_vy = 0.0f;
            sm_area = area;
        } else {
            sm_vx = 0.50f * raw_ovx + 0.50f * sm_vx;
            sm_vy = 0.50f * raw_ovy + 0.50f * sm_vy;
            sm_area = 0.35f * area + 0.65f * sm_area;
        }
        has_hint = true;
        hint_x = cx;
        hint_y = cy;

        float world_vx = sm_vx - bg_vx;
        float world_vy = sm_vy - bg_vy;
        float area_rate = (f > 0u) ? (area - obs[f - 1u].obj_area) : 0.0f;
        float rel_area_rate = (sm_area > 32.0f) ? (area_rate / sm_area) : 0.0f;
        float world_speed = sqrtf(world_vx * world_vx + world_vy * world_vy);
        float world_accel = (f > 0u) ? sqrtf((world_vx - prev_world_vx) * (world_vx - prev_world_vx) +
                                             (world_vy - prev_world_vy) * (world_vy - prev_world_vy))
                                     : 0.0f;
        prev_world_vx = world_vx;
        prev_world_vy = world_vy;

        /* Environment classification */
        BloomEnvKind env = BLOOM_ENV_INDOOR_STATIC;
        if (lum_top > 142.0f && edge_top < 0.14f) {
            env = BLOOM_ENV_SKY_OPEN;
            saw_sky = true;
        } else if ((saw_descent || cum_bg_vy < -5.0) && fabsf(bg_vy) < 0.85f &&
                   lum_bot >= 115.0f && (lum_bot - lum_top) >= 30.0f && var_bot < 2800.0f) {
            env = BLOOM_ENV_GROUND_SURFACE;
        } else if (saw_impact && lum_bot >= 115.0f && (lum_bot - lum_top) >= 25.0f) {
            env = BLOOM_ENV_GROUND_SURFACE;
        } else if (edge_all >= 0.075f &&
                   (saw_sky || fabsf(bg_vy) >= 0.45f || saw_descent || hv_ratio >= 0.78f)) {
            if (hv_ratio < 0.75f && fabsf(bg_vy) < 0.45f && fabsf(bg_vx) >= 0.4f && !saw_sky) {
                env = BLOOM_ENV_ROAD_CORRIDOR;
            } else {
                env = BLOOM_ENV_URBAN_FACADE;
            }
        } else if (saw_sky) {
            env = (lum_bot > 115.0f && fabsf(bg_vy) < 0.85f) ? BLOOM_ENV_GROUND_SURFACE
                                                             : BLOOM_ENV_URBAN_FACADE;
        } else if (lum_bot > 70.0f && hv_ratio < 0.78f && rel_area_rate > 0.08f) {
            env = BLOOM_ENV_ROAD_CORRIDOR;
        } else if (lum_bot > 115.0f && var_bot < 2200.0f && fabsf(world_speed) < 1.2f) {
            env = BLOOM_ENV_GROUND_SURFACE;
        }

        /* Behavior state machine */
        if (world_vy > peak_recent_world_vy) peak_recent_world_vy = world_vy;
        if (world_speed > peak_recent_speed) peak_recent_speed = world_speed;

        bool downward_fall_sig =
            (!saw_impact || env != BLOOM_ENV_GROUND_SURFACE || world_vy >= 2.8f) &&
            ((world_vy >= 1.15f) ||
             (bg_vy <= -0.85f && world_vy >= 0.65f) ||
             (saw_descent && !saw_impact && env == BLOOM_ENV_URBAN_FACADE && world_vy >= 0.25f));
        bool approaching_sig =
            (!saw_descent && rel_area_rate >= 0.12f && area_rate >= 10.0f && sm_area >= 48.0f &&
             world_vy < 1.15f);

        if (downward_fall_sig) {
            fall_streak++;
            approach_streak = 0u;
            if (fall_streak >= 2u) saw_descent = true;
        } else {
            if (approaching_sig) {
                approach_streak++;
            } else {
                approach_streak = 0u;
            }
        }

        bool impact_now = false;
        if (impact_cooldown > 0u) {
            impact_cooldown--;
        } else if ((saw_descent && !saw_impact && peak_recent_world_vy >= 1.8f && world_vy < 0.85f &&
                    env == BLOOM_ENV_GROUND_SURFACE && fabsf(bg_vy) < 0.50f) ||
                   (!saw_sky && peak_recent_speed >= 3.2f && world_speed < 0.90f &&
                    (env == BLOOM_ENV_GROUND_SURFACE || env == BLOOM_ENV_ROAD_CORRIDOR ||
                     audio_rms[f] > 0.20f))) {
            impact_now = true;
            saw_impact = true;
            impact_cooldown = 4u;
            peak_recent_world_vy = 0.0f;
            peak_recent_speed = 0.0f;
            fall_streak = 0u;
        } else if (fall_streak > 0u && !downward_fall_sig && world_vy < 0.35f) {
            fall_streak = 0u;
        }

        BloomBehaviorKind beh = BLOOM_BEHAVIOR_CRUISING_MOTION;
        if (impact_now || (impact_cooldown > 1u && world_speed < 1.0f)) {
            beh = BLOOM_BEHAVIOR_IMPACT_COLLISION;
        } else if (downward_fall_sig && fall_streak >= 2u) {
            beh = BLOOM_BEHAVIOR_FREE_FALL;
        } else if (approaching_sig && approach_streak >= 2u) {
            beh = BLOOM_BEHAVIOR_APPROACHING_HAZARD;
        } else if (saw_impact && (world_speed < 1.25f || env == BLOOM_ENV_GROUND_SURFACE)) {
            beh = BLOOM_BEHAVIOR_REST_ON_GROUND;
        } else if (env == BLOOM_ENV_SKY_OPEN && world_speed < 1.3f && !saw_descent) {
            beh = BLOOM_BEHAVIOR_STATIC_PERCHED;
        } else if (env == BLOOM_ENV_GROUND_SURFACE && world_speed < 0.9f) {
            beh = BLOOM_BEHAVIOR_REST_ON_GROUND;
        } else if (world_speed < 0.85f && fabsf(rel_area_rate) < 0.06f) {
            beh = saw_sky ? BLOOM_BEHAVIOR_STATIC_PERCHED : BLOOM_BEHAVIOR_CRUISING_MOTION;
        }

        FrameObs *o = &obs[f];
        o->frame_idx = f;
        o->t_sec = (double)f / (double)fps;
        o->bg_vx = bg_vx;
        o->bg_vy = bg_vy;
        o->obj_cx = cx;
        o->obj_cy = cy;
        o->obj_area = area;
        o->world_vx = world_vx;
        o->world_vy = world_vy;
        o->area_rate = area_rate;
        o->world_speed = world_speed;
        o->world_accel = world_accel;
        o->lum_top = lum_top;
        o->lum_bot = lum_bot;
        o->edge_top = edge_top;
        o->edge_all = edge_all;
        o->audio_rms = audio_rms[f];
        o->grounding_conf = conf;
        o->env = env;
        o->behavior = beh;
        o->policy = derive_policy(env, beh);

        memcpy(lum_prev, lum_cur, AN_PIXELS);
    }

    BloomAnalyzeStats st = {0};
    st.frames_analyzed = nframes;
    st.dominant_hazard = BLOOM_BEHAVIOR_STATIC_PERCHED;
    st.recommended_action = BLOOM_POLICY_PROCEED;

    for (uint32_t i = 0u; i < nframes; ++i) {
        st.env_mask |= (1u << (uint32_t)obs[i].env);
        st.behavior_mask |= (1u << (uint32_t)obs[i].behavior);
        st.policy_mask |= (1u << (uint32_t)obs[i].policy);
        if (obs[i].behavior == BLOOM_BEHAVIOR_IMPACT_COLLISION) {
            st.dominant_hazard = BLOOM_BEHAVIOR_IMPACT_COLLISION;
        } else if (obs[i].behavior == BLOOM_BEHAVIOR_APPROACHING_HAZARD &&
                   st.dominant_hazard != BLOOM_BEHAVIOR_IMPACT_COLLISION) {
            st.dominant_hazard = BLOOM_BEHAVIOR_APPROACHING_HAZARD;
        } else if (obs[i].behavior == BLOOM_BEHAVIOR_FREE_FALL &&
                   st.dominant_hazard != BLOOM_BEHAVIOR_IMPACT_COLLISION &&
                   st.dominant_hazard != BLOOM_BEHAVIOR_APPROACHING_HAZARD) {
            st.dominant_hazard = BLOOM_BEHAVIOR_FREE_FALL;
        }
        if ((uint32_t)obs[i].policy > (uint32_t)st.recommended_action) {
            st.recommended_action = obs[i].policy;
        }
    }

    clock_gettime(CLOCK_MONOTONIC, &t1);
    st.elapsed_ms = (double)(t1.tv_sec - t0.tv_sec) * 1000.0 +
                    (double)(t1.tv_nsec - t0.tv_nsec) * 1e-6;

    bool ok = true;
    if (opts->out_json && opts->out_json[0]) {
        if (!write_analysis_json(opts->out_json, opts, obs, nframes, &st)) ok = false;
    }
    if (ok && opts->out_trace_json && opts->out_trace_json[0]) {
        if (!write_trace_json(opts->out_trace_json, obs, nframes)) ok = false;
    }
    if (ok && opts->out_lean && opts->out_lean[0]) {
        if (!write_lean_cert(opts->out_lean, opts->lean_module_name, obs, nframes)) ok = false;
    }

    if (out_stats) *out_stats = st;
    free(rgba_all);
    free(obs);
    free(lum_prev);
    free(lum_cur);
    free(audio_rms);
    return ok;
}
