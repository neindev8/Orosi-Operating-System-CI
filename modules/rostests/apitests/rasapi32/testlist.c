/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Test list for rasapi32
 * COPYRIGHT:   Copyright 2027 LeewayOpenSoftware
 */

#define STANDALONE
#include <apitest.h>

extern void func_PhonebookPath(void);

const struct test winetest_testlist[] =
{
    { "PhonebookPath", func_PhonebookPath },

    { 0, 0 }
};
