/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     A network layer send injection, and what the stack makes of it
 * COPYRIGHT:   Copyright 2026 LeewayOpenSoftware
 */

#pragma once

#define IOCTL_WFPSEND_SETUP     1
#define IOCTL_WFPSEND_INJECT    2
#define IOCTL_WFPSEND_CHECK     3
#define IOCTL_WFPSEND_TEARDOWN  4

#define WFPSEND_SOURCE       0x0a090909
#define WFPSEND_DESTINATION  0x0a000202
#define WFPSEND_PORT         51515
