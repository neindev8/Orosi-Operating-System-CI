/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Rust part of netio.sys, declarations shared by both halves
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#ifndef _KMTEST_NETIO_RS_H_
#define _KMTEST_NETIO_RS_H_

#define IOCTL_NETIORS_RUN 1


VOID NetioRsTimerWheelTest(VOID);

#endif
