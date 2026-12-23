# 파일 시스템

Ditto는 자기 파일 시스템 DittoFS 말고도 다른 운영 체제가 쓰는 디스크를 그대로
꽂아서 읽습니다. `mount /dev/vdb /mnt`처럼 종류를 적지 않으면 Ditto가 디스크
첫머리를 보고 알아냅니다(`mount -t ext4 ...`처럼 적어도 됩니다).

## 디스크

| 장치 | 이름 | 드라이버 |
|---|---|---|
| 가상 기계의 virtio 디스크 | `/dev/vda`, `/dev/vdb` ... | `drivers/virtio_blk.c` |
| PC의 SATA 디스크·SSD | `/dev/sda`, `/dev/sdb` ... | `drivers/ahci.c` |
| SATA CD·DVD 드라이브 (읽기 전용) | `/dev/sr0` ... | `drivers/ahci.c` |
| NVMe SSD (M.2, PCIe) | `/dev/nvme0n1`, `/dev/nvme1n1` ... | `drivers/nvme.c` |
| USB 메모리, 카드 리더, 외장 디스크 | `/dev/sdb` ... (SATA 디스크와 같은 차례) | `drivers/usb_storage.c` ([usb.md](usb.md)) |

파티션은 뒤에 번호가 붙습니다(`/dev/sda1`, 이름이 숫자로 끝나면 `p`를 넣어
`/dev/nvme0n1p1`). MBR과 GPT를 읽습니다. 리눅스와 같은 이름입니다.

AHCI 드라이버는 회사에 상관없이 PCI 분류(01:06:01)로 컨트롤러를 찾습니다.
2008년쯤 이후의 PC, QEMU의 q35 기계, VirtualBox와 VMware의 SATA 컨트롤러가
모두 이것입니다. 펌웨어가 컨트롤러를 붙잡고 있으면 놓아 달라고 하고(BIOS/OS
handoff), 포트마다 멈췄다가 자기 메모리를 주고 다시 켭니다. 디스크는 48비트
LBA의 DMA 명령으로, CD는 ATAPI 패킷의 SCSI READ(10)으로 읽고 2048바이트 블록을
512바이트 섹터로 나눠 줍니다. 명령이 실패하거나 10초 넘게 걸리면 포트를 다시
켜고 EIO를 돌려줍니다. 인터럽트가 사라져도 100ms마다 살피므로 멈추지 않습니다.

아직 없는 것: RAID("Intel RST") 모드, SATA의 4K 논리 섹터 디스크, 핫플러그,
명령 여러 개를 한꺼번에(NCQ). `make check-ahci`가 QEMU의 ICH9
AHCI로 디스크 읽기(파티션 포함), CD 읽기와 마운트, DittoFS 만들기와 쓰기(호스트의
`fsck.dittofs`와 `tools/dfs.c`로 확인), 다시 부팅해서 읽기, q35 기계와 빈 CD
드라이브를 시험합니다. 실제 PC로는 아직 확인하지 못했습니다.

### NVMe

요즘 노트북과 데스크톱의 M.2 SSD는 SATA가 아니라 NVMe로 말합니다. Ditto의 NVMe
드라이버는 PCI 분류(01:08:02)로 컨트롤러를 찾으니 회사(삼성, WD, SK하이닉스,
인텔...)에 상관없습니다. 컨트롤러를 멈췄다가 관리용 큐를 메모리에 놓고 다시
켜고, 신원(IDENTIFY)을 물어 모델, 일련번호, 펌웨어, 쓰기 캐시를 알아낸 뒤 읽기
쓰기용 큐 한 쌍(64칸)을 만듭니다. 이름공간(namespace)마다 디스크 하나가 생깁니다.

- 블록 크기는 512바이트와 4096바이트(요즘 SSD의 "4Kn")를 모두 압니다. 4K
  디스크에 512바이트 단위로 쓰면 드라이버가 블록을 읽어 그 부분만 바꿔 다시
  씁니다. 그보다 큰 블록이나 블록마다 붙는 메타데이터 형식은 아직 거절합니다.
- 한 번에 64 KiB까지 PRP 목록으로 보냅니다. 인터럽트가 없거나 사라져도 10ms마다
  완료 큐를 살피고, 30초 안에 끝나지 않은 명령은 EIO로 돌려줍니다.
- `sync`는 쓰기 캐시가 있는 SSD에 FLUSH를 보냅니다. 끌 때(`poweroff`,
  `reboot`)는 정상 종료(CC.SHN)를 알려 SSD가 캐시와 자기 표를 정리하게 합니다.
  그렇지 않으면 다음에 켤 때 SSD가 갑작스러운 정전으로 여기고 복구합니다.

`make check-nvme`가 QEMU의 NVMe 컨트롤러 두 개로 512바이트 디스크(파티션 포함)
읽기, 4K 디스크에 DittoFS 만들기와 쓰기(호스트의 `fsck.dittofs`, `tools/dfs.c`로
확인), `dd`로 블록 경계에 걸친 몇 바이트 쓰기(호스트에서 그 자리와 앞뒤가 맞는지
확인), 정상 종료 메시지, CPU 네 개에서 동시에 두 파일 쓰기, q35 기계를
시험합니다. 실제 SSD로는 아직 확인하지 못했습니다.

아직 없는 것: 여러 큐(CPU마다 하나), MSI-X 인터럽트, TRIM(DSM), 전원 상태 관리,
여러 이름공간을 쓰는 공유 SSD 기능.

| 파일 시스템 | 읽기 | 쓰기 | 주로 쓰는 곳 | 시험 상대 |
|---|---|---|---|---|
| DittoFS | ✓ | ✓ (저널링) | Ditto 자신의 디스크 | `fsck.dittofs` (Ditto 것) |
| ext2 / ext3 / ext4 | ✓ | ✓ (아래 조건) | 리눅스 | 호스트의 진짜 `mke2fs`, `e2fsck`, `debugfs` |
| FAT12 / FAT16 / FAT32 (긴 이름) | ✓ | ✓ | USB 메모리, 카메라, 휴대폰 | 호스트의 `mkdosfs`와 Ditto가 명세로 짠 `fatcheck.c` |
| exFAT | ✓ | ✓ | SD 카드, 큰 USB 메모리 | 명세로 짠 `tools/mkexfat.c`, `exfatcheck.c` |
| ISO 9660 (Rock Ridge, Joliet) | ✓ | — | CD, DVD, 설치 이미지 | 명세로 짠 `mkiso.c` |
| NTFS | ✓ | — | 윈도우 디스크 | 명세로 짠 `tools/mkntfs.c`, `ntfsls.c` |
| ramfs, tmpfs, devfs, procfs | ✓ | ✓ | 메모리 위 | — |

**솔직하게 적어 둘 것.** 빌드한 컴퓨터에는 exFAT, NTFS, ISO를 만드는 진짜
도구(exfatprogs, ntfs-3g, xorriso)도, 그것을 마운트할 리눅스 커널도 없었습니다.
그래서 이 셋은 Ditto 커널과 따로, 공개된 형식 설명만 보고 새로 짠 C
도구로 디스크를 만들고 결과를 맞춰 봤습니다. 커널과 도구가 같은 오해를 했다면
시험은 그것을 잡지 못합니다. 윈도우나 리눅스가 만든 실제 디스크로는 아직
확인하지 못했습니다. ext4는 호스트의 진짜 e2fsprogs로 만들고 검사했습니다.

## ext2 / ext3 / ext4

- 한 드라이버가 셋 다 읽습니다. 블록 포인터 방식(ext2/3)과 익스텐트 트리(ext4)
  파일이 섞여 있어도 됩니다.
- **쓰기**는 `mke2fs`가 기본으로 켜는 기능(extents, flex_bg, 64bit,
  metadata_csum, huge_file, dir_nlink, extra_isize)만 있을 때 합니다. 그 밖의
  기능이 있거나, 저널을 다시 돌려야 하는 상태면 읽기 전용으로 올립니다.
- Ditto는 저널을 쓰지 않습니다. 쓰는 동안 "깨끗하지 않음"으로 표시해 두어서
  갑자기 꺼진 뒤에는 `e2fsck`가 살펴보게 합니다.
- 시험(`make check-ext4`): 블록 크기와 기능이 다른 7가지 파일 시스템에 Ditto가
  쓰고, 호스트 `e2fsck -fn`이 깨끗하다고 하는지, 호스트 `debugfs`로 꺼낸 내용이
  Ditto가 본 것과 같은지 봅니다.

## FAT12 / FAT16 / FAT32

- VFAT 긴 이름(한글 포함), 8.3 짧은 이름, 대소문자 무시, 두 FAT 사본 모두 갱신.
- 시험(`make check-fat`): 클러스터 크기가 다른 볼륨에서 읽기·쓰기·이름 바꾸기(대소문자만
  바꾸기 포함), 가득 찬 볼륨, 고리처럼 이어진 체인 같은 손상 볼륨.

## exFAT

- Microsoft exFAT 명세(2019)를 따랐습니다. 연속 파일("FAT 체인 없음"), 흩어진
  체인, 업케이스 표로 대소문자 무시, 엔트리 세트 체크섬, 백업 부트 영역.
- 쓸 때는 윈도우처럼 마운트하는 동안 "volume dirty"를 켜 둡니다.
- 시간은 기록된 시간대 오프셋을 반영해 읽고, UTC로 씁니다.
- 시험(`make check-exfat`): 4 KiB, 512 바이트, 128 KiB 클러스터 볼륨, 가득 찬
  볼륨, 망가진 부트 체크섬(백업에서 읽기 전용으로), 손상 볼륨 3종.

## ISO 9660

- Rock Ridge가 있으면 리눅스처럼 POSIX 이름, 권한, 심볼릭 링크, 깊은 디렉터리
  재배치까지 보여 줍니다. 없으면 Joliet(유니코드 긴 이름), 그것도 없으면
  `README.TXT;1`을 `readme.txt`로 보여 줍니다.
- 시험(`make check-iso`): 세 방식 각각과 손상된 디스크.

## NTFS (읽기 전용)

- 보이는 것: 긴 이름(대소문자 무시, $UpCase 표), 8.3 짧은 이름으로 찾기(목록에는
  안 나옴), MFT 안에 든 작은 파일, 조각난 파일, 희소(sparse) 파일, LZNT1 압축
  파일, 속성 목록으로 여러 레코드에 걸친 파일, 하드 링크, 심볼릭 링크와 정션,
  WSL 심볼릭 링크, $STANDARD_INFORMATION의 시간, 볼륨 이름.
- 절대 경로 링크(`C:\Users`)는 마운트한 곳 기준 상대 경로로 바꿔 보여 줍니다.
- 읽지 않는 것: EFS로 암호화한 파일(권한 없음 오류와 안내 문장), 대체 데이터
  스트림, 보안 설명자(모두 root 소유 0755로 보임), $LogFile.
- 윈도우가 깨끗하게 끄지 않은 볼륨(빠른 시작, 최대 절전)은 경고를 내고 디스크에
  있는 그대로 보여 줍니다. 윈도우에서 완전히 종료한 뒤 읽는 편이 안전합니다.
- 쓰기는 하지 않습니다. 망가뜨렸을 때 되돌리기 어려운 윈도우 디스크라서 쓰기는
  일부러 넣지 않았습니다.
- 시험(`make check-ntfs`): 4 KiB 클러스터(위 기능 전부, 3단 B-트리 디렉터리),
  512 바이트 클러스터(조각난 MFT, 이름 3000개 디렉터리), 64 KiB 클러스터. 손상
  7종: 찢긴 MFT 레코드, 망가진 첫 MFT 레코드($MFTMirr에서 읽음), 망가진 부트
  섹터(마지막 섹터의 백업), 볼륨 밖을 가리키는 런, 오래된 디렉터리 항목, 자기
  자신을 가리키는 인덱스 B-트리, 깨끗하게 꺼지지 않은 볼륨. 모두 알리고, 나머지는
  계속 읽히고, 멈추지 않아야 합니다.

## 파일 변경 알림 (inotify)

리눅스의 inotify(`inotify_init1`, `inotify_add_watch`, `inotify_rm_watch`)가 있어서
Node의 `fs.watch`(libuv), Claude Code, GNU `tail -F` 같은 프로그램이 파일이 바뀌는 것을
기다릴 수 있습니다. 알림은 VFS에서 나오므로 DittoFS, ext4, FAT, exFAT, ramfs/tmpfs 등
모든 파일 시스템에서 같습니다. 만들기·지우기·옮기기(쿠키로 짝지음)·쓰기·닫기·속성 바꾸기,
감시 대상 자체가 지워지거나 옮겨지는 것, 마운트 해제, 큐 넘침(16384개)을 리눅스와 같은
순서와 모양으로 알리고, `IN_ONESHOT`, `IN_MASK_ADD`, `IN_EXCL_UNLINK`, `IN_ONLYDIR`,
`IN_DONT_FOLLOW`, `FIONREAD`, poll/epoll을 지원합니다. 아무도 감시하지 않을 때 드는 값은
파일 연산마다 원자적 읽기 하나입니다. 시험: `make test T=inotify`, `make check-linux`의
`tail -F`. 아직 없는 것: fanotify, 메모리 매핑으로 쓴 내용의 `IN_MODIFY`(리눅스도 없음).

## 아직 없는 것

UDF(블루레이), Btrfs, XFS, APFS, HFS+, NTFS와 ISO 쓰기.

---

## In English

Besides its own journaling DittoFS, Ditto mounts ext2/3/4 (read-write for
the features `mke2fs` enables by default), FAT12/16/32 with long names
(read-write), exFAT (read-write), ISO 9660 with Rock Ridge and Joliet
(read-only) and NTFS (read-only: compressed, sparse, fragmented and
attribute-list files, hard links, symlinks, junctions and WSL links; not
EFS-encrypted files or alternate data streams). ext4 is tested against the
host's real e2fsprogs. exFAT, ISO 9660 and NTFS are tested against C
tools written for these tests from the published format descriptions,
independently of the kernel drivers; no volume made by Windows or by Linux's
own tools has been tried yet.

File change notification: Linux's inotify, generated in the VFS so every file
system has it, with Linux's event order and rules (rename cookies, IN_IGNORED,
IN_Q_OVERFLOW at 16384 events, IN_ONESHOT, IN_MASK_ADD, IN_EXCL_UNLINK, FIONREAD,
poll and epoll); `make test T=inotify`.

Disks: virtio-blk (`/dev/vda`...) and SATA through any AHCI controller
(`/dev/sda`... for disks and SSDs, `/dev/sr0`... for read-only CD/DVD
drives). `make check-ahci` tests reads, partitions, a CD, DittoFS writes
checked on the host, and a q35 machine. NVMe SSDs (`/dev/nvme0n1`,
partitions `/dev/nvme0n1p1`) with 512-byte or 4096-byte blocks, writes of
less than a block done by read-modify-write, FLUSH on sync and a normal
shutdown on poweroff; `make check-nvme` tests them. USB sticks and external
disks appear as `/dev/sdX` (docs/usb.md, `make check-usb`). Not yet: RAID mode,
4Kn SATA disks, NCQ, multiple NVMe queues, MSI-X, TRIM.
