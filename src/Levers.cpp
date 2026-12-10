// The three switches outside FastMode, each installed by Plugin.cpp's Install when its ini switch is on (addresses
// in comments are 1.6.1170 addresses):
//   Rollover         gives the VM's message slice the frame time VM::Update's other shares left unused.
//   NoStackDumps     clears the overload check that starts a Papyrus stack dump.
//   ErrorSkipFormat  skips building a script error's text when nothing reads it.
#include "Common.h"

namespace ws {
namespace {
// VM::Update (the VM's vtable slot 4, 01444210) splits its time budget into fixed shares: 45% the message slice
// (0144F620, latent functions returning to their scripts), 40% resuming stacks, 5% each resets, arrays and cleanup;
// time a share leaves unused is lost. After it, when messages wait (count at vm+0x8278) and at least the slice's
// minimum (0.1 ms) is left, the slice runs once more with the rest, under the freeze lock vm+0x9384 and only while
// the VM runs (state vm+0x939C is 0), as VM::Update runs it. Same queue, lock and handlers in the same frame: each
// resulting order is one vanilla gives with a larger share, within vanilla's budget.
uint64_t RolloverUpdate(uintptr_t vm, float ms) {
    LARGE_INTEGER t0, t1, t2;
    QueryPerformanceCounter(&t0);
    const uint64_t result = Call<uint64_t>(Addr(aVmUpdate), vm, ms);
    QueryPerformanceCounter(&t1);
    const float left = ms - static_cast<float>((t1.QuadPart - t0.QuadPart) * g_msPerTick);
    if (Read<int32_t>(vm + 0x8278) <= 0 || left < Read<float>(Addr(aRollFloor))) return result;
    Lock(vm + 0x9384);
    if (Read<int32_t>(vm + 0x939C) == 0) {
        uint32_t waiting = 0, queued = 0;  // the slice's statistics out-parameters, unused
        Call<void>(Addr(aMsgSlice), vm, left, &waiting, &queued);
        QueryPerformanceCounter(&t2);
        InterlockedIncrement64(&g_rollCalls);
        InterlockedAdd64(&g_rollTicks, t2.QuadPart - t1.QuadPart);
    }
    Unlock(vm + 0x9384);
    return result;
}

// Every VM error's text is built by the formatter 0142EB00 (stack, message, severity, out, size). Each caller passes
// out only on to the error post, which counts the error, writes the text to the Papyrus log when bEnableLogging is
// set, and sends a LogEvent to the sinks of the VM's logger (vm+0x80; sink count at +0x18, pending registrations at
// +0x30). With logging off and no sink, both checked on every call, nothing reads the text, so it is left empty.
// The script itself is not affected.
uintptr_t g_formatterTrampoline = 0;  // the formatter's original code (Detour)
uintptr_t Format(uintptr_t stack, const char* msg, uint32_t sev, char* out, uint32_t size) {
    const uintptr_t logger = Read<uintptr_t>(g_vm + 0x80);
    if (!out || !size || Read<uint8_t>(Addr(aLogEnabled)) || Read<uint32_t>(logger + 0x18) || Read<uint32_t>(logger + 0x30))
        return Call<uintptr_t>(g_formatterTrampoline, stack, msg, sev, out, size);
    out[0] = 0;
    InterlockedIncrement64(&g_unformatted);
    return 0;
}
}  // namespace

void InstallRollover() {
    const bool on = Swap(Addr(aVmVtable) + 4 * 8, aVmUpdate, reinterpret_cast<void*>(&RolloverUpdate));
    if (on) Line("Rollover: the VM's slot 4 swapped");
    else Note("Rollover: the VM update is already replaced by another mod: Rollover off");
}

// The 33 bytes at 009C90E1 in the StatsEvent handler are the overstress check that sets the dump flag; as NOPs they
// leave it 0, so no stack dump starts. Both jumps into the range land on its first byte or just past its end. These
// are the bytes Papyrus Tweaks NOPs for iStackDumpTimeoutMS=0; they are written only while still the game's.
void NoStackDumps() {
    uint8_t nops[33];
    memset(nops, 0x90, 33);
    const void* at = reinterpret_cast<const void*>(Addr(aOverstress));
    if (!memcmp(at, nops, 33)) {
        Line("NoStackDumps: already off (Papyrus Tweaks iStackDumpTimeoutMS=0)");
        return;
    }
    if (memcmp(at, g_ver->dumps, 33)) {
        Note("NoStackDumps: the overload check is already patched (Papyrus Tweaks NG: set its iStackDumpTimeoutMS=0, or another mod): NoStackDumps off");
        return;
    }
    Line(Write(Addr(aOverstress), nops, 33) ? "NoStackDumps: the overload check's 33 bytes set to NOP"
                                            : "NoStackDumps: VirtualProtect failed, left");
}

// The formatter's first 6 bytes (mov rax,rsp; push rbp; push r12) move whole to the trampoline. The hook reaches
// the trampoline by a call, so its mov rax,rsp sees the rsp of a direct call to the formatter.
void InstallErrorSkipFormat() {
    const bool on = Detour(aErrFormat, "\x48\x8B\xC4\x55\x41\x54", 6, reinterpret_cast<void*>(&Format), &g_formatterTrampoline);
    if (on) Line("ErrorSkipFormat: the formatter hooked");
    else Note("ErrorSkipFormat: the error formatter is already hooked by another mod: ErrorSkipFormat off");
}

}  // namespace ws
