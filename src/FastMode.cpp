// FastMode: marks the audited natives callable from tasklets (Install), and keeps each mark safe where it is used:
// the section flag (the VM update job), the order ledger, the pending set (the task-queue push), the locks around the
// call (NativeCall) and the callable test (Check, with TestOk and PendOk). Every refusal queues the call, the vanilla
// path.
#include "Common.h"
#include <cstdio>

namespace ws {
namespace {

// --- the VM update job --------------------------------------------------------------------------------------------
// Job_VM_update 006D2CD0 runs once a frame from the job table slot 02011A90, which WinMain 0063E970 copies into its job
// list (00640120 > 005FADD0 > 005FC5C0) after SKSE loads plugins: ProcessRegisteredUpdates 009BFB00 (VM::Update),
// then the tasklet jobs of job list 0 (03177150): the VM's slot 18 (+0x90) queues them, JobList Finish 00CF6810 waits.
// (ExtraRounds, more rounds of the slice and tasklets after that, is gone: its slice ran a call queued after a write in
// the write's own frame, before Job_Post_process applied the write, a script-visible order vanilla never gives.)
using Job = void (*)(void*, void*, void*, void*);
Job g_job = nullptr;

// The section: list 3's VM update job, the only tasklet pass in which the plugin honours its marks. Vanilla also resumes
// stacks as tasklets in list 4 (VM render-safe 006D2DA0, beside IO finish and the render) and list 6 (Job_Post_process
// 006D34B0); there a marked call queues as in vanilla. The serving thread runs list 3, 4 and 6 in that order, and
// JobList Finish waits for the section's tasklets, so the flag is never seen set by a list-4 or list-6 tasklet. Each
// frame's job also starts a new epoch for the order ledger: Job_Post_process applied the previous frame's tasks.
volatile LONG g_epoch = 1;
volatile bool g_inSection = false;
void RoundsJob(void* a, void* b, void* c, void* d) {
    InterlockedIncrement(&g_epoch);
    g_inSection = true;
    g_job(a, b, c, d);
    g_inSection = false;
}

// --- the kinds ----------------------------------------------------------------------------------------------------
volatile LONG g_stopped = 0;  // the check saw an overlap, or the ledger was full: the marks off for the session
volatile bool g_ready = false;  // the kinds below are recorded
struct KindSlot { uintptr_t fn; uint8_t kind, guard, test, post; uint16_t pend; };
struct Row { const char* script; const char* name; uint8_t kind, guard, test; uint16_t pend; uint8_t post; };
// Every native FastMode decides (natives.tsv, which carries each row's audit reason). kRead, kWrite: callable from
// tasklets, a write leaving the order ledger a pending entry; kNeutral: callable, no ledger entry; kPureKind: the
// game's own marks that change nothing; kOther: kept queued (post 0: unmarked; with a post: its posts recorded, marked
// as the game marks it). guard: the locks around the call; test: the argument test at the callable test; pend: the
// pending work that queues the call.
constexpr Row kRows[] = {
#include "Natives.inc"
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
}  // namespace

void Stop(const char* why) {
    if (InterlockedExchange(&g_stopped, 1)) return;
    Unmark();
    Line("%s; marks off for the session", why);
}

namespace {
// The order ledger: a script's own read must see its own earlier write. Many writers only post their work (the task
// queue 006595D0, functors, the story teller, the player's teleport request), which the main thread applies after
// the section; in vanilla the script's next call waits for the next frame's message slice and sees it. So once a
// stack runs a native that may write (any native but kRows' reads, neutral rows and kPureKind) it is marked
// until the posted work is applied, and its marked reads and writes queue meanwhile, as in vanilla. NativeCall
// marks it when the native runs, whichever way it got there (inline, queued for the object's lock or the callable
// test, suspended in the slice, a loaded save's re-queued stack).
// Entries are keyed by Stack* (rbx at 0144E988); a slot whose mark expired is free. A reused Stack* meets at most an
// old mark: one extra queued call. Reads of another script's pending write stay one frame early, as an order vanilla
// also gives two scripts.
struct LedgerMark { uintptr_t stack; LONG until; };
LedgerMark g_ledger[16384];
SRWLOCK g_ledgerLock = SRWLOCK_INIT;
// The stack's mark is raised to until (0: only read); returns whether it was marked before. A full probe window
// stops the marks (fail safe: every call queues as in vanilla).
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
// Slot 1 of the task queue's vtable (BSTCommonScrapHeapMessageQueue<BSPackedTask>, 1170 01896478 > 00650340): every
// task post reaches it, whether the poster calls TaskQueueInterface's push 006595D0 (AE) or inlines it (1.5.97, VR);
// only the game's task queues use the vtable. Swapped at plugin load; a slot, not 006595D0's entry, so another
// plugin's hook of the push still chains.
bool g_pushHooked = false;
uintptr_t g_pushNext = 0;
char Push(uintptr_t q, uintptr_t packet) {
    if (g_ready) {
        const LONG until = Until();
        Raise(&g_typeUntil[Read<uint32_t>(packet) & 127], until);
        for (uintptr_t at = 8; at <= 0x10; at += 8)
            if (const uintptr_t p = Read<uintptr_t>(packet + at); p > 0xFFFFFFFF && !(p & 7)) PendAdd(p, until);
    }
    return reinterpret_cast<char (*)(uintptr_t, uintptr_t)>(g_pushNext)(q, packet);
}

// AttemptFunctionCall's call of the function itself (0144EAF6, call [rax+0x78], IFunction::Call), on every path a
// native runs: inline on a tasklet, the message slice, and a call the slice suspended and the resume share runs later
// (0144F8A0). A native that may write marks its stack: inline in the section for this epoch (Job_Post_process applies
// it before the next), anywhere else through the next epoch. A kPX or kPS native runs under the plugin's lock, on every path;
// the lock is outermost (taken before any engine lock the native takes) and a thread already holding it does not take
// it again, so it cannot deadlock.
using Call = int (*)(uintptr_t, uintptr_t*, void*, void*, uint8_t);
SRWLOCK g_ownLock = SRWLOCK_INIT;
thread_local bool t_ownLock = false;
thread_local uintptr_t t_selfFn = 0, t_selfStack = 0, t_self = 0;  // the inline call Check passed, its self (kExtra)
void ReadLock(uintptr_t l) { reinterpret_cast<void (*)(uintptr_t)>(Addr(aReadLock))(l); }  // BSReadWriteLock, re-entrant
void ReadUnlock(uintptr_t l) { reinterpret_cast<void (*)(uintptr_t)>(Addr(aReadUnlock))(l); }
int NativeCall(uintptr_t fn, uintptr_t* stack, void* logger, void* vm, uint8_t tasklet) {
    const Call call = reinterpret_cast<Call>(Read<uintptr_t>(Read<uintptr_t>(fn) + 0x78));
    uint8_t guard = 0;
    uintptr_t self = 0;
    if (g_ready && Read<uintptr_t>(Read<uintptr_t>(fn) + 0x98) != Addr(aScriptCallable)) {  // not a script function
        const KindSlot k = KindOf(fn);
        if (k.kind == kOther || k.kind == kWrite) Ledger(*stack, Until());
        for (int b = 0; b < 2; ++b)
            if (k.post >> b & 1) Raise(&g_postUntil[b], Until());
        guard = t_ownLock ? k.guard & ~(kPX | kPS) : k.guard;
        if (t_selfFn == fn && t_selfStack == *stack) self = t_self;
        t_selfFn = 0;
    }
    if (!guard) return call(fn, stack, logger, vm, tasklet);
    const bool own = guard & (kPX | kPS);
    if (own) t_ownLock = true, guard & kPX ? AcquireSRWLockExclusive(&g_ownLock) : AcquireSRWLockShared(&g_ownLock);
    const uintptr_t reg = guard & kReg ? Read<uintptr_t>(Addr(aAnimRegistry)) : 0,
                    proc = guard & kProc ? Read<uintptr_t>(Addr(aProcLists)) : 0,
                    extra = guard & kExtra && self ? self + (Read<uint8_t>(self + 0x1A) == 0x3C ? 0x48 : 0x70) + g_ver->off.extraLock : 0;
    if (guard & kHigh) ReadLock(Addr(aHighLock));
    if (reg) Lock(reg + 0x10);
    if (proc) Lock(proc + 0x100), Lock(proc + 0x120);
    if (extra) ReadLock(extra);
    const int r = call(fn, stack, logger, vm, tasklet);
    if (extra) ReadUnlock(extra);
    if (proc) Unlock(proc + 0x120), Unlock(proc + 0x100);
    if (reg) Unlock(reg + 0x10);
    if (guard & kHigh) ReadUnlock(Addr(aHighLock));
    if (own) guard & kPX ? ReleaseSRWLockExclusive(&g_ownLock) : ReleaseSRWLockShared(&g_ownLock), t_ownLock = false;
    return r;
}
// 0144EAF2 lea rdx,[rbp-0x80] (the stack's smart pointer) and 0144EAF6 call [rax+0x78] become a call to a stub that
// repeats the lea and jumps to NativeCall (the fifth argument stays at [rsp+0x28]); two nops pad to 0144EAF9.
bool g_callHooked = false;

// Pend's refusals (each fails safe: the call queues as in vanilla).
bool PendOk(uint16_t p, uintptr_t rbp) {
    const LONG e = g_epoch;
    const auto type = [e](int t) { return g_typeUntil[t] >= e; };
    if ((p & pKill && type(10)) || (p & pSpell && (type(0x5D) || type(0x5E))) || (p & pPerk && (type(0x58) || type(0x5F))) ||
        (p & pCombat && type(0x2A)) || (p & pKnock && type(0x0C)) || (p & pWeather && type(0x40)) ||
        (p & pModel && type(0x55)) || (p & pEffect && type(0x4E)) || (p & pQuest && g_postUntil[0] >= e) || (p & pFunctor && g_postUntil[1] >= e) ||
        (p & pTeleport && (!g_player || Read<uint8_t>(g_player + g_ver->off.teleport))))  // the request's pending byte (00731331; 007304F0 tests it)
        return false;
    if ((p & pSelf && Pending(ObjectForm(Read<uintptr_t>(rbp - 0xC0)))) || (p & pPlayer && (!g_player || Pending(g_player))))
        return false;
    return !(p & pArg0 && Read<uintptr_t>(rbp - 0x60) && Read<uint32_t>(rbp - 0x50) &&
             Pending(ObjectForm(VarObject(Read<uintptr_t>(rbp - 0x60)))));
}

// At the tasklet call's callable test 0144E990 (IFunction slot 0x98, CanBeCalledFromTasklets), for every native or
// script function a tasklet calls. A marked native runs inline only in the section, while the update does not
// hold vm+0x9384 on another thread (an overlap also turns every the plugin mark off for the session), and while its stack has
// no write pending; else it queues (the vanilla path). NativeCall records the writes.
bool Check(uintptr_t fn, uintptr_t stack, uintptr_t rbp) {
    const bool r = reinterpret_cast<bool (*)(uintptr_t)>(Read<uintptr_t>(Read<uintptr_t>(fn) + 0x98))(fn);
    if (!g_ready || !r) return r;
    // ScriptFunction::CanBeCalledFromTasklets 014796D0 (mov al,1): a script function, whose natives are checked
    // one by one.
    if (Read<uintptr_t>(Read<uintptr_t>(fn) + 0x98) == Addr(aScriptCallable)) return true;
    const KindSlot slot = KindOf(fn);
    const uint8_t kind = slot.kind;
    if (kind == kPureKind) return true;
    if (kind == kOther) return true;
    if (g_stopped) return false;  // a Stop (overlap, full ledger): the marks are refused before Unmark clears them
    // The game's task posts run inline while 020130B8 is 0 (a data reload, 001B9AB0 l.79-479; exit, 00641C60 l.26):
    // then nothing runs inline here.
    if (!g_inSection || !Read<uint8_t>(Addr(aTaskInline))) return false;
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
// kept from 0144E3A8) in rdx and AttemptCall's frame (rbp) in r8; a nop pads the call's 6 bytes. Patched at SKSE's
// PostPostLoad: every plugin's load is done (Papyrus Tweaks hooks 0144E98D in its own) and no script has run, so the
// call may span two qwords (it does on 1.5.97 and VR). Check passes the game's answer through until Install is done.
bool g_checkHooked = false;

// --- the mark recorder ------------------------------------------------------------------------------------------
// While Install marks, a stub at 01446280's call of the IFunction's slot +0xA0 (01446483, call [rax+0xA0]; a call site
// only slot 25 uses, and it also sees SKSE's natives, whose own slot +0xA0 never reaches the game's 0143DBF0) records
// each IFunction marked for g_kinds (the check). Then the game's bytes return; slot 25 is never called again.
volatile uintptr_t g_setFn = 0;
// The IFunction's code is the game's or SKSE's, the code the audit read; another plugin's replacement is not marked.
bool Audited(uintptr_t fn) {
    HMODULE m = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(Read<uintptr_t>(fn)), &m);
    return m && (reinterpret_cast<uintptr_t>(m) == g_exe || m == g_skseModule);
}
// on: the stub in place (false when 01446483 is not the game's call or no stub page); else the game's bytes back. The
// 6-byte call lies in two qwords; only Install's thread runs 01446280 while the stub is in, so two stores serve.
bool Capture(bool on) {
    const uint32_t q = Rva(aMarkCall) & ~7u, k = Rva(aMarkCall) - q;  // the two qwords holding the call (k 3 or 7)
    static uint8_t game[16];  // as found, put back when done
    if (!on) return Store8(q, game), Store8(q + 8, game + 8), true;
    uint8_t* s = nullptr;
    memcpy(game, reinterpret_cast<void*>(g_exe + q), 16);
    if (memcmp(game + k, "\xFF\x90\xA0\x00\x00\x00", 6) || !(s = Stub())) return false;  // call [rax+0xA0]
    const uintptr_t at = reinterpret_cast<uintptr_t>(&g_setFn);
    memcpy(s, "\x49\xBB", 2);  // mov r11,&g_setFn (r11 is free at a call)
    memcpy(s + 2, &at, 8);
    memcpy(s + 10, "\x49\x89\x0B\xFF\xA0\xA0\x00\x00\x00", 9);  // mov [r11],rcx; jmp [rax+0xA0]
    uint8_t p[16];
    memcpy(p, game, 16);
    const int32_t r = static_cast<int32_t>(reinterpret_cast<intptr_t>(s) - static_cast<intptr_t>(Addr(aMarkCall) + 5));
    p[k] = 0xE8;  // call stub; the callee returns to the nop after it
    memcpy(p + k + 1, &r, 4);
    p[k + 5] = 0x90;
    Store8(q, p);
    Store8(q + 8, p + 8);
    return true;
}
}  // namespace

// The VM update job is swapped here, before WinMain copies the job table slot into its job list, for the section
// flag; the native call and the push are hooked before any script runs.
void FastModeAtLoad() {
    if (!Ini("FastMode", 1)) return void(Line("FastMode=0: the VM update job, the native-call hook and the push hook stay the game's"));
    auto* slot = reinterpret_cast<uintptr_t*>(Addr(aJobSlot));
    uintptr_t prev = 0;
    g_job = reinterpret_cast<Job>(Addr(aVmJob));
    if (*slot != Addr(aVmJob)) Line("the VM update job slot is not the game's: FastMode off");
    else if (!Swap(slot, 0, reinterpret_cast<void*>(&RoundsJob), prev)) Line("the job slot changed: FastMode off");
    if (!(g_callHooked = CallSite(Rva(aNativeCall), "\x48\x8D\x55\x80\xFF\x50\x78", 7, "\x48\x8D\x55\x80", 4,
                                  reinterpret_cast<void*>(&NativeCall))))
        return void(Line("AttemptFunctionCall's native call is not the game's: FastMode off"));
    auto* push = reinterpret_cast<uintptr_t*>(Addr(aPush));
    g_pushHooked = *push == Addr(aPushFn) && Swap(push, 0, reinterpret_cast<void*>(&Push), g_pushNext);
    if (!g_pushHooked) Line("the task-queue push is not the game's: FastMode off");
}

// kPostPostLoad: the call 0144E990 goes to Check through a stub that also passes the stack (rbx, AttemptCall's second parameter,
// kept from 0144E3A8) in rdx and AttemptCall's frame (rbp) in r8; a nop pads the call's 6 bytes. Patched at SKSE's
// PostPostLoad: every plugin's load is done (Papyrus Tweaks hooks 0144E98D in its own) and no script has run, so the
// call may span two qwords (it does on 1.5.97 and VR). Check passes the game's answer through until Install is done.
// Beside Papyrus Tweaks' hook FastModeInstall says so.
void FastModeAtPostPostLoad() {
    if (!g_callHooked || !g_pushHooked || Read<uint8_t>(Addr(aCheckCall) - 3) == 0xE9) return;
    g_checkHooked = CallSite(Rva(aCheckCall), "\xFF\x90\x98\x00\x00\x00", 6, "\x48\x8B\xD3\x49\x89\xE8", 6,  // mov rdx,rbx; mov r8,rbp
                             reinterpret_cast<void*>(&Check));
    if (!g_checkHooked) Line("the callable test is not the game's: FastMode off");
}

bool FastModeInstall(uintptr_t* vt) {
    // Papyrus Tweaks' bSpeedUpNativeCalls jumps from 0144E98D (AttemptCall's CanBeCalledFromTasklets call, 48 8B 01) to its check, which
    // passes any callable native past its exclusions: beside it a mark is a no-op or overrides them, and the overrides pace
    // self-paced loops past the VM's budget (job 1055). PT hooks at SKSEPluginLoad (PT main.cpp:56), before this runs.
    const bool pt = Read<uint8_t>(Addr(aCheckCall) - 3) == 0xE9;
    if (pt) Line("Papyrus Tweaks' native speed-up at the callable test: FastMode off, tasklet marks left to it");
    // One fast mode at a time: off beside Papyrus Tweaks'. Marks only with the section flag (RoundsJob in the job
    // slot), the call and push hooks, the recorder (Capture) and the callable test in place.
    const bool job = Read<uintptr_t>(Addr(aJobSlot)) == reinterpret_cast<uintptr_t>(&RoundsJob);
    const bool asked = !pt && Ini("FastMode", 1), recorder = asked && job && g_callHooked && g_pushHooked && Capture(true),
               fast = recorder && g_checkHooked;
    if (recorder && !fast) Capture(false);
    if (asked && !fast)
        Line("FastMode: off, no VM update job, call or push hook, mark recorder or overlap check (one of them is not "
             "the game's code, or no stub page)");
    Line("FastMode=%d", fast);
    if (!fast) return false;
    using Mark = void (*)(uintptr_t, const char*, const char*, const char*, bool);  // 01446280, ID 104790
    // Two passes: the first records each row's function and kind with the row marked false (queued, the safe state;
    // kPure rows stay true), so the check knows every kind before the second pass marks a row callable.
    int marks = 0;
    const auto mark = [&](bool callable) {
        for (const Row& r : kRows) {
            g_setFn = 0;
            bool held = false;  // queued on this game version
            for (const auto& q : g_ver->queued) held |= q[0] && !strcmp(q[0], r.script) && !strcmp(q[1], r.name);
            const bool on = held ? false : r.kind == kOther ? callable && r.post & oVanilla : callable || r.kind == kPureKind;
            reinterpret_cast<Mark>(vt[25])(g_vm, r.script, "", r.name, on);
            if (g_setFn && !Audited(g_setFn)) {  // queued, as the first pass set it
                if (on) reinterpret_cast<Mark>(vt[25])(g_vm, r.script, "", r.name, false),
                    Line("mark: %s.%s is another plugin's code: it queues", r.script, r.name);
                continue;
            }
            if (!callable && !g_setFn) Line("mark: %s.%s not found", r.script, r.name);
            if (callable) marks += on && r.kind != kPureKind;
            if (callable || !g_setFn || held || (r.kind == kOther && !r.post)) continue;
            AddKind({g_setFn, r.kind, r.guard, r.test, static_cast<uint8_t>(r.post & ~oVanilla), r.pend});
        }
    };
    mark(false);
    g_ready = true;  // off: the call and push hooks pass straight through (no ledger lock, no pending set)
    mark(true);
    Capture(false);
    Line("tasklet natives marked=%d", marks);
    return true;
}

}  // namespace ws
