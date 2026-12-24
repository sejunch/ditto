/*
 * audio.h: the one way Windows programs' sound reaches the card.
 *
 * waveOut (winmm.c), DirectSound, WASAPI and XAudio2 (dsound.c,
 * mmdev.c, xaudio2.c) are all streams of one mixer (audio.c), which owns
 * /dev/dsp for the process: each period it asks every stream for its
 * frames (stereo floats at the mixer's rate), adds them up and writes the
 * sum to the card.  So a game that plays music through one API and
 * effects through another is heard whole, and every API's idea of time
 * comes from the same two counters: frames mixed, and frames the card has
 * really played.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef W64_AUDIO_H
#define W64_AUDIO_H

#include <stdint.h>

#define MIX_MAX_PERIOD 2048         /* frames of one pass, at most */
#define MIX_MAX_CH 8                /* channels a format may have (more are refused) */

struct mix_stream;

struct mix_ops {
    /* Add n stereo frames (L, R floats) to out; out[0] is mixed frame
     * number at.  Called on the mixer's thread. */
    void (*pull)(void *ctx, float *out, int n, uint64_t at);
    /* After each pass: the frames the card has played so far (what is
     * being heard now).  May be NULL. */
    void (*heard)(void *ctx, uint64_t played);
};

/* A new stream; the mixer (and the card) start with the first.  NULL
 * only when out of memory. */
struct mix_stream *mix_add(const struct mix_ops *ops, void *ctx);

/* Take a stream out.  When this returns its ops are not called again,
 * except when it is called from inside one of them (then the stream's
 * current call is its last).  The caller must not hold a lock its ops
 * take. */
void mix_remove(struct mix_stream *s);

int mix_rate(void);                 /* frames a second (48000 unless the card says otherwise) */
int mix_period(void);               /* frames of one pass */
uint64_t mix_mixed(void);           /* frames mixed so far, by every pass */
uint64_t mix_played(void);          /* of those, played by the card (or by the clock, without one) */
int mix_latency(void);              /* frames between mixing and hearing, when the queue is full */
int mix_on_card(void);              /* 1: the card, 0: a silent clock (no card, or another program has it) */
int mix_in_thread(void);            /* 1 on the mixer's thread */

/* ---- formats ---- */

/* A WAVEFORMATEX (or WAVEFORMATEXTENSIBLE) read into the fields used. */
struct afmt {
    int tag;                        /* WAVE_FORMAT_PCM (1) or WAVE_FORMAT_IEEE_FLOAT (3) after EXTENSIBLE is read */
    int rate, channels, bits, align;
    uint32_t mask;                  /* channel mask (speaker positions) */
    uint32_t avg_bytes;
};

#define AFMT_PCM 1
#define AFMT_ADPCM 2
#define AFMT_FLOAT 3
#define AFMT_EXTENSIBLE 0xfffe

int afmt_read(struct afmt *f, const void *wfx);  /* 0: one the mixer plays */
void afmt_frame(const struct afmt *f, const uint8_t *p, float *out);   /* one frame, every channel */
void afmt_to_stereo(const struct afmt *f, const float *in, float *lr); /* a frame down to two */
uint32_t afmt_default_mask(int channels);

/* Linear interpolation from one rate to another, frame by frame: give it
 * frames with afmt-like input through next(), take output frames. */
struct resamp {
    uint64_t pos;                   /* the output's place between a and b, 32.32 */
    uint64_t step;                  /* source frames per output frame, 32.32 */
    int ch, primed;
    float a[MIX_MAX_CH], b[MIX_MAX_CH];
};

void resamp_init(struct resamp *r, int channels);
void resamp_ratio(struct resamp *r, double src_rate, double dst_rate);   /* keeps its place */

/* Make up to n frames into out (ch floats each); next(ctx, frame) gives
 * the source's next frame or returns 0 at its end, where making stops.
 * Returns the frames made. */
int resamp_run(struct resamp *r, float *out, int n, int (*next)(void *ctx, float *frame), void *ctx);

/* memory a 32-bit program can see when it runs one (heap32.c) */
void *audio_alloc(size_t n);
void audio_free(void *p);

#endif
