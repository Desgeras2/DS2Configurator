// THE CONFIGURATOR'S MENU: opens with ` (or both sticks pressed in), drawn in
// the game's own window, letters, icons and buttons (gameart.h).
//
// One row has the focus. Up / Down choose, Left / Right change, Enter or Space
// act, Tab or Page Up / Down change the page, Esc or the key closes. D-pad or
// left stick, A, B, LB / RB do the same. The mouse points, clicks and drags; a
// number can be typed on a slider. The title bar drags the window.
//
// It is drawn by D3-Loader v2 (Game\d3d11.dll): the loader calls the two
// LoaderMod_ functions at the end of this file every frame. While the menu is
// open the loader keeps the keyboard and mouse from the game, and the game's
// own controller reads are answered as a controller at rest. Without the loader
// the rest of the mod works as before, from the text file.
#include <windows.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include "controls.h"
#include "firstperson.h"
#include "gameart.h"
#include "hud.h"
#include "mana.h"
#include "settings.h"
#include "window.h"

namespace {
#define CALLS(X) X(DrawRect) X(DrawRectRounded) X(DrawRectRoundedOutline) X(DrawTextFont) X(TextWidthFont) X(TextHeightFont) X(GetMouse) X(MouseDown) \
    X(MousePressed) X(GetMouseWheel) X(KeyPressed) X(KeyDown) X(SetModHotkeys) X(PushInputBlock) X(PopInputBlock) X(RegisterSprite) X(RegisterFontAtlas) \
    X(DrawSpriteUV) X(SetOwnCursor) X(IsLoaderUIOpen) X(IsInputBlocked)
#define X(n) decltype(&Loader_##n) p##n = nullptr;
CALLS(X)
#undef X
bool g_ok = false;

// ---- the controller ------------------------------------------------------------
struct Pad { WORD buttons; BYTE lt, rt; SHORT lx, ly, rx, ry; };
struct PadState { DWORD packet; Pad pad; };
typedef DWORD(WINAPI* XGetFn)(DWORD, PadState*);
XGetFn g_xReal = nullptr, g_xNext[2] = {};
volatile bool g_padBlocked = false;
DWORD Rest(DWORD r, PadState* st) {
    if (r == 0 && st && g_padBlocked) { memset(&st->pad, 0, sizeof st->pad); st->packet ^= 0x80000000u; }
    return r;
}
DWORD WINAPI XGet0(DWORD user, PadState* st) { return Rest(g_xNext[0](user, st), st); }
DWORD WINAPI XGet1(DWORD user, PadState* st) { return Rest(g_xNext[1](user, st), st); }

// The game's import slots for XInputGetState (by name, or ordinal 100, the one
// with the Guide button), found by the address they hold.
void InstallPad() {
    HMODULE x = GetModuleHandleA("XINPUT1_3.dll");
    if (!x) { Log("menu: no XINPUT1_3.dll - the menu has no controller"); return; }
    const FARPROC want[2] = { GetProcAddress(x, "XInputGetState"), GetProcAddress(x, (LPCSTR)100) };
    g_xReal = (XGetFn)want[0]; if (!g_xReal) return;
    int hooked = 0;
    __try {
        BYTE* base = (BYTE*)GetModuleHandleA(nullptr);
        const IMAGE_NT_HEADERS* nt = (const IMAGE_NT_HEADERS*)(base + ((const IMAGE_DOS_HEADER*)base)->e_lfanew);
        const DWORD at = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
        for (const IMAGE_IMPORT_DESCRIPTOR* d = (const IMAGE_IMPORT_DESCRIPTOR*)(base + at); at && d->Name; ++d) {
            if (_strnicmp((const char*)(base + d->Name), "XINPUT", 6)) continue;
            for (void** slot = (void**)(base + d->FirstThunk); *slot; ++slot) for (int i = 0; i < 2; ++i) {
                if (!want[i] || *slot != (void*)want[i]) continue;
                DWORD old; if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old)) continue;
                g_xNext[i] = (XGetFn)*slot; *slot = i ? (void*)&XGet1 : (void*)&XGet0;
                VirtualProtect(slot, sizeof(void*), old, &old); ++hooked; break;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    Log("menu: controller %s", hooked ? "ready (the game ignores it while the menu is open)" : "read, but the game sees it too while the menu is open");
}
// The controller in use. An empty slot is slow to ask, so one is tried every half second.
bool PadNow(Pad& p) {
    static int slot = -1, next = 0; static DWORD at = 0;
    if (!g_xReal) return false;
    PadState s = {};
    if (slot < 0) {
        if (GetTickCount() - at < 500) return false;
        at = GetTickCount(); const int t = next; next = (next + 1) % 4;
        if (g_xReal(t, &s) != 0) return false;
        slot = t;
    } else if (g_xReal(slot, &s) != 0) { slot = -1; return false; }
    p = s.pad; return true;
}

// ---- state -----------------------------------------------------------------------
struct Repeat { DWORD next = 0; bool was = false;
    bool Fire(bool down) {
        const DWORD now = GetTickCount();
        if (!down) { was = false; return false; }
        if (!was) { was = true; next = now + 350; return true; }
        if ((long)(now - next) >= 0) { next = now + 50; return true; }
        return false;
    }
};
struct Input { bool up, down, left, right, act, back, prev, next, moved, click, held; float mx, my; } in;
bool g_ask = false, g_askHere = false;  // the keyboard question fills the window; it was asked for on the System page
bool g_layout = false;                  // the HUD is being arranged, the window is away
bool g_open = false, g_blocked = false, g_closing = false, g_padDriven = false, g_moving = false;
int g_frames = 0, g_focus = 0, g_count = 0, g_lastCount = 0, g_tab = 0, g_drag = -1, g_px = 0;
float g_s = 1, g_x = 0, g_y = 0, g_posX = -1, g_posY = -1, g_grabX = 0, g_grabY = 0, g_cy = 0;
LoaderFont g_font = 0, g_title = 0;
const char* g_help = nullptr;
int* g_capture = nullptr; const char* g_captureKey = nullptr; bool g_captureArmed = false;
bool g_keysPage = false; int g_editorKey = 0, g_editorAt = 0;     // the page of the editor's keys; g_capture on g_editorKey waits for a key for its number g_editorAt
int g_edit = -1, g_editLen = 0; char g_editBuf[16]; char g_typed = 0; bool g_editEnter = false, g_editEsc = false;

// The settings screen's own measures: it is laid out 720 high, its first row's
// corner is 0,0, and rows are 28.9 apart.
const DWORD kText = 0xFFFFFFFF, kOff = 0xFF969696;                  // the two text colors it uses
const float WIN_X = -66.4f, WIN_Y = -66.5f, WIN_W = 908, WIN_H = 552, FULL_H = 597, ROW_X = 51.2f, ROW_H = 28.9f, ROWS_Y = 90;
const float BOX_X0 = ROW_X + 355.3f, BOX_X1 = ROW_X + 703, BAR_X0 = ROW_X + 356.5f, BAR_X1 = ROW_X + 701.5f, BOX_MID = ROW_X + 529;
const float TAB_W = 75;
DWORD PM(DWORD c) { const DWORD a = c >> 24; return a == 255 ? c : a << 24 | ((c >> 16 & 255) * a / 255) << 16 | ((c >> 8 & 255) * a / 255) << 8 | (c & 255) * a / 255; }
DWORD Tint(float a, float light = 1) { const DWORD A = (DWORD)(a * 255 + 0.5f), c = (DWORD)(a * light * 255 + 0.5f); return A << 24 | c << 16 | c << 8 | c; }
float X(float ax) { return floorf(g_x + (ax - WIN_X) * g_s + 0.5f); }
float Y(float ay) { return floorf(g_y + (ay - WIN_Y) * g_s + 0.5f); }
void Rect(float x0, float y0, float x1, float y1, DWORD c) { pDrawRect(x0, y0, x1, y1, PM(c)); }
float Wide(LoaderFont f, const char* t) { return (float)pTextWidthFont(f, t); }
// Letters over the leather, with the thin shadow the game gives its own.
void Say(LoaderFont f, float x, float y, DWORD c, const char* t) {
    x = floorf(x); y = floorf(y); const float d = max(1.0f, floorf(1.2f * g_s));
    pDrawTextFont(f, x + d, y + d, 0xB0000000, t); pDrawTextFont(f, x, y, PM(c), t);
}
void SayMid(LoaderFont f, float x, float y, DWORD c, const char* t) { Say(f, x - Wide(f, t) * 0.5f, y - pTextHeightFont(f) * 0.5f, c, t); }
bool Art(int id, float x0, float y0, float x1, float y1, DWORD tint = 0xFFFFFFFF, bool mirror = false) {
    const LoaderSprite s = gameart::Get(id, pRegisterSprite); if (!s) return false;
    const gameart::Piece& p = gameart::Mine().p[id]; const float u = 0.5f / p.w, v = 0.5f / p.h;
    pDrawSpriteUV(x0, y0, x1, y1, mirror ? 1 - u : u, v, mirror ? u : 1 - u, 1 - v, s, tint); return true;
}
// A piece at its place on the settings screen, its own size unless told.
bool Put(int id, float ax, float ay, bool mirror = false, DWORD tint = 0xFFFFFFFF, float w = 0, float h = 0) {
    const gameart::Set& s = gameart::Mine(); if (!s.ok) return false;
    const gameart::Piece& p = s.p[id]; return Art(id, X(ax), Y(ay), X(ax + (w ? w : p.w)), Y(ay + (h ? h : p.h)), tint, mirror);
}
// The first `part` of a bar.
bool Part(int id, float x0, float y0, float x1, float y1, float part) {
    const LoaderSprite s = gameart::Get(id, pRegisterSprite); if (!s) return false;
    const gameart::Piece& p = gameart::Mine().p[id]; const float u = 0.5f / p.w, v = 0.5f / p.h, to = X(x0 + (x1 - x0) * part);
    if (to > X(x0)) pDrawSpriteUV(X(x0), Y(y0), to, Y(y1), u, v, u + (1 - 2 * u) * part, 1 - v, s, 0xFFFFFFFF);
    return true;
}
// The glow of the settings screen as its layout file animates it, 30 steps a
// second: in over 6, then down to 77 of 255 over 27 and back up over 20, for as
// long as it has the focus. Out over 4. A press sends a second one outward, 4%
// larger and gone in 6. The page that is open keeps a steady 205.
const float GLOW_OPEN = 205 / 255.0f;
float Breath(DWORD since) {
    const float t = (GetTickCount() - since) * 0.03f; if (t < 6) return t / 6;
    const float u = fmodf(t - 6, 47); return (u < 27 ? 255 - 178 * u / 27 : 77 + 178 * (u - 27) / 20) / 255;
}
struct TabGlow { bool over; DWORD at, left, pressed; float from; } g_glow[8] = {};
float GlowOf(TabGlow& g, bool over, bool open) {
    const DWORD now = GetTickCount();
    if (over && !g.over) g.at = now;
    if (!over && g.over) { g.left = now; g.from = Breath(g.at); }
    g.over = over; const float rest = open ? GLOW_OPEN : 0;
    if (over) return max(rest, Breath(g.at));
    const float out = g.left ? g.from * (1 - (now - g.left) * 0.03f / 4) : 0; return max(rest, out);
}
DWORD g_focusAt = 0;                    // when the glow last went somewhere else
DWORD Pulse() { return Tint(Breath(g_focusAt)); }
void PulseAt(int what) { static int was = -1; if (what != was) { was = what; g_focusAt = GetTickCount(); } }
// A piece grown about its middle.
void PutGrown(int id, float ax, float ay, float by, DWORD tint) { const gameart::Piece& p = gameart::Mine().p[id]; Put(id, ax - p.w * (by - 1) * 0.5f, ay - p.h * (by - 1) * 0.5f, false, tint, p.w * by, p.h * by); }

bool Screen(float& W, float& H) {
    static HWND w = nullptr; DWORD pid = 0; const HWND f = GetForegroundWindow();
    if (f && GetWindowThreadProcessId(f, &pid) && pid == GetCurrentProcessId()) w = f;
    RECT rc; if (!w || !GetClientRect(w, &rc) || rc.right < 320 || rc.bottom < 240) return false;
    W = (float)rc.right; H = (float)rc.bottom; return true;
}

void Resolve() {
    HMODULE h = GetModuleHandleA("d3d11.dll"); if (!h) return;
#define X(n) p##n = (decltype(p##n))GetProcAddress(h, "Loader_" #n); g_ok = g_ok && p##n;
    g_ok = true; CALLS(X)
#undef X
    if (!g_ok) { Log("menu: this loader has no drawing calls - no menu, the text file still works"); return; }
    unsigned char keys[] = { VK_UP, VK_DOWN, VK_LEFT, VK_RIGHT, VK_RETURN, VK_SPACE, VK_ESCAPE, VK_PRIOR, VK_NEXT, VK_TAB, VK_BACK, VK_DELETE, VK_OEM_MINUS, VK_SUBTRACT,
        '0', '1', '2', '3', '4', '5', '6', '7', '8', '9', VK_NUMPAD0, VK_NUMPAD1, VK_NUMPAD2, VK_NUMPAD3, VK_NUMPAD4, VK_NUMPAD5, VK_NUMPAD6, VK_NUMPAD7, VK_NUMPAD8, VK_NUMPAD9 };
    pSetModHotkeys(keys, (int)sizeof keys);
    InstallPad();
}
void Claim(int vk) { static int was[2] = {}; static int n = 0; if (vk == was[0] || vk == was[1] || vk < 8 || vk > 254) return; was[n++ & 1] = vk; const unsigned char k = (unsigned char)vk; pSetModHotkeys(&k, 1); }
void ClaimAll() {
    static bool done = false; if (done) return; done = true;
    unsigned char all[256]; int n = 0; for (int vk = 8; vk < 255; ++vk) if (vk != VK_F1) all[n++] = (unsigned char)vk;
    pSetModHotkeys(all, n);
}

// The pointer is the game's own picture. The loader is told so before it is asked
// for the input and until well after it is given back: in between it would put the
// Windows arrow there, and nobody would take that away again.
int g_cursorFor = 0, g_holdFor = 0;     // frames left after closing
void AfterClose() {
    if (g_open || (!g_cursorFor && !g_holdFor) || g_blocked) { if (g_blocked && !g_open && g_cursorFor) SetCursor(nullptr); return; }
    if (g_holdFor && !--g_holdFor) Window::HoldInput(false);
    if (g_cursorFor) { SetCursor(nullptr); if (!--g_cursorFor && !pIsInputBlocked()) pSetOwnCursor(0); }        // blocked: the level editor came up from here and has its own
}
// The game's input is held until the key or button that closed the menu is up
// again: let go at once, the game would read that Esc, B or click itself.
void FinishClose() {
    if (g_blocked) {
        pPopInputBlock(); g_blocked = false;
        // a modifier let go while the loader held the keyboard would stay down for the game
        const BYTE mods[] = { VK_LMENU, VK_RMENU, VK_LCONTROL, VK_RCONTROL, VK_LSHIFT, VK_RSHIFT };
        for (BYTE vk : mods) if (!pKeyDown(vk)) keybd_event(vk, (BYTE)MapVirtualKeyA(vk, MAPVK_VK_TO_VSC), KEYEVENTF_KEYUP, 0);
    }
    g_padBlocked = false; g_closing = false;
}
void SetOpen(bool open) {
    if (open == g_open) return;
    if (!open && g_ask && keyboardPreset == 0) { keyboardPreset = 2; SettingChanged("Keyboard Preset"); }      // closed is no
    g_open = open; g_layout = g_ask = g_keysPage = false; g_capture = nullptr; g_drag = g_edit = -1; g_moving = false;
    if (open) {
        g_closing = false; g_frames = 0; g_focusAt = GetTickCount(); Window::HoldInput(true); g_holdFor = 0;
        if (gameart::Ok()) { pSetOwnCursor(1); g_cursorFor = 10; }
        if (!g_blocked) { pPushInputBlock(); g_blocked = true; } g_padBlocked = true;
    } else { g_closing = true; g_holdFor = 4; }
    Log("menu: %s", open ? "opened" : "closed");
}

const struct { int* key; const char* name; } kKeys[] = { { &menuKey, "Menu Key" }, { &firstPersonToggleKey, "First Person Key" }, { &kickKey, "Kick Key" },
    { &hotkey[0], "Hotkey 1 Key" }, { &hotkey[1], "Hotkey 2 Key" }, { &hotkey[2], "Hotkey 3 Key" }, { &hotkey[3], "Hotkey 4 Key" },
    { &hotkey[4], "Hotkey 5 Key" }, { &hotkey[5], "Hotkey 6 Key" }, { &hotkey[6], "Hotkey 7 Key" }, { &hotkey[7], "Hotkey 8 Key" }, { &crouchKey, "Crouch Key" } };
volatile bool g_taken = false; volatile ULONGLONG g_takenAt = 0;

// ---- custom campaigns ----------------------------------------------------------
// DS2Campaigns.dll, from D3-Loader, plays them and has the level editor. Its page is
// here while it is loaded. A campaign goes by its number, Dark Souls II itself is -1.
#define CAMPAIGNS(X) X(int, Look, ()) X(const char*, Name, (int)) X(int, CanPlay, (int)) X(int, CanEdit, (int)) X(int, Playing, ()) X(int, Chosen, ()) \
    X(void, Play, (int)) X(int, Edit, (int)) X(int, New, ()) X(int, Editing, ()) X(const char*, Status, ())
#define EDITOR_KEYS(X) X(int, Keys, ()) X(const char*, KeyLabel, (int)) X(const char*, KeyGroup, (int)) X(const char*, KeyText, (int)) X(int, SetKey, (int, int)) X(void, FirstKeys, ()) X(float, Fov, ()) X(void, SetFov, (float, int))
#define X(r, n, a) r (*c##n) a = nullptr;
CAMPAIGNS(X) EDITOR_KEYS(X)
#undef X
bool g_haveKeys = false;             // an older DS2Campaigns.dll has campaigns, but no keys to change
bool HaveCampaigns() {
    static HMODULE had = nullptr; static bool ok = false; const HMODULE h = GetModuleHandleA("DS2Campaigns.dll"); if (h == had) return ok;
    had = h; ok = h != nullptr;
#define X(r, n, a) c##n = h ? (r (*) a)GetProcAddress(h, "CampaignsMenu_" #n) : nullptr; ok = ok && c##n;
    CAMPAIGNS(X)
#undef X
    g_haveKeys = ok;
#define X(r, n, a) c##n = h ? (r (*) a)GetProcAddress(h, "CampaignsMenu_" #n) : nullptr; g_haveKeys = g_haveKeys && c##n;
    EDITOR_KEYS(X)
#undef X
    if (h) Log("menu: campaigns %s", ok ? "ready" : "found, but not a version this menu knows"); return ok;
}

enum { CAMPAIGNS_TAB = 5, TABS = 7 };
const char* const kTabs[TABS] = { "Camera", "First Person", "Viewmodel", "HUD", "Hotkeys", "Campaigns", "System" };
bool Has(int t) { return t != CAMPAIGNS_TAB || HaveCampaigns(); }
int Beside(int t, int way) { do t = (t + TABS + way) % TABS; while (!Has(t)); return t; }
void ShowTab(int t) { g_keysPage = false; g_glow[t].pressed = GetTickCount(); if (t != g_tab) { g_tab = t; g_focus = 0; g_edit = g_drag = -1; } }

// ---- a frame -----------------------------------------------------------------------
void Arrange(float W, float H);
bool Begin() {
    Pad pad = {}; const bool hasPad = PadNow(pad);
    static WORD padWas = 0; const WORD edge = pad.buttons & ~padWas;
    const bool sticks = (pad.buttons & 0xC0) == 0xC0 && (padWas & 0xC0) != 0xC0; padWas = pad.buttons;
    Claim(menuKey); Claim(firstPersonToggleKey);
    if (g_closing && !pKeyDown(VK_ESCAPE) && !pKeyDown(menuKey) && !(pad.buttons & 0x20C0) && !pMouseDown(0) && !pMouseDown(1) && !pMouseDown(2)) FinishClose();
    AfterClose();
    const bool busy = !g_open && !g_blocked && (pIsInputBlocked() || pIsLoaderUIOpen());
    const bool over = busy && !pIsLoaderUIOpen() && HaveCampaigns() && cEditing();      // the level editor is open and lets the menu come up over it
    if ((!busy || over) && !g_capture && (pKeyPressed(menuKey) || sticks)) { SetOpen(!g_open); g_padDriven = sticks; }
    static ULONGLONG askedAt = 0;
    if (!busy && !g_open && !g_blocked && !g_closing && gameart::g_ready && gameart::Ok() && Controls::AskNow()) { SetOpen(true); g_ask = true; g_askHere = false; g_focus = 0; askedAt = GetTickCount64(); g_padDriven = hasPad && (pad.buttons || pad.lt || pad.rt); }
    MenuReadsKeys(); g_taken = busy || g_open || g_blocked; g_takenAt = GetTickCount64();
    ViewKey(pKeyDown(firstPersonToggleKey) != 0, !g_open && !busy && !g_blocked);
    if (!g_open) return false;
    float W, H; if (!Screen(W, H)) return false;
    g_s = min(H / 720.0f, min((W - 8) / WIN_W, (H - 8) / FULL_H));
    const int px = (int)(22 * g_s + 0.5f);
    if (px != g_px) { g_px = px; g_font = gameart::Font(px, pRegisterSprite, pRegisterFontAtlas); g_title = gameart::Font((int)(25 * g_s + 0.5f), pRegisterSprite, pRegisterFontAtlas); }
    // input
    static Repeat rU, rD, rL, rR; in = {};
    const int x = abs((int)pad.lx), y = abs((int)pad.ly); const bool v = y > 16000 && y >= x, h = x > 16000 && x > y;
    g_typed = 0; g_editEnter = g_editEsc = false;
    if (g_capture) {
        // the press that chose the row comes up first
        bool any = false; for (int vk = 8; vk < 255 && !any; ++vk) any = vk != VK_F1 && pKeyDown(vk);
        if (!g_captureArmed) g_captureArmed = !any;
        else if (pKeyPressed(VK_ESCAPE) || (edge & 0x2000)) g_capture = nullptr;
        else if (g_capture == &g_editorKey) { for (int vk = 8; vk < 160; ++vk) if (vk != VK_LBUTTON && pKeyPressed(vk) && cSetKey(g_editorAt, vk)) { g_capture = nullptr; break; } }     // Shift, Ctrl and Alt too: some of its keys are held
        else for (int vk = 8; vk < 255; ++vk) {
            if (vk == VK_F1 || vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU || vk == VK_LWIN || vk == VK_RWIN || !pKeyPressed(vk)) continue;
            for (const auto& k : kKeys) if (k.key != g_capture && *k.key == vk) { *k.key = *g_capture; SettingChanged(k.name); }     // the two trade places
            *g_capture = vk; SettingChanged(g_captureKey); g_capture = nullptr; break;
        }
    } else {
        for (int k = 0; k <= 9 && !g_typed; ++k) if (pKeyPressed('0' + k) || pKeyPressed(VK_NUMPAD0 + k)) g_typed = (char)('0' + k);
        if (!g_typed && (pKeyPressed(VK_OEM_MINUS) || pKeyPressed(VK_SUBTRACT))) g_typed = '-';
        if (g_edit >= 0) {
            if (!g_typed && (pKeyPressed(VK_BACK) || pKeyPressed(VK_DELETE))) g_typed = '\b';
            g_editEnter = pKeyPressed(VK_RETURN) || (edge & 0x1000); g_editEsc = pKeyPressed(VK_ESCAPE) || (edge & 0x2000);
        } else {
            in.up = rU.Fire(pKeyDown(VK_UP) || (pad.buttons & 1) || (v && pad.ly > 0)); in.down = rD.Fire(pKeyDown(VK_DOWN) || (pad.buttons & 2) || (v && pad.ly < 0));
            in.left = rL.Fire(pKeyDown(VK_LEFT) || (pad.buttons & 4) || (h && pad.lx < 0)); in.right = rR.Fire(pKeyDown(VK_RIGHT) || (pad.buttons & 8) || (h && pad.lx > 0));
            in.act = pKeyPressed(VK_RETURN) || pKeyPressed(VK_SPACE) || (edge & 0x1000); in.back = pKeyPressed(VK_ESCAPE) || (edge & 0x2000);
            in.prev = pKeyPressed(VK_PRIOR) || (edge & 0x100); in.next = pKeyPressed(VK_NEXT) || pKeyPressed(VK_TAB) || (edge & 0x200);
        }
    }
    if (g_ask && !g_askHere && GetTickCount64() - askedAt < 600) in.act = in.back = false;          // it came by itself: a key on its way down is not an answer
    if (in.back && g_ask && g_askHere) { g_ask = in.back = false; g_focus = 0; }
    if (in.back && g_keysPage) { g_keysPage = in.back = false; g_focus = 5; }
    if (in.back && !g_layout) { SetOpen(false); return false; }
    int mx = 0, my = 0; pGetMouse(&mx, &my); static int wx = 0, wy = 0, px0 = 0, py0 = 0;
    in.moved = g_frames > 0 && (mx != wx || my != wy); wx = mx; wy = my; in.mx = (float)mx; in.my = (float)my;
    in.click = pMousePressed(0) != 0; in.held = pMouseDown(0) != 0;
    if (edge || (hasPad && (v || h) && !g_padDriven)) { g_padDriven = true; px0 = mx; py0 = my; }
    if (g_padDriven && abs(mx - px0) + abs(my - py0) < 12) in.moved = false;         // a nudge is not the mouse taking over
    if (in.moved || in.click) g_padDriven = false;
    if (g_capture || (g_ask && !g_askHere && GetTickCount64() - askedAt < 600)) in.click = in.held = in.moved = false;
    if (g_frames < 2) ++g_frames;
    if (!in.held) { g_drag = -1; g_moving = false; }
    if (g_layout) { Arrange(W, H); return false; }
    g_lastCount = g_count;
    if (g_lastCount > 0) { if (in.up) g_focus = (g_focus + g_lastCount - 1) % g_lastCount; if (in.down) g_focus = (g_focus + 1) % g_lastCount; }
    if (!g_ask) { if (in.next) ShowTab(Beside(g_tab, 1)); if (in.prev) ShowTab(Beside(g_tab, -1)); }
    g_count = 0; g_help = nullptr; PulseAt((g_ask ? 50 : g_tab) * 100 + g_focus);

    // the window
    const float w = WIN_W * g_s, ht = FULL_H * g_s;
    if (in.click && in.mx >= X(-2) && in.mx < X(778) && in.my >= Y(-34) && in.my < Y(-6)) { g_moving = true; g_grabX = in.mx - g_x; g_grabY = in.my - g_y; in.click = false; }
    if (g_moving) { g_posX = (in.mx - g_grabX + w * 0.5f) / W; g_posY = (in.my - g_grabY + ht * 0.5f) / H; }
    g_x = floorf(max(0.0f, min((g_posX < 0 ? 0.5f : g_posX) * W - w * 0.5f, W - w))); g_y = floorf(max(0.0f, min((g_posY < 0 ? 0.5f : g_posY) * H - ht * 0.5f, H - ht)));
    if (!Put(gameart::kWindow, WIN_X, WIN_Y)) { Rect(X(-30), Y(-45), X(806), Y(465), 0xF0171514); Rect(X(-3), Y(-34), X(778), Y(-6), 0xFF24465A); }
    Put(gameart::kSideRule, -13.5f, 0); Put(gameart::kSideRule, 770.3f, 0); Put(gameart::kFootRule, -2.5f, 432.9f); Put(gameart::kFootRule, 330.8f, 432.9f);
    Put(gameart::kTitleIcon, -0.6f, -31.6f);
    char title[48]; if (g_ask) strcpy(title, "Keyboard & Mouse Setup"); else if (g_keysPage) strcpy(title, "Configurator: Editor Controls"); else snprintf(title, sizeof title, "Configurator: %s", kTabs[g_tab]); Say(g_title, X(31), Y(-20) - pTextHeightFont(g_title) * 0.5f, kText, title);
    if (g_ask) { g_cy = 18; return true; }
    // the pages, in the settings screen's own strip
    int tabs = 0; for (int t = 0; t < TABS; ++t) tabs += Has(t); const float first = 388 - TAB_W * tabs * 0.5f, last = first + TAB_W * tabs; float next = first;
    for (int t = 0; t < TABS; ++t) {
        if (!Has(t)) continue; const float a = next; next += TAB_W;
        if (in.click && in.mx >= X(a) && in.mx < X(a + TAB_W) && in.my >= Y(0) && in.my < Y(86)) { ShowTab(t); in.click = false; }
        if (!Put(gameart::kSlot, a - 1, -1.2f)) SayMid(g_font, X(a + 37), Y(43), t == g_tab ? kText : kOff, kTabs[t]);
        else { const gameart::Piece& p = gameart::Mine().p[gameart::kCam + t]; Put(gameart::kCam + t, a + 37.5f - p.w * 0.5f, 42.5f - p.h * 0.5f); }
        const bool over = !g_padDriven && !g_moving && g_drag < 0 && !g_capture && in.mx >= X(a) && in.mx < X(a + TAB_W) && in.my >= Y(0) && in.my < Y(86);
        const float glow = GlowOf(g_glow[t], over, t == g_tab); if (glow > 0.004f) Put(gameart::kSlotGlow, a - 3, -3.9f, false, Tint(glow));
        const float burst = g_glow[t].pressed ? (GetTickCount() - g_glow[t].pressed) * 0.03f / 6 : 1;
        if (burst < 1) PutGrown(gameart::kSlotGlow, a - 3, -3.9f, 1 + 0.04f * burst, Tint(1 - burst));
    }
    Put(gameart::kStripEnd, first - 17, -1.5f, true); Put(gameart::kStripEnd, last - 3.5f, -1.5f);
    if (g_padDriven) { Put(gameart::kBtnLB, first - 52, 30); Put(gameart::kBtnRB, last + 22, 30); }
    g_cy = ROWS_Y;
    return true;
}

struct Row { float at; bool focused, clicked, over; int index, arrow; };
void Middle(const Row& r, DWORD c, const char* t) { SayMid(g_font, X(BOX_MID), Y(r.at + 16.2f), c, t); }
// A row: the name on its plate, the value in its box, arrows when it has choices.
Row Place(const char* label, bool arrows, const char* help) {
    Row r = {}; r.at = g_cy; g_cy += ROW_H; r.index = g_count++;
    r.over = in.mx >= X(ROW_X - 50) && in.mx < X(ROW_X + 722) && in.my >= Y(r.at + 1.5f) && in.my < Y(r.at + 1.5f + ROW_H);
    if (r.over && (in.moved || in.click) && g_drag < 0 && !g_moving && !g_capture && g_edit < 0) g_focus = r.index;
    r.focused = r.index == g_focus; r.clicked = r.over && in.click; if (r.focused) g_help = help;
    if (arrows && r.clicked) r.arrow = in.mx >= X(ROW_X + 334) && in.mx < X(BOX_X0) ? -1 : in.mx >= X(BOX_X1) ? 1 : 0;
    if (Put(gameart::kPlate, ROW_X - 50.3f, r.at + 0.5f)) {
        Put(gameart::kPlateMid, ROW_X + 106.7f, r.at + 0.5f, true, 0xFFFFFFFF, 68); Put(gameart::kPlate, ROW_X + 174.5f, r.at + 0.5f, true);
    } else Rect(X(ROW_X - 50), Y(r.at + 2), X(ROW_X + 331), Y(r.at + 30), 0x60000000);
    Say(g_font, X(ROW_X - 36), Y(r.at + 16.2f) - g_px * 0.5f, kText, label);
    return r;
}
void Box(const Row& r, bool arrows) {
    if (!Put(gameart::kBoxLine, ROW_X + 355.3f, r.at + 1.4f)) Rect(X(BOX_X0), Y(r.at + 2), X(BOX_X1), Y(r.at + 30), r.focused ? 0x90A04010 : 0x60000000);
    Put(gameart::kBoxLine, ROW_X + 475.3f, r.at + 1.4f); Put(gameart::kBoxLine, ROW_X + 355.3f, r.at + 27.8f); Put(gameart::kBoxLine, ROW_X + 475.3f, r.at + 27.8f);
    Put(gameart::kBoxSide, ROW_X + 355.3f, r.at + 1.6f); Put(gameart::kBoxSide, ROW_X + 699.6f, r.at + 1.6f);
    if (arrows) {
        Put(gameart::kArrow, ROW_X + 337.6f, r.at + 0.2f, true); Put(gameart::kArrow, ROW_X + 705.4f, r.at + 0.2f);
        if (r.focused) { Put(gameart::kArrowGlow, ROW_X + 336, r.at + 1.2f, true, Pulse(), 16, 24); Put(gameart::kArrowGlow, ROW_X + 705.5f, r.at + 1.2f, false, Pulse(), 16, 24); }
    }
}
// Last, as the game has it: the glow is added over the value.
void Glow(const Row& r) { if (r.focused) Put(gameart::kGlow, ROW_X + 343.3f, r.at - 8.9f, false, Pulse(), 373, 49.2f); }

bool Toggle(const char* label, bool* v, const char* help) {
    const Row r = Place(label, true, help); const bool was = *v;
    if (r.focused && (in.act || in.left || in.right)) *v = !*v;
    if (r.clicked && in.mx >= X(ROW_X + 334)) *v = !*v;
    Box(r, true); Middle(r, kText, *v ? "On" : "Off"); Glow(r);
    return *v != was;
}

// `v` counts in steps the player sees (degrees, centimeters, percent); `unit` follows the number, `div` shows a decimal point.
bool Slider(const char* label, int* v, int lo, int hi, int step, const char* unit, const char* help, int div = 1) {
    const Row r = Place(label, true, help); const int was = *v;
    const bool onBar = in.mx >= X(BOX_X0) && in.mx < X(BOX_X1);
    if (g_edit != r.index) {
        if (r.focused && g_typed && g_typed != '\b') { g_edit = r.index; g_editBuf[0] = g_typed; g_editBuf[1] = 0; g_editLen = 1; g_typed = 0; }
        else if (r.focused && in.act && !g_padDriven) { g_edit = r.index; g_editLen = 0; g_editBuf[0] = 0; }
    } else {
        if (g_typed == '\b') { if (g_editLen) g_editBuf[--g_editLen] = 0; } else if (g_typed && g_editLen < 6) { g_editBuf[g_editLen++] = g_typed; g_editBuf[g_editLen] = 0; }
        g_typed = 0;
        if (g_editEsc) g_edit = -1;
        else if (g_editEnter || in.click) { char* e = nullptr; const long n = strtol(g_editBuf, &e, 10); if (e != g_editBuf) *v = (int)max(-100000L, min(100000L, n)) * div; g_edit = -1; }
    }
    const bool editing = g_edit == r.index;
    if (r.focused && editing) g_help = "Type a value and press Enter. Esc cancels.";
    if (!editing) { if (r.focused && in.left) *v -= step; if (r.focused && in.right) *v += step; *v += r.arrow * step; }
    if (!editing && r.clicked && onBar) g_drag = r.index;
    if (g_drag == r.index && in.held) { float f = (in.mx - X(BAR_X0)) / (X(BAR_X1) - X(BAR_X0)); f = f < 0 ? 0 : f > 1 ? 1 : f; *v = lo + (int)floorf(f * (hi - lo) / step + 0.5f) * step; }
    *v = *v < lo ? lo : *v > hi ? hi : *v;
    const float f = (float)(*v - lo) / (hi - lo);
    if (!Part(gameart::kTrack, BAR_X0, r.at + 4.6f, BAR_X1, r.at + 28.2f, 1)) Rect(X(BAR_X0), Y(r.at + 5), X(BAR_X1), Y(r.at + 28), 0xFF1C1C20);
    if (!Part(gameart::kFill, BAR_X0, r.at + 4.6f, BAR_X1, r.at + 28.2f, f)) Rect(X(BAR_X0), Y(r.at + 5), X(BAR_X0 + (BAR_X1 - BAR_X0) * f), Y(r.at + 28), 0xFF7C1F2A);
    Box(r, true);
    char b[40];
    if (editing) snprintf(b, sizeof b, "%s%s", g_editBuf, GetTickCount() / 500 % 2 ? " " : "|");
    else if (div > 1) snprintf(b, sizeof b, "%.*f%s", div >= 100 ? 2 : 1, (double)*v / div, unit);
    else snprintf(b, sizeof b, "%s%d%s", lo < 0 && *v > 0 ? "+" : "", *v, unit);
    Middle(r, kText, b); Glow(r);
    return *v != was;
}

// One of a few, by name.
bool Choice(const char* label, int* v, const char* const* names, int n, const char* help) {
    const Row r = Place(label, true, help); const int was = *v; if (*v < 0 || *v >= n) *v = 0;
    *v = (*v + n + (r.focused && (in.right || in.act)) - (r.focused && in.left) + r.arrow) % n;
    Box(r, true); Middle(r, kText, names[*v]); Glow(r); return *v != was;
}
bool Button(const char* label, const char* value, const char* help) {
    const Row r = Place(label, false, help); Box(r, false); Middle(r, kText, value); Glow(r);
    return (r.clicked && in.mx >= X(BOX_X0)) || (r.focused && in.act);
}
void KeyRow(const char* label, int* key, const char* name, const char* help) {
    const Row r = Place(label, false, help); const bool wait = g_capture == key;
    const std::string k = wait ? "Press a Key" : *key == VK_OEM_3 ? "`  ~" : KeyName(*key);
    Box(r, false); Middle(r, kText, k.c_str()); Glow(r);
    if (!g_capture && ((r.clicked && in.mx >= X(BOX_X0)) || (r.focused && in.act))) { ClaimAll(); g_capture = key; g_captureKey = name; g_captureArmed = false; }
}

// A row that only tells.
void Info(const char* label, const char* value) {
    Row r = {}; r.at = g_cy; g_cy += ROW_H;
    if (Put(gameart::kPlate, ROW_X - 50.3f, r.at + 0.5f)) { Put(gameart::kPlateMid, ROW_X + 106.7f, r.at + 0.5f, true, 0xFFFFFFFF, 68); Put(gameart::kPlate, ROW_X + 174.5f, r.at + 0.5f, true); }
    Say(g_font, X(ROW_X - 36), Y(r.at + 16.2f) - g_px * 0.5f, kText, label); Box(r, false); Middle(r, kText, value);
}

// The strip the game writes its help and buttons on.
float g_hint = 0;
void Hint(int id, const char* key, const char* what) {
    const float mid = Y(511);
    if (g_padDriven) { const gameart::Piece& p = gameart::Mine().p[id]; const float b = floorf(24 * g_s), w = b * p.w / max(1, p.h); if (Art(id, g_hint, mid - floorf(b * 0.5f), g_hint + w, mid - floorf(b * 0.5f) + b)) g_hint += w + 5 * g_s; }
    else { Say(g_font, g_hint, mid - g_px * 0.5f, kText, key); g_hint += Wide(g_font, key) + 2 * g_s; }
    Say(g_font, g_hint, mid - g_px * 0.5f, kText, what); g_hint += Wide(g_font, what) + 26 * g_s;
}
void Strip(const char* help) {
    if (Put(gameart::kHelp, -48.4f, 467.8f)) { Put(gameart::kHelpMid, 375.6f, 467.8f, true, 0xFFFFFFFF, 33.4f); Put(gameart::kHelpMid, 409, 467.8f, false, 0xFFFFFFFF, 33.4f); Put(gameart::kHelp, 442.4f, 467.8f, true); }
    else Rect(X(-48), Y(468), X(866), Y(530), 0xE0000000);
    if (help) Say(g_font, X(-5), Y(486) - g_px * 0.5f, kText, help);
    g_hint = X(-5);
}
void Pointer() {
    if (!gameart::Ok()) return;
    pSetOwnCursor(1); g_cursorFor = 10;
    if (!g_padDriven && !pIsLoaderUIOpen()) { const float z = floorf(32 * max(1.0f, g_s / 1.5f)); Art(gameart::kPointer, in.mx, in.my, in.mx + z, in.my + z); }
}
void End() {
    if (g_focus >= g_count && g_count) g_focus = g_count - 1;
    Strip(g_capture ? "Press the key to assign. Esc cancels." : g_help);
    Hint(gameart::kBtnA, "Enter:", "Select"); Hint(gameart::kBtnPad, "Arrow Keys:", "Adjust"); if (!g_padDriven && !g_ask) Hint(0, "Tab:", "Next Page"); Hint(gameart::kBtnB, "Esc:", (g_ask && g_askHere) || g_keysPage ? "Back" : "Close");
    Pointer();
}

// ---- arranging the HUD ----------------------------------------------------------------
// The window steps aside; each element has a box over it that is dragged or
// nudged, and the game's own HUD moves along behind it.
const struct { const char *x, *y; } kHudKeys[Hud::COUNT] = { { "HUD Health X", "HUD Health Y" }, { "HUD Status Effects X", "HUD Status Effects Y" }, { "HUD Equipment X", "HUD Equipment Y" },
    { "HUD Souls X", "HUD Souls Y" }, { "HUD Boss Health X", "HUD Boss Health Y" }, { "HUD Status Buildup X", "HUD Status Buildup Y" } };
void MoveElement(int i, float dx, float dy, float W, float H) {         // in pixels; at least half of it stays on the screen
    float b[4], ux, uy; Hud::Box(i, W, H, b, ux, uy); const float hw = (b[2] - b[0]) * 0.5f, hh = (b[3] - b[1]) * 0.5f;
    dx = max(-hw - b[0], min(W - hw - b[0], dx)); dy = max(-hh - b[1], min(H - hh - b[1], dy));
    const float x = floorf(hudX[i] + dx / ux + 0.5f), y = floorf(hudY[i] + dy / uy + 0.5f);
    if (x != hudX[i]) { hudX[i] = x; SettingChanged(kHudKeys[i].x); }
    if (y != hudY[i]) { hudY[i] = y; SettingChanged(kHudKeys[i].y); }
}
void Arrange(float W, float H) {
    static int pick = 0; static float atX = 0, atY = 0;                 // where in the box it was taken
    if (in.back || in.act) { g_layout = false; return; }
    float b[Hud::COUNT][4], ux, uy; int over = -1; float size = 1e12f;
    for (int i = 0; i < Hud::COUNT; ++i) {
        Hud::Box(i, W, H, b[i], ux, uy); const float a = (b[i][2] - b[i][0]) * (b[i][3] - b[i][1]);
        if (in.mx >= b[i][0] && in.mx < b[i][2] && in.my >= b[i][1] && in.my < b[i][3] && a < size) { over = i; size = a; }     // two on one spot: the smaller
    }
    if (g_drag < 0 && over >= 0 && (in.moved || in.click)) pick = over;
    if (in.click && over >= 0) { g_drag = over; atX = in.mx - b[over][0]; atY = in.my - b[over][1]; }
    if (in.next) pick = (pick + 1) % Hud::COUNT; if (in.prev) pick = (pick + Hud::COUNT - 1) % Hud::COUNT;
    if (g_drag >= 0) MoveElement(g_drag, in.mx - atX - b[g_drag][0], in.my - atY - b[g_drag][1], W, H);
    else {
        Hud::Box(pick, W, H, b[pick], ux, uy); const float dx = (float)(in.right - in.left) * 2 * ux, dy = (float)(in.down - in.up) * 2 * uy;
        if (dx || dy) MoveElement(pick, dx, dy, W, H);
        if (pKeyPressed(VK_DELETE)) { hudX[pick] = hudY[pick] = 0; SettingChanged(kHudKeys[pick].x); SettingChanged(kHudKeys[pick].y); }
    }
    PulseAt(1000 + pick); const float t = max(2.0f, floorf(3 * g_s));
    for (int n = 1; n <= Hud::COUNT; ++n) {                              // the chosen one last, over the others
        const int i = (pick + n) % Hud::COUNT; float q[4]; Hud::Box(i, W, H, q, ux, uy); for (float& v : q) v = floorf(v + 0.5f);
        Rect(q[0], q[1], q[2], q[3], i == pick ? 0x28000000 : 0x58000000);
        const float mid = floorf((q[0] + q[2]) * 0.5f);
        if (!Art(gameart::kBoxLine, q[0], q[1], mid, q[1] + t)) { Rect(q[0], q[1], q[2], q[1] + 2, 0xFF8C7B55); Rect(q[0], q[3] - 2, q[2], q[3], 0xFF8C7B55); }
        Art(gameart::kBoxLine, mid, q[1], q[2], q[1] + t, 0xFFFFFFFF, true); Art(gameart::kBoxLine, q[0], q[3] - t, mid, q[3]); Art(gameart::kBoxLine, mid, q[3] - t, q[2], q[3], 0xFFFFFFFF, true);
        Art(gameart::kBoxSide, q[0], q[1], q[0] + t, q[3]); Art(gameart::kBoxSide, q[2] - t, q[1], q[2], q[3]);
        if (i == pick) { const float gx = (q[2] - q[0]) * 0.035f, gy = (q[3] - q[1]) * 0.23f; Art(gameart::kGlow, q[0] - gx, q[1] - gy, q[2] + gx, q[3] + gy, Pulse()); }
        SayMid(g_font, (q[0] + q[2]) * 0.5f, (q[1] + q[3]) * 0.5f, kText, Hud::Get(i).name);
    }
    // the help strip, above the middle where the HUD has nothing
    g_x = floorf(W * 0.5f - (408.8f - WIN_X) * g_s); g_y = floorf(H * 0.32f - (499 - WIN_Y) * g_s);
    Strip("Drag an element to move it. Changes are saved automatically.");
    if (g_padDriven) { Hint(gameart::kBtnPad, "", "Move"); Hint(gameart::kBtnRB, "", "Next Element"); Hint(gameart::kBtnB, "", "Done"); }
    else { Hint(0, "Arrow Keys:", "Move"); Hint(0, "Tab:", "Next"); Hint(0, "Delete:", "Reset"); Hint(0, "Esc:", "Done"); }
    Pointer();
}

// ---- the pages ----------------------------------------------------------------------
const float RAD = 0.01745329252f;
int Deg(float r) { return (int)floorf(r / RAD + 0.5f); }
int Num(float v, float k) { return (int)floorf(v * k + 0.5f); }
struct Knob { float* v; const char* key; };
bool Steps(const char* label, Knob k, float per, int lo, int hi, int step, const char* unit, const char* help, int div = 1) {
    int n = Num(*k.v, per); if (!Slider(label, &n, lo, hi, step, unit, help, div)) return false;
    *k.v = n / per; SettingChanged(k.key); return true;
}
bool Degrees(const char* label, Knob k, int lo, int hi, const char* help) {
    int n = Deg(*k.v); if (!Slider(label, &n, lo, hi, 1, "\x7F", help)) return false;
    *k.v = n * RAD; SettingChanged(k.key); return true;
}
void Set(Knob k, float v) { *k.v = v; SettingChanged(k.key); }

void CameraPage() {
    Degrees("Third-Person FOV", { &customFOV, "FOV" }, 30, 130, "Field of view in third person.");
    static char far_[128]; snprintf(far_, sizeof far_, "Distance to your character. In play: hold %s and turn the mouse wheel.", KeyName(firstPersonToggleKey).c_str());
    Steps("Camera Distance", { &cameraDistance, "Distance" }, 100, 50, 1000, 10, " m", far_, 100);
    Steps("Camera Height", { &customHeight, "Height" }, 100, 0, 300, 5, " m", "Height of the camera above the ground.", 100);
    Steps("Horizontal Offset", { &cameraSide, "Side Offset" }, 100, -100, 100, 5, " cm", "Moves the camera left or right, over the shoulder.");
    Steps("Camera Follow Speed", { &followRate, "Follow Rate" }, 1000, 5, 1000, 5, "", "How quickly the camera follows your character.");
    bool turns = !disableAutoRotation;
    if (Toggle("Auto-Rotate Camera", &turns, "Automatically rotates the camera behind your character.")) { disableAutoRotation = !turns; SettingChanged("Camera Auto Rotation"); }
    if (Toggle("Cutscene Letterboxing", &cutsceneLetterboxing, "Shows black bars during cutscenes.")) SettingChanged("Cutscene Letterboxing");
    if (Button("Restore Defaults", "Restore", "Restores the original game camera.")) {
        Set({ &customFOV, "FOV" }, 0.768f); Set({ &cameraDistance, "Distance" }, 3.6f); Set({ &customHeight, "Height" }, 1.42f); Set({ &cameraSide, "Side Offset" }, 0); Set({ &followRate, "Follow Rate" }, 0.065f);
        disableAutoRotation = false; SettingChanged("Camera Auto Rotation"); cutsceneLetterboxing = true; SettingChanged("Cutscene Letterboxing");
    }
}
void FirstPersonPage() {
    static char help[96]; snprintf(help, sizeof help, "Enables first-person view. Shortcut: %s.", KeyName(firstPersonToggleKey).c_str());
    if (Toggle("First-Person View", &firstPersonActive, help)) { firstPersonView = firstPersonActive; SettingChanged("First Person View"); }
    float same = customFOV, *fov = firstPersonFOV > 0 ? &firstPersonFOV : &same; int n = Deg(*fov);
    if (Slider("First-Person FOV", &n, 40, 130, 1, "\x7F", "Field of view in first person.")) { firstPersonFOV = n * RAD; SettingChanged("First Person FOV"); }
    Steps("Head Bob", { &firstPersonHeadBob, "First Person Head Bob" }, 100, 0, 100, 5, "%", "Intensity of head movement while walking and running.");
    Steps("Camera Smoothing", { &firstPersonSmoothing, "First Person Smoothing" }, 100, 0, 300, 10, "%", "Smooths the camera on stairs and uneven ground.");
    Steps("Screen Shake", { &firstPersonShake, "First Person Screen Shake" }, 100, 0, 100, 10, "%", "How much heavy steps and impacts nearby shake the view in first person.");
    Steps("Look-Down Offset", { &firstPersonLookDownLean, "First Person Look Down Lean" }, 100, 0, 40, 1, " cm", "Moves the camera forward when looking down.");
    if (Toggle("Reticle", &reticle, "Shows the bow sight at the center of the screen.")) SettingChanged("Reticle");
    Steps("Reticle Size", { &reticleSize, "Reticle Size" }, 100, 50, 300, 10, "%", "Size of the reticle.");
    if (Button("Restore Defaults", "Restore", "Restores the default first-person settings.")) {
        Set({ &firstPersonFOV, "First Person FOV" }, 1.536f); Set({ &firstPersonHeadBob, "First Person Head Bob" }, 0.25f);
        Set({ &firstPersonSmoothing, "First Person Smoothing" }, 1.0f); Set({ &firstPersonShake, "First Person Screen Shake" }, 0.0f); Set({ &firstPersonLookDownLean, "First Person Look Down Lean" }, 0.14f);
        reticle = false; SettingChanged("Reticle"); Set({ &reticleSize, "Reticle Size" }, 1.0f);
    }
}
void ViewmodelPage() {
    // until it is set here, it is the first-person field of view
    int n = max(50, min(120, Deg(viewmodelFOV > 0 ? viewmodelFOV : firstPersonFOV > 0 ? firstPersonFOV : customFOV)));
    if (Slider("Viewmodel FOV", &n, 50, 120, 1, "\x7F", "Field of view for your hands and weapons only.")) { viewmodelFOV = n * RAD; SettingChanged("First Person Viewmodel FOV"); }
    Steps("Horizontal Offset", { &viewmodelRight, "First Person Hands Right" }, 100, -25, 25, 1, " cm", "Moves the viewmodel left or right.");
    Steps("Vertical Offset", { &viewmodelUp, "First Person Hands Up" }, 100, -25, 25, 1, " cm", "Moves the viewmodel down or up.");
    Steps("Depth Offset", { &viewmodelForward, "First Person Hands Forward" }, 100, -25, 25, 1, " cm", "Moves the viewmodel closer or farther away.");
    Steps("Weapon Sway", { &firstPersonSway, "First Person Sway" }, 100, 0, 400, 10, "%", "Intensity of weapon movement when turning.");
    Steps("Vertical Tracking", { &firstPersonArmFollow, "First Person Arm Follow" }, 100, 0, 100, 5, "%", "How closely the viewmodel follows when looking up and down.");
    Steps("Wrist Rotation Limit", { &firstPersonWristBend, "First Person Wrist Bend" }, 1, 0, 90, 5, "\x7F", "Maximum wrist rotation. Lower values point weapons forward.");
    Steps("Weapon Angle", { &weaponTilt, "First Person Weapon Angle" }, 1, -20, 90, 5, "\x7F", "How far up weapons point while you are not attacking.");
    Steps("Dual-Wield Spacing", { &dualWieldSpacing, "First Person Dual Wield Spacing" }, 100, 30, 90, 2, " cm", "Distance between your hands when dual-wielding.");
    Steps("Dual-Wield Angle", { &dualWieldAngle, "First Person Dual Wield Angle" }, 1, -30, 30, 1, "\x7F", "Angles both weapons inward or outward when dual-wielding.");
    if (Button("Restore Defaults", "Restore", "Restores the default viewmodel settings.")) {
        Set({ &viewmodelFOV, "First Person Viewmodel FOV" }, -1.0f); Set({ &viewmodelRight, "First Person Hands Right" }, 0); Set({ &viewmodelUp, "First Person Hands Up" }, 0); Set({ &viewmodelForward, "First Person Hands Forward" }, 0);
        Set({ &firstPersonSway, "First Person Sway" }, 1.0f); Set({ &firstPersonArmFollow, "First Person Arm Follow" }, 0.8f); Set({ &firstPersonWristBend, "First Person Wrist Bend" }, 25.0f);
        Set({ &dualWieldSpacing, "First Person Dual Wield Spacing" }, 0.58f); Set({ &dualWieldAngle, "First Person Dual Wield Angle" }, 8.0f); Set({ &weaponTilt, "First Person Weapon Angle" }, 80.0f);
    }
}
void HudPage() {
    Steps("HUD Scale", { &hudScale, "HUD Scale" }, 100, 50, 200, 5, "%", "Size of the HUD.");
    Steps("Edge Margin", { &hudMargin, "HUD Edge Margin" }, 100, 0, 200, 5, "%", "Distance between the HUD and the edges of the screen.");
    if (Button("HUD Layout", "Edit", "Move each HUD element anywhere on screen.")) g_layout = true;
    if (Toggle("MP Bar", &spellMana, "Spells cost MP instead of having castings. Herbs and bonfires restore it, attunement raises it.")) SettingChanged("MP Bar");
    if (Toggle("MP Above Stamina", &manaSecond, "Health, MP, stamina from top to bottom. Off: health, stamina, MP.")) SettingChanged("MP Bar Above Stamina");
    if (Toggle("FPS Counter", &fpsCounter, "Shows frames per second in the game and in the level editor.")) SettingChanged("FPS Counter");
    if (Button("Restore Defaults", "Restore", "Restores the original HUD size and layout.")) {
        Set({ &hudScale, "HUD Scale" }, 1.0f); Set({ &hudMargin, "HUD Edge Margin" }, 1.0f);
        for (int i = 0; i < Hud::COUNT; ++i) { Set({ &hudX[i], kHudKeys[i].x }, 0); Set({ &hudY[i], kHudKeys[i].y }, 0); }
    }
}
// One key, one spell or item. The choice is what he has attuned and in his quick
// item slots: only those can be taken in hand at once.
const char* const kHotItem[Controls::HOTKEYS] = { "Hotkey 1 Item", "Hotkey 2 Item", "Hotkey 3 Item", "Hotkey 4 Item", "Hotkey 5 Item", "Hotkey 6 Item", "Hotkey 7 Item", "Hotkey 8 Item" };
void HotkeyRow(int i, const Controls::Choice* c, int n) {
    char label[48]; snprintf(label, sizeof label, "Hotkey %d  (%s)", i + 1, hotkey[i] == VK_OEM_3 ? "`" : KeyName(hotkey[i]).c_str());
    const Row r = Place(label, true, n ? "Left / Right: choose a spell or item.   Enter: set the key." : "Attune a spell or fill a quick item slot to choose it here.");
    const bool wait = g_capture == &hotkey[i]; int& id = hotkeyItem[i];
    const int dir = wait || g_capture ? 0 : (r.focused && in.right) - (r.focused && in.left) + r.arrow;
    if (dir) {
        int ids[32], count = 0, at = 0; ids[count++] = 0;
        bool have = !id; for (int k = 0; k < n; ++k) have |= c[k].id == id;
        if (!have) ids[count++] = id;
        for (int k = 0; k < n && count < 32; ++k) ids[count++] = c[k].id;
        for (int k = 0; k < count; ++k) if (ids[k] == id) at = k;
        const int to = ids[(at + count + dir) % count]; if (to != id) { id = to; SettingChanged(kHotItem[i]); }
    }
    char name[56] = ""; if (id) { for (int k = 0; k < n; ++k) if (c[k].id == id) strcpy_s(name, c[k].name); if (!name[0]) Controls::HotkeyName(i, name, sizeof name); if (!name[0]) strcpy_s(name, "Assigned"); }
    Box(r, true); Middle(r, id || wait ? kText : kOff, wait ? "Press a Key" : id ? name : "None"); Glow(r);
    if (!g_capture && ((r.clicked && !r.arrow && in.mx >= X(BOX_X0)) || (r.focused && in.act))) { ClaimAll(); g_capture = &hotkey[i]; g_captureKey = kKeys[3 + i].name; g_captureArmed = false; }
}
void HotkeysPage() {
    static Controls::Choice c[24]; const int n = Controls::Choices(c, 24);
    KeyRow("Kick", &kickKey, "Kick Key", "Kicks or guard breaks with the weapon in your main hand.");
    if (Toggle("Jump Without Running", &jumpAnytime, "The jump button is enough. If roll and jump share a button, he still has to run.")) SettingChanged("Jump Without Running");
    for (int i = 0; i < Controls::HOTKEYS; ++i) HotkeyRow(i, c, n);
    if (Button("Restore Defaults", "Restore", "Clears every hotkey and sets the keys back to 1 through 8."))
        for (int i = 0; i < Controls::HOTKEYS; ++i) { hotkey[i] = '1' + i; hotkeyItem[i] = 0; SettingChanged(kKeys[3 + i].name); SettingChanged(kHotItem[i]); }
}
void AskPage() {
    Info("Right / Left Weapon Attack", "Left Click / Right Click"); Info("Heavy Attack", "Ctrl + Left or Right Click");
    Info("Two-Hand Weapon", "Left Alt"); Info("Interact / Confirm", "E"); Info("Use Item", "C"); Info("Jump", "Space"); Info("Roll / Sprint", "Left Shift"); Info("Kick", "F");
    Info("Switch Right / Left Weapon", "Ctrl + Mouse Wheel Up / Down"); Info("Equipment", "Tab"); Info("Back", "Q or Esc"); Info("Remove (in Menus)", "R"); Info("Auto-Target", "Off"); Info("Mouse Sensitivity", "1 Step Above Lowest");
    g_cy += 8; bool done = false;
    if (Button("Use These Controls?", "Yes", "Sets them now and on every new save and campaign.")) { Controls::UseRecommended(); done = true; }
    if (!done && keyboardPreset == 1) {
        if (Button("Use on New Saves", "Turn Off", "Your keys stay as they are now. New saves start with the game's own controls.")) { keyboardPreset = 2; SettingChanged("Keyboard Preset"); done = true; }
    } else if (!done && Button("Keep Your Current Controls?", "Keep", "Changes nothing. You can switch later on the System page.")) { if (keyboardPreset == 0) { keyboardPreset = 2; SettingChanged("Keyboard Preset"); } done = true; }
    if (!done) return;
    if (g_askHere) { g_ask = false; g_focus = 0; } else SetOpen(false);
}
// The level editor's keys, a group at a time. They are its own: it keeps them, and says what each is called.
void EditorKeysPage() {
    static int group = 0; const char* names[8] = {}; int groups = 0; const int n = cKeys();
    for (int i = 0; i < n; ++i) { bool had = false; for (int k = 0; k < groups; ++k) had |= !strcmp(names[k], cKeyGroup(i)); if (!had && groups < 8) names[groups++] = cKeyGroup(i); }
    if (!groups) { g_keysPage = false; return; } if (group >= groups) group = 0;
    const Row r = Place("Show", true, "Left / Right: the other keys of the level editor."); const int way = g_capture ? 0 : (r.focused && in.right) - (r.focused && in.left) + r.arrow;
    group = (group + groups + way) % groups; Box(r, true); Middle(r, kText, names[group]); Glow(r);
    for (int i = 0; i < n; ++i) if (!strcmp(cKeyGroup(i), names[group])) {
        const Row q = Place(cKeyLabel(i), false, "Two that do the same trade keys."); const bool wait = g_capture == &g_editorKey && g_editorAt == i;
        Box(q, false); Middle(q, kText, wait ? "Press a Key" : cKeyText(i)); Glow(q);
        if (!g_capture && ((q.clicked && in.mx >= X(BOX_X0)) || (q.focused && in.act))) { ClaimAll(); g_capture = &g_editorKey; g_editorAt = i; g_captureArmed = false; }
    }
    if (Button("Restore Defaults", "Restore", "Sets every key of the level editor back.") && !g_capture) cFirstKeys();
    if (Button("Campaigns", "Back", "Back to the campaigns.") && !g_capture) { g_keysPage = false; g_focus = 5; }
}
void CampaignsPage() {
    if (g_keysPage && g_haveKeys) { EditorKeysPage(); return; }
    static int count = 0, pick = -1; static DWORD seen = 0; const DWORD now = GetTickCount();
    if (!seen || now - seen > 300) { count = cLook(); pick = cChosen(); } seen = now ? now : 1;       // the page was just opened
    if (pick >= count) pick = -1;
    const int playing = cPlaying(); const auto name = [](int i) { return i < 0 ? "Dark Souls II" : cName(i); };
    Info("Now Playing", name(playing));
    const Row r = Place("Campaign", true, "Choose a campaign, then play or edit it below."); const int way = (r.focused && in.right) - (r.focused && in.left) + r.arrow;
    if (way) pick = (pick + 1 + count + 1 + way) % (count + 1) - 1;
    Box(r, true); Middle(r, kText, name(pick)); Glow(r);
    const bool plays = pick < 0 || cCanPlay(pick), edits = pick >= 0 && cCanEdit(pick); bool leave = false;
    if (Button("Play Campaign", pick == playing ? "Playing" : plays ? "Play" : "Not Built Yet", !plays ? "Open it in the level editor and choose Playtest first." : pick < 0 ? "Goes back to the normal game and your own save." : "Offline, with a save of its own. Your normal save is not touched.") && plays) cPlay(pick);
    if (Button("Level Editor", edits ? "Edit" : "Not Available", edits ? "Edits this campaign. While you play it, F2 opens the editor too." : pick < 0 ? "Choose one of your campaigns to edit it." : "This campaign has no map that can be edited.") && edits) leave = cEdit(pick) != 0;
    if (Button("New Campaign", "Create", "Starts a new campaign in the level editor.")) leave = cNew() != 0;
    if (g_haveKeys) {
        static bool moved = false; int fov = (int)(cFov() + 0.5f); if (Slider("Editor Field of View", &fov, 40, 120, 1, " deg", "How wide the level editor's camera sees.")) { cSetFov((float)fov, 0); moved = true; }
        if (moved && g_drag < 0) { cSetFov((float)fov, 1); moved = false; }
        if (Button("Editor Controls", "Change", "The level editor's keys.")) { g_keysPage = true; g_focus = 0; }
    }
    const char* const say = cStatus(); if (*say) Say(g_font, X(ROW_X - 36), Y(g_cy + 24) - g_px * 0.5f, 0xFFFFD080, say);
    if (leave) SetOpen(false);
}
void SystemPage() {
    KeyRow("Toggle First Person", &firstPersonToggleKey, "First Person Key", "Tap: first or third person. Hold and turn the mouse wheel: camera distance.");
    KeyRow("Open Configurator", &menuKey, "Menu Key", "Opens this menu. On a controller, press both sticks.");
    if (Button("Recommended Controls", "View", "Modern keyboard and mouse controls for the game.")) { g_ask = g_askHere = true; g_focus = 0; }
    if (Toggle("Borderless Window", &borderlessWindow, "Fills the screen without exclusive fullscreen. Restart the game after turning it on.")) SettingChanged("Borderless");
    if (Toggle("Double Click Fix", &doubleClickFix, "Registers every click when you attack quickly. Keep it on with the recommended controls.")) SettingChanged("Double Click Fix");
    bool log = enableLog && firstPersonProbe;
    if (Toggle("Debug Logging", &log, "Writes a log file for troubleshooting.")) { enableLog = firstPersonProbe = log; SettingChanged("Log"); SettingChanged("First Person Probe"); }
    if (Toggle("Swimming", &swimming, "In custom campaigns: swim in deep water, and drown at 0 stamina. Off: deep water kills.")) SettingChanged("Swimming");
    if (Toggle("Crouching", &crouching, "Enemies see and hear you less. On a controller, click the left stick.")) SettingChanged("Crouching");
    if (Toggle("Crouch Lowers Camera", &crouchCamera, "Off: the third-person camera stays at standing height while you crouch.")) SettingChanged("Crouch Lowers Camera");
    KeyRow("Crouch Key", &crouchKey, "Crouch Key", "Tap: down, and up again. Ctrl, Shift and Alt still work together with other buttons.");
    if (Toggle("Real Jumping", &realJumping, "Jump standing or moving, and steer a little. Off: the game's own jump.")) SettingChanged("Real Jumping");
    static const char* const kPrompts[3] = { "Automatic", "Controller", "Keyboard and Mouse" };
    if (Choice("Button Prompts", &buttonPrompts, kPrompts, 3, "Which buttons the game names. Automatic: those of what you used last.")) SettingChanged("Button Prompts");
}

// The bow's own sight in the middle of the screen, where arrows and spells go.
void Reticle() {
    if (!reticle || g_open || !gameart::g_ready || !gameart::Ok() || !FirstPerson::ShowReticle() || pIsLoaderUIOpen()) return;
    float W, H; if (!Screen(W, H)) return;
    const float s = floorf(44 * H / 720 * max(0.25f, min(4.0f, reticleSize)) * 0.5f + 0.5f), x = floorf(W * 0.5f), y = floorf(H * 0.5f);
    Art(gameart::kSight, x - s, y - s, x + s, y + s, Tint(0.9f));
}
// The MP bar: the stamina bar of l01_01_hp.flo once more, between the other two, or under
// them (hud.cpp makes the room: the three lie about the middle of the two), with its own pieces, places and masks. u, v are places on the bars' sheet, x and y the
// ones of the 1280 x 720 the game lays its HUD out on; what is outside x0..x1 is cut off.
struct BarPen {
    float W, H, dx, fade; LoaderSprite s; float down;
    void Piece(float u0, float v0, float u1, float v1, float ax, float ay, float bx, float by, float x0 = -1e6f, float x1 = 1e6f, float a = 1) const {
        const float l = max(ax, x0), r = min(bx, x1); if (r <= l) return;
        const float ul = u0 + (u1 - u0) * (l - ax) / (bx - ax), ur = u0 + (u1 - u0) * (r - ax) / (bx - ax); float px, py, qx, qy;
        Hud::Spot(Hud::HEALTH, W, H, l + dx, ay + down, px, py); Hud::Spot(Hud::HEALTH, W, H, r + dx, by + down, qx, qy);
        pDrawSpriteUV(px, py, qx, qy, ul / 256, v0 / 128, ur / 256, v1 / 128, s, Tint(a * fade));
    }
};
void Mp(const BarPen& d, float length, float filled, float lost) {
    // the frame: two stretches and the end, moved along behind a mask by how long the bar is
    float t = 1 - length; const float at = 245.3f - 980.8f * t - 2.35f, m0 = 182 - 2.35f, m1 = 1167 - 2.35f;
    d.Piece(140.69f, 44.3f, 220.15f, 57.95f, at - 494.7f, 87.55f, at + 183.1f, 101.2f, m0, m1); d.Piece(140.69f, 44.3f, 220.15f, 57.95f, at + 183.1f, 87.55f, at + 860.8f, 101.2f, m0, m1); d.Piece(190.85f, 44.5f, 256, 58.15f, at + 860.8f, 87.55f, at + 926, 101.2f, m0, m1);
    // what is empty, what was just lost, what is left
    const float c = -0.6f, e = 167.6f - 721.4f * t + c; d.Piece(233, 61.58f, 250.95f, 72.63f, 180 + c, 90.5f, 1161 + c, 96.9f, e, e + (31.11f - 8.1f * t) * 32, 218 / 255.0f);
    t = 1 - lost; const float y = 181.65f - 735.45f * t + c; if (lost > filled) d.Piece(116.01f, 92.1f, 128.01f, 104.8f, 182.6f + c, 87.5f, 1158.5f + c, 100.2f, y, y + (30.67f - 7.66f * t) * 32);
    t = 1 - filled; const float b = 178.55f - 732.35f * t + c; if (filled > 0) d.Piece(36.45f, 109.1f, 92.45f, 121.1f, 182.9f + c, 87.5f, 1164.6f + c, 99.5f, b, b + (30.81f - 7.8f * t) * 32);
    const float o = 1139.2f - 980 * (1 - length) + 2.25f; d.Piece(141.25f, 91, 177.5f, 108.4f, o, 86.05f, o + 36.25f, 103.45f);
}
// The level editor covers the game, and no part of a HUD belongs over it. An older DS2Campaigns.dll only tells while its menu may come up.
bool InEditor() { static HMODULE had = nullptr; static int (*open)() = nullptr; const HMODULE h = GetModuleHandleA("DS2Campaigns.dll"); if (h != had) { had = h; open = h ? (int (*)())GetProcAddress(h, "CampaignsMenu_Open") : nullptr; if (h && !open) open = (int (*)())GetProcAddress(h, "CampaignsMenu_Editing"); } return open && open(); }
// Frames a second, counted over half a second each time. In play in the corner at the top right, where the game has nothing; in the editor at the end of the bar at the bottom.
void FpsCounter(bool editor) {
    static LARGE_INTEGER each, from; static int frames = 0; static float fps = 0; static LoaderFont font = 0; static int px = 0; if (!fpsCounter) { from.QuadPart = 0; fps = 0; return; }
    LARGE_INTEGER now; QueryPerformanceCounter(&now); if (!each.QuadPart) QueryPerformanceFrequency(&each); if (!from.QuadPart) { from = now; frames = 0; return; }
    ++frames; const double s = double(now.QuadPart - from.QuadPart) / each.QuadPart; if (s >= .5) { fps = (float)(frames / s); from = now; frames = 0; }
    float W, H; if (fps <= 0 || !gameart::g_ready || !gameart::Ok() || !Screen(W, H)) return; const int want = max(12, (int)(20 * H / 1080 + .5f)); if (!font || want != px) { px = want; font = gameart::Font(px, pRegisterSprite, pRegisterFontAtlas); } if (!font) return;
    char t[24]; sprintf_s(t, "%d FPS", (int)(fps + .5f)); const float k = H / 1080, x = W - 16 * k - Wide(font, t), y = editor ? H - 20 * k - pTextHeightFont(font) * .5f : 12 * k; Say(font, x, y, kText, t);
}
void ManaBar() {
    // It comes, goes and fades with the game's two: from where they are this frame, and as solid.
    BarPen d; float length, filled, lost; const LoaderSprite clasp = spellMana && gameart::g_ready && gameart::Ok() ? gameart::Get(gameart::kClasp, pRegisterSprite) : 0; Hud::Three(clasp != 0);
    if (!clasp || !Hud::BarsAt(d.dx, d.fade) || !Screen(d.W, d.H)) return;
    d.down = Hud::StaminaLow() ? -Hud::MANA_BAR / 2 : Hud::MANA_BAR / 2; d.s = gameart::Get(gameart::kBars, pRegisterSprite); if (d.s && Mana::Bar(length, filled, lost)) Mp(d, length, filled, lost);
    // what holds the three on the left, over them (gameart.h, Clasp; hud.cpp, Holder)
    using gameart::CLASP; float l, t, r, b; Hud::Spot(Hud::HEALTH, d.W, d.H, CLASP[0] + d.dx - 9, CLASP[1], l, t); Hud::Spot(Hud::HEALTH, d.W, d.H, CLASP[2] + d.dx - 9, CLASP[3], r, b);
    pDrawSpriteUV(l, t, r, b, 1 / (CLASP[2] - CLASP[0] + 1), 0, 1, 1, clasp, Tint(d.fade));
}
} // namespace

// For DS2Campaigns.dll: its prompts may name a key of their own (prompts.cpp, IsOwn).
extern "C" __declspec(dllexport) int DS2Configurator_OwnKeys() { return 1; }
// For the level editor: the menu, or the key that closed it, still has the input.
extern "C" __declspec(dllexport) int DS2Configurator_MenuOpen() { return g_open || g_blocked; }
bool MenuTakesKeys() { return g_taken && GetTickCount64() - g_takenAt < 500; }

extern "C" __declspec(dllexport) void LoaderMod_Init(void*) {
    Resolve(); if (!g_ok) return;
    const HANDLE t = CreateThread(nullptr, 0, [](LPVOID) -> DWORD { gameart::Ok(); return 0; }, nullptr, 0, nullptr);
    if (t) { SetThreadPriority(t, THREAD_PRIORITY_BELOW_NORMAL); CloseHandle(t); }
}
extern "C" __declspec(dllexport) void LoaderMod_OnDrawUI(void) {
    if (!g_ok) return;
    gameart::Pump(pRegisterSprite); const bool editor = InEditor(); if (!editor) { ManaBar(); Reticle(); } FpsCounter(editor);
    if (!Begin()) return;
    if (g_ask) AskPage(); else if (g_tab == 0) CameraPage(); else if (g_tab == 1) FirstPersonPage(); else if (g_tab == 2) ViewmodelPage(); else if (g_tab == 3) HudPage(); else if (g_tab == 4) HotkeysPage(); else if (g_tab == CAMPAIGNS_TAB && HaveCampaigns()) CampaignsPage(); else SystemPage();
    End();
}
extern "C" __declspec(dllexport) void LoaderMod_Shutdown(void) { if (g_ok && g_blocked) { SetOpen(false); FinishClose(); pSetOwnCursor(0); Window::HoldInput(false); } }
