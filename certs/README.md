# 루트 인증서 / Root certificates

`ca-certificates.crt`는 Ditto가 TLS(HTTPS)에서 믿는 루트 인증서 112개입니다.
Ditto 안에서는 `/etc/ssl/certs/ca-certificates.crt`에 있고, `fetch`와 `tls`가
서버의 인증서 사슬을 이 목록 중 하나까지 이어서 확인합니다.

- 출처: Mozilla의 루트 인증서 프로그램 목록(NSS의 `certdata.txt`). Ubuntu
  24.04의 `ca-certificates` 꾸러미 20261130판이 설치한 것을
  `tools/mkcabundle.c`로 한 파일에 모았습니다.
- 사용 허가: 이 목록은 Mozilla Public License 2.0
  (<https://mozilla.org/MPL/2.0/>)을 따릅니다. 이 파일은 바꾸지 않은 그
  목록이며, Ditto의 나머지(MIT)와 따로 MPL 2.0으로 나눠 줍니다.
- 새로 만들기: `make build/host/mkcabundle && build/host/mkcabundle` (기본으로
  `/usr/share/ca-certificates/mozilla`를 읽습니다).
- 다른 루트를 쓰려면: `fetch -c 파일`, `tls -c 파일`.

---

`ca-certificates.crt` holds the 112 root certificates Ditto trusts for TLS
(HTTPS). Inside Ditto it is `/etc/ssl/certs/ca-certificates.crt`, and
`fetch` and `tls` check that a server's chain reaches one of them.

- Source: Mozilla's Root Store (NSS `certdata.txt`), as installed by
  Ubuntu 24.04's `ca-certificates` package, version 20261130, gathered
  into one file by `tools/mkcabundle.c`.
- License: Mozilla Public License 2.0 (<https://mozilla.org/MPL/2.0/>).
  The file is that list unchanged and is distributed under MPL 2.0, apart
  from the rest of Ditto (MIT).
- Regenerate: `make build/host/mkcabundle && build/host/mkcabundle`.
- Other roots: `fetch -c FILE`, `tls -c FILE`.
