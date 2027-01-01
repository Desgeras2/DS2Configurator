// THE GAME'S WINDOW AND MOUSE
//
// Read from the executable (offsets from its base):
//
//   0xAE9560  once a frame, on the window's own thread: compares the display
//             settings that are asked for with those in use and switches the window,
//             the swap chain and everything drawn over when they differ
//     display + 0xC58  in use:    windowed size, fullscreen size, fullscreen flag
//     display + 0xCA4  asked for: the same three
//     display + 0x20   its window
//   So borderless is asking that function for a window of the monitor's size, and
//   taking the frame off afterwards. What was asked for is put back right after the
//   call, so the game's own options never see it, and turning borderless off is
//   simply not asking: the game goes back to its own mode by itself.
//
//   0xB09BF3, 0xB09D84  in the mouse's update, left and right button: a press that
//             comes soon after the last one is taken for a double click and does not
//             count as a press. The branch around that is made to be always taken.
#include "window.h"
#include "hook.h"
#include "settings.h"
#include <dinput.h>

namespace Window {
namespace {
typedef unsigned long long U64;
U64 g_exe = 0;
void (*g_log)(const char*, ...) = nullptr;

// ---- borderless ----------------------------------------------------------------
const U64 FRAME = 0xAE9560;
const BYTE FRAME_IS[16] = { 0x40,0x55, 0x41,0x56, 0x48,0x8D,0x6C,0x24,0xB1, 0x48,0x81,0xEC,0xB8,0x00,0x00,0x00 };
const int IN_USE = 0xC58, ASKED = 0xCA4, WINDOW = 0x20;
struct Mode { int w, h, fullW, fullH; BYTE full; };
typedef void (*FrameFn)(BYTE*);
FrameFn g_frame = nullptr;
Hooks::Patch g_patch = {};
volatile LONG g_hold = 0; void PointerOf(HWND w);
volatile LONG g_frames = 0, g_fitted = 0, g_faults = 0, g_isW = 0, g_isH = 0;
bool g_on = false;                      // the frame was taken off

bool MonitorOf(HWND w, RECT& r) {
    MONITORINFO m = { sizeof m }; if (!GetMonitorInfoA(MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST), &m)) return false;
    r = m.rcMonitor; return true;
}
const LONG_PTR FRAMED = WS_CAPTION | WS_THICKFRAME | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX;
void Fit(HWND w, const RECT& m) {
    RECT is; if (IsIconic(w) || !GetWindowRect(w, &is)) return;
    const LONG_PTR style = GetWindowLongPtrA(w, GWL_STYLE), ex = GetWindowLongPtrA(w, GWL_EXSTYLE);
    const LONG_PTR style2 = (style & ~FRAMED) | WS_POPUP, ex2 = ex & ~(WS_EX_DLGMODALFRAME | WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE | WS_EX_STATICEDGE);
    if (style == style2 && ex == ex2 && EqualRect(&is, &m)) return;
    static DWORD at = 0; static int tries = 0;      // never a tug of war with something else that moves it
    if (GetTickCount() - at > 10000) tries = 0;
    if (tries > 40) return;
    at = GetTickCount(); ++tries;
    if (style != style2) SetWindowLongPtrA(w, GWL_STYLE, style2);
    if (ex != ex2) SetWindowLongPtrA(w, GWL_EXSTYLE, ex2);
    SetWindowPos(w, nullptr, m.left, m.top, m.right - m.left, m.bottom - m.top, SWP_NOACTIVATE | SWP_NOZORDER | SWP_FRAMECHANGED);
    InterlockedIncrement(&g_fitted);
}
// The frame back on, in the middle of the screen, for the mode the game goes back to.
void Unfit(HWND w, const Mode& asked) {
    if (asked.full) return;                                 // the game gives its fullscreen window its own style
    SetWindowLongPtrA(w, GWL_STYLE, GetWindowLongPtrA(w, GWL_STYLE) | 0x82CB0000);
    SetWindowLongPtrA(w, GWL_EXSTYLE, GetWindowLongPtrA(w, GWL_EXSTYLE) | 0x300);
    RECT m, r = { 0, 0, asked.w, asked.h }; if (!MonitorOf(w, m)) return;
    AdjustWindowRectEx(&r, (DWORD)GetWindowLongPtrA(w, GWL_STYLE), FALSE, (DWORD)GetWindowLongPtrA(w, GWL_EXSTYLE));
    const int cw = r.right - r.left, ch = r.bottom - r.top;
    SetWindowPos(w, nullptr, max(m.left, (m.left + m.right - cw) / 2), max(m.top, (m.top + m.bottom - ch) / 2), cw, ch, SWP_NOACTIVATE | SWP_NOZORDER | SWP_FRAMECHANGED);
}

void OnFrame(BYTE* display) {
    Mode kept = {}; bool ask = false; HWND w = nullptr; RECT m = {};
    __try {
        w = *(HWND*)(display + WINDOW);
        if (w && IsWindow(w) && MonitorOf(w, m)) {
            Mode* const asked = (Mode*)(display + ASKED);
            if (borderlessWindow) {
                kept = *asked; ask = true;
                asked->w = m.right - m.left; asked->h = m.bottom - m.top; asked->full = 0;
            } else if (g_on) { g_on = false; Unfit(w, *asked); }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { ask = false; InterlockedIncrement(&g_faults); }
    g_frame(display);
    PointerOf(w);
    if (!ask) return;
    __try {
        memcpy(display + ASKED, &kept, 17);                  // not its padding
        const Mode* const now = (const Mode*)(display + IN_USE);
        g_isW = now->w; g_isH = now->h;
        if (!now->full) { g_on = true; Fit(w, m); }
        InterlockedIncrement(&g_frames);
    } __except (EXCEPTION_EXECUTE_HANDLER) { InterlockedIncrement(&g_faults); }
}

// ---- the pointer in play ---------------------------------------------------------
//
// Read from 0xAF4473 on: the game keeps a mask of who wants its pointer (input +
// 0x66C: bit 0 the window's title bar, from the last message about it until the next
// one about the inside; bit 1 its menus) and what ShowCursor answered last (+ 0x668).
// Every frame, while it is wanted and that answer is not 0, it asks for the pointer
// once more; while it is not wanted and the answer is 0, it puts it away once more.
// So 0 is there and -1 is away, and it knows of nothing else. But the count is not its
// alone: the loader adds to it while a menu or the level editor has the mouse. If the
// game wants its pointer then, the answer is 1, then 2, and it goes on asking every
// frame for good; and when it wants it no longer, the answer is not 0, so it never puts
// it away. The same if anything else leaves the count one too high while the answer
// says away. Its own wish is what is kept to here, and its answer is put right with it.
const U64 GAME = 0x16751F8; const int INPUT_AT = 0x60, WANTED = 0x66C, ANSWER = 0x668, FREE = 0x684, TITLE_BAR = 0x13B;
int (WINAPI* g_count)(BOOL) = &ShowCursor;
ULONGLONG g_seenAt = 0; volatile LONG g_putAway = 0, g_ranOn = 0, g_stuck = 0; DWORD g_stuckIs[4] = {};      // g_stuck: it was on screen in the middle for a while although the player plays; what the game said then
bool OnScreen() { CURSORINFO c = { sizeof c }; return GetCursorInfo(&c) && (c.flags & CURSOR_SHOWING) && c.hCursor; }
// "ours": the game's window is in front and nothing drawn over the game has the mouse.
void Pointer(BYTE* game, bool ours, bool inside, bool shown, ULONGLONG now) {
    BYTE* const in = game ? *(BYTE**)(game + INPUT_AT) : nullptr; if (!in) return;
    DWORD& wanted = *(DWORD*)(in + WANTED); int& answer = *(int*)(in + ANSWER);
    if (wanted && answer > 0) {                                      // it has it, and would go on asking
        if (ours) for (int i = 0; i < 1 << 20 && g_count(FALSE) > 0; ++i) {}
        answer = 0; InterlockedIncrement(&g_ranOn);
    }
    if (!ours) { g_seenAt = 0; return; }
    if (wanted == 1 && inside && !*(DWORD*)(in + FREE)) { wanted = 0; game[TITLE_BAR] = 0; }       // it has left the title bar without a word
    const bool wrong = wanted ? !shown && !answer : shown && answer; if (!wrong) { g_seenAt = 0; return; }      // the game is at it itself, or all is well
    if (!g_seenAt) g_seenAt = now;
    if (now - g_seenAt < (answer > 0 ? 0u : 100u)) return;
    int is = 0;
    if (wanted) { for (int i = 0; i < 1 << 20 && (is = g_count(TRUE)) < 0; ++i) {} if (is > 0) g_count(FALSE); answer = 0; }
    else { for (int i = 0; i < 1 << 20 && (is = g_count(FALSE)) >= 0; ++i) {} if (is < -1) g_count(TRUE); answer = -1; InterlockedIncrement(&g_putAway); }
    g_seenAt = 0;
}
// The game holds it in the middle only in play: there for three seconds, it is stuck, whoever wants it. That is only written down, once each time: with what the game wants, answered and has free, and who has the mouse.
void Watch(BYTE* game, bool front, bool shown, const POINT& p, const RECT& r, ULONGLONG now) {
    static ULONGLONG since = 0; static bool told = false; BYTE* const in = game ? *(BYTE**)(game + INPUT_AT) : nullptr; const LONG x = p.x - r.right / 2, y = p.y - r.bottom / 2;
    if (!in || !front || !shown || x > 2 || x < -2 || y > 2 || y < -2) { since = 0; told = false; return; } if (!since) since = now; if (told || now - since < 3000) return;
    told = true; g_stuckIs[0] = *(DWORD*)(in + WANTED); g_stuckIs[1] = *(DWORD*)(in + ANSWER); g_stuckIs[2] = *(DWORD*)(in + FREE); g_stuckIs[3] = (MenuTakesKeys() ? 1 : 0) | (g_hold ? 2 : 0); InterlockedIncrement(&g_stuck);
}
void PointerOf(HWND w) {
    __try {
        if (!w || GetWindowThreadProcessId(w, nullptr) != GetCurrentThreadId()) return;      // the count is this thread's own
        RECT r = {}; POINT p = {}; const bool inside = GetCursorPos(&p) && ScreenToClient(w, &p) && GetClientRect(w, &r) && PtInRect(&r, p);
        Pointer(*(BYTE**)(g_exe + GAME), GetForegroundWindow() == w && !MenuTakesKeys() && !g_hold, inside, OnScreen(), GetTickCount64());
        Watch(*(BYTE**)(g_exe + GAME), GetForegroundWindow() == w, OnScreen(), p, r, GetTickCount64());
    } __except (EXCEPTION_EXECUTE_HANDLER) { InterlockedIncrement(&g_faults); }
}

// ---- the double click ------------------------------------------------------------
const U64 CLICKS[2] = { 0xB09BF3, 0xB09D84 };
const BYTE CLICK_WAS[6] = { 0x0F, 0x85, 0x7F, 0x00, 0x00, 0x00 }, CLICK_NOW[6] = { 0x90, 0xE9, 0x7F, 0x00, 0x00, 0x00 };
bool g_clickFixed = false, g_clickKnown = false;
bool AreBytes(const void* at, const void* is, size_t n) { __try { return !memcmp(at, is, n); } __except (EXCEPTION_EXECUTE_HANDLER) { return false; } }
void FixClicks(bool on) {
    if (!g_clickKnown || on == g_clickFixed) return;
    bool ok = true; for (U64 at : CLICKS) ok = Hooks::Write((void*)(g_exe + at), on ? CLICK_NOW : CLICK_WAS, 6) && ok;
    g_clickFixed = on; if (g_log) g_log("mouse: double click fix %s%s", on ? "on" : "off", ok ? "" : " - FAILED");
}

// ---- the menu's input stays the menu's -------------------------------------------
//
// The loader keeps the mouse and keyboard from the game while the menu holds them,
// but lets a button through that is still down when it lets go. These sit in front
// of the game's own DirectInput devices: every device of one kind shares one table.
//
// The wheel is read by the game from the state of the mouse (0xF074E2: 20 bytes, the
// wheel's turn since the last time at +8), and is taken out of there while it is ours.
// And it comes a second time, as a message to its window: 0xB08EF0 (pad, message) adds
// that up at pad + 0x224, and 0xB09F21 makes the next item or weapon out of it. One call
// leads there, 0xB084C9. So while it is ours, what is added up there stays as it was.
volatile LONG g_held = 0, g_wheel = 0; volatile LONGLONG g_wheelTill = 0;
typedef HRESULT(STDMETHODCALLTYPE* StateFn)(void*, DWORD, void*);
typedef HRESULT(STDMETHODCALLTYPE* DataFn)(void*, DWORD, DIDEVICEOBJECTDATA*, DWORD*, DWORD);
struct Table { void** at; StateFn state; DataFn data; } g_tables[6] = {}; int g_tableN = 0;
const Table* Of(void* dev) { void** const t = *(void***)dev; for (int i = 0; i < g_tableN; i++) if (g_tables[i].at == t) return &g_tables[i]; return nullptr; }

HRESULT STDMETHODCALLTYPE OnState(void* dev, DWORD size, void* out) {
    const Table* const t = Of(dev); if (!t) return E_FAIL;
    const HRESULT hr = t->state(dev, size, out);
    if ((size == sizeof(DIMOUSESTATE) || size == sizeof(DIMOUSESTATE2)) && SUCCEEDED(hr) && out) {
        static void* mouse = nullptr; static ULONGLONG at = 0; const ULONGLONG now = GetTickCount64();      // one mouse only: each device tells of the same turn
        if (mouse != dev && now - at > 1000) mouse = dev;
        if (mouse == dev) at = now;
        LONG& turned = ((DIMOUSESTATE*)out)->lZ;
        if (turned && (LONGLONG)now < g_wheelTill) { if (mouse == dev && !g_hold) InterlockedExchangeAdd(&g_wheel, turned); turned = 0; }
    }
    if (g_hold && SUCCEEDED(hr) && out && (size == sizeof(DIMOUSESTATE) || size == sizeof(DIMOUSESTATE2) || size == 256)) { memset(out, 0, size); InterlockedIncrement(&g_held); }
    return hr;
}
HRESULT STDMETHODCALLTYPE OnData(void* dev, DWORD each, DIDEVICEOBJECTDATA* out, DWORD* count, DWORD flags) {
    const Table* const t = Of(dev); if (!t) return E_FAIL;
    const HRESULT hr = t->data(dev, each, out, count, flags);
    if (FAILED(hr) || !out || !count || each < sizeof(DIDEVICEOBJECTDATA) || !g_hold) return hr;
    DWORD n = 0;                        // only what is let go (a zero) is still told, so nothing stays down
    for (DWORD i = 0; i < *count; i++) {
        const DIDEVICEOBJECTDATA* const d = (const DIDEVICEOBJECTDATA*)((BYTE*)out + (size_t)i * each);
        if (d->dwData) { InterlockedIncrement(&g_held); continue; }
        if (n != i) memmove((BYTE*)out + (size_t)n * each, d, each);
        n++;
    }
    *count = n; return hr;
}
const U64 TOLD = 0xB084C9, TELLS = 0xB08EF0; const int TURNED = 0x224; Hooks::Patch g_told = {}; volatile LONG g_kept = 0;
void OnMessage(BYTE* pad, const int* what) {
    const LONG was = *(LONG*)(pad + TURNED); ((void (*)(BYTE*, const int*))(g_exe + TELLS))(pad, what);
    if (*(LONG*)(pad + TURNED) != was && (g_hold || (LONGLONG)GetTickCount64() < g_wheelTill)) { *(LONG*)(pad + TURNED) = was; InterlockedIncrement(&g_kept); }
}
const GUID kMouse = { 0x6F1D2B60, 0xD5A0, 0x11CF, { 0xBF,0xC7,0x44,0x45,0x53,0x54,0x00,0x00 } }, kKeys = { 0x6F1D2B61, 0xD5A0, 0x11CF, { 0xBF,0xC7,0x44,0x45,0x53,0x54,0x00,0x00 } };
const GUID kWide = { 0xBF798031, 0x483A, 0x4DA2, { 0xAA,0x99,0x5D,0x64,0xED,0x36,0x97,0x00 } }, kAnsi = { 0xBF798030, 0x483A, 0x4DA2, { 0xAA,0x99,0x5D,0x64,0xED,0x36,0x97,0x00 } };
void HookDevices() {
    typedef HRESULT(WINAPI* Create)(HINSTANCE, DWORD, REFIID, void**, IUnknown*);
    char path[MAX_PATH]; const UINT n = GetSystemDirectoryA(path, MAX_PATH - 16); if (!n) return; strcpy(path + n, "\\dinput8.dll");
    const HMODULE lib = LoadLibraryA(path); const Create make = lib ? (Create)GetProcAddress(lib, "DirectInput8Create") : nullptr;
    if (make) for (const GUID* face : { &kWide, &kAnsi }) {
        void* di = nullptr; if (FAILED(make(GetModuleHandleA(nullptr), 0x800, *face, &di, nullptr)) || !di) continue;
        for (const GUID* what : { &kMouse, &kKeys }) {
            void* dev = nullptr; if (FAILED(((HRESULT(STDMETHODCALLTYPE*)(void*, REFGUID, void**, IUnknown*))(*(void***)di)[3])(di, *what, &dev, nullptr)) || !dev) continue;
            void** const t = *(void***)dev;
            if (!Of(dev) && g_tableN < 6) {
                Table& e = g_tables[g_tableN]; e = { t, (StateFn)t[9], (DataFn)t[10] }; MemoryBarrier(); g_tableN++;
                void* const ours[2] = { (void*)&OnState, (void*)&OnData }; Hooks::Write(&t[9], ours, sizeof ours);
            }
            ((ULONG(STDMETHODCALLTYPE*)(void*))t[2])(dev);
        }
        ((ULONG(STDMETHODCALLTYPE*)(void*))(*(void***)di)[2])(di);
    }
    if (g_log) g_log("mouse: %d kinds of device kept from the game while the menu is open", g_tableN);
}
} // namespace

void TakeWheel() { InterlockedExchange64(&g_wheelTill, (LONGLONG)GetTickCount64() + 250); }
long Wheel() { return g_wheel; }
void HoldInput(bool hold) { InterlockedExchange(&g_hold, hold); }

void Install(U64 exeBase, void (*log)(const char*, ...)) {
    g_exe = exeBase; g_log = log;
    BYTE* const room = Hooks::Room();
    const bool ok = room && Hooks::Put(g_patch, g_exe + FRAME, FRAME_IS, sizeof FRAME_IS, (void*)&OnFrame, room, (void**)&g_frame);
    g_clickKnown = AreBytes((void*)(g_exe + CLICKS[0]), CLICK_WAS, 6) && AreBytes((void*)(g_exe + CLICKS[1]), CLICK_WAS, 6);
    if (g_log) g_log("window: borderless %s, double click fix %s, screen %d x %d%s", ok ? "ready" : "NOT ready", g_clickKnown ? "ready" : "NOT ready",
                     GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN), IsProcessDPIAware() ? "" : " (scaled)");
    HookDevices();
    const bool told = Hooks::PutCall(g_told, g_exe + TOLD, g_exe + TELLS, (void*)&OnMessage, Hooks::RoomNear(g_exe + TOLD)); if (g_log) g_log("mouse: the wheel's messages %s", told ? "are minded" : "are NOT minded, and it goes on changing items");
    FixClicks(doubleClickFix);
}
void Remove() {
    Hooks::Take(g_patch); Hooks::Take(g_told); FixClicks(false);
    for (int i = 0; i < g_tableN; i++) { void** const t = g_tables[i].at; if (t[9] == (void*)&OnState && t[10] == (void*)&OnData) { void* const was[2] = { (void*)g_tables[i].state, (void*)g_tables[i].data }; Hooks::Write(&t[9], was, sizeof was); } }
}
void Poll() {
    FixClicks(doubleClickFix);
    static LONG fitted = 0, w = 0, h = 0, held = 0, faults = 0; if (!g_log) return;
    if (fitted != g_fitted || w != g_isW || h != g_isH || faults != g_faults) { fitted = g_fitted; w = g_isW; h = g_isH; faults = g_faults; g_log("window: borderless %d x %d, frame taken off %ld times, %ld frames, %ld faults", w, h, fitted, g_frames, faults); }
    static LONG kept = 0; if (!kept && g_kept) { kept = g_kept; g_log("mouse: the wheel turned something of ours, and no item"); }
    static LONG away = 0; if (away != g_putAway) { away = g_putAway; g_log("mouse: the pointer was still on screen in play and has been put away (%ld times)", away); }
    static LONG ran = 0; if (ran != g_ranOn) { ran = g_ranOn; g_log("mouse: the game was still asking for a pointer it has, and has been told (%ld times)", ran); }
    static LONG stuck = 0; if (stuck != g_stuck) { stuck = g_stuck; g_log("mouse: the pointer has been in the middle of the screen for 3 s (wanted %lX, answer %ld, free %lX, menu %lu)", g_stuckIs[0], (long)g_stuckIs[1], g_stuckIs[2], g_stuckIs[3]); }
    static ULONGLONG at = 0; if (held != g_held && GetTickCount64() - at > 5000) { at = GetTickCount64(); held = g_held; g_log("mouse: %ld presses and moves kept from the game", held); }
}
} // namespace Window
