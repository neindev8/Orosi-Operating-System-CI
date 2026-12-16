#pragma once

#define WIN32_NO_STATUS
#include <stdarg.h>
#include <stdlib.h>
#include <windef.h>
#include <winbase.h>
#include <winuser.h>
#include <commctrl.h>
#include <cpl.h>
#include <tchar.h>

#include "resource.h"

extern HINSTANCE hApplet;

void ShowAdministrator(HWND parent);
