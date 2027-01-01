# 실제 PC에서: ditto-diag와 속도

Ditto를 USB로 실제 노트북에서 켰는데 느리거나 프로그램이 안 켜질 때 씁니다.
직렬 포트가 없는 노트북에서도 원인을 알 수 있도록, 필요한 것을 모두 파일
하나에 적고 그 파일을 부팅 USB에 남깁니다.

## 실행

텍스트 콘솔(창 시스템 없이도 됩니다)이나 터미널에서:

```sh
sudo ditto-diag        # 30초쯤, Firefox 시험 포함
sudo ditto-diag -q     # Firefox 시험 없이, 10초쯤
ditto-diag -o /tmp     # 이 폴더에 씀
```

끝나면 `보고서: ditto-diag-20270101-093000.txt (부팅 USB(FAT 파티션) 맨 위)`처럼
알려 줍니다. 전원을 끄고 USB를 다른 컴퓨터(윈도우, 맥, 리눅스)에 꽂으면 FAT
파티션(USB에 `dd`로 쓴 Ditto라면 EFI 시스템 파티션, 윈도우에서는 작은 드라이브
하나로 보임) 맨 위에 그 파일이 있습니다.

**파일이 가는 곳.** 이미 붙어 있는 쓰기 가능한 FAT/exFAT 파티션이 있으면
거기에, 없으면 루트가 있는 디스크의 파티션부터 차례로 FAT로 붙여 보고
처음 붙는 곳에 씁니다(다 쓰면 다시 뗍니다). root 권한이 없거나(그래서
`sudo`) FAT 파티션이 없으면 `/root`, 그다음 홈 폴더, 그다음 지금 폴더에 쓰고
그 경로를 알려 줍니다.

**안전.** 보고서 파일 하나 말고는 아무것도 바꾸지 않습니다. 네트워크를 쓰지
않고(Firefox 시험은 네트워크 이름공간을 따로 만들어 그 안에서만, 만들 수
없으면 시험하지 않음), 단계마다 시간 제한이 있습니다. 화면 시험은 읽은
픽셀을 그대로 다시 쓰므로 화면이 바뀌지 않습니다.

## 보고서의 각 부분

- **Version and command line**: `/proc/ditto/version`, `/etc/ditto-release`
  (어느 빌드, 어느 커밋인지), 커널 명령줄, 켜진 지 얼마나 됐는지.
- **Memory**: `/proc/meminfo`.
- **CPU**: CPUID로 본 주파수 조절 기능(AMD CPPC, Intel HWP, APERF/MPERF,
  부스트)과 `/proc/ditto/cpu`. 마지막 것은 CPU마다 **그 CPU에서** 읽은
  레지스터입니다:
  - `mhz`: 200 ms 동안 실제로 돈 주파수(APERF/MPERF × TSC 주파수). 노트북
    Zen 4라면 일할 때 3000~5000 MHz가 정상이고, 1500 근처면 펌웨어가 낮은
    속도로 묶어 둔 것입니다. `busy%`는 그동안 깨어 있던 비율.
  - `pat`, `fb_pat`, `fb_mtrr`, `fb_eff`: 화면 메모리(GOP 프레임버퍼)가 그
    CPU에서 받는 메모리 종류. `fb_eff`가 모든 CPU에서 `WC`(write-combining)
    여야 하고, 맨 끝 `fb_write_combining_all_cpus yes`가 그 요약입니다.
    `UC`면 화면 복사가 수십 배 느립니다.
  - `cpufreq`: Ditto가 CPU에 낸 속도 요청(아래). `perf_req`, `perf_cap`,
    `en`은 CPPC/HWP 레지스터 값, `pstate`, `hwcr`는 AMD의 P-state 상태와
    HWCR(비트 25가 켜져 있으면 부스트가 꺼진 것).
  - `cpus_started`, `madt_enabled`: Ditto가 켠 CPU 수와 ACPI MADT가 말하는
    CPU 수. 다르면 일부 코어를 못 켠 것입니다.
  - `/proc/ditto/smp`: 커널 잠금을 기다린 횟수(`lock_waits`)와 CPU별 시간.
  - ACPI의 `_CPC`/`_PSS`는 AML 해석기가 없어 읽지 않습니다. CPPC는
    amd-pstate가 쓰는 MSR 쪽을 씁니다.
- **PCI**: 모든 PCI 장치(`vendor:device`, 종류, 드라이버)와, 그중 유선·무선
  랜 칩의 이름(Realtek RTL8111/8125, RTL8852/8822, Intel AX200/AX210/AX211/
  BE200, I219/I225/I226, MediaTek MT7921/7922/7925, Qualcomm
  QCA6390/WCN6855/WCN7850, Broadcom). 표에 없으면 종류 02xx를 보면 됩니다.
- **Framebuffer**: 해상도, 한 줄 바이트 수, 물리 주소, 한 화면 전체를 쓰는
  시간(= dwin이 화면 전체를 한 번 내보내는 시간)과 MB/s, 다시 읽는 속도.
  쓰기가 1000 MB/s보다 훨씬 낮으면 write-combining이 안 된 것입니다. 읽기는
  원래 느리고, 읽는 코드가 없으니 문제가 아닙니다.
- **Storage**: 디스크, 파티션, 붙은 파일 시스템, 루트 장치, 그 디스크의
  순차 읽기(1 MiB씩 64 MiB, 디스크 가운데에서, 가능하면 O_DIRECT)와 흩어진
  4 KiB 읽기 한 번의 시간. USB는 bulk-only 전송(BOT)으로 명령을 하나씩
  보내고(큐 깊이 1) UAS는 쓰지 않습니다. 명령 하나는 SuperSpeed에서 1 MiB,
  그보다 느린 USB에서 120 KiB까지입니다.
- **Interrupts, timer and load**: `/proc/interrupts`(벡터별, CPU별 횟수)와
  3초 동안의 초당 횟수. 장치 벡터 하나가 초당 수천 번이면 `STORM?` 표시가
  붙습니다(응답을 못 받은 레벨 트리거 인터럽트 같은 것). `LOC`는 CPU마다
  250 Hz인 타이머입니다. 부하 평균과 그 3초 동안 가장 바빴던 프로세스 10개.
- **Firefox**: Firefox 파일이 있는지(`/opt/firefox`), 실행기가 남긴
  `/tmp/firefox-*.log`의 끝, 그리고 Firefox를 화면 없이(`--headless
  --screenshot`, 빈 프로필, `about:blank`) 25초까지 켜 본 결과: 끝난 상태나
  시그널, 출력의 끝, 스크린숏이 나왔는지.
- **Kernel log**: 커널 로그 전체(`dmesg`와 같음).

## 실제 PC에서 느린 이유로 고친 것

- **USB 읽기.** 파일을 4 KiB 블록마다 USB 명령 하나로 읽었습니다. USB
  메모리는 명령 하나에 데이터 64 KiB만큼의 시간이 드는 일이 흔해서, 프로그램을
  여는 속도가 몇 MB/s에 머물렀습니다. 이제 DittoFS의 파일 읽기는 디스크에
  이어져 있는 다음 블록까지 한 번에(최대 128 KiB) 읽어 캐시에 넣고
  (`bcache_readahead`), USB 저장장치 명령 하나는 1 MiB(SuperSpeed) 또는
  120 KiB까지 나릅니다(전에는 64 KiB).
- **CPU 속도 요청.** Ditto는 CPU 속도를 한 번도 요청하지 않아 펌웨어가 둔
  상태 그대로였습니다. 이제 CPU마다 켤 때 AMD는 CPPC(`MSR_AMD_CPPC_ENABLE`,
  `MSR_AMD_CPPC_REQ`: 최저~최고 성능, 원하는 값은 CPU에 맡김, EPP 0x80),
  CPPC가 없는 AMD는 허용된 가장 빠른 P-state, Intel은 HWP를 요청합니다.
  `ditto.cpufreq=performance`는 EPP 0(속도 우선), `ditto.cpufreq=off`는
  아무것도 건드리지 않습니다. MSR이 없는 CPU(QEMU 포함)에서는 건너뜁니다.
- **PAT.** 모든 CPU에 PAT 여덟 칸을 다 씁니다(전에는 1번 칸만 바꿔서,
  펌웨어가 남긴 다른 칸은 그대로였습니다). 화면 메모리는 모든 CPU에서 WC이고,
  PAT의 WC는 MTRR보다 우선합니다. dwin과 dwl은 화면을 다시 읽지 않고, RAM에서
  합성한 뒤 바뀐 부분만 씁니다.

CPU 속도와 USB 명령 크기의 효과는 QEMU에서는 거의 보이지 않습니다(TCG에서
USB 1 MiB 순차 읽기 159 → 169 MB/s). 실제 노트북에서 `ditto-diag`의 `mhz`와
USB 읽기 줄로 확인합니다.
