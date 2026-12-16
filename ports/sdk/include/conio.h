/*
 * conio.h: console keyboard input.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef DITTO_SDK_CONIO_H
#define DITTO_SDK_CONIO_H
int _kbhit(void);
int _getch(void);
int _getche(void);
int _putch(int);
#define kbhit _kbhit
#define getch _getch
#endif
