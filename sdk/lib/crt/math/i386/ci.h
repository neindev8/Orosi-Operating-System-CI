/*
 * PROJECT:     LiberNT CRT library
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Common header of the x86 _CIxxx floating point helpers
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#pragma once

#include <precomp.h>

/* An optimizing MSVC turns sqrt() and friends into calls of these very helpers */
#ifdef _MSC_VER
#pragma function(acos, asin, atan, atan2, cos, cosh, exp, fmod)
#pragma function(log, log10, pow, sin, sinh, sqrt, tan, tanh)
#endif

/* The C functions may use all eight x87 registers, but the caller of a helper may still hold
 * values there: they are put aside during the call */
typedef struct
{
    int Count;
    unsigned char Values[8][10];
} CI_STACK;

static void ci_save(CI_STACK *Stack)
{
#if defined(_MSC_VER) && !defined(__clang__)
    __asm
    {
        mov ecx, Stack
        lea edx, [ecx + 4]
        mov dword ptr [ecx], 0
    next:
        fxam
        fnstsw ax
        and ah, 45h
        cmp ah, 41h /* C3 and C0 without C2: the register is empty */
        je done
        fstp tbyte ptr [edx]
        add edx, 10
        inc dword ptr [ecx]
        jmp next
    done:
    }
#else
    unsigned short Status;

    for (Stack->Count = 0; ; Stack->Count++)
    {
        __asm__ __volatile__("fxam; fnstsw %0" : "=a" (Status));
        if ((Status & 0x4500) == 0x4100) /* empty */
            break;
        __asm__ __volatile__("fstpt %0" : "=m" (Stack->Values[Stack->Count]));
    }
#endif
}

static void ci_restore(const CI_STACK *Stack)
{
#if defined(_MSC_VER) && !defined(__clang__)
    __asm
    {
        mov ecx, Stack
        mov eax, [ecx]
        lea edx, [eax + eax * 4]
        lea edx, [ecx + edx * 2 + 4]
    next:
        test eax, eax
        jz done
        sub edx, 10
        fld tbyte ptr [edx]
        dec eax
        jmp next
    done:
    }
#else
    int i;

    for (i = Stack->Count; i > 0; i--)
        __asm__ __volatile__("fldt %0" : : "m" (Stack->Values[i - 1]));
#endif
}

#define CI_RETURN(call) \
    { \
        CI_STACK Stack; \
        volatile double Result; \
        ci_save(&Stack); \
        Result = (call); \
        ci_restore(&Stack); \
        return Result; \
    }
