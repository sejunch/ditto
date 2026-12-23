# Quake III Arena 엔진(ioquake3) + OpenArena on Ditto

1999년 id Software의 **Quake III Arena** 엔진을 이어서 관리하는
[ioquake3](https://github.com/ioquake/ioq3)를 64비트 윈도우 .exe로 빌드하고,
자유 게임 [OpenArena](http://openarena.ws)의 데이터와 게임 코드로 Ditto의
윈도우 실행기 `winrun` 위에서 돌리려는 포트입니다. GLQuake 포트
([`ports/quake`](../quake/README.md))와 같은 방식입니다: 윈도우 SDK도
MSVC도 없이 clang과 Ditto의 헤더(`ports/sdk`)로 빌드하고, 가져오기
라이브러리는 winrun이 내놓는 함수 목록에서 만듭니다.

## 지금 상태

| 단계 | 상태 |
|---|---|
| 엔진 `ioquake3.exe` 빌드 | 됨. 엔진 120개 파일 + JPEG·zlib + `sdl_ditto.c`, 1.3MB |
| 게임 모듈 3개(DLL) 빌드 | 됨. `qagamex86_64.dll`, `cgamex86_64.dll`, `uix86_64.dll` |
| 이 컴퓨터의 winrun | **됨.** 메뉴, 맵, 봇 3명과 자유 대전, 데모 녹화와 재생(아래 "속도"), 엔진의 스크린샷 |
| Ditto 안 (직렬 콘솔) | **됨.** 같은 데모가 끝까지, 호스트와 같은 장 수로 재생됨(320x240에서 초당 약 8장, KVM 없는 QEMU) |
| Ditto의 창 시스템 | **됨.** 터미널에서 띄우면 자기 창을 열고 맵을 그림. 키보드와 마우스로 돌고 걸음 |

![Ditto의 창 시스템에서 도는 ioquake3와 OpenArena](../../docs/img/openarena-ditto.png)

*Ditto의 터미널에서 `winrun ioquake3.exe ... +map oasago2`로 띄운 Quake III
엔진(윈도우용 .exe 그대로)과 OpenArena. 그림은 winrun의 OpenGL이 CPU로
그립니다.*

![winrun에서 찍은 게임 화면](../../docs/img/openarena-winrun.png)

*봇 셋과 하는 자유 대전, 640x480. 엔진의 `screenshot` 명령이
`glReadPixels`로 읽어 저장한 그림입니다.*

### 속도

같은 데모(697장, 봇 셋과 대전)를 `timedemo`로 잰 값입니다. 녹화마다 장면이
달라 몇 장씩 차이가 납니다.

| 어디서 | 320x240 | 640x480 |
|---|---|---|
| 이 컴퓨터의 winrun, 처음 | 초당 52장 | 초당 18장 |
| 블렌딩을 빠른 길로 (한 코어) | | 초당 23장 |
| 삼각형을 4코어로 나눠 그리기 | 초당 65장 | 초당 55장 |
| 그리기를 비동기로, 삼각형 준비도 나눠서 (4코어) | 초당 115~140장 | |
| QEMU 안의 Ditto (CPU 하나) | 초당 약 3~8장 | |
| QEMU 안의 Ditto (CPU 넷, `make check-q3 CPUS=4`) | 초당 10.8장 (같은 데모를 CPU 하나로 3.5장) | |

시간의 95%가 OpenGL 그리기였습니다. Quake III는 라이트맵을 곱하는
`DST_COLOR/ZERO` 같은 블렌딩을 많이 쓰는데, 이것들이 정확한 길로 빠져 있었습니다.
블렌드 계수의 모든 짝을 빠른 길에 넣고, 삼각형을 CPU 여러 개로 나눠 그리게
했습니다. 그다음에는 GPU의 명령 버퍼처럼 큐 두 개를 번갈아 써서 게임이 다음
삼각형들을 만드는 동안 다른 CPU들이 앞의 것을 준비하고 그리게 했습니다(그림은
스레드 수와 상관없이 비트 단위로 같음, [docs/windows.md](../../docs/windows.md)).
QEMU는 KVM 없이 명령을 번역해 돌리므로(TCG) Ditto 안의 숫자는 실제 PC보다 훨씬
느립니다. 같은 데모끼리만 비교하세요.

### 검사 (`make check-q3`)

```sh
make check-q3 Q3_GAME=DIR     # DIR 안에 baseoa/ (ports/ioq3/data.sh가 만듦)
```

[`tools/q3test.c`](../../tools/q3test.c)가 하는 일:

1. **이 컴퓨터, winrun**: oasago2 맵에서 봇 셋(Sarge, Angelyss, Grism)과
   자유 대전을 열고, 셋이 게임에 들어오는지 보고, 그 게임을 데모로 녹화합니다.
   그 데모를 timedemo로 끝까지 재생하고 속도를 적습니다. 640x480에서 엔진의
   스크린샷을 찍어 맵이 그려졌는지(색 수) 봅니다. 이때 `fs_debug`로 엔진이 연
   파일을 모두 적어 둡니다.
2. **Ditto, 직렬 콘솔**: 1에서 연 파일(약 700개, 52MB)과 .exe, DLL, 데모를
   ext4 디스크에 담아 Ditto에서 같은 데모를 재생하고, 장 수가 호스트와 같은지
   봅니다. `CPUS=4`처럼 CPU를 여럿 주면 같은 데모를 CPU 하나로도 재생해, 여럿일
   때가 1.5배 넘게 빠른지 봅니다. 이때 QEMU에 출력을 WAV 파일로 녹음하는
   AC'97 사운드 카드를 붙여, 게임 소리(총소리, 발소리, 아이템)가 실제로
   녹음됐는지도 봅니다([docs/sound.md](../../docs/sound.md)).
3. **Ditto의 화면**: 창 시스템의 터미널에서 ioquake3를 띄워, 창이 열리고 맵이
   그려지는지 화면을 읽어 봅니다. 그다음 QEMU로 키와 마우스를 넣어 왼쪽
   화살표와 마우스로 시점이 돌고, 위 화살표로 앞으로 걷는지 봅니다(하늘과
   불빛이 저절로 움직이므로, 입력 없이 같은 시간 동안 바뀌는 양과 견줌).

데이터에 들어 있는 OpenArena 데모(`flyby_*.dm_70`, `demo088-test1.dm_71`)는
쓰지 않습니다. 앞의 것은 이 엔진이 읽지 않는 프로토콜 70이고, 뒤의 것은 다른
판의 게임 코드로 녹화되어 이 게임 코드로는 아이템 번호가 맞지 않습니다
(`CG_RegisterItemVisuals: itemNum 100 out of range`). 그래서 검사가 그때그때
직접 녹화합니다.

### 처음 실행하며 고친 것

- **winrun의 OpenGL**: 하늘처럼 텍스처 좌표가 무한대(또는 NaN)가 되는 면에서
  빠른 경로가 밉맵 층 번호를 `(int)lod`로 먼저 바꿔 `INT_MIN`층을 읽고
  죽었습니다. 실수로 먼저 비교하도록 고치고 `glcheck`에 그런 삼각형을
  넣었습니다.
- OpenArena 데이터의 `botfiles/syn.c` 229번째 줄에 괄호가 하나 빠져 있어 봇
  라이브러리가 경고를 냅니다(`expected ), found ,`). 데이터 쪽 문제라 고치지
  않았고, 봇은 그대로 잘 돕니다.

## 무엇으로 만드나

| | |
|---|---|
| 엔진 | ioquake3 커밋 `2d3151f6` (2026-12-15). GPL 2판 이상 |
| 렌더러 | ioquake3의 OpenGL 1 렌더러(`renderergl1`)를 엔진 안에 넣음. winrun의 OpenGL 1.5가 그림 |
| 게임 코드 | [OpenArena gamecode](https://github.com/OpenArena/gamecode) 커밋 `5478aad2`. 규칙·봇·HUD·메뉴. GPL 2판 이상 |
| 게임 데이터 | OpenArena 0.8.x 데이터(맵 67개, 모델, 텍스처, 소리, 음악, 데모). OpenArena 저장소의 GitHub 미러에서 받음 |
| 쓰는 윈도우 기능 | msvcrt 86개, user32 32개, kernel32 25개, wsock32 22개, winmm 10개, advapi32 7개, gdi32 3개, opengl32 4개(나머지 GL 함수는 실행 중에 `wglGetProcAddress`로), shell32 2개, psapi 1개 |

## SDL 2 대신 `sdl_ditto.c`

ioquake3는 창·입력·소리를 SDL 2로 다룹니다. SDL 라이브러리를 통째로 옮기는
대신, ioquake3가 실제로 부르는 SDL 함수 약 90개만 Win32 위에 새로 짰습니다
(MIT). 구조체와 상수는 ioquake3가 함께 들고 있는 SDL 2.32.8 헤더의 것을 그대로
씁니다.

- **창과 OpenGL**: `CreateWindowExA`와 창 프로시저, `ChoosePixelFormat`,
  `wglCreateContext`, `SwapBuffers`. 엔진은 모든 GL 함수를
  `SDL_GL_GetProcAddress`로 찾으므로, `wglGetProcAddress`가 못 찾으면
  `opengl32.dll`에서 `GetProcAddress`로 찾음.
- **키보드**: 가상 키 → USB 스캔 코드 → SDL 키 코드(미국 배열). 확장 키
  비트로 키패드와 화살표를 가름. `WM_CHAR`의 UTF-16(서로게이트 쌍 포함)을
  UTF-8 `SDL_TEXTINPUT`으로.
- **마우스 보기**: SDL의 상대 모드처럼, 매 프레임 커서가 창 가운데에서 움직인
  거리를 보내고 가운데로 되돌림(GLQuake와 같은 방식).
- **소리**: `SDL_OpenAudioDevice`의 콜백을 따로 도는 스레드가 불러서
  `waveOut` 버퍼 4개에 채움. `SDL_LockAudioDevice`는 임계 구역. Ditto에
  사운드 카드가 있으면 winmm이 그대로 `/dev/dsp`로 보내 소리가 납니다.
- **게임 모듈**: `SDL_LoadObject`/`SDL_LoadFunction`을 `LoadLibraryA`/
  `GetProcAddress`로.
- **없는 것**: 조이스틱·게임패드(0개로 보고), 하드웨어 감마(실패로 보고하면
  엔진이 텍스처를 밝게 해서 맞춤), 소리 녹음, 수직 동기.

## 게임 코드를 DLL로 빌드하는 이유

Quake III의 게임 코드는 보통 QVM(가상 머신 바이트코드)으로 만들어 pk3에
넣지만, QVM을 만드는 도구(q3lcc, q3asm)는 이 빌드에 포함하지 않았습니다.
대신 ioquake3가 원래 지원하는 "네이티브 모듈" 방식으로, OpenArena 게임
코드를 64비트 윈도우 DLL로 빌드합니다(`dllEntry`, `vmMain` 내보내기).
실행할 때 `+set vm_game 0 +set vm_cgame 0 +set vm_ui 0`을 줍니다.

`oa-gamecode-ditto.patch`(3개 파일, GPL)는:

- `q_platform.h`: 64비트 윈도우(clang, `x86_64-pc-windows-msvc`) 항목 추가.
  원래는 32비트 MinGW만 알았음.
- `q_shared.h`: clang일 때는 MSVC용 `__int8` 형 정의 대신 `stdint.h`.
- `ui/ui_syscalls.c`: `dllEntry`의 시스템 호출 포인터가 `long`이었음.
  64비트 윈도우에서 `long`은 32비트라 포인터가 잘림 → `intptr_t`.

## Ditto 쪽에 더한 것

- `ports/sdk/include`: `winsock2.h`, `ws2tcpip.h`(IPv6, `getaddrinfo`),
  `assert.h`, `signal.h`, `intrin.h`, `process.h`, `conio.h`, `wincrypt.h`,
  `shlobj.h`, `psapi.h`, `lmcons.h` 등 17개 새 헤더와, `math.h`(float 함수,
  `isnan` 등), `stdio.h`(`snprintf` 등), `io.h`(`_findfirst`), `windows.h`
  (레지스트리, 클립보드) 보강.
- winrun: `GetUserNameA`, 레지스트리 `RegOpenKeyExA/W`·`RegQueryValueExA/W`·
  `RegCloseKey`(Ditto에는 레지스트리가 없으므로 "키 없음"으로 답해 프로그램이
  기본값을 씀), `CryptAcquireContextA/W`·`CryptGenRandom`·`CryptReleaseContext`
  (커널 난수), `SHGetFolderPathA`(APPDATA 등), `ShellExecuteA/W`(연결 프로그램
  없음으로 답함), `EnumProcesses`(`/proc`의 프로세스 번호), psapi.dll.
- `tools/mkimports.c`: advapi32·shell32·psapi를 알게 하고, 한 파일 안의
  `static` 함수(예: ioquake3 허프만 코드의 `send`)를 같은 이름의 윈도우 함수로
  착각하지 않게 고침.

## 빌드

```sh
make build/user/w64/winrun build/host/mkimports
sh ports/ioq3/build.sh build/ioq3          # ioquake3와 게임 코드를 받아 빌드
sh ports/ioq3/data.sh build/ioq3           # OpenArena 데이터(약 0.8GB)
```

필요한 것: git, patch, clang, lld-link, llvm-nm, llvm-dlltool.

## 실행

```sh
cd build/ioq3
winrun ioquake3.exe +set fs_basepath . +set fs_homepath . \
    +set com_basegame baseoa +set com_standalone 1 \
    +set vm_game 0 +set vm_cgame 0 +set vm_ui 0 +set s_useOpenAL 0
```

창 안에서 바로 맵을 열려면 `+map oasago2`, 봇을 넣으려면 게임 콘솔(`~`)에서
`addbot sarge 3`처럼 씁니다. 화면 크기는 `+set r_mode -1 +set r_customwidth 640
+set r_customheight 480`. 프로토콜 71(ioquake3, OpenArena 0.8.8과 같음)로
녹화한 데모는 `+demo 이름`으로 재생됩니다.

