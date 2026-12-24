/*
 * PROJECT:     Orosi Windows Installer service
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Registers the products that a user installs for themselves
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

DWORD StartUserProductServer(void);
void StopUserProductServer(void);

#ifdef __cplusplus
}
#endif
