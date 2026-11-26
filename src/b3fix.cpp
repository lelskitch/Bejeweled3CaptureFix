// b3fix - Bejeweled 3 capture-freeze fix. Proxy d3d9.dll / ddraw.dll.
//
// One source, two dlls:  -DB3_D3D9 -> d3d9.dll   -DB3_DDRAW -> ddraw.dll   (build.ps1 builds both)
// Both sit next to Bejeweled3.exe. The game LoadLibrary()s them by bare name and neither is a
// KnownDLL, so the game folder wins. We load the real dll from System32 and forward everything.
//
// The fix: exclusive-fullscreen device request -> borderless window of the same size.
// Windows then sees one normal window (no D3DProxyWindow / DWM bypass) that capture can handle.
// Also writes b3fix.log, write-through so it survives a hard lock-up.
// No networking code, nothing leaves the PC.
#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include "version.h"

#if defined(B3_D3D9)
#include <d3d9.h>
#elif defined(B3_DDRAW)
#include <ddraw.h>
#else
#error define B3_D3D9 or B3_DDRAW
#endif

// ------------------------------------------------------------------------------------------
// core: settings, log, vtable patching
// ------------------------------------------------------------------------------------------
static HMODULE         g_self;                       // this dll
static char            g_dir[MAX_PATH];              // folder we live in (the game folder), trailing slash
static HANDLE          g_log = INVALID_HANDLE_VALUE;
static CRITICAL_SECTION g_cs;                        // keeps log lines whole
static LARGE_INTEGER   g_qpf, g_t0;
static volatile LONG   g_inited;
static bool            g_owner;                      // first of our dlls to load runs the watchdog
static DWORD           g_mainTid;
static HANDLE          g_mainThread;                 // for the cpu% in the stats line
static HWND            g_mainWnd;                    // game window, set when the device is created

static struct {                                      // b3fix.ini, defaults used if a key is missing
    int log           = 1;
    int windowMsgs    = 1;
    int watchdog      = 1;
    int forceWindowed = 1;
} g_cfg;

static double NowMs() {
    LARGE_INTEGER n; QueryPerformanceCounter(&n);
    return (double)(n.QuadPart - g_t0.QuadPart) * 1000.0 / (double)g_qpf.QuadPart;
}

static void Log(const char* fmt, ...) {
    if (!g_cfg.log || g_log == INVALID_HANDLE_VALUE) return;
    char buf[1400];
    SYSTEMTIME st; GetLocalTime(&st);                // wall clock, so both dlls and Event Viewer line up
    int n = _snprintf(buf, sizeof buf - 2, "[%02d:%02d:%02d.%03d T%04lx] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, GetCurrentThreadId());
    va_list ap; va_start(ap, fmt);
    int m = _vsnprintf(buf + n, sizeof buf - n - 2, fmt, ap);
    va_end(ap);
    if (m < 0) m = (int)sizeof buf - n - 2;          // truncated
    n += m;
    buf[n++] = '\r'; buf[n++] = '\n';
    EnterCriticalSection(&g_cs);
    DWORD wr; WriteFile(g_log, buf, n, &wr, NULL);
    LeaveCriticalSection(&g_cs);
}

// swap one slot in a COM vtable, hand back the original
static void PatchVtable(void** vt, int idx, void* hook, void** orig) {
    DWORD old;
    if (!VirtualProtect(&vt[idx], sizeof(void*), PAGE_READWRITE, &old)) return;
    if (vt[idx] != hook) { *orig = vt[idx]; vt[idx] = hook; }
    VirtualProtect(&vt[idx], sizeof(void*), old, &old);
}

static const char* ClassOf(HWND h, char* out, int n) {
    out[0] = 0;
    if (h) GetClassNameA(h, out, n);
    return out;
}

// ------------------------------------------------------------------------------------------
// game window: log focus/size/activate messages (the freeze usually starts with one of these)
// ------------------------------------------------------------------------------------------
static WNDPROC g_origWndProc;
static bool    g_wndUnicode;
static HWND    g_subWnd;                             // game destroys + recreates its window on every Alt+Enter

static const char* MsgName(UINT m) {                 // only the messages worth a log line
    switch (m) {
    case WM_ACTIVATEAPP: return "WM_ACTIVATEAPP";   case WM_ACTIVATE: return "WM_ACTIVATE";
    case WM_NCACTIVATE: return "WM_NCACTIVATE";     case WM_SETFOCUS: return "WM_SETFOCUS";
    case WM_KILLFOCUS: return "WM_KILLFOCUS";       case WM_SHOWWINDOW: return "WM_SHOWWINDOW";
    case WM_SIZE: return "WM_SIZE";                 case WM_DISPLAYCHANGE: return "WM_DISPLAYCHANGE";
    case WM_SYSCOMMAND: return "WM_SYSCOMMAND";     case WM_ENTERSIZEMOVE: return "WM_ENTERSIZEMOVE";
    case WM_EXITSIZEMOVE: return "WM_EXITSIZEMOVE"; case WM_POWERBROADCAST: return "WM_POWERBROADCAST";
    case WM_WINDOWPOSCHANGED: return "WM_WINDOWPOSCHANGED"; case WM_CLOSE: return "WM_CLOSE";
    case WM_DESTROY: return "WM_DESTROY";           case WM_CAPTURECHANGED: return "WM_CAPTURECHANGED";
    case WM_ENTERMENULOOP: return "WM_ENTERMENULOOP"; case WM_EXITMENULOOP: return "WM_EXITMENULOOP";
    case WM_DEVICECHANGE: return "WM_DEVICECHANGE"; case WM_SETTINGCHANGE: return "WM_SETTINGCHANGE";
    case WM_DWMCOMPOSITIONCHANGED: return "WM_DWMCOMPOSITIONCHANGED"; case WM_MOUSEACTIVATE: return "WM_MOUSEACTIVATE";
    case WM_QUERYENDSESSION: return "WM_QUERYENDSESSION"; case WM_ENDSESSION: return "WM_ENDSESSION";
    }
    return nullptr;
}

static LRESULT CALLBACK B3WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    const char* nm = MsgName(m);
    if (nm) Log("wndproc %s wParam=0x%lx lParam=0x%lx", nm, (unsigned long)w, (unsigned long)l);
    double t0 = NowMs();
    LRESULT r = g_wndUnicode ? CallWindowProcW(g_origWndProc, h, m, w, l) : CallWindowProcA(g_origWndProc, h, m, w, l);
    double dt = NowMs() - t0;
    if (dt > 100.0) Log("wndproc msg 0x%x (%s) took %.1f ms", m, nm ? nm : "-", dt);   // game stuck in a message
    return r;
}

static void SubclassMainWindow(HWND h) {
    if (!h || h == g_subWnd || !g_cfg.windowMsgs || !IsWindow(h)) return;
    bool uni = IsWindowUnicode(h) != 0;
    WNDPROC prev = uni ? (WNDPROC)SetWindowLongPtrW(h, GWLP_WNDPROC, (LONG_PTR)B3WndProc)
                       : (WNDPROC)SetWindowLongPtrA(h, GWLP_WNDPROC, (LONG_PTR)B3WndProc);
    if (prev == (WNDPROC)B3WndProc) return;          // already ours
    g_origWndProc = prev; g_wndUnicode = uni; g_subWnd = h;
    Log("subclassed main window %p (%s)", h, uni ? "unicode" : "ansi");
}

// ------------------------------------------------------------------------------------------
// watchdog thread: foreground/cursor/window state every 5-10s, shouts when the machine stalls
// ------------------------------------------------------------------------------------------
static HWND GameWindow() {
    if (g_mainWnd) return g_mainWnd;
    HWND h = FindWindowA("MainWindow", NULL);        // the game's window class
    DWORD pid = 0; if (h) GetWindowThreadProcessId(h, &pid);
    return (h && pid == GetCurrentProcessId()) ? h : NULL;
}

// exe name of a process, e.g. "Discord.exe". We log this instead of window titles on purpose:
// a title can be a browser tab or a document, and this log gets posted in bug reports.
static void ExeNameOf(DWORD pid, char* out, int n) {
    strcpy(out, "?");
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return;                                  // elevated / protected process
    char full[MAX_PATH]; DWORD sz = MAX_PATH;
    if (QueryFullProcessImageNameA(h, 0, full, &sz)) {
        const char* base = strrchr(full, '\\');
        _snprintf(out, n, "%s", base ? base + 1 : full);
        out[n - 1] = 0;
    }
    CloseHandle(h);
}

static void LogForeground() {
    HWND fg = GetForegroundWindow();
    DWORD pid = 0; if (fg) GetWindowThreadProcessId(fg, &pid);
    char cn[64], exe[64] = "?"; ClassOf(fg, cn, 64); if (fg) ExeNameOf(pid, exe, sizeof exe);
    RECT clip = {0}; GetClipCursor(&clip);           // a clipped cursor = the game (or d3d) is boxing the mouse in
    POINT pt; GetCursorPos(&pt);
    CURSORINFO ci = {sizeof ci}; GetCursorInfo(&ci);
    HWND gw = GameWindow();
    Log("fg=%p pid=%lu exe=%s class=%s | game fg=%d hung=%d | cursor=(%ld,%ld) shown=%d clip=(%ld,%ld,%ld,%ld)",
        fg, pid, exe, cn, fg == gw && gw, gw ? IsHungAppWindow(gw) : -1,
        pt.x, pt.y, (ci.flags & CURSOR_SHOWING) != 0, clip.left, clip.top, clip.right, clip.bottom);
}

// style / ex-style / rect of every visible window the game owns: what capture software sees
static BOOL CALLBACK EnumOurWnd(HWND h, LPARAM) {
    DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
    if (pid != GetCurrentProcessId() || !IsWindowVisible(h)) return TRUE;
    char cn[64]; RECT r; GetWindowRect(h, &r);
    Log("  window %p class=%s style=0x%08lx ex=0x%08lx rect=(%ld,%ld,%ld,%ld)", h, ClassOf(h, cn, 64),
        (DWORD)GetWindowLongPtr(h, GWL_STYLE), (DWORD)GetWindowLongPtr(h, GWL_EXSTYLE), r.left, r.top, r.right, r.bottom);
    return TRUE;
}

static DWORD WINAPI WatchdogProc(LPVOID) {
    LARGE_INTEGER prev; QueryPerformanceCounter(&prev);
    for (int tick = 1;; ++tick) {
        Sleep(500);
        LARGE_INTEGER now; QueryPerformanceCounter(&now);
        double gap = (double)(now.QuadPart - prev.QuadPart) * 1000.0 / (double)g_qpf.QuadPart;
        prev = now;
        // a 500 ms sleep that took 1.5 s+ means the whole machine (or our process) was starved
        if (gap > 1500.0) Log("STALL: watchdog woke %.0f ms late (expected 500) - machine/process was starved", gap - 500.0);
        if (tick % 10 == 0) { LogForeground(); if (tick % 20 == 0) EnumWindows(EnumOurWnd, 0); }
    }
}

// ------------------------------------------------------------------------------------------
// init (first call into either dll) + loading the real system dll
// ------------------------------------------------------------------------------------------
// keep the log small: over 1 MB, last run's log becomes b3fix.old.log
static void RotateLog(const char* path) {
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &fa) || fa.nFileSizeHigh || fa.nFileSizeLow < (1u << 20)) return;
    char old[MAX_PATH]; _snprintf(old, sizeof old, "%sb3fix.old.log", g_dir);
    MoveFileExA(path, old, MOVEFILE_REPLACE_EXISTING);
}

// not done in DllMain (loader lock), so it runs on the first exported call instead
static void Init() {
    if (InterlockedCompareExchange(&g_inited, 1, 0)) return;
    InitializeCriticalSection(&g_cs);
    QueryPerformanceFrequency(&g_qpf); QueryPerformanceCounter(&g_t0);
    GetModuleFileNameA(g_self, g_dir, MAX_PATH);
    char* sl = strrchr(g_dir, '\\'); if (sl) sl[1] = 0;

    char ini[MAX_PATH]; _snprintf(ini, sizeof ini, "%sb3fix.ini", g_dir);
    g_cfg.log           = GetPrivateProfileIntA("General", "Log", 1, ini);
    g_cfg.windowMsgs    = GetPrivateProfileIntA("General", "LogWindowMessages", 1, ini);
    g_cfg.watchdog      = GetPrivateProfileIntA("General", "Watchdog", 1, ini);
    g_cfg.forceWindowed = GetPrivateProfileIntA("Fixes", "ForceWindowed", 1, ini);

    // both dlls land here, per-process mutex says who got here first
    char nm[64]; _snprintf(nm, sizeof nm, "b3fix_owner_%lu", GetCurrentProcessId());
    CreateMutexA(NULL, FALSE, nm);
    g_owner = GetLastError() != ERROR_ALREADY_EXISTS;

    char lp[MAX_PATH]; _snprintf(lp, sizeof lp, "%sb3fix.log", g_dir);
    if (g_owner) RotateLog(lp);
    g_log = CreateFileA(lp, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS, FILE_FLAG_WRITE_THROUGH, NULL);

    char exe[MAX_PATH]; GetModuleFileNameA(NULL, exe, MAX_PATH);
    Log("=========== b3fix " B3_VERSION " %s loaded (%s) pid=%lu exe=%s",
#ifdef B3_D3D9
        "d3d9",
#else
        "ddraw",
#endif
        g_owner ? "owner" : "secondary", GetCurrentProcessId(), exe);
    Log("config: ForceWindowed=%d LogWindowMessages=%d Watchdog=%d", g_cfg.forceWindowed, g_cfg.windowMsgs, g_cfg.watchdog);
    if (g_owner && g_cfg.watchdog) CreateThread(NULL, 0, WatchdogProc, NULL, 0, NULL);
    if (!g_mainTid) {                                // first caller is the game's main thread
        g_mainTid = GetCurrentThreadId();
        g_mainThread = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, g_mainTid);
    }
}

// full path on purpose: a bare name would find ourselves again. 32-bit process -> this is SysWOW64
static HMODULE LoadReal(const wchar_t* name) {
    wchar_t p[MAX_PATH]; GetSystemDirectoryW(p, MAX_PATH);
    wcscat(p, L"\\"); wcscat(p, name);
    HMODULE m = LoadLibraryW(p);
    Log("real %ls %s (%ls)", name, m ? "loaded" : "FAILED TO LOAD", p);
    return m;
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) { g_self = (HMODULE)h; DisableThreadLibraryCalls(h); }
    return TRUE;
}

// pass-through for every export we don't care about. Each Fwd_x is a naked function that jumps
// to the real dll's x, address kept in g_fwd[idx]. First call finds it via ResolveFwd (in case x
// is called before any of our own exports). Works for any signature: the stack is never touched,
// we only use eax. The pragma exports Fwd_x under the real name.
static FARPROC g_fwd[40];
static FARPROC __cdecl ResolveFwd(int idx);          // defined per dll below
#define FWD(idx, name) \
    extern "C" __declspec(naked) void Fwd_##name() { \
        __asm mov eax, dword ptr [g_fwd + idx * 4] \
        __asm test eax, eax \
        __asm jnz ready \
        __asm push idx \
        __asm call ResolveFwd \
        __asm add esp, 4 \
        __asm ready: \
        __asm jmp eax } \
    __pragma(comment(linker, "/EXPORT:" #name "=_Fwd_" #name ",PRIVATE"))

// ==========================================================================================
#ifdef B3_D3D9
// ==========================================================================================
static HMODULE g_realD3D9;
typedef IDirect3D9* (WINAPI* PFN_Create9)(UINT);

static const char* kD3D9Fwd[] = {                    // order must match the FWD() indexes below
    "D3DPERF_BeginEvent", "D3DPERF_EndEvent", "D3DPERF_GetStatus", "D3DPERF_QueryRepeatFrame", "D3DPERF_SetMarker",
    "D3DPERF_SetOptions", "D3DPERF_SetRegion", "DebugSetLevel", "DebugSetMute", "Direct3D9EnableMaximizedWindowedModeShim",
    "Direct3DCreate9On12", "Direct3DCreate9On12Ex", "Direct3DShaderValidatorCreate9", "PSGPError", "PSGPSampleTexture",
    "Direct3DCreate9Ex" };                           // Ex passes straight through, not patched (the game never calls it)
FWD(0, D3DPERF_BeginEvent) FWD(1, D3DPERF_EndEvent) FWD(2, D3DPERF_GetStatus) FWD(3, D3DPERF_QueryRepeatFrame)
FWD(4, D3DPERF_SetMarker) FWD(5, D3DPERF_SetOptions) FWD(6, D3DPERF_SetRegion) FWD(7, DebugSetLevel) FWD(8, DebugSetMute)
FWD(9, Direct3D9EnableMaximizedWindowedModeShim) FWD(10, Direct3DCreate9On12) FWD(11, Direct3DCreate9On12Ex)
FWD(12, Direct3DShaderValidatorCreate9) FWD(13, PSGPError) FWD(14, PSGPSampleTexture) FWD(15, Direct3DCreate9Ex)

// ---- readable names for the log
static const char* FmtName(D3DFORMAT f) {
    switch (f) {
    case D3DFMT_UNKNOWN: return "UNKNOWN";   case D3DFMT_R8G8B8: return "R8G8B8";     case D3DFMT_A8R8G8B8: return "A8R8G8B8";
    case D3DFMT_X8R8G8B8: return "X8R8G8B8"; case D3DFMT_R5G6B5: return "R5G6B5";     case D3DFMT_X1R5G5B5: return "X1R5G5B5";
    case D3DFMT_A1R5G5B5: return "A1R5G5B5"; case D3DFMT_A2R10G10B10: return "A2R10G10B10"; case D3DFMT_D16: return "D16";
    case D3DFMT_D24S8: return "D24S8";       case D3DFMT_D24X8: return "D24X8";       case D3DFMT_D32: return "D32";
    }
    return "?";
}
static const char* SwapName(D3DSWAPEFFECT s) {
    switch (s) { case D3DSWAPEFFECT_DISCARD: return "DISCARD"; case D3DSWAPEFFECT_FLIP: return "FLIP"; case D3DSWAPEFFECT_COPY: return "COPY"; case D3DSWAPEFFECT_OVERLAY: return "OVERLAY"; case D3DSWAPEFFECT_FLIPEX: return "FLIPEX"; }
    return "?";
}
static const char* IntervalName(UINT i) {
    switch (i) { case D3DPRESENT_INTERVAL_DEFAULT: return "DEFAULT(=ONE)"; case D3DPRESENT_INTERVAL_ONE: return "ONE"; case D3DPRESENT_INTERVAL_TWO: return "TWO";
    case D3DPRESENT_INTERVAL_THREE: return "THREE"; case D3DPRESENT_INTERVAL_FOUR: return "FOUR"; case D3DPRESENT_INTERVAL_IMMEDIATE: return "IMMEDIATE"; }
    return "?";
}
static void LogPP(const char* tag, const D3DPRESENT_PARAMETERS* p) {
    Log("%s: %ux%u fmt=%s x%u bufs, msaa=%d, swap=%s, hDevWnd=%p, windowed=%d, autoDS=%d(%s), flags=0x%lx, hz=%u, interval=%s(0x%x)",
        tag, p->BackBufferWidth, p->BackBufferHeight, FmtName(p->BackBufferFormat), p->BackBufferCount, (int)p->MultiSampleType,
        SwapName(p->SwapEffect), p->hDeviceWindow, p->Windowed, p->EnableAutoDepthStencil, FmtName(p->AutoDepthStencilFormat),
        p->Flags, p->FullScreen_RefreshRateInHz, IntervalName(p->PresentationInterval), p->PresentationInterval);
}

// ---- the fix
// window becomes a plain popup the size of the backbuffer, centred on its monitor, not topmost
static void MakeBorderless(HWND w, UINT bw, UINT bh) {
    if (!w) return;
    HMONITOR mon = MonitorFromWindow(w, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi = {sizeof mi}; GetMonitorInfo(mon, &mi);
    int mw = mi.rcMonitor.right - mi.rcMonitor.left, mh = mi.rcMonitor.bottom - mi.rcMonitor.top;
    int cw = bw ? (int)bw : mw, ch = bh ? (int)bh : mh;
    int x = mi.rcMonitor.left + (mw - cw) / 2, y = mi.rcMonitor.top + (mh - ch) / 2;
    LONG_PTR st = GetWindowLongPtr(w, GWL_STYLE);
    st &= ~(LONG_PTR)(WS_CAPTION | WS_THICKFRAME | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_BORDER | WS_DLGFRAME);
    st |= WS_POPUP | WS_VISIBLE;
    SetWindowLongPtr(w, GWL_STYLE, st);
    LONG_PTR ex = GetWindowLongPtr(w, GWL_EXSTYLE) & ~(LONG_PTR)WS_EX_TOPMOST;
    SetWindowLongPtr(w, GWL_EXSTYLE, ex);
    SetWindowPos(w, HWND_NOTOPMOST, x, y, cw, ch, SWP_FRAMECHANGED | SWP_SHOWWINDOW | SWP_NOACTIVATE);
    Log("FIX borderless window %p -> (%d,%d) %dx%d on monitor %dx%d", w, x, y, cw, ch, mw, mh);
}

// called for every CreateDevice / Reset request. Windowed requests (the game's own windowed mode) pass untouched
static void ApplyFixes(D3DPRESENT_PARAMETERS* p, HWND focus) {
    if (!g_cfg.forceWindowed || p->Windowed) return;
    p->Windowed = TRUE;
    p->FullScreen_RefreshRateInHz = 0;               // must be 0 when windowed
    if (p->BackBufferFormat == D3DFMT_R5G6B5 || p->BackBufferFormat == D3DFMT_X1R5G5B5 || p->BackBufferFormat == D3DFMT_A1R5G5B5)
        p->BackBufferFormat = D3DFMT_X8R8G8B8;       // 16-bit can't be windowed on a 32-bit desktop
    if (p->SwapEffect == D3DSWAPEFFECT_FLIP) p->SwapEffect = D3DSWAPEFFECT_DISCARD;   // FLIP is fullscreen-only
    if (!p->hDeviceWindow) p->hDeviceWindow = focus;
    MakeBorderless(p->hDeviceWindow ? p->hDeviceWindow : focus, p->BackBufferWidth, p->BackBufferHeight);
}

// ---- present stats (counters here, printed every 2s by StatsProc)
static volatile LONG64 g_presents;
static volatile LONG   g_presentFails, g_resets, g_lost;
static volatile LONG   g_presentMaxUs, g_presentSumUs;   // since last report
static volatile LONG   g_gapMaxUs;                       // longest gap between two Presents since last report
static LONG64          g_lastPresentQpc;

static void AfterPresent(LARGE_INTEGER t0, HRESULT hr) {
    LARGE_INTEGER t1; QueryPerformanceCounter(&t1);
    LONG us = (LONG)((t1.QuadPart - t0.QuadPart) * 1000000 / g_qpf.QuadPart);
    InterlockedIncrement64(&g_presents);
    InterlockedExchangeAdd(&g_presentSumUs, us);
    if (us > g_presentMaxUs) g_presentMaxUs = us;
    if (g_lastPresentQpc) {
        LONG gus = (LONG)((t0.QuadPart - g_lastPresentQpc) * 1000000 / g_qpf.QuadPart);
        if (gus > g_gapMaxUs) g_gapMaxUs = gus;
    }
    g_lastPresentQpc = t1.QuadPart;
    if (FAILED(hr)) {
        LONG n = InterlockedIncrement(&g_presentFails);
        if (n <= 20 || n % 500 == 0) Log("Present failed hr=0x%08lx (fail #%ld)", (unsigned long)hr, n);   // don't flood the log
    }
}

static DWORD WINAPI StatsProc(LPVOID) {
    LONG64 lastPresents = 0; LONG lastResets = 0, lastLost = 0;
    ULONGLONG lastCpu = 0; double lastCpuT = NowMs();
    for (;;) {
        Sleep(2000);
        LONG64 p = g_presents; LONG maxUs = InterlockedExchange(&g_presentMaxUs, 0);
        LONG sumUs = InterlockedExchange(&g_presentSumUs, 0), gapUs = InterlockedExchange(&g_gapMaxUs, 0);
        LONG64 dp = p - lastPresents; lastPresents = p;
        LONG dr = g_resets - lastResets; lastResets = g_resets;
        LONG dl = g_lost - lastLost; lastLost = g_lost;
        char cpu[48] = "";
        FILETIME c, e, k, u;
        if (g_mainThread && GetThreadTimes(g_mainThread, &c, &e, &k, &u)) {
            ULONGLONG tot = (((ULONGLONG)k.dwHighDateTime << 32) | k.dwLowDateTime) + (((ULONGLONG)u.dwHighDateTime << 32) | u.dwLowDateTime);
            double t = NowMs();
            _snprintf(cpu, sizeof cpu, " mainthread=%.0f%%cpu", (double)(tot - lastCpu) / 10000.0 / (t - lastCpuT) * 100.0);
            lastCpu = tot; lastCpuT = t;
        }
        Log("stats(2s): presents=%lld (%.1f/s) avgPresent=%.2fms maxPresent=%.2fms maxGap=%.1fms totalFails=%ld resets+%ld lost+%ld%s",
            dp, dp / 2.0, dp ? sumUs / 1000.0 / dp : 0.0, maxUs / 1000.0, gapUs / 1000.0, g_presentFails, dr, dl, cpu);
    }
}
static volatile LONG g_statsStarted;
static void StartStatsOnce() {
    if (g_cfg.watchdog && !InterlockedCompareExchange(&g_statsStarted, 1, 0)) CreateThread(NULL, 0, StatsProc, NULL, 0, NULL);
}

// ---- device hooks. d3d9 gives every device its OWN heap copy of the vtable, and the game builds a
// new device on every Alt+Enter, so each vtable we patch keeps its own originals. Slots are reused
// round-robin; a device from 8 toggles ago is long gone.
typedef HRESULT (STDMETHODCALLTYPE* PFN_Present)(IDirect3DDevice9*, const RECT*, const RECT*, HWND, const RGNDATA*);
typedef HRESULT (STDMETHODCALLTYPE* PFN_Reset)(IDirect3DDevice9*, D3DPRESENT_PARAMETERS*);
typedef HRESULT (STDMETHODCALLTYPE* PFN_TCL)(IDirect3DDevice9*);
typedef HRESULT (STDMETHODCALLTYPE* PFN_CreateDevice)(IDirect3D9*, UINT, D3DDEVTYPE, HWND, DWORD, D3DPRESENT_PARAMETERS*, IDirect3DDevice9**);
static PFN_CreateDevice O_CreateDevice;

enum { MAX_DEV = 8 };
struct DevHooks { void** vt; PFN_Present present; PFN_Reset reset; PFN_TCL tcl; };
static DevHooks g_dev[MAX_DEV];
static int      g_devNext;                            // slot the next new device goes into

static DevHooks* DevFor(IDirect3DDevice9* dev) {     // originals for this device's vtable
    void** vt = *(void***)dev;
    for (int i = 0; i < MAX_DEV; ++i) if (g_dev[i].vt == vt) return &g_dev[i];
    return nullptr;                                  // can't happen: a hook is only reachable through a vtable we registered
}

static HRESULT STDMETHODCALLTYPE H_Present(IDirect3DDevice9* d, const RECT* a, const RECT* b, HWND c, const RGNDATA* e) {
    LARGE_INTEGER t0; QueryPerformanceCounter(&t0);
    HRESULT hr = DevFor(d)->present(d, a, b, c, e);
    AfterPresent(t0, hr);
    return hr;
}
static HRESULT STDMETHODCALLTYPE H_Reset(IDirect3DDevice9* d, D3DPRESENT_PARAMETERS* p) {
    InterlockedIncrement(&g_resets);
    LogPP("Reset request ", p);
    ApplyFixes(p, g_mainWnd);
    HRESULT hr = DevFor(d)->reset(d, p);
    Log("Reset -> hr=0x%08lx", (unsigned long)hr);
    return hr;
}
static HRESULT STDMETHODCALLTYPE H_TCL(IDirect3DDevice9* d) {   // TestCooperativeLevel: anything but OK = device lost
    HRESULT hr = DevFor(d)->tcl(d);
    if (hr != D3D_OK) {
        LONG n = InterlockedIncrement(&g_lost);
        if (n <= 20 || n % 500 == 0) Log("TestCooperativeLevel -> 0x%08lx (#%ld)", (unsigned long)hr, n);
    }
    return hr;
}

static void HookDevice(IDirect3DDevice9* dev) {
    void** vt = *(void***)dev;
    DevHooks* h = DevFor(dev);
    if (h && vt[17] == (void*)H_Present) return;     // this vtable is already ours
    if (!h) { h = &g_dev[g_devNext++ % MAX_DEV]; h->vt = vt; }   // (a freed vtable's address can come back: slot is re-patched below)
    PatchVtable(vt, 3,  (void*)H_TCL,     (void**)&h->tcl);
    PatchVtable(vt, 16, (void*)H_Reset,   (void**)&h->reset);
    PatchVtable(vt, 17, (void*)H_Present, (void**)&h->present);
    Log("device vtable %p patched: TestCooperativeLevel, Reset, Present", vt);
}

static HRESULT STDMETHODCALLTYPE H_CreateDevice(IDirect3D9* d3d, UINT adapter, D3DDEVTYPE type, HWND focus, DWORD flags, D3DPRESENT_PARAMETERS* pp, IDirect3DDevice9** out) {
    char cn[64];
    Log("CreateDevice adapter=%u type=%d focus=%p(%s) behavior=0x%lx", adapter, (int)type, focus, ClassOf(focus, cn, 64), flags);
    LogPP("  requested", pp);
    g_mainWnd = pp->hDeviceWindow ? pp->hDeviceWindow : focus;
    ApplyFixes(pp, focus);
    if (g_cfg.forceWindowed) LogPP("  modified ", pp);
    HRESULT hr = O_CreateDevice(d3d, adapter, type, focus, flags, pp, out);
    Log("  -> hr=0x%08lx dev=%p", (unsigned long)hr, out ? *out : nullptr);
    if (SUCCEEDED(hr) && out && *out) { HookDevice(*out); SubclassMainWindow(g_mainWnd); LogPP("  actual   ", pp); }
    return hr;
}

static void* g_d3dVtbl;
static void HookD3D(IDirect3D9* d) {
    void** vt = *(void***)d;
    if (g_d3dVtbl) return;                           // game creates two IDirect3D9, same class
    g_d3dVtbl = vt;
    PatchVtable(vt, 16, (void*)H_CreateDevice, (void**)&O_CreateDevice);
    Log("IDirect3D9 vtable %p patched: CreateDevice", vt);
}

static HMODULE EnsureRealD3D9() {
    if (!g_realD3D9) {
        g_realD3D9 = LoadReal(L"d3d9.dll");
        for (int i = 0; i < (int)(sizeof kD3D9Fwd / sizeof *kD3D9Fwd); ++i)
            g_fwd[i] = g_realD3D9 ? GetProcAddress(g_realD3D9, kD3D9Fwd[i]) : NULL;
    }
    return g_realD3D9;
}

static FARPROC __cdecl ResolveFwd(int idx) { Init(); EnsureRealD3D9(); return g_fwd[idx]; }

extern "C" IDirect3D9* WINAPI B3_Direct3DCreate9(UINT ver) {
    Init();
    StartStatsOnce();
    HMODULE m = EnsureRealD3D9();
    PFN_Create9 f = m ? (PFN_Create9)GetProcAddress(m, "Direct3DCreate9") : NULL;
    IDirect3D9* d = f ? f(ver) : NULL;
    Log("Direct3DCreate9(%u) -> %p", ver, d);
    if (d) HookD3D(d);
    return d;
}
#pragma comment(linker, "/EXPORT:Direct3DCreate9=_B3_Direct3DCreate9@4")
#endif // B3_D3D9

// ==========================================================================================
#ifdef B3_DDRAW
// ==========================================================================================
// The game only uses DirectDraw for off-screen surfaces, so this half is a safety net: if anything
// asks for exclusive fullscreen / a mode switch while ForceWindowed is on, it is turned down.
static HMODULE g_realDD;
typedef HRESULT (WINAPI* PFN_DDCreate)(GUID*, LPVOID*, IUnknown*);
typedef HRESULT (WINAPI* PFN_DDCreateEx)(GUID*, LPVOID*, REFIID, IUnknown*);

static const char* kDDFwd[] = {                      // order must match the FWD() indexes below
    "AcquireDDThreadLock", "CompleteCreateSysmemSurface", "D3DParseUnknownCommand", "DDGetAttachedSurfaceLcl", "DDInternalLock",
    "DDInternalUnlock", "DSoundHelp", "DirectDrawCreateClipper", "DirectDrawEnumerateA", "DirectDrawEnumerateExA",
    "DirectDrawEnumerateExW", "DirectDrawEnumerateW", "DllCanUnloadNow", "DllGetClassObject", "GetDDSurfaceLocal",
    "GetOLEThunkData", "GetSurfaceFromDC", "RegisterSpecialCase", "ReleaseDDThreadLock", "SetAppCompatData" };
FWD(0, AcquireDDThreadLock) FWD(1, CompleteCreateSysmemSurface) FWD(2, D3DParseUnknownCommand) FWD(3, DDGetAttachedSurfaceLcl)
FWD(4, DDInternalLock) FWD(5, DDInternalUnlock) FWD(6, DSoundHelp) FWD(7, DirectDrawCreateClipper) FWD(8, DirectDrawEnumerateA)
FWD(9, DirectDrawEnumerateExA) FWD(10, DirectDrawEnumerateExW) FWD(11, DirectDrawEnumerateW) FWD(12, DllCanUnloadNow)
FWD(13, DllGetClassObject) FWD(14, GetDDSurfaceLocal) FWD(15, GetOLEThunkData) FWD(16, GetSurfaceFromDC)
FWD(17, RegisterSpecialCase) FWD(18, ReleaseDDThreadLock) FWD(19, SetAppCompatData)

static const GUID kIID_IDirectDraw7 = { 0x15e65ec0, 0x3b9c, 0x11d2, { 0xb9, 0x2f, 0x00, 0x60, 0x97, 0x97, 0xea, 0x5b } };

typedef HRESULT (STDMETHODCALLTYPE* PFN_DD_QI)(void*, REFIID, void**);
typedef HRESULT (STDMETHODCALLTYPE* PFN_DD_SetCoop)(void*, HWND, DWORD);
typedef HRESULT (STDMETHODCALLTYPE* PFN_DD_SetMode)(void*, DWORD, DWORD, DWORD, DWORD, DWORD);
typedef HRESULT (STDMETHODCALLTYPE* PFN_DD_Restore)(void*);
static PFN_DD_QI O_DD_QI; static PFN_DD_SetCoop O_DD_SetCoop; static PFN_DD_SetMode O_DD_SetMode; static PFN_DD_Restore O_DD_Restore;

static void HookDD7(void* obj, const char* why);

// old-style DirectDrawCreate hands back a v1 object, v7 comes later via QueryInterface
static HRESULT STDMETHODCALLTYPE H_DD_QI(void* self, REFIID riid, void** ppv) {
    HRESULT hr = O_DD_QI(self, riid, ppv);
    if (SUCCEEDED(hr) && ppv && *ppv && IsEqualGUID(riid, kIID_IDirectDraw7)) HookDD7(*ppv, "QueryInterface");
    return hr;
}
static HRESULT STDMETHODCALLTYPE H_DD_SetCoop(void* self, HWND w, DWORD f) {
    char cn[64];
    Log("DDraw SetCooperativeLevel hwnd=%p(%s) flags=0x%lx%s%s%s", w, ClassOf(w, cn, 64), f,
        (f & DDSCL_EXCLUSIVE) ? " EXCLUSIVE" : "", (f & DDSCL_FULLSCREEN) ? " FULLSCREEN" : "", (f & DDSCL_NORMAL) ? " NORMAL" : "");
    if (g_cfg.forceWindowed && (f & (DDSCL_EXCLUSIVE | DDSCL_FULLSCREEN))) { f = DDSCL_NORMAL; Log("  FIX -> DDSCL_NORMAL"); }
    return O_DD_SetCoop(self, w, f);
}
static HRESULT STDMETHODCALLTYPE H_DD_SetMode(void* self, DWORD w, DWORD h, DWORD bpp, DWORD hz, DWORD fl) {
    Log("DDraw SetDisplayMode %lux%lu bpp=%lu hz=%lu flags=0x%lx", w, h, bpp, hz, fl);
    if (g_cfg.forceWindowed) { Log("  FIX -> suppressed"); return DD_OK; }
    return O_DD_SetMode(self, w, h, bpp, hz, fl);
}
static HRESULT STDMETHODCALLTYPE H_DD_Restore(void* self) {
    Log("DDraw RestoreDisplayMode");
    if (g_cfg.forceWindowed) { Log("  FIX -> suppressed (no mode was changed)"); return DD_OK; }
    return O_DD_Restore(self);
}

static void* g_ddVtbl;
static void HookDD7(void* obj, const char* why) {
    void** vt = *(void***)obj;
    if (g_ddVtbl) return;                            // one original per function, first vtable wins
    g_ddVtbl = vt;
    PatchVtable(vt, 19, (void*)H_DD_Restore, (void**)&O_DD_Restore);
    PatchVtable(vt, 20, (void*)H_DD_SetCoop, (void**)&O_DD_SetCoop);
    PatchVtable(vt, 21, (void*)H_DD_SetMode, (void**)&O_DD_SetMode);
    Log("IDirectDraw7 vtable %p patched (%s): RestoreDisplayMode, SetCooperativeLevel, SetDisplayMode", vt, why);
}

static HMODULE EnsureRealDD() {
    if (!g_realDD) {
        g_realDD = LoadReal(L"ddraw.dll");
        for (int i = 0; i < (int)(sizeof kDDFwd / sizeof *kDDFwd); ++i)
            g_fwd[i] = g_realDD ? GetProcAddress(g_realDD, kDDFwd[i]) : NULL;
    }
    return g_realDD;
}

static FARPROC __cdecl ResolveFwd(int idx) { Init(); EnsureRealDD(); return g_fwd[idx]; }

extern "C" HRESULT WINAPI B3_DirectDrawCreate(GUID* guid, LPVOID* out, IUnknown* outer) {
    Init();
    HMODULE m = EnsureRealDD();
    PFN_DDCreate f = m ? (PFN_DDCreate)GetProcAddress(m, "DirectDrawCreate") : NULL;
    HRESULT hr = f ? f(guid, out, outer) : E_FAIL;
    Log("DirectDrawCreate -> hr=0x%08lx %p", (unsigned long)hr, out ? *out : nullptr);
    if (SUCCEEDED(hr) && out && *out && !O_DD_QI) PatchVtable(*(void***)*out, 0, (void*)H_DD_QI, (void**)&O_DD_QI);
    return hr;
}
extern "C" HRESULT WINAPI B3_DirectDrawCreateEx(GUID* guid, LPVOID* out, REFIID iid, IUnknown* outer) {
    Init();
    HMODULE m = EnsureRealDD();
    PFN_DDCreateEx f = m ? (PFN_DDCreateEx)GetProcAddress(m, "DirectDrawCreateEx") : NULL;
    HRESULT hr = f ? f(guid, out, iid, outer) : E_FAIL;
    Log("DirectDrawCreateEx -> hr=0x%08lx %p", (unsigned long)hr, out ? *out : nullptr);
    if (SUCCEEDED(hr) && out && *out && IsEqualGUID(iid, kIID_IDirectDraw7)) HookDD7(*out, "DirectDrawCreateEx");
    return hr;
}
#pragma comment(linker, "/EXPORT:DirectDrawCreate=_B3_DirectDrawCreate@12")
#pragma comment(linker, "/EXPORT:DirectDrawCreateEx=_B3_DirectDrawCreateEx@16")
#endif // B3_DDRAW
