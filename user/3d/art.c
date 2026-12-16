/*
 * art.c: the pictures of "빛 동굴", painted by code when the game starts.
 *
 * There are no image files: rock, floor, ceiling, crystal, shade and the
 * glows are all made from noise and a few formulas, the same on every
 * machine.
 *
 * SPDX-License-Identifier: MIT
 */
#include "art.h"

#include <math.h>
#include <stddef.h>
#include <stdint.h>

static uint32_t h2(uint32_t s, int x, int y)
{
    uint32_t h = s * 0x9e3779b1u ^ (uint32_t)x * 0x85ebca77u ^ (uint32_t)y * 0xc2b2ae3du;
    h ^= h >> 16;
    h *= 0x7feb352du;
    h ^= h >> 15;
    h *= 0x846ca68bu;
    h ^= h >> 16;
    return h;
}

/* smooth noise that repeats every `period` cells, 0..1 */
static float tnoise(uint32_t s, float x, float y, int period)
{
    int ix = (int)floorf(x), iy = (int)floorf(y);
    float fx = x - ix, fy = y - iy;
    fx = fx * fx * (3 - 2 * fx);
    fy = fy * fy * (3 - 2 * fy);
    int x0 = ((ix % period) + period) % period, y0 = ((iy % period) + period) % period;
    int x1 = (x0 + 1) % period, y1 = (y0 + 1) % period;
    float a = (h2(s, x0, y0) >> 8) / 16777216.0f, b = (h2(s, x1, y0) >> 8) / 16777216.0f;
    float c = (h2(s, x0, y1) >> 8) / 16777216.0f, d = (h2(s, x1, y1) >> 8) / 16777216.0f;
    return (a + (b - a) * fx) * (1 - fy) + (c + (d - c) * fx) * fy;
}

/* several octaves, repeating over the texture */
static float fbm(uint32_t s, float u, float v, int base, int octaves)
{
    float sum = 0, amp = 0.5f, norm = 0;
    int p = base;
    for (int o = 0; o < octaves; o++) {
        sum += tnoise(s + (uint32_t)o, u * p, v * p, p) * amp;
        norm += amp;
        amp *= 0.5f;
        p *= 2;
    }
    return sum / norm;
}

/* cells of a Worley pattern: distance to the nearest and second point */
static void worley(uint32_t s, float u, float v, int n, float *d1, float *d2)
{
    float x = u * n, y = v * n;
    int ix = (int)floorf(x), iy = (int)floorf(y);
    *d1 = *d2 = 9;
    for (int j = -1; j <= 1; j++)
        for (int i = -1; i <= 1; i++) {
            int cx = ix + i, cy = iy + j;
            int wx = ((cx % n) + n) % n, wy = ((cy % n) + n) % n;
            uint32_t h = h2(s, wx, wy);
            float px = cx + (h & 1023) / 1024.0f, py = cy + (h >> 10 & 1023) / 1024.0f;
            float d = sqrtf((px - x) * (px - x) + (py - y) * (py - y));
            if (d < *d1) {
                *d2 = *d1;
                *d1 = d;
            } else if (d < *d2) {
                *d2 = d;
            }
        }
}

static uint32_t rgb(float r, float g, float b)
{
    int R = (int)(r * 255 + 0.5f), G = (int)(g * 255 + 0.5f), B = (int)(b * 255 + 0.5f);
    R = R < 0 ? 0 : R > 255 ? 255 : R;
    G = G < 0 ? 0 : G > 255 ? 255 : G;
    B = B < 0 ? 0 : B > 255 ? 255 : B;
    return (uint32_t)R << 16 | (uint32_t)G << 8 | (uint32_t)B;
}

static float clamp01(float x) { return x < 0 ? 0 : x > 1 ? 1 : x; }

r3d_tex *art_make(int kind)
{
    int lg = kind == ART_GLOW || kind == ART_RING ? 6 : 7;
    r3d_tex *t = r3d_tex_new(lg, lg);
    if (!t) return NULL;
    int n = 1 << lg;
    for (int y = 0; y < n; y++)
        for (int x = 0; x < n; x++) {
            float u = (x + 0.5f) / n, v = (y + 0.5f) / n;
            uint32_t c = 0;
            switch (kind) {
            case ART_WALL: {
                /* layered stone with cracks between blocks */
                float f = fbm(11, u, v, 4, 5);
                float strata = 0.5f + 0.5f * sinf((v * 6 + f * 1.6f) * 6.2831853f);
                float d1, d2;
                worley(12, u, v, 6, &d1, &d2);
                float crack = clamp01((d2 - d1) * 6);
                float k = (0.45f + 0.55f * f) * (0.8f + 0.2f * strata) * (0.55f + 0.45f * crack);
                c = rgb(k * 0.62f, k * 0.55f, k * 0.48f);
                break;
            }
            case ART_FLOOR: {
                /* packed earth with pebbles */
                float f = fbm(21, u, v, 4, 5);
                float d1, d2;
                worley(22, u, v, 10, &d1, &d2);
                float pebble = d1 < 0.32f ? 1 - d1 / 0.32f : 0;
                float k = 0.32f + 0.35f * f + pebble * 0.25f;
                c = rgb(k * 0.70f, k * 0.62f, k * 0.52f + pebble * 0.05f);
                break;
            }
            case ART_CEIL: {
                /* dark, damp rock with pale mineral streaks */
                float f = fbm(31, u, v, 3, 5);
                float g = fbm(32, u * 2, v, 2, 3);
                float streak = clamp01(1 - fabsf(g - 0.5f) * 14);
                float k = 0.25f + 0.4f * f;
                c = rgb(k * 0.55f + streak * 0.25f, k * 0.55f + streak * 0.27f, k * 0.6f + streak * 0.3f);
                break;
            }
            case ART_CRYSTAL: {
                /* bright facets of blue and cyan */
                float d1, d2;
                worley(41, u, v, 4, &d1, &d2);
                float edge = clamp01((d2 - d1) * 5);
                float f = fbm(42, u, v, 4, 3);
                c = rgb(0.25f + 0.3f * f, 0.65f + 0.3f * edge, 0.95f);
                break;
            }
            case ART_SHADE: {
                /* smoke: dark purple, moving darker veins */
                float f = fbm(51, u, v, 4, 5);
                float vein = clamp01(1 - fabsf(f - 0.5f) * 10);
                c = rgb(0.12f + vein * 0.35f, 0.03f + vein * 0.05f, 0.18f + vein * 0.45f);
                break;
            }
            case ART_GLOW: {
                /* a soft round light (drawn added) */
                float dx = u - 0.5f, dy = v - 0.5f, r = sqrtf(dx * dx + dy * dy) * 2;
                float k = clamp01(1 - r);
                k = k * k * (3 - 2 * k);
                c = rgb(k, k, k);
                break;
            }
            case ART_RING: {
                /* a bright ring with spokes, for the portal */
                float dx = u - 0.5f, dy = v - 0.5f, r = sqrtf(dx * dx + dy * dy) * 2;
                float a = atan2f(dy, dx);
                float ring = clamp01(1 - fabsf(r - 0.75f) * 8);
                float spokes = clamp01(1 - r) * (0.5f + 0.5f * sinf(a * 7 + r * 9));
                float k = clamp01(ring + spokes * 0.6f);
                c = rgb(k, k, k);
                break;
            }
            }
            t->mip[0][y * n + x] = c;
        }
    r3d_tex_mipmap(t);
    return t;
}
