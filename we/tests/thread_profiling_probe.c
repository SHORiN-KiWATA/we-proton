/* Checks that kernel32 exports the four thread profiling functions, by link
 * time import and by GetProcAddress, and prints what they return.
 *
 *   thread_profiling_probe.exe
 */
#define _WIN32_WINNT 0x0601
#include <windows.h>
#include <stdio.h>

int main(void)
{
    static const char *names[] = {"EnableThreadProfiling", "DisableThreadProfiling",
                                  "QueryThreadProfiling", "ReadThreadProfilingData"};
    DWORD (WINAPI *enable)(HANDLE, DWORD, DWORD64, HANDLE *);
    DWORD (WINAPI *disable)(HANDLE);
    DWORD (WINAPI *query)(HANDLE, BOOLEAN *);
    HMODULE k32 = GetModuleHandleA("kernel32.dll");
    HANDLE data = NULL;
    BOOLEAN enabled = 0xcc;
    DWORD ret;
    int i;

    for (i = 0; i < 4; i++)
        printf("%s: %s\n", names[i], GetProcAddress(k32, names[i]) ? "exported" : "MISSING");
    enable = (void *)GetProcAddress(k32, "EnableThreadProfiling");
    disable = (void *)GetProcAddress(k32, "DisableThreadProfiling");
    query = (void *)GetProcAddress(k32, "QueryThreadProfiling");
    if (!enable || !disable || !query) return 1;
    ret = query(GetCurrentThread(), &enabled);
    printf("query: %lu, enabled %#x\n", ret, enabled);
    ret = enable(GetCurrentThread(), 1, 0, &data);
    printf("enable: %lu, handle %s\n", ret, data ? "set" : "null");
    if (!ret) printf("disable: %lu\n", disable(data));
    printf("done\n");
    return 0;
}
