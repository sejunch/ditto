# 윈도우 프로그램

Ditto는 64비트 윈도우 프로그램(.exe)을 고치지 않고 그대로 실행합니다. 콘솔
프로그램은 터미널에서, 창을 여는 프로그램은 Ditto의 창 시스템(dwin) 안에 자기
창을 띄워서 돕니다. 셸에서 리눅스 프로그램처럼 이름만 치면 됩니다.

```sh
$ rg.exe -n 한글 /src        # 윈도우용 ripgrep 그대로
$ ./app.exe 인자 "띄어 쓴 인자"
```

커널이 실행할 파일의 머리를 보고 진짜 PE 머리가 있으면 `/bin/winrun`에게
넘깁니다(`#!/bin/winrun`으로 시작하는 스크립트처럼). 머리만 "MZ"로 시작하는
평범한 파일은 윈도우 프로그램으로 여기지 않습니다.

### 실행 비트 없이

내려받은 `SteamSetup.exe`나 윈도우 디스크에서 복사한 프로그램에는 실행
비트(`chmod +x`)가 없습니다. 윈도우에서처럼 그대로 실행됩니다.

```sh
$ ls -l SteamSetup.exe
-rw-r--r-- 1 root root 2.3M SteamSetup.exe
$ ./SteamSetup.exe            # chmod 없이
```

규칙은 커널의 `execve`(`kernel/proc/exec.c`의 `open_exec`)에 있어서 dsh,
리눅스 셸, 파일 관리자, 어떤 프로그램이 부르든 같습니다.

- 실행 비트가 없는 일반 파일은 리눅스처럼 `EACCES`("권한이 없습니다")입니다.
  예외는 진짜 PE 머리(`MZ`, 그리고 `e_lfanew`가 가리키는 곳의 `PE\0\0`)가 있는
  파일 하나뿐이고, 그 파일은 반드시 `/bin/winrun`으로 넘어갑니다. winrun은
  그 파일을 다른 파일처럼 읽기만 하므로(`winrun 파일.exe`는 원래 비트 없이도
  됨) 비트가 지켜 주던 것은 없습니다.
- 스크립트(`#!`), ELF, "MZ"로만 시작하는 파일은 비트가 없으면 여전히 `EACCES`,
  비트가 있으면 지금까지와 같습니다. `/bin/winrun` 자신은 비트가 있어야 합니다.
- `access(X_OK)`는 그대로 사실(비트가 없음)을 말합니다. 그래서 `PATH`에서
  이름으로 찾는 것(`dsh`의 명령 찾기, 탭 완성)은 비트가 있는 파일만 찾습니다.
  비트 없는 `.exe`는 `./이름.exe`나 전체 경로로 실행합니다.
- 파일 관리자는 이름이 아니라 머리로 윈도우 프로그램을 알아봅니다. PE 머리가
  있으면 이름이나 비트와 상관없이 "실행"이고, DLL(`IMAGE_FILE_DLL`)은 실행하지
  않으며, 이름만 `.exe`인 글자 파일은 편집기에서 엽니다.

winrun은 Wine을 쓰지 않고, 윈도우의 DLL도 한 줄도 쓰지 않습니다. 프로그램이
kernel32.dll, ntdll.dll, C 런타임 같은 시스템 DLL에서 가져다 쓰는 함수를
Ditto가 직접 짠 함수(약 1,680개)로 이어 주고, 프로그램이 함께 가져온 DLL은
윈도우 로더처럼 찾아서 불러옵니다.

## 무엇이 모자란지 한 번에 보기

어떤 프로그램이 Ditto에서 돌지 않으면, 실행해서 멈출 때마다 하나씩 알아내는 대신
한 번에 목록을 볼 수 있습니다.

```sh
$ winrun --missing Steam.exe                 # 화면으로 (사진으로 찍어 보내도 됨)
$ winrun --missing Steam.exe > ~/steam-없는것.txt   # 파일로
```

64비트와 32비트 프로그램 모두 됩니다. 프로그램을 실행하지 않고 파일만 읽어서,
가져다 쓰는 함수(늦게 불러오는 것까지)를 DLL마다 winrun에 있는지 보고, 프로그램
폴더에 있는 그 프로그램의 DLL은 따라 들어가서 같은 것을 끝까지 봅니다.

```
winrun --missing /home/user/Steam/Steam.exe (2027-01-01 12:00)
[Steam.exe] 64비트
  kernel32.dll: 함수 312개 중 없는 것 1개: SomeFunctionW
  steamclient64.dll: 프로그램 폴더의 DLL, 아래에서 따로 봅니다
  d3dx9_43.dll: DLL이 없습니다 (Ditto에도 프로그램 폴더에도) — 함수 12개
[steamclient64.dll] 64비트
  빠진 것 없음
요약: 없는 함수 1개, 없는 DLL 1개 — d3dx9_43.dll, 32비트로 넘기는 법을 모르는 함수 0개 (본 모듈 2개)
```

- **없는 것**: winrun에 그 DLL은 있지만 그 함수가 아직 없습니다. 실행하면 그 함수는
  실패로 돌아옵니다(아래 "오류 보고서").
- **DLL이 없습니다**: winrun에도 프로그램 폴더에도 없는 DLL입니다. Direct3D(d3d11,
  dxgi, d3d9)는 DXVK의 DLL을 프로그램 옆에 두면 됩니다.
- **32비트로 넘기는 법을 모르는 것**: 32비트 프로그램에만 나옵니다. winrun에 함수는
  있지만 32비트 인자를 64비트로 옮기는 서명이 아직 없어서, 부르면 멈춥니다.
- 프로그램이 `LoadLibrary`로 스스로 부르는 DLL은 가져오기 표에 없으니, 뒤에 이름을
  더 주면 그것도 봅니다: `winrun --missing Steam.exe bin/어떤.dll`.

끝 상태는 빠진 것이 없으면 0, 있으면 1, 파일을 읽을 수 없으면 2입니다. 32비트
프로그램을 불러와 본 자세한 보고는 전처럼 `winrun --info32 setup.exe`(함수마다는
`--info32-all`)이고, 64비트 프로그램이 불러올 때 없는 함수를 하나씩 보려면
`WINRUN_VERBOSE=2`를 줍니다.

## 돌려 본 프로그램

모두 `make check-pe`가 Ditto 안에서 실제로 실행해서 결과를 맞춰 봅니다.

| 프로그램 | 만든 도구 | 확인하는 것 |
|---|---|---|
| ripgrep 14.1.1 (`rg.exe`) | Rust, MSVC | Ditto 소스에서 세 낱말을 찾아 줄 수를 호스트에서 센 값과 비교, 파이프 입력, 한국어 오류 |
| clipboardy의 `clipboard_x86_64.exe` | Rust, MinGW | 0x400000에 고정(재배치 정보 없음). 복사하고 다시 붙여넣기 |
| pnpm의 `fastlist-x64.exe` | C++, MSVC | toolhelp API로 프로세스 목록, 자기 자신 포함 |
| setuptools의 `cli-64.exe` | C, MSVC | 옆의 `-script.py`를 `#!` 줄의 해석기로 실행하고 종료 상태 전달 |
| distlib의 `t64.exe` | C, MSVC | 자기 뒤에 붙은 `#!` 명령 실행 |
| `pecheck.exe` (Ditto 것) | C, clang | 파일, 메모리, 스레드, 동기화, TLS, APC, 스레드 풀, 구조적 예외, 프로세스, 파이프, 해시, 완료 포트, ntdll의 내보내기 표 등 99가지 |
| `xproccheck.exe` (Ditto 것) | C, clang | 자기 자신을 자식으로 띄워 상속, 이름 있는 객체, 프로세스 사이의 `DuplicateHandle`, 다른 프로세스의 이름 있는 파이프 34가지 |
| `cxxcheck.exe` (Ditto 것) | C++, clang | C++ 예외와 RTTI 39가지, terminate 처리기, 잡히지 않은 예외 보고 |
| `cxxcheck4.exe` | 위를 FH4 형식으로 바꾼 것 | 같은 39가지를 Visual C++ 2019 이후의 압축 예외 표로 |
| `dlltest.exe`와 DLL 셋 (Ditto 것) | C, clang | 프로그램이 가져온 DLL 불러오기 30가지 |
| `guicheck.exe` (Ditto 것) | C, clang | 창, 메시지, 입력(SendInput), 타이머, GDI 그림을 다시 읽어 맞추기, MessageBox, 스스로 그리는 테두리, EDIT·LISTBOX·COMBOBOX·BUTTON, 목록·트리 보기와 공용 컨트롤, GDI+ 120가지 |
| `dcave.exe` (Ditto 것) | C, clang | 3D 게임 "빛 동굴"을 윈도우 프로그램으로 빌드한 것. 마지막 그림이 리눅스판과 비트 하나까지 같은지, 앱 런처에서 창으로 열려 걷고 지도 보고 Esc로 끝나는지 (`make check-3d`) |
| GLQuake (`glquake.exe`) | C, clang, id Software의 GPL 소스에 [ports/quake](../ports/quake/README.md)의 패치 | 1997년 OpenGL 게임. 자유 데이터 LibreQuake의 데모 세 개를 끝까지 재생해 프레임 수가 호스트와 같은지, 창 시스템에서 자기 창에 레벨을 그리는지 (`make check-quake`) |
| ioquake3 (`ioquake3.exe`)와 OpenArena DLL 셋 | C, clang, ioquake3와 OpenArena의 GPL 소스에 [ports/ioq3](../ports/ioq3/README.md)의 SDL 대체층과 패치 | Quake III Arena 엔진. 봇 셋과의 대전을 녹화해 끝까지 재생, Ditto 안에서 같은 장 수, 창 시스템에서 자기 창에 맵을 그리는지 (`make check-q3`) |

ripgrep, clipboard, fastlist, cli, t64는 빌드한 컴퓨터에 깔린 Node 꾸러미와 setuptools·pip
도구에 딸려 온 것을 찾아서 씁니다. Ditto 저장소에는 들어 있지 않습니다.

### 윈도우판 Firefox

윈도우용 설치 프로그램이 깔아 둔 64비트 `firefox.exe`(162.0.2)가 Wine 없이
winrun에서 브라우저 창을 열고, 처음 실행할 때 나오는 환영·이용 약관 창까지
그립니다(약관의 "계속"은 누르지 않았습니다). 지금까지는 리눅스 호스트에서
`build/user/w64/winrun firefox.exe`로 확인했습니다. 그 과정에서 생긴 것:

- **DirectWrite(dwrite.dll)**: 글꼴 폴더(`C:\Windows\Fonts`, `/usr/share/fonts`
  등)의 글꼴 모음, 글꼴 면, 글리프 측정과 윤곽선, 글리프 줄 래스터화. 트루타입
  윤곽선과 CFF(Type 2 charstring, CID 글꼴 포함) 윤곽선을 모두 읽습니다
  (`sfnt.c`). 글자 배치(`CreateTextFormat`, `CreateTextLayout`)는 아직 없습니다.
- **창**: `WM_NCCALCSIZE`로 창이 스스로 테두리를 정하고(Firefox는 제목 줄을 직접
  그림), `SetWindowPos`가 `WM_WINDOWPOSCHANGING`·`WM_WINDOWPOSCHANGED`를 보내며
  `DefWindowProc`가 그것을 `WM_SIZE`·`WM_MOVE`로 바꿉니다.
- **WinHTTP(winhttp.dll)**: HTTP/1.1을 Ditto의 소켓과 Ditto의 TLS 클라이언트
  (`user/tls`: TLS 1.3과 1.2, 시스템 루트 인증서로 확인; `SSL_CERT_FILE`이 있으면 그 파일)
  위에 짰습니다(`winhttp.c`). 요청 헤더 더하기, 본문을 나눠 보내기(`WinHttpWriteData`),
  Content-Length·청크·연결이 닫힐 때까지 읽기, 윈도우처럼 리디렉션 따라가기(https에서 http로는
  기본으로 안 감), `WinHttpQueryHeaders`(번호, 이름, 원본 헤더), `WinHttpCrackUrl`, Basic 인증.
  `WINHTTP_FLAG_ASYNC` 세션은 단계마다 스레드 풀에서 하고 상태 콜백에 알립니다. 프록시는 세션의
  것, 기본·자동이면 환경의 `HTTPS_PROXY`·`HTTP_PROXY`(`NO_PROXY` 따름)이고, https는 CONNECT로
  지나갑니다. 인증서 오류를 무시하라는 옵션은 받기만 하고 확인은 그대로 합니다.
- **GDI+(gdiplus.dll)**: 평면 API의 기본(`gdiplus.c`): DC·창·비트맵 위의 그래픽, 단색 브러시와
  펜, 사각형·타원·선·다각형(짝홀·감김), 이동과 크기 바꾸기 변환, 32비트 ARGB 비트맵(만들기,
  픽셀, `LockBits` 24·32비트), PNG(모든 색 형식, 인터레이스, 투명도)와 BMP 파일 읽기, 그림
  그리기(창에는 `AlphaBlend`로 반투명하게), 글꼴과 `DrawString`·`MeasureString`(GDI 글자를
  가림막으로 써서 비트맵에 섞음). 안티에일리어싱, 그러데이션, 경로, 영역, JPEG와 저장은 아직
  없습니다.
- **그 밖에**: OLE 끌어놓기·클립보드·메모리 스트림, CryptoAPI와 CNG의
  MD5·SHA-1·SHA-2·HMAC, 완료 포트(IOCP), 스레드 풀, 이름 있는 이벤트·뮤텍스,
  보안 식별자(SID)·ACL·토큰, 알려진 폴더, `OpenThread` 등.
- **APC**: 스레드마다 APC 큐가 있어서 `QueueUserAPC`가 다른 스레드에도 넣습니다.
  경보 가능한 대기(`SleepEx`, `WaitForSingleObjectEx` 등)는 APC가 들어오면 바로 깨어나
  `WAIT_IO_COMPLETION`을 돌려주고, 멈춘 채 만든 스레드는 시작 함수보다 먼저 APC를
  돌립니다. 대기 타이머의 완료 루틴은 타이머를 건 스레드의 APC로 돕니다.

창 시스템 없이 돌릴 때 `WINRUN_SHOT=폴더`를 주면 최상위 창의 그림이
`폴더/window<번호>.ppm`으로 저장되어 무엇이 그려졌는지 볼 수 있습니다.

Firefox는 원래대로 여러 프로세스로 돕니다. 부모 프로세스가 내용 프로세스와 유틸리티
프로세스를 띄우고, 상속된 핸들(IPC 파이프, 환경 설정을 담은 파일 매핑)과
`DuplicateHandle`로 넘긴 핸들로 이야기하며, 내용 프로세스가 `file:///` 페이지를
그려 부모의 창에 보입니다(아래 "프로세스 사이의 객체"). 지금은 샌드박스를 꺼야
합니다: 샌드박스를 켜면 브로커가 제한된 토큰과 작업 개체로 멈춘 자식을 만들고 그
메모리에 가로채기 코드를 써 넣는데(`SpawnTarget`), 그것이 아직 없어서 자식을 띄우지
못합니다(`0x80070006`). 내용 프로세스를 켤 때는 `MOZ_DISABLE_CONTENT_SANDBOX=1`
같은 `MOZ_DISABLE_*_SANDBOX` 환경 변수를 줍니다. 시험할 때는 처음 실행 화면과
이용 약관 창이 나오지 않게 미리 값을 적은 시험용 프로필(`user.js`에
`browser.aboutwelcome.enabled`, `browser.preonboarding.enabled` 등)을 썼습니다.
프로세스 설정은 기본값 그대로 두면 내용 프로세스 둘과 유틸리티 프로세스 하나가
뜹니다(GPU 가속이 없으니 GPU 프로세스는 Firefox가 띄우지 않습니다).

## 어떻게 동작하나

1. **불러오기** (`user/w64/module.c`): .exe를 원하는 기준 주소에 올리고, 자리가
   없으면 다른 곳에 올려 재배치합니다. 가져오는 함수를 이름이나 서수로 묶고,
   지연 로드(delay-load) 가져오기도 처음에 한꺼번에 묶습니다.
2. **시스템 DLL** (`exports.c`): kernel32, kernelbase, ntdll, advapi32,
   bcrypt, userenv, shell32, psapi, user32, shlwapi, ws2_32, ole32, 그리고 C 런타임
   (ucrtbase와 `api-ms-win-crt-*`, msvcrt, vcruntime140)을 Ditto가 제공합니다.
   `api-ms-win-*` 같은 이름은 실제로 함수가 있는 DLL로 이어 줍니다.
3. **프로그램이 가져온 DLL**: 시스템 DLL이 아닌 것은 진짜 PE 파일로 찾아서
   불러옵니다. 아래 "DLL" 절을 보세요.
4. **스레드와 TEB**: 윈도우 코드는 GS 레지스터로 자기 스레드의 TEB를 찾고,
   Ditto의 C 라이브러리는 FS를 씁니다. 둘이 나란히 있습니다.
5. **시작**: 프로그램 스택(SizeOfStackReserve, 적어도 8 MB)으로 옮겨서
   DLL들의 DllMain과 TLS 콜백을 부르고 진입점을 부릅니다.

함수는 모두 윈도우 호출 규약(ms_abi)으로 짰습니다. Ditto에 아직 없는 함수를
가져다 쓰는 프로그램도 실행은 됩니다. 그 함수를 실제로 부르는 순간 이름을
밝히고 멈춥니다(`WINRUN_VERBOSE=1`이면 시작할 때 목록을 보여 줍니다).
`WINRUN_TRACE=1`(또는 `winrun --trace`)이면 모든 호출을 이름과 함께 적습니다.

## 창이 있는 프로그램 (user32, gdi32)

`CreateWindowEx`, 메시지 루프, GDI 그리기를 Ditto가 직접 짰습니다
(`user/w64/gui.c`, `user/w64/gdi.c`; user32와 gdi32 함수 약 330개).

- **창과 메시지**: 창 클래스, 창 만들기·옮기기·크기 바꾸기·숨기기, 스레드마다
  메시지 큐, `GetMessage`/`PeekMessage`/`DispatchMessage`/`SendMessage`,
  `WM_PAINT`와 `WM_TIMER`를 윈도우처럼 큐가 빌 때 만들기, 타이머, 포커스와
  캡처.
- **기본 컨트롤** (`gui.c`, `controls.c`): 프로그램이 스스로 짤 수 있는 것과 같은
  재료(창에 매단 상태, GDI 그리기, 부모에게 가는 `WM_COMMAND`)로 짰습니다.
  - BUTTON: 누름 단추(기본 단추는 진한 테두리), 체크 상자, 세 상태 상자, 라디오
    단추(자동이면 `WS_GROUP` 무리 안에서 하나만), 무리 상자, 주인이 그리는 단추
    (`WM_DRAWITEM`), 스페이스 바, 포커스 테두리.
  - EDIT: 한 줄과 여러 줄(줄 바꿈, `ES_AUTOHSCROLL`이 없으면 너비에서 감음), 고르기
    (Shift·마우스 끌기·두 번 눌러 낱말), 화살표·Home·End·PgUp·PgDn·Ctrl 낱말 이동,
    클립보드(Ctrl+C·X·V, `WM_COPY`·`WM_CUT`·`WM_PASTE`), 한 단계 되돌리기, 암호
    (`ES_PASSWORD`, `EM_SETPASSWORDCHAR`), `ES_NUMBER`, 대·소문자, 읽기 전용, 글자 수
    제한(`EN_MAXTEXT`), 안내 글(`EM_SETCUEBANNER`), `EM_GETLINE`·`EM_LINEINDEX` 등 줄
    메시지, `EN_CHANGE`·`EN_UPDATE`·`EN_SETFOCUS`. 입력기로 친 한글은 `WM_CHAR`로
    와서 그대로 들어갑니다.
  - LISTBOX: 정렬, 항목 데이터, 찾기, 여러 항목 고르기(`LBS_MULTIPLESEL`,
    `LBS_EXTENDEDSEL`), 주인이 그리는 목록, 키보드·마우스·휠, `LBN_SELCHANGE`·`LBN_DBLCLK`.
  - COMBOBOX: `CBS_SIMPLE`, 입력 칸이 있는 `CBS_DROPDOWN`, `CBS_DROPDOWNLIST`. 펼친
    목록은 팝업 창이고, 고르면 `CBN_SELCHANGE`·`CBN_SELENDOK`·`CBN_CLOSEUP`, 입력하면
    `CBN_EDITCHANGE`를 보냅니다.
  - 리치 에디트(`RichEdit20W`, `RICHEDIT50W`): 서식 없는 여러 줄 EDIT로 답합니다.
  - 공용 컨트롤(`comctl.c`): 목록 보기(`SysListView32`: 자세히·목록 보기, 열과 하위
    항목, 정렬 삽입, 하나·여럿 고르기, 체크 상자, 격자, `LVM_SORTITEMS`, `LVN_ITEMCHANGED`·
    `LVN_COLUMNCLICK`·`NM_CLICK`·`NM_DBLCLK`), 트리 보기(`SysTreeView32`: 항목 아래 항목,
    펼치기·접기, 단추와 선, 키보드, `TVN_SELCHANGED`·`TVN_ITEMEXPANDED`, 부모가 막을 수
    있는 `TVN_SELCHANGING`), 상태 표시줄(칸, 부모 아래에 붙음), 탭(`TCN_SELCHANGE`,
    `TCM_ADJUSTRECT`), 트랙 바, 업다운(짝 EDIT에 숫자). 이미지 목록은 그림 수만 셉니다.
    도구 모음·툴팁 같은 나머지 클래스는 바탕만 칠하는 창이라, 만드는 프로그램이
    멈추지 않습니다.
  - 자식 창의 `WS_BORDER`와 `WS_EX_CLIENTEDGE` 테두리를 winrun이 그립니다(기본
    `WM_NCPAINT`).
  - STATIC: 글자(`SS_LEFT`·`SS_CENTER`·`SS_RIGHT`·`SS_SIMPLE`·`SS_LEFTNOWORDWRAP`),
    채운·테두리 사각형, 새긴 선(`SS_ETCHEDHORZ` 등), 그림(`SS_BITMAP`: 템플릿이 이름 붙인
    리소스나 `STM_SETIMAGE`, 따로 말하지 않으면 컨트롤이 그림 크기가 됨), 주인이 그리는 것.
    바탕과 글자색은 윈도우처럼 부모가 `WM_CTLCOLORSTATIC`으로 고르고, 부모가 고르지 않으면
    `DefWindowProc`이 버튼 면 색을 DC에도 정해 줍니다(글자 뒤가 하얗지 않음). `SS_NOTIFY`가
    없는 STATIC과 무리 상자는 마우스가 지나갑니다(`WindowFromPoint`).
  - 무리 상자는 테두리와 제목만 그리고 안쪽은 건드리지 않아서, 템플릿에서 무리 상자보다
    앞에 적힌 컨트롤(NSIS의 폴더 칸과 "찾아보기" 단추)도 보입니다.
- **대화상자** (`DialogBox*`, `CreateDialog*`, 32비트 프로그램은 자기 리소스에서): 대화상자
  단위는 윈도우처럼 템플릿의 글꼴(`DS_SETFONT`)에서 나옵니다(가로는 라틴 글자 52개의 평균
  너비의 4분의 1, 세로는 글꼴 높이의 8분의 1). Ditto의 글꼴은 16픽셀이라 대화상자가 윈도우의
  "MS Shell Dlg" 8포인트(13픽셀)보다 크고, 대신 두 줄짜리 글자도 컨트롤 안에 들어갑니다.
  글꼴은 대화상자와 각 컨트롤에 `WM_SETFONT`로 알리고, 편집·목록 컨트롤의 `WS_BORDER`는
  윈도우의 3D 모양처럼 `WS_EX_CLIENTEDGE`가 됩니다. 바탕은 대화상자가 `WM_CTLCOLORDLG`로 준
  붓으로 칠합니다. `LoadImage`는 .bmp 파일(`LR_LOADFROMFILE`)과 32비트 프로그램의 비트맵
  리소스를 읽고, 요청한 크기로 늘입니다.
- **창 덤프**: `WINRUN_SHOT=폴더`이면 최상위 창의 그림이 바뀔 때마다(초에 두 번까지, 마지막
  것은 꼭) `window<n>.ppm`과 함께 `window<n>.txt`에 보이는 자식 창을 한 줄씩 적습니다: 클래스,
  ID, 스타일, 위치와 크기, 그 안의 흰·면 색·어두운 픽셀 수, STATIC 글자가 차지하는 높이(`need=`).
  시험이 화면 없이 창을 확인할 때 씁니다.
- **입력**: dwin이 보낸 키보드·마우스 입력을 그 창을 가진 스레드의 큐에 넣고,
  `TranslateMessage`가 글자를 만듭니다. `GetKeyState`는 윈도우처럼 지금까지
  꺼낸 메시지 기준의 키 상태입니다. `SendInput`도 됩니다.
- **그리기**: 화면, 창, 메모리 DC. 펜·브러시·무늬, 선, 사각형, 타원, 다각형
  (교대·감김 채우기), 1·4·8·16·24·32비트 DIB를 `StretchDIBits`와
  `SetDIBitsToDevice`로 그리기, 32비트 `CreateDIBSection`, `BitBlt`,
  `StretchBlt`, `TransparentBlt`, `AlphaBlend`, 래스터 연산, 사각형 영역.
- **글자**: 프로그램이 어떤 글꼴을 달라고 해도 Ditto의 비트맵 글꼴(한글 포함)을
  요청한 크기에 가까운 정수 배로 그립니다. `TextOut`, `DrawText`(줄 바꿈,
  `&` 밑줄), `GetTextExtentPoint32`.
- **창 시스템과의 연결**: 최상위 창 하나가 dwin 창 하나입니다. 그림은 dwin과
  나눠 쓰는 메모리에 바로 그리고 바뀐 곳만 알립니다. dwin이 없으면(호스트에서
  `WINRUN_HEADLESS=1`) 창 그림을 winrun 안의 메모리에만 그려서, 시험
  프로그램이 그린 것을 다시 읽어 맞춰 볼 수 있습니다.

### 윈도우판 "빛 동굴"

![윈도우판 빛 동굴이 Ditto의 창 시스템 안에서 도는 모습](img/dcave-windows.png)

(`make check-3d`가 QEMU 안의 Ditto에서 앱 런처로 켜고 W를 눌러 걸은 뒤 찍은
실제 화면입니다. 창의 틀과 제목은 dwin이, 안의 그림과 글자는 dcave.exe가
user32·gdi32를 불러 그린 것입니다.)

`user/3d/dcave_win.c`는 같은 게임(`game.c`, `cave.c`, `art.c`, `r3d.c`)의
윈도우용 바깥 부분입니다. 창을 만들고, 32비트 DIB 섹션에 3D 그림을 그려
`BitBlt`으로 창에 옮기고, 점수 같은 글자는 `TextOutW`로 씁니다. clang으로
`x86_64-pc-windows-msvc`용으로 빌드하고 Ditto의 msvcrt에 이어서, 리눅스판과
같은 시드로 걸으면 마지막 그림의 해시가 똑같습니다(320x240에서 `f05bcb58`,
640x480에서 `813b69a6`). 윈도우 함수를 거쳐도 게임이 결정적이라는 뜻입니다.

속도: 호스트에서는 두 판이 거의 같고(320x240 한 장에 약 2.4 ms), QEMU(TCG,
하드웨어 가속 없음) 안의 Ditto에서는 리눅스판이 한 장에 약 37 ms, 윈도우판이
약 54 ms입니다. 대부분은 컴파일러 차이입니다. 리눅스판은 gcc로 빌드하는데,
같은 리눅스판을 clang으로 빌드해 Ditto에서 재면 약 47 ms가 나옵니다(QEMU가
명령을 흉내 내는 비용이 명령마다 달라서, 호스트에서 빠른 clang 코드가 QEMU
안에서는 느립니다). 남은 약 7 ms는 윈도우 호출 규약(xmm6~15를 부른 쪽이
지켜야 함)과 수학 함수가 winrun의 C 런타임을 거치는 데서 오는 것으로 보입니다.

```sh
$ dcave.exe                    # 창 시스템 안에서: 앱 런처의 "동굴 .exe"
$ dcave.exe --bench 120 --seed 3   # 창 없이 걷고 그림 해시만
```

## OpenGL 1.1~1.5 (opengl32, glu32)

![OpenGL판 빛 동굴이 Ditto의 창 시스템 안에서 도는 모습](img/dcave-gl.png)

(`make check-3d`가 QEMU 안의 Ditto에서 앱 런처의 "동굴 OpenGL"을 켜고
W를 눌러 걸은 뒤 찍은 실제 화면입니다.)

Ditto에는 그래픽 카드 드라이버가 없어서, 윈도우 프로그램의 OpenGL 호출은 winrun 안의
`user/w64/gl.c`가 CPU로 그립니다. 프로그램은 진짜 윈도우에서처럼 `opengl32.dll`과
`glu32.dll`을 가져다 쓰고, `ChoosePixelFormat`, `SetPixelFormat`, `wglCreateContext`,
`wglMakeCurrent`로 창의 DC에 그릴 곳을 만든 뒤 `SwapBuffers`로 창에 보냅니다.

되는 것은 OpenGL 1.1 전체입니다. 규격의 함수 336개를 모두 내보내고, 각각이 실제로
그 일을 합니다(받기만 하고 무시하는 함수는 없습니다).

- 행렬 세 가지와 스택, `glFrustum`·`glOrtho`, glu의 `gluPerspective`·`gluLookAt`·
  `gluProject`·`gluUnProject`, 사용자 클리핑 평면 6개(`glClipPlane`)
- 빛 8개(방향·점·스포트, 감쇠), 재질, `GL_COLOR_MATERIAL`, 양면 빛, 안개(선형, EXP, EXP2)
- 텍스처: 1D와 2D, 밉맵(`gluBuild1DMipmaps`·`gluBuild2DMipmaps`), 거르기 여섯 가지,
  감싸기, 텍스처 객체, `glTexSubImage*`, `glCopyTexImage*`, 환경 모드 네 가지,
  텍스처 좌표 자동 생성(`glTexGen`: 물체 공간, 눈 공간, 구 매핑)
- 블렌딩, 알파·깊이·스텐실 검사(8비트 스텐실 버퍼), 시저, 색 마스크, 논리 연산
  (`glLogicOp` 16가지), 면 버리기, `glPolygonOffset`, 점·선·다각형 모드, 선과 다각형의
  점무늬(`glLineStipple`, `glPolygonStipple`), 에지 플래그
- 누적 버퍼(`glAccum`, 채널마다 16비트): 모션 블러나 안티에일리어싱에 쓰는 것
- 앞 버퍼와 뒤 버퍼(`glDrawBuffer`, `glReadBuffer`): 앞 버퍼에 그린 것은 `glFlush`에
  창으로 나갑니다
- 선택과 피드백 모드(`glRenderMode`, 이름 스택, `glPassThrough`): 마우스로 물체를
  고르는 옛 방식
- 이밸류에이터(`glMap1`·`glMap2`, `glEvalCoord`, `glEvalMesh`, 자동 법선):
  베지에 곡선과 곡면
- 디스플레이 리스트, 정점 배열(`glDrawArrays`, `glDrawElements`, `glInterleavedArrays`)
- 픽셀: `glReadPixels`, `glDrawPixels`, `glCopyPixels`(색·깊이·스텐실 모두), `glBitmap`,
  `glRasterPos`, `glPixelZoom`, 저장 옵션 12가지(`glPixelStore`: 건너뛰기, 줄 길이,
  바이트 순서, LSB 먼저), 전송(`glPixelTransfer`: 채널별 배율과 치우침, 색 번호 이동),
  픽셀 지도 10가지(`glPixelMap`)
- 상태 읽기: `glGet*`, `glGetLight*`, `glGetMaterial*`, `glGetTexGen*`, `glGetMap*`,
  `glGetPixelMap*`, `glPushAttrib`·`glPushClientAttrib`의 모든 비트
- glu의 2차 곡면(구, 원기둥, 원판)

1.1 다음 판의 기능은 실제 윈도우 드라이버처럼 `wglGetProcAddress`로 줍니다. 같은
함수를 1.x 정식 이름(`glBlendEquation`)과 확장 이름(`glBlendEquationEXT`) 둘 다로
찾을 수 있고, `glGetString(GL_EXTENSIONS)`에도 적혀 있습니다. 1.2부터 1.5까지가
선택 사항인 이미징 부분 집합(색 표, 합성곱, 히스토그램)만 빼고 다 들어 있어서
`GL_VERSION`은 1.5입니다.

- **1.2**: 3D 텍스처(`glTexImage3D`·`glTexSubImage3D`·`glCopyTexSubImage3D`, r 좌표로
  층을 고르고 층 사이도 선형 보간, r 감싸기, 3D 밉맵 자동 생성, 이미지 건너뛰기와 높이
  저장 옵션, 대리 텍스처), 묶음 픽셀 형식(`5_6_5`, `4_4_4_4_REV`, `8_8_8_8`, `2_10_10_10_REV` 등
  12가지, 올리기와 읽기 모두), BGRA, 가장자리 고정, 기본·최대 밉맵 단계와 LOD 범위,
  반사광 따로 더하기(`GL_SEPARATE_SPECULAR_COLOR`), 법선 크기 맞추기,
  `glDrawRangeElements`, 블렌드 상수 색과 식(최소, 최대, 빼기, 거꾸로 빼기)
- **1.3**: 텍스처 유닛 2개(`GL_ARB_multitexture`, GLQuake가 쓰는
  `GL_SGIS_multitexture`도), 큐브맵(여섯 면, 방향 벡터로 면 고르기, 하늘 상자와
  반사에 쓰는 `GL_NORMAL_MAP`·`GL_REFLECTION_MAP` 좌표 생성), 테두리 고정과 테두리 색, 전치 행렬
  (`glLoadTransposeMatrixf`), 샘플 커버리지 값
- **1.4**: 거울 반복(`GL_MIRRORED_REPEAT`), LOD 치우침(텍스처별, 유닛별),
  `glBlendFuncSeparate`, 보조 색(`glSecondaryColor3f`, 배열도), 안개 좌표
  (`glFogCoordf`, 배열도), `glWindowPos`, 거리에 따라 작아지는 점
  (`glPointParameterfv`), `glMultiDrawArrays`·`glMultiDrawElements`, 밉맵 자동 생성,
  깊이 텍스처와 그림자 비교(`GL_ARB_depth_texture`, `GL_ARB_shadow`: 깊이 버퍼를
  `glCopyTexImage2D`로 그림자 지도로 떠서 r과 비교, 선형 거르기면 네 텍셀의 비교를
  섞는 PCF, 결과를 밝기·세기·알파로)
- **1.5**: 버퍼 객체(`GL_ARB_vertex_buffer_object`: `glGenBuffers`, `glBufferData`,
  `glBufferSubData`, `glMapBuffer` 등 11개, 정점·법선·색·텍스처 좌표 배열과
  `glDrawElements`의 번호를 버퍼 안의 위치로 읽음), 가림 질의
  (`GL_ARB_occlusion_query`: 깊이 검사를 통과한 화소 수를 셈), 그림자 비교 함수
  여덟 가지(`GL_EXT_shadow_funcs`)
- **투영 텍스처**: 텍스처 좌표의 q를 화소마다 나눠서, 손전등이나 그림자 지도를
  장면에 비추는 투영 텍스처가 원근에 맞게 나옵니다
- **텍스처 결합(1.3)**: `GL_COMBINE` 환경의 여덟 가지 식(바꾸기, 곱하기, 더하기,
  부호 있게 더하기, 보간, 빼기, `DOT3_RGB`·`DOT3_RGBA`로 하는 범프 매핑), 색과 알파를
  따로, 소스 셋과 피연산자, 배율 1·2·4, 다른 유닛의 텍스처를 쓰는 crossbar
- **압축 텍스처(1.3)**: `glCompressedTexImage2D`·`glCompressedTexSubImage2D`·
  `glGetCompressedTexImage`, S3TC의 DXT1(알파 있는 것과 없는 것)·DXT3·DXT5.
  올린 바이트를 그대로 갖고 있다가 돌려주고, 그릴 때는 풀어서 씁니다
- **wgl**: `wglSwapIntervalEXT`, `wglGetExtensionsStringARB`
- **확장 목록 길이 제한**: 확장 이름은 오래된 것부터 적습니다. 1990년대 후반
  게임 가운데는 이 목록을 고정 크기 버퍼에 베끼다가 목록이 길면 메모리를 넘어
  쓰는 것이 있습니다(원래 GLQuake의 `-condebug` 로그는 1,024바이트). 당시
  드라이버의 "확장 제한" 설정처럼 `DITTO_GL_EXTENSIONS_LIMIT=300`을 주면 300바이트
  안에 드는 이름까지만 알려 줍니다. 함수는 `wglGetProcAddress`로 그대로 찾을 수 있습니다
- 그 밖에 `GL_EXT_compiled_vertex_array`(`glLockArraysEXT`), `GL_EXT_texture_env_add`,
  `GL_EXT_texture_object`, `GL_EXT_vertex_array`처럼 1990년대 후반 게임이 찾던 것들

색 번호 모드(팔레트 창)는 없습니다. 윈도우의 픽셀 형식이 모두 RGBA이기 때문이고,
색 번호 그림은 `glDrawPixels`에서 픽셀 지도를 거쳐 RGBA로 바뀝니다.

삼각형은 클립 공간에서 여섯 면에 맞춰 자르고, 틈도 겹침도 없게(top-left 규칙)
채우며, 색과 텍스처 좌표는 원근 보정을 합니다. 보통의 경우는 빠른 길을
탑니다. 텍스처 유닛 두 개(첫째는 MODULATE·REPLACE, 둘째는 BLEND·ADD까지),
알파 검사, 안개, 밉맵 두 층 섞기(삼선형), 깊이 비교 여덟 가지, 블렌드 계수
(ZERO, ONE, SRC·DST의 색과 알파와 그 1-값, SRC_ALPHA_SATURATE)의 모든 짝이
빠른 길 안에 있고, 스텐실·논리 연산·색 마스크·보조 색·결합(COMBINE)·
2의 거듭제곱이 아닌 텍스처는 정확한 길로 갑니다. 빠른 길은 한 줄의
16화소마다 정확히 계산하고 그 사이는 고정소수점으로 이어 가며, 깊이 버퍼는
24비트 정수입니다. 정확한 길과의 차이는 255단계 중 한두 단계이고,
`DITTO_GL_EXACT=1`을 주면 모든 화소가 정확한 길을 탑니다.

빠른 길의 삼각형은 CPU 여러 개로 나눠 그립니다. GPU의 명령 버퍼처럼, 삼각형은
창 좌표의 꼭짓점과 그 프리미티브의 상태를 담아 큐에 쌓이고, 큐가 차면 다른
스레드들에게 넘어갑니다. 큐는 두 개라서 하나를 그리는 동안 프로그램은 다른
하나를 채우며 계속 달립니다. 그리는 쪽은 일감을 한 카운터에서 하나씩 집어
갑니다. 먼저 삼각형 64개씩 묶음의 준비(테두리 상자, 변 함수, 속성 평면)를
나눠 하고, 모두 끝나면 화면을 8줄 띠로 나눠 띠 하나씩 그립니다. 띠 하나는
그 띠에 닿는 삼각형을 큐의 순서대로 칠하므로, 한 화소는 늘 한 스레드가 같은
순서로 칠하고 그림은 스레드 수와 상관없이 비트 단위로 같습니다.

버퍼나 텍스처를 읽거나 바꾸는 일(정확한 길, 선과 점, 지우기, 픽셀 호출,
텍스처와 버퍼 변경, 화면 넘기기, 질의) 앞에서는 큐를 마저 그리고 기다리는데,
기다리는 동안 부른 스레드도 띠를 함께 그립니다. 작은 큐(넓이 6000화소 미만)는
아무것도 그리는 중이 아니면 그 자리에서 그립니다. 스레드 수는 프로세스가 쓸 수
있는 CPU 수(최대 8)이고, `DITTO_GL_THREADS=N`으로 정할 수 있습니다. 일꾼
스레드는 잠깐 돌며 기다리다가 futex로 잡니다. `DITTO_GL_STATS=1`을 주면
30프레임마다 시간이 어디에 쓰였는지(그리기, 기다리기, 프리미티브 만들기,
화면 넘기기, 지우기, 정확한 길) stderr에 찍습니다.

`glcheck.exe`(`user/w64/test/glcheck.c`)가 155가지를 그려서 `glReadPixels`로
읽어 맞춰 봅니다. 공유 변에 빈틈이나 두 번 칠한 화소가 없는지, 깊이 값,
밉맵 단계 선택, 빛의 세기, 안개, 리스트, 배열, 스텐실 그림자 볼륨, 클리핑 평면,
멀티텍스처, 누적 버퍼, 선택 모드의 맞은 기록, 피드백 값, 이밸류에이터 곡면,
픽셀 전송, 앞 버퍼, 묶음 픽셀, 거울 반복과 테두리 색, LOD 치우침, 블렌드 식,
보조 색과 반사광, 안개 좌표, 점 감쇠, 텍스처 결합과 DOT3, DXT 블록 풀기, 버퍼 객체,
가림 질의, 3D 텍스처의 층, 큐브맵의 여섯 면, 반사 좌표, 그림자 비교와 PCF,
투영 좌표, 빠른 길의 두 유닛·알파 검사·밉맵 섞기·깊이 비교 같은 것들입니다.
마지막 검사는 멀티텍스처, 블렌딩 여덟 가지, 알파 검사, 안개를 섞은 삼각형
960개를 그려 해시를 내고, `make check-pe`가 그것을 스레드 1, 3, 4개로 돌려
해시가 같은지 봅니다. 빠른 길과 정확한 길(`DITTO_GL_EXACT=1`) 모두,
호스트에서도 Ditto 안에서도 통과합니다(`make check-pe`).

### OpenGL판 "빛 동굴"

`user/3d/dcave_gl.c`는 같은 게임을 OpenGL로 그리는 윈도우판입니다. 게임은
그릴 것을 그리기 백엔드(`game_gfx`)에 넘기고, 이 판의 백엔드가 그것을 텍스처
객체, 정점 배열, `glDrawElements`로 바꿉니다. 빛이 1보다 밝은 곳은 더하기
블렌딩으로 두 번(많으면 네 번) 그립니다. 점수와 지도는 `glReadPixels`로 그림을
받아 GDI 글자를 얹고 `glDrawPixels`로 돌려 놓습니다.

두 렌더러의 그림은 같지 않고 가깝습니다. 같은 자리에서 찍은 320x240 그림의
화소 차이는 평균 1.5(255 중), 크게(48 넘게) 다른 화소는 0.01% 아래입니다.
`make check-3d`가 이 차이를 잽니다.

속도는 솔직하게 적습니다.

| 어디서 | 320x240 한 장 | 비고 |
|---|---|---|
| 호스트, Ditto 렌더러(dcave) | 약 2.5 ms | |
| 호스트, OpenGL판 | 약 5.8 ms | 480x360에서 정확한 길 25.9 ms → 8.4 ms |
| QEMU 안의 Ditto, 윈도우판(dcave.exe) | 약 53 ms | |
| QEMU 안의 Ditto, OpenGL판 | 약 98 ms(초당 10장) | 처음 121 ms |

QEMU는 하드웨어 가속 없이(TCG) CPU를 흉내 내므로 실제 컴퓨터보다 20~30배
느립니다. OpenGL판이 Ditto 렌더러보다 두 배쯤 느린 것은 OpenGL의 규칙(정점마다
행렬 두 번, 클리핑, 깊이와 블렌딩을 규격대로)을 지키는 값입니다. 그래픽 카드가
없으니, OpenGL 1.x 시절 게임이 이 방식으로 실제 속도를 내려면 진짜 하드웨어의
여러 코어나 JIT 같은 다음 단계가 필요합니다.

```sh
$ dcave_gl.exe                         # 창 시스템 안에서: 앱 런처의 "동굴 OpenGL"
$ dcave_gl.exe --bench 30 --seed 3     # 창 없이 걷고 속도만
$ glcheck.exe                          # OpenGL 검사 155가지
$ glcheck.exe hash                     # 큰 장면 하나의 그림 해시만
```

### 32비트 프로그램의 OpenGL

1990년대 말과 2000년대의 OpenGL 게임은 대부분 32비트입니다. 32비트 프로그램도 같은
`opengl32.dll`과 `glu32.dll`을 가져다 쓰고, 그림은 64비트와 같은 `gl.c`가 그립니다
(`user/w64/gl32.c`). 32비트 호출 층(아래 "32비트 프로그램")이 stdcall 인자를 함수의
서명대로 옮기는데, `float`는 스택 한 칸, `double`은 두 칸에서 64비트 함수가 읽는 xmm
레지스터로 갑니다. 서명은 `tools/glheaders.c`가 `gl.c`의 함수 정의에서 만들어
`user/w64/gl32sig.h`에 적으므로(내보내는 함수와 `wglGetProcAddress`가 주는 확장 함수
141개를 합쳐 523개), `gl.c`에 함수를 더하면 32비트에도 그대로 생깁니다. 그대로 넘길 수 없는
것만 따로 했습니다.

- **컨텍스트와 2차 곡면**: `HGLRC`와 `GLUquadric`은 64비트 객체라서, 프로그램은 그것을
  가리키는 4GiB 아래의 번호를 받습니다(`wglCreateContext`, `wglMakeCurrent`,
  `wglShareLists`, `wglGetCurrentContext`, `gluNewQuadric`, `gluSphere` 등).
- **간직하는 글자**: `glGetString`, `gluErrorString`, `wglGetExtensionsStringARB`의 글자는
  4GiB 아래에 한 번 베낀 것을 줍니다.
- **`wglGetProcAddress`**: 확장 함수마다 32비트 입구를 한 번 만들어 둡니다. 확장 이름
  (`glGenBuffersARB`)과 정식 이름(`glGenBuffers`)이 같은 함수의 서명을 씁니다.
- **포인터를 돌려주는 것**: `glGetPointerv`, `glGetBufferPointerv`는 4바이트로 씁니다.
  32비트 프로그램의 버퍼 객체는 바이트를 4GiB 아래에 두므로 `glMapBuffer`가 주는 주소를
  프로그램이 그대로 씁니다.

`glcheck32.exe`(같은 `glcheck.c`를 32비트로 빌드한 것)가 Ditto 안에서 155가지를 모두
통과하고, 삼각형 960개의 장면은 스레드 1개와 4개에서, 그리고 64비트 `glcheck.exe`와
비트 하나까지 같은 그림입니다(`make check-pe32`). 그래서 이 판은 계산을 64비트판처럼 SSE로
합니다. `dcave_gl32.exe`는 OpenGL판 "빛 동굴"을 옛 게임처럼 x87로 계산하는 32비트판이고,
`make check-3d`가 그 그림을 Ditto 렌더러의 그림과 대어 보고 Ditto 안에서 속도를 잽니다.

| 어디서 | 320x240 한 장 |
|---|---|
| 호스트, OpenGL판(64비트) | 약 3.1 ms |
| 호스트, 32비트판(x87) | 약 5.2 ms |
| QEMU 안의 Ditto, OpenGL판(64비트) | 약 115 ms(초당 8.7장) |
| QEMU 안의 Ditto, 32비트판(x87) | 약 196 ms(초당 5.1장) |

32비트판이 느린 몫은 대부분 게임 쪽의 x87 계산입니다(호스트에서 같은 32비트판을 SSE로
빌드하면 64비트판과 거의 같음, QEMU는 x87을 특히 느리게 흉내 냄). `dcave_gl`은 정점 배열
(`glDrawElements`)로 그려서 한 장에 OpenGL을 마흔 번쯤만 부르므로, 호출 층의 값은 거의
보이지 않습니다.

**즉시 모드: 호출을 모아 두기.** 32비트에서 64비트로 한 번 건너가는 값(모드 전환 두 번과
호출 층의 일)은 호스트에서 약 100 ns, QEMU 안에서 약 1.2 µs입니다. 그중 C로 된 호출 층의
일은 15 ns쯤이고 나머지는 모드 전환과 FS 바꾸기입니다(QEMU의 기본 CPU에는 FSGSBASE가 없어
건널 때마다 `arch_prctl`을 두 번 부릅니다). `glVertex`, `glColor`, `glTexCoord`를 정점마다
부르는 옛 게임은 이 값을 정점마다 서너 번 냅니다. 그래서 돌려주는 값이 없고, 인자를 값으로만
받고(또는 이름이 크기를 말하는 배열 하나를 마지막에: `glVertex3fv`, `glMultiTexCoord2fvARB`,
`glLoadMatrixd`), 나중에 프로그램의 메모리를 읽지 않는 호출(`gl32_batch`: `glBegin`, `glEnd`,
`glEnable`, `glBindTexture`, `glTranslatef`, `gluPerspective`...)은 건너가지 않습니다. 그
입구는 가져오기 번호와 인자(배열이면 그 내용까지)를 스레드마다의 고리(4GiB 아래 64KiB)에
베끼고 바로 돌아오는 32비트 코드입니다. 다른 호출이 건너갈 때마다(어느 DLL의 것이든:
`glGetError`, `glGet*`, `glReadPixels`, `SwapBuffers`, `wglMakeCurrent`, `glFlush`...), 그리고
콜백이 돌아올 때 고리의 호출을 먼저 차례대로 합니다. 고리가 차면 들어가지 못한 호출이 그대로
건너갑니다. 같은 스레드가 같은 컨텍스트로 같은 차례대로 부르므로 프로그램이 보는 것은
그대로입니다: `glEnd` 뒤의 현재 색·법선·텍스처 좌표, 오류의 차례, `glNewList`로 기록하는
표시 목록, 컨텍스트마다의 상태(`glcheck`의 검사 다섯 가지가 32비트와 64비트에서 봅니다).
프로그램의 정점 배열을 읽는 `glDrawArrays`, `glArrayElement`, `glLockArraysEXT`와 `glFlush`,
`glFinish`는 모으지 않습니다. 배열의 크기를 pname이 정하는 호출(`glLightfv/iv`, `glMaterialfv/iv`, `glLightModel*v`, `glFog*v`, `glTexEnv*v`, `glTexParameter*v`, `glTexGenfv/dv/iv`)과 `glEdgeFlagv`도 모읍니다: 입구가 pname을 표(`gl32_pnames`)에서 찾아 gl.c가 읽는 만큼만 베끼고, 표에 없는 pname(잘못된 것, gl.c가 받지 않는 `GL_COLOR_INDEXES`)이면 그대로 건너가서 `GL_INVALID_ENUM`이 제자리에 납니다(`glcheck`: 모아 둘 때와 건널 때와 x64의 그림이 같음, 오류의 차례, 두 스레드가 저마다의 문맥과 고리로 함께 그리기). `WINRUN_GL32_NOBATCH=1`이면 모든 호출이 건너갑니다(비교용).

| `glcheck32.exe bench` | 호스트 | QEMU 안의 Ditto |
|---|---|---|
| 정점 하나(`glColor4f`, `glTexCoord2f`, `glVertex3f`), 호출마다 건너갈 때 | 약 390 ns | 약 6.2 µs |
| 정점 하나, 모아 둘 때 | 약 120 ns | 약 1.9 µs |
| 같은 정점, 64비트 `glcheck.exe` | 약 85 ns | 약 1.4 µs |
| `glColor3f` 한 번(glBegin 밖): 건널 때 / 모아 둘 때 / 64비트 | 108 / 23 / 9 ns | 1.7 / 0.23 / 0.11 µs |
| 건너가는 호출 하나(`glGetError`) | 약 95 ns | 약 1.2 µs |

**FS 기준 주소.** 건널 때마다 FS 기준 주소를 프로그램의 TEB와 winrun 자신의 TLS 사이에서
바꿉니다. CPU에 FSGSBASE가 있으면(Zen 4를 비롯한 요즘 x86-64 CPU는 모두, QEMU에서는
`-cpu max`나 EPYC-Genoa 같은 최신 모델) 커널이 CR4.FSGSBASE를 켜고 리눅스처럼
`AT_HWCAP2`(HWCAP2_FSGSBASE)로 알리며, winrun은 시스템 호출 없이 `wrfsbase` 한 명령으로
바꿉니다. 없으면(QEMU의 기본 CPU) 건널 때마다 `arch_prctl(ARCH_SET_FS)`를 두 번 부릅니다.
사용자 코드가 스스로 바꾼 FS·GS 기준 주소는 커널이 작업이 CPU를 떠날 때 CPU에서 다시 읽어
지킵니다: 작업 전환(같은 프로세스의 스레드끼리도), 신호(처리기는 끊긴 코드의 값을 보고, 처리기가
바꾼 값은 리눅스처럼 돌아간 뒤에도 남음), fork, `arch_prctl(ARCH_GET_*)`, ptrace
(`PTRACE_GETREGS`/`SETREGS`; 멈춘 작업이 다른 CPU를 다 떠난 뒤에 읽고 씀). 시험은
`user/tests/fsgsbase.c`이고, FSGSBASE가 없는 CPU에서는 명령이 SIGILL을 내는지 봅니다.

| 건너가는 호출 하나(`glGetError`), QEMU 안의 Ditto | 기본 CPU(`arch_prctl`) | `-cpu max`(`wrfsbase`) |
|---|---|---|
| 호출마다 건널 때(`WINRUN_GL32_NOBATCH=1`) | 약 1.30 µs | 약 0.32 µs |
| 모아 둘 때(고리를 먼저 살피고 건넘) | 약 1.23 µs | 약 0.46 µs |

호스트(리눅스, FSGSBASE 있음)는 원래 `wrfsbase`를 쓰므로 그대로 약 95 ns입니다. QEMU 수치는
명령을 흉내 내는 값이라 실제 CPU의 비율과는 다릅니다. FSGSBASE가 없는 CPU에서 32비트 쪽 FS를
선택자(LDT나 GDT의 TLS 칸)로 바꿔 시스템 호출을 하나로 줄이는 길은 아직 없습니다: 커널에
`modify_ldt`가 없고, `arch_prctl(ARCH_SET_FS)`가 리눅스와 달리 FS 선택자를 0으로 되돌리지 않으며,
작업 전환이 선택자로 정해진 기준 주소를 따로 지키지 않기 때문입니다.

```sh
$ glcheck32.exe                        # 32비트 OpenGL 검사 155가지
$ glcheck32.exe bench                  # OpenGL 호출 하나에 드는 값(ns)
$ dcave_gl32.exe --bench 30 --seed 3   # 32비트판, 창 없이 걷고 속도만
```

### GLQuake

![GLQuake가 Ditto의 창 시스템 안에서 도는 모습](img/glquake-ditto.png)

id Software의 GLQuake(1997)를 고치지 않은 윈도우 API 그대로 64비트로 빌드해
winrun 위에서 돌립니다. 엔진 소스는 GPL이고 원래 게임 데이터는 자유롭지 않아서,
자유 데이터인 LibreQuake를 소스에서 빌드해 씁니다. 엔진에 댄 패치는 64비트
옮기기, 요즘 맵을 위한 한도 넓히기, FitzQuake·RMQ 프로토콜, 안개입니다.
opengl32에서 함수 53개를 가져오고, 멀티텍스처(`GL_SGIS_multitexture`)는
`wglGetProcAddress`로 받아 벽 텍스처와 빛 지도를 한 번에 그립니다.

| 데모 (LibreQuake) | 프레임 | 호스트 320x240 | QEMU 안의 Ditto 320x240 |
|---|---|---|---|
| demo1 (lq_e1m4) | 2,917 | 119 fps | |
| demo2 (lq_e2m5) | 2,278 | 268 fps | |
| demo3 (lqdm3) | 1,232 | 73 fps | 3.4 fps |

Ditto에서의 값은 가속 없는 QEMU(TCG) 안이라 호스트보다 약 21배 느립니다.
GLQuake의 벽은 텍스처 두 장(벽과 빛 지도), 알파 검사, 삼선형 밉맵,
GEQUAL 깊이 비교로 그려지는데, 처음에는 이것 때문에 모든 화소가 정확한 길로
갔습니다. 빠른 길이 이것들을 받게 되면서 호스트 값이 61·102·51 fps에서 위처럼,
Ditto 안의 값이 2.2 fps에서 3.4 fps로 올랐습니다.
빌드, 데이터, 실행 방법은 [ports/quake](../ports/quake/README.md)에 있습니다.

### Quake III Arena 엔진

![Ditto의 창 시스템에서 도는 ioquake3와 OpenArena](img/openarena-ditto.png)

Quake III Arena(1999)의 엔진을 이어 관리하는 ioquake3를 64비트 윈도우
.exe로, 자유 게임 OpenArena의 게임 코드를 DLL 세 개로 빌드해 돌립니다.
SDL 2는 Ditto가 윈도우 API 위에 새로 쓴 작은 층(`ports/ioq3/sdl_ditto.c`,
함수 약 90개)으로 바꿨습니다. 봇 셋과 하는 대전을 녹화해 timedemo로
재생하면 이 컴퓨터에서 320x240 초당 40~70장(녹화마다 장면이 다름), KVM
없는 QEMU 안의 Ditto에서 같은 장 수로 초당 2~4장입니다. 창 시스템의
터미널에서 띄우면 자기 창에 맵을 그리고, 키보드와 마우스로 돌고 걷습니다
(`make check-q3`). 이 게임을 처음 돌리며 winrun의 OpenGL에서 무한대 텍스처
좌표로 죽는 버그를 하나 찾아 고쳤습니다. 빌드, 데이터, 실행 방법은 [ports/ioq3](../ports/ioq3/README.md)에 있습니다.

## DLL

대부분의 윈도우 프로그램은 자기 DLL을 함께 가져옵니다. winrun은 윈도우
로더처럼 이것을 불러옵니다.

- **찾는 곳**: 프로그램 폴더, (DLL이 DLL을 부를 때) 그 DLL의 폴더, 현재 폴더,
  `PATH` 순서. 이름의 대소문자는 가리지 않고, `.dll`이 없으면 붙입니다.
- **올리기**: 두 DLL이 같은 기준 주소를 원하면 하나를 옮기고 재배치합니다.
- **묶기**: DLL끼리 서로 가져와도(순환) 됩니다. 이름, 서수, 전달
  내보내기(`dllb.mul`, `kernel32.GetTickCount`처럼 다른 DLL로 넘기는 것)를
  모두 따라갑니다.
- **DllMain과 TLS**: 프로세스 시작(DLL_PROCESS_ATTACH)은 의존하는 DLL부터,
  끝(DLL_PROCESS_DETACH, `ExitProcess` 때)은 거꾸로 알립니다. 스레드가
  생기고 끝날 때도 알리며, `DisableThreadLibraryCalls`를 부른 DLL에는
  알리지 않습니다. `__declspec(thread)` 변수는 모듈마다 자기 칸을 받습니다.
- **함수들**: `LoadLibrary`, `GetProcAddress`(이름·서수·전달),
  `GetModuleHandle(Ex)`, `GetModuleFileName`, `FreeLibrary`,
  `VirtualQuery`, 예외 되감기(`RtlLookupFunctionEntry`), toolhelp 모듈 목록이
  모든 모듈을 압니다. 시스템 DLL은 `C:\Windows\System32\kernel32.dll`처럼
  보입니다.
- **없을 때**: 필요한 DLL이 없으면 프로그램은 시작하지 않고, 어느 모듈이 무엇을
  찾지 못했는지 말한 뒤 상태 127로 끝납니다. `LoadLibrary`는 NULL과 오류
  126을 돌려줍니다.

## C 런타임

ucrtbase, msvcrt, vcruntime140의 함수 1,200여 개를 Ditto가 짰습니다.
printf 계열(`%ls`, `%I64d`, `%zu` 등 윈도우 형식 포함), 파일과 스트림, 문자열,
수학, 시간, 로캘, `_beginthreadex`, `atexit`, `_onexit` 표, `signal`, `spawn`
계열이 있습니다. 윈도우와 맞춘 점:

- `long`은 32비트, `wchar_t`는 16비트(UTF-16)입니다.
- 텍스트 모드 파일은 쓸 때 `\n`을 `\r\n`으로, 읽을 때 거꾸로 바꿉니다.
- ANSI 코드 페이지와 OEM 코드 페이지가 모두 65001(UTF-8)입니다. 윈도우의
  "세계 언어 지원을 위해 유니코드 UTF-8 사용"을 켠 것과 같아서, 한글이
  그대로 오갑니다.

## C++ 예외와 RTTI

Visual C++ ABI의 C++ 예외를 Ditto가 직접 처리합니다(`cxx.c`).

- `_CxxThrowException`, `__CxxFrameHandler3`(clang과 옛 MSVC의 표),
  `__CxxFrameHandler4`(Visual C++ 2019 이후의 압축 표). 두 형식을 같은 내부
  모양으로 읽고 함수마다 캐시해 둡니다.
- catch 블록, 다시 던지기, 소멸자 정리, 예외 객체 복사 생성자,
  `std::uncaught_exceptions`, `set_terminate`, `noexcept` 위반 시 terminate.
- RTTI: `dynamic_cast`, `typeid`, `type_info::name()`.
- 아무도 잡지 않은 예외는 형식과 `what()`, 던진 곳을 한국어로 보고하고
  `abort()`처럼 상태 3으로 끝납니다.

```
winrun: 처리되지 않은 C++ 예외 (class std::runtime_error: "디스크가 꽉 찼어요") 위치 cxxcheck.exe+0x1a2b
```

## C++ 표준 라이브러리 DLL (msvcp100~msvcp140)

Visual C++ 2010부터 `std::string`, `std::vector` 같은 템플릿은 프로그램 안에 들어가고,
프로그램이 msvcp에서 가져오는 것은 그 밑의 기계 장치입니다. winrun은 그 부분을 직접
짰습니다(`msvcp.c`, 32비트는 `msvcp32.c`).

- **`std::mutex`·`condition_variable`·`thread`의 바탕**: `_Mtx_*`(재귀 잠금, 시간 제한),
  `_Cnd_*`(시간 제한 대기), `_Thrd_join`·`_Thrd_detach`·`_Thrd_id`·`_Thrd_sleep`·`_Thrd_yield`·
  `_Thrd_hardware_concurrency`. 뮤텍스와 조건 변수는 프로그램의 메모리에 있고(최근
  헤더는 그 안을 프로그램이 직접 0으로 채움), 모든 칸이 0에서 시작하는 futex 꼴입니다.
- **시계**: `_Query_perf_counter`, `_Query_perf_frequency`, `_Xtime_get_ticks`,
  `xtime_get`, `_Xtime_diff_to_millis2`.
- **`std::_Lockit`**: 라이브러리가 쓰는 종류별 잠금(32비트에서는 `__thiscall`).
- **예외를 던지는 함수**: `_Xlength_error`, `_Xout_of_range`, `_Xinvalid_argument`,
  `_Xruntime_error`, `_Xoverflow_error`, `_Xbad_alloc`, `_Xbad_function_call`,
  `_Throw_C_error`·`_Throw_Cpp_error`(`std::system_error`), Visual C++ 2005·2008의
  `std::_String_base::_Xlen`·`_Xran`. 던진 객체는 Visual C++가 붙이는 형식 이름
  (`.?AVlength_error@std@@`, 그 기반 `logic_error`, `exception`)으로 잡히고 `what()`이
  말합니다(64비트와 32비트 모두).
- **그 밖에**: `_Syserror_map`, `_Winerror_map`, `uncaught_exception(s)`, `_Random_device`.

32비트 프로그램이 쓰는 C++ 멤버 함수(`__thiscall`: 객체가 ecx로 옴)는 몇 바이트의 32비트
코드가 ecx를 반환 주소 밑에 넣고 보통의 stdcall 입구로 넘깁니다. vcruntime140과 msvcrt의
32비트 RTTI(`__RTDynamicCast`, `__RTtypeid`, `__RTCastToVoid`, `type_info`의 `name`·`raw_name`·
`==`·`!=`·`before`, `__std_type_info_*`, `type_info`의 vtable)도 같은 파일에 있습니다.

프로그램이 자기 폴더에 `msvcp140.dll`(또는 msvcp100~120)을 함께 가져왔으면 그것을
씁니다. winrun의 것은 프로그램이 가져오지 않았을 때만 대신합니다(64비트와 32비트 모두).
`make check-pe`가 `t32msvcp.cpp`(30가지: 네 스레드가 잠금 아래에서 세기, 조건 변수의 깨우기와
시간 초과, 재귀 잠금, `_Lockit`, 예외마다 잡히는 클래스와 `what()`, 다중 상속을 건너는
`dynamic_cast`, 실패한 참조 캐스트의 `std::bad_cast`, 널 포인터의 `typeid`)로 시험합니다.

64비트에서 winrun이 던지는 C++ 예외는 `_CxxThrowException`이 x64에서 하듯 ThrowInfo·
CatchableTypeArray·CatchableType·TypeDescriptor를 기준 주소에서 잰 32비트 RVA로 적고, 그 기준을
예외 기록의 네 번째 칸에 넣어 0xE06D7363으로 올립니다(`cxx.c`). 표와 RTTI(locator, 계층, 기반 클래스)는
모두 winrun 안의 한 구조체에 있어 기준에서 4 GiB 안에 들고, 프로그램 자신의 `__CxxFrameHandler3`·`4`가
형식 이름으로 맞춰 잡습니다. `length_error`·`out_of_range`·`invalid_argument`·`runtime_error`·
`overflow_error`·`bad_alloc`·`bad_function_call`·`bad_cast`·`bad_typeid`·`system_error`·`regex_error`·
`ios_base::failure`가 기반 클래스까지 갖추어 `catch (std::exception &)`로도 잡히고 `what()`이 말하며,
`typeid`와 `dynamic_cast`도 됩니다. `system_error`의 `code()`는 값만 있고 범주는 없습니다.

`_Xlength_error`처럼 프로그램이 바로 부르는 함수는 들어올 때의 레지스터에서 던집니다. 옛 문자열과
iostream은 winrun 안 깊은 곳에서 던지는데, winrun의 코드에는 되감기 정보가 없으므로 64비트에서 그
함수들은 몇 바이트의 문(guard)을 거쳐 불립니다. 문은 부른 곳의 돌아갈 주소, 스택 포인터,
보존 레지스터(rbx, rbp, rsi, rdi, r12~r15, xmm6~15)를 스레드마다의 기록 더미에 두고 인자를 그 자리
그대로 둔 채 함수를 부르며, 던질 때는 가장 안쪽 기록에서 프로그램의 프레임으로 갑니다.

아직 없는 것: winrun이 vtable로 부른 함수 안에서 던지기(그때는 전처럼 멈추거나 상태만 남음), 프로그램의 가상
함수가 던진 예외가 winrun의 프레임을 지나 바깥 catch로 가기.

### 옛 Visual C++의 문자열 (msvcp71·msvcp80·msvcp90)

Visual C++ 2003·2005·2008은 `std::basic_string`을 DLL 안에서 미리 만들어 두어, 그때의
프로그램(옛 32비트 게임이 많음)은 문자열 멤버 대부분을 msvcp71·80·90에서 가져다 씁니다.
`msvcpstr.c`가 `char`·`wchar_t`·`unsigned short`(Visual C++ 2003의 기본 `wchar_t`, `/Zc:wchar_t-`)
세 가지를 32비트와 64비트에 짰습니다. 헤더가 프로그램 안에 남기는 멤버(소멸자, `size()`, 때로
`c_str()`)가 객체를 직접 만지므로 배치는 그 헤더(반복자 디버깅이 없는 릴리스) 그대로입니다:
할당자 1바이트(포인터 크기로 채움), 16바이트 버퍼 또는 포인터(`_Bx`), `_Mysize`, `_Myres`
(x86 28바이트, x64 40바이트). 글자는 `_Myres`가 버퍼의 원소 수(16 / 원소 크기)보다 작을 때
버퍼에, 아니면 프로그램의 C 런타임 메모리(프로그램의 소멸자가 `operator delete`로 풂)에
있고, 늘리는 방식도 `_Grow`·`_Copy`를 따릅니다(16바이트 단위에서 하나 모자란 크기, 또는 1.5배).
세 DLL의 배치가 같아 한 벌로 셋을 대신합니다.

- 생성자(할당자를 받는 꼴까지)와 소멸자, `operator=`·`operator+=`·`operator[]`, `assign`·`append`·
  `insert`·`replace`(문자열, 그 일부, 포인터, 포인터와 길이, 글자 n개)·`erase`·`push_back`,
  `find`·`rfind`·`find_first_of`·`find_last_of`·`find_first_not_of`·`find_last_not_of`(네 꼴씩),
  `compare`(여섯 꼴), `c_str`·`data`·`size`·`length`·`capacity`·`max_size`·`empty`·`reserve`·`resize`·
  `swap`·`substr`·`copy`·`_Copy_s`·`at`, 보호 멤버 `_Tidy`·`_Grow`·`_Copy`·`_Eos`·`_Inside`·`_Myptr`,
  `npos`, 자유 함수 `operator+`(문자열·포인터·글자)와 `==`·`!=`·`<`·`>`·`<=`·`>=`.
- 자기 몸의 일부를 넣는 편집(`s.append(s.c_str() + 3)`, `s.replace(0, 3, s, 9, 4)`)도 맞습니다.
- 범위를 넘으면 32비트에서는 `std::out_of_range`("invalid string position"), 너무 길면
  `std::length_error`("string too long")를 던집니다(32비트와 64비트 모두).

이름은 원소를 `^`, `size_t`를 `~`로 둔 꼴로 한 번만 적고, x86과 x64의 이름(64비트의
`QEAA`·`PEBD`·`_K`와 인자의 되풀이 번호)은 그것으로 만듭니다.

`make check-pe`가 `tstrold.cpp`를 msvcp71·80·90에 맞춰 x86으로 세 번(`t32str71.exe`·
`t32str80.exe`·`t32str90.exe`, 48가지), msvcp90의 x64로 한 번(`t64str90.exe`, 48가지) 지어
돌립니다. 배치(짧은 문자열이 할당자 다음의 버퍼에 있는지), 모든 꼴의 편집과 찾기와 비교, 넓은
문자열, 보호 멤버, 던지는 예외를 봅니다. def 파일은 tcppio처럼 그 프로그램이 가져오는
이름 그대로입니다.

아직 없는 것: `begin()`·`end()`처럼 반복자 객체를 돌려주는 멤버(msvcp80·90의 보안 검사가 붙은 반복자). msvcp60은 아래.

#### msvcp60 (Visual C++ 6)

Visual C++ 6(1998)의 `std::basic_string`은 배치가 아주 다릅니다. 32비트뿐이고(64비트 msvcp60은
없음) C 런타임은 msvcrt이며, 넓은 문자열은 그때의 기본 `wchar_t`인 `unsigned short`입니다.
같은 이름을 msvcp60에서 가져오면 `msvcpstr.c`의 같은 멤버가 이 배치로 돕니다.

- 배치: 할당자 1바이트(4로 채움), `_Ptr`, `_Len`, `_Res`(16바이트). 한 번도 메모리를 갖지 않은
  문자열은 `_Ptr`이 0이고 `c_str()`은 `_Nullstr()`(0 하나)입니다. 메모리는 `_Res + 2`개 원소의
  덩어리로, `_Ptr`은 그 원소 하나 뒤를 가리키고 `_Ptr` 앞 1바이트(`_Refcnt`)가 그 글을 함께
  쓰는 다른 문자열의 수입니다. 처음 크기는 31개(`_N | 31`)입니다.
- 쓸 때 복사(copy on write): 문자열 전체의 복사와 대입은 글을 나눠 쓰고 수를 하나 올립니다
  (254개 미만일 때). 나눠 쓰는 글을 고치는 멤버는 먼저 자기 몫을 만듭니다(`_Grow`, `_Split`).
  글자를 고칠 수 있게 내주는 멤버(const가 아닌 `at`·`operator[]`·`begin`·`end`, 반복자를 돌려주는
  `insert`·`erase`)는 글을 얼립니다(`_Freeze`: 수 255). 언 글은 복사해도 나눠 쓰지 않습니다.
  빈 글의 대입(`s = ""`)은 메모리를 풀고, `erase()`는 둡니다.
- 생성자는 모두 할당자를 받는 꼴이고, 반복자는 포인터라 `append`·`assign`·`insert`·`erase`·
  `replace`의 반복자 꼴과 범위 생성자도 있습니다. 개인 멤버 `_Tidy`·`_Grow`·`_Copy`·`_Eos`·
  `_Freeze`·`_Split`·`_Refcnt`, 정적 `_Nullstr`·`_Psum`·`_Pdif`, 던지는 자유 함수 `std::_Xlen`·
  `std::_Xran`(`msvcp32.c`)도 있습니다. `push_back`은 Visual C++ 6에 없었습니다.

`make check-pe`가 `tstrold.cpp`를 `-DMSVCP=60`으로(Visual C++ 6의 클래스 선언으로) x86에서
지어(`t32str60.exe`, 72가지) msvcrt 위에서 돌립니다. 위의 시험에 더해 16바이트 배치, 나눠
쓰기와 그 수, 고치면 갈라지기, 얼리기, 반복자 꼴, 개인 멤버를 봅니다.

msvcp60의 iostream과 로캘은 아래 "msvcp60의 iostream"에 있습니다.

아직 없는 것: `rbegin`·`rend`·`get_allocator`처럼 객체를 돌려주는 멤버.

### iostream과 로캘

Visual C++ 2015 이후의 msvcp140(같은 꼴인 msvcp110·120도)이 내보내는 iostream과 로캘을
`msvcpio.c`가 64비트와 32비트에 함께 짰습니다. Visual C++의 헤더는 iostream의 많은 부분을
프로그램 안에 둡니다. `basic_filebuf`와 `basic_stringbuf`는 통째로, `sputc`·`sgetc`는 버퍼
포인터를 직접 만지고, `use_facet`은 로캘의 facet 표를 직접 읽고, 스트림 클래스의 생성자는
가상 기반 클래스(`basic_ios`)를 직접 배치합니다. 그래서 객체는 모두 Visual C++의 배치
그대로(프로그램의 포인터 크기에 따라 x86과 x64의 오프셋이 다름) 프로그램의 메모리에 있고,
가상 함수는 늘 객체의 vtable로 부릅니다. 그 vtable은 프로그램 것일 수 있습니다(프로그램의
filebuf가 덮어쓴 `overflow`처럼). 32비트 프로그램에서는 그 호출이 32비트 코드로 돌아가고
(`__thiscall`: 객체가 ecx로), winrun이 만든 vtable에는 멤버 함수의 32비트 입구가 들어 있습니다.

- **객체**: `std::cout`·`cerr`·`clog`·`cin`과 `_Ptr_cout` 같은 포인터. C 런타임의 stdin·stdout·
  stderr 위에 있어(버퍼는 FILE의 것) `printf`와 섞여도 차례가 맞습니다. `cin`과 `cerr`는
  `cout`에 묶여(tie) 있고 `cerr`는 `unitbuf`입니다.
- **`ios_base`·`basic_ios<char>`**: `flags`·`setf`·`unsetf`·`width`·`precision`·`fill`, 상태
  (`clear`, `setstate`, `exceptions`; 32비트에서는 막은 상태가 생기면 `ios_base::failure`를
  던짐), `rdbuf`·`tie`, `getloc`·`imbue`, `iword`·`pword`, `ios_base::Init`, `sync_with_stdio`.
- **`basic_streambuf<char>`**: 생성자와 소멸자, `_Init`, 공개 멤버(`sputc`, `sputn`, `sgetc`,
  `sbumpc`, `snextc`, `sgetn`, `sputbackc`, `pubsync`, `pubseekoff`, `getloc`, `pubimbue` ...),
  보호 멤버(`setg`, `setp`, `gbump`, `_Gninc` ...), 가상 함수의 기본 동작과 vtable.
- **`basic_ostream<char>`**: 생성자(가상 기반 클래스를 만들지 말지 알리는 숨은 인자까지),
  `sentry`·`_Sentry_base`, 정수·실수·`bool`·포인터·`streambuf *`의 `operator<<`, 함수 포인터의
  `operator<<`(조작자), `put`, `write`, `flush`, `tellp`, `seekp`, 그리고 `endl`·`ends`·`flush`,
  `const char *`·`char`의 `operator<<`. 수는 스트림 로캘의 `num_put`으로 씁니다(winrun의 것이면
  바로, 프로그램이 넣은 것이면 그 `do_put`으로). 진법, `showbase`·`showpos`·`uppercase`,
  `fixed`·`scientific`·`hexfloat`, 너비와 채움(`left`, `internal`), `boolalpha`.
- **`basic_istream<char>`·`basic_iostream<char>`**: `sentry`·`_Ipfx`(공백 건너뛰기는 `ctype`
  표로), 정수·실수·`bool`·포인터의 `operator>>`(범위를 넘으면 `failbit`, basefield 0이면
  `0x`·`0`으로 진법을 앎), `get`, `getline`, `ignore`, `read`, `readsome`, `peek`, `putback`,
  `unget`, `gcount`, `sync`, `tellg`, `seekg`, `char`·`char *`의 `operator>>`, `ws`.
- **로캘**: `locale::classic`·`global`·`_Init`·`_Getgloballocale`, 복사와 소멸(참조 수),
  `==`, `name`, `_Getfacet`, `locale::id`(winrun의 facet은 1~5, 프로그램의 것은 `_Id_cnt` 다음
  번호), `facet`의 `_Incref`·`_Decref`, `_Facet_Register`, `_Locimp`의 `_New_Locimp`·`_Addfac`.
  facet: `ctype<char>`(C 런타임의 문자 분류 표; 헤더의 `is()`가 직접 읽음), `numpunct<char>`
  (`.`, `,`, `true`·`false`를 `std::string`으로), `codecvt<char,char,_Mbstatet>`(변환 없음:
  `basic_filebuf`가 묻는 `always_noconv`), `num_put<char>`, `num_get<char>`. 각 `_Getcat`과
  vtable(Visual C++처럼 같은 이름의 가상 함수는 선언의 거꾸로 차례).
- **`_Fiopen`**: `basic_filebuf::open`이 부르는 것. 열기 방식(`in`·`out`·`app`·`trunc`·`binary`·
  `ate`·`_Nocreate`·`_Noreplace`)을 `fopen`의 모드로 바꿔 프로그램의 C 런타임과 같은 FILE을
  돌려줍니다. 32비트 C 런타임에는 `basic_filebuf`가 쓰는 `_get_stream_buffer_pointers`도
  생겼습니다.

이름은 x86에서 Visual C++가 붙이는 꼴로 한 번만 적고, x64의 꼴은 규칙으로 만듭니다(포인터와
참조에 `E`, 멤버 함수는 `__cdecl`, `size_t`는 `_K`).

`make check-pe`가 `tcppio.cpp`를 x86과 x64로 지어(`t32cppio.exe`·`t64cppio.exe`
39가지) 돌립니다. Visual C++의 헤더 없이 clang으로 짓기에, 클래스는 Visual C++의 이름과
배치와 가상 함수 차례로 그 안에 선언되고, 헤더가 프로그램에 두는 부분(FILE 위의
`basic_filebuf`, 문자열 버퍼, 그 위의 스트림 클래스, 인라인 `use_facet`·`sputc`·`sgetc`)도
헤더처럼 그 안에 있습니다. msvcp140의 def 파일은 그 프로그램이 가져다 쓰는 이름 그대로
만듭니다. `cout`(다른 버퍼로 바꿔 글자를 확인하고, 마지막 줄은 진짜 stdout으로), 파일,
`ostringstream`·`istringstream`·`stringstream`, 형식 플래그, `ctype`·`numpunct`·`codecvt`·
`num_put`, `locale::global`, `ios_base::failure`(`catch (std::exception &)`로 받는 `what()`까지,
64비트와 32비트 모두), msvcp100 이후의 `_Xlength_error`·`_Xout_of_range`, 파이프로 받은 `cin >> int`를
시험합니다.

아직 없는 것: 넓은 문자(`wchar_t`)의 스트림(`wcout`, `basic_ostream<wchar_t>` ...)과 facet,
`collate`·`time_get`·`money_put`·`messages` 같은 다른 facet, 이름 있는 로캘(`locale("ko_KR")`은
"C"가 됨), 천 단위 묶음(grouping), 프로그램이 넣은 `num_get`(읽기는 늘 winrun의 것),
`seekg`·`seekp`의 `fpos` 인자 꼴,
프로그램의 가상 함수가 던진 예외를 받아 `badbit`으로 바꾸기.

#### msvcp100 (Visual C++ 2010)

가져오기는 이름만이 아니라 그 이름을 가져온 DLL도 봅니다(64비트는 `exports.c`, 32비트는 `pe32.c`가
`msvcpio.c`에 넘김). 그래서 같은 이름이라도 DLL의 판에 따라 다른 배치를 쓸 수 있습니다. 배치는
프로세스에 하나로, iostream을 처음 가져온 msvcp DLL이 정합니다(msvcp110~140은 같은 배치). 다른 배치의
DLL에서 또 가져오면 먼저 정한 배치로 가고 stderr에 한 번 알립니다.

msvcp100의 배치는 헤더가 프로그램에 두는 코드가 보는 세 곳에서 다릅니다.

- `basic_streambuf`의 vtable 다음, `_Gfirst` 앞에 잠금(`std::_Mutex _Mylock`, 포인터 하나)이 있어 버퍼
  포인터가 모두 포인터 하나만큼 뒤에 있습니다(인라인 `sputc`·`sgetc`가 읽는 곳).
- `basic_streambuf`의 vtable에 `xsgetn` 다음 `_Xsgetn_s`가 있어 그 뒤의 가상 함수(`xsputn`, `seekoff`,
  `seekpos`, `setbuf`, `sync`, `imbue`)가 한 칸씩 뒤에 있습니다. `_Sgetn_s`도 있습니다.
- `facet`의 `_Incref`·`_Decref`가 가상이 아니라(`_Facet_base`가 없음) facet의 vtable이 소멸자 하나로
  시작하고 그 facet의 가상 함수가 두 칸씩 앞에 있습니다. 프로그램의 facet은 참조 수(`_Refs`)를 직접
  세고, 0이 되면 지웁니다. `facet::_Register`도 있습니다.

`std::_Mutex`의 생성자·소멸자·`_Lock`·`_Unlock`은 아무 일도 하지 않습니다(winrun의 `_Lock`·`_Unlock`이
잠그지 않듯). `make check-pe`가 `tcppio.cpp`를 `-DMSVCP=100`으로(클래스를 Visual C++ 2010의 배치와
가상 함수로 선언) x86과 x64로 지어(`t32io100.exe`·`t64io100.exe` 42가지) msvcp100의 이름으로
돌립니다. 위의 시험 모두에 더해 `_Sgetn_s`(vtable의 `_Xsgetn_s`로), 잠금 다음의 버퍼 포인터,
가상이 아닌 `_Incref`·`_Decref`와 그 없이 vtable로 부르는 `do_widen`을 봅니다.

#### msvcp71·80·90의 iostream (Visual C++ 2003~2008)

이 판들은 msvcp100의 배치(스트림 버퍼의 잠금, 가상이 아닌 `_Incref`·`_Decref`)를 함께 쓰고,
msvcp80·90에는 `_Xsgetn_s`가 있습니다(msvcp71에는 없음). x86에서는 `streamsize`가 `int`, `streamoff`가
`long`이라 이름과 배치가 다릅니다.

- 이름: `streamsize`가 `_J` 대신 `H`, `streamoff`가 `J`입니다(`sputn`, `sgetn`, `xsgetn`, `xsputn`,
  `_Sgetn_s`·`_Xsgetn_s`, `setbuf`, `seekoff`, `width`, `precision`, `write`, `read`, `ignore`,
  `readsome`, `gcount`, `seekg`, `seekp` ...). `msvcpio.c`의 표는 그 자리를 `^`(streamsize)와
  `!`(streamoff)로 적고, 가져온 DLL의 판에 따라 펼칩니다. 32비트 인자도 그 자리는 한 칸입니다.
- 배치: `ios_base`에 8바이트 멤버가 없어 `_Stdstr`이 4, `_Prec`·`_Wide`가 4바이트씩(20, 24),
  `ios_base`가 40바이트, `basic_ios`가 52바이트입니다. 가상 기반 클래스는 `basic_ostream`에서 4,
  `basic_istream`에서 8(`_Chcount`가 4바이트), `basic_iostream`에서 12에 있습니다. `fpos`의 `_Myoff`가
  4바이트(그 뒤에 4바이트를 비우고 `_Fpos`)입니다.
- `std::string`은 `msvcpstr.c`의 배치(할당자가 맨 앞)라 `numpunct`의 `truename` 같은 값도 그 꼴로 돌려줍니다.
- msvcp71: `mbstate_t`가 `int`라 `fpos`·`codecvt`의 이름에 `U_Mbstatet@@` 대신 `H`가 들어가고,
  `_Fiopen`에 보호 인자가 없고, facet의 `_Getcat`은 인자가 하나입니다(msvcp80도).

`make check-pe`가 `tcppio.cpp`를 `-DMSVCP=90`·`80`·`71`로 x86에서, `90`은 x64에서도 지어(`t32io90.exe`·`t64io90.exe`·`t32io80.exe`
40가지, `t32io71.exe` 39가지) 돌립니다. 이 판들은 파일·문자열 버퍼를 프로그램 안에 둔 꼴이라 C 런타임은
UCRT입니다(프로그램 쪽 파일 버퍼가 `_get_stream_buffer_pointers`를 씀).

##### DLL이 내보내는 버퍼와 스트림

Visual C++ 2003~2008의 헤더는 `basic_filebuf<char>`·`basic_stringbuf<char>`와 그 위의 스트림을 DLL에서
가져다 씁니다. `msvcpio.c`가 그것들을 그 헤더의 배치(x86: `basic_stringbuf` 72바이트, `basic_filebuf`
84바이트, msvcp71은 `mbstate_t`가 4바이트라 80바이트)로 짰습니다.

- **`basic_stringbuf<char>`**: 생성자(열기 방식, `std::string`과 열기 방식), 소멸자, `str()`(`msvcpstr.c`의
  문자열을 돌려주고 받음), `overflow`(절반씩, 적어도 32바이트씩 늘림), `underflow`(쓴 데까지 읽기),
  `pbackfail`, `seekoff`·`seekpos`(읽기·쓰기 위치, `_Seekhigh`까지), `_Init`·`_Getstate`·`_Tidy`, vtable.
  `in`이 없으면 읽지 못하고 `out`이 없으면 쓰지 못하며, `ate`는 끝에서, `app`은 늘 끝에 씁니다.
- **`basic_filebuf<char>`**: 생성자(`FILE *`), 소멸자(연 파일이면 닫음), `open`(`char`·`wchar_t` 이름;
  `_Fiopen`으로), `close`, `is_open`, `overflow`·`underflow`·`uflow`·`pbackfail`(`fputc`·`fgetc`·`ungetc`),
  `seekoff`·`seekpos`(`_fseeki64`·`_ftelli64`), `setbuf`(`setvbuf`), `sync`(`fflush`), `imbue`, `_Init`·
  `_Initcvt`·`_Endwrite`, vtable. `FILE`은 프로그램의 C 런타임의 것(32비트면 그 32비트 `FILE *`)이고,
  버퍼 포인터는 비워 두어 모든 글자가 C 런타임의 버퍼를 지납니다. 그래서 `printf`·`fwrite`와 섞여도
  차례가 맞고, 프로그램의 C 런타임이 msvcr71·80·90이어도 됩니다.
- **`basic_istringstream`·`ostringstream`·`stringstream`·`ifstream`·`ofstream`·`fstream`**: 생성자(가상
  기반 클래스를 만들지 알리는 숨은 인자까지; 문자열 스트림은 열기 방식과 문자열, 파일 스트림은
  기본·이름(`char`·`wchar_t`)·`FILE *`), 소멸자 `??1`(가상이라 `basic_ios`의 주소를 받음)과 `??_D`,
  `basic_ios`의 vtable에 든 지우는 소멸자(`delete`), `rdbuf`, `str`, `open`·`close`·`is_open`(실패하면
  `failbit`), vtable과 vbtable. 버퍼는 스트림 클래스의 vbptr(와 `_Chcount`) 다음, 가상 기반 클래스는
  그 뒤에 있습니다(x86: `istringstream`의 버퍼 8, `basic_ios` 80).

`make check-pe`가 `tcppio.cpp`를 `-DMSVCP=90 -DDLLBUF`(그리고 80, 71)로 지어(`t32buf90.exe`·
`t32buf80.exe` 62가지, `t32buf71.exe` 61가지) 돌립니다. 위 시험의 문자열 스트림과 파일 스트림이 모두
DLL의 것이고, C 런타임은 그 Visual C++의 msvcr90(80, 71)입니다. 크기와 배치, 문자열을 주고받는 `str()`,
읽기 전용 버퍼, `ate`, 쓰기 위치만 옮기는 `seekpos`, 버퍼 늘리기, `new`로 만든 스트림의 `delete`,
`filebuf`의 `open`·`close`·`seekoff`·`pbackfail`, 쓰고 되감아 읽는 `fstream`, 없는 파일의 `failbit`,
msvcr의 `fopen`이 준 `FILE *` 위의 `ifstream`을 봅니다.

64비트 msvcp90의 iostream은 `t64io90.exe`(`tcppio.cpp -DMSVCP=90`의 x64판)가 시험합니다.

아직 없는 것: 변환하는 `codecvt`(있으면
바이트를 그대로 씀)와 `_Mychar`를 쓰는 되돌리기, 옛 꼴의 `open(const char *, ios_base::open_mode)`,
`wchar_t`의 버퍼와 스트림.

#### msvcp60의 iostream (Visual C++ 6)

Visual C++ 6의 iostream은 msvcp71의 배치(x86에서 `streamsize`가 `int`, `streamoff`가 `long`,
`mbstate_t`가 `int`, 가상이 아닌 `_Incref`·`_Decref`, 보호 인자가 없는 `_Fiopen`)에 더해 이렇게 다릅니다.
msvcp60에서 가져온 이름이 처음이면 이 배치로 갑니다(32비트뿐이고 C 런타임은 msvcrt).

- `basic_streambuf`에 잠금(`_Mylock`)이 없어 버퍼 포인터가 vtable 바로 뒤에 있고, vtable에 `_Lock`·
  `_Unlock`이 없어 `overflow`부터 두 칸씩 앞에 있습니다(프로그램이 만든 버퍼도 그 차례로 부름).
  `basic_stringbuf`가 68바이트, `basic_filebuf`가 76바이트입니다.
- `ios_base`의 `_Stdstr`이 맨 뒤(`_Ploc` 다음, 36)에 있어 `_Mystate`가 4, `_Prec`·`_Wide`가 16·20입니다.
  크기는 그대로 40바이트(`basic_ios` 52바이트)입니다. `_Addstd`는 정적이 아닌 멤버입니다.
- `ctype<char>`의 `widen`·`narrow`가 가상이 아니라(C++98) vtable은 소멸자와 `do_tolower`·`do_toupper`
  넷뿐이고, `num_put`·`num_get`에 `__int64`의 `do_put`·`do_get`이 없습니다(`operator<<(__int64)`도 없음).
- `std::string`이 쓸 때 복사하는 문자열(위의 "msvcp60")이라 `str()`·`truename()`·`name()`이 그 꼴로
  돌려줍니다(글이 있으면 `_Res + 2`바이트 덩어리, 수 0). `basic_stringbuf`의 `str(const string &)`도 그
  꼴을 읽습니다.
- 이름: `seekoff`·`pubseekoff`·`seekg`·`seekp`의 방향이 열거형 `ios_base::seekdir`(`W4seekdir@ios_base@2@`)이고,
  `basic_ostream`·`basic_istream`의 생성자에 셋째 인자(`_Doinit`, `_Noinit`: `@_N1@Z`)가 있으며,
  `_Getfacet`이 둘째 인자(`bool`)를 받고, 파일 버퍼와 파일 스트림의 `open`과 이름을 받는 생성자에 보호 인자가
  없습니다. `ostream::sentry`는 헤더 안에서 `opfx`·`osfx`를, `istream`은 `ipfx`·`isfx`를 부릅니다.
  `_Lockit`은 인자 없는 생성자와 소멸자입니다.

`make check-pe`가 `tcppio.cpp`를 `-DMSVCP=60`으로(`t32io60.exe`, 41가지)와 `-DMSVCP=60 -DDLLBUF`로
(`t32buf60.exe`, 66가지) x86에서 지어 msvcrt 위에서 돌립니다. 위 시험에 더해 `ios_base`의 배치, vtable
바로 뒤의 버퍼 포인터, 쓸 때 복사하는 문자열을 돌려주는 `str()`(빈 것은 `_Nullstr`), 프로그램의 버퍼를
`_Lock` 없는 차례로 부르기, 헤더 안의 `_Incref`·`_Decref`, `seekdir` 열거형의 `pubseekoff`를 봅니다.
Visual C++ 6의 헤더가 없어 배치와 이름은 그 헤더(`<xiosbase>`, `<streambuf>`, `<ostream>`, `<xlocale>`)를
따라 다시 적은 것입니다.

아직 없는 것: `_Locimp`의 `_Name`이 Visual C++ 6의 문자열이 아님(헤더가 `name()`을 안에서 읽는
프로그램은 틀림), `basic_filebuf`·`basic_stringbuf`의 안쪽 멤버(프로그램이 보지 않는 곳은 msvcp71의 것),
`_Strstate`를 받는 `_Init`, `basic_ostream(_Uninitialized)`, 옛 꼴의 `ios_base::io_state`·`open_mode` 인자,
넓은 문자 스트림.

## 구조적 예외

`__try`/`__except`, 벡터 예외 처리기, `RaiseException`, 하드웨어 예외(잘못된
메모리 접근, 0으로 나누기, 스택 넘침)를 윈도우처럼 두 단계(찾기, 되감기)로
처리합니다. 아무도 처리하지 않은 예외는 종류와 위치(`프로그램.exe+0x...` 또는
`어느.dll+0x...`)를 보고하고 끝납니다.

### 오류 보고서

아무도 처리하지 않은 예외로 프로그램이 끝나면 winrun은 한 줄 말고도 파일을 하나
남기고 그 경로를 알려 줍니다. 그 파일 하나만 보내면 됩니다.

```
winrun: 처리되지 않은 예외 0xC0000005 (메모리 접근 위반: 0x480 읽기) 위치 Steam.exe+0x70976
winrun: 오류 보고서를 /home/user/ditto-crash/winrun-Steam.exe-20270101-120000.txt에 저장했습니다
```

`~/ditto-crash/winrun-프로그램-날짜-시각.txt`(`user/w64/crash.c`)에는 레지스터,
예외가 난 곳(모듈+오프셋, 그 앞의 가장 가까운 내보낸 함수), 스택에서 찾은 돌아갈
주소들(같은 식으로), winrun이 마지막으로 받은 윈도우 함수 64개, 불러온 모듈과 그
주소, winrun에 없어서 가져오지 못한 함수와 실제로 불린 것이 들어갑니다. 32비트와
64비트 프로그램 모두 같습니다. 마지막 호출 목록은 32비트는 호출 층이, 64비트는 가져온
함수마다 붙는 몇 바이트짜리 연결부가 적습니다(C 런타임, C++ 라이브러리, OpenGL,
Vulkan은 너무 자주 불려서 빼고, `WINRUN_NORING=1`이면 연결부를 붙이지 않음).

winrun에 없는 함수를 프로그램이 부르면 윈도우 함수가 실패할 때처럼 0(`FALSE`,
`NULL`)을 돌려주고 `GetLastError()`는 `ERROR_CALL_NOT_IMPLEMENTED`(120)가 됩니다.
함수마다 한 번 "프로그램이 부른 kernel32.dll!이름는 Ditto에 아직 없습니다"라고
알립니다. 프로그램이 실패를 보고 다른 길로 가면 그대로 돌고, 그 뒤에 죽으면 그
호출은 오류 보고서의 "missing and called"에 남습니다. 32비트 프로그램에서 인자
모양(서명)을 모르는 함수는 스택을 맞출 수 없어 전처럼 멈추고, 그때도 보고서를 남깁니다.

## 소켓, 소리, 타이머, 콘솔 입력

게임과 네트워크 프로그램이 kernel32 다음으로 많이 쓰는 것들입니다.

- **윈도우 소켓(ws2_32, wsock32)**: Ditto 커널의 TCP/UDP 위에 바로 얹었습니다.
  소켓은 다른 핸들과 같은 핸들이고, `select`(윈도우의 `fd_set`과 32비트
  `timeval`), 논블로킹(`ioctlsocket FIONBIO`, `WSAEWOULDBLOCK`), `FIONREAD`,
  소켓 옵션(시간 제한과 `SO_LINGER`는 윈도우 형식으로 바꿈), `getaddrinfo`와
  `gethostbyname`(64비트 윈도우의 `hostent`, `addrinfo` 배치)이 있습니다. 오류는
  `WSAE...` 번호로 돌려줍니다. 옛 게임이 쓰는 wsock32도 같은 함수입니다.
  **겹친(overlapped) 소켓**: `WSARecv`·`WSASend`·`WSARecvFrom`·`WSASendTo`와
  `WSAIoctl`로 얻는 `AcceptEx`·`ConnectEx`·`DisconnectEx`·`GetAcceptExSockaddrs`
  (mswsock.dll에서도). 바로 끝날 수 있는 것은 바로 끝내되 윈도우처럼 이벤트,
  완료 포트의 패킷, 완료 루틴을 다 거치고, 못 끝나는 것은 `WSA_IO_PENDING`으로
  돌려준 뒤 winrun의 `poll` 스레드가 소켓이 준비되면 마칩니다. 0바이트 `WSARecv`는
  읽을 것이 생길 때 끝나고(libuv가 이렇게 기다림), `SIO_BASE_HANDLE`은 소켓 자신,
  `SIO_KEEPALIVE_VALS`는 TCP keep-alive 시간입니다. 소켓을 닫으면 기다리던
  작업은 취소로 끝납니다.
- **winmm**: `timeGetTime`, 주기 타이머(`timeSetEvent`), 그리고 소리 출력
  `waveOut...`. 아래 "게임의 소리와 입력"의 믹서로 섞여 카드([sound.md](sound.md))로 갑니다. 8·16·24·32비트 정수, 32비트 실수,
  `WAVEFORMATEXTENSIBLE`, 1~8채널(가운데 채널은 양쪽에 반씩)을 받고,
  `waveOutSetVolume` 크기를 곱하고, 카드가 못 내는 빠르기는 바꿔서 냅니다.
  버퍼는 카드에 보냈을 때가 아니라 *실제로 소리가 난* 때(`GETODELAY`로 셈)
  `WHDR_DONE`과 콜백(함수, 창, 스레드, 이벤트)으로 돌려줘서, `waveOutGetPosition`과
  게임의 소리 위치가 들리는 소리와 맞습니다. 카드가 없거나 다른 프로그램이 쓰고
  있거나 `DITTO_NO_SOUND`가 있으면, 버퍼를 실제 시간에 맞춰 "재생한" 것으로
  처리하는 무음 장치가 대신해서 소리 버퍼가 비기를 기다리는 게임도 멈추지
  않습니다. winmm의 조이스틱(`joyGetPos`)과 CD 음악(MCI)은 "없음"으로 답합니다.
- **콘솔 입력 레코드**: `ReadConsoleInput`, `PeekConsoleInput`,
  `GetNumberOfConsoleInputEvents`, `WriteConsoleInput`. 터미널에서 온 바이트를
  해석해(화살표, F1~F12, Ctrl 조합, UTF-8 한글) 키 누름과 뗌 두 레코드로
  만들고, 가상 키 코드와 스캔 코드를 채웁니다.
- 그 밖에 옛 게임이 부르는 `GlobalMemoryStatusEx`, `GetVersionExA`,
  `PulseEvent`, `ChangeDisplaySettings`(창 모드로 남음), `InitCommonControls`.

`netcheck.exe`(`user/w64/test/netcheck.c`)가 루프백으로 UDP와 TCP(10만 바이트
왕복), `select`, 이름 풀이, 완료 포트로 받는 `AcceptEx`·`ConnectEx`·`WSARecv`, 자기 서버에 대는
WinHTTP(청크, 리디렉션, POST, 비동기), 타이머, 소리 버퍼, 콘솔 입력 레코드를 73가지로 확인합니다.
HTTPS는 빌드 머신에서 시험 루트로 서명한 OpenSSL `s_server`에 대어 TLS 1.3과 1.2, 모르는 루트의
거절을 손으로 확인했습니다.

## 게임의 소리와 입력

윈도우 게임이 소리를 내고 입력을 읽는 API들을 winrun이 직접 갖고 있습니다
(Wine 없이). 64비트와 32비트 프로그램 모두 됩니다.

### 소리: 믹서 하나

`waveOut`, DirectSound, XAudio2, WASAPI는 모두 winrun 안의 **믹서 하나**
(`user/w64/audio.c`)의 흐름(stream)입니다. 믹서가 프로세스의 `/dev/dsp`를
48000 Hz 16비트 스테레오, 256프레임 조각 네 개(21 ms)로 열고, 한 번 돌 때마다
모든 흐름의 프레임을 실수로 더해 카드에 씁니다. 그래서 음악은 XAudio2로,
효과음은 DirectSound로 내는 게임도 함께 들리고, 모든 API의 "지금 어디"는 같은
두 수(섞은 프레임, 카드가 실제로 낸 프레임 `GETODELAY`)에서 옵니다. 형식은
8·16·24·32비트 정수, 32비트 실수, `WAVEFORMATEXTENSIBLE`, 1~8채널(스피커 마스크로
스테레오로 접음)이고, 빠르기는 선형 보간으로 바꿉니다. 아무 소리가 없으면 1초
동안 조용함을 쓰다가 카드를 닫습니다. 카드가 없으면 시계가 대신합니다.

- **DirectSound 8**(`dsound.c`): 주 버퍼(형식, 크기, 팬, 3D 청취자)와 보조 버퍼.
  `Lock`/`Unlock`은 버퍼 메모리 그대로(32비트 프로그램은 4 GiB 아래),
  `Play`(한 번, 반복), `Stop`, `GetCurrentPosition`(재생 커서는 카드가 낸 곳,
  쓰기 커서는 믹서가 읽은 곳), 위치·정지 알림(`IDirectSoundNotify`), 크기, 팬,
  빠르기, `DuplicateSoundBuffer`, 간단한 3D(거리와 방향), `DirectSoundEnumerate`,
  `CoCreateInstance`. 녹음(`DirectSoundCapture`)과 효과(`SetFX`)는 없습니다.
- **XAudio2 2.7~2.9**(`xaudio2.c`): 엔진 하나가 믹서의 흐름 하나이고, 믹서가 한 번
  돌 때가 XAudio2의 처리 한 번입니다. 소스 목소리(버퍼 대기열, 재생·반복 구간,
  반복 횟수, `ExitLoop`, `FlushSourceBuffers`, `Discontinuity`, 빠르기 비율), 처리
  단계 순서의 서브믹스 목소리, 마스터링 목소리, 보내기마다의 행렬, 크기와 채널
  크기. 콜백(처리 시작·끝, 버퍼 시작·끝, 반복 끝, 흐름 끝, 엔진 콜백)은 믹서
  스레드에서 엔진의 재진입 잠금을 쥔 채 불러서, 콜백 안에서 다음 버퍼를 넣을 수
  있습니다. 2.8·2.9는 `XAudio2Create`, 2.5~2.7은 `CoCreateInstance`(2.7의 표:
  `Initialize`, `GetDeviceDetails`, 플래그 없는 `GetState`). 효과(XAPO, 잔향)와
  필터는 받기만 하고 적용하지 않으며(소리는 그대로), ADPCM·xWMA·XMA 형식은
  없습니다. X3DAudio(`X3DAudioCalculate`)는 거리 곡선(없으면 거리에 반비례)과
  가장 가까운 두 스피커 사이의 팬, 도플러 비율을 셉니다.
- **WASAPI**(`mmdev.c`): 재생 끝점 하나(`IMMDeviceEnumerator`, 모음, `IMMDevice`와
  속성 저장소, `IMMEndpoint`)와 공유 모드 `IAudioClient`1~3. 믹스 형식은 32비트
  실수 스테레오지만 믹서가 내는 어떤 형식으로든 초기화됩니다
  (`AUTOCONVERTPCM`을 준 것처럼). 프로그램이 `IAudioRenderClient`로 채우는 고리를
  믹서가 한 번 돌 때마다 읽고, 이벤트 방식이면 그때마다 이벤트를 켭니다(약
  5 ms). 패딩, 들린 곳을 주는 `IAudioClock`, `ISimpleAudioVolume`,
  `IAudioStreamVolume`, avrt.dll의 스레드 특성. 독점 모드는 거절해서(게임은 공유
  모드로 물러남) 쓰지 않습니다.

쓰고 나서 들릴 때까지 약 21~25 ms입니다(`check-sound`가 잼). 믹서 스레드는
허락되면 `SCHED_FIFO` 20, 아니면 nice -11로 돌아서 게임이 모든 CPU를 바쁘게
해도 소리가 끊기지 않습니다([sound.md](sound.md#윈도우-프로그램)).

### 스레드 우선순위

`SetThreadPriority`·`GetThreadPriority`·`SetPriorityClass`·`GetPriorityClass`는
윈도우의 단계(프로세스 등급의 기준에 스레드의 상대값을 더한 1~31)를 스레드의
리눅스 nice로 바꿉니다: 보통 프로세스의 보통 스레드(8단계)가 nice 0이고 한 단계에
2~3씩(`THREAD_PRIORITY_LOWEST`는 nice 5, `HIGHEST`는 -4). 보통·높음 등급의
`THREAD_PRIORITY_TIME_CRITICAL`은 윈도우에서도 실시간이 아닌 15단계라서
`RLIMIT_NICE`가 허락하는 가장 좋은 nice(-15까지)이고, 게임의 바쁜 시간 임계
스레드도 데스크톱과 무게로 CPU를 나눕니다(실시간이었다면 CPU의 95%를 가져감).
`REALTIME_PRIORITY_CLASS`와 avrt.dll `AvSetMmThreadCharacteristics`(MMCSS)의 소리
작업("Pro Audio", "Audio")은 허락되면 `SCHED_RR` 1~17(믹서의 20 아래), 아니면 가장
좋은 nice이고, MMCSS의 다른 작업("Games", "Playback" 등)은 15단계(nice)입니다. 모두 `SCHED_RESET_ON_FORK`를 달아서 게임이 띄우는 프로그램은
보통으로 시작하고, 새 스레드는 만든 스레드가 아니라 프로세스 등급의 보통 단계로
시작합니다(윈도우처럼). 커널의 실시간 조절이 멈추지 않는 시간 임계 스레드에게도
각 초의 5%를 남깁니다.

### 입력

- **XInput**(xinput1_1~1_4, 9_1_0; `xinput.c`): 커널의 `/dev/input/event*` 게임
  컨트롤러([usb.md](usb.md)) 가운데 네 개, Xbox 패드가 먼저. 리눅스 xpad의
  코드를 가진 패드는 그대로, 다른 HID 패드는 자리로(앞의 네 버튼이 A B X Y, 다음이
  어깨 버튼, 트리거, Back, Start, 스틱 버튼; Rx·Ry가 없으면 Z·Rz가 오른쪽 스틱).
  `XInputGetStateEx`(번호 100, 가이드 버튼), `GetCapabilities`, 배터리.
  진동(`XInputSetState`)은 받기만 합니다.
- **DirectInput 8과 3~7**(dinput8.dll, dinput.dll, A와 W; `dinput.c`): 시스템
  키보드와 마우스, 그리고 패드마다 조이스틱. 키와 마우스의 움직임은 창 시스템이
  준 그대로 오고(마우스는 움직인 양 자체), 패드는 물을 때 읽습니다.
  `SetDataFormat`은 어떤 형식이든 종류·순번·GUID로 장치의 개체에 맞춰서
  `c_dfDIKeyboard`, `c_dfDIMouse(2)`, `c_dfDIJoystick(2)`, 프로그램이 직접 만든
  형식이 모두 됩니다. `GetDeviceState`, 버퍼에 쌓는 `GetDeviceData`,
  `EnumDevices`·`EnumObjects`, 속성(버퍼 크기, 축 방식, 범위, 데드존, 이름,
  VID/PID), 이벤트 알림, `Poll`. 독점(exclusive) 마우스는 포인터를 잠급니다.
  힘 되먹임과 액션 맵은 없습니다.
- **원시 입력**(raw input): `RegisterRawInputDevices`, `WM_INPUT`과
  `GetRawInputData`(프로그램의 비트 수에 맞는 배치), 장치 목록과 정보. 마우스는
  움직인 양을, 키보드는 스캔 코드와 가상 키를 줍니다.
- **포인터**: `ShowCursor`의 횟수가 0 아래면 창 위에서 숨기고, `ClipCursor`는
  창 시스템이 포인터를 그 사각형 안에 두게 하고, `SetCursorPos`는 포인터를 정말
  그리로 옮깁니다(가운데로 되돌리는 마우스 시점). 창 시스템(dwin)에 이를 위한
  요청(`DW_POINTER`: 숨김, 잠금, 가둠; `DW_WARP`)이 있고, 마우스 사건마다 마우스가
  움직인 양(`dx`, `dy`)이 같이 옵니다. 잠기면 포인터는 그 자리에 있고 움직인
  양만 옵니다.

32비트 프로그램에는 `gameio32.c`가 인터페이스마다 4 GiB 아래의 대리 개체를
주고, 구조체가 다른 메서드만 옮깁니다(나머지는 표의 자리대로 넘김). 포인터가
든 구조체는 각 API가 32비트 배치로 직접 읽고, 콜백은 32비트 코드로 부릅니다.

## 32비트 프로그램

NSIS·Inno Setup 설치기, Firefox 설치 파일의 바깥 프로그램, 스팀은 32비트(x86)
프로그램입니다. winrun은 이것도 Wine 없이 돌립니다(`user/w64/pe32.c`). 64비트
윈도우의 WoW64처럼, 프로그램은 4GiB 아래에 올라 32비트 호환 모드로 돌고, 시스템 DLL
함수를 부르면 winrun의 64비트 함수로 넘어갑니다. 프로그램에게는 64비트 윈도우 위의
32비트 프로그램이라고 알려 줍니다(`IsWow64Process`, `GetNativeSystemInfo`).

```sh
$ ./SteamSetup.exe                 # 실행 비트 없이, 커널이 winrun에게 넘김
$ winrun --info32 setup.exe        # 가져오는 함수 중 32비트로 넘길 수 있는 것
$ winrun --info32-all setup.exe    # 아직 못 넘기는 함수를 하나하나
```

- **넘기는 법**: 함수마다 인자 하나에 글자 하나인 서명이 있습니다: `u`·`i`(32비트
  값), `p`(포인터), `h`(핸들, 부호 확장), `m`(모듈), `s`(SECURITY_ATTRIBUTES),
  `o`(포인터 크기 값을 써 주는 출력), `O`(OVERLAPPED), `q`(LARGE_INTEGER처럼 스택
  두 칸을 쓰는 64비트 값), 그리고 C 런타임의 `d`·`f`(실수), `S`(FILE), `P`(읽고 옮기는
  `char **`). 64비트 결과는 edx:eax로, 실수 결과는 x87의 st(0)로 돌아갑니다(아래 "C 런타임"). 포인터나 핸들이 든
  구조체는 함수마다 32비트 배치로 바꿉니다: 프로세스·모듈 목록(Toolhelp),
  `MEMORY_BASIC_INFORMATION`, 프로세서·메모리 정보, 절대형 보안 기술자, `fd_set`,
  `hostent`, `addrinfo`, `WSADATA`, 아이콘 정보 등. 돌려주는 메모리(`FormatMessage`,
  `CommandLineToArgvW`, `SHGetKnownFolderPath`, `StrDup`, UUID 글자)는 4GiB 아래에
  만듭니다.
- **32비트에서 다르게 만든 것**: SRW 잠금, 조건 변수, `INIT_ONCE`는 32비트에서 포인터
  하나(4바이트)라서 따로 짰습니다. `InitOnceExecuteOnce`, `EnumWindows`처럼 프로그램의
  함수를 부르는 것은 32비트 콜백으로 부릅니다.
- **WoW64 파일 시스템 리디렉션**은 없습니다(System32가 하나뿐). 끄고 켜는 함수는
  성공하고, `GetSystemWow64Directory`는 `C:\Windows\SysWOW64`라고 답합니다.
- 서명이 없는 함수도 `GetProcAddress`로는 찾아집니다. UPX처럼 압축된 프로그램은 모든
  가져오기를 그렇게 찾고 하나라도 없으면 그만두기 때문입니다. 그런 함수를 실제로
  부르면 이름을 밝히고 멈춥니다.
- **번호로 가져오기**: 옛 게임은 몇몇 DLL의 함수를 이름이 아닌 번호로 가져옵니다(가져오기
  표와 `GetProcAddress` 모두). 번호를 이름으로 바꿔서 이으며, 아는 번호는 wsock32와
  ws2_32의 WinSock 1.1 번호 전부(1~23, 51~57, 101~116, 151, wsock32의 1107 `WSARecvEx`),
  dsound.lib의 1~12(`DirectSoundCreate`가 1), comctl32.lib의 2~17과 410~413(창
  서브클래스), oleaut32, shlwapi의 `IsOS`입니다. 그 DLL에 winrun이 아직 없는 함수의
  번호는 이름으로 이어 두었다가 불리면 그 이름을 밝히고 멈춥니다.
- **64비트 나눗셈**: 32비트 코드의 64비트 나눗셈과 나머지(`_alldiv`, `_aulldiv`,
  `_allrem`, `_aullrem`, `_allmul`)를 ntdll과 msvcrt에서 가져오는 프로그램도 됩니다.
- **공용 컨트롤에 보내는 구조체**: 목록 보기·트리 보기·탭의 메시지(`LVM_INSERTITEMW`,
  `LVM_INSERTCOLUMNW`, `LVM_GETITEMTEXTW`, `TVM_INSERTITEMW`, `TVM_GETITEMW`, `TVM_HITTEST`,
  `TCM_INSERTITEMW` 등)는 구조체 안의 포인터가 4바이트라서, `SendMessage`·`SendDlgItemMessage`가
  64비트 꼴로 옮겨 보내고 컨트롤이 쓴 것을 되돌려 줍니다. NSIS의 설치 기록 목록이 이것을
  씁니다. 트리 항목의 핸들은 그 주소라서 32비트 프로그램에는 4GiB 아래에 만듭니다(CryptoAPI의
  해시 핸들도). 컨트롤이 부모에게 보내는 `WM_NOTIFY`는 32비트 꼴로 바꿔서(`NMTREEVIEWW`는
  필드마다) 32비트 창 함수와 대화상자 함수에 줍니다.

시험: `make check-pe32`가 `user/w64/test/pe32/t32api.c`(108가지)를 실행 비트 없는
파일로 Ditto에 넣고 `./t32api.exe`로 돌립니다. 함수는 모두 NSIS의 System 플러그인처럼
`GetProcAddress`로 찾습니다. 같은 디스크의 `glcheck32.exe`가 32비트 OpenGL을 시험합니다
(위의 "32비트 프로그램의 OpenGL"). `dlgcheck32.exe`(`user/w64/test/pe32/dlgcheck.c`, 리소스는
`dlgcheck.rc`를 llvm-rc로)는 NSIS 폴더 쪽처럼 꾸민 자기 리소스의 대화상자를 그려 보고 픽셀을
다시 읽습니다: 흰 머리 띠, 회색 위의 글자, 무리 상자 안의 편집 칸과 단추, 두 줄 부제목,
`SS_BITMAP`과 `LoadImage`, 글꼴에서 나온 대화상자 단위(30가지). `NSIS_SETUP=설치파일.exe`를
주면 그 NSIS(Modern UI) 설치기를 `WINRUN_SHOT`으로 창을 덤프하며 돌려서, 보인 쪽마다 머리 띠가
희고 글자가 잘리지 않고 회색 위에 흰 상자가 없는지(폴더 쪽이면 편집 칸과 "찾아보기"가 있는지),
그리고 설치가 끝나 Program Files 아래의 파일과 레지스트리의 Uninstall 키가 생겼는지 봅니다(설치
파일은 저장소에 없어서 주지 않으면 건너뜀).

**예외**: 32비트 프로그램의 예외 처리기는 `fs:[0]`이 가리키는 스택 위의 사슬입니다.
CPU의 오류(널 포인터, 0으로 나누기, `int3`)는 32비트 코드가 도는 중에 시그널로
오는데, winrun의 시그널 처리기가 예외 기록과 32비트 `CONTEXT`를 프로그램의 스택에
만들고 `KiUserExceptionDispatcher` 자리의 32비트 코드로 돌아갑니다. 거기서 다른
가져온 함수처럼 winrun을 불러, 벡터 처리기(`AddVectoredExceptionHandler`)부터
사슬의 처리기를 하나씩 부릅니다. `RaiseException`, `RtlUnwind`, C 런타임의
`__try` 처리기(`_except_handler3`, Visual C++ 2005 이후의 `_except_handler4_common`,
`_global_unwind2`, `_local_unwind2`·`_local_unwind4`)와 C++의
`_CxxThrowException`·`__CxxFrameHandler3`(FuncInfo를 eax로 받음: 형식으로 catch
찾기, 기반 클래스, 복사 생성자, 되감으며 지역 변수의 소멸자, `throw;`)를 winrun이
짰습니다. 필터·`__finally`·catch 블록은 함수의 ebp로 부르고, `__except` 블록과
catch 다음으로는 함수 자신의 esp로 건너갑니다. 처리기가 돌아오지 않고 건너가서
버려지는 64비트 스택은 그때 돌려받아서, 예외를 수천 번 던져도 스택이 줄지 않습니다.
아무도 처리하지 않으면 `SetUnhandledExceptionFilter`의 필터를 부르고, 없으면
64비트처럼 `처리되지 않은 예외 0x... 위치 프로그램.exe+0x...`를 알리고 끝납니다.
`make check-pe`가 `t32seh.c`(13가지)와 `t32cxx.cpp`(12가지)로 시험합니다.

**콜백**: 스레드 풀(`QueueUserWorkItem`, `TrySubmitThreadpoolCallback`,
`CreateThreadpoolWork`·`Timer`·`Wait`), `RegisterWaitForSingleObject`, 타이머 큐 타이머의
콜백은 winrun의 64비트 작업 스레드가 32비트로 들어가 부릅니다. 작업 스레드마다 32비트
스택과 스레드 블록을 하나 만들어 두고, 함수를 인자 넷까지로 부르고 `ExitThread`로
돌아오는 작은 32비트 발판에서 시작합니다. 프로그램이 받는 `PTP_WORK` 같은 값은 4GiB
아래의 칸으로, winrun 객체가 풀릴 때 함께 풀립니다. `QueueUserAPC`, 대기 타이머의 완료
루틴, `ReadFileEx`·`WriteFileEx`의 완료 루틴도 32비트로 부릅니다. `t32tp.c`(12가지)가
시험합니다.

**UCRT**: Visual C++ 2015 이후로 빌드한 프로그램은 C 런타임을 api-ms-win-crt-\* DLL과
vcruntime140.dll에서 가져옵니다. 프로그램에 링크된 시작 코드가 부르는 것
(`_configure_narrow_argv`, `__p___argc`·`__p___argv`, `_get_initial_narrow_environment`,
`_initialize_onexit_table`·`_register_onexit_function`·`_execute_onexit_table`,
`_crt_atexit`, `exit`, `_seh_filter_exe` 등)과 vcruntime140의 `__std_exception_copy`,
`__current_exception` 등을 32비트로 짰습니다. printf 계열은 모두
`__stdio_common_vfprintf`·`__stdio_common_vsprintf`·`__stdio_common_vswprintf` 등을
지나는데, 32비트 `va_list`의 인자를 형식 문자열대로 winrun의 64비트 형식기가 읽는
꼴(인자마다 8바이트, double은 그대로, 정수는 변환에 맞게 부호 확장)로 넓혀서
넘깁니다. msvcrt의 `printf`, `sprintf`, `_snprintf`, `swprintf`, `vfprintf` 등도 같은
길입니다. `FILE`은 winrun의 FILE에 짝지은 32비트 자리(`__acrt_iob_func`, msvcrt의
`_iob`)이고 `fopen`, `fwrite`, `fgets`, `fclose` 등이 그것을 받습니다. `t32ucrt.c`(18가지)가
시험합니다.

**C 런타임** (`user/w64/crt32.c`): msvcrt와 UCRT의 함수 약 1,000개가 32비트에서 됩니다. 대부분은
값과 포인터만 받고 돌려주는 함수라 서명대로 winrun의 64비트 함수로 넘어가고, 32비트에서
다른 것만 따로 했습니다.

- **실수**: `double` 인자는 스택 두 칸이고 64비트 쪽에서는 xmm 레지스터로 가야 하며(`d`,
  `float`는 `f`), 결과는 x87의 st(0)로 돌아가야 합니다. 서명 앞의 `>d`·`>f`가 그 표시이고,
  넘기는 곳이 돌아가는 길에 값을 st(0)에 올립니다(`sqrt`, `pow`, `floor`, `fmaxf`, `strtod`,
  `atof`, `frexp`, `ldexp` 등 약 160개). Visual C++ 2010까지 쓰던, 인자를 x87 스택으로
  받는 `_CIpow`·`_CIsqrt`·`_CIsin` 같은 도우미와 `_ftol`·`_ftol2`는 winrun이 만든 작은
  32비트 코드입니다.
- **x87 제어 워드**: Direct3D 9는 x87의 정밀도를 24비트로 낮춥니다(윈도우에서처럼). 넘기는
  곳은 32비트 프로그램의 제어 워드를 64비트 스택에 맡겨 두고 winrun의 코드는 리눅스의 것으로
  돌린 뒤 되돌려 놓습니다. 그래서 winrun의 printf와 수학 함수는 늘 정확하고, `_controlfp`,
  `_control87`, `__control87_2`, `_statusfp`, `_clearfp`, `_fpreset`, `fesetround` 등은
  맡겨 둔 프로그램의 제어 워드와 SSE의 MXCSR를 윈도우의 방식으로 읽고 씁니다. 32비트
  프로그램은 윈도우의 기본값(53비트 정밀도)으로 시작하고, 콜백도 프로그램의 제어 워드로
  돕니다.
- **C 런타임이 간직하는 것**: `strerror`의 버퍼, `setlocale`의 이름, `localeconv`의 구조체,
  `localtime`·`gmtime`의 `struct tm`, `asctime`·`ctime`의 글자는 64비트 쪽에서는 4GiB 위에
  있습니다. 프로그램은 4GiB 아래의 사본을 받는데(`>z`·`>w`·`>T`), 사본은 스레드와 함수마다
  하나이고 다음 호출이 덮어씁니다. C 런타임의 버퍼와 같은 수명입니다. `_getcwd(NULL)`,
  `_fullpath`, `_tempnam`, `_dupenv_s`처럼 만들어 주는 글자는 32비트 힙으로 옮겨서 프로그램이
  `free`할 수 있습니다(`>Z`·`>W`).
- **FILE**: msvcrt의 배치(32바이트: `_ptr`, `_cnt`, `_base`, `_flag`, `_file`...)로 4GiB 아래에
  512개를 두고, 각각을 winrun의 FILE에 짝짓습니다(`S`). `_iob`, `__iob_func`,
  `__acrt_iob_func`는 stdin, stdout, stderr부터입니다. 호출마다 `_file`과 `_flag`의 파일 끝·
  오류 비트를 맞춰 두고 `_cnt`는 0이라서, 옛 msvcrt 헤더의 매크로(`getc`, `putc`, `feof`,
  `ferror`, `_fileno`)도 `_filbuf`·`_flsbuf`를 거쳐 맞게 돕니다.
- **time_t**: msvcrt의 `time`, `localtime`, `mktime`, `difftime`, `_stat`, `_findfirst` 같은
  이름은 32비트 `time_t`의 것(`_time32`, `_localtime32`, `_stat32`...)입니다.
- **errno**: 프로그램이 `_errno()`로 받는 칸은 4GiB 아래의 스레드별 칸이고, C 런타임을
  부를 때마다 winrun의 errno와 맞춥니다(프로그램이 `errno = 0`을 써도 그대로).
- **setjmp/longjmp**: `_setjmp3`, `_setjmp`, `longjmp`는 Visual C++의 x86 `jmp_buf`를 씁니다.
  `longjmp`는 그 사이의 SEH 프레임을 되감고(`__finally`와 소멸자가 돎), `setjmp` 때의
  프레임을 그 try 단계까지 되감은 뒤(컴파일러가 준 되감기 함수가 있으면 그것으로) `setjmp`
  다음으로 갑니다. 콜백(예: `qsort`의 비교 함수) 밖으로 뛰어도 됩니다.
- **콜백과 그 밖에**: `bsearch`, `qsort_s`, `_lfind`, `signal`과 `raise`, `__dllonexit`는
  프로그램의 함수를 32비트로 부릅니다. `scanf` 계열은 인자(포인터)를 8바이트로 넓히고,
  `_aligned_malloc`과 `_recalloc`은 32비트 힙에서 합니다. `_pctype`, `__mb_cur_max`,
  `_timezone`, `_tzname`, `_environ`, `_HUGE` 같은 변수도 4GiB 아래에 있습니다.

`t32clib.c`(35가지)가 실수 결과를 비트 하나까지(`sqrt(2)`, `atan2(1, 1)`, UCRT의 `fmaxf`,
`_CIpow`, `_ftol`), `_controlfp(_PC_24)`이 winrun 호출을 건너 유지되는지와 그동안 winrun의
printf가 정확한지, 간직하는 글자와 구조체, FILE과 옛 `getc` 매크로, `fscanf`·`sscanf`, errno,
네 프레임 아래·SEH 프레임 안·`qsort` 비교 함수 안에서의 `longjmp`를 시험합니다.

아직 없는 것: `_create_locale`과 `_l` 함수의 로캘 인자(4GiB 위의 객체), `_spawn`·`_exec`
계열(32비트 포인터 배열), `at_quick_exit`, msvcp의 넓은 문자 iostream(위의 "C++ 표준 라이브러리 DLL"), 32비트 완료 포트(겹친
입출력의 `OVERLAPPED`가 호출 동안만 옮겨짐), 32비트 프로그램의 겹친 소켓 입출력.

## Ditto와 이어지는 곳

- **경로**: 윈도우 프로그램에게 `/home/a`는 `C:\home\a`로 보입니다. 윈도우
  프로그램이 Ditto 프로그램을 실행할 때 인자 중 `C:\...` 경로는 Ditto 경로로
  바꿔 줍니다.
- **프로그램 이름**: 윈도우 프로그램이 `python3.exe`나 `sh.exe`를 찾을 때 그런
  .exe가 없으면 Ditto의 `python3`, `sh`를 찾아 줍니다.
- **클립보드**: `/tmp/.ditto-clipboard`(또는 `DITTO_CLIPBOARD`가 가리키는 파일)에
  UTF-8로 둡니다. 다른 윈도우 프로그램과 Ditto 프로그램이 함께 씁니다.
- **메시지 상자**: `MessageBox`는 창 시스템이 있으면 진짜 상자 창을 띄웁니다
  (아이콘, 단추, Enter·Esc·화살표·밑줄 글자). 창 시스템이 없는 콘솔 프로그램이면
  오류 출력에 제목과 글을 쓰고, 터미널이면 예/아니요를 묻습니다.

  ![winrun이 띄운 MessageBox](img/msgbox.png)
- **toolhelp와 작업 개체**: 프로세스·스레드 목록은 Ditto의 `/proc`에서
  읽습니다. 작업 개체(job object)에 넣은 자식은 함께 끝낼 수 있습니다.
- **언어**: winrun의 메시지는 한국어이고, `LANG`이 `en`으로 시작하면 영어입니다.

## 프로세스 사이의 객체

윈도우 프로그램 하나는 winrun 프로세스 하나이고, 핸들 표도 따로입니다. 여러
프로세스로 도는 프로그램(브라우저와 내용 프로세스, 설치 프로그램과 도우미)이
객체를 넘기는 세 가지 길을 `user/w64/xproc.c`가 맡습니다.

- **상속**: `bInheritHandles`로 만든 자식은 상속 표시(`SECURITY_ATTRIBUTES`의
  `bInheritHandle`, `SetHandleInformation`, `DuplicateHandle`의 인자)가 있는 핸들을,
  `PROC_THREAD_ATTRIBUTE_HANDLE_LIST`가 있으면 거기 적힌 것만, **같은 값으로**
  받습니다. 파일·파이프·소켓·파일 매핑의 fd는 exec를 건너가고, 목록은
  `WINRUN_HANDLES`로 가서 자식의 winrun이 프로그램보다 먼저 같은 자리에 넣습니다.
  `STARTUPINFO`의 표준 핸들이 상속되는 것이면 자식의 표준 핸들도 그 값입니다.
- **다른 프로세스로, 다른 프로세스에서 `DuplicateHandle`**: winrun 프로세스마다
  "대리인" 스레드가 자기 pid 이름의 유닉스 소켓을 듣습니다. 다른 프로세스가
  핸들의 객체를 달라고 하면(fd는 `SCM_RIGHTS`로, `DUPLICATE_CLOSE_SOURCE`면 거기
  핸들은 닫음) 주고, 객체를 받아 넣으라고 하면 새 핸들의 값을 답합니다. 막 띄운
  자식에 대리인이 아직 없으면 생길 때까지 기다립니다. Chromium과 Firefox의 IPC가
  메시지에 핸들을 실어 보내는 방식입니다. `NtQueryObject`는 객체 종류 이름
  ("File", "Section", "Event" 등)을 알려 줍니다.
- **이름**: 이름 있는 이벤트·뮤텍스·세마포어·파일 매핑과 이름 있는 파이프는 어느
  프로세스에서든 이름으로 열립니다(`Local\`은 빼고 봅니다). 같은 이름의 다른 종류는
  `ERROR_INVALID_HANDLE`, 마지막 핸들이 닫히면 이름도 사라집니다.

이름과 공유 상태는 모든 winrun 프로세스가 매핑하는 등록부 파일
(`WINRUN_OBJDIR`, 없으면 `/tmp/winrun-UID/objects`)에 있습니다. 다른 프로세스가 볼
수 있는 이벤트·뮤텍스·세마포어(이름이 있거나, 넘겨진 것)는 상태를 거기 두고
프로세스들이 함께 쓰는 잠금 아래에서 바꾸며, 바꾸면 그 객체를 쓰는 다른 프로세스의
"종"(공유 futex)을 울립니다. 종이 울린 프로세스의 감시 스레드가 기다리던 스레드들을
깨워 다시 보게 합니다. 주인 스레드가 끝난 뮤텍스는 다른 프로세스에서도
`WAIT_ABANDONED`입니다. 알리지 않고 끝난 프로세스는 다음에 붙는 프로세스(나 감시
스레드)가 찾아 지우고, 그 프로세스만 쓰던 객체도 지웁니다. fd가 있는 객체는
fd 자체가 객체라서 등록부에는 이름과 가진 프로세스만 적힙니다.

이름 있는 파이프는 인스턴스를 여러 개 만들 수 있고, `ConnectNamedPipe`는 클라이언트를
기다리며(겹친 입출력이면 `ERROR_IO_PENDING`으로 돌아가 클라이언트가 오면 이벤트와
완료 포트로 끝남), `DisconnectNamedPipe`는 같은 핸들에 다음 클라이언트를 위한 새
파이프를 줍니다.

`xproccheck.exe`(`user/w64/test/xproccheck.c`)가 자기 자신을 자식으로 띄워 이것들을
34가지로 시험합니다(`make check-pe`).

## 아직 안 되는 것

솔직하게 적습니다.

- **Direct3D 10·12, GPU**: Vulkan은 winrun의
  vulkan-1.dll이 리눅스 쪽 Vulkan 로더에 넘기고(32비트 프로그램은 구조체를 64비트
  꼴로 옮겨서), Direct3D 11과 9는 DXVK의 d3d11.dll·dxgi.dll·d3d9.dll을 프로그램 옆에
  두면(32비트 프로그램에는 x32 DLL을) 그 위에서 됩니다
  ([graphics.md](graphics.md)의 "Vulkan과 Direct3D"). 다만 아직 그래픽 카드
  드라이버가 없어 CPU(Mesa의 lavapipe)가 그립니다. OpenGL은 1.1 전체와
  1.2~1.5를 CPU로 그립니다(위). 색 번호 모드와 셰이더(2.0의 GLSL, ARB 어셈블리
  셰이더)는 아직 없습니다.
- **GDI의 빈 곳**: 트루타입 글꼴(어떤 글꼴이든 Ditto 비트맵 글꼴로 그림),
  기울어진 글자, 사각형이 아닌 영역,
  32비트가 아닌 DIB 섹션, 메타파일, 인쇄, 공용 대화상자(파일 열기 등), 메뉴
  막대가 없습니다. 64비트 프로그램의 리소스는 대화상자 템플릿, 문자열 표, `FindResource`와
  `EnumResource*`로 읽고, 비트맵(`LoadImage`)은 아직 32비트 프로그램의 것만 읽습니다. `OleLoadPicturePath`(IPicture)도 없습니다.
- **C++ 표준 라이브러리 DLL(msvcp)**: msvcp100~140의 스레드·잠금·시계·예외를 던지는 함수와
  `char`의 iostream·로캘, msvcp60~90의 `std::string`·`std::wstring`이 있습니다(위의 "C++ 표준
  라이브러리 DLL"; 32비트 msvcp60~90의 iostream과 그 DLL이 내보내는 `basic_filebuf`·`basic_stringbuf`와
  그 스트림도 있음). 넓은 문자 iostream을 DLL에서 가져다 쓰는 프로그램은 그 함수를 부를 때
  멈춥니다. 자기 msvcp*.dll을 함께 가져온
  프로그램은 그것을 씁니다.
- **COM(ole32), 레지스트리**: 메모리 스트림, OLE 클립보드처럼 Firefox가 쓰는 것 말고는
  함수가 많지 않고, `CoCreateInstance`로 만들 수 있는 개체는 셸의 ShellLink(.lnk 바로
  가기를 쓰고 읽음, `IShellLinkW`·`IShellLinkA`·`IPersistFile`)와 게임의 소리·입력
  개체(DirectSound, XAudio2 2.5~2.7, MMDeviceEnumerator, DirectInput)뿐입니다.
  소켓은 IPv4 위주이고
  `WSAAsyncSelect`, 겹친 입출력(`WSARecv`의 overlapped)은 없습니다.
- **소리**: 녹음(`waveIn`, `DirectSoundCapture`, WASAPI 녹음), MIDI(`midiOut`),
  XAudio2의 효과와 ADPCM·xWMA, WASAPI 독점 모드가 없습니다. 한 번에 한
  프로세스만 카드를 쓰고(그 안의 소리는 모두 섞임), 둘째부터는 무음 시계로 갑니다.
- **게임 입력**: 진동과 힘 되먹임, Xbox One 패드, DirectInput 액션 맵, winmm의
  조이스틱이 없습니다.
- **다른 프로세스의 메모리**: `ReadProcessMemory`, `WriteProcessMemory`,
  `VirtualAllocEx`, `CreateRemoteThread`는 자기 프로세스에만 됩니다. 그래서
  Chromium·Firefox의 샌드박스 브로커처럼 자식의 메모리를 고치는 것은 아직 안 되고,
  그 샌드박스는 꺼야 합니다. 완료 포트와 스레드 핸들은 다른 프로세스로 넘어가지
  않습니다.
- **ARM64 프로그램**: 실행하지 않고 그렇다고 말합니다. 32비트 프로그램은 위의 "32비트 프로그램"을 보세요.
- **나중에 불러온 DLL의 TLS**: `LoadLibrary`로 불러온 DLL의 `__declspec(thread)`
  변수는 부른 스레드와 그 뒤에 생긴 스레드에만 있습니다(윈도우 Vista 이전처럼).
- **FreeLibrary**: 횟수만 세고 메모리에서 내리지는 않습니다.
- **FH4 표**: 진짜 Visual C++ 2019+ 바이너리로는 시험하지 못했습니다. 빌드한
  컴퓨터에 MSVC가 없어서, clang이 만든 FH3 표를 명세대로 FH4로 바꾸는 도구
  (`tools/fh4conv.c`)로 만든 프로그램으로 시험했습니다. 소멸자 정리와 catch는
  확인했지만, FH4의 여러 연속 주소(continuation) 같은 일부 경우는 그 도구가
  만들지 않아서 시험되지 않았습니다.

## 시험

```sh
make check-pe
```

빌드한 컴퓨터의 clang, lld-link, llvm-dlltool로 `pecheck.exe`, `cxxcheck.exe`,
`dlltest.exe`와 DLL들, `guicheck.exe`, `glcheck.exe`, `netcheck.exe`, `xproccheck.exe`를 윈도우용으로 만들고(윈도우 SDK 없이, 필요한 선언은
`user/w64/test/win.h`에 직접 적었습니다), ext4 디스크에 담아 Ditto를 부팅한 뒤
Ditto의 셸에서 실행합니다. winrun은 정적 링크된 ELF이므로 리눅스 호스트에서도
`build/user/w64/winrun 프로그램.exe`로 바로 돌려 볼 수 있습니다.

`guicheck.exe`도 호스트에서 돌려 볼 수 있습니다. 창 시스템이 없으니
`WINRUN_HEADLESS=1`을 주고, 글자를 그리려면 Ditto 글꼴을 알려 줍니다.

```sh
WINRUN_HEADLESS=1 WINRUN_FONT=build/ditto-16.font build/user/w64/winrun build/pe/guicheck.exe
```

윈도우판 "빛 동굴"은 `make check-3d`가 리눅스판과 함께 시험합니다.

`vkcheck.exe`(Vulkan, `user/w64/test/vkcheck.c`)는 `make check-vulkan`이,
`d3dcheck.exe`(DXVK의 Direct3D 11, `user/w64/test/d3dcheck.c`)와 `d3d9check.exe`(Direct3D 9,
`user/w64/test/d3d9check.c`), 그 둘의 32비트판은 `make check-dxvk`가
Vulkan 드라이버가 있는 루트 디스크에서 시험합니다. 호스트에서도 Vulkan 로더와
lavapipe가 있으면 `build/user/w64/winrun-linux build/pe/vkcheck.exe`로 돌려 볼 수
있습니다.

게임의 소리는 `make check-sound`가 시험합니다. `gamesnd.exe`와 `gamesnd32.exe`
(`user/w64/test/gamesnd.c`)가 `waveOut`, DirectSound(한 번, 반복하며 채우기), XAudio2 2.9(서브믹스 목소리,
좌우를 바꾸는 행렬, 콜백이 있는 버퍼 넷), XAudio2 2.7, WASAPI(이벤트 방식)로 음을 하나씩 내며 각 API가
말하는 것(위치, 상태, 콜백, 패딩, 시계)을 확인하고, 녹음에서 음마다 높이와 길이를 잽니다.
게임 입력은 `make check-gameio`(`tools/gameiotest.c`)가 시험합니다. QEMU의 usb-redir로 호스트가
흉내 내는 HID 게임패드와 Xbox 360 패드를 꽂고, `padcheck.exe`·`padcheck32.exe`가 XInput과
DirectInput 8로 읽는 동안 패드의 상태를 바꿉니다. 그다음 창 시스템 안에서 `kbcheck.exe`·`kbcheck32.exe`가
DirectInput의 키보드와 독점 마우스, 원시 입력, `ClipCursor`·`ShowCursor`·`SetCursorPos`를 쓰는 동안
QEMU 모니터로 키를 누르고 마우스를 움직입니다.

32비트 프로그램은 `make check-pe32`(`tools/pe32test.c`)가 시험합니다. 호스트에서는
`build/user/w64/winrun build/pe/pe32/t32api.exe`로 돌려 볼 수 있습니다.
