/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Windows Filtering Platform pended classification test declarations
 * COPYRIGHT:   Copyright 2026 LeewayOpenSoftware
 */

#ifndef _KMTEST_WFP_PEND_H_
#define _KMTEST_WFP_PEND_H_

#define IOCTL_WFPPEND_SETUP      1   /* register the callouts and the filters */
#define IOCTL_WFPPEND_MODE       2   /* ULONG: WFPPEND_MODE_* for the next connection */
#define IOCTL_WFPPEND_CHECK      3   /* ULONG: WFPPEND_MODE_* just run: check what the callout saw */
#define IOCTL_WFPPEND_UNREGISTER 4   /* unregister the connect callout with a context pended */
#define IOCTL_WFPPEND_LATE       5   /* complete and release the stale context (must be a no-op) */
#define IOCTL_WFPPEND_TEARDOWN   6

#define WFPPEND_MODE_NONE              0
#define WFPPEND_MODE_CLASSIFY_PERMIT   1  /* FwpsPendClassify0, completed later with PERMIT */
#define WFPPEND_MODE_CLASSIFY_BLOCK    2  /* FwpsPendClassify0, completed later with BLOCK */
#define WFPPEND_MODE_OPERATION_REAUTH  3  /* FwpsPendOperation0, completed later; reauthorized */
#define WFPPEND_MODE_NEVER             4  /* pended and never completed by the callout */
#define WFPPEND_MODE_INBOUND_OPERATION 5  /* RECV_ACCEPT: FwpsPendOperation0, completed later */
#define WFPPEND_MODE_CANNOT_PEND       6  /* pend attempted at a layer that cannot pend */

#define WFPPEND_SERVER_PORT 47351

#endif
