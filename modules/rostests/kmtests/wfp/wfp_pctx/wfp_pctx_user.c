/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Windows Filtering Platform provider context store test, user side
 * COPYRIGHT:   Copyright 2027 LeewayOpenSoftware
 */

#include <kmt_test.h>

#include "wfp_pctx.h"

START_TEST(WfpPctx)
{
    DWORD Error;

    Error = KmtLoadAndOpenDriver(L"WfpPctx", TRUE);
    ok_eq_int(Error, ERROR_SUCCESS);
    if (Error)
    {
        return;
    }

    /* the checks run in the driver, which imports the exports under test from fwpkclnt.sys */
    ok_eq_int(KmtSendUlongToDriver(IOCTL_WFPPCTX_RUN, 0), ERROR_SUCCESS);

    KmtCloseDriver();
    KmtUnloadDriver();
}
