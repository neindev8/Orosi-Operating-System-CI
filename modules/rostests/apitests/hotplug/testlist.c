#define STANDALONE
#include <apitest.h>

extern void func_broadcast(void);

const struct test winetest_testlist[] =
{
    { "broadcast", func_broadcast },
    { 0, 0 }
};
