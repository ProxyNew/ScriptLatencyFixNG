// Papyrus Improvements NG 0.4.0: an SKSE plugin for Skyrim SE 1.6.1170 without CommonLib. When the data has loaded and
// the script VM exists it marks the natives of kTasklet callable from tasklets through the VM's slot 25, and with
// Rollover=1 swaps the VM vtable's slot 4 (VM::Update) so the message slice gets the time VM::Update's other shares
// leave unused. Switches: PapyrusImprovementsNG.ini beside the DLL, optional (TaskletNatives, TaskletRegistrations,
// TaskletActorReads, Rollover, NoStackDumps, ErrorSkipFormat, ErrorRepeatCap, OffThreadLog, LogQueueKB, DumpStackCap).
// Log: PapyrusImprovementsNG.log beside the DLL.
#define NOMINMAX
#include <windows.h>
#include <intrin.h>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>

namespace {
HANDLE g_log = INVALID_HANDLE_VALUE;
uintptr_t g_exe = 0, g_vm = 0;
bool g_dataLoaded = false, g_installed = false;
char g_dir[MAX_PATH];                              // the DLL's folder, with the trailing backslash
double g_msPerTick = 0;                            // QueryPerformanceCounter's
volatile LONG64 g_rollCalls = 0, g_rollTicks = 0;  // the rollover's extra slices and their time
int g_marks = 0;                                   // the tasklet natives marked
int g_unmarks = 0;                                 // the natives unmarked (TaskletActorReads' writers)
volatile LONG64 g_unformatted = 0, g_dropped = 0;  // script errors left unformatted (nothing reads them), dropped (cap)
volatile LONG64 g_queued = 0, g_written = 0, g_logDropped = 0, g_maxUsed = 0;  // OffThreadLog's entries, ring bytes
volatile LONG64 g_dumps = 0, g_dumpStacks = 0, g_dumpSkipped = 0;              // DumpStackCap's
volatile double g_dumpMsMax = 0;                                                 // written by the dumping thread only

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

// Once a minute: the rollover's extra slices, the error levers', the log queue's and the stack dumps' counts.
DWORD WINAPI CountsLoop(void*) {
    for (;;) {
        Sleep(60000);
        Line("slices rollover=%lld us=%.0f; errors unformatted=%lld dropped=%lld; log queued=%lld written=%lld "
             "dropped=%lld max_kb=%u; dumps=%lld stacks=%lld skipped=%lld dump_ms_max=%.1f", g_rollCalls,
             g_rollTicks * g_msPerTick * 1000, g_unformatted, g_dropped, g_queued, g_written, g_logDropped,
             static_cast<unsigned>(g_maxUsed / 1024), g_dumps, g_dumpStacks, g_dumpSkipped, g_dumpMsMax);
    }
}

// --- installing -----------------------------------------------------------------------------------------------------
// Readers marked callable from tasklets, so a call runs inline instead of in a later frame's message slice: each
// writes nothing shared and reads state no tasklet writes; a value read one or more
// frames sooner counts as exact. A member native on an object whose lock another stack holds
// is still queued to the message slice (AttemptCall 0144E370), mark or not. GetDistance and GetPositionX/Y/Z read
// the position no tasklet-callable native writes. Actor reads: kActorReads, behind
// TaskletActorReads, which first unmarks their only inline writers (kSerial).
// Quest stage/flag reads and game time see another stack's queued write one frame later; RandomFloat/RandomInt share
// the engine's unlocked generator (a race repeats a number, never crashes).
constexpr const char* kTasklet[][2] = {{"Game", "GetPlayer"}, {"Utility", "GetCurrentRealTime"},
                                       {"Weather", "GetCurrentWeather"}, {"ObjectReference", "Is3DLoaded"},
                                       {"ObjectReference", "GetDistance"}, {"ObjectReference", "GetPositionX"},
                                       {"ObjectReference", "GetPositionY"}, {"ObjectReference", "GetPositionZ"},
                                       {"Quest", "IsStageDone"}, {"Quest", "GetCurrentStageID"}, {"Quest", "IsRunning"},
                                       {"Quest", "IsCompleted"}, {"Utility", "RandomFloat"}, {"Utility", "RandomInt"},
                                       {"Utility", "GetCurrentGameTime"}, {"Actor", "IsDead"}, {"Actor", "IsWeaponDrawn"},
                                       {"Actor", "GetCombatTarget"}, {"ObjectReference", "GetCurrentLocation"},
                                       {"ObjectReference", "GetLinkedRef"}, {"ObjectReference", "GetAngleX"},
                                       {"ObjectReference", "GetAngleY"}, {"ObjectReference", "GetAngleZ"}};
// The body of Alias.RegisterForSingleUpdate, which the game itself marks: 009C1950 inserts under vm+0x714.
// Not RegisterForAnimationEvent: 00997B30 finds and inserts in the reference's callback hash map (00999DF0, 00999010,
// 00999A30) after releasing the registry lock, so two inline calls on one reference would race one unlocked insert.
constexpr const char* kRegister[][2] = {{"ActiveMagicEffect", "RegisterForSingleUpdate"}, {"Form", "RegisterForSingleUpdate"}};
// The only inline writers of what kActorReads reads; unmarked first, so no tasklet writes that data.
constexpr const char* kSerial[][2] = {{"ReferenceAlias", "ForceRefTo"}, {"ReferenceAlias", "Clear"}, {"FormList", "AddForms"}};
constexpr const char* kActorReads[][2] = {{"Actor", "IsInCombat"}, {"Actor", "GetActorValuePercentage"},
                                          {"Actor", "GetActorValue"}, {"Actor", "IsInFaction"}, {"Actor", "GetFactionRank"},
                                          {"Actor", "IsHostileToActor"}, {"Actor", "IsSneaking"},
                                          {"ObjectReference", "GetItemCount"}, {"Form", "HasKeyword"}, {"FormList", "GetAt"}};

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

// Swaps VM vtable slot s for fn; prev gets what it held. False: it changed while swapping.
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

// --- the stack-dump disable (NoStackDumps) ------------------------------------------------------------
// BSTEventSink_BSScript::StatsEvent_::Handle: 009C90E1..009C9101 (33 bytes) is the overstress check that sets the dump flag r14b
// (xor 009C90C7, mov r14b,1 at 009C90F9). NOPs there leave r14b 0, so no stack dump starts; both entries (the jne at
// 009C90D7, the jmp at 009C90DF) land on 009C90E1 or 009C9102, and the other paths are not touched. The same bytes
// Papyrus Tweaks NOPs for iStackDumpTimeoutMS=0; written only when they are still the game's.
void NoStackDumps() {
    static const uint8_t kOrig[33] = {0x05, 0x88, 0x13, 0, 0, 0x3B, 0xC5, 0x73, 0x18, 0x8B, 0x86, 0xA4, 0x87, 0, 0, 0x05, 0x60,
                                      0xEA, 0, 0, 0x3B, 0xC5, 0x73, 0x09, 0x41, 0xB6, 0x01, 0x89, 0xAE, 0xA4, 0x87, 0, 0};
    auto* at = reinterpret_cast<uint8_t*>(g_exe + 0x9C90E1);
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

// Sends exe+rva to fn through a stub near the image, *orig the trampoline: the first len bytes (whole instructions,
// position independent, len 5..8) must be check and move to the trampoline. Else nullptr, with the first bytes in why.
void* Detour(uint32_t rva, const char* check, size_t len, void* fn, void** orig, char (&why)[48]) {
    static uint8_t* stubs = nullptr;
    for (uintptr_t a = (g_exe - 0x10000000) & ~static_cast<uintptr_t>(0xFFFF); !stubs && a > g_exe - 0x70000000; a -= 0x10000)
        stubs = static_cast<uint8_t*>(VirtualAlloc(reinterpret_cast<void*>(a), 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    uint8_t* f = reinterpret_cast<uint8_t*>(g_exe + rva);
    if (!stubs) return strcpy_s(why, " (no stub page)"), nullptr;
    if (memcmp(f, check, len) != 0) {
        for (size_t i = 0; i < len; ++i) snprintf(why + i * 3, 4, " %02X", f[i]);
        return nullptr;
    }
    uint8_t *jump = stubs, *tramp = stubs + 16;
    stubs += 48;
    auto abs = [](uint8_t* at, uintptr_t to) { at[0] = 0xFF, at[1] = 0x25, memset(at + 2, 0, 4), memcpy(at + 6, &to, 8); };
    abs(jump, reinterpret_cast<uintptr_t>(fn));
    memcpy(tramp, f, len);
    abs(tramp + len, g_exe + rva + len);
    *orig = tramp;  // before the jump is written: a thread entering at once finds it
    const int32_t rel = static_cast<int32_t>(jump - (f + 5));
    uint8_t patch[8];  // function entries are 16-aligned: one 8-byte store, so no thread sees a half-written jump
    memcpy(patch, f, 8);
    patch[0] = 0xE9;
    memcpy(patch + 1, &rel, 4);
    memset(patch + 5, 0x90, len - 5);
    DWORD old;
    VirtualProtect(f, 8, PAGE_EXECUTE_READWRITE, &old);
    InterlockedExchange64(reinterpret_cast<volatile LONG64*>(f), *reinterpret_cast<LONG64*>(patch));
    VirtualProtect(f, 8, old, &old);
    FlushInstructionCache(GetCurrentProcess(), f, 8);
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
struct Entry { uint32_t len, kind; uintptr_t logger; };  // then the text with its NUL; len a multiple of 8
enum : uint32_t { kLine, kWrap };                        // kWrap: the ring's tail is unused, the next entry is at 0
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
    if (pad) {  // pos and pad are multiples of 8: room for len and kind
        auto* w = reinterpret_cast<Entry*>(g_ring + pos);
        w->len = static_cast<uint32_t>(pad);
        w->kind = kWrap;
    }
    auto* e = reinterpret_cast<Entry*>(g_ring + (pad ? 0 : pos));
    *e = {len, kLine, logger};
    memcpy(e + 1, text, n + 1);
    if (static_cast<LONG64>(used) > g_maxUsed) g_maxUsed = used;
    InterlockedExchange64(&g_head, static_cast<LONG64>(head + pad + len));  // publishes the entry
    InterlockedIncrement64(&g_queued);
    return true;
}

void Enqueue(uintptr_t logger, const char* text) {
    if (!Read<uint8_t>(g_exe + 0x2019438)) return;  // bEnableLogging off: as the game
    const size_t n = strlen(text);
    if (n + sizeof(Entry) + 8 > g_ringSize / 4) return void(InterlockedIncrement64(&g_logDropped));
    while (InterlockedExchange(&g_ringLock, 1)) YieldProcessor();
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
            if (e->kind == kLine) g_write(e->logger, reinterpret_cast<const char*>(e + 1)), InterlockedIncrement64(&g_written);
            tail += e->len;
        }
    }
}

// PostErrorImpl's prologue 40 57 48 83 EC 40 (push rdi; sub rsp,0x40) moves whole to the trampoline.
void InstallOffThreadLog(uint32_t kb) {
    if (!Read<uint8_t>(g_exe + 0x2019438)) return void(Line("OffThreadLog: bEnableLogging=0, left"));
    kb = kb < 64 ? 64 : kb > 16384 ? 16384 : kb;
    g_ringSize = kb * 1024;
    g_ring = static_cast<uint8_t*>(VirtualAlloc(nullptr, g_ringSize, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    const HANDLE t = g_ring ? CreateThread(nullptr, 0, &LogLoop, nullptr, CREATE_SUSPENDED, nullptr) : nullptr;
    if (!t) return void(Line("OffThreadLog: no memory or thread for LogQueueKB=%u, left", kb));
    char why[48] = "";
    if (!Detour(0x9A43D0, "\x40\x57\x48\x83\xEC\x40", 6, reinterpret_cast<void*>(&Enqueue), reinterpret_cast<void**>(&g_write), why))
        Line("OffThreadLog: skipped, PostErrorImpl 009A43D0 starts%s", why);  // the thread stays suspended
    else ResumeThread(t), Line("OffThreadLog: installed (PostErrorImpl 009A43D0 hooked, LogQueueKB=%u)", kb);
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

// Runs once both the VM (SKSE's Papyrus callback) and kDataLoaded have been seen, on the thread of the later one.
void Install() {
    if (!g_vm || !g_dataLoaded || g_installed) return;
    g_installed = true;
    uintptr_t* vt = reinterpret_cast<uintptr_t*>(g_exe + 0x1AA0B48);  // VM vtable, ID 252631
    if (Read<uintptr_t>(g_vm) != reinterpret_cast<uintptr_t>(vt)) {
        Line("the script VM's vtable is not exe+1AA0B48: nothing installed");
        return;
    }
    char ini[MAX_PATH];
    snprintf(ini, sizeof ini, "%sPapyrusImprovementsNG.ini", g_dir);
    const auto on = [&](const char* k, int d) { return GetPrivateProfileIntA("PapyrusImprovementsNG", k, d, ini) != 0; };
    const bool tasklets = on("TaskletNatives", 1), registrations = on("TaskletRegistrations", 1),
               actorReads = on("TaskletActorReads", 1), rollover = on("Rollover", 1);
    Line("TaskletNatives=%d TaskletRegistrations=%d TaskletActorReads=%d Rollover=%d", tasklets, registrations,
         actorReads, rollover);
    const bool noDumps = on("NoStackDumps", 1);
    if (noDumps) NoStackDumps();
    else Line("NoStackDumps=0: left");
    InstallErrorLevers(on("ErrorSkipFormat", 1),
                       GetPrivateProfileIntA("PapyrusImprovementsNG", "ErrorRepeatCap", 10, ini));
    if (on("OffThreadLog", 1)) InstallOffThreadLog(GetPrivateProfileIntA("PapyrusImprovementsNG", "LogQueueKB", 1024, ini));
    else Line("OffThreadLog=0: left");
    if (!noDumps) InstallDumpCap(GetPrivateProfileIntA("PapyrusImprovementsNG", "DumpStackCap", 500, ini));
    using Mark = void (*)(uintptr_t, const char*, const char*, const char*, bool);  // 01446280, ID 104790
    const auto mark = [&](const auto& table, bool callable) {
        for (const auto& n : table) reinterpret_cast<Mark>(vt[25])(g_vm, n[0], "", n[1], callable);
        (callable ? g_marks : g_unmarks) += static_cast<int>(std::size(table));
    };
    if (actorReads) mark(kSerial, false), mark(kActorReads, true);  // writers first
    if (tasklets) mark(kTasklet, true);
    if (registrations) mark(kRegister, true);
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
}
}  // namespace

extern "C" {
struct VersionData {
    uint32_t dataVersion, pluginVersion;
    char name[256], author[256], supportEmail[252];
    uint32_t versionIndependenceEx, versionIndependence, compatibleVersions[16], seVersionRequired;
};
__declspec(dllexport) VersionData SKSEPlugin_Version = {
    1, 4u << 16, "PapyrusImprovementsNG", "", "", 1, 0, {(1u << 24) | (6u << 16) | (1170u << 4)}, 0};

struct SKSEInterface {
    uint32_t skseVersion, runtimeVersion, editorVersion, isEditor;
    void* (*QueryInterface)(uint32_t);
    uint32_t (*GetPluginHandle)();
};
struct PapyrusInterface { uint32_t version; bool (*Register)(bool (*)(uintptr_t)); };
struct MessagingInterface { uint32_t version; bool (*RegisterListener)(uint32_t, const char*, void (*)(Message*)); };

__declspec(dllexport) bool SKSEPlugin_Load(const SKSEInterface* skse) {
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
    g_log = CreateFileA(path, FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    g_exe = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    if (skse->runtimeVersion != SKSEPlugin_Version.compatibleVersions[0]) {
        Line("Papyrus Improvements NG 0.4.0: runtime %08X is not 1.6.1170, nothing installed", skse->runtimeVersion);
        return false;
    }
    Line("Papyrus Improvements NG 0.4.0 for Skyrim SE 1.6.1170");
    auto* pap = static_cast<PapyrusInterface*>(skse->QueryInterface(2));
    auto* msg = static_cast<MessagingInterface*>(skse->QueryInterface(5));
    if (!pap || !msg || !pap->Register(&OnVm) || !msg->RegisterListener(skse->GetPluginHandle(), "SKSE", &OnMessage)) {
        Line("SKSE's Papyrus or messaging interface is missing: nothing installed");
        return false;
    }
    return true;
}
}

BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }
