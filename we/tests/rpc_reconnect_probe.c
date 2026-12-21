/* What a client's RPC calls return after the server process was killed and
 * started again on the same named pipe, while the client keeps its binding.
 *
 *   rpc_reconnect_probe.exe
 *
 * Starts itself as the server. Prints the status of each call: 0 or the
 * exception code (1722 server unavailable, 1726 call failed, 1727 call failed
 * and did not execute). For asynchronous calls, "no notification" means that
 * the event of the call was not set within 5 seconds.
 */
#include <windows.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <rpc.h>
#include <rpcndr.h>
#include <rpcasync.h>

#define NDR_SYNTAX {{0x8a885d04,0x1ceb,0x11c9,{0x9f,0xe8,0x08,0x00,0x2b,0x10,0x48,0x60}},{2,0}}
#define IFACE(n) {{0x5a1f0c11,0x7d1e,0x4c55,{0x9d,0x0a,0x3f,0x6f,0x6d,0x0a,0x00,n}},{1,0}}

void * __RPC_USER MIDL_user_allocate(size_t n) { return malloc(n); }
void __RPC_USER MIDL_user_free(void *p) { free(p); }

/* server: takes a number, waits that many ms, returns the number plus one */
static void __RPC_STUB add_one(PRPC_MESSAGE msg)
{
    int x = *(int *)msg->Buffer;
    if (x) Sleep(x);
    msg->BufferLength = sizeof(int);
    if (!I_RpcGetBuffer(msg)) *(int *)msg->Buffer = x + 1;
}

static RPC_DISPATCH_FUNCTION table[] = { add_one, 0 };
static RPC_DISPATCH_TABLE dispatch = { 1, table };
static RPC_SERVER_INTERFACE server_if[2] =
{
    { sizeof(RPC_SERVER_INTERFACE), IFACE(1), NDR_SYNTAX, &dispatch },
    { sizeof(RPC_SERVER_INTERFACE), IFACE(2), NDR_SYNTAX, &dispatch },
};
static RPC_CLIENT_INTERFACE client_if[2] =
{
    { sizeof(RPC_CLIENT_INTERFACE), IFACE(1), NDR_SYNTAX },
    { sizeof(RPC_CLIENT_INTERFACE), IFACE(2), NDR_SYNTAX },
};

static RPC_STATUS WINAPI allow(RPC_IF_HANDLE i, void *c) { return RPC_S_OK; }

static int server(char *endpoint, char *event_name)
{
    HANDLE event = OpenEventA(EVENT_MODIFY_STATE, FALSE, event_name);
    RPC_STATUS s = RpcServerUseProtseqEpA((RPC_CSTR)"ncacn_np", 20, (RPC_CSTR)endpoint, NULL);
    int i;

    for (i = 0; !s && i < 2; i++)
        s = RpcServerRegisterIfEx(&server_if[i], NULL, NULL, RPC_IF_ALLOW_CALLBACKS_WITH_NO_AUTH, 20, allow);
    if (!s) s = RpcServerListen(1, 20, TRUE);
    if (s) { printf("server: error %ld\n", s); return 1; }
    SetEvent(event);
    Sleep(60000);
    return 0;
}

/* The RPC runtime raises an exception when a call fails. mingw's gcc has no
 * __except, so leave the call with longjmp from a vectored handler. */
static __thread jmp_buf env;
static __thread volatile int in_call;
static __thread volatile unsigned long code;

static LONG CALLBACK handler(EXCEPTION_POINTERS *e)
{
    unsigned long c = e->ExceptionRecord->ExceptionCode;
    if (!in_call || c < 1700 || c > 1999) return EXCEPTION_CONTINUE_SEARCH;
    in_call = 0;
    code = c;
    longjmp(env, 1);
}

static unsigned long call(handle_t h, int iface, int arg)
{
    static MIDL_STUB_DESC desc[2];
    MIDL_STUB_MESSAGE stub;
    RPC_MESSAGE msg;
    volatile int result = 0;

    memset(&stub, 0, sizeof(stub));
    memset(&msg, 0, sizeof(msg));
    desc[iface].RpcInterfaceInformation = &client_if[iface];
    desc[iface].pfnAllocate = MIDL_user_allocate;
    desc[iface].pfnFree = MIDL_user_free;
    desc[iface].Version = 0x20000;
    desc[iface].MIDLVersion = 0x5030118;
    desc[iface].mFlags = 1;

    code = 0;
    NdrClientInitializeNew(&msg, &stub, &desc[iface], 0);
    stub.BufferLength = sizeof(int);
    if (!setjmp(env))
    {
        in_call = 1;
        NdrGetBuffer(&stub, stub.BufferLength, h);
        *(int *)stub.Buffer = arg;
        stub.Buffer += sizeof(int);
        NdrSendReceive(&stub, stub.Buffer);
        result = *(int *)stub.Buffer;
        in_call = 0;
    }
    NdrFreeBuffer(&stub);
    if (!code && result != arg + 1) return 99999;
    return code;
}

/* int add_one(PRPC_ASYNC_STATE async, handle_t h, int x), as MIDL would describe it */
#define SHORT(x) (x) & 0xff, (x) >> 8
#define ARG(n) SHORT((n) * sizeof(void *))
static const unsigned char add_one_proc[] =
{
    0, 0x48, 0, 0, 0, 0,        /* explicit handle, flags, RPC flags */
    SHORT(0), ARG(4),           /* procedure number, stack size */
    0x32, 0, ARG(1),            /* FC_BIND_PRIMITIVE: the handle is the second argument */
    SHORT(8), SHORT(8),         /* constant client and server buffer sizes */
    0xc4, 2,                    /* has return, extensions, async handle; two parameters */
#ifdef _WIN64
    10, 1, 0, 0, 0, 0, 0, 0, 0, 0,
#else
    8, 1, 0, 0, 0, 0, 0, 0,
#endif
    SHORT(0x48), ARG(2), 8, 0,  /* in, base type, FC_LONG */
    SHORT(0x70), ARG(3), 8, 0,  /* out, return, base type, FC_LONG */
};
static const unsigned char no_types[] = { 0, 0 };

/* returns the status of an asynchronous call, or -1 if its event isn't set in time */
static long async_call(handle_t h, int arg)
{
    static MIDL_STUB_DESC desc;
    /* not on the stack: the runtime keeps using it when the notification is missing */
    RPC_ASYNC_STATE *async = calloc(1, sizeof(*async));
    volatile long status = 0;
    int result = 0;

    desc.RpcInterfaceInformation = &client_if[0];
    desc.pfnAllocate = MIDL_user_allocate;
    desc.pfnFree = MIDL_user_free;
    desc.pFormatTypes = no_types;
    desc.fCheckBounds = 1;
    desc.Version = 0x50002;
    desc.MIDLVersion = 0x8000253;
    desc.mFlags = 1;

    RpcAsyncInitializeHandle(async, sizeof(*async));
    async->NotificationType = RpcNotificationTypeEvent;
    async->u.hEvent = CreateEventA(NULL, FALSE, FALSE, NULL);
    code = 0;
    if (!setjmp(env))
    {
        in_call = 1;
#ifdef _WIN64
        NdrAsyncClientCall(&desc, add_one_proc, async, h, arg);
#else
        /* 32-bit stubs pass a pointer to their arguments */
        struct { RPC_ASYNC_STATE *async; handle_t h; int arg; } args = { async, h, arg };
        NdrAsyncClientCall(&desc, add_one_proc, &args);
#endif
        if (WaitForSingleObject(async->u.hEvent, 5000)) status = -1;
        else status = RpcAsyncCompleteCall(async, &result);
        in_call = 0;
    }
    if (code) return code;
    if (!status && result != arg + 1) return 99999;
    return status;
}

static const char *async_result(long status)
{
    static char buffer[4][24];
    static int n;
    char *ret = buffer[n++ % 4];

    if (status == -1) return "no notification";
    sprintf(ret, "%ld", status);
    return ret;
}

static char self[MAX_PATH];

static HANDLE start(const char *endpoint)
{
    static int n;
    char cmd[MAX_PATH + 100], name[64];
    STARTUPINFOA si = { sizeof(si) };
    PROCESS_INFORMATION pi;
    HANDLE event;

    sprintf(name, "rpc_reconnect_%lu_%d", GetCurrentProcessId(), ++n);
    event = CreateEventA(NULL, TRUE, FALSE, name);
    sprintf(cmd, "\"%s\" server %s %s", self, endpoint, name);
    if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi) ||
        WaitForSingleObject(event, 20000))
    {
        printf("could not start the server, error %lu\n", GetLastError());
        exit(1);
    }
    CloseHandle(event);
    CloseHandle(pi.hThread);
    return pi.hProcess;
}

static void crash(HANDLE process)
{
    TerminateProcess(process, 99);
    WaitForSingleObject(process, 10000);
    CloseHandle(process);
    Sleep(200);
}

static handle_t bind_to(const char *endpoint)
{
    RPC_CSTR str;
    handle_t h = NULL;
    char ep[64];

    strcpy(ep, endpoint);
    RpcStringBindingComposeA(NULL, (RPC_CSTR)"ncacn_np", NULL, (RPC_CSTR)ep, NULL, &str);
    RpcBindingFromStringBindingA(str, &h);
    RpcStringFreeA(&str);
    return h;
}

struct thread_call { handle_t h; int arg; unsigned long ret; };
static DWORD WINAPI call_thread(void *p)
{
    struct thread_call *c = p;
    c->ret = call(c->h, 0, c->arg);
    return 0;
}

int main(int argc, char **argv)
{
    unsigned long r[4];
    HANDLE p, thread[2];
    handle_t h, h2;
    const char *ep;
    int i;

    if (argc > 3 && !strcmp(argv[1], "server")) return server(argv[2], argv[3]);
    setvbuf(stdout, NULL, _IONBF, 0);
    GetModuleFileNameA(NULL, self, sizeof(self));
    AddVectoredExceptionHandler(1, handler);

    ep = "\\pipe\\rpc_reconnect_1";
    h = bind_to(ep);
    p = start(ep);
    r[0] = call(h, 0, 0);
    crash(p);
    p = start(ep);
    r[1] = call(h, 0, 0);
    r[2] = call(h, 0, 0);
    crash(p);
    RpcBindingFree(&h);
    printf("1 crash, restart: first server %lu, restarted server %lu %lu\n", r[0], r[1], r[2]);

    ep = "\\pipe\\rpc_reconnect_2";
    h = bind_to(ep);
    r[0] = call(h, 0, 0);
    p = start(ep);
    r[1] = call(h, 0, 0);
    crash(p);
    p = start(ep);
    r[2] = call(h, 0, 0);
    for (i = 0; i < 5; i++) { Sleep(100); r[3] = call(h, 0, 0); }
    printf("2 call before the server runs, crash, restart: not running %lu, first server %lu, "
           "restarted server %lu, sixth try %lu\n", r[0], r[1], r[2], r[3]);
    h2 = bind_to(ep);
    r[0] = call(h2, 0, 0);
    RpcBindingFree(&h2);
    RpcBindingFree(&h);
    h = bind_to(ep);
    r[1] = call(h, 0, 0);
    RpcBindingFree(&h);
    crash(p);
    printf("  same server: second binding %lu, new binding after freeing both %lu\n", r[0], r[1]);

    ep = "\\pipe\\rpc_reconnect_3";
    h = bind_to(ep);
    p = start(ep);
    r[0] = call(h, 0, 0);
    crash(p);
    r[1] = call(h, 0, 0);
    p = start(ep);
    r[2] = call(h, 0, 0);
    crash(p);
    p = start(ep);
    r[3] = call(h, 0, 0);
    crash(p);
    RpcBindingFree(&h);
    printf("3 crash, call, restart, crash, restart: first server %lu, not running %lu, "
           "second server %lu, third server %lu\n", r[0], r[1], r[2], r[3]);

    ep = "\\pipe\\rpc_reconnect_4";
    h = bind_to(ep);
    p = start(ep);
    r[0] = call(h, 0, 0);
    r[1] = call(h, 1, 0);
    crash(p);
    p = start(ep);
    r[2] = call(h, 0, 0);
    r[3] = call(h, 1, 0);
    crash(p);
    RpcBindingFree(&h);
    printf("4 two interfaces, crash, restart: first server %lu %lu, restarted server %lu %lu\n",
           r[0], r[1], r[2], r[3]);

    ep = "\\pipe\\rpc_reconnect_5";
    h = bind_to(ep);
    p = start(ep);
    {
        struct thread_call c[2] = { { h, 3000 }, { h, 3000 } };
        for (i = 0; i < 2; i++) thread[i] = CreateThread(NULL, 0, call_thread, &c[i], 0, NULL);
        Sleep(700);
        crash(p);
        i = WaitForMultipleObjects(2, thread, TRUE, 10000);
        p = start(ep);
        r[2] = call(h, 0, 0);
        r[3] = call(h, 0, 0);
        crash(p);
        printf("5 crash during two calls, restart: %s %lu %lu, restarted server %lu %lu\n",
               i ? "calls hang" : "calls", c[0].ret, c[1].ret, r[2], r[3]);
        RpcBindingFree(&h);
        h = bind_to(ep);
        p = start(ep);
        r[0] = call(h, 0, 0);
        crash(p);
        RpcBindingFree(&h);
        printf("  new binding after freeing it, another server: %lu\n", r[0]);
    }

    ep = "\\pipe\\rpc_reconnect_6";
    h = bind_to(ep);
    p = start(ep);
    r[0] = async_call(h, 0);
    crash(p);
    p = start(ep);
    r[1] = async_call(h, 0);
    r[2] = async_call(h, 0);
    crash(p);
    RpcBindingFree(&h);
    printf("6 asynchronous calls, crash, restart: first server %s, restarted server %s, %s\n",
           async_result(r[0]), async_result(r[1]), async_result(r[2]));

    ep = "\\pipe\\rpc_reconnect_7";
    h = bind_to(ep);
    r[0] = call(h, 0, 0);
    p = start(ep);
    r[1] = async_call(h, 0);
    crash(p);
    p = start(ep);
    r[2] = async_call(h, 0);
    r[3] = async_call(h, 0);
    crash(p);
    RpcBindingFree(&h);
    printf("7 call before the server runs, asynchronous calls, crash, restart: not running %lu, "
           "first server %s, restarted server %s, %s\n", r[0], async_result(r[1]),
           async_result(r[2]), async_result(r[3]));
    return 0;
}
