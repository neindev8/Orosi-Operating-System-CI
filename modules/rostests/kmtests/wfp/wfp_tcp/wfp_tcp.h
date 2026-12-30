/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Windows Filtering Platform stream test declarations
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 */

#ifndef _KMTEST_WFP_TCP_H_
#define _KMTEST_WFP_TCP_H_

#define IOCTL_WFPTCP_SETUP     1
#define IOCTL_WFPTCP_CONNECTED 2
#define IOCTL_WFPTCP_EXCHANGED 3
#define IOCTL_WFPTCP_CLOSED    4
#define IOCTL_WFPTCP_TEARDOWN  5
#define IOCTL_WFPTCP_SHUTDOWN  6
#define IOCTL_WFPTCP_ARM_INJECT 7
#define IOCTL_WFPTCP_INJECTED  8
#define IOCTL_WFPTCP_ARM_ABORT 9
#define IOCTL_WFPTCP_ABORTED   10
#define IOCTL_WFPTCP_ARM_BIG   11
#define IOCTL_WFPTCP_BIG_DONE  12

#define IOCTL_WFPTCP_ARM_IDLE  13
#define IOCTL_WFPTCP_IDLE_DONE 14

#define WFPTCP_SERVER_PORT 47341

/* How long the quiet phase keeps the connection saying nothing. It has to be longer than the life
   of the state of a CONNECTIONLESS endpoint plus one sweep of the engine, because that is the
   machinery this phase is here to keep away from a connection: sixty seconds and fifteen, with
   slack for a sweep that has only just gone past. */
#define WFPTCP_IDLE_MS         85000

#endif
