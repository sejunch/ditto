# hanlang for Ditto

[hanlang](https://github.com/sejunch/hanlang) (한랭) is Ditto's scripting
language: a Korean-language programming language whose compiler, `hanc`,
is written in hanlang itself.  Ditto builds it from source with its own
toolchain (das, dld, ditto-link and musl) and ships it in the image:

| In Ditto | What it is |
|---|---|
| `/bin/hanc` | the compiler: `hanc 파일.han -o 프로그램` |
| `/bin/han` | compile and run in one step: `han 파일.han [인자...]` (user/tc/han.c) |
| `/lib/hanlang/runtime*.s` | the runtime, with its C part compiled for musl |
| `/lib/hanlang/*.han` | the standard library (`"목록.han"을 불러오다.`) |

`make` builds it when the source is at `../ext/hanlang` or `../hanlang`,
or wherever `HANLANG=` points; without the source Ditto is built without
hanlang.  The upstream source is never changed: `build.sh` copies it and
patches the copy.

## How it is built (`build.sh`)

1. Copy the source and apply the two patches below.
2. Build a hanc for the build machine from upstream's bootstrap assembly,
   with das and dld (the build machine's GNU as may be too old for it).
3. Make the runtime for musl: the hanlang part with that hanc, the C part
   (threads, the debugger link, the sound and GPU stand-ins) with
   `musl-gcc -S`.
4. Compile the patched compiler with itself and link it with ditto-link.
5. Check the fixed point: the new hanc compiles itself to the same
   assembly.

## Patches

- `hanc-link.patch`: hanc linked its programs with `gcc -no-pie`.  It now
  links with `$HANC_LINK` when set, else `/bin/ditto-link` when that
  exists (in Ditto), else gcc as before.
- `runtime-musl.patch`: the regular-expression code read `regmatch_t` as
  two 32-bit ints, which is glibc's layout.  In musl it is two `long`s, so
  matches came out wrong or crashed.  The runtime now reads 8-byte fields.

`glibc-compat.c` only lets upstream's bootstrap assembly (made by a glibc
gcc, which calls `__isoc23_strtoll`) link against musl, for step 2.
musl has no adaptive mutexes, so `thread.c` is compiled with
`PTHREAD_MUTEX_ADAPTIVE_NP` as a plain mutex, which behaves the same.

## Tests

- `make test T=hanlang` runs in Ditto: compiling and running programs,
  `han`, Korean error messages, 18 of hanlang's own example and test
  programs against the output its suite expects, and the compiler
  rebuilding itself inside Ditto to the same assembly.
- `make check-hanlang` runs hanlang's whole suite (393 checks) on the build
  machine with Ditto's toolchain.  Six results differ for the reasons in
  `known-differences` (musl's `rand()` and `regerror()` text, no static
  libcurl or ALSA, and the patched compiler no longer matching upstream's
  bootstrap); anything else fails the check.

Windows (`창`, X11) and GPU programs don't run in Ditto yet: the window
runtime is left out, and the GPU part is the "no device" stand-in.
