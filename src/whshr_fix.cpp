// Warhammer: Shadow of the Horned Rat - 4K 4:3 Borderless Upscaler + Alt-Tab Fix + Background Audio
// Drop-in dsound.dll proxy (32-bit x86). Zero modifications to WHSHR.exe or rtfix.dll.
//
// Architecture:
//   1. Keeps WHSHR.exe's native 640x480 WinG/GDI main window + all 46 child windows (Button,
//      BitmapScrn, CommanderClass, MagicContClass, TextOutA, SmackBlit) intact at (0,0) 640x480
//      with permanent WS_POPUP borderless style.
//   2. Creates an owned WS_EX_NOACTIVATE 4K borderless black presenter window (0,0,monW,monH)
//      and uses DwmRegisterThumbnail (GPU hardware scaling, 0% CPU, 240Hz) to scale the 640x480
//      client area centered at 4:3 with black pillarboxes.
//   3. Forwards mouse input & WM_SETCURSOR from the 4K presenter to the exact child HWND in
//      640x480 coordinates, hooks GetCursorPos, and installs a WH_GETMESSAGE hook so captured
//      drags & standard Win32 Button clicks receive mapped 640x480 coordinates.
//   4. Blocks WM_ACTIVATE(WA_INACTIVE) & WM_ACTIVATEAPP(FALSE) on the main game window (plus
//      enforces WS_POPUP in SetWindowLongA / WM_STYLECHANGING and DSBCAPS_GLOBALFOCUS /
//      DSSCL_PRIORITY on DirectSound) so neither window borders nor audio pauses happen on Alt-Tab.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

// ============================================================================
// Global State
// ============================================================================

static HMODULE    g_hSelfModule    = nullptr;
static HMODULE    g_realDSound     = nullptr;
static HWND       g_gameHwnd       = nullptr;
static HWND       g_presenterHwnd  = nullptr;
static WNDPROC    g_origWndProc    = nullptr;
static HHOOK      g_hGetMsgHook    = nullptr;
static HDC        g_memDC          = nullptr;
static HBITMAP    g_memBmp         = nullptr;
static void*      g_memBits        = nullptr;
static uint8_t*   g_prevBits       = nullptr;
static bool       g_hasPrevFrame   = false;
static bool       g_pastDisclaimer = false;
static bool       g_presenterClassReg = false;
static bool       g_inInternalStyleChange = false;
static bool       g_inInternalPosChange   = false;
static bool       g_logInited      = false;

// Configurable via optional whshr_fix.ini next to dsound.dll
struct FixConfig {
    bool borderlessUpscale = true;
    bool keepAspectRatio   = true;
    bool sharpScaling      = true;
    bool fixHighDpiFonts   = true;
    bool blockAltTabBorder = true;
    bool backgroundAudio   = true;
    bool skipDisclaimer    = true;
    bool portableMode      = true;
    bool boostPlayerUnits  = false;
    bool enableLog         = false;
};

static FixConfig g_cfg{};

static void GetSidecarPath(const char* filename, char* outPath, size_t outSize) {
    if (GetModuleFileNameA(g_hSelfModule, outPath, static_cast<DWORD>(outSize)) == 0) {
        snprintf(outPath, outSize, "%s", filename);
        return;
    }
    char* slash = strrchr(outPath, '\\');
    if (slash) {
        snprintf(slash + 1, outSize - static_cast<size_t>((slash + 1) - outPath), "%s", filename);
    } else {
        snprintf(outPath, outSize, "%s", filename);
    }
}

static void LoadConfig() {
    char iniPath[MAX_PATH];
    GetSidecarPath("whshr_fix.ini", iniPath, sizeof(iniPath));
    g_cfg.borderlessUpscale = GetPrivateProfileIntA("Display", "BorderlessUpscale", 1, iniPath) != 0;
    g_cfg.keepAspectRatio   = GetPrivateProfileIntA("Display", "KeepAspectRatio",   1, iniPath) != 0;
    g_cfg.sharpScaling      = GetPrivateProfileIntA("Display", "SharpScaling",      1, iniPath) != 0;
    g_cfg.fixHighDpiFonts   = GetPrivateProfileIntA("Display", "FixHighDpiFonts",   1, iniPath) != 0;
    g_cfg.blockAltTabBorder = GetPrivateProfileIntA("Window",  "BlockAltTabBorder", 1, iniPath) != 0;
    g_cfg.backgroundAudio   = GetPrivateProfileIntA("Audio",   "BackgroundAudio",   1, iniPath) != 0;
    g_cfg.skipDisclaimer    = GetPrivateProfileIntA("Startup", "SkipDisclaimer",    1, iniPath) != 0;
    g_cfg.portableMode      = GetPrivateProfileIntA("Startup", "PortableMode",      1, iniPath) != 0;
    g_cfg.boostPlayerUnits  = GetPrivateProfileIntA("Cheats",  "BoostPlayerUnits",  0, iniPath) != 0;
    g_cfg.enableLog         = GetPrivateProfileIntA("Debug",   "EnableLog",         0, iniPath) != 0;
    if (!g_cfg.skipDisclaimer) {
        g_pastDisclaimer = true;
    }
}

static int g_virtW = 640;
static int g_virtH = 480;
static int g_monW  = 1920;
static int g_monH  = 1080;
static int g_vpX   = 0;
static int g_vpY   = 0;
static int g_vpW   = 1440;
static int g_vpH   = 1080;

static void LogMsg(const char* fmt, ...) {
    if (!g_cfg.enableLog) return;
    char path[MAX_PATH];
    GetSidecarPath("whshr_fix.log", path, sizeof(path));

    FILE* f = fopen(path, g_logInited ? "a" : "w");
    if (!f) return;
    g_logInited = true;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

static void UpdateViewport() {
    g_monW = GetSystemMetrics(SM_CXSCREEN);
    g_monH = GetSystemMetrics(SM_CYSCREEN);
    if (g_monW <= 0) g_monW = 1920;
    if (g_monH <= 0) g_monH = 1080;

    if (!g_cfg.keepAspectRatio) {
        g_vpX = 0;
        g_vpY = 0;
        g_vpW = g_monW;
        g_vpH = g_monH;
        return;
    }

    // Fit 4:3 (g_virtW x g_virtH) centered inside monitor with aspect ratio preserved
    double scaleX = static_cast<double>(g_monW) / static_cast<double>(g_virtW);
    double scaleY = static_cast<double>(g_monH) / static_cast<double>(g_virtH);
    double scale  = (scaleX < scaleY) ? scaleX : scaleY;

    g_vpW = static_cast<int>(g_virtW * scale + 0.5);
    g_vpH = static_cast<int>(g_virtH * scale + 0.5);
    g_vpX = (g_monW - g_vpW) / 2;
    g_vpY = (g_monH - g_vpH) / 2;
}

static inline int MapXToVirt(int sx) {
    if (g_vpW <= 0) return sx;
    int vx = ((sx - g_vpX) * g_virtW) / g_vpW;
    if (vx < 0) vx = 0;
    if (vx >= g_virtW) vx = g_virtW - 1;
    return vx;
}

static inline int MapYToVirt(int sy) {
    if (g_vpH <= 0) return sy;
    int vy = ((sy - g_vpY) * g_virtH) / g_vpH;
    if (vy < 0) vy = 0;
    if (vy >= g_virtH) vy = g_virtH - 1;
    return vy;
}

static inline int MapXToScreen(int vx) {
    if (g_virtW <= 0) return vx;
    return g_vpX + (vx * g_vpW) / g_virtW;
}

static inline int MapYToScreen(int vy) {
    if (g_virtH <= 0) return vy;
    return g_vpY + (vy * g_vpH) / g_virtH;
}

static bool IsChildOrSelf(HWND root, HWND hwnd) {
    if (!root || !hwnd) return false;
    return hwnd == root || IsChild(root, hwnd) != FALSE;
}

static bool IsModalDialogActive() {
    HWND fg = GetForegroundWindow();
    if (!fg) return false;
    if (fg == g_gameHwnd || fg == g_presenterHwnd) return false;
    DWORD fgPid = 0;
    GetWindowThreadProcessId(fg, &fgPid);
    return fgPid == GetCurrentProcessId();
}

// ============================================================================
// IAT Hook Helper (100% immune to Win11 WOW64 system DLL stub layouts)
// ============================================================================

static bool PatchModuleIAT(HMODULE hMod, const char* targetDll, const char* targetFunc, void* hookFn, void** outOrig) {
    if (!hMod) return false;
    auto* base = reinterpret_cast<uint8_t*>(hMod);
    auto* dos  = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    auto* nt   = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;

    const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return false;

    auto* desc = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress);
    for (; desc->Name != 0; ++desc) {
        const char* dllName = reinterpret_cast<const char*>(base + desc->Name);
        if (_stricmp(dllName, targetDll) != 0) continue;

        auto* origThunk = reinterpret_cast<IMAGE_THUNK_DATA*>(
            base + (desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk));
        auto* iatThunk  = reinterpret_cast<IMAGE_THUNK_DATA*>(base + desc->FirstThunk);

        for (; origThunk->u1.AddressOfData != 0; ++origThunk, ++iatThunk) {
            if (IMAGE_SNAP_BY_ORDINAL(origThunk->u1.Ordinal)) continue;
            auto* impByName = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + origThunk->u1.AddressOfData);
            if (strcmp(reinterpret_cast<const char*>(impByName->Name), targetFunc) != 0) continue;

            DWORD oldProt = 0;
            if (!VirtualProtect(&iatThunk->u1.Function, sizeof(void*), PAGE_READWRITE, &oldProt)) {
                return false;
            }
            if (outOrig && !*outOrig) {
                *outOrig = reinterpret_cast<void*>(iatThunk->u1.Function);
            }
            iatThunk->u1.Function = reinterpret_cast<uintptr_t>(hookFn);
            VirtualProtect(&iatThunk->u1.Function, sizeof(void*), oldProt, &oldProt);
            return true;
        }
    }
    return false;
}

// ============================================================================
// Minimal x86 5-byte inline hook helper (for hotpatchable Win32 APIs)
// ============================================================================

static void* MakeTrampoline(void* target, size_t len) {
    auto* stub = static_cast<uint8_t*>(VirtualAlloc(nullptr, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!stub) return nullptr;
    memcpy(stub, target, len);
    stub[len] = 0xE9;
    int32_t rel = static_cast<int32_t>((reinterpret_cast<uintptr_t>(target) + len) - (reinterpret_cast<uintptr_t>(stub + len) + 5));
    memcpy(stub + len + 1, &rel, 4);
    FlushInstructionCache(GetCurrentProcess(), stub, len + 5);
    return stub;
}

static bool HookWin32Api(const char* modName, const char* procName, void* hookFn, void** outOrig) {
    HMODULE hMod = GetModuleHandleA(modName);
    if (!hMod) hMod = LoadLibraryA(modName);
    if (!hMod) return false;
    auto* p = reinterpret_cast<uint8_t*>(GetProcAddress(hMod, procName));
    if (!p) return false;

    // Follow 6-byte indirect JMP thunk (FF 25 <ptr>) if present on Win11 WOW64
    if (p[0] == 0xFF && p[1] == 0x25) {
        auto** targetPtr = *reinterpret_cast<uint8_t***>(p + 2);
        if (targetPtr && *targetPtr) p = *targetPtr;
    }

    size_t len = 0;
    if (p[0] == 0x8B && p[1] == 0xFF && p[2] == 0x55 && p[3] == 0x8B && p[4] == 0xEC) {
        len = 5;
    } else if (p[0] == 0x6A && p[2] == 0x68) {
        len = 7;
    } else if (p[0] == 0x55 && p[1] == 0x8B && p[2] == 0xEC && (p[3] == 0x83 || p[3] == 0x81)) {
        len = (p[3] == 0x83) ? 6 : 9;
    } else {
        return false;
    }

    void* tramp = MakeTrampoline(p, len);
    if (!tramp) return false;
    *outOrig = tramp;

    DWORD oldProt = 0;
    if (!VirtualProtect(p, len, PAGE_EXECUTE_READWRITE, &oldProt)) return false;
    p[0] = 0xE9;
    int32_t rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(hookFn) - (reinterpret_cast<uintptr_t>(p) + 5));
    memcpy(p + 1, &rel, 4);
    for (size_t i = 5; i < len; ++i) p[i] = 0x90;
    VirtualProtect(p, len, oldProt, &oldProt);
    FlushInstructionCache(GetCurrentProcess(), p, len);
    return true;
}

// ============================================================================
// Original Win32 Function Pointers
// ============================================================================

using ChangeDisplaySettingsAFn = LONG(WINAPI*)(DEVMODEA*, DWORD);
using SetWindowPosFn           = BOOL(WINAPI*)(HWND, HWND, int, int, int, int, UINT);
using SetWindowLongAFn         = LONG(WINAPI*)(HWND, int, LONG);
using GetCursorPosFn           = BOOL(WINAPI*)(LPPOINT);
using SetCursorPosFn           = BOOL(WINAPI*)(int, int);
using GetMessagePosFn          = DWORD(WINAPI*)();
using WindowFromPointFn        = HWND(WINAPI*)(POINT);
using CreateWindowExAFn        = HWND(WINAPI*)(DWORD, LPCSTR, LPCSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID);
using MoveWindowFn             = BOOL(WINAPI*)(HWND, int, int, int, int, BOOL);
using ShowWindowFn             = BOOL(WINAPI*)(HWND, int);
using GetSystemMetricsFn       = int(WINAPI*)(int);
using GetDeviceCapsFn          = int(WINAPI*)(HDC, int);
using CreateFileAFn            = HANDLE(WINAPI*)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);

static ChangeDisplaySettingsAFn g_origCDS             = nullptr;
static SetWindowPosFn           g_origSetWindowPos    = nullptr;
static SetWindowLongAFn         g_origSetWindowLongA  = nullptr;
static GetCursorPosFn           g_origGetCursorPos    = nullptr;
static SetCursorPosFn           g_origSetCursorPos    = nullptr;
static GetMessagePosFn          g_origGetMessagePos   = nullptr;
static WindowFromPointFn        g_origWindowFromPoint = nullptr;
static CreateWindowExAFn        g_origCreateWindowExA = nullptr;
static MoveWindowFn             g_origMoveWindow      = nullptr;
static ShowWindowFn             g_origShowWindow      = nullptr;
static GetSystemMetricsFn       g_origGetSystemMetrics = nullptr;
static GetDeviceCapsFn          g_origGetDeviceCaps   = nullptr;
static CreateFileAFn            g_origCreateFileA     = nullptr;

static int CallOrigGetSystemMetrics(int nIndex) {
    return g_origGetSystemMetrics ? g_origGetSystemMetrics(nIndex) : GetSystemMetrics(nIndex);
}

static BOOL CallOrigShowWindow(HWND hWnd, int nCmdShow) {
    return g_origShowWindow ? g_origShowWindow(hWnd, nCmdShow) : ShowWindow(hWnd, nCmdShow);
}

static BOOL CallOrigGetCursorPos(LPPOINT pt) {
    return g_origGetCursorPos ? g_origGetCursorPos(pt) : GetCursorPos(pt);
}

static BOOL CallOrigSetWindowPos(HWND hWnd, HWND hAfter, int X, int Y, int cx, int cy, UINT flags) {
    return g_origSetWindowPos ? g_origSetWindowPos(hWnd, hAfter, X, Y, cx, cy, flags)
                              : SetWindowPos(hWnd, hAfter, X, Y, cx, cy, flags);
}

static LONG CallOrigSetWindowLongA(HWND hWnd, int nIndex, LONG dwNewLong) {
    return g_origSetWindowLongA ? g_origSetWindowLongA(hWnd, nIndex, dwNewLong)
                                : SetWindowLongA(hWnd, nIndex, dwNewLong);
}

// ============================================================================
// Deepest Child Window Hit-Test (in g_gameHwnd client 640x480 coords)
// ============================================================================

static HWND FindTargetChild(int vx, int vy, POINT* outClientPt) {
    HWND cap = GetCapture();
    if (cap && cap != g_presenterHwnd && IsChildOrSelf(g_gameHwnd, cap)) {
        POINT pt{ vx, vy };
        if (cap != g_gameHwnd) {
            MapWindowPoints(g_gameHwnd, cap, &pt, 1);
        }
        *outClientPt = pt;
        return cap;
    }

    HWND cur = g_gameHwnd;
    POINT pt{ vx, vy };
    for (int depth = 0; depth < 16; ++depth) {
        HWND child = ChildWindowFromPointEx(cur, pt, CWP_SKIPINVISIBLE | CWP_SKIPDISABLED | CWP_SKIPTRANSPARENT);
        if (!child || child == cur) break;
        MapWindowPoints(cur, child, &pt, 1);
        cur = child;
    }
    *outClientPt = pt;
    return cur;
}

// ============================================================================
// WH_GETMESSAGE Hook: maps captured mouse messages (e.g. Win32 Button clicks)
// ============================================================================

static LRESULT CALLBACK Hook_GetMsgProc(int code, WPARAM wParam, LPARAM lParam) {
    if (code == HC_ACTION && wParam == PM_REMOVE && g_gameHwnd && g_presenterHwnd && IsWindowVisible(g_presenterHwnd)) {
        auto* msg = reinterpret_cast<MSG*>(lParam);
        if (msg && msg->hwnd && msg->hwnd != g_presenterHwnd && IsChildOrSelf(g_gameHwnd, msg->hwnd)) {
            if (msg->message >= WM_MOUSEMOVE && msg->message <= WM_MBUTTONDBLCLK) {
                if (!IsModalDialogActive()) {
                    int vx = MapXToVirt(msg->pt.x);
                    int vy = MapYToVirt(msg->pt.y);
                    msg->pt.x = vx;
                    msg->pt.y = vy;
                    POINT pt{ vx, vy };
                    if (msg->hwnd != g_gameHwnd) {
                        MapWindowPoints(g_gameHwnd, msg->hwnd, &pt, 1);
                    }
                    msg->lParam = MAKELPARAM(static_cast<int16_t>(pt.x), static_cast<int16_t>(pt.y));
                }
            }
        }
    }
    return CallNextHookEx(g_hGetMsgHook, code, wParam, lParam);
}

// ============================================================================
// 4K Layered Offscreen BitBlt + StretchBlt Presenter (Zero-Flicker 4:3)
// ============================================================================

constexpr UINT_PTR kPresentTimerId = 0x5748; // 'WH'
constexpr UINT     kMsgForwardMouse = WM_APP + 0x42; // Outside 0x200..0x209 so rtfix.dll PeekMessageA never eats clicks!

struct PendingMouseEvent {
    HWND   target;
    UINT   msg;
    WPARAM wParam;
    LPARAM lParam;
};

static PendingMouseEvent g_mouseQueue[64]{};
static uint32_t          g_mouseHead = 0;
static uint32_t          g_mouseTail = 0;

static void EnqueueMouseClick(HWND presenter, HWND target, UINT msg, WPARAM wParam, LPARAM lParam) {
    uint32_t next = (g_mouseTail + 1) & 63u;
    if (next == g_mouseHead) {
        g_mouseHead = (g_mouseHead + 1) & 63u; // drop oldest if full
    }
    g_mouseQueue[g_mouseTail] = PendingMouseEvent{ target, msg, wParam, lParam };
    g_mouseTail = next;
    PostMessageA(presenter, kMsgForwardMouse, 0, 0);
}

static void FlushMouseQueue() {
    while (g_mouseHead != g_mouseTail) {
        PendingMouseEvent ev = g_mouseQueue[g_mouseHead];
        g_mouseHead = (g_mouseHead + 1) & 63u;
        if (ev.target && IsWindow(ev.target)) {
            SendMessageA(ev.target, ev.msg, ev.wParam, ev.lParam);
        }
    }
}

static void EnableProcessDpiAwareness() {
    // Eliminates the need for ~ HIGHDPIAWARE in Windows Registry (makes the folder 100% portable, e.g. from a NAS).
    HMODULE hUser32 = GetModuleHandleA("user32.dll");
    if (!hUser32) return;
    using SetDpiCtxFn = BOOL(WINAPI*)(HANDLE);
    auto pSetDpiCtx = reinterpret_cast<SetDpiCtxFn>(GetProcAddress(hUser32, "SetProcessDpiAwarenessContext"));
    if (pSetDpiCtx) {
        // DPI_AWARENESS_CONTEXT_SYSTEM_AWARE = (HANDLE)-2
        if (pSetDpiCtx(reinterpret_cast<HANDLE>(static_cast<intptr_t>(-2)))) return;
    }
    using SetDpiAwareFn = BOOL(WINAPI*)();
    auto pSetDpiAware = reinterpret_cast<SetDpiAwareFn>(GetProcAddress(hUser32, "SetProcessDPIAware"));
    if (pSetDpiAware) pSetDpiAware();
}

static void SetupPortableEnvironment() {
    if (!g_cfg.portableMode) return;
    char gameDir[MAX_PATH]{};
    if (GetModuleFileNameA(g_hSelfModule, gameDir, MAX_PATH) == 0) return;
    char* slash = strrchr(gameDir, '\\');
    if (slash) *slash = '\0';
    // Ensure relative paths (like .\warhammer.ini in MINDM.DLL) always resolve to the game folder
    // even when launched from a shortcut, UNC/NAS share, or another working directory.
    SetCurrentDirectoryA(gameDir);
    char saveDir[MAX_PATH]{};
    snprintf(saveDir, sizeof(saveDir), "%s\\SAVE", gameDir);
    CreateDirectoryA(saveDir, nullptr);
}

static void EnsureOffscreenBuffer() {
    if (g_memDC && g_memBmp) return;
    HDC screenDC = GetDC(nullptr);
    g_memDC = CreateCompatibleDC(screenDC);
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth       = g_virtW;
    bmi.bmiHeader.biHeight      = -g_virtH; // top-down 32-bit DIB
    bmi.bmiHeader.biPlanes      = 1;
    bmi.bmiHeader.biBitCount    = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    g_memBmp = CreateDIBSection(screenDC, &bmi, DIB_RGB_COLORS, &g_memBits, nullptr, 0);
    if (g_memBmp) {
        SelectObject(g_memDC, g_memBmp);
    }
    ReleaseDC(nullptr, screenDC);
    if (!g_prevBits) {
        g_prevBits = static_cast<uint8_t*>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, static_cast<size_t>(g_virtW) * g_virtH * 4));
    }
    g_hasPrevFrame = false;
}

static void FillPillarboxes(HDC hdc) {
    HBRUSH black = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    if (g_vpX > 0) {
        RECT leftBar{ 0, 0, g_vpX, g_monH };
        RECT rightBar{ g_vpX + g_vpW, 0, g_monW, g_monH };
        FillRect(hdc, &leftBar, black);
        FillRect(hdc, &rightBar, black);
    }
    if (g_vpY > 0) {
        RECT topBar{ 0, 0, g_monW, g_vpY };
        RECT botBar{ 0, g_vpY + g_vpH, g_monW, g_monH };
        FillRect(hdc, &topBar, black);
        FillRect(hdc, &botBar, black);
    }
}

static void PresentFrame(HDC targetDC, bool forcePaint) {
    static bool s_inPresent = false;
    if (s_inPresent) return;
    if (!g_gameHwnd || !IsWindow(g_gameHwnd) || !g_presenterHwnd || !IsWindow(g_presenterHwnd)) return;
    if (IsIconic(g_gameHwnd)) return;
    s_inPresent = true;
    EnsureOffscreenBuffer();
    if (!g_memDC || !g_memBmp || !g_memBits) { s_inPresent = false; return; }

    if (!g_pastDisclaimer) {
        // Hide the unskippable Games Workshop disclaimer bitmap shown during engine init;
        // show clean black until ATGMovieIntro / GlueWindow starts.
        if (forcePaint) {
            HDC hdc = targetDC ? targetDC : GetDC(g_presenterHwnd);
            if (hdc) {
                RECT rc{ 0, 0, g_monW, g_monH };
                FillRect(hdc, &rc, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
                if (!targetDC) ReleaseDC(g_presenterHwnd, hdc);
            }
        }
        s_inPresent = false;
        return;
    }

    // Because g_gameHwnd has WS_EX_LAYERED (LWA_ALPHA=255), GetDC(g_gameHwnd) reads its
    // dedicated DWM redirection surface directly (no occlusion, no WM_PRINT, no flicker!).
    HDC gameDC = GetDC(g_gameHwnd);
    BOOL ok = FALSE;
    if (gameDC) {
        ok = BitBlt(g_memDC, 0, 0, g_virtW, g_virtH, gameDC, 0, 0, SRCCOPY);
        ReleaseDC(g_gameHwnd, gameDC);
    }
    if (!ok) { s_inPresent = false; return; }

    const size_t frameBytes = static_cast<size_t>(g_virtW) * g_virtH * 4;
    if (!forcePaint && g_hasPrevFrame && g_prevBits && memcmp(g_memBits, g_prevBits, frameBytes) == 0) {
        s_inPresent = false;
        return; // Identical frame: skip blit completely (0% flicker on static screens)
    }
    if (g_prevBits) {
        memcpy(g_prevBits, g_memBits, frameBytes);
        g_hasPrevFrame = true;
    }

    HDC hdc = targetDC ? targetDC : GetDC(g_presenterHwnd);
    if (!hdc) { s_inPresent = false; return; }

    if (forcePaint) {
        FillPillarboxes(hdc);
    }

    if (g_cfg.sharpScaling) {
        SetStretchBltMode(hdc, COLORONCOLOR);
    } else {
        SetStretchBltMode(hdc, HALFTONE);
        SetBrushOrgEx(hdc, 0, 0, nullptr);
    }
    StretchBlt(hdc, g_vpX, g_vpY, g_vpW, g_vpH, g_memDC, 0, 0, g_virtW, g_virtH, SRCCOPY);

    if (!targetDC) {
        ReleaseDC(g_presenterHwnd, hdc);
    }
    s_inPresent = false;
}

static void UpdateThumbnailProps() {
    UpdateViewport();
    if (g_presenterHwnd && IsWindow(g_presenterHwnd)) {
        PresentFrame(nullptr, true);
    }
}

static LRESULT CALLBACK PresenterWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);
        PresentFrame(hdc, true);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_TIMER: {
        if (wParam == kPresentTimerId) {
            PresentFrame(nullptr, false);
            return 0;
        }
        break;
    }
    case WM_MOUSEACTIVATE: {
        if (g_gameHwnd && IsWindow(g_gameHwnd) && GetForegroundWindow() != g_gameHwnd) {
            SetForegroundWindow(g_gameHwnd);
        }
        return MA_NOACTIVATE;
    }
    case WM_SETCURSOR: {
        if (LOWORD(lParam) == HTCLIENT && g_gameHwnd && IsWindow(g_gameHwnd)) {
            POINT screenPt{};
            CallOrigGetCursorPos(&screenPt);
            int vx = MapXToVirt(screenPt.x);
            int vy = MapYToVirt(screenPt.y);
            POINT childPt{};
            HWND target = FindTargetChild(vx, vy, &childPt);
            if (target) {
                SendMessageA(target, WM_SETCURSOR, reinterpret_cast<WPARAM>(target), lParam);
                return TRUE;
            }
        }
        break;
    }
    case kMsgForwardMouse: {
        FlushMouseQueue();
        return 0;
    }
    case WM_MOUSEMOVE: {
        if (g_gameHwnd && IsWindow(g_gameHwnd)) {
            int sx = static_cast<int16_t>(LOWORD(lParam));
            int sy = static_cast<int16_t>(HIWORD(lParam));
            int vx = MapXToVirt(sx);
            int vy = MapYToVirt(sy);
            POINT childPt{};
            HWND target = FindTargetChild(vx, vy, &childPt);
            if (target) {
                return SendMessageA(target, msg, wParam,
                    MAKELPARAM(static_cast<int16_t>(childPt.x), static_cast<int16_t>(childPt.y)));
            }
        }
        return 0;
    }
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_LBUTTONDBLCLK:
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
    case WM_RBUTTONDBLCLK:
    case WM_MBUTTONDOWN:
    case WM_MBUTTONUP:
    case WM_MBUTTONDBLCLK: {
        if (g_gameHwnd && IsWindow(g_gameHwnd)) {
            if ((msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN) && GetForegroundWindow() != g_gameHwnd) {
                SetForegroundWindow(g_gameHwnd);
            }
            int sx = static_cast<int16_t>(LOWORD(lParam));
            int sy = static_cast<int16_t>(HIWORD(lParam));
            int vx = MapXToVirt(sx);
            int vy = MapYToVirt(sy);
            POINT childPt{};
            HWND target = FindTargetChild(vx, vy, &childPt);
            if (target) {
                // Queue via WM_APP+0x42 (outside 0x200..0x209 so rtfix.dll's PeekMessageA flush
                // never eats clicks, while still avoiding synchronous re-entrancy crashes!).
                EnqueueMouseClick(hwnd, target, msg, wParam,
                    MAKELPARAM(static_cast<int16_t>(childPt.x), static_cast<int16_t>(childPt.y)));
            }
        }
        return 0;
    }
    case WM_MOUSEWHEEL: {
        if (g_gameHwnd && IsWindow(g_gameHwnd)) {
            int sx = static_cast<int16_t>(LOWORD(lParam));
            int sy = static_cast<int16_t>(HIWORD(lParam));
            int vx = MapXToVirt(sx);
            int vy = MapYToVirt(sy);
            POINT childPt{};
            HWND target = FindTargetChild(vx, vy, &childPt);
            if (target) {
                PostMessageA(target, msg, wParam,
                    MAKELPARAM(static_cast<int16_t>(vx), static_cast<int16_t>(vy)));
            }
        }
        return 0;
    }
    case WM_DISPLAYCHANGE: {
        UpdateViewport();
        CallOrigSetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, g_monW, g_monH,
                             SWP_NOACTIVATE | SWP_NOZORDER);
        UpdateThumbnailProps();
        return 0;
    }
    default:
        break;
    }
    return DefWindowProcA(hwnd, msg, wParam, lParam);
}

static void TeardownPresenterSafe() {
    if (g_hGetMsgHook) {
        UnhookWindowsHookEx(g_hGetMsgHook);
        g_hGetMsgHook = nullptr;
    }
    if (g_presenterHwnd && IsWindow(g_presenterHwnd)) {
        KillTimer(g_presenterHwnd, kPresentTimerId);
        // Hide only; Windows destroys owned windows automatically when g_gameHwnd is destroyed.
        CallOrigShowWindow(g_presenterHwnd, SW_HIDE);
    }
    g_presenterHwnd = nullptr;
    if (g_memBmp)   { DeleteObject(g_memBmp); g_memBmp = nullptr; }
    if (g_memDC)    { DeleteDC(g_memDC); g_memDC = nullptr; }
    if (g_prevBits) { HeapFree(GetProcessHeap(), 0, g_prevBits); g_prevBits = nullptr; }
    g_memBits = nullptr;
    g_hasPrevFrame = false;
}

static void EnsurePresenterCreated() {
    if (!g_cfg.borderlessUpscale) return;
    if (!g_gameHwnd || !IsWindow(g_gameHwnd)) return;
    if (g_presenterHwnd && IsWindow(g_presenterHwnd)) {
        UpdateThumbnailProps();
        return;
    }

    UpdateViewport();

    if (!g_presenterClassReg) {
        WNDCLASSA wc{};
        wc.style         = CS_OWNDC;
        wc.lpfnWndProc   = PresenterWndProc;
        wc.hInstance     = g_hSelfModule;
        wc.hCursor       = LoadCursorA(nullptr, IDC_ARROW);
        wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
        wc.lpszClassName = "WHSHR_4K_Presenter";
        if (RegisterClassA(&wc) || GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
            g_presenterClassReg = true;
        }
    }

    CreateWindowExAFn createFn = g_origCreateWindowExA ? g_origCreateWindowExA : CreateWindowExA;
    g_presenterHwnd = createFn(
        WS_EX_NOACTIVATE,
        "WHSHR_4K_Presenter",
        "",
        WS_POPUP | WS_VISIBLE,
        0, 0, g_monW, g_monH,
        g_gameHwnd, // Owned by g_gameHwnd -> stays above g_gameHwnd, below other apps on Alt-Tab
        nullptr,
        g_hSelfModule,
        nullptr);

    if (!g_presenterHwnd) {
        LogMsg("ERROR: CreateWindowExA presenter failed, err=%lu", GetLastError());
        return;
    }

    RECT crc{}, prc{};
    GetClientRect(g_gameHwnd, &crc);
    GetWindowRect(g_presenterHwnd, &prc);
    LogMsg("Presenter created (Layered BitBlt+StretchBlt): pres=%p game=%p gameClient=%ldx%ld presRect=(%ld,%ld,%ld,%ld) vp=(%d,%d,%d,%d)",
           g_presenterHwnd, g_gameHwnd,
           crc.right - crc.left, crc.bottom - crc.top,
           prc.left, prc.top, prc.right, prc.bottom,
           g_vpX, g_vpY, g_vpW, g_vpH);

    SetTimer(g_presenterHwnd, kPresentTimerId, 16, nullptr);
    PresentFrame(nullptr, true);

    if (!g_hGetMsgHook) {
        g_hGetMsgHook = SetWindowsHookExA(WH_GETMESSAGE, Hook_GetMsgProc, nullptr, GetCurrentThreadId());
    }
}

// ============================================================================
// Enforce Borderless 640x480 on g_gameHwnd + Subclassed Game WndProc
// ============================================================================

static LONG SanitizeGameStyle(LONG style) {
    style &= ~(WS_CAPTION | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU | WS_BORDER | WS_DLGFRAME);
    style |= WS_POPUP | WS_CLIPCHILDREN;
    return style;
}

static void EnforceGameWindowLayout(bool forceShow = false) {
    if (!g_gameHwnd || !IsWindow(g_gameHwnd)) return;

    g_inInternalStyleChange = true;
    LONG style = GetWindowLongA(g_gameHwnd, GWL_STYLE);
    LONG newStyle = SanitizeGameStyle(style);
    if (forceShow) newStyle |= WS_VISIBLE;
    if (newStyle != style) {
        CallOrigSetWindowLongA(g_gameHwnd, GWL_STYLE, newStyle);
    }
    LONG exStyle = GetWindowLongA(g_gameHwnd, GWL_EXSTYLE);
    LONG newEx = (exStyle & ~(WS_EX_DLGMODALFRAME | WS_EX_CLIENTEDGE | WS_EX_STATICEDGE | WS_EX_WINDOWEDGE | WS_EX_TOPMOST)) | WS_EX_LAYERED;
    if (newEx != exStyle) {
        CallOrigSetWindowLongA(g_gameHwnd, GWL_EXSTYLE, newEx);
    }
    SetLayeredWindowAttributes(g_gameHwnd, 0, 255, LWA_ALPHA);
    g_inInternalStyleChange = false;

    UINT swpFlags = SWP_FRAMECHANGED | SWP_NOACTIVATE;
    if (forceShow) swpFlags |= SWP_SHOWWINDOW;
    g_inInternalPosChange = true;
    CallOrigSetWindowPos(g_gameHwnd, HWND_NOTOPMOST, 0, 0, g_virtW, g_virtH, swpFlags);
    g_inInternalPosChange = false;
}

static LRESULT CALLBACK Hook_GameWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    // Problem #2: Never allow game to restore WS_OVERLAPPEDWINDOW / border on Alt-Tab
    if (g_cfg.blockAltTabBorder && msg == WM_STYLECHANGING && wParam == static_cast<WPARAM>(GWL_STYLE) && lParam) {
        auto* ss = reinterpret_cast<STYLESTRUCT*>(lParam);
        ss->styleNew = static_cast<DWORD>(SanitizeGameStyle(static_cast<LONG>(ss->styleNew)));
        return 0;
    }

    // Problem #2 & #3: Block deactivation handlers that restore window borders & pause MIDI/SFX/battle
    if (g_cfg.backgroundAudio && msg == WM_ACTIVATEAPP && wParam == FALSE) {
        static int s_deactAppCount = 0;
        if (++s_deactAppCount <= 5) LogMsg("Blocked WM_ACTIVATEAPP(FALSE) #%d", s_deactAppCount);
        return 0;
    }
    if (g_cfg.blockAltTabBorder && msg == WM_ACTIVATE && LOWORD(wParam) == WA_INACTIVE) {
        static int s_deactCount = 0;
        if (++s_deactCount <= 5) LogMsg("Blocked WM_ACTIVATE(WA_INACTIVE) #%d", s_deactCount);
        return DefWindowProcA(hwnd, msg, wParam, lParam);
    }

    if (msg == WM_SIZE && g_presenterHwnd && IsWindow(g_presenterHwnd)) {
        if (wParam == SIZE_MINIMIZED) {
            CallOrigShowWindow(g_presenterHwnd, SW_HIDE);
        } else {
            CallOrigShowWindow(g_presenterHwnd, SW_SHOWNA);
            UpdateThumbnailProps();
        }
    }

    if (msg == WM_DESTROY) {
        TeardownPresenterSafe();
    }

    LRESULT res = CallWindowProcA(g_origWndProc, hwnd, msg, wParam, lParam);

    if (msg == WM_SHOWWINDOW && wParam == TRUE) {
        EnforceGameWindowLayout(true);
        EnsurePresenterCreated();
    }
    return res;
}

static bool IsIgnoredWindowClass(const char* cls) {
    if (!cls || !cls[0]) return true;
    return _stricmp(cls, "WHSHR_4K_Presenter") == 0 ||
           _stricmp(cls, "#32770") == 0 ||
           _stricmp(cls, "tooltips_class32") == 0 ||
           _stricmp(cls, "ComboLBox") == 0 ||
           _stricmp(cls, "MSCTFIME UI") == 0 ||
           _stricmp(cls, "IME") == 0;
}

static void AttachToGameWindow(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd) || hwnd == g_presenterHwnd) return;
    if (g_gameHwnd != nullptr) return;

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != GetCurrentProcessId()) return;

    LONG style = GetWindowLongA(hwnd, GWL_STYLE);
    if (style & WS_CHILD) return;
    if (GetWindow(hwnd, GW_OWNER) != nullptr) return;

    char cls[128]{};
    GetClassNameA(hwnd, cls, sizeof(cls));
    if (IsIgnoredWindowClass(cls)) return;

    g_gameHwnd = hwnd;
    LogMsg("Attached to game window hwnd=%p class='%s'", hwnd, cls);

    WNDPROC cur = reinterpret_cast<WNDPROC>(GetWindowLongPtrA(hwnd, GWLP_WNDPROC));
    if (cur && cur != Hook_GameWndProc) {
        g_origWndProc = cur;
        SetWindowLongPtrA(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(Hook_GameWndProc));
    }

    EnforceGameWindowLayout(IsWindowVisible(hwnd) != FALSE);
    if (IsWindowVisible(hwnd)) {
        EnsurePresenterCreated();
    }
}

// ============================================================================
// Win32 API Hooks
// ============================================================================

static LONG WINAPI Hook_ChangeDisplaySettingsA(DEVMODEA* lpDevMode, DWORD dwFlags) {
    if (lpDevMode && lpDevMode->dmPelsWidth > 0 && lpDevMode->dmPelsHeight > 0) {
        g_virtW = static_cast<int>(lpDevMode->dmPelsWidth);
        g_virtH = static_cast<int>(lpDevMode->dmPelsHeight);
        UpdateViewport();
        LogMsg("Blocked ChangeDisplaySettingsA(%dx%d)", g_virtW, g_virtH);
        if (g_gameHwnd) {
            EnforceGameWindowLayout(true);
            EnsurePresenterCreated();
        }
    }
    (void)dwFlags;
    return DISP_CHANGE_SUCCESSFUL;
}

static HWND WINAPI Hook_CreateWindowExA(DWORD dwExStyle, LPCSTR lpClassName, LPCSTR lpWindowName,
                                        DWORD dwStyle, int X, int Y, int nWidth, int nHeight,
                                        HWND hWndParent, HMENU hMenu, HINSTANCE hInstance, LPVOID lpParam) {
    bool isMain = false;
    if (!g_gameHwnd && !(dwStyle & WS_CHILD) && !hWndParent) {
        const char* clsStr = (reinterpret_cast<uintptr_t>(lpClassName) > 0xFFFF) ? lpClassName : "";
        if (!IsIgnoredWindowClass(clsStr)) {
            isMain = true;
            dwStyle = SanitizeGameStyle(static_cast<LONG>(dwStyle));
            dwExStyle &= ~(WS_EX_DLGMODALFRAME | WS_EX_CLIENTEDGE | WS_EX_STATICEDGE | WS_EX_WINDOWEDGE | WS_EX_TOPMOST);
            X = 0;
            Y = 0;
            nWidth = g_virtW;
            nHeight = g_virtH;
        }
    }

    CreateWindowExAFn fn = g_origCreateWindowExA ? g_origCreateWindowExA : CreateWindowExA;
    HWND hwnd = fn(dwExStyle, lpClassName, lpWindowName, dwStyle, X, Y, nWidth, nHeight,
                   hWndParent, hMenu, hInstance, lpParam);
    const char* clsStr = (reinterpret_cast<uintptr_t>(lpClassName) > 0xFFFF) ? lpClassName : "#atom";
    if (!g_pastDisclaimer && (_stricmp(clsStr, "ATGMovieIntro") == 0 || _stricmp(clsStr, "GlueWindow") == 0)) {
        g_pastDisclaimer = true;
        g_hasPrevFrame = false;
    }
    if (hwnd && isMain) {
        AttachToGameWindow(hwnd);
    }
    return hwnd;
}

static LONG WINAPI Hook_SetWindowLongA(HWND hWnd, int nIndex, LONG dwNewLong) {
    if (g_cfg.blockAltTabBorder && !g_inInternalStyleChange && hWnd && hWnd == g_gameHwnd) {
        if (nIndex == GWL_STYLE) {
            dwNewLong = SanitizeGameStyle(dwNewLong);
        } else if (nIndex == GWL_EXSTYLE) {
            dwNewLong = (dwNewLong & ~(WS_EX_DLGMODALFRAME | WS_EX_CLIENTEDGE | WS_EX_STATICEDGE | WS_EX_WINDOWEDGE | WS_EX_TOPMOST)) | (g_cfg.borderlessUpscale ? WS_EX_LAYERED : 0);
        }
    }
    return CallOrigSetWindowLongA(hWnd, nIndex, dwNewLong);
}

static BOOL WINAPI Hook_SetWindowPos(HWND hWnd, HWND hWndInsertAfter, int X, int Y, int cx, int cy, UINT uFlags) {
    if (!g_inInternalPosChange && hWnd && hWnd != g_presenterHwnd) {
        if (!g_gameHwnd) {
            AttachToGameWindow(hWnd);
        }
        if (hWnd == g_gameHwnd) {
            BOOL ok = CallOrigSetWindowPos(hWnd, HWND_NOTOPMOST, 0, 0, g_virtW, g_virtH,
                                           (uFlags & ~SWP_NOSIZE & ~SWP_NOMOVE) | SWP_NOACTIVATE);
            if (IsWindowVisible(hWnd) || (uFlags & SWP_SHOWWINDOW)) {
                EnsurePresenterCreated();
            }
            return ok;
        }
    }
    return CallOrigSetWindowPos(hWnd, hWndInsertAfter, X, Y, cx, cy, uFlags);
}

static BOOL WINAPI Hook_MoveWindow(HWND hWnd, int X, int Y, int nWidth, int nHeight, BOOL bRepaint) {
    if (hWnd && hWnd == g_gameHwnd) {
        X = 0;
        Y = 0;
        nWidth = g_virtW;
        nHeight = g_virtH;
    }
    MoveWindowFn fn = g_origMoveWindow ? g_origMoveWindow : MoveWindow;
    return fn(hWnd, X, Y, nWidth, nHeight, bRepaint);
}

static BOOL WINAPI Hook_ShowWindow(HWND hWnd, int nCmdShow) {
    if (hWnd && hWnd == g_gameHwnd) {
        if (nCmdShow == SW_MAXIMIZE || nCmdShow == SW_SHOWMAXIMIZED) {
            nCmdShow = SW_SHOWNORMAL;
        }
        BOOL ok = CallOrigShowWindow(hWnd, nCmdShow);
        if (nCmdShow != SW_HIDE && nCmdShow != SW_MINIMIZE && nCmdShow != SW_SHOWMINIMIZED) {
            EnforceGameWindowLayout(true);
            EnsurePresenterCreated();
        }
        return ok;
    }
    return CallOrigShowWindow(hWnd, nCmdShow);
}

static int WINAPI Hook_GetSystemMetrics(int nIndex) {
    if (nIndex == SM_CXSCREEN) return g_virtW;
    if (nIndex == SM_CYSCREEN) return g_virtH;
    return CallOrigGetSystemMetrics(nIndex);
}

static int WINAPI Hook_GetDeviceCaps(HDC hdc, int index) {
    if (g_cfg.fixHighDpiFonts && (index == LOGPIXELSX || index == LOGPIXELSY)) return 96;
    return g_origGetDeviceCaps ? g_origGetDeviceCaps(hdc, index) : GetDeviceCaps(hdc, index);
}

// ============================================================================
// Optional In-Memory Player Unit Boost (.MRC virtual read-only redirect)
// Boosts PLAYER_SCRIPT units (WS=8, BS=8, S=7, T=9, W=9, A=3, Ld=10) while
// preserving M, I, s_mount, and s_armr so unit movement is never broken.
// ============================================================================

static bool ContainsCaseInsensitive(const std::string& hay, const char* needle) {
    size_t nlen = strlen(needle);
    if (nlen == 0 || hay.size() < nlen) return false;
    for (size_t i = 0; i + nlen <= hay.size(); ++i) {
        size_t j = 0;
        while (j < nlen && std::tolower(static_cast<unsigned char>(hay[i + j])) ==
                           std::tolower(static_cast<unsigned char>(needle[j]))) {
            ++j;
        }
        if (j == nlen) return true;
    }
    return false;
}

static bool EndsWithMrc(const char* path) {
    if (!path) return false;
    size_t len = strlen(path);
    return len >= 4 && _stricmp(path + len - 4, ".mrc") == 0;
}

static bool BoostMrcContent(const std::string& input, std::string& output, int* outBoostedLines) {
    std::vector<std::string> lines;
    size_t start = 0;
    while (start < input.size()) {
        size_t nl = input.find('\n', start);
        if (nl == std::string::npos) {
            lines.push_back(input.substr(start));
            break;
        }
        lines.push_back(input.substr(start, nl - start + 1));
        start = nl + 1;
    }

    int boostedCount = 0;
    bool inUnit = false;
    size_t unitStart = 0;
    bool isPlayerUnit = false;

    auto flushUnit = [&](size_t unitEnd) {
        if (!isPlayerUnit) return;
        for (size_t i = unitStart; i <= unitEnd; ++i) {
            std::string& line = lines[i];
            if (!ContainsCaseInsensitive(line, "setstats:s_move=")) continue;
            size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string prefix = line.substr(0, eq + 1);
            std::string rest   = line.substr(eq + 1);
            // Strip trailing CR/LF
            std::string eol;
            while (!rest.empty() && (rest.back() == '\r' || rest.back() == '\n')) {
                eol.insert(eol.begin(), rest.back());
                rest.pop_back();
            }
            int vals[9]{};
            if (sscanf(rest.c_str(), "%d,%d,%d,%d,%d,%d,%d,%d,%d",
                       &vals[0], &vals[1], &vals[2], &vals[3], &vals[4],
                       &vals[5], &vals[6], &vals[7], &vals[8]) == 9) {
                // Keep M (vals[0]) and I (vals[6]) original; boost WS, BS, S, T, W, A, Ld
                if (vals[1] < 8)  vals[1] = 8;
                if (vals[2] < 8)  vals[2] = 8;
                if (vals[3] < 7)  vals[3] = 7;
                if (vals[4] < 9)  vals[4] = 9;
                if (vals[5] < 9)  vals[5] = 9;
                if (vals[7] < 3)  vals[7] = 3;
                if (vals[8] < 10) vals[8] = 10;
                char buf[128];
                snprintf(buf, sizeof(buf), "%d,%d,%d,%d,%d,%d,%d,%d,%d",
                         vals[0], vals[1], vals[2], vals[3], vals[4],
                         vals[5], vals[6], vals[7], vals[8]);
                line = prefix + buf + eol;
                ++boostedCount;
            }
        }
    };

    for (size_t i = 0; i < lines.size(); ++i) {
        if (ContainsCaseInsensitive(lines[i], "addunit:")) {
            inUnit = true;
            unitStart = i;
            isPlayerUnit = false;
        } else if (inUnit) {
            if (ContainsCaseInsensitive(lines[i], "PLAYER_SCRIPT")) {
                isPlayerUnit = true;
            }
            if (ContainsCaseInsensitive(lines[i], "endunit:")) {
                flushUnit(i);
                inUnit = false;
                isPlayerUnit = false;
            }
        }
    }

    if (boostedCount == 0) return false;
    output.clear();
    output.reserve(input.size() + 256);
    for (const auto& l : lines) output += l;
    if (outBoostedLines) *outBoostedLines = boostedCount;
    return true;
}

static HANDLE WINAPI Hook_CreateFileA(LPCSTR lpFileName, DWORD dwDesiredAccess, DWORD dwShareMode,
                                      LPSECURITY_ATTRIBUTES lpSecAttr, DWORD dwCreationDisposition,
                                      DWORD dwFlagsAndAttributes, HANDLE hTemplateFile) {
    CreateFileAFn fn = g_origCreateFileA ? g_origCreateFileA : CreateFileA;
    if (g_cfg.boostPlayerUnits && lpFileName && EndsWithMrc(lpFileName) &&
        (dwDesiredAccess & (GENERIC_WRITE | FILE_WRITE_DATA | FILE_APPEND_DATA)) == 0 &&
        (dwDesiredAccess & (GENERIC_READ | FILE_READ_DATA)) != 0 &&
        !ContainsCaseInsensitive(lpFileName, "whshr_boost_")) {
        HANDLE hOrig = fn(lpFileName, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                          nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hOrig != INVALID_HANDLE_VALUE) {
            DWORD sz = GetFileSize(hOrig, nullptr);
            if (sz > 0 && sz < 4 * 1024 * 1024) {
                std::string raw(sz, '\0');
                DWORD bytesRead = 0;
                if (ReadFile(hOrig, &raw[0], sz, &bytesRead, nullptr) && bytesRead > 0) {
                    raw.resize(bytesRead);
                    std::string boosted;
                    int count = 0;
                    if (BoostMrcContent(raw, boosted, &count)) {
                        char tempDir[MAX_PATH]{};
                        if (GetTempPathA(MAX_PATH, tempDir) > 0) {
                            const char* base = strrchr(lpFileName, '\\');
                            base = base ? (base + 1) : lpFileName;
                            char tempFile[MAX_PATH]{};
                            snprintf(tempFile, sizeof(tempFile), "%swhshr_boost_%s", tempDir, base);
                            HANDLE hTmp = fn(tempFile, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                             FILE_ATTRIBUTE_TEMPORARY, nullptr);
                            if (hTmp != INVALID_HANDLE_VALUE) {
                                DWORD written = 0;
                                BOOL wok = WriteFile(hTmp, boosted.data(), static_cast<DWORD>(boosted.size()), &written, nullptr);
                                CloseHandle(hTmp);
                                if (wok && written == boosted.size()) {
                                    CloseHandle(hOrig);
                                    LogMsg("Boosted %d PLAYER_SCRIPT stat lines in '%s'", count, base);
                                    return fn(tempFile, dwDesiredAccess, dwShareMode, lpSecAttr,
                                              dwCreationDisposition, dwFlagsAndAttributes, hTemplateFile);
                                }
                            }
                        }
                    }
                }
            }
            CloseHandle(hOrig);
        }
    }
    return fn(lpFileName, dwDesiredAccess, dwShareMode, lpSecAttr,
              dwCreationDisposition, dwFlagsAndAttributes, hTemplateFile);
}

static BOOL WINAPI Hook_GetCursorPos(LPPOINT lpPoint) {
    BOOL ok = CallOrigGetCursorPos(lpPoint);
    if (ok && lpPoint && g_gameHwnd && g_presenterHwnd && IsWindowVisible(g_presenterHwnd)) {
        if (!IsModalDialogActive()) {
            lpPoint->x = MapXToVirt(lpPoint->x);
            lpPoint->y = MapYToVirt(lpPoint->y);
        }
    }
    return ok;
}

static BOOL WINAPI Hook_SetCursorPos(int X, int Y) {
    if (g_gameHwnd && g_presenterHwnd && IsWindowVisible(g_presenterHwnd) && !IsModalDialogActive()) {
        X = MapXToScreen(X);
        Y = MapYToScreen(Y);
    }
    SetCursorPosFn fn = g_origSetCursorPos ? g_origSetCursorPos : SetCursorPos;
    return fn(X, Y);
}

static DWORD WINAPI Hook_GetMessagePos() {
    GetMessagePosFn fn = g_origGetMessagePos ? g_origGetMessagePos : GetMessagePos;
    DWORD pos = fn();
    if (g_gameHwnd && g_presenterHwnd && IsWindowVisible(g_presenterHwnd) && !IsModalDialogActive()) {
        int sx = static_cast<int16_t>(LOWORD(pos));
        int sy = static_cast<int16_t>(HIWORD(pos));
        int vx = MapXToVirt(sx);
        int vy = MapYToVirt(sy);
        return static_cast<DWORD>(MAKELPARAM(static_cast<int16_t>(vx), static_cast<int16_t>(vy)));
    }
    return pos;
}

static HWND WINAPI Hook_WindowFromPoint(POINT pt) {
    if (g_gameHwnd && g_presenterHwnd && IsWindowVisible(g_presenterHwnd) && !IsModalDialogActive()) {
        if (pt.x >= 0 && pt.x < g_virtW && pt.y >= 0 && pt.y < g_virtH) {
            POINT childPt{};
            HWND target = FindTargetChild(pt.x, pt.y, &childPt);
            if (target) return target;
        }
    }
    WindowFromPointFn fn = g_origWindowFromPoint ? g_origWindowFromPoint : WindowFromPoint;
    return fn(pt);
}

// ============================================================================
// DirectSound Background Audio Hook (DSBCAPS_GLOBALFOCUS + DSSCL_PRIORITY)
// ============================================================================

struct MinimalDSBufferDesc {
    DWORD dwSize;
    DWORD dwFlags;
    DWORD dwBufferBytes;
    DWORD dwReserved;
    void* lpwfxFormat;
    uint8_t extra[32];
};

using CreateSoundBufferFn   = HRESULT(WINAPI*)(void*, const MinimalDSBufferDesc*, void**, void*);
using SetCooperativeLevelFn = HRESULT(WINAPI*)(void*, HWND, DWORD);

static CreateSoundBufferFn   g_origCreateSoundBuffer   = nullptr;
static SetCooperativeLevelFn g_origSetCooperativeLevel = nullptr;

static HRESULT WINAPI Hook_CreateSoundBuffer(void* self, const MinimalDSBufferDesc* desc, void** ppBuf, void* pUnkOuter) {
    if (g_cfg.backgroundAudio && desc && desc->dwSize >= 20 && desc->dwSize <= sizeof(MinimalDSBufferDesc)) {
        constexpr DWORD kPrimaryBuffer = 0x00000001;
        constexpr DWORD kGlobalFocus   = 0x00008000;
        if (!(desc->dwFlags & kPrimaryBuffer)) {
            MinimalDSBufferDesc copy{};
            memcpy(&copy, desc, desc->dwSize);
            copy.dwFlags |= kGlobalFocus;
            return g_origCreateSoundBuffer(self, &copy, ppBuf, pUnkOuter);
        }
    }
    return g_origCreateSoundBuffer(self, desc, ppBuf, pUnkOuter);
}

static HRESULT WINAPI Hook_SetCooperativeLevel(void* self, HWND hwnd, DWORD dwLevel) {
    // Downgrade DSSCL_EXCLUSIVE (3) / DSSCL_WRITEPRIMARY (4) to DSSCL_PRIORITY (2)
    // so DirectSound never mutes when another app takes focus.
    if (g_cfg.backgroundAudio && dwLevel >= 3) dwLevel = 2;
    return g_origSetCooperativeLevel(self, hwnd, dwLevel);
}

static void HookDSoundVtable(void* pDS) {
    if (!pDS) return;
    void** vtbl = *reinterpret_cast<void***>(pDS);
    if (!vtbl) return;

    if (!g_origCreateSoundBuffer) {
        void** slot = &vtbl[3];
        DWORD oldProt = 0;
        if (VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &oldProt)) {
            g_origCreateSoundBuffer = reinterpret_cast<CreateSoundBufferFn>(*slot);
            *slot = reinterpret_cast<void*>(&Hook_CreateSoundBuffer);
            VirtualProtect(slot, sizeof(void*), oldProt, &oldProt);
        }
    }
    if (!g_origSetCooperativeLevel) {
        void** slot = &vtbl[6];
        DWORD oldProt = 0;
        if (VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &oldProt)) {
            g_origSetCooperativeLevel = reinterpret_cast<SetCooperativeLevelFn>(*slot);
            *slot = reinterpret_cast<void*>(&Hook_SetCooperativeLevel);
            VirtualProtect(slot, sizeof(void*), oldProt, &oldProt);
        }
    }
}

static bool LoadRealDSound() {
    if (g_realDSound) return true;
    char sysDir[MAX_PATH];
    if (GetSystemDirectoryA(sysDir, MAX_PATH) == 0) return false;
    char fullPath[MAX_PATH];
    snprintf(fullPath, sizeof(fullPath), "%s\\dsound.dll", sysDir);
    g_realDSound = LoadLibraryA(fullPath);
    return g_realDSound != nullptr;
}

template <typename Fn>
static Fn GetRealProc(const char* name) {
    if (!LoadRealDSound()) return nullptr;
    return reinterpret_cast<Fn>(GetProcAddress(g_realDSound, name));
}

} // namespace

extern "C" {

HRESULT WINAPI DirectSoundCreate(const GUID* pcGuidDevice, void** ppDS, void* pUnkOuter) {
    using Fn = HRESULT(WINAPI*)(const GUID*, void**, void*);
    auto fn = GetRealProc<Fn>("DirectSoundCreate");
    if (!fn) return E_FAIL;
    HRESULT hr = fn(pcGuidDevice, ppDS, pUnkOuter);
    if (SUCCEEDED(hr) && ppDS && *ppDS) {
        HookDSoundVtable(*ppDS);
    }
    return hr;
}

HRESULT WINAPI DirectSoundEnumerateA(void* a, void* b) {
    using Fn = HRESULT(WINAPI*)(void*, void*);
    auto fn = GetRealProc<Fn>("DirectSoundEnumerateA");
    return fn ? fn(a, b) : E_FAIL;
}
HRESULT WINAPI DirectSoundEnumerateW(void* a, void* b) {
    using Fn = HRESULT(WINAPI*)(void*, void*);
    auto fn = GetRealProc<Fn>("DirectSoundEnumerateW");
    return fn ? fn(a, b) : E_FAIL;
}
HRESULT WINAPI DllCanUnloadNow() {
    using Fn = HRESULT(WINAPI*)();
    auto fn = GetRealProc<Fn>("DllCanUnloadNow");
    return fn ? fn() : S_FALSE;
}
HRESULT WINAPI DllGetClassObject(const GUID* a, const GUID* b, void** c) {
    using Fn = HRESULT(WINAPI*)(const GUID*, const GUID*, void**);
    auto fn = GetRealProc<Fn>("DllGetClassObject");
    return fn ? fn(a, b, c) : E_FAIL;
}
HRESULT WINAPI DirectSoundCaptureCreate(const GUID* a, void** b, void* c) {
    using Fn = HRESULT(WINAPI*)(const GUID*, void**, void*);
    auto fn = GetRealProc<Fn>("DirectSoundCaptureCreate");
    return fn ? fn(a, b, c) : E_FAIL;
}
HRESULT WINAPI DirectSoundCaptureEnumerateA(void* a, void* b) {
    using Fn = HRESULT(WINAPI*)(void*, void*);
    auto fn = GetRealProc<Fn>("DirectSoundCaptureEnumerateA");
    return fn ? fn(a, b) : E_FAIL;
}
HRESULT WINAPI DirectSoundCaptureEnumerateW(void* a, void* b) {
    using Fn = HRESULT(WINAPI*)(void*, void*);
    auto fn = GetRealProc<Fn>("DirectSoundCaptureEnumerateW");
    return fn ? fn(a, b) : E_FAIL;
}
HRESULT WINAPI GetDeviceID(const GUID* a, GUID* b) {
    using Fn = HRESULT(WINAPI*)(const GUID*, GUID*);
    auto fn = GetRealProc<Fn>("GetDeviceID");
    return fn ? fn(a, b) : E_FAIL;
}
HRESULT WINAPI DirectSoundFullDuplexCreate(const GUID* a, const GUID* b, void* c, void* d, HWND e, DWORD f, void** g, void** h, void** i, void* j) {
    using Fn = HRESULT(WINAPI*)(const GUID*, const GUID*, void*, void*, HWND, DWORD, void**, void**, void**, void*);
    auto fn = GetRealProc<Fn>("DirectSoundFullDuplexCreate");
    return fn ? fn(a, b, c, d, e, f, g, h, i, j) : E_FAIL;
}
HRESULT WINAPI DirectSoundCreate8(const GUID* a, void** b, void* c) {
    using Fn = HRESULT(WINAPI*)(const GUID*, void**, void*);
    auto fn = GetRealProc<Fn>("DirectSoundCreate8");
    return fn ? fn(a, b, c) : E_FAIL;
}
HRESULT WINAPI DirectSoundCaptureCreate8(const GUID* a, void** b, void* c) {
    using Fn = HRESULT(WINAPI*)(const GUID*, void**, void*);
    auto fn = GetRealProc<Fn>("DirectSoundCaptureCreate8");
    return fn ? fn(a, b, c) : E_FAIL;
}

} // extern "C"

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_hSelfModule = hModule;
        DisableThreadLibraryCalls(hModule);
        LoadConfig();
        if (g_cfg.borderlessUpscale || g_cfg.portableMode) {
            EnableProcessDpiAwareness();
        }
        SetupPortableEnvironment();
        LoadRealDSound();
        UpdateViewport();

        HMODULE hExe   = GetModuleHandleA(nullptr);
        HMODULE hRtfix = GetModuleHandleA("rtfix.dll");

        // Block ChangeDisplaySettingsA (both inline hook + rtfix.dll IAT)
        bool cdsInline = false;
        bool cdsIat    = false;
        if (g_cfg.borderlessUpscale) {
            cdsInline = HookWin32Api("user32.dll", "ChangeDisplaySettingsA",
                                     reinterpret_cast<void*>(&Hook_ChangeDisplaySettingsA),
                                     reinterpret_cast<void**>(&g_origCDS));
            cdsIat    = PatchModuleIAT(hRtfix, "USER32.dll", "ChangeDisplaySettingsA",
                                       reinterpret_cast<void*>(&Hook_ChangeDisplaySettingsA),
                                       reinterpret_cast<void**>(&g_origCDS));
        }

        // Patch WHSHR.exe IAT for window creation, style lock, layout, and cursor mapping
        bool cwIat  = PatchModuleIAT(hExe, "USER32.dll", "CreateWindowExA",
                                     reinterpret_cast<void*>(&Hook_CreateWindowExA),
                                     reinterpret_cast<void**>(&g_origCreateWindowExA));
        bool swlIat = PatchModuleIAT(hExe, "USER32.dll", "SetWindowLongA",
                                     reinterpret_cast<void*>(&Hook_SetWindowLongA),
                                     reinterpret_cast<void**>(&g_origSetWindowLongA));
        bool swpIat = g_cfg.borderlessUpscale ? PatchModuleIAT(hExe, "USER32.dll", "SetWindowPos",
                                     reinterpret_cast<void*>(&Hook_SetWindowPos),
                                     reinterpret_cast<void**>(&g_origSetWindowPos)) : false;
        bool mwIat  = g_cfg.borderlessUpscale ? PatchModuleIAT(hExe, "USER32.dll", "MoveWindow",
                                     reinterpret_cast<void*>(&Hook_MoveWindow),
                                     reinterpret_cast<void**>(&g_origMoveWindow)) : false;
        bool swIat  = g_cfg.borderlessUpscale ? PatchModuleIAT(hExe, "USER32.dll", "ShowWindow",
                                     reinterpret_cast<void*>(&Hook_ShowWindow),
                                     reinterpret_cast<void**>(&g_origShowWindow)) : false;
        bool gsmIat = false;
        bool gcpIat = false;
        bool scpIat = false;
        bool gmpIat = false;
        bool wfpIat = false;
        if (g_cfg.borderlessUpscale) {
            // Patch cursor & screen-metrics IATs across WHSHR.exe AND all game DLLs
            // (especially GAMEF.DLL which handles the 3D battle viewport & edge scrolling!)
            HMODULE gameMods[] = {
                hExe,
                GetModuleHandleA("GAMEF.DLL"),
                GetModuleHandleA("MINDM.DLL"),
                GetModuleHandleA("SMACKW32.DLL"),
                GetModuleHandleA("RLDDF.DLL"),
                GetModuleHandleA("RLDDI.DLL"),
            };
            for (HMODULE m : gameMods) {
                if (!m) continue;
                gsmIat |= PatchModuleIAT(m, "USER32.dll", "GetSystemMetrics",
                                         reinterpret_cast<void*>(&Hook_GetSystemMetrics),
                                         reinterpret_cast<void**>(&g_origGetSystemMetrics));
                gcpIat |= PatchModuleIAT(m, "USER32.dll", "GetCursorPos",
                                         reinterpret_cast<void*>(&Hook_GetCursorPos),
                                         reinterpret_cast<void**>(&g_origGetCursorPos));
                scpIat |= PatchModuleIAT(m, "USER32.dll", "SetCursorPos",
                                         reinterpret_cast<void*>(&Hook_SetCursorPos),
                                         reinterpret_cast<void**>(&g_origSetCursorPos));
                gmpIat |= PatchModuleIAT(m, "USER32.dll", "GetMessagePos",
                                         reinterpret_cast<void*>(&Hook_GetMessagePos),
                                         reinterpret_cast<void**>(&g_origGetMessagePos));
                wfpIat |= PatchModuleIAT(m, "USER32.dll", "WindowFromPoint",
                                         reinterpret_cast<void*>(&Hook_WindowFromPoint),
                                         reinterpret_cast<void**>(&g_origWindowFromPoint));
            }
        }
        bool gdcIat = g_cfg.fixHighDpiFonts ? PatchModuleIAT(hExe, "RTFIX.dll", "GetDeviceCaps",
                                     reinterpret_cast<void*>(&Hook_GetDeviceCaps),
                                     reinterpret_cast<void**>(&g_origGetDeviceCaps)) : false;
        bool cfIat = false;
        if (g_cfg.boostPlayerUnits) {
            cfIat |= PatchModuleIAT(hExe, "KERNEL32.dll", "CreateFileA",
                                    reinterpret_cast<void*>(&Hook_CreateFileA),
                                    reinterpret_cast<void**>(&g_origCreateFileA));
            cfIat |= PatchModuleIAT(GetModuleHandleA("GAMEF.DLL"), "KERNEL32.dll", "CreateFileA",
                                    reinterpret_cast<void*>(&Hook_CreateFileA),
                                    reinterpret_cast<void**>(&g_origCreateFileA));
            cfIat |= PatchModuleIAT(GetModuleHandleA("MINDM.DLL"), "KERNEL32.dll", "CreateFileA",
                                    reinterpret_cast<void*>(&Hook_CreateFileA),
                                    reinterpret_cast<void**>(&g_origCreateFileA));
        }

        // Skip only the 3-second MindscapeLogo/disclaimer wait (0x442c89: push 0x0b9a -> push 1 ms).
        // Do NOT touch 0x42e141 (that controls the intro video's own narrative text).
        int skipSplash = 0;
        auto* exeBase = reinterpret_cast<uint8_t*>(hExe);
        if (g_cfg.skipDisclaimer && exeBase) {
            uint8_t* pPush = exeBase + 0x42c89;
            if (pPush[0] == 0x68 && pPush[1] == 0x9A && pPush[2] == 0x0B && pPush[3] == 0x00 && pPush[4] == 0x00 &&
                pPush[5] == 0xA1 && pPush[6] == 0x60 && pPush[7] == 0x49 && pPush[8] == 0x55 && pPush[9] == 0x00) {
                DWORD oldProt = 0;
                if (VirtualProtect(pPush + 1, 4, PAGE_EXECUTE_READWRITE, &oldProt)) {
                    uint32_t oneMs = 1;
                    memcpy(pPush + 1, &oneMs, 4);
                    VirtualProtect(pPush + 1, 4, oldProt, &oldProt);
                    FlushInstructionCache(GetCurrentProcess(), pPush, 5);
                    skipSplash = 1;
                }
            }
        }

        LogMsg("WHSHR Win11 Fix v1.0.2 loaded: mon=%dx%d vp=(%d,%d,%d,%d) portable=%d skipSplash=%d boostUnits=%d hooks[cds=%d/%d cw=%d swl=%d swp=%d mw=%d sw=%d gsm=%d gcp=%d scp=%d gmp=%d wfp=%d gdc=%d cf=%d]",
               g_monW, g_monH, g_vpX, g_vpY, g_vpW, g_vpH, g_cfg.portableMode ? 1 : 0, skipSplash, g_cfg.boostPlayerUnits ? 1 : 0,
               cdsInline ? 1 : 0, cdsIat ? 1 : 0, cwIat ? 1 : 0, swlIat ? 1 : 0, swpIat ? 1 : 0,
               mwIat ? 1 : 0, swIat ? 1 : 0, gsmIat ? 1 : 0, gcpIat ? 1 : 0, scpIat ? 1 : 0,
               gmpIat ? 1 : 0, wfpIat ? 1 : 0, gdcIat ? 1 : 0, cfIat ? 1 : 0);
    } else if (reason == DLL_PROCESS_DETACH) {
        // Do NOT call DestroyWindow / FreeLibrary inside DLL_PROCESS_DETACH (loader lock crash).
    }
    return TRUE;
}
