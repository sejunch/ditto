/*
 * appsearch: the app launcher's search (user/win/appsearch.h).
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"
#include "../win/appsearch.h"

T(empty_query_shows_everything)
{
    CHECK(appsearch_match("", "터미널"));
    CHECK(appsearch_match("  ", "시계"));
}

T(pieces_of_the_name)
{
    CHECK(appsearch_match("터미", "터미널"));
    CHECK(appsearch_match("미널", "터미널"));
    CHECK(!appsearch_match("널터", "터미널"));
    CHECK(appsearch_match("동굴", "빛 동굴 (3D 게임)"));
    CHECK(appsearch_match("빛동굴", "빛 동굴 (3D 게임)"));         /* spaces don't count */
}

T(latin_ignores_case)
{
    CHECK(appsearch_match("fire", "Firefox"));
    CHECK(appsearch_match("FOX", "Firefox"));
    CHECK(appsearch_match("opengl", "빛 동굴 (OpenGL 판)"));
    CHECK(!appsearch_match("chrome", "Firefox"));
}

T(initial_consonants)
{
    CHECK(appsearch_match("ㄱㄹㅍ", "그림판"));
    CHECK(appsearch_match("ㄹㅍ", "그림판"));
    CHECK(appsearch_match("ㅌㅁㄴ", "터미널"));
    CHECK(appsearch_match("그ㄹ", "그림판"));
    CHECK(!appsearch_match("ㄱㄹㅌ", "그림판"));
    CHECK(!appsearch_match("ㅎ", "그림판"));
}

T(syllable_being_typed)
{
    CHECK(appsearch_match("그", "그림판"));
    CHECK(appsearch_match("ㄱ", "그림판"));
    CHECK(appsearch_match("글", "그림판"));           /* 그 + ㄹ, before 리 */
    CHECK(appsearch_match("시", "시스템 정보"));
    CHECK(appsearch_match("싯", "시스템 정보"));
    CHECK(!appsearch_match("가", "그림판"));
}

T_MAIN("appsearch", TCASE(empty_query_shows_everything), TCASE(pieces_of_the_name),
       TCASE(latin_ignores_case), TCASE(initial_consonants), TCASE(syllable_being_typed))
