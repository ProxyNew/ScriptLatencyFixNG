// Writing into game code: stubs near the image, code writes, pointer-slot swaps, call-site hooks, the entry detour,
// and the check at each game load of the call sites FastMode relies on. Each hook leaves bytes that are not the game's.
#include "Common.h"

namespace ws {
namespace {
// The next 48-byte stub of one executable page within rel32 reach below the image (85 fit, 4 are used); nullptr: none.
uint8_t* NextStub() {
    static uint8_t* stubs = nullptr;
    for (uintptr_t a = (g_exe - 0x10000000) & ~uintptr_t(0xFFFF); !stubs && a > g_exe - 0x70000000; a -= 0x10000)
        stubs = static_cast<uint8_t*>(VirtualAlloc(reinterpret_cast<void*>(a), 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    if (!stubs) return nullptr;
    uint8_t* const stub = stubs;
    stubs += 48;
    return stub;
}
// Writes jmp [rip+0] followed by the target: 14 bytes.
void AbsJump(uint8_t* at, uintptr_t to) { at[0] = 0xFF, at[1] = 0x25, memset(at + 2, 0, 4), memcpy(at + 6, &to, 8); }
// The first n bytes at code become a call (E8) or jump (E9) to stub, padded with nops; size bytes are written.
bool Redirect(uint8_t* code, uint8_t op, const uint8_t* stub, size_t n, size_t size) {
    uint8_t patch[16];
    memcpy(patch, code, 16);
    memset(patch, 0x90, n);
    patch[0] = op;
    const int32_t rel = static_cast<int32_t>(stub - (code + 5));
    memcpy(patch + 1, &rel, 4);
    return Write(reinterpret_cast<uintptr_t>(code), patch, size);
}
// The watched call sites as written: the native call (registered first) and the callable test. Another plugin
// writing there later (no known instance) would bypass the locks or checks while the marks stay on, so the bytes are
// compared when a save loads or a new game starts (plugins hook at load); a change stops the marks. Main thread only.
struct WatchedSite { const uint8_t* at; size_t n; uint8_t bytes[16]; } g_watched[2];
int g_watchedCount = 0;
}  // namespace

// The single 8-byte store means no thread runs a half-written patch; other writes precede any game thread's use.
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

// A compare-exchange against the game's function: a slot another plugin swapped first is left to it.
bool Swap(uintptr_t slot, At game, void* fn) {
    void* p = reinterpret_cast<void*>(slot);
    void* gameFn = reinterpret_cast<void*>(Addr(game));
    DWORD old;
    VirtualProtect(p, 8, PAGE_READWRITE, &old);
    const bool swapped = InterlockedCompareExchangePointer(static_cast<void* volatile*>(p), fn, gameFn) == gameFn;
    VirtualProtect(p, 8, old, &old);
    return swapped;
}

void CheckWatchedSites() {
    for (int i = 0; i < g_watchedCount; ++i)
        if (memcmp(g_watched[i].at, g_watched[i].bytes, g_watched[i].n)) {
            g_watchedCount = 0;
            Stop(i ? "the callable test's call was changed by another plugin" : "the native call was changed by another plugin");
        }
}

// A call site's n game bytes become a call to a stub that runs the pre bytes and jumps to fn, then nops. Written
// before any game thread runs them (plugin load, PostPostLoad, or Install's own use), so they may span two qwords.
bool CallSite(At site, const char* game, size_t n, const char* pre, size_t preN, void* fn, bool watch) {
    uint8_t* code = reinterpret_cast<uint8_t*>(Addr(site));
    if (memcmp(code, game, n)) return false;
    uint8_t* const stub = NextStub();
    if (!stub) return false;
    memcpy(stub, pre, preN);
    AbsJump(stub + preN, reinterpret_cast<uintptr_t>(fn));
    if (!Redirect(code, 0xE8, stub, n, n)) return false;
    if (watch) {
        WatchedSite& watched = g_watched[g_watchedCount++];
        watched.at = code, watched.n = n, memcpy(watched.bytes, code, n);
    }
    return true;
}

// A function entry's first n bytes (whole, position-independent instructions, 5 to 8 bytes) move to a trampoline
// (*orig, at stub+16, then a jump back), and the entry becomes the 5-byte E9 jump other plugins' hooks chain through,
// to the stub's jump to fn. Entries are 16-aligned, so the jump goes in with one 8-byte store.
bool Detour(At entry, const char* game, size_t n, void* fn, uintptr_t* orig) {
    uint8_t* code = reinterpret_cast<uint8_t*>(Addr(entry));
    if (memcmp(code, game, n)) return false;
    uint8_t* const stub = NextStub();
    if (!stub) return false;
    AbsJump(stub, reinterpret_cast<uintptr_t>(fn));
    memcpy(stub + 16, code, n);
    AbsJump(stub + 16 + n, reinterpret_cast<uintptr_t>(code) + n);
    *orig = reinterpret_cast<uintptr_t>(stub + 16);  // set before the jump is written: a thread entering at once finds it
    return Redirect(code, 0xE9, stub, n, 8);
}

}  // namespace ws
