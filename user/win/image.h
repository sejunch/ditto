/*
 * image.h: pictures from files, for the desktop's wallpaper: PPM (P6 and
 * P3), BMP (24 and 32 bits, uncompressed) and PNG (8 bits a channel, grey,
 * grey with alpha, RGB, RGBA and palette, not interlaced).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_WIN_IMAGE_H
#define DITTO_WIN_IMAGE_H

#include <stdbool.h>
#include <stddef.h>

#include "gfx.h"

/* The picture as 0x00RRGGBB pixels (out->px malloc'd); false with a
 * reason in err (Korean). */
bool image_load(const char *path, surface *out, char *err, size_t errlen);

enum image_fit { FIT_FILL, FIT_FIT, FIT_STRETCH, FIT_CENTER };
/* Draw src into dst as `fit` says (smoothly scaled); what it leaves
 * uncovered is not touched. */
void image_draw_fit(surface *dst, const surface *src, enum image_fit fit);

#endif
