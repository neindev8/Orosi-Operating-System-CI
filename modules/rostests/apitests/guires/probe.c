#include <windows.h>
#include <tlhelp32.h>
#include <stdio.h>

typedef struct { PVOID Head; PVOID Owner; BYTE Type; BYTE Flags; WORD Uniq; } HEENTRY;
typedef struct { PVOID Info; HEENTRY *List; ULONG Count; } SHAREDINFO_;

static void CountIcons(ULONG *Total, ULONG *Unowned)
{
    SHAREDINFO_ *Shared = (SHAREDINFO_ *)GetProcAddress(GetModuleHandleW(L"user32.dll"), "gSharedInfo");
    ULONG i;

    *Total = *Unowned = 0;
    if (Shared == NULL || Shared->List == NULL)
        return;
    for (i = 0; i < Shared->Count; i++)
    {
        if (Shared->List[i].Type == 3 && Shared->List[i].Head != NULL)
        {
            (*Total)++;
            if (Shared->List[i].Owner == NULL)
                (*Unowned)++;
        }
    }
}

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
        ULONG Icons, Unowned;

        CountIcons(&Icons, &Unowned);
        printf("t=%d user=%lu gdi=%lu icons_system=%lu icons_without_owner=%lu\n", i * Seconds, GetGuiResources(Process, GR_USEROBJECTS), GetGuiResources(Process, GR_GDIOBJECTS), Icons, Unowned);
        fflush(stdout);
        Sleep(Seconds * 1000);
    }
    return Process != NULL ? 0 : 1;
}
