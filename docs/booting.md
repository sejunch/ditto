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
| `efi=noruntime` | UEFI 런타임 서비스(펌웨어 변수)를 쓰지 않음. `/sys/firmware/efi`가 생기지 않고 `ditto install`은 부팅 항목 넣는 법만 알려 줌 |
| `efi=test-fault-set` | 시험용: 첫 SetVariable 호출을 펌웨어가 낸 페이지 폴트처럼 일부러 실패시킴(`make check-install`). 런타임 서비스가 꺼지고 `ditto install`은 부팅 항목 넣는 법을 보임 |

이미지에 넣을 기본 명령줄은 `make disk DISK_CMDLINE="console=ttyS0"`,
기다리는 시간은 `DISK_TIMEOUT=0`(기다리지 않음)으로 바꿉니다. 두 값은
BIOS 로더의 헤더와 EFI 파티션의 `DITTO.CFG`에 똑같이 들어갑니다.

## 업데이트 (`ditto update`)

켜 둔 채로 새 판을 찾아 받는 것(업데이트 서버, USB, 설정 앱)은 [update.md](update.md)에 있습니다.

설치한 디스크(QEMU의 `ditto.qcow2`, USB나 PC 디스크에 쓴 Ditto)에 새 커널과
initramfs를 넣는 명령입니다. pkg 훅이 아니라 따로 둔 명령인 것은, 리눅스 꾸러미와
상관없이 부팅 이미지(커널 + initramfs, 곧 `/usr/lib/ditto`)를 바꾸는 일이기
때문입니다.

```sh
sudo ditto update                      # 새 판을 찾아서: 붙인 디스크, USB, 업데이트 서버 (update.md)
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

**설치한 디스크(GPT).** `ditto install`로 PC 디스크에 넣은 Ditto에서도 같은 명령입니다.
`ditto update`는 0번 섹터가 보호 MBR이면 GPT를 읽어(두 사본과 CRC가 맞지 않으면 아무것도
바꾸지 않고 멈춤) Ditto 부트 종류(`…DA01`)의 파티션을 찾고(여럿이면 `\EFI\Ditto\DITTO.CFG`의
`bootpart=`로 고름), 그 첫 섹터를 USB의 0번 섹터처럼 다룹니다. 위의 다섯 단계가 그대로
돌되 자리가 다릅니다.

- 커널과 initramfs는 부트 파티션 안, 1 MiB부터의 빈자리에만 씁니다. 메뉴가 두 칸만 남기므로
  512 MiB면 늘 자리가 있고, 그래도 모자라면 아무것도 바꾸지 않고 멈춥니다(다른 디스크와
  달리 파티션을 새로 만들지 않음).
- UEFI 로더는 ESP의 `\EFI\Ditto\`에서만 바꿉니다: 새 로더를 `dittox64.new`로 쓰고 다시
  읽어 본 뒤, 쓰던 로더를 `dittox64.old.efi`로 복사해 두고, `dittox64.new`를 `dittox64.efi`
  위로 이름을 바꿔 덮습니다. 어느 순간에도 `dittox64.efi`는 있습니다. `\EFI\BOOT`,
  `\EFI\Microsoft`, 리눅스의 폴더, `DITTO.CFG`는 건드리지 않습니다.
- 펌웨어 부팅 항목: `dittox64.old.efi`가 있으면 그것을 가리키는 `Boot####` "Ditto (이전)"을
  쓰고(있으면 그 번호를 다시 씀) `BootOrder`에서 "Ditto" 항목 바로 뒤에 둡니다("Ditto"가 순서에
  없으면 맨 끝, `BootOrder`가 아예 없으면 만들지 않음). `dittox64.old.efi`가 없으면(손으로 지웠으면)
  다음 `ditto update`가 그 항목을 지우고 순서에서 뺍니다. 다른 항목과 그 순서는 건드리지 않습니다.
  `BootOrder`나 `Boot####`를 읽지 못하면(EIO 등) 이 단계만 멈추고 아무것도 쓰지 않습니다. 읽지
  못한 `BootOrder`를 빈 것으로 여겨 다시 쓰는 일은 없습니다. 펌웨어 변수가 없으면(BIOS, `-kernel`)
  건너뜁니다.
- 로더의 다른 벌은 부트 파티션의 1..64 또는 65..128 섹터, 넘어가는 한 번의 쓰기는 부트
  파티션의 첫 섹터입니다.

쓰기마다 부트 파티션 안인지 먼저 확인하므로 GPT, 디스크의 0번 섹터, 다른 파티션은 읽기만
합니다. 전원이 나가도 USB와 똑같이 그 앞이면 전 메뉴로, 뒤면 새 메뉴로 켜지고, 새 커널이
안 되면 UEFI 로더의 메뉴에서 **2**를 누릅니다. 새 UEFI 로더가 아예 켜지지 않으면 펌웨어의
부팅 메뉴(F12 등)에서 "Ditto (이전)"을 고르거나, 항목이 없으면 "Boot from file"로
`\EFI\Ditto\dittox64.old.efi`를 켭니다. `/etc`는 USB와 같이 새 이미지로
켤 때 init이 맞춰 넣습니다(바꾼 파일은 그대로, 새 판은 `이름.ditto-new`).
`ditto update --list`는 어느 파티션의 메뉴인지도 보입니다.

| 명령줄 | 뜻 |
|------|----|
| `ditto.boot=N` | 로더가 붙임: 메뉴의 어느 칸(일련번호)으로 켰는지 |
| `ditto.update=auto` | 부팅하자마자 붙은 디스크의 업데이트 파일을 넣음 (`=장치`나 `=경로`도) |
| `ditto.update.then=poweroff` | 업데이트 뒤에 끔 |

## 디스크에 설치 (`ditto install`)

USB로 켠 Ditto를 PC의 내장 디스크(GPT, 512바이트 섹터)에 설치합니다
(`user/sbin/install.h`, GPT는 `user/sbin/gpt.h`). 쓰는 순서와 주의할 것은
[quickstart.md](quickstart.md#pc-디스크에-설치하기-ditto-install)에 있습니다.

```sh
ditto install --list                                   # 디스크와 파티션만
sudo ditto install                                     # 묻는 대로
sudo ditto install --disk nvme0n1 --free [N]           # (a) 빈 공간에 (가장 큰 곳, 또는 N번째)
sudo ditto install --disk nvme0n1 --replace nvme0n1p3  # (b) 고른 파티션 자리에
sudo ditto install --disk nvme0n1 --whole              # (c) 디스크 전체
... --dry-run                                          # 계획만 보이고 끝
... --remove-windows-boot                              # \EFI\Microsoft와 Windows Boot Manager 항목도 (따로 물음)
... --from ditto-update.img                            # USB의 것 대신 이 Ditto를
```

**목록.** 디스크마다 모델, 크기, 연결(`nvme`, `sata`, `usb`, `virtio`: 커널의
`/proc/ditto/disks`)과 GPT 파티션(번호, 크기, 종류 GUID의 이름, 첫머리로 알아본 파일
시스템과 이름표: ext2/3/4, btrfs, xfs, f2fs, NTFS, FAT, exFAT, 스왑, LUKS, LVM, DittoFS)을
보입니다. NTFS가 든 기본 데이터 파티션과 마이크로소프트 예약·복구·LDM 파티션에는 "윈도우로
보임", EFI 시스템 파티션에는 "EFI 시스템 파티션", 리눅스 종류이거나 리눅스 파일 시스템이 든
파티션에는 "리눅스"가 붙고, 빈 공간(1 MiB 경계로 자른 것)도 차례대로 나옵니다. Ditto가 켜진
디스크(루트가 있는 디스크, 또는 Ditto 자신의 MBR 모양인 USB)는 "Ditto가 켜진 디스크"로
표시되고 설치 대상이 되지 않습니다. 파티션이 붙어 있는(mount) 디스크도 거절합니다.

**막는 것.** (b)에서 EFI 시스템 파티션, 리눅스 파티션(리눅스의 모든 종류 GUID, BIOS 부트,
또는 리눅스 파일 시스템·스왑·LUKS·LVM이 든 것), Ditto가 켜진 디스크는 고를 수 없습니다.
고른 파티션들이 서로 떨어져 있으면(사이에 다른 파티션) 거절합니다. GPT가 없거나 두 사본 중
하나라도 CRC가 틀리거나 서로 다르거나 예비 머리가 디스크 끝에 없으면, (c) 말고는 거절하고
리눅스의 `gdisk`로 고치라고 합니다. 4K 섹터 디스크는 아직 거절합니다.

**확인.** 세 방법 모두 지금의 표와 설치한 뒤의 표를 보인 뒤 직접 적은 확인을 받습니다.
(a)는 디스크 이름(`nvme0n1`), (b)는 지울 파티션마다 그 이름(`nvme0n1p3`), (c)는 디스크
이름과 `지웁니다`. 다르면 아무것도 쓰지 않고 끝납니다. 쓰기 바로 전에 표를 다시 읽어 계획을
세운 뒤에 바뀌었으면 그만둡니다.

**쓰는 것.**

1. GPT: 예비 항목 표와 예비 머리를 먼저, 그다음 주 항목 표와 주 머리(둘 다 CRC-32), 그리고
   fsync. 도중에 끊기면 모두가 먼저 읽는 주 사본이 옛것 그대로 남습니다. 계획이 지목하지
   않은 항목은 디스크에서 읽은 바이트 그대로(이름, 속성까지) 돌아가고, 보호 MBR은 (c)에서만
   새로 씁니다. 새 파티션은 1 MiB 경계에 놓고, 종류 GUID와 무작위 고유 GUID(버전 4)를 줍니다.
   다시 읽어 맞춰 보고, 커널에 `BLKRRPART`로 표를 다시 읽게 합니다(자리가 그대로인 파티션은
   건드리지 않음).
2. **Ditto 부트** 파티션(종류 `D1770B00-7DA0-4C0F-9E5A-0B0071D0DA01`, 512 MiB): USB와 같은
   부트 메뉴를 파티션 첫머리에 둡니다. 첫 섹터가 쓰고 있는 로더 벌을 가리키고("DTMB"),
   1..64와 65..128 섹터에 로더와 메뉴 두 벌, 1 MiB부터 커널과 initramfs. 메뉴의 주소는 디스크
   전체의 LBA입니다. 커널과 initramfs는 USB 메뉴에서 지금 켠 칸(CRC-32를 맞춰 봄)의 것이고,
   명령줄은 USB의 것에서 `ditto.root=`, `ditto.boot=`를 빼고 `ditto.root=PARTUUID=…`를 붙인
   것입니다. 쓴 것은 모두 다시 읽어 맞춰 봅니다.
3. **Ditto 루트**(종류 `…DA02`, 나머지 전부, 2 GiB 이상): `mkfs.dittofs`로 만들고, 지금의
   루트(`/`, USB의 2번 파티션)를 파일 하나하나 옮깁니다. 소유자, 권한, 시간, 심볼릭 링크,
   하드 링크, 장치 파일을 그대로 두고, 빈 구멍은 구멍으로 둡니다. 다른 파일 시스템(`/proc`,
   `/dev`, `/run`, 붙인 디스크)은 폴더만 만듭니다. USB가 메모리로 켜져 있으면(루트가 램디스크)
   빈 채로 두고, 처음 켤 때 init이 새 루트를 만듭니다.
4. **EFI 시스템 파티션**: `\EFI\Ditto\dittox64.efi`(USB의 `BOOTX64.EFI`)와
   `\EFI\Ditto\DITTO.CFG`(`bootpart=` 부트 파티션의 고유 GUID)만 씁니다. 다른 폴더(리눅스의
   GRUB이나 systemd-boot, `\EFI\Microsoft`, `\EFI\BOOT`)는 건드리지 않습니다. (c)에서는 새
   ESP(512 MiB, FAT32, 4 KiB 클러스터)를 만듭니다.
5. **펌웨어 부팅 항목**: `/sys/firmware/efi/efivars`가 있으면 `Boot####`("Ditto",
   GPT 하드 디스크 노드와 파일 경로 `\EFI\Ditto\dittox64.efi`, efibootmgr가 만드는 모양)을
   쓰고 `BootOrder` 맨 앞에 둡니다. 예전 설치의 "Ditto" 항목이 있으면 그 번호를 다시 씁니다.
   쓸 수 없으면(BIOS나 `-kernel`로 켰거나 펌웨어가 런타임 서비스를 주지 않으면) 이유와 함께
   펌웨어 설정의 "Add Boot Option"이나 리눅스의 `efibootmgr --create --disk /dev/nvme0n1
   --part N --label Ditto --loader '\EFI\Ditto\dittox64.efi'`로 넣는 법을 보입니다.
   변수를 읽거나 쓰다 펌웨어가 오류를 내도(EIO) 마찬가지이고, 그때는 그 뒤로 펌웨어 변수를
   더 건드리지 않습니다. 읽지 못한 `BootOrder`를 "없음"으로 여겨 다른 항목을 지우는 일은
   없습니다. 이 단계는 맨 끝이라, 그 전에 쓴 파티션 표와 파티션, ESP는 이미 다 쓰고 sync한
   뒤입니다. 디스크는 항목 없이도 펌웨어의 "Boot from file"(`FIDittodittox64.efi`)로 켜집니다.
6. (`--remove-windows-boot`, 따로 `윈도우부트지움`을 적은 뒤) `\EFI\Microsoft`와 설명이
   "Windows Boot Manager"인 펌웨어 항목을 지우고 `BootOrder`에서 뺍니다.

**설치 앱이 쓰는 것 (`--porcelain`, `--windows-boot-only`, `settings install`).** 창으로
설치하는 앱(`user/win/dinstall.c`, 아래 "설치 앱")은 디스크를 직접 다루지 않고 `ditto install`을
그대로 부릅니다. 그 앱이 읽도록
`--list`와 `--dry-run`에 `--porcelain`을 붙이면 표 대신 한 줄에 하나씩, 탭으로 나눈 기록을
냅니다:

```
live    1                                     # USB로 켰는지
disk    이름 섹터수 크기 연결 모델 상태 이유  # 상태: ok, nogpt, bad, boot, readonly, mounted
row     표 장치 섹터수 크기 종류 파일시스템 이름 표시 막는이유
                                              # 표: list, before, after; 빈 공간은 장치 "-", 종류 "free"
                                              # 표시: esp, windows, linux, ditto, new (쉼표로)
                                              # 막는이유: (b)에서 고를 수 없는 까닭, 고를 수 있으면 빈칸
plan    디스크 크기 연결 모델
do      하는 일 한 줄
confirm 할말 적을것                           # 명령이 묻는 확인, 묻는 차례대로
confirm-later 할말 윈도우부트지움            # --remove-windows-boot: 설치 뒤에 따로 묻는 것
dry-run 아무것도 쓰지 않았습니다
```

`confirm` 줄은 명령이 실제로 물을 확인과 같은 표(`plan_confirms`)에서 나오므로, 앱은 같은
것을 같은 차례로 적게 하고, 사용자가 적은 그대로를 명령의 입력으로 넘깁니다. 명령은 그것을
다시 맞춰 보므로 앱이 확인을 건너뛸 길은 없습니다. 거절은 그대로 `ditto install: …`(종료 상태
1)입니다.

`ditto install --disk nvme0n1 --windows-boot-only`는 설치가 끝난 디스크에서 6번 단계만
따로 합니다(`윈도우부트지움`을 적은 뒤). `--dry-run`이면 확인할 것만 보입니다.

관리자가 아닌 사용자의 앱은 setuid인 `settings`를 거칩니다: `settings --password-stdin install
인자…`는 입력의 첫 줄을 비밀번호로 확인(wheel 그룹, 설정 앱과 같은 길)한 뒤 root로
`/bin/ditto install 인자…`가 되고, 나머지 입력(적은 확인)은 읽지 않고 그대로 넘깁니다.

**설치 앱 ("Ditto 설치", `user/win/dinstall.c`).** USB로 켰을 때만 앱 런처에 타일이 보입니다:
init이 루트 디스크(루트가 메모리면 아무 디스크)의 0번 섹터에 USB의 표시(`DTMB`, 1번 파티션 종류
0xDA)가 있으면 `/run/ditto/live-usb`를 만들고, dwin은 런처를 열 때 이 파일을 봅니다(시험에서는
`DWIN_LIVE_USB=1`/`0`이 대신함). 앱은 위의 기록만으로 화면을 만들고 스스로 정하는 것이 없습니다.

1. 디스크 화면: `--list --porcelain`의 디스크와 행. 상태가 `ok`가 아닌 디스크(USB, 붙어 있거나
   쓰기 금지인 것)는 흐리게 그 이유와 함께, `nogpt`는 디스크 전체로만. 세 방법 단추, (a)에서는
   빈 공간 하나(안 고르면 가장 큰 곳: `--free N`), (b)에서는 막는이유가 빈 파티션만 고를 수 있고
   나머지는 흐리게 막는이유를 보이며 눌러도 고르지 않습니다. 디스크와 행이 창에 다 들어가지 않으면
   (파티션이 많은 디스크) 목록이 스크롤됩니다: 휠, PageUp/PageDown, 위/아래 화살표.
2. 계획 화면: `--dry-run --porcelain`의 지금·설치한 뒤 표(확인 칸이 창 안에 남도록 줄 수를 줄이고
   나머지는 "그 밖에 N개"로), 하는 일, 그리고 `confirm` 줄마다 확인 칸 하나. 모든 칸이 그 줄의 적을것과 바이트까지 같을 때만 "설치"가 켜집니다. 거절이면 명령의
   `ditto install: …`를 상태 줄에 보이고 디스크 화면에 남습니다.
3. 비밀번호: 앱을 열 때 `settings --password-stdin install --list --porcelain`이 비밀번호를
   요구하면(root가 아닌 관리자) 묻고, 앱이 열려 있는 동안 기억합니다. 틀리면 다시 묻습니다.
4. 진행: `settings --password-stdin install --disk … --porcelain`에 비밀번호 줄, 그리고 칸에 적은
   그대로를 한 줄씩 넣고, 출력의 "N. " 단계 줄로 다섯 단계를 보입니다.
5. 결과: "끝났습니다"와 5단계(펌웨어 부팅 항목) 뒤의 출력, 넣지 못했으면 직접 넣는 법. 실패면
   명령이 말한 까닭.
6. "윈도우 부팅 지우기…": 따로 디스크를 고르고 `--windows-boot-only --dry-run --porcelain`의 확인
   (`윈도우부트지움`)을 적은 뒤 `--windows-boot-only`를 돌립니다.

`DINSTALL_DEBUG=파일`이면 그릴 때마다 단추와 칸의 자리와 상태(`at 이름 x y w h on|off|sel`)와
앱의 상태를 적습니다(`tools/dinstalltest.c`가 이것으로 누름).

**켜기.** 펌웨어가 `\EFI\Ditto\dittox64.efi`를 켜면 UEFI 로더(`boot/efi.c`)는
`\EFI\Ditto\DITTO.CFG`를 읽고(없으면 USB처럼 `\DITTO\DITTO.CFG`), 디스크 0번 섹터가 보호
MBR이면 GPT(머리 CRC를 확인)에서 `bootpart=`의 파티션(없으면 Ditto 부트 종류의 첫 파티션)을
찾아 그 첫 섹터를 USB의 0번 섹터처럼 읽습니다. 그다음은 USB와 같습니다. init은
`ditto.root=PARTUUID=`를 디스크마다의 GPT에서 찾아(10초까지 기다림) 루트로 삼습니다. 장치
이름이 USB를 꽂고 뽑는 데 따라 바뀌어도 같은 파티션을 찾습니다.

**UEFI 변수.** UEFI 로더는 펌웨어의 런타임 메모리 한 쪽에 시스템 표의 주소와 런타임
영역들(`EFI_MEMORY_RUNTIME`)의 목록을 적어 `efi_rt=`로 넘깁니다. 커널(`kernel/core/efi.c`)은
그 영역들을 제자리 주소 그대로(SetVirtualAddressMap 없이) 따로 둔 페이지 표에 싣고, 부를 때마다
그 표로 바꿔 인터럽트를 끄고 FPU 상태를 비켜 둔 채 한 번에 하나씩 GetVariable,
GetNextVariableName, SetVariable을 부릅니다. 리눅스처럼 `efivarfs`로
`/sys/firmware/efi/efivars/이름-GUID`(속성 4바이트 + 값)에 보이고, init이 켤 때 붙입니다.
그래서 리눅스의 `efibootmgr`도 Ditto에서 돕니다. 런타임 서비스가 없으면 붙지 않고(ENODEV),
`/sys/firmware/efi`도 생기지 않습니다.

펌웨어의 영역은 메모리 지도의 종류와 속성대로 싣습니다: 장치 메모리(MMIO, MMIO 포트)는
캐시 없이, 실행할 수 없게(NX), RAM은 지도가 허락하면 write-back으로. 런타임 코드와 데이터는
쓰기와 실행을 둘 다 허락합니다. 데이터 영역에서 코드를 돌리는 펌웨어가 있어서, 리눅스도 메모리
속성 표가 없으면 그렇게 합니다. 부를 때는 펌웨어만의 128 KiB 스택(UEFI가 요구하는 크기, 위아래에
가드 페이지)으로 바꾸고, FPU는 비켜 둔 뒤 초기 상태(FNINIT, MXCSR 0x1F80)로 넘깁니다.
펌웨어가 인터럽트를 켜고 돌아오면 다시 끄고 로그에 한 번 적습니다.

**펌웨어가 호출 중에 죽으면.** 런타임 코드는 운영 체제가 보통 하는 SetVirtualAddressMap 없이
제자리 주소로 불리므로, 그렇게 불리면 엉뚱한 곳을 건드리는 펌웨어가 있을 수 있습니다. 호출 중의
CPU 예외(페이지 폴트, #GP, #UD, 펌웨어 스택을 넘친 이중 폴트)는 커널을 멈추지 않습니다.
리눅스의 `efi_crash_gracefully_on_page_fault`처럼, 예외 처리기(`idt.c`가 맨 먼저 `efi_fault`에
물음)가 그 CPU가 펌웨어 페이지 표 위에서 호출 중인 것을 알아보고, 커널의 CR3와 스택과
레지스터(`efi_call.S`가 호출 전에 적어 둔 것)로 돌아가 그 호출을 EFI_ABORTED로 끝냅니다.
그리고 이번 부팅 동안 런타임 서비스를 끄고(리눅스의 `EFI_RUNTIME_SERVICES`를 지우는 것과 같음),
로그에 한국어와 영어로 한 줄씩 적습니다:

```
efi: 펌웨어가 런타임 서비스 호출 중에 CPU 예외(page fault)를 냈습니다. 이번 부팅에서는 UEFI 변수를 쓰지 않습니다 (부팅 항목은 펌웨어 설정에서 넣으세요)
efi: the firmware faulted in a runtime service call (page fault, vector 14, error 0, rip 0x..., at 0x...): runtime services are disabled for the rest of this boot
```

그 뒤로는 펌웨어를 다시 부르지 않습니다(상태를 알 수 없으므로). 붙어 있던 efivarfs는 읽기,
쓰기, 찾기, 목록 모두 EIO를 돌려주고, 새로 붙이지도 않습니다(ENODEV). `ditto install`은 그
단계에서 부팅 항목 넣는 법을 보이고 끝납니다. 이런 PC에서 다음부터는 로더에서 `E`를 눌러
명령줄에 `efi=noruntime`을 넣으면 처음부터 펌웨어를 부르지 않습니다.

**아직 없는 것.** 4K 섹터 디스크, 보안 부팅.

## 시험

```sh
make check-boot        # QEMU -kernel로 부팅해서 셸을 써 봄 (21가지)
make check-boot-disk   # BIOS와 Ditto 부트로더로 부팅, 로더 편집기로 명령줄을
                       # 바꾼 뒤 같은 시험 (28가지, VESA 화면 포함)
make check-boot-uefi   # 같은 디스크를 UEFI 펌웨어(OVMF)로: q35 기계 34가지,
                       # pc 기계 31가지
make check-update      # 옛 디스크를 run.sh update로 옮기고, 두 로더의 메뉴,
                       # 2번으로 되돌아가기, 업데이트 중 전원 끊기 (31가지)
make check-install     # ditto install: 윈도우와 리눅스가 든 NVMe 디스크(QEMU)에 세 방법으로
                       # 설치, 거절하는 경우, 호스트에서 GPT·파티션·ESP 확인, OVMF로
                       # 펌웨어 항목과 ESP 경로로 켜기, 설치한 디스크에서 ditto update와 전원 끊기,
                       # 2번으로 되돌아가기, 업데이트가 넣는 "Ditto (이전)" 항목(BootNext로 켜 보기, 파일을
                       # 지우면 항목도), 펌웨어가 호출 중에 죽는 설치, 설치 앱이 읽는
                       # --porcelain 기록과 settings install 길, USB로 켰을 때만의 live-usb 표시 (141가지)
make check-dinstall    # 설치 앱: USB로 켰을 때만 타일, 관리자 비밀번호(틀리면 다시 물음), 파티션 20개인
                       # 디스크에서 스크롤, 막힌 행은 고를 수 없음, (a) 빈 공간 고르기, (c)의 두 칸, 틀린
                       # 이름이면 "설치"가 꺼져 있음, 윈도우 부팅 화면의 확인, 앱으로 (b) 설치와
                       # --windows-boot-only, 호스트에서 GPT·파티션·ESP 확인과 OVMF로 켜기
                       # (installtest --make-images/--check-app, 63가지)
```

`check-install`의 NVMe 디스크는 시험 프로그램(`tools/installtest.c`)이 만듭니다: EFI
시스템 파티션(`\EFI\BOOT`, `\EFI\Microsoft\Boot`, `\EFI\arch-grub`), 마이크로소프트 예약,
NTFS, ext4, 스왑, 빈 공간. 드라이 런과 거절(ESP, ext4, 스왑, USB, 틀리게 적은 이름, 두 번째
확인) 뒤에는 디스크 이미지가 바이트 하나 다르지 않은지 봅니다. 설치마다 호스트에서 두 GPT
사본과 CRC, 계획이 지목하지 않은 항목과 파티션의 바이트, ESP의 다른 파일(`fatcheck`)을 맞춰
보고, NVMe 디스크만 단 채 OVMF로 켜서 루트가 NVMe에 있고 USB의 파일(소유자, 하드 링크,
심볼릭 링크)이 옮겨졌는지 봅니다. (b)는 USB를 OVMF로 켜서 하므로 `ditto install`이 쓴
펌웨어 항목으로 켜지는지, 심어 둔 "Windows Boot Manager" 항목과 `\EFI\Microsoft`가
지워지는지도 봅니다. (a)와 (c)는 `-kernel`로 켜서(펌웨어 변수 없음) UEFI 셸에서 ESP 경로로
켭니다. (d)는 USB를 OVMF로 켜며 UEFI 로더의 편집기에서 명령줄에 `efi=test-fault-set`을 덧붙이고 빈 공간에 설치합니다:
`BootOrder`와 항목은 읽히고 첫 SetVariable에서 펌웨어가 페이지 폴트를 낸 것처럼 됩니다. 커널은
살아 있고, 로그에 두 줄이 있고, efivarfs가 EIO를 주고 다시 붙지 않으며, 설치는 "끝났습니다"와
부팅 항목 넣는 법으로 끝나고, 디스크는 (a)처럼 확인한 뒤 ESP 경로로 켜집니다.
커널 쪽은 `make check`의 `efi_runtime_fault_recovers`가 가짜 펌웨어 함수로 봅니다: 다섯 인자와
펌웨어 스택·페이지 표, 그 위의 efivarfs, 그리고 페이지 폴트, #GP, #UD, 스택 넘침(이중 폴트)
뒤에 커널이 살아 있고 런타임 서비스가 꺼지고 EIO가 나오는지.

끝으로 (b)로 설치한 디스크에서 `ditto update`를 합니다. 업데이트 파일(버전이 6.6.0-dv3x0인
커널, 뒤에 바이트를 붙여 설치한 것과 다르게 만든 UEFI 로더)을 virtio 디스크로 달고 펌웨어
항목으로 켭니다. 먼저 커널을 쓴 뒤(`DITTO_UPDATE_STOP=data`, ESP는 바이트 그대로인지도 봄)와
새 메뉴를 쓴 뒤 넘어가기 전에(`=loader`) QEMU를 죽여도 전 커널과 전 메뉴로 켜지는지, 다음에 끝까지 한 뒤 호스트에서 GPT와 0번 섹터, Ditto의
두 파티션과 ESP 밖의 모든 파티션이 바이트 그대로인지, ESP의 `\EFI\Ditto\` 밖 파일이 그대로이고
`dittox64.efi`가 새 로더, `dittox64.old.efi`가 전 로더, `DITTO.CFG`가 그대로인지 봅니다.
그리고 새 커널이 1번(기본, 지금 켠 것)으로 켜지고, UEFI 로더의 메뉴에서 2를 누르면 전
커널로 켜지는지 봅니다. 펌웨어 항목 "Ditto (이전)"은 로더를 쓴 뒤 끊은 업데이트에서 이미
들어가 있어야 하고(`dittox64.old.efi`를 가리키고 `BootOrder`에서 "Ditto" 바로 뒤), 다시 돌린
업데이트는 그것도 `BootOrder`도 바꾸지 않습니다. 그 항목을 `BootNext`로 한 번 켜면 OVMF가 전
로더(`dittox64.old.efi`)를 켜고 Ditto가 뜨는지, 그리고 `dittox64.old.efi`를 지운 뒤의 `ditto
update`가 그 항목을 지우고 `BootOrder`에서 그 번호만 빼는지 봅니다.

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
