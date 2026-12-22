#include <windows.h>
#include <tlhelp32.h>
#include <stdio.h>

static DWORD FindExplorer(void)
{
    PROCESSENTRY32W Entry;
    HANDLE Snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    DWORD Pid = 0;

    Entry.dwSize = sizeof(Entry);
    if (Snap == INVALID_HANDLE_VALUE)
        return 0;
    for (BOOL Ok = Process32FirstW(Snap, &Entry); Ok; Ok = Process32NextW(Snap, &Entry))
    {
        if (!lstrcmpiW(Entry.szExeFile, L"explorer.exe"))
            Pid = Entry.th32ProcessID;
    }
    CloseHandle(Snap);
    return Pid;
}

int main(int argc, char **argv)
{
    int Samples = argc > 1 ? atoi(argv[1]) : 10;
    int Seconds = argc > 2 ? atoi(argv[2]) : 30;
    DWORD Pid = FindExplorer();
    HANDLE Process = Pid ? OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, Pid) : NULL;
    int i;

    printf("explorer pid %lu handle %p\n", Pid, Process);
    for (i = 0; i < Samples && Process != NULL; i++)
    {
        printf("t=%d user=%lu gdi=%lu\n", i * Seconds, GetGuiResources(Process, GR_USEROBJECTS), GetGuiResources(Process, GR_GDIOBJECTS));
        fflush(stdout);
        Sleep(Seconds * 1000);
    }
    return Process != NULL ? 0 : 1;
}
