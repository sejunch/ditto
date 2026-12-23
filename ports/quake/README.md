# GLQuake on Ditto

id Software가 1997년에 낸 **GLQuake**(퀘이크의 OpenGL판, 윈도우용)를
고치지 않은 윈도우 API 그대로 64비트 .exe로 빌드해서, Ditto의 윈도우
실행기 `winrun` 위에서 돌립니다. 게임은 Ditto 창 시스템 안에 자기 창으로
뜨고, 그림은 winrun의 OpenGL(CPU로 그림)이 그립니다. Wine도, 리눅스판
Quake도 쓰지 않습니다.

![Ditto 창 시스템 안에서 도는 GLQuake](../../docs/img/glquake-ditto.png)

*Ditto(QEMU) 창 시스템의 터미널에서 `winrun glquake.exe`로 띄운 GLQuake.
LibreQuake의 첫 맵과 상태줄.*

| | |
|---|---|
| 엔진 | id Software의 GPL 공개 소스 [id-Software/quake](https://github.com/id-Software/quake) `WinQuake/` (커밋 `bf4ac424`) |
| 빌드 | `clang --target=x86_64-pc-windows-msvc`와 `lld-link`. 윈도우 SDK나 MSVC 없이 Ditto의 헤더(`ports/sdk`)와, winrun이 내놓는 함수 목록으로 만든 가져오기 라이브러리 |
| 게임 데이터 | [LibreQuake](https://github.com/lavenderdotpet/LibreQuake) (BSD-3-Clause)를 소스에서 직접 빌드. 원래 Quake의 `id1/pak0.pak`, `pak1.pak`이 있으면 그것도 그대로 됨 |
| 쓰는 윈도우 기능 | opengl32 53개, kernel32 34개, user32 34개, C 런타임 56개, winmm 10개, wsock32 10개, gdi32 5개 등. 모두 Ditto가 직접 짠 것 |

## 왜 LibreQuake인가

Quake의 엔진 소스는 GPL로 공개됐지만 게임 데이터(맵, 모델, 소리)는 지금도
판매되는 상품이라 자유롭게 쓸 수 없습니다. LibreQuake는 같은 엔진에서
돌아가도록 처음부터 새로 만든 자유 데이터입니다. 대신 요즘 맵 편집기와
컴파일러로 만들어서 1997년 엔진이 받아들이는 한계를 여러 곳에서 넘습니다.
그래서 이 포트는 엔진을 그 한계까지 넓혔습니다(아래 "고친 것").

## 고친 것 (`glquake-ditto.patch`, 38개 파일)

패치는 GPL 2판 이상으로 원래 소스와 같은 조건입니다. 고친 곳마다
`Ditto port` 주석이 있습니다.

- **64비트로 옮기기.** 원래 소스는 32비트 Visual C++ 4/5용이라 포인터를
  `int`에 담는 곳이 많습니다.
  - QuakeC 문자열(`string_t`)을 포인터 차이 대신 문자열 블록 안의 위치로
    다루고, 블록 밖 문자열은 표에 넣어 음수 번호로 가리킴(`PR_GetString`,
    `PR_SetEngineString`).
  - `mciSendCommand`와 창 프로시저 인자를 `DWORD` 대신 `DWORD_PTR`로.
  - 정의보다 먼저 불리는 함수 29개를 선언(`ditto_port.h`). C99 컴파일러는
    선언 없는 호출을 받지 않습니다.
- **큰 맵.** 노드·잎·클립 노드 번호를 부호 없는 수로 읽어 32,767개가 넘는
  맵이 열림. 잎 한도 8,192 → 65,536, 텍스처 2,048개, 큰 텍스처를 위한
  크기 맞춤 버퍼, 메모리 256MB, 메시지 64KB.
- **FitzQuake 프로토콜 666** (서버와 클라이언트): 모델·소리 256개 넘기기,
  큰 엔티티 번호, 확장 상태 값. LibreQuake의 맵 대부분이 모델 256개를 넘습니다.
- **RMQ 프로토콜 999 읽기**: 부동소수·24비트·32비트 좌표, short·float 각도.
  LibreQuake의 세 번째 데모가 이걸로 녹화됐습니다.
- **안개**: 맵의 `fog` 키와 `svc_fog`를 읽어 OpenGL의 `GL_EXP2` 안개로.
  광원·빛 지도 같은 덧그리기는 안개를 검게 바꿔 두 번 밝아지지 않게.
- **`svc_skybox`, `svc_bf` 등 확장 메시지**를 이해하고, 모르는 엔티티 키는
  개발자 메시지로만 보이게.
- **견고함**: 본 적 없는 모델 번호는 `Host_Error`로 끝내고(원래는 메모리를
  넘어 읽음), 뷰모델이 별칭 모델이 아니면 그리지 않음(옛 프로토콜로 녹화된
  데모에서 생김), 실패 메시지에 모델 이름 넣기. `-condebug`의 로그 버퍼가
  1,024바이트로 콘솔 메시지(4,096바이트)보다 작아서, 긴 `GL_EXTENSIONS` 줄이
  콘솔 변수를 덮어쓰고 죽던 원래 버그도 고침(당시 드라이버에서도 났던 일).
- **`-benchmark`**: `timedemo`가 끝나면 바로 종료. 자동 시험용.

## 빌드

```sh
make build/user/w64/winrun build/host/mkimports
sh ports/quake/build.sh OUT        # OUT/glquake.exe (이 컴퓨터에서 4초쯤)
```

`build.sh`는 id의 저장소를 정해진 커밋으로 받고(`git clone`), 필요한
파일을 `OUT/src`로 복사해 패치를 대고, clang으로 컴파일합니다.
`tools/mkimports.c`가 실행 파일이 부르는 함수를 모아 winrun의 함수 목록
(`user/w64/exports.inc`)에서 각각 어느 DLL에 있는지 찾아 가져오기
라이브러리를 만듭니다. Ditto에 없는 함수가 하나라도 있으면 링크 전에
이름을 대고 멈춥니다. 소스가 이미 있으면 두 번째 인자로 줍니다.

## 게임 데이터

```sh
sh ports/quake/data.sh WORK        # WORK/game/id1/pak0.pak, pak1.pak, maps/
JOBS=8 sh ports/quake/data.sh WORK # 맵을 8개씩 동시에
MAPS='lq_e1m.*' sh ports/quake/data.sh WORK  # 일부 맵만 (나머지는 WORK/librequake/lq1/maps에 넣어 두기)
```

모두 소스에서 빌드합니다. 정해진 커밋으로 받는 것: LibreQuake, 맵 컴파일러
ericw-tools(qbsp, vis, light)와 그것이 쓰는 Intel Embree, QuakeC 컴파일러
fteqcc(FTEQW), pak 도구 qpakman. LibreQuake 자체의 빌드 단계(게임 코드,
텍스처 wad, 배포판 만들기)는 `lqbuild.sh`가 그대로 따라 하고(JSON은 jq로
읽음), 맵은 LibreQuake가 맵마다 정한 옵션으로 여러 개씩 동시에 컴파일하고
(`lqbuild.sh map`), 가시성 계산(vis)은 맵에 구멍이 있으면 경고만 하고
넘어갑니다(`lqdm3`이 그렇습니다). 맵 57개와 상자·탄약 같은 작은 모델 18개를
모두 빌드하는 데 이 컴퓨터(4코어)에서 몇 시간 걸립니다. 거의 vis입니다.

원래 Quake가 있으면 `id1/pak0.pak`과 `pak1.pak`을 그대로 쓰면 됩니다.

## 이 컴퓨터에서 돌리기

winrun은 Ditto용이지만 리눅스에서도 그대로 돌아갑니다. 창 시스템이 없으면
화면에 띄우지 않고 메모리에만 그립니다.

```sh
cd WORK/game && cp OUT/glquake.exe .
WINRUN_HEADLESS=1 ~/ditto/build/user/w64/winrun glquake.exe -window -width 320 -height 240 \
    -condebug -benchmark +timedemo demo3
grep fps id1/qconsole.log
```

## Ditto에서 돌리기

게임 데이터는 200MB가 넘어서 램디스크 대신 디스크로 넣습니다. 호스트의
`mke2fs`로 ext4 이미지를 만들고 QEMU에 virtio 디스크로 붙이면 Ditto가 그대로
읽습니다.

```sh
mkdir -p disk/quake && cp -r WORK/game/id1 OUT/glquake.exe disk/quake/
mke2fs -q -t ext4 -L quake -d disk quake.img 300M
qemu-system-x86_64 -m 1536M -kernel build/ditto.bin -initrd build/ditto-initramfs.cpio \
    -drive file=quake.img,if=virtio,format=raw -device AC97 ...
```

`-device AC97`은 사운드 카드입니다. 있으면 게임 소리가 winmm의 `waveOut`을
거쳐 Ditto의 `/dev/dsp`로 나와 들립니다([docs/sound.md](../../docs/sound.md)).

Ditto 안에서:

```sh
mount /dev/vda /mnt
dwin                                   # 창 시스템. 시작 → 터미널
cd /mnt/quake
winrun glquake.exe -window -width 640 -height 480 +map lq_e1m1
```

창 시스템 없이 직렬 콘솔에서도 `WINRUN_HEADLESS=1`을 붙이면 화면 없이
그리면서 데모를 끝까지 재생합니다.

## 빠르기

`timedemo`(데모를 할 수 있는 만큼 빨리 재생)로 잰 값입니다. 프레임 수는
어디서 돌려도 같고, 시간만 다릅니다.

| 데모 | 맵 | 프레임 | 이 컴퓨터, 320x240 | 이 컴퓨터, 640x480 | Ditto(QEMU, 가속 없음), 320x240 |
|---|---|---|---|---|---|
| demo1 | lq_e1m4 | 2,917 | 119 fps | 55 fps | |
| demo2 | lq_e2m5 | 2,278 | 268 fps | 88 fps | |
| demo3 | lqdm3 | 1,232 | 73 fps | 35 fps | 3.4 fps |

이 컴퓨터의 값은 winrun의 OpenGL이 CPU 한 개로 그린 것입니다. 처음 옮겼을
때는 61·102·51 fps(320x240)였습니다. GLQuake가 쓰는 두 텍스처 유닛, 알파 검사,
삼선형 밉맵, GEQUAL 깊이 비교가 모두 화소마다 부동소수로 계산하는 정확한 길로
가고 있었고, 이것들을 고정소수점 빠른 길에 넣고 텍스처 이름 찾기와 빛 지도
올리기를 줄여 지금 값이 되었습니다.

Ditto의 3.4 fps는 정직하게 말하면 **느립니다.** 이유는 Ditto가 아니라 시험
환경에 있습니다. 이 시험 컴퓨터에는 KVM(하드웨어 가상화)이 없어서 QEMU가
x86 명령을 하나하나 번역해 실행하고(TCG), 그래서 같은 프로그램이 이
컴퓨터보다 약 21배 느립니다. KVM이 있는 리눅스나 실제 PC에서는 같은 코드가
이 컴퓨터의 값에 가깝게 돌아야 합니다. 그러나 그건 아직 재 보지 못했습니다.

## 시험

```sh
make check-quake QUAKE_GAME=WORK/game        # tools/quaketest.c
```

1. 이 컴퓨터: 데이터에 든 데모 세 개가 끝까지 재생되고 프레임 수가 맞는지,
   오류가 없는지. `QUAKE_ALL_MAPS=1`이면 맵을 모두 하나씩 엽니다.
2. Ditto 직렬 콘솔: ext4 디스크를 붙여 세 번째 데모를 끝까지 재생하고 프레임
   수가 이 컴퓨터와 같은지 (약 10분). QEMU에 출력을 WAV 파일로 녹음하는
   AC'97 사운드 카드를 붙여, 데모가 도는 내내 게임의 소리가 카드로 나가
녹음됐는지도 봅니다(데이터의 데모는 timedemo에서 거의 무음이라 크기는 보지
않습니다).
3. Ditto 화면: 창 시스템의 터미널에서 GLQuake를 띄워, 창에 레벨이 그려지는지
   화면 픽셀로 확인.

## 아직 안 되는 것

- 하늘 상자 그림(LibreQuake 데이터에 없음), 엔티티 투명도와 크기 조절은
  읽기만 하고 그리지 않습니다.
- `lqdm3`은 맵에 구멍이 있어 가시성 정보 없이 빌드됩니다(그래서 가장 느림).
- GPU 가속은 없습니다. 모든 그림은 CPU가 그립니다.

## 라이선스

- `glquake-ditto.patch`: GPL 2판 이상 (Quake와 같음).
- `build.sh`, `data.sh`, `lqbuild.sh`, `tools/mkimports.c`, `tools/quaketest.c`: MIT.
- 빌드해 받는 것들은 각자의 라이선스를 따릅니다: Quake 엔진 GPL-2.0,
  LibreQuake BSD-3-Clause, ericw-tools GPL, Embree Apache-2.0,
  FTEQW GPL-2.0, qpakman GPL-2.0 이상.
