#define STANDALONE
#include <apitest.h>

extern void func_exports(void);

const struct test winetest_testlist[] =
{
    { "exports", func_exports },
    { 0, 0 }
};
