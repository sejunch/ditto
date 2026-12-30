# NVIDIA 그래픽카드 (길 A)

목표 노트북의 RTX 4060 Laptop(AD107)을 NVIDIA 공식 드라이버로 쓰는 길입니다
([graphics.md](graphics.md)의 "GPU 드라이버 계획", [roadmap.md](roadmap.md)).
커널 쪽은 NVIDIA open-gpu-kernel-modules(MIT/GPLv2 이중 허가)를 Ditto 커널에
올리고, 사용자 쪽(Vulkan·OpenGL 드라이버)은 사용자가 NVIDIA에서 같은 버전을 받아
설치합니다.

이 문서는 첫 조사의 결과입니다. 아직 Ditto 커널에 NVIDIA 코드는 없습니다. 조사한
판은 **621.73.07**(2026년 12월의 최신 태그)입니다.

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
- `src/nvidia-modeset`도 같은 방식으로 될 것이지만 아직 해 보지 않았습니다.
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
| PCI | 설정 공간 읽기·쓰기(포트 0xCF8/0xCFC, 256바이트), 장치·드라이버 짝짓기와 probe, `pci_enable`(버스 마스터) | PCIe 확장 설정 공간(ACPI MCFG의 ECAM, 0x100 이상: Resizable BAR, AER), 능력 목록 찾기, 64비트 BAR와 크기 재기(`pci_dev.bar`가 32비트 원값뿐), `pci_resource_*`, `pci_save/restore_state`, FLR, 브리지 찾기 |
| MMIO | `ioremap(pa, size, cache)`, PAT 항목 1이 쓰기 결합(WC) | `iounmap`(지금은 영원히 매핑), `readl`/`writel`류 이름 |
| 인터럽트 | INTx 공유(`pci_request_irq`), MSI용 벡터 받기(`irq_request_msi`) | PCI MSI·MSI-X 능력 프로그래밍(nvme·xhci도 아직 INTx), 스레드 인터럽트, `disable_irq` |
| DMA | 직접 매핑(`phys_to_virt`/`virt_to_phys`), IOMMU를 켜지 않으니 DMA 주소 = 물리 주소 | `dma_map_*`·`dma_alloc_coherent`·scatterlist(같은 주소를 돌려주면 됨), dma-buf |
| 메모리 | 버디 할당(`alloc_pages(order)`, `struct page`, 참조 수), `kmalloc`, `vmalloc` | `kmem_cache`, 임의 페이지의 `vmap`, 직접 매핑의 캐시 속성 바꾸기(`set_memory_uc`/`wc`), 사용자 페이지 고정(`pin_user_pages`), NUMA 함수(노드 하나로 답) |
| mmap | `file_ops.map_page`(폴트마다 한 쪽: 페이지 또는 장치 메모리와 캐시 비트) | `vm_area_struct`와 `vm_operations`(open/close/fault), `remap_pfn_range`·`vmf_insert_pfn`을 map_page에, `unmap_mapping_range`(매핑 거두기: 역매핑이 없음) |
| 잠금·스레드·시간 | 스핀락, 뮤텍스, 대기 큐, completion, kthread, ktimer·hrtimer, `msleep` | rwsem, 세마포어(`down`/`up`), 워크큐, RCU(처음엔 잠금으로), `atomic_t`류 래퍼, per-CPU |
| 문자 장치 | `chrdev_register`, `devfs_add`, `file_ops`의 ioctl/poll, `copy_from_user`/`copy_to_user` | `cdev`·`alloc_chrdev_region` 래퍼, `fget`/`fd_install`(fd로 물건 넘기기), `class`/`device_create`(sysfs) |
| 펌웨어 | 커널 안의 `vfs_open`, `file_read_at` | `request_firmware`(이것들로 `/lib/firmware`를 읽으면 됨) |
| ACPI | 표 읽기(MADT, FADT, DSDT의 `_S5_` 무늬 찾기) | **AML 해석기가 없음**: `_DSM`(Optimus), `_ROM`(VBIOS), `_PR3`(D3cold), 알림. 처음엔 "없음"으로 답하고 드라이버가 그냥 넘어가게 함 |
| procfs | procfs와 `/proc/ditto` | `/proc/driver/nvidia/...`(`proc_create_data`, `seq_file`) |
| DRM | `/dev/dri/card0`(simpledrm 같은 자체 구현, virtio-gpu) | 리눅스 DRM 코어 전체(원자 모드 설정, GEM, PRIME, `dma_fence`, syncobj) |
| UVM | 대략의 폴트 처리 | MMU 알림, HMM, 페이지 이주, 큰 주소 예약 |

## 할 일의 순서

먼저 `nvidia.ko`의 probe가 GPU와 이야기하고 GSP 펌웨어를 띄우는 데까지(1~5), 그다음
화면(6~7), 마지막에 UVM(8)입니다. 크기는 Ditto 쪽에 새로 쓸 C 줄 수 어림입니다.

1. **linuxkpi 바탕** (약 2,500줄): `kernel/linuxkpi/`와 그 헤더
   (`include/linux/*.h`를 Ditto 함수로). 형, `list`/`hlist`/`rbtree`/`radix_tree`,
   비트맵, 문자열, `printk`, `atomic`, 스핀락·뮤텍스·rwsem·세마포어, 대기 큐,
   completion, kthread, 워크큐, 타이머·hrtimer·ktime·jiffies, `kmalloc`/`kmem_cache`/
   `vmalloc`, `module_param`(커널 명령줄 `nvidia.NVreg_...`), `EXPORT_SYMBOL`(빈
   매크로). 고정 `conftest.h`.
2. **PCI와 인터럽트** (약 900줄): MCFG를 읽어 ECAM으로 4 KB 설정 공간, 능력 목록,
   64비트 BAR와 크기, `struct pci_dev`/`pci_driver` 래퍼(장치 표 짝짓기), MSI와 MSI-X
   프로그래밍(nvme·xhci도 덕을 봄), `request_threaded_irq`. NVIDIA는
   `NVreg_EnableMSI=0`이면 INTx로도 돌아서 처음 시험은 INTx로 해도 됩니다.
3. **DMA와 메모리** (약 700줄): `dma_map_*`(물리 주소 그대로), `dma_alloc_coherent`,
   scatterlist, `set_memory_uc`/`wc`(직접 매핑의 PAT 비트 바꾸기와 TLB 비우기),
   `ioremap_wc`/`ioremap_cache`/`iounmap`, `vmap`, `pin_user_pages`.
4. **장치 파일과 mmap** (약 1,000줄): `/dev/nvidiactl`, `/dev/nvidia0`
   (주 번호 195)를 `chrdev_register`·`devfs_add`로, `file_operations`를 Ditto
   `file_ops`로 옮기는 층, `vm_area_struct` 흉내와 `remap_pfn_range`·
   `vmf_insert_pfn_prot`·`vm_insert_page`를 `map_page`에 잇기, 매핑 거두기
   (`unmap_mapping_range`: 파일마다 매핑 목록), `fget`/`fd_install`.
5. **펌웨어, procfs, ACPI 자리, 링크** (약 500줄): `request_firmware`,
   `/proc/driver/nvidia`, ACPI 함수는 "없음"으로, `kernel-open/nvidia`를 linuxkpi
   헤더로 빌드해 `nv-kernel.o`와 커널에 링크. 여기서 노트북에서 첫 시험:
   `NVRM: loading NVIDIA UNIX Open Kernel Module`, BAR0의 칩 번호, GSP 부팅, 사용자가
   받은 `nvidia-smi`.
6. **nvidia-modeset** (약 400줄 + `src/nvidia-modeset` 빌드): 글루가 작고(3,240줄)
   1~5의 것으로 거의 됩니다. `/dev/nvidia-modeset`이 생기면 사용자 쪽 Vulkan 드라이버
   (`nvidia_icd.json`)로 `vulkaninfo`·화면 없는 렌더링을 시험합니다.
7. **화면과 PRIME** (큼): `nvidia-drm`은 리눅스 DRM 코어의 도움 함수 230개쯤을
   씁니다. 둘 중 하나를 고릅니다: (가) 리눅스 DRM 코어를 linuxkpi에 올리기(amdgpu도
   어차피 필요, 수만 줄), (나) Ditto의 `drivers/drm.c`를 넓혀 nvidia-modeset이 내놓는
   NVKMS KAPI(`nvKmsKapiGetFunctionsTable`)에 직접 잇기. Wayland에서 GPU 버퍼를 넘기는
   dma-buf, PRIME(AMD 화면으로 넘기기), `drm_syncobj`는 어느 쪽이든 필요합니다
   ([graphics.md](graphics.md)의 커널 기능 목록). amdgpu를 올릴 때(길 A 다음) (가)가
   같이 풀리므로 그때 정합니다.
8. **nvidia-uvm** (큼, 글루 15만 줄): MMU 알림, HMM, 페이지 이주. CUDA가 쓰고,
   Vulkan·DXVK 게임에는 보통 필요 없습니다. DLSS(NGX)가 UVM 없이 도는지는 6~7을 마친
   뒤 노트북에서 확인합니다.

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
- NVIDIA 소스는 저장소에 넣지 않습니다(위의 `git clone`으로 받음).
