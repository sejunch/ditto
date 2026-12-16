# 네트워크

Ditto에는 커널이 직접 만든 TCP/IP가 있습니다. 리눅스와 같은 소켓 API를 쓰기
때문에 리눅스용 프로그램(정적 링크된 musl 프로그램 등)이 그대로 네트워크를
씁니다. QEMU의 virtio-net 카드나 인텔 PRO/1000(e1000) 카드를 달면 바깥
네트워크와도 통신합니다. e1000은 QEMU·VirtualBox·VMware가 따로 말하지 않으면
다는 카드이고, 실제 PC의 인텔 랜카드 여럿도 같은 칩입니다.

## 빠르게 해 보기

`make run`과 `make run-serial`은 카드를 하나 달고 호스트의 8080번 포트를
Ditto의 8080번으로 이어 줍니다(카드 없이는 `RUN_NET=`). 직접 띄우려면:

```sh
qemu-system-x86_64 -m 512M -kernel build/ditto.bin -initrd build/ditto-initramfs.cpio \
    -append console=ttyS0 -serial stdio -display none \
    -netdev user,id=n0,hostfwd=tcp:127.0.0.1:8080-:8080 -device virtio-net-pci,netdev=n0
```

부팅하면 `/etc/rc`가 카드마다 `dhcp`를 돌리므로 셸이 뜰 때는 이미 주소가
있습니다.

```sh
ifconfig                       # 인터페이스와 주소, 받은·보낸 양
route                          # 경로표
ping -c 3 10.0.2.2             # QEMU 쪽 호스트까지 왕복 시간
fetch http://10.0.2.2:8000/    # 호스트의 웹 서버에서 받기
fetch -O http://example.com/   # 이름으로 (DNS)
echo 안녕 | nc 10.0.2.2 9000    # TCP로 보내고 받기
httpd -p 8080 /root &          # 이 디렉터리를 웹으로 내보내기
netstat -a                     # 열린 소켓
```

## 명령어

| 명령 | 하는 일 |
|------|---------|
| `ifconfig [-l] [이름 [주소[/길이]] [netmask M] [up\|down] [mtu N]]` | 인터페이스 보기·설정 |
| `route [add\|del] [default \| 주소/길이] [gw G] [dev D]` | 경로표 보기·바꾸기 |
| `dhcp [-q] [-n] [-t 초] [인터페이스]` | DHCP로 주소, 기본 경로, `/etc/resolv.conf` 설정 |
| `ping [-c N] [-i 초] [-W 초] [-s 크기] 호스트` | ICMP 에코, 왕복 시간 |
| `host 이름...` | 이름 찾기 (DNS와 `/etc/hosts`) |
| `fetch [-qIOkv] [-o 파일] [-c 루트] URL` | HTTP와 HTTPS로 받기. 옮겨 간 주소 따라가기, chunked 전송 ([tls.md](tls.md)) |
| `tls [-kn2] [-c 루트] 호스트[:포트]` | TLS로 연결해 인증서 사슬 보기, 표준 입출력 잇기 ([tls.md](tls.md)) |
| `nc [-uz] [-w 초] 호스트 포트`, `nc -l [-k] 포트` | TCP/UDP로 표준 입출력 잇기 |
| `netstat [-tuxla]` | TCP, UDP, 유닉스 소켓 목록 |
| `httpd [-p 포트] [디렉터리]` | 디렉터리를 HTTP로 내보내기 (연결마다 프로세스 하나) |

모든 명령은 `--help`로 한국어 도움말을 보여 주고, `LANG`이 한국어가 아니면
영어로 말합니다. 이 명령들은 리눅스 인터페이스(소켓, `SIOC*` ioctl,
`/proc/net`)만 쓰므로 리눅스에서도 똑같이 돌아갑니다.

`https://`는 Ditto가 직접 만든 TLS 1.3/1.2로 받습니다. 서버의 인증서는
`/etc/ssl/certs/ca-certificates.crt`(Mozilla 루트 112개)까지 이어지는지, 주소의
이름과 맞는지 확인합니다. 자세한 것은 [tls.md](tls.md).

## 커널 안의 구조

```
  프로그램 ── 소켓 시스템 호출 (kernel/sys/sys_socket.c)
                 │
     ┌───────────┼──────────────┬───────────────┐
   TCP (tcp.c)  UDP·ping (udp.c)  유닉스 소켓 (unix.c)
     └───────────┴──────┬───────┘
                 IPv4 (ipv4.c), ICMP, 경로표
                        │
                 ARP (arp.c), 인터페이스 (core.c)
                        │
     lo (루프백)   eth0, eth1 ... (drivers/virtio_net.c, drivers/e1000.c)
```

- **한 개의 자물쇠.** 프로토콜 상태는 모두 `net_lock` 하나가 지킵니다.
  받은 패킷 처리와 타이머는 `netd` 커널 스레드가 20 ms마다 합니다. 단순해서
  순서 문제를 따지기 쉽고, 녹화·재생과도 잘 맞습니다.
- **TCP**는 RFC 9293을 따릅니다. 혼잡 제어는 NewReno(빠른 재전송과 빠른
  복구), 재전송 시간은 RFC 6298, 지연 ACK 40 ms, Nagle, `TCP_CORK`,
  0 윈도 탐색, 순서가 뒤바뀐 세그먼트는 덱에 모았다가 이어 붙입니다.
  RFC 5961의 도전 ACK로 위조된 RST·SYN을 막습니다. 버퍼는 64 KiB입니다.
- **유닉스 소켓**은 스트림, 데이터그램, `SOCK_SEQPACKET`, 파일 경로와
  추상 이름, `SCM_RIGHTS`(파일 디스크립터 넘기기), `SCM_CREDENTIALS`를
  지원합니다.
- **ping 소켓.** `socket(AF_INET, SOCK_DGRAM, IPPROTO_ICMP)`는 리눅스처럼
  특권 없이 ICMP 에코를 주고받습니다. `ping` 명령은 setuid가 필요 없습니다.
- **virtio-net 드라이버**는 레거시 virtio-PCI 카드를 씁니다. 받기 큐는
  인터럽트가 깨우는 커널 스레드가 비웁니다.
- **e1000 드라이버**는 인텔 8254x 집안(82540EM, 82544GC, 82545EM, 82541·82547
  등)과 82574L을 씁니다. 받기와 보내기에 128칸짜리 기본(legacy) 서술자 고리를
  하나씩 두고, MAC 주소는 카드가 EEPROM에서 읽어 둔 값이나 EEPROM 자체에서
  가져옵니다. 연결 상태(속도, 전이중)가 바뀌면 커널 기록에 남깁니다. 요즘
  노트북의 I217·I219(e1000e PCH)는 아직 아닙니다.
- 카드 이름은 드라이버와 상관없이 찾은 순서대로 eth0, eth1, ...입니다.
- `/proc/net/{dev,route,arp,tcp,udp,unix}`는 리눅스와 같은 형식이라 리눅스
  도구도 읽을 수 있습니다.

## 네트워크와 녹화·재생

녹화기는 커널이 사용자 메모리에 쓰는 모든 바이트를 기록합니다. 그래서 소켓으로
받은 데이터도 녹화에 들어가고, 재생할 때는 **네트워크가 없어도** 녹화된
그대로 돌아갑니다. 서버가 이미 사라졌어도, 바깥 네트워크가 끊겼어도
마찬가지입니다.

```sh
ditto-rr record -o 받기.drr fetch -o 페이지.html http://10.0.2.2:8000/
# ... 서버를 끄고 ...
ditto-rr replay 받기.drr     # 같은 바이트를 같은 순서로 받아 같은 일을 함
ditto-rr debug 받기.drr      # 응답을 파싱하던 순간으로 되감아 보기
```

한 번만 일어나는 네트워크 버그(서버가 가끔 이상한 응답을 줄 때 등)를 붙잡아
두기에 좋습니다. `user/tests/rr.c`의 `network_replays_offline` 시험이 이것을
확인합니다. 서버를 띄워 녹화하고, 서버를 죽인 뒤 재생해서 출력이 같은지
봅니다.

## 시험

```sh
make test T=net    # 소켓 시험 19개 (루프백, 유닉스 소켓, fork를 건너는 소켓 등)
make test T=rr     # 네트워크 프로그램 녹화 후 서버 없이 재생
make check-net     # virtio-net, e1000, e1000e(82574L) 카드로 차례로 부팅해서 써 보기
make check-net NET_CARDS=e1000-82545em   # 카드 하나만
```

`make check-net`은 QEMU의 사용자 네트워크에 카드를 달아 부팅하고, DHCP로 받은
주소, 기본 경로, DNS 설정을 확인하고, 주소가 있는 채로 DHCP를 다시 받아
봅니다. 그리고 게이트웨이에 ping, 호스트의
HTTP 서버에서 1 MB 받기(Content-Length, chunked, 옮겨 간 주소, 404),
호스트의 TCP 서버와 `nc`로 주고받기, UDP 보내기, Ditto의 `httpd`를 호스트에서
포트 포워딩으로 받기까지 25가지를 봅니다.

## 아직 없는 것

IPv6, 서버 쪽 TLS, 방화벽, 라우터 역할(패킷 전달), 여러 카드 사이의 정책 경로.
