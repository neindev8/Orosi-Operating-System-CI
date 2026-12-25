/*
 * PROJECT:     Orosi API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Installing without administrator rights
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#pragma once

HANDLE create_standard_token(void);
UINT run_as(HANDLE token, PCWSTR package, PCWSTR properties);
