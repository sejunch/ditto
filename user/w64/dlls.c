/*
 * dlls.c: the table of the system DLLs whose functions are listed here
 * by hand rather than found in the sources at build time, and the
 * smaller of those DLLs themselves.
 *
 * A function here is named like the others, by its DLL (dbghelp's
 * SymInitializeW is dbghelp_SymInitializeW), and is listed once in
 * MORE_EXPORTS below; exports.c looks in this table after the made one.
 * The DLL must also be in exports.c's groups to be known at all.
 *
 * dbghelp: the symbol functions a crash reporter or a profiler calls to
 * name the code at an address.  winrun has no PDB files to read, so a
 * symbol is the module and the offset in it, and source lines are not
 * known; the module list is the loader's.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "w64.h"

/* ---- dbghelp ---- */

static DWORD sym_options;

WINAPI BOOL dbghelp_SymInitializeW(HANDLE process, const WCHAR *path, BOOL invade)
{
    return TRUE;
}

WINAPI BOOL dbghelp_SymInitialize(HANDLE process, const char *path, BOOL invade)
{
    return TRUE;
}

WINAPI BOOL dbghelp_SymCleanup(HANDLE process)
{
    return TRUE;
}

WINAPI DWORD dbghelp_SymSetOptions(DWORD options)
{
    sym_options = options;
    return sym_options;
}

WINAPI DWORD dbghelp_SymGetOptions(void)
{
    return sym_options;
}

/* SymLoadModule64: the loader already knows every module; the base */
WINAPI uint64_t dbghelp_SymLoadModule64(HANDLE process, HANDLE file, const char *image, const char *module,
                                        uint64_t base, DWORD size)
{
    return base;
}

/* IMAGEHLP_MODULE64, as far as the fields that are filled */
struct imagehlp_module64 {
    DWORD size_of_struct;
    DWORD pad0;
    uint64_t base_of_image;
    DWORD image_size;
    DWORD time_date_stamp;
    DWORD check_sum;
    DWORD num_syms;
    DWORD sym_type;
    char module_name[32];
    char image_name[256];
    char loaded_image_name[256];
};

WINAPI BOOL dbghelp_SymGetModuleInfo64(HANDLE process, uint64_t addr, struct imagehlp_module64 *info)
{
    struct pe_image *im = w64_module_at((void *)addr);
    if (!im || !info || info->size_of_struct < sizeof *info) {
        set_error(ERROR_MOD_NOT_FOUND);
        return FALSE;
    }
    DWORD n = info->size_of_struct;
    memset((uint8_t *)info + 4, 0, sizeof *info - 4);
    info->size_of_struct = n;
    info->base_of_image = (uint64_t)im->base;
    info->image_size = (DWORD)im->size;
    info->sym_type = 0;                 /* SymNone: no symbols loaded */
    const char *b = strrchr(im->path, '/');
    b = b ? b + 1 : im->path;
    snprintf(info->module_name, sizeof info->module_name, "%.*s", (int)strcspn(b, "."), b);
    char *win = unix_to_win(im->path);
    const char *w = win ? win : im->path;
    size_t wl = strlen(w);
    if (wl >= sizeof info->image_name) wl = sizeof info->image_name - 1;
    memcpy(info->image_name, w, wl);
    memcpy(info->loaded_image_name, w, wl);
    free(win);
    return TRUE;
}

/* Without PDB files there are no names inside a module. */
WINAPI BOOL dbghelp_SymFromAddr(HANDLE process, uint64_t addr, uint64_t *disp, void *sym)
{
    set_error(ERROR_MOD_NOT_FOUND);
    return FALSE;
}

WINAPI BOOL dbghelp_SymFromAddrW(HANDLE process, uint64_t addr, uint64_t *disp, void *sym)
{
    set_error(ERROR_MOD_NOT_FOUND);
    return FALSE;
}

WINAPI BOOL dbghelp_SymGetLineFromAddr64(HANDLE process, uint64_t addr, DWORD *disp, void *line)
{
    set_error(ERROR_MOD_NOT_FOUND);
    return FALSE;
}

WINAPI BOOL dbghelp_SymGetLineFromAddrW64(HANDLE process, uint64_t addr, DWORD *disp, void *line)
{
    set_error(ERROR_MOD_NOT_FOUND);
    return FALSE;
}

typedef BOOL(WINAPI *enum_loaded_cb)(const char *name, uint64_t base, ULONG size, void *ctx);
typedef BOOL(WINAPI *enum_loaded_cbw)(const WCHAR *name, uint64_t base, ULONG size, void *ctx);

/* each module the loader has, with its Windows path */
WINAPI BOOL dbghelp_EnumerateLoadedModules64(HANDLE process, enum_loaded_cb cb, void *ctx)
{
    for (int i = 0; i < w64_nmodules; i++) {
        struct pe_image *im = w64_modules[i];
        if (!im || !im->base || im->failed) continue;
        char *win = unix_to_win(im->path);
        BOOL go = cb(win ? win : im->path, (uint64_t)im->base, (ULONG)im->size, ctx);
        free(win);
        if (!go) break;
    }
    return TRUE;
}

WINAPI BOOL dbghelp_EnumerateLoadedModulesW64(HANDLE process, enum_loaded_cbw cb, void *ctx)
{
    for (int i = 0; i < w64_nmodules; i++) {
        struct pe_image *im = w64_modules[i];
        if (!im || !im->base || im->failed) continue;
        char *win = unix_to_win(im->path);
        WCHAR *w = u2w(win ? win : im->path, -1, NULL);
        free(win);
        BOOL go = w ? cb(w, (uint64_t)im->base, (ULONG)im->size, ctx) : TRUE;
        free(w);
        if (!go) break;
    }
    return TRUE;
}

WINAPI BOOL dbghelp_EnumerateLoadedModules(HANDLE process, enum_loaded_cb cb, void *ctx)
{
    return dbghelp_EnumerateLoadedModules64(process, cb, ctx);
}

/* the function table entry, as RtlLookupFunctionEntry finds it */
WINAPI void *dbghelp_SymFunctionTableAccess64(HANDLE process, uint64_t addr)
{
    WINAPI void *nt_RtlLookupFunctionEntry(uint64_t pc, uint64_t *base, void *history);
    uint64_t base;
    return nt_RtlLookupFunctionEntry(addr, &base, NULL);
}

WINAPI uint64_t dbghelp_SymGetModuleBase64(HANDLE process, uint64_t addr)
{
    struct pe_image *im = w64_module_at((void *)addr);
    return im ? (uint64_t)im->base : 0;
}

/* MiniDumpWriteDump: no dump is written */
WINAPI BOOL dbghelp_MiniDumpWriteDump(HANDLE process, DWORD pid, HANDLE file, int type, void *exc, void *user,
                                      void *cb)
{
    set_error(ERROR_CALL_NOT_IMPLEMENTED);
    return FALSE;
}

/* ImageNtHeader: the NT headers of a mapped image */
WINAPI void *dbghelp_ImageNtHeader(void *base)
{
    uint8_t *b = base;
    if (!b || b[0] != 'M' || b[1] != 'Z') return NULL;
    uint8_t *nt = b + *(uint32_t *)(b + 0x3c);
    return memcmp(nt, "PE\0\0", 4) ? NULL : nt;
}


/* ---- rpcrt4: UUIDs ---- */

#define RPC_S_OK 0
#define RPC_S_INVALID_STRING_UUID 1705

struct uuid {
    uint32_t a;
    uint16_t b, c;
    uint8_t d[8];
};

/* a random (version 4) UUID */
WINAPI LONG rpcrt4_UuidCreate(struct uuid *u)
{
    WINAPI BOOL bcp_ProcessPrng(void *buf, SIZE_T n);
    bcp_ProcessPrng(u, sizeof *u);
    u->c = (uint16_t)((u->c & 0x0fff) | 0x4000);
    u->d[0] = (uint8_t)((u->d[0] & 0x3f) | 0x80);
    return RPC_S_OK;
}

WINAPI LONG rpcrt4_UuidCreateSequential(struct uuid *u)
{
    return rpcrt4_UuidCreate(u);
}

static void uuid_text(const struct uuid *u, char out[37])
{
    snprintf(out, 37, "%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x", u->a, u->b, u->c, u->d[0], u->d[1],
             u->d[2], u->d[3], u->d[4], u->d[5], u->d[6], u->d[7]);
}

WINAPI LONG rpcrt4_UuidToStringA(const struct uuid *u, char **out)
{
    *out = malloc(37);
    if (!*out) return 14;           /* RPC_S_OUT_OF_MEMORY */
    uuid_text(u, *out);
    return RPC_S_OK;
}

WINAPI LONG rpcrt4_UuidToStringW(const struct uuid *u, WCHAR **out)
{
    char t[37];
    uuid_text(u, t);
    *out = malloc(37 * sizeof(WCHAR));
    if (!*out) return 14;
    for (int i = 0; i < 37; i++) (*out)[i] = (unsigned char)t[i];
    return RPC_S_OK;
}

static int hex(int c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* "xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx"; NULL is the nil UUID */
static LONG uuid_parse(const WCHAR *s, struct uuid *u)
{
    memset(u, 0, sizeof *u);
    if (!s) return RPC_S_OK;
    uint8_t b[16];
    int k = 0;
    for (int i = 0; i < 36; i++) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (s[i] != '-') return RPC_S_INVALID_STRING_UUID;
            continue;
        }
        int h = s[i] < 128 ? hex(s[i]) : -1, l = s[i + 1] < 128 ? hex(s[i + 1]) : -1;
        if (h < 0 || l < 0) return RPC_S_INVALID_STRING_UUID;
        b[k++] = (uint8_t)(h << 4 | l);
        i++;
    }
    if (s[36]) return RPC_S_INVALID_STRING_UUID;
    u->a = (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
    u->b = (uint16_t)(b[4] << 8 | b[5]);
    u->c = (uint16_t)(b[6] << 8 | b[7]);
    memcpy(u->d, b + 8, 8);
    return RPC_S_OK;
}

WINAPI LONG rpcrt4_UuidFromStringW(const WCHAR *s, struct uuid *u)
{
    return uuid_parse(s, u);
}

WINAPI LONG rpcrt4_UuidFromStringA(const char *s, struct uuid *u)
{
    WCHAR w[40];
    if (!s) return uuid_parse(NULL, u);
    size_t i = 0;
    for (; s[i] && i < 39; i++) w[i] = (unsigned char)s[i];
    w[i] = 0;
    return uuid_parse(w, u);
}

WINAPI LONG rpcrt4_RpcStringFreeA(char **s)
{
    free(*s);
    *s = NULL;
    return RPC_S_OK;
}

WINAPI LONG rpcrt4_RpcStringFreeW(WCHAR **s)
{
    free(*s);
    *s = NULL;
    return RPC_S_OK;
}

/* ---- iphlpapi: the network interfaces ----
 * winrun doesn't yet describe Ditto's network interfaces in Windows'
 * terms: the lists come back empty (ERROR_NO_DATA), which a program
 * takes as no adapter being up, and asking to hear of changes works
 * but no change is ever told. */

#define NO_ERROR 0
#define ERROR_NOT_FOUND_ 1168

typedef void(WINAPI *ip_change_cb)(void *ctx, void *row, int type);

static DWORD WINAPI initial_notification(void *arg)
{
    void **a = arg;
    ((ip_change_cb)a[0])(a[1], NULL, 3);    /* MibInitialNotification */
    free(a);
    return 0;
}

WINAPI DWORD iphlpapi_NotifyIpInterfaceChange(WORD family, ip_change_cb cb, void *ctx, BYTE initial, HANDLE *out)
{
    static uintptr_t next = 0x6100;
    if (!out || !cb) return ERROR_INVALID_PARAMETER;
    *out = (HANDLE)__atomic_add_fetch(&next, 4, __ATOMIC_SEQ_CST);
    if (initial) {
        /* Windows tells the first one from a thread of its own */
        WINAPI HANDLE k32_CreateThread(void *sa, SIZE_T stack, DWORD(WINAPI *fn)(void *), void *arg, DWORD flags,
                                       DWORD *tid);
        WINAPI BOOL k32_CloseHandle(HANDLE h);
        void **a = malloc(2 * sizeof *a);
        if (a) {
            a[0] = (void *)cb;
            a[1] = ctx;
            HANDLE t = k32_CreateThread(NULL, 64 << 10, initial_notification, a, 0, NULL);
            if (t) k32_CloseHandle(t);
            else free(a);
        }
    }
    return NO_ERROR;
}

WINAPI DWORD iphlpapi_NotifyRouteChange2(WORD family, void *cb, void *ctx, BYTE initial, HANDLE *out)
{
    if (out) *out = (HANDLE)(uintptr_t)0x6000;
    return NO_ERROR;
}

WINAPI DWORD iphlpapi_NotifyUnicastIpAddressChange(WORD family, void *cb, void *ctx, BYTE initial, HANDLE *out)
{
    if (out) *out = (HANDLE)(uintptr_t)0x6004;
    return NO_ERROR;
}

WINAPI DWORD iphlpapi_CancelMibChangeNotify2(HANDLE h)
{
    return NO_ERROR;
}

WINAPI void iphlpapi_FreeMibTable(void *t)
{
    free(t);
}

WINAPI ULONG iphlpapi_GetAdaptersAddresses(ULONG family, ULONG flags, void *reserved, void *buf, ULONG *size)
{
    if (!size) return ERROR_INVALID_PARAMETER;
    return ERROR_NO_DATA;
}

WINAPI DWORD iphlpapi_GetAdaptersInfo(void *buf, ULONG *size)
{
    if (!size) return ERROR_INVALID_PARAMETER;
    return ERROR_NO_DATA;
}

/* MIB_IPINTERFACE_TABLE: a count and no rows */
WINAPI DWORD iphlpapi_GetIpInterfaceTable(WORD family, void **table)
{
    if (!table) return ERROR_INVALID_PARAMETER;
    *table = calloc(1, 16);
    return *table ? NO_ERROR : ERROR_NOT_ENOUGH_MEMORY;
}

WINAPI DWORD iphlpapi_GetBestInterfaceEx(const void *addr, DWORD *index)
{
    return ERROR_NOT_FOUND_;
}

WINAPI DWORD iphlpapi_GetBestInterface(DWORD addr, DWORD *index)
{
    return ERROR_NOT_FOUND_;
}

WINAPI char *iphlpapi_if_indextoname(ULONG index, char *name)
{
    return NULL;
}

WINAPI ULONG iphlpapi_if_nametoindex(const char *name)
{
    return 0;
}

/* ---- uxtheme: visual styles ----
 * Ditto's windows aren't drawn by visual styles: themes are off, as on
 * Windows with the classic look, so no theme data opens and programs
 * draw their controls themselves. */

#define E_FAIL_ ((LONG)0x80004005)

WINAPI BOOL uxtheme_IsThemeActive(void) { return FALSE; }
WINAPI BOOL uxtheme_IsAppThemed(void) { return FALSE; }
WINAPI BOOL uxtheme_IsCompositionActive(void) { return FALSE; }
WINAPI HANDLE uxtheme_OpenThemeData(HANDLE hwnd, const WCHAR *classes)
{
    set_error(1168);                /* ERROR_NOT_FOUND */
    return NULL;
}
WINAPI HANDLE uxtheme_OpenThemeDataForDpi(HANDLE hwnd, const WCHAR *classes, UINT dpi)
{
    return uxtheme_OpenThemeData(hwnd, classes);
}
WINAPI LONG uxtheme_CloseThemeData(HANDLE theme) { return 0; }
WINAPI LONG uxtheme_GetThemeColor(HANDLE theme, int part, int state, int prop, DWORD *color) { return E_FAIL_; }
WINAPI LONG uxtheme_SetWindowTheme(HANDLE hwnd, const WCHAR *app, const WCHAR *id) { return 0; }
WINAPI DWORD uxtheme_GetThemeAppProperties(void) { return 0; }
WINAPI void uxtheme_SetThemeAppProperties(DWORD flags) {}
/* panning feedback (the window following a touch pan past its end): none */
WINAPI BOOL uxtheme_BeginPanningFeedback(HANDLE hwnd) { return TRUE; }
WINAPI BOOL uxtheme_UpdatePanningFeedback(HANDLE hwnd, LONG x, LONG y, BOOL inertia) { return TRUE; }
WINAPI BOOL uxtheme_EndPanningFeedback(HANDLE hwnd, BOOL animate) { return TRUE; }

/* ---- shcore: the monitors' scale ----
 * Ditto's screen is drawn at 96 dots per inch, 100%. */

WINAPI LONG shcore_GetDpiForMonitor(HANDLE monitor, int type, UINT *x, UINT *y)
{
    if (!x || !y) return (LONG)0x80070057;     /* E_INVALIDARG */
    *x = *y = 96;
    return 0;
}

WINAPI LONG shcore_GetScaleFactorForMonitor(HANDLE monitor, int *scale)
{
    if (!scale) return (LONG)0x80070057;
    *scale = 100;                   /* SCALE_100_PERCENT */
    return 0;
}

WINAPI LONG shcore_SetProcessDpiAwareness(int value)
{
    return 0;
}

WINAPI LONG shcore_GetProcessDpiAwareness(HANDLE process, int *value)
{
    if (!value) return (LONG)0x80070057;
    *value = 2;                     /* PROCESS_PER_MONITOR_DPI_AWARE */
    return 0;
}


/* ---- setupapi and cfgmgr32: the device lists ----
 * winrun doesn't list Ditto's devices in Windows' terms: a device list
 * for any class opens and is empty. */

#define DEVICE_LIST ((HANDLE)(intptr_t)0x6500)
#define CR_SUCCESS 0
#define CR_NO_SUCH_VALUE 0x25
#define CR_BUFFER_SMALL 0x1A

WINAPI HANDLE setupapi_SetupDiGetClassDevsW(const void *guid, const WCHAR *enumerator, HANDLE parent, DWORD flags)
{
    return DEVICE_LIST;
}

WINAPI HANDLE setupapi_SetupDiGetClassDevsExW(const void *guid, const WCHAR *enumerator, HANDLE parent, DWORD flags,
                                              HANDLE set, const WCHAR *machine, void *reserved)
{
    return DEVICE_LIST;
}

WINAPI BOOL setupapi_SetupDiDestroyDeviceInfoList(HANDLE set)
{
    return set == DEVICE_LIST;
}

WINAPI BOOL setupapi_SetupDiEnumDeviceInfo(HANDLE set, DWORD i, void *data)
{
    set_error(ERROR_NO_MORE_ITEMS);
    return FALSE;
}

WINAPI BOOL setupapi_SetupDiEnumDeviceInterfaces(HANDLE set, void *dev, const void *guid, DWORD i, void *data)
{
    set_error(ERROR_NO_MORE_ITEMS);
    return FALSE;
}

WINAPI BOOL setupapi_SetupDiGetDeviceInterfaceDetailW(HANDLE set, void *iface, void *detail, DWORD size, DWORD *need,
                                                      void *dev)
{
    set_error(ERROR_INVALID_PARAMETER);
    return FALSE;
}

WINAPI BOOL setupapi_SetupDiGetDeviceRegistryPropertyW(HANDLE set, void *dev, DWORD prop, DWORD *type, BYTE *buf,
                                                       DWORD size, DWORD *need)
{
    set_error(ERROR_INVALID_PARAMETER);
    return FALSE;
}

WINAPI BOOL setupapi_SetupDiGetDevicePropertyW(HANDLE set, void *dev, const void *key, ULONG *type, BYTE *buf,
                                               DWORD size, DWORD *need, DWORD flags)
{
    set_error(ERROR_INVALID_PARAMETER);
    return FALSE;
}

WINAPI HANDLE setupapi_SetupDiOpenDevRegKey(HANDLE set, void *dev, DWORD scope, DWORD profile, DWORD type,
                                            DWORD access)
{
    set_error(ERROR_INVALID_PARAMETER);
    return (HANDLE)(intptr_t)-1;
}

WINAPI DWORD cfgmgr32_CM_Get_Device_Interface_List_SizeW(ULONG *len, const void *guid, const WCHAR *id, ULONG flags)
{
    if (len) *len = 1;              /* the empty list: one zero */
    return CR_SUCCESS;
}

WINAPI DWORD cfgmgr32_CM_Get_Device_Interface_ListW(const void *guid, const WCHAR *id, WCHAR *buf, ULONG len,
                                                    ULONG flags)
{
    if (!buf || !len) return CR_BUFFER_SMALL;
    buf[0] = 0;
    return CR_SUCCESS;
}

WINAPI DWORD cfgmgr32_CM_Get_Device_IDW(DWORD dev, WCHAR *buf, ULONG len, ULONG flags)
{
    return CR_NO_SUCH_VALUE;
}

WINAPI DWORD cfgmgr32_CM_Locate_DevNodeW(DWORD *dev, const WCHAR *id, ULONG flags)
{
    return CR_NO_SUCH_VALUE;
}

WINAPI DWORD cfgmgr32_CM_Get_DevNode_PropertyW(DWORD dev, const void *key, ULONG *type, BYTE *buf, ULONG *len,
                                               ULONG flags)
{
    return CR_NO_SUCH_VALUE;
}

/* device arrival notifications: none ever arrive */
WINAPI DWORD cfgmgr32_CM_Register_Notification(const void *filter, void *ctx, void *cb, HANDLE *out)
{
    if (out) *out = (HANDLE)(intptr_t)0x6504;
    return CR_SUCCESS;
}

WINAPI DWORD cfgmgr32_CM_Unregister_Notification(HANDLE h)
{
    return CR_SUCCESS;
}

/* ---- dwmapi: the desktop window manager ----
 * Ditto's window system composes windows itself, but not through DWM's
 * interface: desktop composition reads as off, as on Windows 7 with the
 * Basic theme, and the calls that need it say so. */

#define DWM_E_COMPOSITIONDISABLED ((LONG)0x80263001)

WINAPI LONG dwmapi_DwmIsCompositionEnabled(BOOL *on)
{
    if (!on) return (LONG)0x80070057;
    *on = FALSE;
    return 0;
}

WINAPI LONG dwmapi_DwmGetCompositionTimingInfo(HANDLE hwnd, void *info)
{
    return DWM_E_COMPOSITIONDISABLED;
}

WINAPI LONG dwmapi_DwmFlush(void)
{
    return DWM_E_COMPOSITIONDISABLED;
}

WINAPI LONG dwmapi_DwmExtendFrameIntoClientArea(HANDLE hwnd, const void *margins)
{
    return DWM_E_COMPOSITIONDISABLED;
}

WINAPI LONG dwmapi_DwmSetWindowAttribute(HANDLE hwnd, DWORD attr, const void *value, DWORD size)
{
    return DWM_E_COMPOSITIONDISABLED;
}

WINAPI LONG dwmapi_DwmGetWindowAttribute(HANDLE hwnd, DWORD attr, void *value, DWORD size)
{
    return DWM_E_COMPOSITIONDISABLED;
}

WINAPI BOOL dwmapi_DwmDefWindowProc(HANDLE hwnd, UINT msg, uint64_t wp, int64_t lp, int64_t *result)
{
    return FALSE;
}

WINAPI LONG dwmapi_DwmEnableBlurBehindWindow(HANDLE hwnd, const void *bb)
{
    return DWM_E_COMPOSITIONDISABLED;
}

WINAPI LONG dwmapi_DwmGetColorizationColor(DWORD *color, BOOL *opaque)
{
    return DWM_E_COMPOSITIONDISABLED;
}

WINAPI LONG dwmapi_DwmInvalidateIconicBitmaps(HANDLE hwnd)
{
    return DWM_E_COMPOSITIONDISABLED;
}

WINAPI LONG dwmapi_DwmSetIconicThumbnail(HANDLE hwnd, HANDLE bitmap, DWORD flags)
{
    return DWM_E_COMPOSITIONDISABLED;
}

WINAPI LONG dwmapi_DwmSetIconicLivePreviewBitmap(HANDLE hwnd, HANDLE bitmap, void *pt, DWORD flags)
{
    return DWM_E_COMPOSITIONDISABLED;
}

/* ---- crypt32: certificate stores ----
 * Ditto keeps no Windows certificate stores: a store opens, and it is
 * empty (a program's own certificates, as Firefox's, come from its own
 * files).  Messages and objects in PKCS #7 or Authenticode form aren't
 * read. */

#define CERT_STORE ((HANDLE)(intptr_t)0x6600)
#define CRYPT_E_NOT_FOUND 0x80092004u

WINAPI HANDLE crypt32_CertOpenStore(const char *provider, DWORD enc, HANDLE prov, DWORD flags, const void *para)
{
    return CERT_STORE;
}

WINAPI HANDLE crypt32_CertOpenSystemStoreW(HANDLE prov, const WCHAR *name)
{
    return CERT_STORE;
}

WINAPI HANDLE crypt32_CertOpenSystemStoreA(HANDLE prov, const char *name)
{
    return CERT_STORE;
}

WINAPI BOOL crypt32_CertCloseStore(HANDLE store, DWORD flags)
{
    return TRUE;
}

WINAPI void *crypt32_CertEnumCertificatesInStore(HANDLE store, void *prev)
{
    set_error(CRYPT_E_NOT_FOUND);
    return NULL;
}

WINAPI void *crypt32_CertFindCertificateInStore(HANDLE store, DWORD enc, DWORD flags, DWORD type, const void *para,
                                                void *prev)
{
    set_error(CRYPT_E_NOT_FOUND);
    return NULL;
}

WINAPI void *crypt32_CertFindChainInStore(HANDLE store, DWORD enc, DWORD flags, DWORD type, const void *para,
                                          void *prev)
{
    set_error(CRYPT_E_NOT_FOUND);
    return NULL;
}

WINAPI BOOL crypt32_CertFreeCertificateContext(void *cert)
{
    return TRUE;
}

WINAPI void *crypt32_CertDuplicateCertificateContext(void *cert)
{
    return cert;
}

WINAPI BOOL crypt32_CertGetEnhancedKeyUsage(void *cert, DWORD flags, void *usage, DWORD *size)
{
    set_error(CRYPT_E_NOT_FOUND);
    return FALSE;
}

/* the name of a certificate there can't be: the empty string */
WINAPI DWORD crypt32_CertGetNameStringW(void *cert, DWORD type, DWORD flags, void *para, WCHAR *buf, DWORD n)
{
    if (buf && n) buf[0] = 0;
    return 1;
}

WINAPI DWORD crypt32_CertNameToStrA(DWORD enc, const void *name, DWORD type, char *buf, DWORD n)
{
    if (buf && n) buf[0] = 0;
    return 1;
}

WINAPI BOOL crypt32_CryptAcquireCertificatePrivateKey(void *cert, DWORD flags, void *para, void *key, DWORD *spec,
                                                      BOOL *free_it)
{
    set_error(CRYPT_E_NOT_FOUND);
    return FALSE;
}

/* CryptBinaryToString: base64 (CRYPT_STRING_BASE64 1, with CRLFs unless
 * CRYPT_STRING_NOCRLF 0x40000000) and hex (CRYPT_STRING_HEX 4, HEXRAW 12) */
WINAPI BOOL crypt32_CryptBinaryToStringW(const uint8_t *bin, DWORD n, DWORD flags, WCHAR *out, DWORD *len)
{
    static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    DWORD fmt = flags & 0xffff;
    int crlf = !(flags & 0x40000000);
    size_t need;
    if (fmt == 1) need = (n + 2) / 3 * 4 + (crlf ? ((n + 47) / 48) * 2 : 0);
    else if (fmt == 12) need = (size_t)n * 2;
    else {
        set_error(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (!out) {
        *len = (DWORD)need + 1;
        return TRUE;
    }
    if (*len < need + 1) {
        *len = (DWORD)need + 1;
        set_error(ERROR_MORE_DATA);
        return FALSE;
    }
    size_t o = 0;
    if (fmt == 1) {
        for (DWORD i = 0; i < n; i += 3) {
            uint32_t v = (uint32_t)bin[i] << 16 | (i + 1 < n ? (uint32_t)bin[i + 1] << 8 : 0) | (i + 2 < n ? bin[i + 2] : 0);
            out[o++] = (WCHAR)b64[v >> 18 & 63];
            out[o++] = (WCHAR)b64[v >> 12 & 63];
            out[o++] = i + 1 < n ? (WCHAR)b64[v >> 6 & 63] : '=';
            out[o++] = i + 2 < n ? (WCHAR)b64[v & 63] : '=';
            if (crlf && ((i + 3) % 48 == 0 || i + 3 >= n)) {
                out[o++] = '\r';
                out[o++] = '\n';
            }
        }
    } else {
        static const char hex[] = "0123456789abcdef";
        for (DWORD i = 0; i < n; i++) {
            out[o++] = (WCHAR)hex[bin[i] >> 4];
            out[o++] = (WCHAR)hex[bin[i] & 15];
        }
    }
    out[o] = 0;
    *len = (DWORD)o;
    return TRUE;
}

WINAPI BOOL crypt32_CryptQueryObject(DWORD type, const void *obj, DWORD content, DWORD format, DWORD flags,
                                     DWORD *enc, DWORD *ctype, DWORD *ftype, HANDLE *store, HANDLE *msg,
                                     const void **ctx)
{
    set_error(CRYPT_E_NOT_FOUND);
    return FALSE;
}

WINAPI HANDLE crypt32_CryptMsgOpenToDecode(DWORD enc, DWORD flags, DWORD type, HANDLE prov, void *info, void *stream)
{
    set_error(ERROR_NOT_SUPPORTED);
    return NULL;
}

WINAPI BOOL crypt32_CryptMsgUpdate(HANDLE msg, const BYTE *data, DWORD n, BOOL final)
{
    set_error(ERROR_INVALID_HANDLE);
    return FALSE;
}

WINAPI BOOL crypt32_CryptMsgGetParam(HANDLE msg, DWORD type, DWORD index, void *data, DWORD *n)
{
    set_error(ERROR_INVALID_HANDLE);
    return FALSE;
}

WINAPI BOOL crypt32_CryptMsgClose(HANDLE msg)
{
    return TRUE;
}

/* ---- wtsapi32: sessions ----
 * One session, never locked, switched or disconnected: the window
 * registers and is told of nothing. */

WINAPI BOOL wtsapi32_WTSRegisterSessionNotification(HANDLE hwnd, DWORD flags) { return TRUE; }
WINAPI BOOL wtsapi32_WTSUnRegisterSessionNotification(HANDLE hwnd) { return TRUE; }
WINAPI BOOL wtsapi32_WTSRegisterSessionNotificationEx(HANDLE server, HANDLE hwnd, DWORD flags) { return TRUE; }
WINAPI BOOL wtsapi32_WTSUnRegisterSessionNotificationEx(HANDLE server, HANDLE hwnd) { return TRUE; }

WINAPI BOOL wtsapi32_WTSQuerySessionInformationW(HANDLE server, DWORD session, int cls, WCHAR **buf, DWORD *len)
{
    if (buf) *buf = NULL;
    if (len) *len = 0;
    set_error(ERROR_NOT_SUPPORTED);
    return FALSE;
}

WINAPI void wtsapi32_WTSFreeMemory(void *p) { free(p); }

/* ---- imm32: input method editors ----
 * The keyboard layout is US English, which has no IME: windows have no
 * input context, and there is nothing to compose. */

WINAPI HANDLE imm32_ImmGetContext(HANDLE hwnd) { return NULL; }
WINAPI BOOL imm32_ImmReleaseContext(HANDLE hwnd, HANDLE ctx) { return TRUE; }
WINAPI HANDLE imm32_ImmAssociateContext(HANDLE hwnd, HANDLE ctx) { return NULL; }
WINAPI BOOL imm32_ImmAssociateContextEx(HANDLE hwnd, HANDLE ctx, DWORD flags) { return TRUE; }
WINAPI HANDLE imm32_ImmGetDefaultIMEWnd(HANDLE hwnd) { return NULL; }
WINAPI BOOL imm32_ImmIsIME(HANDLE hkl) { return FALSE; }
WINAPI BOOL imm32_ImmGetOpenStatus(HANDLE ctx) { return FALSE; }
WINAPI BOOL imm32_ImmSetOpenStatus(HANDLE ctx, BOOL open) { return FALSE; }
WINAPI BOOL imm32_ImmGetConversionStatus(HANDLE ctx, DWORD *conv, DWORD *sentence) { return FALSE; }
WINAPI BOOL imm32_ImmSetConversionStatus(HANDLE ctx, DWORD conv, DWORD sentence) { return FALSE; }
WINAPI LONG imm32_ImmGetCompositionStringW(HANDLE ctx, DWORD index, void *buf, DWORD len) { return -1; }   /* IMM_ERROR_NODATA */
WINAPI LONG imm32_ImmGetCompositionStringA(HANDLE ctx, DWORD index, void *buf, DWORD len) { return -1; }
WINAPI BOOL imm32_ImmSetCompositionStringW(HANDLE ctx, DWORD index, const void *comp, DWORD clen, const void *read,
                                           DWORD rlen)
{
    return FALSE;
}
WINAPI BOOL imm32_ImmSetCompositionWindow(HANDLE ctx, const void *form) { return FALSE; }
WINAPI BOOL imm32_ImmSetCandidateWindow(HANDLE ctx, const void *form) { return FALSE; }
WINAPI BOOL imm32_ImmGetCompositionFontW(HANDLE ctx, void *lf) { return FALSE; }
WINAPI BOOL imm32_ImmSetCompositionFontW(HANDLE ctx, const void *lf) { return FALSE; }
WINAPI DWORD imm32_ImmGetProperty(HANDLE hkl, DWORD index) { return 0; }
WINAPI BOOL imm32_ImmNotifyIME(HANDLE ctx, DWORD action, DWORD index, DWORD value) { return FALSE; }
WINAPI UINT imm32_ImmGetDescriptionW(HANDLE hkl, WCHAR *buf, UINT len) { return 0; }
WINAPI UINT imm32_ImmGetIMEFileNameW(HANDLE hkl, WCHAR *buf, UINT len) { return 0; }
WINAPI BOOL imm32_ImmDisableIME(DWORD tid) { return TRUE; }
/* ---- the table ---- */

WINAPI int32_t dwrite_DWriteCreateFactory(int type, const void *iid, void **out);     /* dwrite.c */

#define MORE_EXPORTS(X) \
    X(cfgmgr32, CM_Get_DevNode_PropertyW) \
    X(cfgmgr32, CM_Get_Device_IDW) \
    X(cfgmgr32, CM_Get_Device_Interface_ListW) \
    X(cfgmgr32, CM_Get_Device_Interface_List_SizeW) \
    X(cfgmgr32, CM_Locate_DevNodeW) \
    X(cfgmgr32, CM_Register_Notification) \
    X(cfgmgr32, CM_Unregister_Notification) \
    X(crypt32, CertCloseStore) \
    X(crypt32, CertDuplicateCertificateContext) \
    X(crypt32, CertEnumCertificatesInStore) \
    X(crypt32, CertFindCertificateInStore) \
    X(crypt32, CertFindChainInStore) \
    X(crypt32, CertFreeCertificateContext) \
    X(crypt32, CertGetEnhancedKeyUsage) \
    X(crypt32, CertGetNameStringW) \
    X(crypt32, CertNameToStrA) \
    X(crypt32, CertOpenStore) \
    X(crypt32, CertOpenSystemStoreA) \
    X(crypt32, CertOpenSystemStoreW) \
    X(crypt32, CryptAcquireCertificatePrivateKey) \
    X(crypt32, CryptBinaryToStringW) \
    X(crypt32, CryptMsgClose) \
    X(crypt32, CryptMsgGetParam) \
    X(crypt32, CryptMsgOpenToDecode) \
    X(crypt32, CryptMsgUpdate) \
    X(crypt32, CryptQueryObject) \
    X(dwrite, DWriteCreateFactory) \
    X(dwmapi, DwmDefWindowProc) \
    X(dwmapi, DwmEnableBlurBehindWindow) \
    X(dwmapi, DwmExtendFrameIntoClientArea) \
    X(dwmapi, DwmFlush) \
    X(dwmapi, DwmGetColorizationColor) \
    X(dwmapi, DwmGetCompositionTimingInfo) \
    X(dwmapi, DwmGetWindowAttribute) \
    X(dwmapi, DwmInvalidateIconicBitmaps) \
    X(dwmapi, DwmIsCompositionEnabled) \
    X(dwmapi, DwmSetIconicLivePreviewBitmap) \
    X(dwmapi, DwmSetIconicThumbnail) \
    X(dwmapi, DwmSetWindowAttribute) \
    X(dbghelp, EnumerateLoadedModules) \
    X(dbghelp, EnumerateLoadedModules64) \
    X(dbghelp, EnumerateLoadedModulesW64) \
    X(dbghelp, ImageNtHeader) \
    X(dbghelp, MiniDumpWriteDump) \
    X(dbghelp, SymCleanup) \
    X(dbghelp, SymFromAddr) \
    X(dbghelp, SymFromAddrW) \
    X(dbghelp, SymFunctionTableAccess64) \
    X(dbghelp, SymGetLineFromAddr64) \
    X(dbghelp, SymGetLineFromAddrW64) \
    X(dbghelp, SymGetModuleBase64) \
    X(dbghelp, SymGetModuleInfo64) \
    X(dbghelp, SymGetOptions) \
    X(dbghelp, SymInitialize) \
    X(dbghelp, SymInitializeW) \
    X(dbghelp, SymLoadModule64) \
    X(dbghelp, SymSetOptions) \
    X(imm32, ImmGetContext) \
    X(imm32, ImmReleaseContext) \
    X(imm32, ImmAssociateContext) \
    X(imm32, ImmAssociateContextEx) \
    X(imm32, ImmGetDefaultIMEWnd) \
    X(imm32, ImmIsIME) \
    X(imm32, ImmGetOpenStatus) \
    X(imm32, ImmSetOpenStatus) \
    X(imm32, ImmGetConversionStatus) \
    X(imm32, ImmSetConversionStatus) \
    X(imm32, ImmGetCompositionStringW) \
    X(imm32, ImmGetCompositionStringA) \
    X(imm32, ImmSetCompositionStringW) \
    X(imm32, ImmSetCompositionWindow) \
    X(imm32, ImmSetCandidateWindow) \
    X(imm32, ImmGetCompositionFontW) \
    X(imm32, ImmSetCompositionFontW) \
    X(imm32, ImmGetProperty) \
    X(imm32, ImmNotifyIME) \
    X(imm32, ImmGetDescriptionW) \
    X(imm32, ImmGetIMEFileNameW) \
    X(imm32, ImmDisableIME) \
    X(iphlpapi, CancelMibChangeNotify2) \
    X(iphlpapi, FreeMibTable) \
    X(iphlpapi, GetAdaptersAddresses) \
    X(iphlpapi, GetAdaptersInfo) \
    X(iphlpapi, GetBestInterface) \
    X(iphlpapi, GetBestInterfaceEx) \
    X(iphlpapi, GetIpInterfaceTable) \
    X(iphlpapi, NotifyIpInterfaceChange) \
    X(iphlpapi, NotifyRouteChange2) \
    X(iphlpapi, NotifyUnicastIpAddressChange) \
    X(iphlpapi, if_indextoname) \
    X(iphlpapi, if_nametoindex) \
    X(rpcrt4, RpcStringFreeA) \
    X(rpcrt4, RpcStringFreeW) \
    X(rpcrt4, UuidCreate) \
    X(rpcrt4, UuidCreateSequential) \
    X(rpcrt4, UuidFromStringA) \
    X(rpcrt4, UuidFromStringW) \
    X(rpcrt4, UuidToStringA) \
    X(rpcrt4, UuidToStringW) \
    X(setupapi, SetupDiDestroyDeviceInfoList) \
    X(setupapi, SetupDiEnumDeviceInfo) \
    X(setupapi, SetupDiEnumDeviceInterfaces) \
    X(setupapi, SetupDiGetClassDevsExW) \
    X(setupapi, SetupDiGetClassDevsW) \
    X(setupapi, SetupDiGetDeviceInterfaceDetailW) \
    X(setupapi, SetupDiGetDevicePropertyW) \
    X(setupapi, SetupDiGetDeviceRegistryPropertyW) \
    X(setupapi, SetupDiOpenDevRegKey) \
    X(shcore, GetDpiForMonitor) \
    X(shcore, GetProcessDpiAwareness) \
    X(shcore, GetScaleFactorForMonitor) \
    X(shcore, SetProcessDpiAwareness) \
    X(uxtheme, BeginPanningFeedback) \
    X(uxtheme, CloseThemeData) \
    X(uxtheme, EndPanningFeedback) \
    X(uxtheme, GetThemeAppProperties) \
    X(uxtheme, GetThemeColor) \
    X(uxtheme, IsAppThemed) \
    X(uxtheme, IsCompositionActive) \
    X(uxtheme, IsThemeActive) \
    X(uxtheme, OpenThemeData) \
    X(uxtheme, OpenThemeDataForDpi) \
    X(uxtheme, SetThemeAppProperties) \
    X(uxtheme, SetWindowTheme) \
    X(uxtheme, UpdatePanningFeedback) \
    X(wtsapi32, WTSFreeMemory) \
    X(wtsapi32, WTSQuerySessionInformationW) \
    X(wtsapi32, WTSRegisterSessionNotification) \
    X(wtsapi32, WTSRegisterSessionNotificationEx) \
    X(wtsapi32, WTSUnRegisterSessionNotification) \
    X(wtsapi32, WTSUnRegisterSessionNotificationEx)

/* functions made elsewhere under names the made table doesn't find (by a
 * macro that pastes the name together) */
#define MORE_EXPORTS_ELSEWHERE(X) \
    X(crt, _gmtime32_s) \
    X(crt, _gmtime64_s) \
    X(crt, _localtime32_s) \
    X(crt, _localtime64_s)

#define DECLARE(dll, name) extern void dll##_##name(void);
MORE_EXPORTS_ELSEWHERE(DECLARE)

#define ENTRY(dll, name) {#dll, #name, (void *)dll##_##name, 0},
const struct w64_export w64_more_exports[] = {MORE_EXPORTS(ENTRY) MORE_EXPORTS_ELSEWHERE(ENTRY)};
const size_t w64_nmore_exports = sizeof w64_more_exports / sizeof *w64_more_exports;
