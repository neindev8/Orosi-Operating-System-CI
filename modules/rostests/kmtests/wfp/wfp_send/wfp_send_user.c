/*
 * PROJECT:     LiberNT user-mode tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     A network layer send injection, and what the stack makes of it
 * COPYRIGHT:   Copyright 2026 LeewayOpenSoftware
 */

#include <kmt_test.h>

#include "wfp_send.h"

START_TEST(WfpSend)
{
    KmtLoadDriver(L"wfpsend", FALSE);
    KmtOpenDriver();

    ok_eq_int(KmtSendToDriver(IOCTL_WFPSEND_SETUP), ERROR_SUCCESS);

    /* The injection and everything asked about it happen in the driver: a network layer send
       injection takes a whole packet, which only a kernel caller can hand over. */
    ok_eq_int(KmtSendToDriver(IOCTL_WFPSEND_INJECT), ERROR_SUCCESS);
    ok_eq_int(KmtSendToDriver(IOCTL_WFPSEND_CHECK), ERROR_SUCCESS);
    ok_eq_int(KmtSendToDriver(IOCTL_WFPSEND_TEARDOWN), ERROR_SUCCESS);

    KmtCloseDriver();
    KmtUnloadDriver();
}
