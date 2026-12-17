"""
mesagl.py: Mesa's software OpenGL (llvmpipe) through GLX, for checking
Ditto's GLSL against a reference.  Needs an X server: run under
xvfb-run with LIBGL_ALWAYS_SOFTWARE=1.

    gl = MesaGL(width, height)
    ok, log = gl.compile(stage, source)        # stage 'v' or 'f'
    pixels = gl.draw(vs, fs, uniforms, ...)    # see draw()

SPDX-License-Identifier: MIT
"""
import ctypes as C

GL_VERTEX_SHADER, GL_FRAGMENT_SHADER = 0x8B31, 0x8B30
GL_COMPILE_STATUS, GL_LINK_STATUS, GL_INFO_LOG_LENGTH = 0x8B81, 0x8B82, 0x8B84


class MesaGL:
    def __init__(self, w=64, h=64):
        self.X = C.CDLL('libX11.so.6')
        self.GL = C.CDLL('libGL.so.1')
        X, GL = self.X, self.GL
        X.XOpenDisplay.restype = C.c_void_p
        self.d = d = C.c_void_p(X.XOpenDisplay(None))
        if not d.value:
            raise RuntimeError('no X display (run under xvfb-run)')
        GL.glXChooseVisual.restype = C.c_void_p
        attrs = (C.c_int * 12)(4, 8, 1, 9, 1, 10, 1, 11, 1, 12, 24, 0)  # RGBA, r g b a 1+, depth 24
        attrs = (C.c_int * 10)(4, 8, 8, 9, 8, 10, 8, 12, 24, 0)
        vi = C.c_void_p(GL.glXChooseVisual(d, X.XDefaultScreen(d), attrs))
        GL.glXCreateContext.restype = C.c_void_p
        self.ctx = C.c_void_p(GL.glXCreateContext(d, vi, None, 1))
        X.XDefaultRootWindow.restype = C.c_ulong
        X.XCreatePixmap.restype = C.c_ulong
        pm = X.XCreatePixmap(d, C.c_ulong(X.XDefaultRootWindow(d)), w, h, 24)
        GL.glXCreateGLXPixmap.restype = C.c_ulong
        self.gp = GL.glXCreateGLXPixmap(d, vi, C.c_ulong(pm))
        if not GL.glXMakeCurrent(d, C.c_ulong(self.gp), self.ctx):
            raise RuntimeError('glXMakeCurrent failed')
        self.w, self.h = w, h
        GL.glGetString.restype = C.c_char_p
        GL.glXGetProcAddress.restype = C.c_void_p
        self.fn = {}

    def proc(self, name, res, *args):
        if name not in self.fn:
            p = self.GL.glXGetProcAddress(name.encode())
            self.fn[name] = C.CFUNCTYPE(res, *args)(p)
        return self.fn[name]

    def _log(self, obj, prog):
        get = self.proc('glGetProgramiv' if prog else 'glGetShaderiv', None, C.c_uint, C.c_uint, C.POINTER(C.c_int))
        info = self.proc('glGetProgramInfoLog' if prog else 'glGetShaderInfoLog', None,
                         C.c_uint, C.c_int, C.POINTER(C.c_int), C.c_char_p)
        n = C.c_int(0)
        get(obj, GL_INFO_LOG_LENGTH, C.byref(n))
        buf = C.create_string_buffer(max(n.value, 1) + 1)
        info(obj, len(buf), None, buf)
        return buf.value.decode(errors='replace')

    def shader(self, stage, src):
        create = self.proc('glCreateShader', C.c_uint, C.c_uint)
        source = self.proc('glShaderSource', None, C.c_uint, C.c_int, C.POINTER(C.c_char_p), C.c_void_p)
        comp = self.proc('glCompileShader', None, C.c_uint)
        get = self.proc('glGetShaderiv', None, C.c_uint, C.c_uint, C.POINTER(C.c_int))
        s = create(GL_VERTEX_SHADER if stage == 'v' else GL_FRAGMENT_SHADER)
        arr = (C.c_char_p * 1)(src.encode())
        source(s, 1, arr, None)
        comp(s)
        ok = C.c_int(0)
        get(s, GL_COMPILE_STATUS, C.byref(ok))
        return s, bool(ok.value), self._log(s, False)

    def compile(self, stage, src):
        s, ok, log = self.shader(stage, src)
        self.proc('glDeleteShader', None, C.c_uint)(s)
        return ok, log

    def program(self, vs, fs, attribs=()):
        sv, okv, logv = self.shader('v', vs)
        sf, okf, logf = self.shader('f', fs)
        if not (okv and okf):
            raise RuntimeError('compile: ' + logv + logf)
        create = self.proc('glCreateProgram', C.c_uint)
        attach = self.proc('glAttachShader', None, C.c_uint, C.c_uint)
        link = self.proc('glLinkProgram', None, C.c_uint)
        bind = self.proc('glBindAttribLocation', None, C.c_uint, C.c_uint, C.c_char_p)
        get = self.proc('glGetProgramiv', None, C.c_uint, C.c_uint, C.POINTER(C.c_int))
        p = create()
        attach(p, sv)
        attach(p, sf)
        for i, name in enumerate(attribs):
            bind(p, i + 1, name.encode())
        link(p)
        ok = C.c_int(0)
        get(p, GL_LINK_STATUS, C.byref(ok))
        if not ok.value:
            raise RuntimeError('link: ' + self._log(p, True))
        return p

    # ---- drawing one triangle into a float framebuffer ----

    def draw(self, vs, fs, attrs=(), uniforms=(), textures=(), clear=(0.25, 0.5, 0.75, 0.125)):
        """attrs: (name, comps, 3*comps floats); uniforms: (name, floats);
        textures: (unit, w, h, linear, w*h*4 floats).  Returns w*h*4 floats,
        bottom row first."""
        GL = self.GL
        c_uint_p = C.POINTER(C.c_uint)
        names = [a[0] for a in attrs]
        p = self.program(vs, fs, names)
        if not hasattr(self, 'fbo'):
            gen_fb = self.proc('glGenFramebuffers', None, C.c_int, c_uint_p)
            bind_fb = self.proc('glBindFramebuffer', None, C.c_uint, C.c_uint)
            fb_tex = self.proc('glFramebufferTexture2D', None, C.c_uint, C.c_uint, C.c_uint, C.c_uint, C.c_int)
            fb, t = C.c_uint(0), C.c_uint(0)
            gen_fb(1, C.byref(fb))
            GL.glGenTextures(1, C.byref(t))
            GL.glBindTexture(0x0DE1, t)
            GL.glTexImage2D(0x0DE1, 0, 0x8814, self.w, self.h, 0, 0x1908, 0x1406, None)  # RGBA32F
            GL.glTexParameteri(0x0DE1, 0x2801, 0x2600)
            GL.glTexParameteri(0x0DE1, 0x2800, 0x2600)
            bind_fb(0x8D40, fb)
            fb_tex(0x8D40, 0x8CE0, 0x0DE1, t, 0)
            self.fbo = fb
        use = self.proc('glUseProgram', None, C.c_uint)
        use(p)
        GL.glViewport(0, 0, self.w, self.h)
        GL.glClearColor(C.c_float(clear[0]), C.c_float(clear[1]), C.c_float(clear[2]), C.c_float(clear[3]))
        GL.glClear(0x4000)
        active = self.proc('glActiveTexture', None, C.c_uint)
        keep = []
        for unit, w, h, linear, px in textures:
            active(0x84C0 + unit)
            t = C.c_uint(0)
            GL.glGenTextures(1, C.byref(t))
            GL.glBindTexture(0x0DE1, t)
            arr = (C.c_float * len(px))(*px)
            keep.append(arr)
            GL.glTexImage2D(0x0DE1, 0, 0x8814, w, h, 0, 0x1908, 0x1406, arr)
            f = 0x2601 if linear else 0x2600
            GL.glTexParameteri(0x0DE1, 0x2801, f)
            GL.glTexParameteri(0x0DE1, 0x2800, f)
            GL.glTexParameteri(0x0DE1, 0x2802, 0x2901)
            GL.glTexParameteri(0x0DE1, 0x2803, 0x2901)
        active(0x84C0)
        # uniforms by their declared type
        getu = self.proc('glGetProgramiv', None, C.c_uint, C.c_uint, C.POINTER(C.c_int))
        info = self.proc('glGetActiveUniform', None, C.c_uint, C.c_uint, C.c_int, C.POINTER(C.c_int),
                         C.POINTER(C.c_int), c_uint_p, C.c_char_p)
        loc_of = self.proc('glGetUniformLocation', C.c_int, C.c_uint, C.c_char_p)
        n = C.c_int(0)
        getu(p, 0x8B86, C.byref(n))   # ACTIVE_UNIFORMS
        types = {}
        for i in range(n.value):
            buf = C.create_string_buffer(256)
            size, ty = C.c_int(0), C.c_uint(0)
            info(p, i, 256, None, C.byref(size), C.byref(ty), buf)
            nm = buf.value.decode()
            types[nm] = ty.value
            if nm.endswith('[0]'):
                types[nm[:-3]] = ty.value
        fv = {1: 'glUniform1fv', 2: 'glUniform2fv', 3: 'glUniform3fv', 4: 'glUniform4fv'}
        iv = {1: 'glUniform1iv', 2: 'glUniform2iv', 3: 'glUniform3iv', 4: 'glUniform4iv'}
        shape = {0x1406: (fv, 1), 0x8B50: (fv, 2), 0x8B51: (fv, 3), 0x8B52: (fv, 4),
                 0x1404: (iv, 1), 0x8B53: (iv, 2), 0x8B54: (iv, 3), 0x8B55: (iv, 4),
                 0x8B56: (iv, 1), 0x8B57: (iv, 2), 0x8B58: (iv, 3), 0x8B59: (iv, 4),
                 0x8B5D: (iv, 1), 0x8B5E: (iv, 1), 0x8B5F: (iv, 1), 0x8B60: (iv, 1),
                 0x8B61: (iv, 1), 0x8B62: (iv, 1)}
        mats = {0x8B5A: ('glUniformMatrix2fv', 4), 0x8B5B: ('glUniformMatrix3fv', 9),
                0x8B5C: ('glUniformMatrix4fv', 16)}
        for name, vals in uniforms:
            loc = loc_of(p, name.encode())
            base = name.split('[')[0] if name.endswith(']') and '.' not in name else name
            ty = types.get(name, types.get(base))
            if loc < 0 or ty is None:
                continue
            if ty in mats:
                fn, k = mats[ty]
                f = self.proc(fn, None, C.c_int, C.c_int, C.c_ubyte, C.POINTER(C.c_float))
                f(loc, len(vals) // k, 0, (C.c_float * len(vals))(*vals))
            else:
                tab, k = shape[ty]
                if tab is fv:
                    f = self.proc(tab[k], None, C.c_int, C.c_int, C.POINTER(C.c_float))
                    f(loc, len(vals) // k, (C.c_float * len(vals))(*vals))
                else:
                    f = self.proc(tab[k], None, C.c_int, C.c_int, C.POINTER(C.c_int))
                    f(loc, len(vals) // k, (C.c_int * len(vals))(*[int(v) for v in vals]))
        ptr = self.proc('glVertexAttribPointer', None, C.c_uint, C.c_int, C.c_uint, C.c_ubyte, C.c_int, C.c_void_p)
        en = self.proc('glEnableVertexAttribArray', None, C.c_uint)
        dis = self.proc('glDisableVertexAttribArray', None, C.c_uint)
        for i, (name, comps, vals) in enumerate(attrs):
            arr = (C.c_float * len(vals))(*vals)
            keep.append(arr)
            ptr(i + 1, comps, 0x1406, 0, 0, C.cast(arr, C.c_void_p))
            en(i + 1)
        GL.glDrawArrays(4, 0, 3)
        for i in range(len(attrs)):
            dis(i + 1)
        out = (C.c_float * (self.w * self.h * 4))()
        GL.glReadPixels(0, 0, self.w, self.h, 0x1908, 0x1406, out)
        use(0)
        self.proc('glDeleteProgram', None, C.c_uint)(p)
        for unit, *_ in textures:
            pass
        return list(out)
