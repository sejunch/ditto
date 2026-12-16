# 소리

Ditto는 인텔 AC'97 사운드 카드로 소리를 냅니다. 1999년부터 PC 메인보드에
들어간 ICH 오디오이고, QEMU의 `-device AC97`이 이것을 흉내 냅니다. 프로그램
쪽에서는 리눅스와 BSD가 오래 써 온 OSS(Open Sound System) 방식, 곧
`/dev/dsp`에 소리를 쓰고 `/dev/mixer`로 크기를 바꾸는 방식으로 보입니다.
윈도우 프로그램의 `waveOut`도 이 카드로 나갑니다.

```sh
make run                       # 기본으로 AC'97 카드를 붙여 부팅 (RUN_SOUND= 면 없이)
tone 440                       # 440Hz를 1초
tone -t 0.5 -v 30 -r 22050 880 # 0.5초, 크기 30%, 22050Hz로
play 노래.wav                  # WAV 파일 (8/16/24/32비트, 실수, 1~8채널)
play -r 8000 -c 1 -b 8 소리.raw # 머리말 없는 날 샘플
volume                         # 지금 크기 (주 크기, PCM 크기)
volume 60    volume +10    volume pcm 80
cat /proc/ditto/sound          # 카드, 코덱, 지금 형식, 재생한 양, 빈 횟수
make check-sound               # 녹음해서 음 높이와 길이를 잼
```

## 카드

AC'97 컨트롤러는 두 부분입니다. **믹서**(BAR0)는 코덱의 레지스터로, 크기와
샘플레이트를 정합니다. **버스 마스터**(BAR1)는 메모리에서 샘플을 스스로
읽어 갑니다. 버퍼 설명자(BD) 32개의 고리를 돌면서, 지금 칸(CIV)부터 마지막
유효 칸(LVI)까지 각 칸이 가리키는 페이지를 재생하고, 한 칸을 끝낼 때마다
인터럽트를 냅니다.

드라이버(`kernel/drivers/ac97.c`)는 다음과 같이 움직입니다.

- **시작**: 차가운 리셋(`GLOB_CNT`의 cold reset) 뒤 코덱이 준비됐다고 할 때까지
  기다리고, 가변 샘플레이트(VRA)가 있으면 켭니다. 주 크기와 PCM 크기를 정하고
  PCI 인터럽트를 등록합니다. 인텔 82801AA(QEMU)부터 ICH7까지의 장치 번호를
  압니다.
- **쓰기**: 프로그램의 샘플(부호 없는 8비트나 부호 있는 16비트, 모노나 스테레오)을
  카드가 읽는 16비트 스테레오로 바꿔 지금 채우는 페이지에 복사합니다. 페이지가
  차면 BD에 올리고 LVI를 옮깁니다. 카드가 다 재생하고 멈춰 있었다면 LVI를
  옮기는 것이 곧 다시 시작입니다.
- **기다리기**: 프로그램이 쓸 수 있는 칸이 모두 차 있으면 쓰는 쪽이 잠듭니다.
  인터럽트로 깨지만, 10ms마다 CIV를 직접 보기도 해서, 인터럽트를 놓쳐도 시간만
  조금 늦고 소리는 끊기지 않습니다.
- **샘플레이트**: VRA가 있는 코덱에는 프로그램이 고른 빠르기(8000~48000Hz)를
  그대로 줍니다. 없는 코덱은 48000Hz로만 내므로, 드라이버가 가장 가까운 프레임을
  골라 빠르기를 맞춥니다. 부팅 옵션 `ac97=novra`는 VRA가 있는 카드에서도 이
  길로 가게 해서 시험합니다.
- **지연**: `SNDCTL_DSP_SETFRAGMENT`로 칸의 크기(256~4096바이트)와 쓸 칸 수를
  고릅니다. 게임은 작은 칸 몇 개로 지연을 수십 ms로 줄이고, 음악 재생기는 큰
  칸을 여러 개 써서 덜 깨어납니다. 형식이나 빠르기를 바꾸면 칸의 바이트 수를
  카드 기준으로 다시 셉니다.
- **끝내기**: `SNDCTL_DSP_SYNC`, `SNDCTL_DSP_POST`, `close`는 덜 찬 페이지도
  보냅니다. `SYNC`와 `close`는 다 들릴 때까지 기다리고, `SNDCTL_DSP_RESET`은
  쌓인 것을 버리고 바로 멈춥니다.

## OSS 호출

`/dev/dsp`(주 번호 14, 부 번호 3)는 한 번에 한 프로그램만 열 수 있습니다(둘째는
`EBUSY`). 쓰기 전용이고, 읽기로 열면 `EINVAL`입니다. 처음 열면 OSS 기본값인
8비트, 8000Hz, 모노입니다.

| 호출 | 하는 일 |
|---|---|
| `SNDCTL_DSP_SPEED`, `SETFMT`, `CHANNELS`, `STEREO` | 형식. 못 하는 값은 할 수 있는 가장 가까운 값으로 바꿔 돌려줌 |
| `GETFMTS`, `GETCAPS`, `GETBLKSIZE` | 할 수 있는 것과 칸 크기 |
| `SETFRAGMENT`, `SUBDIVIDE` | 칸 크기와 개수 |
| `GETOSPACE` | 막히지 않고 쓸 수 있는 양 |
| `GETODELAY`, `GETOPTR` | 아직 안 들린 바이트, 지금까지 재생한 바이트 |
| `SYNC`, `POST`, `RESET` | 위의 "끝내기" |
| `NONBLOCK`, `O_NONBLOCK`, `poll` | 가득 찼을 때 `EAGAIN`, 자리가 나면 `POLLOUT` |

`/dev/mixer`는 `SOUND_MIXER_VOLUME`(주 크기)과 `SOUND_MIXER_PCM`을 읽고 씁니다.
크기는 OSS처럼 왼쪽 + 오른쪽×256, 각각 0~100입니다. `SOUND_MIXER_INFO`는 카드
이름 "AC97"을 줍니다.

## 윈도우 프로그램

winrun의 winmm은 `waveOutOpen`마다 `/dev/dsp`를 열어, 프로그램의 형식(8·16·24·32비트
정수, 32비트 실수, `WAVEFORMATEXTENSIBLE`, 1~8채널)을 16비트 스테레오로 바꾸고
`waveOutSetVolume`의 크기를 곱해 보냅니다. 버퍼는 카드에 넘겼을 때가 아니라
실제로 들린 때(`GETODELAY`로 셈) 돌려주므로, 버퍼가 돌아오는 박자에 맞춰 소리를
섞는 게임의 소리가 화면과 어긋나지 않습니다. 자세한 것은
[windows.md](windows.md)에 있습니다. GLQuake는 `waveOut`으로, Quake III는 Win32
위에 쓴 작은 SDL 층의 소리 스레드가 `waveOut`으로 소리를 냅니다.

## 시험

`make check-sound`는 QEMU에 출력을 WAV 파일로 녹음하는 AC'97 카드를 붙여
Ditto를 부팅하고, `/test/sound`가 OSS 호출을 하나씩 확인한 뒤 음을 일곱 개
냅니다(`tone`, `play`, 크기를 50으로 줄인 음, 윈도우 `wavecheck.exe`가 `waveOut`으로
낸 두 음). 그다음 `tools/soundtest.py`가 녹음을 조용한 곳에서 잘라 음마다
높이(채널별로 0을 지나는 횟수), 길이, 중간에 끊긴 곳이 없는지, 크기를 잽니다.
VRA를 쓰는 경우와 `ac97=novra`로 드라이버가 빠르기를 바꾸는 경우를 모두
돌립니다.

`make check-quake`와 `make check-q3`도 데모를 재생하는 동안 카드를 붙여
녹음합니다. Quake III는 총소리와 발소리가 실제로 녹음됐는지(-40dB보다 큰 소리가
2초 넘게) 봅니다. GLQuake는 LibreQuake 데모가 timedemo에서 거의 무음이라(이
컴퓨터에서도 세 번째 데모의 0.1초만 -40dB를 넘음), 데모가 도는 내내 게임의
소리 버퍼가 카드로 흘러 녹음됐는지 봅니다.

## 아직 없는 것

- 녹음(마이크 입력), 다른 사운드 카드(HD Audio, Sound Blaster 16, virtio-sound).
- 여러 프로그램의 소리를 섞기. 한 번에 한 프로그램만 카드를 씁니다(윈도우
  프로그램은 카드가 바쁘면 시간만 맞추는 무음 장치로 갑니다).
- 녹화·재생: 소리는 기록에 들어가지 않습니다. 재생할 때 `/dev/dsp`에 쓴 것은
  그대로 다시 카드로 갑니다.
