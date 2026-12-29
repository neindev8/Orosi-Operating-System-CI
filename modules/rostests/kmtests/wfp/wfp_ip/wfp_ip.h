/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     WFP classification of whole IP packets, declarations
 * COPYRIGHT:   Copyright 2026 Ostap Brehin <osbre@protonmail.com>
 */

#ifndef _KMTEST_WFP_IP_H_
#define _KMTEST_WFP_IP_H_

#define IOCTL_WFPIP_SETUP    1
#define IOCTL_WFPIP_ARM      2
#define IOCTL_WFPIP_EXCHANGED 3
#define IOCTL_WFPIP_TEARDOWN 4

#define WFPIP_SERVER_PORT 47362
#define WFPIP_PAYLOAD "IPPKT001"

#endif
