// The three switches outside FastMode: Rollover, NoStackDumps and ErrorSkipFormat.
#include "Common.h"

namespace ws {
namespace {

// --- Rollover ---------------------------------------------------------------------------------------------------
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
    if (Read<int32_t>(vm + 0x8278) <= 0 || left < Read<float>(Addr(aRollFloor))) return r;
    Lock(vm + 0x9384);
    if (Read<int32_t>(vm + 0x939C) == 0) {
        uint32_t waiting = 0, queued = 0;  // the slice's stats out-params, unused
        reinterpret_cast<Slice>(Addr(aMsgSlice))(vm, left, &waiting, &queued);
        QueryPerformanceCounter(&t2);
        InterlockedIncrement64(&g_rollCalls);
        InterlockedAdd64(&g_rollTicks, t2.QuadPart - t1.QuadPart);
    }
    Unlock(vm + 0x9384);
    return r;
}

// --- ErrorSkipFormat ----------------------------------------------------------------------------------------------
// Every VM error is built by the formatter 0142EB00 (stack, message, severity, out, size: "%s: %s\nstack:" and a line
// per frame into out) and then posted by 0142DD80 (logger, out, severity). Each of the formatter's 65 calls in its 40
// callers passes out straight to that post and to nothing else (read from the decompile). The post counts the
// error per thread (hash table logger+0x70 under the lock logger+0x60, read only by CompiledScriptLoader::GetClass
// 014382B0 through 0142E1E0 and 0142E2C0), writes the text to the Papyrus log when bEnableLogging (byte 02019438) is
// set (logger vfunc +8, 009A43D0), then sends a LogEvent to the sinks of the source at logger+8 (sinks' count at
// logger+0x18, pending adds' at logger+0x30). The logger is the VM's (vm+0x80). The lever does not touch the script.
using FormatFn = uintptr_t (*)(uintptr_t, const char*, uint32_t, char*, uint32_t);
FormatFn g_format = nullptr;

// An empty text when the log is off and no sink is registered (both read every call).
uintptr_t Format(uintptr_t stack, const char* msg, uint32_t sev, char* out, uint32_t size) {
    if (!out || !size) return g_format(stack, msg, sev, out, size);
    const uintptr_t logger = Read<uintptr_t>(g_vm + 0x80);
    if (!Read<uint8_t>(Addr(aLogEnabled)) && !Read<uint32_t>(logger + 0x18) && !Read<uint32_t>(logger + 0x30)) {
        out[0] = 0;
        InterlockedIncrement64(&g_unformatted);
        return 0;
    }
    return g_format(stack, msg, sev, out, size);
}

}  // namespace

void InstallRollover(uintptr_t* vt) {
    uintptr_t prev = 0;
    g_update = reinterpret_cast<Update>(vt[4]);
    if (vt[4] != Addr(aVmUpdate)) Line("rollover off: slot 4 is not the game's VM::Update (an earlier swap)");
    else Line("rollover: slot 4 %s", Swap(vt, 4, reinterpret_cast<void*>(&RolloverUpdate), prev)
                                         ? "swapped" : "changed while swapping, not swapped");
}

// BSTEventSink_BSScript::StatsEvent_::Handle: 009C90E1..009C9101 (33 bytes) is the overstress check that sets the
// dump flag r14b (xor 009C90C7, mov r14b,1 at 009C90F9). NOPs there leave the flag 0, so no stack dump starts; both
// entries (the jne at 009C90D7, the jmp at 009C90DF) land on 009C90E1 or 009C9102, and the other paths are not
// touched. The same bytes Papyrus Tweaks NOPs for iStackDumpTimeoutMS=0; written only when they are still the game's.
void NoStackDumps() {
    auto* at = reinterpret_cast<uint8_t*>(Addr(aOverstress));
    size_t nops = 0;
    while (nops < 33 && at[nops] == 0x90) ++nops;
    if (nops == 33) return void(Line("NoStackDumps: already off (Papyrus Tweaks iStackDumpTimeoutMS=0)"));
    if (memcmp(at, g_ver->dumps, 33) != 0)
        return void(Line("NoStackDumps: the overload check is not the game's (patched by another mod?), left"));
    DWORD old;
    if (!VirtualProtect(at, 33, PAGE_EXECUTE_READWRITE, &old)) return void(Line("NoStackDumps: VirtualProtect failed"));
    memset(at, 0x90, 33);
    VirtualProtect(at, 33, old, &old);
    FlushInstructionCache(GetCurrentProcess(), at, 33);
    Line("NoStackDumps: the overload check's 33 bytes set to NOP");
}

// The formatter's prologue 48 8B C4 55 41 54 (mov rax,rsp; push rbp; push r12) moves whole to the trampoline: the
// detour reaches it by a call, so mov rax,rsp there sees the rsp of a direct call.
void InstallErrorSkipFormat() {
    char why[48] = "";
    if (!Detour(Rva(aErrFormat), "\x48\x8B\xC4\x55\x41\x54", 6, reinterpret_cast<void*>(&Format),
                reinterpret_cast<void**>(&g_format), why))
        return void(Line("ErrorSkipFormat: skipped, the formatter starts%s", why));
    Line("ErrorSkipFormat=1: installed (formatter hooked%s)", why);
}

}  // namespace ws
