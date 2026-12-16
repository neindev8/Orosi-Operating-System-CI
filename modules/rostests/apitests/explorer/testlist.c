#define STANDALONE
#include <apitest.h>

extern void func_AppsIndex(void);
extern void func_StartMenuSwitch(void);
extern void func_TaskbarMove(void);
extern void func_VolumeOsd(void);

const struct test winetest_testlist[] =
{
    { "AppsIndex", func_AppsIndex },
    { "StartMenuSwitch", func_StartMenuSwitch },
    { "TaskbarMove", func_TaskbarMove },
    { "VolumeOsd", func_VolumeOsd },
    { 0, 0 }
};
