// Script Latency Fix NG 1.1.0: an SKSE plugin for Skyrim SE 1.5.97, 1.6.640, 1.6.1170 and 1.7.104 and Skyrim VR
// 1.4.15, without CommonLib. FastMode lets audited native functions run at once on the script's thread instead of
// waiting a frame for the main thread; Rollover gives the script engine's message queue the frame time its other
// shares leave unused; NoStackDumps stops the engine's stack dumps under load; ErrorSkipFormat skips building
// error texts nothing reads. Switches: ScriptLatencyFixNG.ini beside the DLL, optional. Common.h lists the files.
// This file: the SKSE entry points, the log, the ini, Install and the counts line. The order of events:
//   SKSEPlugin_Load  the version, the log, the VM and message callbacks, FastMode's early hooks (FastModeAtLoad)
//   PostPostLoad     every plugin has loaded: the callable test's hook (FastModeAtPostPostLoad)
//   VM, DataLoaded   Install, once both are seen: the marks (FastModeInstall) and the three levers
//   each game load   the watched call sites are compared (CheckWatchedSites)
#include "Common.h"
#include <shlobj.h>
#include <cstdarg>
#include <cstdio>
#include <cwchar>
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")

namespace ws {
namespace {
HANDLE g_log = INVALID_HANDLE_VALUE;
HINSTANCE g_self = nullptr;
char g_dir[MAX_PATH];  // the DLL's folder, with the trailing backslash
bool g_dataLoaded = false, g_installed = false;
}  // namespace

// One line, prefixed with the tick count in milliseconds, in a single WriteFile (so no lock is needed).
void Line(const char* fmt, ...) {
    char buf[1024];
    int n = snprintf(buf, sizeof buf, "%llu ", GetTickCount64());
    va_list args;
    va_start(args, fmt);
    const int m = vsnprintf(buf + n, sizeof buf - n - 1, fmt, args);
    va_end(args);
    if (m < 0) return;
    n = n + m > static_cast<int>(sizeof buf) - 2 ? static_cast<int>(sizeof buf) - 2 : n + m;
    buf[n++] = '\n';
    DWORD written = 0;
    if (g_log != INVALID_HANDLE_VALUE) WriteFile(g_log, buf, static_cast<DWORD>(n), &written, nullptr);
}

void Note(const char* fmt, ...) {
    char buf[160];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof buf, fmt, args);
    va_end(args);
    Line("%s", buf);
    const LONG i = InterlockedIncrement(&g_noteCount) - 1;
    if (i < kNotes) memcpy(g_notes[i], buf, sizeof buf);
}

UINT Ini(const char* key, int def) {
    char ini[MAX_PATH];
    snprintf(ini, sizeof ini, "%sScriptLatencyFixNG.ini", g_dir);
    return GetPrivateProfileIntA("ScriptLatencyFixNG", key, def, ini);
}

namespace {
// Once a minute: Rollover's extra slices, unformatted errors, and FastMode's overlaps, freezes and refusals.
DWORD WINAPI CountsLoop(void*) {
    for (;;) {
        Sleep(60000);
        char byTest[512] = "";  // refusals by test (the Test enum's numbering), nonzero ones only
        LONG64 refused = 0;
        for (int test = 1, used = 0; test < kTests; ++test) {
            const LONG64 count = g_refused[test];
            if (!count) continue;
            refused += count;
            used += _snprintf_s(byTest + used, sizeof byTest - used, _TRUNCATE, " t%d=%lld", test, count);
        }
        Line("slices rollover=%lld us=%.0f; errors unformatted=%lld; overlap=%lld frozen=%lld ordered=%lld pended=%lld "
             "refused=%lld%s",
             g_rollCalls, g_rollTicks * g_msPerTick * 1000, g_unformatted, g_overlap, g_frozen, g_ordered, g_pended,
             refused, byTest);
    }
}

// Runs once both the VM (SKSE's Papyrus callback) and kDataLoaded have been seen, on the thread of the later one.
void Install() {
    if (!g_vm || !g_dataLoaded || g_installed) return;
    g_installed = true;
    if (Read<uintptr_t>(g_vm) != Addr(aVmVtable)) {
        Note("the script VM is not the game's (another mod?): nothing installed");
        return;
    }
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(g_exe);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(g_exe + dos->e_lfanew);
    g_imageEnd = g_exe + nt->OptionalHeader.SizeOfImage;
    g_player = Call<uintptr_t>(Addr(aLookupForm), 0x14u);
    LARGE_INTEGER freq;
    QueryPerformanceFrequency(&freq);
    g_msPerTick = 1000.0 / static_cast<double>(freq.QuadPart);
    FastModeInstall();
    const struct { const char* name; void (*install)(); } levers[] = {
        {"NoStackDumps", &NoStackDumps}, {"ErrorSkipFormat", &InstallErrorSkipFormat}, {"Rollover", &InstallRollover}};
    for (const auto& lever : levers)
        if (Ini(lever.name, 1)) lever.install();
        else Line("%s=0: left", lever.name);
    if (const HANDLE thread = CreateThread(nullptr, 0, &CountsLoop, nullptr, 0, nullptr)) CloseHandle(thread);
}

bool OnVm(uintptr_t vm) {
    g_vm = vm;
    Install();
    return true;
}

struct Message { const char* sender; uint32_t type, dataLen; void* data; };
void OnMessage(Message* msg) {
    if (!msg) return;
    if (msg->type == 8) {  // kDataLoaded
        g_dataLoaded = true;
        Install();
        MenuInstall();
    }
    if (msg->type == 3 || msg->type == 7) CheckWatchedSites();  // kPostLoadGame, kNewGame
    if (msg->type == 1) FastModeAtPostPostLoad();               // kPostPostLoad
}
}  // namespace
}  // namespace ws

// --- the SKSE ABI ------------------------------------------------------------------------------------------------
using namespace ws;
extern "C" {
struct VersionData {
    uint32_t dataVersion, pluginVersion;
    char name[256], author[256], supportEmail[252];
    uint32_t versionIndependenceEx, versionIndependence, compatibleVersions[16], seVersionRequired;
};
__declspec(dllexport) VersionData SKSEPlugin_Version = {
    1, 1u << 24 | 1u << 16, "ScriptLatencyFixNG", "", "", 1, 0, {Runtime(1, 6, 1170), Runtime(1, 6, 640), Runtime(1, 7, 104)}, 0};

struct SKSEInterface {
    uint32_t skseVersion, runtimeVersion, editorVersion, isEditor;
    void* (*QueryInterface)(uint32_t);
    uint32_t (*GetPluginHandle)();
};
struct PluginInfo { uint32_t infoVersion; const char* name; uint32_t version; };
struct PapyrusInterface { uint32_t version; bool (*Register)(bool (*)(uintptr_t)); };
struct MessagingInterface { uint32_t version; bool (*RegisterListener)(uint32_t, const char*, void (*)(Message*)); };

// SKSE64 for 1.5.97 and SKSEVR ask this before Load; SKSE for 1.6 and later reads SKSEPlugin_Version instead.
__declspec(dllexport) bool SKSEPlugin_Query(const SKSEInterface* skse, PluginInfo* info) {
    info->infoVersion = 1, info->name = "ScriptLatencyFixNG", info->version = SKSEPlugin_Version.pluginVersion;
    return !skse->isEditor;
}

__declspec(dllexport) bool SKSEPlugin_Load(const SKSEInterface* skse) {
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(skse->QueryInterface), &g_skseModule);
    char path[MAX_PATH];  // the DLL's path, then the fallback log's beside it
    const DWORD n = GetModuleFileNameA(g_self, path, MAX_PATH);
    if (n > 4 && n < MAX_PATH - 8) {
        memcpy(g_dir, path, n);
        *(strrchr(g_dir, '\\') + 1) = 0;
        strcpy_s(path + n - 4, MAX_PATH - n + 4, ".log");
    }
    // The log goes to Documents\My Games\<game>\SKSE with SKSE's own log (folder names as CommonLib's
    // log_directory gives them); beside the DLL when that folder is missing.
    wchar_t* docs = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, KF_FLAG_DEFAULT, nullptr, &docs))) {
        wchar_t exe[MAX_PATH], log[MAX_PATH];
        const bool vr = GetModuleFileNameW(nullptr, exe, MAX_PATH) && wcsstr(exe, L"SkyrimVR.exe");
        const bool gog = GetFileAttributesW(L"steam_api64.dll") == INVALID_FILE_ATTRIBUTES;
        const wchar_t* game = vr ? L"Skyrim VR" : gog ? L"Skyrim Special Edition GOG" : L"Skyrim Special Edition";
        if (_snwprintf_s(log, _TRUNCATE, L"%s\\My Games\\%s\\SKSE\\ScriptLatencyFixNG.log", docs, game) > 0)
            g_log = CreateFileW(log, FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    CoTaskMemFree(docs);
    if (g_log == INVALID_HANDLE_VALUE)
        g_log = CreateFileA(path, FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    g_exe = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    g_ver = FindVersion(skse->runtimeVersion);
    if (!g_ver) {
        Line("Script Latency Fix NG 1.1.0: runtime %08X is not 1.5.97, 1.6.640, 1.6.1170, 1.7.104 or "
             "VR 1.4.15, nothing installed", skse->runtimeVersion);
        return false;
    }
    Line("Script Latency Fix NG 1.1.0 for Skyrim %s", g_ver->name);
    auto* papyrus = static_cast<PapyrusInterface*>(skse->QueryInterface(2));      // kInterface_Papyrus
    auto* messaging = static_cast<MessagingInterface*>(skse->QueryInterface(5));  // kInterface_Messaging
    if (!papyrus || !messaging || !papyrus->Register(&OnVm) || !messaging->RegisterListener(skse->GetPluginHandle(), "SKSE", &OnMessage)) {
        Line("SKSE's Papyrus or messaging interface is missing: nothing installed");
        return false;
    }
    FastModeAtLoad();
    return true;
}
}

BOOL WINAPI DllMain(HINSTANCE self, DWORD, LPVOID) {
    g_self = self;
    return TRUE;
}
