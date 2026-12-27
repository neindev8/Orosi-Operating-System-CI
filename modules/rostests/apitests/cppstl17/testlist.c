#define STANDALONE
#include <apitest.h>

extern void func_atexit(void);
extern void func_cxxeh(void);
extern void func_lengths(void);
extern void func_stdio(void);
extern void func_stdio_common(void);
extern void func_to_string(void);

const struct test winetest_testlist[] =
{
    { "atexit", func_atexit },
    { "cxxeh", func_cxxeh },
    { "lengths", func_lengths },
    { "stdio", func_stdio },
    { "stdio_common", func_stdio_common },
    { "to_string", func_to_string },
    { 0, 0 }
};
