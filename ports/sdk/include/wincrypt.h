/*
 * wincrypt.h: the parts of CryptoAPI that seed random numbers.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_SDK_WINCRYPT_H
#define DITTO_SDK_WINCRYPT_H
#include <windows.h>
typedef ULONG_PTR HCRYPTPROV;
#define PROV_RSA_FULL 1
#define CRYPT_VERIFYCONTEXT 0xF0000000
#define CRYPT_SILENT 0x40
BOOL WINAPI CryptAcquireContextA(HCRYPTPROV *, LPCSTR, LPCSTR, DWORD, DWORD);
BOOL WINAPI CryptGenRandom(HCRYPTPROV, DWORD, BYTE *);
BOOL WINAPI CryptReleaseContext(HCRYPTPROV, DWORD);
#define CryptAcquireContext CryptAcquireContextA
#endif
