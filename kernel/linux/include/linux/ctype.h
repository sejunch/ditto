/* linux/ctype.h: ASCII classification.  SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_CTYPE_H
#define _LKPI_LINUX_CTYPE_H
static inline int lkpi_isdigit(int c) { return c >= '0' && c <= '9'; }
static inline int lkpi_isupper(int c) { return c >= 'A' && c <= 'Z'; }
static inline int lkpi_islower(int c) { return c >= 'a' && c <= 'z'; }
static inline int lkpi_isalpha(int c) { return lkpi_isupper(c) || lkpi_islower(c); }
static inline int lkpi_isalnum(int c) { return lkpi_isalpha(c) || lkpi_isdigit(c); }
static inline int lkpi_isxdigit(int c) { return lkpi_isdigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
static inline int lkpi_isspace(int c) { return c == ' ' || (c >= '\t' && c <= '\r'); }
static inline int lkpi_isprint(int c) { return c >= 0x20 && c < 0x7f; }
static inline int lkpi_isgraph(int c) { return c > 0x20 && c < 0x7f; }
static inline int lkpi_iscntrl(int c) { return (c >= 0 && c < 0x20) || c == 0x7f; }
static inline int lkpi_ispunct(int c) { return lkpi_isgraph(c) && !lkpi_isalnum(c); }
#define isdigit(c)  lkpi_isdigit((unsigned char)(c))
#define isupper(c)  lkpi_isupper((unsigned char)(c))
#define islower(c)  lkpi_islower((unsigned char)(c))
#define isalpha(c)  lkpi_isalpha((unsigned char)(c))
#define isalnum(c)  lkpi_isalnum((unsigned char)(c))
#define isxdigit(c) lkpi_isxdigit((unsigned char)(c))
#define isspace(c)  lkpi_isspace((unsigned char)(c))
#define isprint(c)  lkpi_isprint((unsigned char)(c))
#define isgraph(c)  lkpi_isgraph((unsigned char)(c))
#define iscntrl(c)  lkpi_iscntrl((unsigned char)(c))
#define ispunct(c)  lkpi_ispunct((unsigned char)(c))
#define isascii(c)  (((unsigned char)(c)) <= 0x7f)
static inline unsigned char tolower(unsigned char c) { return lkpi_isupper(c) ? c - 'A' + 'a' : c; }
static inline unsigned char toupper(unsigned char c) { return lkpi_islower(c) ? c - 'a' + 'A' : c; }
static inline char _tolower(char c) { return c | 0x20; }
#endif
