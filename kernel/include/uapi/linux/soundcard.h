/*
 * soundcard.h: the Open Sound System calls Ditto answers on /dev/dsp and
 * /dev/mixer.  Numbers and layouts are Linux's, so programs built for the
 * OSS interface (and the OSS backends of SDL, OpenAL, libao...) work.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef UAPI_LINUX_SOUNDCARD_H
#define UAPI_LINUX_SOUNDCARD_H

#define SOUND_MAJOR 14
#define SND_MINOR_MIXER 0
#define SND_MINOR_DSP   3
#define SND_MINOR_AUDIO 4
#define SND_MINOR_STAT  6

#define SOUND_VERSION 0x030802

typedef struct audio_buf_info {
    int fragments;      /* whole fragments that can be written without blocking */
    int fragstotal;
    int fragsize;       /* bytes, in the program's format */
    int bytes;          /* bytes that can be written without blocking */
} audio_buf_info;

typedef struct count_info {
    int bytes;          /* bytes played since the device was opened */
    int blocks;         /* fragments played since the last call */
    int ptr;
} count_info;

#define AFMT_QUERY  0x00000000
#define AFMT_MU_LAW 0x00000001
#define AFMT_A_LAW  0x00000002
#define AFMT_U8     0x00000008
#define AFMT_S16_LE 0x00000010
#define AFMT_S16_BE 0x00000020
#define AFMT_S8     0x00000040

#define DSP_CAP_REVISION 0x000000ff
#define DSP_CAP_DUPLEX   0x00000100
#define DSP_CAP_REALTIME 0x00000200
#define DSP_CAP_BATCH    0x00000400
#define DSP_CAP_TRIGGER  0x00001000
#define DSP_CAP_MMAP     0x00002000

#define PCM_ENABLE_INPUT  1
#define PCM_ENABLE_OUTPUT 2

#define SNDCTL_DSP_RESET       0x00005000
#define SNDCTL_DSP_SYNC        0x00005001
#define SNDCTL_DSP_SPEED       0xC0045002
#define SNDCTL_DSP_STEREO      0xC0045003
#define SNDCTL_DSP_GETBLKSIZE  0xC0045004
#define SNDCTL_DSP_SETFMT      0xC0045005
#define SNDCTL_DSP_CHANNELS    0xC0045006
#define SOUND_PCM_READ_RATE    0x80045002
#define SOUND_PCM_READ_CHANNELS 0x80045006
#define SOUND_PCM_READ_BITS    0x80045005
#define SNDCTL_DSP_POST        0x00005008
#define SNDCTL_DSP_SUBDIVIDE   0xC0045009
#define SNDCTL_DSP_SETFRAGMENT 0xC004500A
#define SNDCTL_DSP_GETFMTS     0x8004500B
#define SNDCTL_DSP_GETOSPACE   0x8010500C
#define SNDCTL_DSP_GETISPACE   0x8010500D
#define SNDCTL_DSP_NONBLOCK    0x0000500E
#define SNDCTL_DSP_GETCAPS     0x8004500F
#define SNDCTL_DSP_GETTRIGGER  0x80045010
#define SNDCTL_DSP_SETTRIGGER  0x40045010
#define SNDCTL_DSP_GETOPTR     0x800C5012
#define SNDCTL_DSP_SETDUPLEX   0x00005016
#define SNDCTL_DSP_GETODELAY   0x80045017
#define OSS_GETVERSION         0x80044D76

/* Mixer channels; a level is left | right << 8, each 0-100. */
#define SOUND_MIXER_VOLUME 0
#define SOUND_MIXER_PCM    4
#define SOUND_MIXER_NRDEVICES 25
#define SOUND_MASK_VOLUME (1 << SOUND_MIXER_VOLUME)
#define SOUND_MASK_PCM    (1 << SOUND_MIXER_PCM)
#define MIXER_READ(dev)  (0x80044D00 | (dev))
#define MIXER_WRITE(dev) (0xC0044D00 | (dev))
#define SOUND_MIXER_READ_VOLUME  MIXER_READ(SOUND_MIXER_VOLUME)
#define SOUND_MIXER_READ_PCM     MIXER_READ(SOUND_MIXER_PCM)
#define SOUND_MIXER_WRITE_VOLUME MIXER_WRITE(SOUND_MIXER_VOLUME)
#define SOUND_MIXER_WRITE_PCM    MIXER_WRITE(SOUND_MIXER_PCM)
#define SOUND_MIXER_READ_RECSRC     MIXER_READ(0xFF)
#define SOUND_MIXER_READ_DEVMASK    MIXER_READ(0xFE)
#define SOUND_MIXER_READ_RECMASK    MIXER_READ(0xFD)
#define SOUND_MIXER_READ_CAPS       MIXER_READ(0xFC)
#define SOUND_MIXER_READ_STEREODEVS MIXER_READ(0xFB)
#define SOUND_MIXER_INFO 0x805C4D65     /* struct mixer_info, 92 bytes */

typedef struct mixer_info {
    char id[16];
    char name[32];
    int modify_counter;
    int fillers[10];
} mixer_info;

#endif
