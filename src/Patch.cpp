// Writing into the game's code: stubs near the image, code writes, pointer-slot swaps, call sites, the entry detour,
// and the load-time check that the call sites FastMode relies on are still ours.
#include "Common.h"

namespace ws {
namespace {
// 48 bytes within rel32 reach below the image, or nullptr.
uint8_t* Stub() {
    static uint8_t* stubs = nullptr;
    for (uintptr_t a = (g_exe - 0x10000000) & ~uintptr_t(0xFFFF); !stubs && a > g_exe - 0x70000000; a -= 0x10000)
        stubs = static_cast<uint8_t*>(VirtualAlloc(reinterpret_cast<void*>(a), 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    return stubs ? (stubs += 48) - 48 : nullptr;
}
// jmp [rip+0] to, 14 bytes.
void AbsJump(uint8_t* at, uintptr_t to) { at[0] = 0xFF, at[1] = 0x25, memset(at + 2, 0, 4), memcpy(at + 6, &to, 8); }
// The first n bytes at c become a call (E8) or jump (E9) to stub and nops; size bytes are written.
bool Redirect(uint8_t* c, uint8_t op, const uint8_t* stub, size_t n, size_t size) {
    uint8_t p[16];
    memcpy(p, c, 16);
    memset(p, 0x90, n);
    p[0] = op;
    const int32_t rel = static_cast<int32_t>(stub - (c + 5));
    memcpy(p + 1, &rel, 4);
    return Write(reinterpret_cast<uintptr_t>(c), p, size);
}
// The watched call sites, as written. Another plugin that writes there afterwards (no known instance) would bypass
// the locks or the checks while the marks stay: when a save loads or a new game starts (plugins hook at load) the
// bytes are compared, and a change stops the marks. Written and read on the main thread only.
struct Ours { const uint8_t* at; size_t n; uint8_t b[16]; } g_ours[2];
int g_oursN = 0;
}  // namespace

// The one store means no thread runs a half-written patch; other writes are made before a game thread runs the bytes.
bool Write(uintptr_t at, const void* bytes, size_t n) {
    void* p = reinterpret_cast<void*>(at);
    DWORD old;
    if (!VirtualProtect(p, n, PAGE_EXECUTE_READWRITE, &old)) return false;
    if (n == 8 && !(at & 7)) InterlockedExchange64(static_cast<volatile LONG64*>(p), *static_cast<const LONG64*>(bytes));
    else memcpy(p, bytes, n);
    VirtualProtect(p, n, old, &old);
    FlushInstructionCache(GetCurrentProcess(), p, n);
    return true;
}

// By compare-exchange against the game's function: a slot another plugin swapped first is left.
bool Swap(uintptr_t slot, At game, void* fn) {
    void* p = reinterpret_cast<void*>(slot);
    void* was = reinterpret_cast<void*>(Addr(game));
    DWORD old;
    VirtualProtect(p, 8, PAGE_READWRITE, &old);
    const bool ok = InterlockedCompareExchangePointer(static_cast<void* volatile*>(p), fn, was) == was;
    VirtualProtect(p, 8, old, &old);
    return ok;
}

void CheckOurs() {
    for (int i = 0; i < g_oursN; ++i)
        if (memcmp(g_ours[i].at, g_ours[i].b, g_ours[i].n)) {
            g_oursN = 0;
            Stop(i ? "the callable test's call was changed by another plugin" : "the native call was changed by another plugin");
        }
}

// A call site's n game bytes become a call to a stub that runs the pre bytes and jumps to fn, then nops. Written
// before any game thread runs them (plugin load, kPostPostLoad, or Install's own use), so they may span two qwords.
bool CallSite(At site, const char* game, size_t n, const char* pre, size_t preN, void* fn, bool watch) {
    uint8_t* c = reinterpret_cast<uint8_t*>(Addr(site));
    uint8_t* stub;
    if (memcmp(c, game, n) || !(stub = Stub())) return false;
    memcpy(stub, pre, preN);
    AbsJump(stub + preN, reinterpret_cast<uintptr_t>(fn));
    if (!Redirect(c, 0xE8, stub, n, n)) return false;
    if (watch) {
        Ours& o = g_ours[g_oursN++];
        o.at = c, o.n = n, memcpy(o.b, c, n);
    }
    return true;
}

// A function entry's first n bytes (whole instructions, position independent, 5 to 8) move to a trampoline (*orig) and
// become the 5-byte E9 other plugins' hooks chain through, to a stub that jumps to fn. Entries are 16-aligned, so
// the jump goes in with one 8-byte store.
bool Detour(At entry, const char* game, size_t n, void* fn, uintptr_t* orig) {
    uint8_t* f = reinterpret_cast<uint8_t*>(Addr(entry));
    uint8_t* jump;
    if (memcmp(f, game, n) || !(jump = Stub())) return false;
    AbsJump(jump, reinterpret_cast<uintptr_t>(fn));
    memcpy(jump + 16, f, n);
    AbsJump(jump + 16 + n, reinterpret_cast<uintptr_t>(f) + n);
    *orig = reinterpret_cast<uintptr_t>(jump + 16);  // before the jump is written: a thread entering at once finds it
    return Redirect(f, 0xE9, jump, n, 8);
}

}  // namespace ws
