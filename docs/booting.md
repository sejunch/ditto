# 부팅

Ditto는 세 가지 방법으로 부팅합니다.

| 방법 | 명령 | 쓰는 것 |
|------|------|---------|
| QEMU에 커널을 바로 | `make run`, `make run-serial` | QEMU의 Multiboot 로더 |
| 디스크 이미지 | `make disk`, `make run-disk` | BIOS → Ditto 부트로더 (`boot/`) |
| GRUB | `multiboot /ditto.bin` + `module /ditto-initramfs.cpio initramfs` | GRUB |

커널(`build/ditto.bin`)은 Multiboot 1 커널입니다. 그래서 어느 로더로든 같은
파일이 부팅됩니다.

## 디스크 이미지와 Ditto 부트로더

```sh
make disk                       # build/ditto.img (약 8 MiB)
make run-disk                   # QEMU가 PC처럼 BIOS로 부팅
sudo dd if=build/ditto.img of=/dev/sdX bs=4M conv=fsync   # USB 메모리에 쓰기
```

`make dist`는 이 이미지와 QEMU 실행 스크립트를 `dist/`에 모읍니다
([quickstart.md](quickstart.md)).

USB 메모리에 쓰면 BIOS로, 또는 UEFI의 레거시(CSM) 모드로 켜는 PC에서
부팅됩니다. `dd`는 대상 장치를 통째로 덮어쓰므로 장치 이름을 꼭 확인하세요.
UEFI만 되는 기계에서 부팅하는 로더는 아직 없습니다.

### 이미지의 모양

```
LBA 0          MBR (boot/mbr.S)과 파티션 표
LBA 1..64      2단계 로더 (boot/loader.S, 32 KiB 안)
1 MiB          파티션 1 (종류 0xDA, 활성): 커널, 그다음 4 KiB 경계에 initramfs
```

`tools/mkdisk.py`가 이미지를 만듭니다. 커널 파일의 Multiboot 헤더를 읽어서
"어디에 몇 바이트를 올리고 어디로 뛸지"를 로더의 헤더에 적어 두기 때문에,
로더는 시키는 대로 복사만 하면 됩니다. `--data 파일`을 주면 파일 시스템
이미지(예: DittoFS)를 파티션 2로 함께 넣습니다.

### 로더가 하는 일

1. MBR이 BIOS의 LBA 읽기(INT 13h, AH=42h)로 2단계 로더 64섹터를 `0x8000`에
   읽고 뛰어갑니다.
2. 로더는 화면과 첫 번째 직렬 포트에 **함께** 인사합니다. 화면이 없는
   서버도, 자동 시험도 직렬 포트로 부팅 과정을 볼 수 있습니다.
3. 몇 초(기본 3초) 키를 기다립니다. Enter는 바로 부팅, `E`는 커널 명령줄
   편집입니다. 편집은 키보드로도 직렬 포트로도 됩니다(Backspace, Ctrl-U).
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

### 명령줄

| 항목 | 뜻 |
|------|----|
| `console=ttyS0` | 로그인 셸을 화면 대신 직렬 포트에 |
| `fb=off` | 그래픽 화면을 쓰지 않고 VGA 텍스트 모드 |
| `fb=1280x720` | 화면 크기 (로더의 VESA 모드, 또는 커널이 표준 VGA에 요청) |
| `init=경로` | PID 1로 돌릴 프로그램 (기본 `/sbin/init`) |
| `ktest` | 커널 단위 시험을 돌리고 끄기 |

이미지에 넣을 기본 명령줄은 `make disk DISK_CMDLINE="console=ttyS0"`,
기다리는 시간은 `DISK_TIMEOUT=0`(기다리지 않음)으로 바꿉니다.

## 시험

```sh
make check-boot        # QEMU -kernel로 부팅해서 셸을 써 봄 (21가지)
make check-boot-disk   # BIOS와 Ditto 부트로더로 부팅, 로더 편집기로 명령줄을
                       # 바꾼 뒤 같은 시험 (28가지, VESA 화면 포함)
```

VESA 모드 고르기는 QEMU의 네 가지 그래픽 카드(`-vga std`, `cirrus`, `virtio`,
`vmware`)에서 확인했습니다. cirrus는 1024x768에서 24비트 모드만 주기 때문에
24비트 화면이 되고, 콘솔과 창 시스템(dwin) 모두 그대로 그립니다.

`check-boot-disk`는 이미지를 virtio 디스크로 달기 때문에, 커널이 자기가
부팅한 디스크와 파티션(`/dev/vda`, `/dev/vda1`)을 보는지도 기록에 남습니다.
