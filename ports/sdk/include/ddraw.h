/*
 * ddraw.h: only the DirectDraw interface pointer types, which programs
 * that draw with OpenGL still declare (as GLQuake's winquake.h does).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_SDK_DDRAW_H
#define DITTO_SDK_DDRAW_H
#include <windows.h>
#define DD_OK 0
typedef struct IDirectDraw *LPDIRECTDRAW;
typedef struct IDirectDrawSurface *LPDIRECTDRAWSURFACE;
typedef struct IDirectDrawPalette *LPDIRECTDRAWPALETTE;
typedef struct IDirectDrawClipper *LPDIRECTDRAWCLIPPER;
#endif
