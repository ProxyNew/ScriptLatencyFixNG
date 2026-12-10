// The optional in-game page and box, drawn by SKSE Menu Framework (SMF) when it is loaded; without it nothing here
// runs and g_measure stays false; with it, measuring runs only while the box is switched on. The page (SMF's menu, "Script Latency Fix NG") switches FastMode off and on for the
// session (g_paused: every marked call queues as in vanilla) and shows the script lag; the box shows the same numbers
// over the game. The measures come from FastMode's own hooks, so every game version has them: Check's answer for each
// native a tasklet calls (run at once, or queued: the stack is stamped) and NativeCall, where a stamped stack's
// queued call finally runs (its wait is the script lag). Nothing here touches game state.
#include "Common.h"
#include <cstdio>

namespace ws {
namespace {
// --- the measures ------------------------------------------------------------------------------------------------
// One stamp per stack whose native call queued: the stack and the time of the first refusal (a later refusal of the
// same call keeps it). A slot stamped over 10 s ago is free again (its stack went away); a full window skips the stamp.
struct Stamp { volatile LONG64 stack, at; };
Stamp g_stamps[4096];
volatile LONG64 g_atOnce = 0, g_queued = 0, g_waitTicks = 0, g_waitN = 0, g_waitMax = 0, g_live = 0;
LONG64 g_freq = 1;
LONG64 Ticks() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }
size_t StampHome(uintptr_t stack) { return (stack >> 4) * 0x9E3779B97F4A7C15ull >> 52; }
Stamp& StampAt(size_t home, size_t i) { return g_stamps[(home + i) & 4095]; }
}  // namespace

void Measured(uintptr_t stack, bool atOnce) {
    if (atOnce) return void(InterlockedIncrement64(&g_atOnce));
    InterlockedIncrement64(&g_queued);
    const size_t home = StampHome(stack);
    for (size_t i = 0; i < 16; ++i)
        if (StampAt(home, i).stack == static_cast<LONG64>(stack)) return;
    const LONG64 now = Ticks(), stale = now - 10 * g_freq;
    for (size_t i = 0; i < 16; ++i) {
        Stamp& s = StampAt(home, i);
        const LONG64 key = s.stack;
        if ((key && s.at >= stale) || InterlockedCompareExchange64(&s.stack, stack, key) != key) continue;
        s.at = now;
        if (!key) InterlockedIncrement64(&g_live);
        return;
    }
}

void Waited(uintptr_t stack) {
    if (!g_live) return;
    const size_t home = StampHome(stack);
    for (size_t i = 0; i < 16; ++i) {
        Stamp& s = StampAt(home, i);
        if (s.stack != static_cast<LONG64>(stack)) continue;
        const LONG64 at = s.at;
        if (InterlockedCompareExchange64(&s.stack, 0, stack) != static_cast<LONG64>(stack)) return;
        InterlockedDecrement64(&g_live);
        if (!at) return;
        const LONG64 wait = Ticks() - at;
        InterlockedAdd64(&g_waitTicks, wait);
        InterlockedIncrement64(&g_waitN);
        for (LONG64 m = g_waitMax; wait > m && InterlockedCompareExchange64(&g_waitMax, wait, m) != m; m = g_waitMax) {}
        return;
    }
}

namespace {
// --- the numbers shown, sampled every 250 ms on the render thread; rates over the last second -------------------
struct MeasureSample { LONG64 t, atOnce, queued, waitTicks, waitN, waitMax; };
MeasureSample g_s[5];
int g_sN = 0;
float g_graph[240];  // average script lag in ms, one point per 250 ms: 60 s
int g_graphN = 0;
float g_lagMs = 0, g_worstMs = 0, g_atOnceRate = 0, g_queuedRate = 0;
int g_waiting = 0;
constexpr float kGraphTopMs = 30;

void Resample() {
    static LONG64 next = 0;
    const LONG64 now = Ticks();
    if (now < next) return;
    next = now + g_freq / 4;
    const MeasureSample n = {now, g_atOnce, g_queued, g_waitTicks, g_waitN, InterlockedExchange64(&g_waitMax, 0)};
    if (g_sN < 5) g_s[g_sN++] = n;
    else { memmove(g_s, g_s + 1, sizeof g_s[0] * 4); g_s[4] = n; }
    const MeasureSample& o = g_s[0];
    const double sec = static_cast<double>(n.t - o.t) / g_freq;
    if (g_sN < 2 || sec <= 0) return;
    const double msPerTick = 1000.0 / g_freq;
    g_atOnceRate = static_cast<float>((n.atOnce - o.atOnce) / sec);
    g_queuedRate = static_cast<float>((n.queued - o.queued) / sec);
    // the video panel's measure: all the wait over all game calls (one at once waits 0)
    const LONG64 calls = n.waitN - o.waitN + n.atOnce - o.atOnce;
    g_lagMs = calls > 0 ? static_cast<float>((n.waitTicks - o.waitTicks) * msPerTick / calls) : 0;
    LONG64 worst = 0;
    for (int i = 1; i < g_sN; ++i) worst = worst > g_s[i].waitMax ? worst : g_s[i].waitMax;
    g_worstMs = static_cast<float>(worst * msPerTick);
    const LONG64 stale = now - 10 * g_freq;
    int waiting = 0;
    for (const Stamp& s : g_stamps) waiting += s.stack && s.at >= stale;
    g_waiting = waiting;
    if (g_graphN < 240) g_graph[g_graphN++] = g_lagMs;
    else { memmove(g_graph, g_graph + 1, sizeof g_graph[0] * 239); g_graph[239] = g_lagMs; }
}

// The rows both views show: label, value, colour.
struct ShownRow { const char* label; char value[32]; uint32_t col; };
constexpr uint32_t Rgba(int r, int g, int b, int a = 255) { return (uint32_t)a << 24 | (uint32_t)b << 16 | (uint32_t)g << 8 | (uint32_t)r; }
uint32_t LagCol(float ms) { return ms < 2 ? Rgba(110, 220, 120) : ms < 10 ? Rgba(240, 200, 80) : Rgba(255, 95, 85); }
int ShownRows(ShownRow* rows) {
    snprintf(rows[0].value, 32, "%.1f ms", g_lagMs);
    snprintf(rows[1].value, 32, "%d", g_waiting);
    snprintf(rows[2].value, 32, "%.0f ms", g_worstMs);
    snprintf(rows[3].value, 32, "%.0f", g_atOnceRate);
    snprintf(rows[4].value, 32, "%.0f", g_queuedRate);
    rows[0].label = "Average script lag", rows[0].col = LagCol(g_lagMs);
    rows[1].label = "Calls waiting", rows[1].col = Rgba(240, 240, 240);
    rows[2].label = "Worst wait, last second", rows[2].col = LagCol(g_worstMs);
    rows[3].label = "Game calls run at once /s", rows[3].col = Rgba(130, 220, 130);
    rows[4].label = "Game calls queued /s", rows[4].col = Rgba(240, 240, 240);
    return 5;
}
const char* State() {
    return !g_fastOn ? "FastMode is off (see ScriptLatencyFixNG.log)"
         : FastModeStopped() ? "FastMode switched itself off this session (reason below)"
         : g_paused ? "FastMode paused: game calls wait as in the unmodded game"
         : "FastMode on: game calls run at once";
}

// --- SMF's ImGui (its cimgui exports) ----------------------------------------------------------------------------
struct ImVec2 { float x, y; };
using DrawList = void*;
void (*ig_text)(const char*, ...) = nullptr;                                          // igText
bool (*ig_checkbox)(const char*, bool*) = nullptr;                                    // igCheckbox
void (*ig_separator)() = nullptr;                                                     // igSeparator
void (*ig_plot)(const char*, const float*, int, int, const char*, float, float, ImVec2, int) = nullptr;  // igPlotLines_FloatPtr
DrawList (*ig_fg)() = nullptr;                                                        // igGetForegroundDrawList_Nil
void* (*ig_io)() = nullptr;                                                           // igGetIO: DisplaySize at +8
void* (*ig_font)() = nullptr;                                                         // igGetFont
void (*ig_dtext)(DrawList, void*, float, ImVec2, uint32_t, const char*, const char*, float, const void*) = nullptr;  // ImDrawList_AddText_FontPtr
void (*ig_rect)(DrawList, ImVec2, ImVec2, uint32_t, float, int) = nullptr;           // ImDrawList_AddRectFilled
void (*ig_poly)(DrawList, const ImVec2*, int, uint32_t, int, float) = nullptr;       // ImDrawList_AddPolyline
bool g_box = false;  // the on-screen box, switched on the page
// Measuring runs only while the box is on, so a game without it pays nothing per call. Switching it on starts from a
// clean slate: no stamps or samples from an earlier stretch.
void SetBox(bool on) {
    if (on && !g_measure) {
        memset(g_stamps, 0, sizeof g_stamps);
        g_live = 0, g_sN = 0, g_graphN = 0;
        g_lagMs = g_worstMs = g_atOnceRate = g_queuedRate = 0, g_waiting = 0;
    }
    g_box = on;
    g_measure = on;
}

// The page in SMF's menu.
void __stdcall Page() {
    Resample();
    ig_text("%s", State());
    if (g_fastOn && !FastModeStopped()) {
        bool on = !g_paused;
        if (ig_checkbox("FastMode (switch off to compare with the unmodded game)", &on)) {
            g_paused = !on;
            Line("FastMode %s from the menu", on ? "resumed" : "paused");
        }
    }
    bool box = g_box;
    if (ig_checkbox("Measure and show the box on screen", &box)) SetBox(box);
    const int notes = g_noteCount < kNotes ? g_noteCount : kNotes;
    if (notes) {
        ig_separator();
        ig_text("Switched off or limited by a conflict (also in ScriptLatencyFixNG.log):");
        for (int i = 0; i < notes; ++i) ig_text("  - %s", g_notes[i]);
    }
    ig_separator();
    if (!g_fastOn) return ig_text("Nothing to measure: the script lag is measured through FastMode's hooks, which are not in.");
    if (!g_box) return ig_text("Measuring is off (it costs nothing then): switch the box on to measure the script lag.");
    ShownRow rows[5];
    for (int i = 0, n = ShownRows(rows); i < n; ++i) ig_text("%-27s %s", rows[i].label, rows[i].value);
    ig_plot("##lag", g_graph, g_graphN, 0, "Average script lag, last 60 s (0 to 30 ms)", 0, kGraphTopMs, {0, 90}, sizeof(float));
}

// The box over the game, top left.
void __stdcall Box() {
    if (!g_box) return;
    Resample();
    const DrawList dl = ig_fg();
    const ImVec2 disp = *reinterpret_cast<const ImVec2*>(static_cast<const char*>(ig_io()) + 8);
    void* const font = ig_font();
    const float fs = disp.y / 45 > 14 ? disp.y / 45 : 14, x0 = disp.x * 0.015f, y0 = disp.y * 0.03f, w = fs * 17,
                lh = fs * 1.2f, gh = fs * 2.6f;
    ShownRow rows[5];
    const int n = g_fastOn ? ShownRows(rows) : 0;  // without FastMode's hooks there is nothing to measure
    const bool noted = g_noteCount > 0;
    const float h = lh * (n + 2.4f + noted) + (n ? gh + fs * 0.8f : 0);
    ig_rect(dl, {x0, y0}, {x0 + w, y0 + h}, Rgba(10, 12, 16, 205), fs * 0.3f, 0);
    float y = y0 + fs * 0.4f;
    ig_dtext(dl, font, fs, {x0 + fs * 0.6f, y}, Rgba(110, 200, 255), "SCRIPT LATENCY FIX NG", nullptr, 0, nullptr);
    y += lh;
    ig_dtext(dl, font, fs * 0.75f, {x0 + fs * 0.6f, y}, !g_fastOn || g_paused || FastModeStopped() ? Rgba(255, 190, 90) : Rgba(170, 170, 170), State(), nullptr, 0, nullptr);
    y += lh;
    if (noted) {
        char line[64];
        snprintf(line, sizeof line, "%ld conflict note(s): see the menu", g_noteCount);
        ig_dtext(dl, font, fs * 0.75f, {x0 + fs * 0.6f, y}, Rgba(255, 190, 90), line, nullptr, 0, nullptr);
        y += lh;
    }
    y += lh * 0.2f;
    for (int i = 0; i < n; ++i, y += lh) {
        ig_dtext(dl, font, fs, {x0 + fs * 0.6f, y}, Rgba(170, 170, 170), rows[i].label, nullptr, 0, nullptr);
        ig_dtext(dl, font, fs, {x0 + fs * 11.5f, y}, rows[i].col, rows[i].value, nullptr, 0, nullptr);
    }
    if (!n) return;
    const float gx = x0 + fs * 0.6f, gw = w - fs * 1.2f;
    y += fs * 0.2f;
    ig_rect(dl, {gx, y}, {gx + gw, y + gh}, Rgba(255, 255, 255, 18), 0, 0);
    if (g_graphN > 1) {
        ImVec2 pts[240];
        for (int i = 0; i < g_graphN; ++i) {
            const float v = g_graph[i] < kGraphTopMs ? g_graph[i] : kGraphTopMs;
            pts[i] = {gx + gw * (240 - g_graphN + i) / 239.0f, y + gh - gh * v / kGraphTopMs};
        }
        ig_poly(dl, pts, g_graphN, Rgba(255, 120, 110), 0, fs / 10 > 1.5f ? fs / 10 : 1.5f);
    }
}
}  // namespace

void MenuInstall() {
    const HMODULE smf = GetModuleHandleA("SKSEMenuFramework.dll");
    if (!smf) return;
    const auto get = [smf](const char* name) { return reinterpret_cast<void*>(GetProcAddress(smf, name)); };
    const auto addItem = reinterpret_cast<void (*)(const char*, void(__stdcall*)())>(get("AddSectionItem"));
    const auto addHud = reinterpret_cast<int64_t (*)(void(__stdcall*)())>(get("RegisterHudElement"));
    ig_text = reinterpret_cast<decltype(ig_text)>(get("igText"));
    ig_checkbox = reinterpret_cast<decltype(ig_checkbox)>(get("igCheckbox"));
    ig_separator = reinterpret_cast<decltype(ig_separator)>(get("igSeparator"));
    ig_plot = reinterpret_cast<decltype(ig_plot)>(get("igPlotLines_FloatPtr"));
    ig_fg = reinterpret_cast<decltype(ig_fg)>(get("igGetForegroundDrawList_Nil"));
    ig_io = reinterpret_cast<decltype(ig_io)>(get("igGetIO"));
    ig_font = reinterpret_cast<decltype(ig_font)>(get("igGetFont"));
    ig_dtext = reinterpret_cast<decltype(ig_dtext)>(get("ImDrawList_AddText_FontPtr"));
    ig_rect = reinterpret_cast<decltype(ig_rect)>(get("ImDrawList_AddRectFilled"));
    ig_poly = reinterpret_cast<decltype(ig_poly)>(get("ImDrawList_AddPolyline"));
    if (!addItem || !addHud || !ig_text || !ig_checkbox || !ig_separator || !ig_plot || !ig_fg || !ig_io || !ig_font ||
        !ig_dtext || !ig_rect || !ig_poly)
        return Line("menu: SKSE Menu Framework lacks a call this page uses: no page");
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    g_freq = f.QuadPart;
    SetBox(Ini("ShowBox", 0) != 0);
    addItem("Script Latency Fix NG/Script lag", &Page);
    addHud(&Box);
    Line("menu: page and box registered with SKSE Menu Framework");
}

}  // namespace ws
