/*
 * r3dtest: checks Ditto's software 3D renderer.
 *
 *     r3dtest            run the checks, print a line per check
 *     r3dtest --bench    also time a few thousand textured triangles
 *
 * The same binary runs on Linux and on Ditto; it ends with a hash of a
 * rendered scene, so the two can be compared pixel for pixel.
 *
 * SPDX-License-Identifier: MIT
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "r3d.h"

static int failures, passes;

static void check(int ok, const char *what)
{
    if (ok) {
        passes++;
        printf("통과: %s\n", what);
    } else {
        failures++;
        printf("실패: %s\n", what);
    }
}

#define W 200
#define H 150

static uint32_t pix[W * H];

static uint32_t rng = 12345;
static float frand(void)
{
    rng = rng * 1103515245u + 12345u;
    return (float)(rng >> 8 & 0xffff) / 65536.0f;
}

/* a 1x1 texture of one colour */
static r3d_tex *solid(uint32_t c)
{
    r3d_tex *t = r3d_tex_new(0, 0);
    t->mip[0][0] = c;
    r3d_tex_mipmap(t);
    return t;
}

static r3d_vert V(float x, float y, float z, float u, float v, float l)
{
    return (r3d_vert){ x, y, z, u, v, l, l, l };
}

/* ---- a jittered grid mesh over the square [-s, s]^2 at z ---- */

#define GN 13
static r3d_vert mesh_v[GN * GN];
static uint16_t mesh_i[(GN - 1) * (GN - 1) * 6];

static void make_mesh(float s, float z, float light)
{
    for (int j = 0; j < GN; j++)
        for (int i = 0; i < GN; i++) {
            float x = -s + 2 * s * i / (GN - 1), y = -s + 2 * s * j / (GN - 1);
            if (i > 0 && i < GN - 1) x += (frand() - 0.5f) * s / GN;
            if (j > 0 && j < GN - 1) y += (frand() - 0.5f) * s / GN;
            mesh_v[j * GN + i] = V(x, y, z, 0, 0, light);
        }
    int k = 0;
    for (int j = 0; j < GN - 1; j++)
        for (int i = 0; i < GN - 1; i++) {
            uint16_t a = (uint16_t)(j * GN + i), b = (uint16_t)(a + 1), c = (uint16_t)(a + GN), d = (uint16_t)(c + 1);
            /* alternate the diagonal so every kind of shared edge appears */
            if ((i + j) & 1) {
                mesh_i[k++] = a; mesh_i[k++] = b; mesh_i[k++] = d;
                mesh_i[k++] = a; mesh_i[k++] = d; mesh_i[k++] = c;
            } else {
                mesh_i[k++] = a; mesh_i[k++] = b; mesh_i[k++] = c;
                mesh_i[k++] = b; mesh_i[k++] = d; mesh_i[k++] = c;
            }
        }
}

/* is the pixel centre (px, py) inside the convex quad q (screen points),
 * and how far from its edges? */
static float inside_quad(const float q[4][2], float px, float py)
{
    /* the signed distance to the nearest edge: positive inside */
    float area = 0;
    for (int i = 0; i < 4; i++) {
        int j = (i + 1) % 4;
        area += q[i][0] * q[j][1] - q[j][0] * q[i][1];
    }
    float orient = area > 0 ? 1 : -1, best = 1e30f;
    for (int i = 0; i < 4; i++) {
        int j = (i + 1) % 4;
        float ex = q[j][0] - q[i][0], ey = q[j][1] - q[i][1];
        float c = ex * (py - q[i][1]) - ey * (px - q[i][0]);
        float d = orient * c / sqrtf(ex * ex + ey * ey);
        if (d < best) best = d;
    }
    return best;
}

static void project(const m4 *m, float x, float y, float z, float out[2])
{
    const float *a = m->m;
    float cx = a[0] * x + a[1] * y + a[2] * z + a[3];
    float cy = a[4] * x + a[5] * y + a[6] * z + a[7];
    float cw = a[12] * x + a[13] * y + a[14] * z + a[15];
    out[0] = (cx / cw * 0.5f + 0.5f) * W;
    out[1] = (0.5f - cy / cw * 0.5f) * H;
}

/* every pixel inside the mesh drawn exactly once, none outside */
static void watertight(r3d *r, const m4 *m, const char *what)
{
    r3d_tex *one = solid(0x010101);
    float s = 0.8f, z = 0;
    make_mesh(s, z, 1.5f);
    r3d_clear(r, 0);
    r3d_draw(r, m, mesh_v, GN * GN, mesh_i, (GN - 1) * (GN - 1) * 6, one, R3D_ADD | R3D_CULL_NONE | R3D_NO_FOG);
    float q[4][2];
    project(m, -s, -s, z, q[0]);
    project(m, s, -s, z, q[1]);
    project(m, s, s, z, q[2]);
    project(m, -s, s, z, q[3]);
    int twice = 0, holes = 0, outside = 0, covered = 0;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            uint32_t p = pix[y * W + x] & 255;
            float d = inside_quad(q, x + 0.5f, y + 0.5f);
            if (p > 1) twice++;
            if (p) covered++;
            if (d > 0.01f && p == 0) holes++;
            if (d < -0.01f && p) outside++;
        }
    char msg[200];
    snprintf(msg, sizeof msg, "%s: 빈틈 %d, 두 번 칠한 점 %d, 밖으로 나간 점 %d (칠한 점 %d)", what, holes, twice,
             outside, covered);
    check(!twice && !holes && !outside && covered > 1000, msg);
    r3d_tex_free(one);
}

int main(int argc, char **argv)
{
    int bench = argc > 1 && !strcmp(argv[1], "--bench");
    r3d r;
    if (r3d_init(&r, pix, W, H, W) < 0) return 2;

    /* 1. the top-left rule, flat on the screen (w = 1) */
    m4 id = m4_identity();
    watertight(&r, &id, "화면에 바로 그린 격자");

    /* 2. the same through a perspective camera, tilted and turned */
    m4 cam = m4_mul(m4_perspective(1.0f, (float)W / H), m4_camera(v3_make(0.3f, 0.4f, 2.2f), 0.25f, -0.15f));
    m4 model = m4_mul(m4_rotate_y(0.5f), m4_rotate_x(-0.7f));
    m4 mvp = m4_mul(cam, model);
    watertight(&r, &mvp, "원근 카메라로 본 기운 격자");

    /* 3. a quad far bigger than the screen: the guard band clips it,
     * and it still covers every pixel once */
    {
        r3d_tex *one = solid(0x010101);
        r3d_vert big[4] = { V(-900, -700, 0, 0, 0, 1.5f), V(1100, -650, 0, 0, 0, 1.5f), V(1000, 800, 0, 0, 0, 1.5f),
                            V(-1000, 900, 0, 0, 0, 1.5f) };
        uint16_t bi[6] = { 0, 1, 2, 0, 2, 3 };
        r3d_clear(&r, 0);
        r3d_draw(&r, &id, big, 4, bi, 6, one, R3D_ADD | R3D_CULL_NONE | R3D_NO_FOG);
        int bad = 0;
        for (int i = 0; i < W * H; i++) bad += (pix[i] & 255) != 1;
        check(bad == 0, "화면보다 훨씬 큰 사각형도 모든 점을 한 번씩");
        r3d_tex_free(one);
    }

    /* 4. back faces: counter-clockwise is the front */
    {
        r3d_vert t[3] = { V(-0.5f, -0.5f, 0, 0, 0, 1), V(0.5f, -0.5f, 0, 0, 0, 1), V(0, 0.5f, 0, 0, 0, 1) };
        uint16_t ccw[3] = { 0, 1, 2 }, cw[3] = { 0, 2, 1 };
        r3d_clear(&r, 0);
        r3d_draw(&r, &id, t, 3, ccw, 3, NULL, R3D_NO_FOG);
        uint64_t front = r.pixels;
        r3d_clear(&r, 0);
        r3d_draw(&r, &id, t, 3, cw, 3, NULL, R3D_NO_FOG);
        uint64_t back = r.pixels;
        r3d_clear(&r, 0);
        r3d_draw(&r, &id, t, 3, cw, 3, NULL, R3D_NO_FOG | R3D_CULL_NONE);
        check(front > 1000 && back == 0 && r.pixels == front, "반시계 방향만 앞면, 뒷면은 건너뜀");
    }

    /* 5. depth: the nearer of two quads wins, whichever is drawn first */
    {
        r3d_tex *red = solid(0xff0000), *blue = solid(0x0000ff);
        r3d_vert nearq[4] = { V(-1, -1, -2, 0, 0, 1), V(1, -1, -2, 0, 0, 1), V(1, 1, -2, 0, 0, 1), V(-1, 1, -2, 0, 0, 1) };
        r3d_vert farq[4] = { V(-0.5f, -2, -3, 0, 0, 1), V(2, -2, -3, 0, 0, 1), V(2, 0.5f, -3, 0, 0, 1),
                             V(-0.5f, 0.5f, -3, 0, 0, 1) };
        uint16_t qi[6] = { 0, 1, 2, 0, 2, 3 };
        m4 p = m4_perspective(1.2f, (float)W / H);
        static uint32_t first[W * H];
        r3d_clear(&r, 0);
        r3d_draw(&r, &p, nearq, 4, qi, 6, red, R3D_NO_FOG);
        r3d_draw(&r, &p, farq, 4, qi, 6, blue, R3D_NO_FOG);
        memcpy(first, pix, sizeof pix);
        r3d_clear(&r, 0);
        r3d_draw(&r, &p, farq, 4, qi, 6, blue, R3D_NO_FOG);
        r3d_draw(&r, &p, nearq, 4, qi, 6, red, R3D_NO_FOG);
        int same = !memcmp(first, pix, sizeof pix), reds = 0, blues = 0;
        for (int i = 0; i < W * H; i++) {
            reds += pix[i] == 0xff0000;
            blues += pix[i] == 0x0000ff;
        }
        check(same && reds > 1000 && blues > 1000, "깊이 버퍼: 그리는 순서와 상관없이 가까운 면이 보임");
        r3d_tex_free(red);
        r3d_tex_free(blue);
    }

    /* 6. a floor that runs behind the camera: the near plane cuts it, and
     * nothing appears above the horizon */
    {
        r3d_vert fl[4] = { V(-50, -1, 50, 0, 0, 1), V(50, -1, 50, 0, 0, 1), V(50, -1, -50, 0, 0, 1),
                           V(-50, -1, -50, 0, 0, 1) };
        uint16_t fi[6] = { 0, 1, 2, 0, 2, 3 };
        m4 p = m4_mul(m4_perspective(1.2f, (float)W / H), m4_camera(v3_make(0, 0, 0), 0, 0));
        r3d_clear(&r, 0);
        r3d_draw(&r, &p, fl, 4, fi, 6, NULL, R3D_NO_FOG);
        int above = 0, bottom = 0;
        for (int y = 0; y < H / 2; y++)
            for (int x = 0; x < W; x++) above += pix[y * W + x] != 0;
        for (int x = 0; x < W; x++) bottom += pix[(H - 1) * W + x] == 0xffffff;
        check(above == 0 && bottom == W, "카메라 뒤까지 이어진 바닥: 가까운 면에서 잘리고 지평선 위로는 안 그림");

        r3d_vert behind[3] = { V(-1, 0, 3, 0, 0, 1), V(1, 0, 3, 0, 0, 1), V(0, 1, 3, 0, 0, 1) };
        uint16_t ti[3] = { 0, 1, 2 };
        r3d_clear(&r, 0);
        r3d_draw(&r, &p, behind, 3, ti, 3, NULL, R3D_NO_FOG | R3D_CULL_NONE);
        check(r.pixels == 0 && r.tris_drawn == 0, "카메라 뒤의 삼각형은 그리지 않음");
    }

    /* 7. perspective-correct texturing: a checkered floor matches ray
     * casting through each pixel */
    {
        r3d_tex *chk = r3d_tex_new(3, 3);
        for (int y = 0; y < 8; y++)
            for (int x = 0; x < 8; x++) chk->mip[0][y * 8 + x] = ((x ^ y) & 1) ? 0xffffff : 0x000000;
        r3d_tex_mipmap(chk);
        float S = 40;                    /* the floor spans 80 units: 10 repeats of 8 squares */
        r3d_vert fl[4] = { V(-S, -1, S, 0, 10, 1), V(S, -1, S, 10, 10, 1), V(S, -1, -S, 10, 0, 1),
                           V(-S, -1, -S, 0, 0, 1) };
        uint16_t fi[6] = { 0, 1, 2, 0, 2, 3 };
        float fovy = 1.2f, aspect = (float)W / H;
        m4 p = m4_mul(m4_perspective(fovy, aspect), m4_camera(v3_make(0.37f, 0, 0.21f), 0.4f, -0.2f));
        r3d_clear(&r, 0x123456);
        r3d_draw(&r, &p, fl, 4, fi, 6, chk, R3D_NO_FOG | R3D_NO_MIPMAP);
        /* cast a ray through each pixel centre */
        float f = 1 / tanf(fovy / 2);
        float cy = cosf(0.4f), sy = sinf(0.4f), cp = cosf(-0.2f), sp = sinf(-0.2f);
        int tested = 0, wrong = 0;
        for (int y = H / 2 + 8; y < H; y++)
            for (int x = 0; x < W; x++) {
                /* view-space direction */
                float vx = ((x + 0.5f) / W * 2 - 1) * aspect / f, vy = (1 - (y + 0.5f) / H * 2) / f, vz = -1;
                /* undo pitch, then yaw (camera = Rx(-pitch) Ry(yaw) T(-pos)) */
                float py = cp * vy - sp * vz, pz = sp * vy + cp * vz;
                float wx = cy * vx - sy * pz, wz = sy * vx + cy * pz, wy = py;
                if (wy >= -0.05f) continue;
                float t = -1 / wy;
                float hx = 0.37f + wx * t, hz = 0.21f + wz * t;
                if (fabsf(hx) > S || fabsf(hz) > S) continue;
                float u = (hx + S) / (2 * S) * 10 * 8, v = (hz + S) / (2 * S) * 10 * 8;
                /* skip pixels next to a square's edge */
                float fu = u - floorf(u), fv = v - floorf(v);
                if (fu < 0.08f || fu > 0.92f || fv < 0.08f || fv > 0.92f) continue;
                uint32_t want = (((int)floorf(u) ^ (int)floorf(v)) & 1) ? 0xffffff : 0x000000;
                tested++;
                wrong += pix[y * W + x] != want;
                if (getenv("R3D_DEBUG") && pix[y * W + x] != want) printf("diff %d %d u=%.2f v=%.2f got %06x\n", x, y, u, v, pix[y * W + x]);
            }
        char msg[160];
        snprintf(msg, sizeof msg, "원근 보정 텍스처: 광선 추적과 %d점 중 %d점 다름", tested, wrong);
        check(tested > 3000 && wrong * 200 < tested, msg);

        /* 8. mipmaps: far away, the checker turns to grey instead of noise */
        check(chk->levels == 4 && (chk->mip[3][0] & 255) >= 126 && (chk->mip[3][0] & 255) <= 129,
              "밉맵: 가장 작은 단계는 회색 한 점");
        r3d_clear(&r, 0);
        r3d_draw(&r, &p, fl, 4, fi, 6, chk, R3D_NO_FOG);
        /* just below the horizon, each pixel spans many squares */
        int row = 0;
        while (row < H - 1 && !pix[row * W + W / 2]) row++;
        row += 2;
        int grey = 0;
        for (int x = 0; x < W; x++) {
            uint32_t c = pix[row * W + x] & 255;
            grey += c > 40 && c < 215;
        }
        check(grey > W / 2, "밉맵: 멀리 있는 바닥은 회색으로");
        r3d_tex_free(chk);
    }

    /* 9. fog, a colour key and light */
    {
        r3d_tex *key = r3d_tex_new(1, 1);
        key->mip[0][0] = 0;
        key->mip[0][1] = 0x808080;
        key->mip[0][2] = 0x808080;
        key->mip[0][3] = 0;
        r3d_tex_mipmap(key);
        r3d_vert q[4] = { V(-1, -1, -2, 0, 0, 2), V(1, -1, -2, 1, 0, 2), V(1, 1, -2, 1, 1, 2), V(-1, 1, -2, 0, 1, 2) };
        uint16_t qi[6] = { 0, 1, 2, 0, 2, 3 };
        m4 p = m4_perspective(1.2f, (float)W / H);
        r3d_clear(&r, 0x0000ff);
        r3d_draw(&r, &p, q, 4, qi, 6, key, R3D_KEY | R3D_NO_FOG | R3D_NO_MIPMAP);
        int holes = 0, lit = 0;
        for (int i = 0; i < W * H; i++) {
            holes += pix[i] == 0x0000ff;
            lit += pix[i] == 0xffffff;
        }
        check(holes > W * H / 4 && lit > 1000, "색 키 구멍과 두 배 빛");
        r.fog_color = 0x00ff00;
        r.fog_near = 0.5f;
        r.fog_far = 1.5f;
        r3d_clear(&r, 0);
        r3d_draw(&r, &p, q, 4, qi, 6, NULL, 0);
        check(pix[(H / 2) * W + W / 2] == 0x00ff00, "안개: 안개 끝보다 먼 면은 안개 색");
        r.fog_near = r.fog_far = 0;
        r3d_tex_free(key);
    }

    /* 10. a scene to compare between machines: hash its pixels */
    {
        r3d_tex *chk = r3d_tex_new(6, 6);
        for (int y = 0; y < 64; y++)
            for (int x = 0; x < 64; x++)
                chk->mip[0][y * 64 + x] = (uint32_t)((x * 4) << 16 | (y * 4) << 8 | (((x / 8) ^ (y / 8)) & 1) * 255);
        r3d_tex_mipmap(chk);
        make_mesh(1.0f, 0, 1.0f);
        for (int i = 0; i < GN * GN; i++) {
            mesh_v[i].u = mesh_v[i].x * 2;
            mesh_v[i].v = mesh_v[i].y * 2;
            mesh_v[i].z = 0.3f * sinf(mesh_v[i].x * 3) * cosf(mesh_v[i].y * 2);
            mesh_v[i].r = 0.5f + mesh_v[i].x;
            mesh_v[i].b = 1.5f - mesh_v[i].y;
        }
        r.fog_color = 0x203040;
        r.fog_near = 1;
        r.fog_far = 4;
        r3d_clear(&r, 0x203040);
        m4 p = m4_mul(m4_mul(m4_perspective(1.1f, (float)W / H), m4_camera(v3_make(0, 0.6f, 1.6f), 0.1f, -0.3f)),
                      m4_rotate_x(-1.2f));
        r3d_draw(&r, &p, mesh_v, GN * GN, mesh_i, (GN - 1) * (GN - 1) * 6, chk, R3D_CULL_NONE);
        uint32_t h = 2166136261u;
        for (int i = 0; i < W * H; i++) {
            h = (h ^ pix[i]) * 16777619u;
        }
        printf("그림 해시: %08x (삼각형 %u개 중 %u개, 점 %llu개)\n", h, r.tris_in, r.tris_drawn,
               (unsigned long long)r.pixels);
        r.fog_near = r.fog_far = 0;
        r3d_tex_free(chk);
    }

    if (bench) {
        /* many textured, lit triangles across a 320x240 picture */
        static uint32_t big[320 * 240];
        r3d b;
        r3d_init(&b, big, 320, 240, 320);
        r3d_tex *t = r3d_tex_new(6, 6);
        for (int i = 0; i < 64 * 64; i++) t->mip[0][i] = (uint32_t)i * 2654435761u >> 8;
        r3d_tex_mipmap(t);
        make_mesh(1.4f, 0, 1.2f);
        m4 p = m4_mul(m4_perspective(1.2f, 4.0f / 3), m4_camera(v3_make(0, 0, 2), 0, 0));
        int frames = 200;
        struct timespec t0, t1;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        for (int f = 0; f < frames; f++) {
            r3d_clear(&b, 0);
            m4 m = m4_mul(p, m4_rotate_z(f * 0.01f));
            for (int k = 0; k < 4; k++) {
                m4 mk = m4_mul(m, m4_translate(0, 0, -k * 0.5f));
                r3d_draw(&b, &mk, mesh_v, GN * GN, mesh_i, (GN - 1) * (GN - 1) * 6, t, R3D_CULL_NONE);
            }
        }
        clock_gettime(CLOCK_MONOTONIC, &t1);
        double ms = ((t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6) / frames;
        printf("속도: 320x240, 한 장에 삼각형 %u개, 점 %llu개 → %.2f ms (초당 %.0f장)\n", b.tris_in,
               (unsigned long long)b.pixels, ms, 1000 / ms);
        r3d_tex_free(t);
        r3d_free(&b);
    }

    r3d_free(&r);
    printf("통과 %d개, 실패 %d개\n", passes, failures);
    return failures ? 1 : 0;
}
