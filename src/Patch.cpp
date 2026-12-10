// Writing into the game's code: stubs near the image, 8-byte stores, pointer-slot swaps, call sites and detours, and
// the load-time check that the call sites FastMode relies on are still ours.
#include "Common.h"
#include <cstdio>

namespace ws {

uint8_t* Stub() {
    static uint8_t* stubs = nullptr;
    for (uintptr_t a = (g_exe - 0x10000000) & ~static_cast<uintptr_t>(0xFFFF); !stubs && a > g_exe - 0x70000000; a -= 0x10000)
        stubs = static_cast<uint8_t*>(VirtualAlloc(reinterpret_cast<void*>(a), 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    return stubs ? (stubs += 48) - 48 : nullptr;
}

void AbsJump(uint8_t* at, uintptr_t to) { at[0] = 0xFF, at[1] = 0x25, memset(at + 2, 0, 4), memcpy(at + 6, &to, 8); }

// One write, so no thread runs a half-written patch.
void Store8(uint32_t rva, const uint8_t* bytes) {
    void* f = reinterpret_cast<void*>(g_exe + rva);
    DWORD old;
    VirtualProtect(f, 8, PAGE_EXECUTE_READWRITE, &old);
    InterlockedExchange64(static_cast<volatile LONG64*>(f), *reinterpret_cast<const LONG64*>(bytes));
    VirtualProtect(f, 8, old, &old);
    FlushInstructionCache(GetCurrentProcess(), f, 8);
}

// prev gets what slot s held; false: it changed while swapping.
bool Swap(uintptr_t* slots, int s, void* fn, uintptr_t& prev) {
    prev = slots[s];
    DWORD old;
    VirtualProtect(&slots[s], 8, PAGE_READWRITE, &old);
    const bool ok = InterlockedCompareExchangePointer(reinterpret_cast<void* volatile*>(&slots[s]), fn,
                                                      reinterpret_cast<void*>(prev)) == reinterpret_cast<void*>(prev);
    VirtualProtect(&slots[s], 8, old, &old);
    return ok;
}

// The call site patches FastMode's marks rely on (the native call, the callable test), as written. Another plugin
// that writes there afterwards (no known instance) would bypass the locks or the checks while the marks stay: when a
// save loads or a new game starts (plugins hook at load), the bytes are compared, and a change stops the marks.
namespace {
struct Ours { uintptr_t at; size_t n; uint8_t b[16]; };
Ours g_ours[2];
int g_oursN = 0;  // written and read on the main thread only (plugin load, load messages)
}  // namespace
void CheckOurs() {
    for (int i = 0; i < g_oursN; ++i)
        if (memcmp(reinterpret_cast<void*>(g_ours[i].at), g_ours[i].b, g_ours[i].n)) {
            char why[96];
            _snprintf_s(why, sizeof why, _TRUNCATE, "%08llX was changed by another plugin",
                        static_cast<unsigned long long>(g_ours[i].at - g_exe));
            Stop(why);
            g_oursN = 0;
        }
}

// A call site's n game bytes (from rva) become a call to a stub that runs the pre bytes and jumps to fn, then nops.
// Written before any game thread runs them (plugin load, kPostPostLoad), so the bytes may span two qwords.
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
    if (g_oursN < 2) {
        Ours& o = g_ours[g_oursN++];
        o.at = reinterpret_cast<uintptr_t>(c), o.n = n, memcpy(o.b, c, n);
    }
    return true;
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

}  // namespace ws
