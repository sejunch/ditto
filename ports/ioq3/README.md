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
| 호스트의 winrun에서 실행 | **아직 안 함.** 작업 환경의 자동 검사기가 이 실행을 막아서, 마왕님 확인을 기다리는 중 |
| Ditto 안에서 실행 | 호스트 실행 다음 |

실행해 보기 전이라 "돈다"고 말할 수 없습니다. 아래는 빌드가 끝난 것까지의
설명입니다.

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
  `waveOut` 버퍼 4개에 채움. `SDL_LockAudioDevice`는 임계 구역.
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
- `ports/quake/mkimports.py`: advapi32·shell32·psapi를 알게 하고, 한 파일 안의
  `static` 함수(예: ioquake3 허프만 코드의 `send`)를 같은 이름의 윈도우 함수로
  착각하지 않게 고침.

## 빌드

```sh
make build/user/w64/winrun
sh ports/ioq3/build.sh build/ioq3          # ioquake3와 게임 코드를 받아 빌드
sh ports/ioq3/data.sh build/ioq3           # OpenArena 데이터(약 1.2GB)
```

필요한 것: git, patch, python3, clang, lld-link, llvm-nm, llvm-dlltool.

## 실행 (확인 후)

```sh
cd build/ioq3
winrun ioquake3.exe +set fs_basepath . +set fs_homepath . \
    +set com_basegame baseoa +set com_standalone 1 \
    +set vm_game 0 +set vm_cgame 0 +set vm_ui 0 +set s_useOpenAL 0
```
