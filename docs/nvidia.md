# NVIDIA 그래픽카드 (길 A)

목표 노트북의 RTX 4060 Laptop(AD107)을 NVIDIA 공식 드라이버로 쓰는 길입니다
([graphics.md](graphics.md)의 "GPU 드라이버 계획", [roadmap.md](roadmap.md)).
커널 쪽은 NVIDIA open-gpu-kernel-modules(MIT/GPLv2 이중 허가)를 Ditto 커널에
올리고, 사용자 쪽(Vulkan·OpenGL 드라이버)은 사용자가 NVIDIA에서 같은 버전을 받아
설치합니다.

이 문서는 첫 조사의 결과와 그다음 진행입니다. 아직 Ditto 커널에 NVIDIA 코드는
없고, 1단계(리눅스 커널 API 층, linuxkpi)부터 6단계(nvidia-modeset)까지 됐습니다
([1단계](#1단계-linuxkpi-바탕-됨), [2단계](#2단계-pci와-인터럽트-됨),
[3단계](#3단계-dma와-메모리-됨), [4단계](#4단계-장치-파일과-mmap-됨),
[5단계](#5단계-펌웨어-procfs-링크-됨), [6단계](#6단계-nvidia-modeset-됨)). 기본 커널에는 여전히 NVIDIA 코드가 없고,
`make kernel NVIDIA=1`이 따로 만드는 `ditto-nvidia.bin`에만 들어갑니다.
조사한 판은 **621.73.07**(2026년 12월의 최신 태그)입니다.

## 소스는 두 부분

| 부분 | 어디 | 크기 | 하는 일 |
|---|---|---|---|
| OS와 상관없는 코어 | `src/nvidia` → `nv-kernel.o` | C 파일 1120개, 기계어 13.9 MB | RM(자원 관리자), GSP 펌웨어와 이야기, 메모리·채널·엔진 |
| | `src/nvidia-modeset` → `nv-modeset-kernel.o` | | NVKMS(화면 모드, 평면, 뒤집기) |
| 리눅스 글루 | `kernel-open/nvidia` | 53,078줄 | `nvidia.ko`: PCI 탐색, 인터럽트, DMA, mmap, `/dev/nvidia*`, 펌웨어 읽기, ACPI |
| | `kernel-open/nvidia-modeset` | 3,240줄 | `nvidia-modeset.ko`: NVKMS를 `/dev/nvidia-modeset`으로 |
| | `kernel-open/nvidia-uvm` | 155,618줄 | `nvidia-uvm.ko`: CUDA의 통합 메모리 (페이지 폴트, 이주) |
| | `kernel-open/nvidia-drm` | 18,803줄 | `nvidia-drm.ko`: 리눅스 DRM/KMS 드라이버 (Wayland, PRIME, dma-buf) |
| | `kernel-open/common/inc` | 17,696줄 | 공통 헤더 (`nv-linux.h` 등) |

NVIDIA가 내려받기 꾸러미에 미리 빌드해 넣는 `nv-kernel.o_binary`,
`nv-modeset-kernel.o_binary`가 바로 `src/`의 결과이고, 공개 저장소에서는
`src/`부터 빌드합니다.

**코어는 리눅스 함수를 하나도 직접 부르지 않습니다.** 빌드한 `nv-kernel.o`가 밖에
바라는 기호는 401개뿐이고, 모두 글루가 줍니다:

| 기호 | 개수 | 주는 곳 |
|---|---|---|
| `os_*` | 161 | `kernel-open/nvidia/os-*.c` (메모리, 잠금, 시간, PCI 읽기, 출력) |
| `nv_*` | 175 | `kernel-open/nvidia/nv*.c` (장치 상태, DMA, mmap, ACPI, 펌웨어) |
| `libspdm_*` | 64 | `kernel-open/nvidia/libspdm_*.c` (Hopper 이후의 기밀 컴퓨팅 암호; AD107은 안 씀) |
| 그 밖 | 1 | `out_string` |

그래서 일은 "리눅스 글루가 부르는 리눅스 함수를 Ditto가 흉내 낸다"(FreeBSD의
linuxkpi와 같은 방식)이고, 코어는 손대지 않고 그대로 링크합니다.

### 코어 빌드: 된다

`src/nvidia`의 1120개 파일이 Ditto 커널과 같은 컴파일러와 같은 대상
(clang 18, `--target=x86_64-unknown-elf`, `-mcmodel=kernel`, SSE 없음)으로
**모두 컴파일됩니다**(실패 0, 경고 1: `journal.c`의 `#pragma message`). `ld.lld -r`로
NVIDIA의 링커 스크립트(`nv-kernel.ld`)와 내보낼 기호 목록
(`exports_link_command.txt`)을 써서 묶으면 `nv-kernel.o` 18.8 MB(코드 13.9 MB,
데이터 68 KB, bss 37 KB)가 나옵니다. 4코어에서 2분쯤 걸립니다.

```
$ git clone --depth 1 --branch 621.73.07 https://github.com/NVIDIA/open-gpu-kernel-modules ../nvsrc
$ make nvidia-core NVSRC=../nvsrc
nvcore: 621.73.07: 1120 files compiled, 0 failed (errors in build/nvidia/obj/*.err)
nvcore: build/nvidia/nv-kernel.o, needs 401 symbols from the glue (build/nvidia/undef.txt)
```

- NVIDIA의 makefile은 `$(shell nv-compiler.sh ...)`로 자기 셸 스크립트를 부르므로
  쓰지 않습니다. `tools/nvcore.sh`가 `srcs.mk`와 `openspdm.mk`에서 파일 목록만
  읽고, `src/nvidia/Makefile`·`utils.mk`가 x86-64 clang에 주는 플래그를 그대로 씁니다.
  소스 트리 안의 어떤 스크립트도 돌리지 않습니다.
- `cpuopsys.h`는 `__unix__`로 유닉스를 알아보는데 맨몸(`unknown-elf`) 대상에는
  없어서 `-DNV_UNIX`를 줍니다.
- clang에 없는 GCC 플래그(`-mindirect-branch-register`,
  `-mindirect-branch=thunk-extern`)는 NVIDIA makefile도 시험해 보고 빼는 것이라
  넣지 않습니다.
- `src/nvidia-modeset`도 같은 방식으로 됩니다(`tools/nvmodeset.sh`, [6단계](#6단계-nvidia-modeset-됨)).
- Ditto에는 모듈 로더가 없으므로 처음에는 커널에 정적으로 링크합니다. 커널이
  14 MB쯤 커집니다(GPU가 없는 PC에서는 probe가 불리지 않을 뿐).

### 펌웨어와 버전

- AD107(Ada)은 GA10x 계열 파일 `gsp_ga10x.bin`을 씁니다(`nv-firmware.h`).
  `/lib/firmware/nvidia/621.73.07/gsp_ga10x.bin`에서 `request_firmware`로 읽습니다.
  이 파일은 공개 저장소에 없고 NVIDIA 드라이버 꾸러미(.run)에 들어 있어서, 사용자
  쪽 라이브러리와 함께 **같은 버전**을 사용자가 받아 넣습니다.
- 커널 모듈, GSP 펌웨어, 사용자 쪽 `libnvidia-*.so`는 버전이 정확히 같아야
  합니다(ioctl 구조가 판마다 바뀜).
- 글루는 리눅스 판마다 다른 함수를 `conftest.sh`(시험 268개)로 골라 씁니다. Ditto는
  이 스크립트를 돌리지 않고, "Ditto라는 리눅스 판" 하나에 맞춘 답을 고정한
  `conftest.h`를 직접 씁니다.

## 글루가 쓰는 리눅스 커널 함수

`kernel-open`의 글루에서 괄호와 함께 불리는 이름(함수와 함수 모양 매크로) 가운데
NVIDIA가 스스로 정의하지 않은 것을 세었습니다. 노트북에 필요 없는 파일(Tegra·SoC:
`nv-platform*`, `nv-bpmp`, `nv-host1x`, `nv-dsi-*`, `nv-gpio`, `nv-clk` 등, NVSwitch·
NVLink, `libspdm_*` 암호 래퍼, Cray)은 빼고 따로 셌습니다(이름 296개). 리눅스 판마다
고르는 여러 갈래가 다 들어 있으므로 위쪽 어림이고, 실제로 필요한 것은 이보다
적습니다. "같은 이름"은 Ditto 커널에 같은 이름의 함수나 매크로가 이미 있는
개수입니다(뜻이 같은지는 따로 봐야 함).

| 묶음 | nvidia | modeset | uvm | drm | 합 (중복 뺌) | 같은 이름 | 대표 |
|---|---:|---:|---:|---:|---:|---:|---|
| PCI·BAR·MMIO | 70 | 1 | 15 | 3 | 79 | 3 | `pci_read_config_dword`, `pci_resource_start`, `pci_find_capability`, `ioremap_wc`, `iounmap`, `readl` |
| 인터럽트·MSI | 16 | 2 | 7 | 2 | 20 | 2 | `request_threaded_irq`, `pci_enable_msix_range`, `free_irq`, `disable_irq_nosync` |
| DMA·IOMMU·dma-buf | 52 | 0 | 40 | 0 | 69 | 0 | `dma_map_page_attrs`, `dma_alloc_coherent`, `sg_alloc_table_from_pages`, `dma_buf_export` |
| 메모리·페이지 | 86 | 6 | 70 | 13 | 124 | 11 | `alloc_pages_node`, `kmem_cache_alloc`, `vmap`, `set_memory_uc`, `pin_user_pages`, `kmap` |
| 사용자 매핑·mmap·폴트 | 44 | 3 | 25 | 14 | 68 | 1 | `remap_pfn_range`, `vmf_insert_pfn_prot`, `vm_insert_page`, `unmap_mapping_range`, `find_vma` |
| 잠금·대기·스레드·시간 | 118 | 34 | 98 | 40 | 171 | 25 | `mutex_lock`, `down`/`up`, `down_read`, `atomic64_*`, `kthread_run`, `schedule_work`, `hrtimer_start`, `ktime_get_raw_ns` |
| 문자 장치·파일·ioctl·poll | 37 | 20 | 12 | 8 | 39 | 9 | `cdev_add`, `alloc_chrdev_region`, `copy_from_user`, `fget`, `fd_install`, `poll_wait` |
| 펌웨어 | 2 | 0 | 0 | 0 | 2 | 0 | `request_firmware`, `release_firmware` |
| ACPI·전원 | 32 | 0 | 0 | 1 | 32 | 0 | `acpi_evaluate_object`(`_DSM`, `_ROM`, `_PR3`, `_DOD`, `_DDC`), `acpi_install_notify_handler`, `pm_runtime_*` |
| procfs·sysfs | 13 | 3 | 4 | 0 | 15 | 0 | `proc_create_data`, `proc_mkdir_mode`, `seq_printf`, `single_open` |
| 공통 (모듈·출력·목록·문자열·비트) | 112 | 48 | 143 | 81 | 247 | 28 | `list_*`, `bitmap_*`, `IS_ERR`, `WARN_ON`, `module_param`, `printk`, `snprintf`, `radix_tree_*` |
| 태스크·pid·cgroup | 13 | 0 | 4 | 0 | 17 | 3 | `get_task_pid`, `pid_vnr`, `cgroup_get_from_fd` |
| DRM/KMS·펜스 | 3 | 4 | 3 | 227 | 230 | 4 | `drm_atomic_*`, `drm_gem_*`, `drm_prime_*`, `dma_fence_*`, `drm_property_*` |
| MMU 알림·HMM·이주 | 2 | 0 | 24 | 0 | 25 | 0 | `mmu_interval_notifier_insert`, `hmm_range_fault`, `migrate_vma_setup` |
| 다른 플랫폼 (CXL·Xen·Hyper-V·I2C·암호) | 63 | 4 | 1 | 0 | 67 | 0 | `cxl_*`, `xen_*`, `i2c_*`, `crypto_*`, `cc_platform_has` |
| **합** | **663** | **125** | **446** | **389** | **1205** | **86** | |

### Ditto에 이미 있는 것과 없는 것

| 묶음 | Ditto에 있는 것 | 없는 것 (해야 할 것) |
|---|---|---|
| PCI | 설정 공간: 256바이트는 포트 0xCF8/0xCFC, PCIe 4 KB는 MCFG의 ECAM; 능력·확장 능력 목록, 64비트 BAR와 ROM 크기, D0~D3hot, FLR, 저장·복원, 장치·드라이버 짝짓기와 probe(2단계); linuxkpi `pci.h` | Resizable BAR, SR-IOV, ATS, AER 처리 |
| MMIO | `ioremap(pa, size, cache)`, PAT 항목 1이 쓰기 결합(WC); linuxkpi `readl`/`writel`류, `ioremap_wc`, `pci_iomap` | `iounmap`은 아무것도 안 함(매핑이 영원함), 이미 매핑한 쪽의 캐시 방식 바꾸기 |
| 인터럽트 | INTx 공유와 돌려주기, MSI·MSI-X 프로그래밍(nvme가 MSI-X), linuxkpi `request_threaded_irq`·`disable_irq`(2단계) | CPU 0 말고 다른 CPU로, 인터럽트 재매핑, xhci·virtio의 MSI-X |
| DMA | 직접 매핑(`phys_to_virt`/`virt_to_phys`), IOMMU를 켜지 않으니 DMA 주소 = 물리 주소 | `dma_map_*`·`dma_alloc_coherent`·scatterlist(같은 주소를 돌려주면 됨), dma-buf |
| 메모리 | 버디 할당(`alloc_pages(order)`, `struct page`, 참조 수), `kmalloc`, `vmalloc`; linuxkpi: gfp 플래그, `kmem_cache`, `kvmalloc`, 리눅스 순서의 `alloc_pages` | 임의 페이지의 `vmap`, 직접 매핑의 캐시 속성 바꾸기(`set_memory_uc`/`wc`), 사용자 페이지 고정(`pin_user_pages`), NUMA 함수(노드 하나로 답) |
| mmap | `file_ops.map_page`(폴트마다 한 쪽), 장치 매핑(`VM_DEVICE`: `file_ops.mmap`, 드라이버의 폴트·open·close, `vma_insert_frame`·`vma_zap`); linuxkpi `vm_area_struct`, `remap_pfn_range`, `vmf_insert_pfn`, `unmap_mapping_range`(4단계) | `follow_pfnmap_start`, `vmf_insert_mixed`(pfn_t), 장치 매핑의 mremap |
| 잠금·스레드·시간 | 스핀락, 뮤텍스, 대기 큐, completion, kthread, ktimer·hrtimer, `msleep`; linuxkpi: rwsem, 세마포어, 워크큐, RCU, `atomic_t`류, `timer_list`, 리눅스식 `hrtimer` | per-CPU 변수(`DEFINE_PER_CPU`), seqlock, tasklet(NVIDIA는 안 씀) |
| 문자 장치 | `chrdev_register`, `devfs_add`, `file_ops`의 ioctl/poll; linuxkpi `cdev`, `alloc_chrdev_region`, `register_chrdev`, `device_create`(/dev 노드), `fget`/`fd_install`, poll(4단계) | sysfs, `anon_inode_getfile`, 다른 파일의 `fget` |
| 펌웨어 | 커널 안의 `vfs_open`, `file_read_at` | `request_firmware`(이것들로 `/lib/firmware`를 읽으면 됨) |
| ACPI | 표 읽기(MADT, FADT, DSDT의 `_S5_` 무늬 찾기) | **AML 해석기가 없음**: `_DSM`(Optimus), `_ROM`(VBIOS), `_PR3`(D3cold), 알림. 처음엔 "없음"으로 답하고 드라이버가 그냥 넘어가게 함 |
| procfs | procfs와 `/proc/ditto` | `/proc/driver/nvidia/...`(`proc_create_data`, `seq_file`) |
| DRM | `/dev/dri/card0`(simpledrm 같은 자체 구현, virtio-gpu) | 리눅스 DRM 코어 전체(원자 모드 설정, GEM, PRIME, `dma_fence`, syncobj) |
| UVM | 대략의 폴트 처리 | MMU 알림, HMM, 페이지 이주, 큰 주소 예약 |

## 할 일의 순서

먼저 `nvidia.ko`의 probe가 GPU와 이야기하고 GSP 펌웨어를 띄우는 데까지(1~5), 그다음
화면(6~7), 마지막에 UVM(8)입니다. 크기는 Ditto 쪽에 새로 쓸 C 줄 수 어림입니다.

1. **linuxkpi 바탕** (됨: 아래 "1단계"): `kernel/linux/`와 그 헤더
   (`include/linux/*.h`를 Ditto 함수로). 형, `list`/`hlist`/`rbtree`/`radix_tree`,
   비트맵, 문자열, `printk`, `atomic`, 스핀락·뮤텍스·rwsem·세마포어, 대기 큐,
   completion, kthread, 워크큐, 타이머·hrtimer·ktime·jiffies, `kmalloc`/`kmem_cache`/
   `vmalloc`, `module_param`(커널 명령줄 `nvidia.NVreg_...`), `EXPORT_SYMBOL`(빈
   매크로). 고정 `conftest.h`.
2. **PCI와 인터럽트** (됨: 아래 "2단계"): MCFG를 읽어 ECAM으로 4 KB 설정 공간, 능력 목록,
   64비트 BAR와 크기, `struct pci_dev`/`pci_driver` 래퍼(장치 표 짝짓기), MSI와 MSI-X
   프로그래밍(nvme·xhci도 덕을 봄), `request_threaded_irq`. NVIDIA는
   `NVreg_EnableMSI=0`이면 INTx로도 돌아서 처음 시험은 INTx로 해도 됩니다.
3. **DMA와 메모리** (됨: 아래 "3단계"): `dma_map_*`(물리 주소 그대로), `dma_alloc_coherent`,
   scatterlist, `set_memory_uc`/`wc`(직접 매핑의 PAT 비트 바꾸기와 TLB 비우기),
   `ioremap_wc`/`ioremap_cache`/`iounmap`, `vmap`, `pin_user_pages`.
4. **장치 파일과 mmap** (됨: 아래 "4단계"): `/dev/nvidiactl`, `/dev/nvidia0`
   (주 번호 195)를 `chrdev_register`·`devfs_add`로, `file_operations`를 Ditto
   `file_ops`로 옮기는 층, `vm_area_struct` 흉내와 `remap_pfn_range`·
   `vmf_insert_pfn_prot`·`vm_insert_page`를 `map_page`에 잇기, 매핑 거두기
   (`unmap_mapping_range`: 파일마다 매핑 목록), `fget`/`fd_install`.
5. **펌웨어, procfs, ACPI 자리, 링크** (됨: 아래 "5단계"): `request_firmware`,
   `/proc/driver/nvidia`, ACPI 함수는 "없음"으로, `kernel-open/nvidia`를 linuxkpi
   헤더로 빌드해 `nv-kernel.o`와 커널에 링크. 여기서 노트북에서 첫 시험:
   `NVRM: loading NVIDIA UNIX Open Kernel Module`, BAR0의 칩 번호, GSP 부팅, 사용자가
   받은 `nvidia-smi`.
6. **nvidia-modeset** (됨: 아래 "6단계"): 글루가 작고(3,240줄) 1~5의 것으로 다 됐습니다.
   `/dev/nvidia-modeset`이 생기면 사용자 쪽 Vulkan 드라이버(`nvidia_icd.json`)로
   `vulkaninfo`·화면 없는 렌더링을 시험합니다.
7. **화면과 PRIME** (큼): `nvidia-drm`은 리눅스 DRM 코어의 도움 함수 230개쯤을
   씁니다. 둘 중 하나를 고릅니다: (가) 리눅스 DRM 코어를 linuxkpi에 올리기(amdgpu도
   어차피 필요, 수만 줄), (나) Ditto의 `drivers/drm.c`를 넓혀 nvidia-modeset이 내놓는
   NVKMS KAPI(`nvKmsKapiGetFunctionsTable`)에 직접 잇기. Wayland에서 GPU 버퍼를 넘기는
   dma-buf, PRIME(AMD 화면으로 넘기기), `drm_syncobj`는 어느 쪽이든 필요합니다
   ([graphics.md](graphics.md)의 커널 기능 목록). amdgpu를 올릴 때(길 A 다음) (가)가
   같이 풀립니다. 6단계에서 본 것으로는 (가)를 권합니다
   ([7단계를 고르기](#7단계를-고르기-nvidia-drm)).
8. **nvidia-uvm** (큼, 글루 15만 줄): MMU 알림, HMM, 페이지 이주. CUDA가 쓰고,
   Vulkan·DXVK 게임에는 보통 필요 없습니다. DLSS(NGX)가 UVM 없이 도는지는 6~7을 마친
   뒤 노트북에서 확인합니다.

## 1단계: linuxkpi 바탕 (됨)

`kernel/linux/`: 리눅스 커널 코드가 리눅스의 헤더 이름 그대로
(`#include <linux/mutex.h>`) Ditto 위에서 빌드되게 하는 층입니다. C 2,900줄,
헤더 100개(4,300줄), 시험 1,500줄. 쓰지 않으면 커널의 나머지에 아무 일도 하지
않습니다(스레드도, 부팅 때 하는 일도 없음).

### 두 세계

리눅스와 Ditto는 같은 이름을 다른 뜻으로 씁니다(`kmalloc`은 gfp 인자가 있고
없고, `alloc_pages`는 인자 순서가 반대, `struct mutex`와 `wait_event`가 다름).
그래서 두 쪽은 한 파일에서 만나지 않습니다.

- **리눅스 쪽**: `kernel/linux/*.c`(bridge.c 빼고), 그 시험, NVIDIA 소스.
  `kernel/linux/include`만 보고(`-nostdinc`: 빌드 기계의 `/usr/include/linux`가
  섞이지 않게), GNU C로 빌드합니다. 밖으로 보이는 함수는 모두 `lkpi_*`이고
  리눅스 이름은 static inline이나 매크로라서 링크에서 Ditto 기호와 부딪히거나
  Ditto의 weak 기호를 덮을 수 없습니다(`make check-linuxkpi`가 확인).
- **다리**: `kernel/linux/bridge.c`만 Ditto 헤더를 보고 `lkpi_os_*`
  (`include/lkpi/os.h`)를 줍니다. 메모리, 잠들기와 깨우기, kthread, ktimer·hrtimer,
  시계, 출력, 난수.
- `struct task_struct`는 Ditto 태스크마다 처음 물을 때 만드는 작은 구조
  (`include/lkpi/task.h`: pid, comm, stack, flags; mm은 4단계까지 NULL)이고,
  태스크가 없어질 때 같이 풀립니다(`struct task`의 `lkpi` 칸, `put_task`).
  NVIDIA가 `current->comm`, `thread->stack`을 직접 읽기 때문입니다.

### 들어 있는 것

| 묶음 | 헤더 | 구현 |
|---|---|---|
| 형·컴파일러 | `types.h`(u8~u64, `__le`/`__be`, `atomic_t`), `compiler.h`(`likely`, `__iomem`·`__user` 등은 빈 표시, `READ_ONCE`/`WRITE_ONCE`, `barrier`), `container_of`, `BUILD_BUG_ON`, `kconfig.h`·`generated/autoconf.h` | |
| 목록 | `list.h`(`_safe`·`_reverse`·`_continue`·`cut`·`splice` 형태), hlist, `rculist.h`, `hashtable.h`, `rbtree.h` | `rbtree.c` (CLRS 13장, 리눅스의 노드 모양) |
| 비트 | `bitops.h`(원자적 `set_bit`/`test_and_set_bit`와 `__` 형태, `ffs`/`fls`/`hweight`), `find.h`, `bitmap.h`, `log2.h`, `hash.h` | `lib.c` |
| 원자 | `atomic.h`(`atomic_t`/`atomic64_t`/`atomic_long_t`, `cmpxchg`/`xchg`, 장벽), `refcount.h`(넘치면 포화하고 경고), `kref.h` | |
| 오류·출력 | `errno.h`, `err.h`(`ERR_PTR`…), `printk.h`(`pr_*`, `KERN_*` 머리를 떼고 Ditto 기록으로), `dev_printk.h`, `bug.h`(`BUG`은 panic, `WARN`은 경고와 역추적) | `lib.c` |
| 문자열·수 | `string.h`(`strscpy`, `strsep`, `kstrdup`…), `ctype.h`, `kstrtox.h`(`kstrtoint`…), `minmax.h`, `math64.h`(`do_div`), `overflow.h`, `byteorder.h`, `random.h` | `lib.c` |
| 모듈 | `module.h`(`MODULE_*`·`EXPORT_SYMBOL`은 빈 매크로, `module_init(fn)`은 `lkpi_module_init_fn()`), `moduleparam.h` | 매개변수는 `lkpi_param` 구역에 기록, `lkpi_param_set("nvidia", "NVreg_…", "1")`로 바꿈(5단계에서 커널 명령줄의 `nvidia.NVreg_…`) |
| 잠금 | `spinlock.h`(`spinlock_t`, `raw_spinlock_t`, `rwlock_t`, `_irqsave`·`_bh`; 잡고 있으면 `in_atomic()`), `mutex.h`, `rwsem.h`(기다리는 쓰기가 새 읽기를 막음), `semaphore.h`(`down_timeout`) | `sync.c` |
| 기다림 | `wait.h`(대기 큐, 배타적 대기, `wait_event`·`_timeout`·`_interruptible`·`_killable`·`_lock_irq`), `completion.h` | `sync.c` |
| RCU | `rcupdate.h`(`rcu_read_lock`, `synchronize_rcu`, `call_rcu`, `kfree_rcu`, `rcu_barrier`) | `rcu.c`: 두 단계 읽기 수(SRCU처럼 두 번 뒤집기). Ditto 커널은 선점하지 않으므로 읽는 쪽은 CPU를 떠나지 않음 |
| 스레드 | `kthread.h`(`kthread_run`/`_create_on_node`/`_stop`/`_should_stop`), `sched.h`(`current`, `set_current_state`, `schedule_timeout`, `wake_up_process`) | `kthread.c` |
| 지연 작업 | `workqueue.h`(`alloc_workqueue`, `alloc_ordered_workqueue`, `system_wq`…, `queue_work`, `flush_work`, `cancel_work_sync`, `delayed_work`, `mod_delayed_work`, `flush_workqueue`, `drain_workqueue`) | `workqueue.c`: 순서 큐는 일꾼 하나, 아니면 넷. 같은 항목이 둘에서 동시에 돌지 않음. `system_wq`는 처음 쓸 때 만듦 |
| 시간 | `jiffies.h`(HZ 250, Ditto의 `jiffies`), `ktime.h`, `timekeeping.h`, `timer.h`(`timer_setup`/`mod_timer`/`timer_delete_sync`/`timer_shutdown`), `hrtimer.h`(`hrtimer_setup`과 옛 `hrtimer_init`, `HRTIMER_RESTART`, `hrtimer_forward`), `delay.h`(`udelay`, `mdelay`, `msleep`, `usleep_range`) | `timer.c`: 콜백은 타이머 인터럽트에서(softirq/hardirq로 셈) |
| 메모리 | `slab.h`(`kmalloc`/`kzalloc`/`kcalloc`/`krealloc`/`kfree` + gfp, `kvmalloc`, `kmem_cache_*`), `vmalloc.h`, `gfp.h`(`alloc_pages`, `__get_free_pages`, `free_pages`), `asm/page.h`(`page_address`, `virt_to_phys`, `get_order`), `mm.h`(페이지 쪽만) | `mem.c`: `kvmalloc`은 128 KB까지 kmalloc. `kmem_cache`는 풀린 것을 64개까지 다시 씀, 생성자, 정렬, `SLAB_TYPESAFE_BY_RCU` |

### 시험

`make check`(ktest)에 28개: 목록·hlist·RCU 목록, 비트맵·비트 연산, 원자·
refcount·kref, 문자열·수 읽기, 도우미 매크로·jiffies·ktime, 모듈 매개변수,
printk, rbtree(규칙 검사기로 600개 넣고 빼기), 난수·해시표, kmalloc 무리,
kvmalloc·vmalloc, kmem_cache(재사용·생성자·256 정렬·객체가 남은 채 destroy),
페이지 할당과 주소 변환, 스핀락·rwlock·뮤텍스·rwsem·세마포어를 kthread 4개로
다투게, `wait_event_timeout`(시간 넘김, 먼저 깨움), completion(`complete_all`),
RCU 유예 기간(읽는 쪽이 끝나야 `synchronize_rcu`가 돌아옴, `call_rcu`,
`kfree_rcu`), `kthread_stop`, 워크큐(순서, flush, 도는 중 cancel_sync, 미리
cancel, 스스로 다시 넣기, drain), 지연 작업(이르지 않게, cancel, `mod_delayed_work`,
`flush_delayed_work`), `timer_list`(콜백에서 다시 걸기, shutdown), `hrtimer`(주기),
잠들기 시간. `make check CPUS=4`로도 돕니다.

`make check-linuxkpi`: 리눅스 쪽 오브젝트가 `lkpi_*` 밖의 기호를 정의하지 않는지,
모든 헤더가 홀로 컴파일되는지.

### NVIDIA conftest 답

`kernel/linux/nvidia/conftest/{headers,functions,generic,macros,symbols,types,patches}.h`:
NVIDIA의 `common/inc/conftest.h`가 읽는 파일들을, `conftest.sh`를 돌리지 않고
고정한 것입니다. `conftest.sh`, `header-presence-tests.mk`, `*.Kbuild` 목록에서
읽은 시험 268개가 만드는 정의 354개를 모두 적었고(빠진 것이 있으면
`-Werror=undef`로 드러남), "Ditto라는 리눅스 판"은 6.12(`linux/version.h`)입니다.

- 지금 답한 것(1단계에 있는 것): `ktime_get_raw_ts64`, `list_is_first`,
  `timer_delete_sync`, `hrtimer_setup`, `lockdep_register_key`, 헤더
  `generated/autoconf.h`·`utsrelease.h`·`linux/stdarg.h`, 없음으로
  `jiffies_to_timespec`(5.6에서 없어짐) 등 15개.
- 나머지 339개는 "없음"이고, 정할 단계를 무리마다 적어 두었습니다: 2단계(PCI) 11,
  3단계(DMA·메모리) 19, 4단계(장치 파일·mmap) 28, 5단계(procfs·ACPI) 7,
  6~7단계(modeset·DRM) 113, 8단계(UVM) 55, 노트북에 없는 것(Tegra 42,
  가상화·기밀 컴퓨팅 64).

### NVIDIA 글루 컴파일 시험

`make nvidia-glue NVSRC=<checkout>`(`tools/nvglue.sh`)는 `kernel-open/nvidia/*.c`를
NVIDIA의 Kbuild 플래그와 linuxkpi 헤더로 컴파일하고, 필요한 기호가 커널, 다른
글루 파일, (있으면) `nv-kernel.o`에 있는지 봅니다. 621.73.07:

- 컴파일되고 링크까지 되는 것 14개: `nv-kthread-q.c`(NVIDIA의 kthread 작업 큐:
  세마포어, 스핀락, completion, kthread, `vmalloc_to_page`), `libspdm_*.c` 13개
  (암호 래퍼; AD107은 쓰지 않음). `libspdm_internal_crypt_lib.c`는 컴파일되고
  `nv.c`의 `nv_printf`만 기다립니다.
- `common/inc` 헤더: `nv-time.h`, `nv-timer.h`, `nv-lock.h`, `nv-list-helpers.h`,
  `nv-kref.h`, `nv-kthread-q.h`, `nv-hash.h`가 컴파일됩니다.
- 나머지 47개는 모두 `nv-linux.h`를 거치는데, 그것이 다음 단계의 헤더를 부릅니다.
  처음 막히는 곳: `linux/pagemap.h` 38개, `linux/pci.h` 3개, `linux/fs.h` 2개,
  `linux/of.h`·`linux/i2c.h`·`linux/dma-buf.h`·`linux/backlight.h` 하나씩.
  `nv.c` 하나를 끝까지 따라가면 아직 없는 헤더가 41개입니다: 2단계 `pci.h`,
  `pci_regs.h`, `ioport.h`, `pm_runtime.h`, `cpu.h`; 3단계 `dma-mapping.h`,
  `scatterlist.h`, `highmem.h`, `memremap.h`, `memory.h`, `asm/pgtable.h`,
  `asm/tlbflush.h`, `asm/cache.h`, `sched/mm.h`; 4단계 `pagemap.h`, `file.h`,
  `fdtable.h`, `poll.h`, `cdev.h`, `asm/uaccess.h`, `utsname.h`; 5단계
  `firmware.h`, `efi.h`, `dmi.h`, `kmod.h`; 7단계 `dma-buf.h`, `fb.h`,
  `screen_info.h`, `console.h`, `sound/core.h`, `sound/hdaudio.h`; 이 밖에 nv.c가
  늘 부르지만 노트북 길에서는 빈 것으로 될 `cpufreq.h`, `reset.h`, `clk.h`,
  `clk-provider.h`, `gpio.h`, `gpio/driver.h`, `of_device.h`, `of_platform.h`,
  `platform_device.h`, `pm_domain.h`.

### 1단계에 남은 것

- `radix_tree`/`xarray`/`idr`: `nvidia`·`nvidia-modeset` 글루는 쓰지 않음.
  UVM(8단계)과 DRM(7단계)에서.
- per-CPU 변수(`DEFINE_PER_CPU`, `this_cpu_*`), `seqlock`, tasklet: NVIDIA
  글루는 쓰지 않음(tasklet 0번). 필요해지면.
- `printk`의 `%p` 확장(`%pS`, `%pe`, `%*ph`…): Ditto의 형식기에는 아직 없음.
  지금은 주소 뒤에 글자가 그대로 나옵니다.
- `TASK_KILLABLE`은 아무 신호에나 깨어남(Ditto가 치명적 신호를 따로 알리지 않음).
  커널 스레드에서는 차이가 없음.
- 스스로 끝난 kthread에 나중에 `kthread_stop`하는 것은 버그로 다룸(리눅스는
  `get_task_struct`를 쥐고 있으면 허용). NVIDIA는 그렇게 하지 않음.
- 실제 실행 시험: `nv-kthread-q.c`를 링크해 돌려 보는 것은 NVIDIA 소스를 빌드에
  넣는 5단계와 함께.

## 2단계: PCI와 인터럽트 (됨)

Ditto 커널의 PCI 층(`kernel/drivers/pci.c`, `kernel/include/kernel/pci.h`)을 넓히고,
그 위에 리눅스의 PCI 드라이버 인터페이스를 linuxkpi로 얹었습니다.

### Ditto 커널 쪽

- **ECAM**: ACPI MCFG가 있으면(q35, PCIe가 있는 모든 PC) 함수마다 4 KB 쪽 하나를
  매핑해 0x100 이상을 읽고 씁니다. 첫 256바이트는 예전처럼 포트 0xCF8/0xCFC라서
  이미 있던 드라이버가 보는 것은 그대로입니다. 함수마다 ECAM과 포트로 읽은 ID를
  비교해 다르면 ECAM을 버립니다(거짓말하는 표). 4 KB는 PCI Express 능력이 있는
  함수에만(`cfg_size`, 리눅스와 같은 판단).
- 능력 목록과 확장 능력 목록 찾기(고리가 있어도 끝남), 8비트 쓰기.
- **BAR 크기 재기**: 열거할 때 모든 BAR와 확장 ROM을 잽니다(그동안 디코딩을 끔,
  호스트 브리지는 빼고). `pci_dev.res[]`에 시작·길이·종류(I/O, 메모리, 64비트,
  prefetch, ROM). 원래의 `bar[]` 값은 그대로 둡니다.
- 명령 레지스터 도우미(디코딩, 버스 마스터, INTx 끄기), PM 능력으로 D0~D3hot,
  PCIe FLR(설정을 저장하고 리셋 뒤 되돌림), `pci_save_state`/`pci_restore_state`
  (헤더 64바이트, PCIe 제어 레지스터, MSI/MSI-X 프로그래밍).
- **MSI·MSI-X**: `pci_intr_alloc(dev, min, max, 종류)`가 MSI-X, MSI, INTx 순으로
  되는 것을 고릅니다. MSI는 32개까지(정렬된 벡터 묶음, 장치가 되면 벡터마다 가림),
  MSI-X는 표와 PBA를 BAR에서 매핑하고 처리기가 붙을 때까지 항목을 가려 둡니다.
  메시지는 CPU 0의 APIC로 갑니다(APIC ID가 255를 넘으면 x2APIC 재매핑이 필요해서
  MSI를 쓰지 않음). 쓰는 동안 INTx를 끄고, `pci_intr_free`가 다시 켭니다.
  `irq.c`는 정렬된 벡터 묶음을 주고, 벡터의 처리기를 바꾸고 돌려받습니다.
- INTx 줄을 돌려받을 수 있게 됨(`pci_line_free`: 아무도 안 쓰는 줄은 가림), 줄의
  처리기 목록은 잠금 아래에서 돕니다. 드라이버가 함수로 짝을 고르고(`match`)
  등록을 풀 수 있음(`pci_unregister_driver`, `remove`).
- **nvme**가 MSI-X를 씁니다(컨트롤러에 있으면; 없으면 예전처럼 INTx). MSI-X에서는
  INTMS/INTMC를 건드리지 않습니다(규격). xhci는 그대로 INTx.

### linuxkpi 쪽

`include/linux/pci.h`, `pci_regs.h`(`uapi/linux/pci_regs.h`도), `pci_ids.h`,
`mod_devicetable.h`, `ioport.h`, `io.h`·`asm/io.h`, `interrupt.h`·`irqreturn.h`,
`pm.h`, `device.h`(드라이버, DMA 마스크 칸), 구현은 `pci.c`와 `irq.c`(리눅스 쪽),
`bridge.c`의 `lkpi_os_pci_*`·`lkpi_os_irq_*`·`lkpi_os_ioremap`.

- `struct pci_dev`는 Ditto 함수마다 처음 물을 때 만들고 영원히 둡니다(핫플러그가
  없으니 `pci_dev_put`은 풀지 않음). `struct pci_bus`는 버스 번호마다 하나, 그 버스로
  가는 브리지(`self`)는 2차 버스 번호로 찾습니다(`pci_upstream_bridge`).
- `pci_register_driver`는 Ditto의 짝짓기를 거칩니다: Ditto 드라이버가 가진 장치는
  리눅스 드라이버에 가지 않고, 그 반대도 같습니다. probe는 등록하는 쪽에서 돕니다.
- 설정 공간(`pci_read/write_config_*`, `pci_bus_*`, `pcie_capability_*`),
  `pci_find_(next_)(ext_)capability`, `pci_enable_device(_mem)`, `pci_set_master`,
  `pci_intx`, `pci_resource_*`, `pci_request/release_region(s)`와
  `request_mem_region`(겹침을 막는 짧은 목록), `pci_iomap`(I/O BAR는 포트 주소;
  `ioread32`류가 둘을 가름)·`pci_iomap_wc`·`pci_ioremap_bar`, `ioremap`·
  `ioremap_wc`·`ioremap_cache`·`ioremap_nocache`, `iounmap`(아무것도 안 함: Ditto의
  매핑은 영원함, 처음 매핑한 캐시 방식이 남음), `readl`/`writel`류와 `_relaxed`,
  `memcpy_fromio`, `pci_set_power_state`(D3cold는 D3hot으로), `pci_save/restore_state`,
  `pcie_flr`·`pcie_reset_flr`·`pci_reset_function`, `pci_get_device`·`pci_get_class`·
  `pci_get_domain_bus_and_slot`·`for_each_pci_dev`, `pci_set/get_drvdata`, `pci_name`.
- 인터럽트 번호: INTx는 펌웨어가 정한 줄(1~15, Ditto 드라이버와도 나눔), MSI·MSI-X는
  메시지마다 CPU 벡터(0x30~0xEF). `pci_alloc_irq_vectors`/`pci_irq_vector`/
  `pci_free_irq_vectors`, `pci_enable_msi`, `pci_enable_msix_range`(항목 번호는
  0, 1, 2… 차례여야 함), `request_irq`, `request_threaded_irq`(요청마다 커널 스레드,
  `IRQF_ONESHOT`이면 스레드가 끝날 때까지 가림), `free_irq`, `disable_irq`(겹쳐 쓸 수
  있고, 도는 처리기를 기다림)·`disable_irq_nosync`·`enable_irq`, `synchronize_irq`.
  가릴 수 없는 MSI가 꺼진 동안 오면 `enable_irq`에서 처리기를 부릅니다(리눅스처럼
  가장자리 인터럽트를 잃지 않음). 처리기는 잠금을 풀고 부르므로 제 인터럽트에
  `disable_irq_nosync`를 불러도 됩니다.
- conftest 답(2단계 11개): 있음으로 `pcie_reset_flr`, `pci_enable_atomic_ops_to_root`
  (언제나 -EINVAL: AtomicOps 길을 열지 않음), `pci_channel_state_t`,
  `pci_driver.driver_managed_dma`, `PCI_CLASS_MULTIMEDIA_HD_AUDIO`. 없음으로 Resizable
  BAR(`pci_rebar_get_possible_sizes`: 브리지 창을 다시 나누지 못함), `vga_tryget`
  (VGA 중재자 없음), `pci_resize_resource`의 6.17 인자, 내보낸 기호 시험 셋.

### 시험

- `make check-pci`: 모든 ktest를 q35(ECAM, PCIe 루트 포트 둘 뒤에 NVMe와 virtio-rng)와
  pc(포트 I/O만)에서, 둘 다 QEMU의 `edu` 장치와 함께 돌립니다. 장치가 없는
  `make check`에서는 이 시험들이 건너뛴다고 말하고 통과합니다.
- `kernel/test/test_pci.c`: 모든 함수의 설정 공간(포트와 ECAM이 같음, 끝 너머는
  모두 1), 능력 목록, 루트 포트의 확장 능력(AER, ACS, ECAM으로 쓰기), BAR 크기
  (2의 거듭제곱, 정렬, 재고 나서 BAR가 그대로, 64비트 NVMe BAR 0, VGA의 16 MB
  prefetch 프레임 버퍼와 ROM), NVMe가 MSI-X로 받는지(벡터에 인터럽트가 왔고 INTx는
  꺼짐), virtio-rng에서 MSI-X 받기·가리기·돌려주기와 INTx로 돌아가기, D3hot과
  D0, MSI-X를 켠 채로 FLR(BAR와 MSI-X가 남음).
- `kernel/linux/test/test_lkpi_pci.c`: `for_each_pci_dev`와 설정 공간, PCIe 능력,
  루트 포트 뒤 NVMe의 `pci_upstream_bridge`와 AER; 리눅스식 `edu` 드라이버를
  `pci_register_driver`로 probe(`pci_enable_device`, `pci_request_regions`,
  `pci_iomap`), BAR 0의 ID와 생존 레지스터, 계승 계산(폴링과 인터럽트), INTx 공유
  인터럽트, MSI 하나에 스레드 처리기, `disable_irq` 동안 온 MSI를 `enable_irq`에서
  받기, `pci_free_irq_vectors` 뒤 INTx로, `pci_unregister_driver`가 remove를 부르고
  영역을 돌려줌. DMA 엔진은 3단계에서(아래).
- `make check-nvme`가 NVMe를 MSI-X로 pc·q35·CPU 넷에서 돌립니다.

### NVIDIA 글루

`make nvidia-glue`: 62개 가운데 15개가 컴파일되고 링크됩니다(1단계의 14개와
`nv-pci-table.c`). `linux/pci.h`에서 막히던 `nv-pci.c`, `os-pci.c`, `nv-msi.c`는 이제
다른 파일처럼 4단계의 `linux/pagemap.h`에서 막힙니다. 다음 단계의 헤더를 빈 파일로
두고 이 셋과 `nv.c`를 끝까지 컴파일해 보면, 남은 오류에 PCI·인터럽트 것은 없고
(이 시험으로 `uapi/linux/pci_regs.h`, `iomem_resource`, `pci_dev.ats_enabled`,
`pci_stop_and_remove_bus_device`를 더함) 3~7단계(페이지 테이블 속성, `mm_struct`,
`vm_area_struct`, DMA, `remap_pfn_range`)와 SoC 쪽(GPIO, OF)뿐입니다.

### 2단계에 남은 것

- `pm_runtime.h`(5단계에서 `NV_PM_RUNTIME_AVAILABLE`과 함께), `cpu.h`.
- Resizable BAR(브리지 창을 다시 나누어야 함), SR-IOV, ATS, AER 처리기 부르기
  (`err_handler`는 기록만), VPD, `pci_map_rom`(ROM BAR 켜고 읽기: VBIOS는 노트북에서
  ACPI `_ROM`으로 오는 일이 많음).
- MSI를 CPU 0 말고 다른 CPU로 보내기(친화도), 인터럽트 재매핑(x2APIC ID > 255).
- `pci_enable_msix_range`에서 표의 아무 항목이나 고르기(지금은 0번부터 차례로).
- 다른 드라이버의 MSI 전환: xhci(QEMU의 qemu-xhci·NEC 둘 다 MSI-X가 있음),
  virtio(레거시 인터페이스는 MSI-X를 켜면 레지스터 자리가 바뀜), ahci, e1000.

## 3단계: DMA와 메모리 (됨)

IOMMU를 켜지 않으므로 DMA 주소는 물리 주소이고, x86의 캐시는 DMA와 결맞으므로
리눅스의 dma-direct를 그대로 흉내 냅니다. 메모리 쪽은 Ditto 커널에 직접 매핑의
캐시 방식 바꾸기, `vmap`, 사용자 페이지 고정(pin)을 더했습니다.

### Ditto 커널 쪽

- **마스크 아래 할당**: `alloc_pages_below(order, gfp, limit)`(`kernel/mm/pmm.c`).
  4 GiB 아래는 DMA32 구역에서, 그보다 좁은 마스크(QEMU `edu`는 28비트)는 빈
  블록 목록을 훑어 끝이 한계 아래인 블록의 앞쪽을 씁니다.
- **직접 매핑의 캐시 방식**: `kmap_set_cache()`(`kernel/mm/vmm.c`). 직접 매핑은
  1 GiB·2 MiB 쪽이라 바꿀 쪽을 4 KB 쪽까지 쪼개고(같은 속성으로), 모든 CPU의 TLB에서
  큰 쪽을 지운 다음 PAT 비트(PWT/PCD/PAT)를 바꾸고 다시 지우며, UC·WC로 바꿀 때는
  그 범위의 캐시 줄을 `clflush`로 내보냅니다. 이웃 쪽은 WB 그대로입니다.
- **커널 TLB 비우기**: `tlb_shootdown_kernel()`(`kernel/arch/x86_64/smp.c`). 커널
  반쪽은 모든 주소 공간이 나누므로 켜진 CPU 모두에게, 전역(G) 항목까지(`invlpg`,
  넓으면 CR4.PGE를 껐다 켬).
- **PAT**: 0 WB, 1 WC, 2 UC-, 3 UC(리눅스와 같음). 지금까지는 CPU 0만 PAT를 설정해
  다른 CPU에서는 1번이 WT였습니다(프레임 버퍼의 WC가 AP에서는 WT). 이제 AP도 켤 때
  설정합니다. MTRR은 펌웨어 그대로(RAM은 WB)이고 PAT가 그 위에서 정합니다.
- **`vmap_phys()`/`vunmap()`**: 주어진 프레임을 vmalloc 창에 원하는 속성으로.
  `vunmap`은 모든 CPU의 TLB에서 지웁니다(쪽이 주인에게 돌아가 다른 캐시 방식으로
  매핑될 수 있으므로).
- **고정(pin)**: `struct page`의 `pins`(참조 가운데 고정 수), `page_pin`/`page_unpin`.
  고정된 개인 쪽은 fork 때 자식이 바로 복사본을 받습니다(쓰기 시 복사로 나누면
  부모가 다음에 쓸 때 장치가 쓰는 쪽에서 떨어져 나감: 리눅스의
  `page_maybe_dma_pinned`와 같은 판단).

### linuxkpi 쪽

`linux/dma-mapping.h`, `dma-direction.h`, `dma-map-ops.h`(`get_dma_ops()`는 NULL),
`scatterlist.h`, `highmem.h`, `uaccess.h`, `asm/pgtable_types.h`, `asm/pgtable.h`,
`asm/set_memory.h`, `asm/cacheflush.h`, `asm/tlbflush.h`, `asm/uaccess.h`,
`vmalloc.h`의 `vmap`, `mm.h`의 GUP. 구현은 `dma.c`와 `mem.c`.

- 마스크: `dma_set_mask(_and_coherent)`, `dma_set_coherent_mask`(24비트 아래는
  -EIO), `dma_get_mask`, `dma_get_required_mask`, `dma_set/get_max_seg_size`
  (`pci_dev`에 `dma_parms`; 기본 64 KB).
- `dma_alloc_coherent`/`dma_free_coherent`/`_attrs`: 결맞는 마스크 아래의 통째 쪽,
  0으로 채움, WB.
- 스트리밍: `dma_map_single`/`page`/`resource`/`sg`/`sgtable`(`_attrs` 형태도)는
  물리 주소를 돌려주고, 마스크 밖이면 `DMA_MAPPING_ERROR`(되튐 버퍼 없음),
  `dma_unmap_*`은 아무것도 안 함, `dma_sync_*`는 장벽(장치에 줄 때 `sfence`, 받을 때
  `lfence`).
- scatterlist: 리눅스 모양(`page_link`의 SG_CHAIN·SG_END), `sg_alloc_table`(길어도
  배열 하나, kvmalloc), `sg_alloc_table_from_pages(_segment)`(물리적으로 이어진 쪽을
  한 항목으로, 세그먼트 한계), `sg_chain`, `sg_next`, `for_each_sg`,
  `for_each_sgtable_(dma_)sg/page`, `sg_dma_page_iter`, `sg_copy_*`, `sg_init_one`.
- 캐시 방식: `set_memory_uc/wc/wb`, `set_pages_uc/wc/wb`,
  `set_pages_array_uc/wc/wb`(여러 쪽에 TLB 비우기 한 번). `set_memory_uc`는 UC
  (리눅스는 UC-지만 RAM에서는 같음). `set_memory_encrypted/decrypted`는 할 일 없음.
- `vmap(pages, n, flags, prot)`/`vunmap`, `pgprot_t`와 `PAGE_KERNEL*`,
  `pgprot_writecombine`(PAT 1), `pgprot_noncached`(UC-, 리눅스처럼). PAT 비트(4~7번)를
  쓰는 보호는 Ditto의 4~7번이 리눅스와 달라 UC로 바꿉니다.
- `kmap`류는 직접 매핑(x86-64에는 high memory가 없음), `flush_cache_all`은 리눅스
  x86처럼 아무것도 안 함, `clflush_cache_range`, `flush_tlb_kernel_range`.
- 사용자 쪽: `get_user_pages(_fast/_unlocked)`, `pin_user_pages(_fast/_unlocked)`,
  `unpin_user_page(s)(_dirty_lock)`, `FOLL_*`. 없는 쪽은 채워 넣고(쓰기면 쓰기 시
  복사를 끊고), 매핑이 없거나 권한이 없거나 장치 메모리(`struct page` 없음)면
  -EFAULT, 중간에 구멍이 있으면 거기까지의 수. 고정한 쪽은 munmap 뒤에도 풀 때까지
  남습니다. `copy_to_user`/`copy_from_user`/`clear_user`/`get_user`/`put_user`
  (Ditto의 것, 리눅스처럼 복사 못 한 바이트 수).
- conftest 답(3단계 19개와 고정 몇 개): 있음으로 `set_memory_uc`,
  `set_pages_uc`, `set_pages_array_uc`, `flush_cache_all`, `ioremap_cache`,
  `ioremap_wc`, `for_each_sgtable_dma_page`, `sg_dma_page_iter`, 헤더
  `asm/set_memory.h`·`asm/pgtable_types.h`·`linux/dma-map-ops.h`, `pin_user_pages`·
  `pin_user_pages_remote`(6.5 뒤 인자), `FOLL_LONGTERM`, `mm_struct.mmap_lock`. 없음으로
  `set_memory_array_uc`(리눅스에서 없어짐), `phys_to_dma`(6.12에서는
  `dma-direct.h`에만; NVIDIA의 대신 길도 같은 항등), `dma_map_ops.map_phys`(6.12는
  `map_resource`), `__vmalloc`의 pgprot 인자(5.8에서 없어짐), `linux/dma-direct.h`
  (UVM만), `linux/pfn_t.h`(nvidia-drm만), 기호 `dma_iova_try_alloc`·`vmap_pfn`·
  swiotlb 둘.

### 시험

- `kernel/linux/test/test_lkpi_dma.c`(`make check`): 마스크(24비트 아래 거절, 마스크가
  없는 장치), 64·32·30·28비트 마스크 아래의 결맞는 메모리(크기 넷, 0으로 채워짐,
  주소 = 물리 주소, 28비트 아래에 32개 한꺼번에), 스트리밍 매핑과 마스크 밖 거절
  (넘치는 범위, 4 GiB 걸침, 끝에서 넘침), 흩어진 쪽 16개의 sg 표와 그 DMA 주소·
  DMA 쪽 반복자, 이어진 쪽 묶기와 오프셋·짧은 끝, 세그먼트 한계, 5000항목 표,
  손으로 이은 배열(`sg_chain`), `sg_copy_*`.
- `test_lkpi_cache.c`: kmalloc·커널 이미지는 WB, 8쪽 가운데 4쪽을 WC→UC→WB로
  (항목의 PAT 비트와 CPU의 PAT가 주는 메모리 형을 둘 다 보고, 양옆은 WB 그대로,
  내용 유지), 흩어진 쪽에 `set_pages_array_*`, `vmap`을 WB·WC(`pgprot_writecombine`:
  PAT 1번, NX)·UC-로, `vunmap` 뒤 매핑 없음.
- `test_lkpi_pin.c`: 쪽 참조 수, 시험용 주소 공간에서 `pin_user_pages`(아직 안 만진
  쪽도 채움, 참조 = 매핑 + 고정, 커널과 프로세스가 같은 메모리), 정렬 안 된 시작,
  고정한 채 munmap(풀 때까지 남음), 거절(구멍, 구멍에서 짧게, 읽기 전용에 쓰기,
  커널 주소, 주소 끝 넘침, 장치 메모리, `pages` 없는 pin, `mm_struct` 없는 remote),
  고정한 채 fork(부모가 고정된 쪽을 지키고 자식은 복사본; 고정 안 된 쪽은 여전히
  쓰기 시 복사). 고정 복사를 끄면 이 시험이 실패하는 것을 확인함.
- `test_lkpi_pci.c`의 `edu`: 28비트 마스크로 `dma_alloc_coherent`, RAM→edu 버퍼→RAM을
  DMA 엔진으로 옮기고 MSI로 끝을 받아 내용 비교, kmalloc 버퍼의 스트리밍 매핑(5 GiB에서는
  마스크 밖이라 거절됨을 확인)과 결맞는 버퍼 안의 스트리밍 매핑으로 DMA.
- `make check-pci`의 q35는 이제 5 GiB(4 GiB 위에 RAM이 있어 32비트 마스크가 실제로
  다른 쪽을 고름: kmalloc은 4 GiB 위, 결맞는 메모리는 아래). `make check CPUS=4`에서도
  돎(직접 매핑 바꾸기와 vunmap의 TLB 비우기가 다른 CPU로 감).

### NVIDIA 글루

`make nvidia-glue`: 62개 가운데 15개(그대로). 막히는 첫 헤더가 이제 모두 4단계 이후
것입니다(`linux/pagemap.h` 40개, `linux/fs.h` 2개, `of.h`·`i2c.h`·`dma-buf.h`·
`backlight.h` 하나씩). 없는 헤더를 빈 파일로 두고 `nv-dma.c`, `nv-vm.c`,
`os-mlock.c`, `nv.c`, `nv-mmap.c`, `os-interface.c`, `nv-pci.c`, `nv-msi.c`,
`os-pci.c`를 끝까지 컴파일해 보면 DMA·scatterlist·캐시 방식·`pgprot`·고정에서 나는
오류는 없고(이 시험으로 `cachemode2protval`, `__PAGE_KERNEL_NOCACHE`, `NODE_DATA`와
구역, `node_state`, `get_num_physpages`, `pci_bus_address`, `linux/iommu.h`,
`mmap_lock`을 더함), 남은 것은 4단계(`vm_area_struct`, `struct file`/`inode`,
`vm_flags_t`, `VM_FAULT_*`, `remap_pfn_range`, `find_vma_intersection`,
`mmgrab`/`mmdrop`, `rss_stat`), 5단계(`notifier_block`), SoC(GPIO, OF)와 아래의
남은 것입니다. `nv-dma.c`는 27개 모두 4단계 이후의 것입니다.

### 3단계에 남은 것

- `vmap_pfn`(기밀 컴퓨팅만 씀), DMA 풀(`dma_pool_*`: 글루가 쓰지 않음),
  `linux/memremap.h`(`memremap`), `linux/memory.h`(메모리 핫플러그 알림),
  `linux/sched/mm.h`(`mmgrab`·`memalloc_*`), `asm/cache.h`, `clear_page`.
- 축소기(`shrinker`): 6.12에는 `shrinker_alloc`(conftest `NV_SHRINKER_ALLOC_PRESENT`,
  8단계 무리)인데, Ditto에는 메모리 회수가 없어 부를 일이 없음. `nv-vm.c`의 쪽 풀이
  씀.
- 직접 매핑은 쪼갠 채로 남음(WB로 돌아가도 큰 쪽으로 다시 합치지 않음, 리눅스도
  바로는 안 함). 같은 쪽을 다른 캐시 방식으로 두 번 매핑하는 것을 막지 않음(리눅스의
  PAT memtype 기록 없음): 드라이버가 `set_pages_array_*`로 먼저 맞춰야 함.
- 고정: 읽기로 고정한 쓰기 시 복사 쪽은 fork 뒤 쓰면 갈라질 수 있음(쓰기 고정은
  고정할 때 복사를 끊으므로 괜찮음), `FOLL_FORCE`는 무시, 디버거 쓰기(`own_page`)는
  고정된 개인 쪽도 바꿔 끼움. `_remote` 형태와 `current->mm`은 4단계의
  `mm_struct`와 함께.
- 다른 CPU의 PAT가 같은지 보는 시험은 없음(AP 시작 코드에서 설정만 함).

## 4단계: 장치 파일과 mmap (됨)

리눅스 드라이버의 문자 장치가 Ditto의 문자 장치가 되고, 그 파일의 mmap이 Ditto의
VMA가 됩니다. 매핑을 드라이버가 채우고 다시 거둘 수 있게 Ditto 커널의 가상 메모리에
"장치 매핑"을 더했습니다.

### Ditto 커널 쪽

- **장치 매핑** (`kernel/mm/vm.c`, `kernel/include/kernel/vm.h`): `file_ops.mmap`이
  있는 파일(linuxkpi의 문자 장치)의 mmap은 `VM_DEVICE` VMA가 되고, 공유든 개인이든
  늘 공유로 다룹니다. 드라이버가 mmap 때나 폴트 콜백에서 `vma_insert_frame`(쪽은
  참조를 잡고, 장치 메모리는 `struct page` 없이, 캐시 비트와 읽기 전용 지정)으로 채우고
  `vma_zap`으로 거둡니다. 콜백(`vma_ops`): `fault`(0이면 끝 또는 다시 시도, `-EIO`는
  SIGBUS), `open`(나뉜 윗부분, fork의 자식 쪽; 실패하면 나누기·fork가 실패), `close`
  (munmap, exit, execve; 쪽을 거둔 뒤).
- **잠금**: 드라이버는 `mm->lock` 아래에서 도는 폴트 콜백에서 제 잠금을 잡고, 같은
  잠금을 쥔 채 매핑을 거둡니다(`unmap_mapping_range`). 그래서 `vma_insert_frame`과
  `vma_zap`은 `mm->lock`을 잡지 않습니다. 둘 다 잠들지 않고, 커널 잠금(BKL) 덕에
  vm.c의 나머지와 겹치지 않습니다(vm.c는 페이지 표 항목을 읽고 바꾸는 사이에 잠들지
  않음). VMA와 그 페이지 표는 `close`가 불릴 때까지 남습니다.
- 그 밖: `VM_DONTCOPY`(fork의 자식에는 구멍), `VM_IO`(`get_user_pages`가 -EFAULT),
  `VM_NOMAYWRITE`(mprotect로 쓰기 가능해지지 않음), 장치 매핑은 mremap으로 옮기거나
  늘이지 못함(-EINVAL, -EFAULT: 리눅스의 `VM_DONTEXPAND`), mprotect가 장치 매핑의 캐시
  비트를 지킴, 폴트가 SIGBUS를 내면 `BUS_ADRERR`. 주소 공간이 없어질 때 linuxkpi의
  `mm_struct`를 먼저 놓습니다(`lkpi_os_mm_gone`). `chrdev_unregister`, 예약한
  파일 서술자를 바꿔 끼우는 `fd_replace`.

### linuxkpi 쪽

`linux/fs.h`, `cdev.h`, `poll.h`, `file.h`, `fdtable.h`, `pagemap.h`, `notifier.h`,
`sched/mm.h`, `utsname.h`, `ioctl.h`, `capability.h`, `kdev_t.h`, `fcntl.h`, `stat.h`,
`mm.h`·`mm_types.h`의 매핑 쪽. 구현은 `fs.c`(장치 번호, 파일, poll, 장치 노드)와
`vma.c`(주소 공간과 매핑), 알림 사슬은 `lib.c`.

- **장치 번호**: 리눅스의 인코딩(부 번호 20비트)이지만 Ditto의 부 번호가 8비트라서
  0~255. `register_chrdev_region`·`alloc_chrdev_region`(빈 주 번호를 254에서
  234로 내려가며)·`unregister_chrdev_region`, `cdev_init`/`cdev_alloc`/`cdev_add`/
  `cdev_del`(연 파일은 그대로 동작), `register_chrdev`(모든 부 번호에 cdev 하나).
  주 번호는 그 위의 첫 영역과 함께 Ditto에 등록되고 마지막 영역과 함께 풀립니다.
- **파일**: 열 때마다 `struct file`(`f_op`, `private_data`, `f_flags`, `f_mode`,
  `f_pos`, `f_mapping`), Ditto 아이노드마다 `struct inode` 하나(`i_rdev`,
  `i_private`, `i_mapping`)를 그 파일들이 나눔. Ditto 파일이 주인이라 마지막
  서술자와 마지막 매핑이 없어질 때 `release`가 불립니다. read/write(사용자 버퍼만),
  llseek(`default_llseek`, `noop_llseek`; 없으면 -ESPIPE), `unlocked_ioctl`과 i386
  프로그램의 `compat_ioctl`, poll, mmap. `simple_open`, `nonseekable_open`,
  `iminor`/`imajor`, `file_inode`.
- **poll**: 드라이버의 `poll_wait`가 대기 큐마다 파일당 한 항목을 걸고(파일을 풀 때,
  드라이버의 `release` 전에 뗌), 그 항목이 Ditto의 poll·select·epoll을 깨웁니다.
- **장치 노드**: `class_create`, `device_create`(udev처럼 `/dev/NAME`, 0600 또는
  클래스의 `devnode`가 정한 권한), `device_destroy`. sysfs는 없음. 노드를 만들지 않는 드라이버를 위한
  규칙(`lkpi/devnode.h`, 6단계 뒤의 안정화: 아래 "`/dev/nvidia*` 장치 노드")도.
- **서술자**: `fget`(linuxkpi 장치의 파일만; 다른 파일은 없는 서술자처럼 NULL),
  `fput`, `get_file`, `get_unused_fd_flags`(자리표 파일로 예약), `fd_install`,
  `put_unused_fd`, `close_fd`. `current->files`는 있는지만 봄.
- **주소 공간**: Ditto 주소 공간마다 `mm_struct` 하나(처음 물을 때 만들고, 주소 공간이
  없어질 때 놓음). `current->mm`은 태스크의 지금 주소 공간을 따라갑니다(execve).
  `mmgrab`/`mmdrop`은 구조를, `mmget`/`mmget_not_zero`/`mmput`은 주소 공간을
  붙잡음. `mmap_lock`은 3단계처럼 linuxkpi 것이고, `rss_stat`은 세기만 함.
- **매핑**: 장치 파일의 mmap이 `vm_area_struct`를 만들어(`vm_start`/`vm_end`/
  `vm_pgoff`/`vm_flags`/`vm_page_prot`/`vm_file`/`vm_private_data`/`vm_ops`/`vm_mm`)
  드라이버의 mmap을 부르고, 파일의 `f_mapping`(NVIDIA는 파일마다 제 것)의 `i_mmap`
  목록에 넣습니다. 그 뒤 나누기·fork는 `vm_ops->open`, munmap·exit는
  `vm_ops->close`(목록에서 먼저 뺌), 폴트는 `vm_ops->fault`(여러 쪽을 넣고
  `VM_FAULT_NOPAGE`, 또는 `vmf->page`로 쪽 하나). `vm_flags_set`/`clear`/`mod`/
  `reset`(6.3의 const `vm_flags`), `remap_pfn_range`·`io_remap_pfn_range`
  (`VM_IO|VM_PFNMAP|VM_DONTEXPAND|VM_DONTDUMP`), `vmf_insert_pfn`·
  `vmf_insert_pfn_prot`·`vm_insert_page`·`vmf_insert_page`·`vm_map_pages`. 보호의
  캐시 비트는 Ditto의 PAT와 같은 뜻이라 그대로 씀(`pgprot_writecombine` = WC,
  `pgprot_noncached` = UC-; PAT 비트는 UC로). 드라이버가 `VM_WRITE`를 지우면 쪽이
  읽기 전용이 되고, `VM_MAYWRITE`를 지우면 mprotect로도 쓸 수 없음.
- **매핑 거두기**: `unmap_mapping_range`/`unmap_mapping_pages`는 그 address_space의
  `i_mmap`을 돌며 범위에 든 쪽을 모든 프로세스(fork의 자식도)에서 거둡니다.
  `i_mmap_rwsem`만 잡으므로 드라이버가 제 잠금을 쥔 채 불러도 됩니다. 다음 접근은 다시
  드라이버의 폴트로 가서 쪽이 돌아오거나 SIGBUS. `zap_vma_ptes`도.
- `find_vma`/`find_vma_intersection`/`vma_lookup`: 장치 매핑은 진짜
  `vm_area_struct`, 다른 VMA는 `mm_struct`에 하나 둔 설명(다음 `find_vma`까지
  유효). 알림 사슬(blocking·atomic·raw, 우선순위 순, `NOTIFY_STOP_MASK`), `clear_page`,
  `capable`(Ditto의 root), `task_lock`(할 일 없음), `init_utsname`, `pagemap.h`(쪽
  캐시가 없어 잠금 함수는 빈 것). `mutex_destroy` 순서 문제는 `linux/mmzone.h`가
  `notifier.h`를, `fs.h`가 `mutex.h`를 부르게 해서 풀림(nv-linux.h는 `mutex.h`를
  쓴 뒤에 부름).
- conftest 답(4단계): 있음으로 `vm_flags_set`, `vmf_insert_pfn(_prot)`, `vm_fault_t`,
  `class_create(name)`, `devnode`의 const 인자, 내보낸 `close_fd`. 없음으로
  `vmf_insert_mixed`(pfn_t, 7단계), `follow_pte`·`follow_pfn`(6.12에 없음),
  `follow_pfnmap_start`, eventfd, `PIDTYPE_TGID`(pid는 5단계), 6.12보다 새것.

### 시험

- `kernel/linux/test/test_lkpi_cdev.c`(`make check`): 부 번호 넷인 리눅스식 드라이버를
  `alloc_chrdev_region`·`cdev_add`·`device_create`로 만들고 Ditto의 VFS로 열기
  (같은 노드의 파일이 아이노드를 나눔), read·write·llseek·ioctl, 읽기 전용 파일에
  쓰기 거절, 드라이버의 `copy_to_user` 실패, poll(준비 안 됨, 커널 스레드가 리눅스
  대기 큐를 깨우면 시간 안에 깨어남, 파일을 닫으면 항목이 떨어짐), `current->mm`과
  `mmgrab`·`mmget_not_zero`·`find_vma`. 매핑: `remap_pfn_range`(바로 있음, WB, 드라이버의
  쪽, `VM_IO`라 `get_user_pages` 거절), 가운데 구멍(나누기 둘과 close 하나, 나뉜
  `vm_area_struct`의 범위와 `vm_pgoff`), 장치보다 긴 mmap 거절, 폴트로
  `vmf_insert_pfn`(WC 비트, 한 번의 폴트에 모든 쪽), fork(자식 쪽도 드라이버 것),
  거두기(부모와 자식 모두에서 없어지고 폴트는 -EIO = SIGBUS, 커널의 접근은 -EFAULT),
  다시 허락하면 돌아옴, 범위 일부만 거두기, 매핑이 남은 동안 파일이 풀리지 않음,
  `VM_DONTCOPY`(자식에 구멍), 읽기 전용 매핑에 쓰기 폴트, `vm_insert_page`(참조 수),
  open·close 수가 맞음, `device_destroy` 뒤 노드 없음, 주 번호가 다시 빔;
  `register_chrdev(0)`(부 번호 200, 메서드 없는 파일의 ioctl·poll·llseek), 알림 사슬.
- `test_lkpi_pci.c`의 `lkpi_pci_edu_mmap`(`make check-pci`): edu의 BAR 0을
  `io_remap_pfn_range`로 UC-(PCD)와 WC(PWT)로 매핑해 항목의 비트와 물리 주소, BAR 밖은
  거절, 결맞는 DMA 메모리를 폴트로 매핑해 "프로세스"가 쓴 것을 DMA 엔진이 edu 버퍼로
  옮기고 둘째 쪽으로 되돌려 매핑으로 읽기, `VM_DONTCOPY`.
- 바꾸는 시험으로 확인: `unmap_mapping_range`를 빈 함수로 만들면 거두기 시험 9개가
  실패함.
- **사용자 프로그램으로**(`make check-pci`의 마지막 부팅, 6단계 뒤에 더함): `lkpi_testdev`를
  명령줄에 주면 시험용 리눅스식 드라이버(`kernel/linux/test/lkpi_testdev.c`)가 edu에 붙어
  `/dev/lkpi-mmap`을 만들고, 그 mmap은 BAR 0을 폴트 메서드(`vmf_insert_pfn`, UC)로 채웁니다.
  `user/tests/lkpi_mmap.c`가 진짜 프로세스에서 매핑하고 edu의 레지스터를 4바이트로 읽고
  씀(식별 값, liveness의 반전, 팩토리얼 5 = 120; 쪽 하나에 폴트 한 번), 드라이버가 ioctl로
  매핑을 거두면(`unmap_mapping_range`, 그 뒤 폴트는 `VM_FAULT_SIGBUS`) 다음 접근이 SIGBUS
  (`BUS_ADRERR`, 만진 주소), fork한 자식도 같고, 처리기가 없으면 SIGBUS로 죽음, 다시 허락하면
  폴트로 돌아옴, BAR보다 긴 mmap은 `EINVAL`. 다른 부팅(`make test`)에서는 장치가 없어 건너뜀.
  `unmap_mapping_range`를 빈 함수로 만들면 이 시험의 SIGBUS 검사 일곱이 실패함.

### NVIDIA 글루

`make nvidia-glue`: 62개 가운데 15개(그대로). 막히는 첫 헤더가 이제 거의 모두 5단계의
`linux/kmod.h`(41개)이고, 나머지는 `of.h`·`i2c.h`·`dma-buf.h`·`backlight.h` 하나씩.
`nvlink_caps.c`는 이제 컴파일되고 `nv-caps.c`의 기호만 기다립니다. 없는 헤더를 빈
파일로 두고 끝까지 컴파일해 보면 `nv-mmap.c`, `os-mlock.c`, `nv-dma.c`,
`nv-usermap.c`, `os-usermap.c`, `nv-msi.c`, `os-pci.c`에 남은 오류는 `nv-linux.h`의
SoC 도움 함수(GPIO·OF, 파일마다 11개)뿐이고, 남은 것은 5단계 이후입니다: `nv.c`
(`request_firmware`, DMI, `iterate_fd`, `native_cpuid`, `bitmap_clear`), `nv-vm.c`
(축소기), `nv-pci.c`(`pm_vt_switch_*`, `iommu_group`, `PROBE_FORCE_SYNCHRONOUS`),
`os-interface.c`(`seq_file`, `sscanf`, `filp_open`, `memory_notify`, cgroup, pid),
`nv-caps.c`(procfs, `linux/syscalls.h`가 주는 `cdev.h`, `task->fs`/`cred`).

### 4단계에 남은 것

- `vm_operations`의 `access`(ptrace·`/proc/PID/mem`으로 장치 매핑 읽기), `may_split`,
  `mremap`, `pfn_mkwrite`/`page_mkwrite`: 부르지 않음. 장치 매핑은 옮기거나 늘이지 못함.
- `MAP_PRIVATE` 장치 매핑도 공유로 다룸(리눅스는 쓰기 시 복사).
- 쓰기 가능한 매핑에 읽기 전용으로 넣은 쪽을 mprotect가 다시 쓰기 가능하게 만듦.
- `fget`은 linuxkpi 장치의 파일만(eventfd, dma-buf, 다른 드라이버 파일은 7단계 이후).
  `anon_inode_getfile`, `follow_pfnmap_start`(사용자 메모리가 다른 장치의 PFN 매핑일
  때), `vmf_insert_mixed`, sysfs.
- poll 항목은 파일을 닫을 때까지 남음: 드라이버가 파일보다 먼저 대기 큐를 풀면 안 됨.
- `find_vma`가 장치 매핑이 아닌 VMA에 주는 설명은 `mm_struct`마다 하나라서 둘을 동시에
  쥘 수 없음. `mmap_lock`은 Ditto의 mmap·munmap을 막지 않음.

## 5단계: 펌웨어, procfs, 링크 (됨)

`kernel-open/nvidia`의 62개 파일이 **모두** linuxkpi 헤더로 컴파일되고, 서로와
`nv-kernel.o`, 커널을 합쳐 빠진 기호 없이 링크됩니다. `make kernel NVIDIA=1`이 그것을
넣은 커널을 **따로** 만듭니다(`build/ditto-nvidia.elf`, `.bin`, 약 22 MB). 기본 커널
(`build/ditto.elf`)에는 NVIDIA 코드가 없고, 늘어난 것은 linuxkpi의 새 함수와 "링크된
리눅스 드라이버가 있으면 부르기" 한 줄(`lkpi_drivers_init`, 약한 기호라 기본 커널에서는
아무것도 안 함)뿐입니다.

```
$ make kernel NVIDIA=1 NVSRC=../nvsrc
nvglue: 621.73.07: 62 of 62 files of kernel-open/nvidia compile and link against the linuxkpi
  LD       build/nvidia/glue.o
  LD       build/ditto-nvidia.elf
$ make check-nvidia NVSRC=../nvsrc
NVRM: No NVIDIA GPU found.
nvidia: module init returned -19 (no NVIDIA GPU, or it failed)
NVRM version: NVIDIA UNIX Open Kernel Module for x86_64  621.73.07  Release Build  (Ditto)
ktest: lkpi_nvidia                      ok
```

### 더한 것

- **Ditto 커널**: `/proc`에 실행 중 더하는 항목(`kernel/include/kernel/procdyn.h`,
  `procfs.c`): 128개까지, 디렉터리와 읽기 전용 파일, 파일의 글은 열 때 만듦(다른
  `/proc` 파일처럼). 지우면 아래 것도 같이 지우고, 도는 show가 끝날 때까지 기다리므로
  드라이버가 그 뒤 데이터를 풀어도 됩니다.
- **다리**(`bridge.c`): 커널이 직접 여는 파일(`lkpi_os_kfile_*`: VFS의 `vfs_open`,
  `vfs_pread`/`vfs_pwrite`), `iterate_fd`(서술자 표의 linuxkpi 장치 파일을 표의 잠금
  아래에서), `/proc` 항목, SMBIOS(옛 BIOS의 0xF0000~0xFFFFF 진입점 `_SM3_`/`_SM_`에서
  형 0·1·2·3의 문자열과 섀시 종류), 태스크의 uid/gid, 남은 쪽 수, 커널 명령줄.
- **linuxkpi** (`kfile.c`, `lib.c`, 헤더):
  - `linux/firmware.h`: `request_firmware`, `request_firmware_direct`,
    `firmware_request_nowarn`, `release_firmware`. `/lib/firmware/<이름>`을 통째로
    vmalloc 메모리에 읽음(256 MB까지, `..`가 든 이름은 거절). 사용자 모드 도우미나
    내장 펌웨어 같은 대신 길은 없음.
  - `linux/proc_fs.h`, `linux/seq_file.h`: `proc_mkdir(_mode)`(`driver/nvidia`처럼
    경로면 하나씩), `proc_create(_data)`, `proc_remove`, `remove_proc_entry`,
    `PDE_DATA`; `seq_printf`/`seq_puts`/`seq_write`, `single_open`/`single_release`,
    `seq_open`, `seq_read`, `seq_lseek`. 읽을 때 드라이버의 `file_operations`(open,
    read, release)로 커널 버퍼에 끝까지 읽으므로(`FMODE_LKPI_KERNEL`) 글과 잠금은
    드라이버의 것 그대로입니다. seq_file은 처음 읽을 때 한 번에 만들고 넘치면 버퍼를
    두 배로(64 MB까지).
  - `linux/fs.h`: `filp_open`, `filp_close`, `kernel_read`, `kernel_write`.
    `linux/fdtable.h`: `iterate_fd`.
  - `sscanf`/`vsscanf`(`%d %i %u %x %o`, `h hh l ll z`, `%s %c %n`, 폭, `*`),
    `kstrto*`는 1단계에 있음. `dev_printk_emit`(`%s`들 다음 `%pV` 하나: NVIDIA의
    `os_printf`가 쓰는 꼴), `LOGLEVEL_*`, `printk("%s...", KERN_INFO, ...)`의 수준 떼기.
  - `linux/dmi.h`: `dmi_get_system_info`, `dmi_match`. `linux/efi.h`: `efi_enabled(EFI_BOOT)`
    (UEFI 실행 서비스가 있으면 참).
  - `asm/processor.h`: `native_cpuid`, `cpuid`, `cpuid_count`, `cpuid_e?x`.
  - `linux/cred.h`, `linux/uidgid.h`: `struct cred`(태스크가 current일 때 Ditto의 id를 베낌),
    `current_uid/euid/...`, `__kuid_val`. `task_struct`에 `cred`, `real_cred`, `fs`(늘 NULL).
  - `linux/pid.h`, `linux/pid_namespace.h`: `get_task_pid`, `put_pid`, `pid_vnr`,
    `PIDTYPE_*`, `init_pid_ns`(이름공간 하나).
  - `linux/shrinker.h`(6.12의 `shrinker_alloc`), `linux/memory.h`(메모리 핫플러그 알림),
    `linux/pm_runtime.h`, `pm_vt_switch_*`, `struct device`의 `iommu_group`·`of_node`,
    `PROBE_FORCE_SYNCHRONOUS`, `pci_dev_present`, `compound_head`/`compound_order`,
    `page_zonenum`, `zone_page_state_snapshot(NR_FREE_PAGES)`, `on_each_cpu`,
    `linux/kmod.h`, `linux/umh.h`, `linux/tracepoint.h`(빈 inline), `bitmap_clear`는 이미 있음.
  - 노트북 길에서 쓰지 않는 것의 형과 "없음" 답: `of*.h`, `platform_device.h`, `gpio*.h`,
    `clk*.h`, `reset.h`, `sys_soc.h`, `pm_domain.h`, `i2c.h`, `backlight.h`, `dma-buf.h`,
    `fb.h`, `screen_info.h`, `console.h`, `cpufreq.h`, `cpuset.h`, `mem_encrypt.h`,
    `memremap.h`, `shmem_fs.h`, `syscalls.h`, `acpi.h`, `acpi/video.h`, `sound/*.h`,
    `soc/tegra/*.h`, `trace/define_trace.h`.
- **글루 빌드**: `-DNV_UNIX -DNV_LINUX`(코어처럼; 없으면 `os-interface.h`가 cgroup 함수를
  매크로로 바꿔 `os-interface.c`가 깨짐), `CONFIG_PROC_FS`, NVIDIA 빌드가 만들던
  `nv_compiler.h`(`kernel/linux/nvidia/nv_compiler.h`: 컴파일러의 `__VERSION__`).
- **conftest 답(5단계)**: 있음으로 `NV_SHRINKER_ALLOC_PRESENT`,
  `NV_HAS_ENUM_PIDTYPE_TGID`, `NV_ASSIGN_STR_ARGUMENT_COUNT 1`. 없음으로
  `NV_PROC_OPS_PRESENT`(`proc_create_data`는 `file_operations`를 받음),
  `NV_PDE_DATA_LOWER_CASE_PRESENT`, `NV_SEQ_READ_ITER_PRESENT`, `NV_PM_RUNTIME_AVAILABLE`,
  cgroup 둘. `CONFIG_ACPI`·`CONFIG_I2C`·`CONFIG_DMA_SHARED_BUFFER`를 켜지 않으므로
  `nv-acpi.c`, `nv-i2c.c`, `nv-dmabuf.c`는 NVIDIA 스스로의 "지원 안 함" 길로 컴파일됩니다.
  `__platform_driver_register`가 없다고 답했으므로(2단계) Tegra 플랫폼 장치 길도 꺼집니다.
- **NVIDIA 커널**: `kernel/linux/nvidia/start.c`의 `lkpi_nvidia_boot`가 부팅 때(PCI
  장치, `/dev`, `/proc` 뒤, PID 1 앞) 커널 명령줄의 `nvidia.NVreg_이름=값`을 매개변수로
  넣고 `nvidia_init_module`을 부릅니다. `nvidia.off`면 건너뜁니다. Ditto의 기본값 하나:
  `NVreg_ImexChannelCount=0`(여러 기계를 NVLink로 잇는 기능; 부 번호 2048개가 Ditto의
  8비트 부 번호에 들어가지 않아 init이 실패함).
- 장치 번호 범위가 255를 넘으면 255에서 자름(`nvidia-caps`의 8192개 가운데 PC가 쓰는 것은
  몇 개; 등록을 풀 때도 같은 자름).

### QEMU에서 본 것 (`make check-nvidia`)

GPU가 없는 QEMU(q35)에서 NVIDIA 커널을 켜면 `nvidia_init_module`이 리눅스에서 GPU 없이
모듈을 넣을 때와 똑같이 갑니다: `/proc/driver/nvidia` 만들기, 능력 장치
(`nvidia-caps`, 주 번호 하나와 `/proc/driver/nvidia-caps`), NVLink 코어(`nvidia-nvlink`,
주 번호 253), 코어(RM) 초기화(`rm_init_rm`)까지 하고, NVIDIA PCI 장치를 세어 0이면
`NVRM: No NVIDIA GPU found.`와 함께 -ENODEV로 모두 되돌립니다. 커널은 그대로 부팅을
이어 갑니다. 그래서 GPU가 없으면 PCI 드라이버 등록과 `/dev/nvidiactl`(둘 다 장치를 센
뒤의 `nv_drivers_init`)까지는 가지 않습니다. `ktest lkpi_nvidia`가 확인하는 것:

- init이 -ENODEV를 돌려줬고, 되돌린 뒤 `/proc/driver/nvidia/version`과 `/dev/nvidiactl`이
  없음(남은 것 없음).
- NVIDIA의 `nv_procfs_init`을 다시 불러 `/proc/driver/nvidia/version`(위의 `NVRM version:`
  줄), `params`(`EnableMSI` 등 매개변수 목록)를 NVIDIA 자신의 seq_file 코드로 읽고,
  `nv_procfs_exit` 뒤 없어짐.
- init을 두 번 부르지는 않음: NVIDIA의 정적 변수가 상태를 들고 있어(리눅스는 모듈을 다시
  올리면 초기화됨) 두 번째는 -EBUSY.

`make check`의 새 시험(기본 커널): `lkpi_proc`(직접 만든 seq_file 드라이버의 파일을
`/proc`에서 읽기, 2000줄로 버퍼 키우기, 같은 이름 거절, 쓰기 거절, 지운 뒤 -ENOENT,
디렉터리째 지우기), `lkpi_sscanf`, `lkpi_kfile`(`filp_open`·`kernel_write`·`kernel_read`,
없는 펌웨어는 -ENOENT, `..` 거절, `/lib/firmware`가 있으면 20 KB 펌웨어 읽기),
`lkpi_task_ids`(커널 스레드의 euid 0, `fs` NULL, pid, QEMU의 SMBIOS가 `QEMU`).

### "지원 안 함"으로 답하는 것 (자리만 있는 것)

| 무엇 | 답 | 노트북에서 |
|---|---|---|
| ACPI (`CONFIG_ACPI` 꺼짐) | NVIDIA의 `nv-acpi.c`가 스스로 `NV_ERR_NOT_SUPPORTED`: `_DSM`(Optimus·전원), `_ROM`(VBIOS), `_DOD`/`_DDC`, `_PR3`(D3cold), 알림 없음 | VBIOS는 BAR의 ROM이나 GSP가 읽음; Optimus 전원 끄기는 안 됨(GPU를 켜 둠). AML 해석기가 생기면 켬 |
| `request_module`, `call_usermodehelper` | -ENOENT | 모듈 로더 없음 |
| `request_firmware_into_buf` | -EOPNOTSUPP | NVIDIA는 안 씀 |
| `vfs_fallocate` | -EOPNOTSUPP | |
| `shmem_file_setup` | -ENOSYS | |
| `current->fs` | 늘 NULL: NVIDIA의 `os_open_temporary_file`·`os_open_readonly_file`이 실패 | 파일로 메모리를 내리는 기능(suspend 때 비디오 메모리 저장)이 안 됨 |
| `/proc` 쓰기 | -EACCES: `/proc/driver/nvidia/suspend`, `suspend_depth`, `gpus/*/unbindLock`, `numa_status`, `offline_pages` 등 | suspend 조절 못 함 |
| DMI | 옛 BIOS 진입점만; UEFI로만 켜는 기계는 모든 필드 NULL | NVIDIA가 노트북인지(섀시 종류) 모름: 기본값으로 감. EFI 구성 표를 남기면 고침 |
| `efi_enabled(EFI_BOOT)` | UEFI 실행 서비스가 있으면 참 | |
| 축소기, 메모리 핫플러그 알림 | 등록만, 부르지 않음 | 회수 없음 |
| 런타임 PM (`pm_runtime_*`) | 늘 켜짐, `pm_runtime_enabled`는 거짓 | D3cold 없음 |
| `pm_vt_switch_*`, `console_lock` | 아무것도 안 함 | |
| `iommu_group` | NULL (IOMMU 안 켬) | |
| cgroup | 없음(conftest) | |
| OF·GPIO·clk·reset·플랫폼 장치·SoC | 찾는 것마다 없음 | Tegra 전용 |
| I2C (`CONFIG_I2C` 꺼짐) | 어댑터 없음 | 외부 화면의 DDC는 NVKMS가(6단계) |
| dma-buf (`CONFIG_DMA_SHARED_BUFFER` 꺼짐) | 없음 | 7단계 |
| 프레임 버퍼·`screen_info` | 등록된 것 0, 부팅 프레임 버퍼 정보 없음 | NVIDIA가 콘솔 프레임 버퍼를 BAR에서 찾지 않음 |
| `cpufreq_get` | 0 kHz | |
| tracepoint | 빈 inline | |
| `on_each_cpu` | 부른 CPU에서만(인터럽트 끄고) | 모듈 내릴 때 한 번 |
| 부 번호 255 넘음 | 255에서 자름 | |
| `NVreg_ImexChannelCount` | 0 | |

### 노트북에서 첫 시험

1. 빌드 기계에서 `make kernel NVIDIA=1 NVSRC=...`로 `build/ditto-nvidia.bin`을 만들어
   노트북의 `ditto.bin` 자리에 넣습니다(앞의 것은 남겨 두기). 부팅 메뉴의 `E`로 커널
   명령줄을 고칠 수 있습니다: `nvidia.off`(NVIDIA 건너뛰기, 문제가 있을 때 바로 돌아가는
   길), `nvidia.NVreg_EnableMSI=0`(INTx로) 등.
2. **GSP 펌웨어**: 같은 판 NVIDIA 드라이버 꾸러미(`NVIDIA-Linux-x86_64-621.73.07.run`)를
   사용자가 받아, 설치 프로그램을 돌리지 말고 풀기만 해서(`sh NVIDIA-Linux-x86_64-621.73.07.run -x`)
   나온 `firmware/gsp_ga10x.bin`을 노트북의 `/lib/firmware/nvidia/621.73.07/gsp_ga10x.bin`에
   넣습니다(AD107은 GA10x 파일을 씀; `gsp_tu10x.bin`은 필요 없음). 판이 정확히 같아야
   합니다. 이 저장소와 빌드는 펌웨어를 받거나 넣지 않습니다.
3. 기대하는 기록: `NVRM: loading NVIDIA UNIX Open Kernel Module for x86_64  621.73.07`,
   probe가 BAR0을 매핑하고 칩 번호(AD107)를 읽음, 펌웨어 읽기(`firmware:` 경고가 없어야
   함), GSP 부팅, `/dev/nvidia0`·`/dev/nvidiactl`, `/proc/driver/nvidia/gpus/<버스>/information`.
4. **기록 읽기**(직렬 포트가 없으므로): NVIDIA init은 PID 1 전에 돌므로, 부팅이 끝나면
   셸에서 `dmesg > ~/nvidia-1.log`(또는 `/proc/driver/nvidia/version`,
   `/proc/driver/nvidia/gpus/*/information`도 함께 `cat`)로 디스크에 남겨 가져옵니다.
   init에서 멈추면 기록이 디스크에 남지 않으므로 `nvidia.off`로 다시 켜고 멈춘 화면을
   사진으로 찍어 옵니다(콘솔에 커널 메시지가 나옴). 커널 기록을 디스크에 바로 쓰는 길은
   아직 없습니다.

### 5단계에 남은 것

- **GPU가 있는 길은 QEMU에서 하나도 돌지 않음**: PCI 드라이버 등록, probe, `/dev/nvidia*`,
  인터럽트, GSP. 노트북이 첫 시험입니다(위).
- AML 해석기(ACPI `_DSM`·`_ROM`·`_PR3`), UEFI의 SMBIOS(EFI 구성 표), `/proc` 쓰기,
  `current->fs`(임시 파일), 커널 기록을 디스크에 바로 쓰기.
- `nvidia-uvm`(8단계)은 아직 링크하지 않음(`nvidia-modeset`은 6단계에서 링크).
  커널이 14 MB쯤 커지므로 NVIDIA 커널은 기본으로 만들지 않습니다.

## 6단계: nvidia-modeset (됨)

NVKMS(화면 모드, 평면, 뒤집기)의 OS와 상관없는 코어 `src/nvidia-modeset`이 Ditto의
clang으로 **모두 컴파일되고**(C 184개, DisplayPort 라이브러리의 C++ 40개, 실패 0),
글루 `kernel-open/nvidia-modeset`은 linuxkpi에 **새 함수 하나 없이** 컴파일되고
링크됩니다. 둘 다 NVIDIA 커널(`make kernel NVIDIA=1`)에만 들어가고, 부팅 때 `nvidia` 다음에
`nvidia-modeset`의 init이 돕니다. 기본 커널은 그대로 NVIDIA 코드가 없습니다.

```
$ make nvidia-modeset-core NVSRC=../nvsrc
nvmodeset: 621.73.07: 224 files compiled (40 of them C++), 0 failed (errors in build/nvidia/modeset/obj/*.err)
nvmodeset: build/nvidia/nv-modeset-kernel.o, needs 63 symbols from the glue (build/nvidia/modeset-undef.txt)
$ make kernel NVIDIA=1 NVSRC=../nvsrc
nvglue: 621.73.07: 1 of 1 files of kernel-open/nvidia-modeset compile and link against the linuxkpi
  LD       build/nvidia/modeset.o
  LD       build/ditto-nvidia.elf
$ make check-nvidia NVSRC=../nvsrc
NVRM: No NVIDIA GPU found.
nvidia: module init returned -19 (no NVIDIA GPU, or it failed)
nvidia-modeset: not loaded: it needs nvidia (as modprobe on Linux)
    NVKMS KAPI table: 50 calls
ktest: lkpi_nvidia_modeset              ok
ktest: lkpi_nvidia                      ok
```

### 코어 (`tools/nvmodeset.sh`)

`tools/nvcore.sh`와 같은 방식입니다: `srcs.mk`에서 파일 목록(`SRCS`, `SRCS_CXX`)만 읽고,
`src/nvidia-modeset/Makefile`·`utils.mk`가 x86-64 clang에 주는 플래그를 그대로 쓰며, 소스
트리의 스크립트(`nv-compiler.sh`)는 돌리지 않습니다. 4코어에서 7초쯤.

- C++는 `-std=gnu++11 -fno-rtti -fno-exceptions -fno-operator-names -fcheck-new`
  (NVIDIA makefile의 것). C++ 런타임은 필요 없습니다: 코어가 밖에 바라는 기호에
  `operator new`나 `__cxa_*`가 없고(DisplayPort 라이브러리는 메모리를 `nvkms_alloc`으로
  받음), 전역 생성자(`.init_array`, `.ctors`)도 없습니다.
- 경고는 NVIDIA 코드의 두 파일(`nvt_edidext_861.c`의 쓰지 않는 변수, `xz_dec_lzma2.c`의
  겹친 `inline`)뿐.
- 3D 엔진(headsurface)의 셰이더 다섯 벌(turing, ampere, hopper, blackwell, gb20x)은
  makefile처럼 `xz -C none`으로 압축해 `ld -r --format=binary`로 읽기 전용 객체에
  넣습니다(`_binary_<칩>_shaders_xz_start`/`_end`).
- `-mfunction-return=thunk-extern`, `-mindirect-branch=thunk-extern`은 넣지 않습니다:
  Ditto 커널에는 부를 retpoline 썽크가 없습니다(`nvcore.sh`와 같음).
- 링크는 `ld.lld -r --gc-sections`와 내보낼 기호 목록(`exports_link_command.txt`).
  NVIDIA의 `nvkms.ld`(`.text.*`를 `.text` 하나로 합침)는 쓰지 않습니다: lld 18에는
  NVIDIA makefile이 그 스크립트와 함께 바라는 `--force-group-allocation`(lld 19부터)이 없어서
  C++ COMDAT 그룹이 남고, 합친 `.text`에 재배치 구역이 여럿 생겨 커널 링크가
  거절합니다("multiple relocation sections to one section"). 커널의 링커 스크립트가 어차피
  `.text.*`를 합칩니다.
- 리눅스에서는 모듈마다 기호가 따로지만 한 커널에서는 겹칩니다: `nv-kernel.o`와 이 코어가
  둘 다 `common/shared/nvstatus/nvstatus.c`(`nvstatusToString`)를 넣습니다. 그래서 내보낼
  23개(`nvKms*`)만 전역으로 두고 나머지는 지역 기호로 바꿉니다.
- 결과: `nv-modeset-kernel.o` 코드 1.17 MB, 데이터 161바이트, bss 4.9 KB. 밖에 바라는 기호
  63개는 `memcpy`, `memset`과 `nvkms_*` 61개이고, 모두 글루(`nvidia-modeset-linux.c`)가
  줍니다.

### 글루

- `tools/nvglue.sh`에 다섯째 인자로 모듈 이름을 받게 했습니다(`nvidia`가 기본,
  `nvidia-modeset`). `nvidia-modeset.Kbuild`의 플래그: `KBUILD_MODNAME`은
  `"nvidia_modeset"`(Kbuild가 붙이는 이름), `-DNV_BUILD_MODULE_INSTANCES=0`,
  `-DNVKMS_CONFIG_FILE_SUPPORTED=1`.
- `nvidia-modeset-linux.c`가 쓰는 리눅스 함수(cdev, 장치 번호, 세마포어·rwsem, 타이머,
  kthread 큐, `fget`, `filp_open`·`kernel_read`(설정 파일), procfs·seq_file, poll)는 1~5단계에
  다 있었고, `nvidia-modeset.Kbuild`가 묻는 conftest(`proc_ops`, `pde_data`,
  `list_is_first`, `ktime_get_raw_ts64`, `acpi_video_*` 둘, `timer_delete_sync`,
  `platform_device_put`)도 이미 답이 있었습니다. 새 conftest 답은 없습니다.
- `kernel-open/nvidia-modeset/nv-kthread-q.c`는 `kernel-open/nvidia/`의 것과 같은 파일입니다.
  리눅스에서는 모듈마다 제 사본을 갖지만 한 커널에서는 기호가 겹치므로 `nvidia`의 것을
  같이 씁니다.
- **모듈 사이의 호출**: `EXPORT_SYMBOL`은 빈 매크로이고 모두 한 커널에 링크되므로 그냥
  함수 호출입니다. `nvidia-modeset` → `nvidia`: `nvidia_get_rm_ops`(`nv-modeset-interface.c`)가
  판 문자열을 맞춰 보고 `alloc_stack`, `enumerate_gpus`, `open_gpu`(`nvidia_dev_get`),
  `op`(`nv-kernel.o`의 `rm_kernel_rmapi_op`), `set_callbacks`를 넘깁니다. `nvidia` →
  `nvidia-modeset`: 그 콜백(`nvidia_modeset_probe`/`suspend`/`resume`/`remove`).
  `nvidia-drm`(7단계) → `nvidia-modeset`: `nvKmsKapiGetFunctionsTable`과 부동소수 도움 함수.
  리눅스의 기호 판(modversions) 검사는 없고, NVIDIA 스스로의 판 문자열 확인은 그대로 합니다.
- 모듈 매개변수는 커널 명령줄의 `nvidia_modeset.이름=값`(또는 `nvidia-modeset.이름=값`)으로
  넣습니다(`debug`, `malloc_verbose`, `config_file`, `hdmi_deepcolor` 등).
  `nvidia_modeset.off`는 `nvidia-modeset`만 건너뜁니다(`nvidia.off`는 둘 다).

### 부팅 순서와 GPU가 없을 때

`kernel/linux/nvidia/start.c`가 modprobe의 순서대로 `nvidia_init_module`을 부르고, 그것이 0을
돌려주면 `nvidia-modeset`의 `nvkms_init`을 부릅니다. GPU가 없으면 `nvidia`가 -ENODEV로
실패하고, **`nvidia-modeset`의 init은 불리지 않습니다**. 리눅스에서도 같습니다:
`modprobe nvidia-modeset`은 먼저 `nvidia.ko`를 넣는데 그것이 -ENODEV로 실패하므로
`nvidia-modeset.ko`의 init은 돌지 않습니다. 그래서 QEMU에서는 장치 번호 195:254,
`/proc/driver/nvidia-modeset`, `nvidia-modeset/kthread_q` 스레드가 하나도 생기지 않습니다.

손으로 init을 불러 보지 않는 까닭: `nvKmsModuleLoad`의 첫 RM 호출(`NV01_ROOT` 할당,
`rm_kernel_rmapi_op`)이 `nvidia`의 되돌리기가 이미 내린(`rm_shutdown_rm`) RM으로 갑니다.
리눅스에서는 생길 수 없는 상태이고, 시험할 가치가 없습니다.

`ktest lkpi_nvidia_modeset`(`kernel/linux/test/test_lkpi_modeset.c`)가 확인하는 것:

- `nvidia`의 init이 -ENODEV, `nvkms_init`은 불리지 않음, 195:254가 비어 있음(새로 잡았다가
  놓아짐), `/proc/driver/nvidia-modeset`이 없음.
- `nvidia_get_rm_ops`: 틀린 판 문자열은 `NV_ERR_GENERIC`와 함께 `nvidia`의 판(`621.73.07`)을
  돌려 씀, 맞는 판이면 표(`allow_write_combining`과 함수 일곱)를 채움.
- `nvKmsKapiGetFunctionsTable`: 같은 판 확인, 맞으면 KAPI 함수 50개를 채움.
- NVKMS의 소프트 부동소수(커널은 FPU를 안 씀): f16↔f32, 곱하기, 나누기(1/3), 더하기,
  정수 변환. 코어의 코드가 실제로 도는 유일한 곳입니다.

### `/dev/nvidia*` 장치 노드 (GPU가 있을 때)

`nvkms_init`은 195:254(`NV_MINOR_DEVICE_NUMBER_MODESET_DEVICE`)를 `register_chrdev_region`과
`cdev_add`로 잡습니다. linuxkpi는 주 번호 하나에 여러 범위를 두므로 `nvidia`의 195:0~
(GPU)·195:255(`nvidiactl`)와 함께 갑니다. `nvidia`도 `nvidia-modeset`도 `device_create`를
부르지 않습니다(리눅스에서도 udev가 노드를 만들지 않음). 리눅스에서는 사용자 드라이버의
`nvidia-modprobe`(setuid)나 배포판의 udev 규칙이 `mknod`합니다.

**Ditto에서는 커널이 만듭니다.** linuxkpi의 장치 노드 규칙(`kernel/linux/include/lkpi/devnode.h`,
`fs.c`)은 장치 번호 영역의 이름마다 그 영역의 cdev가 가질 노드를 정합니다. 노드는 `cdev_add`
때 생기고 `cdev_del` 때(또는 규칙을 뺄 때) 없어지며, `lkpi_devnodes_refresh()`가 규칙에 다시
물어 그 뒤에 쓰이게 된 부 번호의 노드를 더합니다. `/proc`을 지켜보는 규칙은 그 아래 linuxkpi
항목이 생기거나 없어질 때마다 워크 큐에서 다시 물립니다. 이미 있는 노드(손으로 만든 것,
`device_create`의 것)는 건드리지도 지우지도 않습니다. `kernel/linux/nvidia/start.c`가 init 전에
`nvidia-modprobe`와 같은 규칙을 넣습니다:

| 노드 | 장치 번호 | 언제 |
|---|---|---|
| `/dev/nvidiactl` | 195:255 | `nvidia`의 init 끝(`nv_register_chrdev`, probe 뒤) |
| `/dev/nvidia0`.. | 195:0.. | 같이, `nvidia` PCI 드라이버가 붙은 GPU마다 하나(`nv.c`가 probe 순서대로 0부터 번호를 줌) |
| `/dev/nvidia-modeset` | 195:254 | `nvkms_init` |
| `/dev/nvidia-uvm`, `/dev/nvidia-uvm-tools` | `nvidia-uvm`의 주 번호:0, 1 | `nvidia-uvm`(8단계)을 링크하면 |
| `/dev/nvidia-caps/nvidia-capN` | `nvidia-caps`의 주 번호:N | 능력 파일이 생길 때마다 |

권한은 NVIDIA의 기본값인 0666, 주인 root이고, `nvidia.NVreg_DeviceFileMode=`,
`nvidia.NVreg_DeviceFileUID=`, `nvidia.NVreg_DeviceFileGID=`로 바꿉니다.
`nvidia.NVreg_ModifyDeviceFiles=0`이면 하나도 만들지 않습니다(`nvidia-modprobe`가
`/proc/driver/nvidia/params`에서 읽는 것과 같음). 능력 노드는 `nvidia-modprobe -f`처럼 능력
파일(`/proc/driver/nvidia/capabilities/...`, `/proc/driver/nvidia-nvlink/capabilities/...`)의
`DeviceFileMinor`·`DeviceFileMode`를 따르고, `DeviceFileModify: 0`이면 만들지 않습니다.

시험: `ktest lkpi_cdev_devnode_rules`(`make check`: 가짜 드라이버의 영역·cdev로 노드가 생기고
열리며, 다시 묻기, 디렉터리와 주인, 이미 있는 노드, 다른 주 번호의 노드는 거절, `/proc` 파일을
따라 생기고 없어짐, `cdev_del`과 규칙 빼기), `ktest lkpi_nvidia_devnodes`(`make check-nvidia`:
GPU가 없으니 노드가 없음, 규칙마다 나오는 노드와 `NVreg_*` 매개변수, `nvidiactl`이라는 영역에
`cdev_add`하면 `/dev/nvidiactl`이 0666으로 생겨 열리고 `cdev_del`로 없어짐).

규칙이 노드를 만들지 못했을 때(기록에 `linuxkpi: /dev/...` 경고)나
`NVreg_ModifyDeviceFiles=0`일 때는 손으로 만들 수 있습니다(`mknodat`이 있음):

```
mknod -m 666 /dev/nvidiactl c 195 255
mknod -m 666 /dev/nvidia0 c 195 0
mknod -m 666 /dev/nvidia-modeset c 195 254
```

### 노트북에서 6단계가 더하는 것

5단계의 첫 시험(GSP 부팅)이 된 뒤:

1. 기록: `nvidia-modeset: module init done`과 NVKMS의
   `nvidia-modeset: Loading NVIDIA UNIX Open Kernel Mode Setting Driver for x86_64  621.73.07  Release Build  (Ditto)`,
   `/proc/driver/nvidia-modeset/`가 생김. 문제가 있으면 `nvidia_modeset.off`로 `nvidia`만 켭니다.
2. `ls -l /dev/nvidia*`: `nvidiactl`, `nvidia0`, `nvidia-modeset`이 `crw-rw-rw-`로 있는지(커널이
   만듦; 없으면 위의 `mknod`).
3. **NVKMS가 GPU를 봄**: NVKMS는 init 때 RM 루트 클라이언트만 만들고, GPU는 클라이언트가
   장치를 할당할 때(`NVKMS_IOCTL_ALLOC_DEVICE`, 사용자 드라이버나 7단계의 `nvidia-drm`) 엽니다.
   그때 디스플레이 엔진(EVO/NVDisplay)과 RTX에 직접 이어진 출력(MUX 없는 노트북이면 내장
   화면은 AMD 쪽이고, HDMI·USB-C DP가 RTX에 이어졌는지는 기계마다 다름)이 기록에 나옵니다.
4. **Vulkan을 화면 없이**: 같은 판(621.73.07)의 NVIDIA 사용자 드라이버를 사용자가 받아
   풀기만 해서(`-x`) Vulkan ICD(`libGLX_nvidia.so.0`, `libnvidia-glcore.so`,
   `libnvidia-gpucomp.so` 등과 `nvidia_icd.json`)를 넣고 `vulkaninfo --summary`가
   `NVIDIA GeForce RTX 4060 Laptop GPU`를 보여 주는지, 그다음 오프스크린 렌더링(화면 표면
   없이 그려 메모리로 읽기)을 봅니다. 이것은 주로 `/dev/nvidiactl`, `/dev/nvidia0`, RM,
   GSP를 씁니다. 화면 표면(Wayland·X11 WSI)과 PRIME은 7단계의 `nvidia-drm`이 있어야 합니다.
   CUDA가 아니므로 `nvidia-uvm`은 필요 없습니다. Vulkan 드라이버가 `/dev/nvidia-modeset`을 언제
   여는지(`VK_KHR_display` 등)와 없을 때 어떻게 되는지도 기록해 옵니다.
5. 기록 읽기는 5단계와 같습니다(`dmesg > ~/nvidia-6.log`).

### 6단계에 남은 것

- **GPU가 있는 길은 QEMU에서 하나도 돌지 않음**: `nvkms_init`, 장치 번호 등록, ioctl,
  NVKMS의 RM 호출, DisplayPort 라이브러리(C++), 셰이더 풀기. 노트북이 첫 시험입니다.
- 장치 노드: GPU 노드는 `nvidia` PCI 드라이버가 붙은 GPU 수로 `nvidia0`..`N-1`을 만듦(`nv.c`의
  번호 매기기와 같음; 실행 중 GPU를 빼고 넣는 일은 없음). `nvidia-modprobe`가 돌면 노드가 이미
  있어 그대로 둠.
- 백라이트(`nvkms_register_backlight`; `linux/backlight.h`는 "없음"), suspend·resume
  (Ditto에 없음), `config_file`로 읽는 NVKMS 설정 파일(경로만 있으면 `filp_open`으로 읽지만
  시험 안 함).

### 7단계를 고르기: nvidia-drm

본 것:

- `nvidia-drm`(18,803줄)은 서로 다른 `drm_*` 함수 158개쯤(원자적 모드 설정 도움 함수,
  GEM, PRIME, `drm_syncobj`, 연결자·CRTC·평면 상태)과 `dma_buf`/`dma_fence`/`dma_resv`
  함수 11개를 부르고, 그 위에 NVIDIA 전용 DRM ioctl 32개(`nv_drm_common_ioctl.h`: 장치 정보,
  NVKMS 메모리를 GEM으로 들이고 내보내기, 펜스 등)를 얹습니다. NVIDIA의 사용자 쪽(Vulkan의
  Wayland·X11 WSI, EGL의 GBM 백엔드, Xwayland)은 표준 DRM ioctl과 이 전용 ioctl을 같이 씁니다.
- 목표 노트북은 MUX가 없으면 내장 화면이 AMD(780M)에 있고, RTX가 그린 것을 AMD 화면으로
  넘깁니다(PRIME, 사용자가 고른 "복사" 방식). 그래서 첫 화면에 필요한 것은 모드 설정보다
  렌더 노드, GEM, dma-buf 내보내기, 펜스·`drm_syncobj`입니다. RTX에 이어진 외부 출력이 있으면
  모드 설정도 필요합니다.

(가) **리눅스 DRM 코어를 linuxkpi에 올리기**: `nvidia-drm`을 고치지 않고 쓰므로 NVIDIA 사용자
쪽이 시험받은 그대로의 커널 쪽을 봅니다(전용 ioctl 32개도 `nvidia-drm`의 것). 같은 코어를
amdgpu(노트북의 화면 GPU)가 어차피 써야 하므로 일을 한 번 합니다. 크기가 큽니다(리눅스
`drivers/gpu/drm`의 코어만 수만 줄). 하지만 처음 필요한 부분(장치·파일·ioctl 나누기, GEM,
PRIME, dma-buf·dma-fence·dma-resv, `drm_syncobj`)은 그보다 훨씬 작고, 원자적 모드 설정 도움
함수는 그다음에 붙일 수 있습니다.

(나) **Ditto의 `drm.c`를 넓혀 NVKMS KAPI에 직접 잇기**: 모드 설정만이라면 시작이 작습니다
(KAPI가 장치 할당, 화면 목록, 모드 설정, 뒤집기, 메모리 들이기·내보내기를 줌). 그러나 NVIDIA
사용자 쪽이 바라는 것은 `nvidia-drm`의 동작과 전용 ioctl이므로 그것을 Ditto가 다시 써야 하고,
그 ABI는 NVIDIA 판마다 바뀔 수 있으며, amdgpu에는 아무 도움이 되지 않습니다.

**권하는 것: (가)**, 이 순서로:

1. DRM 코어의 최소 부분: `drm_device`/`drm_file`/ioctl 나누기, 렌더 노드
   (`/dev/dri/renderD128`), GEM, PRIME과 dma-buf·dma-fence·dma-resv, `drm_syncobj`.
   `nvidia-drm`을 그 위에서 컴파일하고, 노트북에서 Vulkan이 그린 버퍼를 dma-buf로 내보내
   Ditto의 화면(`drm.c`의 프레임 버퍼)으로 복사해 보입니다. 지금의 `drm.c`(부팅 프레임 버퍼,
   virtio-gpu)는 그대로 둡니다.
2. 원자적 모드 설정 도움 함수: RTX에 이어진 출력(`nvidia-drm`의 KMS).
3. 같은 코어 위에 amdgpu(TTM, GPU 스케줄러가 더 필요).

(나)는 (가)가 막힐 때의 대안으로, 그것도 모드 설정만(NVIDIA 전용 ioctl은 흉내 내지 않음)
남겨 둡니다.

## QEMU에서 시험할 수 있는 것과 노트북이 필요한 것

QEMU에는 NVIDIA GPU가 없으므로 NVIDIA에 고유한 것은 하나도 시험할 수 없습니다.
그래도 바탕은 QEMU에서 굳힐 수 있습니다:

- linuxkpi 함수들의 단위 시험(`kernel/test/`의 ktest): 목록·비트맵·rbtree·radix tree,
  rwsem·세마포어, 워크큐, 타이머, `kmem_cache`, `dma_map_*`의 주소.
- PCI: q35 기계의 MCFG와 ECAM, 능력 목록, 64비트 BAR, MSI-X(nvme·virtio 장치로).
- 가짜 PCI 장치: QEMU의 `edu` 장치(BAR, MSI, DMA, 인터럽트)에 linuxkpi로 쓴 작은
  리눅스식 드라이버를 붙여 `pci_driver` probe, `request_irq`, `dma_alloc_coherent`,
  `cdev`+`mmap`(`remap_pfn_range`) 길을 끝까지 돌림.
- `request_firmware`: 이미지의 `/lib/firmware`에 시험 파일을 넣고 읽기.
- 링크 시험: 글루와 `nv-kernel.o`를 커널에 링크해 빠진 기호가 없는지(빌드에서 앎).
  GPU가 없으니 probe는 불리지 않고, 부팅이 그대로인지만 봄.

실제 노트북이 있어야 하는 것: GPU 레지스터(BAR0)를 만지는 모든 것, GSP 펌웨어
부팅(FWSEC, booter), VBIOS 읽기, 인터럽트가 실제로 오는지, 화면, 전원(D3cold는 처음엔
쓰지 않고 GPU를 켜 둠), PRIME. 노트북에는 직렬 포트가 없으므로 커널 기록(`dmesg`)을
디스크에 남기는 길(녹화 모드나 파일)을 같이 씁니다.

## 소스

- `tools/nvcore.sh`: 코어 빌드(`make nvidia-core NVSRC=...`). 결과는 `build/nvidia/`.
- `tools/nvmodeset.sh`: nvidia-modeset 코어 빌드(`make nvidia-modeset-core NVSRC=...`, 6단계).
  결과는 `build/nvidia/nv-modeset-kernel.o`와 `build/nvidia/modeset/`.
- `kernel/linux/`: linuxkpi(1단계). `kernel/linux/kfile.c`(5단계: `filp_open`, 펌웨어, `/proc`, seq_file), `kernel/linux/nvidia/start.c`(NVIDIA 커널의 부팅 때 init), `kernel/fs/proc/procfs.c`의 실행 중 항목. `tools/nvglue.sh`: 글루 컴파일 시험
  (`make nvidia-glue NVSRC=...`, 결과는 `build/nvidia/glue/`; 다섯째 인자 `nvidia-modeset`이면
  `kernel-open/nvidia-modeset`, NVIDIA 커널 빌드에서는 `build/nvidia/modeset-glue/`).
  `kernel/linux/test/test_lkpi_modeset.c`: 6단계의 ktest.
- NVIDIA 소스는 저장소에 넣지 않습니다(위의 `git clone`으로 받음).
