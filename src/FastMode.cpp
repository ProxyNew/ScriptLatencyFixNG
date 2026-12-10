// FastMode: marks the audited natives callable from tasklets (FastModeInstall) and keeps each mark safe where it is
// used: the section flag (the VM update job), the order ledger, the pending set (the task-queue push), the locks
// around the call (NativeCall) and the callable test (Check, with TestOk and PendOk). Every refusal queues the call,
// the vanilla path.
#include "Common.h"

namespace ws {
namespace {
// --- the section and its epochs ---------------------------------------------------------------------------------
// The VM update job 006D2CD0 (job list 3) runs VM::Update and then its tasklets once a frame: the only tasklet pass
// in which the marks are honoured. Vanilla also resumes stacks as tasklets in list 4 (beside the render) and list 6
// (Job_Post_process); there a marked call queues as in vanilla. One thread runs lists 3, 4 and 6 in that order and
// the job waits for its tasklets, so a list-4 or list-6 tasklet never sees the flag set. Each frame's job also
// starts a new epoch: Job_Post_process applied the previous frame's posted work.
volatile LONG g_epoch = 1;
volatile bool g_inSection = false;
void RoundsJob(void* a, void* b, void* c, void* d) {
    InterlockedIncrement(&g_epoch);
    g_inSection = true;
    Call<void>(Addr(aVmJob), a, b, c, d);
    g_inSection = false;
}
// The epoch through which work posted now stays unapplied: posted in the section, Job_Post_process applies it this
// frame; anywhere else, by the next section's end at the latest. g_inSection is read first: RoundsJob raises the
// epoch before it sets the flag, so a read at the section's start gets the new epoch (late, safe).
LONG Until() {
    const bool in = g_inSection;
    return g_epoch + !in;
}
void Raise(volatile LONG* at, LONG until) {
    for (LONG v = *at; v < until && InterlockedCompareExchange(at, until, v) != v; v = *at) {}
}
// Keys marked through an epoch, found in a 16-slot window; a slot whose mark expired is free.
template <int Bits> struct Marks {
    struct Mark { uintptr_t key; LONG until; } slots[1 << Bits];
    SRWLOCK lock = SRWLOCK_INIT;
    // key's mark is raised to until (0: only read). 1: it was marked; 0: it was not; -1: no slot for a new mark.
    int Touch(uintptr_t key, LONG until) {
        const LONG epoch = g_epoch;
        const size_t h = (key >> 4) * 0x9E3779B97F4A7C15ull >> (64 - Bits);
        Mark *at = nullptr, *free = nullptr;
        until ? AcquireSRWLockExclusive(&lock) : AcquireSRWLockShared(&lock);
        for (size_t i = 0; i < 16 && !at; ++i) {
            Mark& m = slots[(h + i) & ((1 << Bits) - 1)];
            if (m.key == key) at = &m;
            else if (!free && (!m.key || m.until < epoch)) free = &m;
        }
        const bool marked = at && at->until >= epoch;
        if (at && until > at->until) at->until = until;
        else if (!at && until && free) *free = {key, until};
        until ? ReleaseSRWLockExclusive(&lock) : ReleaseSRWLockShared(&lock);
        return until && !at && !free ? -1 : marked;
    }
};
// The order ledger: a script's own read must see its own earlier write. Many writers only post their work (the task
// queue, functors, the story teller, the player's teleport request), which the main thread applies after the
// section; in vanilla the script's next call waits for the next frame's message slice and sees it. So a stack that
// runs a native that may write (any but the table's read, neutral and pure rows) is marked until the posted work is
// applied, on whichever path the native runs (NativeCall), and its marked reads and writes queue meanwhile. Keyed by
// Stack*: a reused one meets at most an old mark, one extra queued call. A read of another script's pending write
// stays one frame early, an order vanilla also gives two scripts.
Marks<14> g_ledger;
// The stack's mark is raised to until (0: only read); true: it was marked. A full window stops the marks (fail safe).
bool Ledger(uintptr_t stack, LONG until) {
    const int marked = g_ledger.Touch(stack, until);
    if (marked < 0) Stop("order ledger full");
    return marked != 0;
}
// Work posted and not yet applied: by task type, by Post bit, and the objects task packets name (the qword at +8 or
// +0x10, the reference or actor most tasks carry; a handle there is a small number and never matches). When the set
// has no slot, every object counts as pending through that epoch (fail safe).
volatile LONG g_typeUntil[128] = {}, g_postUntil[2] = {}, g_pendFull = 0;
Marks<12> g_pend;
bool Pending(uintptr_t object) { return object && (g_pendFull >= g_epoch || g_pend.Touch(object, 0) > 0); }

// --- the natives table --------------------------------------------------------------------------------------------
// kRead, kWrite: callable from tasklets, a write leaving the order ledger a mark; kNeutral: callable, no mark;
// kPureKind: the game's own marks that change nothing; kOther: kept queued (post 0: unmarked; with a post: its posts
// recorded, marked as the game marks it). natives.tsv carries each row's audit reason.
struct Row { const char* script; const char* name; uint8_t kind, guard, test; uint16_t pend; uint8_t post; };
constexpr Row kRows[] = {
#include "Natives.inc"
};
constexpr Row kUnlisted = {"", "", kOther, 0, 0, 0, 0};
// The marked functions' rows by IFunction, open addressing, written only before g_ready. About 540 natives in 2048
// slots: the probe stays short and the table never fills (a full one would loop for ever).
struct { uintptr_t fn; const Row* row; } g_kinds[2048];
volatile bool g_ready = false;  // the rows are recorded
volatile LONG g_stopped = 0;    // an overlap, a full ledger or a changed call site: the marks are off for the session
auto& KindSlot(uintptr_t fn) {  // fn's slot, or the free one where it goes
    size_t i = (fn >> 4) * 0x9E3779B97F4A7C15ull >> 53;
    while (g_kinds[i].fn && g_kinds[i].fn != fn) i = (i + 1) & 2047;
    return g_kinds[i];
}
const Row& KindOf(uintptr_t fn) {
    const Row* row = KindSlot(fn).row;
    return row ? *row : kUnlisted;
}
}  // namespace

void Stop(const char* why) {
    if (InterlockedExchange(&g_stopped, 1)) return;
    for (const auto& k : g_kinds)
        if (k.fn && k.row->kind != kPureKind && k.row->kind != kOther) *reinterpret_cast<volatile uint8_t*>(k.fn + 0x41) = 0;
    Line("%s; marks off for the session", why);
}

namespace {
// --- the hooks ----------------------------------------------------------------------------------------------------
// Slot 1 of the task queue's vtable, 01896478: every task post reaches it, whether the poster calls the queue's push
// (AE) or inlines it (1.5.97, VR). A slot, not the push's entry, so another plugin's hook of the push still chains.
char Push(uintptr_t queue, uintptr_t packet) {
    if (g_ready) {
        const LONG until = Until();
        Raise(&g_typeUntil[Read<uint32_t>(packet) & 127], until);
        for (uintptr_t at = 8; at <= 0x10; at += 8) {
            const uintptr_t p = Read<uintptr_t>(packet + at);
            if (p > 0xFFFFFFFF && !(p & 7) && g_pend.Touch(p, until) < 0) Raise(&g_pendFull, until);
        }
    }
    return Call<char>(Addr(aPushFn), queue, packet);
}

// AttemptFunctionCall's call of the function itself (0144EAF6, IFunction::Call, slot +0x78), on every path a native
// runs: inline on a tasklet, the message slice, a suspended call the resume share runs later. A native that may
// write marks its stack and its posts here: through this epoch in the section, else through the next. A kPX or kPS
// native runs under the plugin's lock, exclusive or shared: taken only here, before any engine lock, by a thread
// that holds none, and not again by a thread that holds it, so no engine-lock holder waits for it and it cannot
// deadlock. Then the engine's own, released in reverse: the high-actor list's read lock (kHigh), the animation-event
// registry's lock (kReg), ProcessLists' two (kProc), and self's extra-data list read lock (kExtra; only for the
// inline call Check passed, whose self it knows: a queued call runs in the message slice as vanilla does).
SRWLOCK g_ownLock = SRWLOCK_INIT;
thread_local bool t_ownLock = false;
thread_local uintptr_t t_selfFn = 0, t_selfStack = 0, t_self = 0;  // the inline call Check passed, its self
int NativeCall(uintptr_t fn, uintptr_t* stack, void* logger, void* vm, uint8_t tasklet) {
    const uintptr_t call = Virtual(fn, 0x78);
    uint8_t guard = 0;
    uintptr_t self = 0;
    if (g_ready && Virtual(fn, 0x98) != Addr(aScriptCallable)) {  // not a script function
        const Row& k = KindOf(fn);
        if (k.kind == kOther || k.kind == kWrite) Ledger(*stack, Until());
        if (k.post & oQuest) Raise(&g_postUntil[0], Until());
        if (k.post & oFunctor) Raise(&g_postUntil[1], Until());
        guard = t_ownLock ? k.guard & ~(kPX | kPS) : k.guard;
        if (t_selfFn == fn && t_selfStack == *stack) self = t_self;
        t_selfFn = 0;
    }
    const bool own = guard & (kPX | kPS);
    if (own) t_ownLock = true, guard & kPX ? AcquireSRWLockExclusive(&g_ownLock) : AcquireSRWLockShared(&g_ownLock);
    const uintptr_t reg = guard & kReg ? Read<uintptr_t>(Addr(aAnimRegistry)) : 0,
                    proc = guard & kProc ? Read<uintptr_t>(Addr(aProcLists)) : 0,
                    extra = guard & kExtra && self ? self + (Read<uint8_t>(self + 0x1A) == 0x3C ? 0x48 : 0x70) + g_ver->off.extraLock : 0;
    if (guard & kHigh) Call<void>(Addr(aReadLock), Addr(aHighLock));
    if (reg) Lock(reg + 0x10);
    if (proc) Lock(proc + 0x100), Lock(proc + 0x120);
    if (extra) Call<void>(Addr(aReadLock), extra);
    const int r = Call<int>(call, fn, stack, logger, vm, tasklet);
    if (extra) Call<void>(Addr(aReadUnlock), extra);
    if (proc) Unlock(proc + 0x120), Unlock(proc + 0x100);
    if (reg) Unlock(reg + 0x10);
    if (guard & kHigh) Call<void>(Addr(aReadUnlock), Addr(aHighLock));
    if (own) guard & kPX ? ReleaseSRWLockExclusive(&g_ownLock) : ReleaseSRWLockShared(&g_ownLock), t_ownLock = false;
    return r;
}

// The pending work that queues a call (Pend in Common.h); each refusal fails safe.
bool PendOk(uint16_t p, uintptr_t rbp) {
    static constexpr struct { uint16_t pend; uint8_t task; } kTasks[] = {
        {pKill, 10}, {pSpell, 0x5D}, {pSpell, 0x5E}, {pPerk, 0x58}, {pPerk, 0x5F}, {pCombat, 0x2A}, {pKnock, 0x0C},
        {pWeather, 0x40}, {pModel, 0x55}, {pEffect, 0x4E}};
    const LONG e = g_epoch;
    for (const auto& t : kTasks)
        if (p & t.pend && g_typeUntil[t.task] >= e) return false;
    if ((p & pQuest && g_postUntil[0] >= e) || (p & pFunctor && g_postUntil[1] >= e)) return false;
    if (p & pTeleport && (!g_player || Read<uint8_t>(g_player + g_ver->off.teleport))) return false;  // the request's pending byte
    if (p & pSelf && Pending(ObjectForm(Read<uintptr_t>(rbp - 0xC0)))) return false;
    if (p & pPlayer && (!g_player || Pending(g_player))) return false;
    return !(p & pArg0 && Read<uintptr_t>(rbp - 0x60) && Read<uint32_t>(rbp - 0x50) &&
             Pending(ObjectForm(VarObject(Read<uintptr_t>(rbp - 0x60)))));
}

// VM::Update holds the freeze lock vm+0x9384 across its message and resume slices, which run only while the VM runs
// (vm+0x939C 0) and no freeze is asked (vm+0xA0's slot 1). 0: not held by another thread. 1: held while a save
// freezes or thaws the VM (no natives run). 2: the update runs on another thread beside this tasklet call.
int UpdateBeside() {
    const LONG owner = Read<LONG>(g_vm + 0x9384);
    if (!owner || owner == static_cast<LONG>(GetCurrentThreadId())) return 0;
    const uintptr_t freeze = Read<uintptr_t>(g_vm + 0xA0);
    return Read<int32_t>(g_vm + 0x939C) != 0 || Call<bool>(Virtual(freeze, 8), freeze) ? 1 : 2;
}

// The tasklet call's callable test 0144E990 (IFunction slot +0x98, CanBeCalledFromTasklets), for every function a
// tasklet calls. A marked native runs inline only in the section, while the update does not hold the freeze lock on
// another thread (an overlap also turns every mark off for the session), while its stack has no write pending, and
// when its test and pending work allow; else it queues, the vanilla path.
bool Check(uintptr_t fn, uintptr_t stack, uintptr_t rbp) {
    const bool r = Call<bool>(Virtual(fn, 0x98), fn);
    // A script function (always callable): its natives are checked one by one.
    if (!g_ready || !r || Virtual(fn, 0x98) == Addr(aScriptCallable)) return r;
    const Row& k = KindOf(fn);
    if (k.kind == kPureKind || k.kind == kOther) return true;
    if (g_stopped) return false;  // refused before Stop has cleared the marks
    // The game's task posts run inline while aTaskInline is 0 (a data reload, exit): then nothing runs inline here.
    if (!g_inSection || !Read<uint8_t>(Addr(aTaskInline))) return false;
    if (const int beside = UpdateBeside()) {
        if (beside == 1) InterlockedIncrement64(&g_frozen);
        else InterlockedIncrement64(&g_overlap), Stop("overlap: the VM update ran beside a tasklet call");
        return false;
    }
    const bool neutral = k.kind == kNeutral;  // no ledger mark and no pending work: only its test
    if (!neutral && Ledger(stack, 0)) return InterlockedIncrement64(&g_ordered), false;
    if (k.test && !TestOk(k.test, rbp)) return InterlockedIncrement64(&g_refused[k.test]), false;
    if (neutral) return true;
    if (k.pend && !PendOk(k.pend, rbp)) return InterlockedIncrement64(&g_pended), false;
    if (k.guard & kExtra) t_selfFn = fn, t_selfStack = stack, t_self = ObjectForm(Read<uintptr_t>(rbp - 0xC0));
    return true;
}

// While FastModeInstall marks, Mark's call of IFunction slot +0xA0 (SetCallableFromTasklets; 01446483, a call site
// only the VM's slot 25 uses, which also sees SKSE's natives) goes here, to record the IFunction marked.
volatile uintptr_t g_marked = 0;
const char kMarkCall[] = "\xFF\x90\xA0\x00\x00\x00";  // call [rax+0xA0]
void Record(uintptr_t fn, bool callable) {
    g_marked = fn;
    Call<void>(Virtual(fn, 0xA0), fn, callable);
}
// The IFunction's code is the game's or SKSE's, the code the audit read.
bool Audited(uintptr_t fn) {
    HMODULE m = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(Read<uintptr_t>(fn)), &m);
    return m && (reinterpret_cast<uintptr_t>(m) == g_exe || m == g_skseModule);
}
// Papyrus Tweaks' bSpeedUpNativeCalls jumps from just before the callable test's call to its own check, which passes
// any callable native past its exclusions: beside it a mark is a no-op or overrides them. It hooks at plugin load.
bool PapyrusTweaks() { return Read<uint8_t>(Addr(aCheckCall) - 3) == 0xE9; }
bool g_loadHooks = false, g_checkHook = false;
}  // namespace

// The job slot 02011A90 is swapped before WinMain copies it into its job list, the native call and the push hooked
// before any script runs. The call site: lea rdx,[rbp-0x80] (the stack's smart pointer), call [rax+0x78]; the stub
// repeats the lea and jumps to NativeCall (the fifth argument stays at [rsp+0x28]).
void FastModeAtLoad() {
    if (!Ini("FastMode", 1)) return void(Line("FastMode=0: the VM update job, the native call and the push stay the game's"));
    if (!Swap(Addr(aJobSlot), aVmJob, reinterpret_cast<void*>(&RoundsJob))) Line("the VM update job slot is not the game's: FastMode off");
    if (!CallSite(aNativeCall, "\x48\x8D\x55\x80\xFF\x50\x78", 7, "\x48\x8D\x55\x80", 4, reinterpret_cast<void*>(&NativeCall), true))
        return void(Line("AttemptFunctionCall's native call is not the game's: FastMode off"));
    g_loadHooks = Swap(Addr(aPush), aPushFn, reinterpret_cast<void*>(&Push));
    if (!g_loadHooks) Line("the task-queue push is not the game's: FastMode off");
}

// The callable test's call goes to Check through a stub that also passes the stack (rbx) in rdx and
// AttemptFunctionCall's frame (rbp) in r8. Patched at SKSE's PostPostLoad: every plugin's load is done (beside Papyrus
// Tweaks' jump the call is left; FastModeInstall says so) and no script has run, so the call may span two qwords.
// Check passes the game's answer through until the rows are recorded.
void FastModeAtPostPostLoad() {
    if (!g_loadHooks || PapyrusTweaks()) return;
    g_checkHook = CallSite(aCheckCall, "\xFF\x90\x98\x00\x00\x00", 6, "\x48\x8B\xD3\x49\x89\xE8", 6,  // mov rdx,rbx; mov r8,rbp
                           reinterpret_cast<void*>(&Check), true);
    if (!g_checkHook) Line("the callable test is not the game's: FastMode off");
}

// Marks only with every hook in place: RoundsJob still in the job slot, the call, the push, the callable test and
// the recorder. One fast mode at a time: off beside Papyrus Tweaks'.
void FastModeInstall() {
    const bool pt = PapyrusTweaks();
    if (pt) Line("Papyrus Tweaks' native speed-up at the callable test: FastMode off, tasklet marks left to it");
    const bool fast = !pt && g_loadHooks && g_checkHook && Read<uintptr_t>(Addr(aJobSlot)) == reinterpret_cast<uintptr_t>(&RoundsJob) &&
                      CallSite(aMarkCall, kMarkCall, 6, "", 0, reinterpret_cast<void*>(&Record), false);
    if (!pt && Ini("FastMode", 1) && !fast)
        Line("FastMode: off, the VM update job, a hook or the mark recorder is not in place (not the game's code, or no stub page)");
    Line("FastMode=%d", fast);
    if (!fast) return;
    const auto mark = [](const Row& r, bool callable) { Call<void>(Virtual(g_vm, 25 * 8), g_vm, r.script, "", r.name, callable); };
    // Two passes: the first records each row's function with the row marked false (queued, the safe state; pure rows
    // stay true), so Check knows every row before the second pass marks one callable.
    int marks = 0;
    const auto pass = [&](bool callable) {
        for (const Row& r : kRows) {
            bool held = false;  // stays queued on this game version
            for (const auto& q : g_ver->queued) held |= q[0] && !strcmp(q[0], r.script) && !strcmp(q[1], r.name);
            const bool on = !held && (r.kind == kPureKind || (callable && (r.kind != kOther || r.post & oVanilla)));
            g_marked = 0;
            mark(r, on);
            const uintptr_t fn = g_marked;
            if (fn && !Audited(fn)) {  // another plugin's replacement: queued, as the first pass set it
                if (on) mark(r, false), Line("mark: %s.%s is another plugin's code: it queues", r.script, r.name);
            } else if (callable) marks += on && r.kind != kPureKind;
            else if (!fn) Line("mark: %s.%s not found", r.script, r.name);
            else if (!held && (r.kind != kOther || r.post)) KindSlot(fn) = {fn, &r};
        }
    };
    pass(false);
    g_ready = true;  // until now the call and push hooks passed straight through
    pass(true);
    Write(Addr(aMarkCall), kMarkCall, 6);  // slot 25 is never called again
    Line("tasklet natives marked=%d", marks);
}

}  // namespace ws
