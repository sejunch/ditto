# 쓰는 중에 업데이트하기

Ditto를 켜 둔 채로 새 판을 찾아 받고, 확인하고, 디스크에 넣습니다. 열린 창과
프로그램은 그대로이고, 새 판은 다음에 켤 때 켜집니다. 새 커널이 켜지지 않으면
부트 메뉴의 **2**가 지금 판입니다([booting.md](booting.md#업데이트-ditto-update)).

## 노트북(빌드하는 리눅스)에서

```sh
make -j4                 # 처음 빌드할 때 서명 키를 만듭니다 (build/update-key/)
make update-serve        # 새 판을 묶고(build/update-bundle) 127.0.0.1:8790에서 내놓음, Ctrl-C로 멈춤
```

`make run`, `make run-disk`, `sh run.sh`처럼 QEMU의 user 네트워크로 켠 Ditto는 노트북의
127.0.0.1을 10.0.2.2로 봅니다. 그래서 서버는 이 컴퓨터 밖에서는 닿지 않고, QEMU 안의
Ditto만 `http://10.0.2.2:8790/`으로 받습니다. 포트는 `make update-serve UPDATE_PORT=9000`
(그때는 Ditto의 `/etc/ditto/update.conf`에 `url=http://10.0.2.2:9000/`).

실제 노트북에 USB로 옮길 때:

```sh
make update-usb USB=/media/나/USB이름    # USB의 ditto-update/ 폴더에 세 파일
```

## Ditto 안에서

```sh
sudo ditto update            # 찾고, 받고, 확인하고, 넣고, "지금 다시 시작할까요? [y/N]"
sudo ditto update --find     # 찾아서 서명까지 확인만 (넣지 않음)
sudo ditto update --later    # 묻지 않고, 다음에 켤 때 새 판
sudo ditto update --reboot   # 넣은 뒤 바로 다시 시작
sudo ditto update --force    # 지금 것보다 오래된 판도 넣기
```

설정 앱의 **업데이트**도 같은 명령을 부릅니다: 지금 판(커밋), 상태(찾는 중, 받는 중 N%,
확인하는 중, 넣는 중, 넣었음, 최신), 찾은 곳, 마지막 오류, 그리고 단추 "새 판 찾기",
"찾아서 넣기", "지금 다시 시작", "나중에". 관리자가 아니면 비밀번호를 묻습니다.
앱은 명령이 `/run/ditto/update/status`에 적는 것을 1초마다 읽어 보일 뿐, 스스로
하는 일은 없습니다.

## 찾는 차례

1. 디스크로 붙인 업데이트 파일(`-drive file=ditto-update.img`, `sh run.sh update`)
2. USB 메모리: FAT이나 exFAT에서 `ditto-update/` 폴더(또는 맨 위의 세 파일). 붙어 있지 않은
   것은 `/run/ditto/update/usb`에 읽기 전용으로 잠깐 붙였다 뗍니다.
3. 업데이트 서버: `/etc/ditto/update.conf`의 `url=` 줄마다(여럿 가능), 없으면
   `http://10.0.2.2:8790/`

못 찾으면 어디서 왜 못 찾았는지 줄마다 말합니다(예: `업데이트 서버 http://10.0.2.2:8790/
에 닿지 않습니다: …`).

## 묶음과 확인

`make update-bundle`(`tools/mkbundle.c`)이 `build/update-bundle/`에 만드는 세 파일:

| 파일 | 내용 |
|------|------|
| `UPDATE.IMG` | `make update-image`의 업데이트 파일: 커널, initramfs, 부트로더, 저마다 SHA-256 |
| `MANIFEST` | 글: 이름, 커밋, 커밋 시각, 커널과 initramfs의 CRC-32와 크기, `UPDATE.IMG`의 크기와 SHA-256, 새 판이 디스크에 깔 꾸러미(`refresh fish`) |
| `MANIFEST.SIG` | `MANIFEST`의 Ed25519 서명(16진수) |

Ditto는 아무것도 쓰기 전에 이 차례로 확인하고, 하나라도 틀리면 디스크를 건드리지 않고
멈춥니다.

1. 서명: 이미지에 든 공개 키(`/lib/ditto/update-key.pub`)로 `MANIFEST.SIG`를 확인
   (`user/tls/ed25519.c`, RFC 8032의 시험 벡터로 `make check-update`가 먼저 확인)
2. 형식
3. 날짜: 지금 켠 Ditto의 커밋 시각(`/lib/ditto/build`)보다 오래된 묶음은 거절(예전에 서명한
   묶음을 다시 내미는 것을 막음, `--force`로만)
4. 이미 있는가: 부트 메뉴의 CRC-32와 견줘 지금 켠 것이면 "이미 최신입니다", 이미 넣었으면
   "이미 디스크에 넣었습니다" — 둘 다 받지 않음
5. `UPDATE.IMG`를 `/var/cache/ditto-update`에 받고(디스크에 바로 쓰지 않음) 크기와 SHA-256
6. `UPDATE.IMG` 안의 SHA-256 모두, 커널의 Multiboot 머리, initramfs의 cpio

그다음은 `ditto update 파일`과 같습니다(쓰지 않는 자리에 쓰고 다시 읽어 보고, 섹터 하나로
넘어감). 서명 키의 비밀 반쪽은 `build/update-key/ed25519.key`에만 있고(0600, `make clean`도
남김, git에는 없음), 그것을 잃으면 그 뒤의 묶음은 전에 설치한 Ditto가 받지 않습니다. 그때는
새 빌드로 만든 `ditto-update.img`를 USB나 디스크로 한 번 넣습니다(서명 없는 파일은 손으로
고른 것으로 여김).

## 다시 켜지 않아도 바뀌는 것

- **리눅스 프로그램**(pkg, apt): 디스크의 것이라 pkg가 바꾸면 바로 바뀝니다.
- **커널과 Ditto의 프로그램**(dwin, 터미널, 설정, 셸, 명령들): 한 벌로 시험한 부팅 이미지이고,
  켜져 있는 동안 메모리(`/run/ditto/system`)에 있습니다. 새 프로그램이 옛 커널이나 옛 dwin과
  섞이지 않도록 다음에 켤 때 함께 바뀝니다. 켜 둔 채 커널을 바꾸지는 않습니다.
- **디스크의 Ditto 꾸러미**: 새 판이 처음 켜질 때 `/lib/ditto/packages`(지금은 fish)에서 디스크에
  없는 것을 인터넷으로 깝니다(`/lib/ditto/refresh`, 기록 `/var/log/ditto-refresh.log`, 이미지마다
  한 번, 실패하면 다음에 켤 때 다시). 그래서 fish가 생기기 전에 만든 디스크도 업데이트로 fish를
  얻습니다. `ditto update`는 넣을 때 무엇이 깔릴지 말해 줍니다.

## 나중에 GitHub에서 바로 받으려면

지금은 레포가 비공개라 노트북이 서버입니다. 확인은 서명으로 하므로 묶음이 어디에 있든
상관없습니다: 같은 세 파일을 아무 정적 호스트에 올리고 `url=`을 그리로 바꾸면 됩니다.

- 레포를 공개로 한 뒤라면 GitHub Releases에 `MANIFEST`, `MANIFEST.SIG`, `UPDATE.IMG`를 올리고
  `url=https://github.com/<계정>/ditto/releases/latest/download/`. `fetch`가 HTTPS와 옮겨
  가는 주소(리디렉트)를 따라가고 인증서도 확인합니다.
- 비공개로 둔다면 토큰을 디스크에 두지 말고, 공개해도 되는 다른 정적 호스트(자기 서버, 객체
  저장소)에 서명한 묶음만 올립니다. 묶음에는 비밀이 없고, 서명 키가 없는 사람은 Ditto가 받는
  묶음을 만들 수 없습니다.
- 서명은 빌드하는 노트북에서만 합니다(CI에서 하려면 키를 CI의 비밀로).
