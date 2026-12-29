#define STANDALONE
#include <apitest.h>

extern void func_DevGetObjectsContainer(void);
extern void func_DeviceIdListUser(void);
extern void func_ReenumerateDevNode(void);
extern void func_SwDeviceCreate(void);

const struct test winetest_testlist[] =
{
    { "DevGetObjectsContainer", func_DevGetObjectsContainer },
    { "DeviceIdListUser", func_DeviceIdListUser },
    { "ReenumerateDevNode", func_ReenumerateDevNode },
    { "SwDeviceCreate", func_SwDeviceCreate },
    { 0, 0 }
};
