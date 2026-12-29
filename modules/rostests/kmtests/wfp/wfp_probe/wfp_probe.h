/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Measurement probe for the undocumented WFP injection and option calls
 * COPYRIGHT:   Copyright 2026 LeewayOpenSoftware
 */

#pragma once

#define IOCTL_WFPPROBE_SETUP        1
#define IOCTL_WFPPROBE_SEND_FOREIGN 2
#define IOCTL_WFPPROBE_RECV_INJECT  3
#define IOCTL_WFPPROBE_OPTIONS_ARM  4
#define IOCTL_WFPPROBE_OPTIONS_DONE 5
#define IOCTL_WFPPROBE_ABORT_ARM    6
#define IOCTL_WFPPROBE_ABORT_DONE   7
#define IOCTL_WFPPROBE_TEARDOWN     8

typedef struct _WFPPROBE_SETUP
{
    ULONG LoopbackIndex;
    ULONG RealIndex;
    ULONG64 LoopbackLuid;
    ULONG64 RealLuid;
    ULONG RemoteAddress;  /* host order */
    ULONG LocalAddress;   /* host order, the address of the real interface */
    USHORT RemotePort;    /* host order, the port the user half listens on */
    USHORT LocalPort;     /* host order */
} WFPPROBE_SETUP, *PWFPPROBE_SETUP;
