# 부팅

Ditto는 네 가지 방법으로 부팅합니다.

| 방법 | 명령 | 쓰는 것 |
|------|------|---------|
| QEMU에 커널을 바로 | `make run`, `make run-serial` | QEMU의 Multiboot 로더 |
| 디스크 이미지, BIOS | `make disk`, `make run-disk` | BIOS → Ditto 부트로더 (`boot/mbr.S`, `boot/loader.S`) |
| 같은 디스크 이미지, UEFI | `make disk`, `make check-boot-uefi` | UEFI 펌웨어 → Ditto UEFI 로더 (`boot/efi.c`) |
| GRUB | `multiboot /ditto.bin` + `module /ditto-initramfs.cpio initramfs` | GRUB |

커널(`build/ditto.bin`)은 Multiboot 1 커널입니다. 그래서 어느 로더로든 같은
파일이 부팅됩니다.

## 디스크 이미지와 Ditto 부트로더

```sh
make disk                       # build/ditto.img (약 48 MiB)
make run-disk                   # QEMU가 PC처럼 BIOS로 부팅
sudo dd if=build/ditto.img of=/dev/sdX bs=4M conv=fsync   # USB 메모리에 쓰기
```

`make dist`는 이 이미지와 QEMU 실행 스크립트를 `dist/`에 모읍니다
([quickstart.md](quickstart.md)).

USB 메모리에 쓰면 BIOS(또는 UEFI의 레거시 CSM 모드)로 켜는 PC와 UEFI로만
켜는 PC 모두에서 부팅됩니다. 한 이미지에 두 길이 다 들어 있습니다. BIOS는
MBR의 코드를, UEFI 펌웨어는 EFI 시스템 파티션의 `\EFI\BOOT\BOOTX64.EFI`를
실행합니다. `dd`는 대상 장치를 통째로 덮어쓰므로 장치 이름을 꼭 확인하세요.

UEFI의 **보안 부팅(Secure Boot)**이 켜져 있으면 펌웨어가 서명되지 않은
`BOOTX64.EFI`를 거절합니다. PC 설정에서 보안 부팅을 끄고 켜야 합니다.

### 이미지의 모양

```
LBA 0          MBR (boot/mbr.S)와 파티션 표. 416번째 바이트의 디스크 주소 묶음이
               쓰고 있는 로더 벌을 가리키고, 432번째의 "DTMB"가 이 모양의 표시
LBA 1..64      2단계 로더 (boot/loader.S, 32 KiB 안) A벌: 헤더에 부트 메뉴
LBA 65..128    같은 로더 B벌: ditto update가 다음에 쓰는 쪽
1 MiB          파티션 1 (종류 0xDA, 활성): 커널, 그다음 4 KiB 경계에 initramfs,
                 그리고 업데이트가 들어갈 빈자리 (모두 128 MiB 이상)
그 뒤          파티션 3 (종류 0xEF, EFI 시스템 파티션, FAT32 34 MiB 이상):
                 \EFI\BOOT\BOOTX64.EFI   UEFI 로더 (boot/efi.c)
                 \DITTO\DITTO.BIN         디스크를 만든 때의 커널 (메뉴를 못 읽을 때)
                 \DITTO\INITRD.CPI        그 initramfs
                 \DITTO\DITTO.CFG         cmdline=... 과 timeout=...
그 뒤          파티션 2 (종류 0x83, --data를 줄 때만)
(업데이트 뒤)  파티션 4 (종류 0xDA): 1번에 자리가 없던 옛 디스크에 ditto update가
               디스크 끝의 빈자리로 만드는 두 번째 부트 파티션
```

정확한 배치는 `boot/bootfmt.h`가 정합니다(어셈블리 로더, UEFI 로더, mkdisk,
ditto update가 모두 이 파일을 씁니다). 로더 헤더의 부트 메뉴에는 커널이 네 개까지
들어가고, 칸마다 커널과 initramfs가 디스크의 어디에 몇 바이트 있는지, 메모리의
어디로 가는지, CRC-32, 일련번호, 메뉴에 보일 이름(ASCII), 커널 명령줄이 있습니다.

EFI 파티션이 3번 칸을 쓰는 것은 데이터 파티션이 있든 없든 2번
(`/dev/vda2` 등)으로 남게 하려는 것입니다. EFI 파티션의 커널 사본은 UEFI
로더가 펌웨어의 디스크 읽기로 BIOS 로더의 메뉴를 읽지 못할 때만 씁니다. 보통은 두
로더가 같은 메뉴로 1번(과 4번) 파티션의 같은 커널을 켭니다.
FAT32는 호스트에 mkfs.fat이나 mtools가 없어도 되도록 `tools/fat32.c`가
직접 씁니다. 512바이트 클러스터, FAT 두 벌, FSInfo와 6번 섹터의 예비 부트
섹터까지 마이크로소프트 명세대로이고, `tools/fatcheck.c`(따로 만든
검사기)와 Ditto 자신의 FAT 드라이버로 확인합니다. Ditto 안에서는
`mount -t vfat /dev/vda3 /mnt`처럼 열어서 `DITTO.CFG`를 고칠 수 있습니다.
`tools/mkdisk.c`가 이미지를 만듭니다. 커널 파일의 Multiboot 헤더를 읽어서
"어디에 몇 바이트를 올리고 어디로 뛸지"를 로더의 헤더에 적어 두기 때문에,
로더는 시키는 대로 복사만 하면 됩니다. `--data 파일`을 주면 파일 시스템
이미지(예: DittoFS)를 파티션 2로 함께 넣습니다.

### 로더가 하는 일

1. MBR이 BIOS의 LBA 읽기(INT 13h, AH=42h)로 2단계 로더 64섹터(0번 섹터가
   가리키는 벌)를 `0x8000`에 읽고 뛰어갑니다.
2. 로더는 화면과 첫 번째 직렬 포트에 **함께** 인사합니다. 화면이 없는
   서버도, 자동 시험도 직렬 포트로 부팅 과정을 볼 수 있습니다.
3. 부트 메뉴(커널이 둘 이상이면 번호와 이름, 기본에 `(default)`)를 보이고
   몇 초(기본 3초) 키를 기다립니다. Enter는 기본으로 바로 부팅, 숫자는 그 칸의
   커널, `E`는 커널 명령줄 편집입니다. 켜는 칸의 일련번호가 명령줄 끝에
   `ditto.boot=N`으로 붙습니다. 편집은 키보드로도 직렬 포트로도 됩니다(Backspace, Ctrl-U).
4. A20 줄을 켭니다(BIOS → "fast A20" → 키보드 컨트롤러 순서로 시도하고
   매번 확인).
5. BIOS에게 메모리 지도(E820, 없으면 E801)를 받습니다.
6. 커널과 initramfs를 32 KiB씩 1 MiB 아래 버퍼로 읽고, **unreal 모드**
   (보호 모드에 잠깐 들어가 4 GiB 세그먼트 한계를 남겨 둔 실제 모드)로
   1 MiB 위로 복사합니다. BIOS 호출이 이 상태를 지울 수 있어서 복사할
   때마다 다시 들어갑니다. 커널의 bss는 0으로 채웁니다.
7. 그래픽 카드의 VESA BIOS(VBE 2.0 이상)에 화면 모드 목록을 받아, 선형
   프레임버퍼를 가진 직접 색 모드 가운데 하나를 켭니다. 명령줄의 `fb=가로x세로`
   (기본 1024x768) 크기에 32비트가 1순위, 같은 크기 24비트가 그다음, 없으면
   그 안에 들어가는 가장 큰 모드입니다. 고른 모드는 직렬 포트에
   `Screen: 1024x768, 32 bits a pixel`처럼 남고, Multiboot 정보의 프레임버퍼
   항목으로 커널에 넘어갑니다. `fb=off`이거나 VESA가 없으면 텍스트 모드
   그대로입니다. 그래서 QEMU의 표준 VGA가 없는 실제 PC에서도 한글 콘솔과
   창 시스템이 뜹니다.
8. Multiboot 정보(메모리 지도, 명령줄, 모듈, 로더 이름, 부팅 장치, 화면)를 만들고
   32비트 보호 모드로 바꿔 `EAX=0x2BADB002`, `EBX=정보`로 커널에 뛰어갑니다.
   GRUB이나 QEMU가 하는 것과 똑같습니다.

로더 전체가 3 KiB 남짓입니다. 커널은 부팅 기록에 로더 이름을 남깁니다.

```
boot: loader "Ditto boot loader", command line "console=ttyS0"
```

### UEFI 로더가 하는 일

`boot/efi.c`는 EDK II나 gnu-efi 없이, 필요한 UEFI 표만 직접 적은 약
800줄짜리 C 프로그램입니다. clang(윈도우 대상)으로 컴파일하고 lld-link로
PE 파일(`/subsystem:efi_application`)을 만듭니다.

1. 자기를 읽어 들인 파티션(LoadedImage → SimpleFileSystem)의 장치 경로에서
   하드 디스크 마디 앞까지가 같은 블록 장치(BlockIo)를 찾아, 디스크 전체의 0번
   섹터와 그것이 가리키는 BIOS 로더 벌의 부트 메뉴를 읽습니다. 메뉴를 보이고,
   시간을 세는 동안 숫자로 칸을 고르거나 `E`로 명령줄을 고칠 수 있게 합니다.
   고른 칸의 커널과 initramfs를 디스크에서 읽어 CRC-32를 맞춰 보고, 틀리면 다음
   칸을, 다 안 되면 `\DITTO\`의 파일(과 `DITTO.CFG`)을 씁니다. 글은 영어입니다.
   펌웨어 글꼴에 한글이 없기 때문입니다.
2. 커널의 Multiboot 헤더를 먼저 읽어서, 커널이 들어갈 1 MiB 자리를
   다른 무엇보다 먼저 잡습니다(AllocatePages, 주소 지정). 펌웨어가 그
   자리를 이미 쓰고 있으면 빈 쪽만 잡아 두고, 커널은 나중에 옮깁니다.
3. 커널과 initramfs를 1 GiB 아래에 읽습니다. 커널은 자기 페이지 표를
   만들기 전에는 처음 1 GiB만 보기 때문입니다.
4. 그래픽 출력 프로토콜(GOP)로 화면 모드를 고릅니다. 명령줄의
   `fb=너비x높이`, 없으면 1024x768, 그것도 없으면 지금 모드입니다.
   프레임버퍼 주소와 색 배치를 Multiboot 정보에 적습니다.
5. 펌웨어 설정 표에서 ACPI RSDP를 찾아 명령줄에 `acpi_rsdp=0x...`로
   붙입니다. UEFI PC는 커널이 원래 뒤지던 BIOS 영역에 RSDP를 두지 않아도
   되기 때문입니다.
6. 메모리 지도를 받아 ExitBootServices로 펌웨어에서 나옵니다. UEFI의
   메모리 종류를 Multiboot 종류로 바꾸고(부트 서비스 메모리는 이제 빈
   메모리), 정렬하고, 이웃한 같은 종류를 합쳐 64칸 안에 넣습니다.
7. `boot/efitramp.S`로 뜁니다. 이 코드는 자기 GDT를 싣고 32비트 코드로
   넘어간 뒤 페이징과 EFER.LME를 꺼서 롱 모드를 빠져나오고, 그다음에야
   커널을 1 MiB로 복사합니다(2에서 미뤄 둔 경우). 펌웨어의 페이지 표가 그
   자리에 있을 수 있어서, 페이징을 끈 뒤에 복사해야 안전합니다. 마지막으로
   EAX=0x2BADB002, EBX=Multiboot 정보로 커널에 들어갑니다.

커널은 어느 로더가 자기를 불렀는지 모릅니다. 다만 화면이 어디서 왔는지는
기록에 남깁니다.

```
boot: loader "Ditto UEFI", command line "acpi_rsdp=0x3f77e014"
fbcon: 1024x768, 32비트 (UEFI GOP), 글자 128x48칸, 글꼴 161구간
```

### 명령줄

| 항목 | 뜻 |
|------|----|
| `console=ttyS0` | 로그인 셸을 화면 대신 직렬 포트에 |
| `fb=off` | 그래픽 화면을 쓰지 않고 VGA 텍스트 모드 |
| `fb=1280x720` | 화면 크기 (로더의 VESA 모드, 또는 커널이 표준 VGA에 요청) |
| `init=경로` | PID 1로 돌릴 프로그램 (기본 `/sbin/init`) |
| `ktest` | 커널 단위 시험을 돌리고 끄기 |
| `acpi_rsdp=0x주소` | ACPI 표의 시작(UEFI 로더가 붙임). 틀리면 경고하고 BIOS 영역을 뒤짐 |
| `ditto.root=ram` | 디스크의 루트를 쓰지 않고 부팅 이미지(램디스크)로만 켬. 끄면 바뀐 것이 사라짐 |
| `ditto.root=/dev/vda2` | 이 장치를 루트로 (없으면 Ditto 디스크의 2번 파티션을 찾음, [filesystems.md](filesystems.md)) |
| `ditto.shell=경로` | 콘솔의 셸 (기본: 관리자의 로그인 셸, 보통 fish) |

이미지에 넣을 기본 명령줄은 `make disk DISK_CMDLINE="console=ttyS0"`,
기다리는 시간은 `DISK_TIMEOUT=0`(기다리지 않음)으로 바꿉니다. 두 값은
BIOS 로더의 헤더와 EFI 파티션의 `DITTO.CFG`에 똑같이 들어갑니다.

## 업데이트 (`ditto update`)

설치한 디스크(QEMU의 `ditto.qcow2`, USB나 PC 디스크에 쓴 Ditto)에 새 커널과
initramfs를 넣는 명령입니다. pkg 훅이 아니라 따로 둔 명령인 것은, 리눅스 꾸러미와
상관없이 부팅 이미지(커널 + initramfs, 곧 `/usr/lib/ditto`)를 바꾸는 일이기
때문입니다.

```sh
sudo ditto update                      # 붙어 있는 디스크에서 업데이트 파일을 찾아서
sudo ditto update ~/다운로드/ditto-update.img
sudo ditto update /mnt/usb/build       # ditto.bin, ditto-initramfs.cpio, boot/*.bin이 든 폴더
ditto update --list                    # 부트 메뉴: 기본과 지금 켠 것
ditto update --check 파일              # 읽고 SHA-256만 확인
```

업데이트 파일 `ditto-update.img`는 `make update-image`(그리고 `make dist`)가
만듭니다(`tools/mkupdate.c`). 512바이트 머리(`DTUPDATE`, 표 CRC-32) 뒤에 커널 파일,
initramfs, `mbr.bin`, `loader.bin`, `BOOTX64.EFI`가 4 KiB 경계마다 들어 있고, 머리에
저마다의 SHA-256과 메뉴에 보일 이름("Ditto 날짜 커밋")이 있습니다. 파일로도 읽고,
QEMU에 디스크로 붙여도(`-drive file=ditto-update.img`) 첫 섹터로 알아봅니다. 폴더라면
`SHA256SUMS`가 있을 때 그것과도 맞춰 봅니다.

하는 일은 이 순서입니다(`user/sbin/ditto.c`).

1. 업데이트의 모든 SHA-256을 확인하고, 커널의 Multiboot 머리와 initramfs의 cpio를
   봅니다.
2. 부트 파티션(종류 0xDA)에서 메뉴의 어느 칸도 가리키지 않는 빈자리를 찾아 커널과
   initramfs를 쓰고, fsync한 뒤 디스크에서 다시 읽어 맞춰 봅니다. 1번에 자리가 없고
   4번 칸이 비어 있으면 디스크 끝의 빈자리에 부트 파티션 4를 만듭니다(표는 5단계의
   한 번 쓰기에 함께 들어감).
3. EFI 파티션에 새 `BOOTX64.EFI`를 `BOOTX64.NEW`로 쓰고 다시 읽어 본 뒤 이름을
   바꿔 덮습니다.
4. 쓰고 있지 않은 로더 벌에 새 로더와 새 메뉴를 씁니다: 1번 새 커널(기본), 2번은
   지금 켠 커널(`ditto.boot=`로 알아봄, 모르면 전의 기본). 명령줄과 기다리는 시간은
   전의 기본에서 이어받습니다. 다시 읽어 맞춰 봅니다.
5. 0번 섹터만 다시 써서(새 MBR 코드, 새 벌을 가리키는 주소, 파티션 표) 넘어갑니다.

디스크가 보는 것이 바뀌는 것은 5단계의 섹터 하나뿐이라, 어디서 전원이 나가도 그
앞이면 전처럼, 뒤면 새것으로 켜집니다. 메뉴가 가리키는 바이트는 덮어쓰지 않으므로
2번 칸(되돌아갈 길)은 늘 온전합니다. 다시 `ditto update`를 하면 이어서 끝냅니다.
이미 기본인 커널이면 "바꿀 것이 없습니다"로 끝납니다. 메뉴 형식이 생기기 전의
디스크(로더 하나, 커널 하나, `DTOLDR01`)도 같은 길로 옮겨지고, 그 커널이 2번 칸
"Ditto (before the update)"가 됩니다.

부팅할 때 `ditto.update=auto`(또는 `=장치`, `=경로`)를 주면 init이 루트를 잡자마자
업데이트하고, `ditto.update.then=poweroff`면 끕니다. `sh run.sh update`가 이 길입니다.
새 꾸러미의 커널로 한 번 켜서(옛 디스크의 Ditto는 `ditto update`를 모르므로) 업데이트
파일을 두 번째 디스크로 붙이고, 디스크에 자리가 없으면 먼저 `qemu-img resize`로
256 MiB를 늘립니다. 빌드한 그대로 노트북 디스크를 바꾸려면

```sh
make update-disk DISK=~/ditto/ditto.qcow2   # QEMU가 창 없이 켜져서 업데이트하고 꺼짐
```

실제 PC도 같습니다. USB 메모리에 업데이트 파일을 넣어 Ditto에서
`sudo ditto update /mnt/usb/ditto-update.img`를 하면 BIOS 로더와 UEFI 로더가 모두
새 메뉴로 켭니다. USB에 `dd`로 쓴 디스크는 대개 이미지보다 커서 끝에 4번 파티션이
들어갈 자리가 있습니다.

| 명령줄 | 뜻 |
|------|----|
| `ditto.boot=N` | 로더가 붙임: 메뉴의 어느 칸(일련번호)으로 켰는지 |
| `ditto.update=auto` | 부팅하자마자 붙은 디스크의 업데이트 파일을 넣음 (`=장치`나 `=경로`도) |
| `ditto.update.then=poweroff` | 업데이트 뒤에 끔 |

## 시험

```sh
make check-boot        # QEMU -kernel로 부팅해서 셸을 써 봄 (21가지)
make check-boot-disk   # BIOS와 Ditto 부트로더로 부팅, 로더 편집기로 명령줄을
                       # 바꾼 뒤 같은 시험 (28가지, VESA 화면 포함)
make check-boot-uefi   # 같은 디스크를 UEFI 펌웨어(OVMF)로: q35 기계 33가지,
                       # pc 기계 30가지
make check-update      # 옛 디스크를 run.sh update로 옮기고, 두 로더의 메뉴,
                       # 2번으로 되돌아가기, 업데이트 중 전원 끊기 (31가지)
```

`check-boot-uefi`는 먼저 `tools/fat32test.c`의 자체 시험과 `tools/fatcheck.c`
검사를 돌리고, OVMF로 두 번 부팅합니다. q35 기계에서는 로더가 커널을
1 MiB에 바로 놓고, 셸이 뜬 뒤 Ditto의 FAT 드라이버로 EFI 파티션을 열어
봅니다. pc 기계에서는 커널을 나가는 길에 옮기도록(`-DEFI_TEST_COPY`) 만든
로더를 써서, 펌웨어가 1 MiB를 쓰는 PC에서 타는 길을 시험합니다. 두 번 모두
로더 편집기로 명령줄을 바꾸고, ACPI 표, 메모리 지도, GOP 화면을 커널이
받는지 확인합니다. clang, lld-link나 OVMF가 없으면 건너뜁니다.

VESA 모드 고르기는 QEMU의 네 가지 그래픽 카드(`-vga std`, `cirrus`, `virtio`,
`vmware`)에서 확인했습니다. cirrus는 1024x768에서 24비트 모드만 주기 때문에
24비트 화면이 되고, 콘솔과 창 시스템(dwin) 모두 그대로 그립니다.

`check-boot-disk`는 이미지를 virtio 디스크로 달기 때문에, 커널이 자기가
부팅한 디스크와 파티션(`/dev/vda`, `/dev/vda1`)을 보는지도 기록에 남습니다.
