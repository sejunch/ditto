# 창 시스템의 앱: 파일, 텍스트 편집기, Firefox

창 시스템(`dwin`)에서 런처로 켜는 기본 앱 가운데 둘입니다. 런처에서 `파일`,
`편집`, `메모장`, `files`, `dedit` 같은 말로 찾고, 터미널에서 `dfiles 폴더`,
`dedit 파일`로 바로 켤 수도 있습니다.

## 파일 (`dfiles`)

![파일 관리자](img/files.png)

- 왼쪽: 홈, 컴퓨터 전체, 임시 파일, 휴지통.
- 오른쪽: 폴더가 먼저, 이름은 숫자를 숫자답게 정렬(`2.txt`가 `10.txt` 앞).
  크기와 바꾼 날짜.
- 두 번 누르거나 Enter: 폴더는 들어가고, 글은 텍스트 편집기, `.ppm` 그림은
  그림판, `.han`은 편집기, 실행 파일은 실행.
- 오른쪽 단추 메뉴: 열기, 터미널에서 실행, 잘라내기·복사·붙여넣기, 이름 바꾸기,
  휴지통에 버리기, 영구히 지우기, 새 폴더, 여기서 터미널 열기, 숨긴 파일 보기.
- 휴지통은 freedesktop 방식(`~/.local/share/Trash`)이라 원래 있던 곳을 기억하고
  "되돌리기"로 그 자리에 돌아갑니다. 리눅스 데스크톱과 같은 모양입니다.
- 복사·잘라내기는 창 사이에 공유되는 클립보드를 써서, 창 둘을 열어 놓고 파일을
  옮길 수 있습니다. 폴더째 복사하고, 다른 디스크로 옮기면 복사한 뒤 지웁니다.
  같은 이름이 있으면 `이름 (2).txt`처럼 새 이름을 붙입니다.
- 폴더 안이 바뀌면(터미널에서 파일을 만들어도) 2초 안에 목록이 따라옵니다.

| 키 | 하는 일 |
|---|---|
| Enter | 열기 |
| Backspace, Alt+↑ | 위 폴더 |
| Alt+← / Alt+→ | 뒤로 / 앞으로 |
| F2 | 이름 바꾸기 |
| Delete / Shift+Delete | 휴지통에 / 영구히 지우기(한 번 묻고) |
| Ctrl+C / X / V | 복사 / 잘라내기 / 붙여넣기 |
| Ctrl+A | 모두 고르기 (Ctrl·Shift+누르기로 여럿 고르기) |
| Ctrl+Shift+N | 새 폴더 |
| Ctrl+L | 경로 치기 (`~`도 됨) |
| Ctrl+H | 숨긴 파일 |
| F5 | 다시 보기 |
| 글자 | 그 글자로 시작하는 이름으로 이동 (한글도 됨) |

## 텍스트 편집기 (`dedit`)

![텍스트 편집기](img/editor.png)

- UTF-8 글, 한국어 포함. 한글은 창 시스템의 입력기로 치고, 쓰는 중인 글자가
  커서 자리에 밑줄로 보입니다. Ctrl+S 같은 단축키를 누르면 쓰는 중인 글자를
  마저 넣고 나서 저장합니다.
- 줄 번호, 지금 줄 강조, 마우스로 고르기(끌기, 두 번 눌러 낱말, 줄 번호를 눌러
  한 줄, Shift+누르기), 휠로 넘기기.
- 되돌리기·다시(타자는 낱말 단위로 묶임), 찾기·바꾸기(대소문자 구분 켜고 끄기,
  모두 바꾸기는 한 번에 되돌려짐), 줄로 가기.
- 저장은 임시 파일에 쓰고 바꿔치기해서, 저장 중에 꺼져도 원래 파일이 남습니다.
  파일의 줄 끝(`\r\n` 또는 `\n`), 마지막 줄바꿈 유무, 권한을 그대로 둡니다.
- 바뀐 것이 있으면 제목에 ●가 붙고, 닫을 때 저장할지 묻습니다.
- 64MB가 넘거나 NUL 바이트가 든 파일은 글이 아니라고 보고 열지 않습니다.

| 키 | 하는 일 |
|---|---|
| Ctrl+N / O / S | 새 창 / 열기 / 저장 |
| Ctrl+Shift+S | 다른 이름으로 저장 |
| Ctrl+Z / Y | 되돌리기 / 다시 |
| Ctrl+F / H | 찾기 / 바꾸기 (Tab으로 칸 이동) |
| F3 / Shift+F3 | 다음 / 이전 찾기 |
| Ctrl+G | 줄로 가기 |
| Ctrl+A / C / X / V | 모두 / 복사 / 잘라내기 / 붙여넣기 (고른 게 없으면 줄째) |
| Tab / Shift+Tab | 고른 줄 들여쓰기 / 내어쓰기 |
| Enter | 새 줄, 윗줄 들여쓰기 따라감 |
| Home | 줄의 첫 글자, 한 번 더 누르면 맨 앞 |

## 설정 (`dsettings`)

![설정 앱](img/settings.png)

시작 메뉴의 `설정`(또는 `settings`, `제어판`으로 찾기), 터미널에서 `dsettings [분류]`.
왼쪽에 분류와 설정 찾기(한글 낱말로도: `다크`, `셸`, `한영`), 오른쪽에 그 분류의 설정이
켜고 끄는 단추, 고르는 목록, 밀어서 정하는 막대, 글 칸(한글 입력 됨)으로 나옵니다.
바꾸면 바로 검사하고 저장하고 적용하며, 바로 안 되는 것은 아래 줄에 언제 바뀌는지
(`다시 로그인하면`, `다시 켜면`) 알려 줍니다.

| 분류 | 설정 | 적용 |
|---|---|---|
| 화면 | 해상도(표준 VGA는 `/proc/ditto/fb_modes`의 모드), 배율 200%(1920×1080 이상), 테마(기본·밝게·어둡게), 강조 색, 배경(기본, 단색, PPM·BMP·PNG 그림과 맞추기), 야간 모드(늘·저녁 7시~아침 7시, 세기) | 창 시스템에 바로. 앱의 밝기는 새로 켜는 앱부터 |
| 네트워크 | 카드, DHCP·고정 주소·끔, IP/길이, 게이트웨이, DNS, 프록시와 예외, 컴퓨터 이름, 지금 상태 | 바로(`ifconfig`, `route`, `/etc/resolv.conf`, `sethostname`). 프록시는 다시 로그인하면 |
| 소리 | 출력 장치(지금 카드), 전체 음량, 프로그램 소리(PCM), 소리 끄기, 소리 시험 | 바로(`/dev/mixer`) |
| 입력 | 키보드 배열(미국식·드보락·콜맥), 두벌식, 한/영 키·오른쪽 Alt·Shift+Space 각각, 한글로 시작, 키 반복 시작과 빠르기, 마우스 빠르기, 자연스러운 스크롤, 왼손잡이 | 바로(창 시스템, 키 반복은 커널 `KDKBDREP`) |
| 사용자 | 자동 로그인, 내 기본 셸(`/etc/shells`에서, `/etc/passwd`), 터미널의 셸, 계정 만들기·이름 바꾸기·지우기(홈 폴더도)·비밀번호 | 비밀번호는 `/etc/shadow`에 SHA-512(`$6$`)로만 |
| 날짜와 시간 | 시간대(zoneinfo, `/etc/localtime`), 인터넷 시간(NTP, 켤 때와 한 시간마다), 시간 서버, 지금 맞추기, 직접 맞추기, 24시간제, 초 | 작업 표시줄 시계는 바로, 콘솔 셸은 다시 로그인하면 |
| 언어 | 한국어·English·C (`/etc/locale.conf`) | 다시 로그인하면 |
| 전원 | 화면 끄기(아무것도 안 하면), 전원 단추(끄기·다시 시작·무시, ACPI) | 바로 |
| 기본 앱과 런처 | 웹 브라우저·텍스트 편집기·파일 관리자·그림 보기·터미널(Ditto 앱과 깐 리눅스 프로그램의 .desktop), 시작 메뉴의 차례(▲▼)와 숨기기 | 파일 관리자가 그 앱으로 엶(`~/.config/mimeapps.list`) |
| 저장 장치 | 디스크와 파티션, 크기와 쓴 양, 붙이기·떼기(묻고), 켤 때마다 붙이기(`/etc/fstab`) | 포맷은 하지 않습니다 |
| 패키지 | `pkg`의 저장소(카카오 미러·기본·직접), 하루에 한 번 자동 확인, 지금 확인 | 바로 |
| 녹화·재생 | 녹화 파일을 둘 곳, 재생할 때 출력 숨기기, 바뀐 프로그램도 재생 | `ditto-rr`가 읽음 |
| 개발자 | 시스템 호출 기록(`/proc/ditto/strace`: 끔·모두·고른 프로그램), 기록 보기(dmesg, `/var/log`, `/tmp/*.log`) | 바로 |
| 시스템 정보 | Ditto 버전과 커밋, 커널, CPU, 그래픽, 메모리, 디스크, 켜진 지 | |

설정은 컴퓨터 전체의 것이 `/etc/ditto/settings.conf`, 사람마다의 것(화면, 입력,
시계 모양, 기본 앱...)이 `~/.config/ditto/settings.conf`에 `키 = 값` 한 줄씩 들어가고,
다른 운영 체제도 쓰는 것은 제자리 파일에 들어갑니다(`/etc/hostname`, `/etc/resolv.conf`,
`/etc/timezone`, `/etc/locale.conf`, `/etc/environment`, `/etc/passwd`, `/etc/shadow`,
`/etc/fstab`). 커널이 꺼질 때 잊는 것(고정 주소, 음량, 키 반복, 전원 단추, 마운트, 시계)은
켤 때 `/etc/rc`가 `settings apply boot`로 다시 맞춥니다. 처음 켜면 `/bin/login`이
자동 로그인 사용자(처음엔 root)의 셸을 켜고, 자동 로그인을 끄면 이름과 비밀번호를 묻습니다.

같은 설정을 명령으로도 봅니다:

```sh
settings list 화면                 # 분류의 설정과 값
settings get display.theme
settings set display.theme dark   # 검사하고 저장하고 적용
settings set user.shell /bin/dsh  # 내 로그인 셸 (chsh처럼)
settings choices time.zone
settings search 한영
settings user add sejun 세준      # 계정; passwd는 echo 끄고 두 번 묻습니다
settings user passwd sejun
settings user admin sejun on      # 관리자로 (wheel 그룹)
```

일반 사용자로 켜도 됩니다. `settings`는 setuid root로 깔려서, 읽기와 그 사용자의
설정(`~/.config`)은 그 사용자로 하고(권한을 먼저 버림), 컴퓨터 전체의 설정·계정·디스크는
관리자(root나 `wheel` 그룹)가 자기 비밀번호를 대야 바꿉니다. 자기 비밀번호와 셸은
관리자가 아니어도 자기 것이니 바꿀 수 있습니다. 설정 앱은 이런 것을 `settings
--password-stdin`으로 하고, 비밀번호는 처음 한 번 묻고 앱이 켜져 있는 동안 기억합니다.
틀리면 종료 상태 3입니다. setuid로 불리면 `SETTINGS_ROOT`, `XDG_CONFIG_HOME`, `PATH`는
믿지 않습니다. 새 사용자의 셸은 fish가 깔려 있으면 fish, 아니면 `/bin/sh`입니다.

## Firefox

![Ditto의 Firefox](img/firefox-on-ditto.png)

Mozilla가 배포하는 리눅스용 Firefox(162, 한국어판)를 고치지 않고 씁니다. 리눅스
프로그램과 함께 Ditto의 루트(디스크의 2번 파티션)의 `/opt/firefox`에 들어 있습니다. `rootfs/bin/firefox`가
`/lib/ditto/linux-run`으로 데스크톱 사용자로 띄웁니다: X 서버 없이 Wayland로, Firefox 창이 곧
Ditto 창입니다(`dwl`, Wayland 합성기이자 dwin 프로그램). 받은 파일은 `~/다운로드`에 들어갑니다.
한글은 dwin이 조합해(한/영 키) Wayland의 text-input으로 넘깁니다. 커서 모양은
글자 위 I자와 링크 위 손이 됩니다(cursor-shape). 클립보드는 Wayland 프로그램끼리
됩니다(Ditto 자체 프로그램과는 아직 아님).

![X 서버 없이 Wayland로 뜬 Firefox](img/firefox-wayland.png)

- 켜는 데 TCG(가상화 없는 QEMU)에서 40초쯤, 페이지 하나 그리는 데 20~40초.
- Firefox의 보안 샌드박스가 리눅스에서처럼 켜져 있습니다: Firefox가 띄우는
  프로세스(내용, RDD, 확장 기능)는 모두 seccomp 필터 아래에서 돌고, 내용
  프로세스는 자기 사용자 이름공간에 들어갑니다
  (`make check-sandbox FIREFOX=...`로 시험합니다).
- 이걸 돌리려고 커널에 memfd 봉인(`F_ADD_SEALS`)을 넣었습니다. Firefox는 공유
  메모리를 만들 때 봉인을 확인하고, 안 되면 스스로 멈춥니다.
- 멈춘 프로그램을 들여다보려고 `/proc/<pid>/syscall`(리눅스와 같은 모양)과,
  `strace=` 부팅 옵션에서 잘못된 메모리 접근이 난 곳(파일과 오프셋)을 찍는
  기능도 넣었습니다.

## 시험

- `make test T=textbuf`: 편집기의 글 모델(넣기·지우기, 되돌리기 묶음, 찾기와
  바꾸기, 줄 끝 보존, 4000줄 글).
- `make test T=fileops`: 목록과 정렬, 복사·옮기기(폴더째, 자기 안으로는 거절),
  이름 바꾸기, 휴지통에 버리고 되돌리기, 파일 종류 알아보기.
- `make check-firefox FIREFOX=firefox-*.tar.xz`: Firefox가 Ditto에서 한글
  제목, 자바스크립트 결과, CSS 그러데이션이 있는 페이지를 그리고, 그림의 색을
  하나하나 맞춰 봅니다 (12가지).
- `make check-win`: 실제 화면에서 런처로 편집기를 켜 영어와 한글을 치고 Ctrl+S로
  저장, 파일 관리자로 그 파일을 휴지통에 버린 뒤 터미널로 확인합니다.
- `make test T=settings`: 설정 파일(주석과 차례가 남는지), 값 검사, 사용자마다의
  파일, 제자리 파일(이름, 시간대, 언어, 프록시, DNS), 기본 앱, 계정과 `/etc/shadow`.
- `make check-settings`: 설정 앱으로 테마, 강조 색, 야간 모드, 배경, 시계, 시간대,
  컴퓨터 이름, 고정 주소, 음량, 마우스, 셸, 새 사용자(한글 이름, 비밀번호), 언어,
  전원 단추, 시작 메뉴, 해상도를 바꾸고 한글로 찾은 뒤, QEMU의 전원 단추로 다시 켜서
  모두 남아 있고 적용되었는지 봅니다 (/etc는 기계 밖에 남는 디스크에).

## 소스

- `user/win/dfiles.c`, `user/win/fileops.c`: 파일 관리자와 파일 다루기.
- `user/win/dedit.c`, `user/win/textbuf.c`: 텍스트 편집기와 글 모델.
- `user/win/ui.c`: 두 앱이 같이 쓰는 단추, 입력 칸, 스크롤바, 클립보드, 프로그램 켜기.
- `user/win/dsettings.c`: 설정 앱. `user/settings/`: 설정의 표(`registry.c`), 저장
  (`store.c`, `conf.c`), 계정(`users.c`), `settings` 명령(`cli.c`), `login`.
- `user/win/image.c`: 배경 그림 (PPM, BMP, PNG).
