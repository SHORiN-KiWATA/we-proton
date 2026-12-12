/* Read-only checks of route.exe against the IP Helper IPv4 routing table. */
#define _WIN32_WINNT 0x0601
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

static char *run_route(const WCHAR *arguments, DWORD *exit_code)
{
    WCHAR system_dir[MAX_PATH], temp_dir[MAX_PATH], file[MAX_PATH];
    WCHAR command[128];
    SECURITY_ATTRIBUTES inheritable = {sizeof(inheritable), NULL, TRUE};
    STARTUPINFOW start = {0};
    PROCESS_INFORMATION process;
    HANDLE capture, input;
    LARGE_INTEGER size, beginning = {0};
    DWORD length, wait, read;
    char *output = NULL;
    const char *failure = NULL;

    length = GetSystemDirectoryW(system_dir, ARRAYSIZE(system_dir));
    if (!length || length + ARRAYSIZE(L"\\route.exe") > ARRAYSIZE(system_dir))
        return NULL;
    wcscpy(system_dir + length, L"\\route.exe");
    swprintf(command, ARRAYSIZE(command), L"route.exe %ls", arguments);

    length = GetTempPathW(ARRAYSIZE(temp_dir), temp_dir);
    if (!length || length >= ARRAYSIZE(temp_dir) || !GetTempFileNameW(temp_dir, L"rte", 0, file))
        return NULL;
    capture = CreateFileW(file, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, &inheritable,
                          OPEN_EXISTING, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (capture == INVALID_HANDLE_VALUE)
    {
        DWORD error = GetLastError();
        DeleteFileW(file);
        SetLastError(error);
        return NULL;
    }

    input = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                        &inheritable, OPEN_EXISTING, 0, NULL);
    if (input == INVALID_HANDLE_VALUE)
    {
        failure = "open stdin";
        goto done;
    }

    start.cb = sizeof(start);
    start.dwFlags = STARTF_USESTDHANDLES;
    start.hStdInput = input;
    start.hStdOutput = capture;
    start.hStdError = capture;
    if (!CreateProcessW(system_dir, command, NULL, NULL, TRUE, 0, NULL, NULL, &start, &process))
    {
        failure = "CreateProcessW";
        goto done;
    }

    CloseHandle(process.hThread);
    wait = WaitForSingleObject(process.hProcess, 15000);
    if (wait == WAIT_TIMEOUT)
    {
        TerminateProcess(process.hProcess, 1);
        WaitForSingleObject(process.hProcess, 5000);
        SetLastError(ERROR_TIMEOUT);
    }
    if (wait != WAIT_OBJECT_0 || !GetExitCodeProcess(process.hProcess, exit_code))
        failure = "wait for route.exe";
    {
        DWORD error = GetLastError();
        CloseHandle(process.hProcess);
        SetLastError(error);
    }
    if (failure) goto done;

    if (!GetFileSizeEx(capture, &size) ||
        !SetFilePointerEx(capture, beginning, NULL, FILE_BEGIN))
    {
        failure = "seek command output";
        goto done;
    }
    if (size.QuadPart >= MAXDWORD || !(output = malloc((size_t)size.QuadPart + 1)))
    {
        failure = "allocate command output";
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        goto done;
    }
    if (!ReadFile(capture, output, (DWORD)size.QuadPart, &read, NULL) ||
        read != (DWORD)size.QuadPart)
    {
        failure = "read command output";
        free(output);
        output = NULL;
        goto done;
    }
    output[read] = 0;

done:
    if (failure) printf("ERROR %s win32=%lu\n", failure, GetLastError());
    if (input != INVALID_HANDLE_VALUE) CloseHandle(input);
    CloseHandle(capture);
    return output;
}

/* Parse an active row by its numeric fields. The gateway may be a localized
 * on-link label containing spaces. A persistent row has no interface field. */
static BOOL ipv4_row(char *line, DWORD *destination, DWORD *mask, DWORD *gateway)
{
    char *first[3], *interface_address = NULL, *metric = NULL, *p = line;
    IN_ADDR address;
    size_t count = 0;

    while (*p)
    {
        while (isspace((unsigned char)*p)) p++;
        if (!*p) break;
        if (count < ARRAYSIZE(first)) first[count] = p;
        count++;
        interface_address = metric;
        metric = p;
        while (*p && !isspace((unsigned char)*p)) p++;
        if (*p) *p++ = 0;
    }

    if (count < 5 || strspn(metric, "0123456789") != strlen(metric) ||
        InetPtonA(AF_INET, interface_address, &address) != 1 ||
        InetPtonA(AF_INET, first[0], &address) != 1)
        return FALSE;
    *destination = address.s_addr;
    if (InetPtonA(AF_INET, first[1], &address) != 1) return FALSE;
    *mask = address.s_addr;
    *gateway = 0;
    if (count == 5 && InetPtonA(AF_INET, first[2], &address) == 1)
        *gateway = address.s_addr;
    return TRUE;
}

static BOOL is_default(const MIB_IPFORWARD_ROW2 *row)
{
    return !row->DestinationPrefix.PrefixLength && !row->DestinationPrefix.Prefix.Ipv4.sin_addr.s_addr;
}

static void print_gateway(const char *source, DWORD gateway)
{
    const BYTE *bytes = (const BYTE *)&gateway;
    printf("%s default gateway=%u.%u.%u.%u\n", source,
           (unsigned)bytes[0], (unsigned)bytes[1], (unsigned)bytes[2], (unsigned)bytes[3]);
}

static unsigned check_print(const WCHAR *arguments, BOOL filtered, const MIB_IPFORWARD_TABLE2 *table,
                            ULONG expected_defaults)
{
    ULONG count = 0, other = 0, nonzero_destinations = 0, unmatched = 0;
    DWORD exit_code = 0, destination, mask, gateway;
    unsigned failed;
    BYTE *matched;
    char *output, *line, *next;

    printf("COMMAND %ls\n", arguments);
    output = run_route(arguments, &exit_code);
    if (!output)
    {
        puts("FAIL command output unavailable");
        return 1;
    }
    if (exit_code || !output[0])
    {
        printf("FAIL exit=%lu output=%s\n", exit_code, output);
        free(output);
        return 1;
    }

    matched = calloc(table->NumEntries ? table->NumEntries : 1, sizeof(*matched));
    if (!matched)
    {
        puts("FAIL cannot allocate route matches");
        free(output);
        return 1;
    }
    for (line = output; line; line = next)
    {
        ULONG i;

        next = strchr(line, '\n');
        if (next) *next++ = 0;
        if (!ipv4_row(line, &destination, &mask, &gateway)) continue;
        if (destination || mask)
        {
            other++;
            if (destination) nonzero_destinations++;
            continue;
        }
        count++;
        print_gateway("COMMAND", gateway);

        for (i = 0; i < table->NumEntries; i++)
        {
            const MIB_IPFORWARD_ROW2 *row = &table->Table[i];

            if (!matched[i] && is_default(row) && row->NextHop.Ipv4.sin_addr.s_addr == gateway)
            {
                matched[i] = 1;
                break;
            }
        }
        if (i == table->NumEntries) unmatched++;
    }
    failed = count != expected_defaults || unmatched ||
             (filtered ? nonzero_destinations != 0 : !other && table->NumEntries > expected_defaults);
    printf("%s exit=%lu defaults=%lu expected=%lu unmatched=%lu other_ipv4=%lu nonzero_destinations=%lu\n",
           failed ? "FAIL" : "PASS", exit_code, count, expected_defaults, unmatched, other, nonzero_destinations);
    free(matched);
    free(output);
    return failed;
}

static unsigned check_invalid(void)
{
    static const WCHAR arguments[] = L"unknown-command";
    DWORD exit_code = 0;
    unsigned failed;
    char *output;

    printf("COMMAND %ls\n", arguments);
    output = run_route(arguments, &exit_code);
    failed = !output || !exit_code || !output[0];
    printf("%s exit=%lu diagnostic=%s\n", failed ? "FAIL" : "PASS", exit_code,
           output && output[0] ? "present" : "missing");
    free(output);
    return failed;
}

int main(void)
{
    MIB_IPFORWARD_TABLE2 *table;
    ULONG i, defaults = 0;
    DWORD error;
    unsigned failures = 0;

    error = GetIpForwardTable2(AF_INET, &table);
    if (error)
    {
        printf("ERROR GetIpForwardTable2 win32=%lu\n", error);
        return 2;
    }
    for (i = 0; i < table->NumEntries; i++)
    {
        const MIB_IPFORWARD_ROW2 *row = &table->Table[i];

        if (!is_default(row)) continue;
        defaults++;
        print_gateway("API", row->NextHop.Ipv4.sin_addr.s_addr);
    }
    printf("API routes=%lu defaults=%lu\n", table->NumEntries, defaults);
    failures += check_print(L"print 0.0.0.0", TRUE, table, defaults);
    failures += check_print(L"print", FALSE, table, defaults);
    failures += check_invalid();
    FreeMibTable(table);
    printf("RESULT failures=%u\n", failures);
    return failures ? 1 : 0;
}
