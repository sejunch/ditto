# 글꼴 (fonts)

Ditto의 화면 콘솔은 **GNU Unifont 15.1.01**의 일부를 씁니다. 반각 글자는
8×16, 한글 같은 전각 글자는 16×16 픽셀입니다.

| 파일 | 내용 |
|------|------|
| `unifont-ditto.hex` | Unifont에서 콘솔에 필요한 블록만 고른 것 (`tools/fontsubset.py`로 만듦): 라틴, 그리스, 키릴, 문장 부호, 화살표, 수학 기호, 상자 그리기, 도형, 한글 자모와 호환 자모, 한글 음절 11,172자 전부, 가나, 전각 기호. 한자는 넣지 않았습니다. |
| `COPYING.GPL-2` | GNU 일반 공중 사용 허가서 2판 전문 |

빌드하면 `tools/mkfont.py`가 이 파일을 이진 글꼴 `ditto-16.font`로 바꾸고
(형식: `kernel/include/uapi/ditto/font.h`), 이미지의
`/usr/share/fonts/ditto-16.font`에 넣습니다. 커널은 부팅할 때 이 파일을
읽어 씁니다.

## 라이선스

Unifont 글리프는 **GPL 2판 이상**이며, 글꼴을 문서에 넣어 쓰는 것을
허용하는 *font embedding exception*이 붙어 있습니다. Ditto의 나머지는 MIT
라이선스이므로, 글꼴은 커널에 컴파일해 넣지 않고 **따로 된 파일**로 두어
실행 중에 읽습니다. 커널과 글꼴은 함께 배포될 뿐 하나의 저작물이
아닙니다. 이 디렉터리의 파일(그리고 이미지 안의 `/usr/share/fonts/`)만
GPL을 따르며, 원본(`unifont-ditto.hex`)이 함께 있습니다.

Unifont의 저작권자 (Debian `unifont` 패키지의 copyright 파일 기준)와 허가 문구:

    Copyright (C) 1998-?    Jungshik Shin
                  1998-2014 Roman Czyborra
                  2004-2013 Qianqian Fang
                  2005      Luis Alejandro Gonzalez Miranda
                  2007-2019 Paul Hardy <unifoundry@unifoundry.com>
                  2013-2014 Andrew Miller
                  2017-2019 David Corbett
                  2018      Johnnie Weaver

    This font is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.

    As a special exception, if you create a document which uses this
    font, and embed this font or unaltered portions of this font into
    the document, this font does not by itself cause the resulting
    document to be covered by the GNU General Public License.  This
    exception does not however invalidate any other reasons why the
    document might be covered by the GNU General Public License.  If you
    modify this font, you may extend this exception to your version of
    the font, but you are not obligated to do so.  If you do not wish to
    do so, delete this exception statement from your version.

원본: <https://unifoundry.com/unifont/>

다른 글꼴을 쓰려면 같은 `.hex` 형식(한 줄에 `코드포인트:비트맵`, 16줄짜리
8 또는 16픽셀 폭)으로 `fonts/`에 넣고 다시 빌드하면 됩니다.
