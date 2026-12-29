#include "window.cpp"
#include <cstdio>
bool borderlessWindow = false, doubleClickFix = false; bool MenuTakesKeys() { return false; }
static int fails = 0; static void Check(bool ok, const char* w) { printf("  %s  %s\n", ok ? "ok  " : "FAIL", w); if (!ok) fails++; }
static void Say(const char* f, ...) { va_list a; va_start(a, f); printf("  log: "); vprintf(f, a); va_end(a); printf("\n"); }
using namespace Window;
static int switches = 0; static Mode askedSeen;
// what the game's own function does, in short
static void Real(BYTE* d) { Mode& a = *(Mode*)(d + ASKED), &u = *(Mode*)(d + IN_USE); askedSeen = a; if (memcmp(&a, &u, 17)) { memcpy(&u, &a, 17); switches++; HWND w = *(HWND*)(d + WINDOW); if (!a.full) { SetWindowLongPtrA(w, GWL_STYLE, 0x82CB0000); SetWindowLongPtrA(w, GWL_EXSTYLE, 0x300); RECT r = { 0, 0, a.w, a.h }; AdjustWindowRectEx(&r, 0x82CB0000, 0, 0x300); SetWindowPos(w, 0, 10, 10, r.right - r.left, r.bottom - r.top, SWP_NOACTIVATE | SWP_NOZORDER); } else SetWindowLongPtrA(w, GWL_STYLE, 0x82000000); } }
static int count; static int WINAPI Count(BOOL on) { return count += on ? 1 : -1; }
static int gN; static DIDEVICEOBJECTDATA gD[8];
static HRESULT STDMETHODCALLTYPE FState(void*, DWORD n, void* o) { memset(o, 0x81, n); return 0; }
static HRESULT STDMETHODCALLTYPE FData(void*, DWORD, DIDEVICEOBJECTDATA* o, DWORD* n, DWORD) { if (o) memcpy(o, gD, gN * sizeof *o); *n = gN; return 0; }
int main(int n_, char** a) { setvbuf(stdout, 0, _IONBF, 0);
    const BOOL before = IsProcessDPIAware(); if (n_ > 2) { HMODULE e = LoadLibraryA(a[2]); printf("  early: %s, aware %d -> %d, screen %d x %d\n", e ? "loaded" : "NOT LOADED", before, IsProcessDPIAware(), GetSystemMetrics(0), GetSystemMetrics(1)); if (n_ > 3) return 0; } HMODULE x = LoadLibraryExA(a[1], nullptr, DONT_RESOLVE_DLL_REFERENCES); if (!x) return 1; const U64 b = (U64)x;
    // the real function's body goes to the stand-in once its first 16 bytes have run
    BYTE j[] = { 0x48,0x81,0xC4,0xB8,0,0,0, 0x41,0x5E, 0x5D, 0x48,0xB8, 0,0,0,0,0,0,0,0, 0xFF,0xE0 }; void* t = (void*)&Real; memcpy(j + 12, &t, 8); Hooks::Write((void*)(b + FRAME + 16), j, sizeof j);
    Install(b, &Say); typedef void (*F)(BYTE*); F frame = (F)(b + FRAME);
    WNDCLASSA c = {}; c.lpfnWndProc = DefWindowProcA; c.lpszClassName = "t"; c.hInstance = GetModuleHandleA(0); RegisterClassA(&c); HWND w = CreateWindowExA(0x300 | WS_EX_NOACTIVATE, "t", "t", 0x82CB0000, 10, 10, 800, 600, 0, 0, c.hInstance, 0);      // never shown
    static BYTE d[0xE00]; *(HWND*)(d + WINDOW) = w; Mode m = { 1280, 720, 1920, 1080, 1 }; memcpy(d + ASKED, &m, 17); RECT mon; MonitorOf(w, mon); const int W = mon.right, H = mon.bottom; RECT r;
    for (int i = 0; i < 5; i++) frame(d); Check(switches == 1 && ((Mode*)(d + IN_USE))->full == 1, "off: the game's own fullscreen");
    borderlessWindow = true; for (int i = 0; i < 5; i++) frame(d); GetWindowRect(w, &r); const LONG_PTR s = GetWindowLongPtrA(w, GWL_STYLE); printf("  window %ld %ld - %ld %ld on a %d x %d screen\n", r.left, r.top, r.right, r.bottom, W, H);
    Check(switches == 2 && EqualRect(&r, &mon) && !(s & (WS_CAPTION | WS_THICKFRAME) & ~0) , "on: the whole screen, no frame, one switch"); Check(((Mode*)(d + IN_USE))->w == W && ((Mode*)(d + IN_USE))->h == H, "drawn at the screen's own size"); Check(!memcmp(d + ASKED, &m, 17), "the game's own options are untouched");
    const LONG f0 = g_fitted; for (int i = 0; i < 300; i++) frame(d); Check(switches == 2 && g_fitted == f0, "300 frames: nothing is done over");
    SetWindowPos(w, 0, 50, 50, 700, 500, SWP_NOACTIVATE | SWP_NOZORDER); frame(d); GetWindowRect(w, &r); Check(EqualRect(&r, &mon), "moved by something else: put back");
    borderlessWindow = false; for (int i = 0; i < 5; i++) frame(d); Check(switches == 3 && ((Mode*)(d + IN_USE))->full == 1, "off again: back to fullscreen");
    m.full = 0; memcpy(d + ASKED, &m, 17); frame(d); borderlessWindow = true; frame(d); borderlessWindow = false; frame(d); frame(d); GetClientRect(w, &r); Check(r.right == 1280 && r.bottom == 720 && (GetWindowLongPtrA(w, GWL_STYLE) & WS_CAPTION) == WS_CAPTION, "from a window: back to that window");
    doubleClickFix = true; Poll(); Check(*(BYTE*)(b + 0xB09BF3) == 0x90 && *(BYTE*)(b + 0xB09D85) == 0xE9, "double click fix goes in"); doubleClickFix = false; Poll(); Check(*(BYTE*)(b + 0xB09BF3) == 0x0F && *(BYTE*)(b + 0xB09D84) == 0x0F, "and out");
    { static BYTE game[0x200], in[0x700]; *(BYTE**)(game + INPUT_AT) = in; DWORD &want = *(DWORD*)(in + WANTED), &answer = *(DWORD*)(in + ANSWER), &freed = *(DWORD*)(in + FREE); g_count = &Count; ULONGLONG at = 1000;
      const auto step = [&](bool ours, bool inside, int n) { for (int i = 0; i < n; ++i) { if (want && !answer) answer = Count(TRUE); if (!want && answer) answer = Count(FALSE); Pointer(game, ours, inside, count >= 0, at += 16); } };      // the game's own lines, then ours
      count = -1; step(true, true, 60); Check(count == -1 && !g_took, "pointer: hidden in play, nothing is done"); count = 0; step(true, true, 60); Check(count == -1 && g_took == 1, "left on by Alt+Tab: put away"); step(true, true, 600); Check(count == -1, "and it stays away");
      want = 2; step(true, true, 60); Check(count >= 0 && !g_took, "a menu wants it: it is there"); want = 0; step(true, true, 60); Check(count == -1, "the menu closes: away again"); step(false, true, 60); Check(count == 0 && !g_took, "another program in front: the count is the game's again"); step(true, true, 60); Check(count == -1, "back in the game: away");
      want = 1; game[TITLE_BAR] = 1; step(true, false, 60); Check(want == 1 && count >= 0, "on the title bar: the game's own way"); step(true, true, 60); Check(!want && !game[TITLE_BAR] && count == -1, "inside again without a message: away"); freed = 1; step(true, true, 60); Check(count == 0 && !g_took, "the game lets go of the mouse: given back"); }
    // the devices
    Check(g_tableN > 0, "the mouse and keyboard are found"); void* tab[32] = {}; void* dev = tab; g_tables[g_tableN] = { tab, &FState, &FData }; g_tableN++; BYTE st[256];
    OnState(&dev, 16, st); Check(st[0] == 0x81, "menu closed: the game sees the mouse"); HoldInput(true); OnState(&dev, 16, st); bool z = !st[0] && !st[12]; OnState(&dev, 20, st); z &= !st[19]; OnState(&dev, 256, st); z &= !st[255]; Check(z, "open: mouse and keyboard at rest");
    gN = 6; const DWORD in[6][2] = { { 0, 5 }, { 12, 0x80 }, { 4, 0xFFFFFFF0 }, { 12, 0 }, { 30, 0x80 }, { 30, 0 } }; for (int i = 0; i < 6; i++) { gD[i] = {}; gD[i].dwOfs = in[i][0]; gD[i].dwData = in[i][1]; }
    DIDEVICEOBJECTDATA o[8]; DWORD n = 8; OnData(&dev, sizeof *o, o, &n, 0); Check(n == 2 && o[0].dwOfs == 12 && !o[0].dwData && o[1].dwOfs == 30 && !o[1].dwData, "open: clicks and moves are dropped, releases are told"); HoldInput(false); n = 8; OnData(&dev, sizeof *o, o, &n, 0); Check(n == 6, "closed: everything arrives");
    Poll(); Remove(); Check(!memcmp((void*)(b + FRAME), FRAME_IS, 16), "taken out, the game's code is as it was"); printf(fails ? "%d FAILED\n" : "all passed\n", fails); fflush(stdout); TerminateProcess(GetCurrentProcess(), fails); }

