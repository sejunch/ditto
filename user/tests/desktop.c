/*
 * desktop: the launcher's reading of .desktop files (user/win/desktop.h).
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"
#include "../win/desktop.h"

T(an_application_makes_a_tile)
{
    struct desktop_entry e;
    CHECK(desktop_parse("[Desktop Entry]\nType=Application\nName=Text Editor\nName[ko]=텍스트 편집기\n"
                        "GenericName=Editor\nKeywords=text;plain;\nExec=gedit %U\nTerminal=false\n"
                        "[Desktop Action new-window]\nName=New Window\nExec=gedit --new-window\n", &e));
    CHECK(strcmp(e.name, "텍스트 편집기") == 0);
    CHECK(strcmp(e.exec, "gedit") == 0);
    CHECK(!e.terminal);
    CHECK(strstr(e.keys, "Text Editor") && strstr(e.keys, "Editor") && strstr(e.keys, "plain") &&
          strstr(e.keys, "gedit"));
}

T(field_codes_go_and_percent_stays)
{
    struct desktop_entry e;
    CHECK(desktop_parse("[Desktop Entry]\nType=Application\nName=Vim\nExec=/usr/bin/vim %F\nTerminal=true\n", &e));
    CHECK(strcmp(e.exec, "/usr/bin/vim") == 0);
    CHECK(e.terminal);
    CHECK(strstr(e.keys, "vim") != NULL);
    CHECK(desktop_parse("[Desktop Entry]\nType=Application\nName=P\nExec=printf 100%%\n", &e));
    CHECK(strcmp(e.exec, "printf 100%") == 0);
}

T(hidden_and_other_kinds_make_none)
{
    struct desktop_entry e;
    CHECK(!desktop_parse("[Desktop Entry]\nType=Application\nName=X\nExec=x\nNoDisplay=true\n", &e));
    CHECK(!desktop_parse("[Desktop Entry]\nType=Application\nName=X\nExec=x\nHidden=true\n", &e));
    CHECK(!desktop_parse("[Desktop Entry]\nType=Link\nName=X\nURL=https://example.com\n", &e));
    CHECK(!desktop_parse("[Desktop Entry]\nType=Application\nName=X\n", &e));
    CHECK(!desktop_parse("[Other]\nType=Application\nName=X\nExec=x\n", &e));
    CHECK(!desktop_parse("", &e));
}

T_MAIN("desktop", TCASE(an_application_makes_a_tile), TCASE(field_codes_go_and_percent_stays),
       TCASE(hidden_and_other_kinds_make_none))
