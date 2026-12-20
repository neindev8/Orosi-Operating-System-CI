#include "precomp.h"

START_TEST(SyscallStub)
{
#ifdef _M_AMD64
    static const UCHAR Tail[] = { 0xF6, 0x04, 0x25, 0x08, 0x03, 0xFE, 0x7F, 0x01, 0x75, 0x03,
                                  0x0F, 0x05, 0xC3, 0xCD, 0x2E, 0xC3 };
    static const char *Names[] = { "NtClose", "NtMapViewOfSection", "NtCreateSection",
                                   "NtQueryInformationProcess", "ZwClose" };
    HMODULE Ntdll = GetModuleHandleW(L"ntdll.dll");
    ULONG i;

    for (i = 0; i < ARRAYSIZE(Names); i++)
    {
        const UCHAR *Code = (const UCHAR *)GetProcAddress(Ntdll, Names[i]);

        ok(Code != NULL, "%s not exported\n", Names[i]);
        if (!Code)
            continue;
        ok(Code[0] == 0x4C && Code[1] == 0x8B && Code[2] == 0xD1 && Code[3] == 0xB8,
           "%s: prologue %02x %02x %02x %02x\n", Names[i], Code[0], Code[1], Code[2], Code[3]);
        ok(!memcmp(Code + 8, Tail, sizeof(Tail)), "%s: stub body differs from mov eax / test SystemCall / syscall / int 2e\n",
           Names[i]);
    }
    {
        HMODULE Win32u = LoadLibraryW(L"win32u.dll");
        const UCHAR *Code = Win32u ? (const UCHAR *)GetProcAddress(Win32u, "NtUserGetMessage") : NULL;

        ok(Code != NULL, "win32u NtUserGetMessage not found
");
        if (Code)
            ok(Code[0] == 0x4C && Code[1] == 0x8B && Code[2] == 0xD1 && Code[3] == 0xB8 && !memcmp(Code + 8, Tail, sizeof(Tail)),
               "win32u NtUserGetMessage: stub body differs
");
    }
    ok(SharedUserData->SystemCall == 0, "SystemCall %lu\n", SharedUserData->SystemCall);
#else
    skip("x64 stub layout only\n");
#endif
}
