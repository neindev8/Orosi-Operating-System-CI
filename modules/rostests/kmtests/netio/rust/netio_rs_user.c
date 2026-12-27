/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Runs the self-test of the shared Rust crate inside netio.sys, user half
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include <kmt_test.h>

#include "netio_rs.h"

START_TEST(NetioRs)
{
    DWORD Error;

    Error = KmtLoadAndOpenDriver(L"NetioRs", FALSE);
    ok_eq_ulong(Error, (DWORD)ERROR_SUCCESS);
    if (Error)
        return;

    ok(KmtSendToDriver(IOCTL_NETIORS_RUN) == ERROR_SUCCESS, "kernel half failed\n");

    KmtCloseDriver();
    KmtUnloadDriver();
}
