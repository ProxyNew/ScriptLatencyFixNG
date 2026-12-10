// What every part of Script Latency Fix NG shares: the log, the ini, the game version with its addresses and offsets,
// memory reads and game calls, the game's spin lock, patching, the natives table's columns and the counts line.
// Addresses in comments are 1.6.1170's.
#pragma once
#define NOMINMAX
#include <windows.h>
#include <cstdint>
#include <cstring>

namespace ws {

void Line(const char* fmt, ...);     // one log line
UINT Ini(const char* key, int def);  // a switch from ScriptLatencyFixNG.ini beside the DLL, def when it is missing

// --- the game version (Versions.cpp) ---------------------------------------------------------------------------
// What the plugin reads, calls or patches. Not plain from the name: aRollFloor the message slice's floor (float),
// aOverstress the overload check NoStackDumps clears, aTaskInline 0 while task posts run inline, aCheckCall the
// callable test's call [rax+0x98], aMarkCall Mark's call [rax+0xA0], aJobSlot the job table's slot of aVmJob, aPush
// the task queue's vtable slot 1 with aPushFn in it, aAvDerived the actor values' update callbacks.
enum At : uint8_t {
    aSpinLock, aRollFloor, aMsgSlice, aOverstress, aLogEnabled, aErrFormat, aReadLock, aReadUnlock, aScriptCallable,
    aAnimRegistry, aProcLists, aHighLock, aNativeCall, aLookupForm, aAvByName, aAvInfo, aAvIndexCur, aAvIndexMax,
    aUseTaskQueue, aEventHolder, aPerkEntry, aAvDerived, aRefraction, aSky, aSoulsTrapped, aInventoryEvents, aCamera,
    aDataHandler, aWordLearned, aShoutHasWord, aWordUnlockA, aWordUnlockB, aEmptyDoTrap, aObjectiveEvents,
    aQuestEvents, aTaskInline, aCheckCall, aMarkCall, aVmVtable, aJobSlot, aVmUpdate, aVmJob, aPush, aPushFn, kAts
};
// Object offsets that move between versions: PlayerCharacter's teleport-request byte, Actor's AIProcess, life state,
// combat target and equipped weight, ExtraDataList's lock, TESObjectCELL's loadedData.
struct Offsets { uint16_t teleport, process, lifeState, combat, weight, extraLock, cellLoaded; };
struct Version {
    uint32_t runtime;          // SKSE's runtimeVersion
    const char* name;
    const uint32_t* at;        // in At order, relative to the image
    const uint8_t* dumps;      // the game's 33 bytes at aOverstress
    Offsets off;
    const char* queued[8][2];  // natives that stay queued on this version (script, name)
};
constexpr uint32_t Runtime(uint32_t major, uint32_t minor, uint32_t build) { return major << 24 | minor << 16 | build << 4; }
const Version* FindVersion(uint32_t runtime);  // nullptr: not supported
inline const Version* g_ver = nullptr;
inline uintptr_t g_exe = 0, g_imageEnd = 0;  // the game image
inline uintptr_t g_vm = 0, g_player = 0;     // the script VM and PlayerCharacter, set at install
inline HMODULE g_skseModule = nullptr;       // SKSE's DLL (its natives are audited code)
inline uintptr_t Addr(At a) { return g_exe + g_ver->at[a]; }

template <class T> T Read(uintptr_t p) { return *reinterpret_cast<volatile T*>(p); }
// The game function at fn, called with these arguments: their types are its signature.
template <class R, class... A> R Call(uintptr_t fn, A... a) { return reinterpret_cast<R (*)(A...)>(fn)(a...); }
inline uintptr_t Virtual(uintptr_t object, uint32_t slot) { return Read<uintptr_t>(Read<uintptr_t>(object) + slot); }

// A BSSpinLock, recursive per thread: owner thread id at +0, count at +4. The game inlines the unlock.
inline void Lock(uintptr_t at) { Call<void>(Addr(aSpinLock), at, static_cast<const char*>(nullptr)); }
inline void Unlock(uintptr_t at) {
    auto* l = reinterpret_cast<volatile LONG*>(at);
    if (l[0] != static_cast<LONG>(GetCurrentThreadId())) return;
    if (l[1] != 1) return void(InterlockedDecrement(&l[1]));
    l[0] = 0;
    MemoryBarrier();
    InterlockedCompareExchange(&l[1], 0, 1);
}

// --- patching (Patch.cpp): false means the bytes were not the game's (or no stub page) and are left ---------------
bool Write(uintptr_t at, const void* bytes, size_t n);  // over code; 8 bytes at an 8-aligned address in one store
bool Swap(uintptr_t slot, At game, void* fn);           // a pointer slot holding the game's function gets fn
bool CallSite(At site, const char* game, size_t n, const char* pre, size_t preN, void* fn, bool watch);
bool Detour(At entry, const char* game, size_t n, void* fn, uintptr_t* orig);
void CheckOurs();  // at each load: a watched call site another plugin changed stops the marks

// --- Rollover, NoStackDumps, ErrorSkipFormat (Levers.cpp) -------------------------------------------------------
void InstallRollover();
void NoStackDumps();
void InstallErrorSkipFormat();

// --- FastMode (FastMode.cpp, Tests.cpp) -------------------------------------------------------------------------
// The columns of the natives table (natives.tsv, generated into Natives.inc at build).
enum Kind : uint8_t { kOther, kRead, kNeutral, kWrite, kPureKind };
// Locks around the call, on every path (NativeCall): the plugin's lock exclusive or shared, the high-actor list's
// read lock, the animation-event registry's lock, ProcessLists' two locks, self's extra-data list read lock.
enum Guard : uint8_t { kPX = 1, kPS = 2, kHigh = 4, kReg = 8, kProc = 16, kExtra = 32 };
// An argument test at the callable test (TestOk); a refusal queues the call (counted by test).
enum Test : uint8_t { tNone, tQueue, tQueueSelf, tSelf, tArg0, tArg0OrNone, tNotPlayer, tCombat, t3D, tTrue0, tNpc0,
                      tFaction0, tAvSet, tAlpha, tOutfit, tShader, tSky, tCellOwner, tAvCur, tAvMax, tAvPct, tDistance,
                      tFalse0, tAvBase, tAvHealth, tRefCell, tQuestClean, tHasSpell, tTrapSoul, tRemoveAll,
                      tFactionSelf, tThird, tFavor, tBribe, tRunning, tLockBroken, tTeachWord, tUnlockWord, tMessage,
                      tKill, tAshPile, tLock, tLockLevel, tTrapHit, tDependent, tSelf3D, tArg03D, tEditorLoc,
                      tModReaction, tSetReaction, tKeywordData, tQuestSinks, tSoundCat, tNotProj0, tWaitPos, kTests };
// Work posted to the main thread and not yet applied, which queues the call (PendOk): a task-queue entry whose
// packet names self, arg 0 or the player (pSelf, pArg0, pPlayer), any task of a type (pKill, pSpell, pPerk, pCombat,
// pKnock, pWeather, pModel, and pEffect: an effect-shader or visual-effect Play), a Quest.Stop/Reset whose
// story-teller clean-up has not run (pQuest), a NoWait enable/disable functor (pFunctor), the player's teleport
// request (pTeleport).
enum Pend : uint16_t { pSelf = 1, pArg0 = 2, pKill = 4, pSpell = 8, pPerk = 16, pCombat = 32, pKnock = 64,
                       pWeather = 128, pModel = 256, pQuest = 512, pFunctor = 1024, pTeleport = 2048, pPlayer = 4096,
                       pEffect = 8192 };
// What a native leaves pending (NativeCall); oVanilla: a kOther row the game marks callable.
enum Post : uint8_t { oQuest = 1, oFunctor = 2, oVanilla = 128 };

void FastModeAtLoad();          // the job swap and the call and push hooks (SKSEPlugin_Load)
void FastModeAtPostPostLoad();  // the callable test's hook
void FastModeInstall();         // the marks
void Stop(const char* why);     // the marks off for the session
bool TestOk(uint8_t test, uintptr_t rbp);  // the argument test passes (Tests.cpp)
uintptr_t VarObject(uintptr_t var);
uintptr_t ObjectForm(uintptr_t object);

// --- the counts line --------------------------------------------------------------------------------------------
inline double g_msPerTick = 0;                            // QueryPerformanceCounter's
inline volatile LONG64 g_rollCalls = 0, g_rollTicks = 0;  // the rollover's extra slices and their time
inline volatile LONG64 g_unformatted = 0;                 // script errors left unformatted
inline volatile LONG64 g_overlap = 0, g_frozen = 0;       // overlaps seen; marked calls queued while a save froze the VM
inline volatile LONG64 g_ordered = 0, g_pended = 0;       // marked calls the order ledger or pending work queued
inline volatile LONG64 g_refused[kTests] = {};            // calls a test refused, by test

}  // namespace ws
