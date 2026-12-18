/* Which name resolution functions WinHTTP calls when it connects, and what the result pointer
 * it passes holds on entry.
 *
 * ws2_32!GetAddrInfoW, GetAddrInfoExW, getaddrinfo and dnsapi!DnsQuery_W / DnsQueryEx are
 * hooked in-process (a jump at the function entry; to call the real function the hook puts the
 * original bytes back for the duration of the call). Each call from outside ws2_32 / dnsapi is
 * logged with the calling module, the node name, the hints, and what *ppResult holds on entry.
 * Before each WinHTTP call the stack below the caller is filled with 0xcc, so a result pointer
 * the caller never initialised shows up as "garbage" instead of a lucky NULL.
 *
 *   winhttp_addrinfo_probe.exe [append] [host...]
 *
 * Every host is requested synchronously and asynchronously (WINHTTP_FLAG_ASYNC), plain HTTP on
 * port 80 without a proxy. Default hosts: localhost, example.com, nonexistent.invalid (does not
 * resolve: a caller that retries with another address family shows a second call) and
 * 127.0.0.1.
 *
 * append: GetAddrInfoW calls without AI_NUMERICHOST are answered the way an in-process resolver
 * hook that serves addresses from its own cache does it: it resolves 127.0.0.1 numerically and
 * appends that to the list *ppResult already points to, or stores it in *ppResult when that is
 * NULL. A garbage *ppResult makes the hook dereference it; the probe reports the access
 * violation and exits with status 3. */
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0a00
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winhttp.h>
#include <windns.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

struct hook
{
    const char *module, *name;
    void *target, *hook;
    unsigned char orig[5], patch[5];
    int installed;
};

static CRITICAL_SECTION cs;
static int append_mode;
static DWORD append_tls = TLS_OUT_OF_INDEXES;
static const char *step = "";

static void caller_name(void *addr, char *buf, DWORD size)
{
    HMODULE mod;
    char path[MAX_PATH], *p;

    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            addr, &mod) || !GetModuleFileNameA(mod, path, sizeof(path)))
    {
        snprintf(buf, size, "(unknown module)");
        return;
    }
    p = strrchr(path, '\\');
    p = p ? p + 1 : path;
    snprintf(buf, size, "%s", p);
    for (p = buf; *p; p++) if (*p >= 'A' && *p <= 'Z') *p += 'a' - 'A';
}

static int own_module(const char *caller, const char *module)
{
    return !strcmp(caller, module);
}

static void describe_ptr(const void *p, char *buf, DWORD size)
{
    ULONG_PTR v = (ULONG_PTR)p, cc = (ULONG_PTR)0xcccccccccccccccc;

    if (!p) snprintf(buf, size, "NULL");
    else if (v == cc) snprintf(buf, size, "garbage (0xcc fill)");
    else snprintf(buf, size, "non-NULL %p", p);
}

static const char *family_name(int family)
{
    switch (family)
    {
    case AF_UNSPEC: return "AF_UNSPEC";
    case AF_INET: return "AF_INET";
    case AF_INET6: return "AF_INET6";
    default: return "?";
    }
}

static void print_wstr(const WCHAR *s)
{
    if (!s) { printf("NULL"); return; }
    putchar('"');
    for (; *s; s++) putchar(*s < 0x80 ? (char)*s : '?');
    putchar('"');
}

/* A 5-byte jmp rel32 at the function entry to a stub near it that jumps to the hook. */
static void *alloc_near(void *target)
{
    SYSTEM_INFO si;
    ULONG_PTR base = (ULONG_PTR)target & ~(ULONG_PTR)0xffff, step = 0x10000, d;

    GetSystemInfo(&si);
    for (d = step; d < 0x7ff00000; d += step)
    {
        void *p;
        if (base > d && (p = VirtualAlloc((void *)(base - d), 4096, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE)))
            return p;
        if ((p = VirtualAlloc((void *)(base + d), 4096, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE)))
            return p;
    }
    return NULL;
}

static void write_code(void *dst, const void *src, size_t len)
{
    DWORD old;
    VirtualProtect(dst, len, PAGE_EXECUTE_READWRITE, &old);
    memcpy(dst, src, len);
    VirtualProtect(dst, len, old, &old);
    FlushInstructionCache(GetCurrentProcess(), dst, len);
}

static int install(struct hook *h)
{
    HMODULE mod = LoadLibraryA(h->module);
    unsigned char *stub;
    LONG_PTR rel;

    if (!mod || !(h->target = (void *)GetProcAddress(mod, h->name))) return 0;
    if (!(stub = alloc_near(h->target))) return 0;
#ifdef _WIN64
    stub[0] = 0x48; stub[1] = 0xb8;                 /* mov rax, imm64 */
    memcpy(stub + 2, &h->hook, 8);
    stub[10] = 0xff; stub[11] = 0xe0;               /* jmp rax */
#else
    stub[0] = 0xb8;                                 /* mov eax, imm32 */
    memcpy(stub + 1, &h->hook, 4);
    stub[5] = 0xff; stub[6] = 0xe0;                 /* jmp eax */
#endif
    rel = (LONG_PTR)stub - ((LONG_PTR)h->target + 5);
    if (rel != (LONG)rel) return 0;
    memcpy(h->orig, h->target, 5);
    h->patch[0] = 0xe9;
    memcpy(h->patch + 1, &rel, 4);
    write_code(h->target, h->patch, 5);
    h->installed = 1;
    return 1;
}

static void unpatch(struct hook *h) { write_code(h->target, h->orig, 5); }
static void repatch(struct hook *h) { write_code(h->target, h->patch, 5); }

static INT WSAAPI hook_GetAddrInfoW(const WCHAR *, const WCHAR *, const ADDRINFOW *, ADDRINFOW **);
static INT WSAAPI hook_GetAddrInfoExW(const WCHAR *, const WCHAR *, DWORD, GUID *, const ADDRINFOEXW *,
        ADDRINFOEXW **, struct timeval *, OVERLAPPED *, LPLOOKUPSERVICE_COMPLETION_ROUTINE, HANDLE *);
static INT WSAAPI hook_getaddrinfo(const char *, const char *, const struct addrinfo *, struct addrinfo **);
static DNS_STATUS WINAPI hook_DnsQuery_W(const WCHAR *, WORD, DWORD, void *, DNS_RECORDW **, void **);
static DNS_STATUS WINAPI hook_DnsQueryEx(void *, void *, void *);

static struct hook hooks[] =
{
    {"ws2_32.dll", "GetAddrInfoW", NULL, (void *)hook_GetAddrInfoW},
    {"ws2_32.dll", "GetAddrInfoExW", NULL, (void *)hook_GetAddrInfoExW},
    {"ws2_32.dll", "getaddrinfo", NULL, (void *)hook_getaddrinfo},
    {"dnsapi.dll", "DnsQuery_W", NULL, (void *)hook_DnsQuery_W},
    {"dnsapi.dll", "DnsQueryEx", NULL, (void *)hook_DnsQueryEx},
};

static void print_hints(int flags, int family)
{
    printf(" hints flags %#x family %s", flags, family_name(family));
}

static LONG CALLBACK on_exception(EXCEPTION_POINTERS *ep)
{
    if (append_tls == TLS_OUT_OF_INDEXES || !TlsGetValue(append_tls)) return EXCEPTION_CONTINUE_SEARCH;
    if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
    printf("    append hook: access violation %s %p while following the incoming list\n",
            ep->ExceptionRecord->ExceptionInformation[0] ? "writing" : "reading",
            (void *)ep->ExceptionRecord->ExceptionInformation[1]);
    printf("RESULT crash (exit 3)\n");
    fflush(stdout);
    ExitProcess(3);
}

static INT append_answer(const WCHAR *node, ADDRINFOW **res)
{
    ADDRINFOW hints = {0}, *tmp = NULL, *tail;
    INT ret;

    hints.ai_flags = AI_NUMERICHOST;
    hints.ai_family = AF_INET;
    ret = GetAddrInfoW(L"127.0.0.1", NULL, &hints, &tmp);
    if (ret) return ret;
    if (!*res)
    {
        printf("    append hook: list empty, stores its own entry\n");
        *res = tmp;
        return 0;
    }
    printf("    append hook: appends its own entry to the incoming list\n");
    fflush(stdout);
    TlsSetValue(append_tls, (void *)1);
    for (tail = *res; tail->ai_next; tail = tail->ai_next) ;
    tail->ai_next = tmp;
    TlsSetValue(append_tls, NULL);
    return 0;
}

static INT WSAAPI hook_GetAddrInfoW(const WCHAR *node, const WCHAR *service, const ADDRINFOW *hints, ADDRINFOW **res)
{
    char caller[MAX_PATH], in[64];
    INT ret;

    caller_name(__builtin_return_address(0), caller, sizeof(caller));
    EnterCriticalSection(&cs);
    unpatch(&hooks[0]);
    if (own_module(caller, "ws2_32.dll"))
        ret = GetAddrInfoW(node, service, hints, res);
    else
    {
        describe_ptr(res ? *res : NULL, in, sizeof(in));
        printf("  [%s] GetAddrInfoW from %s: node ", step, caller);
        print_wstr(node);
        printf(" service ");
        print_wstr(service);
        if (hints) print_hints(hints->ai_flags, hints->ai_family);
        else printf(" hints NULL");
        printf(" *ppResult on entry %s%s\n", res ? "" : "(ppResult NULL) ", res ? in : "");
        fflush(stdout);
        if (append_mode && res && !(hints && (hints->ai_flags & AI_NUMERICHOST)))
            ret = append_answer(node, res);
        else
            ret = GetAddrInfoW(node, service, hints, res);
        printf("    -> %d\n", ret);
    }
    repatch(&hooks[0]);
    LeaveCriticalSection(&cs);
    return ret;
}

static INT WSAAPI hook_GetAddrInfoExW(const WCHAR *node, const WCHAR *service, DWORD ns, GUID *id,
        const ADDRINFOEXW *hints, ADDRINFOEXW **res, struct timeval *timeout, OVERLAPPED *ov,
        LPLOOKUPSERVICE_COMPLETION_ROUTINE cr, HANDLE *handle)
{
    char caller[MAX_PATH], in[64];
    INT ret;

    caller_name(__builtin_return_address(0), caller, sizeof(caller));
    EnterCriticalSection(&cs);
    unpatch(&hooks[1]);
    if (!own_module(caller, "ws2_32.dll"))
    {
        describe_ptr(res ? *res : NULL, in, sizeof(in));
        printf("  [%s] GetAddrInfoExW from %s: node ", step, caller);
        print_wstr(node);
        if (hints) print_hints(hints->ai_flags, hints->ai_family);
        else printf(" hints NULL");
        printf(" overlapped %s *ppResult on entry %s\n", ov ? "yes" : "no", res ? in : "(ppResult NULL)");
        fflush(stdout);
    }
    ret = GetAddrInfoExW(node, service, ns, id, hints, res, timeout, ov, cr, handle);
    if (!own_module(caller, "ws2_32.dll")) printf("    -> %d\n", ret);
    repatch(&hooks[1]);
    LeaveCriticalSection(&cs);
    return ret;
}

static INT WSAAPI hook_getaddrinfo(const char *node, const char *service, const struct addrinfo *hints, struct addrinfo **res)
{
    char caller[MAX_PATH], in[64];
    INT ret;

    caller_name(__builtin_return_address(0), caller, sizeof(caller));
    EnterCriticalSection(&cs);
    unpatch(&hooks[2]);
    if (!own_module(caller, "ws2_32.dll"))
    {
        describe_ptr(res ? *res : NULL, in, sizeof(in));
        printf("  [%s] getaddrinfo from %s: node \"%s\"", step, caller, node ? node : "(null)");
        if (hints) print_hints(hints->ai_flags, hints->ai_family);
        else printf(" hints NULL");
        printf(" *ppResult on entry %s\n", res ? in : "(ppResult NULL)");
        fflush(stdout);
    }
    ret = getaddrinfo(node, service, hints, res);
    if (!own_module(caller, "ws2_32.dll")) printf("    -> %d\n", ret);
    repatch(&hooks[2]);
    LeaveCriticalSection(&cs);
    return ret;
}

typedef DNS_STATUS (WINAPI *DnsQuery_W_t)(const WCHAR *, WORD, DWORD, void *, DNS_RECORDW **, void **);
typedef DNS_STATUS (WINAPI *DnsQueryEx_t)(void *, void *, void *);

static DNS_STATUS WINAPI hook_DnsQuery_W(const WCHAR *name, WORD type, DWORD options, void *extra,
        DNS_RECORDW **res, void **reserved)
{
    char caller[MAX_PATH];
    DNS_STATUS ret;

    caller_name(__builtin_return_address(0), caller, sizeof(caller));
    EnterCriticalSection(&cs);
    unpatch(&hooks[3]);
    if (!own_module(caller, "dnsapi.dll"))
    {
        printf("  [%s] DnsQuery_W from %s: name ", step, caller);
        print_wstr(name);
        printf(" type %u\n", type);
        fflush(stdout);
    }
    ret = ((DnsQuery_W_t)hooks[3].target)(name, type, options, extra, res, reserved);
    repatch(&hooks[3]);
    LeaveCriticalSection(&cs);
    return ret;
}

static DNS_STATUS WINAPI hook_DnsQueryEx(void *request, void *result, void *cancel)
{
    char caller[MAX_PATH];
    DNS_STATUS ret;

    caller_name(__builtin_return_address(0), caller, sizeof(caller));
    EnterCriticalSection(&cs);
    unpatch(&hooks[4]);
    if (!own_module(caller, "dnsapi.dll"))
    {
        /* DNS_QUERY_REQUEST: Version, then QueryName */
        const WCHAR *name = request ? *(const WCHAR **)((char *)request + sizeof(void *)) : NULL;
        printf("  [%s] DnsQueryEx from %s: name ", step, caller);
        print_wstr(name);
        printf("\n");
        fflush(stdout);
    }
    ret = ((DnsQueryEx_t)hooks[4].target)(request, result, cancel);
    repatch(&hooks[4]);
    LeaveCriticalSection(&cs);
    return ret;
}

/* Leaves 0xcc in the stack below the caller, where the next call's frames will be. */
static void __attribute__((noinline)) dirty_stack(void)
{
    volatile unsigned char buf[64 * 1024];
    size_t i;
    for (i = 0; i < sizeof(buf); i++) buf[i] = 0xcc;
}

static void __attribute__((noinline)) request_sync(const WCHAR *host)
{
    HINTERNET ses, con, req;
    BOOL ret;
    DWORD err;

    ses = WinHttpOpen(L"probe", WINHTTP_ACCESS_TYPE_NO_PROXY, NULL, NULL, 0);
    WinHttpSetTimeouts(ses, 5000, 3000, 3000, 3000);
    con = WinHttpConnect(ses, host, 80, 0);
    req = WinHttpOpenRequest(con, L"GET", L"/", NULL, NULL, NULL, 0);
    dirty_stack();
    SetLastError(0xdeadbeef);
    ret = WinHttpSendRequest(req, NULL, 0, NULL, 0, 0, 0);
    err = ret ? 0 : GetLastError();
    printf("  WinHttpSendRequest -> %d err %lu\n", ret, err);
    WinHttpCloseHandle(req);
    WinHttpCloseHandle(con);
    WinHttpCloseHandle(ses);
}

static HANDLE async_done;
static DWORD async_status, async_error;

static void CALLBACK async_callback(HINTERNET h, DWORD_PTR ctx, DWORD status, void *info, DWORD len)
{
    if (status == WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE)
    {
        async_status = status;
        async_error = 0;
        SetEvent(async_done);
    }
    else if (status == WINHTTP_CALLBACK_STATUS_REQUEST_ERROR)
    {
        async_status = status;
        async_error = ((WINHTTP_ASYNC_RESULT *)info)->dwError;
        SetEvent(async_done);
    }
}

static void __attribute__((noinline)) request_async(const WCHAR *host)
{
    HINTERNET ses, con, req;
    BOOL ret;
    DWORD err, wait;

    async_done = CreateEventW(NULL, FALSE, FALSE, NULL);
    async_status = async_error = 0;
    ses = WinHttpOpen(L"probe", WINHTTP_ACCESS_TYPE_NO_PROXY, NULL, NULL, WINHTTP_FLAG_ASYNC);
    WinHttpSetTimeouts(ses, 5000, 3000, 3000, 3000);
    con = WinHttpConnect(ses, host, 80, 0);
    req = WinHttpOpenRequest(con, L"GET", L"/", NULL, NULL, NULL, 0);
    WinHttpSetStatusCallback(req, async_callback, WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS, 0);
    dirty_stack();
    SetLastError(0xdeadbeef);
    ret = WinHttpSendRequest(req, NULL, 0, NULL, 0, 0, 0);
    err = ret ? 0 : GetLastError();
    printf("  WinHttpSendRequest -> %d err %lu\n", ret, err);
    if (ret)
    {
        wait = WaitForSingleObject(async_done, 20000);
        if (wait) printf("  no completion within 20 s\n");
        else if (async_status == WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE) printf("  completion: SENDREQUEST_COMPLETE\n");
        else printf("  completion: REQUEST_ERROR %lu\n", async_error);
    }
    WinHttpSetStatusCallback(req, NULL, WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS, 0);
    WinHttpCloseHandle(req);
    WinHttpCloseHandle(con);
    WinHttpCloseHandle(ses);
    Sleep(200);
    CloseHandle(async_done);
}

int main(int argc, char **argv)
{
    static const WCHAR *default_hosts[] = {L"localhost", L"example.com", L"nonexistent.invalid", L"127.0.0.1"};
    WCHAR hostbuf[16][256];
    const WCHAR *hosts[16];
    int nhosts = 0, i;
    WSADATA wsa;
    char line[128];

    setvbuf(stdout, NULL, _IONBF, 0);
    for (i = 1; i < argc && nhosts < 16; i++)
    {
        if (!strcmp(argv[i], "append")) { append_mode = 1; continue; }
        MultiByteToWideChar(CP_ACP, 0, argv[i], -1, hostbuf[nhosts], 256);
        hosts[nhosts] = hostbuf[nhosts];
        nhosts++;
    }
    if (!nhosts)
        for (nhosts = 0; nhosts < (int)ARRAYSIZE(default_hosts); nhosts++) hosts[nhosts] = default_hosts[nhosts];

    printf("%d-bit, %s, %s\n", (int)sizeof(void *) * 8,
            GetProcAddress(GetModuleHandleA("ntdll.dll"), "wine_get_version") ? "Wine" : "Windows",
            append_mode ? "append hook" : "logging hook");
    WSAStartup(MAKEWORD(2, 2), &wsa);
    LoadLibraryA("winhttp.dll");
    InitializeCriticalSection(&cs);
    append_tls = TlsAlloc();
    AddVectoredExceptionHandler(1, on_exception);
    for (i = 0; i < (int)ARRAYSIZE(hooks); i++)
        printf("hook %s!%s: %s\n", hooks[i].module, hooks[i].name, install(&hooks[i]) ? "installed" : "not installed");

    for (i = 0; i < nhosts; i++)
    {
        int j;
        for (j = 0; hosts[i][j] && j < 100; j++) line[j] = hosts[i][j] < 0x80 ? (char)hosts[i][j] : '?';
        line[j] = 0;

        step = "sync";
        printf("\nsync %s\n", line);
        request_sync(hosts[i]);
        step = "async";
        printf("async %s\n", line);
        request_async(hosts[i]);
    }
    printf("RESULT done\n");
    return 0;
}
