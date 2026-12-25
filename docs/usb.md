# USB

Ditto는 USB 3 컨트롤러(xHCI)를 직접 다룹니다. 2012년쯤 이후의 PC와 노트북,
QEMU(`-device qemu-xhci`), VirtualBox와 VMware의 USB 3 컨트롤러가 모두
xHCI이고, USB 2 기기와 USB 1.1 기기도 같은 컨트롤러에 꽂힙니다.

| 기기 | 어떻게 보이나 | 드라이버 |
|---|---|---|
| 키보드 | PS/2 키보드와 똑같이 화면 콘솔과 창 시스템에 입력됨 | `drivers/usb_hid.c` |
| 마우스 (휠 포함) | `/dev/input/mice` (PS/2 마우스와 같은 장치) | `drivers/usb_hid.c` |
| 태블릿·터치 화면 (절대 좌표) | `/dev/input/mice`의 움직임으로 바뀜 | `drivers/usb_hid.c` |
| USB 메모리, 카드 리더, 외장 디스크 | `/dev/sdb`, `/dev/sdb1` ... (SATA 디스크와 같은 이름 차례) | `drivers/usb_storage.c` |
| 허브 | 뒤에 꽂힌 기기 이름이 `1-5.2`처럼 됨 | `drivers/xhci.c` |
| 컨트롤러 | `xhci0` | `drivers/xhci.c` |

`dmesg`에 무엇이 어디에 꽂혔는지 나옵니다.

```
xhci0: 1b36:000d xHCI 1.00, 포트 16개 (USB 3 8개), 슬롯 64, irq 있음
usb 1-4: 46f4:0001 QEMU USB HARDDRIVE, 저장 장치, 슈퍼스피드 5Gb/s
usb 1-4: sda: QEMU QEMU HARDDISK, 64 MiB, 512바이트 블록
usb 1-9: 0627:0001 QEMU USB Keyboard, 키보드, 하이스피드 480Mb/s
usb 1-9: 키보드 준비됨 (QEMU USB Keyboard)
usb 1-13: 허브, 포트 8개
usb 1-13.2: 46f4:0001 QEMU USB HARDDRIVE, 저장 장치, 풀스피드 12Mb/s
```

## 컨트롤러

- PCI 분류(0C:03:30)로 찾으니 회사(인텔, AMD, ASMedia, NEC/르네사스...)에
  상관없습니다.
- 펌웨어가 USB 키보드를 PS/2처럼 흉내 내고 있으면("USB legacy support")
  놓아 달라고 하고(BIOS/OS handoff) 컨트롤러를 다시 켭니다. 인텔 7·8·9 시리즈
  칩셋처럼 포트를 옛 EHCI와 나눠 쓰는 칩셋은 포트를 모두 xHCI로 돌립니다.
- 명령 링, 이벤트 링, 장치마다 전송 링을 메모리에 두고, 인터럽트가 없거나
  사라져도 기다리는 쪽이 직접 이벤트를 살피므로 멈추지 않습니다.
- 포트마다 USB 2(포트 리셋)와 USB 3(링크가 스스로 올라오고, 안 되면 warm
  reset)을 따로 다룹니다. 로우·풀·하이·슈퍼·슈퍼+ 스피드를 모두 압니다.
- 허브는 USB 2와 1.1 허브를 압니다. 허브 뒤의 풀·로우스피드 기기는
  트랜잭션 변환기(TT) 정보를 채워 줍니다. 허브는 5단까지 이어집니다. USB 3
  허브(슈퍼스피드 쪽)를 다루는 코드도 있지만 QEMU에 그런 허브가 없어 시험하지
  못했습니다.
- 허브라는 사실(허브 비트, 포트 수, TT)은 xHCI 1.0부터 Configure Endpoint
  명령으로 알려 줍니다. Evaluate Context는 이 칸들을 무시해서, 실제 컨트롤러는
  허브 뒤 기기에 주소를 주지 않습니다(QEMU는 따지지 않아 지나쳤던 버그,
  12월 21일 노트북 허브에서 발견). 포트마다 TT가 있는 하이스피드 허브(프로토콜
  2)는 인터페이스 설정 1을 골라 다중 TT를 켜고, 그럴 때만 컨트롤러에도 다중
  TT라고 알립니다.
- 기기를 빼면 그 기기를 쓰던 드라이버에 알리고 슬롯을 돌려줍니다. 다시 꽂으면
  새 이름으로 다시 잡습니다.
- 부팅 옵션 `usb=off`는 컨트롤러를 펌웨어에 맡겨 둡니다(펌웨어의 키보드
  흉내가 계속 되도록). 드라이버에 문제가 있을 때 씁니다.

## 키보드, 마우스, 태블릿

키보드는 부트 프로토콜(모든 USB 키보드가 아는 8바이트 보고서)로 읽어 PS/2
스캔 코드로 바꿔 PS/2 키보드와 같은 길로 보냅니다. 그래서 두벌식 한글 입력,
한/영 키(`한/영`, 오른쪽 Alt, Shift+Space), 한자 키가 모두 PS/2와 똑같이
됩니다. USB 키보드는 스스로 키를 되풀이하지 않으므로 Ditto가
되풀이합니다(0.5초 뒤부터 1초에 30번). Caps Lock·Num Lock 불은 키보드에
보내 켜고 끕니다.

마우스는 보고서 설명(report descriptor)을 읽어 버튼, X, Y, 휠이 어디 있는지
알아냅니다. 설명이 이상하면 부트 프로토콜로 돌아갑니다. 움직임은 PS/2
마우스와 같은 `/dev/input/mice`로 나와 창 시스템이 그대로 씁니다. 창 시스템은
PS/2 마우스의 2:1 스케일링(0xE7)을 켜 달라고 해서, 빠른 움직임만 커널이 키워
줍니다(포인터 가속).

가상 기계의 USB 태블릿처럼 절대 좌표를 주는 기기는 화면 크기에 맞춰 움직임으로
바꿉니다. `/dev/input/mice`를 읽는 프로그램마다 처음 한 번은 왼쪽 위 구석으로
밀었다가 그 자리로 옮기고, 그 뒤로는 바뀐 만큼만 보냅니다. 이 움직임은
키우지 않으므로 받는 쪽의 커서가 기기가 가리키는 곳과 정확히 맞습니다.
`run.sh`·`run.bat`과 `make run`은 QEMU에 USB 태블릿을 붙여 켜서, 마우스가
QEMU 창에 잡히지 않습니다.

## 게임 컨트롤러

조이스틱과 게임패드는 리눅스와 같은 `/dev/input/eventN`(evdev)과
`/dev/input/jsN`(joydev)으로 나옵니다(`kernel/drivers/input.c`,
`kernel/drivers/usb_pad.c`). SDL, 리눅스용 Steam 게임, winrun의 XInput과
DirectInput([windows.md](windows.md))이 이것을 읽습니다.

- **HID 조이스틱과 게임패드**: 보고서 설명에서 응용이 Joystick, Game Pad,
  Multi-axis인 것을 받아, 버튼·축·햇 스위치가 보고서의 어디에 있는지 읽습니다
  (보고서 ID, 부호 있는·없는 범위). 코드는 리눅스 hid-input과 같습니다: 버튼은
  `BTN_GAMEPAD`나 `BTN_JOYSTICK`부터, 17번째부터는 `BTN_TRIGGER_HAPPY`; X~Wheel은
  `ABS_X`~`ABS_WHEEL`; 햇은 `ABS_HAT0X`·`ABS_HAT0Y`; 시뮬레이션 페이지의 스로틀,
  러더, 가속, 브레이크.
- **Xbox 360 패드**(와 그것을 흉내 내는 패드): 제조사 전용 인터페이스(5d/01)의
  20바이트 보고서를 리눅스 xpad의 코드로(`BTN_A`~`BTN_THUMBR`, 스틱은
  `ABS_X/Y/RX/RY`에 위가 음수, 트리거는 `ABS_Z`·`ABS_RZ`, 십자 패드는 햇).

evdev는 바뀐 것만, 보고서 끝마다 `SYN_REPORT`와 함께 시각을 찍어 줍니다
(`EVIOCSCLOCKID`로 단조 시계도). `EVIOCGRAB`, 이름·ID·phys·능력 비트·키 상태·축
범위를 읽는 ioctl이 있습니다. joydev는 축과 버튼을 코드 순으로 번호 매기고 축을
-32767~32767로 바꾸며, 열 때마다 지금 상태를 `JS_EVENT_INIT`로 먼저 줍니다.
진동(힘 되먹임)은 아직 없습니다.

## 저장 장치

USB 메모리, SD 카드 리더, 외장 하드와 외장 SSD 케이스는 거의 모두 bulk-only
transport(BOT)로 SCSI 명령을 주고받습니다.

- INQUIRY로 이름을, READ CAPACITY(10)과 (16)으로 크기를 알아냅니다. 2 TiB보다
  큰 디스크는 READ(16)/WRITE(16)을 씁니다.
- 512바이트와 4096바이트 블록을 모두 압니다. 4K 디스크에 512바이트 단위로 쓰면
  블록을 읽어 그 부분만 바꿔 다시 씁니다(NVMe와 같음).
- 카드가 안 꽂힌 카드 리더는 "매체가 없습니다"라고 알립니다. 쓰기 금지
  스위치가 켜진 메모리는 읽기 전용이 됩니다.
- 한 번에 64 KiB씩 보내고, 실패하면 REQUEST SENSE로 까닭을 묻고, 단계가
  어긋나면 BOT 리셋(클래스 리셋과 끝점 HALT 풀기)으로 되살립니다.
- `sync`는 SYNCHRONIZE CACHE를 보냅니다.
- 마운트한 메모리를 그냥 빼면 그 디스크는 남아 있되 읽기·쓰기가 ENODEV로
  실패합니다. 빼기 전에 `umount` 하세요.

파일 시스템은 다른 디스크와 같습니다. 윈도우와 카메라가 만든 FAT32·exFAT
메모리를 그대로 `mount /dev/sdb1 /mnt` 할 수 있습니다.

## 시험

`make check-usb`가 PS/2 컨트롤러를 아예 뺀(`i8042=off`) QEMU 기계에서:

- 키보드, 마우스, 태블릿, USB 3 포트의 메모리(슈퍼스피드), USB 1.1 허브와 그
  뒤의 메모리, 4096바이트 블록 SCSI 디스크(외장 SSD 케이스처럼)가 제 속도로
  잡히는지;
- QEMU 모니터로 누른 키가 화면 콘솔에 들어가는지(글자, Shift, Caps Lock, 한/영
  뒤의 한글, 1.5초 누른 키의 되풀이);
- 마우스의 움직임과 클릭, 태블릿의 위치가 `/dev/input/mice`에 맞게 나오는지;
- 세 디스크의 `cksum`이 호스트와 같은지, 파티션이 `sdX1`로 보이는지, 메모리에
  DittoFS를 만들어 쓴 파일을 호스트의 `fsck.dittofs`와 `tools/dfs.c`가 읽는지, 4K
  디스크에 `dd`로 블록 안쪽 몇 바이트를 쓰면 호스트에서 그 자리에 있는지;
- 메모리를 빼면(`device_del`) 사라지고 읽기가 실패하는지, 새로 꽂으면
  (`device_add`) 새 디스크로 잡히는지;
- q35 기계, CPU 네 개, NEC의 xHCI 컨트롤러에서 같은 일이 되는지;
- `usb=off`면 컨트롤러를 건드리지 않는지

를 시험합니다. 실제 PC로는 아직 확인하지 못했습니다.

`make check-gameio`는 QEMU의 usb-redir에 호스트가 usbredir 프로토콜의 장치 쪽을
직접 말해서 HID 게임패드와 Xbox 360 패드를 꽂고(`tools/gameiotest.c`),
`/test/gamepad`가 evdev와 joydev로 장치 설명과, 호스트가 바꾸는 상태의 사건을
확인합니다.

## 아직 없는 것

- xHCI가 없는 옛 PC의 USB 컨트롤러(EHCI, UHCI, OHCI). 이런 PC에서는 펌웨어의
  키보드 흉내로 키보드만 됩니다.
- USB Attached SCSI(UAS, 빠른 외장 SSD가 쓰는 방식; 대부분 BOT로도 동작),
  등시성(isochronous) 전송이 필요한 USB 소리·카메라, USB 랜카드, 블루투스.
- 게임 패드의 진동, Xbox One 패드(OUT 끝점으로 시작 신호가 필요), 키보드와
  마우스의 evdev 장치(지금은 `/dev/input/mice`와 콘솔로만).
- MSI/MSI-X 인터럽트, 이벤트 링 여러 개, 링크 전원 관리.

## In English

Ditto drives xHCI (USB 3) controllers directly: BIOS handoff, Intel port
routing, USB 2 and USB 3 root ports, USB 2/1.1 hubs with transaction
translators, and hot plugging. Keyboards (boot protocol, translated to PS/2
scan codes so Hangul input and the 한/영 key work as on PS/2, with software
key repeat and lock LEDs), mice (report descriptors, wheel) and absolute
tablets feed the same `/dev/input/mice`. Each reader of it gets a tablet's
positions as unscaled movements after one push to the top left corner, so
its pointer lands where the tablet points, while relative mice get the 2:1
scaling (acceleration) a reader asks for. `run.sh`, `run.bat` and `make run`
give QEMU a USB tablet, so the mouse is never grabbed. USB mass storage (bulk-only
transport, SCSI, 512- or 4096-byte blocks, READ/WRITE(16) for big disks)
appears as `/dev/sdX`. `usb=off` leaves the controller to the firmware.
Joysticks and game pads (HID by their report descriptors, and Xbox 360 pads)
are Linux-compatible `/dev/input/event*` (evdev) and `/dev/input/js*` (joydev)
devices; `make check-gameio` plugs two into QEMU through usb-redir, the host
speaking the usbredir protocol's device side itself.
`make check-usb` tests all of this in QEMU with no PS/2 controller, plus
NEC's controller on q35 with four CPUs. Not yet: EHCI/UHCI/OHCI, UAS,
isochronous devices, MSI-X. USB 3 hubs have code but no test (QEMU has none).
