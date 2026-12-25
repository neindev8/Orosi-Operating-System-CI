#define STANDALONE
#include <apitest.h>

extern void func_basicui(void);
extern void func_classesroot(void);
extern void func_exeaction(void);
extern void func_filesource(void);
extern void func_folders(void);
extern void func_installdir(void);
extern void func_installend(void);
extern void func_msgbox(void);
extern void func_peruser(void);
extern void func_readaccess(void);
extern void func_reboot(void);
extern void func_removepatches(void);
extern void func_rollback(void);
extern void func_uiphase(void);
extern void func_userservice(void);

const struct test winetest_testlist[] =
{
    { "basicui", func_basicui },
    { "classesroot", func_classesroot },
    { "exeaction", func_exeaction },
    { "filesource", func_filesource },
    { "folders", func_folders },
    { "installdir", func_installdir },
    { "installend", func_installend },
    { "msgbox", func_msgbox },
    { "peruser", func_peruser },
    { "readaccess", func_readaccess },
    { "reboot", func_reboot },
    { "removepatches", func_removepatches },
    { "rollback", func_rollback },
    { "uiphase", func_uiphase },
    { "userservice", func_userservice },
    { 0, 0 }
};
