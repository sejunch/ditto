/*
 * art.h: the textures of "빛 동굴", painted by code (art.c).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_ART_H
#define DITTO_ART_H

#include "r3d.h"

enum { ART_WALL, ART_FLOOR, ART_CEIL, ART_CRYSTAL, ART_SHADE, ART_GLOW, ART_RING, NART };

/* A new texture of that kind, mipmapped; NULL when out of memory. */
r3d_tex *art_make(int kind);

#endif
