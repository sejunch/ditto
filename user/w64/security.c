/*
 * security.c: Windows security in advapi32: SIDs, access lists (ACLs),
 * security descriptors and access tokens.
 *
 * Ditto has one kind of user and no access lists on its files or
 * objects.  So a token always holds the machine's one user, who is an
 * administrator and already elevated (as on Windows with UAC off), and
 * an access check grants what is asked.  But the formats are Windows'
 * own, built and read byte for byte as a program expects: a program
 * that builds an ACL and reads it back, or hands a security descriptor
 * to CreateFile, gets what Windows would give it.  A token made from
 * another (DuplicateTokenEx, CreateRestrictedToken) is a handle of its
 * own that remembers its integrity level, as a sandbox sets it, though
 * nothing is held back from the code that runs with it.
 *
 * SID: revision 1, sub-authority count, 6-byte authority (big-endian),
 *      count 32-bit sub-authorities
 * ACL: revision, 0, size, ace count, 0, then the ACEs
 * ACE: type, flags, size, then (for the access kinds) a mask and a SID
 * absolute security descriptor: revision, 0, control, then pointers to
 *      owner, group, SACL, DACL; self-relative: the same with offsets
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../tls/crypto.h"
#include "handle.h"
#include "w64.h"

WINAPI void *k32_LocalAlloc(UINT flags, SIZE_T n);
WINAPI void *k32_LocalFree(void *p);

/* ---- SIDs ---- */

static size_t sid_len(const uint8_t *sid)
{
    return 8 + 4 * (size_t)sid[1];
}

static uint64_t sid_authority(const uint8_t *sid)
{
    uint64_t a = 0;
    for (int i = 2; i < 8; i++) a = a << 8 | sid[i];
    return a;
}

/* a SID in buf (at least 8 + 4 * n bytes) */
static void sid_make(uint8_t *buf, uint64_t authority, int n, const uint32_t *sub)
{
    buf[0] = 1;
    buf[1] = (uint8_t)n;
    for (int i = 0; i < 6; i++) buf[2 + i] = (uint8_t)(authority >> (8 * (5 - i)));
    memcpy(buf + 8, sub, 4 * (size_t)n);
}

/* The user: S-1-5-21-<three numbers for this machine>-<1000 + uid>, a
 * local account as Windows makes them. */
static void user_sid(uint8_t *buf)
{
    uint32_t sub[5] = {21, 3502194851u, 2163415628u, 1174285573u, 1000 + (uint32_t)getuid()};
    sid_make(buf, 5, 5, sub);
}

WINAPI BOOL advapi32_EqualSid(const uint8_t *a, const uint8_t *b)
{
    if (!a || !b) return FALSE;
    return sid_len(a) == sid_len(b) && !memcmp(a, b, sid_len(a));
}

WINAPI BOOL advapi32_EqualPrefixSid(const uint8_t *a, const uint8_t *b)
{
    if (!a || !b || a[1] != b[1]) return FALSE;
    return !memcmp(a, b, a[1] ? sid_len(a) - 4 : 8);
}

WINAPI DWORD advapi32_GetLengthSid(const uint8_t *sid)
{
    return sid ? (DWORD)sid_len(sid) : 0;
}

WINAPI BOOL advapi32_IsValidSid(const uint8_t *sid)
{
    return sid && sid[0] == 1 && sid[1] <= 15;
}

WINAPI DWORD advapi32_GetSidLengthRequired(BYTE n)
{
    return 8 + 4 * (DWORD)n;
}

WINAPI BOOL advapi32_InitializeSid(uint8_t *sid, const uint8_t *authority, BYTE n)
{
    if (n > 15) {
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    sid[0] = 1;
    sid[1] = n;
    memcpy(sid + 2, authority, 6);
    memset(sid + 8, 0, 4 * (size_t)n);
    return TRUE;
}

WINAPI DWORD *advapi32_GetSidSubAuthority(uint8_t *sid, DWORD i)
{
    return (DWORD *)(sid + 8 + 4 * (size_t)i);
}

WINAPI BYTE *advapi32_GetSidSubAuthorityCount(uint8_t *sid)
{
    return sid + 1;
}

WINAPI BYTE *advapi32_GetSidIdentifierAuthority(uint8_t *sid)
{
    return sid + 2;
}

WINAPI BOOL advapi32_CopySid(DWORD len, uint8_t *dst, const uint8_t *src)
{
    if (!src || len < sid_len(src)) {
        set_error(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    memcpy(dst, src, sid_len(src));
    return TRUE;
}

WINAPI BOOL advapi32_AllocateAndInitializeSid(const uint8_t *authority, BYTE n, DWORD s0, DWORD s1, DWORD s2,
                                              DWORD s3, DWORD s4, DWORD s5, DWORD s6, DWORD s7, uint8_t **out)
{
    if (n > 8 || !out) {
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    uint32_t sub[8] = {s0, s1, s2, s3, s4, s5, s6, s7};
    uint8_t *s = k32_LocalAlloc(0x40, 8 + 4 * (size_t)n);
    if (!s) {
        set_error(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE;
    }
    s[0] = 1;
    s[1] = n;
    memcpy(s + 2, authority, 6);
    memcpy(s + 8, sub, 4 * (size_t)n);
    *out = s;
    return TRUE;
}

WINAPI void *advapi32_FreeSid(void *sid)
{
    k32_LocalFree(sid);
    return NULL;
}

/* the well-known SIDs, by WELL_KNOWN_SID_TYPE */
static const struct {
    int type;
    uint8_t authority, n;
    uint32_t sub[2];
} well_known[] = {
    {0, 0, 1, {0}},             /* WinNullSid S-1-0-0 */
    {1, 1, 1, {0}},             /* WinWorldSid S-1-1-0 (Everyone) */
    {2, 2, 1, {0}},             /* WinLocalSid */
    {3, 3, 1, {0}},             /* WinCreatorOwnerSid */
    {4, 3, 1, {1}},             /* WinCreatorGroupSid */
    {7, 5, 1, {1}},             /* WinDialupSid */
    {8, 5, 1, {2}},             /* WinNetworkSid */
    {9, 5, 1, {3}},             /* WinBatchSid */
    {10, 5, 1, {4}},            /* WinInteractiveSid */
    {11, 5, 1, {6}},            /* WinServiceSid */
    {12, 5, 1, {7}},            /* WinAnonymousSid */
    {14, 5, 1, {9}},            /* WinEnterpriseControllersSid */
    {15, 5, 1, {10}},           /* WinSelfSid */
    {17, 5, 1, {11}},           /* WinAuthenticatedUserSid */
    {18, 5, 1, {12}},           /* WinRestrictedCodeSid */
    {19, 5, 1, {13}},           /* WinTerminalServerSid */
    {20, 5, 1, {14}},           /* WinRemoteLogonIdSid */
    {22, 5, 1, {18}},           /* WinLocalSystemSid */
    {23, 5, 1, {19}},           /* WinLocalServiceSid */
    {24, 5, 1, {20}},           /* WinNetworkServiceSid */
    {25, 5, 1, {32}},           /* WinBuiltinDomainSid */
    {26, 5, 2, {32, 544}},      /* WinBuiltinAdministratorsSid */
    {27, 5, 2, {32, 545}},      /* WinBuiltinUsersSid */
    {28, 5, 2, {32, 546}},      /* WinBuiltinGuestsSid */
    {29, 5, 2, {32, 547}},      /* WinBuiltinPowerUsersSid */
    {65, 16, 1, {0}},           /* WinUntrustedLabelSid */
    {66, 16, 1, {0x1000}},      /* WinLowLabelSid */
    {67, 16, 1, {0x2000}},      /* WinMediumLabelSid */
    {68, 16, 1, {0x3000}},      /* WinHighLabelSid */
    {69, 16, 1, {0x4000}},      /* WinSystemLabelSid */
    {84, 15, 2, {2, 1}},        /* WinBuiltinAnyPackageSid S-1-15-2-1 */
    {93, 16, 1, {0x2100}},      /* WinMediumPlusLabelSid */
    {120, 15, 2, {2, 2}},       /* WinBuiltinAnyRestrictedPackageSid... S-1-15-2-2 */
};

WINAPI BOOL advapi32_CreateWellKnownSid(int type, const uint8_t *domain, uint8_t *sid, DWORD *len)
{
    for (size_t i = 0; i < sizeof well_known / sizeof *well_known; i++) {
        if (well_known[i].type != type) continue;
        DWORD need = 8 + 4 * (DWORD)well_known[i].n;
        if (!len || !sid || *len < need) {
            if (len) *len = need;
            set_error(ERROR_INSUFFICIENT_BUFFER);
            return FALSE;
        }
        sid_make(sid, well_known[i].authority, well_known[i].n, well_known[i].sub);
        *len = need;
        return TRUE;
    }
    set_error(ERROR_INVALID_PARAMETER);
    return FALSE;
}

WINAPI BOOL advapi32_IsWellKnownSid(const uint8_t *sid, int type)
{
    uint8_t buf[68];
    DWORD n = sizeof buf;
    return advapi32_CreateWellKnownSid(type, NULL, buf, &n) && advapi32_EqualSid(sid, buf);
}

/* "S-1-5-32-544" and the short names SDDL gives the common ones */
static const struct {
    const char *name;
    int type;
} sddl_names[] = {
    {"WD", 1}, {"CO", 3}, {"CG", 4}, {"NU", 8}, {"IU", 10}, {"SU", 11}, {"AN", 12}, {"PS", 15},
    {"AU", 17}, {"RC", 18}, {"SY", 22}, {"LS", 23}, {"NS", 24}, {"BA", 26}, {"BU", 27}, {"BG", 28},
    {"PU", 29}, {"LW", 66}, {"ME", 67}, {"HI", 68}, {"SI", 69}, {"AC", 84},
};

/* the SID a string names, into buf (68 bytes); the characters read */
static size_t parse_sid(const WCHAR *s, uint8_t *buf)
{
    if ((s[0] == 'S' || s[0] == 's') && s[1] == '-') {
        const WCHAR *p = s + 2;
        uint64_t v[17];
        int n = 0;
        while (n < 17 && *p >= '0' && *p <= '9') {
            uint64_t x = 0;
            while (*p >= '0' && *p <= '9') x = x * 10 + (uint64_t)(*p++ - '0');
            v[n++] = x;
            if (*p != '-') break;
            if (p[1] < '0' || p[1] > '9') break;
            p++;
        }
        if (n < 2 || v[0] != 1 || n - 2 > 15) return 0;
        uint32_t sub[15];
        for (int i = 2; i < n; i++) sub[i - 2] = (uint32_t)v[i];
        sid_make(buf, v[1], n - 2, sub);
        return (size_t)(p - s);
    }
    for (size_t i = 0; i < sizeof sddl_names / sizeof *sddl_names; i++)
        if (s[0] == (WCHAR)sddl_names[i].name[0] && s[1] == (WCHAR)sddl_names[i].name[1]) {
            DWORD n = 68;
            return advapi32_CreateWellKnownSid(sddl_names[i].type, NULL, buf, &n) ? 2 : 0;
        }
    return 0;
}

WINAPI BOOL advapi32_ConvertStringSidToSidW(const WCHAR *s, uint8_t **out)
{
    uint8_t buf[68];
    size_t n = s ? parse_sid(s, buf) : 0;
    if (!n || s[n]) {
        set_error(1337);                /* ERROR_INVALID_SID */
        return FALSE;
    }
    *out = k32_LocalAlloc(0x40, sid_len(buf));
    if (!*out) {
        set_error(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE;
    }
    memcpy(*out, buf, sid_len(buf));
    return TRUE;
}

WINAPI BOOL advapi32_ConvertStringSidToSidA(const char *s, uint8_t **out)
{
    WCHAR *w = s ? u2w(s, -1, NULL) : NULL;
    BOOL r = advapi32_ConvertStringSidToSidW(w, out);
    free(w);
    return r;
}

static int sid_text(const uint8_t *sid, char *out, size_t cap)
{
    int k = snprintf(out, cap, "S-1-%llu", (unsigned long long)sid_authority(sid));
    for (int i = 0; i < sid[1] && k > 0 && (size_t)k < cap; i++) {
        uint32_t v;
        memcpy(&v, sid + 8 + 4 * i, 4);
        k += snprintf(out + k, cap - (size_t)k, "-%u", v);
    }
    return k;
}

WINAPI BOOL advapi32_ConvertSidToStringSidW(const uint8_t *sid, WCHAR **out)
{
    if (!advapi32_IsValidSid(sid) || !out) {
        set_error(1337);
        return FALSE;
    }
    char t[200];
    sid_text(sid, t, sizeof t);
    size_t n = strlen(t);
    *out = k32_LocalAlloc(0x40, (n + 1) * 2);
    if (!*out) {
        set_error(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE;
    }
    for (size_t i = 0; i <= n; i++) (*out)[i] = (WCHAR)t[i];
    return TRUE;
}

WINAPI BOOL advapi32_ConvertSidToStringSidA(const uint8_t *sid, char **out)
{
    if (!advapi32_IsValidSid(sid) || !out) {
        set_error(1337);
        return FALSE;
    }
    char t[200];
    sid_text(sid, t, sizeof t);
    *out = k32_LocalAlloc(0x40, strlen(t) + 1);
    if (!*out) {
        set_error(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE;
    }
    strcpy(*out, t);
    return TRUE;
}

/* ---- access lists ---- */

#define ACL_REVISION 2
#define ACL_REVISION_DS 4
#define ACCESS_ALLOWED_ACE_TYPE 0
#define ACCESS_DENIED_ACE_TYPE 1
#define SYSTEM_MANDATORY_LABEL_ACE_TYPE 0x11

static WORD rd16(const uint8_t *p) { WORD v; memcpy(&v, p, 2); return v; }
static void wr16(uint8_t *p, WORD v) { memcpy(p, &v, 2); }

WINAPI BOOL advapi32_InitializeAcl(uint8_t *acl, DWORD len, DWORD rev)
{
    if (len < 8 || len > 0xffff || (rev != ACL_REVISION && rev != ACL_REVISION_DS)) {
        set_error(len < 8 ? ERROR_INSUFFICIENT_BUFFER : ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    memset(acl, 0, 8);
    acl[0] = (uint8_t)rev;
    wr16(acl + 2, (WORD)(len & ~3u));
    return TRUE;
}

/* the end of the ACEs in use */
static uint8_t *acl_end(uint8_t *acl)
{
    uint8_t *p = acl + 8;
    for (WORD i = 0, n = rd16(acl + 4); i < n; i++) p += rd16(p + 2);
    return p;
}

WINAPI BOOL advapi32_IsValidAcl(const uint8_t *acl)
{
    if (!acl || (acl[0] != ACL_REVISION && acl[0] != ACL_REVISION_DS && acl[0] != 3)) return FALSE;
    WORD size = rd16(acl + 2);
    const uint8_t *p = acl + 8;
    for (WORD i = 0, n = rd16(acl + 4); i < n; i++) {
        WORD s = rd16(p + 2);
        if (s < 4 || p + s > acl + size) return FALSE;
        p += s;
    }
    return TRUE;
}

static BOOL add_ace(uint8_t *acl, BYTE type, BYTE flags, DWORD mask, const uint8_t *sid)
{
    if (!advapi32_IsValidAcl(acl) || !advapi32_IsValidSid(sid)) {
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    size_t need = 8 + sid_len(sid);
    uint8_t *e = acl_end(acl);
    if (e + need > acl + rd16(acl + 2)) {
        set_error(1344);                /* ERROR_ALLOTTED_SPACE_EXCEEDED */
        return FALSE;
    }
    e[0] = type;
    e[1] = flags;
    wr16(e + 2, (WORD)need);
    memcpy(e + 4, &mask, 4);
    memcpy(e + 8, sid, sid_len(sid));
    wr16(acl + 4, rd16(acl + 4) + 1);
    return TRUE;
}

WINAPI BOOL advapi32_AddAccessAllowedAce(uint8_t *acl, DWORD rev, DWORD mask, const uint8_t *sid)
{
    return add_ace(acl, ACCESS_ALLOWED_ACE_TYPE, 0, mask, sid);
}

WINAPI BOOL advapi32_AddAccessAllowedAceEx(uint8_t *acl, DWORD rev, DWORD flags, DWORD mask, const uint8_t *sid)
{
    return add_ace(acl, ACCESS_ALLOWED_ACE_TYPE, (BYTE)flags, mask, sid);
}

WINAPI BOOL advapi32_AddAccessDeniedAce(uint8_t *acl, DWORD rev, DWORD mask, const uint8_t *sid)
{
    return add_ace(acl, ACCESS_DENIED_ACE_TYPE, 0, mask, sid);
}

WINAPI BOOL advapi32_AddAccessDeniedAceEx(uint8_t *acl, DWORD rev, DWORD flags, DWORD mask, const uint8_t *sid)
{
    return add_ace(acl, ACCESS_DENIED_ACE_TYPE, (BYTE)flags, mask, sid);
}

WINAPI BOOL advapi32_AddMandatoryAce(uint8_t *acl, DWORD rev, DWORD flags, DWORD policy, const uint8_t *sid)
{
    return add_ace(acl, SYSTEM_MANDATORY_LABEL_ACE_TYPE, (BYTE)flags, policy, sid);
}

WINAPI BOOL advapi32_GetAce(uint8_t *acl, DWORD i, void **ace)
{
    if (!advapi32_IsValidAcl(acl) || i >= rd16(acl + 4)) {
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    uint8_t *p = acl + 8;
    while (i--) p += rd16(p + 2);
    *ace = p;
    return TRUE;
}

WINAPI BOOL advapi32_DeleteAce(uint8_t *acl, DWORD i)
{
    void *a;
    if (!advapi32_GetAce(acl, i, &a)) return FALSE;
    uint8_t *p = a, *end = acl_end(acl);
    WORD s = rd16(p + 2);
    memmove(p, p + s, (size_t)(end - p - s));
    wr16(acl + 4, rd16(acl + 4) - 1);
    return TRUE;
}

/* ACL_REVISION_INFORMATION (1) and ACL_SIZE_INFORMATION (2) */
WINAPI BOOL advapi32_GetAclInformation(uint8_t *acl, void *buf, DWORD len, int cls)
{
    if (!advapi32_IsValidAcl(acl)) {
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (cls == 1 && len >= 4) {
        DWORD r = acl[0];
        memcpy(buf, &r, 4);
        return TRUE;
    }
    if (cls == 2 && len >= 12) {
        DWORD v[3] = {rd16(acl + 4), (DWORD)(acl_end(acl) - acl), 0};
        v[2] = rd16(acl + 2) - v[1];
        memcpy(buf, v, 12);
        return TRUE;
    }
    set_error(ERROR_INVALID_PARAMETER);
    return FALSE;
}

/* ---- security descriptors ---- */

#define SE_OWNER_DEFAULTED 0x0001
#define SE_GROUP_DEFAULTED 0x0002
#define SE_DACL_PRESENT 0x0004
#define SE_DACL_DEFAULTED 0x0008
#define SE_SACL_PRESENT 0x0010
#define SE_SACL_DEFAULTED 0x0020
#define SE_SELF_RELATIVE 0x8000

struct sd_abs {
    BYTE revision, sbz1;
    WORD control;
    uint8_t *owner, *group, *sacl, *dacl;
};

struct sd_rel {
    BYTE revision, sbz1;
    WORD control;
    DWORD owner, group, sacl, dacl;
};

/* a part of a descriptor in either form */
static uint8_t *sd_part(const void *sd, int which)
{
    const struct sd_abs *a = sd;
    if (a->control & SE_SELF_RELATIVE) {
        const struct sd_rel *r = sd;
        DWORD off = which == 0 ? r->owner : which == 1 ? r->group : which == 2 ? r->sacl : r->dacl;
        return off ? (uint8_t *)sd + off : NULL;
    }
    return which == 0 ? a->owner : which == 1 ? a->group : which == 2 ? a->sacl : a->dacl;
}

WINAPI BOOL advapi32_InitializeSecurityDescriptor(struct sd_abs *sd, DWORD rev)
{
    if (rev != 1) {
        set_error(1305);                /* ERROR_UNKNOWN_REVISION */
        return FALSE;
    }
    memset(sd, 0, sizeof *sd);
    sd->revision = 1;
    return TRUE;
}

WINAPI BOOL advapi32_IsValidSecurityDescriptor(const struct sd_abs *sd)
{
    return sd && sd->revision == 1;
}

WINAPI BOOL advapi32_SetSecurityDescriptorDacl(struct sd_abs *sd, BOOL present, uint8_t *dacl, BOOL defaulted)
{
    if (sd->control & SE_SELF_RELATIVE) {
        set_error(1340);                /* ERROR_INVALID_SECURITY_DESCR */
        return FALSE;
    }
    sd->control &= ~(SE_DACL_PRESENT | SE_DACL_DEFAULTED);
    if (present) sd->control |= SE_DACL_PRESENT | (defaulted ? SE_DACL_DEFAULTED : 0);
    sd->dacl = present ? dacl : NULL;
    return TRUE;
}

WINAPI BOOL advapi32_SetSecurityDescriptorSacl(struct sd_abs *sd, BOOL present, uint8_t *sacl, BOOL defaulted)
{
    if (sd->control & SE_SELF_RELATIVE) {
        set_error(1340);
        return FALSE;
    }
    sd->control &= ~(SE_SACL_PRESENT | SE_SACL_DEFAULTED);
    if (present) sd->control |= SE_SACL_PRESENT | (defaulted ? SE_SACL_DEFAULTED : 0);
    sd->sacl = present ? sacl : NULL;
    return TRUE;
}

WINAPI BOOL advapi32_SetSecurityDescriptorOwner(struct sd_abs *sd, uint8_t *sid, BOOL defaulted)
{
    if (sd->control & SE_SELF_RELATIVE) {
        set_error(1340);
        return FALSE;
    }
    sd->owner = sid;
    sd->control = (sd->control & ~SE_OWNER_DEFAULTED) | (defaulted ? SE_OWNER_DEFAULTED : 0);
    return TRUE;
}

WINAPI BOOL advapi32_SetSecurityDescriptorGroup(struct sd_abs *sd, uint8_t *sid, BOOL defaulted)
{
    if (sd->control & SE_SELF_RELATIVE) {
        set_error(1340);
        return FALSE;
    }
    sd->group = sid;
    sd->control = (sd->control & ~SE_GROUP_DEFAULTED) | (defaulted ? SE_GROUP_DEFAULTED : 0);
    return TRUE;
}

WINAPI BOOL advapi32_GetSecurityDescriptorDacl(const struct sd_abs *sd, BOOL *present, uint8_t **dacl, BOOL *def)
{
    *present = (sd->control & SE_DACL_PRESENT) != 0;
    *dacl = *present ? sd_part(sd, 3) : NULL;
    if (def) *def = (sd->control & SE_DACL_DEFAULTED) != 0;
    return TRUE;
}

WINAPI BOOL advapi32_GetSecurityDescriptorSacl(const struct sd_abs *sd, BOOL *present, uint8_t **sacl, BOOL *def)
{
    *present = (sd->control & SE_SACL_PRESENT) != 0;
    *sacl = *present ? sd_part(sd, 2) : NULL;
    if (def) *def = (sd->control & SE_SACL_DEFAULTED) != 0;
    return TRUE;
}

WINAPI BOOL advapi32_GetSecurityDescriptorOwner(const struct sd_abs *sd, uint8_t **sid, BOOL *def)
{
    *sid = sd_part(sd, 0);
    if (def) *def = (sd->control & SE_OWNER_DEFAULTED) != 0;
    return TRUE;
}

WINAPI BOOL advapi32_GetSecurityDescriptorGroup(const struct sd_abs *sd, uint8_t **sid, BOOL *def)
{
    *sid = sd_part(sd, 1);
    if (def) *def = (sd->control & SE_GROUP_DEFAULTED) != 0;
    return TRUE;
}

WINAPI BOOL advapi32_GetSecurityDescriptorControl(const struct sd_abs *sd, WORD *control, DWORD *rev)
{
    *control = sd->control;
    *rev = sd->revision;
    return TRUE;
}

WINAPI BOOL advapi32_SetSecurityDescriptorControl(struct sd_abs *sd, WORD mask, WORD bits)
{
    sd->control = (WORD)((sd->control & ~mask) | (bits & mask));
    return TRUE;
}

static size_t acl_size(const uint8_t *acl)
{
    return acl ? rd16(acl + 2) : 0;
}

WINAPI DWORD advapi32_GetSecurityDescriptorLength(const struct sd_abs *sd)
{
    const uint8_t *o = sd_part(sd, 0), *g = sd_part(sd, 1);
    return (DWORD)(sizeof(struct sd_rel) + (o ? sid_len(o) : 0) + (g ? sid_len(g) : 0) + acl_size(sd_part(sd, 2)) +
                   acl_size(sd_part(sd, 3)));
}

/* a self-relative copy of a descriptor in either form, into out (len bytes) */
static DWORD make_relative(const struct sd_abs *sd, uint8_t *out, DWORD len)
{
    DWORD need = advapi32_GetSecurityDescriptorLength(sd);
    if (!out || len < need) return need;
    struct sd_rel *r = (struct sd_rel *)out;
    memset(r, 0, sizeof *r);
    r->revision = 1;
    r->control = sd->control | SE_SELF_RELATIVE;
    DWORD off = sizeof *r;
    const uint8_t *parts[4] = {sd_part(sd, 0), sd_part(sd, 1), sd_part(sd, 2), sd_part(sd, 3)};
    DWORD *offs[4] = {&r->owner, &r->group, &r->sacl, &r->dacl};
    for (int i = 0; i < 4; i++) {
        if (!parts[i]) continue;
        size_t n = i < 2 ? sid_len(parts[i]) : acl_size(parts[i]);
        memcpy(out + off, parts[i], n);
        *offs[i] = off;
        off += (DWORD)n;
    }
    return need;
}

WINAPI BOOL advapi32_MakeSelfRelativeSD(const struct sd_abs *sd, uint8_t *out, DWORD *len)
{
    DWORD need = make_relative(sd, out, *len);
    if (*len < need) {
        *len = need;
        set_error(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    return TRUE;
}

/* A descriptor for an object of Ditto's: owned by the user, a DACL
 * that lets everyone do everything (Ditto has none to enforce), and the
 * medium integrity label nothing is held back by. */
#define OWNER_SECURITY_INFORMATION 1
#define GROUP_SECURITY_INFORMATION 2
#define DACL_SECURITY_INFORMATION 4
#define SACL_SECURITY_INFORMATION 8
#define LABEL_SECURITY_INFORMATION 0x10

static uint8_t *object_descriptor(DWORD what)
{
    uint8_t user[68], world[16], dacl[64];
    user_sid(user);
    DWORD n = sizeof world;
    advapi32_CreateWellKnownSid(1, NULL, world, &n);
    advapi32_InitializeAcl(dacl, sizeof dacl, ACL_REVISION);
    advapi32_AddAccessAllowedAce(dacl, ACL_REVISION, 0x1f01ff, world);     /* FILE_ALL_ACCESS */
    struct sd_abs sd;
    advapi32_InitializeSecurityDescriptor(&sd, 1);
    if (what & OWNER_SECURITY_INFORMATION) sd.owner = user;
    if (what & GROUP_SECURITY_INFORMATION) sd.group = user;
    if (what & DACL_SECURITY_INFORMATION) {
        sd.dacl = dacl;
        sd.control |= SE_DACL_PRESENT;
    }
    DWORD len = make_relative(&sd, NULL, 0);
    uint8_t *out = k32_LocalAlloc(0x40, len);
    if (out) make_relative(&sd, out, len);
    return out;
}

static DWORD security_info(DWORD what, uint8_t **owner, uint8_t **group, uint8_t **dacl, uint8_t **sacl,
                           void **sd)
{
    uint8_t *d = object_descriptor(what);
    if (!d) return ERROR_NOT_ENOUGH_MEMORY;
    if (owner) *owner = sd_part(d, 0);
    if (group) *group = sd_part(d, 1);
    if (dacl) *dacl = sd_part(d, 3);
    if (sacl) *sacl = NULL;
    if (sd) *sd = d;
    else k32_LocalFree(d);      /* the parts asked for without the descriptor: nowhere to keep them */
    return ERROR_SUCCESS;
}

WINAPI DWORD advapi32_GetSecurityInfo(HANDLE h, int type, DWORD what, uint8_t **owner, uint8_t **group,
                                      uint8_t **dacl, uint8_t **sacl, void **sd)
{
    if (!sd && (owner || group || dacl)) {
        /* Windows wants the descriptor whenever a part is asked for */
        return ERROR_INVALID_PARAMETER;
    }
    return security_info(what, owner, group, dacl, sacl, sd);
}

WINAPI DWORD advapi32_GetNamedSecurityInfoW(const WCHAR *name, int type, DWORD what, uint8_t **owner,
                                            uint8_t **group, uint8_t **dacl, uint8_t **sacl, void **sd)
{
    if (!name) return ERROR_INVALID_PARAMETER;
    if (type == 1 /* SE_FILE_OBJECT */) {
        WINAPI DWORD k32_GetFileAttributesW(const WCHAR *n);
        if (k32_GetFileAttributesW(name) == 0xffffffff) return get_error();
    }
    if (!sd && (owner || group || dacl)) return ERROR_INVALID_PARAMETER;
    return security_info(what, owner, group, dacl, sacl, sd);
}

/* Changing who may use an object: Ditto keeps no access lists, so the
 * change is taken and has nothing to change. */
WINAPI DWORD advapi32_SetSecurityInfo(HANDLE h, int type, DWORD what, void *owner, void *group, void *dacl,
                                      void *sacl)
{
    return ERROR_SUCCESS;
}

WINAPI DWORD advapi32_SetNamedSecurityInfoW(WCHAR *name, int type, DWORD what, void *owner, void *group,
                                            void *dacl, void *sacl)
{
    return name ? ERROR_SUCCESS : ERROR_INVALID_PARAMETER;
}

WINAPI BOOL advapi32_SetKernelObjectSecurity(HANDLE h, DWORD what, void *sd)
{
    return TRUE;
}

WINAPI BOOL advapi32_SetFileSecurityW(const WCHAR *name, DWORD what, void *sd)
{
    return TRUE;
}

WINAPI BOOL advapi32_GetKernelObjectSecurity(HANDLE h, DWORD what, void *sd, DWORD len, DWORD *need)
{
    uint8_t *d = object_descriptor(what);
    if (!d) {
        set_error(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE;
    }
    DWORD n = advapi32_GetSecurityDescriptorLength((struct sd_abs *)d);
    *need = n;
    BOOL ok = sd && len >= n;
    if (ok) memcpy(sd, d, n);
    else set_error(ERROR_INSUFFICIENT_BUFFER);
    k32_LocalFree(d);
    return ok;
}

/* EXPLICIT_ACCESS_W and TRUSTEE_W */
struct trustee {
    void *multiple;
    int multiple_op, form, type;
    void *name;                 /* a SID for TRUSTEE_IS_SID */
};

struct explicit_access {
    DWORD permissions;
    int mode;                   /* GRANT_ACCESS 1, SET_ACCESS 2, DENY_ACCESS 3, REVOKE_ACCESS 4 */
    DWORD inheritance;
    struct trustee trustee;
};

#define TRUSTEE_IS_SID 0
#define TRUSTEE_IS_NAME 1

WINAPI void advapi32_BuildTrusteeWithSidW(struct trustee *t, void *sid)
{
    memset(t, 0, sizeof *t);
    t->form = TRUSTEE_IS_SID;
    t->type = 0;                /* TRUSTEE_IS_UNKNOWN */
    t->name = sid;
}

/* the SID a trustee names; CURRENT_USER and the well-known names */
static const uint8_t *trustee_sid(const struct trustee *t, uint8_t *buf)
{
    if (t->form == TRUSTEE_IS_SID) return t->name;
    if (t->form == TRUSTEE_IS_NAME && t->name) {
        char *n = w2u(t->name, -1);
        const uint8_t *r = NULL;
        DWORD len = 68;
        if (n && !strcmp(n, "CURRENT_USER")) {
            user_sid(buf);
            r = buf;
        } else if (n && !strcmp(n, "Everyone") && advapi32_CreateWellKnownSid(1, NULL, buf, &len)) {
            r = buf;
        }
        free(n);
        return r;
    }
    return NULL;
}

/* SetEntriesInAcl: a new ACL (LocalAlloc'd) with the old one's ACEs
 * and the entries, deny entries first */
WINAPI DWORD advapi32_SetEntriesInAclW(ULONG n, const struct explicit_access *e, const uint8_t *old, uint8_t **out)
{
    if (!out) return ERROR_INVALID_PARAMETER;
    uint8_t bufs[64][68];
    const uint8_t *sids[64];
    if (n > 64) return ERROR_INVALID_PARAMETER;
    size_t size = 8 + (old ? (size_t)(acl_end((uint8_t *)old) - old) - 8 : 0);
    for (ULONG i = 0; i < n; i++) {
        sids[i] = trustee_sid(&e[i].trustee, bufs[i]);
        if (!sids[i]) return 1332;      /* ERROR_NONE_MAPPED */
        size += 8 + sid_len(sids[i]);
    }
    size = (size + 3) & ~(size_t)3;
    if (size > 0xffff) return ERROR_INVALID_PARAMETER;
    uint8_t *acl = k32_LocalAlloc(0x40, size);
    if (!acl) return ERROR_NOT_ENOUGH_MEMORY;
    advapi32_InitializeAcl(acl, (DWORD)size, ACL_REVISION);
    for (int pass = 0; pass < 2; pass++)
        for (ULONG i = 0; i < n; i++) {
            int deny = e[i].mode == 3;
            if (deny != (pass == 0) || e[i].mode == 4) continue;
            add_ace(acl, deny ? ACCESS_DENIED_ACE_TYPE : ACCESS_ALLOWED_ACE_TYPE, (BYTE)e[i].inheritance,
                    e[i].permissions, sids[i]);
        }
    if (old) {
        const uint8_t *p = old + 8;
        for (WORD i = 0, c = rd16(old + 4); i < c; i++) {
            WORD s = rd16(p + 2);
            int replaced = 0;
            if (p[0] <= ACCESS_DENIED_ACE_TYPE)
                for (ULONG j = 0; j < n; j++)
                    if ((e[j].mode == 2 || e[j].mode == 4) && advapi32_EqualSid(p + 8, sids[j])) replaced = 1;
            if (!replaced) {
                uint8_t *end = acl_end(acl);
                memcpy(end, p, s);
                wr16(acl + 4, rd16(acl + 4) + 1);
            }
            p += s;
        }
    }
    *out = acl;
    return ERROR_SUCCESS;
}

/* ---- access checks ---- */

struct generic_mapping {
    DWORD read, write, execute, all;
};

WINAPI void advapi32_MapGenericMask(DWORD *mask, const struct generic_mapping *m)
{
    if (*mask & 0x80000000) *mask |= m->read;
    if (*mask & 0x40000000) *mask |= m->write;
    if (*mask & 0x20000000) *mask |= m->execute;
    if (*mask & 0x10000000) *mask |= m->all;
    *mask &= 0x0fffffff;
}

/* the one user may do what is asked */
WINAPI BOOL advapi32_AccessCheck(void *sd, HANDLE token, DWORD want, const struct generic_mapping *m,
                                 void *privileges, DWORD *privileges_len, DWORD *granted, BOOL *status)
{
    DWORD mask = want;
    if (m) advapi32_MapGenericMask(&mask, m);
    if (privileges_len && *privileges_len >= 8 && privileges) memset(privileges, 0, 8);
    *granted = mask;
    *status = TRUE;
    return TRUE;
}

/* ---- tokens ---- */

#define TOKEN_PROCESS ((HANDLE)(intptr_t)-4)
#define TOKEN_THREAD ((HANDLE)(intptr_t)-5)
#define TOKEN_EFFECTIVE ((HANDLE)(intptr_t)-6)

struct token {
    struct wobj o;
    DWORD integrity;            /* the label's RID: 0x1000 low ... 0x3000 high */
    int restricted;
    int impersonation;          /* a TokenImpersonation token, not a primary one */
};

static void token_destroy(struct wobj *o)
{
    free(o);
}

static HANDLE new_token(DWORD integrity, int restricted, int impersonation)
{
    struct token *t = calloc(1, sizeof *t);
    if (!t) return NULL;
    t->o.refs = 1;
    t->o.destroy = token_destroy;
    t->integrity = integrity;
    t->restricted = restricted;
    t->impersonation = impersonation;
    HANDLE h = h_new(H_TOKEN, t, -1);
    if (!h) free(t);
    return h;
}

/* the token a handle stands for; the process's own (high, elevated)
 * for the pseudo handles */
static int token_of(HANDLE h, struct token *out)
{
    if (h == TOKEN_PROCESS || h == TOKEN_THREAD || h == TOKEN_EFFECTIVE) {
        memset(out, 0, sizeof *out);
        out->integrity = 0x3000;
        return 1;
    }
    struct token *t = h_obj(h, H_TOKEN);
    if (!t) return 0;
    *out = *t;
    return 1;
}

WINAPI BOOL advapi32_OpenProcessToken(HANDLE p, DWORD access, HANDLE *out)
{
    *out = TOKEN_PROCESS;
    return TRUE;
}

/* the thread impersonates no one */
WINAPI BOOL advapi32_OpenThreadToken(HANDLE t, DWORD access, BOOL self, HANDLE *out)
{
    if (out) *out = NULL;
    set_error(1008);                    /* ERROR_NO_TOKEN */
    return FALSE;
}

WINAPI BOOL advapi32_DuplicateTokenEx(HANDLE h, DWORD access, void *sa, int level, int type, HANDLE *out)
{
    struct token t;
    if (!token_of(h, &t) || !out) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    *out = new_token(t.integrity, t.restricted, type == 2 /* TokenImpersonation */);
    return *out ? TRUE : fail_errno();
}

WINAPI BOOL advapi32_DuplicateToken(HANDLE h, int level, HANDLE *out)
{
    return advapi32_DuplicateTokenEx(h, 0, NULL, level, 2, out);
}

WINAPI BOOL advapi32_CreateRestrictedToken(HANDLE h, DWORD flags, DWORD ndisable, void *disable, DWORD ndelete,
                                           void *del, DWORD nrestrict, void *restrict_sids, HANDLE *out)
{
    struct token t;
    if (!token_of(h, &t) || !out) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    *out = new_token(t.integrity, 1, t.impersonation);
    return *out ? TRUE : fail_errno();
}

enum {
    TOKEN_USER = 1, TOKEN_GROUPS = 2, TOKEN_PRIVILEGES = 3, TOKEN_OWNER = 4, TOKEN_PRIMARY_GROUP = 5,
    TOKEN_DEFAULT_DACL = 6, TOKEN_TYPE = 8, TOKEN_IMPERSONATION_LEVEL = 9, TOKEN_SESSION_ID = 12,
    TOKEN_RESTRICTED_SIDS = 11, TOKEN_ELEVATION_TYPE = 18, TOKEN_LINKED_TOKEN = 19, TOKEN_ELEVATION = 20,
    TOKEN_HAS_RESTRICTIONS = 21, TOKEN_INTEGRITY_LEVEL = 25, TOKEN_UI_ACCESS = 26,
    TOKEN_MANDATORY_POLICY = 27, TOKEN_LOGON_SID = 28, TOKEN_IS_APP_CONTAINER = 29,
    TOKEN_APP_CONTAINER_SID = 31,
};

/* Answers that hold a pointer into themselves (TOKEN_USER and the
 * like) are built in buf as Windows lays them out. */
WINAPI BOOL advapi32_GetTokenInformation(HANDLE token, int cls, void *buf, DWORD len, DWORD *ret)
{
    struct token t;
    if (!token_of(token, &t)) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    uint8_t tmp[256];
    DWORD n = 0;
    memset(tmp, 0, sizeof tmp);
    uint8_t *sid = tmp + 16;
    switch (cls) {
    case TOKEN_ELEVATION_TYPE: tmp[0] = 1; n = 4; break;        /* TokenElevationTypeDefault */
    case TOKEN_ELEVATION: tmp[0] = 1; n = 4; break;             /* TokenIsElevated */
    case TOKEN_TYPE: tmp[0] = t.impersonation ? 2 : 1; n = 4; break;
    case TOKEN_IMPERSONATION_LEVEL:
        if (!t.impersonation) {
            set_error(1309);            /* ERROR_NO_IMPERSONATION_TOKEN */
            return FALSE;
        }
        tmp[0] = 2;                     /* SecurityImpersonation */
        n = 4;
        break;
    case TOKEN_SESSION_ID: tmp[0] = 1; n = 4; break;
    case TOKEN_UI_ACCESS: case TOKEN_IS_APP_CONTAINER: n = 4; break;
    case TOKEN_HAS_RESTRICTIONS: tmp[0] = (uint8_t)t.restricted; n = 4; break;
    case TOKEN_MANDATORY_POLICY: tmp[0] = 1; n = 4; break;      /* TOKEN_MANDATORY_POLICY_NO_WRITE_UP */
    case TOKEN_APP_CONTAINER_SID: n = 8; break;                 /* no SID: not an app container */
    case TOKEN_USER:
    case TOKEN_OWNER:
    case TOKEN_PRIMARY_GROUP:
        user_sid(sid);
        n = 16 + (DWORD)sid_len(sid);
        break;
    case TOKEN_INTEGRITY_LEVEL: {
        uint32_t rid = t.integrity;
        sid_make(sid, 16, 1, &rid);
        memcpy(tmp + 8, &(DWORD){0x20}, 4);                     /* SE_GROUP_INTEGRITY */
        n = 16 + (DWORD)sid_len(sid);
        break;
    }
    case TOKEN_GROUPS:
    case TOKEN_LOGON_SID: {
        /* TOKEN_GROUPS: count, then SID_AND_ATTRIBUTES (pointer, attributes) each; SIDs after */
        uint32_t sub[3] = {5, 0, 0x3e7};                        /* S-1-5-5-0-999: the logon session */
        uint8_t *s = tmp + 8 + 16;
        if (cls == TOKEN_LOGON_SID) {
            sid_make(s, 5, 3, sub);
            memcpy(tmp, &(DWORD){1}, 4);
            memcpy(tmp + 16, &(DWORD){0xc0000007}, 4);          /* SE_GROUP_LOGON_ID | mandatory, enabled */
        } else {
            DWORD sl = 0, cnt = 0;
            uint8_t *p = tmp + 8 + 16 * 2;
            DWORD k = 68;
            advapi32_CreateWellKnownSid(1, NULL, p, &k);        /* Everyone */
            memcpy(tmp + 16, &(DWORD){7}, 4);
            sl += (DWORD)sid_len(p);
            cnt++;
            k = 68;
            advapi32_CreateWellKnownSid(26, NULL, p + sl, &k);  /* Administrators */
            memcpy(tmp + 32, &(DWORD){0xf}, 4);
            cnt++;
            memcpy(tmp, &cnt, 4);
            s = p;
            n = 8 + 16 * cnt + sl + (DWORD)sid_len(p + sl);
            if (len >= n && buf) {
                memcpy(buf, tmp, n);
                uint8_t *b = buf;
                void *a0 = b + 8 + 32, *a1 = b + 8 + 32 + sl;
                memcpy(b + 8, &a0, 8);
                memcpy(b + 24, &a1, 8);
            }
            if (ret) *ret = n;
            if (!buf || len < n) {
                set_error(ERROR_INSUFFICIENT_BUFFER);
                return FALSE;
            }
            return TRUE;
        }
        n = 8 + 16 + (DWORD)sid_len(s);
        if (len >= n && buf) {
            memcpy(buf, tmp, n);
            void *a = (uint8_t *)buf + 24;
            memcpy((uint8_t *)buf + 8, &a, 8);
        }
        if (ret) *ret = n;
        if (!buf || len < n) {
            set_error(ERROR_INSUFFICIENT_BUFFER);
            return FALSE;
        }
        return TRUE;
    }
    case TOKEN_RESTRICTED_SIDS:
    case TOKEN_PRIVILEGES:
        n = 4;                          /* none */
        break;
    case TOKEN_DEFAULT_DACL:
        n = 8;                          /* no default DACL */
        break;
    default:
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (ret) *ret = n;
    if (!buf || len < n) {
        set_error(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    memcpy(buf, tmp, n);
    if (cls == TOKEN_USER || cls == TOKEN_OWNER || cls == TOKEN_PRIMARY_GROUP || cls == TOKEN_INTEGRITY_LEVEL) {
        void *p = (uint8_t *)buf + 16;
        memcpy(buf, &p, 8);             /* the SID's pointer, then (for the groups) attributes */
    }
    return TRUE;
}

/* the integrity level is the one thing kept */
WINAPI BOOL advapi32_SetTokenInformation(HANDLE token, int cls, const void *buf, DWORD len)
{
    struct token *t = h_obj(token, H_TOKEN);
    if (cls == TOKEN_INTEGRITY_LEVEL && t && buf && len >= 16) {
        const uint8_t *sid;
        memcpy(&sid, buf, 8);
        if (advapi32_IsValidSid(sid) && sid[1] == 1) memcpy(&t->integrity, sid + 8, 4);
    }
    return TRUE;
}

/* Every group the program asks about holds this user: it is the
 * machine's one user, and its administrator. */
WINAPI BOOL advapi32_CheckTokenMembership(HANDLE token, const uint8_t *sid, BOOL *is)
{
    if (!is) {
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    *is = sid != NULL;
    return TRUE;
}

WINAPI BOOL advapi32_AdjustTokenPrivileges(HANDLE token, BOOL disable_all, void *state, DWORD len, void *prev,
                                           DWORD *ret)
{
    if (ret) *ret = 0;
    set_error(ERROR_SUCCESS);
    return TRUE;
}

struct luid {
    DWORD low;
    LONG high;
};

/* privileges by name, numbered as Windows does (SE_*_PRIVILEGE) */
WINAPI BOOL advapi32_LookupPrivilegeValueW(const WCHAR *system, const WCHAR *name, struct luid *out)
{
    static const char *const names[] = {
        NULL, NULL, "SeCreateTokenPrivilege", "SeAssignPrimaryTokenPrivilege", "SeLockMemoryPrivilege",
        "SeIncreaseQuotaPrivilege", "SeMachineAccountPrivilege", "SeTcbPrivilege", "SeSecurityPrivilege",
        "SeTakeOwnershipPrivilege", "SeLoadDriverPrivilege", "SeSystemProfilePrivilege", "SeSystemtimePrivilege",
        "SeProfileSingleProcessPrivilege", "SeIncreaseBasePriorityPrivilege", "SeCreatePagefilePrivilege",
        "SeCreatePermanentPrivilege", "SeBackupPrivilege", "SeRestorePrivilege", "SeShutdownPrivilege",
        "SeDebugPrivilege", "SeAuditPrivilege", "SeSystemEnvironmentPrivilege", "SeChangeNotifyPrivilege",
    };
    char *n = name ? w2u(name, -1) : NULL;
    for (size_t i = 2; n && i < sizeof names / sizeof *names; i++)
        if (!strcmp(n, names[i])) {
            out->low = (DWORD)i;
            out->high = 0;
            free(n);
            return TRUE;
        }
    free(n);
    set_error(1313);                    /* ERROR_NO_SUCH_PRIVILEGE */
    return FALSE;
}

WINAPI BOOL advapi32_SetThreadToken(HANDLE *thread, HANDLE token)
{
    return TRUE;
}

WINAPI BOOL advapi32_ImpersonateLoggedOnUser(HANDLE token)
{
    return TRUE;
}

WINAPI BOOL advapi32_RevertToSelf(void)
{
    return TRUE;
}

/* ---- the event log ---- */

/* There is no event log service: a source opens, and its reports are
 * written to no one, as when the log is full and set not to keep more. */
#define EVENT_SOURCE ((HANDLE)(intptr_t)0x5e00)

WINAPI HANDLE advapi32_RegisterEventSourceW(const WCHAR *server, const WCHAR *source)
{
    return EVENT_SOURCE;
}

WINAPI HANDLE advapi32_RegisterEventSourceA(const char *server, const char *source)
{
    return EVENT_SOURCE;
}

WINAPI BOOL advapi32_ReportEventW(HANDLE log, WORD type, WORD category, DWORD id, void *sid, WORD nstrings,
                                  DWORD ndata, const WCHAR **strings, void *data)
{
    return log == EVENT_SOURCE;
}

WINAPI BOOL advapi32_DeregisterEventSource(HANDLE log)
{
    return log == EVENT_SOURCE;
}

/* ---- processes as another user ---- */

struct startupinfo;
struct proc_info;
WINAPI BOOL k32_CreateProcessW(const WCHAR *app, WCHAR *cmd, void *psa, void *tsa, BOOL inherit, DWORD flags,
                               void *env, const WCHAR *dir, struct startupinfo *si, struct proc_info *pi);

/* The token's user is the one user, so the process is an ordinary one;
 * its integrity level isn't enforced either. */
WINAPI BOOL advapi32_CreateProcessAsUserW(HANDLE token, const WCHAR *app, WCHAR *cmd, void *psa, void *tsa,
                                          BOOL inherit, DWORD flags, void *env, const WCHAR *dir,
                                          struct startupinfo *si, struct proc_info *pi)
{
    struct token t;
    if (!token_of(token, &t)) {
        set_error(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    return k32_CreateProcessW(app, cmd, psa, tsa, inherit, flags, env, dir, si, pi);
}

/* ---- Event Tracing for Windows ----
 * No trace session ever listens: a provider registers, finds itself
 * disabled, and what it writes goes nowhere, as when no tool traces. */

static uint64_t etw_next = 1;

WINAPI ULONG advapi32_EventRegister(const void *guid, void *cb, void *ctx, uint64_t *handle)
{
    if (handle) *handle = __atomic_fetch_add(&etw_next, 1, __ATOMIC_SEQ_CST);
    return ERROR_SUCCESS;
}

WINAPI ULONG advapi32_EventUnregister(uint64_t handle)
{
    return ERROR_SUCCESS;
}

WINAPI ULONG advapi32_EventSetInformation(uint64_t handle, int cls, void *buf, ULONG len)
{
    return ERROR_SUCCESS;
}

WINAPI BOOL advapi32_EventEnabled(uint64_t handle, const void *desc)
{
    return FALSE;
}

WINAPI BOOL advapi32_EventProviderEnabled(uint64_t handle, BYTE level, uint64_t keyword)
{
    return FALSE;
}

WINAPI ULONG advapi32_EventWrite(uint64_t handle, const void *desc, ULONG n, void *data)
{
    return ERROR_SUCCESS;
}

WINAPI ULONG advapi32_EventWriteTransfer(uint64_t handle, const void *desc, const void *id, const void *rel,
                                         ULONG n, void *data)
{
    return ERROR_SUCCESS;
}

WINAPI ULONG advapi32_EventWriteEx(uint64_t handle, const void *desc, uint64_t filter, ULONG flags, const void *id,
                                   const void *rel, ULONG n, void *data)
{
    return ERROR_SUCCESS;
}

WINAPI ULONG advapi32_EventWriteString(uint64_t handle, BYTE level, uint64_t keyword, const WCHAR *s)
{
    return ERROR_SUCCESS;
}

WINAPI ULONG advapi32_EventActivityIdControl(ULONG code, void *id)
{
    if (id && code == 3 /* EVENT_ACTIVITY_CTRL_CREATE_ID */) {
        WINAPI BOOL bcp_ProcessPrng(void *buf, SIZE_T n);
        bcp_ProcessPrng(id, 16);
    } else if (id && (code == 1 || code == 4)) {
        memset(id, 0, 16);              /* GET_ID, GET_SET_ID: none set */
    }
    return ERROR_SUCCESS;
}

WINAPI ULONG advapi32_RegisterTraceGuidsW(void *cb, void *ctx, const void *guid, ULONG n, void *regs,
                                          const WCHAR *mof, const WCHAR *res, uint64_t *handle)
{
    if (handle) *handle = __atomic_fetch_add(&etw_next, 1, __ATOMIC_SEQ_CST);
    return ERROR_SUCCESS;
}

WINAPI ULONG advapi32_UnregisterTraceGuids(uint64_t handle)
{
    return ERROR_SUCCESS;
}

WINAPI ULONG advapi32_TraceEvent(uint64_t session, void *header)
{
    return ERROR_SUCCESS;
}

/* only a provider's callback is given a logger handle; none is */
WINAPI uint64_t advapi32_GetTraceLoggerHandle(void *buf)
{
    set_error(ERROR_INVALID_HANDLE);
    return (uint64_t)-1;
}

WINAPI ULONG advapi32_GetTraceEnableFlags(uint64_t logger)
{
    return 0;
}

WINAPI BYTE advapi32_GetTraceEnableLevel(uint64_t logger)
{
    return 0;
}

/* ---- app containers ---- */

/* DeriveAppContainerSidFromAppContainerName: S-1-15-2 and seven numbers
 * from the SHA-256 of the name in lower case, as Windows makes it */
WINAPI int32_t userenv_DeriveAppContainerSidFromAppContainerName(const WCHAR *name, uint8_t **out)
{
    if (!name || !out) return (int32_t)0x80070057;     /* E_INVALIDARG */
    sha256_ctx c;
    sha256_init(&c);
    for (const WCHAR *p = name; *p; p++) {
        WCHAR ch = *p >= 'A' && *p <= 'Z' ? *p + 32 : *p;
        uint8_t b[2] = {(uint8_t)ch, (uint8_t)(ch >> 8)};
        sha256_update(&c, b, 2);
    }
    uint8_t d[32];
    sha256_final(&c, d);
    DWORD s[7];
    for (int i = 0; i < 7; i++) memcpy(&s[i], d + 4 * i, 4);
    static const uint8_t app_package_authority[6] = {0, 0, 0, 0, 0, 15};
    if (!advapi32_AllocateAndInitializeSid(app_package_authority, 8, 2, s[0], s[1], s[2], s[3], s[4], s[5], s[6],
                                           out))
        return (int32_t)0x8007000E;                     /* E_OUTOFMEMORY */
    return 0;
}
