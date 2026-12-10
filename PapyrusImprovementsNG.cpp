// Papyrus Improvements NG 0.8.0: an SKSE plugin for Skyrim SE 1.6.1170 without CommonLib. When the data has loaded and
// the script VM exists it marks the natives of kRows callable from tasklets through the VM's slot 25, and with
// Rollover=1 swaps the VM vtable's slot 4 (VM::Update) so the message slice gets the time VM::Update's other shares
// leave unused. Switches: PapyrusImprovementsNG.ini beside the DLL, optional (FastMode, Rollover, NoStackDumps,
// ErrorSkipFormat, ErrorRepeatCap, OffThreadLog, LogQueueKB, DumpStackCap; FastMode needs the overlap check, the
// native-call and push hooks and the VM update job swap). PIN's marks are honoured only in the VM update job's tasklet pass and only while the calling stack
// has no write pending (the order ledger). Log:
// PapyrusImprovementsNG.log in Documents\My Games\<game>\SKSE. Beside Papyrus Tweaks' native speed-up (its jmp at
// 0144E98D) FastMode is off.
#define NOMINMAX
#include <windows.h>
#include <shlobj.h>
#include <intrin.h>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <iterator>
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")

namespace {
HANDLE g_log = INVALID_HANDLE_VALUE;
uintptr_t g_exe = 0, g_vm = 0;
bool g_dataLoaded = false, g_installed = false;
char g_dir[MAX_PATH];                              // the DLL's folder, with the trailing backslash
double g_msPerTick = 0;                            // QueryPerformanceCounter's
volatile LONG64 g_rollCalls = 0, g_rollTicks = 0;  // the rollover's extra slices and their time
int g_marks = 0;                                   // the tasklet natives marked
int g_unmarks = 0;                                 // the natives unmarked (kOther rows without a post)
volatile LONG64 g_unformatted = 0, g_dropped = 0;  // script errors left unformatted (nothing reads them), dropped (cap)
volatile LONG64 g_queued = 0, g_written = 0, g_logDropped = 0, g_maxUsed = 0;  // OffThreadLog's entries, ring bytes
volatile LONG64 g_dumps = 0, g_dumpStacks = 0, g_dumpSkipped = 0;              // DumpStackCap's
volatile double g_dumpMsMax = 0;                                                 // written by the dumping thread only
volatile LONG64 g_overlap = 0, g_frozen = 0;  // the overlap check: overlaps seen (the first stops PIN's marks), and
// PIN-marked calls queued while a save froze the VM
// An argument test at the callable test (TestOk): the guarded reads' (tAvCur..tDistance) and batch 2d's; a refusal
// queues the call (counted by test).
enum Test : uint8_t { tNone, tQueue, tQueueSelf, tSelf, tArg0, tArg0OrNone, tNotPlayer, tCombat, t3D, tTrue0, tNpc0,
                      tFaction0, tAvSet, tAlpha, tOutfit, tShader, tSky, tCellOwner, tAvCur, tAvMax, tAvPct, tDistance,
                      tFalse0, tAvBase, tAvHealth, tRefCell, tQuestClean, tHasSpell, tTrapSoul, tRemoveAll, tFactionSelf, tThird, tFavor, tBribe, tRunning,
                      tLockBroken, tTeachWord, tUnlockWord, tMessage, tKill, tAshPile, tLock, tLockLevel,
                      tTrapHit, tDependent, tSelf3D, tArg03D, tEditorLoc, tModReaction, tSetReaction, tKeywordData,
                      tQuestSinks, tSoundCat, tNotProj0, tWaitPos, kTests };
volatile LONG64 g_refused[kTests] = {};
volatile LONG64 g_ordered = 0;  // PIN-marked calls the order ledger queued (their stack had a write pending)
volatile LONG64 g_pended = 0;  // calls queued for work pending on the main thread (PendOk)

// One line, prefixed with the tick count in milliseconds, in one WriteFile (no lock).
void Line(const char* fmt, ...) {
    char b[1024];
    int n = snprintf(b, sizeof b, "%llu ", GetTickCount64());
    va_list a;
    va_start(a, fmt);
    const int m = vsnprintf(b + n, sizeof b - n - 1, fmt, a);
    va_end(a);
    if (m < 0) return;
    n = n + m > static_cast<int>(sizeof b) - 2 ? static_cast<int>(sizeof b) - 2 : n + m;
    b[n++] = '\n';
    DWORD w = 0;
    if (g_log != INVALID_HANDLE_VALUE) WriteFile(g_log, b, static_cast<DWORD>(n), &w, nullptr);
}

template <class T> T Read(uintptr_t p) { return *reinterpret_cast<volatile T*>(p); }

// A switch from PapyrusImprovementsNG.ini beside the DLL, d when it is missing.
UINT Ini(const char* k, int d) {
    char ini[MAX_PATH];
    snprintf(ini, sizeof ini, "%sPapyrusImprovementsNG.ini", g_dir);
    return GetPrivateProfileIntA("PapyrusImprovementsNG", k, d, ini);
}

// Once a minute: the rollover's extra slices, the extra rounds, the error levers', the log queue's and the stack
// dumps' counts.
DWORD WINAPI CountsLoop(void*) {
    for (;;) {
        Sleep(60000);
        Line("slices rollover=%lld us=%.0f; errors unformatted=%lld dropped=%lld; log "
             "queued=%lld written=%lld dropped=%lld max_kb=%u; dumps=%lld stacks=%lld skipped=%lld dump_ms_max=%.1f; "
             "overlap=%lld frozen=%lld ordered=%lld pended=%lld guarded=%lld",
             g_rollCalls, g_rollTicks * g_msPerTick * 1000,
             g_unformatted, g_dropped, g_queued, g_written, g_logDropped, static_cast<unsigned>(g_maxUsed / 1024),
             g_dumps, g_dumpStacks, g_dumpSkipped, g_dumpMsMax, g_overlap, g_frozen, g_ordered, g_pended,
             g_refused[tAvCur] + g_refused[tAvMax] + g_refused[tAvPct] + g_refused[tDistance]);
        char b[512];
        int at = 0;
        for (int t = 1; t < kTests; ++t) at += _snprintf_s(b + at, sizeof b - at, _TRUNCATE, " %lld", g_refused[t]);
        Line("2d refused (by test, TestOk order):%s", b);
    }
}

// --- installing -----------------------------------------------------------------------------------------------------
// A BSSpinLock (the VM's typeInfoLock vm+0xC0, its freeze lock vm+0x9384), recursive per thread: Lock 001AF7D0; the
// unlock is inline in its users (01446280): owner thread id at +0, count at +4.
void Lock(uintptr_t at) { reinterpret_cast<void (*)(uintptr_t, const char*)>(g_exe + 0x1AF7D0)(at, nullptr); }
void Unlock(uintptr_t at) {
    auto* l = reinterpret_cast<volatile LONG*>(at);
    if (l[0] != static_cast<LONG>(GetCurrentThreadId())) return;
    if (l[1] != 1) return void(InterlockedDecrement(&l[1]));
    l[0] = 0;
    MemoryBarrier();
    InterlockedCompareExchange(&l[1], 0, 1);
}

// Takes a spin flag: pause-spins, then yields the core, so a holder preempted on it gets to run and let go.
void Acquire(volatile LONG* flag) {
    for (int n = 0; InterlockedExchange(flag, 1); ++n)
        if (n < 64) YieldProcessor();
        else if (!SwitchToThread()) Sleep(0);
}

// Swaps pointer slot s (of a VM vtable, the job table) for fn; prev gets what it held. False: it changed while swapping.
bool Swap(uintptr_t* vt, int s, void* fn, uintptr_t& prev) {
    prev = vt[s];
    DWORD old;
    VirtualProtect(&vt[s], 8, PAGE_READWRITE, &old);
    const bool ok = InterlockedCompareExchangePointer(reinterpret_cast<void* volatile*>(&vt[s]), fn,
                                                      reinterpret_cast<void*>(prev)) == reinterpret_cast<void*>(prev);
    VirtualProtect(&vt[s], 8, old, &old);
    return ok;
}

// --- the message-slice rollover (Rollover) ---------------------------------------------------------
// VM::Update (slot 4, 01444210) splits its budget in ms into fixed shares (45% the message queue 0144F620, 40% resume,
// 5% each resets, arrays, cleanup); time a share leaves unused is lost. After it, when messages wait (vm+0x8278) and
// at least the caller's floor (0.1 ms, 01AD282C) of the budget is left, the slice runs once more with the rest, under
// the freeze lock vm+0x9384 and only while the VM runs (state vm+0x939C 0), as VM::Update runs it. Same FIFO, lock and
// handlers in the same frame: each order is one vanilla gives with a larger share, within vanilla's budget.
using Update = uint64_t (*)(uintptr_t, float);
using Slice = void (*)(uintptr_t, float, uint32_t*, uint32_t*);
Update g_update = nullptr;

uint64_t RolloverUpdate(uintptr_t vm, float ms) {
    LARGE_INTEGER t0, t1, t2;
    QueryPerformanceCounter(&t0);
    const uint64_t r = g_update(vm, ms);
    QueryPerformanceCounter(&t1);
    const float left = ms - static_cast<float>((t1.QuadPart - t0.QuadPart) * g_msPerTick);
    if (Read<int32_t>(vm + 0x8278) <= 0 || left < Read<float>(g_exe + 0x1AD282C)) return r;
    Lock(vm + 0x9384);
    if (Read<int32_t>(vm + 0x939C) == 0) {
        uint32_t waiting = 0, queued = 0;  // the slice's stats out-params, unused
        reinterpret_cast<Slice>(g_exe + 0x144F620)(vm, left, &waiting, &queued);
        QueryPerformanceCounter(&t2);
        InterlockedIncrement64(&g_rollCalls);
        InterlockedAdd64(&g_rollTicks, t2.QuadPart - t1.QuadPart);
    }
    Unlock(vm + 0x9384);
    return r;
}

// --- the VM update job ----------------------------------------------------------------------------------------------
// Job_VM_update 006D2CD0 runs once a frame from the job table slot 02011A90, which WinMain 0063E970 copies into its job
// list (00640120 > 005FADD0 > 005FC5C0) after SKSE loads plugins: ProcessRegisteredUpdates 009BFB00 (VM::Update),
// then the tasklet jobs of job list 0 (03177150): the VM's slot 18 (+0x90) queues them, JobList Finish 00CF6810 waits.
// (ExtraRounds, more rounds of the slice and tasklets after that, is gone: its slice ran a call queued after a write in
// the write's own frame, before Job_Post_process applied the write, a script-visible order vanilla never gives.)
using Job = void (*)(void*, void*, void*, void*);
Job g_job = nullptr;

// The section: list 3's VM update job, the only tasklet pass in which PIN honours its marks. Vanilla also resumes
// stacks as tasklets in list 4 (VM render-safe 006D2DA0, beside IO finish and the render) and list 6 (Job_Post_process
// 006D34B0); there a PIN-marked call queues as in vanilla. The serving thread runs list 3, 4 and 6 in that order, and
// JobList Finish waits for the section's tasklets, so the flag is never seen set by a list-4 or list-6 tasklet. Each
// frame's job also starts a new epoch for the order ledger: Job_Post_process applied the previous frame's tasks.
volatile LONG g_epoch = 1;
volatile bool g_inSection = false;
void Stop(const char* why);
// The patches PIN's marks rely on (the native-call site, the callable test, the task-queue push), as written. Another
// plugin that writes there after PIN (no known instance) would bypass the locks, the checks or the pending set while
// the marks stay: when a save loads or a new game starts (plugins hook at load), the bytes are compared, and a change
// turns PIN's marks off for the session.
struct Ours { uintptr_t at; size_t n; uint8_t b[16]; };
Ours g_ours[3];
volatile LONG g_oursN = 0;  // published after the entry is whole: RoundsJob may already run
void Own(uintptr_t at, size_t n) {
    const LONG i = g_oursN;
    if (i >= 3) return;
    g_ours[i].at = at, g_ours[i].n = n, memcpy(g_ours[i].b, reinterpret_cast<void*>(at), n);
    InterlockedExchange(&g_oursN, i + 1);
}
void CheckOurs() {
    for (LONG i = 0; i < g_oursN; ++i)
        if (memcmp(reinterpret_cast<void*>(g_ours[i].at), g_ours[i].b, g_ours[i].n)) {
            char why[96];
            _snprintf_s(why, sizeof why, _TRUNCATE, "%08llX was changed by another plugin",
                        static_cast<unsigned long long>(g_ours[i].at - g_exe));
            Stop(why);
            InterlockedExchange(&g_oursN, 0);
        }
}
void RoundsJob(void* a, void* b, void* c, void* d) {
    InterlockedIncrement(&g_epoch);
    g_inSection = true;
    g_job(a, b, c, d);
    g_inSection = false;
}

// --- the stack-dump disable (NoStackDumps) ------------------------------------------------------------
// BSTEventSink_BSScript::StatsEvent_::Handle: 009C90E1..009C9101 (33 bytes) is the overstress check that sets the dump flag r14b
// (xor 009C90C7, mov r14b,1 at 009C90F9). NOPs there leave r14b 0, so no stack dump starts; both entries (the jne at
// 009C90D7, the jmp at 009C90DF) land on 009C90E1 or 009C9102, and the other paths are not touched. The same bytes
// Papyrus Tweaks NOPs for iStackDumpTimeoutMS=0; written only when they are still the game's.
void NoStackDumps() {
    static const uint8_t kOrig[33] = {0x05, 0x88, 0x13, 0, 0, 0x3B, 0xC5, 0x73, 0x18, 0x8B, 0x86, 0xA4, 0x87, 0, 0, 0x05, 0x60,
                                      0xEA, 0, 0, 0x3B, 0xC5, 0x73, 0x09, 0x41, 0xB6, 0x01, 0x89, 0xAE, 0xA4, 0x87, 0, 0};
    auto* at = reinterpret_cast<uint8_t*>(g_exe + 0x9C90E1);
    size_t nops = 0;
    while (nops < sizeof kOrig && at[nops] == 0x90) ++nops;
    if (nops == sizeof kOrig) return void(Line("NoStackDumps: already off (Papyrus Tweaks iStackDumpTimeoutMS=0)"));
    if (memcmp(at, kOrig, sizeof kOrig) != 0) return void(Line("NoStackDumps: bytes at 009C90E1 are not the game's (patched by another mod?), left"));
    DWORD old;
    if (!VirtualProtect(at, sizeof kOrig, PAGE_EXECUTE_READWRITE, &old)) return void(Line("NoStackDumps: VirtualProtect failed"));
    memset(at, 0x90, sizeof kOrig);
    VirtualProtect(at, sizeof kOrig, old, &old);
    FlushInstructionCache(GetCurrentProcess(), at, sizeof kOrig);
    Line("NoStackDumps: 33 bytes at 009C90E1 set to NOP");
}

// --- script errors (ErrorSkipFormat, ErrorRepeatCap) -------------------------------------------------------------------
// Every VM error is built by the formatter 0142EB00 (stack, message, severity, out, size: "%s: %s\nstack:" and a line
// per frame into out) and then posted by 0142DD80 (logger, out, severity). Each of the formatter's 65 calls in its 40
// callers passes out straight to that post and to nothing else (read from the decompile). The post counts the
// error per thread (hash table logger+0x70 under the lock logger+0x60, read only by CompiledScriptLoader::GetClass
// 014382B0 through 0142E1E0 and 0142E2C0), writes the text to the Papyrus log when bEnableLogging (byte 02019438) is set
// (logger vfunc +8, 009A43D0), then sends a LogEvent to the sinks of the source at logger+8 (sinks' count at
// logger+0x18, pending adds' at logger+0x30). The logger is the VM's (vm+0x80). Neither lever touches the script.
using FormatFn = uintptr_t (*)(uintptr_t, const char*, uint32_t, char*, uint32_t);
using PostFn = uintptr_t (*)(uintptr_t, const char*, uint32_t);
FormatFn g_format = nullptr;
PostFn g_post = nullptr;
bool g_skipFormat = false;         // ErrorSkipFormat
uint32_t g_cap = 0;                // ErrorRepeatCap: errors formatted and posted per site and second, 0 off
thread_local bool t_drop = false;  // the formatter dropped this thread's error: its post only counts it

// ErrorRepeatCap's sites, direct-mapped by key (a new key evicts the slot's site), each under its own spin flag.
struct Site { volatile LONG lock; uint32_t second, posted, dropped; uintptr_t key; };
Site g_sites[256];

// The post's per-thread count without the post: 0142DD80's lookup, then its insert-or-assign 0142F2C0.
void CountOnly(uintptr_t logger, uint32_t sev) {
    if (sev - 1 > 2) return;
    uintptr_t held;
    reinterpret_cast<void (*)(uintptr_t*, uintptr_t)>(g_exe + 0x1949B0)(&held, logger + 0x60);  // Mutex::Lock1
    uint32_t tid = GetCurrentThreadId(), h = 0;
    reinterpret_cast<void (*)(uint32_t*, uint32_t)>(g_exe + 0xCC83E0)(&h, tid);  // the table's hash
    struct alignas(8) { uint32_t fatal, error, warning; } c = {};             // an entry's +4, +8, +0xC
    if (const uintptr_t base = Read<uintptr_t>(logger + 0x90)) {
        uintptr_t e = base + ((Read<uint32_t>(logger + 0x74) - 1) & h) * 0x18;
        if (Read<uintptr_t>(e + 0x10))
            for (;;) {
                if (Read<uint32_t>(e) == tid) { memcpy(&c, reinterpret_cast<void*>(e + 4), 12); break; }
                e = Read<uintptr_t>(e + 0x10);
                if (e == Read<uintptr_t>(logger + 0x80)) break;
            }
    }
    ++(sev == 1 ? c.warning : sev == 2 ? c.error : c.fatal);
    reinterpret_cast<void (*)(uintptr_t, uint32_t*, void*)>(g_exe + 0x142F2C0)(logger + 0x70, &tid, &c);
    Unlock(logger + 0x60);
}

// True: the error at this site is formatted and posted (up to g_cap a second); the first one of a later second first
// posts how many the site dropped before.
bool Admit(uintptr_t key, uintptr_t site, uintptr_t logger) {
    Site& s = g_sites[(key * 0x9E3779B97F4A7C15ull) >> 56];
    const uint32_t now = static_cast<uint32_t>(GetTickCount64() / 1000);
    Acquire(&s.lock);
    if (s.key != key) s.key = key, s.second = now, s.posted = s.dropped = 0;
    uint32_t dropped = 0;
    if (s.second != now) dropped = s.dropped, s.second = now, s.posted = s.dropped = 0;
    const bool ok = s.posted < g_cap;
    ++(ok ? s.posted : s.dropped);
    InterlockedExchange(&s.lock, 0);
    if (dropped) {
        char b[128];
        snprintf(b, sizeof b, "Papyrus Improvements NG: suppressed %u repeats of the last error at exe+%llX", dropped,
                 static_cast<unsigned long long>(site - g_exe));
        g_post(logger, b, 1);  // a warning: the error count GetClass reads stays as it was
    }
    return ok;
}

// The formatter's detour. ErrorSkipFormat: an empty text when the log is off and no sink is registered (both read every
// call). ErrorRepeatCap: per site (the call's return address and the erroring frame's function) at most g_cap a second.
uintptr_t Format(uintptr_t stack, const char* msg, uint32_t sev, char* out, uint32_t size) {
    if (!out || !size) return g_format(stack, msg, sev, out, size);
    const uintptr_t logger = Read<uintptr_t>(g_vm + 0x80);
    if (g_skipFormat && !Read<uint8_t>(g_exe + 0x2019438) && !Read<uint32_t>(logger + 0x18) &&
        !Read<uint32_t>(logger + 0x30)) {
        out[0] = 0;
        InterlockedIncrement64(&g_unformatted);
        return 0;
    }
    if (g_cap) {
        const uintptr_t site = reinterpret_cast<uintptr_t>(_ReturnAddress());
        const uintptr_t top = stack ? Read<uintptr_t>(stack + 0x60) : 0;  // the stack's top frame, its function at +0x10
        if (!Admit(site ^ (top ? Read<uintptr_t>(top + 0x10) : 0), site, logger)) {
            out[0] = 0;
            t_drop = true;
            InterlockedIncrement64(&g_dropped);
            return 0;
        }
    }
    return g_format(stack, msg, sev, out, size);
}

// The post's detour: a dropped error is only counted.
uintptr_t Post(uintptr_t logger, const char* text, uint32_t sev) {
    if (!t_drop) return g_post(logger, text, sev);
    t_drop = false;
    CountOnly(logger, sev);
    return 0;
}

// 48 bytes of the stub page near the image (rel32 reach), nullptr when no page could be had.
uint8_t* Stub() {
    static uint8_t* stubs = nullptr;
    for (uintptr_t a = (g_exe - 0x10000000) & ~static_cast<uintptr_t>(0xFFFF); !stubs && a > g_exe - 0x70000000; a -= 0x10000)
        stubs = static_cast<uint8_t*>(VirtualAlloc(reinterpret_cast<void*>(a), 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    return stubs ? (stubs += 48) - 48 : nullptr;
}
void AbsJump(uint8_t* at, uintptr_t to) { at[0] = 0xFF, at[1] = 0x25, memset(at + 2, 0, 4), memcpy(at + 6, &to, 8); }

// Stores the 8 bytes at exe+rva (8-aligned) in one write, so no thread runs a half-written patch.
void Store8(uint32_t rva, const uint8_t* bytes) {
    void* f = reinterpret_cast<void*>(g_exe + rva);
    DWORD old;
    VirtualProtect(f, 8, PAGE_EXECUTE_READWRITE, &old);
    InterlockedExchange64(static_cast<volatile LONG64*>(f), *reinterpret_cast<const LONG64*>(bytes));
    VirtualProtect(f, 8, old, &old);
    FlushInstructionCache(GetCurrentProcess(), f, 8);
}

// Sends exe+rva to fn through a stub near the image, *orig the trampoline: the first len bytes (whole instructions,
// position independent, len 5..8) must be check and move to the trampoline. Else nullptr, with the first bytes in why.
void* Detour(uint32_t rva, const char* check, size_t len, void* fn, void** orig, char (&why)[48]) {
    uint8_t* f = reinterpret_cast<uint8_t*>(g_exe + rva);
    if (memcmp(f, check, len) != 0) {
        for (size_t i = 0; i < len; ++i) snprintf(why + i * 3, 4, " %02X", f[i]);
        return nullptr;
    }
    uint8_t* jump = Stub();
    if (!jump) return strcpy_s(why, " (no stub page)"), nullptr;
    uint8_t* tramp = jump + 16;
    AbsJump(jump, reinterpret_cast<uintptr_t>(fn));
    memcpy(tramp, f, len);
    AbsJump(tramp + len, g_exe + rva + len);
    *orig = tramp;  // before the jump is written: a thread entering at once finds it
    const int32_t rel = static_cast<int32_t>(jump - (f + 5));
    uint8_t patch[8];  // function entries are 16-aligned: one 8-byte store, so no thread sees a half-written jump
    memcpy(patch, f, 8);
    patch[0] = 0xE9;
    memcpy(patch + 1, &rel, 4);
    memset(patch + 5, 0x90, len - 5);
    Store8(rva, patch);
    why[0] = 0;
    return tramp;
}

// The formatter's prologue 48 8B C4 55 41 54 (mov rax,rsp; push rbp; push r12) moves whole to the trampoline: the
// detour reaches it by a call, so mov rax,rsp there sees the rsp of a direct call.
void InstallErrorLevers(bool skip, uint32_t cap) {
    char why[48] = "";
    auto o = [](auto& p) { return reinterpret_cast<void**>(&p); };
    if (cap && !Detour(0x142DD80, "\x40\x53\x55\x56\x57", 5, reinterpret_cast<void*>(&Post), o(g_post), why)) {
        Line("ErrorRepeatCap=%u: skipped, the post 0142DD80 starts%s", cap, why);
        cap = 0;
    } else if (cap) Line("ErrorRepeatCap=%u: installed (post 0142DD80 hooked%s)", cap, why);
    else Line("ErrorRepeatCap=0: left");
    if (!skip && !cap) return void(Line("ErrorSkipFormat=0: left"));
    if (!Detour(0x142EB00, "\x48\x8B\xC4\x55\x41\x54", 6, reinterpret_cast<void*>(&Format), o(g_format), why)) {
        Line("ErrorSkipFormat=%d: skipped, and the cap with it: the formatter 0142EB00 starts%s", skip, why);
        return;  // the post's detour, if any, passes everything on: t_drop stays false
    }
    g_skipFormat = skip;
    g_cap = cap;
    Line(skip ? "ErrorSkipFormat=1: installed (formatter 0142EB00 hooked%s)" : "ErrorSkipFormat=0: left (formatter 0142EB00 hooked%s for the cap)", why);
}

// --- the Papyrus log off the script threads (OffThreadLog) ----------------------------------------------------------
// The post's write, SkyrimScript::Logger::PostErrorImpl 009A43D0 (logger, text; ID 53551), stamps, formats and writes
// the line under the log's mutex. Its detour copies the line into one byte ring and returns; one PIN thread writes the
// entries in order through the game's own PostErrorImpl. The count and the LogEvent fan-out stay on the caller's thread.
// No producer waits: a full ring drops the line, and the next one with space first queues a line saying how many.
// Queued entries are lost on a crash or quit (SKSE64 sends no quit message, so nothing drains them).
using WriteFn = void (*)(uintptr_t, const char*);
WriteFn g_write = nullptr;
struct Entry { uintptr_t logger; uint32_t len; };  // then the text with its NUL; len a multiple of 8. logger 0: the
                                                   // ring's tail from here is unused, the next entry is at 0
uint8_t* g_ring = nullptr;
uint32_t g_ringSize = 0;
volatile LONG g_ringLock = 0;
volatile LONG64 g_head = 0, g_tail = 0;  // bytes ever queued (under the lock) and freed (by the log thread)
LONG64 g_dropsNoted = 0;                 // under the lock: the drops a queued line has reported

// Under the lock: one entry, or false when it does not fit.
bool Put(uintptr_t logger, const char* text, size_t n) {
    const uint32_t len = static_cast<uint32_t>(sizeof(Entry) + n + 8) & ~7u;
    const uint64_t head = g_head, pos = head % g_ringSize, pad = pos + len > g_ringSize ? g_ringSize - pos : 0;
    const uint64_t used = head - g_tail + pad + len;
    if (used > g_ringSize) return false;
    if (pad) *reinterpret_cast<uintptr_t*>(g_ring + pos) = 0;  // pos and pad are multiples of 8: room for logger
    auto* e = reinterpret_cast<Entry*>(g_ring + (pad ? 0 : pos));
    *e = {logger, len};
    memcpy(e + 1, text, n + 1);
    if (static_cast<LONG64>(used) > g_maxUsed) g_maxUsed = used;
    InterlockedExchange64(&g_head, static_cast<LONG64>(head + pad + len));  // publishes the entry
    InterlockedIncrement64(&g_queued);
    return true;
}

void Enqueue(uintptr_t logger, const char* text) {
    if (!Read<uint8_t>(g_exe + 0x2019438)) return;  // bEnableLogging off: as the game
    const size_t n = strlen(text);
    Acquire(&g_ringLock);
    bool ok = true;
    if (const LONG64 lost = g_logDropped - g_dropsNoted) {
        char b[160];
        const int m = snprintf(b, sizeof b, "Papyrus Improvements NG: %lld log lines dropped (log queue full, LogQueueKB=%u)",
                               lost, g_ringSize / 1024);
        if ((ok = Put(logger, b, static_cast<size_t>(m)))) g_dropsNoted += lost;
    }
    if (!ok || !Put(logger, text, n)) InterlockedIncrement64(&g_logDropped);
    InterlockedExchange(&g_ringLock, 0);
}

DWORD WINAPI LogLoop(void*) {
    for (;;) {
        const uint64_t head = g_head;
        uint64_t tail = g_tail;
        if (tail == head) Sleep(10);
        for (; tail != head; InterlockedExchange64(&g_tail, static_cast<LONG64>(tail))) {
            const auto* e = reinterpret_cast<const Entry*>(g_ring + tail % g_ringSize);
            if (e->logger) g_write(e->logger, reinterpret_cast<const char*>(e + 1)), InterlockedIncrement64(&g_written);
            tail += e->logger ? e->len : g_ringSize - tail % g_ringSize;
        }
    }
}

// PostErrorImpl's prologue 40 57 48 83 EC 40 (push rdi; sub rsp,0x40) moves whole to the trampoline.
void InstallOffThreadLog(uint32_t kb) {
    if (!Read<uint8_t>(g_exe + 0x2019438)) return void(Line("OffThreadLog: bEnableLogging=0, left"));
    kb = kb < 64 ? 64 : kb > 16384 ? 16384 : kb;
    g_ringSize = kb * 1024;
    g_ring = static_cast<uint8_t*>(VirtualAlloc(nullptr, g_ringSize, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    const HANDLE t = g_ring ? CreateThread(nullptr, 0, &LogLoop, nullptr, 0, nullptr) : nullptr;  // idle until queued
    if (!t) return void(Line("OffThreadLog: no memory or thread for LogQueueKB=%u, left", kb));
    char why[48] = "";
    // An entry hook: PostErrorImpl 009A43D0 has no direct caller and is reached through two pointers (the logger's
    // vtable 035F11D0 and the global 02019438); one 5-byte E9 others chain through covers both.
    if (!Detour(0x9A43D0, "\x40\x57\x48\x83\xEC\x40", 6, reinterpret_cast<void*>(&Enqueue), reinterpret_cast<void**>(&g_write), why))
        Line("OffThreadLog: skipped, PostErrorImpl 009A43D0 starts%s", why);
    else Line("OffThreadLog: installed (PostErrorImpl 009A43D0 hooked, LogQueueKB=%u)", kb);
    CloseHandle(t);
}

// --- the stack dump, bounded (DumpStackCap) -------------------------------------------------------------------------
// The overstress dump calls the debug interface's slot 1, 0144CF90 (this; ID 104844), which walks every stack and calls
// 01434160 (stack, frame list, logger; ID 104492) or 01433C60 (stack, logger; ID 104491) per stack. After the cap the
// per-stack calls return without writing; no caller reads their rax (0144CF90 and its 01457060, read from the disasm).
// Both are called only from inside 0144CF90, so its count per thread restarts there.
using DumpFn = void (*)(uintptr_t);
using StackFn = void (*)(uintptr_t, uintptr_t, uintptr_t);
using StackVarsFn = void (*)(uintptr_t, uintptr_t);
DumpFn g_dump = nullptr;
StackFn g_stack = nullptr;
StackVarsFn g_stackVars = nullptr;
uint32_t g_dumpCap = 0;
thread_local uint32_t t_stacks = 0, t_skipped = 0;

bool StackAdmit() {
    if (t_stacks < g_dumpCap) return ++t_stacks, true;
    return ++t_skipped, false;
}
void Stack(uintptr_t s, uintptr_t f, uintptr_t l) { if (StackAdmit()) g_stack(s, f, l); }
void StackVars(uintptr_t s, uintptr_t l) { if (StackAdmit()) g_stackVars(s, l); }

void Dump(uintptr_t self) {
    t_stacks = t_skipped = 0;
    LARGE_INTEGER t0, t1;
    QueryPerformanceCounter(&t0);
    g_dump(self);
    QueryPerformanceCounter(&t1);
    const double ms = (t1.QuadPart - t0.QuadPart) * g_msPerTick;
    InterlockedIncrement64(&g_dumps);
    InterlockedAdd64(&g_dumpStacks, t_stacks);
    InterlockedAdd64(&g_dumpSkipped, t_skipped);
    if (ms > g_dumpMsMax) g_dumpMsMax = ms;
    char b[160];
    snprintf(b, sizeof b, "Papyrus Improvements NG: stack dump wrote %u stacks, skipped %u (DumpStackCap=%u) in %.1f ms",
             t_stacks, t_skipped, g_dumpCap, ms);
    reinterpret_cast<PostFn>(g_exe + 0x142DD80)(Read<uintptr_t>(self + 0x60), b, 0);  // the logger the dump writes to
}

// Entry hooks (5-byte E9, others chain): 0144CF90 is reached only through the VM's vtable at +0x20 (vfunc_1, no
// direct caller), so its entry serves exactly the slot's callers; 01434160 (four calls in the dump, one in 01457060)
// and 01433C60 (one call, in the dump) are not widely called, and one entry hook each replaces five call-site patches.
// Prologues: 0144CF90 40 55 53 56 57 (push rbp/rbx/rsi/rdi), 01434160 48 8B C4 55 57 (mov rax,rsp moves whole, as for
// the formatter), 01433C60 48 89 54 24 10 (mov [rsp+10],rdx). A per-stack hook that fails leaves that kind uncapped.
void InstallDumpCap(uint32_t cap) {
    g_dumpCap = cap < 1 ? 1 : cap > 5000 ? 5000 : cap;
    char why[48] = "";
    auto o = [](auto& p) { return reinterpret_cast<void**>(&p); };
    if (!Detour(0x144CF90, "\x40\x55\x53\x56\x57", 5, reinterpret_cast<void*>(&Dump), o(g_dump), why))
        return void(Line("DumpStackCap=%u: skipped, the dump 0144CF90 starts%s", g_dumpCap, why));
    if (!Detour(0x1434160, "\x48\x8B\xC4\x55\x57", 5, reinterpret_cast<void*>(&Stack), o(g_stack), why))
        Line("DumpStackCap: 01434160 starts%s, its stacks uncapped", why);
    if (!Detour(0x1433C60, "\x48\x89\x54\x24\x10", 5, reinterpret_cast<void*>(&StackVars), o(g_stackVars), why))
        Line("DumpStackCap: 01433C60 starts%s, its stacks uncapped", why);
    Line("DumpStackCap=%u: installed (dump 0144CF90 hooked)", g_dumpCap);
}

// --- the overlap check and the order ledger, at the tasklet call's callable test --------------------------------
volatile LONG g_stopped = 0;  // the check saw an overlap, or the ledger was full: PIN's marks off for the session
volatile bool g_ready = false;  // the kinds below are recorded
// Every IFunction PIN marks callable, recorded at 01446483 while Install marks (Capture), with its kind.
// kNeutral: registrations and waits
enum Kind : uint8_t { kOther, kRead, kNeutral, kWrite, kPureKind };
// Locks around the call (NativeCall), on every path: PIN's lock exclusive or shared (kPX, kPS; taken only here, by a
// thread that holds no engine lock, so no engine-lock holder ever waits for it: no wait cycle through it), then the
// engine's own: the high-actor list's
// BSReadWriteLock 0319C2B0 for read (kHigh), the animation-event registry's mutex [031AFBA8]+0x10 (kReg),
// ProcessLists' spinlocks +0x100 and +0x120 (kProc), and self's extra-data list lock +0x18 for read (kExtra; only for
// the inline call Check passed, whose self it knows: a queued call runs in the message slice as vanilla does).
enum Guard : uint8_t { kPX = 1, kPS = 2, kHigh = 4, kReg = 8, kProc = 16, kExtra = 32 };
// Work posted to the main thread and not yet applied (refused at the callable test while it is pending): a task-queue
// entry whose packet names self or arg 0 (pSelf, pArg0), any task of a type (pKill 10, pSpell 0x5D/0x5E, pPerk
// 0x58/0x5F, pCombat 0x2A, pKnock 0x0C, pWeather 0x40, pModel 0x55), a Quest.Stop/Reset whose story-teller clean-up has
// not run (pQuest), a NoWait enable/disable functor (pFunctor), the player's teleport request (pTeleport), a
// task-queue entry naming the player (pPlayer), an effect-shader or visual-effect Play task 0x4E (pEffect).
enum Pend : uint16_t { pSelf = 1, pArg0 = 2, pKill = 4, pSpell = 8, pPerk = 16, pCombat = 32, pKnock = 64,
                       pWeather = 128, pModel = 256, pQuest = 512, pFunctor = 1024, pTeleport = 2048, pPlayer = 4096, pEffect = 8192 };
enum Post : uint8_t { oQuest = 1, oFunctor = 2, oVanilla = 128 };  // what a native leaves pending (NativeCall);
// oVanilla: a kOther row the game marks callable
struct KindSlot { uintptr_t fn; uint8_t kind, guard, test, post; uint16_t pend; };
struct Row { const char* script; const char* name; uint8_t kind, guard, test; uint16_t pend; uint8_t post; };
// Every native PIN decides (natives.tsv carries each row's audit reason). kRead, kWrite: callable from tasklets, a
// write leaving the order ledger a pending entry; kNeutral: callable, no ledger entry; kPureKind: the game's own marks
// that change nothing; kOther: kept queued (post 0: PIN unmarks it; with a post: its posts recorded, marked as the
// game marks it). guard: PIN's lock (kPX exclusive, kPS shared, kReg the registration lock); test: the argument test
// at the callable test; pend: the pending work that queues the call.
constexpr Row kRows[] = {
    {"ActiveMagicEffect", "GetBaseObject", kRead, 0, 0, 0, 0},
    {"ActiveMagicEffect", "GetCasterActor", kRead, 0, 0, 0, 0},
    {"ActiveMagicEffect", "GetTargetActor", kRead, 0, 0, 0, 0},
    {"ActiveMagicEffect", "RegisterForAnimationEvent", kNeutral, kReg, 0, 0, 0},
    {"ActiveMagicEffect", "RegisterForLOS", kWrite, 0, 0, 0, 0},
    {"ActiveMagicEffect", "RegisterForSingleLOSGain", kWrite, 0, 0, 0, 0},
    {"ActiveMagicEffect", "RegisterForSingleLOSLost", kWrite, 0, 0, 0, 0},
    {"ActiveMagicEffect", "RegisterForSingleUpdate", kNeutral, 0, 0, 0, 0},
    {"ActiveMagicEffect", "RegisterForSingleUpdateGameTime", kNeutral, 0, 0, 0, 0},
    {"ActiveMagicEffect", "RegisterForSleep", kWrite, 0, 0, 0, 0},
    {"ActiveMagicEffect", "RegisterForTrackedStatsEvent", kWrite, 0, 0, 0, 0},
    {"ActiveMagicEffect", "RegisterForUpdate", kNeutral, 0, 0, 0, 0},
    {"ActiveMagicEffect", "RegisterForUpdateGameTime", kNeutral, 0, 0, 0, 0},
    {"ActiveMagicEffect", "UnregisterForAnimationEvent", kNeutral, kReg, 0, 0, 0},
    {"ActiveMagicEffect", "UnregisterForLOS", kWrite, 0, 0, 0, 0},
    {"ActiveMagicEffect", "UnregisterForSleep", kWrite, 0, 0, 0, 0},
    {"ActiveMagicEffect", "UnregisterForTrackedStatsEvent", kWrite, 0, 0, 0, 0},
    {"ActiveMagicEffect", "UnregisterForUpdate", kNeutral, 0, 0, 0, 0},
    {"ActiveMagicEffect", "UnregisterForUpdateGameTime", kNeutral, 0, 0, 0, 0},
    {"Actor", "AddPerk", kWrite, kPX, tNotPlayer, 0, 0},
    {"Actor", "AddShout", kWrite, kPX, tNotPlayer, 0, 0},
    {"Actor", "AllowBleedoutDialogue", kWrite, kPX, 0, 0, 0},
    {"Actor", "AllowPCDialogue", kWrite, 0, 0, 0, 0},
    {"Actor", "AttachAshPile", kWrite, 0, tAshPile, 0, 0},
    {"Actor", "CanFlyHere", kRead, 0, 0, pTeleport, 0},
    {"Actor", "ClearArrested", kWrite, kPX, tNotPlayer, 0, 0},
    {"Actor", "ClearExpressionOverride", kWrite, 0, t3D, 0, 0},
    {"Actor", "ClearExtraArrows", kWrite, 0, tQueue, 0, 0},
    {"Actor", "ClearKeepOffsetFromActor", kWrite, kPX, 0, 0, 0},
    {"Actor", "ClearLookAt", kWrite, kPX, 0, 0, 0},
    {"Actor", "DispelSpell", kWrite, 0, 0, 0, 0},
    {"Actor", "EnableAI", kWrite, kPX, tTrue0, 0, 0},
    {"Actor", "EndDeferredKill", kWrite, kPX, 0, 0, 0},
    {"Actor", "EvaluatePackage", kWrite, kPX, 0, 0, 0},
    {"Actor", "GetActorValue", kRead, kPS, tAvCur, pSpell, 0},
    {"Actor", "GetActorValueMax", kRead, kPS, tAvMax, pSpell, 0},
    {"Actor", "GetActorValuePercentage", kRead, kPS, tAvPct, pSpell, 0},
    {"Actor", "GetBaseActorValue", kRead, 0, tAvBase, 0, 0},
    {"Actor", "GetBribeAmount", kRead, kPS, tBribe, pPerk|pPlayer, 0},
    {"Actor", "GetCombatState", kRead, 0, 0, pSelf|pKill|pCombat, 0},
    {"Actor", "GetCombatTarget", kRead, 0, 0, pSelf|pCombat, 0},
    {"Actor", "GetCrimeFaction", kRead, 0, 0, 0, 0},
    {"Actor", "GetCurrentPackage", kRead, 0, 0, pSelf|pKill, 0},
    {"Actor", "GetDialogueTarget", kRead, 0, 0, 0, 0},
    {"Actor", "GetEquippedArmorInSlot", kRead, kPS, 0, 0, 0},
    {"Actor", "GetEquippedItemType", kRead, 0, 0, pSelf|pKill, 0},
    {"Actor", "GetEquippedShield", kRead, 0, t3D, pSelf|pModel|pKill, 0},
    {"Actor", "GetEquippedShout", kRead, 0, 0, pSelf|pKill, 0},
    {"Actor", "GetEquippedSpell", kRead, 0, 0, pSelf|pKill, 0},
    {"Actor", "GetEquippedWeapon", kRead, 0, t3D, pSelf|pModel|pKill, 0},
    {"Actor", "GetFactionRank", kRead, kPS, 0, pQuest, 0},
    {"Actor", "GetFactionReaction", kRead, kPX, 0, 0, 0},
    {"Actor", "GetFlyingState", kRead, 0, 0, 0, 0},
    {"Actor", "GetForcedLandingMarker", kRead, kExtra, 0, 0, 0},
    {"Actor", "GetGoldAmount", kRead, kPS, 0, pSelf|pKill, 0},
    {"Actor", "GetHighestRelationshipRank", kRead, 0, 0, pKill, 0},
    {"Actor", "GetKiller", kRead, 0, 0, pSelf|pKill, 0},
    {"Actor", "GetLevel", kRead, 0, 0, 0, 0},
    {"Actor", "GetLeveledActorBase", kRead, 0, 0, 0, 0},
    {"Actor", "GetLightLevel", kRead, 0, 0, pTeleport, 0},
    {"Actor", "GetLowestRelationshipRank", kRead, 0, 0, pKill, 0},
    {"Actor", "GetNoBleedoutRecovery", kRead, 0, 0, 0, 0},
    {"Actor", "GetPlayerControls", kRead, 0, 0, 0, 0},
    {"Actor", "GetRace", kRead, 0, 0, 0, 0},
    {"Actor", "GetRelationshipRank", kRead, 0, 0, pKill, 0},
    {"Actor", "GetSitState", kRead, 0, 0, 0, 0},
    {"Actor", "GetSleepState", kRead, 0, 0, 0, 0},
    {"Actor", "GetVoiceRecoveryTime", kRead, 0, 0, 0, 0},
    {"Actor", "GetWarmthRating", kRead, kPS, 0, 0, 0},
    {"Actor", "HasAssociation", kRead, 0, 0, 0, 0},
    {"Actor", "HasFamilyRelationship", kRead, 0, 0, 0, 0},
    {"Actor", "HasLOS", kRead, kPX, tNotPlayer, 0, 0},
    {"Actor", "HasMagicEffect", kRead, 0, 0, pSpell|pQuest, 0},
    {"Actor", "HasMagicEffectWithKeyword", kRead, 0, t3D, pSpell|pQuest, 0},
    {"Actor", "HasParentRelationship", kRead, 0, 0, 0, 0},
    {"Actor", "HasPerk", kRead, 0, 0, pPerk, 0},
    {"Actor", "HasSpell", kRead, kPS, tHasSpell, pSpell|pQuest, 0},
    {"Actor", "IsAlarmed", kRead, 0, 0, pSelf|pKill, 0},
    {"Actor", "IsAlerted", kRead, 0, 0, 0, 0},
    {"Actor", "IsAllowedToFly", kRead, kPS, tAvHealth, 0, 0},
    {"Actor", "IsArrested", kRead, 0, 0, 0, 0},
    {"Actor", "IsArrestingTarget", kRead, 0, 0, pSelf|pKill, 0},
    {"Actor", "IsBeingRidden", kRead, 0, 0, pKill|pKnock|pFunctor, 0},
    {"Actor", "IsBleedingOut", kRead, 0, 0, 0, 0},
    {"Actor", "IsBribed", kRead, kPX, 0, 0, 0},
    {"Actor", "IsChild", kRead, 0, 0, 0, 0},
    {"Actor", "IsCommandedActor", kRead, 0, 0, 0, 0},
    {"Actor", "IsDead", kRead, 0, 0, pSelf|pKill, 0},
    {"Actor", "IsDetectedBy", kRead, 0, 0, 0, 0},
    {"Actor", "IsDoingFavor", kRead, 0, 0, 0, 0},
    {"Actor", "IsEquipped", kRead, kPS, 0, 0, 0},
    {"Actor", "IsEssential", kRead, 0, 0, 0, 0},
    {"Actor", "IsFlying", kRead, 0, 0, 0, 0},
    {"Actor", "IsGhost", kRead, 0, 0, 0, 0},
    {"Actor", "IsGuard", kRead, 0, 0, 0, 0},
    {"Actor", "IsInCombat", kRead, 0, 0, pSelf|pCombat, 0},
    {"Actor", "IsInFaction", kRead, kPS, 0, pQuest, 0},
    {"Actor", "IsInKillMove", kRead, 0, 0, 0, 0},
    {"Actor", "IsIntimidated", kRead, kPS, 0, 0, 0},
    {"Actor", "IsOnMount", kRead, 0, 0, pSelf|pKill|pKnock|pFunctor, 0},
    {"Actor", "IsPlayerTeammate", kRead, 0, 0, 0, 0},
    {"Actor", "IsPlayersLastRiddenHorse", kRead, 0, 0, 0, 0},
    {"Actor", "IsRunning", kRead, 0, tRunning, pSelf, 0},
    {"Actor", "IsSneaking", kRead, 0, 0, pSelf, 0},
    {"Actor", "IsSprinting", kRead, 0, 0, 0, 0},
    {"Actor", "IsTrespassing", kRead, 0, 0, 0, 0},
    {"Actor", "IsUnconscious", kRead, 0, 0, 0, 0},
    {"Actor", "IsWeaponDrawn", kRead, 0, 0, 0, 0},
    {"Actor", "KeepOffsetFromActor", kWrite, kPX, 0, 0, 0},
    {"Actor", "Kill", kWrite, kPX, tKill, 0, 0},
    {"Actor", "KillSilent", kWrite, kPX, tKill, 0, 0},
    {"Actor", "ModFactionRank", kWrite, kPX|kHigh, tNotPlayer, 0, 0},
    {"Actor", "MoveToPackageLocation", kWrite, 0, 0, 0, 0},
    {"Actor", "OpenInventory", kWrite, kPX, 0, 0, 0},
    {"Actor", "RemoveFromAllFactions", kWrite, kPX|kHigh, tNotPlayer, 0, 0},
    {"Actor", "RemoveFromFaction", kWrite, kPX|kHigh, tNotPlayer, 0, 0},
    {"Actor", "RemovePerk", kWrite, 0, 0, 0, 0},
    {"Actor", "RemoveSpell", kWrite, 0, 0, 0, 0},
    {"Actor", "Resurrect", kWrite, 0, 0, 0, 0},
    {"Actor", "SendLycanthropyStateChanged", kWrite, 0, t3D, pSpell|pQuest, 0},
    {"Actor", "SendVampirismStateChanged", kWrite, 0, t3D, pSpell|pQuest, 0},
    {"Actor", "SetActorValue", kWrite, 0, tAvSet, 0, 0},
    {"Actor", "SetAlert", kWrite, 0, 0, 0, 0},
    {"Actor", "SetAllowFlying", kWrite, kPX, tTrue0, 0, 0},
    {"Actor", "SetAllowFlyingEx", kWrite, kPX, tTrue0, 0, 0},
    {"Actor", "SetAlpha", kWrite, kPS, tAlpha, 0, 0},
    {"Actor", "SetAttackActorOnSight", kWrite, kPX, 0, 0, 0},
    {"Actor", "SetBribed", kWrite, kPX, 0, 0, 0},
    {"Actor", "SetCrimeFaction", kWrite, kPX|kHigh, tNotPlayer, 0, 0},
    {"Actor", "SetCriticalStage", kWrite, kPX, tQueue, 0, 0},
    {"Actor", "SetDontMove", kWrite, kPX, tFalse0, 0, 0},
    {"Actor", "SetExpressionOverride", kWrite, kPX, 0, 0, 0},
    {"Actor", "SetFactionRank", kWrite, kPX|kHigh, tNotPlayer, 0, 0},
    {"Actor", "SetForcedLandingMarker", kWrite, 0, 0, 0, 0},
    {"Actor", "SetGhost", kWrite, kPX, tNotPlayer, 0, 0},
    {"Actor", "SetHeadTracking", kWrite, kPX, 0, 0, 0},
    {"Actor", "SetIntimidated", kWrite, kPX, 0, 0, 0},
    {"Actor", "SetLookAt", kWrite, kPX, tArg0, 0, 0},
    {"Actor", "SetNoBleedoutRecovery", kWrite, kPX, tTrue0, 0, 0},
    {"Actor", "SetNotShowOnStealthMeter", kWrite, kPX, 0, 0, 0},
    {"Actor", "SetPlayerControls", kWrite, kPX, tFalse0, 0, 0},
    {"Actor", "SetPlayerTeammate", kWrite, kPX, 0, 0, 0},
    {"Actor", "SetRestrained", kWrite, kPX, tFalse0, 0, 0},
    {"Actor", "SetSubGraphFloatVariable", kWrite, 0, 0, 0, 0},
    {"Actor", "SetVoiceRecoveryTime", kWrite, 0, 0, 0, 0},
    {"Actor", "ShowBarterMenu", kWrite, kPX, 0, 0, 0},
    {"Actor", "ShowGiftMenu", kWrite, kPX, 0, 0, 0},
    {"Actor", "StartCannibal", kWrite, kPX, tNotPlayer, 0, 0},
    {"Actor", "StartCombat", kWrite, 0, 0, pKill|pCombat, 0},
    {"Actor", "StartDeferredKill", kWrite, kPX, 0, 0, 0},
    {"Actor", "StopCombat", kWrite, kPX, tCombat, 0, 0},
    {"Actor", "TrapSoul", kWrite, kPX, tTrapSoul, 0, 0},
    {"Actor", "WornHasKeyword", kRead, kPS, 0, 0, 0},
    {"ActorBase", "GetClass", kRead, 0, 0, 0, 0},
    {"ActorBase", "GetDeadCount", kRead, 0, 0, 0, 0},
    {"ActorBase", "GetGiftFilter", kRead, 0, 0, 0, 0},
    {"ActorBase", "GetRace", kRead, 0, 0, 0, 0},
    {"ActorBase", "GetSex", kRead, 0, 0, 0, 0},
    {"ActorBase", "IsEssential", kRead, 0, 0, 0, 0},
    {"ActorBase", "IsInvulnerable", kRead, 0, 0, 0, 0},
    {"ActorBase", "IsProtected", kRead, 0, 0, 0, 0},
    {"ActorBase", "IsUnique", kRead, 0, 0, 0, 0},
    {"ActorBase", "SetEssential", kWrite, kPX, 0, 0, 0},
    {"ActorBase", "SetInvulnerable", kWrite, kPX, 0, 0, 0},
    {"ActorBase", "SetOutfit", kWrite, 0, tOutfit, 0, 0},
    {"ActorBase", "SetProtected", kWrite, kPX, 0, 0, 0},
    {"Alias", "GetOwningQuest", kPureKind, 0, 0, 0, 0},
    {"Alias", "RegisterForAnimationEvent", kOther, kReg, 0, 0, oVanilla},
    {"Alias", "UnregisterForAnimationEvent", kOther, kReg, 0, 0, oVanilla},
    {"Armor", "GetWarmthRating", kRead, 0, 0, 0, 0},
    {"Cell", "GetActorOwner", kRead, kExtra, tCellOwner, 0, 0},
    {"Cell", "GetFactionOwner", kRead, kExtra, tCellOwner, 0, 0},
    {"Cell", "IsAttached", kRead, 0, 0, pTeleport, 0},
    {"Cell", "IsInterior", kRead, 0, 0, 0, 0},
    {"Cell", "Reset", kWrite, 0, 0, 0, 0},
    {"Cell", "SetActorOwner", kWrite, kPX, tNpc0, 0, 0},
    {"Cell", "SetFactionOwner", kWrite, kPX, tFaction0, 0, 0},
    {"Cell", "SetFogColor", kWrite, 0, 0, 0, 0},
    {"Cell", "SetFogPlanes", kWrite, 0, 0, 0, 0},
    {"Cell", "SetFogPower", kWrite, 0, 0, 0, 0},
    {"Cell", "SetPublic", kWrite, 0, 0, 0, 0},
    {"Debug", "DebugChannelNotify", kWrite, 0, 0, 0, 0},
    {"Debug", "GetConfigName", kRead, 0, 0, 0, 0},
    {"Debug", "GetPlatformName", kRead, 0, 0, 0, 0},
    {"Debug", "GetVersionNumber", kRead, 0, 0, 0, 0},
    {"Debug", "MessageBox", kWrite, kPX, 0, 0, 0},
    {"Debug", "Notification", kWrite, kPX, 0, 0, 0},
    {"Debug", "PlayerMoveToAndWait", kWrite, kPX, 0, pTeleport, 0},
    {"Debug", "QuitGame", kWrite, 0, 0, 0, 0},
    {"Debug", "SetFootIK", kWrite, 0, 0, 0, 0},
    {"Debug", "SetGodMode", kWrite, 0, 0, 0, 0},
    {"Debug", "ToggleAI", kWrite, kPX|kHigh, 0, 0, 0},
    {"Debug", "ToggleCollisions", kWrite, kPX, 0, 0, 0},
    {"Debug", "ToggleMenus", kWrite, kPX, 0, 0, 0},
    {"Debug", "Trace", kPureKind, 0, 0, 0, 0},
    {"Debug", "TraceStack", kPureKind, 0, 0, 0, 0},
    {"EffectShader", "Play", kWrite, 0, tShader, 0, 0},
    {"EffectShader", "Stop", kWrite, 0, tArg0, pEffect, 0},
    {"Enchantment", "IsHostile", kRead, 0, 0, 0, 0},
    {"Faction", "CanPayCrimeGold", kRead, kPS, tFactionSelf, pCombat, 0},
    {"Faction", "GetCrimeGold", kRead, kPS, 0, pCombat, 0},
    {"Faction", "GetCrimeGoldNonViolent", kRead, kPS, 0, pCombat, 0},
    {"Faction", "GetCrimeGoldViolent", kRead, kPS, 0, pCombat, 0},
    {"Faction", "GetInfamy", kRead, kPS, 0, pCombat, 0},
    {"Faction", "GetInfamyNonViolent", kRead, kPS, 0, pCombat, 0},
    {"Faction", "GetInfamyViolent", kRead, kPS, 0, pCombat, 0},
    {"Faction", "GetReaction", kRead, 0, 0, 0, 0},
    {"Faction", "GetStolenItemValueCrime", kRead, 0, 0, 0, 0},
    {"Faction", "GetStolenItemValueNoCrime", kRead, 0, 0, 0, 0},
    {"Faction", "IsFactionInCrimeGroup", kRead, kPS, 0, 0, 0},
    {"Faction", "IsPlayerExpelled", kRead, 0, 0, 0, 0},
    {"Faction", "ModReaction", kWrite, kPX, tModReaction, 0, 0},
    {"Faction", "SendPlayerToJail", kWrite, 0, 0, 0, 0},
    {"Faction", "SetAlly", kWrite, kPX|kHigh, 0, 0, 0},
    {"Faction", "SetEnemy", kWrite, kPX|kHigh, 0, 0, 0},
    {"Faction", "SetPlayerEnemy", kWrite, kPX|kHigh, 0, 0, 0},
    {"Faction", "SetPlayerExpelled", kWrite, kPX, 0, 0, 0},
    {"Faction", "SetReaction", kWrite, kPX, tSetReaction, 0, 0},
    {"Form", "GetFormID", kRead, 0, 0, 0, 0},
    {"Form", "GetGoldValue", kRead, 0, 0, 0, 0},
    {"Form", "GetWeight", kRead, 0, 0, 0, 0},
    {"Form", "HasKeyword", kRead, 0, 0, pQuest, 0},
    {"Form", "PlayerKnows", kWrite, 0, 0, 0, 0},
    {"Form", "RegisterForAnimationEvent", kNeutral, kReg, 0, 0, 0},
    {"Form", "RegisterForLOS", kWrite, 0, 0, 0, 0},
    {"Form", "RegisterForSingleLOSGain", kWrite, 0, 0, 0, 0},
    {"Form", "RegisterForSingleLOSLost", kWrite, 0, 0, 0, 0},
    {"Form", "RegisterForSingleUpdate", kNeutral, 0, 0, 0, 0},
    {"Form", "RegisterForSingleUpdateGameTime", kNeutral, 0, 0, 0, 0},
    {"Form", "RegisterForSleep", kWrite, 0, 0, 0, 0},
    {"Form", "RegisterForTrackedStatsEvent", kWrite, 0, 0, 0, 0},
    {"Form", "RegisterForUpdate", kNeutral, 0, 0, 0, 0},
    {"Form", "RegisterForUpdateGameTime", kNeutral, 0, 0, 0, 0},
    {"Form", "SetPlayerKnows", kOther, 0, 0, 0, 0},
    {"Form", "SetWeight", kWrite, 0, 0, 0, 0},
    {"Form", "UnregisterForAnimationEvent", kNeutral, kReg, 0, 0, 0},
    {"Form", "UnregisterForLOS", kWrite, 0, 0, 0, 0},
    {"Form", "UnregisterForSleep", kWrite, 0, 0, 0, 0},
    {"Form", "UnregisterForTrackedStatsEvent", kWrite, 0, 0, 0, 0},
    {"Form", "UnregisterForUpdate", kNeutral, 0, 0, 0, 0},
    {"Form", "UnregisterForUpdateGameTime", kNeutral, 0, 0, 0, 0},
    {"FormList", "AddForm", kWrite, kPX, 0, 0, 0},
    {"FormList", "AddForms", kOther, 0, 0, 0, 0},
    {"FormList", "Find", kRead, kPS, 0, 0, 0},
    {"FormList", "GetAt", kRead, kPS, 0, 0, 0},
    {"FormList", "GetSize", kRead, kPS, 0, 0, 0},
    {"FormList", "HasForm", kRead, kPS, 0, 0, 0},
    {"FormList", "RemoveAddedForm", kWrite, kPX, 0, 0, 0},
    {"FormList", "Revert", kWrite, kPX, 0, 0, 0},
    {"Game", "AddHavokBallAndSocketConstraint", kWrite, 0, 0, 0, 0},
    {"Game", "AddPerkPoints", kWrite, kPX, 0, 0, 0},
    {"Game", "CalculateFavorCost", kRead, kPS, tFavor, pPlayer, 0},
    {"Game", "ClearTempEffects", kWrite, 0, tQueue, 0, 0},
    {"Game", "EnableFastTravel", kWrite, kPX, 0, 0, 0},
    {"Game", "FadeOutGame", kWrite, kPX, 0, 0, 0},
    {"Game", "FastTravel", kWrite, kPX, tArg0, pTeleport, 0},
    {"Game", "FindClosestActor", kRead, kHigh, 0, pFunctor|pTeleport, 0},
    {"Game", "FindClosestReferenceOfAnyTypeInList", kRead, 0, 0, pFunctor, 0},
    {"Game", "FindClosestReferenceOfType", kRead, 0, tNotProj0, pFunctor, 0},
    {"Game", "FindRandomActor", kRead, kHigh, 0, pFunctor|pTeleport, 0},
    {"Game", "FindRandomReferenceOfAnyTypeInList", kRead, 0, 0, pFunctor, 0},
    {"Game", "FindRandomReferenceOfType", kRead, 0, tNotProj0, pFunctor, 0},
    {"Game", "ForceFirstPerson", kWrite, kPX, tQueue, 0, 0},
    {"Game", "ForceThirdPerson", kWrite, kPX, tThird, 0, 0},
    {"Game", "GetForm", kPureKind, 0, 0, 0, 0},
    {"Game", "GetFormFromFile", kPureKind, 0, 0, 0, 0},
    {"Game", "GetGameSettingFloat", kRead, 0, 0, 0, 0},
    {"Game", "GetGameSettingInt", kRead, 0, 0, 0, 0},
    {"Game", "GetGameSettingString", kRead, 0, 0, 0, 0},
    {"Game", "GetPlayer", kRead, 0, 0, 0, 0},
    {"Game", "GetPlayerGrabbedRef", kRead, 0, 0, 0, 0},
    {"Game", "GetPlayersLastRiddenHorse", kRead, 0, 0, 0, 0},
    {"Game", "GetRealHoursPassed", kWrite, kPX, 0, 0, 0},
    {"Game", "GetSunPositionX", kRead, 0, 0, 0, 0},
    {"Game", "GetSunPositionY", kRead, 0, 0, 0, 0},
    {"Game", "GetSunPositionZ", kRead, 0, 0, 0, 0},
    {"Game", "HideTitleSequenceMenu", kWrite, kPX, 0, 0, 0},
    {"Game", "IncrementStat", kWrite, kPX, 0, 0, 0},
    {"Game", "IsActivateControlsEnabled", kRead, 0, 0, 0, 0},
    {"Game", "IsCamSwitchControlsEnabled", kRead, 0, 0, 0, 0},
    {"Game", "IsFastTravelControlsEnabled", kRead, 0, 0, 0, 0},
    {"Game", "IsFightingControlsEnabled", kRead, 0, 0, 0, 0},
    {"Game", "IsJournalControlsEnabled", kRead, 0, 0, 0, 0},
    {"Game", "IsLookingControlsEnabled", kRead, 0, 0, 0, 0},
    {"Game", "IsMenuControlsEnabled", kRead, 0, 0, 0, 0},
    {"Game", "IsMovementControlsEnabled", kRead, 0, 0, 0, 0},
    {"Game", "IsPlayerSungazing", kRead, 0, 0, 0, 0},
    {"Game", "IsSneakingControlsEnabled", kRead, 0, 0, 0, 0},
    {"Game", "IsWordUnlocked", kRead, 0, 0, 0, 0},
    {"Game", "PrecacheCharGen", kWrite, kPX, 0, 0, 0},
    {"Game", "PrecacheCharGenClear", kWrite, kPX, 0, 0, 0},
    {"Game", "QueryStat", kWrite, 0, 0, 0, 0},
    {"Game", "QuitToMainMenu", kWrite, kPX, 0, 0, 0},
    {"Game", "RemoveHavokConstraints", kWrite, 0, 0, 0, 0},
    {"Game", "RequestAutosave", kWrite, 0, 0, 0, 0},
    {"Game", "RequestModel", kWrite, 0, 0, 0, 0},
    {"Game", "RequestSave", kWrite, 0, 0, 0, 0},
    {"Game", "SendWereWolfTransformation", kWrite, kPX|kHigh, 0, 0, 0},
    {"Game", "SetAllowFlyingMountLandingRequests", kWrite, 0, 0, 0, 0},
    {"Game", "SetBeastForm", kWrite, kPX, 0, 0, 0},
    {"Game", "SetCameraTarget", kWrite, 0, 0, 0, 0},
    {"Game", "SetGameSettingString", kOther, 0, 0, 0, 0},
    {"Game", "SetHudCartMode", kWrite, kPX, 0, 0, 0},
    {"Game", "SetInChargen", kWrite, 0, 0, 0, 0},
    {"Game", "SetPlayerReportCrime", kWrite, kPX, 0, 0, 0},
    {"Game", "SetSittingRotation", kWrite, 0, 0, 0, 0},
    {"Game", "SetSunGazeImageSpaceModifier", kWrite, 0, 0, 0, 0},
    {"Game", "ShakeCamera", kWrite, kPX, tArg0OrNone, pTeleport, 0},
    {"Game", "ShakeController", kWrite, 0, 0, 0, 0},
    {"Game", "ShowLimitedRaceMenu", kWrite, kPX, 0, 0, 0},
    {"Game", "ShowRaceMenu", kWrite, kPX, 0, 0, 0},
    {"Game", "ShowTitleSequenceMenu", kWrite, kPX, 0, 0, 0},
    {"Game", "ShowTrainingMenu", kWrite, kPX, 0, 0, 0},
    {"Game", "StartTitleSequence", kWrite, kPX, 0, 0, 0},
    {"Game", "TeachWord", kWrite, kPX, tTeachWord, 0, 0},
    {"Game", "UnlockWord", kWrite, kPX, tUnlockWord, 0, 0},
    {"Game", "UsingGamepad", kWrite, 0, 0, 0, 0},
    {"GlobalVariable", "GetValue", kPureKind, 0, 0, 0, 0},
    {"ImageSpaceModifier", "Apply", kWrite, kPX, 0, 0, 0},
    {"ImageSpaceModifier", "ApplyCrossFade", kWrite, kPX, 0, 0, 0},
    {"ImageSpaceModifier", "PopTo", kWrite, kPX, 0, 0, 0},
    {"ImageSpaceModifier", "Remove", kWrite, kPX, 0, 0, 0},
    {"ImageSpaceModifier", "RemoveCrossFade", kWrite, kPX, 0, 0, 0},
    {"Ingredient", "IsHostile", kRead, 0, 0, 0, 0},
    {"Ingredient", "LearnAllEffects", kWrite, kPX, 0, 0, 0},
    {"Ingredient", "LearnEffect", kWrite, kPX, 0, 0, 0},
    {"Ingredient", "LearnNextEffect", kWrite, kPX, 0, 0, 0},
    {"Keyword", "SendStoryEvent", kWrite, 0, 0, 0, 0},
    {"Keyword", "SendStoryEventAndWait", kWrite, 0, 0, 0, 0},
    {"LeveledActor", "AddForm", kWrite, kPX, 0, 0, 0},
    {"LeveledActor", "GetNthCount", kOther, 0, 0, 0, 0},
    {"LeveledActor", "GetNthForm", kOther, 0, 0, 0, 0},
    {"LeveledActor", "GetNthLevel", kOther, 0, 0, 0, 0},
    {"LeveledActor", "GetNumForms", kOther, 0, 0, 0, 0},
    {"LeveledActor", "Revert", kWrite, kPX, 0, 0, 0},
    {"LeveledActor", "SetNthCount", kOther, 0, 0, 0, 0},
    {"LeveledActor", "SetNthLevel", kOther, 0, 0, 0, 0},
    {"LeveledItem", "AddForm", kWrite, kPX, 0, 0, 0},
    {"LeveledItem", "GetNthCount", kOther, 0, 0, 0, 0},
    {"LeveledItem", "GetNthForm", kOther, 0, 0, 0, 0},
    {"LeveledItem", "GetNthLevel", kOther, 0, 0, 0, 0},
    {"LeveledItem", "GetNumForms", kOther, 0, 0, 0, 0},
    {"LeveledItem", "Revert", kWrite, kPX, 0, 0, 0},
    {"LeveledItem", "SetNthCount", kOther, 0, 0, 0, 0},
    {"LeveledItem", "SetNthLevel", kOther, 0, 0, 0, 0},
    {"Light", "GetWarmthRating", kRead, 0, 0, 0, 0},
    {"Location", "GetKeywordData", kRead, kPS, 0, 0, 0},
    {"Location", "GetRefTypeAliveCount", kRead, 0, 0, pKill|pFunctor, 0},
    {"Location", "GetRefTypeDeadCount", kRead, 0, 0, pKill|pFunctor, 0},
    {"Location", "HasCommonParent", kRead, 0, 0, 0, 0},
    {"Location", "HasRefType", kRead, kPS, 0, pKill|pFunctor|pQuest, 0},
    {"Location", "IsChild", kRead, 0, 0, 0, 0},
    {"Location", "IsCleared", kRead, 0, 0, 0, 0},
    {"Location", "IsLoaded", kRead, 0, 0, pTeleport, 0},
    {"Location", "SetCleared", kWrite, kPX, 0, 0, 0},
    {"Location", "SetKeywordData", kWrite, kPX, tKeywordData, 0, 0},
    {"LocationAlias", "Clear", kOther, kPX, 0, 0, oVanilla},
    {"LocationAlias", "ForceLocationTo", kOther, kPX, 0, 0, oVanilla},
    {"LocationAlias", "GetLocation", kPureKind, 0, 0, 0, 0},
    {"MagicEffect", "GetAssociatedSkill", kRead, 0, 0, 0, 0},
    {"Math", "Ceiling", kPureKind, 0, 0, 0, 0},
    {"Math", "DegreesToRadians", kPureKind, 0, 0, 0, 0},
    {"Math", "Floor", kPureKind, 0, 0, 0, 0},
    {"Math", "RadiansToDegrees", kPureKind, 0, 0, 0, 0},
    {"Math", "abs", kPureKind, 0, 0, 0, 0},
    {"Math", "acos", kPureKind, 0, 0, 0, 0},
    {"Math", "asin", kPureKind, 0, 0, 0, 0},
    {"Math", "atan", kPureKind, 0, 0, 0, 0},
    {"Math", "cos", kPureKind, 0, 0, 0, 0},
    {"Math", "pow", kPureKind, 0, 0, 0, 0},
    {"Math", "sin", kPureKind, 0, 0, 0, 0},
    {"Math", "sqrt", kPureKind, 0, 0, 0, 0},
    {"Math", "tan", kPureKind, 0, 0, 0, 0},
    {"Message", "ResetHelpMessage", kWrite, kPX, 0, 0, 0},
    {"Message", "Show", kWrite, kPX, tMessage, 0, 0},
    {"Message", "ShowAsHelpMessage", kWrite, kPX, 0, 0, 0},
    {"MiscUtil", "SetFreeCameraState", kOther, 0, 0, 0, 0},
    {"MiscUtil", "ToggleFreeCamera", kOther, 0, 0, 0, 0},
    {"MusicType", "Add", kWrite, kPX, 0, 0, 0},
    {"MusicType", "Remove", kWrite, kPX, 0, 0, 0},
    {"ObjectReference", "AddDependentAnimatedObjectReference", kWrite, 0, 0, 0, 0},
    {"ObjectReference", "AddToMap", kWrite, kPX, 0, 0, 0},
    {"ObjectReference", "ApplyHavokImpulse", kWrite, 0, 0, 0, 0},
    {"ObjectReference", "BlockActivation", kWrite, 0, 0, 0, 0},
    {"ObjectReference", "CalculateEncounterLevel", kRead, 0, 0, 0, 0},
    {"ObjectReference", "CanFastTravelToMarker", kRead, 0, 0, 0, 0},
    {"ObjectReference", "CreateDetectionEvent", kWrite, kPX, tSelf, 0, 0},
    {"ObjectReference", "DamageObject", kWrite, 0, 0, 0, 0},
    {"ObjectReference", "Delete", kWrite, kPX, tQueueSelf, 0, oFunctor},
    {"ObjectReference", "DisableNoWait", kOther, 0, 0, 0, oFunctor|oVanilla},
    {"ObjectReference", "DropObject", kWrite, 0, 0, 0, 0},
    {"ObjectReference", "EnableFastTravel", kWrite, kPX, 0, 0, 0},
    {"ObjectReference", "EnableNoWait", kOther, 0, 0, 0, oFunctor|oVanilla},
    {"ObjectReference", "ForceAddRagdollToWorld", kWrite, 0, 0, 0, 0},
    {"ObjectReference", "ForceRemoveRagdollFromWorld", kWrite, 0, 0, 0, 0},
    {"ObjectReference", "GetActorOwner", kRead, 0, 0, 0, 0},
    {"ObjectReference", "GetAllItemsCount", kRead, kPS, 0, pKill, 0},
    {"ObjectReference", "GetAngleX", kRead, 0, 0, pTeleport, 0},
    {"ObjectReference", "GetAngleY", kRead, 0, 0, pTeleport, 0},
    {"ObjectReference", "GetAngleZ", kRead, 0, 0, pSelf|pTeleport, 0},
    {"ObjectReference", "GetAnimationVariableBool", kRead, 0, tSelf3D, 0, 0},
    {"ObjectReference", "GetAnimationVariableFloat", kRead, 0, tSelf3D, 0, 0},
    {"ObjectReference", "GetAnimationVariableInt", kRead, 0, tSelf3D, 0, 0},
    {"ObjectReference", "GetBaseObject", kRead, 0, 0, 0, 0},
    {"ObjectReference", "GetCurrentDestructionStage", kRead, 0, 0, 0, 0},
    {"ObjectReference", "GetCurrentLocation", kRead, 0, tRefCell, pTeleport, 0},
    {"ObjectReference", "GetCurrentScene", kRead, kExtra, 0, pKill|pQuest, 0},
    {"ObjectReference", "GetDistance", kRead, 0, tDistance, pSelf|pArg0|pTeleport, 0},
    {"ObjectReference", "GetEditorLocation", kRead, 0, tEditorLoc, pSelf, 0},
    {"ObjectReference", "GetFactionOwner", kRead, 0, 0, 0, 0},
    {"ObjectReference", "GetHeadingAngle", kRead, 0, tDistance, pSelf|pArg0|pTeleport, 0},
    {"ObjectReference", "GetItemCount", kRead, kPS, 0, 0, 0},
    {"ObjectReference", "GetItemHealthPercent", kRead, kExtra, 0, 0, 0},
    {"ObjectReference", "GetKey", kRead, 0, 0, 0, 0},
    {"ObjectReference", "GetLinkedRef", kRead, 0, 0, 0, 0},
    {"ObjectReference", "GetLockLevel", kRead, 0, 0, 0, 0},
    {"ObjectReference", "GetNthLinkedRef", kRead, 0, 0, 0, 0},
    {"ObjectReference", "GetOpenState", kRead, 0, tSelf, pSelf, 0},
    {"ObjectReference", "GetParentCell", kRead, 0, 0, pTeleport, 0},
    {"ObjectReference", "GetPositionX", kRead, 0, 0, pSelf|pTeleport, 0},
    {"ObjectReference", "GetPositionY", kRead, 0, 0, pSelf|pTeleport, 0},
    {"ObjectReference", "GetPositionZ", kRead, 0, 0, pSelf|pTeleport, 0},
    {"ObjectReference", "GetScale", kRead, 0, 0, 0, 0},
    {"ObjectReference", "GetTriggerObjectCount", kRead, 0, 0, 0, 0},
    {"ObjectReference", "GetVoiceType", kRead, 0, 0, 0, 0},
    {"ObjectReference", "GetWorldSpace", kRead, 0, 0, 0, 0},
    {"ObjectReference", "HasEffectKeyword", kRead, 0, 0, pSpell, 0},
    {"ObjectReference", "HasNode", kRead, kProc, tSelf3D, pSelf, 0},
    {"ObjectReference", "HasRefType", kRead, 0, 0, 0, 0},
    {"ObjectReference", "IgnoreFriendlyHits", kWrite, kPX, tSelf, 0, 0},
    {"ObjectReference", "Is3DLoaded", kRead, 0, 0, 0, 0},
    {"ObjectReference", "IsActivateChild", kRead, 0, 0, 0, 0},
    {"ObjectReference", "IsActivationBlocked", kRead, 0, 0, 0, 0},
    {"ObjectReference", "IsContainerEmpty", kRead, kPS, 0, pKill, 0},
    {"ObjectReference", "IsDeleted", kRead, 0, 0, 0, 0},
    {"ObjectReference", "IsDisabled", kRead, 0, 0, 0, 0},
    {"ObjectReference", "IsFurnitureInUse", kRead, 0, 0, 0, 0},
    {"ObjectReference", "IsFurnitureMarkerInUse", kRead, 0, 0, 0, 0},
    {"ObjectReference", "IsIgnoringFriendlyHits", kRead, 0, 0, 0, 0},
    {"ObjectReference", "IsInDialogueWithPlayer", kRead, 0, 0, 0, 0},
    {"ObjectReference", "IsLockBroken", kRead, 0, tLockBroken, pPerk|pPlayer, 0},
    {"ObjectReference", "IsLocked", kRead, 0, 0, 0, 0},
    {"ObjectReference", "IsMapMarkerVisible", kRead, 0, 0, 0, 0},
    {"ObjectReference", "Lock", kWrite, kPX, tLock, 0, 0},
    {"ObjectReference", "MoveTo", kWrite, 0, 0, pSelf|pArg0|pTeleport, 0},
    {"ObjectReference", "MoveToInteractionLocation", kWrite, 0, tArg03D, pArg0|pTeleport, 0},
    {"ObjectReference", "MoveToMyEditorLocation", kWrite, 0, 0, pSelf|pTeleport, 0},
    {"ObjectReference", "MoveToNode", kWrite, kProc, tArg03D, pArg0, 0},
    {"ObjectReference", "PlayGamebryoAnimation", kWrite, kPX, tSelf, 0, 0},
    {"ObjectReference", "PlayTerrainEffect", kWrite, 0, tQueueSelf, 0, 0},
    {"ObjectReference", "ProcessTrapHit", kWrite, kPX, tTrapHit, 0, 0},
    {"ObjectReference", "PushActorAway", kWrite, 0, tQueueSelf, 0, 0},
    {"ObjectReference", "RemoveAllItems", kWrite, kPX, tRemoveAll, 0, 0},
    {"ObjectReference", "RemoveAllStolenItems", kWrite, kPX, tRemoveAll, 0, 0},
    {"ObjectReference", "RemoveDependentAnimatedObjectReference", kWrite, 0, tDependent, 0, 0},
    {"ObjectReference", "RemoveItem", kWrite, 0, 0, pSelf, 0},
    {"ObjectReference", "Reset", kWrite, 0, 0, 0, 0},
    {"ObjectReference", "SetActorCause", kWrite, kPX, 0, 0, 0},
    {"ObjectReference", "SetActorOwner", kWrite, kPX, tNpc0, 0, 0},
    {"ObjectReference", "SetAngle", kWrite, 0, 0, pSelf|pTeleport, 0},
    {"ObjectReference", "SetAnimationVariableBool", kWrite, 0, tSelf, 0, 0},
    {"ObjectReference", "SetAnimationVariableFloat", kWrite, 0, tSelf3D, 0, 0},
    {"ObjectReference", "SetAnimationVariableInt", kWrite, 0, tSelf, 0, 0},
    {"ObjectReference", "SetDestroyed", kWrite, kPX, tSelf, 0, 0},
    {"ObjectReference", "SetFactionOwner", kWrite, kPX, tFaction0, 0, 0},
    {"ObjectReference", "SetLockLevel", kWrite, kPX, tLockLevel, 0, 0},
    {"ObjectReference", "SetMotionType", kWrite, 0, 0, pSelf, 0},
    {"ObjectReference", "SetNoFavorAllowed", kWrite, kPX, tNone, 0, 0},
    {"ObjectReference", "SetPosition", kWrite, 0, 0, pSelf|pTeleport, 0},
    {"ObjectReference", "SetScale", kWrite, 0, 0, 0, 0},
    {"ObjectReference", "TetherToHorse", kWrite, 0, 0, 0, 0},
    {"ObjectReference", "WaitForAnimationEvent", kNeutral, kReg, 0, 0, 0},
    {"Package", "GetOwningQuest", kRead, 0, 0, 0, 0},
    {"Package", "GetTemplate", kRead, 0, 0, 0, 0},
    {"Potion", "IsHostile", kRead, 0, 0, 0, 0},
    {"Quest", "CompleteAllObjectives", kWrite, kPX, tQuestSinks, 0, 0},
    {"Quest", "CompleteQuest", kWrite, kPX, tQuestSinks, 0, 0},
    {"Quest", "FailAllObjectives", kWrite, kPX, tQuestSinks, 0, 0},
    {"Quest", "GetAlias", kRead, 0, 0, 0, 0},
    {"Quest", "GetCurrentStageID", kRead, 0, 0, pQuest, 0},
    {"Quest", "IsActive", kRead, 0, 0, pQuest, 0},
    {"Quest", "IsCompleted", kRead, 0, 0, pQuest, 0},
    {"Quest", "IsObjectiveCompleted", kRead, 0, 0, pQuest, 0},
    {"Quest", "IsObjectiveDisplayed", kRead, 0, 0, pQuest, 0},
    {"Quest", "IsObjectiveFailed", kRead, 0, 0, pQuest, 0},
    {"Quest", "IsRunning", kRead, 0, tQuestClean, pQuest, 0},
    {"Quest", "IsStageDone", kRead, 0, 0, pQuest, 0},
    {"Quest", "IsStarting", kRead, 0, 0, pQuest, 0},
    {"Quest", "IsStopped", kRead, 0, 0, pQuest, 0},
    {"Quest", "IsStopping", kRead, 0, tQuestClean, pQuest, 0},
    {"Quest", "Reset", kOther, 0, 0, 0, oQuest},
    {"Quest", "SetActive", kWrite, kPX, 0, 0, 0},
    {"Quest", "SetObjectiveCompleted", kWrite, kPX, tQuestSinks, 0, 0},
    {"Quest", "SetObjectiveDisplayed", kWrite, kPX, tQuestSinks, 0, 0},
    {"Quest", "SetObjectiveFailed", kWrite, kPX, tQuestSinks, 0, 0},
    {"Quest", "Stop", kWrite, kPX, 0, 0, oQuest},
    {"Quest", "UpdateCurrentInstanceGlobal", kWrite, kPX, 0, pQuest, 0},
    {"ReferenceAlias", "Clear", kOther, 0, 0, 0, 0},
    {"ReferenceAlias", "ForceRefTo", kOther, 0, 0, 0, 0},
    {"ReferenceAlias", "GetReference", kPureKind, 0, 0, 0, 0},
    {"Scene", "GetOwningQuest", kRead, 0, 0, 0, 0},
    {"Scene", "IsActionComplete", kRead, 0, 0, 0, 0},
    {"Scene", "IsPlaying", kRead, 0, 0, 0, 0},
    {"Scene", "Start", kWrite, 0, 0, pQuest, 0},
    {"ShaderParticleGeometry", "Remove", kWrite, kProc, 0, 0, 0},
    {"Sound", "SetInstanceVolume", kWrite, 0, 0, 0, 0},
    {"Sound", "StopInstance", kWrite, 0, 0, 0, 0},
    {"SoundCategory", "Mute", kWrite, kPX, tSoundCat, 0, 0},
    {"SoundCategory", "Pause", kWrite, kPX, tSoundCat, 0, 0},
    {"SoundCategory", "SetFrequency", kWrite, kPX, 0, 0, 0},
    {"SoundCategory", "SetVolume", kWrite, kPX, 0, 0, 0},
    {"SoundCategory", "UnMute", kWrite, kPX, tSoundCat, 0, 0},
    {"SoundCategory", "UnPause", kWrite, kPX, tSoundCat, 0, 0},
    {"Spell", "IsHostile", kRead, 0, 0, 0, 0},
    {"Spell", "Preload", kWrite, kPX, 0, 0, 0},
    {"Topic", "Add", kWrite, 0, 0, 0, 0},
    {"TopicInfo", "GetOwningQuest", kRead, 0, 0, 0, 0},
    {"UI", "CloseCustomMenu", kOther, 0, 0, 0, 0},
    {"UI", "OpenCustomMenu", kOther, 0, 0, 0, 0},
    {"Utility", "GetCurrentGameTime", kRead, 0, 0, 0, 0},
    {"Utility", "GetCurrentRealTime", kRead, 0, 0, 0, 0},
    {"Utility", "IsInMenuMode", kRead, 0, 0, 0, 0},
    {"Utility", "RandomFloat", kRead, 0, 0, 0, 0},
    {"Utility", "RandomInt", kRead, 0, 0, 0, 0},
    {"Utility", "SetINIBool", kWrite, 0, 0, 0, 0},
    {"Utility", "SetINIFloat", kWrite, 0, 0, 0, 0},
    {"Utility", "SetINIInt", kWrite, 0, 0, 0, 0},
    {"Utility", "Wait", kNeutral, 0, tWaitPos, 0, 0},
    {"Utility", "WaitGameTime", kNeutral, 0, tWaitPos, 0, 0},
    {"Utility", "WaitMenuMode", kNeutral, 0, tWaitPos, 0, 0},
    {"VisualEffect", "Stop", kWrite, 0, 0, 0, 0},
    {"Weapon", "Fire", kWrite, 0, tQueue, 0, 0},
    {"Weather", "FindWeather", kRead, 0, 0, pWeather|pTeleport, 0},
    {"Weather", "ForceActive", kWrite, 0, 0, 0, 0},
    {"Weather", "GetClassification", kRead, 0, 0, 0, 0},
    {"Weather", "GetCurrentWeather", kRead, 0, 0, pWeather|pTeleport, 0},
    {"Weather", "GetCurrentWeatherTransition", kRead, 0, 0, pWeather|pTeleport, 0},
    {"Weather", "GetOutgoingWeather", kRead, 0, 0, pWeather|pTeleport, 0},
    {"Weather", "GetSkyMode", kRead, 0, 0, pTeleport, 0},
    {"Weather", "ReleaseOverride", kWrite, kPX, 0, pWeather, 0},
    {"Weather", "SetActive", kWrite, kPX, tSky, 0, 0},
};
// Open addressing, written only before g_ready; about 540 natives marked (every table, 10 Dec), so 2048 slots keep the
// probe short and never full (a full table would loop for ever in AddKind: the pvm-23 startup hang at 512 slots).
KindSlot g_kinds[2048];
size_t KindHash(uintptr_t fn) { return (fn >> 4) * 0x9E3779B97F4A7C15ull >> 53; }
void AddKind(const KindSlot& k) {
    for (size_t i = KindHash(k.fn);; i = (i + 1) & 2047)
        if (!g_kinds[i].fn || g_kinds[i].fn == k.fn) return void(g_kinds[i] = k);
}
KindSlot KindOf(uintptr_t fn) {
    for (size_t i = KindHash(fn); g_kinds[i].fn; i = (i + 1) & 2047)
        if (g_kinds[i].fn == fn) return g_kinds[i];
    return {fn, kOther, 0, 0, 0, 0};
}
// VM::Update (01444210) holds the freeze lock vm+0x9384 across its message and resume slices, which run only while the
// VM runs (vm+0x939C 0) and no freeze is asked (vm+0xA0's slot 1), the two tests IsCompletelyFrozen 01444A20 also
// makes. 0: not held by another thread. 1: held while a save freezes or thaws the VM (freeze bookkeeping and stack
// freezes 0144DDB0, no natives). 2: the update runs on another thread beside this tasklet call (overlap).
int UpdateBeside() {
    const LONG owner = Read<LONG>(g_vm + 0x9384);
    if (!owner || owner == static_cast<LONG>(GetCurrentThreadId())) return 0;
    const uintptr_t freeze = Read<uintptr_t>(g_vm + 0xA0);
    return Read<int32_t>(g_vm + 0x939C) != 0 ||
                   reinterpret_cast<bool (*)(uintptr_t)>(Read<uintptr_t>(Read<uintptr_t>(freeze) + 8))(freeze)
               ? 1
               : 2;
}
void Unmark() {
    for (const KindSlot& k : g_kinds)
        if (k.fn && k.kind != kPureKind && k.kind != kOther) *reinterpret_cast<volatile uint8_t*>(k.fn + 0x41) = 0;
}
void Stop(const char* why) {
    if (InterlockedExchange(&g_stopped, 1)) return;
    Unmark();
    Line("%s; PIN marks off for the session", why);
}

// The order ledger: a script's own read must see its own earlier write. Many writers only post their work (the task
// queue 006595D0, functors, the story teller, the player's teleport request), which the main thread applies after
// the section; in vanilla the script's next call waits for the next frame's message slice and sees it. So once a
// stack runs a native that may write (any native but kRows' reads, neutral rows and kPureKind) it is marked
// until the posted work is applied, and its PIN-marked reads and writes queue meanwhile, as in vanilla. NativeCall
// marks it when the native runs, whichever way it got there (inline, queued for the object's lock or the callable
// test, suspended in the slice, a loaded save's re-queued stack).
// Entries are keyed by Stack* (rbx at 0144E988); a slot whose mark expired is free. A reused Stack* meets at most an
// old mark: one extra queued call. Reads of another script's pending write stay one frame early, as an order vanilla
// also gives two scripts.
struct LedgerMark { uintptr_t stack; LONG until; };
LedgerMark g_ledger[16384];
SRWLOCK g_ledgerLock = SRWLOCK_INIT;
// The stack's mark is raised to until (0: only read); returns whether it was marked before. A full probe window
// stops PIN's marks (fail safe: every call queues as in vanilla).
bool Ledger(uintptr_t stack, LONG until) {
    const LONG epoch = g_epoch;
    const size_t h = static_cast<size_t>((stack >> 4) * 0x9E3779B97F4A7C15ull >> 50);
    AcquireSRWLockExclusive(&g_ledgerLock);
    LedgerMark* at = nullptr;
    LedgerMark* free = nullptr;
    for (size_t i = 0; i < 16 && !at; ++i) {
        LedgerMark& m = g_ledger[(h + i) & 16383];
        if (m.stack == stack) at = &m;
        else if (!free && (!m.stack || m.until < epoch)) free = &m;
    }
    const bool marked = at && at->until >= epoch;
    if (at && until > at->until) at->until = until;
    else if (!at && until && free) *free = {stack, until};
    ReleaseSRWLockExclusive(&g_ledgerLock);
    if (until && !at && !free) return Stop("order ledger full"), true;
    return marked;
}

// AttemptFunctionCall's call of the function itself (0144EAF6, call [rax+0x78], IFunction::Call), on every path a
// native runs: inline on a tasklet, the message slice, and a call the slice suspended and the resume share runs later
// (0144F8A0). A native that may write marks its stack: inline in the section for this epoch (Job_Post_process applies
// it before the next), anywhere else through the next epoch. A kPX or kPS native runs under PIN's lock, on every path;
// the lock is outermost (taken before any engine lock the native takes) and a thread already holding it does not take
// it again, so it cannot deadlock.
// --- work pending for the main thread ---------------------------------------------------------------------------
// The epoch through which work posted now stays unapplied: posted in the section, Job_Post_process applies it this
// frame; anywhere else, by the next section's end at the latest.
// g_inSection first: RoundsJob raises g_epoch before it sets g_inSection, so a read at the section's start gets the new
// epoch (late, safe), never the old one with the section's 0.
LONG Until() {
    const bool in = g_inSection;
    return g_epoch + !in;
}
void Raise(volatile LONG* at, LONG until) {
    for (LONG v = *at; v < until && InterlockedCompareExchange(at, until, v) != v; v = *at) {}
}
volatile LONG g_typeUntil[128] = {}, g_postUntil[2] = {}, g_pendFull = 0;  // by task type, by Post bit, set overflow
// The objects task-queue packets name (the qword at +8 or +0x10: the reference or actor most tasks carry; a handle
// there is a small number and never matches), with the epoch through which their task is pending.
struct PendMark { uintptr_t p; LONG until; };
PendMark g_pend[4096];
SRWLOCK g_pendLock = SRWLOCK_INIT;
size_t PendHash(uintptr_t p) { return static_cast<size_t>((p >> 4) * 0x9E3779B97F4A7C15ull >> 52); }
void PendAdd(uintptr_t p, LONG until) {
    const LONG epoch = g_epoch;
    AcquireSRWLockExclusive(&g_pendLock);
    PendMark* at = nullptr;
    PendMark* free = nullptr;
    for (size_t i = 0; i < 16 && !at; ++i) {
        PendMark& m = g_pend[(PendHash(p) + i) & 4095];
        if (m.p == p) at = &m;
        else if (!free && (!m.p || m.until < epoch)) free = &m;
    }
    if (at) at->until = until > at->until ? until : at->until;
    else if (free) *free = {p, until};
    ReleaseSRWLockExclusive(&g_pendLock);
    if (!at && !free) Raise(&g_pendFull, until);  // fail safe: every object counts as pending
}
bool Pending(uintptr_t p) {
    const LONG epoch = g_epoch;
    if (!p || g_pendFull >= epoch) return p != 0;
    AcquireSRWLockShared(&g_pendLock);
    bool r = false;
    for (size_t i = 0; i < 16 && !r; ++i) {
        const PendMark& m = g_pend[(PendHash(p) + i) & 4095];
        r = m.p == p && m.until >= epoch;
    }
    ReleaseSRWLockShared(&g_pendLock);
    return r;
}
// TaskQueueInterface's push of every queued task (006595D0 > 00659699: mov rax,[rcx]; mov rdx,rsi; call [rax+8]); a
// call site inside the shared push, so another plugin's hook of 006595D0's entry still chains.
bool g_pushHooked = false;
char Push(uintptr_t q, uintptr_t packet) {
    if (g_ready) {
        const LONG until = Until();
        Raise(&g_typeUntil[Read<uint32_t>(packet) & 127], until);
        for (uintptr_t at = 8; at <= 0x10; at += 8)
            if (const uintptr_t p = Read<uintptr_t>(packet + at); p > 0xFFFFFFFF && !(p & 7)) PendAdd(p, until);
    }
    return reinterpret_cast<char (*)(uintptr_t, uintptr_t)>(Read<uintptr_t>(Read<uintptr_t>(q) + 8))(q, packet);
}

using Call = int (*)(uintptr_t, uintptr_t*, void*, void*, uint8_t);
SRWLOCK g_pinLock = SRWLOCK_INIT;
thread_local bool t_pinLock = false;
thread_local uintptr_t t_selfFn = 0, t_selfStack = 0, t_self = 0;  // the inline call Check passed, its self (kExtra)
void ReadLock(uintptr_t l) { reinterpret_cast<void (*)(uintptr_t)>(g_exe + 0xCC90C0)(l); }  // BSReadWriteLock, re-entrant
void ReadUnlock(uintptr_t l) { reinterpret_cast<void (*)(uintptr_t)>(g_exe + 0xCC9380)(l); }
int NativeCall(uintptr_t fn, uintptr_t* stack, void* logger, void* vm, uint8_t tasklet) {
    const Call call = reinterpret_cast<Call>(Read<uintptr_t>(Read<uintptr_t>(fn) + 0x78));
    uint8_t guard = 0;
    uintptr_t self = 0;
    if (g_ready && Read<uintptr_t>(Read<uintptr_t>(fn) + 0x98) != g_exe + 0x14796D0) {  // not a script function
        const KindSlot k = KindOf(fn);
        if (k.kind == kOther || k.kind == kWrite) Ledger(*stack, Until());
        for (int b = 0; b < 2; ++b)
            if (k.post >> b & 1) Raise(&g_postUntil[b], Until());
        guard = t_pinLock ? k.guard & ~(kPX | kPS) : k.guard;
        if (t_selfFn == fn && t_selfStack == *stack) self = t_self;
        t_selfFn = 0;
    }
    if (!guard) return call(fn, stack, logger, vm, tasklet);
    const bool pin = guard & (kPX | kPS);
    if (pin) t_pinLock = true, guard & kPX ? AcquireSRWLockExclusive(&g_pinLock) : AcquireSRWLockShared(&g_pinLock);
    const uintptr_t reg = guard & kReg ? Read<uintptr_t>(g_exe + 0x31AFBA8) : 0,
                    proc = guard & kProc ? Read<uintptr_t>(g_exe + 0x20F69B0) : 0,
                    extra = guard & kExtra && self ? self + (Read<uint8_t>(self + 0x1A) == 0x3C ? 0x48 : 0x70) + 0x18 : 0;
    if (guard & kHigh) ReadLock(g_exe + 0x319C2B0);
    if (reg) Lock(reg + 0x10);
    if (proc) Lock(proc + 0x100), Lock(proc + 0x120);
    if (extra) ReadLock(extra);
    const int r = call(fn, stack, logger, vm, tasklet);
    if (extra) ReadUnlock(extra);
    if (proc) Unlock(proc + 0x120), Unlock(proc + 0x100);
    if (reg) Unlock(reg + 0x10);
    if (guard & kHigh) ReadUnlock(g_exe + 0x319C2B0);
    if (pin) guard & kPX ? ReleaseSRWLockExclusive(&g_pinLock) : ReleaseSRWLockShared(&g_pinLock), t_pinLock = false;
    return r;
}
// 0144EAF2 lea rdx,[rbp-0x80] (the stack's smart pointer) and 0144EAF6 call [rax+0x78] become a call to a stub that
// repeats the lea and jumps to NativeCall (the fifth argument stays at [rsp+0x28]); two nops pad to 0144EAF9.
// Patched at plugin load, before any script runs (the 7 bytes span two qwords).
// A call site's n game bytes (from rva) become a call to a stub that runs the pre bytes and jumps to fn, then nops.
// Patched at plugin load, before any game thread runs them (the bytes may span two qwords).
bool CallSite(uint32_t rva, const char* game, size_t n, const char* pre, size_t preN, void* fn) {
    uint8_t* c = reinterpret_cast<uint8_t*>(g_exe + rva);
    uint8_t* stub;
    if (memcmp(c, game, n) || !(stub = Stub())) return false;
    memcpy(stub, pre, preN);
    AbsJump(stub + preN, reinterpret_cast<uintptr_t>(fn));
    uint8_t p[16];
    memset(p, 0x90, n);
    p[0] = 0xE8;
    const int32_t rel = static_cast<int32_t>(stub - (c + 5));
    memcpy(p + 1, &rel, 4);
    DWORD old;
    VirtualProtect(c, n, PAGE_EXECUTE_READWRITE, &old);
    memcpy(c, p, n);
    VirtualProtect(c, n, old, &old);
    FlushInstructionCache(GetCurrentProcess(), c, n);
    Own(reinterpret_cast<uintptr_t>(c), n);
    return true;
}
bool HookNativeCall() {
    return CallSite(0x144EAF2, "\x48\x8D\x55\x80\xFF\x50\x78", 7, "\x48\x8D\x55\x80", 4, reinterpret_cast<void*>(&NativeCall));
}
bool g_callHooked = false;

// A script object's form: a form's handle holds its form ID in the low 32 bits and 0 in the top 16 (GetObjectForHandle
// 009A20A0); TESDataHandler::GetForm 001E01A0 looks it up under the form map's read lock. 0 for anything else.
uintptr_t ObjectForm(uintptr_t object) {
    if (!object) return 0;
    const uint64_t h = Read<uint64_t>(object + 0x20);  // BSScript::Object handle
    return h >> 48 ? 0 : reinterpret_cast<uintptr_t (*)(uint32_t)>(g_exe + 0x1E01A0)(static_cast<uint32_t>(h));
}
// A Variable holding an object (raw type an ObjectTypeInfo, not an array): its Object; else 0.
uintptr_t VarObject(uintptr_t var) {
    const uintptr_t t = Read<uintptr_t>(var);
    return t >= 16 && !(t & 1) ? Read<uintptr_t>(var + 8) : 0;
}
// Arg 0 names an actor value of an actor self (not InventoryWeight 0x1F or DamageResist 0x27): the value, else -1.
int AvArg(uintptr_t args, uintptr_t self) {
    const char* name = Read<uintptr_t>(args) == 2 ? Read<const char*>(args + 8) : nullptr;  // a string Variable
    if (!name || !self || Read<uint8_t>(self + 0x1A) != 0x3E) return -1;
    const int av = reinterpret_cast<int (*)(const char*)>(g_exe + 0x43BEA0)(name);  // LookupActorValueByName, 0xA4: none
    return av < 0 || av >= 0xA4 || av == 0x1F || av == 0x27 ? -1 : av;
}
uint32_t AvFlags(int av) { return Read<uint32_t>(Read<uintptr_t>(Read<uintptr_t>(g_exe + 0x20F6310) + 8 + av * 8) + 0x60); }
// The actor's cache entries for av are clean or absent, so the getters store nothing.
bool AvClean(uintptr_t self, int av, uint8_t t) {  // t: tAvCur, tAvMax or tAvPct
    const uintptr_t process = Read<uintptr_t>(self + 0xB8 + 0x40);  // the actor's ActorValueOwner +0x40, as 006B2230
    const uintptr_t caches = process ? Read<uintptr_t>(process + 0x50) : 0;
    if (!caches) return true;  // no caches: the getters compute and store nothing
    const uint32_t flags = AvFlags(av);
    const auto stale = [&](int bit, uintptr_t index, uintptr_t at) {  // index table, entry array at caches+at
        if (!(flags >> bit & 1)) return false;
        const int32_t i = Read<int32_t>(g_exe + index + av * 4);
        const uintptr_t entries = Read<uintptr_t>(caches + at);
        return i < 0 || !entries || Read<uint8_t>(entries + static_cast<uintptr_t>(i) * 8 + 4) != 0;
    };
    return !(t != tAvMax && stale(18, 0x319B0E0, 0x30)) && !(t != tAvCur && stale(19, 0x319B370, 0x48));
}

// A BSTEventSource (sinks: data +0, count +0x10; pending registrations +0x18, +0x28; its spinlock +0x48) with a sink
// beyond the engine's own (a vtable outside SkyrimSE.exe: SKSE plugins' sinks, which may assume the main thread).
uintptr_t g_imageEnd = 0;
bool Foreign(uintptr_t src) {
    if (!src) return true;
    Lock(src + 0x48);
    bool f = false;
    for (uintptr_t a = 0; a <= 0x18 && !f; a += 0x18) {
        const uintptr_t d = Read<uintptr_t>(src + a);
        for (uint32_t i = 0, n = d ? Read<uint32_t>(src + a + 0x10) : 0; i < n && !f; ++i) {
            const uintptr_t sink = Read<uintptr_t>(d + i * 8), vt = sink ? Read<uintptr_t>(sink) : 0;
            f = vt < g_exe || vt >= g_imageEnd;
        }
    }
    Unlock(src + 0x48);
    return f;
}

// The arguments come from AttemptFunctionCall's frame at the callable test (rbp as set at 0144E380): the self object at
// rbp-0xC0, the argument array (Variables of 0x10 bytes) at rbp-0x60 with its count at rbp-0x50, as 01461D00 reads
// them next. Anything not positively identified queues. Batch 2d's tests (PLAN-2d.md cites each): ShouldUseTaskQueue 006D1EE0 (reads a mode, its own TLS and a mask; a tasklet
// may call it), a plain reference (as GetDistance's), Is3DLoaded's own test (00A2D550: Get3D, vfunc +0x380, non-null), the
// player's form ID 0x14, a bool Variable (type 5, value qword at +8, 009F8180), the owner types NPC_ 0x2B and FACT 0x0B.
uintptr_t g_player = 0;  // PlayerCharacter, looked up once at install
bool TestOk(uint8_t t, uintptr_t rbp) {
    const auto queues = [] { return reinterpret_cast<bool (*)()>(g_exe + 0x6D1EE0)(); };
    if (t == tQueue) return queues();
    const uintptr_t args = Read<uintptr_t>(rbp - 0x60);
    const uint32_t n = args ? Read<uint32_t>(rbp - 0x50) : 0;
    const uintptr_t self = ObjectForm(Read<uintptr_t>(rbp - 0xC0));
    const auto type = [](uintptr_t f) { return f ? Read<uint8_t>(f + 0x1A) : uint8_t(0); };
    const auto plain = [&](uintptr_t f) { return type(f) == 0x3D || type(f) == 0x3E; };
    const uintptr_t vt0 = n ? Read<uintptr_t>(args) : 1;  // arg 0's raw type; 1: no argument
    const auto arg0 = [&] { return n ? ObjectForm(VarObject(args)) : 0; };  // a form lookup under the map's lock
    const bool actor = type(self) == 0x3E, npc = actor && Read<uint32_t>(self + 0x14) != 0x14;
    // Event sources (TESTS-1.md): ScriptEventSourceHolder 001D5230 (+0x478 equip, +0x318 container changed, +0x10D8
    // unique ID, +0xD10, +0x630), Inventory 0023C2D0, SoulsTrapped 006C8AF0; each a magic static built at startup.
    const auto holder = [](uint32_t at) { return reinterpret_cast<uintptr_t (*)()>(g_exe + 0x1D5230)() + at; };
    const auto source = [](uint32_t rva) { return reinterpret_cast<uintptr_t (*)()>(g_exe + rva)(); };
    // BGSEntryPoint 0068CE60: does the actor have a perk entry of this kind (reads; TESTS-2.md)
    const auto perks = [](uintptr_t a, uint8_t e) { return reinterpret_cast<bool (*)(uintptr_t, uint8_t)>(g_exe + 0x68CE60)(a, e); };
    const uintptr_t pc = g_player;
    const auto get3D = [](uintptr_t r) {  // TESObjectREFR::Get3D2 002E5770 (vt+0x380): reads its own TLS and loadedData +0x68 > +0x68
        return r && reinterpret_cast<uintptr_t (*)(uintptr_t)>(Read<uintptr_t>(Read<uintptr_t>(r) + 0x380))(r) != 0;
    };
    switch (t) {
    case tQueueSelf: return plain(self) && queues();
    case tSelf: return plain(self);
    case tArg0: return plain(arg0());
    case tArg0OrNone:  // None (type 0, or an object type with no object) means the player
        return vt0 == 0 || (vt0 >= 16 && !(vt0 & 1) && (!Read<uintptr_t>(args + 8) || plain(arg0())));
    case tNotPlayer: return npc;
    case tCombat: return npc && Read<uintptr_t>(self + 0x160);  // StopCombat's own test (009EB256)
    case t3D: return actor && reinterpret_cast<uintptr_t (*)(uintptr_t)>(Read<uintptr_t>(Read<uintptr_t>(self) + 0x380))(self);
    case tTrue0: return vt0 == 5 && Read<uint64_t>(args + 8) != 0;
    case tNpc0: return type(arg0()) == 0x2B;
    case tFaction0: return type(arg0()) == 0x0B;
    case tAvSet: {  // no cache flag (bits 18, 19) and no update callback 0319A460[av]
        const int av = n == 2 ? AvArg(args, self) : -1;
        return av >= 0 && !(AvFlags(av) >> 18 & 3) && !Read<uintptr_t>(g_exe + 0x319A460 + av * 8);
    }
    case tAlpha:  // an NPC (po3 Tweaks' first-person alpha fix, in some releases, walks the player's first-person 3D in
                  // Actor::SetAlpha 006C1AA5), no refraction extra (0015EBB0 on the list at +0x70), 0x36's cache clean
        return npc && !reinterpret_cast<uintptr_t (*)(uintptr_t)>(g_exe + 0x15EBB0)(self + 0x70) && AvClean(self, 0x36, tAvCur);
    case tOutfit: return type(self) == 0x2B && Read<uint32_t>(self + 0x14) >> 24 != 0xFF;  // not a temporary form
    case tShader: return type(self) == 0x55 && !Read<uintptr_t>(self + 0x160);  // no ambient sound (005CFB40)
    case tSky: {  // the Sky exists and has a current weather (+0x48), so SetWeather does not force one (0040E0C0)
        const uintptr_t sky = Read<uintptr_t>(g_exe + 0x31390E0);
        return sky && Read<uintptr_t>(sky + 0x48);
    }
    case tAvCur:
    case tAvMax:
    case tAvPct: {  // one AV name argument; the actor's cache entry for it clean or absent
        const int av = n == 1 ? AvArg(args, self) : -1;
        return av >= 0 && AvClean(self, av, t);
    }
    case tDistance: return n == 1 && plain(self) && plain(arg0());
    case tFalse0: return vt0 == 5 && Read<uint64_t>(args + 8) == 0;
    case tAvBase: return n == 1 && AvArg(args, self) >= 0;  // not DamageResist or InventoryWeight (computed on read)
    case tAvHealth: return actor && AvClean(self, 0x18, tAvCur);  // IsAllowedToFly reads Health's current value
    case tRefCell: {  // the player (pTeleport covers its move), or a cell whose loadedData has its encounter zone
        if (!plain(self)) return false;
        if (self == g_player) return true;
        const uintptr_t cell = Read<uintptr_t>(self + 0x60), ld = cell ? Read<uintptr_t>(cell + 0x130) : 0;
        return cell && (!ld || Read<uintptr_t>(ld + 0x160));
    }
    case tQuestClean:  // running, not stopping (flags +0xDC bits 0 and 7, 00A49A70), no promote task +0x248
        return type(self) == 0x4D && (Read<uint16_t>(self + 0xDC) & 0x81) == 1 && !Read<uintptr_t>(self + 0x248);
    case tHasSpell: {  // the player, or an NPC whose base has no leveled spells (no spell-cache build, 006EAF20)
        if (!npc) return actor;
        const uintptr_t base = Read<uintptr_t>(self + 0x40), sd = type(base) == 0x2B ? Read<uintptr_t>(base + 0xA8) : 0;
        return type(base) == 0x2B && (!sd || !Read<uint32_t>(sd + 0x1C));
    }
    case tTrapSoul:
        return actor && type(arg0()) == 0x3E && !Foreign(source(0x6C8AF0)) && !Foreign(holder(0x318)) &&
               !Foreign(holder(0x10D8)) && !Foreign(source(0x23C2D0));
    case tRemoveAll: {  // a non-actor reference; the target None or a non-actor reference
        const bool none = vt0 == 0 || (vt0 >= 16 && !(vt0 & 1) && !Read<uintptr_t>(args + 8));
        return type(self) == 0x3D && (none || type(arg0()) == 0x3D) && !Foreign(holder(0x318)) &&
               !Foreign(holder(0x10D8)) && !Foreign(holder(0xD10)) && !Foreign(holder(0x630)) && !Foreign(source(0x23C2D0));
    }
    case tFactionSelf: return type(self) == 0x0B;
    case tThird: {  // ThirdPersonState::Begin walks the player's 3D by name only while +0xA0 is null
        const uintptr_t cam = Read<uintptr_t>(g_exe + 0x30FD7F8), tps = cam ? Read<uintptr_t>(cam + 0x100) : 0;
        return tps && Read<uintptr_t>(tps + 0xA0);
    }
    case tFavor: return pc && AvClean(pc, 0x11, tAvCur);  // Speechcraft's cache clean (6B2230 rewrites a dirty one)
    case tBribe:
        return actor && pc && !perks(pc, 0x2E) && AvClean(self, 3, tAvCur) && AvClean(self, 0x11, tAvCur) && AvClean(pc, 0x11, tAvCur);
    case tRunning: return npc && !(Read<float>(self + 0x200) < 0.0f);  // equipped weight computed (006AB375)
    case tLockBroken: return pc && !perks(pc, 0x10);
    case tTeachWord: {  // no foreign WordLearned sink; every shout holding the word already in the player's base list
        const uintptr_t word = arg0(), dh = Read<uintptr_t>(g_exe + 0x20F6320);  // TESDataHandler
        const uintptr_t base = pc ? Read<uintptr_t>(pc + 0x40) : 0, sd = base ? Read<uintptr_t>(base + 0xA8) : 0;
        if (!word || !dh || Foreign(source(0x75C880))) return false;
        const uintptr_t shouts = Read<uintptr_t>(dh + 0xB38), known = sd ? Read<uintptr_t>(sd + 0x10) : 0;
        const uint32_t m = known ? Read<uint32_t>(sd + 0x20) : 0;
        for (uint32_t i = 0, c = shouts ? Read<uint32_t>(dh + 0xB48) : 0; i < c; ++i) {
            const uintptr_t sh = Read<uintptr_t>(shouts + i * 8);
            if (!sh || !reinterpret_cast<uintptr_t (*)(uintptr_t, uintptr_t)>(g_exe + 0x380F00)(sh, word)) continue;
            uint32_t j = 0;
            while (j < m && Read<uintptr_t>(known + j * 8) != sh) ++j;
            if (j == m) return false;  // AddShout 006C1740 would grow the base's shout array
        }
        return true;
    }
    case tUnlockWord: return arg0() && !Foreign(source(0x75C970)) && !Foreign(source(0x75C6A0));
    case tMessage: {  // a message box with a button condition queues (its conditions run on the player)
        if (!self) return false;
        if (!(Read<uint8_t>(self + 0x60) & 1)) return true;  // a notification: no buttons
        for (uintptr_t node = self + 0x50; node; node = Read<uintptr_t>(node + 8)) {
            const uintptr_t button = Read<uintptr_t>(node);
            if (!button) break;
            if (Read<uintptr_t>(button + 8)) return false;  // its TESCondition head
        }
        return true;
    }
    case tKill: {  // Kill, KillSilent: not bleeding out (lifeState 7) and no kill already pending (middleHigh +0x331)
        if (!actor || (Read<uint32_t>(self + 0xC8) & 0x1E00000) == 0xE00000) return false;
        const uintptr_t process = Read<uintptr_t>(self + 0xF8), mh = process ? Read<uintptr_t>(process + 8) : 0;
        return !mh || !Read<uint8_t>(mh + 0x331);
    }
    case tAshPile: {  // AttachAshPile: the base None (the default pile) or not a LeveledItem (no list walk, 009E7920)
        const bool none = vt0 == 0 || (vt0 >= 16 && !(vt0 & 1) && !Read<uintptr_t>(args + 8));
        const uintptr_t base = none ? 0 : arg0();
        return actor && n == 1 && (none || (base && type(base) != 0x35));
    }
    case tLock:  // Lock: abAsOwner false, task-queue mode (SetOpenState), no foreign TESLockChangedEvent sink
        return n == 2 && plain(self) && Read<uintptr_t>(args + 0x10) == 5 && !Read<uint64_t>(args + 0x18) && queues() &&
               !Foreign(holder(0x6E0));
    case tLockLevel: return n == 1 && plain(self) && !Foreign(holder(0x6E0));
    case tTrapHit:  // ProcessTrapHit: DoTrap (vt+0x2C0) is TESObjectREFR's empty 002E1E30, not Actor::DoTrap1 00677B70
        return self && Read<uintptr_t>(Read<uintptr_t>(self) + 0x2C0) == g_exe + 0x2E1E30;
    case tDependent: return plain(self) && type(arg0()) == 0x3D;  // no actor dependent: no ragdoll add (BA63C0)
    case tSelf3D: return plain(self) && get3D(self);
    case tArg03D: {
        const uintptr_t a = arg0();
        return plain(a) && get3D(a);
    }
    case tEditorLoc: {  // Actor: 006AB310 reads +0x140. A plain reference: 002ED660 on its parent cell +0x60
        if (actor) return true;
        const uintptr_t cell = type(self) == 0x3D ? Read<uintptr_t>(self + 0x60) : 0;
        if (!cell) return false;                              // the vt+0x4B8 path
        if (!(Read<uint8_t>(cell + 0x40) & 1)) return true;   // exterior: the position (pSelf covers a posted move)
        const uintptr_t ld = Read<uintptr_t>(cell + 0x130);   // interior: TESObjectCELL::GetLocation 002B5510
        return !ld || Read<uintptr_t>(ld + 0x160);
    }
    case tModReaction: {  // the reaction after the call is not 0, so 001EAA70 frees no entry
        const uintptr_t other = arg0();
        if (n != 2 || type(self) != 0x0B || type(other) != 0x0B || Read<uintptr_t>(args + 0x10) != 3) return false;
        int32_t r = Read<int32_t>(args + 0x18);
        for (uintptr_t node = self + 0x38; node; node = Read<uintptr_t>(node + 8)) {  // BSSimpleList at faction+0x30
            const uintptr_t item = Read<uintptr_t>(node);
            if (!item) break;
            if (Read<uintptr_t>(item) == other) { r += Read<int32_t>(item + 8); break; }
        }
        return r != 0;
    }
    case tSetReaction:  // the new reaction is not 0, so 001EA7D0 frees no entry
        return n == 2 && type(self) == 0x0B && type(arg0()) == 0x0B && Read<uintptr_t>(args + 0x10) == 3 &&
               Read<int32_t>(args + 0x18) != 0;
    case tKeywordData: {  // 00294F80 does not grow the array at +0xD0: an entry for the keyword, or the value 0
        const uintptr_t kw = arg0();
        if (n != 2 || type(self) != 0x68 || !kw || Read<uintptr_t>(args + 0x10) != 4) return false;
        if (Read<float>(args + 0x18) == 0.0f) return true;
        const uintptr_t d = Read<uintptr_t>(self + 0xD0);
        for (uint32_t i = 0, c = d ? Read<uint32_t>(self + 0xE0) : 0; i < c; ++i)
            if (Read<uintptr_t>(d + i * 0x10) == kw) return true;
        return false;
    }
    case tQuestSinks: return !Foreign(source(0x395280)) && !Foreign(source(0x3D8E00));  // ObjectiveState, QuestStatus
    case tWaitPos: return vt0 == 4 && Read<float>(args + 8) > 0.0f;  // a Float argument above 0
    case tSoundCat: return self && !(Read<uint8_t>(self + 0x38) & 1);  // not "mute when submerged" (main 0051C350)
    case tNotProj0: {  // Find*ReferenceOfType: the base not a Projectile (PROJ 0x33)
        const uintptr_t b = arg0();
        return b && type(b) != 0x33;  // PROJ (001B6C10 l.366)
    }
    case tCellOwner: {  // loadedData +0x130 with its encounter zone +0x160 set (it only goes from null to set)
        const uintptr_t ld = type(self) == 0x3C ? Read<uintptr_t>(self + 0x130) : 0;
        return ld && Read<uintptr_t>(ld + 0x160);
    }
    }
    return false;
}

// Pend's refusals (each fails safe: the call queues as in vanilla).
bool PendOk(uint16_t p, uintptr_t rbp) {
    const LONG e = g_epoch;
    const auto type = [e](int t) { return g_typeUntil[t] >= e; };
    if ((p & pKill && type(10)) || (p & pSpell && (type(0x5D) || type(0x5E))) || (p & pPerk && (type(0x58) || type(0x5F))) ||
        (p & pCombat && type(0x2A)) || (p & pKnock && type(0x0C)) || (p & pWeather && type(0x40)) ||
        (p & pModel && type(0x55)) || (p & pEffect && type(0x4E)) || (p & pQuest && g_postUntil[0] >= e) || (p & pFunctor && g_postUntil[1] >= e) ||
        (p & pTeleport && (!g_player || Read<uint8_t>(g_player + 0x68A))))  // the request's pending byte (00731331; 007304F0 tests it)
        return false;
    if ((p & pSelf && Pending(ObjectForm(Read<uintptr_t>(rbp - 0xC0)))) || (p & pPlayer && (!g_player || Pending(g_player))))
        return false;
    return !(p & pArg0 && Read<uintptr_t>(rbp - 0x60) && Read<uint32_t>(rbp - 0x50) &&
             Pending(ObjectForm(VarObject(Read<uintptr_t>(rbp - 0x60)))));
}

// At the tasklet call's callable test 0144E990 (IFunction slot 0x98, CanBeCalledFromTasklets), for every native or
// script function a tasklet calls. A PIN-marked native runs inline only in the section, while the update does not
// hold vm+0x9384 on another thread (an overlap also turns every PIN mark off for the session), and while its stack has
// no write pending; else it queues (the vanilla path). NativeCall records the writes.
bool Check(uintptr_t fn, uintptr_t stack, uintptr_t rbp) {
    const bool r = reinterpret_cast<bool (*)(uintptr_t)>(Read<uintptr_t>(Read<uintptr_t>(fn) + 0x98))(fn);
    if (!g_ready || !r) return r;
    // ScriptFunction::CanBeCalledFromTasklets 014796D0 (mov al,1): a script function, whose natives are checked
    // one by one.
    if (Read<uintptr_t>(Read<uintptr_t>(fn) + 0x98) == g_exe + 0x14796D0) return true;
    const KindSlot slot = KindOf(fn);
    const uint8_t kind = slot.kind;
    if (kind == kPureKind) return true;
    if (kind == kOther) return true;
    if (g_stopped) return false;  // a Stop (overlap, full ledger): PIN's marks are refused before Unmark clears them
    // The game's task posts run inline while 020130B8 is 0 (a data reload, 001B9AB0 l.79-479; exit, 00641C60 l.26):
    // then nothing runs inline here.
    if (!g_inSection || !Read<uint8_t>(g_exe + 0x20130B8)) return false;
    if (const int v = UpdateBeside()) {
        if (v == 1) InterlockedIncrement64(&g_frozen);
        else InterlockedIncrement64(&g_overlap), Stop("overlap: the VM update ran beside a tasklet call");
        return false;
    }
    if (kind == kNeutral)
        return !slot.test || TestOk(slot.test, rbp) || (InterlockedIncrement64(&g_refused[slot.test]), false);
    if (Ledger(stack, 0)) return InterlockedIncrement64(&g_ordered), false;
    if (slot.test && !TestOk(slot.test, rbp)) return InterlockedIncrement64(&g_refused[slot.test]), false;
    if (slot.pend && !PendOk(slot.pend, rbp)) return InterlockedIncrement64(&g_pended), false;
    if (slot.guard & kExtra) t_selfFn = fn, t_selfStack = stack, t_self = ObjectForm(Read<uintptr_t>(rbp - 0xC0));
    return true;
}

// The call 0144E990 goes to Check through a stub that also passes the stack (rbx, AttemptCall's second parameter,
// kept from 0144E3A8) in rdx and AttemptCall's frame (rbp) in r8; the nop after the call keeps its 6 bytes.
bool InstallCheck() {
    static const uint8_t b0[8] = {0x48, 0x8B, 0x4C, 0x24, 0x50, 0x48, 0x8B, 0x01},  // 0144E988: rcx = fn, rax = vtable
        b[8] = {0xFF, 0x90, 0x98, 0x00, 0x00, 0x00, 0x84, 0xC0};                      // 0144E990: call [rax+0x98]
    uint8_t* sb = nullptr;
    if (memcmp(reinterpret_cast<void*>(g_exe + 0x144E988), b0, 8) || memcmp(reinterpret_cast<void*>(g_exe + 0x144E990), b, 8) ||
        !(sb = Stub()))
        return false;
    memcpy(sb, "\x48\x8B\xD3\x49\x89\xE8", 6);  // mov rdx,rbx; mov r8,rbp
    AbsJump(sb + 6, reinterpret_cast<uintptr_t>(&Check));
    uint8_t pb[8] = {0xE8, 0, 0, 0, 0, 0x90, 0x84, 0xC0};
    const int32_t rb = static_cast<int32_t>(reinterpret_cast<intptr_t>(sb) - static_cast<intptr_t>(g_exe + 0x144E995));
    memcpy(pb + 1, &rb, 4);
    Store8(0x144E990, pb);
    Own(g_exe + 0x144E990, 8);
    Line("overlap check and order ledger installed (0144E990)");
    return true;
}

// --- the mark recorder ------------------------------------------------------------------------------------------
// While Install marks, a stub at 01446280's call of the IFunction's slot +0xA0 (01446483, call [rax+0xA0]; a call site
// only slot 25 uses, and it also sees SKSE's natives, whose own slot +0xA0 never reaches the game's 0143DBF0) records
// each IFunction marked for g_kinds (the check). Then the game's bytes return; slot 25 is never called again.
volatile uintptr_t g_setFn = 0;
HMODULE g_skseModule = nullptr;
// The IFunction's code is the game's or SKSE's, the code the audit read; another plugin's replacement is not marked.
bool Audited(uintptr_t fn) {
    HMODULE m = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(Read<uintptr_t>(fn)), &m);
    return m && (reinterpret_cast<uintptr_t>(m) == g_exe || m == g_skseModule);
}
// on: the stub in place (false when 01446483 is not the game's call or no stub page); else the game's bytes back. The
// 6-byte call spans two qwords; only Install's thread runs 01446280 while the stub is in, so two stores serve.
bool Capture(bool on) {
    static const uint8_t game[16] = {0x07, 0x00, 0x00, 0xFF, 0x90, 0xA0, 0x00, 0x00,   // 01446480: ..., call [rax+0xA0]
                                     0x00, 0xEB, 0x5E, 0x48, 0x8B, 0x05, 0x16, 0x3C};  // 01446488: ..., jmp, mov rax,[rip+]
    if (!on) return Store8(0x1446480, game), Store8(0x1446488, game + 8), true;
    uint8_t* s = nullptr;
    if (memcmp(reinterpret_cast<void*>(g_exe + 0x1446480), game, 16) || !(s = Stub())) return false;
    const uintptr_t at = reinterpret_cast<uintptr_t>(&g_setFn);
    memcpy(s, "\x49\xBB", 2);  // mov r11,&g_setFn (r11 is free at a call)
    memcpy(s + 2, &at, 8);
    memcpy(s + 10, "\x49\x89\x0B\xFF\xA0\xA0\x00\x00\x00", 9);  // mov [r11],rcx; jmp [rax+0xA0]
    uint8_t p[16];
    memcpy(p, game, 16);
    const int32_t r = static_cast<int32_t>(reinterpret_cast<intptr_t>(s) - static_cast<intptr_t>(g_exe + 0x1446488));
    p[3] = 0xE8;  // call stub; the callee returns to the nop at 01446488
    memcpy(p + 4, &r, 4);
    p[8] = 0x90;
    Store8(0x1446480, p);
    Store8(0x1446488, p + 8);
    return true;
}

// Runs once both the VM (SKSE's Papyrus callback) and kDataLoaded have been seen, on the thread of the later one.
void Install() {
    if (!g_vm || !g_dataLoaded || g_installed) return;
    g_installed = true;
    uintptr_t* vt = reinterpret_cast<uintptr_t*>(g_exe + 0x1AA0B48);  // VM vtable, ID 252631
    if (Read<uintptr_t>(g_vm) != reinterpret_cast<uintptr_t>(vt)) {
        Line("the script VM's vtable is not exe+1AA0B48: nothing installed");
        return;
    }
    const auto on = [](const char* k, int d) { return Ini(k, d) != 0; };
    // Papyrus Tweaks' bSpeedUpNativeCalls jumps from 0144E98D (AttemptCall's CanBeCalledFromTasklets call, 48 8B 01) to its check, which
    // passes any callable native past its exclusions: beside it a mark is a no-op or overrides them, and the overrides pace
    // self-paced loops past the VM's budget (job 1055). PT hooks at SKSEPluginLoad (PT main.cpp:56), before this runs.
    const bool pt = Read<uint8_t>(g_exe + 0x144E98D) == 0xE9;
    if (pt) Line("Papyrus Tweaks' native speed-up at 0144E98D: FastMode off, tasklet marks left to it");
    // FastMode: PIN's own fast mode, every Tasklet* switch; off beside Papyrus Tweaks' (one fast mode at a time).
    // Marks only with the recorder (Capture) and the overlap check (InstallCheck) in place.
    // Marks also need the section flag (RoundsJob in the job slot, swapped at load).
    const bool job = Read<uintptr_t>(g_exe + 0x2011A90) == reinterpret_cast<uintptr_t>(&RoundsJob);
    const bool asked = !pt && on("FastMode", 1), recorder = asked && job && g_callHooked && g_pushHooked && Capture(true),
               fast = recorder && InstallCheck();
    if (recorder && !fast) Capture(false);
    if (asked && !fast)
        Line("FastMode: off, no VM update job, call hook, mark recorder or overlap check (02011A90, 0144EAF2, 01446483 "
             "or 0144E988/0144E990 is not the game's, or no stub page)");
    const bool rollover = on("Rollover", 1);
    Line("FastMode=%d Rollover=%d", fast, rollover);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(g_exe + reinterpret_cast<const IMAGE_DOS_HEADER*>(g_exe)->e_lfanew);
    g_imageEnd = g_exe + nt->OptionalHeader.SizeOfImage;
    g_player = reinterpret_cast<uintptr_t (*)(uint32_t)>(g_exe + 0x1E01A0)(0x14);
    const bool noDumps = on("NoStackDumps", 1);
    if (noDumps) NoStackDumps();
    else Line("NoStackDumps=0: left");
    InstallErrorLevers(on("ErrorSkipFormat", 1), Ini("ErrorRepeatCap", 10));
    if (on("OffThreadLog", 1)) InstallOffThreadLog(Ini("LogQueueKB", 2048));
    else Line("OffThreadLog=0: left");
    if (const UINT cap = Ini("DumpStackCap", 500); !noDumps && cap) InstallDumpCap(cap);  // 0: the game's own dump
    using Mark = void (*)(uintptr_t, const char*, const char*, const char*, bool);  // 01446280, ID 104790
    // Two passes: the first records each row's function and kind with the row marked false (queued, the safe state;
    // kPure rows stay true), so the check knows every kind before the second pass marks a row callable.
    const auto mark = [&](bool callable) {
        for (const Row& r : kRows) {
            g_setFn = 0;
            const bool on = r.kind == kOther ? callable && r.post & oVanilla : callable || r.kind == kPureKind;
            reinterpret_cast<Mark>(vt[25])(g_vm, r.script, "", r.name, on);
            if (g_setFn && !Audited(g_setFn)) {  // queued, as the first pass set it
                if (on) reinterpret_cast<Mark>(vt[25])(g_vm, r.script, "", r.name, false),
                    Line("mark: %s.%s is another plugin's code: it queues", r.script, r.name);
                continue;
            }
            if (!callable && !g_setFn) Line("mark: %s.%s not found", r.script, r.name);
            if (callable) g_marks += on && r.kind != kPureKind, g_unmarks += r.kind == kOther && !r.post;
            if (callable || !g_setFn || (r.kind == kOther && !r.post)) continue;
            AddKind({g_setFn, r.kind, r.guard, r.test, static_cast<uint8_t>(r.post & ~oVanilla), r.pend});
        }
    };
    if (fast) {
        mark(false);
        g_ready = true;  // off: the call and push hooks pass straight through (no ledger lock, no pending set)
        mark(true);
        Capture(false);
    }
    Line("tasklet natives marked=%d unmarked=%d", g_marks, g_unmarks);
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    g_msPerTick = 1000.0 / static_cast<double>(f.QuadPart);
    uintptr_t prev = 0;
    g_update = reinterpret_cast<Update>(vt[4]);
    if (!rollover) Line("Rollover=0: slot 4 left as it is");
    else if (vt[4] != g_exe + 0x1444210) Line("rollover off: slot 4 is not the game's VM::Update (an earlier swap)");
    else Line("rollover: slot 4 %s", Swap(vt, 4, reinterpret_cast<void*>(&RolloverUpdate), prev)
                                         ? "swapped" : "changed while swapping, not swapped");
    if (const HANDLE t = CreateThread(nullptr, 0, &CountsLoop, nullptr, 0, nullptr)) CloseHandle(t);
}

bool OnVm(uintptr_t vm) {
    g_vm = vm;
    Install();
    return true;
}

struct Message { const char* sender; uint32_t type, dataLen; void* data; };
void OnMessage(Message* m) {
    if (m && m->type == 8) {  // kDataLoaded
        g_dataLoaded = true;
        Install();
    }
    if (m && (m->type == 3 || m->type == 7)) CheckOurs();  // kPostLoadGame, kNewGame
}
}  // namespace

extern "C" {
struct VersionData {
    uint32_t dataVersion, pluginVersion;
    char name[256], author[256], supportEmail[252];
    uint32_t versionIndependenceEx, versionIndependence, compatibleVersions[16], seVersionRequired;
};
__declspec(dllexport) VersionData SKSEPlugin_Version = {
    1, 8u << 16, "PapyrusImprovementsNG", "", "", 1, 0, {(1u << 24) | (6u << 16) | (1170u << 4)}, 0};

struct SKSEInterface {
    uint32_t skseVersion, runtimeVersion, editorVersion, isEditor;
    void* (*QueryInterface)(uint32_t);
    uint32_t (*GetPluginHandle)();
};
struct PapyrusInterface { uint32_t version; bool (*Register)(bool (*)(uintptr_t)); };
struct MessagingInterface { uint32_t version; bool (*RegisterListener)(uint32_t, const char*, void (*)(Message*)); };

__declspec(dllexport) bool SKSEPlugin_Load(const SKSEInterface* skse) {
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(skse->QueryInterface), &g_skseModule);
    char path[MAX_PATH];
    HMODULE self = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCSTR>(&Line), &self);
    const DWORD n = GetModuleFileNameA(self, path, MAX_PATH);
    if (n > 4 && n < MAX_PATH - 8) {
        memcpy(g_dir, path, n);
        *(strrchr(g_dir, '\\') + 1) = 0;
        strcpy_s(path + n - 4, MAX_PATH - n + 4, ".log");
    }
    // The log goes to Documents\My Games\<game>\SKSE with SKSE's own log, the folder names as CommonLib's log_directory
    // gives them; beside the DLL when that folder is missing.
    wchar_t* docs = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, KF_FLAG_DEFAULT, nullptr, &docs))) {
        wchar_t exe[MAX_PATH], log[MAX_PATH];
        const bool vr = GetModuleFileNameW(nullptr, exe, MAX_PATH) && wcsstr(exe, L"SkyrimVR.exe");
        const wchar_t* game = vr ? L"Skyrim VR"
                            : GetFileAttributesW(L"steam_api64.dll") == INVALID_FILE_ATTRIBUTES ? L"Skyrim Special Edition GOG"
                                                                                                 : L"Skyrim Special Edition";
        if (_snwprintf_s(log, _TRUNCATE, L"%s\\My Games\\%s\\SKSE\\PapyrusImprovementsNG.log", docs, game) > 0)
            g_log = CreateFileW(log, FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    CoTaskMemFree(docs);
    if (g_log == INVALID_HANDLE_VALUE)
        g_log = CreateFileA(path, FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    g_exe = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    if (skse->runtimeVersion != SKSEPlugin_Version.compatibleVersions[0]) {
        Line("Papyrus Improvements NG 0.8.0: runtime %08X is not 1.6.1170, nothing installed", skse->runtimeVersion);
        return false;
    }
    Line("Papyrus Improvements NG 0.8.0 for Skyrim SE 1.6.1170");
    auto* pap = static_cast<PapyrusInterface*>(skse->QueryInterface(2));
    auto* msg = static_cast<MessagingInterface*>(skse->QueryInterface(5));
    if (!pap || !msg || !pap->Register(&OnVm) || !msg->RegisterListener(skse->GetPluginHandle(), "SKSE", &OnMessage)) {
        Line("SKSE's Papyrus or messaging interface is missing: nothing installed");
        return false;
    }
    // The VM update job: swapped here, before WinMain copies the job table slot into its job list, for the section
    // flag.
    auto* slot = reinterpret_cast<uintptr_t*>(g_exe + 0x2011A90);
    uintptr_t prev = 0;
    g_job = reinterpret_cast<Job>(g_exe + 0x6D2CD0);
    if (!Ini("FastMode", 1)) Line("FastMode=0: the VM update job, the native-call hook and the push hook stay the game's");
    else if (*slot != g_exe + 0x6D2CD0) Line("the job slot 02011A90 is not the game's VM update job: FastMode off");
    else if (!Swap(slot, 0, reinterpret_cast<void*>(&RoundsJob), prev)) Line("the job slot changed: FastMode off");
    if (Ini("FastMode", 1) && !(g_callHooked = HookNativeCall())) Line("0144EAF2 is not AttemptFunctionCall's native call: FastMode off");
    if (Ini("FastMode", 1) && g_callHooked) {
        g_pushHooked = CallSite(0x659699, "\x48\x8B\x01\x48\x8B\xD6\xFF\x50\x08", 9, "\x48\x8B\xD6", 3, reinterpret_cast<void*>(&Push));
        if (!g_pushHooked) Line("00659699 is not the game's task-queue push: FastMode off");
    }
    return true;
}
}

BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }
