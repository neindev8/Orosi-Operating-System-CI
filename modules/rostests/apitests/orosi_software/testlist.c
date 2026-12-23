#define STANDALONE
#include <apitest.h>

extern void func_command(void);
extern void func_inventory(void);
extern void func_version(void);

const struct test winetest_testlist[] =
{
    { "command", func_command },
    { "inventory", func_inventory },
    { "version", func_version },
    { 0, 0 }
};
