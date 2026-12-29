#define STANDALONE
#include <apitest.h>

extern void func_attrib(void);
extern void func_cacls(void);
extern void func_cd(void);
extern void func_confirm(void);
extern void func_echo(void);
extern void func_exit(void);
extern void func_fc(void);
extern void func_fsutil(void);
extern void func_icacls(void);
extern void func_netutil(void);
extern void func_pushd(void);
extern void func_sc(void);
extern void func_script(void);
extern void func_shutdown(void);
extern void func_tasklist(void);
extern void func_wmic(void);

const struct test winetest_testlist[] =
{
    { "attrib", func_attrib },
    { "cacls", func_cacls },
    { "cd", func_cd },
    { "confirm", func_confirm },
    { "echo", func_echo },
    { "exit", func_exit },
    { "fc", func_fc },
    { "fsutil", func_fsutil },
    { "icacls", func_icacls },
    { "netutil", func_netutil },
    { "pushd", func_pushd },
    { "sc", func_sc },
    { "script", func_script },
    { "shutdown", func_shutdown },
    { "tasklist", func_tasklist },
    { "wmic", func_wmic },
    { 0, 0 }
};
