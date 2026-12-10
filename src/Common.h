// Script Latency Fix NG: what every source file shares. The files:
//   Plugin.cpp    SKSE entry points, the log, the ini, Install and the once-a-minute counts line
//   Versions.cpp  per game version: addresses, object offsets, patched bytes, natives kept queued
//   Patch.cpp     writing into game code: code writes, pointer-slot swaps, call-site hooks, the entry detour
//   Levers.cpp    Rollover, NoStackDumps and ErrorSkipFormat
//   FastMode.cpp  FastMode: marking natives callable from tasklets, and the rules that keep each call safe
//   Tests.cpp     FastMode's argument tests; natives.tsv is the natives table (build.ps1 makes Natives.inc of it)
//   Menu.cpp      the optional in-game page and box (SKSE Menu Framework): FastMode's switch and the script lag
// Terms:
//   tasklet   a script stack the VM resumes on a job-system worker thread rather than the main thread.
//   queued    the vanilla path: a native not callable from tasklets waits for the main thread's message slice,
//             normally a frame later. Every refusal in this plugin falls back to it.
//   mark      the IFunction's "callable from tasklets" flag (byte +0x41), set through the VM's slot 25.
//   section   the VM update job's tasklet pass, once a frame: the only place FastMode honours a mark.
//   epoch     a counter raised at each section's start; work "pending through E" is applied once E has passed.
//   ledger    the order ledger: stacks whose posted work the main thread has not applied yet (FastMode.cpp).
//   own lock  the plugin's own SRW lock, which some natives run under (Guard kPX, kPS).
// Addresses in comments are 1.6.1170 addresses.
#pragma once
#define NOMINMAX
#include <windows.h>
#include <cstdint>
#include <cstring>

namespace ws {

void Line(const char* fmt, ...);     // one log line
// A log line that also tells the player something is off (a conflict turned a part off); the menu lists them.
void Note(const char* fmt, ...);
constexpr int kNotes = 12;
inline char g_notes[kNotes][160];
inline volatile LONG g_noteCount = 0;
UINT Ini(const char* key, int def);  // a switch from ScriptLatencyFixNG.ini beside the DLL; def when it is missing

// --- the game version (Versions.cpp) ----------------------------------------------------------------------------
// Everything the plugin reads, calls or patches, as an index into each version's address table. Where the name is
// not enough: aRollFloor the message slice's minimum time (float), aOverstress the overload check NoStackDumps
// clears, aTaskInline a byte that is 0 while task posts run inline, aCheckCall the callable test's call
// [rax+0x98], aMarkCall the mark's call [rax+0xA0], aJobSlot the job table's slot holding aVmJob, aPush the task
// queue's vtable slot 1 holding aPushFn, aAvDerived the actor values' update callbacks.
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
    const uint32_t* at;        // in At order, relative to the image base
    const uint8_t* dumps;      // the game's 33 bytes at aOverstress
    Offsets off;
    const char* queued[8][2];  // natives that stay queued on this version (script, name)
};
constexpr uint32_t Runtime(uint32_t major, uint32_t minor, uint32_t build) { return major << 24 | minor << 16 | build << 4; }
const Version* FindVersion(uint32_t runtime);  // nullptr: not supported
inline const Version* g_ver = nullptr;
inline uintptr_t g_exe = 0, g_imageEnd = 0;  // the game image's base and end
inline uintptr_t g_vm = 0, g_player = 0;     // the script VM and PlayerCharacter, set at Install
inline HMODULE g_skseModule = nullptr;       // SKSE's DLL (its natives are audited code)
inline uintptr_t Addr(At a) { return g_exe + g_ver->at[a]; }

// --- reading memory and calling the game -------------------------------------------------------------------------
template <class T> T Read(uintptr_t p) { return *reinterpret_cast<volatile T*>(p); }
// Calls the game function at fn; the argument types given are its signature.
template <class R, class... A> R Call(uintptr_t fn, A... a) { return reinterpret_cast<R (*)(A...)>(fn)(a...); }
inline uintptr_t Virtual(uintptr_t object, uint32_t slot) { return Read<uintptr_t>(Read<uintptr_t>(object) + slot); }

// The game's BSSpinLock, recursive per thread: owner thread id at +0, hold count at +4. The game inlines the unlock.
inline void Lock(uintptr_t at) { Call<void>(Addr(aSpinLock), at, static_cast<const char*>(nullptr)); }
inline void Unlock(uintptr_t at) {
    auto* lock = reinterpret_cast<volatile LONG*>(at);
    if (lock[0] != static_cast<LONG>(GetCurrentThreadId())) return;
    if (lock[1] != 1) return void(InterlockedDecrement(&lock[1]));  // a nested hold: one level less
    lock[0] = 0;
    MemoryBarrier();
    InterlockedCompareExchange(&lock[1], 0, 1);
}

// --- patching (Patch.cpp) ----------------------------------------------------------------------------------------
// Each returns false, leaving the game untouched, when the bytes there are not the game's (or no stub page exists).
bool Write(uintptr_t at, const void* bytes, size_t n);  // over code; 8 bytes at an 8-aligned address in one store
bool Swap(uintptr_t slot, At game, void* fn);           // a pointer slot still holding the game's function gets fn
bool CallSite(At site, const char* game, size_t n, const char* pre, size_t preN, void* fn, bool watch);
bool Detour(At entry, const char* game, size_t n, void* fn, uintptr_t* orig);
void CheckWatchedSites();  // at each game load: a watched call site another plugin changed stops the marks

// --- Rollover, NoStackDumps, ErrorSkipFormat (Levers.cpp) --------------------------------------------------------
void InstallRollover();
void NoStackDumps();
void InstallErrorSkipFormat();

// --- FastMode (FastMode.cpp, Tests.cpp) --------------------------------------------------------------------------
// The columns of the natives table (natives.tsv). Kind: kRead and kWrite run at once, a write marking its stack in the ledger; kNeutral runs at once with no ledger
// check; kPureKind is a native the game itself marks and that changes nothing; kOther stays queued.
enum Kind : uint8_t { kOther, kRead, kNeutral, kWrite, kPureKind };
// Guard: locks taken around the call on every path (NativeCall): the own lock exclusive (kPX) or shared (kPS), the
// high-actor list's read lock, the animation-event registry's lock, ProcessLists' two, self's extra-data read lock.
enum Guard : uint8_t { kPX = 1, kPS = 2, kHigh = 4, kReg = 8, kProc = 16, kExtra = 32 };
// Test: an argument test at the callable test (TestOk); a refusal queues the call and is counted by test.
enum Test : uint8_t { tNone, tQueue, tQueueSelf, tSelf, tArg0, tArg0OrNone, tNotPlayer, tCombat, t3D, tTrue0, tNpc0,
                      tFaction0, tAvSet, tAlpha, tOutfit, tShader, tSky, tCellOwner, tAvCur, tAvMax, tAvPct, tDistance,
                      tFalse0, tAvBase, tAvHealth, tRefCell, tQuestClean, tHasSpell, tTrapSoul, tRemoveAll,
                      tFactionSelf, tThird, tFavor, tBribe, tRunning, tLockBroken, tTeachWord, tUnlockWord, tMessage,
                      tKill, tAshPile, tLock, tLockLevel, tTrapHit, tDependent, tSelf3D, tArg03D, tEditorLoc,
                      tModReaction, tSetReaction, tKeywordData, tQuestSinks, tSoundCat, tNotProj0, tWaitPos, kTests };
// Pend: pending work that queues the call (PendOk): a task-queue entry whose packet names self, arg 0 or the player
// (pSelf, pArg0, pPlayer); any task of a type (pKill, pSpell, pPerk, pCombat, pKnock, pWeather, pModel, and pEffect:
// an effect-shader or visual-effect Play); a Quest.Stop/Reset whose story-manager clean-up has not run (pQuest); a
// NoWait enable/disable functor (pFunctor); the player's teleport request (pTeleport).
enum Pend : uint16_t { pSelf = 1, pArg0 = 2, pKill = 4, pSpell = 8, pPerk = 16, pCombat = 32, pKnock = 64,
                       pWeather = 128, pModel = 256, pQuest = 512, pFunctor = 1024, pTeleport = 2048, pPlayer = 4096,
                       pEffect = 8192 };
// Post: what a native leaves pending when it runs (NativeCall). oVanilla: a kOther row the game itself marks.
enum Post : uint8_t { oQuest = 1, oFunctor = 2, oVanilla = 128 };

void FastModeAtLoad();          // SKSEPlugin_Load: the job swap and the native-call and push hooks
void FastModeAtPostPostLoad();  // the callable test's hook
void FastModeInstall();         // the marks (Install)
void Stop(const char* why);     // turns the marks off for the session
bool TestOk(uint8_t test, uintptr_t rbp);  // the argument test passes (Tests.cpp)
uintptr_t VarObject(uintptr_t var);
uintptr_t ObjectForm(uintptr_t object);
bool FastModeStopped();          // Stop has run: the marks are off for the session
inline bool g_fastOn = false;    // FastMode installed its marks
inline volatile bool g_paused = false;  // the menu's switch: every marked call queues as in vanilla (Decide)

// --- the menu (Menu.cpp): SKSE Menu Framework's page and on-screen box, when that framework is loaded -------------
void MenuInstall();                       // kDataLoaded, on the main thread
inline volatile bool g_measure = false;   // the menu is in: Check and NativeCall feed the measures below
void Measured(uintptr_t stack, bool atOnce);  // Check's answer for a native: run at once, or queued (stamped)
void Waited(uintptr_t stack);             // NativeCall: a stamped stack's queued call runs now

// --- the counts line (Plugin.cpp's CountsLoop) -------------------------------------------------------------------
inline double g_msPerTick = 0;                            // QueryPerformanceCounter's tick length
inline volatile LONG64 g_rollCalls = 0, g_rollTicks = 0;  // Rollover's extra slices and their time
inline volatile LONG64 g_unformatted = 0;                 // script errors left unformatted
inline volatile LONG64 g_overlap = 0, g_frozen = 0;       // overlaps seen; marked calls queued while a save froze the VM
inline volatile LONG64 g_ordered = 0, g_pended = 0;       // marked calls the ledger or pending work queued
inline volatile LONG64 g_refused[kTests] = {};            // calls a test refused, by test

}  // namespace ws
