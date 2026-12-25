/*
 * PROJECT:     LiberNT CRT library
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Common header of the x86 _CIxxx floating point helpers
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#pragma once

#include <precomp.h>

/* An optimizing MSVC turns sqrt() and friends into calls of these very helpers */
#ifdef _MSC_VER
#pragma function(acos, asin, atan, atan2, cos, cosh, exp, fmod)
#pragma function(log, log10, pow, sin, sinh, sqrt, tan, tanh)
#endif
