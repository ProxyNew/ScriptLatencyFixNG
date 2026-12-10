// The three switches outside FastMode: Rollover, NoStackDumps and ErrorSkipFormat.
#include "Common.h"

namespace ws {
namespace {
// VM::Update (the VM's slot 4, 01444210) splits its budget in ms into fixed shares (45% the message slice 0144F620,
// 40% resume, 5% each resets, arrays, cleanup); time a share leaves unused is lost. After it, when messages wait
// (vm+0x8278) and at least the slice's floor (0.1 ms) of the budget is left, the slice runs once more with the rest,
// under the freeze lock vm+0x9384 and only while the VM runs (state vm+0x939C 0), as VM::Update runs it. Same FIFO,
// lock and handlers in the same frame: each order is one vanilla gives with a larger share, within vanilla's budget.
uint64_t RolloverUpdate(uintptr_t vm, float ms) {
    LARGE_INTEGER t0, t1, t2;
    QueryPerformanceCounter(&t0);
    const uint64_t r = Call<uint64_t>(Addr(aVmUpdate), vm, ms);
    QueryPerformanceCounter(&t1);
    const float left = ms - static_cast<float>((t1.QuadPart - t0.QuadPart) * g_msPerTick);
    if (Read<int32_t>(vm + 0x8278) <= 0 || left < Read<float>(Addr(aRollFloor))) return r;
    Lock(vm + 0x9384);
    if (Read<int32_t>(vm + 0x939C) == 0) {
        uint32_t waiting = 0, queued = 0;  // the slice's stats out-params, unused
        Call<void>(Addr(aMsgSlice), vm, left, &waiting, &queued);
        QueryPerformanceCounter(&t2);
        InterlockedIncrement64(&g_rollCalls);
        InterlockedAdd64(&g_rollTicks, t2.QuadPart - t1.QuadPart);
    }
    Unlock(vm + 0x9384);
    return r;
}

// Every VM error's text is built by the formatter 0142EB00 (stack, message, severity, out, size); each of its callers
// passes out only to the post, which counts the error, writes the text to the Papyrus log when bEnableLogging is set
// and sends a LogEvent to the sinks of the VM's logger (vm+0x80; sinks' count at +0x18, pending adds' at +0x30). With
// the log off and no sink, both read every call, nothing reads the text: it stays empty. The script is not touched.
uintptr_t g_format = 0;  // the formatter's trampoline
uintptr_t Format(uintptr_t stack, const char* msg, uint32_t sev, char* out, uint32_t size) {
    const uintptr_t logger = Read<uintptr_t>(g_vm + 0x80);
    if (!out || !size || Read<uint8_t>(Addr(aLogEnabled)) || Read<uint32_t>(logger + 0x18) || Read<uint32_t>(logger + 0x30))
        return Call<uintptr_t>(g_format, stack, msg, sev, out, size);
    out[0] = 0;
    InterlockedIncrement64(&g_unformatted);
    return 0;
}
}  // namespace

void InstallRollover() {
    const bool on = Swap(Addr(aVmVtable) + 4 * 8, aVmUpdate, reinterpret_cast<void*>(&RolloverUpdate));
    Line(on ? "Rollover: the VM's slot 4 swapped" : "Rollover: slot 4 is not the game's VM::Update (an earlier swap), left");
}

// The 33 bytes at 009C90E1 in StatsEvent's handler are the overstress check that sets the dump flag; as NOPs they
// leave it 0, so no stack dump starts. Both jumps into the range land on its first byte or just past its end. The
// same bytes Papyrus Tweaks NOPs for iStackDumpTimeoutMS=0; written only when they are still the game's.
void NoStackDumps() {
    uint8_t nops[33];
    memset(nops, 0x90, 33);
    const void* at = reinterpret_cast<const void*>(Addr(aOverstress));
    if (!memcmp(at, nops, 33)) return void(Line("NoStackDumps: already off (Papyrus Tweaks iStackDumpTimeoutMS=0)"));
    if (memcmp(at, g_ver->dumps, 33))
        return void(Line("NoStackDumps: the overload check is not the game's (patched by another mod?), left"));
    Line(Write(Addr(aOverstress), nops, 33) ? "NoStackDumps: the overload check's 33 bytes set to NOP"
                                            : "NoStackDumps: VirtualProtect failed, left");
}

// The formatter's first 6 bytes (mov rax,rsp; push rbp; push r12) move whole to the trampoline: the detour reaches
// it by a call, so mov rax,rsp there sees the rsp of a direct call.
void InstallErrorSkipFormat() {
    const bool on = Detour(aErrFormat, "\x48\x8B\xC4\x55\x41\x54", 6, reinterpret_cast<void*>(&Format), &g_format);
    Line(on ? "ErrorSkipFormat: the formatter hooked" : "ErrorSkipFormat: the formatter is not the game's (or no stub page), left");
}

}  // namespace ws
