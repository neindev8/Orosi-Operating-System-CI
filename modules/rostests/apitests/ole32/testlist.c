
#define STANDALONE
#include <wine/test.h>

extern void func_callcontrol(void);
extern void func_dropfiles(void);
extern void func_globaloptions(void);
extern void func_initializespy(void);
extern void func_localserver(void);
extern void func_neutral(void);
extern void func_newmoniker(void);
extern void func_security(void);
extern void func_storagestat(void);
extern void func_surrogate(void);
extern void func_uninitquit(void);

const struct test winetest_testlist[] =
{
    { "callcontrol", func_callcontrol },
    { "dropfiles", func_dropfiles },
    { "globaloptions", func_globaloptions },
    { "initializespy", func_initializespy },
    { "localserver", func_localserver },
    { "neutral", func_neutral },
    { "newmoniker", func_newmoniker },
    { "security", func_security },
    { "storagestat", func_storagestat },
    { "surrogate", func_surrogate },
    { "uninitquit", func_uninitquit },

    { 0, 0 }
};
