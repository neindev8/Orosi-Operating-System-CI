#define STANDALONE
#include <apitest.h>

extern void func_delivery(void);

const struct test winetest_testlist[] =
{
    { "delivery", func_delivery },
    { 0, 0 }
};
