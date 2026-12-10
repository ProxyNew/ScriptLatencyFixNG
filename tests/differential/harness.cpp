// Differential check of the plugin against a fake game image. Built twice by unity include, once per source tree
// (run.ps1); one run is one scenario (version index, seed, output file, ini folder). The two builds' outputs must
// match line for line, except the plugin's own log lines (they start with the tick count), which are compared by
// template. The fake world lives at fixed addresses, so hashes, table slots and faults are the same in both builds.
// It names these internals of the plugin: Check, NativeCall, Push, VmUpdateJob, RolloverUpdate, Format, PendOk, TestOk,
// kRows (script, name, kind, guard, test, pend, post), g_ownLock, g_log, g_dir, g_skseModule, OnVm, OnMessage,
// Message, CountsLoop, FastModeAtLoad, FastModeAtPostPostLoad and the counters of Common.h.
#include "Common.h"
#include <cstdarg>
#include <cstdio>
#include <string>
#include <vector>

static void HarnessSleep(DWORD ms);
#define Sleep HarnessSleep
#include "Versions.cpp"
#include "Patch.cpp"
#include "Levers.cpp"
#include "Tests.cpp"
#include "FastMode.cpp"
#include "Plugin.cpp"
#undef Sleep
#pragma warning(disable : 4996)

static const uintptr_t kImage = 0x400000000000, kImageSize = 0x3400000;
static const uintptr_t kArena = 0x410000000000, kObj = 0x1400, kObjs = 128;
static const uintptr_t kVm = 0x420000000000, kVmSize = 0x10000;
static const uintptr_t kFn = 0x430000000000, kFnSize = 0x80, kFns = 700;
static const uintptr_t kFrames = 0x440000000000, kFrameSize = 0x200, kFrameN = 256;
static const uintptr_t kStacks = 0x450000000000;
static const uintptr_t kVts = 0x460000000000;  // two form vtables of 0x400 bytes
static const uintptr_t kPackets = 0x470000000000;  // 64 packets of 0x20
static const uintptr_t kFlood = 0x480000000000;  // not mapped: hashed only

static HANDLE g_out = INVALID_HANDLE_VALUE;
static std::string g_trace;
static void Out(const char* fmt, ...) {
    char b[4096];
    va_list a;
    va_start(a, fmt);
    int n = vsnprintf(b, sizeof b - 2, fmt, a);
    va_end(a);
    if (n < 0) n = 0;
    if (n > (int)sizeof b - 2) n = sizeof b - 2;
    b[n++] = '\n';
    DWORD w;
    WriteFile(g_out, b, n, &w, nullptr);
}
static void Trace(const char* fmt, ...) {
    char b[256];
    va_list a;
    va_start(a, fmt);
    vsnprintf(b, sizeof b, fmt, a);
    va_end(a);
    g_trace += b;
    g_trace += ' ';
}
static std::string Name(uintptr_t p) {
    char b[64];
    if (p >= kImage && p < kImage + kImageSize) snprintf(b, 64, "img+%llX", (unsigned long long)(p - kImage));
    else if (p >= kArena && p < kArena + kObj * kObjs) snprintf(b, 64, "o%llu+%llX", (unsigned long long)((p - kArena) / kObj), (unsigned long long)((p - kArena) % kObj));
    else if (p >= kVm && p < kVm + kVmSize) snprintf(b, 64, "vm+%llX", (unsigned long long)(p - kVm));
    else if (p >= kFn && p < kFn + kFnSize * kFns) snprintf(b, 64, "f%llu+%llX", (unsigned long long)((p - kFn) / kFnSize), (unsigned long long)((p - kFn) % kFnSize));
    else if (!p) snprintf(b, 64, "0");
    else snprintf(b, 64, "?");
    return b;
}

// --- random -------------------------------------------------------------------------------------------------------
static uint64_t g_rng = 1;
static uint64_t Rnd() {
    g_rng ^= g_rng << 13, g_rng ^= g_rng >> 7, g_rng ^= g_rng << 17;
    return g_rng;
}
static uint32_t R(uint32_t n) { return (uint32_t)((Rnd() >> 11) % n); }
static uint64_t Mix(uint64_t a, uint64_t b = 0) {
    uint64_t x = a * 0x9E3779B97F4A7C15ull ^ (b + 0x632BE59BD9B4E019ull) * 0xD6E8FEB86659FD93ull;
    x ^= x >> 29, x *= 0xBF58476D1CE4E5B9ull, x ^= x >> 32;
    return x;
}

// --- the fake world -----------------------------------------------------------------------------------------------
struct World {
    bool useQueue, freezeAsked, factionWorld;
    uint32_t holder, src[7];
    uint64_t salt;
    int fnOfRow[700];  // row -> fn object, -1 not found
    int rows;
    int scriptFn, unknownFn;
    bool inJob;
    int depth;
} w;
static uintptr_t Obj(uint32_t i) { return kArena + i * kObj; }
static uintptr_t FnObj(int i) { return kFn + i * kFnSize; }
template <class T> static void Put(uintptr_t p, T v) { memcpy((void*)p, &v, sizeof v); }

static std::vector<uintptr_t> g_spins;  // taken this op: one left held by a fault is cleared, so no thread id stays in the world
static void ClearSpins() {
    for (uintptr_t at : g_spins)
        if (*(volatile LONG*)at == (LONG)GetCurrentThreadId()) ((volatile LONG*)at)[0] = 0, ((volatile LONG*)at)[1] = 0;
    g_spins.clear();
}
static void F_SpinLock(uintptr_t at, const char*) {
    g_spins.push_back(at);
    volatile LONG* l = (volatile LONG*)at;
    const LONG tid = (LONG)GetCurrentThreadId();
    if (l[0] == tid) l[1]++;
    else l[0] = tid, l[1] = 1;
    Trace("SL:%s", Name(at).c_str());
}
static void F_MsgSlice(uintptr_t vm, float left, uint32_t* a, uint32_t* b) {
    Trace("slice:%s:%d", Name(vm).c_str(), left > 500.0f);
    *a = 1, *b = 2;
}
static void F_ReadLock(uintptr_t l) { Trace("RL:%s", Name(l).c_str()); }
static void F_ReadUnlock(uintptr_t l) { Trace("RU:%s", Name(l).c_str()); }
static bool F_ScriptCallable(uintptr_t) { return true; }
static uintptr_t F_LookupForm(uint32_t id) {
    const uint32_t k = id % 61;
    return k < 40 ? Obj(k) : 0;
}
static int F_AvByName(const char* n) { return (int)(Mix((uintptr_t)n, w.salt) % 190) - 8; }
static bool F_UseTaskQueue() { return w.useQueue; }
static uintptr_t F_EventHolder() { return Obj(w.holder); }
static bool F_PerkEntry(uintptr_t a, uint8_t e) { return Mix(a, e ^ w.salt) % 3 == 0; }
static uintptr_t F_Refraction(uintptr_t list) { return Mix(list, w.salt) % 3 == 0; }
static uintptr_t Src(int i) { return w.src[i] ? Obj(w.src[i]) : 0; }
static uintptr_t F_Src0() { return Src(0); }
static uintptr_t F_Src1() { return Src(1); }
static uintptr_t F_Src2() { return Src(2); }
static uintptr_t F_Src3() { return Src(3); }
static uintptr_t F_Src4() { return Src(4); }
static uintptr_t F_Src5() { return Src(5); }
static uintptr_t F_Src6() { return Src(6); }
static bool F_ShoutHasWord(uintptr_t sh, uintptr_t word) { return Mix(sh, word ^ w.salt) % 3 != 0; }
static void F_EmptyDoTrap() {}
static uint64_t F_VmUpdate(uintptr_t vm, float ms) {
    Trace("VmUpdate:%s:%d", Name(vm).c_str(), ms > 500.0f);
    return 7;
}
static char F_PushGame(uintptr_t q, uintptr_t packet) {
    Trace("gamepush");
    return 1;
}
static uintptr_t F_Get3D(uintptr_t self) { return Mix(self, w.salt) % 3 != 0; }
static bool F_FreezeAsked(uintptr_t) { return w.freezeAsked; }
static uintptr_t g_freezeVt[4] = {0, (uintptr_t)&F_FreezeAsked, 0, 0};
static uintptr_t g_freezeObj[2] = {(uintptr_t)g_freezeVt, 0};
// IFunction vtables: audited ones live in this exe (g_skseModule is set to it), the foreign one in the arena region.
static bool F_CanBeCalled(uintptr_t fn) { return Read<uint8_t>(fn + 0x41) != 0; }
static void F_SetCallable(uintptr_t fn, bool on) { Put<uint8_t>(fn + 0x41, on); }
static int F_Body(uintptr_t fn, uintptr_t* stack, void* logger, void* vm, uint8_t tasklet);
static uintptr_t g_vtNative[32], g_vtScript[32];
static void F_VmJob(void*, void*, void*, void*);
static void F_Mark(uintptr_t vm, const char* script, const char* state, const char* name, bool on) {
    for (int i = 0; i < w.rows; ++i)
        if (!strcmp(kRows[i].script, script) && !strcmp(kRows[i].name, name)) {
            if (w.fnOfRow[i] < 0) return;
            // the game's function around the mark call site: sub rsp,28; mov rax,[rcx]; ...; call [rax+A0]; add; ret
            reinterpret_cast<void (*)(uintptr_t, bool)>(Addr(aMarkCall) - 0x10)(FnObj(w.fnOfRow[i]), on);
            return;
        }
}

static void Thunk(At a, void* fn) {
    uint8_t* p = (uint8_t*)Addr(a);
    p[0] = 0xFF, p[1] = 0x25, memset(p + 2, 0, 4);
    memcpy(p + 6, &fn, 8);
}

struct Config {
    int fastMode, rollover, noDumps, errSkip;  // -1: key absent
    bool pt, badJob, badCall, badPush, badCheck, badMark, badSlot4, badFormatter, badVmVt, vmFirst, flood, overlap, tamper;
    int overstress;  // 0 game, 1 nops, 2 garbage
};

// Roles by index, every pointer going to a higher index (no cycles): forms 0..39 (LookupForm), argument arrays
// 40..55, script objects 56..95, the rest generic (event sources 96..111, sinks 112.., the specials 102..105 and
// 121..126). Every other qword is small, or not a canonical address, so a read through it always faults.
static const uint64_t kNoAddr = 0x00FF000000000000ull;
static bool IsScript(uint32_t i) { return i >= 56 && i < 96; }
static bool IsArgs(uint32_t i) { return i >= 40 && i < 56; }
static uintptr_t ScriptObj() { return Obj(56 + R(40)); }
static uintptr_t ArgsObj() { return Obj(40 + R(16)); }
static void GenObject(uint32_t i) {
    const uintptr_t o = Obj(i);
    for (uintptr_t at = 0; at < kObj; at += 8) {
        const uint32_t r = R(100);
        uint64_t v = 0;
        if (r < 35) v = 0;
        else if (r < 43) v = R(4);
        else if (r < 85) v = i + 1 < kObjs ? Obj(i + 1 + R(kObjs - i - 1)) : 0;
        else if (r < 92) {
            static const float f[] = {0.0f, 1.5f, -1.0f, 100.0f};
            const float x = f[R(4)];
            memcpy(&v, &x, 4);
            if (R(2)) v |= (uint64_t)R(8) << 32;
        } else {
            static const uint8_t bytes[] = {0, 1, 2, 0x80, 0x81, 0xFF, 0x3C, 0x0E, 0x10, 7};
            for (int b = 0; b < 8; ++b) v |= (uint64_t)bytes[R(10)] << (b * 8);
        }
        Put(o + at, v);
    }
    static const uint8_t types[] = {0x0B, 0x2B, 0x33, 0x35, 0x3C, 0x3D, 0x3E, 0x3E, 0x3E, 0x3D, 0x4D, 0x55, 0x68, 0x00, 0x3D, 0x3E};
    static const uint8_t factions[] = {0x0B, 0x0B, 0x0B, 0x0B, 0x0B, 0x0B, 0x0B, 0x68, 0x68, 0x68, 0x68, 0x3D, 0x3E, 0x2B, 0x0B, 0x68};
    Put<uint8_t>(o + 0x1A, (w.factionWorld ? factions : types)[R(16)]);
    static const uint32_t ids[] = {0x14, 0xFF000123, 0x00012345, 0x0001A2B3};
    Put<uint32_t>(o + 0x14, ids[R(4)]);
    if (i < 40) {  // a form LookupForm returns: a real vtable
        Put<uintptr_t>(o, kVts + R(2) * 0x400);
        // fields the tests read, biased toward their passing values
        if (R(2)) Put<uint16_t>(o + 0xDC, (uint16_t)(R(3) == 0 ? 0x81 : 1));
        if (R(2)) Put<uintptr_t>(o + 0x248, 0);
        if (R(2)) Put<uintptr_t>(o + 0x160, 0);
        if (R(3) == 0) Put<uint32_t>(o + g_ver->off.lifeState, R(2) ? 0xE00000 : 0x200000);
        if (R(2)) Put<float>(o + g_ver->off.weight, R(2) ? 3.0f : -1.0f);
        if (R(3) == 0) Put<uint8_t>(o + 0x60, (uint8_t)R(4));
        if (R(3) == 0) Put<uint8_t>(o + 0x38, (uint8_t)R(4));
        if (R(2)) Put<uint32_t>(o + 0xE0, R(4));
    } else if (IsScript(i)) {  // a script object: the handle
        const uint32_t r = R(10);
        Put<uint64_t>(o + 0x20, r < 7 ? R(61) : r < 8 ? (0x1000000000000ull | R(61)) : 0x14);
    } else if (IsArgs(i)) {  // an argument array: Variables
        for (uintptr_t at = 0; at < 0x40; at += 0x10) {
            static const uint64_t ty0[] = {0, 0, 1, 2, 2, 2, 2, 3, 4, 4, 5, 5, 5, 0x100, 0x100, 0x100, 0x100, 0x100, 0x101, 0x100};
            static const uint64_t ty1[] = {3, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 5, 0, 2, 0x100, 0x100, 1, 3};
            const uint64_t t = (at ? ty1 : ty0)[R(20)];
            uint64_t v = 0;
            const uint32_t r = R(10);
            if (t == 0x100) v = r < 8 ? ScriptObj() : 0;
            else if (t == 4) {
                static const float f[] = {0.0f, 2.5f, -1.0f, 0.001f};
                const float x = f[R(4)];
                memcpy(&v, &x, 4);
                v |= kNoAddr;
            } else if (t == 3) {
                static const int32_t n[] = {0, 1, -3, 5, -1};
                const int32_t x = n[R(5)];
                memcpy(&v, &x, 4);
                v |= kNoAddr;
            } else if (t == 2) v = kNoAddr | R(4000);  // a "string"
            else v = R(3) ? R(2) : Rnd();
            Put(o + at, t), Put(o + at + 8, v);
        }
    }
    // event-source shape at the offsets the tests use (a holder may be any object)
    static const uint32_t srcAt[] = {0, 0x318, 0x478, 0x630, 0x6E0, 0xD10, 0x10D8};
    if (i >= 96)
        for (uint32_t s : srcAt)
            if (R(8)) {
                Put<uint32_t>(o + s + 0x10, R(3) ? 0 : R(3));
                Put<uint32_t>(o + s + 0x28, R(4) ? 0 : R(3));
                Put<uint64_t>(o + s + 0x48, 0);
                if (R(3)) Put<uintptr_t>(o + s, i + 1 < kObjs ? Obj(i + 1 + R(kObjs - i - 1)) : 0);
                if (R(3)) Put<uintptr_t>(o + s + 0x18, i + 1 < kObjs ? Obj(i + 1 + R(kObjs - i - 1)) : 0);
            }
    if (i >= 112 && R(4)) Put<uintptr_t>(o, R(4) ? kImage + 0x1000 + R(100) * 8 : kNoAddr | 0x7FF000001000ull);  // a sink's vtable
    for (uintptr_t at = 0; at < kObj; at += 8) {
        if (at == 0x10 || (IsScript(i) && at == 0x20)) continue;  // the form ID's qword (its range is reserved), the handle
        const uint64_t v = Read<uint64_t>(o + at);
        const bool object = v >= kArena && v < kArena + kObj * kObjs && (v - kArena) % kObj == 0 && (v - kArena) / kObj > i;
        if (!(v < 0x10000 || object || (v >= kVts && v < kVts + 0x1000) || (v >= kImage && v < kImage + kImageSize))) Put(o + at, v | kNoAddr);
    }
}

static void BuildWorld(const Config& c) {
    memset((void*)kImage, 0, kImageSize);
    auto* dos = (IMAGE_DOS_HEADER*)kImage;
    dos->e_lfanew = 0x80;
    ((IMAGE_NT_HEADERS64*)(kImage + 0x80))->OptionalHeader.SizeOfImage = (DWORD)kImageSize;
    memset((void*)kVm, 0, kVmSize);
    memset((void*)kFn, 0, kFnSize * kFns);
    w.factionWorld = R(5) == 0;
    for (uint32_t i = 0; i < kObjs; ++i) GenObject(i);
    // actor value table: object 89, infos 90..94
    for (int av = 0; av < 0xA4; ++av) Put<uintptr_t>(Obj(121) + 8 + av * 8, Obj(122 + R(5)));
    for (uint32_t i = 122; i < 127; ++i) Put<uint32_t>(Obj(i) + 0x60, (R(2) ? 0 : R(4)) << 18 | R(16));
    // player: form 20
    Put<uint32_t>(Obj(20) + 0x14, 0x14);
    if (R(10)) Put<uint8_t>(Obj(20) + 0x1A, 0x3E);
    Put<uint8_t>(Obj(20) + g_ver->off.teleport, 0);
    // form vtables
    for (int v = 0; v < 2; ++v) {
        for (int s = 0; s < 0x80; ++s) Put<uintptr_t>(kVts + v * 0x400 + s * 8, (uintptr_t)&F_EmptyDoTrap);
        Put<uintptr_t>(kVts + v * 0x400 + 0x380, (uintptr_t)&F_Get3D);
        Put<uintptr_t>(kVts + v * 0x400 + 0x2C0, v ? Addr(aEmptyDoTrap) : kImage + 0x2000);
    }
    w.useQueue = R(2), w.freezeAsked = false, w.holder = 96 + R(16), w.salt = Rnd();
    for (int i = 0; i < 7; ++i) w.src[i] = R(8) ? 96 + R(16) : 0;
    // functions
    Thunk(aSpinLock, &F_SpinLock), Thunk(aMsgSlice, &F_MsgSlice), Thunk(aReadLock, &F_ReadLock);
    Thunk(aReadUnlock, &F_ReadUnlock), Thunk(aScriptCallable, &F_ScriptCallable), Thunk(aLookupForm, &F_LookupForm);
    Thunk(aAvByName, &F_AvByName), Thunk(aUseTaskQueue, &F_UseTaskQueue), Thunk(aEventHolder, &F_EventHolder);
    Thunk(aPerkEntry, &F_PerkEntry), Thunk(aRefraction, &F_Refraction), Thunk(aSoulsTrapped, &F_Src0);
    Thunk(aInventoryEvents, &F_Src1), Thunk(aWordLearned, &F_Src2), Thunk(aShoutHasWord, &F_ShoutHasWord);
    Thunk(aWordUnlockA, &F_Src3), Thunk(aWordUnlockB, &F_Src4), Thunk(aEmptyDoTrap, &F_EmptyDoTrap);
    Thunk(aObjectiveEvents, &F_Src5), Thunk(aQuestEvents, &F_Src6), Thunk(aVmUpdate, &F_VmUpdate);
    Thunk(aVmJob, &F_VmJob), Thunk(aPushFn, &F_PushGame);
    // data
    Put<float>(Addr(aRollFloor), 0.1f);
    Put<uint8_t>(Addr(aLogEnabled), 0);
    Put<uintptr_t>(Addr(aAnimRegistry), Obj(102)), Put<uintptr_t>(Addr(aProcLists), Obj(103));
    Put<uint64_t>(Obj(102) + 0x10, 0), Put<uint64_t>(Obj(103) + 0x100, 0), Put<uint64_t>(Obj(103) + 0x120, 0);
    Put<uintptr_t>(Addr(aAvInfo), Obj(121));
    for (int av = 0; av < 0xA4; ++av) {
        Put<int32_t>(Addr(aAvIndexCur) + av * 4, (int32_t)R(5) - 1);
        Put<int32_t>(Addr(aAvIndexMax) + av * 4, (int32_t)R(5) - 1);
        Put<uintptr_t>(Addr(aAvDerived) + av * 8, R(3) == 0);
    }
    Put<uintptr_t>(Addr(aSky), R(6) ? Obj(104 + R(4)) : 0);
    Put<uintptr_t>(Addr(aCamera), R(6) ? Obj(104 + R(4)) : 0);
    Put<uintptr_t>(Addr(aDataHandler), R(6) ? Obj(96 + R(8)) : 0);
    Put<uint8_t>(Addr(aTaskInline), 1);
    // code sites
    static const uint8_t garbage[33] = {0xCC, 0x90, 0x05};
    static uint8_t nops[33];
    memset(nops, 0x90, 33);
    memcpy((void*)Addr(aOverstress), c.overstress == 0 ? g_ver->dumps : c.overstress == 1 ? nops : garbage, 33);
    if (c.badFormatter) memcpy((void*)Addr(aErrFormat), "\xB8\x2A\x00\x00\x00\xC3\x90\x90", 8);
    else memcpy((void*)Addr(aErrFormat), "\x48\x8B\xC4\x55\x41\x54\x41\x5C\x5D\xB8\x2A\x00\x00\x00\xC3\x90", 16);
    memcpy((void*)Addr(aNativeCall), c.badCall ? "\x48\x8D\x55\x88\xFF\x50\x78" : "\x48\x8D\x55\x80\xFF\x50\x78", 7);
    memcpy((void*)(Addr(aCheckCall) - 3), "\x48\x8B\x01", 3);
    if (c.pt) Put<uint8_t>(Addr(aCheckCall) - 3, 0xE9);
    memcpy((void*)Addr(aCheckCall), c.badCheck ? "\xFF\x90\x90\x00\x00\x00" : "\xFF\x90\x98\x00\x00\x00", 6);
    memcpy((void*)(Addr(aMarkCall) - 0x10), "\x48\x83\xEC\x28\x48\x8B\x01\x90\x90\x90\x90\x90\x90\x90\x90\x90", 16);
    memcpy((void*)Addr(aMarkCall), c.badMark ? "\xFF\x90\xA8\x00\x00\x00" : "\xFF\x90\xA0\x00\x00\x00", 6);
    memcpy((void*)(Addr(aMarkCall) + 6), "\x48\x83\xC4\x28\xC3", 5);
    for (int s = 0; s < 32; ++s) Put<uintptr_t>(Addr(aVmVtable) + s * 8, (uintptr_t)&F_EmptyDoTrap);
    Put<uintptr_t>(Addr(aVmVtable) + 4 * 8, c.badSlot4 ? kImage + 0x3000 : Addr(aVmUpdate));
    if (c.badSlot4) Thunk(static_cast<At>(aVmUpdate), &F_VmUpdate), memcpy((void*)(kImage + 0x3000), (void*)Addr(aVmUpdate), 14);
    Put<uintptr_t>(Addr(aVmVtable) + 25 * 8, (uintptr_t)&F_Mark);
    Put<uintptr_t>(Addr(aJobSlot), c.badJob ? kImage + 0x4000 : Addr(aVmJob));
    if (c.badJob) memcpy((void*)(kImage + 0x4000), (void*)Addr(aVmJob), 14);
    Put<uintptr_t>(Addr(aPush), c.badPush ? kImage + 0x5000 : Addr(aPushFn));
    if (c.badPush) memcpy((void*)(kImage + 0x5000), (void*)Addr(aPushFn), 14);
    // the VM
    Put<uintptr_t>(kVm, c.badVmVt ? kImage + 0x6000 : Addr(aVmVtable));
    Put<uintptr_t>(kVm + 0x80, Obj(105));
    Put<uint32_t>(Obj(105) + 0x18, 0), Put<uint32_t>(Obj(105) + 0x30, 0);
    Put<uintptr_t>(kVm + 0xA0, (uintptr_t)g_freezeObj);
    // IFunctions
    for (int s = 0; s < 32; ++s) g_vtNative[s] = g_vtScript[s] = (uintptr_t)&F_EmptyDoTrap;
    g_vtNative[15] = g_vtScript[15] = (uintptr_t)&F_Body;
    g_vtNative[19] = (uintptr_t)&F_CanBeCalled, g_vtScript[19] = Addr(aScriptCallable);
    g_vtNative[20] = g_vtScript[20] = (uintptr_t)&F_SetCallable;
    const uintptr_t foreignVt = kVts + 0x800;
    memcpy((void*)foreignVt, g_vtNative, sizeof g_vtNative);
    w.rows = (int)(sizeof kRows / sizeof kRows[0]);
    for (int i = 0; i < w.rows; ++i) {
        const uint32_t r = R(100);
        w.fnOfRow[i] = r < 3 ? -1 : i;
        Put<uintptr_t>(FnObj(i), r < 6 ? foreignVt : (uintptr_t)g_vtNative);
        Put<uint8_t>(FnObj(i) + 0x41, R(10) == 0);  // the game's own mark before Install
    }
    w.scriptFn = w.rows, w.unknownFn = w.rows + 1;
    Put<uintptr_t>(FnObj(w.scriptFn), (uintptr_t)g_vtScript);
    Put<uintptr_t>(FnObj(w.unknownFn), (uintptr_t)g_vtNative), Put<uint8_t>(FnObj(w.unknownFn) + 0x41, 1);
    // frames
    for (uintptr_t f = 0; f < kFrameN; ++f) {
        const uintptr_t rbp = kFrames + f * kFrameSize + 0x100;
        memset((void*)(rbp - 0x100), 0, kFrameSize);
        Put<uintptr_t>(rbp - 0xC0, R(20) ? ScriptObj() : 0);
        Put<uintptr_t>(rbp - 0x60, R(10) ? ArgsObj() : 0);
        Put<uint32_t>(rbp - 0x50, w.factionWorld && R(2) ? 2 : R(4));
    }
}

static const char* Target(uintptr_t p) {
    if (p == (uintptr_t)&NativeCall) return "NativeCall";
    if (p == (uintptr_t)&Check) return "Check";
    if (p == (uintptr_t)&Push) return "Push";
    // The job was named RoundsJob before the readability pass; either name builds, so older commits compare too.
    __if_exists(RoundsJob) { if (p == (uintptr_t)&RoundsJob) return "VmUpdateJob"; }
    __if_exists(VmUpdateJob) { if (p == (uintptr_t)&VmUpdateJob) return "VmUpdateJob"; }
    if (p == (uintptr_t)&RolloverUpdate) return "RolloverUpdate";
    if (p == (uintptr_t)&Format) return "Format";
    static char b[40];
    snprintf(b, sizeof b, "%s", Name(p).c_str());
    return b;
}
static std::string Hex(const uint8_t* p, size_t n) {
    std::string s;
    char b[4];
    for (size_t i = 0; i < n; ++i) snprintf(b, 4, "%02X ", p[i]), s += b;
    return s;
}
// A patched call site or entry: the rel32 named by what its stub does.
static void DumpSite(const char* what, At a, size_t n) {
    const uint8_t* c = (const uint8_t*)Addr(a);
    if (c[0] != 0xE8 && c[0] != 0xE9) return Out("site %s: %s", what, Hex(c, n).c_str());
    int32_t rel;
    memcpy(&rel, c + 1, 4);
    const uint8_t* stub = c + 5 + rel;
    std::string s;
    const uint8_t* p = stub;
    while (!(p[0] == 0xFF && p[1] == 0x25 && !p[2] && !p[3] && !p[4] && !p[5]) && p - stub < 32) ++p;
    uintptr_t to;
    memcpy(&to, p + 6, 8);
    s = Hex(stub, p - stub) + "jmp " + Target(to);
    if (c[0] == 0xE9) {  // a detour: the trampoline at +16
        const uint8_t* t = stub + 16;
        const uint8_t* q = t;
        while (!(q[0] == 0xFF && q[1] == 0x25 && !q[2] && !q[3] && !q[4] && !q[5]) && q - t < 32) ++q;
        memcpy(&to, q + 6, 8);
        s += " | tramp " + Hex(t, q - t) + "jmp " + Target(to);
    }
    Out("site %s: %02X <stub> %s| stub %s", what, c[0], Hex(c + 5, n - 5).c_str(), s.c_str());
}
static void DumpPatches(const char* when) {
    Out("-- patches %s", when);
    DumpSite("nativecall", aNativeCall, 7);
    DumpSite("check", aCheckCall, 6);
    Out("site mark: %s", Hex((const uint8_t*)((Addr(aMarkCall)) & ~7ull), 16).c_str());
    DumpSite("formatter", aErrFormat, 8);
    Out("site overstress: %s", Hex((const uint8_t*)Addr(aOverstress), 33).c_str());
    Out("slot job=%s vt4=%s push=%s", Target(Read<uintptr_t>(Addr(aJobSlot))), std::string(Target(Read<uintptr_t>(Addr(aVmVtable) + 32))).c_str(),
        std::string(Target(Read<uintptr_t>(Addr(aPush)))).c_str());
}
static void DumpMarks(const char* when) {
    uint64_t h = 0;
    int on = 0;
    std::string s;
    for (int i = 0; i < w.rows + 2; ++i) {
        const uint8_t b = Read<uint8_t>(FnObj(i) + 0x41);
        h = Mix(h, b + i * 2), on += b != 0;
        s += b ? '1' : '0';
    }
    LONG64 ref = 0;
    for (int t = 0; t < kTests; ++t) ref += g_refused[t] * (t + 1);
    Out("-- marks %s: on=%d hash=%016llX overlap=%lld frozen=%lld ordered=%lld pended=%lld refusedw=%lld unformatted=%lld rollCalls=%lld",
        when, on, (unsigned long long)h, g_overlap, g_frozen, g_ordered, g_pended, ref, g_unformatted, g_rollCalls);
    Out("%s", s.c_str());
}

// --- guarded calls ------------------------------------------------------------------------------------------------
static int SafeTest0(uint8_t t, uintptr_t rbp) {
    __try { return TestOk(t, rbp) ? 1 : 0; } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
static int SafePend0(uint16_t p, uintptr_t rbp) {
    __try { return PendOk(p, rbp) ? 1 : 0; } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
static int SafeCheck0(uintptr_t fn, uintptr_t stack, uintptr_t rbp) {
    __try { return Check(fn, stack, rbp) ? 1 : 0; } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}
static int SafeTest(uint8_t t, uintptr_t rbp) { const int r = SafeTest0(t, rbp); ClearSpins(); return r; }
static int SafePend(uint16_t p, uintptr_t rbp) { const int r = SafePend0(p, rbp); ClearSpins(); return r; }
static int SafeCheck(uintptr_t fn, uintptr_t stack, uintptr_t rbp) { const int r = SafeCheck0(fn, stack, rbp); ClearSpins(); return r; }

static bool g_allowOverlap = false, g_allowTamper = false;
static std::vector<int> g_special;  // rows with a test, a pend or an engine lock
static int PickFn() {
    const uint32_t r = R(40);
    if (r == 0) return w.scriptFn;
    if (r == 1) return w.unknownFn;
    if (r < 22 && !g_special.empty()) return g_special[R((uint32_t)g_special.size())];
    return (int)R(w.rows);
}
static const char* OwnState() {
    if (TryAcquireSRWLockExclusive(&g_ownLock)) return ReleaseSRWLockExclusive(&g_ownLock), "-";
    if (TryAcquireSRWLockShared(&g_ownLock)) return ReleaseSRWLockShared(&g_ownLock), "S";
    return "X";
}
static void DoCall(int fn, uintptr_t stack);
static int F_Body(uintptr_t fn, uintptr_t* stack, void* logger, void* vm, uint8_t tasklet) {
    Trace("body:%s:own=%s:reg=%d:proc=%d,%d:t=%d", Name(fn).c_str(), OwnState(), Read<LONG>(Obj(102) + 0x14), Read<LONG>(Obj(103) + 0x104),
          Read<LONG>(Obj(103) + 0x124), tasklet);
    if (w.depth < 2 && R(12) == 0) {
        ++w.depth;
        Trace("{");
        uintptr_t s = *stack;
        const int inner = PickFn();
        Trace("inner=%d", NativeCall(FnObj(inner), &s, logger, vm, 0));
        Trace("}");
        --w.depth;
    }
    return (int)(Mix(fn, *stack) % 5);
}
static void DoCall(int fn, uintptr_t stack) {
    g_trace.clear();
    uintptr_t s = stack;
    const int r = NativeCall(FnObj(fn), &s, (void*)Obj(105), (void*)kVm, (uint8_t)R(2));
    Out("call f%d s%llX -> %d [%s] reg=%d", fn, (unsigned long long)(stack - kStacks), r, g_trace.c_str(), Read<LONG>(Obj(102) + 0x14));
}
static uintptr_t PickStack() { return kStacks + (R(3) ? R(400) : R(12)) * 0x140; }
static uintptr_t PickFrame() { return kFrames + R(kFrameN) * kFrameSize + 0x100; }
static void Counters() {
    LONG64 ref = 0;
    for (int t = 0; t < kTests; ++t) ref += g_refused[t] * (t + 1);
    Out("  counters ov=%lld fz=%lld or=%lld pe=%lld rf=%lld", g_overlap, g_frozen, g_ordered, g_pended, ref);
}
static DWORD WINAPI CountsThread(void*);
static thread_local int t_countsAllowed = 0;

static void Op() {
    const uint32_t r = R(1000);
    if (r < 330) {
        const int fn = PickFn();
        const uintptr_t stack = PickStack(), rbp = PickFrame();
        g_trace.clear();
        const int c = SafeCheck(FnObj(fn), stack, rbp);
        Out("check f%d s%llX fr%llu -> %d [%s]", fn, (unsigned long long)(stack - kStacks), (unsigned long long)((rbp - kFrames) / kFrameSize), c, g_trace.c_str());
        if (c == 1 && R(8)) DoCall(fn, stack);
        else if (c == 1 && R(2)) DoCall(PickFn(), stack);
        else if (R(4) == 0) DoCall(fn, stack);
        if (R(16) == 0) Counters();
    } else if (r < 400) {
        DoCall(PickFn(), PickStack());
    } else if (r < 520) {
        const uintptr_t packet = kPackets + R(64) * 0x20;
        static const uint32_t types[] = {10, 0x5D, 0x5E, 0x58, 0x5F, 0x2A, 0x0C, 0x40, 0x55, 0x4E, 3, 0x8A, 0x10A, 77};
        Put<uint32_t>(packet, types[R(14)]);
        for (uintptr_t at = 8; at <= 0x10; at += 8) {
            const uint32_t k = R(10);
            Put<uintptr_t>(packet + at, k < 5 ? Obj(R(40)) : k < 6 ? Obj(R(40)) + 4 : k < 8 ? R(100000) : 0);
        }
        g_trace.clear();
        const char c = reinterpret_cast<char (*)(uintptr_t, uintptr_t)>(Read<uintptr_t>(Addr(aPush)))(kVm + 0x100, packet);
        Out("push t=%X a=%s b=%s -> %d [%s]", Read<uint32_t>(packet), Name(Read<uintptr_t>(packet + 8)).c_str(),
            Name(Read<uintptr_t>(packet + 0x10)).c_str(), c, g_trace.c_str());
    } else if (r < 700) {
        const uint8_t t = (uint8_t)(1 + R(kTests - 1));
        const uintptr_t rbp = PickFrame();
        g_trace.clear();
        const int res = SafeTest(t, rbp);
        Out("test t%d fr%llu -> %d [%s]", t, (unsigned long long)((rbp - kFrames) / kFrameSize), res, g_trace.c_str());
    } else if (r < 800) {
        const uint16_t p = R(4) ? (uint16_t)(1u << R(14)) : (uint16_t)R(1 << 14);
        const uintptr_t rbp = PickFrame();
        g_trace.clear();
        const int res = SafePend(p, rbp);
        Out("pend %04X fr%llu -> %d [%s]", p, (unsigned long long)((rbp - kFrames) / kFrameSize), res, g_trace.c_str());
    } else if (r < 880) {
        const uint32_t k = R(12);
        const LONG tid = (LONG)GetCurrentThreadId();
        if (k < 2) Put<LONG>(kVm + 0x9384, R(2) ? tid : 0);
        else if (k < 3) {  // the update lock held by another thread: frozen (a save), or a true overlap when allowed
            Put<LONG>(kVm + 0x9384, tid + 4);
            if (g_allowOverlap && R(3) == 0) Put<int32_t>(kVm + 0x939C, 0), w.freezeAsked = false;
            else if (R(2)) Put<int32_t>(kVm + 0x939C, 1);
            else w.freezeAsked = true;
        } else if (k < 5) {  // a state change only while no other thread holds the lock (else it would be an overlap)
            const LONG owner = Read<LONG>(kVm + 0x9384);
            if (!owner || owner == tid) Put<int32_t>(kVm + 0x939C, R(2)), w.freezeAsked = R(2);
        }
        else if (k < 6) Put<uint8_t>(Addr(aTaskInline), R(3) != 0);
        else if (k < 7) Put<uint8_t>(Obj(20) + g_ver->off.teleport, R(2));
        else if (k < 9) w.salt = Rnd();
        else if (k < 10) w.useQueue = R(2);
        else {  // back to the quiet state
            Put<LONG>(kVm + 0x9384, 0), Put<int32_t>(kVm + 0x939C, 0), w.freezeAsked = false;
            Put<uint8_t>(Addr(aTaskInline), 1), Put<uint8_t>(Obj(20) + g_ver->off.teleport, 0);
        }
        Out("state k=%u owner=%d state=%d freeze=%d inline=%d tele=%d", k, Read<LONG>(kVm + 0x9384) == 0 ? 0 : Read<LONG>(kVm + 0x9384) == tid ? 1 : 2,
            Read<int32_t>(kVm + 0x939C), w.freezeAsked, Read<uint8_t>(Addr(aTaskInline)), Read<uint8_t>(Obj(20) + g_ver->off.teleport));
    } else if (r < 920) {
        const float ms = R(2) ? 1000.0f : -5.0f;
        Put<int32_t>(kVm + 0x8278, (int32_t)R(3) - 1);
        const LONG own = Read<LONG>(kVm + 0x9384);
        Put<LONG>(kVm + 0x9384, 0), Put<LONG>(kVm + 0x9388, 0);  // the update takes the freeze lock itself
        g_trace.clear();
        const uint64_t u = reinterpret_cast<uint64_t (*)(uintptr_t, float)>(Read<uintptr_t>(Addr(aVmVtable) + 32))(kVm, ms);
        Out("update ms=%d waiting=%d -> %llu [%s] lock=%d,%d", ms > 0, Read<int32_t>(kVm + 0x8278), (unsigned long long)u, g_trace.c_str(),
            Read<LONG>(kVm + 0x9384), Read<LONG>(kVm + 0x9388));
        Put<LONG>(kVm + 0x9384, own);
    } else if (r < 970) {
        char out[64] = "x";
        Put<uint8_t>(Addr(aLogEnabled), R(3) == 0);
        Put<uint32_t>(Obj(105) + 0x18, R(3) == 0), Put<uint32_t>(Obj(105) + 0x30, R(4) == 0);
        const uint32_t k = R(6);
        const uintptr_t u = reinterpret_cast<uintptr_t (*)(uintptr_t, const char*, uint32_t, char*, uint32_t)>(Addr(aErrFormat))(
            1, "m", 2, k == 0 ? nullptr : out, k == 1 ? 0 : 64);
        Out("format log=%d sinks=%u,%u k=%u -> %llu out=%d unformatted=%lld", Read<uint8_t>(Addr(aLogEnabled)), Read<uint32_t>(Obj(105) + 0x18),
            Read<uint32_t>(Obj(105) + 0x30), k, (unsigned long long)u, out[0], g_unformatted);
    } else if (r < 985) {
        const uint32_t k = R(8);
        if (k == 0 && g_allowTamper) Put<uint8_t>(Addr(aNativeCall) + 6, 0xCC);
        if (k == 1 && g_allowTamper) Put<uint8_t>(Addr(aCheckCall) + 5, 0xCC);
        Message m = {"SKSE", R(2) ? 3u : 7u, 0, nullptr};
        OnMessage(&m);
        Out("loadmsg k=%u", k);
    } else {
        const HANDLE t = CreateThread(nullptr, 0, &CountsThread, nullptr, 0, nullptr);
        WaitForSingleObject(t, INFINITE);
        CloseHandle(t);
        Out("counts");
    }
}
static void HarnessSleep(DWORD ms) {
    if (ms != 60000) return;
    if (t_countsAllowed-- > 0) return;
    ExitThread(0);
}
static DWORD WINAPI CountsThread(void*) {
    t_countsAllowed = 1;
    return CountsLoop(nullptr);
}
static int g_sectionOps = 0;
static void F_VmJob(void*, void*, void*, void*) {
    Out("job{");
    for (int i = 0; i < g_sectionOps; ++i) Op();
    Out("}job");
}
static void Flood() {
    int writer = -1;
    for (int i = 0; i < w.rows && writer < 0; ++i)
        if (kRows[i].kind == kWrite && kRows[i].guard == 0 && w.fnOfRow[i] >= 0) writer = i;
    Out("flood writer=f%d", writer);
    for (int i = 0; i < 14000; ++i) {
        uintptr_t s = kFlood + (Rnd() % 0x1000000) * 0x140;
        NativeCall(FnObj(writer), &s, nullptr, (void*)kVm, 0);
    }
    for (int i = 0; i < 3500; ++i) {
        Put<uint32_t>(kPackets, 3), Put<uintptr_t>(kPackets + 8, kFlood + (Rnd() % 0x1000000) * 0x40), Put<uintptr_t>(kPackets + 0x10, 0);
        reinterpret_cast<char (*)(uintptr_t, uintptr_t)>(Read<uintptr_t>(Addr(aPush)))(kVm + 0x100, kPackets);
    }
    g_trace.clear();
    DumpMarks("after flood");
}

// A crash outside a guarded call ends the run at once, with no error-reporting window.
static LONG WINAPI Crash(EXCEPTION_POINTERS*) {
    Out("CRASH");
    ExitProcess(3);
}
int main(int argc, char** argv) {
    if (argc < 5) return 2;
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    SetUnhandledExceptionFilter(&Crash);
    const int version = atoi(argv[1]);
    const uint64_t seed = _strtoui64(argv[2], nullptr, 10);
    g_out = CreateFileA(argv[3], GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    g_log = g_out;
    static const uint32_t runtimes[] = {Runtime(1, 6, 1170), Runtime(1, 6, 640), Runtime(1, 7, 104), Runtime(1, 5, 97), Runtime(1, 4, 15)};
    g_ver = FindVersion(runtimes[version]);
    g_rng = Mix(seed, version) | 1;
    const struct { uintptr_t at, size; } maps[] = {{kImage, kImageSize}, {kArena, kObj * kObjs}, {kVm, kVmSize}, {kFn, kFnSize * kFns},
                                                  {kFrames, kFrameSize * kFrameN}, {kVts, 0x1000}, {kPackets, 0x1000}};
    for (const auto& m : maps)
        if (VirtualAlloc((void*)m.at, m.size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE) != (void*)m.at ||
            !VirtualAlloc((void*)(m.at + ((m.size + 0xFFFF) & ~0xFFFFull)), 0x1000000, MEM_RESERVE, PAGE_NOACCESS))  // a run past the end always faults
            return 3;
    if (!VirtualAlloc((void*)0x1400000000ull, 0x100000000ull, MEM_RESERVE, PAGE_NOACCESS)) return 4;  // form ID 0x14 above a qword's low half
    g_exe = kImage;
    g_skseModule = GetModuleHandleA(nullptr);
    Config c = {};
    const bool quiet = seed % 4 == 0;  // every fourth scenario: nothing wrong, everything on
    c.fastMode = quiet || R(8) ? (R(3) ? 1 : -1) : 0;
    c.rollover = quiet || R(8) ? (R(3) ? 1 : -1) : 0;
    c.noDumps = quiet || R(8) ? (R(3) ? 1 : -1) : 0;
    c.errSkip = quiet || R(8) ? (R(3) ? 1 : -1) : 0;
    if (!quiet) {
        c.pt = R(12) == 0, c.badJob = R(14) == 0, c.badCall = R(14) == 0, c.badPush = R(14) == 0, c.badCheck = R(14) == 0;
        c.badMark = R(14) == 0, c.badSlot4 = R(10) == 0, c.badFormatter = R(10) == 0, c.badVmVt = R(25) == 0;
        c.overstress = R(4) == 0 ? 1 + R(2) : 0;
    }
    c.vmFirst = R(2), c.flood = R(4) == 0, c.overlap = R(6) == 0, c.tamper = R(6) == 0;
    // the ini
    snprintf(g_dir, MAX_PATH, "%s\\", argv[4]);
    for (const char* name : {"WhirlwindScripts", "ScriptLatencyFixNG"}) {  // every name the plugin has read its ini by
        char ini[MAX_PATH];
        snprintf(ini, sizeof ini, "%s%s.ini", g_dir, name);
        DeleteFileA(ini);
        FILE* f = nullptr;
        if (!fopen_s(&f, ini, "w")) {
            fprintf(f, "[%s]\n", name);
            if (c.fastMode >= 0) fprintf(f, "FastMode=%d\n", c.fastMode);
            if (c.rollover >= 0) fprintf(f, "Rollover=%d\n", c.rollover);
            if (c.noDumps >= 0) fprintf(f, "NoStackDumps=%d\n", c.noDumps);
            if (c.errSkip >= 0) fprintf(f, "ErrorSkipFormat=%d\n", c.errSkip);
            fclose(f);
        }
    }
    Out("== %s seed=%llu fast=%d roll=%d dumps=%d err=%d pt=%d badJob=%d badCall=%d badPush=%d badCheck=%d badMark=%d badSlot4=%d "
        "badFmt=%d badVmVt=%d over=%d vmFirst=%d flood=%d overlap=%d tamper=%d",
        g_ver->name, (unsigned long long)seed, c.fastMode, c.rollover, c.noDumps, c.errSkip, c.pt, c.badJob, c.badCall, c.badPush, c.badCheck,
        c.badMark, c.badSlot4, c.badFormatter, c.badVmVt, c.overstress, c.vmFirst, c.flood, c.overlap, c.tamper);
    BuildWorld(c);
    // the version's tables
    for (const Version* v = g_ver; v; v = nullptr) {
        std::string s;
        char b[32];
        for (int a = 0; a < kAts; ++a) snprintf(b, sizeof b, "%X ", v->at[a]), s += b;
        Out("at: %s", s.c_str());
        Out("dumps: %s", Hex(v->dumps, 33).c_str());
        Out("off: %X %X %X %X %X %X %X runtime=%08X", v->off.teleport, v->off.process, v->off.lifeState, v->off.combat, v->off.weight,
            v->off.extraLock, v->off.cellLoaded, v->runtime);
        s.clear();
        for (const auto& q : v->queued)
            if (q[0]) s += std::string(q[0]) + "." + q[1] + " ";
        Out("queued: %s", s.c_str());
    }
    {
        uint64_t h = 0;
        for (const auto& r : kRows) {
            for (const char* c = r.script; *c; ++c) h = Mix(h, *c);
            for (const char* c = r.name; *c; ++c) h = Mix(h, *c);
            h = Mix(h, r.kind | r.guard << 8 | r.test << 16 | (uint64_t)r.pend << 24 | (uint64_t)r.post << 40);
        }
        Out("rows n=%d hash=%016llX enums kTests=%d kAts=%d pEffect=%d oVanilla=%d kExtra=%d kPureKind=%d tWaitPos=%d", (int)(sizeof kRows / sizeof kRows[0]),
            (unsigned long long)h, kTests, kAts, pEffect, oVanilla, kExtra, kPureKind, tWaitPos);
    }
    FastModeAtLoad();
    DumpPatches("after load");
    Message m = {"SKSE", 1, 0, nullptr};
    OnMessage(&m);
    DumpPatches("after postpostload");
    // ops before Install: the hooks pass through
    g_sectionOps = 6;
    for (int i = 0; i < 2; ++i) {
        reinterpret_cast<void (*)(void*, void*, void*, void*)>(Read<uintptr_t>(Addr(aJobSlot)))(nullptr, nullptr, nullptr, nullptr);
        for (int k = 0; k < 4; ++k) Op();
    }
    m.type = 8;
    if (c.vmFirst) OnVm(kVm), OnMessage(&m);
    else OnMessage(&m), OnVm(kVm);
    DumpPatches("after install");
    DumpMarks("after install");
    Out("player=%s imageEnd=%s", Name(g_player).c_str(), g_imageEnd == kImage + kImageSize ? "ok" : "bad");
    g_sectionOps = 40;
    for (int i = 0; i < w.rows; ++i)
        if (kRows[i].test || kRows[i].pend || (kRows[i].guard & ~(kPX | kPS))) g_special.push_back(i);
    for (int frame = 0; frame < 60; ++frame) {
        if (c.flood && frame == 30) Flood();
        g_allowOverlap = c.overlap && frame >= 45, g_allowTamper = c.tamper && frame >= 50;
        if (frame % 8 == 7) {  // a quiet frame now and then, so inline calls get through
            Put<LONG>(kVm + 0x9384, 0), Put<int32_t>(kVm + 0x939C, 0), w.freezeAsked = false;
            Put<uint8_t>(Addr(aTaskInline), 1), Put<uint8_t>(Obj(20) + g_ver->off.teleport, 0);
        }
        reinterpret_cast<void (*)(void*, void*, void*, void*)>(Read<uintptr_t>(Addr(aJobSlot)))(nullptr, nullptr, nullptr, nullptr);
        for (int k = 0; k < 12; ++k) Op();
    }
    DumpPatches("at end");
    DumpMarks("at end");
    // every test and every pend bit over every frame
    for (int t = 1; t < kTests; ++t) {
        int yes = 0, no = 0, av = 0;
        uint64_t h = 0;
        for (uintptr_t f = 0; f < kFrameN; ++f) {
            const int r = SafeTest((uint8_t)t, kFrames + f * kFrameSize + 0x100);
            h = Mix(h, r + 2), (r > 0 ? yes : r == 0 ? no : av)++;
        }
        Out("alltests t%d yes=%d no=%d av=%d h=%016llX", t, yes, no, av, (unsigned long long)h);
    }
    for (int b = 0; b < 14; ++b) {
        int yes = 0, no = 0, av = 0;
        for (uintptr_t f = 0; f < kFrameN; ++f) {
            const int r = SafePend((uint16_t)(1 << b), kFrames + f * kFrameSize + 0x100);
            (r > 0 ? yes : r == 0 ? no : av)++;
        }
        Out("allpend %04X yes=%d no=%d av=%d", 1 << b, yes, no, av);
    }
    // directed worlds for the tests random worlds seldom pass: a self and an other form, a reaction list, keyword data
    {
        const uintptr_t self = Obj(1), other = Obj(2), rbp = kFrames + 0x100, args = Obj(40);
        Put<uint64_t>(Obj(56) + 0x20, 1), Put<uint64_t>(Obj(57) + 0x20, 2);
        Put<uintptr_t>(rbp - 0xC0, Obj(56)), Put<uintptr_t>(rbp - 0x60, args);
        int yes[kTests] = {}, no[kTests] = {}, av[kTests] = {};
        uint64_t h = 0;
        for (int k = 0; k < 3000; ++k) {
            static const uint8_t st[] = {0x0B, 0x0B, 0x68, 0x68, 0x3D, 0x3E}, ot[] = {0x0B, 0x0B, 0x68, 0x33, 0x35, 0x3D, 0x3E, 0x2B};
            Put<uint8_t>(self + 0x1A, st[R(6)]), Put<uint8_t>(other + 0x1A, ot[R(8)]);
            Put<uint32_t>(rbp - 0x50, R(4) ? 2 : 1 + R(2) * 2);
            Put<uint64_t>(args, R(6) ? 0x100 : R(6)), Put<uintptr_t>(args + 8, R(8) ? Obj(57) : 0);
            static const uint64_t t1[] = {3, 3, 4, 4, 5, 2};
            static const uint32_t v1[] = {0, 5, 0xFFFFFFFB, 0x40200000, 0x80000000, 1};
            Put<uint64_t>(args + 0x10, t1[R(6)]), Put<uint64_t>(args + 0x18, kNoAddr | v1[R(6)]);
            if (R(6) == 0) Put<uint64_t>(args + 0x18, 0);
            // the list at self+0x38: up to two nodes, items naming other or another form, with a reaction
            Put<uintptr_t>(self + 0x38, R(5) ? Obj(100) : 0), Put<uintptr_t>(self + 0x40, R(2) ? Obj(101) : 0);
            Put<uintptr_t>(Obj(101), R(4) ? Obj(106) : 0), Put<uintptr_t>(Obj(101) + 8, 0);
            Put<uintptr_t>(Obj(100), R(2) ? other : Obj(3)), Put<int32_t>(Obj(100) + 8, (int32_t)R(3) * 5 - 5);
            Put<uintptr_t>(Obj(106), R(2) ? other : Obj(3)), Put<int32_t>(Obj(106) + 8, (int32_t)R(3) * 5 - 5);
            // keyword data at self+0xD0, count at +0xE0
            Put<uintptr_t>(self + 0xD0, R(5) ? Obj(107) : 0), Put<uint32_t>(self + 0xE0, R(4));
            for (int e = 0; e < 3; ++e) Put<uintptr_t>(Obj(107) + e * 0x10, R(3) ? Obj(3 + R(3)) : other);
            w.salt = Rnd(), w.useQueue = R(2);
            for (int t = 1; t < kTests; ++t) {
                const int r = SafeTest((uint8_t)t, rbp);
                h = Mix(h, r + 2 + t * 4), (r > 0 ? yes : r == 0 ? no : av)[t]++;
            }
        }
        std::string line;
        char b[48];
        for (int t = 1; t < kTests; ++t) snprintf(b, sizeof b, "t%d:%d/%d/%d ", t, yes[t], no[t], av[t]), line += b;
        Out("directed h=%016llX %s", (unsigned long long)h, line.c_str());
    }
    g_sectionOps = 0;  // two frames on: every pending mark expired
    for (int i = 0; i < 2; ++i)
        reinterpret_cast<void (*)(void*, void*, void*, void*)>(Read<uintptr_t>(Addr(aJobSlot)))(nullptr, nullptr, nullptr, nullptr);
    for (int b = 0; b < 14; ++b) {
        int yes = 0, no = 0, av = 0;
        for (uintptr_t f = 0; f < kFrameN; ++f) {
            const int r = SafePend((uint16_t)(1 << b), kFrames + f * kFrameSize + 0x100);
            (r > 0 ? yes : r == 0 ? no : av)++;
        }
        Out("allpend2 %04X yes=%d no=%d av=%d", 1 << b, yes, no, av);
    }
    Counters();
    CloseHandle(g_out);
    return 0;
}
