# 앞으로의 계획

Ditto가 다음에 갖출 것들입니다. 위에서부터 차례로 진행합니다.

## 목표: 실제 PC에서 스팀 게임, 기준은 Portal with RTX 60프레임

Ditto를 가상 머신이 아닌 실제 PC에 설치해, 실제 NVIDIA RTX 그래픽카드로 스팀
게임을 돌리는 것이 큰 목표입니다. 기준은 "Portal with RTX를 60프레임으로"입니다.
아래는 2026년 12월 17일에 조사한 사실과 그에 따라 고른 길입니다.

### 게임이 요구하는 것

- Portal with RTX는 NVIDIA RTX Remix로 만든 게임입니다. DirectX 9 게임인 Portal의
  그리기 호출을 Remix 런타임(DXVK에서 갈라져 나온 공개 소스)이 받아 Vulkan 하드웨어
  레이 트레이싱으로 다시 그립니다. Portal 본편은 32비트 프로그램입니다.
- NVIDIA 발표 기준 60프레임 이상은 RTX 30 고급 모델에서 1440p Ultra와 DLSS 2,
  RTX 40에서 4K와 DLSS 3일 때입니다. RTX 20은 최소 사양 밖입니다.
- 그래서 필요한 것은 레이 트레이싱 Vulkan 확장(VK_KHR_acceleration_structure,
  VK_KHR_ray_tracing_pipeline, VK_KHR_ray_query)과, 사실상 DLSS입니다.

### 실제 NVIDIA 카드를 쓰는 두 가지 길

| | 길 A: NVIDIA 공식 드라이버 | 길 B: 완전 공개 (nouveau + NVK) |
|---|---|---|
| 커널 쪽 | NVIDIA open-gpu-kernel-modules (MIT/GPLv2 이중 허가, Turing 이후) | 리눅스 nouveau의 DRM 인터페이스와 GSP 펌웨어 구동 |
| 사용자 쪽 | NVIDIA의 비공개 리눅스 드라이버(Vulkan, OpenGL) | Mesa NVK |
| 레이 트레이싱 | 됨 | 아직 안 됨. 2026년 11월 23일 Mesa 27.0 개발판에 RT 코어 명령이 막 들어간 단계 |
| DLSS | 됨 | 실험 단계. Mesa 26.2부터 NVK_EXPERIMENTAL=dlss로 켜며 알려진 버그가 있음 |

**고른 길: 길 A를 먼저.** Portal with RTX의 레이 트레이싱과 DLSS를 지금 쓸 수 있는
길은 A뿐입니다. 두 길 모두 커널 쪽은 같은 일이 필요합니다. 리눅스 커널 드라이버가
쓰는 커널 함수들(PCI, 메모리, 인터럽트, DMA, 펌웨어 읽기)을 Ditto에 흉내 내는 층을
만들고, 그 위에 드라이버 소스를 그대로 올리는 방식입니다(FreeBSD가 리눅스 그래픽
드라이버를 쓰는 방식과 같습니다). 이 층이 생기면 NVK의 레이 트레이싱이 완성될 때
길 B로도 옮길 수 있습니다.

- 사용자 쪽 비공개 드라이버는 Ditto가 다시 나눠 줄 수 없어서, 사용자가 NVIDIA에서
  직접 받아 설치합니다. Ditto의 리눅스 호환 계층이 그 라이브러리를 고치지 않고
  실행합니다(우분투 Xvfb와 GTK가 이미 그렇게 돕니다).
- 게임은 리눅스용 스팀 클라이언트와 Proton(Wine과 DXVK)으로 돌립니다. Portal with
  RTX도 Proton 위에서 돕니다. 이를 위해 리눅스 호환 계층에 32비트 프로그램 지원을
  더해야 합니다.

### 마왕님 PC: RTX 4060 노트북용 (Ada, AD107)

- NVIDIA open-gpu-kernel-modules가 지원하는 세대(Turing 이후)라 길 A가 그대로 맞습니다.
  Ada는 DLSS 3(프레임 생성)도 지원합니다.
- 4060 노트북용은 앞의 발표 기준(RTX 30 고급, RTX 40 데스크톱)보다 약해서, 60프레임은
  DLSS를 켠 1080p를 첫 목표로 잡습니다. 그래서 DLSS가 되는 길 A가 더 중요합니다.
- **화면 출력:** 윈도우의 Optimus와 같은 방식을 기본으로 합니다. 노트북 화면은 CPU의
  내장 그래픽(라이젠의 AMD Radeon)에 연결되어 있으므로, RTX가 그린 화면을 AMD 쪽으로
  넘겨 내보냅니다.
  1. **처음:** RTX가 그린 화면을 펌웨어 화면 버퍼(UEFI GOP)로 복사합니다. 내장 그래픽
     드라이버 없이 바로 됩니다. 1080p 60프레임이면 초당 약 500MB입니다.
  2. **나중:** AMD 내장 그래픽의 화면 출력 드라이버(리눅스 amdgpu의 DC)를 올려,
     RTX가 그린 화면을 GPU 간 전송(DMA)으로 넘깁니다. 리눅스의 PRIME과 같은 방식이라
     CPU가 복사하지 않습니다. 화면 밝기, 절전, 외부 모니터도 이 단계에서 됩니다.
  3. **선택:** 노트북에 MUX 스위치(BIOS의 "dGPU 전용" 설정)가 있으면 RTX가 화면에 직접
     내보내는 모드를 나중에 더할 수 있습니다.
  - 정확한 모델에 따른 AMD 화면 엔진: Ryzen 7 7040/8040 계열(Zen 4, Radeon
    760M/780M)은 DCN 3.1.4, Ryzen 7 4000 계열(Zen 2, Vega)은 DCN 2.1입니다.
  - 부팅해서 정확한 CPU 모델을 확인할 수 있도록, CPU와 PCI 장치(그래픽카드 포함)를
    보여 주는 명령을 Ditto에 넣습니다.

### 단계

1. **그래픽 드라이버 틀:** 리눅스의 /dev/dri 장치와 DRM ioctl을 호환 계층에 만들고,
   QEMU virtio-gpu로 그 틀을 먼저 시험합니다. 개발 환경에는 실제 GPU가 없어서
   virtio-gpu는 자동 시험용으로 계속 씁니다.
   *첫 걸음 (12월 21일):* `drivers/virtio_gpu.c`가 virtio 1.0 방식으로 virtio-gpu를
   켜고, 메모리에 만든 화면을 2D 자원으로 붙여 초당 60번 내보냅니다. VGA가 없는
   가상 머신(`-vga none -device virtio-gpu-pci`)에서 콘솔과 창 시스템이 그 위에
   뜹니다(`make check-virtio-gpu`). 다음은 /dev/dri와 DRM ioctl, 그다음 virgl·Venus.
   *둘째 걸음 (12월 22일):* `drivers/drm.c`가 `/dev/dri/card0`을 리눅스 DRM 장치로
   내놓습니다(리눅스의 simpledrm과 같은 모양: CRTC·인코더·커넥터·주 평면 하나씩, 화면
   크기 60Hz 모드 하나). 덤 버퍼 만들기·매핑, ADDFB/ADDFB2, SETCRTC, 이벤트 있는 페이지
   넘기기, DIRTYFB, 평면·속성 조회, WAIT_VBLANK를 합니다. 표시는 아직 화면 메모리로
   복사입니다. `kmstest`가 리눅스 프로그램과 같은 순서로 장치를 써 보고, `make
   check-drm`이 표준 VGA와 virtio-gpu에서 화면을 덤프해 확인합니다(초당 44~64번
   넘김, TCG). 같은 날 virtio-gpu에서는 덤 버퍼를 그 페이지 그대로 GPU 자원으로 붙여
   복사 없이 띄우게 했습니다(초당 44번 → 1182번). 다음은 virgl·Venus(3D).
2. **리눅스 커널 함수 흉내 층:** NVIDIA open-gpu-kernel-modules를 올려 실제 카드를
   찾고 GSP 펌웨어를 켭니다. 이 단계부터는 마왕님 PC에서만 시험할 수 있습니다.
   첫 조사와 순서는 [nvidia.md](nvidia.md)에 있습니다(12월 30일: 코어 `nv-kernel.o`가
   Ditto 컴파일러로 빌드됨).
3. **화면 출력:** RTX가 그린 Ditto의 창 시스템 화면을 처음엔 펌웨어 화면 버퍼로
   복사해 내보내고, 나중에 AMD 화면 드라이버와 GPU 간 전송으로 바꿉니다.
4. **Vulkan:** NVIDIA 사용자 쪽 드라이버로 vkcube 같은 시험 프로그램을 돌립니다.
   *소프트웨어 길 (12월 24일):* Vulkan 로더와 Mesa lavapipe(CPU)로 vkcube가 dwl(Wayland)과
   Xwayland(XCB)에서 돌고, 윈도우 프로그램은 winrun의 vulkan-1.dll로, Direct3D 11은 DXVK로
   그립니다(`make check-vulkan`, `make check-dxvk`). GPU 드라이버는 그 아래에 ICD로 끼우면
   됩니다([graphics.md](graphics.md)의 "Vulkan과 Direct3D").
5. **32비트 호환, 스팀, Proton:** 스팀 클라이언트를 띄우고 DRM 없는 무료 게임부터
   돌립니다.
6. **Portal with RTX 60프레임:** 마왕님 PC에서 측정합니다.

### 막힌 점과 알아 둘 것

- 개발 환경에는 GPU가 없어서 2단계부터는 마왕님 PC(RTX 4060 노트북용)에서 시험해야
  합니다. 정확한 CPU 모델은 부팅해서 확인합니다.
- 스팀 로그인과 게임 받기는 마왕님 몫이라 자동 시험에서는 하지 않습니다. 자동
  시험은 계정 없이 되는 공개 소스 게임과 DRM 없는 무료 게임으로 합니다.
- DRM이나 안티치트를 쓰는 게임은 낯선 OS에서 일부러 켜지지 않을 수 있습니다.
- 이 일은 연말 마감 안에 끝나는 크기가 아닙니다. 연말까지는 1~2단계를 목표로 합니다.

참고한 곳: Phoronix "Mesa's NVK NVIDIA Driver Another Step Closer To Vulkan
Ray-Tracing"(2026-11-23), Phoronix "Open-Source NVIDIA NVK Vulkan Driver Now Supports
DLSS", Phoronix "Mesa 26.2 Released", NVIDIA 드라이버 README "kernel_open",
NVIDIA "Portal with RTX Out Now" 발표 글, Phoronix "Mesa's Venus Driver Adds Vulkan
Ray-Tracing Support For VMs".

## 그 밖의 계획

- **Firefox:** 우분투 디스크의 기본 앱으로 넣기. GTK 3과 X 창은 이미 동작합니다.
- **Wayland (dwl):** X 서버 없이 리눅스 프로그램을 Ditto 창에 직접 띄우는 길.
  첫 단계가 들어갔습니다: `dwl`이 Wayland 합성기이자 dwin 프로그램이라,
  프로그램의 xdg_toplevel 하나가 Ditto 창 하나가 됩니다. wl_shm 버퍼, 프레임
  콜백(초당 60번까지), 마우스, 창 크기 바꾸기, 닫기가 되고 `make check-wayland`가
  직접 만든 Wayland 프로그램(`wltest`)과, X 서버 없이 Wayland로 띄운 우분투의
  GTK 3 프로그램(창이 뜨고 단추 클릭이 닿음)으로 확인합니다. 제목 표시줄은 KDE의
  서버 장식 프로토콜로 dwin이 그립니다. 키보드는 미국 배열 XKB 키맵
  (`tools/mkkeymap.sh`)과 함께 가고, GTK 입력 칸에 친 글자가 보입니다. 하위
  표면(wl_subcompositor)과 팝업(메뉴), 창 형상(window geometry)이 들어가 Firefox가
  X 서버 없이 Ditto 창으로 뜹니다(`firefox` 명령의 기본). 한글은 dwin이 조합한
  글자를 text-input-v3로 넘겨 GTK 입력 칸에 들어갑니다. 커서 모양은 이름으로
  받아(cursor-shape-v1) dwin이 I자·손 모양을 그립니다. 클립보드는 Wayland
  프로그램끼리 됩니다. 
  *X 프로그램 (12월 23일):* 스팀의 클라이언트 같은 X 프로그램은 Xwayland로 뜹니다. dwl이
  리눅스 프로그램 디스크 안의 X 디스플레이 `:0`(`/tmp/.X11-unix/X0`)에서 기다리다가 X
  프로그램이 연결하면 디스크의 Xwayland를 디스크의 사용자로 켭니다(rootless, wl_shm 버퍼).
  Xwayland가 창마다 내는 wl_surface가 Ditto 창이 되고, X 창 관리자는 dwl 안에 C로 직접
  쓴 `user/win/xwm.c`입니다(X11 프로토콜을 직접 말함: Composite 리다이렉트, 창 올리기, WM_STATE,
  제목, 초점, 닫기, 전체 화면 요청, 메뉴·툴팁 같은 override-redirect 창은 주인 창 안에).
  `linux`와 시작 메뉴로 띄운 프로그램은 `DISPLAY=:0`을 받고, `pkg install`은 X 라이브러리가
  깔린 디스크에 Xwayland가 없으면 같이 깝니다. `make check-xwayland`가 우분투의 xwayland
  꾸러미를 넣은 디스크에서 직접 만든 X 프로그램(`tools/x11/xclient.c`)으로 창, 색, 초점,
  팝업, 크기 바꾸기, 키 입력을 확인합니다(16/16, `XWAYLAND_DEBS`로 꾸러미를 줌). 아직:
  X 창에 한글 입력(XIM 없음), X와 Wayland 사이 클립보드, 상대 포인터·포인터 잠금(게임),
  화면 해상도 바꾸기 흉내(viewporter), GPU 가속(glamor). 다음은 Ditto 자체 프로그램과
  클립보드를 잇는 것입니다.

  ![X 서버 없이 Wayland로 뜬 GTK 3 창](img/gtk-wayland.png)
- **Claude Code:** 12월 23일에 Ditto에서 돕니다. 공식 Node.js 22와 npm의 Claude Code
  2.1.42(`claude --version` 7초, 대화 화면이 터미널에 뜸), 그리고 Anthropic 설치 스크립트가
  까는 네이티브 판 2.1.357(1초, AVX2 있는 CPU)이 고치지 않은 그대로 돕니다. 이를 위해
  고친 것: 열린 파일 자체를 묻는 statx(AT_EMPTY_PATH)가 ENOTDIR을 내던 것, 직렬 터미널에서
  출력 비우기(TCSETSW)가 끝나지 않을 수 있던 것. Claude Code는 Ditto에 넣지 않고(Anthropic의
  프로그램), `claude` 명령이 처음 불릴 때 묻고 공식 설치 스크립트로 리눅스 프로그램 디스크에
  깝니다. `make check-claude`가 이 컴퓨터의 Node와 Claude Code를 시험용 디스크에 담아 확인합니다.
  inotify(`fs.watch`)는 12월 23일에 들어갔습니다. 아직: timer_create, io_uring(없으면 libuv가 다른 길로 감), vDSO(시계 호출이
  시스템 호출로 갑니다).
- **외부 앱 설치 (apt):** 마왕님 결정(12월 21일)으로 pacman 대신 apt입니다. 지금의
  우분투 디스크를 그대로 두고, Ditto 안에서 그 디스크의 `apt`와 `dpkg`가 돌게 해
  우분투 꾸러미를 받아 깝니다. Xwayland(`xwayland` 꾸러미), 스팀, Node와 Claude
  Code도 이 길로 가져옵니다.
  사용자 눈에는 우분투가 보이지 않게 합니다(12월 22일 결정): 디스크는 숨긴 곳 `/.linux`에
  붙고, 디스크 안의 이름도 Ditto이며, 설치는 Ditto의 명령(`pkg install 이름`)이 apt를
  부르고 그 출력에서 저장소 주소 같은 것을 걸러 냅니다. 꾸러미마다의 저작권 파일은
  지우지 않고 `notices`로 봅니다.
  *첫 걸음 (12월 22일):* 디스크에 apt·dpkg와 dpkg의 설치 기록(디스크에 든 꾸러미와 그
  의존성 전부)이 들어가고, `pkg install/remove/search/show/update/list`와 `linux 프로그램`이
  생겼습니다. `make check-apt`가 이 컴퓨터에서 만든 꾸러미를 HTTP 저장소로 내놓고 Ditto
  안에서 받기·의존성 판단·설치 스크립트·실행·지우기를 확인합니다(12/12). 빌드 환경에서는
  실제 우분투 저장소에 닿지 않아, 진짜 꾸러미 받기는 마왕님 노트북에서 처음 봅니다.
  *12월 23일:* 따로 붙이던 리눅스 디스크(`linux.qcow2`)를 없애고, 그 파일을 Ditto 디스크의
  2번 파티션에 넣었습니다(마왕님 결정). 꾸러미는 `ditto.qcow2`(QEMU, 바뀐 대로 저장) 하나와
  USB용 `ditto-usb.img.xz`입니다. 깐 프로그램의 `.desktop`이 시작 메뉴 타일로 뜹니다.
  같은 날 밤: 리눅스 프로그램은 보통 사용자(uid 1000, `user`)로 돕니다(스팀이 관리자로는
  안 켜짐). 커널에 리눅스의 파일 권한 검사(주인·그룹·남의 rwx 비트, 보조 그룹, 경로의 모든
  디렉터리 탐색 권한, /tmp의 sticky 비트, chmod·chown·시간 바꾸기는 주인만, 실제 id로 묻는
  access, set-user-id 프로그램과 AT_SECURE, 신호를 보낼 권한, unix 소켓 연결 권한)가 들어갔고
  (`user/tests/perms.c`), 사용자 계정은 리눅스 프로그램 디스크의 `/etc/passwd`·`group`·`shadow`와
  `/home/user`, 부팅마다 새로 만드는 `/run/user/1000`입니다(`rootfs/lib/ditto/linux-user`).
  `linux --root`가 관리자로 돌리고, 시작 메뉴의 프로그램도 사용자로 돕니다. 같이 고친 것:
  apt의 꾸러미 캐시가 커지다 "Dynamic MMap ran out of room"으로 멈추던 것은 커널의 mremap이
  MAP_SHARED 매핑을 옮기지 못해서였습니다(이제 페이지 표 항목째 옮김, `user/tests/mremap.c`).
  캐시 시작 크기도 200MB로 두고(`98ditto-cache`), 32비트(i386) 꾸러미와 multiverse를 켰습니다.
  *12월 23일 밤, 한 나무:* 디스크의 2번 파티션이 곧 Ditto의 루트(`/`)입니다(마왕님 결정, "아예
  합치는건 안되?"). 부팅 이미지의 init이 그 파티션을 찾아 `pivot_root`로 `/`로 삼고(커널에
  `mount --move`와 `pivot_root`를 넣음), Ditto의 시스템은 `/run/ditto/system`의 이미지에서
  `/usr/lib/ditto`로 보입니다. 리눅스 프로그램은 chroot 없이 `/`에서 돌고, apt는 `/`에 바로 깔며,
  `/etc`·홈·깐 것·설정이 다시 켜도 남습니다. 예전 디스크는 처음 켤 때 그대로 루트가 되고
  (`/etc` 일부와 `/ditto`는 `/var/lib/ditto`에 남김), 디스크가 망가졌으면 이미지로 켜고 고치는 법을
  알립니다. 홈은 `/home/user` 하나(다운로드·문서·사진·음악·동영상·바탕화면), 창 시스템의 앱은
  그 사용자로, 셸은 fish입니다. `make check-root`, `make check-fish` ([filesystems.md](filesystems.md)).
  *아치 저장소와 AUR (12월 23일, 마왕님 요청 "pkg가 aur도 보게 해줘"):* apt가 첫 출처로 남고, 없는 것은
  아치 리눅스 저장소, 그래도 없으면 AUR에서 가져옵니다(`rootfs/lib/ditto/pkg-arch`). 아치 쪽은 기본
  저장소의 파일과 섞이지 않게 같은 디스크의 숨긴 폴더 `.arch`에 따로 있는 루트이고, 그 프로그램은
  다른 리눅스 프로그램처럼 사용자로 돌며(`linux 이름`이 어느 쪽에 있는지 찾아 줌, `linux --arch`) `/tmp`·
  `/run`·`/home`을 첫 루트와 나눠 써서 Wayland·X 소켓과 내려받은 파일이 같습니다. 처음 한 번
  `pkg setup-arch`(또는 apt에 없는 것을 깔 때 묻고)가 아치의 부트스트랩 묶음을 받아 그 서명을 gpgv와
  아치 열쇠 묶음(기본 저장소의 archlinux-keyring)으로 확인하고, 풀고, `pacman-key --init`·`--populate`,
  `pacman -Syu base-devel git jq`(꾸러미마다 서명 확인)를 합니다. 받기 약 150MB+250MB, 디스크 약 1.2GB.
  `pkg search`는 세 곳을 출처 표시(`apt`, `아치`, `AUR`)와 함께 보이고, `pkg install`은 apt → 아치
  (`pacman -S`) → AUR 순(`--apt`·`--arch`·`--aur`로 고정, `-y`는 묻지 않음), `pkg remove`·`update`·
  `upgrade`·`list`·`show`가 세 곳을 다 다룹니다. AUR 꾸러미는 아무도 검사하지 않은 빌드 스크립트라서
  yay처럼 투표·인기도·관리자·낡음 표시와 PKGBUILD·`.install`을 보여 주고 물은 뒤에만 빌드합니다. 의존성은
  PKGBUILD를 실행하지 않고 AUR의 RPC(aurweb v5)로 풀고, 저장소 의존성은 pkg가 먼저 깔고, AUR 의존성은
  순서대로 빌드하며, makepkg는 언제나 사용자로(관리자로는 절대 안 함) 돌고 결과는 `pacman -U`로 깝니다.
  깐 프로그램의 `.desktop`은 시작 메뉴에 "(아치)"로 뜹니다. 이를 위해 커널에 System V 메시지 큐와
  세마포어(SEM_UNDO 포함, `kernel/sys/sys_ipc.c`, `user/tests/sysvipc.c`)가 들어갔습니다: makepkg가 쓰는
  fakeroot가 데몬과 이것으로 이야기합니다. 같이 고친 것: bash의 `<(...)`가 `/dev/fd/63`을 열 때 쓰는 쪽이 이미
  끝났으면 영원히 기다리던 것(익명 파이프는 다시 열 때 상대를 기다리지 않음, `pipes.reopen_through_proc`),
  bind 마운트의 한쪽에서 지운 이름이 다른 쪽 캐시에 남아 찾아지고 그 inode가 풀리지 않던 것(e2fsck "deleted
  inode has zero dtime", `files.bind_views`). `make check-aur`가 이 컴퓨터에서 만든 아치 형식의 대역(서명한
  부트스트랩 묶음, 서명한 pacman 저장소, aurweb RPC 답과 git 저장소)으로 모든 단계를 확인합니다. 빌드
  환경에서는 archlinux.org에 닿지 않아(정책 403), 진짜 아치 루트와 진짜 AUR은 마왕님 노트북에서 처음 봅니다.

## 장기 목표: 지금까지 나온 리눅스·윈도우 프로그램 전부 (12월 22일 마왕님 결정)

"전부"는 한 번에 끝나는 일이 아니라 넓혀 가는 범위라서, 무엇이 되고 안 되는지를
숫자로 재면서 갑니다.

- **재는 방법:** 우분투 꾸러미 상위 목록과 자주 쓰는 윈도우 설치 파일을 하나씩 깔고
  띄워 보는 호환성 시험(`make check-compat`)을 만들어, 되는 비율과 막힌 이유를
  `docs/compat.md`에 남깁니다. 고칠 순서는 막힌 이유가 많은 것부터 정합니다.
- **리눅스:**
  - 64비트 syscall: 지금 245개. 시험에서 나온 빠진 호출과 잘못된 동작부터 채웁니다.
  - 32비트(i386) 프로그램: 첫 단계가 들어갔습니다(12월 23일). 32비트 ELF 적재(정적,
    동적, PIE, `ld-linux.so.2`), `int 0x80`과 리눅스 32비트 번호 표(`kernel/sys/sys_ia32.c`),
    set_thread_area와 GS로 닿는 TLS, 스레드마다 자기 TLS 서술자(clone CLONE_SETTLS), 32비트
    신호 프레임 두 가지(sigreturn, rt_sigreturn), 구조체가 다른 호출의 변환(stat64, statfs64,
    timespec/timeval/rusage 32비트, sigaction, sigaltstack, iovec, msghdr와 SCM_RIGHTS,
    socketcall, ipc의 공유 메모리, fcntl64 잠금, 두 레지스터로 나눈 64비트 오프셋).
    시험: `user/tests32/ia32.c`(C 라이브러리 없는 32비트 프로그램, `make test`)와, 우분투의
    i386 glibc 2.39로 정적 BusyBox와 동적 프로그램(스레드, TLS, malloc, 신호, fork·exec)이
    돌았습니다. 남은 것: vDSO(지금은 없어서 glibc가 `int 0x80`으로 부름), 32비트 robust
    futex 목록과 rseq(ENOSYS로 두면 glibc가 알아서 비켜 감), 세마포어·메시지 큐, ptrace,
    16비트 옛 호출 일부와 옛 stat·getdents. 변환은 스레드마다 4GiB 위에 둔 64KiB 작업 영역을
    거칩니다(프로그램은 못 보고 `/proc/self/maps`에도 안 나옴).
  - 아주 옛 바이너리(a.out, libc5)는 마지막에 봅니다.
  - 샌드박스: seccomp, 사용자·PID·IPC·UTS·마운트·네트워크(루프백만)·cgroup 이름공간,
    setns와 `/proc/PID/ns`, Landlock ABI 1이 됩니다(`make test`, `make check-sandbox`).
    Firefox의 샌드박스는 켜져 있고 Ubuntu의 bubblewrap이 그대로 돕니다. 남은 것:
    Landlock ABI 2 이상(REFER, TRUNCATE, 네트워크), 시간 이름공간, 마운트 전파.
  - `/proc`·`/sys` 항목, inotify·fanotify, io_uring은 시험에서 필요한 순서대로.
- **윈도우 (winrun, Wine 없이):**
  - 64비트 PE: 설치 파일(NSIS, Inno, MSI)이 쓰는 API부터, 그다음 흔한 Win32 GUI 앱.
  - 32비트 PE: WoW64처럼 32비트 코드를 64비트 커널 위에서 돌리는 길.
    12월 22일에 확인한 것: Firefox 64비트판의 설치 파일도 바깥 프로그램과 NSIS 설치기는
    32비트입니다. NSIS와 Inno Setup 설치기는 거의 다 32비트라서, 설치 파일을 돌리려면
    32비트 PE가 먼저입니다. 첫 걸음으로 커널이 32비트 호환 모드를 받쳐 주게 했습니다:
    사용자 데이터 세그먼트를 4GiB·32비트 스택으로 고치고, 신호가 32비트 코드를 끊었다가
    돌아갈 때 32비트로 돌아가게 했습니다(`user/tests/compat32.c`). 둘째 걸음으로 winrun이
    32비트 PE를 4GiB 아래에 올리고 재배치하며, 가져오는 함수 중 winrun에 있는 것을 셉니다
    (`winrun --info32 프로그램.exe`). 셋째 걸음(12월 23일)으로 32비트 호출을 64비트 구현으로
    넘기는 층이 생겨 32비트 프로그램이 실제로 돕니다. 함수마다 인자를 32비트에서 64비트로
    바꾸는 표가 있고, LoadLibraryA·GetProcAddress·VirtualAlloc처럼 32비트 주소를 주고받는
    함수는 따로 만들었습니다. Firefox 설치 파일은 UPX 압축을 풀고 함수 107개를 찾는 데까지
    갑니다. 32비트 스레드 정보 블록(TEB, PEB)도 `fs:`로 닿습니다. 이를 위해 커널이 작업을
    바꿀 때 데이터 세그먼트 선택자와 FS·GS 기준 주소를 작업마다 지키고, CPU가 되면
    FSGSBASE를 켭니다(전환이 시스템 호출 없이 명령 하나로 끝납니다). 최신 CPU 모델(QEMU의
    EPYC-Genoa, max)에서 32비트 진입이 깨지던 문제도 찾아 고쳤습니다. 그다음으로 4GiB 아래
    힙(HeapAlloc, LocalAlloc, malloc, new), C 런타임의 시작 함수와 cdecl 호출, 임계 구역,
    리소스(LoadString)를 넣었습니다. Firefox 설치 파일(7-Zip 자동 압축 해제기)은 이제 설정을
    읽고 임시 폴더를 만든 뒤, 32비트 스레드를 띄워 압축을 풀기 시작합니다. 스레드마다 자기
    TEB와 32비트 스택을 가집니다. winrun의 64비트 코드가 프로그램의 32비트 함수를 부르는
    반대 방향의 호출(콜백)도 생겼습니다(첫 사용처는 qsort의 비교 함수). 다음은 진행 창
    (DialogBoxParamW)였고, 12월 23일에 64비트와 32비트 프로그램이 함께 쓰는 대화 상자
    관리자(템플릿 읽기, 컨트롤 만들기, 모달 루프, 진행 막대)를 넣었습니다. Firefox 설치
    파일은 이제 진행 창을 띄우고 압축을 다 푼 뒤(OLEAUT32, 파일 매핑), 안에 든 진짜
    설치기(NSIS, 32비트)를 CreateProcess로 띄웁니다. NSIS 설치기가 가져오는 함수 165개 중
    winrun에 없던 것 중 임시 파일 이름, 디스크 여유 공간, INI 파일, 짧은 경로를 채웠고,
    레지스트리는 아직 비어 있는 것으로(읽으면 없음, 쓰면 거부) 답합니다. 프로그램이 함께
    가져온 32비트 DLL(NSIS 플러그인 같은 것)도 이제 불러옵니다: 4GiB 아래에 올리고 재배치,
    가져오는 함수 연결, DllMain, 내보내는 함수 찾기. 32비트 프로그램에게는 WoW64처럼 64비트
    윈도우 위의 32비트라고 알려 줍니다. 32비트 창 함수(WNDPROC)도 됩니다: 프로그램의 창 함수에는 64비트
    다리(thunk)를, winrun의 창 함수에는 32비트 입구를 만들어 서로 부릅니다. 메시지 루프
    (MSG 변환), 창 종류 등록과 조회, 하위 분류(GWL_WNDPROC), 그리기(PAINTSTRUCT)도 32비트
    구조로 바꿔 줍니다. **파이어폭스 윈도우 설치기(Firefox Setup.exe, 7zSD + NSIS)가 처음부터
    끝까지 설치합니다**: 압축 풀기, 요구 사항 검사, 설치 마법사, 플러그인 9개, 본 파일
    80개(363MB)를 C:\Program Files\Mozilla Firefox에, 설치 기록과 제거 정보까지(빌드
    머신에서 약 7초). 레지스트리도 이제 진짜입니다: HKLM과 HKCU를 텍스트 파일 두 개
    (C:\Windows\System32\config\ditto.reg, %USERPROFILE%\ntuser.reg)에 두고, 여러 프로세스가
    잠금(flock)을 걸고 함께 읽고 씁니다. 설치기가 남기는 제거 정보와 파일 형식 연결이
    그대로 남습니다. 설치한 윈도우 프로그램은 시작 메뉴에 타일로 뜹니다: 설치기가
    레지스트리에 남긴 제거 정보(DisplayName, DisplayIcon)를 런처가 읽습니다. 아직 없는 것:
    설치 끝에 띄우는 64비트 firefox.exe(dbghelp.dll이 아직 없음).
    12월 23일 밤: 스팀 설치기(SteamSetup.exe, NSIS)가 `kernel32!CreateMutexW`에서 멈춘 것을
    계기로 32비트 층을 넓게 채웠습니다. 동기화(뮤텍스, 세마포어, 이벤트, 대기 타이머, 4바이트
    SRW 잠금·조건 변수·INIT_ONCE), Toolhelp, WoW64, 모듈과 메모리 조회, 보안 기술자, 셸
    폴더, 소켓(ws2_32, 번호로 가져오기 포함), UUID, 테마·DPI·IME 함수 등 약 680개에 32비트
    서명이나 변환이 생겼고, 64비트 인자(`SetFilePointerEx`, `VerSetConditionMask`)와 64비트
    결과(edx:eax), OVERLAPPED의 32비트 배치도 바로잡았습니다. 실행 비트가 없는 .exe도
    경로로 실행됩니다. 시험은 `make check-pe32`. 스팀 설치 파일은 빌드 머신의 망 정책으로
    내려받지 못해 직접 돌려 보지는 못했습니다. 이어서 .lnk 바로 가기(셸의 ShellLink 개체,
    32비트와 64비트), 잠금 없는 SList, GDI 함수 약 125개(32비트 프로그램의 DIB는 4GiB 아래),
    로캘·문자 A 함수 몇 개를 더해, Firefox 설치기가 시작 메뉴와 바탕 화면 바로 가기까지
    만듭니다.
  - 옛 16비트(DOS, Win16)는 마지막에 봅니다.
  - 그래픽: GDI → Direct3D 9/11 → 12. Direct3D는 Vulkan 위에 올립니다(DXVK 방식).
- **할 수 없는 것으로 분명한 것:** 커널 안티치트와 윈도우 커널 드라이버를 요구하는
  프로그램, 특정 하드웨어 동글을 요구하는 프로그램은 목표에서 빠집니다.

### 1월 8일까지 현실적인 범위

- 우분투 64비트 프로그램 대부분을 apt로 깔고 띄움(Xwayland 포함), 호환성 시험 첫 숫자.
- Claude Code가 Ditto 안에서 돌아감.
- 윈도우 64비트 설치 파일(NSIS·Inno)과 간단한 Win32 앱.
- 32비트 리눅스·윈도우는 시작까지, 스팀 게임과 Direct3D 11 이상은 1월 8일 뒤입니다.
