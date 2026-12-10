// What every part of Whirlwind Scripts shares: the log, the ini, the game version and its addresses, memory reads,
// the game's spin lock, and the counters the once-a-minute counts line prints. Addresses in comments are 1.6.1170's;
// versions/sites.tsv maps each to the other versions.
#pragma once
#define NOMINMAX
#include <windows.h>
#include <cstdint>
#include <cstring>

namespace ws {

inline uintptr_t g_exe = 0, g_vm = 0;  // the game image, the script VM
inline char g_dir[MAX_PATH];         // the DLL's folder, with the trailing backslash
inline uintptr_t g_player = 0;       // PlayerCharacter, looked up once at install
inline HMODULE g_skseModule = nullptr;  // SKSE's DLL (its natives are audited code)

void Line(const char* fmt, ...);     // one log line
UINT Ini(const char* key, int def);  // a switch from WhirlwindScripts.ini, def when it is missing

template <class T> T Read(uintptr_t p) { return *reinterpret_cast<volatile T*>(p); }

// --- the game version (Versions.cpp) ---------------------------------------------------------------------------
enum At : uint8_t {
    aSpinLock,         // BSSpinLock Lock
    aRollFloor,        // the message slice floor (float)
    aMsgSlice,         // VM message slice
    aOverstress,       // StatsEvent overstress check (NoStackDumps)
    aLogEnabled,       // bEnableLogging
    aErrFormat,        // error formatter
    aReadLock,         // BSReadWriteLock read lock
    aReadUnlock,       // BSReadWriteLock read unlock
    aScriptCallable,   // ScriptFunction::CanBeCalledFromTasklets
    aAnimRegistry,     // animation-event registry
    aProcLists,        // ProcessLists
    aHighLock,         // high-process lock
    aNativeCall,       // AttemptFunctionCall's native call
    aLookupForm,       // LookupByID
    aAvByName,         // actor value by name
    aAvInfo,           // actor value infos
    aAvIndexCur,       // actor value cache index (current)
    aAvIndexMax,       // actor value cache index (max)
    aUseTaskQueue,     // ShouldUseTaskQueue
    aEventHolder,      // ScriptEventSourceHolder
    aPerkEntry,        // BGSEntryPoint has-entry
    aAvDerived,        // derived actor value table
    aRefraction,       // extra-list lookup (refraction)
    aSky,              // Sky singleton
    aSoulsTrapped,     // SoulsTrapped event source
    aInventoryEvents,  // inventory event source
    aCamera,           // PlayerCamera
    aDataHandler,      // TESDataHandler
    aWordLearned,      // WordLearned event source
    aShoutHasWord,     // TESShout has word
    aWordUnlockA,      // word unlock event source A
    aWordUnlockB,      // word unlock event source B
    aEmptyDoTrap,      // TESObjectREFR's empty DoTrap
    aObjectiveEvents,  // ObjectiveState event source
    aQuestEvents,      // QuestStatus event source
    aTaskInline,       // task posts queue (0: inline)
    aCheckCall,        // the callable test call [rax+0x98] (mov rax,[rcx] before it)
    aMarkCall,         // Mark's call [rax+0xA0]
    aVmVtable,         // VM vtable
    aJobSlot,          // the VM update job slot
    aVmUpdate,         // VM::Update
    aVmJob,            // Job_VM_update
    aPush,             // the task queue's vtable slot 1 (its push)
    aPushFn,           // the game's function in that slot
    kAts
};
// Object offsets the tests read that move between versions (versions/offsets.tsv, PORT-<v>.md).
struct Offsets {
    uint16_t teleport;    // PlayerCharacter teleport-request byte (pTeleport)
    uint16_t process;     // Actor's AIProcess (tKill, AvClean)
    uint16_t lifeState;   // Actor's life state word (tKill)
    uint16_t combat;      // Actor's combat target (tCombat)
    uint16_t weight;      // Actor's equipped weight (tRunning)
    uint16_t extraLock;   // ExtraDataList's lock (kExtra)
    uint16_t cellLoaded;  // TESObjectCELL's loadedData
};
struct Version {
    uint32_t runtime;          // SKSE's runtimeVersion
    const char* name;
    const uint32_t* at;        // addresses, in At order
    const uint8_t* dumps;      // the 33 bytes NoStackDumps clears
    Offsets off;
    const char* queued[8][2];  // natives that stay queued on this version (script, name)
};
constexpr uint32_t Runtime(uint32_t major, uint32_t minor, uint32_t build) { return major << 24 | minor << 16 | build << 4; }
const Version* FindVersion(uint32_t runtime);  // nullptr: not supported
inline const Version* g_ver = nullptr;
inline uintptr_t Addr(At a) { return g_exe + g_ver->at[a]; }
inline uint32_t Rva(At a) { return g_ver->at[a]; }

// A BSSpinLock, recursive per thread: Lock 001AF7D0; the unlock is inline in its users (01446280): owner thread id at
// +0, count at +4.
inline void Lock(uintptr_t at) { reinterpret_cast<void (*)(uintptr_t, const char*)>(Addr(aSpinLock))(at, nullptr); }
inline void Unlock(uintptr_t at) {
    auto* l = reinterpret_cast<volatile LONG*>(at);
    if (l[0] != static_cast<LONG>(GetCurrentThreadId())) return;
    if (l[1] != 1) return void(InterlockedDecrement(&l[1]));
    l[0] = 0;
    MemoryBarrier();
    InterlockedCompareExchange(&l[1], 0, 1);
}

// --- patching (Patch.cpp) --------------------------------------------------------------------------------------
uint8_t* Stub();                                            // 48 bytes near the image (rel32 reach), or nullptr
void AbsJump(uint8_t* at, uintptr_t to);                    // jmp [rip+0] to, 14 bytes
void Store8(uint32_t rva, const uint8_t* bytes);            // one 8-byte store at an 8-aligned rva
bool Swap(uintptr_t* slots, int s, void* fn, uintptr_t& prev);  // a pointer slot swapped by compare-exchange
bool CallSite(uint32_t rva, const char* game, size_t n, const char* pre, size_t preN, void* fn);
void* Detour(uint32_t rva, const char* check, size_t len, void* fn, void** orig, char (&why)[48]);
void CheckOurs();  // at each load: a call site patch another plugin changed stops the marks

// --- Rollover, NoStackDumps, ErrorSkipFormat (Levers.cpp) -------------------------------------------------------
void InstallRollover(uintptr_t* vt);
void NoStackDumps();
void InstallErrorSkipFormat();

// --- FastMode (FastMode.cpp, Tests.cpp) -------------------------------------------------------------------------
// The natives table (natives.tsv, generated into Natives.inc at build).
enum Kind : uint8_t { kOther, kRead, kNeutral, kWrite, kPureKind };
// Locks around the call (NativeCall), on every path: the plugin's lock exclusive or shared (kPX, kPS; taken only
// here, by a thread that holds no engine lock, so no engine-lock holder ever waits for it: no wait cycle through it),
// then the engine's own: the high-actor list's BSReadWriteLock 0319C2B0 for read (kHigh), the animation-event
// registry's mutex [031AFBA8]+0x10 (kReg), ProcessLists' spinlocks +0x100 and +0x120 (kProc), and self's extra-data
// list lock for read (kExtra; only for the inline call Check passed, whose self it knows: a queued call runs in the
// message slice as vanilla does).
enum Guard : uint8_t { kPX = 1, kPS = 2, kHigh = 4, kReg = 8, kProc = 16, kExtra = 32 };
// An argument test at the callable test (TestOk); a refusal queues the call (counted by test).
enum Test : uint8_t { tNone, tQueue, tQueueSelf, tSelf, tArg0, tArg0OrNone, tNotPlayer, tCombat, t3D, tTrue0, tNpc0,
                      tFaction0, tAvSet, tAlpha, tOutfit, tShader, tSky, tCellOwner, tAvCur, tAvMax, tAvPct, tDistance,
                      tFalse0, tAvBase, tAvHealth, tRefCell, tQuestClean, tHasSpell, tTrapSoul, tRemoveAll,
                      tFactionSelf, tThird, tFavor, tBribe, tRunning, tLockBroken, tTeachWord, tUnlockWord, tMessage,
                      tKill, tAshPile, tLock, tLockLevel, tTrapHit, tDependent, tSelf3D, tArg03D, tEditorLoc,
                      tModReaction, tSetReaction, tKeywordData, tQuestSinks, tSoundCat, tNotProj0, tWaitPos, kTests };
// Work posted to the main thread and not yet applied (refused at the callable test while it is pending): a task-queue
// entry whose packet names self or arg 0 (pSelf, pArg0), any task of a type (pKill 10, pSpell 0x5D/0x5E, pPerk
// 0x58/0x5F, pCombat 0x2A, pKnock 0x0C, pWeather 0x40, pModel 0x55), a Quest.Stop/Reset whose story-teller clean-up
// has not run (pQuest), a NoWait enable/disable functor (pFunctor), the player's teleport request (pTeleport), a
// task-queue entry naming the player (pPlayer), an effect-shader or visual-effect Play task 0x4E (pEffect).
enum Pend : uint16_t { pSelf = 1, pArg0 = 2, pKill = 4, pSpell = 8, pPerk = 16, pCombat = 32, pKnock = 64,
                       pWeather = 128, pModel = 256, pQuest = 512, pFunctor = 1024, pTeleport = 2048, pPlayer = 4096,
                       pEffect = 8192 };
// What a native leaves pending (NativeCall); oVanilla: a kOther row the game marks callable.
enum Post : uint8_t { oQuest = 1, oFunctor = 2, oVanilla = 128 };

void FastModeAtLoad();        // the job swap and the call and push hooks (SKSEPlugin_Load)
void FastModeAtPostPostLoad();  // the callable test (kPostPostLoad)
bool FastModeInstall(uintptr_t* vt);  // the marks (Install); false: FastMode off
bool TestOk(uint8_t test, uintptr_t rbp);  // the argument test passes (Tests.cpp)
void Stop(const char* why);  // the marks off for the session
uintptr_t ObjectForm(uintptr_t object);
uintptr_t VarObject(uintptr_t var);
inline uintptr_t g_imageEnd = 0;  // the game image's end (Foreign)

// --- the counts line --------------------------------------------------------------------------------------------
inline double g_msPerTick = 0;                            // QueryPerformanceCounter's
inline volatile LONG64 g_rollCalls = 0, g_rollTicks = 0;  // the rollover's extra slices and their time
inline volatile LONG64 g_unformatted = 0;                 // script errors left unformatted
inline volatile LONG64 g_overlap = 0, g_frozen = 0;       // overlaps seen; marked calls queued while a save froze the VM
inline volatile LONG64 g_ordered = 0;                     // marked calls the order ledger queued
inline volatile LONG64 g_pended = 0;                      // calls queued for work pending on the main thread
inline volatile LONG64 g_refused[kTests] = {};            // calls a test refused, by test

}  // namespace ws
