/*
 * sound.h: sound cards under the Open Sound System files /dev/dsp and
 * /dev/mixer (drivers/sound.c).
 *
 * A card driver hands sound.c a ring of SND_NBUF page buffers it can
 * play from memory, and a few operations.  sound.c does everything a
 * program sees: formats and rates turned into 16-bit stereo at the
 * card's rate, fragments, blocking, draining, the delay, the mixer.
 * The card's part is to play buffer after buffer in ring order:
 *
 *   queue(i, bytes)   buffer i holds bytes of 16-bit stereo; play it
 *                     after the ones queued before (start if stopped)
 *   position()        which buffer it plays and how many of its bytes
 *                     are still to come; false once it has stopped
 *                     because it ran out of queued buffers
 *   reset()           stop and forget; the next buffer queued is 0
 *
 * and to call snd_interrupt() when it finishes a buffer.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef KERNEL_SOUND_H
#define KERNEL_SOUND_H

#include <kernel/types.h>

#define SND_NBUF 32
#define SND_PAGE 4096           /* one buffer at most: 1024 frames of 16-bit stereo */

struct sbuf;
struct snd_card;

struct snd_ops {
    /* The rate the card will play when asked for rate (8000-48000). */
    int (*set_rate)(struct snd_card *c, int rate);
    /* Bytes a buffer will hold when asked for bytes (256-4096, a
     * multiple of 4); NULL: as asked. */
    int (*set_period)(struct snd_card *c, int bytes);
    void (*reset)(struct snd_card *c);
    void (*queue)(struct snd_card *c, int i, int bytes);
    bool (*position)(struct snd_card *c, int *cur, int *left);
    /* Stop a card that has played past the last queued buffer (a card
     * that loops over its ring instead of stopping by itself); NULL if
     * it stops by itself. */
    void (*halt)(struct snd_card *c);
    /* Levels, left | right << 8, 0-100.  false: the card has no volume
     * control of its own, so sound.c scales the samples. */
    bool (*set_volume)(struct snd_card *c, int master, int pcm);
    /* Its own lines for /proc/ditto/sound. */
    void (*describe)(struct snd_card *c, struct sbuf *s);
};

struct snd_card {
    const char *name;           /* "Intel AC'97" */
    const char *id;             /* SOUND_MIXER_INFO id: "AC97", "HDA" */
    const struct snd_ops *ops;
    void *priv;
    uint8_t *page[SND_NBUF];    /* filled in by the driver */
};

/* The first card registered becomes /dev/dsp and /dev/mixer. */
int snd_register(struct snd_card *c);
/* From the card's interrupt: a buffer is done. */
void snd_interrupt(struct snd_card *c);
void snd_describe(struct sbuf *s);      /* /proc/ditto/sound */

void ac97_init(void);
void hda_init(void);
void sound_init(void);                  /* the drivers, then the files */

#endif
