/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Tests for the x86 _CIxxx helpers (arguments and result on the x87 stack)
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include <apitest.h>
#include <math.h>

typedef double (__cdecl *PUNARY)(double);
typedef double (__cdecl *PBINARY)(double, double);

/* Below the arguments, to see that the helper leaves the rest of the stack alone */
static const double s_Marker = 1234.5;

static const struct { const char *Name; double X, Expected; } s_Helpers1[] =
{
    { "_CIacos", 0.5, 1.0471975511965979 },
    { "_CIasin", 0.5, 0.5235987755982989 },
    { "_CIatan", 0.5, 0.4636476090008061 },
    { "_CIcos", 0.5, 0.8775825618903728 },
    { "_CIcosh", 0.5, 1.1276259652063807 },
    { "_CIexp", 0.5, 1.6487212707001282 },
    { "_CIlog", 2.5, 0.9162907318741551 },
    { "_CIlog10", 2.5, 0.3979400086720376 },
    { "_CIsin", 0.5, 0.479425538604203 },
    { "_CIsinh", 0.5, 0.5210953054937474 },
    { "_CIsqrt", 2.0, 1.4142135623730951 },
    { "_CItan", 0.5, 0.5463024898437905 },
    { "_CItanh", 0.5, 0.46211715726000974 },
};

static const struct { const char *Name; double X, Y, Expected; } s_Helpers2[] =
{
    { "_CIatan2", 1.0, 3.0, 0.3217505543966422 },
    { "_CIfmod", 7.5, 2.0, 1.5 },
    { "_CIpow", 2.0, 3.0, 8.0 },
};

/* Functions that need the helpers inside the DLL */
static const struct { const char *Name; double X, Expected; } s_Plain1[] =
{
    { "sqrt", 2.0, 1.4142135623730951 },
    { "asin", 0.5, 0.5235987755982989 },
    { "_j0", 1.0, 0.7651976865579666 },
    { "_j1", 1.0, 0.4400505857449335 },
    { "_y0", 1.0, 0.08825696421567696 },
    { "_y1", 1.0, -0.7812128213002887 },
    { "asinh", 2.0, 1.4436354751788103 },
    { "acosh", 2.0, 1.3169578969248166 },
};

static const struct { const char *Name; double X, Y, Expected; } s_Plain2[] =
{
    { "_hypot", 3.0, 4.0, 5.0 },
    { "_cabs", 3.0, 4.0, 5.0 }, /* struct _complex by value: the same two doubles */
    { "hypot", 3.0, 4.0, 5.0 },
};

static double CallHelper(FARPROC Function, int Count, double X, double Y, double *Marker)
{
    double Result, Below;
#ifdef _MSC_VER
    __asm
    {
        fld s_Marker
        fld X
        cmp Count, 2
        jne call_it
        fld Y
    call_it:
        call Function
        fstp Result
        fstp Below
    }
#else
    __asm__ __volatile__(
        "fldl %2\n\t"
        "fldl %3\n\t"
        "cmpl $2, %5\n\t"
        "jne 1f\n\t"
        "fldl %4\n\t"
        "1:\n\t"
        "call *%6\n\t"
        "fstpl %0\n\t"
        "fstpl %1\n\t"
        : "=m" (Result), "=m" (Below)
        : "m" (s_Marker), "m" (X), "m" (Y), "m" (Count), "m" (Function)
        : "eax", "ecx", "edx", "cc", "memory",
          "st", "st(1)", "st(2)", "st(3)", "st(4)", "st(5)", "st(6)", "st(7)");
#endif
    *Marker = Below;
    return Result;
}

static BOOL IsClose(double Value, double Expected)
{
    return fabs(Value - Expected) <= fabs(Expected) * 1e-14;
}

static void TestDll(const char *DllName, int HelperCount)
{
    HMODULE Module = LoadLibraryA(DllName);
    FARPROC Function;
    double Result, Marker;
    int i, Found = 0;

    ok(Module != NULL, "%s: error %lu\n", DllName, GetLastError());
    if (!Module)
        return;

    for (i = 0; i < _countof(s_Helpers1); i++)
    {
        Function = GetProcAddress(Module, s_Helpers1[i].Name);
        if (!Function)
            continue;
        Found++;
        Result = CallHelper(Function, 1, s_Helpers1[i].X, 0.0, &Marker);
        ok(IsClose(Result, s_Helpers1[i].Expected), "%s %s(%.17g) = %.17g, expected %.17g\n",
           DllName, s_Helpers1[i].Name, s_Helpers1[i].X, Result, s_Helpers1[i].Expected);
        ok(Marker == s_Marker, "%s %s: x87 stack holds %.17g\n", DllName, s_Helpers1[i].Name, Marker);
    }

    for (i = 0; i < _countof(s_Helpers2); i++)
    {
        Function = GetProcAddress(Module, s_Helpers2[i].Name);
        if (!Function)
            continue;
        Found++;
        Result = CallHelper(Function, 2, s_Helpers2[i].X, s_Helpers2[i].Y, &Marker);
        ok(IsClose(Result, s_Helpers2[i].Expected), "%s %s(%.17g, %.17g) = %.17g, expected %.17g\n",
           DllName, s_Helpers2[i].Name, s_Helpers2[i].X, s_Helpers2[i].Y, Result, s_Helpers2[i].Expected);
        ok(Marker == s_Marker, "%s %s: x87 stack holds %.17g\n", DllName, s_Helpers2[i].Name, Marker);
    }
    ok(Found == HelperCount, "%s has %d helpers, expected %d\n", DllName, Found, HelperCount);

    for (i = 0; i < _countof(s_Plain1); i++)
    {
        Function = GetProcAddress(Module, s_Plain1[i].Name);
        if (!Function)
            continue;
        Result = ((PUNARY)Function)(s_Plain1[i].X);
        ok(IsClose(Result, s_Plain1[i].Expected), "%s %s(%.17g) = %.17g, expected %.17g\n",
           DllName, s_Plain1[i].Name, s_Plain1[i].X, Result, s_Plain1[i].Expected);
    }

    for (i = 0; i < _countof(s_Plain2); i++)
    {
        Function = GetProcAddress(Module, s_Plain2[i].Name);
        if (!Function)
            continue;
        Result = ((PBINARY)Function)(s_Plain2[i].X, s_Plain2[i].Y);
        ok(IsClose(Result, s_Plain2[i].Expected), "%s %s(%.17g, %.17g) = %.17g, expected %.17g\n",
           DllName, s_Plain2[i].Name, s_Plain2[i].X, s_Plain2[i].Y, Result, s_Plain2[i].Expected);
    }

    FreeLibrary(Module);
}

START_TEST(x87helpers)
{
    TestDll("msvcrt.dll", 16);
    TestDll("ucrtbase.dll", 16);
    TestDll("ntdll.dll", 5);
}
