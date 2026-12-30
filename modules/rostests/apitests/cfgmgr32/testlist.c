#define STANDALONE
#include <apitest.h>

extern void func_DevGetObjectsContainer(void);
extern void func_DeviceIdListUser(void);
extern void func_OpenDevNodeKey(void);
extern void func_ReenumerateDevNode(void);

const struct test winetest_testlist[] =
{
    { "DevGetObjectsContainer", func_DevGetObjectsContainer },
    { "DeviceIdListUser", func_DeviceIdListUser },
    { "OpenDevNodeKey",       func_OpenDevNodeKey },
    { "ReenumerateDevNode", func_ReenumerateDevNode },
    { 0, 0 }
};
