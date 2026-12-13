#ifndef BLOOM_AUDIO_H
#define BLOOM_AUDIO_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    BLOOM_AUDIO_IMPULSE_HIT      = 0,
    BLOOM_AUDIO_CHIME_COLLECT    = 1,
    BLOOM_AUDIO_ALERT_HAZARD     = 2,
    BLOOM_AUDIO_WHOOSH_TRANSIT   = 3,
    BLOOM_AUDIO_UI_CLICK         = 4,
    BLOOM_AUDIO_AMBIENT_PULSE    = 5
} BloomAudioKind;

typedef struct {
    BloomAudioKind kind;
    uint32_t       source_id;
    float          gain;        /* [0..2], default 0.5 */
    float          pan;         /* [-1 left .. +1 right], 0 center */
    float          pitch_scale; /* <=0 defaults to 1.0 */
} BloomAudioEvent;

typedef struct {
    uint64_t events_pushed;
    uint64_t samples_rendered;
    uint32_t active_voices;
    float    last_peak_rms;
    bool     headless;
} BloomAudioStats;

typedef struct BloomAudio BloomAudio;

BloomAudio *bloom_audio_create(bool headless);
void bloom_audio_destroy(BloomAudio *audio);

bool bloom_audio_push(BloomAudio *audio, const BloomAudioEvent *ev);
uint32_t bloom_audio_render_pcm(BloomAudio *audio, float *out_stereo_f32, uint32_t frames);
bool bloom_audio_write_wav(const float *interleaved_stereo_f32, uint32_t frames,
                           uint32_t sample_rate, const char *wav_path);
BloomAudioStats bloom_audio_get_stats(const BloomAudio *audio);

#ifdef __cplusplus
}
#endif

#endif /* BLOOM_AUDIO_H */
