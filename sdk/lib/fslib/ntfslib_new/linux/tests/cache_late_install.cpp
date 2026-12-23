/*
 * PROJECT:     Orosi NTFS library
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     A block read from the device earlier must not replace newer cached bytes
 */

/*
 * A model of the kernel block cache (env/km/km.cpp) reduced to what decides
 * the case: one slot per block, a dirty flag, write-back, and the store of a
 * block that a read miss fetched with the lock dropped. It uses the same
 * stamp rule as the driver (cachestamp.h). The driver's own wiring is not
 * compiled here.
 */

#include <cstdio>
#include <map>
#include <string>

#include "../../env/km/cachestamp.h"

struct Slot
{
    std::string Data;
    bool Dirty;
};

struct Model
{
    std::map<unsigned long long, std::string> Disk;
    std::map<unsigned long long, Slot> Cache;
    NTFS_CACHE_STAMPS Stamps = {};
    bool UseStamps = true;

    /* A read miss: note the moment, then read the device with the lock dropped. */
    std::string BeginMiss(unsigned long long Block, unsigned long long* Snapshot)
    {
        *Snapshot = NtfsCacheStampSnapshot(&Stamps);
        return Disk[Block];
    }

    /* NtfsCacheInstall: a dirty slot is kept; so is a block changed since the read. */
    void Install(unsigned long long Block, const std::string& Data, unsigned long long Snapshot)
    {
        auto It = Cache.find(Block);

        if (It != Cache.end() && It->second.Dirty)
            return;
        if (UseStamps && !NtfsCacheStampAllowsStore(&Stamps, Block, Snapshot))
            return;
        Cache[Block] = Slot{Data, false};
    }

    /* A cached write: absorbed by the slot, or staged from the device first. */
    void Write(unsigned long long Block, const std::string& Data)
    {
        auto It = Cache.find(Block);

        if (It == Cache.end())
        {
            unsigned long long Snapshot;

            (void)BeginMiss(Block, &Snapshot);
            Install(Block, Data, Snapshot);
            It = Cache.find(Block);
        }
        It->second.Data = Data;
        It->second.Dirty = true;
        NtfsCacheStampNote(&Stamps, Block);
    }

    /* A write that bypasses the cache: device first, then the held copy. */
    void WriteDirect(unsigned long long Block, const std::string& Data)
    {
        auto It = Cache.find(Block);

        Disk[Block] = Data;
        NtfsCacheStampNote(&Stamps, Block);
        if (It != Cache.end())
            It->second.Data = Data;
    }

    void WriteBack(unsigned long long Block)
    {
        Disk[Block] = Cache[Block].Data;
        Cache[Block].Dirty = false;
    }

    void Evict(unsigned long long Block)
    {
        Cache.erase(Block);
    }

    std::string Read(unsigned long long Block)
    {
        auto It = Cache.find(Block);
        unsigned long long Snapshot;
        std::string Data;

        if (It != Cache.end())
            return It->second.Data;
        Data = BeginMiss(Block, &Snapshot);
        Install(Block, Data, Snapshot);
        return Data;
    }
};

static int Failures;

static void
Expect(bool Ok, const char* What)
{
    if (!Ok)
    {
        std::printf("FAIL: %s\n", What);
        Failures++;
    }
}

/* Read begins, the block changes and is written back, then the old copy arrives. */
static std::string
LateInstallAfterWriteBack(bool UseStamps)
{
    Model M;
    unsigned long long Snapshot;
    std::string Old;
    const unsigned long long Block = 114621;

    M.UseStamps = UseStamps;
    M.Disk[Block] = "before rename";
    Old = M.BeginMiss(Block, &Snapshot);
    M.Write(Block, "after rename");
    M.WriteBack(Block);
    M.Install(Block, Old, Snapshot);
    return M.Read(Block);
}

/* The same with the change written straight to the device while nothing is cached. */
static std::string
LateInstallAfterDirectWrite(bool UseStamps)
{
    Model M;
    unsigned long long Snapshot;
    std::string Old;
    const unsigned long long Block = 7;

    M.UseStamps = UseStamps;
    M.Disk[Block] = "before";
    Old = M.BeginMiss(Block, &Snapshot);
    M.WriteDirect(Block, "after");
    M.Install(Block, Old, Snapshot);
    return M.Read(Block);
}

int
main()
{
    Model M;
    unsigned long long Snapshot;
    std::string Old;

    /* The fault as it is without the rule: the model must show it, or the scenario proves nothing. */
    Expect(LateInstallAfterWriteBack(false) == "before rename", "model without the rule shows the lost update");
    Expect(LateInstallAfterDirectWrite(false) == "before", "model without the rule shows the stale block");

    Expect(LateInstallAfterWriteBack(true) == "after rename", "late store after change and write-back is refused");
    Expect(LateInstallAfterDirectWrite(true) == "after", "late store after a direct write is refused");

    /* An undisturbed miss still fills the cache. */
    M.Disk[9] = "plain";
    Expect(M.Read(9) == "plain" && M.Cache.count(9) == 1, "an undisturbed read miss is stored");

    /* A change in another set does not refuse the store. */
    M.Disk[10] = "ten";
    Old = M.BeginMiss(10, &Snapshot);
    M.Write(11, "eleven");
    M.Install(10, Old, Snapshot);
    Expect(M.Cache.count(10) == 1, "a change to another block does not refuse the store");

    /* A block of the same set (2048 apart) does: refused, and the next read still returns the device's bytes. */
    M.Disk[20] = "twenty";
    Old = M.BeginMiss(20, &Snapshot);
    M.Write(20 + NTFS_CACHE_STAMP_SETS, "neighbour");
    M.Install(20, Old, Snapshot);
    Expect(M.Cache.count(20) == 0 && M.Read(20) == "twenty", "a same-set change only costs a re-read");

    /* After eviction a later miss reads the new bytes and is stored. */
    M.Write(30, "new");
    M.WriteBack(30);
    M.Evict(30);
    Expect(M.Read(30) == "new" && M.Cache.count(30) == 1, "a miss after write-back and eviction is stored");

    if (Failures)
        return 1;
    std::printf("cache late install test passed\n");
    return 0;
}
