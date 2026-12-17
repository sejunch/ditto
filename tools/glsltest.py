#!/usr/bin/env python3
"""
glsltest.py: draws the same GLSL programs with gl.c's compiler (glslrun,
built for the host) and with Mesa's llvmpipe, and compares every pixel.

    LIBGL_ALWAYS_SOFTWARE=1 xvfb-run -a python3 tools/glsltest.py GLSLRUN [NAME...]

Each case is one triangle covering the whole picture; uv runs 0..1 over
it.  The exit status is 0 when every case matches.

SPDX-License-Identifier: MIT
"""
import math
import os
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mesagl import MesaGL  # noqa: E402

W, H = 32, 32

VS = """
attribute vec4 pos;
attribute vec2 uv;
varying vec2 v;
void main() { v = uv; gl_Position = pos; }
"""

ATTRS = [('pos', 4, [-1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1]),
         ('uv', 2, [0, 0, 2, 0, 0, 2])]


def checker(w, h):
    px = []
    for y in range(h):
        for x in range(w):
            px += [x / (w - 1), y / (h - 1), ((x ^ y) & 1) * 1.0, 0.5 + 0.5 * math.sin(x + y)]
    return px


CASES = {}


def case(name, fs, uniforms=(), textures=(), vs=VS, attrs=ATTRS):
    CASES[name] = dict(vs=vs, fs=fs, uniforms=list(uniforms), textures=list(textures), attrs=attrs)


case('flat', "void main() { gl_FragColor = vec4(0.25, 0.5, 0.75, 1.0); }")
case('varying', "varying vec2 v; void main() { gl_FragColor = vec4(v, v.x * v.y, 1.0); }")
case('swizzle', """varying vec2 v;
void main() { vec4 a = vec4(v, 1.0 - v); a.wx = a.yz; vec3 b = a.zyx; b.yz *= 0.5;
  gl_FragColor = vec4(b, a.w); }""")
case('math', """varying vec2 v;
void main() { float x = v.x * 6.0 - 3.0, y = v.y * 2.0 - 1.0;
  gl_FragColor = vec4(sin(x) * 0.5 + 0.5, cos(y * 3.0), fract(x * 1.7) + abs(y),
                      clamp(exp2(y) - log(v.x + 0.5), -1.0, 2.0)); }""")
case('builtins', """varying vec2 v;
void main() { vec3 n = normalize(vec3(v - 0.5, 0.3)); vec3 r = reflect(vec3(0.0, 0.0, -1.0), n);
  float s = smoothstep(0.2, 0.8, v.x) + step(0.5, v.y);
  gl_FragColor = vec4(r.xy, s, mix(length(n), distance(v, vec2(0.3)), 0.25) + dot(n, r)); }""")
case('matrix', """varying vec2 v; uniform mat4 m; uniform mat3 n;
void main() { vec4 p = m * vec4(v, 0.5, 1.0); vec3 q = vec3(v, 1.0) * n;
  mat2 t = mat2(v.x, v.y, -v.y, v.x); vec2 r = t * vec2(0.3, 0.7);
  gl_FragColor = vec4(p.x + q.y, p.y * q.z, r); }""",
     uniforms=[('m', [1, .2, 0, 0, -.3, .9, 0, 0, 0, 0, 1, 0, .1, .2, 0, 1]),
               ('n', [.5, .1, 0, .2, .7, .1, 0, .3, 1])])
case('if', """varying vec2 v;
void main() { vec4 c = vec4(0.0);
  if (v.x > 0.5) { c.r = 1.0; if (v.y < 0.3) c.g = 0.5; else c.b = v.y; }
  else c = vec4(v, 0.2, 1.0);
  gl_FragColor = c; }""")
case('loop_unrolled', """varying vec2 v;
void main() { float s = 0.0; for (int i = 0; i < 8; i++) s += v.x * float(i) * 0.03;
  vec4 c = vec4(s); for (int k = 3; k > 0; --k) c.g -= 0.1 * float(k) * v.y;
  gl_FragColor = c; }""")
case('loop_dynamic', """varying vec2 v; uniform int n;
void main() { float s = 0.0; int i = 0;
  while (float(i) < v.x * 10.0) { s += 0.05; i++; }
  for (int k = 0; k < n; k++) s += v.y * 0.1;
  gl_FragColor = vec4(s, float(i) * 0.1, 0.0, 1.0); }""", uniforms=[('n', [3])])
case('break_continue', """varying vec2 v;
void main() { float s = 0.0;
  for (int i = 0; i < 20; i++) {
    if (float(i) > v.x * 20.0) break;
    if (i - (i / 2) * 2 == 1) continue;
    s += 0.04;
  }
  int j = 0; float t = 0.0;
  do { t += v.y; j++; if (t > 1.0) break; } while (j < 10);
  gl_FragColor = vec4(s, t * 0.3, float(j) * 0.1, 1.0); }""")
case('functions', """varying vec2 v;
float sq(float x) { return x * x; }
vec2 f(vec2 a, out float o, inout float io) { o = a.x + a.y; io *= 2.0; return a.yx * 0.5; }
float early(float x) { if (x > 0.5) return 1.0; if (x > 0.25) return 0.5; return x; }
void main() { float o, io = v.y; vec2 r = f(v, o, io);
  gl_FragColor = vec4(sq(r.x) + early(v.x), o * 0.5, io * 0.25, early(v.y)); }""")
case('loop_return', """varying vec2 v;
float find(float x) { for (int i = 0; i < 16; i++) { if (float(i) * 0.0625 >= x) return float(i) * 0.05; } return -1.0; }
float find2(float x) { float k = 0.0; while (true) { k += 0.1; if (k > x) return k; } return 0.0; }
void main() { gl_FragColor = vec4(find(v.x), find2(v.y), find(v.y * 0.5), 1.0); }""")
case('discard', """varying vec2 v;
void main() { if (v.x + v.y > 1.2) discard; gl_FragColor = vec4(v, 0.0, 1.0); }""")
case('arrays', """varying vec2 v; uniform vec4 pal[4]; uniform float w[3];
void main() { float a[5]; for (int i = 0; i < 5; i++) a[i] = float(i) * v.x;
  int k = int(v.y * 4.99); a[k] += 1.0; int j = int(v.x * 3.99);
  vec4 c = pal[j]; float s = a[0] + a[1] + a[2] + a[3] + a[4];
  gl_FragColor = vec4(c.rgb * w[int(v.y * 2.99)], s * 0.1); }""",
     uniforms=[('pal', [1, 0, 0, 1, 0, 1, 0, 1, 0, 0, 1, 1, .5, .5, .5, 1]), ('w', [.2, .6, 1.0])])
case('const_arrays', """#version 120
varying vec2 v;
const float k[4] = float[4](0.1, 0.4, 0.7, 0.9);
void main() { int i = int(v.x * 3.99); vec3 m[2]; m[0] = vec3(v, 0.1); m[1] = vec3(0.5);
  gl_FragColor = vec4(k[i], m[int(v.y * 1.99)].xy, k[3]); }""")
case('structs', """varying vec2 v;
struct L { vec3 color; float power; };
uniform L lights[2];
struct P { vec2 at; L l; };
void main() { P p = P(v, L(vec3(v.x), 0.5)); p.l.power += lights[1].power;
  int i = int(v.x * 1.99);
  gl_FragColor = vec4(lights[i].color * p.l.power, p.at.y); }""",
     uniforms=[('lights[0].color', [1, .5, .25]), ('lights[0].power', [.3]),
               ('lights[1].color', [.2, .4, .8]), ('lights[1].power', [.6])])
case('texture', """varying vec2 v; uniform sampler2D t; uniform sampler2D u;
void main() { vec4 a = texture2D(t, v * 1.5); vec4 b = texture2D(u, v.yx);
  gl_FragColor = a * 0.5 + b * 0.5; }""",
     uniforms=[('t', [0]), ('u', [1])],
     textures=[(0, 8, 8, 0, checker(8, 8)), (1, 4, 4, 1, checker(4, 4))])
case('texture_proj', """varying vec2 v; uniform sampler2D t;
void main() { gl_FragColor = texture2DProj(t, vec3(v, 1.0 + v.x)) + texture2DProj(t, vec4(v.yx, 0.0, 2.0)); }""",
     uniforms=[('t', [0])], textures=[(0, 4, 4, 1, checker(4, 4))])
case('derivatives', """varying vec2 v;
void main() { float f = v.x * v.x * 4.0 + v.y; gl_FragColor = vec4(dFdx(f) * 8.0, dFdy(f) * 8.0, fwidth(v.x * 3.0) * 8.0, 1.0); }""")
case('ternary', """varying vec2 v;
void main() { float a = v.x > 0.5 ? v.y : 1.0 - v.y; int c = 0;
  bool b = v.y > 0.5 && (c++ < 1); float d = (v.x < 0.2 || v.y < 0.2) ? 0.3 : 0.6;
  gl_FragColor = vec4(a, b ? 1.0 : 0.0, float(c), d); }""")
case('globals', """varying vec2 v; float g = 0.25; vec3 acc;
void add(float x) { acc += vec3(x, x * 0.5, g); g += 0.1; }
void main() { acc = vec3(0.0); for (int i = 0; i < 3; i++) add(v.x); if (v.y > 0.5) add(v.y);
  gl_FragColor = vec4(acc * 0.3, g); }""")
case('ints_bools', """varying vec2 v;
void main() { int a = int(v.x * 17.0), b = int(v.y * 5.0) + 1;
  ivec2 p = ivec2(a / b, a - (a / b) * b); bvec3 q = lessThan(vec3(v, 0.5), vec3(0.5));
  gl_FragColor = vec4(float(p.x) * 0.1, float(p.y) * 0.2, any(q) ? 1.0 : 0.0, all(q) ? 1.0 : 0.5); }""")
case('vertex_work', """varying vec4 c; void main() { gl_FragColor = c; }""",
     vs="""attribute vec4 pos; attribute vec2 uv; uniform mat4 mvp; varying vec4 c;
void main() { vec4 p = mvp * pos; float s = 0.0; for (int i = 0; i < 4; i++) s += uv.x * float(i);
  c = vec4(uv, s * 0.1, p.w); gl_Position = p; }""",
     uniforms=[('mvp', [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1])])
case('builtin_vars', """varying vec2 v;
void main() { gl_FragColor = vec4(fract(gl_FragCoord.xy / 8.0), gl_FragCoord.z, gl_FrontFacing ? 1.0 : 0.0); }""")
case('frag_data', """varying vec2 v; void main() { gl_FragData[0] = vec4(v, 0.5, 1.0); }""")
case('nested_loops', """varying vec2 v;
void main() { float s = 0.0;
  for (int i = 0; i < 4; i++) { for (int j = 0; j < 4; j++) { if (j > i) break; s += v.x * 0.05; }
    int k = 0; while (k < i) { k++; if (float(k) > v.y * 4.0) break; s += 0.01; } }
  gl_FragColor = vec4(s, 0.0, 0.0, 1.0); }""")


def spec(c, path):
    with open(path, 'wb') as f:
        f.write(b'size %d %d\n' % (W, H))
        for k in ('vs', 'fs'):
            src = c[k].encode()
            f.write(b'%s %d\n' % (k.encode(), len(src)) + src + b'\n')
        for name, comps, vals in c['attrs']:
            f.write(('attr %s %d %s\n' % (name, comps, ' '.join(map(repr, vals)))).encode())
        for name, vals in c['uniforms']:
            f.write(('uniform %s %d %s\n' % (name, len(vals), ' '.join(map(repr, vals)))).encode())
        for unit, w, h, lin, px in c['textures']:
            f.write(('tex %d %d %d %d %s\n' % (unit, w, h, lin, ' '.join(map(repr, px)))).encode())


def main():
    run = sys.argv[1]
    names = sys.argv[2:] or list(CASES)
    gl = MesaGL(W, H)
    bad = 0
    tmp = tempfile.mkdtemp()
    for name in names:
        c = CASES[name]
        try:
            ref = gl.draw(c['vs'], c['fs'], c['attrs'], c['uniforms'], c['textures'])
        except RuntimeError as e:
            print('%-16s Mesa failed: %s' % (name, e))
            bad += 1
            continue
        sp, out = os.path.join(tmp, name + '.spec'), os.path.join(tmp, name + '.out')
        spec(c, sp)
        r = subprocess.run([run, sp, out], capture_output=True, text=True,
                           env=dict(os.environ, ASAN_OPTIONS='detect_leaks=0'))
        if r.returncode:
            print('%-16s ours failed (%d): %s' % (name, r.returncode, r.stderr.strip()[:2000]))
            bad += 1
            continue
        data = open(out, 'rb').read()
        ours = struct.unpack('%df' % (W * H * 5), data)
        worst, where = 0.0, None
        for i in range(W * H):
            killed = ours[4 * W * H + i] != 0
            for k in range(4):
                a = (0.25, 0.5, 0.75, 0.125)[k] if killed else ours[4 * i + k]
                b = ref[4 * i + k]
                d = abs(a - b) / max(1.0, abs(b))
                if not (d <= worst) or a != a:
                    if d > worst or a != a:
                        worst, where = (d if d == d else 1e9), (i % W, i // W, k, a, b)
        ok = worst <= 2e-3
        bad += not ok
        print('%-16s %s  worst %.2g%s' % (name, 'ok  ' if ok else 'DIFF', worst,
                                          '' if ok else '  at x=%d y=%d c=%d ours %r Mesa %r' % where))
    print('%d of %d differ' % (bad, len(names)))
    sys.exit(1 if bad else 0)


if __name__ == '__main__':
    main()
