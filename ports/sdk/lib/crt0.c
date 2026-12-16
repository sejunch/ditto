/* crt0.c: program entry for Windows GUI programs built against the Ditto
   SDK headers and msvcrt.dll.  Splits the command line the way the MSVC
   startup code hands it to WinMain (the program name removed) and calls
   WinMain.  MIT licence, see LICENSE. */
#include <windows.h>
#include <stdlib.h>

int _fltused = 0x9875;          /* the MSVC ABI asks for this when floats are used */

int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int);

static char *skip_program_name(char *p)
{
    if (*p == '"') {
        p++;
        while (*p && *p != '"')
            p++;
        if (*p == '"')
            p++;
    } else {
        while (*p && *p != ' ' && *p != '\t')
            p++;
    }
    while (*p == ' ' || *p == '\t')
        p++;
    return p;
}

void WinMainCRTStartup(void)
{
    char *cmd = GetCommandLineA();
    int rc = WinMain(GetModuleHandleA(NULL), NULL, skip_program_name(cmd ? cmd : ""), SW_SHOWDEFAULT);
    exit(rc);
}
