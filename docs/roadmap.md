# 앞으로의 계획

Ditto가 다음에 갖출 것들입니다. 위에서부터 차례로 진행합니다.

## 목표: 실제 PC에서 스팀 게임, 기준은 Portal with RTX 60프레임

Ditto를 가상 머신이 아닌 실제 PC에 설치해, 실제 NVIDIA RTX 그래픽카드로 스팀
게임을 돌리는 것이 큰 목표입니다. 기준은 "Portal with RTX를 60프레임으로"입니다.
아래는 2026년 12월 17일에 조사한 사실과 그에 따라 고른 길입니다.

### 게임이 요구하는 것

- Portal with RTX는 NVIDIA RTX Remix로 만든 게임입니다. DirectX 9 게임인 Portal의
  그리기 호출을 Remix 런타임(DXVK에서 갈라져 나온 공개 소스)이 받아 Vulkan 하드웨어
  레이 트레이싱으로 다시 그립니다. Portal 본편은 32비트 프로그램입니다.
- NVIDIA 발표 기준 60프레임 이상은 RTX 30 고급 모델에서 1440p Ultra와 DLSS 2,
  RTX 40에서 4K와 DLSS 3일 때입니다. RTX 20은 최소 사양 밖입니다.
- 그래서 필요한 것은 레이 트레이싱 Vulkan 확장(VK_KHR_acceleration_structure,
  VK_KHR_ray_tracing_pipeline, VK_KHR_ray_query)과, 사실상 DLSS입니다.

### 실제 NVIDIA 카드를 쓰는 두 가지 길

| | 길 A: NVIDIA 공식 드라이버 | 길 B: 완전 공개 (nouveau + NVK) |
|---|---|---|
| 커널 쪽 | NVIDIA open-gpu-kernel-modules (MIT/GPLv2 이중 허가, Turing 이후) | 리눅스 nouveau의 DRM 인터페이스와 GSP 펌웨어 구동 |
| 사용자 쪽 | NVIDIA의 비공개 리눅스 드라이버(Vulkan, OpenGL) | Mesa NVK |
| 레이 트레이싱 | 됨 | 아직 안 됨. 2026년 11월 23일 Mesa 27.0 개발판에 RT 코어 명령이 막 들어간 단계 |
| DLSS | 됨 | 실험 단계. Mesa 26.2부터 NVK_EXPERIMENTAL=dlss로 켜며 알려진 버그가 있음 |

**고른 길: 길 A를 먼저.** Portal with RTX의 레이 트레이싱과 DLSS를 지금 쓸 수 있는
길은 A뿐입니다. 두 길 모두 커널 쪽은 같은 일이 필요합니다. 리눅스 커널 드라이버가
쓰는 커널 함수들(PCI, 메모리, 인터럽트, DMA, 펌웨어 읽기)을 Ditto에 흉내 내는 층을
만들고, 그 위에 드라이버 소스를 그대로 올리는 방식입니다(FreeBSD가 리눅스 그래픽
드라이버를 쓰는 방식과 같습니다). 이 층이 생기면 NVK의 레이 트레이싱이 완성될 때
길 B로도 옮길 수 있습니다.

- 사용자 쪽 비공개 드라이버는 Ditto가 다시 나눠 줄 수 없어서, 사용자가 NVIDIA에서
  직접 받아 설치합니다. Ditto의 리눅스 호환 계층이 그 라이브러리를 고치지 않고
  실행합니다(우분투 Xvfb와 GTK가 이미 그렇게 돕니다).
- 게임은 리눅스용 스팀 클라이언트와 Proton(Wine과 DXVK)으로 돌립니다. Portal with
  RTX도 Proton 위에서 돕니다. 이를 위해 리눅스 호환 계층에 32비트 프로그램 지원을
  더해야 합니다.

### 마왕님 PC: RTX 4060 노트북용 (Ada, AD107)

- NVIDIA open-gpu-kernel-modules가 지원하는 세대(Turing 이후)라 길 A가 그대로 맞습니다.
  Ada는 DLSS 3(프레임 생성)도 지원합니다.
- 4060 노트북용은 앞의 발표 기준(RTX 30 고급, RTX 40 데스크톱)보다 약해서, 60프레임은
  DLSS를 켠 1080p를 첫 목표로 잡습니다. 그래서 DLSS가 되는 길 A가 더 중요합니다.
- **화면 출력:** 노트북은 대개 내장 화면이 CPU의 내장 GPU(인텔 또는 AMD)에 연결되고,
  NVIDIA 카드는 그림만 그려 넘깁니다(Optimus 또는 PRIME). 그래서 처음에는 내장 GPU
  드라이버를 따로 만들지 않고 이렇게 합니다.
  1. 화면은 Ditto가 이미 쓰는 UEFI 펌웨어 화면 버퍼(GOP)로 냅니다. 이 버퍼는 내장
     GPU가 화면에 내보내는 메모리라 드라이버 없이 씁니다.
  2. NVIDIA 카드가 그린 그림을 매 프레임 그 버퍼로 복사합니다. 1080p 60프레임이면
     초당 약 500MB라 감당할 수 있습니다.
  3. 노트북에 그래픽 전환 스위치(MUX, BIOS의 "dGPU 전용" 같은 설정)가 있으면 내장
     화면이 NVIDIA에 바로 연결되므로, NVIDIA 드라이버로 바로 내보낼 수도 있습니다.
  4. 화면 밝기, 절전, 외부 모니터까지 제대로 하려면 나중에 내장 GPU 드라이버를 같은
     흉내 층 위에 올립니다. 마왕님 CPU는 "라이젠7 4세대"라, 리눅스 amdgpu 드라이버의
     화면 출력 부분(DC)을 씁니다. 정확한 모델에 따라 이렇게 나뉩니다.
     - Ryzen 7 7040/8040 계열(Zen 4, 내장 Radeon 760M/780M, RDNA3): 화면 엔진 DCN 3.1.4
     - Ryzen 7 4000 계열(Zen 2, 내장 Vega): 화면 엔진 DCN 2.1
     부팅해서 정확한 모델을 확인할 수 있도록, CPU와 PCI 장치(그래픽카드 포함)를
     보여 주는 명령을 Ditto에 넣습니다.

### 단계

1. **그래픽 드라이버 틀:** 리눅스의 /dev/dri 장치와 DRM ioctl을 호환 계층에 만들고,
   QEMU virtio-gpu로 그 틀을 먼저 시험합니다. 개발 환경에는 실제 GPU가 없어서
   virtio-gpu는 자동 시험용으로 계속 씁니다.
2. **리눅스 커널 함수 흉내 층:** NVIDIA open-gpu-kernel-modules를 올려 실제 카드를
   찾고 GSP 펌웨어를 켭니다. 이 단계부터는 마왕님 PC에서만 시험할 수 있습니다.
3. **화면 출력:** 실제 카드로 Ditto의 창 시스템 화면을 내보냅니다.
4. **Vulkan:** NVIDIA 사용자 쪽 드라이버로 vkcube 같은 시험 프로그램을 돌립니다.
5. **32비트 호환, 스팀, Proton:** 스팀 클라이언트를 띄우고 DRM 없는 무료 게임부터
   돌립니다.
6. **Portal with RTX 60프레임:** 마왕님 PC에서 측정합니다.

### 막힌 점과 알아 둘 것

- 개발 환경에는 GPU가 없어서 2단계부터는 마왕님 PC(RTX 4060 노트북용)에서 시험해야
  합니다. 정확한 CPU 모델과 MUX 스위치 여부는 부팅해서 확인합니다.
- 스팀 로그인과 게임 받기는 마왕님 몫이라 자동 시험에서는 하지 않습니다. 자동
  시험은 계정 없이 되는 공개 소스 게임과 DRM 없는 무료 게임으로 합니다.
- DRM이나 안티치트를 쓰는 게임은 낯선 OS에서 일부러 켜지지 않을 수 있습니다.
- 이 일은 연말 마감 안에 끝나는 크기가 아닙니다. 연말까지는 1~2단계를 목표로 합니다.

참고한 곳: Phoronix "Mesa's NVK NVIDIA Driver Another Step Closer To Vulkan
Ray-Tracing"(2026-11-23), Phoronix "Open-Source NVIDIA NVK Vulkan Driver Now Supports
DLSS", Phoronix "Mesa 26.2 Released", NVIDIA 드라이버 README "kernel_open",
NVIDIA "Portal with RTX Out Now" 발표 글, Phoronix "Mesa's Venus Driver Adds Vulkan
Ray-Tracing Support For VMs".

## 그 밖의 계획

- **Firefox:** 우분투 디스크의 기본 앱으로 넣기. GTK 3과 X 창은 이미 동작합니다.
