/* Opens and closes one file many times, to see whether wineserver's memory
 * grows with it (run it with file_open_loop_probe.sh).
 *
 *   file_open_loop_probe.exe <count> <milliseconds to wait afterwards>
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
    int i, count = argc > 1 ? atoi(argv[1]) : 1000;
    char path[MAX_PATH];
    HANDLE file;

    GetTempPathA(sizeof(path) - 32, path);
    strcat(path, "file_open_loop_probe.tmp");
    file = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    CloseHandle(file);
    for (i = 0; i < count; i++)
    {
        file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        if (file == INVALID_HANDLE_VALUE)
        {
            printf("open %d failed, error %lu\n", i, GetLastError());
            return 1;
        }
        CloseHandle(file);
    }
    printf("opened %d times\n", count);
    fflush(stdout);
    if (argc > 2) Sleep(atoi(argv[2]));
    DeleteFileA(path);
    return 0;
}
