#define STANDALONE
#include <apitest.h>

extern void func_basicui(void);
extern void func_classesroot(void);
extern void func_diskfull(void);
extern void func_elevation(void);
extern void func_exeaction(void);
extern void func_featurecost(void);
extern void func_filesource(void);
extern void func_folders(void);
extern void func_installdir(void);
extern void func_installend(void);
extern void func_logpolicy(void);
extern void func_msgbox(void);
extern void func_peruser(void);
extern void func_readaccess(void);
extern void func_reboot(void);
extern void func_removepatches(void);
extern void func_rollback(void);
extern void func_scope(void);
extern void func_uiphase(void);
extern void func_userservice(void);

const struct test winetest_testlist[] =
{
    { "basicui", func_basicui },
    { "classesroot", func_classesroot },
    { "diskfull", func_diskfull },
    { "elevation", func_elevation },
    { "exeaction", func_exeaction },
    { "featurecost", func_featurecost },
    { "filesource", func_filesource },
    { "folders", func_folders },
    { "installdir", func_installdir },
    { "installend", func_installend },
    { "logpolicy", func_logpolicy },
    { "msgbox", func_msgbox },
    { "peruser", func_peruser },
    { "readaccess", func_readaccess },
    { "reboot", func_reboot },
    { "removepatches", func_removepatches },
    { "rollback", func_rollback },
    { "scope", func_scope },
    { "uiphase", func_uiphase },
    { "userservice", func_userservice },
    { 0, 0 }
};
