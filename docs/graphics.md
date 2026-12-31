# 3D 그래픽과 게임 "빛 동굴"

![빛 동굴: 수정, 그림자, 날아가는 빛](img/dcave.png)

Ditto에는 GPU 드라이버가 없습니다. 그래서 3D 그림은 CPU가 그립니다.
`user/3d/r3d.c`는 600줄 남짓의 소프트웨어 3D 엔진이고, 그 위에서 도는
1인칭 게임 **빛 동굴**(`dcave`)이 앱 런처에 들어 있습니다.

```
root@ditto:~# dwin               # 창 시스템을 켜고 시작 → 빛 동굴
root@ditto:~# dcave --bench 120 --seed 3     # 창 없이 속도만 재기
dcave 시험: 320x240, 120장, 한 장에 평균 36.18 ms (가장 오래 60.70 ms), 초당 27.6장
한 장에 삼각형 평균 10723개 중 3837개를 그림, 점 96307개
동굴 3: 열린 칸 589개, 수정 6개, 그림자 4마리, 출구까지 40칸
그림 해시: f05bcb58
```

(QEMU 안의 Ditto에서 나온 실제 출력입니다. 호스트에서 돌려도 그림 해시가 같습니다.)

![Ditto의 창 시스템 안에서 도는 빛 동굴](img/dcave-ditto.png)

(위: 호스트에서 `dcave --bench 30 --seed 6 --size 640x480 --shot f.ppm --pose`로
찍은 그림. 아래: QEMU 안의 Ditto에서 창 시스템으로 띄운 실제 화면.)

## 게임

등불을 들고 동굴을 걸으며 빛나는 수정을 모두 모으면 보라빛 문이 열리고,
그 문으로 들어가면 더 깊은 층으로 내려갑니다. 어둠 속의 그림자는 다가와
등불을 빨아들입니다. 빛을 쏘아 쫓아냅니다. 층이 깊어질수록 수정과 그림자가
늘고 그림자가 빨라집니다.

| 키 | 하는 일 |
|---|---|
| W A S D, 화살표 | 걷기 |
| ← → Q E, 마우스 왼쪽으로 끌기 | 돌기, 둘러보기 |
| Space, F, 마우스 오른쪽 | 빛 쏘기 |
| Shift | 달리기 |
| M | 지도 (가 본 곳만 보임) |
| P / F1 / Esc | 멈춤 / 도움말 / 끝내기 |

동굴은 씨앗(`--seed`)에서 만들어지므로 같은 씨앗이면 같은 동굴이 나옵니다.
40×40칸 격자에 벌레가 파 나간 굴과 둥근 방을 만들고, 바닥 높이를 노이즈로
정한 뒤 이웃끼리 0.5 이상 차이 나지 않게 고릅니다. 걸어서 갈 수 없는 칸은
바위로 메우고, 출발점에서 가장 먼 칸이 출구가 됩니다.

## 엔진 r3d

| | |
|---|---|
| 래스터화 | 1/16 픽셀 고정 소수점, 64비트 모서리 함수, top-left 규칙. 이웃 삼각형 사이에 틈도 겹침도 없음 |
| 자르기 | 가까운 면으로 Sutherland–Hodgman 자르기, 그 밖은 화면 4배 크기의 보호 띠 |
| 원근 보정 | 1/w, u/w, v/w와 색을 선형으로 보간하고 16픽셀마다 정확히 나눔 |
| 텍스처 | 밉맵(16픽셀마다 단계 계산), 반복 감기, 색 키(구멍) |
| 빛과 안개 | 꼭짓점마다 빛(흰빛보다 8배 밝게까지), 거리 안개 |
| 그리기 방식 | 뒷면 버리기, 더하기 섞기(빛남), 깊이 쓰기 끄기 |
| 깊이 | 1/w 깊이 버퍼 |

동굴 벽은 격자 모서리를 노이즈로 밀어 바위처럼 보이게 합니다. 이렇게 하면
벽과 바닥이 만나는 곳에 T자 이음매가 생겨 천장에 점선 같은 틈이 비칩니다.
그래서 벽을 기둥마다 "지퍼"처럼 삼각형으로 엮어, 한 모서리를 나누는 점을
양쪽 면이 모두 갖게 했습니다. 동굴 세 개의 모든 모서리가 정확히 두 삼각형에
쓰이는지 검사했고(짝 없는 모서리 0개), 화면에서도 틈 색을 칠해 확인했습니다.

빛은 두 가지입니다. 움직이지 않는 빛(파란 바탕빛, 수정, 보라빛 문)은 수정을
주울 때마다 꼭짓점에 다시 구워 두고, 등불과 날아가는 빛은 장마다 더합니다.
보이지 않는 덩어리(8×8칸)는 거리와 시야 절두체로 버립니다.

## 결정적이라서 녹화·재생과 맞물림

r3d는 부동 소수점을 쓰지만 결과를 정해진 순서로만 계산하므로, 같은 입력이면
**호스트 리눅스와 Ditto에서 같은 그림이 비트 단위로 똑같이** 나옵니다.
`make check-3d`는 그림 해시를 두 곳에서 비교합니다. 그리고 Ditto의 녹화기로
게임 한 판을 녹화해 재생하면 같은 장면, 같은 해시가 다시 나옵니다. 게임
버그를 한 번 녹화해 두면 몇 번이고 그 장면으로 되돌아갈 수 있습니다.

이 시험 덕분에 녹화기의 버그 하나도 찾았습니다. 녹화 버퍼 절반(128KiB)보다
크고 버퍼 전체보다 작은 사건이 앞의 작은 사건들보다 먼저 파일에 써져서
녹화 파일이 깨졌습니다. 고친 뒤 `make test T=rr`에 그 경우를 넣었습니다.

## 속도

같은 장면(씨앗 3, 출구까지 오가며 걷기)을 잰 값입니다.

| 어디서 | 크기 | 한 장 | 초당 |
|---|---|---|---|
| 호스트 리눅스 (한 코어) | 320×240 | 2.5 ms | 약 400장 |
| Ditto, QEMU TCG (KVM 없음) | 320×240 | 36 ms | 약 28장 |
| Ditto, QEMU TCG (KVM 없음) | 640×480 | 85 ms | 약 12장 |

QEMU TCG는 CPU를 소프트웨어로 흉내 내므로 호스트보다 열 배 넘게 느립니다.
진짜 PC나 KVM에서는 호스트 줄에 가까울 것으로 봅니다(아직 재지 못함).
창에서는 기본으로 창 크기의 절반으로 그려 두 배로 늘립니다(`--scale`).

### 창 시스템이 한 장마다 드는 값

`tools/dwinbench.c`는 dwin을 `DWIN_STATS`로 띄우고, 640×480 창 전체를
초당 60번 다시 그리는 `dwbench`를 돌려 한 장을 화면에 올리는 데 드는 값을
잽니다. `--verify`를 붙이면 dwin이 빠른 길로 만든 그림을 느린 길로 다시
만들어 픽셀 하나라도 다르면 실패합니다.

    make build/host/dwinbench
    DITTO_CPUS=4 build/host/dwinbench build/ditto.bin build/ditto-initramfs.cpio [--verify]

창 하나가 그 부분을 다 덮으면 배경·그림자·아래 창을 건너뛰고 창 그림만
복사합니다(아래 둥근 모서리 두 칸만 느린 길). QEMU TCG, 4 CPU에서
한 장 합성이 약 3.0 ms에서 0.9 ms로 줄었고, 화면 복사는 약 0.7 ms입니다.

`--keys`를 붙이면 터미널을 띄워 글자 40개를 치고, 키가 터미널로 간 때부터
터미널의 답이 화면에 오를 때까지를 잽니다. QEMU TCG, 4 CPU에서 평균 약
1.5 ms, 가장 늦은 것 약 4.5 ms였습니다.

창 하나의 그림만 보이는 부분은 dwin의 뒤 그림을 거치지 않고 창 그림에서 화면으로
바로 복사합니다. 그래서 통계의 "합성" 시간에 화면 복사가 들어가고 "복사"는 거의
0입니다.

### Wayland 프로그램과 Firefox의 속도

    make bench-firefox FIREFOX=firefox-*.tar.xz      (FFBENCH_DISK=이미 만든 디스크)

`tools/ffbench.c`가 Firefox가 든 우분투 디스크로 Ditto를 켜고, dwin과 dwl을
통계를 켠 채(`DWIN_STATS`, `DWL_STATS`, `user/win/stats.h`) 띄운 뒤 잽니다:
가만히 있을 때의 CPU, 마우스가 움직일 때 움직임에서 화면까지, 휠 한 칸에서
프로그램의 새 그림이 화면에 오르기까지, 프레임 콜백마다 그리는 프로그램의 초당
장수와 한 장에 dwl·dwin이 드는 시간, 그리고 그동안 화면 덤프에 마우스 포인터가
온전히 보이는지. 프로그램은 Firefox처럼 창을 짜는 `wlbench`(toplevel 위에 페이지
서브서피스, 불투명 영역)와 Firefox 자신(첫 실행 화면, 아무것도 누르지 않음)입니다.
`--verify`를 붙이면 dwl이 고친 부분만 다시 만든 창을 매번 창 전체를 처음부터
만든 그림과 맞춰 보고 다른 픽셀을 셉니다.

QEMU TCG(KVM 없음), 4 CPU, std VGA, 984×652 창, 가운데 값:

| | 전 | 후 |
|---|---|---|
| Firefox가 가만히 있을 때 CPU (4개 중) | 33% (Firefox 한 개 97%, dwl 30%) | 0% |
| 한 장(64만 픽셀) dwl 커밋 | 7.4 ms | 2.5 ms |
| 한 장 dwin 화면 갱신 | 2.2 ms | 1.5 ms |
| 휠 한 칸에서 화면까지 | 17.8 ms | 7.7 ms |
| Firefox 위에서 마우스 움직임에서 화면까지 | 1.1 ms | 0.46 ms |
| 계속 그릴 때 화면 덤프 100장 중 포인터가 온전한 것 | 98 | 100 |

고친 것:

- **장식 모드 핑퐁.** GTK는 `org_kde_kwin_server_decoration`의 mode 이벤트를 받을
  때마다 request_mode를 다시 보내고, dwl은 요청마다 mode로 답해서, Firefox가
  가만히 있어도 둘이 초당 2천 번쯤 주고받았습니다(Firefox의 WaylandProxy 스레드와
  주 스레드, dwl이 CPU 하나 반쯤). 모드는 만들 때 한 번 알린 대로 늘 서버 쪽이라
  이제 답하지 않습니다.
- **고친 부분만, 덮인 것은 건너뛰고.** dwl은 서브서피스가 커밋할 때마다 창 전체를
  다시 만들고(toplevel 복사, 그 위에 페이지를 픽셀마다 섞기) 있었습니다. 이제 그
  서피스가 고쳤다고 한 부분만, 줄마다 그 줄을 불투명 영역으로 덮는 맨 위 서피스부터
  만들고, 그 위의 것만 섞습니다(SSE2로 네 픽셀씩). Firefox의 페이지는 창을 다 덮는
  불투명 서브서피스라 한 장이 복사 한 번입니다.
- **포인터가 깜박이지 않게.** dwin은 고친 부분을 화면에 복사한 뒤 포인터를 그
  위에 그렸습니다. 그 사이 화면에는 포인터가 없어서, 아래 창이 계속 다시 그려지면
  (Firefox, 게임) QEMU가 그 순간을 화면에 내보내 포인터가 깜박였습니다. 이제
  포인터를 뒤 그림에 먼저 그리고 복사하므로 화면에 포인터 없는 순간이 없습니다.
  virtio-gpu도 같은 메모리를 보내므로 같습니다. std VGA에는 하드웨어 커서가 없고,
  virtio-gpu의 커서 큐(UPDATE_CURSOR, MOVE_CURSOR)는 아직 쓰지 않습니다.

KVM에서는 복사와 섞기가 열 배 넘게 빨라져 dwl·dwin의 몫은 한 장에 1 ms 아래일
것으로 봅니다(KVM에서는 아직 재지 못함). 장식 핑퐁은 KVM에서도 그대로였을
것이라(더 빨리 돌 뿐) 가만히 있는 Firefox가 CPU를 먹던 것은 KVM에서도
없어집니다. 남은 느림은 대부분 Firefox가 CPU로 그리는 몫(소프트웨어 WebRender)입니다.

## Vulkan과 Direct3D

요즘 게임은 Vulkan이나 Direct3D 11/12로 그립니다. Ditto는 그 길을 **소프트웨어로
끝까지** 먼저 깔았습니다. 지금은 CPU가 그리는 Mesa의 lavapipe가 맨 아래에 있고,
GPU 드라이버가 생기면 그 맨 아래 한 층만 바뀝니다. 위의 층(로더, winrun의
vulkan-1.dll, DXVK, 게임)은 그대로입니다.

```
 리눅스 프로그램                 윈도우 프로그램 (.exe)
 (vkcube, 나중에 Proton의 게임)  Direct3D 11 게임 ─ d3d11.dll·dxgi.dll (DXVK, 프로그램 폴더)
         │                       Vulkan 게임 ──────┐        │
         │                                         vulkan-1.dll (winrun, user/w64/vulkan.c)
         │                                         │  ms_abi→System V, 창 표면, 스왑체인
 ────────┴─────────── libvulkan.so.1 (Khronos 로더, 우분투 libvulkan1) ──────────────
            ICD(드라이버): 지금  lavapipe  libvulkan_lvp.so (CPU, LLVM으로 셰이더 컴파일)
                           나중  NVIDIA    libGLX_nvidia.so (사용자가 받음) + 커널 모듈
                                 RADV      libvulkan_radeon.so (Mesa) + amdgpu
                                 NVK       libvulkan_nouveau.so (Mesa) + nouveau
                                 Venus     libvulkan_virtio.so (Mesa) + virtio-gpu (QEMU 시험용)
```

```
root@ditto:~# vulkaninfo --summary          # GPU0: llvmpipe, PHYSICAL_DEVICE_TYPE_CPU
root@ditto:~# vkcube-wayland                # dwl에 Wayland 창으로 (VK_KHR_wayland_surface)
root@ditto:~# vkcube                        # Xwayland로 (VK_KHR_xcb_surface)
root@ditto:~# cd 게임 폴더 && ./game.exe     # d3d11.dll·dxgi.dll(DXVK)을 옆에 두면 Direct3D 11
```

패키지는 우분투 것을 그대로 씁니다: `pkg install mesa-vulkan-drivers vulkan-tools`
(lavapipe, RADV, NVK, Venus 드라이버가 한 꾸러미에 같이 들어 있습니다).

### 리눅스 프로그램: Wayland와 XCB

Mesa의 창 연결(WSI)은 lavapipe가 그린 그림을 공유 메모리(`wl_shm`)에 담아 dwl에
넘기고, X 프로그램에는 Xwayland가 같은 일을 합니다. 그래서 커널이나 dwl에 새로
넣을 것이 없었습니다. lavapipe는 메모리와 스레드만 쓰고 `/dev/dri`도 열지 않습니다.

### 윈도우 프로그램: winrun의 vulkan-1.dll

Wine의 winevulkan과 같은 방식입니다. 윈도우 프로그램의 Vulkan 호출을 리눅스 쪽
로더에 그대로 넘깁니다.

- **호출 규약:** x86-64에서는 윈도우와 리눅스의 Vulkan 구조체 배치가 같아서
  구조체는 고치지 않고, 함수 호출 규약(ms_abi와 System V)만 바꿉니다.
  `tools/vkgen.c`가 Khronos 헤더(`user/w64/inc/vulkan`)의 모든 명령에 대해 WINAPI
  함수를 만들고(`vkthunk.c`, 명령 624개 가운데 589개), C 컴파일러가 규약을 바꿉니다. 함수는
  그 객체의 `vkGetInstanceProcAddr`/`vkGetDeviceProcAddr`로 찾아 인스턴스·장치마다
  표에 둡니다.
- **바꿔 끼우는 것:** 할당자(`VkAllocationCallbacks`, 윈도우 함수라 NULL로),
  디버그 콜백(System V 함수가 프로그램의 WINAPI 함수를 부름), 확장 목록(리눅스 창
  확장과 파일 디스크립터 확장은 숨기고 `VK_KHR_win32_surface`를 보임).
- **창과 스왑체인:** winrun의 창은 dwin 창이라 Wayland 표면이 없습니다. 그래서
  `VK_KHR_win32_surface`와 `VK_KHR_swapchain`은 vulkan-1.dll이 직접 합니다.
  스왑체인 그림은 드라이버의 보통 이미지이고, `vkQueuePresentKHR`이 그것을 GPU에서
  CPU가 읽는 버퍼로 복사한 뒤 창의 그림에 옮깁니다. 드라이버는 창 시스템을 전혀
  몰라도 되므로, GPU 드라이버가 와도 같은 길이 됩니다(그때 복사는 GPU가 시스템
  메모리로 쓰는 것, 두 GPU 사이 PRIME과 같은 꼴).
- **winrun-linux:** 보통 winrun은 musl로 정적 링크한 프로그램이라 glibc로 된 리눅스
  라이브러리(로더, 드라이버)를 불러올 수 없습니다. 그래서 같은 소스를 glibc로도
  빌드해 `/lib/ditto/winrun-linux`에 둡니다. 프로그램(또는 그것이 부르는 DLL)이
  vulkan-1, d3d11, dxgi, d3d9, d3d12 같은 DLL을 가져다 쓰거나 프로그램 폴더에 그런
  DLL(DXVK의 것)이 있으면, 또는 파일 안에 `vulkan-1`이라는 이름이 있으면(스스로
  `LoadLibrary`하는 프로그램), winrun은 프로그램 코드가 한 줄도 돌기 전에 같은 인자로
  winrun-linux를 실행합니다. 리눅스의 동적
  로더가 없는 곳(디스크 루트 없이 켠 Ditto)에서는 그대로 winrun이 돌고 Vulkan은
  `VK_ERROR_INITIALIZATION_FAILED`입니다. `WINRUN_LINUX=0`이면 바꾸지 않습니다.
  `WINRUN_VULKAN_DEBUG=1`은 숨긴 확장, 만든 스왑체인 같은 것을 알려 줍니다.
  winrun-linux는 빌드하는 기계의 glibc로 링크되지만 돌기는 루트 디스크의 glibc(mkrootfs가
  가져온 우분투의 것)에서 돕니다. 빌드 기계의 glibc가 더 새로우면(아치 리눅스) 함수마다
  새 버전(`fmod@GLIBC_2.38`, `GLIBC_2.44`...)이 붙어 루트에서 "version not found"로
  안 뜨므로, 함수를 루트가 가진 가장 새 버전(`DITTO_ROOT_GLIBC`, 2.35 이하)에 묶습니다:
  `tools/glibcver`가 빌드 기계의 libc·libm에서 고정할 것을 만들어 모든 파일에 넣고
  (`user/w64/linux-glibc.h`, C23의 `__isoc23_strtol` 같은 새 이름도 피함), 링크한
  뒤와 `make check-root`·`check-win`에서 이미지의 모든 ELF 파일이 그보다 새 버전을
  찾지 않는지 봅니다.

### 32비트 윈도우 프로그램: 32비트 vulkan-1.dll

32비트 프로그램(`user/w64/pe32.c`가 돌리는 PE32)도 같은 vulkan-1.dll을 씁니다.
32비트에서는 포인터, `size_t`, 디스패치 핸들(`VkInstance`, `VkDevice`,
`VkCommandBuffer` 등)이 4바이트라서, 그런 것을 가진 구조체는 64비트와 자리가
다릅니다. 포인터가 없는 구조체는 같고(MSVC는 i386에서도 8바이트 멤버를 8에
맞춥니다), 디스패치가 아닌 핸들은 32비트 윈도우에서도 `uint64_t`라 같습니다.

- **변환:** `tools/vkgen32.c`가 Khronos 헤더(비디오 헤더까지)에서 구조체 840개의
  32비트 꼴(`struct VkX_32`)과 양쪽으로 옮기는 함수, 명령 617개(625개 중)의 32비트
  함수를 만듭니다(빌드할 때 `build/user/w64/vkthunk32.c`). 각 함수는 32비트 스택의
  stdcall 인자를 읽어 다른 것만 64비트 꼴로 옮기고(한 호출의 작업 공간에), 64비트
  vulkan-1.dll의 함수를 부른 뒤 드라이버가 쓴 것을 되옮깁니다. 그래서 로더, 창과
  스왑체인 같은 64비트 쪽 일은 그대로 32비트 프로그램의 것이 됩니다. vk.xml이 없어서
  헤더의 관례로 찾는 것이 둘입니다: 포인터가 배열인지와 그 길이(복수형 이름
  `pStages`, `ppEnabledLayerNames`는 바로 앞의 가장 가까운 `...Count`가 길이),
  pNext 사슬의 구조체 종류(구조체 이름과 `VK_STRUCTURE_TYPE_` 이름을 글자와
  숫자로만 비교). 콜백을 가진 구조체는 사슬에서 뺍니다.
- **디스패치 핸들:** 32비트 프로그램의 `VkDevice`는 4GiB 아래의 16바이트 객체이고
  그 안에 64비트 핸들이 있습니다. 같은 핸들은 늘 같은 객체가 됩니다
  (`vkEnumeratePhysicalDevices`가 매번 같은 장치를 돌려주듯이).
- **매핑하는 메모리:** 프로그램이 `vkMapMemory`로 받는 주소는 4GiB 아래여야 하는데
  64비트 드라이버는 거기에 두지 않습니다. 그래서 CPU가 보는 메모리는
  vulkan32.c가 4GiB 아래에 잡아 `VK_EXT_external_memory_host`로 드라이버에 줍니다
  (장치를 만들 때 그 확장을 켭니다). NVIDIA 드라이버가 오면
  `VK_EXT_map_memory_placed`로 드라이버 메모리를 그 자리에 매핑하는 것이 더
  낫습니다(Wine의 WoW64와 같은 길).
- **안 되는 것:** 디버그 콜백(받아 두되 부르지 않음), 구조체를 품은 유니언을 쓰는
  확장(`VK_KHR_acceleration_structure`와 레이 트레이싱 확장들, 디스크립터 버퍼,
  NVX/CUDA 몇 개)은 32비트에 보이지 않습니다.
- **시험:** `vkcheck.c`를 i686으로 빌드한 `vkcheck32.exe`가 64비트판과 같은 검사
  28개(그려서 읽기, 창, 스왑체인 240장)를 합니다(`make check-vulkan`).

32비트 프로그램이 폴더의 자기 DLL을 가져다 쓰면(예: 32비트 DXVK의 `d3d11.dll`),
pe32.c는 그 DLL을 처음 부를 때 불러와 DllMain을 돌리고 그 함수로 넘어갑니다.
32비트 DXVK가 가져다 쓰는 C 런타임 함수 50개쯤은 32비트 호출 층의 C 런타임
(`user/w64/crt32.c`, [windows.md](windows.md)의 "C 런타임")이 맡습니다: 실수를 x87의
st(0)로 돌려주는 함수(`pow`, `fmaxf`, `fminf`, `cos`), 4GiB 위의 글자나 구조체를
돌려주는 함수(`setlocale`, `strerror`, `localeconv`), `FILE *`을 받는 함수(`setvbuf`,
`_fdopen`, `_fileno`), 32비트 `_setjmp3`/`longjmp`. 그 밖에 setupapi 몇 개,
`DeviceIoControl`, `GetThreadContext`(부른 스레드의 것), `IsWindowUnicode`,
`EnumDisplayDevicesA`를 채웠습니다.

### Direct3D 11과 9: DXVK

DXVK(zlib 허가)의 공식 릴리스에 든 `d3d11.dll`과 `dxgi.dll`(Direct3D 11), `d3d9.dll`
(Direct3D 9)을 프로그램 옆에 두면, winrun은 다른 DLL처럼 그것을 불러오고 DXVK는
winrun의 vulkan-1.dll 위에서 Direct3D를 Vulkan으로 바꿔 그립니다. DXVK 2.7.1을 고치지
않고 씁니다. 64비트 프로그램에는 x64 DLL을, 32비트 프로그램에는 x32 DLL을 둡니다. 32비트
DXVK는 pe32.c의 호출 층과 32비트 vulkan-1.dll 위에서 돕니다. DXVK가 부르는데 Ditto에
없던 64비트 함수 다섯(`AllocateLocallyUniqueId`, `SetProcessAffinityMask`,
`DeviceIoControl`, api-ms-win-crt의 `__intrinsic_setjmpex`, `RtlDllShutdownInProgress`)을
채웠습니다. DXVK는 Ditto 이미지에 넣지 않습니다(시험이 받아 씁니다).

Direct3D 9는 장치를 만들 때(`D3DCREATE_FPU_PRESERVE`가 없으면) x87을 24비트 정밀도로
바꿉니다. 윈도우와 같고, winrun은 프로그램의 제어 워드를 맡아 두고 자기 코드는 제 정밀도로
돌리므로 C 런타임의 printf나 수학 함수는 틀리지 않습니다(`d3d9check32.exe`가 확인).

### QEMU `-cpu max`(TCG)에서 AVX2 gather

`DITTO_CPU=max make check-dxvk`에서 Direct3D 9만 틀렸습니다: 64비트 `d3d9check.exe`의
삼각형이 세 꼭짓점 모두 첫 꼭짓점의 빨강이었고, 32비트판은 winrun 안(lavapipe가 JIT로
만든 코드)에서 세그멘테이션 오류로 죽었습니다. 원인은 Ditto가 아니라 **QEMU 9.1 이전의
TCG**(이 호스트는 8.2)입니다. AVX2의 gather 명령(`vpgatherdd`)이 SIB의 인덱스 칸 4를
"인덱스 없음"으로 읽어 `xmm4`/`ymm4`를 인덱스로 쓴 gather는 엉뚱한 레지스터 값을
인덱스로 씁니다([QEMU 이슈 2474](https://gitlab.com/qemu-project/qemu/-/issues/2474)).
기본 CPU(qemu64)에는 AVX2가 없어 lavapipe가 gather를 쓰지 않고, D3D11 시험의 정점
색은 실수 네 개(16바이트)라 gather 없이 한 번에 읽혀 걸리지 않았습니다(Direct3D 9의 색은
4바이트 `D3DCOLOR`라 gather로 읽힙니다). 실제 CPU(노트북의 Zen 4)나 KVM에서는 생기지
않습니다. 죽은 곳의 레지스터(`ymm4` = 0, 20, 40: 20바이트 정점의 올바른 위치, 결과는 세
칸 모두 첫 정점의 색)와 명령(`c4 62 4d 90 04 20`)으로 확인했습니다.

winrun-linux는 Vulkan 로더를 읽기 전에 한 번, `ymm4`를 인덱스로 쓰는 gather를 자식
프로세스에서 돌려 봅니다(틀린 인덱스는 메모리 오류를 낼 수 있어서). 값이 틀리면
`GALLIUM_OVERRIDE_CPU_CAPS=sse4.1`(사용자가 정해 두지 않았을 때)로 lavapipe를 SSE4.1까지만
쓰게 하고 한 줄 알립니다. 실제 CPU에서는 아무것도 바뀌지 않습니다. 리눅스 쪽 Vulkan
프로그램(vkcube 등)은 이 검사를 거치지 않으니, 그런 에뮬레이터에서는 같은 변수를 직접
주면 됩니다.

같은 조사에서 커널의 신호 틀도 리눅스처럼 고쳤습니다: XSAVE로 저장한 틀은 x87과 SSE를
늘 "쓰는 중"으로 표시합니다. 처리기가 틀의 레거시 영역(x87 제어 워드, XMM)을 바꾸면
(winrun의 예외 처리가 CONTEXT를 되돌려 쓸 때) sigreturn의 XRSTOR가 그 바뀐 값을 읽도록,
초기 상태 최적화가 있는 CPU(Zen 4 포함)에서 그 부분이 "초기 상태"로 표시돼 있었더라도
버리지 않게 하려는 것입니다. 시험은 `user/tests/avx.c`입니다(YMM 위쪽 절반이 작업 전환과
신호를 지나도 남는지, 처리기가 틀에서 YMM을 보는지, 처리기가 바꾼 값이 남는지;
`make test CPU=max T=avx`). QEMU의 XSAVE는 늘 "쓰는 중"으로 저장하므로 마지막 경우가
고치기 전에 틀리는 것은 실제 CPU에서만 보입니다.

### 속도 (TCG, CPU 1개)

QEMU TCG(하드웨어 가속 없음)에서 CPU 하나로 잰 값입니다(`make check-vulkan`,
`make check-dxvk`; 다른 일로 바쁜 호스트라 돌릴 때마다 조금씩 다릅니다). vkcube는
Mesa의 overlay 층(`VK_LAYER_MESA_overlay`, 그리지 않고 2초마다 초당 장 수를 파일에
씀)으로 300장을 재어 처음 두 번을 뺀 가운데값입니다. 시작 시간이 돌릴 때마다 몇
초씩 달라서, 전에 쓰던 "240장 걸린 시간 빼기 40장 걸린 시간"은 믿을 수 없었습니다.

| 무엇 | 크기 | 초당 |
|---|---|---|
| vkcube-wayland (dwl) | 500×500 | 18.3~22.6장 |
| vkcube (XCB, Xwayland) | 500×500 | 10.0~18.5장 |
| vkcheck.exe (vulkan-1.dll, 삼각형) | 320×240 | 66~141장 |
| vkcheck32.exe (32비트 vulkan-1.dll) | 320×240 | 80~109장 |
| d3dcheck.exe (DXVK, 삼각형과 텍스처 사각형) | 320×240 | 10.2~17.9장 |
| d3d9check.exe (DXVK의 Direct3D 9, 같은 그림) | 320×240 | 14.7장 |
| d3dcheck32.exe (32비트 DXVK, Direct3D 11) | 320×240 | 12.0장 |
| d3d9check32.exe (32비트 DXVK, Direct3D 9) | 320×240 | 22.1장 |

처음 한 번은 LLVM이 셰이더를 컴파일하느라(그리고 QEMU가 그 LLVM을 번역하느라)
vkcube 첫 장까지 30초 남짓, 그 뒤 몇십 초는 한 장에 몇 초씩 걸립니다. Mesa가
컴파일한 셰이더를 `~/.cache/mesa_shader_cache`에 두므로 두 번째부터는 곧 뜹니다.
같은 호스트에서 lavapipe는 vkcheck를 초당 수천 장 그리므로, 이 숫자는 대부분
TCG의 몫입니다.

### 실제 게임에 아직 필요한 것

- **GPU 드라이버:** 아래 계획. lavapipe는 Vulkan 1.4를 다 하지만 레이 트레이싱이
  없고, CPU라 게임에는 느립니다.
- **32비트 Direct3D:** 32비트 DXVK의 Direct3D 9와 11이 그립니다(위). 오래된 게임은 대부분
  32비트 Direct3D 9인데, 실제 게임에는 msvcp의 나머지(iostream, 로캘; 스레드·잠금·예외는 있음), DirectSound,
  DirectInput, XInput, D3DX 같은 것이 더 필요합니다. Portal with RTX는 RTX Remix
  브리지가 32비트 게임과 64비트 렌더러를 나눠 돌리므로 64비트 길이 먼저 쓰이고, 32비트
  쪽은 브리지가 프로세스 사이로 넘깁니다.
- **이름을 만들어 부르는 DLL:** 가져오기 표에도 폴더에도 없이
  `LoadLibrary("vulkan-1.dll")`로 부르는 프로그램(volk을 쓰는 Vulkan 게임)은 winrun이
  파일 안에서 `vulkan-1` 이름(ASCII나 UTF-16)을 찾아 winrun-linux로 넘깁니다
  (`vkload.exe`가 시험). 이름을 조각내 만들거나 압축한 프로그램은 놓치고, 반대로
  이름만 들어 있는 프로그램(CEF처럼)도 winrun-linux에서 돕니다(그래도 같은 winrun).
- **Direct3D 12 (Cyberpunk 2077):** vkd3d-proton의 `d3d12.dll`·`d3d12core.dll`을
  DXVK의 `dxgi.dll`과 함께 프로그램 옆에 두는 길입니다(64비트만). winrun 쪽은
  DXVK와 같이 DLL을 불러오면 되고(NEEDS_LINUX에 d3d12가 이미 있음), 필요한 것은
  드라이버 쪽입니다: Vulkan 1.3에 `VK_KHR_buffer_device_address`, 타임라인
  세마포어, `VK_EXT_descriptor_indexing`(가능하면 `VK_EXT_descriptor_buffer`),
  `VK_EXT_mutable_descriptor_type`, `VK_KHR_dynamic_rendering`, 그리고 DXR(레이
  트레이싱)을 쓰는 게임은 `VK_KHR_ray_tracing_pipeline`과 `VK_KHR_ray_query`.
  lavapipe도 대부분 갖추었지만 CPU로는 게임이 돌 속도가 아니어서, 실제 시험은 GPU
  드라이버(NVIDIA) 뒤입니다. 셰이더(DXIL)는 vkd3d-proton 안의 dxil-spirv가
  바꾸므로 Ditto가 할 일은 없습니다. 그 밖에 게임이 부르는 Win32(D3D12 게임은
  창과 입력, XAudio2, 스레드 풀을 많이 씀)와 Cyberpunk의 런처·DRM이 남습니다.
- **Direct3D 9**(DXVK의 d3d9.dll, 32비트 게임이 많음): 32비트 DXVK가 돌면
  됩니다(위의 32비트 C 런타임 함수들).
- **DXGI 화면:** 전체 화면 전환, 모니터 모드 목록, 수직 동기(지금 스왑체인은 기다림
  없이 바로 보임), HDR.
- **NVIDIA 기능:** DLSS·Reflex는 dxvk-nvapi(`nvapi64.dll`)와 드라이버의
  `nvngx.dll`이 필요합니다.
- 그 밖에 XInput 게임패드, XAudio2, 스팀 클라이언트(CEF, 32비트), 안티치트.

### GPU 드라이버 계획: 같은 로더 아래에

목표 PC(RTX 4060 노트북용 + Ryzen 7 Zen 4의 Radeon 780M)에서 같은 로더 아래에
드라이버를 끼웁니다. 로더는 `/usr/share/vulkan/icd.d/*.json`에 적힌 드라이버를 모두
찾고 프로그램이 고르므로, 위의 층(vkcube, vulkan-1.dll, DXVK)은 그대로입니다.
[roadmap.md](roadmap.md)의 단계와 같은 길입니다.

1. **리눅스 커널 함수 흉내 층**(모든 GPU 드라이버의 바탕): 리눅스 드라이버가
   부르는 PCI(BAR 매핑, MSI-X), DMA 주소와 IOMMU, 인터럽트, 대기열과 타이머,
   `request_firmware`, 메모리 할당과 페이지 고정을 Ditto 커널에 흉내 내고 드라이버
   소스를 그대로 올립니다(FreeBSD의 linuxkpi와 같은 방식).
2. **NVIDIA(길 A, RTX 4060):** NVIDIA open-gpu-kernel-modules(nvidia, nvidia-modeset,
   nvidia-uvm, nvidia-drm)를 그 층 위에 올리고 GSP 펌웨어
   (`/lib/firmware/nvidia/버전/gsp_*.bin`)를 읽게 합니다. 장치 파일은
   `/dev/nvidiactl`, `/dev/nvidia0`, `/dev/nvidia-uvm`, `/dev/dri/card*`입니다.
   사용자 쪽(Vulkan ICD `nvidia_icd.json`, `libGLX_nvidia.so`, `libnvidia-*.so`)은
   다시 나눠 줄 수 없어서 Ditto 이미지에 넣지 않습니다. 사용자가 NVIDIA에서 커널
   모듈과 **같은 버전**을 받아 설치합니다. ICD가 생기면 로더가 찾아 lavapipe 옆에
   NVIDIA GPU가 나타나고, 레이 트레이싱 확장(VK_KHR_ray_tracing_pipeline 등)과
   DLSS가 그 드라이버에서 옵니다. 첫 조사(글루가 쓰는 리눅스 함수 1205개를 묶음별로
   센 표, Ditto에 있는 것, 코어 `nv-kernel.o`를 Ditto 컴파일러로 빌드한 결과, 할 일의
   순서)는 [nvidia.md](nvidia.md)에 있습니다.
3. **AMD(Radeon 780M, RDNA 3):** 리눅스 amdgpu를 같은 층에 올리면
   `/dev/dri/renderD*`에 Mesa RADV(`libvulkan_radeon.so`, 이미 같은 꾸러미에 있음)가
   붙습니다. amdgpu의 화면 엔진(DC, DCN 3.1.4)은 노트북 화면에 내보내는 일도 하므로,
   RTX가 그린 그림을 GPU 간 DMA로 넘겨 받는 PRIME 길도 여기서 생깁니다.
4. **NVK(길 B, 완전 공개):** nouveau 커널 DRM(GSP)과 Mesa NVK(`libvulkan_nouveau.so`,
   역시 같은 꾸러미). NVK의 레이 트레이싱이 완성되면 NVIDIA 비공개 드라이버 없이도
   됩니다.
5. **Venus(자동 시험용):** 개발 환경에는 GPU가 없어서, QEMU virtio-gpu의 Venus
   (호스트 GPU를 쓰는 Vulkan)를 Ditto의 virtio-gpu DRM 위에 올려 GPU 드라이버가
   쓰는 커널 기능을 시험합니다(Mesa `libvulkan_virtio.so`).

GPU 드라이버가 lavapipe에는 필요 없던 커널 기능을 씁니다. 차례로 넣을 것들:
DRM 렌더 노드와 GEM, dma-buf 파일 디스크립터와 그 mmap(쓰기 결합 메모리),
`drm_syncobj`(Vulkan의 타임라인 세마포어)와 sync_file, `poll`/eventfd로 펜스 기다리기,
유닉스 소켓으로 파일 디스크립터 넘기기(이미 됨), NVIDIA UVM이 쓰는 큰 주소 공간
예약. 창 쪽에서는 dwl에 `zwp_linux_dmabuf_v1`과 명시적 동기화
(`wp_linux_drm_syncobj_v1`)를 넣어 GPU가 그린 버퍼를 CPU 복사 없이 받고, Xwayland의
DRI3도 그 위에서 됩니다. winrun의 스왑체인도 그때 dma-buf로 dwin에 넘기도록
바꿉니다. 지금의 CPU 복사 길은 그대로 남아 lavapipe와 시험에 쓰입니다.

## 한계

- r3d는 한 코어로만 그립니다. (윈도우 프로그램의 OpenGL은 여러 코어로 나눠
  그립니다, [windows.md](windows.md).)
- 그림자 맵, 법선 맵, 픽셀 단위 빛은 없습니다. 빛은 꼭짓점마다 계산합니다.
- 그래픽 카드를 아직 쓰지 않습니다. 윈도우 프로그램의 OpenGL 1.1~1.5는 CPU로 그려
  주고(아래 OpenGL판), Vulkan과 Direct3D 11은 CPU 드라이버 lavapipe로 그립니다(위).
  셰이더를 쓰는 OpenGL(2.0 이상)은 없습니다.

## 윈도우판

같은 게임을 윈도우 프로그램으로도 빌드합니다(`build/pe/dcave.exe`,
`user/3d/dcave_win.c`). 게임 부분(`game.c`, `cave.c`, `art.c`, `r3d.c`)은
그대로이고 창, 입력, 시계, 화면에 옮기기만 Win32(user32·gdi32)로 했습니다.
Ditto 안에서는 앱 런처의 "동굴 .exe"으로 켜고, winrun이 자기 창을
dwin에 띄웁니다. 같은 씨앗이면 마지막 그림의 해시가 리눅스판과 같습니다.

```
$ WINRUN_HEADLESS=1 build/user/w64/winrun build/pe/dcave.exe --bench 120 --seed 3
...
그림 해시: f05bcb58
```

자세한 것은 [windows.md](windows.md)의 "창이 있는 프로그램"을 보세요.

## OpenGL판

세 번째 판 `dcave_gl.exe`(`user/3d/dcave_gl.c`)는 게임 부분은 그대로 두고
그리기만 OpenGL 1.1로 합니다. 게임은 그릴 것을 그리기 백엔드(`game_gfx`: 한 장의
시작과 그리기 호출 하나)에 넘기고, r3d 백엔드와 OpenGL 백엔드가 그것을 받습니다.
OpenGL 쪽은 텍스처 객체와 밉맵, `gluPerspective`, 선형 안개, 정점 배열과
`glDrawElements`를 쓰고, 1보다 밝은 빛은 더하기 블렌딩으로 여러 번 그립니다.
OpenGL 자체는 Ditto가 CPU로 그립니다(`user/w64/gl.c`,
[windows.md](windows.md)의 "OpenGL 1.1").

두 렌더러라서 그림이 비트 단위로 같지는 않고, 같은 자리의 320×240 그림에서
화소 차이가 평균 1.5(255 중)입니다. Ditto 안에서 320×240 한 장에 약 98 ms로,
r3d를 쓰는 윈도우판(약 53 ms)의 두 배쯤 걸립니다.

```
$ WINRUN_HEADLESS=1 build/user/w64/winrun build/pe/dcave_gl.exe --bench 30 --seed 3
dcave_gl (OpenGL) 시험: 320x240, 30장, ...
```

## 시험

```sh
make check-3d
```

1. 호스트에서 `r3dtest`(12가지: 틈 없는 격자, 원근 격자, 거대 삼각형, 뒷면,
   깊이 순서, 카메라 뒤 자르기, 원근 보정을 광선 추적과 비교, 밉맵, 색 키와
   밝은 빛, 안개)와 `dcave --bench`.
2. Ditto 직렬 콘솔에서 같은 두 프로그램: 그림 해시가 호스트와 같은지.
   640×480 속도, `ditto-rr`로 녹화한 걷기가 똑같이 재생되는지.
3. Ditto 화면에서 앱 런처로 게임을 켜고 W를 눌러 걷고, M으로 지도를 보고,
   Esc로 나가기.
4. 윈도우판이 빌드되면(clang, lld-link, llvm-dlltool이 있으면): 호스트에서
   winrun으로, Ditto 셸에서 `dcave.exe --bench`로 리눅스판과 같은 그림 해시가
   나오는지, 앱 런처의 "동굴 .exe"이 창으로 열려 걷고 지도를
   보이고 Esc로 끝나는지.
5. OpenGL판(`dcave_gl.exe`): 호스트에서 r3d 그림과 같은 자리를 찍어 차이가 작은지
   (평균 4 미만, 48 넘게 다른 화소 1% 미만), Ditto 셸에서 시험 걷기가 도는지,
   앱 런처의 "동굴 OpenGL"이 창으로 열려 걷고 지도를 보이고 Esc로
   끝나는지.

Vulkan과 Direct3D는 따로 시험합니다(우분투의 Vulkan 꾸러미를 담은 루트 디스크로 부팅):

```sh
make check-vulkan    # vulkaninfo, vkcube(Wayland, XCB)의 화면과 속도, vkcheck.exe
make check-dxvk      # DXVK 릴리스를 받아 d3dcheck.exe, d3d9check.exe와 그 32비트판
```

`vkcheck.exe`는 Vulkan으로 64×64 그림에 삼각형을 그려 읽어 보고(꼭짓점의 색, 섞인
가운데) 창에 240장을 보입니다. `d3dcheck.exe`는 Direct3D 11로 같은 삼각형과 2×2
텍스처 사각형을 그려 읽어 보고 창에 240장을 보입니다. 셰이더는 HLSL 컴파일러 없이
DXBC 바이트코드로 직접 적었습니다. `d3d9check.exe`는 Direct3D 9의 고정 기능
파이프라인(셰이더 없이, 변환된 꼭짓점)으로 같은 그림을 그려 `GetRenderTargetData`로 읽어
봅니다. 둘 다 i686으로도 빌드해(`d3dcheck32.exe`, `d3d9check32.exe`) DXVK의 x32 DLL로
돌립니다. 모든 시험이 화면 덤프에서 창 안의 삼각형을 확인합니다.

## 소스

```
user/3d/r3d.c, r3d.h   3D 엔진
user/3d/r3dtest.c      엔진 시험
user/3d/cave.c, cave.h 동굴 만들기, 삼각형, 빛, 걷기와 충돌
user/3d/art.c, art.h   절차적 텍스처 (바위, 바닥, 천장, 수정, 그림자, 빛)
user/3d/game.c, game.h 게임 (화면과 상관없는 부분)
user/3d/dcave.c        Ditto(dwin)판 바깥 부분
user/3d/dcave_win.c    윈도우(Win32)판 바깥 부분
user/3d/dcave_gl.c     윈도우 OpenGL판 바깥 부분 (그리기 백엔드)
tools/g3dtest.c        make check-3d
tools/vkgen.c          Vulkan 명령마다 윈도우→리눅스 호출 만들기 (user/w64/vkthunk.c)
tools/vkgen32.c        32비트 윈도우 프로그램의 Vulkan 구조체 변환 만들기 (vkthunk32.c, 빌드 때)
user/w64/vulkan32.c    32비트 vulkan-1.dll: 핸들, 4GiB 아래 메모리, GetProcAddr
tools/vktest.c         make check-vulkan, make check-dxvk
user/w64/vulkan.c      winrun의 vulkan-1.dll (로더에 넘기기, 창 표면, 스왑체인)
user/w64/inc/vulkan/   Khronos의 Vulkan 헤더 (Apache-2.0)
user/w64/test/vkcheck.c, d3dcheck.c  윈도우 Vulkan·Direct3D 11 시험 프로그램
```
