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

## Ditto의 루트: 디스크 위의 한 나무

Ditto를 디스크로 켜면 바꾼 것이 모두 남습니다. `/etc`의 설정, `/root`와 `/home/user`,
`pkg install`로 깐 프로그램, 받은 파일. 커널이 처음 띄우는 램디스크(initramfs)는 이제
**부팅 이미지**일 뿐이고, `/sbin/init`이 맨 먼저 디스크의 루트를 찾아 `/`로 삼습니다
(`user/sbin/init.c`, `user/sbin/rootsetup.h`).

1. 커널 명령줄의 `ditto.root=`를 봅니다. `ram`이면 이미지를 그대로 루트로 씁니다(라이브 USB처럼,
   끄면 사라짐). `/dev/장치`면 그 장치를 씁니다(아직 Ditto 루트가 아니어도 준비합니다).
   없으면 Ditto 디스크(1번 파티션이 Ditto 부트 파티션, 종류 0xDA)의 2번 파티션 가운데
   Ditto 루트이거나 예전 리눅스 프로그램 파티션(`/ditto/x.sh`가 있는 것)인 첫 번째를 씁니다.
   Ditto 부트로더로 켰는데 아직 디스크가 안 보이면(USB) 3초까지 기다립니다.
2. DittoFS면 `fsck.dittofs`로 검사하고, 붙입니다. ext4가 손상 표시 때문에 읽기 전용으로만
   붙으면 쓰지 않습니다.
3. 디스크를 준비하고(아래), `/run`과 `/tmp`에 tmpfs를 붙이고, `/dev`와 `/proc`을 옮기고
   (`mount --move`), `pivot_root`로 디스크를 `/`로, 이미지를 `/run/ditto/system`으로 바꿉니다.
   같은 init 프로세스가 그대로 계속하므로 디스크 쪽에 따로 실행할 init이 없어도 됩니다.
4. 무엇이든 실패하면 이미지로 켜고 콘솔에 이유와 고치는 법을 보여 줍니다(디스크는 그대로,
   `mount -r`로 읽을 수 있음). 이유는 `/run/ditto/fallback`에도 남습니다.

### 무엇이 어디에

| 곳 | 무엇 |
|---|---|
| `/usr/bin`, `/usr/lib/x86_64-linux-gnu`, `/lib64/ld-linux-x86-64.so.2`, `/etc/apt`, `/var/lib/dpkg` | 리눅스 프로그램. apt와 dpkg가 `/`에 바로 깝니다. chroot도 `/.linux`도 없습니다 |
| `/bin`, `/sbin`, `/lib` | `/usr/bin`, `/usr/sbin`, `/usr/lib`를 가리키는 링크 (리눅스와 같은 merged /usr) |
| `/usr/lib/ditto` | Ditto의 시스템 폴더. 디스크에는 `/run/ditto/system/lib/ditto`(부팅 이미지)를 가리키는 링크 하나 |
| `/usr/lib/ditto/bin`, `sbin` | Ditto의 프로그램 전부 (이미지의 `/bin`, `/sbin`) |
| `/usr/lib/ditto/first` | 리눅스 것보다 먼저 찾는 Ditto 명령: `mount`, `umount`, `dmesg`, `reboot`, `poweroff`, `halt`, `ifconfig`, `route`, `netstat`, `ping`, `dhcp`, `hwinfo`, `firefox`, `claude`, `chsh` |
| `/usr/bin/이름` | 리눅스 꾸러미가 쓰지 않는 이름이면 Ditto 명령(`dwin`, `dterm`, `pkg`, `linux`...)으로 가는 링크. 꾸러미가 나중에 그 이름을 깔면 꾸러미 것이 됩니다 |
| `/etc` | 디스크의 것. 처음에 이미지의 `/etc`로 채우고, 켤 때마다 합칩니다 (아래) |
| `/home/user` | 데스크톱 사용자(uid 1000)의 홈 하나. 다운로드·문서·사진·음악·동영상·바탕화면 |
| `/run/ditto/system` | 부팅 이미지 (읽기만). `/run/ditto/root`에 루트 장치 이름 |
| `/var/lib/ditto` | Ditto의 기록: `root`(디스크 루트 표시), `etc/`(마지막으로 깐 이미지의 /etc), `old-etc/`, `legacy/`, `notes/` |

**PATH**는 `/usr/local/sbin:/usr/local/bin:/usr/lib/ditto/first:/usr/sbin:/usr/bin:/sbin:/bin:/usr/lib/ditto/bin`입니다.
리눅스 프로그램과 스크립트는 리눅스에서 기대하는 GNU `ls`, `grep`, `sed`를 만나고(Claude Code나
스팀 스크립트가 그대로 돕니다), Ditto의 커널을 알아야 하는 명령만 Ditto 것이 먼저입니다.
리눅스 프로그램이 없는 루트(메모리로만 켠 Ditto)에서는 같은 PATH로 Ditto의 명령이 다 쓰입니다.
Ditto 자신의 `ls` 같은 명령은 `/usr/lib/ditto/bin/ls`, `ditto-cmd ls`로 늘 부를 수 있습니다.
`/bin/sh`는 리눅스의 dash이고, Ditto의 부팅 스크립트(`/etc/rc`)와 시작 메뉴 스크립트는 Ditto의
dsh(`/usr/lib/ditto/bin/dsh`)로 돕니다.

### 새 Ditto, /etc

Ditto의 시스템은 디스크에 복사되지 않으므로 새 커널과 이미지로 켜면 그것이 곧 새 Ditto입니다.
`/etc`만 디스크의 것이고, 켤 때마다 이미지의 `/etc`와 맞춥니다.

- 디스크에 없는 파일은 넣습니다.
- `passwd`, `group`, `shells`는 없는 줄만 더합니다. 있는 계정과 그룹은 건드리지 않습니다.
- Ditto가 넣은 뒤 아무도 고치지 않은 파일은 새 이미지의 것으로 바꿉니다.
- 고친 파일은 그대로 두고 새 것을 `이름.ditto-new`로 옆에 두며 콘솔에 알립니다.
- 리눅스 꾸러미가 넣은 파일(Ditto가 넣은 기록이 없는 것)은 건드리지 않습니다.

### 예전 디스크에서 옮기기

예전 Ditto는 리눅스 프로그램 파티션(2번)을 숨긴 `/.linux`에 붙이고 chroot로 들어갔습니다.
새 Ditto로 처음 켜면 그 파티션을 **그대로 루트로 삼습니다**. 깐 꾸러미와 홈은 이미 제자리라
옮길 것이 거의 없습니다. 처음 한 번만 하는 일:

- Ditto가 쓰는 `/etc/profile`, `/etc/hosts`, `/etc/hostname`, `/etc/motd`를 바꾸기 전에
  `/var/lib/ditto/old-etc`에 남깁니다.
- `/ditto`(x.sh 등)를 `/var/lib/ditto/legacy`로 옮깁니다.
- 관리자의 `/root/다운로드`에 있던 것을 `/home/user/다운로드`로 옮깁니다(이름이 겹치면 `이름 (2)`).
- 사용자 홈의 폴더와 `~/.config/user-dirs.dirs`를 만들고, fish가 있으면 관리자와 사용자의
  로그인 셸로 정합니다(그 뒤로는 `chsh`가 정합니다). fish가 없는 디스크(fish를 넣기 전에 만든 것:
  `ditto update`는 커널과 initramfs만 바꾸고 디스크의 리눅스 파일은 그대로 둡니다)는 네트워크가 되면
  `pkg install --apt -y fish`를 뒤에서 하고(`/lib/ditto/refresh`가 `/lib/ditto/packages`의 꾸러미마다,
  기록은 `/var/log/ditto-refresh.log`), 안 되면 켤 때마다 다시 합니다([update.md](update.md)). 손으로 `pkg install fish`를 해도 같은 한 번의 셸 바꾸기를 합니다. 그 사이 터미널은 sh로 열리고
  맨 윗줄에 fish가 아직 없다고 적습니다. `make dist LINUX=1`은 fish 꾸러미를 받지 못하면 디스크를 만들지
  않습니다.
- 마지막에 `/var/lib/ditto/root`를 씁니다. 그 전에 멈추면 다음에 켤 때 다시 합니다. 지우는
  것은 없습니다.

### 사용자와 셸

창 시스템(dwin)은 관리자로 돌지만, 시작 메뉴로 켜는 앱(터미널, 파일, 리눅스 프로그램, 윈도우
프로그램)은 데스크톱 사용자(uid 1000, `/home/user`)로 돕니다(`DWIN_USER=root`면 관리자로).
터미널은 `/etc/passwd`에 적힌 그 사용자의 로그인 셸, 기본은 **fish**를 띄웁니다. 콘솔도 관리자의
로그인 셸입니다(명령줄의 `ditto.shell=경로`가 우선, 시험이 dsh를 씀). fish의 기본 설정은
`/etc/fish/conf.d/ditto.fish`(인사말 끔, PATH, 짧은 프롬프트)와 `pkg`, `linux`의 자동 완성입니다.
관리자 일은 `sudo`로 합니다(데스크톱 사용자는 암호 없이). `pkg`와 `user rename`은 알아서 sudo를
거칩니다. `chsh -s fish`가 로그인 셸을 바꿉니다(암호가 없는 데스크톱 사용자도 되도록 Ditto의 chsh가
먼저). `pkg install sudo`로 리눅스 쪽 sudo를 깔면 그것이 `/usr/bin/sudo`가 되어 PAM으로 돌고
(`/etc/pam.d`의 common-* 묶음, 암호는 `/etc/shadow`의 SHA-512), wheel 그룹(관리자)은 자기 암호로
씁니다. su, login, passwd, chpasswd, useradd도 리눅스 쪽 것이 그대로 됩니다(`make check-pam`).

Firefox가 받은 파일은 `~/다운로드`(`/home/user/다운로드`)에 들어가고, 파일 관리자의 왼쪽
목록 맨 위에 홈과 다운로드·문서·사진·음악·동영상·바탕화면이 있습니다.

시험: `make check-root` (예전 디스크 옮기기, 다시 켜도 남는 것, /etc 합치기, `ditto.root=ram`,
손상된 파일 시스템에서 이미지로 켜기와 고친 뒤), `make test T=rootswitch` (`mount --move`,
`pivot_root`), `make check-linux`, `make check-apt`.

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

## FUSE (사용자 공간 파일 시스템)

리눅스의 FUSE가 있어서 AppImage, squashfuse, sshfs 같은 프로그램이 파일 시스템을 직접
만들어 붙입니다(`kernel/fs/fuse`). 데몬은 `/dev/fuse`를 열고 `mount(2)`에 `fuse`나
`fuse.이름`으로 그 번호(`fd=`)를 넘기며, 보통 사용자(uid 1000)는 우분투의 `fusermount3`
(set-user-id root)를 거쳐 붙입니다. 리눅스와 같은 규칙입니다: 붙인 사람만 쓰고(관리자도
못 들어감), 다른 사람이 쓰게 하는 `allow_other`는 `/etc/fuse.conf`에 `user_allow_other`가
있을 때만 되며, 사용자가 붙인 것은 늘 `nosuid,nodev`입니다. `fusermount3 -u`, `-u -z`(나중에
떼기: 열린 파일은 닫을 때까지 읽힘)로 뗍니다.

- 프로토콜 7.9 이상: LOOKUP, FORGET(묶음 포함), GETATTR, SETATTR, READLINK, SYMLINK, MKNOD,
  MKDIR, UNLINK, RMDIR, RENAME, LINK, OPEN, READ, WRITE, STATFS, RELEASE, FLUSH, FSYNC,
  OPENDIR, READDIR, READDIRPLUS, RELEASEDIR, FSYNCDIR, CREATE, INTERRUPT, LSEEK과 알림
  (INVAL_INODE, INVAL_ENTRY, DELETE). 읽기는 페이지 캐시와 미리 읽기(한 번에 128 KiB)를
  거칩니다.
- 데몬이 커널을 멈추게 하지 못합니다: 기다리는 프로그램은 신호를 받으면 FUSE_INTERRUPT를
  보내고, SIGKILL이면 곧바로 끝나며, 느린 데몬은 그 파일 시스템을 쓰는 프로그램만
  기다리게 합니다. `/sys/fs/fuse/connections/번호/abort`에 쓰면 연결을 끊습니다.
- 데몬이 죽거나 `/dev/fuse`를 닫으면 그 마운트는 저절로 떨어집니다(리눅스는 남겨 두고
  ENOTCONN을 냄).
- `open(O_CREAT)`은 리눅스처럼 CREATE 요청 하나로 파일을 만들면서 엽니다. 그래서 쓰기 권한이
  없는 모드로 막 만든 파일도 쓰려고 열 수 있습니다(sshfs 위의 git이 객체 파일을 0444로 만듦).
  CREATE가 없는 데몬에는 MKNOD와 OPEN을 보냅니다.
- `close()`의 FLUSH가 답을 받은 뒤에야 RELEASE를 보냅니다(리눅스와 같은 순서). libfuse는 요청을
  여러 스레드에서 처리하므로, 순서가 바뀌면 sshfs가 FLUSH 중인 핸들을 RELEASE에서 풀어 버려
  멈췄습니다. 기다리던 프로그램이 죽은 뒤에 온 답(LOOKUP, CREATE, OPEN)은 FORGET과 RELEASE로
  돌려줍니다.
- 마운트 이름공간(샌드박스): 바깥에서 붙인 것은 새 이름공간에서도 그대로 쓰이고, 안에서 붙인
  것은 그 안에만 있으며, 데몬이 죽으면 그 마운트는 모든 이름공간에서 떨어집니다. Landlock
  규칙 아래에서는 규칙이 허락한 만큼만 읽고 쓰며, 붙이거나 뗄 수는 없습니다.
- 사용자 이름공간(루트 없는 컨테이너): 그 안의 루트가 자기 마운트 이름공간에 FUSE를 붙일 수
  있습니다(리눅스 4.18과 같음). user_id=·group_id=와 데몬이 받고 주는 번호는 그 이름공간의
  번호이고, 그 이름공간에 없는 번호는 거절하며, 장치 파일은 열리지 않습니다. allow_other도 그
  이름공간과 그 아래에만 열어 줍니다.
- 시험: `make test T=fuse`(커널 쪽: 프로토콜을 직접 말하는 데몬, 마운트·사용자 이름공간, Landlock),
  `make check-fuse`(fusermount3, allow_other, squashfuse, 죽은 데몬, 네트워크 없이 sftp-server와
  잇는 sshfs로 쓰기·이름 바꾸기·권한·git 커밋, 멈춘 데몬을 기다리는 프로그램도 SIGKILL로 끝남,
  나중에 떼기).

## 아직 없는 것

UDF(블루레이), Btrfs, XFS, APFS, HFS+, NTFS와 ISO 쓰기. FUSE의 splice, 쓰기 캐시
(writeback), 파일 잠금(GETLK/SETLK: 잠금은 커널 안에서만), 확장 속성, POLL, ioctl.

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

FUSE (kernel/fs/fuse): /dev/fuse and protocol 7.9 and newer (every request
listed above, READDIRPLUS priming the name cache, a page cache with 128 KiB
read-ahead), mount(2) of "fuse" and "fuse.NAME" with fusermount's options
(fd=, rootmode=, user_id=, group_id=, default_permissions, allow_other,
allow_root, max_read=, blksize=), unprivileged mounts through Ubuntu's
set-user-id fusermount3 with Linux's rules (only the mounting user, not
even root, unless allow_other, which /etc/fuse.conf's user_allow_other
permits; nosuid and nodev forced), umount2 with MNT_DETACH and
UMOUNT_NOFOLLOW, and fusectl at /sys/fs/fuse/connections.  Waits for the
daemon are interruptible (FUSE_INTERRUPT; SIGKILL ends them) and never hold
the tree's lock, so a stuck daemon only holds up its own users; a daemon
that dies or closes /dev/fuse takes its mount with it, in every mount
namespace that has a copy.  open(O_CREAT) is one FUSE_CREATE, as Linux's
atomic open (a new file opens for writing whatever its mode), with MKNOD
and OPEN for daemons without it.  A RELEASE goes only once its FLUSH is answered,
as Linux orders them (libfuse serves requests on several threads; sshfs
freed a handle in RELEASE while FLUSH still waited on it), and answers that
come after their caller was killed are given back (FORGET, RELEASE).  Mounts work in mount namespaces and
under Landlock (which forbids mounting there), and a user namespace's root
mounts in a mount namespace of its own, as on Linux 4.18: user_id=,
group_id= and the ids to and from the daemon are that namespace's,
unmapped ones are refused, devices do not open, and allow_other reaches
only that namespace and those below it.  tmpfs mounts are
"tmpfs" in /proc/mounts and statfs (fusermount refuses to mount over
ramfs).  `make test T=fuse`, `make check-fuse` (with sshfs over
sftp-server on a pipe, and a stopped daemon's users killed).  Not yet: splice,
writeback caching, locks (local only), xattrs, POLL, ioctl.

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

The root on the disk (user/sbin/init.c, rootsetup.h): the initramfs is
only the boot image.  /sbin/init first looks for Ditto's root
(`ditto.root=ram` keeps the image as the root, `ditto.root=/dev/X` names a
device; otherwise partition 2 of a Ditto disk holding a Ditto root or the
old Linux programs' partition), checks it (fsck.dittofs; an ext4 that only
mounts read-only is not used), sets it up, moves /dev and /proc into it
(MS_MOVE) and makes it "/" with pivot_root, the image staying at
/run/ditto/system; the same process then goes on as init.  On any failure
it comes up from the image and says on the console why and how to recover.
One tree: the Linux programs' files sit where Linux keeps them and apt
installs into "/" directly (no chroot, no /.linux); /bin, /sbin and /lib are
links into /usr; /usr/lib/ditto is a link to the image's /lib/ditto, whose
bin/ and sbin/ are Ditto's programs and first/ the few commands that come
before Linux's in PATH (mount, umount, dmesg, reboot, poweroff, halt,
ifconfig, route, netstat, ping, dhcp, hwinfo, firefox, claude, chsh);
Ditto's other commands are linked into /usr/bin where no package has the
name.  PATH is /usr/local/sbin:/usr/local/bin:/usr/lib/ditto/first:/usr/sbin:/usr/bin:/sbin:/bin:/usr/lib/ditto/bin,
so Linux programs and scripts meet GNU's tools.  /etc is the disk's own,
seeded from the image and merged at each boot (missing files added;
passwd, group and shells get missing lines; files Ditto installed and
nobody changed follow the image; changed ones stay, the new version beside
them as NAME.ditto-new).  The old layout's partition is adopted as the
root in place: its /etc files that Ditto now writes are backed up to
/var/lib/ditto/old-etc, /ditto moves to /var/lib/ditto/legacy, root's
다운로드 moves into the user's; nothing is deleted.  The desktop's apps run
as the user (uid 1000, one home /home/user with Korean XDG folders);
the terminal starts the login shell of /etc/passwd, fish by default
(/etc/fish/conf.d/ditto.fish); `sudo` is Ditto's (no password for the
desktop user) until a package installs Ubuntu's, which then runs through
PAM like su, login, passwd and chpasswd (/etc/pam.d/common-* from the
image, SHA-512 in /etc/shadow; `make check-pam`); Ditto's `chsh` stays
first so the desktop user, who has no password, can still change shells.  `make check-root`,
`make test T=rootswitch`.
