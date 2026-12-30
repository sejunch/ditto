# Ditto

**모든 실행을 다시 돌릴 수 있는 운영체제.**

Ditto는 x86-64용 운영체제입니다. 부트로더부터 커널, 셸, 명령어, 어셈블러와
링커까지 처음부터 새로 만들었고, 리눅스 프로그램을 고치지 않고 그대로
돌립니다. 그리고 다른 운영체제에 없는 것이 하나 있습니다.

> **어떤 프로그램이든 실행을 녹화해 두었다가, 똑같이 다시 돌리고, 거꾸로
> 되감아 볼 수 있습니다.** 커널이 직접 합니다.

```
root@ditto:~# ditto-rr record -o run.drr fetch http://10.0.2.2:8000/small.txt
ditto-rr: /bin/fetch 녹화를 시작합니다 → run.drr
안녕, Ditto! 호스트에서 왔습니다
ditto-rr: 녹화 끝: 사건 14개, 1.8KiB, 프로그램은 종료 코드 0

root@ditto:~# fetch http://10.0.2.2:8000/small.txt       # 서버를 끈 뒤
fetch: 10.0.2.2:8000에 연결하지 못했습니다: 연결을 거부당했습니다

root@ditto:~# ditto-rr replay run.drr                    # 그래도 재생은 똑같이
ditto-rr: /bin/fetch 재생을 시작합니다 (사건 14개)
안녕, Ditto! 호스트에서 왔습니다
ditto-rr: 재생 끝: 일치: 사건 14개를 녹화대로 재생함; 프로그램은 종료 코드 0 (녹화: 종료 코드 0)

root@ditto:~# ditto-rr debug run.drr                     # 되감기 디버거
```

(실제 출력입니다. 포트 번호만 읽기 쉽게 바꿨습니다.)

한 번만 일어나는 버그, 다시 일으키기 힘든 버그를 녹화 한 번으로 붙잡아 두고
원하는 만큼 앞뒤로 들여다볼 수 있습니다. 리눅스에서는 rr 같은 도구가 성능
카운터와 seccomp를 빌려 힘들게 하는 일을, Ditto는 커널이 처음부터 그것을
염두에 두고 만들어졌기 때문에 시스템 호출 입구 한 곳에서 해결합니다.

## 무엇이 들어 있나

| | |
|---|---|
| **녹화·재생·되감기** | 시간, 난수, 파일 내용, 시그널, 스레드 순서, 네트워크로 받은 바이트까지 녹화. 프로세스 트리 전체. 감시점과 거꾸로 실행(`rc`, `rs`, `rn`)이 되는 디버거 ([docs/record-replay.md](docs/record-replay.md)) |
| **리눅스 호환** | 리눅스 시스템 호출, ELF 실행(동적 링크 포함), `/proc`, `chroot`. 우분투 24.04의 bash, coreutils, python3, perl, git, gcc, make, vim이 고치지 않고 돌아감 (`make check-linux`). 우분투의 X 서버 Xvfb와 X 프로그램(ImageMagick display, GTK 3)도 그대로 돌아감 (`tools/mkrootfs.c`의 `--with-x`, 유닉스 소켓과 System V 공유 메모리로 MIT-SHM). **Mozilla의 Firefox 162**가 고치지 않고 돌아가 한글 페이지와 자바스크립트를 그림 (`make check-firefox`) |
| **윈도우 호환** | 64비트 윈도우 프로그램(.exe)을 이름만 쳐서 실행. Wine 없이 kernel32·ntdll·C 런타임·user32·gdi32 등 함수 약 2,400개를 직접 짬. 창을 여는 프로그램은 Ditto 창 시스템 안에 자기 창으로 뜸. OpenGL 1.1(opengl32·glu32)의 함수 336개 전부와 1.2~1.5(멀티텍스처, 3D 텍스처, 큐브맵, 그림자 지도, 텍스처 결합과 DOT3, S3TC 압축 텍스처, 버퍼 객체, 가림 질의 등)를 CPU로 그려 줌. 프로그램이 가져온 DLL 불러오기, 구조적 예외, C++ 예외(FH3·FH4)와 RTTI, 윈도우 소켓(ws2_32), winmm 타이머와 `waveOut` 소리(사운드 카드로 나감). 윈도우용 ripgrep 등이 고치지 않고 돌아감 (`make check-pe`, [docs/windows.md](docs/windows.md)) |
| **여러 CPU** | CPU를 여러 개 켜서 프로그램의 스레드를 나란히 돌림. 커널은 큰 잠금 하나로 지키고(녹화·재생의 "한 번에 하나" 가정을 그대로 둠), 다른 CPU의 TLB를 무효화 요청으로 맞추고, CPU마다 덱을 두고 노는 CPU가 훔쳐 옴. 녹화되는 프로그램은 CPU 0에서 돌아 CPU 수와 상관없이 같은 기록. OpenGL은 그리기를 나머지 CPU에 넘겨 Quake III가 CPU 넷에서 3.1배 빠름 (`make test CPUS=4`, `make check-q3 CPUS=4`, [docs/smp.md](docs/smp.md)) |
| **소리** | 인텔 HD Audio(요즘 PC의 소리, QEMU `-device intel-hda`)와 AC'97 사운드 카드 드라이버와 OSS 방식의 `/dev/dsp`·`/dev/mixer`. 샘플레이트 변환, 지연을 고르는 조각 크기, 논블로킹과 `poll`. `play`(WAV, 8~32비트·실수·5.1), `tone`, `volume` 명령. 윈도우 프로그램의 `waveOut`도 카드로 나와서 GLQuake와 Quake III에서 소리가 남. 녹음한 소리로 음 높이·길이·끊김을 재는 시험 (`make check-sound`, [docs/sound.md](docs/sound.md)) |
| **네트워크** | 커널 TCP/IP (RFC 9293, NewReno 혼잡 제어, RFC 6298 재전송), UDP, ICMP ping 소켓, 유닉스 소켓(fd 넘기기 포함), virtio-net과 인텔 e1000 랜카드. `dhcp`, `ping`, `fetch`, `nc`, `httpd` 등 ([docs/networking.md](docs/networking.md)) |
| **HTTPS** | 라이브러리 없이 직접 짠 TLS 1.3·1.2 클라이언트: X25519·P-256·P-384, AES-GCM·ChaCha20-Poly1305, RSA·ECDSA 서명 확인, X.509 인증서 사슬과 이름 확인, Mozilla 루트 인증서 112개. `fetch https://...`와 `tls` 명령. 실제 github.com과 연결되고, HTTPS로 받은 것도 녹화·재생됨 (`make check-crypto check-tls`, [docs/tls.md](docs/tls.md)) |
| **파일 시스템** | 저널링 디스크 파일 시스템 DittoFS(`mkfs.dittofs`, `fsck.dittofs`). 다른 OS의 디스크도 그대로: ext2/3/4·FAT32·exFAT 읽기·쓰기, ISO 9660·NTFS 읽기. ramfs, tmpfs, devfs, procfs. MBR/GPT 파티션. 디스크는 virtio-blk, 실제 PC의 SATA(AHCI) 디스크·CD 드라이브, NVMe SSD, USB 메모리 ([docs/filesystems.md](docs/filesystems.md)) |
| **USB** | USB 3 컨트롤러(xHCI)와 허브, 키보드(한/영 키와 두벌식 그대로)·마우스·태블릿, USB 메모리·카드 리더·외장 디스크(`/dev/sdb`), 꽂고 빼기 (`make check-usb`, [docs/usb.md](docs/usb.md)) |
| **창 시스템** | 디스플레이 서버 dwin과 창 관리자: 둥근 창과 부드러운 그림자, 마우스로 끌기·크기 바꾸기, Alt+Tab, 작업 표시줄. 앱 런처에서 이름이나 초성으로 찾기(`ㄱㄹㅍ` → 그림판). 터미널(한글 입력), 시계, 시스템 모니터, 그림판, [파일 관리자와 텍스트 편집기](docs/apps.md) (`make check-win`) |
| **3D와 게임** | CPU로 그리는 3D 엔진 r3d(원근 보정 텍스처, 밉맵, 빛, 안개, 틈 없는 래스터화)와 1인칭 동굴 게임 "빛 동굴". 같은 게임을 윈도우 .exe로도, OpenGL로 그리는 .exe로도 빌드해 Ditto의 Win32 계층으로 창에 띄움. 호스트, Ditto, 윈도우판에서 같은 그림이 비트 단위로 나오고, 한 판을 녹화해 그대로 재생 (`make check-3d`, [docs/graphics.md](docs/graphics.md)) |
| **GLQuake** | id Software의 GLQuake(1997, GPL 소스)를 윈도우 .exe 그대로 빌드해 Ditto 창 안에서 실행. 게임 데이터는 자유 데이터 LibreQuake를 소스에서 빌드. 데모 세 개를 끝까지 재생 (`make check-quake`, [ports/quake](ports/quake/README.md)) |
| **Quake III 엔진** | Quake III Arena의 엔진(ioquake3, GPL)을 윈도우 .exe와 DLL로 빌드하고, SDL 대신 Win32 위에 새로 쓴 작은 층으로 돌림. 자유 게임 OpenArena로 봇과 대전, 데모 녹화·재생, Ditto 창 안에서 실행 (`make check-q3`, [ports/ioq3](ports/ioq3/README.md)) |
| **한글** | 그래픽 콘솔에 한글을 바로 그리고 두벌식으로 입력. 셸, 명령어, 오류 메시지, 도움말이 모두 한국어 우선 ([docs/console.md](docs/console.md)) |
| **스스로 빌드** | 어셈블러 `das`(GNU as와 바이트 단위로 같은 출력), 링커 `dld`, `ditto-link`. Ditto 안에서 프로그램을 빌드 |
| **한랭** | 한국어 프로그래밍 언어 한랭(hanlang)이 기본 스크립트 언어. 컴파일러를 Ditto의 도구로 빌드해 넣음. 한랭의 창 프로그램은 Ditto 창에 뜨고, GPU 프로그램(광선 추적 등)은 셰이더를 CPU 코어 전부로 나눠 돌림 (`hanray`, [ports/hanlang](ports/hanlang/README.md)) |
| **부팅** | 자체 BIOS 부트로더와 UEFI 부트로더, 둘 다 들어 있어 어느 PC든 켜지는 USB용 디스크 이미지, 또는 GRUB/QEMU의 Multiboot ([docs/booting.md](docs/booting.md)). 실제 PC에서는 `hwinfo`가 CPU, 메모리, PCI 장치와 Ditto 드라이버 유무를 한국어로 보여 줌. 요즘 CPU 모델(Zen 4)에서도 전체 시험 (`make check-cpus`) |
| **셸과 명령어** | 작업 제어와 한글을 아는 줄 편집기가 있는 셸 `dsh`, `sed`와 `hwinfo`를 포함한 명령어 약 90개가 든 `ditto-cmd` |

![Ditto의 바탕화면: 터미널과 시계](docs/img/desktop.png)

*Ditto의 창 시스템 dwin. 터미널과 시계가 떠 있습니다.*

![앱 런처에서 한글로 찾기](docs/img/launcher.png)

*왼쪽 아래 단추나 Windows 키로 여는 앱 런처. 한글 초성이나 쓰는 중인 글자로도 찾습니다.*

![Ditto의 창 시스템에서 도는 3D 게임 빛 동굴](docs/img/dcave-ditto.png)

*Ditto의 창 시스템에서 도는 3D 게임 "빛 동굴". 모든 그림을 CPU가 그립니다.*

![Ditto의 창 시스템에서 도는 GLQuake](docs/img/glquake-ditto.png)

*Ditto의 터미널에서 `winrun glquake.exe`로 띄운 GLQuake(윈도우용 .exe 그대로). 그림은 winrun의 OpenGL이 CPU로 그립니다.*

![Ditto의 창 시스템에서 도는 Quake III 엔진과 OpenArena](docs/img/openarena-ditto.png)

*Ditto의 터미널에서 `winrun ioquake3.exe`로 띄운 Quake III 엔진(ioquake3)과 OpenArena. 역시 윈도우용 .exe 그대로입니다.*

![Ditto의 창 안에 뜬 Firefox](docs/img/firefox-on-ditto.png)

*Mozilla가 배포하는 Firefox 162 리눅스판을 고치지 않고 Ditto에서 실행한 화면. 우분투의 X 서버 위에서 돌고, `dxview`가 그 화면을 Ditto 창에 보여 줍니다. 런처의 "Firefox" 타일이나 터미널의 `firefox` 명령으로 켭니다.*

![Ditto의 창 안에 뜬 우분투 GTK 3 프로그램](docs/img/gtk3-on-ditto.png)

*우분투 24.04의 Xvfb와 GTK 3 프로그램을 고치지 않고 Ditto에서 실행하고, `dxview`가 그 X 화면을 Ditto 창에 보여 줍니다. 마우스와 키 입력도 X로 전달됩니다 (`sh /linux/ditto/x.sh 프로그램`, [docs/quickstart.md](docs/quickstart.md)).*

앞으로의 계획(가상 GPU 드라이버, Vulkan, 스팀 게임)은 [docs/roadmap.md](docs/roadmap.md)에 있습니다.

## 빠르게 해 보기

필요한 것: `clang`, `ld.lld`, `musl-gcc`, `cc`(빌드 도구 `tools/*.c`를 `build/host`에 만듦),
`qemu-system-x86_64`. 빌드 도구와 시험 프로그램은 모두 C로 짰습니다
(`check-tls`와 `check-crypto`는 OpenSSL의 libssl·libcrypto 헤더가 있으면 그것과 맞춰
보고, 없으면 건너뜁니다).
시험한 것은 우분투 24.04(clang 18, GCC 13)입니다. 더 새 컴파일러(아치 등)에서는
새 경고가 빌드를 멈추지 않도록 경고를 오류로 바꾸지 않고(`make WERROR=-Werror`로
되돌림), 아치의 musl 자리(`/usr/lib/musl/lib`)도 찾아 씁니다.

```sh
make            # 커널, 명령어, 이미지
make run        # QEMU 창에서 부팅 (한글 화면, 네트워크 카드 포함)
make run-serial # 이 터미널에서 부팅
make disk       # build/ditto.img: USB에 쓰면 PC에서 부팅
```

빌드하지 않고 켜 보려면 `make dist`가 만드는 `dist/` 폴더(이미지, 윈도우·맥·리눅스용
실행 스크립트, 게임 디스크)와 [docs/quickstart.md](docs/quickstart.md)를 보세요.

부팅하면 한국어 로그인 셸이 뜹니다. `ditto-cmd --list`가 명령어 목록이고,
모든 명령은 `--help`로 한국어 도움말을 보여 줍니다. `LANG`을 영어로 두면
영어로 말합니다.

## 덱(deque)으로 짠 커널

Ditto 커널의 중심 자료 구조는 양쪽 끝에서 넣고 뺄 수 있는 큐, **덱**입니다.
천세준이 설계한 덱 기반 CPU와 DeckOS에서 온 생각으로, 어느 끝에 넣느냐로
급함과 "온도"를 표현합니다.

- **스케줄러**: I/O에서 막 깬 작업은 앞에(다음에 바로 실행), 시간을 다 쓴
  작업은 뒤에. 한가한 CPU는 바쁜 CPU 덱의 **뒤**에서 훔쳐 옵니다(캐시에서
  가장 식은 작업).
  실시간 작업(`SCHED_FIFO`·`SCHED_RR`)은 우선순위 순의 두 번째 덱에 서고, 보통
  작업은 nice 값의 무게만큼 조각을 받습니다([docs/smp.md](docs/smp.md#우선순위)).
- **페이지 할당기**: 방금 풀린 페이지는 캐시에 따뜻하므로 앞에, 부팅 후
  한 번도 안 쓴 페이지는 뒤에.
- **녹화 기록**: 녹화는 뒤에 붙이고, 되감기 커서는 양쪽으로 걷습니다.
- **TCP**: 순서가 뒤바뀐 세그먼트를 덱에 모았다 이어 붙입니다.

덱은 객체 안에 노드를 품는 방식이라 넣을 때 메모리를 할당하지 않습니다
([kernel/include/kernel/deck.h](kernel/include/kernel/deck.h)).

## 시험

Ditto는 시험으로 지켜집니다. 모두 QEMU에서 진짜로 부팅해서 돌립니다.

```sh
make check            # 커널 단위 시험 52개
make test             # 사용자 공간 시험 23묶음 (make test T=net 처럼 하나만)
make test CPUS=4      # 같은 시험을 CPU 4개로 (어느 시험이든 CPUS=N)
make check-boot       # 부팅해서 사람처럼 명령을 쳐 보기
make check-boot-disk  # BIOS와 자체 부트로더로 부팅해서 같은 시험
make check-boot-uefi  # 같은 디스크를 UEFI 펌웨어(OVMF)로 부팅해서 같은 시험
make check-net        # virtio·e1000·e1000e 카드로 DHCP, ping, HTTP 양방향, nc, UDP
make check-crypto     # 암호 코드를 OpenSSL libcrypto와 대조, OpenSSL 서버와 TLS 48가지
make check-tls        # Ditto 안에서 https 받기, 인증서 거절 4가지, 녹화·재생
make check-ahci       # SATA 디스크와 CD 드라이브(AHCI): 읽기, 파티션, DittoFS 쓰기, q35 기계
make check-nvme       # NVMe SSD: 512·4K 블록, 파티션, DittoFS 쓰기, 정상 종료, CPU 4개
make check-usb        # USB(PS/2 없이): 키보드·마우스·태블릿, 허브, USB 메모리 읽기·쓰기, 꽂고 빼기
make check-sound      # AC'97과 HD Audio 출력을 녹음해 음 높이, 길이, 끊김, 크기 재기
make check-screen     # 화면에 한글을 쳐서 화면 픽셀을 글꼴과 맞춰 읽기
make check-ext4 check-fat check-exfat check-iso check-ntfs  # 다른 OS의 파일 시스템
make check-linux      # 우분투의 진짜 프로그램들 (bash, python3, gcc, git...)
make check-pe         # 윈도우 프로그램 (ripgrep, C++ 예외, DLL, 창과 GDI, 소켓과 winmm)
make check-win        # 창 시스템을 키보드와 마우스로 써 보기
make check-3d         # 3D 엔진과 게임: 호스트와 같은 그림인지, 녹화·재생, 화면에서 걷기
make check-quake QUAKE_GAME=DIR  # GLQuake: 데모 끝까지, Ditto 안에서, 창에 그리기 (데이터는 ports/quake)
make check-q3 Q3_GAME=DIR        # Quake III 엔진 + OpenArena: 봇 대전 녹화, 재생, Ditto 창 (데이터는 ports/ioq3)
make check-fs check-disk check-das check-dld check-hanlang
```

## 소스 둘러보기

```
boot/          부트로더: BIOS (MBR, 2단계)와 UEFI (BOOTX64.EFI)
kernel/arch    x86-64: 부팅, GDT/IDT, 페이지 테이블, APIC, 여러 CPU, 시스템 호출 입구
kernel/core    시작, 시간, 인터럽트, 부팅 정보, 커널 시험
kernel/mm      물리·가상 메모리, 힙
kernel/proc    프로세스, 스레드, 시그널, ELF, 덱 스케줄러
kernel/fs      VFS, DittoFS, ext4, FAT, exFAT, ISO 9660, NTFS, ramfs, devfs, procfs, 파이프
kernel/net     인터페이스, ARP, IPv4, ICMP, UDP, TCP, 유닉스 소켓
kernel/rr      녹화·재생과 되감기
kernel/drivers PCI, virtio-blk/net, AHCI(SATA), NVMe, USB(xHCI, HID, 저장 장치), e1000, HD Audio·AC'97 소리,
               직렬, PS/2, 프레임버퍼, 터미널
user/sh        셸 dsh            user/cmd   ditto-cmd 명령어들
user/rr        ditto-rr          user/tc    das, dld, ditto-link, han
user/fs        mkfs/fsck         user/tests 사용자 공간 시험
user/win       창 시스템 dwin과 프로그램들
user/3d        3D 엔진 r3d와 게임 빛 동굴(dcave)
user/w64       윈도우 프로그램 실행기 winrun (PE 로더, kernel32, C 런타임, C++ 예외, user32·gdi32)
user/tls       TLS 1.3·1.2 클라이언트, X.509, 암호 (SHA-2, AES-GCM, ChaCha20, X25519, P-256, RSA)
tools/         이미지 만들기와 시험 도구
certs/         Mozilla 루트 인증서 묶음 (MPL-2.0)
```

커널 약 5만 6천 줄, 사용자 공간 약 9만 4천 줄입니다(C와 어셈블리, 그중 윈도우 호환 winrun이 약 4만 5천 줄(OpenGL 9천 줄 포함), TLS가 약 3천 6백 줄, 3D가 약 4천 5백 줄).

## 아직 없는 것

IPv6, 커널 TLS, 녹음, 옛 USB 컨트롤러(EHCI·UHCI)와 USB 소리·카메라·랜카드, 보안 부팅 서명,
NTFS·ISO 쓰기.
윈도우의 DirectX·Vulkan과 OpenGL 2.0 이상(그래서 셰이더를 쓰는 요즘 3D 게임),
GPU 가속은 아직 없습니다. OpenGL 1.1부터 1.5까지는 CPU로 그리지만 빠르지 않습니다(QEMU
안에서 320x240 한 장에 약 0.1초). 3D는 CPU로만 그립니다([docs/graphics.md](docs/graphics.md),
[docs/windows.md](docs/windows.md)의 "아직 안 되는 것").

---

## English

**Ditto is an x86-64 operating system where every run can be replayed.**

Written from scratch (boot loader, kernel, shell, commands, assembler and
linker), Ditto runs unmodified Linux binaries (Ubuntu 24.04's bash,
python3, perl, git, gcc, vim, dynamically linked) through a
Linux-compatible system call layer, runs unmodified 64-bit Windows programs
(ripgrep and others, with their own DLLs, SEH and C++ exceptions; GUI
programs open their windows in Ditto's window system through its own
user32 and gdi32, and OpenGL 1.1-1.5 programs through a software opengl32
and glu32) through its own PE loader and Win32 layer written
without Wine, and has its
own window system and a software 3D engine with a first-person cave game
that draws bit-identical frames on the host, in Ditto, and as a Windows
.exe running in a Ditto window. id Software's GLQuake (1997), built from its
GPL source as an unmodified Win32 .exe, plays its demos to the end in a Ditto
window on the free LibreQuake data (ports/quake), and the Quake III Arena
engine (ioquake3) with the free OpenArena game runs the same way, bots,
demos and all (ports/ioq3). Its distinctive
feature is deterministic record and replay built into the kernel: record
any process tree once, replay it exactly (time, randomness, file contents,
signals, thread interleaving, network input), and step backwards through it
in a rewind debugger with watchpoints and reverse-continue. It runs
threads on several CPUs at once (a big kernel lock keeps the kernel's
one-thing-at-a-time model that recording relies on; recorded programs stay
on CPU 0 so a recording does not depend on the CPU count); its OpenGL hands
triangle setup and drawing to the other CPUs, so Quake III runs 3.1 times
faster on four CPUs than on one.

It mounts ext2/3/4, FAT and exFAT read-write and ISO 9660 and NTFS
read-only, from virtio disks, a PC's SATA disks and CD drives (AHCI), NVMe SSDs
or USB sticks. It drives USB 3 (xHCI) controllers, hubs, keyboards, mice and
tablets. It also has a TCP/IP stack with the Linux socket API, virtio-net and
Intel e1000 drivers, HTTPS through its own TLS 1.3/1.2 client (X25519,
P-256/P-384, AES-GCM, ChaCha20-Poly1305, X.509 chains to the Mozilla roots;
`fetch https://...` and a `tls` command, docs/tls.md), sound through Intel HD Audio and AC'97 as OSS `/dev/dsp`,
the DittoFS journaling file system, a Hangul framebuffer console
with Korean input, its own BIOS and UEFI boot loaders (one USB image boots
either kind of PC), a self-hosting toolchain (`das`
assembler, `dld` linker) and the Korean programming language hanlang as its
scripting language. Messages and help are Korean-first and switch to
English with `LANG`.

`make run` boots it in QEMU; `make disk` makes a USB-bootable image; `make
check`, `make test` and the `check-*` targets run the test suites in QEMU.

## 라이선스

MIT. [LICENSE](LICENSE)를 보세요. 글꼴은 GNU Unifont에서 고른 것이며 그
라이선스는 [fonts/README.md](fonts/README.md)에 있습니다.

저장소 안에서 MIT가 아닌 것은 이것뿐입니다.

- `fonts/`: GNU Unifont 글리프, GPL 2판 이상(font embedding exception). [fonts/README.md](fonts/README.md)
- `certs/ca-certificates.crt`: Mozilla 루트 인증서 목록, MPL 2.0. [certs/README.md](certs/README.md)
- `ports/quake/*.patch`, `ports/ioq3/*.patch`: GPL 프로그램(Quake, ioquake3, OpenArena)에 대는 패치라 원본과 같은 GPL 2판 이상. 원본 소스와 게임 데이터는 저장소에 없고 빌드할 때 받습니다.
