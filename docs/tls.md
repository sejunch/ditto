# TLS (HTTPS)

Ditto는 HTTPS를 직접 합니다. OpenSSL 같은 라이브러리를 가져오지 않고, 암호
계산부터 인증서 확인, TLS 1.3과 1.2 핸드셰이크까지 `user/tls/`에 처음부터 썼습니다
(약 3천 6백 줄). `fetch`가 `https://` 주소를 받고, 새 명령 `tls`로 아무 서버에나
안전하게 연결해 인증서를 볼 수 있습니다.

```
# fetch -v -o 받은.bin https://localhost:14450/big.bin
localhost: TLS 1.3 TLS_AES_128_GCM_SHA256 X25519
  인증서 0: localhost (P-256, 2026-12-15 ~ 2027-01-15)
  인증서 1: Ditto Test Intermediate (P-384, 2026-12-15 ~ 2027-01-15)
받은.bin 저장함: 1.0MB, 0.1초 (18MB/초)

# tls -n example.com                  # 인증서 사슬과 핸드셰이크 시간만 보고 끊기
# printf 'GET / HTTP/1.0\r\nHost: example.com\r\n\r\n' | tls example.com
```

(위 출력은 같은 `fetch`를 빌드하는 리눅스 컴퓨터에서 시험용 루트의 시험 서버에 붙여 본 것입니다. `user/cmd`의 명령은 리눅스에서도 그대로 돕니다.)

## 무엇이 들어 있나

| 부분 | 파일 | 내용 |
|---|---|---|
| 해시 | `sha2.c` | SHA-256, SHA-384, SHA-512, HMAC, HKDF(RFC 5869), TLS 1.2 PRF |
| 대칭 암호 | `aead.c` | AES-128/256-GCM, ChaCha20-Poly1305(RFC 8439) |
| 키 교환 | `x25519.c`, `pk.c` | X25519(RFC 7748), P-256, P-384 ECDH |
| 서명 확인 | `pk.c` | ECDSA P-256/P-384, RSA PKCS #1 v1.5와 PSS (1024~8192비트) |
| 인증서 | `x509.c` | X.509 DER 읽기, 사슬을 루트까지 찾기(순서가 틀린 사슬, 여분 인증서도), 경로 길이, 키 용도, 이름 제약, 와일드카드와 IP 주소 이름 |
| 프로토콜 | `tls.c` | TLS 1.3(RFC 8446): HelloRetryRequest, KeyUpdate, 미들박스 호환 / TLS 1.2(RFC 5246): ECDHE만, 확장 마스터 비밀(RFC 7627), 안전한 재협상 표시(RFC 5746) |

고른 방향은 이렇습니다.

- **앞으로의 비밀 보장만.** 키 교환은 언제나 한 번 쓰고 버리는 타원 곡선 키(ECDHE)입니다.
  서버 키가 나중에 새어도 지난 연결은 풀 수 없습니다. RSA 키 교환, CBC, RC4,
  SHA-1 서명, TLS 1.0/1.1은 아예 넣지 않았습니다.
- **낮추기 공격 막기.** TLS 1.3을 아는 서버가 1.2로 답하면서 낮추기 표시
  (`DOWNGRD`)를 보내면 끊습니다.
- **시간이 새는 것 줄이기.** X25519와 MAC 비교는 비밀에 따라 분기하지 않습니다.
  P-256/P-384 곱셈은 몽고메리 사다리(조건부 맞바꾸기)지만, 키 앞쪽의 0비트
  수만큼은 시간이 달라질 수 있습니다. 이 키는 연결마다 새로 만들어 한 번만
  쓰므로 재어 볼 기회가 한 번뿐입니다. AES와 GHASH는 표를 쓰므로 같은 컴퓨터에서
  캐시를 엿보는 공격에서는 완전히 자유롭지 않습니다.
- **받은 것은 모두 의심.** 길이, 순서, 곡선 위의 점인지, 작은 차수 X25519 점,
  알 수 없는 중요 확장(critical)을 모두 확인하고, 틀리면 알맞은 알림(alert)을
  보내고 끊습니다.
- **오류는 한국어로, 이유까지.** "인증서가 wrong.example의 것이 아닙니다",
  "인증서의 기한이 지났습니다", "믿을 수 있는 루트 인증서까지 이어지지 않습니다".

## 믿는 루트

`/etc/ssl/certs/ca-certificates.crt`에 Mozilla가 관리하는 루트 인증서 112개가
있습니다(`certs/README.md`, MPL 2.0). 다른 루트를 쓰려면 `-c 파일`, 확인을
건너뛰려면 `-k`(시험용; 할 때마다 경고를 냅니다).

Ditto의 시계가 틀리면 인증서 기한 확인도 틀립니다. 커널이 부팅할 때 CMOS
시계(RTC)를 읽으니 가상 머신에서는 보통 맞습니다.

## 녹화·재생과 함께

`ditto-rr`는 프로그램이 받은 난수와 네트워크 바이트를 녹화하므로, HTTPS로 받은
과정도 그대로 재생됩니다. 서버가 사라진 뒤에도 같은 핸드셰이크, 같은 키, 같은
결과가 한 바이트도 다르지 않게 나오고, 디버거로 되감아 볼 수 있습니다.

```
# ditto-rr record -o 받기.drr fetch https://example.com/ > 처음.html
# ditto-rr replay 받기.drr > 다시.html       # 네트워크 없이
```

## 시험

- `make check-crypto` (빌드하는 컴퓨터에서):
  - 암호 19가지를 파이썬 `cryptography`와 무작위 입력으로 비교 (빈 입력, 블록
    경계, 2049비트 RSA, 틀린 서명·변조 거부까지)
  - TLS 클라이언트를 OpenSSL `s_server`와 48가지로: 1.3과 1.2, 암호 방식 9개
    전부, 곡선 3개(HelloRetryRequest 포함), RSA 2048/4096·P-256·P-384 인증서,
    ALPN, 클라이언트 인증서 요청, KeyUpdate, 1 MB, 틀린 이름, 기한 지남, 중간
    인증서 빠짐, 모르는 루트, 중간에서 1비트 바꾸기, 낮추기, 옛 버전, 엉터리 답
    150가지
- `make check-tls` (Ditto 안에서): 호스트의 HTTPS 서버에서 TLS 1.3·1.2로 받기,
  1 MB, chunked, http에서 https로 옮겨 가기, `/etc/hosts` 이름과 와일드카드,
  `tls -n`, `tls`로 요청 보내기, 거부 4가지, 녹화한 HTTPS 받기를 서버를 끈 뒤
  재생해 같은지 보기까지 19가지.

개발하면서 주소 검사기(ASan, UBSan)로 위 클라이언트 시험 전부와, Mozilla 루트
인증서를 무작위로 망가뜨린 20만 개 읽기를 돌렸습니다. 빌드 컴퓨터의 네트워크를
거쳐 OpenSSL이 아닌 TLS 서버(github.com)와도 1.3·1.2 둘 다 연결됨을 확인했고,
그때 HelloRetryRequest 뒤 레코드 판 번호를 TLS 1.0으로 적던 실수를 하나 찾아
고쳤습니다(RFC 8446 5.1; OpenSSL은 넘어가 주지만 그 서버는 끊었습니다).

## 아직 없는 것

서버 쪽 TLS(`httpd`는 HTTP만), 클라이언트 인증서, 세션 다시 쓰기와 0-RTT,
P-521과 Ed25519 인증서(루트 112개 중 1개가 P-521), 인증서 폐기 확인(OCSP, CRL),
HTTP/2, 커널 안의 TLS, IPv6 주소.

## In English

Ditto speaks HTTPS with its own TLS stack, written from scratch in `user/tls/`
(about 3,000 lines, no OpenSSL): SHA-2, HMAC, HKDF, AES-GCM,
ChaCha20-Poly1305, X25519, P-256/P-384 ECDH and ECDSA, RSA PKCS #1 v1.5 and
PSS verification, X.509 path building with name constraints, and a TLS 1.3
(HelloRetryRequest, KeyUpdate) and TLS 1.2 (ECDHE and AEAD only, extended
master secret, downgrade protection) client. `fetch` takes `https://` URLs
(`-v` shows the connection, `-c` other roots, `-k` skips the check), and
`tls` connects anywhere, shows the chain and pipes stdin/stdout. The roots
are Mozilla's 112 (`certs/README.md`, MPL 2.0). Because `ditto-rr` records
the randomness and the bytes received, a recorded HTTPS session replays
bit for bit offline. Tests: `make check-crypto` (19 primitive checks against
Python's `cryptography`, 48 interop and refusal cases against OpenSSL and
fake servers) and `make check-tls` (19 checks inside Ditto). Not yet: TLS
server, client certificates, resumption/0-RTT, P-521 and Ed25519, OCSP/CRL,
HTTP/2.
