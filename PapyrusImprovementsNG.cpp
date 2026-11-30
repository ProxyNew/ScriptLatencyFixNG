// Papyrus Improvements NG 0.3.1: an SKSE
// plugin for Skyrim SE 1.6.1170 without CommonLib. When the data has loaded and the script VM exists it marks the
// natives of kTasklet callable from tasklets through the VM's slot 25, and with Rollover=1 swaps the VM vtable's slot 4
// (VM::Update) so the message slice gets the time VM::Update's other shares leave unused. Switches: PapyrusImprovementsNG.ini
// beside the DLL, optional (TaskletNatives, Rollover, NoStackDumps). Log: PapyrusImprovementsNG.log beside the DLL.
#define NOMINMAX
#include <windows.h>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace {
HANDLE g_log = INVALID_HANDLE_VALUE;
uintptr_t g_exe = 0, g_vm = 0;
bool g_dataLoaded = false, g_installed = false;
char g_dir[MAX_PATH];                              // the DLL's folder, with the trailing backslash
double g_msPerTick = 0;                            // QueryPerformanceCounter's
volatile LONG64 g_rollCalls = 0, g_rollTicks = 0;  // the rollover's extra slices and their time
int g_marks = 0;                                   // the tasklet natives marked

// One line, prefixed with the tick count in milliseconds, in one WriteFile (no lock).
void Line(const char* fmt, ...) {
    char b[1024];
    int n = snprintf(b, sizeof b, "%llu ", GetTickCount64());
    va_list a;
    va_start(a, fmt);
    const int m = vsnprintf(b + n, sizeof b - n - 1, fmt, a);
    va_end(a);
    if (m < 0) return;
    n = n + m > static_cast<int>(sizeof b) - 2 ? static_cast<int>(sizeof b) - 2 : n + m;
    b[n++] = '\n';
    DWORD w = 0;
    if (g_log != INVALID_HANDLE_VALUE) WriteFile(g_log, b, static_cast<DWORD>(n), &w, nullptr);
}

template <class T> T Read(uintptr_t p) { return *reinterpret_cast<volatile T*>(p); }

// Once a minute: the rollover's extra slices and the tasklet natives marked.
DWORD WINAPI CountsLoop(void*) {
    for (;;) {
        Sleep(60000);
        Line("slices rollover=%lld us=%.0f; tasklet natives marked=%d", g_rollCalls, g_rollTicks * g_msPerTick * 1000,
             g_marks);
    }
}

// --- installing -----------------------------------------------------------------------------------------------------
// Readers marked callable from tasklets, so a call runs inline instead of in a later frame's message slice: each
// writes nothing shared and reads state no tasklet writes (natives/PLAN.md section 1); a value read one or more
// frames sooner counts as exact (the maintainer, 29 Nov). A member native on an object whose lock another stack holds
// is still queued to the message slice (AttemptCall 0144E370), mark or not. GetDistance and GetPositionX/Y/Z read
// the position no tasklet-callable native writes (natives/PLAN2.md part 1). Held, unsafe there: GetActorValue,
// IsInFaction, IsInCombat (nothing shows where CombatController is freed).
constexpr const char* kTasklet[][2] = {{"Game", "GetPlayer"}, {"Utility", "GetCurrentRealTime"},
                                       {"Weather", "GetCurrentWeather"}, {"ObjectReference", "Is3DLoaded"},
                                       {"ObjectReference", "GetDistance"}, {"ObjectReference", "GetPositionX"},
                                       {"ObjectReference", "GetPositionY"}, {"ObjectReference", "GetPositionZ"}};

// A BSSpinLock (the VM's typeInfoLock vm+0xC0, its freeze lock vm+0x9384), recursive per thread: Lock 001AF7D0; the
// unlock is inline in its users (01446280): owner thread id at +0, count at +4.
void Lock(uintptr_t at) { reinterpret_cast<void (*)(uintptr_t, const char*)>(g_exe + 0x1AF7D0)(at, nullptr); }
void Unlock(uintptr_t at) {
    auto* l = reinterpret_cast<volatile LONG*>(at);
    if (l[0] != static_cast<LONG>(GetCurrentThreadId())) return;
    if (l[1] != 1) return void(InterlockedDecrement(&l[1]));
    l[0] = 0;
    MemoryBarrier();
    InterlockedCompareExchange(&l[1], 0, 1);
}

// Swaps VM vtable slot s for fn; prev gets what it held. False: it changed while swapping.
bool Swap(uintptr_t* vt, int s, void* fn, uintptr_t& prev) {
    prev = vt[s];
    DWORD old;
    VirtualProtect(&vt[s], 8, PAGE_READWRITE, &old);
    const bool ok = InterlockedCompareExchangePointer(reinterpret_cast<void* volatile*>(&vt[s]), fn,
                                                      reinterpret_cast<void*>(prev)) == reinterpret_cast<void*>(prev);
    VirtualProtect(&vt[s], 8, old, &old);
    return ok;
}

// --- the message-slice rollover (papyrus/LEVERS.md lever 1) ---------------------------------------------------------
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
    if (Read<int32_t>(vm + 0x8278) <= 0 || left < Read<float>(g_exe + 0x1AD282C)) return r;
    Lock(vm + 0x9384);
    if (Read<int32_t>(vm + 0x939C) == 0) {
        uint32_t waiting = 0, queued = 0;  // the slice's stats out-params, unused
        reinterpret_cast<Slice>(g_exe + 0x144F620)(vm, left, &waiting, &queued);
        QueryPerformanceCounter(&t2);
        InterlockedIncrement64(&g_rollCalls);
        InterlockedAdd64(&g_rollTicks, t2.QuadPart - t1.QuadPart);
    }
    Unlock(vm + 0x9384);
    return r;
}

// --- the stack-dump disable (papyrus/l60/PLAN.md lever 2) ------------------------------------------------------------
// BSTEventSink_BSScript::StatsEvent_::Handle: 009C90E1..009C9101 (33 bytes) is the overstress check that sets the dump flag r14b
// (xor 009C90C7, mov r14b,1 at 009C90F9). NOPs there leave r14b 0, so no stack dump starts; both entries (the jne at
// 009C90D7, the jmp at 009C90DF) land on 009C90E1 or 009C9102, and the other paths are not touched. The same bytes
// Papyrus Tweaks NOPs for iStackDumpTimeoutMS=0; written only when they are still the game's.
void NoStackDumps() {
    static const uint8_t kOrig[33] = {0x05, 0x88, 0x13, 0, 0, 0x3B, 0xC5, 0x73, 0x18, 0x8B, 0x86, 0xA4, 0x87, 0, 0, 0x05, 0x60,
                                      0xEA, 0, 0, 0x3B, 0xC5, 0x73, 0x09, 0x41, 0xB6, 0x01, 0x89, 0xAE, 0xA4, 0x87, 0, 0};
    auto* at = reinterpret_cast<uint8_t*>(g_exe + 0x9C90E1);
    if (memcmp(at, kOrig, sizeof kOrig) != 0) return void(Line("NoStackDumps: bytes at 009C90E1 are not the game's (patched by another mod?), left"));
    DWORD old;
    if (!VirtualProtect(at, sizeof kOrig, PAGE_EXECUTE_READWRITE, &old)) return void(Line("NoStackDumps: VirtualProtect failed"));
    memset(at, 0x90, sizeof kOrig);
    VirtualProtect(at, sizeof kOrig, old, &old);
    FlushInstructionCache(GetCurrentProcess(), at, sizeof kOrig);
    Line("NoStackDumps: 33 bytes at 009C90E1 set to NOP");
}

// Runs once both the VM (SKSE's Papyrus callback) and kDataLoaded have been seen, on the thread of the later one.
void Install() {
    if (!g_vm || !g_dataLoaded || g_installed) return;
    g_installed = true;
    uintptr_t* vt = reinterpret_cast<uintptr_t*>(g_exe + 0x1AA0B48);  // VM vtable, ID 252631
    if (Read<uintptr_t>(g_vm) != reinterpret_cast<uintptr_t>(vt)) {
        Line("the script VM's vtable is not exe+1AA0B48: nothing installed");
        return;
    }
    char ini[MAX_PATH];
    snprintf(ini, sizeof ini, "%sPapyrusImprovementsNG.ini", g_dir);
    const bool tasklets = GetPrivateProfileIntA("PapyrusImprovementsNG", "TaskletNatives", 1, ini) != 0;
    const bool rollover = GetPrivateProfileIntA("PapyrusImprovementsNG", "Rollover", 1, ini) != 0;
    Line("TaskletNatives=%d Rollover=%d", tasklets, rollover);
    if (GetPrivateProfileIntA("PapyrusImprovementsNG", "NoStackDumps", 1, ini) != 0) NoStackDumps();
    else Line("NoStackDumps=0: left");
    if (tasklets)
        for (const auto& n : kTasklet) {
            using Mark = void (*)(uintptr_t, const char*, const char*, const char*, bool);  // 01446280, ID 104790
            reinterpret_cast<Mark>(vt[25])(g_vm, n[0], "", n[1], true);
            ++g_marks;
        }
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    g_msPerTick = 1000.0 / static_cast<double>(f.QuadPart);
    uintptr_t prev = 0;
    g_update = reinterpret_cast<Update>(vt[4]);
    if (!rollover) Line("Rollover=0: slot 4 left as it is");
    else if (vt[4] != g_exe + 0x1444210) Line("rollover off: slot 4 is not the game's VM::Update (an earlier swap)");
    else Line("rollover: slot 4 %s", Swap(vt, 4, reinterpret_cast<void*>(&RolloverUpdate), prev)
                                         ? "swapped" : "changed while swapping, not swapped");
    if (const HANDLE t = CreateThread(nullptr, 0, &CountsLoop, nullptr, 0, nullptr)) CloseHandle(t);
}

bool OnVm(uintptr_t vm) {
    g_vm = vm;
    Install();
    return true;
}

struct Message { const char* sender; uint32_t type, dataLen; void* data; };
void OnMessage(Message* m) {
    if (m && m->type == 8) {  // kDataLoaded
        g_dataLoaded = true;
        Install();
    }
}
}  // namespace

extern "C" {
struct VersionData {
    uint32_t dataVersion, pluginVersion;
    char name[256], author[256], supportEmail[252];
    uint32_t versionIndependenceEx, versionIndependence, compatibleVersions[16], seVersionRequired;
};
__declspec(dllexport) VersionData SKSEPlugin_Version = {
    1, (3u << 16) | (1u << 4), "PapyrusImprovementsNG", "", "", 1, 0, {(1u << 24) | (6u << 16) | (1170u << 4)}, 0};

struct SKSEInterface {
    uint32_t skseVersion, runtimeVersion, editorVersion, isEditor;
    void* (*QueryInterface)(uint32_t);
    uint32_t (*GetPluginHandle)();
};
struct PapyrusInterface { uint32_t version; bool (*Register)(bool (*)(uintptr_t)); };
struct MessagingInterface { uint32_t version; bool (*RegisterListener)(uint32_t, const char*, void (*)(Message*)); };

__declspec(dllexport) bool SKSEPlugin_Load(const SKSEInterface* skse) {
    char path[MAX_PATH];
    HMODULE self = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCSTR>(&Line), &self);
    const DWORD n = GetModuleFileNameA(self, path, MAX_PATH);
    if (n > 4 && n < MAX_PATH - 8) {
        memcpy(g_dir, path, n);
        *(strrchr(g_dir, '\\') + 1) = 0;
        strcpy_s(path + n - 4, MAX_PATH - n + 4, ".log");
    }
    g_log = CreateFileA(path, FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    g_exe = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    if (skse->runtimeVersion != SKSEPlugin_Version.compatibleVersions[0]) {
        Line("Papyrus Improvements NG 0.3.1: runtime %08X is not 1.6.1170, nothing installed", skse->runtimeVersion);
        return false;
    }
    Line("Papyrus Improvements NG 0.3.1 for Skyrim SE 1.6.1170");
    auto* pap = static_cast<PapyrusInterface*>(skse->QueryInterface(2));
    auto* msg = static_cast<MessagingInterface*>(skse->QueryInterface(5));
    if (!pap || !msg || !pap->Register(&OnVm) || !msg->RegisterListener(skse->GetPluginHandle(), "SKSE", &OnMessage)) {
        Line("SKSE's Papyrus or messaging interface is missing: nothing installed");
        return false;
    }
    return true;
}
}

BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }
