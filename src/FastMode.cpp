// FastMode: marks the audited natives callable from tasklets (FastModeInstall) and keeps every marked call safe.
// The callable test (Check) lets a marked native run at once only inside the section (VmUpdateJob), with no VM
// update running beside it (else every mark goes off), no write of its stack pending in the order ledger, its
// argument test passed (Tests.cpp) and none of its pending work waiting (PendOk, fed by the push hook). Every native
// call runs under the locks its row names (NativeCall). Any refusal queues the call. Terms: Common.h. Addresses in
// comments are 1.6.1170 addresses.
#include "Common.h"

namespace ws {
namespace {
// --- the section and its epochs ----------------------------------------------------------------------------------
// The VM update job 006D2CD0 (job list 3) runs VM::Update and then its tasklets once a frame: the only tasklet pass
// in which the marks are honoured. Vanilla also resumes stacks as tasklets in list 4 (beside the render) and list 6
// (Job_Post_process); there a marked call queues as in vanilla. One thread runs lists 3, 4 and 6 in that order and
// the job waits for its tasklets, so a list-4 or list-6 tasklet never sees the flag set. Each frame's job also
// starts a new epoch: by then Job_Post_process has applied the previous frame's posted work.
volatile LONG g_epoch = 1;
volatile bool g_inSection = false;
void VmUpdateJob(void* a, void* b, void* c, void* d) {
    InterlockedIncrement(&g_epoch);
    g_inSection = true;
    Call<void>(Addr(aVmJob), a, b, c, d);
    g_inSection = false;
}
// The epoch through which work posted now stays unapplied: posted in the section, Job_Post_process applies it this
// frame; anywhere else, by the next section's end at the latest. g_inSection is read first: VmUpdateJob raises the
// epoch before it sets the flag, so a read at the section's start gets the new epoch (one epoch late, which is safe).
LONG PostedUntil() {
    const bool inSection = g_inSection;
    return g_epoch + !inSection;
}
// Raises *at to until, never lowers it.
void RaiseTo(volatile LONG* at, LONG until) {
    for (LONG v = *at; v < until && InterlockedCompareExchange(at, until, v) != v; v = *at) {}
}
// A set of keys, each marked through an epoch, in 2^Bits slots. A key lives in a 16-slot window from its hash; a
// slot whose mark has expired is free for reuse.
template <int Bits> struct EpochMarks {
    struct Mark { uintptr_t key; LONG until; } slots[1 << Bits];
    SRWLOCK lock = SRWLOCK_INIT;
    // Raises key's mark to until (0: only reads it). 1: it was marked; 0: it was not; -1: no free slot for a new mark.
    int Touch(uintptr_t key, LONG until) {
        const LONG epoch = g_epoch;
        const size_t hash = (key >> 4) * 0x9E3779B97F4A7C15ull >> (64 - Bits);
        Mark *found = nullptr, *freeSlot = nullptr;
        until ? AcquireSRWLockExclusive(&lock) : AcquireSRWLockShared(&lock);
        for (size_t i = 0; i < 16 && !found; ++i) {
            Mark& m = slots[(hash + i) & ((1 << Bits) - 1)];
            if (m.key == key) found = &m;
            else if (!freeSlot && (!m.key || m.until < epoch)) freeSlot = &m;
        }
        const bool marked = found && found->until >= epoch;
        if (found && until > found->until) found->until = until;
        else if (!found && until && freeSlot) *freeSlot = {key, until};
        until ? ReleaseSRWLockExclusive(&lock) : ReleaseSRWLockShared(&lock);
        return until && !found && !freeSlot ? -1 : marked;
    }
};
// The order ledger: a script's own read must see its own earlier write. Many writers only post their work (the task
// queue, functors, the story manager, the player's teleport request), which the main thread applies after the
// section; in vanilla the script's next call waits for the next frame's message slice and so sees it. So a stack
// that runs a native that may write (any but the table's read, neutral and pure rows) is marked until the posted
// work is applied, on whichever path the native runs (NativeCall), and its marked calls queue meanwhile. Keyed by
// Stack*: a reused stack meets at most an old mark, costing one extra queued call. A read of another script's
// pending write may still come one frame early, an order vanilla also gives two scripts.
EpochMarks<14> g_ledger;
// Raises the stack's mark to until (0: only reads it); true if it was marked. A full window stops the marks (safe).
bool Ledger(uintptr_t stack, LONG until) {
    const int marked = g_ledger.Touch(stack, until);
    if (marked < 0) Stop("order ledger full");
    return marked != 0;
}
// Pending work, each as the epoch through which it stays unapplied: by task type, by Post bit ([0] oQuest,
// [1] oFunctor), and the objects task packets name (the qword at +8 or +0x10, the reference or actor most tasks
// carry; a handle there is a small number and never matches). When the object set has no free slot, every object
// counts as pending through that epoch (g_pendingFullUntil, fail safe).
volatile LONG g_taskTypeUntil[128] = {}, g_postUntil[2] = {}, g_pendingFullUntil = 0;
EpochMarks<12> g_pendingObjects;
bool Pending(uintptr_t object) { return object && (g_pendingFullUntil >= g_epoch || g_pendingObjects.Touch(object, 0) > 0); }

// --- the natives table -------------------------------------------------------------------------------------------
// One row per audited native (natives.tsv carries each row's audit reason; the columns are in Common.h). A kOther
// row with no post is not recorded; with a post, its posts are recorded and it is marked as the game marks it.
struct Row { const char* script; const char* name; uint8_t kind, guard, test; uint16_t pend; uint8_t post; };
constexpr Row kRows[] = {
#include "Natives.inc"
};
constexpr Row kUnlisted = {"", "", kOther, 0, 0, 0, 0};
// The recorded rows by IFunction, open addressing, written only before g_ready. About 540 natives in 2048 slots:
// the probe stays short and the table never fills (a full one would loop forever).
struct { uintptr_t fn; const Row* row; } g_rowByFn[2048];
volatile bool g_ready = false;  // the rows are recorded
volatile LONG g_stopped = 0;    // an overlap, a full ledger or a changed call site: the marks are off for the session
auto& RowSlot(uintptr_t fn) {   // fn's slot, or the free one where it goes
    size_t i = (fn >> 4) * 0x9E3779B97F4A7C15ull >> 53;
    while (g_rowByFn[i].fn && g_rowByFn[i].fn != fn) i = (i + 1) & 2047;
    return g_rowByFn[i];
}
const Row& RowOf(uintptr_t fn) {
    const Row* row = RowSlot(fn).row;
    return row ? *row : kUnlisted;
}
}  // namespace

// Clears the mark (IFunction byte +0x41) of every recorded row FastMode marked; the game's own marks stay.
void Stop(const char* why) {
    if (InterlockedExchange(&g_stopped, 1)) return;
    for (const auto& entry : g_rowByFn)
        if (entry.fn && entry.row->kind != kPureKind && entry.row->kind != kOther)
            *reinterpret_cast<volatile uint8_t*>(entry.fn + 0x41) = 0;
    Note("%s; FastMode off for the session", why);
}
bool FastModeStopped() { return g_stopped; }

namespace {
// --- the hooks ---------------------------------------------------------------------------------------------------
// Slot 1 of the task queue's vtable, 01896478: every task post reaches it, whether the poster calls the queue's push
// (AE) or inlines it (1.5.97, VR). A slot rather than the push's entry, so another plugin's hook of the push still
// chains. Records the task's type and the objects it names as pending.
char Push(uintptr_t queue, uintptr_t packet) {
    if (g_ready) {
        const LONG until = PostedUntil();
        RaiseTo(&g_taskTypeUntil[Read<uint32_t>(packet) & 127], until);
        for (uintptr_t at = 8; at <= 0x10; at += 8) {
            const uintptr_t object = Read<uintptr_t>(packet + at);
            if (object > 0xFFFFFFFF && !(object & 7) && g_pendingObjects.Touch(object, until) < 0)
                RaiseTo(&g_pendingFullUntil, until);
        }
    }
    return Call<char>(Addr(aPushFn), queue, packet);
}

// AttemptFunctionCall's call of the function itself (0144EAF6, IFunction::Call, slot +0x78), on every path a native
// runs: inline on a tasklet, in the message slice, or as a suspended call the resume share runs later. A native that
// may write marks its stack and its posts here: through this epoch in the section, else through the next.
// Locks: a kPX or kPS native runs under the own lock, exclusive or shared. It is taken only here, before any engine
// lock, by a thread that holds none, and never again by a thread that already holds it, so no engine-lock holder
// waits for it and it cannot deadlock. Then the engine's own, released in reverse order: the high-actor list's read
// lock (kHigh), the animation-event registry's lock (kReg), ProcessLists' two (kProc), and self's extra-data list
// read lock (kExtra; only for the inline call Check passed, whose self it knows: a queued call runs in the message
// slice as vanilla does).
SRWLOCK g_ownLock = SRWLOCK_INIT;
thread_local bool t_holdsOwnLock = false;
thread_local uintptr_t t_checkedFn = 0, t_checkedStack = 0, t_checkedSelf = 0;  // the inline call Check passed
int NativeCall(uintptr_t fn, uintptr_t* stack, void* logger, void* vm, uint8_t tasklet) {
    const uintptr_t gameCall = Virtual(fn, 0x78);
    if (g_measure) Waited(*stack);
    uint8_t guard = 0;
    uintptr_t self = 0;
    if (g_ready && Virtual(fn, 0x98) != Addr(aScriptCallable)) {  // not a script function
        const Row& row = RowOf(fn);
        if (row.kind == kOther || row.kind == kWrite) Ledger(*stack, PostedUntil());
        if (row.post & oQuest) RaiseTo(&g_postUntil[0], PostedUntil());
        if (row.post & oFunctor) RaiseTo(&g_postUntil[1], PostedUntil());
        guard = t_holdsOwnLock ? row.guard & ~(kPX | kPS) : row.guard;
        if (t_checkedFn == fn && t_checkedStack == *stack) self = t_checkedSelf;
        t_checkedFn = 0;
    }
    const bool ownLock = guard & (kPX | kPS);
    if (ownLock) {
        t_holdsOwnLock = true;
        if (guard & kPX) AcquireSRWLockExclusive(&g_ownLock);
        else AcquireSRWLockShared(&g_ownLock);
    }
    const uintptr_t registry = guard & kReg ? Read<uintptr_t>(Addr(aAnimRegistry)) : 0;
    const uintptr_t procLists = guard & kProc ? Read<uintptr_t>(Addr(aProcLists)) : 0;
    const uintptr_t extraLock =  // the extra-data list is at +0x48 in a cell, +0x70 in a reference
        guard & kExtra && self ? self + (Read<uint8_t>(self + 0x1A) == 0x3C ? 0x48 : 0x70) + g_ver->off.extraLock : 0;
    if (guard & kHigh) Call<void>(Addr(aReadLock), Addr(aHighLock));
    if (registry) Lock(registry + 0x10);
    if (procLists) { Lock(procLists + 0x100); Lock(procLists + 0x120); }
    if (extraLock) Call<void>(Addr(aReadLock), extraLock);
    const int result = Call<int>(gameCall, fn, stack, logger, vm, tasklet);
    if (extraLock) Call<void>(Addr(aReadUnlock), extraLock);
    if (procLists) { Unlock(procLists + 0x120); Unlock(procLists + 0x100); }
    if (registry) Unlock(registry + 0x10);
    if (guard & kHigh) Call<void>(Addr(aReadUnlock), Addr(aHighLock));
    if (ownLock) {
        if (guard & kPX) ReleaseSRWLockExclusive(&g_ownLock);
        else ReleaseSRWLockShared(&g_ownLock);
        t_holdsOwnLock = false;
    }
    return result;
}

// The pending work that queues a call (Pend in Common.h); each refusal fails safe. Task types: 10 kill, 0x5D and
// 0x5E spell, 0x58 and 0x5F perk, 0x2A combat, 0x0C knock, 0x40 weather, 0x55 model, 0x4E effect.
bool PendOk(uint16_t pend, uintptr_t rbp) {
    static constexpr struct { uint16_t pend; uint8_t task; } kTasks[] = {
        {pKill, 10}, {pSpell, 0x5D}, {pSpell, 0x5E}, {pPerk, 0x58}, {pPerk, 0x5F}, {pCombat, 0x2A}, {pKnock, 0x0C},
        {pWeather, 0x40}, {pModel, 0x55}, {pEffect, 0x4E}};
    const LONG epoch = g_epoch;
    for (const auto& entry : kTasks)
        if (pend & entry.pend && g_taskTypeUntil[entry.task] >= epoch) return false;
    if ((pend & pQuest && g_postUntil[0] >= epoch) || (pend & pFunctor && g_postUntil[1] >= epoch)) return false;
    if (pend & pTeleport && (!g_player || Read<uint8_t>(g_player + g_ver->off.teleport))) return false;  // request pending
    if (pend & pSelf && Pending(ObjectForm(Read<uintptr_t>(rbp - 0xC0)))) return false;
    if (pend & pPlayer && (!g_player || Pending(g_player))) return false;
    return !(pend & pArg0 && Read<uintptr_t>(rbp - 0x60) && Read<uint32_t>(rbp - 0x50) &&
             Pending(ObjectForm(VarObject(Read<uintptr_t>(rbp - 0x60)))));
}

// VM::Update holds the freeze lock vm+0x9384 across its message and resume slices, which run only while the VM runs
// (vm+0x939C is 0) and no freeze is asked (vm+0xA0's slot 1). Returns 0: not held by another thread. 1: held while
// a save freezes or thaws the VM (no natives run). 2: the update runs on another thread beside this tasklet call.
int UpdateBeside() {
    const LONG owner = Read<LONG>(g_vm + 0x9384);
    if (!owner || owner == static_cast<LONG>(GetCurrentThreadId())) return 0;
    const uintptr_t freeze = Read<uintptr_t>(g_vm + 0xA0);
    return Read<int32_t>(g_vm + 0x939C) != 0 || Call<bool>(Virtual(freeze, 8), freeze) ? 1 : 2;
}

// The callable test 0144E990 (IFunction slot +0x98, CanBeCalledFromTasklets) for every function a tasklet calls:
// the game's answer, except that a marked native is refused (queued) unless the rules in this file's header hold.
bool Decide(uintptr_t fn, uintptr_t stack, uintptr_t rbp) {
    const Row& row = RowOf(fn);
    if (row.kind == kPureKind || row.kind == kOther) return true;
    if (g_stopped || g_paused) return false;  // refused in the moment before Stop has cleared the marks; the menu's pause
    // The game's task posts run inline while aTaskInline is 0 (a data reload, exit): then nothing runs inline here.
    if (!g_inSection || !Read<uint8_t>(Addr(aTaskInline))) return false;
    if (const int beside = UpdateBeside()) {
        if (beside == 1) InterlockedIncrement64(&g_frozen);
        else { InterlockedIncrement64(&g_overlap); Stop("overlap: the VM update ran beside a tasklet call"); }
        return false;
    }
    const bool neutral = row.kind == kNeutral;  // no ledger mark and no pending work: only its test
    if (!neutral && Ledger(stack, 0)) { InterlockedIncrement64(&g_ordered); return false; }
    if (row.test && !TestOk(row.test, rbp)) { InterlockedIncrement64(&g_refused[row.test]); return false; }
    if (row.pend && !PendOk(row.pend, rbp)) { InterlockedIncrement64(&g_pended); return false; }
    if (row.guard & kExtra) {  // NativeCall takes self's extra-data lock for this call
        t_checkedFn = fn;
        t_checkedStack = stack;
        t_checkedSelf = ObjectForm(Read<uintptr_t>(rbp - 0xC0));
    }
    return true;
}
bool Check(uintptr_t fn, uintptr_t stack, uintptr_t rbp) {
    const bool callable = Call<bool>(Virtual(fn, 0x98), fn);
    // A script function (always callable): its natives are checked one by one.
    if (!g_ready || Virtual(fn, 0x98) == Addr(aScriptCallable)) return callable;
    const bool atOnce = callable && Decide(fn, stack, rbp);
    if (g_measure) Measured(stack, atOnce);
    return atOnce;
}

// While FastModeInstall marks, the mark's call of IFunction slot +0xA0 (SetCallableFromTasklets; 01446483, a call
// site only the VM's slot 25 uses, which also sees SKSE's natives) goes here, to learn which IFunction was marked.
volatile uintptr_t g_lastMarked = 0;
const char kMarkCall[] = "\xFF\x90\xA0\x00\x00\x00";  // call [rax+0xA0]
void RecordMark(uintptr_t fn, bool callable) {
    g_lastMarked = fn;
    Call<void>(Virtual(fn, 0xA0), fn, callable);
}
// The code the audit read: the IFunction (its vtable) and the native's own body (the callback at +0x50) are the game's
// or SKSE's. A body that starts with a jump is followed once: the game's tail calls (ShowRaceMenu and five other menu
// natives) land in the game, a mod's in-place rewrite (Improved Camera's ForceFirstPerson/ForceThirdPerson, Skyrim
// Souls RE's IsInMenuMode, 10 Dec) lands in its trampoline or DLL.
bool Audited(uintptr_t fn) {
    const auto ours = [](uintptr_t at) {
        HMODULE module = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(at), &module);
        return module && (reinterpret_cast<uintptr_t>(module) == g_exe || module == g_skseModule);
    };
    const uintptr_t body = Read<uintptr_t>(fn + 0x50);
    if (!ours(Read<uintptr_t>(fn)) || !ours(body)) return false;
    const uint8_t first = Read<uint8_t>(body);
    if (first == 0xE9) return ours(body + 5 + Read<int32_t>(body + 1));
    if (first == 0xFF && Read<uint8_t>(body + 1) == 0x25) return ours(Read<uintptr_t>(body + 6 + Read<int32_t>(body + 2)));
    return first != 0xCC;
}
// Papyrus Tweaks' bSpeedUpNativeCalls jumps from just before the callable test's call to its own check, which lets
// any callable native past its own exclusions: beside it a mark would be a no-op or override them. It hooks at
// plugin load.
bool PapyrusTweaksSpeedUp() { return Read<uint8_t>(Addr(aCheckCall) - 3) == 0xE9; }
bool g_loadHooks = false, g_checkHook = false;  // FastModeAtLoad's and FastModeAtPostPostLoad's hooks are in
}  // namespace

// The job slot 02011A90 is swapped before WinMain copies it into its job list, and the native call and the push are
// hooked before any script runs. The native call site is lea rdx,[rbp-0x80] (the stack's smart pointer); call
// [rax+0x78]. The stub repeats the lea and jumps to NativeCall (the fifth argument stays at [rsp+0x28]).
void FastModeAtLoad() {
    if (!Ini("FastMode", 1)) {
        Line("FastMode=0: the VM update job, the native call and the push stay the game's");
        return;
    }
    // A failed job swap only logs here; FastModeInstall finds the slot is not VmUpdateJob and stays off.
    if (!Swap(Addr(aJobSlot), aVmJob, reinterpret_cast<void*>(&VmUpdateJob))) Note("the VM update job slot is not the game's (another mod?): FastMode off");
    if (!CallSite(aNativeCall, "\x48\x8D\x55\x80\xFF\x50\x78", 7, "\x48\x8D\x55\x80", 4, reinterpret_cast<void*>(&NativeCall), true)) {
        Note("AttemptFunctionCall's native call is not the game's (another mod?): FastMode off");
        return;
    }
    g_loadHooks = Swap(Addr(aPush), aPushFn, reinterpret_cast<void*>(&Push));
    if (!g_loadHooks) Note("the task-queue push is not the game's (another mod?): FastMode off");
}

// The callable test's call goes to Check through a stub that also passes the stack (rbx) in rdx and
// AttemptFunctionCall's frame (rbp) in r8. Patched at SKSE's PostPostLoad: every plugin has loaded (beside Papyrus
// Tweaks' jump the call is left alone, and FastModeInstall says so) and no script has run, so the patch may span two
// qwords. Check passes the game's answer through until the rows are recorded.
void FastModeAtPostPostLoad() {
    if (!g_loadHooks || PapyrusTweaksSpeedUp()) return;
    g_checkHook = CallSite(aCheckCall, "\xFF\x90\x98\x00\x00\x00", 6, "\x48\x8B\xD3\x49\x89\xE8", 6,  // mov rdx,rbx; mov r8,rbp
                           reinterpret_cast<void*>(&Check), true);
    if (!g_checkHook) Note("the callable test is not the game's (another mod?): FastMode off");
}

// Marks only with every hook in place: VmUpdateJob still in the job slot, the native call, the push, the callable
// test and the mark recorder. One fast mode at a time: off beside Papyrus Tweaks' speed-up.
void FastModeInstall() {
    const bool papyrusTweaks = PapyrusTweaksSpeedUp();
    if (papyrusTweaks) Note("Papyrus Tweaks' bSpeedUpNativeCalls is on: FastMode off, its own speed-up runs instead");
    const bool fast = !papyrusTweaks && g_loadHooks && g_checkHook &&
                      Read<uintptr_t>(Addr(aJobSlot)) == reinterpret_cast<uintptr_t>(&VmUpdateJob) &&
                      CallSite(aMarkCall, kMarkCall, 6, "", 0, reinterpret_cast<void*>(&RecordMark), false);
    if (!papyrusTweaks && Ini("FastMode", 1) && !fast)
        Line("FastMode: off, the VM update job, a hook or the mark recorder is not in place (not the game's code, or no stub page)");
    Line("FastMode=%d", fast);
    if (!fast) return;
    g_fastOn = true;
    // The VM's slot 25 sets a mark by script and function name.
    const auto setCallable = [](const Row& row, bool callable) { Call<void>(Virtual(g_vm, 25 * 8), g_vm, row.script, "", row.name, callable); };
    // Two passes: the first records each row's IFunction with the row marked false (queued, the safe state; pure
    // rows stay true), so Check knows every row before the second pass marks any callable.
    int markedCount = 0, foreign = 0;
    const auto pass = [&](bool callable) {
        for (const Row& row : kRows) {
            bool keptQueued = false;  // stays queued on this game version
            for (const auto& q : g_ver->queued) keptQueued |= q[0] && !strcmp(q[0], row.script) && !strcmp(q[1], row.name);
            const bool on = !keptQueued && (row.kind == kPureKind || (callable && (row.kind != kOther || row.post & oVanilla)));
            g_lastMarked = 0;
            setCallable(row, on);
            const uintptr_t fn = g_lastMarked;
            if (fn && !Audited(fn)) {  // another plugin's replacement: queued, as the first pass set it
                if (on) {
                    setCallable(row, false);
                    const uintptr_t body = Read<uintptr_t>(fn + 0x50);
                    HMODULE module = nullptr;
                    char path[MAX_PATH] = "?";
                    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                           reinterpret_cast<LPCSTR>(body), &module)) GetModuleFileNameA(module, path, MAX_PATH);
                    const char* file = strrchr(path, '\\') ? strrchr(path, '\\') + 1 : path;
                    Line("mark: %s.%s is replaced or rewritten by another plugin (its code in %s starts %02X): it queues",
                         row.script, row.name, file, module ? Read<uint8_t>(body) : 0);
                    ++foreign;
                }
            } else if (callable) markedCount += on && row.kind != kPureKind;
            else if (!fn) Line("mark: %s.%s not found", row.script, row.name);
            else if (!keptQueued && (row.kind != kOther || row.post)) RowSlot(fn) = {fn, &row};
        }
    };
    pass(false);
    g_ready = true;  // until now the native-call and push hooks passed straight through
    pass(true);
    Write(Addr(aMarkCall), kMarkCall, 6);  // restores the game's call: slot 25 is never called again
    Line("tasklet natives marked=%d", markedCount);
    if (foreign) Note("%d game calls are replaced or rewritten by another mod: they keep the game's route (the log names them)", foreign);
}

}  // namespace ws
