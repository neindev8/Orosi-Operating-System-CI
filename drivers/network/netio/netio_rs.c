/*
 * PROJECT:     LiberNT network I/O driver
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Bug-check shim for the Rust part of netio.sys
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include <ntifs.h>

/* The registered value, see bugcodes.mc */
#ifndef LEEWAY_RUST_PANIC
#define LEEWAY_RUST_PANIC 0x4C524D00
#endif

/*
 * Target of the panic handler in netio_rs. The Rust build is checked to contain no reachable panic, so
 * this is the one controlled stop if that ever fails. P1 = reason (0x01 a panic reached the handler),
 * P2 = source file pointer, P3 = line, P4 = file length. Never returns, allocates nothing.
 */
DECLSPEC_NORETURN VOID
NetioRsFatalStop(ULONG Reason, const UCHAR *File, SIZE_T FileLen, ULONG Line)
{
    KeBugCheckEx(LEEWAY_RUST_PANIC, (ULONG_PTR)Reason, (ULONG_PTR)File, (ULONG_PTR)Line, (ULONG_PTR)FileLen);
}
