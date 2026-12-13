#include "bloom_audio.h"

#include <AudioToolbox/AudioToolbox.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BLOOM_AUDIO_SAMPLE_RATE 48000u
#define BLOOM_AUDIO_MAX_VOICES  32u
#define BLOOM_AUDIO_AQ_BUFS     3u
#define BLOOM_AUDIO_AQ_FRAMES   1024u
#define BLOOM_AUDIO_TWO_PI      6.283185307179586f

typedef struct {
    bool           active;
    BloomAudioKind kind;
    float          phase;
    float          phase_sub;
    float          freq0;
    float          freq1;
    float          gain_l;
    float          gain_r;
    uint32_t       age_samples;
    uint32_t       dur_samples;
    uint32_t       rng;
} BloomVoice;

struct BloomAudio {
    pthread_mutex_t mu;
    bool            headless;
    bool            stopping;
    uint32_t        rng_seed;
    BloomVoice      voices[BLOOM_AUDIO_MAX_VOICES];
    uint64_t        events_pushed;
    uint64_t        samples_rendered;
    float           last_peak_rms;
    AudioQueueRef       aq;
    AudioQueueBufferRef aq_bufs[BLOOM_AUDIO_AQ_BUFS];
};

static inline float clamp_f32(float x, float lo, float hi) {
    if (x < lo) return lo;
    if (x > hi) return hi;
    return x;
}

static void init_voice_from_event(BloomVoice *v, const BloomAudioEvent *ev, uint32_t *rng) {
    memset(v, 0, sizeof(*v));
    v->active = true;
    v->kind = ev->kind;
    float ps = (ev->pitch_scale > 0.1f && ev->pitch_scale < 8.0f) ? ev->pitch_scale : 1.0f;
    float gain = clamp_f32(ev->gain, 0.0f, 1.5f);
    float pan = clamp_f32(ev->pan, -1.0f, 1.0f);
    float ang = (pan * 0.5f + 0.5f) * 1.57079632679f;
    v->gain_l = gain * cosf(ang);
    v->gain_r = gain * sinf(ang);

    uint32_t x = (*rng ^ (ev->source_id * 2654435761u)) | 1u;
    x ^= x << 13u; x ^= x >> 17u; x ^= x << 5u;
    *rng = x ? x : 0x6D2B79F5u;
    v->rng = *rng;

    switch (ev->kind) {
        case BLOOM_AUDIO_IMPULSE_HIT:
            v->freq0 = 220.0f * ps;
            v->freq1 = 58.0f * ps;
            v->dur_samples = (uint32_t)(0.22f * (float)BLOOM_AUDIO_SAMPLE_RATE);
            break;
        case BLOOM_AUDIO_CHIME_COLLECT:
            v->freq0 = 660.0f * ps;
            v->freq1 = 1320.0f * ps;
            v->dur_samples = (uint32_t)(0.34f * (float)BLOOM_AUDIO_SAMPLE_RATE);
            break;
        case BLOOM_AUDIO_ALERT_HAZARD:
            v->freq0 = 440.0f * ps;
            v->freq1 = 310.0f * ps;
            v->dur_samples = (uint32_t)(0.28f * (float)BLOOM_AUDIO_SAMPLE_RATE);
            break;
        case BLOOM_AUDIO_WHOOSH_TRANSIT:
            v->freq0 = 180.0f * ps;
            v->freq1 = 520.0f * ps;
            v->dur_samples = (uint32_t)(0.30f * (float)BLOOM_AUDIO_SAMPLE_RATE);
            break;
        case BLOOM_AUDIO_UI_CLICK:
            v->freq0 = 980.0f * ps;
            v->freq1 = 490.0f * ps;
            v->dur_samples = (uint32_t)(0.045f * (float)BLOOM_AUDIO_SAMPLE_RATE);
            break;
        case BLOOM_AUDIO_AMBIENT_PULSE:
        default:
            v->freq0 = 130.81f * ps;
            v->freq1 = 196.00f * ps;
            v->dur_samples = (uint32_t)(0.45f * (float)BLOOM_AUDIO_SAMPLE_RATE);
            break;
    }
    if (v->dur_samples == 0u) v->dur_samples = 1u;
}

static uint32_t render_pcm_locked(BloomAudio *a, float *out_stereo, uint32_t frames) {
    if (!out_stereo || frames == 0u) return 0u;
    memset(out_stereo, 0, (size_t)frames * 2u * sizeof(float));

    const float inv_sr = 1.0f / (float)BLOOM_AUDIO_SAMPLE_RATE;
    uint32_t active_voices = 0u;

    for (uint32_t vi = 0u; vi < BLOOM_AUDIO_MAX_VOICES; ++vi) {
        BloomVoice *v = &a->voices[vi];
        if (!v->active) continue;
        for (uint32_t f = 0u; f < frames; ++f) {
            if (v->age_samples >= v->dur_samples) {
                v->active = false;
                break;
            }
            float t = (float)v->age_samples / (float)v->dur_samples;
            float env = sinf(clamp_f32(t * 10.0f, 0.0f, 1.0f) * 1.5707963f) * expf(-3.8f * t);
            float freq = v->freq0 + (v->freq1 - v->freq0) * t;
            v->phase += freq * inv_sr;
            if (v->phase >= 1.0f) v->phase -= floorf(v->phase);
            v->phase_sub += (freq * 1.5f) * inv_sr;
            if (v->phase_sub >= 1.0f) v->phase_sub -= floorf(v->phase_sub);

            float sig = 0.0f;
            if (v->kind == BLOOM_AUDIO_WHOOSH_TRANSIT) {
                uint32_t rx = v->rng;
                rx ^= rx << 13u; rx ^= rx >> 17u; rx ^= rx << 5u;
                v->rng = rx ? rx : 1u;
                float nz = ((float)(v->rng & 0xFFFFu) / 32768.0f) - 1.0f;
                sig = 0.55f * nz + 0.45f * sinf(BLOOM_AUDIO_TWO_PI * v->phase);
            } else if (v->kind == BLOOM_AUDIO_ALERT_HAZARD) {
                float tri = 4.0f * fabsf(v->phase - 0.5f) - 1.0f;
                sig = 0.70f * tri + 0.30f * sinf(BLOOM_AUDIO_TWO_PI * v->phase_sub);
            } else {
                sig = 0.72f * sinf(BLOOM_AUDIO_TWO_PI * v->phase) +
                      0.28f * sinf(BLOOM_AUDIO_TWO_PI * v->phase_sub);
            }

            float sample = sig * env;
            out_stereo[2u * f + 0u] += sample * v->gain_l;
            out_stereo[2u * f + 1u] += sample * v->gain_r;
            v->age_samples++;
        }
        if (v->active) active_voices++;
    }

    double sum_sq = 0.0;
    for (uint32_t i = 0u; i < frames * 2u; ++i) {
        float y = tanhf(out_stereo[i]);
        out_stereo[i] = y;
        sum_sq += (double)y * (double)y;
    }
    a->samples_rendered += frames;
    float rms = (float)sqrt(sum_sq / (double)(frames * 2u));
    if (rms > a->last_peak_rms) a->last_peak_rms = rms;
    return active_voices;
}

static void aq_callback(void *user_data, AudioQueueRef aq, AudioQueueBufferRef buf) {
    BloomAudio *a = (BloomAudio *)user_data;
    if (!a || a->stopping) return;
    float tmp[BLOOM_AUDIO_AQ_FRAMES * 2u];
    pthread_mutex_lock(&a->mu);
    render_pcm_locked(a, tmp, BLOOM_AUDIO_AQ_FRAMES);
    pthread_mutex_unlock(&a->mu);

    int16_t *dst = (int16_t *)buf->mAudioData;
    for (uint32_t i = 0u; i < BLOOM_AUDIO_AQ_FRAMES * 2u; ++i) {
        float s = clamp_f32(tmp[i], -1.0f, 1.0f);
        dst[i] = (int16_t)(s * 32767.0f);
    }
    buf->mAudioDataByteSize = BLOOM_AUDIO_AQ_FRAMES * 2u * (uint32_t)sizeof(int16_t);
    AudioQueueEnqueueBuffer(aq, buf, 0u, NULL);
}

BloomAudio *bloom_audio_create(bool headless) {
    BloomAudio *a = (BloomAudio *)calloc(1u, sizeof(BloomAudio));
    if (!a) return NULL;
    pthread_mutex_init(&a->mu, NULL);
    a->headless = headless;
    a->rng_seed = 0x517CC1B7u;

    if (!headless) {
        AudioStreamBasicDescription fmt;
        memset(&fmt, 0, sizeof(fmt));
        fmt.mSampleRate = (Float64)BLOOM_AUDIO_SAMPLE_RATE;
        fmt.mFormatID = kAudioFormatLinearPCM;
        fmt.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
        fmt.mFramesPerPacket = 1u;
        fmt.mChannelsPerFrame = 2u;
        fmt.mBitsPerChannel = 16u;
        fmt.mBytesPerPacket = 4u;
        fmt.mBytesPerFrame = 4u;
        OSStatus st = AudioQueueNewOutput(&fmt, aq_callback, a, NULL, NULL, 0u, &a->aq);
        if (st == noErr && a->aq != NULL) {
            uint32_t bsz = BLOOM_AUDIO_AQ_FRAMES * 2u * (uint32_t)sizeof(int16_t);
            for (uint32_t i = 0u; i < BLOOM_AUDIO_AQ_BUFS; ++i) {
                if (AudioQueueAllocateBuffer(a->aq, bsz, &a->aq_bufs[i]) == noErr && a->aq_bufs[i]) {
                    memset(a->aq_bufs[i]->mAudioData, 0, bsz);
                    a->aq_bufs[i]->mAudioDataByteSize = bsz;
                    AudioQueueEnqueueBuffer(a->aq, a->aq_bufs[i], 0u, NULL);
                }
            }
            AudioQueueStart(a->aq, NULL);
        } else {
            a->aq = NULL;
        }
    }
    return a;
}

void bloom_audio_destroy(BloomAudio *audio) {
    if (!audio) return;
    audio->stopping = true;
    if (audio->aq) {
        AudioQueueStop(audio->aq, true);
        AudioQueueDispose(audio->aq, true);
        audio->aq = NULL;
    }
    pthread_mutex_destroy(&audio->mu);
    free(audio);
}

bool bloom_audio_push(BloomAudio *audio, const BloomAudioEvent *ev) {
    if (!audio || !ev) return false;
    pthread_mutex_lock(&audio->mu);
    uint32_t chosen = 0u;
    uint32_t max_age = 0u;
    bool found_free = false;
    for (uint32_t i = 0u; i < BLOOM_AUDIO_MAX_VOICES; ++i) {
        if (!audio->voices[i].active) {
            chosen = i;
            found_free = true;
            break;
        }
        if (audio->voices[i].age_samples >= max_age) {
            max_age = audio->voices[i].age_samples;
            chosen = i;
        }
    }
    (void)found_free;
    init_voice_from_event(&audio->voices[chosen], ev, &audio->rng_seed);
    audio->events_pushed++;
    pthread_mutex_unlock(&audio->mu);
    return true;
}

uint32_t bloom_audio_render_pcm(BloomAudio *audio, float *out_stereo_f32, uint32_t frames) {
    if (!audio || !out_stereo_f32 || frames == 0u) return 0u;
    pthread_mutex_lock(&audio->mu);
    uint32_t active = render_pcm_locked(audio, out_stereo_f32, frames);
    pthread_mutex_unlock(&audio->mu);
    return active;
}

static void write_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8u) & 0xFFu);
}

static void write_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8u) & 0xFFu);
    p[2] = (uint8_t)((v >> 16u) & 0xFFu);
    p[3] = (uint8_t)((v >> 24u) & 0xFFu);
}

bool bloom_audio_write_wav(const float *interleaved_stereo_f32, uint32_t frames,
                           uint32_t sample_rate, const char *wav_path) {
    if (!interleaved_stereo_f32 || frames == 0u || sample_rate == 0u || !wav_path) return false;
    FILE *fp = fopen(wav_path, "wb");
    if (!fp) return false;

    uint32_t data_bytes = frames * 2u * (uint32_t)sizeof(int16_t);
    uint8_t hdr[44];
    memset(hdr, 0, sizeof(hdr));
    memcpy(hdr + 0u, "RIFF", 4u);
    write_le32(hdr + 4u, 36u + data_bytes);
    memcpy(hdr + 8u, "WAVEfmt ", 8u);
    write_le32(hdr + 16u, 16u);
    write_le16(hdr + 20u, 1u);
    write_le16(hdr + 22u, 2u);
    write_le32(hdr + 24u, sample_rate);
    write_le32(hdr + 28u, sample_rate * 4u);
    write_le16(hdr + 32u, 4u);
    write_le16(hdr + 34u, 16u);
    memcpy(hdr + 36u, "data", 4u);
    write_le32(hdr + 40u, data_bytes);

    bool ok = (fwrite(hdr, 1u, sizeof(hdr), fp) == sizeof(hdr));
    int16_t chunk[1024];
    uint32_t total_samples = frames * 2u;
    uint32_t pos = 0u;
    while (ok && pos < total_samples) {
        uint32_t n = total_samples - pos;
        if (n > 1024u) n = 1024u;
        for (uint32_t i = 0u; i < n; ++i) {
            float s = clamp_f32(interleaved_stereo_f32[pos + i], -1.0f, 1.0f);
            chunk[i] = (int16_t)(s * 32767.0f);
        }
        if (fwrite(chunk, sizeof(int16_t), n, fp) != n) ok = false;
        pos += n;
    }
    fclose(fp);
    return ok;
}

BloomAudioStats bloom_audio_get_stats(const BloomAudio *audio) {
    BloomAudioStats st;
    memset(&st, 0, sizeof(st));
    if (!audio) return st;
    BloomAudio *mut = (BloomAudio *)(uintptr_t)audio;
    pthread_mutex_lock(&mut->mu);
    st.events_pushed = mut->events_pushed;
    st.samples_rendered = mut->samples_rendered;
    st.last_peak_rms = mut->last_peak_rms;
    st.headless = mut->headless;
    for (uint32_t i = 0u; i < BLOOM_AUDIO_MAX_VOICES; ++i) {
        if (mut->voices[i].active) st.active_voices++;
    }
    pthread_mutex_unlock(&mut->mu);
    return st;
}
