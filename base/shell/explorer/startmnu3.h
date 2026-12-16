/*
 * PROJECT:     Orosi Explorer
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Windows 11 style Start menu host (StartMenuStyle 1)
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#pragma once

#include "startmnucommon.h"

HRESULT StartMenu3_Create(IN ITrayWindow *Tray, IN HWND hwndTray);
HRESULT StartMenu3_Popup(IN const RECT *prcStartBtn, IN UINT uPosition);
VOID StartMenu3_Hide(VOID);
BOOL StartMenu3_IsVisible(VOID);
VOID StartMenu3_Destroy(VOID);
VOID StartMenu3_PinsChanged(VOID);
