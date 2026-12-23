/*
 * fileops: what the file manager does to files (user/win/fileops.c):
 * listing, copying and moving folders, renaming, the trash.
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"
#include "../win/fileops.c"

static char root[256];

static void put(const char *rel, const char *text)
{
    char p[FO_PATH_MAX];
    fo_join(root, rel, p, sizeof p);
    FILE *f = fopen(p, "w");
    fputs(text, f);
    fclose(f);
}

static void dir(const char *rel)
{
    char p[FO_PATH_MAX];
    fo_join(root, rel, p, sizeof p);
    mkdir(p, 0755);
}

static bool has(const char *rel, const char *text)
{
    char p[FO_PATH_MAX], buf[256] = { 0 };
    fo_join(root, rel, p, sizeof p);
    FILE *f = fopen(p, "r");
    if (!f) return false;
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    return !text || !strcmp(buf, text);
}

static void setup(void)
{
    snprintf(root, sizeof root, "/tmp/fileops-%d", (int)getpid());
    fo_remove_all(root);
    mkdir(root, 0755);
}

T(lists_folders_first_in_natural_order)
{
    setup();
    put("파일 10.txt", "x");
    put("파일 2.txt", "y");
    put("Apple", "");
    put("banana", "");
    put(".숨김", "");
    dir("폴더");
    struct fentry *v;
    int n = fo_list(root, false, &v);
    CHECK_EQ(n, 5);
    if (n == 5) {
        CHECK(!strcmp(v[0].name, "폴더") && v[0].dir);
        CHECK(!strcmp(v[1].name, "Apple"));
        CHECK(!strcmp(v[2].name, "banana"));
        CHECK(!strcmp(v[3].name, "파일 2.txt"));
        CHECK(!strcmp(v[4].name, "파일 10.txt"));
        CHECK_EQ(v[4].size, 1);
    }
    free(v);
    n = fo_list(root, true, &v);
    CHECK_EQ(n, 6);
    free(v);
    fo_remove_all(root);
}

T(names_that_are_taken_get_a_number)
{
    setup();
    put("보고서.txt", "");
    char out[FO_NAME_MAX];
    fo_unique(root, "보고서.txt", out, sizeof out);
    CHECK(!strcmp(out, "보고서 (2).txt"));
    put("보고서 (2).txt", "");
    fo_unique(root, "보고서.txt", out, sizeof out);
    CHECK(!strcmp(out, "보고서 (3).txt"));
    fo_unique(root, "새것.txt", out, sizeof out);
    CHECK(!strcmp(out, "새것.txt"));
    put(".bashrc", "");
    fo_unique(root, ".bashrc", out, sizeof out);
    CHECK(!strcmp(out, ".bashrc (2)"));
    fo_remove_all(root);
}

T(copying_and_moving_whole_folders)
{
    setup();
    dir("가");
    dir("가/속");
    put("가/속/글.txt", "안녕");
    put("가/하나", "1");
    dir("나");
    char a[FO_PATH_MAX], b[FO_PATH_MAX], made[FO_PATH_MAX];
    fo_join(root, "가", a, sizeof a);
    fo_join(root, "나", b, sizeof b);
    CHECK_EQ(fo_copy(a, b, made, sizeof made), 0);
    CHECK(has("나/가/속/글.txt", "안녕"));
    CHECK(has("나/가/하나", "1"));
    CHECK(has("가/하나", "1"));                       /* still there */
    CHECK_EQ(fo_copy(a, root, made, sizeof made), 0); /* next to itself */
    CHECK(has("가 (2)/속/글.txt", "안녕"));
    char inner[FO_PATH_MAX];
    fo_join(root, "가/속", inner, sizeof inner);
    CHECK_EQ(fo_copy(a, inner, made, sizeof made), -EINVAL);   /* into itself */
    CHECK_EQ(fo_move(a, inner, made, sizeof made), -EINVAL);
    CHECK_EQ(fo_move(a, b, made, sizeof made), 0);
    CHECK(!has("가/하나", NULL));
    CHECK(has("나/가 (2)/하나", "1"));               /* 나/가 was taken */
    CHECK_EQ(fo_move(b, root, made, sizeof made), 0); /* where it is: nothing */
    CHECK(!strcmp(made, b));
    fo_remove_all(root);
}

T(renaming_and_new_folders)
{
    setup();
    put("옛 이름", "x");
    char p[FO_PATH_MAX], made[FO_PATH_MAX];
    fo_join(root, "옛 이름", p, sizeof p);
    CHECK_EQ(fo_rename(p, "새 이름"), 0);
    CHECK(has("새 이름", "x"));
    put("다른 것", "");
    fo_join(root, "새 이름", p, sizeof p);
    CHECK_EQ(fo_rename(p, "다른 것"), -EEXIST);
    CHECK_EQ(fo_rename(p, "a/b"), -EINVAL);
    CHECK_EQ(fo_rename(p, ""), -EINVAL);
    CHECK_EQ(fo_mkdir(root, "새 폴더", made, sizeof made), 0);
    CHECK_EQ(fo_mkdir(root, "새 폴더", made, sizeof made), 0);
    struct stat st;
    fo_join(root, "새 폴더 (2)", p, sizeof p);
    CHECK(stat(p, &st) == 0 && S_ISDIR(st.st_mode));
    fo_remove_all(root);
}

T(trash_keeps_where_things_came_from)
{
    setup();
    dir("집");
    dir("일");
    put("일/메모 #1.txt", "기억");
    char home[FO_PATH_MAX], p[FO_PATH_MAX], tdir[FO_PATH_MAX], made[FO_PATH_MAX];
    fo_join(root, "집", home, sizeof home);
    fo_join(root, "일/메모 #1.txt", p, sizeof p);
    CHECK_EQ(fo_trash(home, p), 0);
    CHECK(!has("일/메모 #1.txt", NULL));
    CHECK(has("집/.local/share/Trash/files/메모 #1.txt", "기억"));
    char origin[FO_PATH_MAX];
    fo_trash_origin(home, "메모 #1.txt", origin, sizeof origin);
    CHECK(!strcmp(origin, p));
    /* the info file is the freedesktop.org one, Path= in %XX */
    char info[FO_PATH_MAX + 64], line[512] = { 0 };
    snprintf(info, sizeof info, "%s/.local/share/Trash/info/메모 #1.txt.trashinfo", home);
    FILE *f = fopen(info, "r");
    CHECK(f != NULL);
    if (f) {
        if (!fgets(line, sizeof line, f)) line[0] = 0;
        CHECK(!strcmp(line, "[Trash Info]\n"));
        if (!fgets(line, sizeof line, f)) line[0] = 0;
        CHECK(strstr(line, "%EB%A9%94%EB%AA%A8%20%231.txt") != NULL);
        fclose(f);
    }
    put("일/메모 #1.txt", "새 것");                  /* the old place is taken again */
    CHECK_EQ(fo_restore(home, "메모 #1.txt", made, sizeof made), 0);
    CHECK(has("일/메모 #1 (2).txt", "기억"));
    CHECK(access(info, F_OK) != 0);
    CHECK_EQ(fo_trash(home, p), 0);
    fo_trash_dir(home, tdir, sizeof tdir);
    CHECK_EQ(fo_trash(home, tdir), -EINVAL);         /* not the trash itself */
    CHECK_EQ(fo_empty_trash(home), 0);
    struct fentry *v;
    CHECK_EQ(fo_list(tdir, true, &v), 0);
    free(v);
    fo_remove_all(root);
}

T(telling_what_a_file_is)
{
    setup();
    put("글.txt", "한글 text\n");
    put("빈 파일", "");
    put("그림.ppm", "P6\n1 1\n255\n");
    put("광선.han", "보여주다(1)\n");
    put("실행", "#!/bin/sh\necho hi\n");
    char p[FO_PATH_MAX];
    fo_join(root, "실행", p, sizeof p);
    chmod(p, 0755);
    fo_join(root, "이진", p, sizeof p);
    FILE *f = fopen(p, "w");
    fwrite("\x7f" "ELF\0\0\0", 1, 7, f);
    fclose(f);
    /* Windows programs by their header: a program without an x bit, a DLL,
     * and a text file that only has the name */
    unsigned char pe[128] = "MZ";
    pe[0x3c] = 0x40;
    memcpy(pe + 0x40, "PE\0\0", 4);
    fo_join(root, "Setup.EXE", p, sizeof p);
    f = fopen(p, "w");
    fwrite(pe, 1, sizeof pe, f);
    fclose(f);
    pe[0x40 + 23] = 0x20;                           /* IMAGE_FILE_DLL */
    fo_join(root, "plugin.dll", p, sizeof p);
    f = fopen(p, "w");
    fwrite(pe, 1, sizeof pe, f);
    fclose(f);
    put("가짜.exe", "not a program\n");
    struct fentry *v;
    int n = fo_list(root, false, &v);
    int kinds[9] = { 0 };
    for (int i = 0; i < n; i++) {
        fo_join(root, v[i].name, p, sizeof p);
        enum fo_kind k = fo_kind(p, &v[i]);
        if (!strcmp(v[i].name, "글.txt")) kinds[0] = k == FK_TEXT;
        if (!strcmp(v[i].name, "빈 파일")) kinds[1] = k == FK_TEXT;
        if (!strcmp(v[i].name, "그림.ppm")) kinds[2] = k == FK_IMAGE;
        if (!strcmp(v[i].name, "광선.han")) kinds[3] = k == FK_HAN;
        if (!strcmp(v[i].name, "실행")) kinds[4] = k == FK_EXEC;
        if (!strcmp(v[i].name, "이진")) kinds[5] = k == FK_OTHER;
        if (!strcmp(v[i].name, "Setup.EXE")) kinds[6] = k == FK_EXEC;
        if (!strcmp(v[i].name, "plugin.dll")) kinds[7] = k == FK_OTHER;
        if (!strcmp(v[i].name, "가짜.exe")) kinds[8] = k == FK_TEXT;
    }
    free(v);
    for (int i = 0; i < 9; i++) CHECK_EQ(kinds[i], 1);
    char s[32];
    fo_size_text(512, s, sizeof s);
    CHECK(!strcmp(s, "512 바이트"));
    fo_size_text(1536, s, sizeof s);
    CHECK(!strcmp(s, "1.5 KB"));
    fo_size_text(50 * 1024 * 1024, s, sizeof s);
    CHECK(!strcmp(s, "50 MB"));
    fo_parent("/a/b/", s, sizeof s);
    CHECK(!strcmp(s, "/a"));
    fo_parent("/a", s, sizeof s);
    CHECK(!strcmp(s, "/"));
    fo_remove_all(root);
}

T_MAIN("fileops",
       TCASE(lists_folders_first_in_natural_order),
       TCASE(names_that_are_taken_get_a_number),
       TCASE(copying_and_moving_whole_folders),
       TCASE(renaming_and_new_folders),
       TCASE(trash_keeps_where_things_came_from),
       TCASE(telling_what_a_file_is))
