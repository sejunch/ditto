# 앞으로의 계획

Ditto가 다음에 갖출 것들입니다. 위에서부터 차례로 진행합니다.

## 목표: 스팀 게임

스팀(Steam)의 게임을 Ditto에서 실행하는 것이 큰 목표입니다. 지금 Ditto는
OpenGL 1.5를 CPU로 그리기 때문에, 요즘 게임이 쓰는 DirectX 11·12와 Vulkan을
돌리려면 아래 단계가 차례로 필요합니다.

1. **가상 GPU 드라이버:** QEMU의 virtio-gpu와 virgl(3D)을 쓰는 커널 드라이버.
   그림을 CPU가 아니라 호스트의 GPU가 그리게 됩니다.
2. **OpenGL 2.0 이상:** 이미 있는 GLSL 컴파일러를 gl.c에 연결하고, 프레임버퍼
   객체(FBO)를 지원해 Quake III의 renderergl2를 돌립니다.
3. **Vulkan:** virtio-gpu 위의 Vulkan 드라이버(Venus 방식)와 로더.
4. **DXVK:** DirectX 9~11을 Vulkan으로 바꿔 주는 공개 도구를 winrun 위에 올려,
   윈도우용 게임 .exe를 그대로 실행합니다. DirectX 12는 그 다음(vkd3d-proton)입니다.
5. **스팀 클라이언트:** 스팀 앱은 크롬 브라우저(CEF)를 품은 큰 프로그램이라
   리눅스 호환 계층에서 32비트와 64비트 프로그램, 그리고 많은 시스템 호출을
   더 갖춰야 합니다.

### 시험 범위

스팀 계정 로그인은 사용자 몫이라 자동 시험에서는 하지 않습니다. 시험은 계정
없이 되는 범위, 곧 공개 소스 게임과 DRM 없는 무료 게임으로 합니다. DRM이나
안티치트를 쓰는 게임은 낯선 OS에서 일부러 켜지지 않을 수 있습니다.

### 장기 기준: Portal with RTX 60프레임

사용자가 정한 기준은 "Portal with RTX를 60프레임으로"입니다. 2026년 12월 17일에
조사한 사실과 막힌 점은 이렇습니다.

**게임이 요구하는 것**

- Portal with RTX는 NVIDIA의 RTX Remix로 만든 게임입니다. 원래 DirectX 9 게임인
  Portal의 그리기 호출을 Remix 런타임(DXVK에서 갈라져 나온 공개 소스)이 받아
  Vulkan 하드웨어 레이 트레이싱으로 다시 그립니다.
- NVIDIA 발표 기준 60프레임 이상은 RTX 30 고급 모델에서 1440p Ultra와 DLSS 2,
  RTX 40에서 4K와 DLSS 3일 때입니다. RTX 20은 최소 사양 밖입니다. DLSS를 끈
  수치는 발표되지 않았습니다.
- Portal 본편은 32비트 프로그램이라 Remix는 32비트 게임과 64비트 런타임을 잇는
  다리 프로그램을 씁니다.

**가상 GPU가 레이 트레이싱을 넘겨줄 수 있는가**

- 넘겨줄 수 있습니다. Mesa의 Venus 드라이버(virtio-gpu 위의 Vulkan)는
  Mesa 25.1부터 VK_KHR_acceleration_structure, VK_KHR_ray_tracing_pipeline,
  VK_KHR_ray_query 등을 지원합니다. 호스트 쪽은 최신 virglrenderer와 QEMU가
  필요합니다.
- 따라서 실행 환경은 "RTX GPU가 있는 리눅스 호스트의 QEMU(KVM) 위에서 Ditto"가
  됩니다. Venus는 리눅스 호스트의 virglrenderer에 기대므로, 윈도우의 QEMU로는
  어렵습니다.

**막힌 점**

1. Ditto에 아직 virtio-gpu 드라이버, Vulkan 로더, Venus 드라이버가 없습니다.
   Venus는 Mesa의 사용자 공간 코드라 Ditto용으로 옮기거나 같은 프로토콜을 직접
   구현해야 합니다.
2. winrun 위에 DXVK와 Remix 런타임, 32비트용 다리 프로그램을 올려야 합니다.
3. DLSS는 NVIDIA 드라이버의 비공개 라이브러리에 기대므로 가상 GPU 너머로는
   쓰기 어려울 가능성이 큽니다. DLSS 없이 60프레임을 내려면 더 낮은 해상도나
   설정, 또는 더 강한 GPU가 필요합니다.
4. 게임 파일은 스팀 계정(Portal 소유)이 있어야 받을 수 있어 사용자 몫입니다.
5. 지금 개발 환경에는 GPU도 KVM도 없어서 프레임 측정은 RTX GPU가 있는 실제
   PC에서만 할 수 있습니다.

참고한 곳: Phoronix "Mesa's Venus Driver Adds Vulkan Ray-Tracing Support For VMs",
NVIDIA "Portal with RTX Out Now" 발표 글.

## 그 밖의 계획

- **Firefox:** 우분투 디스크의 기본 앱으로 넣기. GTK 3과 X 창은 이미 동작합니다.
