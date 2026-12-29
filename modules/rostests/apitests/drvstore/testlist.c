#define STANDALONE
#include <apitest.h>

extern void func_DrvStoreMissingFile(void);
extern void func_DrvStoreMissingNoEntry(void);
extern void func_DrvStoreMissingSubDir(void);
extern void func_DrvStoreStaging(void);
extern void func_PackageSignature(void);
extern void func_VerifyInfFile(void);

const struct test winetest_testlist[] =
{
    { "DrvStoreMissingFile", func_DrvStoreMissingFile },
    { "DrvStoreMissingNoEntry", func_DrvStoreMissingNoEntry },
    { "DrvStoreMissingSubDir", func_DrvStoreMissingSubDir },
    { "DrvStoreStaging", func_DrvStoreStaging },
    { "PackageSignature", func_PackageSignature },
    { "VerifyInfFile", func_VerifyInfFile },
    { 0, 0 }
};
