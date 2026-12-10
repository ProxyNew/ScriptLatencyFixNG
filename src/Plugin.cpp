// Whirlwind Scripts - Script Lag Improvements 0.8.0: an SKSE plugin for Skyrim SE 1.5.97, 1.6.640, 1.6.1170 and
// 1.7.104 and Skyrim VR 1.4.15, without CommonLib. Lets audited native functions that scripts call run at once on
// the script's thread instead of waiting a frame for the main thread (FastMode), gives the script engine's message
// queue the frame time its other shares leave unused (Rollover), stops the engine's stack dumps under load
// (NoStackDumps) and skips building error texts nothing reads (ErrorSkipFormat). Switches: WhirlwindScripts.ini beside
// the DLL, optional. Log: WhirlwindScripts.log in Documents\My Games\<game>\SKSE.
//
// This file: the SKSE entry points, the log, the ini, the counts line and Install, which runs the rest once the data
// and the script VM exist.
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
bool g_dataLoaded = false, g_installed = false;
}  // namespace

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

// A switch from WhirlwindScripts.ini beside the DLL, d when it is missing.
UINT Ini(const char* k, int d) {
    char ini[MAX_PATH];
    snprintf(ini, sizeof ini, "%sWhirlwindScripts.ini", g_dir);
    return GetPrivateProfileIntA("WhirlwindScripts", k, d, ini);
}

namespace {
// Once a minute: the rollover's extra slices, unformatted errors, and FastMode's overlaps, freezes and refusals.
DWORD WINAPI CountsLoop(void*) {
    for (;;) {
        Sleep(60000);
        char b[512] = "";  // refusals by test (TestOk's numbering), nonzero only
        LONG64 refused = 0;
        for (int t = 1, at = 0; t < kTests; ++t)
            if (const LONG64 n = g_refused[t]; n)
                refused += n, at += _snprintf_s(b + at, sizeof b - at, _TRUNCATE, " t%d=%lld", t, n);
        Line("slices rollover=%lld us=%.0f; errors unformatted=%lld; overlap=%lld frozen=%lld ordered=%lld pended=%lld "
             "refused=%lld%s",
             g_rollCalls, g_rollTicks * g_msPerTick * 1000, g_unformatted, g_overlap, g_frozen, g_ordered, g_pended,
             refused, b);
    }
}

// Runs once both the VM (SKSE's Papyrus callback) and kDataLoaded have been seen, on the thread of the later one.
void Install() {
    if (!g_vm || !g_dataLoaded || g_installed) return;
    g_installed = true;
    auto* vt = reinterpret_cast<uintptr_t*>(Addr(aVmVtable));
    if (Read<uintptr_t>(g_vm) != reinterpret_cast<uintptr_t>(vt)) return void(Line("the script VM's vtable is not the game's: nothing installed"));
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(g_exe + reinterpret_cast<const IMAGE_DOS_HEADER*>(g_exe)->e_lfanew);
    g_imageEnd = g_exe + nt->OptionalHeader.SizeOfImage;
    g_player = reinterpret_cast<uintptr_t (*)(uint32_t)>(Addr(aLookupForm))(0x14);
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    g_msPerTick = 1000.0 / static_cast<double>(f.QuadPart);
    FastModeInstall(vt);
    if (Ini("NoStackDumps", 1)) NoStackDumps();
    else Line("NoStackDumps=0: left");
    if (Ini("ErrorSkipFormat", 1)) InstallErrorSkipFormat();
    else Line("ErrorSkipFormat=0: left");
    if (Ini("Rollover", 1)) InstallRollover(vt);
    else Line("Rollover=0: slot 4 left as it is");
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
    if (m && (m->type == 3 || m->type == 7)) CheckOurs();  // kPostLoadGame, kNewGame
    if (m && m->type == 1) FastModeAtPostPostLoad();  // kPostPostLoad
}
}  // namespace
}  // namespace ws

using namespace ws;
extern "C" {
struct VersionData {
    uint32_t dataVersion, pluginVersion;
    char name[256], author[256], supportEmail[252];
    uint32_t versionIndependenceEx, versionIndependence, compatibleVersions[16], seVersionRequired;
};
__declspec(dllexport) VersionData SKSEPlugin_Version = {
    1, 8u << 16, "WhirlwindScripts", "", "", 1, 0, {Runtime(1, 6, 1170), Runtime(1, 6, 640), Runtime(1, 7, 104)}, 0};

struct SKSEInterface {
    uint32_t skseVersion, runtimeVersion, editorVersion, isEditor;
    void* (*QueryInterface)(uint32_t);
    uint32_t (*GetPluginHandle)();
};
// SKSE64 for 1.5.97 and SKSEVR ask this before Load; SKSE for 1.6 and later reads SKSEPlugin_Version instead.
struct PluginInfo { uint32_t infoVersion; const char* name; uint32_t version; };
__declspec(dllexport) bool SKSEPlugin_Query(const SKSEInterface* skse, PluginInfo* info) {
    info->infoVersion = 1, info->name = "WhirlwindScripts", info->version = SKSEPlugin_Version.pluginVersion;
    return !skse->isEditor;
}
struct PapyrusInterface { uint32_t version; bool (*Register)(bool (*)(uintptr_t)); };
struct MessagingInterface { uint32_t version; bool (*RegisterListener)(uint32_t, const char*, void (*)(Message*)); };

__declspec(dllexport) bool SKSEPlugin_Load(const SKSEInterface* skse) {
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(skse->QueryInterface), &g_skseModule);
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
    // The log goes to Documents\My Games\<game>\SKSE with SKSE's own log, the folder names as CommonLib's log_directory
    // gives them; beside the DLL when that folder is missing.
    wchar_t* docs = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, KF_FLAG_DEFAULT, nullptr, &docs))) {
        wchar_t exe[MAX_PATH], log[MAX_PATH];
        const bool vr = GetModuleFileNameW(nullptr, exe, MAX_PATH) && wcsstr(exe, L"SkyrimVR.exe");
        const wchar_t* game = vr ? L"Skyrim VR"
                            : GetFileAttributesW(L"steam_api64.dll") == INVALID_FILE_ATTRIBUTES ? L"Skyrim Special Edition GOG"
                                                                                                 : L"Skyrim Special Edition";
        if (_snwprintf_s(log, _TRUNCATE, L"%s\\My Games\\%s\\SKSE\\WhirlwindScripts.log", docs, game) > 0)
            g_log = CreateFileW(log, FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    CoTaskMemFree(docs);
    if (g_log == INVALID_HANDLE_VALUE)
        g_log = CreateFileA(path, FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    g_exe = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    if (!(g_ver = FindVersion(skse->runtimeVersion))) {
        Line("Whirlwind Scripts - Script Lag Improvements 0.8.0: runtime %08X is not 1.5.97, 1.6.640, 1.6.1170, 1.7.104 or VR 1.4.15, "
             "nothing installed", skse->runtimeVersion);
        return false;
    }
    Line("Whirlwind Scripts - Script Lag Improvements 0.8.0 for Skyrim %s", g_ver->name);
    auto* pap = static_cast<PapyrusInterface*>(skse->QueryInterface(2));
    auto* msg = static_cast<MessagingInterface*>(skse->QueryInterface(5));
    if (!pap || !msg || !pap->Register(&OnVm) || !msg->RegisterListener(skse->GetPluginHandle(), "SKSE", &OnMessage)) {
        Line("SKSE's Papyrus or messaging interface is missing: nothing installed");
        return false;
    }
    FastModeAtLoad();
    return true;
}
}

BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }
