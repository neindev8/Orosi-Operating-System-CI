/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     How long a connectionless endpoint's classification state lives
 * COPYRIGHT:   Copyright 2026 LeewayOpenSoftware
 */

#pragma once

#define IOCTL_WFPLIFE_SETUP          1
#define IOCTL_WFPLIFE_ARM            2
#define IOCTL_WFPLIFE_BURST          3
#define IOCTL_WFPLIFE_SHORT_IDLES    4
#define IOCTL_WFPLIFE_LONG_IDLE      5
#define IOCTL_WFPLIFE_MCAST_SHORT    6
#define IOCTL_WFPLIFE_MCAST_LONG     7
#define IOCTL_WFPLIFE_ARM_LONG       8
#define IOCTL_WFPLIFE_OPTION_LONG    9
#define IOCTL_WFPLIFE_ARM_SHORT     10
#define IOCTL_WFPLIFE_OPTION_SHORT  11
#define IOCTL_WFPLIFE_GROUPS        12
#define IOCTL_WFPLIFE_SWEEP         13
#define IOCTL_WFPLIFE_TEARDOWN      14

#define WFPLIFE_PORT       51521
#define WFPLIFE_BURST      10

/* The silences the measurement on Windows 11 26100 gives. A state is deleted by a sweep that runs
   about every twenty-one seconds and takes entries idle for roughly sixty seconds for a peer and
   thirty for a group, so a wait that is meant to keep the state stays well under the threshold and
   a wait that is meant to end it stays well over it, out of reach of the sweep's own slack. */
#define WFPLIFE_SHORT_1_MS   10000
#define WFPLIFE_SHORT_2_MS   20000
#define WFPLIFE_SHORT_3_MS   40000
#define WFPLIFE_LONG_MS     100000
#define WFPLIFE_MCAST_KEEP_MS 20000
#define WFPLIFE_MCAST_MS      65000
#define WFPLIFE_OPTION_MS     4000

/* What a callout asks for with FwpsClassifyOptionSet0 in the two option phases, in seconds: one
   longer than the stack's own lifetime and one shorter, both of which the measurement shows taking
   effect once the sweep is given time to act. */
#define WFPLIFE_LIFETIME_LONG   3600
#define WFPLIFE_LIFETIME_SHORT    10

/* How long a phase waits for the sweep to notice a state whose life is over: longer than the
   twenty-one seconds measured between sweeps. */
#define WFPLIFE_SWEEP_MS      45000

/* How long a phase waits after closing the endpoint of the phase before it. */
#define WFPLIFE_SETTLE_MS      2000
