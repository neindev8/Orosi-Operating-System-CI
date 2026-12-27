/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     C++ exceptions through the frame handler of a UCRT module
 *              (__CxxFrameHandler4 for MSVC x64 code)
 */

#include <apitest.h>
#include <windows.h>
#include <string.h>

extern "C" int __cdecl __uncaught_exceptions(void);

static int g_dtors;
static int g_uncaught_in_dtor;

struct Counted
{
    ~Counted() { g_dtors++; }
};

struct Probe
{
    ~Probe() { g_uncaught_in_dtor = __uncaught_exceptions(); }
};

struct Base
{
    int value;
};

struct Derived : Base
{
    explicit Derived(int v) { value = v; }
};

/* Whether this executable's frames use __CxxFrameHandler4 */
static BOOL ImportsFrameHandler4(void)
{
    BYTE *base = (BYTE *)GetModuleHandleW(NULL);
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY *dir = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    IMAGE_IMPORT_DESCRIPTOR *imp;

    if (!dir->VirtualAddress) return FALSE;
    for (imp = (IMAGE_IMPORT_DESCRIPTOR *)(base + dir->VirtualAddress); imp->Name; imp++)
    {
        IMAGE_THUNK_DATA *thunk = (IMAGE_THUNK_DATA *)(base + (imp->OriginalFirstThunk ? imp->OriginalFirstThunk : imp->FirstThunk));
        for (; thunk->u1.AddressOfData; thunk++)
        {
            if (IMAGE_SNAP_BY_ORDINAL(thunk->u1.Ordinal)) continue;
            if (!strcmp((char *)((IMAGE_IMPORT_BY_NAME *)(base + thunk->u1.AddressOfData))->Name, "__CxxFrameHandler4"))
                return TRUE;
        }
    }
    return FALSE;
}

static __declspec(noinline) void Throw(int value)
{
    Counted c;
    throw value;
}

static __declspec(noinline) void Level3(int value)
{
    Counted c;
    Throw(value);
}

static __declspec(noinline) void Level2(int value)
{
    Counted c;
    Level3(value);
}

static __declspec(noinline) void Rethrow(void)
{
    try
    {
        Throw(7);
    }
    catch (int)
    {
        Counted c;
        throw;
    }
}

static __declspec(noinline) void ThrowWithProbe(void)
{
    Probe p;
    throw 1;
}

static void TestCatch(void)
{
    int got = 0;

    g_dtors = 0;
    try
    {
        Throw(42);
    }
    catch (int e)
    {
        got = e;
    }
    ok_int(got, 42);
    ok_int(g_dtors, 1);
}

static void TestUnwindFrames(void)
{
    int got = 0;

    g_dtors = 0;
    try
    {
        Level2(5);
    }
    catch (int e)
    {
        got = e;
    }
    ok_int(got, 5);
    ok_int(g_dtors, 3);
}

static void TestRethrow(void)
{
    int got = 0;

    g_dtors = 0;
    try
    {
        Rethrow();
    }
    catch (int e)
    {
        got = e;
    }
    ok_int(got, 7);
    ok_int(g_dtors, 2);
}

static void TestBaseClassAndNoMatch(void)
{
    int got = 0, wrong = 0;

    try
    {
        try
        {
            throw Derived(9);
        }
        catch (int)
        {
            wrong = 1;
        }
    }
    catch (const Base &b)
    {
        got = b.value;
    }
    ok_int(wrong, 0);
    ok_int(got, 9);
}

static void TestThrowInCatch(void)
{
    int outer = 0;
    double inner = 0;

    g_dtors = 0;
    try
    {
        throw 1;
    }
    catch (int e)
    {
        Counted c;
        outer = e;
        try
        {
            throw 2.5;
        }
        catch (double d)
        {
            inner = d;
        }
    }
    ok_int(outer, 1);
    ok(inner == 2.5, "inner %f\n", inner);
    ok_int(g_dtors, 1);

    outer = 0;
    try
    {
        try
        {
            throw 3;
        }
        catch (int)
        {
            throw "text";
        }
    }
    catch (const char *s)
    {
        outer = !strcmp(s, "text");
    }
    ok_int(outer, 1);
}

static void TestCatchAll(void)
{
    int caught = 0;

    try
    {
        throw 1.5f;
    }
    catch (...)
    {
        caught = 1;
    }
    ok_int(caught, 1);
}

static void TestUncaughtExceptions(void)
{
    g_uncaught_in_dtor = -1;
    ok_int(__uncaught_exceptions(), 0);
    try
    {
        ThrowWithProbe();
    }
    catch (int)
    {
        ok_int(__uncaught_exceptions(), 0);
    }
    ok_int(g_uncaught_in_dtor, 1);
    ok_int(__uncaught_exceptions(), 0);
}

START_TEST(cxxeh)
{
    BOOL fh4 = ImportsFrameHandler4();

    trace("__CxxFrameHandler4 %s\n", fh4 ? "imported" : "not imported");
#if defined(_M_AMD64) && defined(_MSC_VER) && !defined(__clang__)
    ok(fh4, "an MSVC x64 build of this test must use __CxxFrameHandler4\n");
#endif

    TestCatch();
    TestUnwindFrames();
    TestRethrow();
    TestBaseClassAndNoMatch();
    TestThrowInCatch();
    TestCatchAll();
    TestUncaughtExceptions();
}
