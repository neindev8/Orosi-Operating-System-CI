/*
 * PROJECT:     LiberNT
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Test list for the netsh tests
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 */

#define STANDALONE
#include <apitest.h>

extern void func_advfirewall(void);
extern void func_commands(void);
extern void func_interface_ip(void);
extern void func_interface_tags(void);

const struct test winetest_testlist[] =
{
    { "advfirewall", func_advfirewall },
    { "commands", func_commands },
    { "interface_ip", func_interface_ip },
    { "interface_tags", func_interface_tags },
    { 0, 0 }
};
