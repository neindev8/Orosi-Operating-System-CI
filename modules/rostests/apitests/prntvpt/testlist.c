#define STANDALONE
#include <apitest.h>

extern void func_prntvpt(void);

const struct test winetest_testlist[] =
{
    { "prntvpt", func_prntvpt },
    { 0, 0 }
};
