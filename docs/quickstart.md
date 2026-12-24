# Ditto 시작하기

빌드하지 않고 바로 켜 보는 안내입니다. `make dist`가 만든 폴더(또는 받은 폴더)에
다음 파일이 있습니다.

| 파일 | 쓰는 곳 |
|---|---|
| `run.bat` / `run.sh` | 윈도우 / 맥·리눅스에서 QEMU로 켜기 (화면, 네트워크, 소리 포함) |
| `ditto.qcow2` | Ditto 디스크(리눅스 프로그램 포함). run.sh·run.bat이 이것으로 켭니다. 깐 것이 남습니다 |
| `ditto-usb.img.xz` | 같은 디스크를 USB 메모리에 쓰는 압축 이미지 (Rufus, balenaEtcher) |
| `ditto.img` | (리눅스 프로그램 없는 꾸러미에만) 작은 디스크 이미지 |
| `ditto.bin`, `ditto-initramfs.cpio` | 커널과 램디스크. QEMU의 `-kernel`이나 GRUB으로 켤 때 |
| `ditto-update.img` | 새 Ditto(커널, 램디스크, 부트로더)를 쓰던 `ditto.qcow2`에 넣는 업데이트 파일 (아래 "업데이트") |
| `quake.qcow2`, `q3.qcow2` | (있으면) 게임 디스크: GLQuake, Quake III 엔진 + OpenArena. 압축된 QEMU 디스크라 그대로 붙습니다 |
| `버전.txt` | 어느 커밋으로 만들었는지 |

## 1. QEMU 설치

- **윈도우**: <https://qemu.weilnetz.de/w64/>에서 설치 파일을 받아 기본 폴더
  (`C:\Program Files\qemu`)에 설치합니다.
- **맥**: `brew install qemu`
- **리눅스(우분투)**: `sudo apt install qemu-system-x86`

## 2. 켜고 끄기

- **윈도우**: `run.bat`을 두 번 누릅니다.
- **맥·리눅스**: 터미널에서 `sh run.sh` (실행 권한이 있으면 `./run.sh`도 됩니다)

QEMU 창이 Ditto의 화면입니다. 부트로더가 3초 기다렸다가 켜지고(Enter는 바로,
`E`는 커널 명령줄 고치기), 화면에 한국어 셸이 뜹니다. `run`을 띄운 명령 창이나
터미널은 직렬 콘솔로, 커널이 부팅하며 찾은 장치(사운드 카드, 네트워크 카드
등)와 오류가 여기에 나옵니다. 셸을 화면 대신 이 창에서 쓰고 싶으면 부트로더에서
`E`를 누르고 `console=ttyS0`을 넣습니다.

끌 때는 `poweroff`. `ditto.qcow2`로 켜면 디스크(2번 파티션)가 Ditto의 루트라서 바꾼 것이
모두 남습니다. `/etc`의 설정, 홈 폴더, `pkg install`로 깐 것, 받은 파일 ([filesystems.md](filesystems.md)). 처음 상태로 돌리려면 꾸러미의 `ditto.qcow2`를 다시 복사하면 됩니다.
`ditto.img`와 게임 디스크는 `snapshot=on`이라 끄면 처음으로 돌아갑니다.

설정은 환경 변수로 바꿉니다(윈도우는 `set 이름=값` 뒤에 `run.bat`).

| 변수 | 뜻 |
|---|---|
| `CPUS=4` | CPU 수 (기본 4) |
| `MEM=2048M` | 메모리 (기본 2048M) |
| `FAST=1` | 하드웨어 가상화(리눅스 KVM, 인텔 맥 HVF, 윈도우 WHPX). 훨씬 빠르지만 아직 시험하지 못한 길입니다. 이상하면 빼고 켜 주세요 |
| `TABLET=0` | USB 태블릿 없이 PS/2 마우스만 씁니다(아래 "마우스") |
| `UEFI=1` | (`run.sh`만) BIOS 대신 UEFI 펌웨어(OVMF)로 켭니다. 요즘 PC가 켜는 길과 같습니다. 펌웨어가 없으면 우분투는 `sudo apt install ovmf`, 다른 곳에 있으면 `UEFI=/경로/OVMF.fd` |

마우스: `run.sh`·`run.bat`은 가상 USB 태블릿을 붙여 켜므로 마우스가 QEMU 창에
잡히지 않고 그대로 드나듭니다. `TABLET=0`으로 켜면 PS/2 마우스만 남고, 그때는 창을
누르면 마우스가 잡히며 Ctrl+Alt+G(맥은 Ctrl+Option+G)로 뺍니다.

### 업데이트: 쓰던 디스크에 새 Ditto 넣기

새 꾸러미를 받았을 때 `ditto.qcow2`를 새것으로 바꾸면 깐 프로그램과 파일이 사라집니다.
대신 쓰던 폴더에 새 꾸러미의 **`ditto-update.img`, `ditto.bin`, `ditto-initramfs.cpio`,
`run.sh`** 네 개만 덮어 쓰고(`ditto.qcow2`는 그대로) 한 번

```sh
sh run.sh update
```

를 합니다. 새 커널로 한 번 켜져서 디스크의 부트 메뉴에 새 Ditto를 넣고 꺼집니다.
그다음부터는 그냥 `sh run.sh`로 새 Ditto가 켜집니다(`KERNEL=1`은 필요 없습니다).
부트로더가 메뉴를 보여 줍니다.

```
  1. Ditto 2026-12-24 abc1234   (default)
  2. Ditto (before the update)
```

새것이 잘 안 되면 켤 때 **2**를 누르면 전 것으로 켜집니다. 업데이트 중에 꺼져도
디스크는 전처럼 켜지고, `sh run.sh update`를 다시 하면 됩니다. 옛 디스크의 1번
파티션은 커널 하나만 들어가는 크기라, 처음 한 번은 `qemu-img`로 디스크 끝에 256 MiB를
붙여 거기에 부트 파티션 4를 만듭니다(루트 파일 시스템은 그대로). 디스크 안에서는
`ditto update --list`가 메뉴를, `sudo ditto update 파일`이 USB나 내려받은
`ditto-update.img`로 같은 일을 합니다. 실제 PC(USB나 디스크에 쓴 Ditto)도 같습니다.
자세한 것은 [booting.md](booting.md).

## 3. 먼저 해 볼 것

**한글.** 한/영 키, 오른쪽 Alt, 또는 Shift+Space로 바꿉니다. 명령과 오류 메시지,
`--help`가 모두 한국어입니다.

```sh
ditto-cmd --list         # 명령어 목록
ls --help
uname -a
```

**녹화와 재생.** Ditto만의 기능입니다. 프로그램 실행을 녹화해 두면 시계가
흘러도, 파일이 바뀌어도 똑같이 다시 돕니다.

```sh
ditto-rr record -o 시간.drr sh -c 'echo 안녕; date'
ditto-rr replay 시간.drr     # 몇 분 뒤에 해도 녹화 때의 시각이 그대로 나옴
ditto-rr info 시간.drr       # 무엇이 녹화됐나
ditto-rr debug 시간.drr      # 앞뒤로 움직이는 디버거 (help로 명령 보기)
```

**창 시스템.** `dwin`을 치면 켜집니다. 왼쪽 아래 단추나 Windows 키로 앱 런처를
열고, 터미널, 파일, 텍스트 편집기, 시계, 시스템 정보, 그림판, 3D 게임 "빛 동굴"(리눅스판, 윈도우
.exe판, OpenGL판)을 켭니다. 런처에서는 이름을 치면 바로 찾고(한글 초성 `ㄱㄹㅍ`,
영어 `paint`도 됨) Enter로 켭니다. 창은 제목줄을 끌어 옮기고 오른쪽 아래 모서리로
크기를 바꾸고, 제목줄을 두 번 누르면 화면 가득, Alt+Tab으로 바꿉니다.
끝내기는 런처의 "창 시스템 끝내기" 또는 Ctrl+Alt+Backspace.

**윈도우 프로그램.** 윈도우용 .exe를 이름만 쳐서 실행합니다(창 시스템의 터미널에서
치면 창이 뜹니다). 런처의 "동굴 OpenGL"이 바로 윈도우용 OpenGL
프로그램입니다.

**소리.** 컴퓨터의 스피커로 나옵니다.

```sh
tone 440                 # 440Hz를 1초
tone -t 2 -v 30 660      # 2초, 작게
volume 60                # 크기
cat /proc/ditto/sound    # 카드 상태
```

**네트워크.** 켜질 때 DHCP로 주소를 받습니다.

```sh
ifconfig
fetch -I http://example.com/     # HTTP 머리글 받기 (HTTPS는 아직 없음)
httpd /                          # 이 컴퓨터 브라우저에서 http://127.0.0.1:8080/
```

**한랭(한국어 프로그래밍 언어).**

```sh
cat > 팩토리얼.han <<끝
수를 팩토리얼 란 {
    만약 (수 <= 1) 라면 {
        1을 돌려주다.
    }
    수 * (수 - 1을 팩토리얼)를 돌려주다.
}
(10을 팩토리얼)를 말하다.
끝
han 팩토리얼.han                  # 3628800
```

**여러 CPU.** `cat /proc/ditto/smp`가 CPU마다 한 일을 보여 줍니다.

**게임** (게임 디스크가 있을 때). 셸에서 디스크를 붙이고 창 시스템을 켠 뒤,
런처 → 터미널에서 켭니다. `run`은 GLQuake 디스크를 `/dev/vdb`, Quake III
디스크를 `/dev/vdc`로 붙입니다.

```sh
mkdir -p /games/quake /games/q3      # 먼저, 창 시스템을 켜기 전 셸에서
mount /dev/vdb /games/quake
mount /dev/vdc /games/q3
dwin
sh /games/quake/quake.sh     # 터미널에서: GLQuake (LibreQuake 데이터)
sh /games/q3/q3.sh           # Quake III 엔진 + OpenArena
```

둘 다 윈도우용 .exe 그대로이고, 그림은 CPU가 그리며, 소리도 납니다. 다만
QEMU가 하드웨어 가상화 없이 돌면 **초당 3~10장**으로 느립니다(아래 "알려진
문제"). 게임 창을 누르면 마우스가 게임에 잡히고, Esc가 게임 메뉴입니다.

**리눅스 프로그램.** 리눅스 프로그램과 그 라이브러리(bash, python3, git, GTK 3,
ImageMagick)는 Ditto와 한 나무에 있습니다(`/usr/bin`, `/usr/lib`). 이름만 쳐서 실행하고,
프로그램의 화면은 Ditto 창에 뜹니다.

**Firefox.** 디스크에 Firefox가 들어 있으면(`make dist LINUX=1
FIREFOX=firefox-*.tar.xz`로 만든 꾸러미) 런처의 "Firefox" 타일이나 터미널의
`firefox 주소`로 켭니다. 처음 켜면 Mozilla의 "Firefox 사용을 환영합니다" 화면이
나오는데, 이용 약관과 데이터 수집에 동의할지는 직접 고르시면 됩니다. Firefox의 보안
샌드박스(seccomp 필터, 사용자 이름공간)는 리눅스에서처럼 켜져 있습니다.

**프로그램 받아 깔기.** `pkg install 이름`이 리눅스 프로그램을 받아 디스크에 깔고(필요한
것도 함께), `linux 이름`이 그것을 실행합니다. `pkg search 낱말`, `pkg remove 이름`,
`pkg list`, `pkg update`도 있습니다. 인터넷이 되어야 합니다. 깐 프로그램 중
`.desktop` 파일이 있는 것(창 프로그램 대부분)은 시작 메뉴에 타일로 뜨고, 누르면
창이나 터미널로 실행됩니다. `dwin --apps`가 시작 메뉴의 목록을 글로 보여 줍니다.

**AppImage.** 파일 하나가 앱인 리눅스 프로그램(`앱.AppImage`)은 받은 그대로
`chmod +x 앱.AppImage; ./앱.AppImage`로 돌아갑니다(1형·2형, 예전 런타임과 새 런타임 모두,
FUSE로 붙여서). 실행 권한이 없어도 `appimage run 앱.AppImage`가 붙여 주고 돌립니다. 시작 메뉴에
올리려면 `pkg install ./앱.AppImage`, 또는 파일 관리자에서 그 파일을 열고 "넣고 실행"을 누릅니다.
파일은 `~/Applications`에 복사되고(받은 파일은 그대로), 그 안의 `.desktop`과 아이콘이
`~/.local/share/applications`와 `~/.local/share/icons`에 들어가 타일이 생깁니다. 빼기는
`pkg remove 이름`(또는 파일 이름)이고 `~/Applications`의 복사본도 지웁니다. `pkg list`,
`appimage list`가 넣은 것을 보여 주고 `appimage info 파일`이 종류·이름·판을 알려 줍니다.
FUSE를 못 쓰는 곳에서는 `--appimage-extract-and-run`처럼 풀어서 실행합니다. 시작 메뉴는
`~/.local/share/applications`(다른 프로그램이 넣은 것도)와 Flatpak의 내보낸 앱
(`/var/lib/flatpak/exports`, `~/.local/share/flatpak/exports`)도 읽습니다.

**사용자와 셸.** 창 시스템의 앱(터미널, 파일, 리눅스·윈도우 프로그램)은 리눅스 데스크톱처럼
보통 사용자(uid 1000, 처음 이름 `user`)로 돕니다. 스팀처럼 관리자(root)로는 아예 켜지지 않는
프로그램이 있고, 관리자로 돌면 아무 파일이나 바꿀 수 있기 때문입니다. 홈은 `/home/user` 하나이고
다운로드·문서·사진·음악·동영상·바탕화면 폴더가 있으며, Firefox가 받은 파일은 `~/다운로드`에
들어가 파일 관리자 왼쪽 목록에서 바로 보입니다. 사용자는 audio·video·input 그룹에 들어 있어
소리와 화면을 씁니다. `user`가 이름을 보여 주고 `user rename 새이름`이 바꿉니다. 터미널의 셸은
**fish**입니다(자동 제안, Tab 완성, 한글 입력). `chsh -s bash`처럼 바꿀 수 있습니다. 관리자 일은
`sudo 명령`(암호 없음)으로 하고, `pkg`는 알아서 관리자로 apt를 부릅니다.

**오픈소스 고지.** `notices`가 Ditto와 함께 배포되는 저작물의 목록을, `notices
이름`이 그 저작권과 사용 허가 전문을 보여 줍니다.

## 4. 실제 PC에서 (USB)

`ditto-usb.img.xz`를 USB 메모리(9GB 이상)에 통째로 씁니다. 윈도우는 Rufus("DD 이미지"
방식)나 balenaEtcher가 압축된 채로 받고, 맥·리눅스는 `xz`로 풀며 `dd`로 씁니다.

```sh
xz -dc ditto-usb.img.xz | sudo dd of=/dev/sdX bs=4M conv=fsync   # sdX를 꼭 확인. 통째로 덮어씀
```

PC의 부팅 메뉴(보통 켤 때 F12, F11, Esc 중 하나)에서 USB를 고릅니다. BIOS로
켜는 PC와 UEFI로만 켜는 요즘 PC 모두 같은 USB로 부팅됩니다. **실제 PC는 아직
시험하지 못했습니다.** 지금 알고 있는 한계는 이렇습니다.

- 켜지면 먼저 `hwinfo`를 쳐 보세요. CPU(이름, 코어·스레드, AVX2 같은 기능),
  메모리, 화면, 디스크, PCI 장치 하나하나와 Ditto 드라이버가 있는지를 한국어로
  보여 줍니다. 노트북의 GeForce RTX 4060과 Radeon 780M 같은 그래픽칩은 이름으로
  나옵니다(그래픽 드라이버는 다음 차례라 아직 "드라이버 없음"). 이 화면을 사진으로
  남겨 두면 다음 드라이버 작업에 그대로 쓰입니다.
- 요즘 CPU(AMD Zen 4 같은 XSAVE를 쓰는 CPU)에서 부팅 직후 커널이 멈추던 버그를
  12월 20일에 고쳤습니다. `make check-cpus`가 Zen 4(EPYC-Genoa) 모델에서 전체
  시험을 돌립니다.
- UEFI PC는 설정에서 **보안 부팅(Secure Boot)을 꺼야** 합니다. 켜져 있으면
  펌웨어가 서명 없는 Ditto 로더를 거절합니다.
- 화면은 BIOS PC에서는 부트로더가 VESA BIOS로, UEFI PC에서는 펌웨어의 그래픽
  출력(GOP)으로 1024x768 그래픽 모드를 켭니다(UEFI에서 그 크기가 없으면 지금
  화면 그대로). 화면이 깨지거나 검으면 로더에서 `E`를 눌러 명령줄에
  `fb=800x600`을 넣어 보세요. BIOS PC에서는 `fb=off`(텍스트 모드, 한글과 창
  시스템 없음)도 됩니다.
- 랜카드는 인텔 PRO/1000(e1000, 82574L) 계열만 압니다.
- SATA 디스크와 CD 드라이브는 AHCI로 보입니다(`/dev/sda`, `/dev/sr0`). BIOS
  설정에서 SATA 모드가 RAID나 "Intel RST"로 되어 있으면 보이지 않으니 AHCI로
  바꿔야 합니다. M.2 NVMe SSD는 `/dev/nvme0n1`로 보입니다. 어느 경우든 Ditto 자체는 램디스크로
  돌기 때문에 셸까지는 뜹니다. **PC 디스크에 쓰기 전에는 꼭 백업하세요.**
  `mount`만 하고 읽기만 해 보는 것을 권합니다.
- 키보드와 마우스는 PS/2와 USB(요즘 PC의 USB 3 컨트롤러, xHCI) 모두 됩니다.
  USB 메모리를 꽂으면 `/dev/sdb`처럼 보입니다. xHCI가 없는 옛 PC에서는 PC 설정의
  "USB legacy support"가 켜져 있으면 USB 키보드가 대개 됩니다. USB 때문에 문제가
  생기면 로더에서 `E`를 눌러 명령줄에 `usb=off`를 넣어 보세요.
- 소리는 HD Audio(2004년 무렵부터의 거의 모든 PC)와 AC'97을 압니다. HD Audio는
  라인 출력, 스피커, 헤드폰 단자를 모두 켜서 같은 소리를 냅니다. 노트북에 따라
  기종별 고침이 필요한 코덱은 소리가 안 날 수 있습니다. 모니터의 HDMI 소리는
  아직 안 됩니다.

## 5. 알려진 문제

- **빠르기.** QEMU가 하드웨어 가상화 없이(TCG) 돌면 명령을 하나하나 번역해서
  실제보다 약 20배 느립니다. 셸과 명령어는 괜찮지만 3D 게임은 초당 3~10장입니다.
  `FAST=1`은 이 문제를 풀 길이지만 아직 시험하지 못했습니다.
- **윈도우 프로그램**: 64비트만, DirectX와 OpenGL 2.0 이상(셰이더)은 없습니다.
  32비트 .exe는 돌기 시작했지만 부를 수 있는 함수가 아직 적습니다. 없는 함수를 부르면
  그 이름을 말하고 멈춥니다.
- **소리**는 한 번에 한 프로그램만 냅니다. 녹음은 없습니다.
- **네트워크**는 HTTP까지입니다(HTTPS, IPv6 없음).
- 맥의 QEMU 창에서 한/영 키가 안 먹으면 오른쪽 Option(Alt)이나 Shift+Space를
  씁니다.

이상한 점이 있으면 화면 사진이나 명령 창의 글을 그대로 알려 주시면 됩니다.
명령 창(직렬 콘솔)에 커널 메시지가 다 남습니다. `dmesg`로도 볼 수 있습니다.
