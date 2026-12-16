# ports/sdk: 윈도우 SDK 대신 쓰는 헤더

윈도우 프로그램의 소스를 Ditto의 `winrun`용으로 빌드할 때, 마이크로소프트의
윈도우 SDK나 MSVC 없이 `clang --target=x86_64-pc-windows-msvc`만으로 컴파일하게
해 주는 헤더와 시작 코드입니다. 처음 쓰는 곳은 [GLQuake 포트](../quake/README.md)입니다.

- `include/`: `windows.h`, `mmsystem.h`, `winsock.h`, `ddraw.h`, `dsound.h`,
  `dinput.h`, `commctrl.h`와 C 런타임 헤더(`stdio.h`, `io.h`, `direct.h` 등).
  winrun이 실제로 내놓는 함수와 그 함수가 쓰는 형, 상수만 적었습니다. 함수는
  가져오는 DLL(kernel32, user32, msvcrt 등)에서 오고, 어느 DLL인지는 링크할 때
  `ports/quake/mkimports.py`가 winrun의 함수 목록(`user/w64/exports.inc`)에서
  찾습니다.
- `lib/crt0.c`: GUI 프로그램의 시작점. 명령줄을 MSVC 시작 코드처럼 나눠
  `WinMain`을 부릅니다.

DirectDraw, DirectSound, DirectInput 헤더는 형과 상수만 있습니다. winrun에는 그
COM 객체가 없어서, 프로그램은 그것을 만들지 못하면 OpenGL이나 winmm 쪽으로
갑니다(GLQuake가 그렇습니다).

라이선스: MIT (저장소의 LICENSE).
