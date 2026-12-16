/*
 * shlobj.h: shell folders and ShellExecute.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_SDK_SHLOBJ_H
#define DITTO_SDK_SHLOBJ_H
#include <windows.h>
#define CSIDL_DESKTOP 0x0000
#define CSIDL_PERSONAL 0x0005
#define CSIDL_APPDATA 0x001a
#define CSIDL_LOCAL_APPDATA 0x001c
#define CSIDL_PROGRAM_FILES 0x0026
#define CSIDL_FLAG_CREATE 0x8000
#define SHGFP_TYPE_CURRENT 0
HRESULT WINAPI SHGetFolderPathA(HWND, int, HANDLE, DWORD, LPSTR);
HINSTANCE WINAPI ShellExecuteA(HWND, LPCSTR, LPCSTR, LPCSTR, LPCSTR, INT);
#define SHGetFolderPath SHGetFolderPathA
#define ShellExecute ShellExecuteA
#endif
