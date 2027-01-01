// See prompts.h.
//
// The game has one text for a prompt, "2472:Open", and 2472 is the A button as a letter of
// its font. All text is measured and drawn through three functions, called from nine places.
// There the letter for a button becomes the letter for a key (keycaps.h), or several: with
// Ctrl held, or a key for each way. So a prompt is laid out with the keys in it, and changes
// the moment he picks up the other device. The texts themselves stay as they are.
//
//     B67070   (writer, box, text) draws; B67260 (writer, out, text, size, scale) and
//              B671B0 (writer, out, text) measure. All three are done with the text when
//              they return
//     B09170   reads a device: actions 0 to 0x17 are the controller's buttons by number, so
//              each button has one action in the world. In the menus the game adds 0x21 to
//              0x24 for the cross, 0x25 and 0x26 for the bumpers, 0x27 for X and 0x28 for Y
//     pad + 0x1F8   its devices: + 8 the controller, + 0x28 the keyboard, each with its
//              buttons as bits at + 0x50 and its sticks at + 0x20; + 0x60 the bindings, + 0x68 how many
//     pad + 0x21C   the mouse: x, y, wheel, buttons, then x and y a frame ago
//     503620   (file, id) a text: file 2 has the prompts in the world, file 6 the first lessons
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <string>
#include <vector>
#include "hook.h"
#include "keycaps.h"
#include "prompts.h"
#include "settings.h"

namespace Prompts {
typedef unsigned long long U64;
static U64 g_exe = 0; static void (*Say)(const char*, ...) = nullptr;
static const U64 RVA_DRAW = 0xB67070, RVA_BOX = 0xB67260, RVA_WIDTH = 0xB671B0, RVA_TEXT = 0x503620;
static const BYTE TEXT_IS[16] = { 0x48,0x89,0x6C,0x24,0x18,0x48,0x89,0x74,0x24,0x20,0x41,0x56,0x48,0x83,0xEC,0x20 };

struct Bind { int action, key, with; };
enum { MOST = 0x40, NOTHING = 0xD, UP = 0xBE, DOWN = 0xC3, LEFT = 0xC0, RIGHT = 0xC1 };
static Bind g_bind[MOST]; static int g_binds = 0; static SRWLOCK g_lock = SRWLOCK_INIT;
static volatile bool g_keyboard = true, g_fonts = false, g_learned = false; static bool g_canRead = false, g_hooked = false;
static volatile ULONGLONG g_playAt = 0; static volatile LONG g_switches = 0, g_swapped = 0;

// ---- which device ------------------------------------------------------------------------
static bool Learn();
static void Look(BYTE* pad) {
    BYTE* const has = *(BYTE**)(pad + 0x1F8); if (!has) return; const ULONGLONG now = GetTickCount64();
    const Bind* const list = *(const Bind**)(has + 0x60); const int n = *(int*)(has + 0x68);
    if (list && n > 0 && n <= MOST && (n != g_binds || memcmp(list, g_bind, n * sizeof(Bind)))) { AcquireSRWLockExclusive(&g_lock); memcpy(g_bind, list, n * sizeof(Bind)); g_binds = n; ReleaseSRWLockExclusive(&g_lock); }
    bool pads = false, keys = false; BYTE *const stick = *(BYTE**)(has + 8), *const board = *(BYTE**)(has + 0x28);
    if (stick) { const DWORD* const b = *(const DWORD**)(stick + 0x50); const float* const s = *(const float**)(stick + 0x20); pads = b && (*b & 0x3FFFFFF); for (int i = 0; s && i < 4; i++) pads |= fabsf(s[i]) > .4f && fabsf(s[i]) <= 1.01f; }
    if (board) if (const DWORD* const b = *(const DWORD**)(board + 0x50)) for (int i = 0; i < 7; i++) keys |= (b[i] & (i ? i == 6 ? 0x7FFFFFu : ~0u : ~(1u << NOTHING))) != 0;
    // The mouse lies still while he plays with the controller; a knock at the table is not a change of mind.
    static float moved = 0; static ULONGLONG at = 0; const int* const m = (const int*)(pad + 0x21C); if (now - at > 250) moved = 0; const int dx = abs(m[0] - m[4]), dy = abs(m[1] - m[5]); if (dx || dy) { at = now; moved += (float)min(dx, 50) + (float)min(dy, 50); } keys |= moved > 60 || m[2] || (m[3] & 0x3F);
    if (pads != keys && g_keyboard != keys) { g_keyboard = keys; moved = 0; InterlockedIncrement(&g_switches); }
    static ULONGLONG tried = 0; if (!g_learned && g_canRead && now - tried > 1000) { tried = now; g_learned = Learn(); }
}
void Frame(BYTE* pad) { __try { if (*(int*)pad == 0) Look(pad); } __except (EXCEPTION_EXECUTE_HANDLER) {} }
void Playing() { g_playAt = GetTickCount64(); }

// ---- which buttons -----------------------------------------------------------------------
static bool IsSign(wchar_t c) { return (c >= 0x2460 && c <= 0x2473 && c != 0x246C) || c == 0x32A4 || (c >= 0x32A6 && c <= 0x32A8) || c == 0x338E || c == 0x338F; }
// The same button does one thing in the world and another in a menu. The lines the game has for the world:
static std::vector<std::wstring> g_world, g_begins;                 // whole lines, in order; and how those begin that a name is put into
static const wchar_t* Text(int file, int id) { __try { return ((const wchar_t* (*)(int, int))(g_exe + RVA_TEXT))(file, id); } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; } }
static void Add(const wchar_t* t) {
    while (t && *t) { const wchar_t* e = t; bool sign = false; while (*e && *e != L'\n') sign |= IsSign(*e++); if (sign) { std::wstring l(t, e); const size_t name = l.find(L'%'); if (name == std::wstring::npos) g_world.push_back(l); else if (name > 2) g_begins.push_back(l.substr(0, name)); } t = *e ? e + 1 : e; }
}
static bool Learn() {
    const wchar_t* const first = Text(2, 104); if (!first || !IsSign(first[0])) return false;      // not loaded yet
    for (int id = 100; id < 1000; id++) Add(Text(2, id)); for (int id = 3000; id < 3100; id++) Add(Text(6, id));
    std::sort(g_world.begin(), g_world.end()); g_world.erase(std::unique(g_world.begin(), g_world.end()), g_world.end()); return true;
}
static bool InWorld(const wchar_t* t, const wchar_t* end) {
    if (GetTickCount64() - g_playAt < 100) return true; if (!g_learned) return false;
    const std::wstring l(t, end); if (std::binary_search(g_world.begin(), g_world.end(), l)) return true; for (const auto& b : g_begins) if (!l.compare(0, b.size(), b)) return true; return false;
}
// The actions behind a sign, and how many.
static int Actions(wchar_t sign, bool world, int* a) {
    const auto one = [&](int in, int menu) { a[0] = world ? in : menu; return 1; }; const auto two = [&](int x, int y) { a[0] = x; a[1] = y; return 2; }; const auto four = [&](int x, int y, int z, int w) { a[0] = x; a[1] = y; a[2] = z; a[3] = w; return 4; };
    switch (sign) {
    case 0x2463: case 0x2472: return one(0xC, 0x10); case 0x2462: case 0x2473: return one(0xD, 0x11); case 0x2461: return one(0xE, 0x27); case 0x2460: return one(0xF, 0x28);
    case 0x2468: return one(6, 0x25); case 0x2466: return one(7, 0x26); case 0x2469: return one(8, 8); case 0x2467: return one(9, 9); case 0x246B: return one(0xA, 0xA); case 0x246A: return one(0xB, 0xB); case 0x246F: return one(4, 4); case 0x2465: return one(5, 5);
    case 0x32A4: return one(0, 0x21); case 0x32A6: return one(1, 0x22); case 0x32A7: return one(2, 0x23); case 0x32A8: return one(3, 0x24);
    case 0x246D: return world ? two(2, 3) : two(0x23, 0x24); case 0x246E: return world ? two(0, 1) : two(0x21, 0x22); case 0x2464: return world ? four(0, 2, 1, 3) : four(0x21, 0x23, 0x22, 0x24);
    case 0x338E: return world ? two(0x1A, 0x1B) : two(0x21, 0x22); case 0x2471: return world ? four(0x1A, 0x1C, 0x1B, 0x1D) : four(0x21, 0x23, 0x22, 0x24); }
    return 0;
}
// What he presses for it. An attack is the mouse's if it has it; everything else is a key's.
static bool Find(int action, Bind& out) {
    const bool mouse = action >= 6 && action <= 9; for (int pass = 0; pass < 2; pass++) for (int i = 0; i < g_binds; i++) { const Bind& b = g_bind[i]; if (b.action != action || b.key == NOTHING || (b.key < Keycaps::KEYS) != (pass ? !mouse : mouse)) continue; if (b.key == 0xB || b.key == 0xC || Keycaps::Has(b.key)) { out = b; return true; } } return false;
}

// ---- the text ----------------------------------------------------------------------------
struct Out { wchar_t* p; int n, room; void Put(wchar_t c) { if (n < room - 1) p[n] = c; n++; } void Key(int k) { Put((wchar_t)(Keycaps::FIRST + k)); } };
static void Press(Out& o, const Bind& b) {
    if (b.with == Keycaps::SHIFT || b.with == Keycaps::CTRL || b.with == Keycaps::ALT) { o.Key(b.with); o.Put(L'+'); }
    if (b.key == 0xB || b.key == 0xC) { o.Key(b.key == 0xB ? Keycaps::LEFT : Keycaps::RIGHT); o.Put(L'x'); o.Put(L'2'); } else o.Key(b.key);
}
static void Sign(Out& o, wchar_t c, bool world) {
    if (c == 0x2470 || c == 0x338F) { o.Key(Keycaps::MOVE); return; }
    int a[4]; const int n = Actions(c, world, a); if (!n) { o.Put(c); return; }
    Bind b[4]; bool have[4], arrows = n > 1; for (int i = 0; i < n; i++) { have[i] = Find(a[i], b[i]); arrows = arrows && have[i] && !b[i].with && (b[i].key == UP || b[i].key == DOWN || b[i].key == LEFT || b[i].key == RIGHT); }
    if (arrows) { o.Key(n == 4 ? Keycaps::ARROWS : b[0].key == LEFT || b[0].key == RIGHT ? Keycaps::ARROWS_ACROSS : Keycaps::ARROWS_UPDOWN); return; }
    for (int i = 0; i < n; i++) if (have[i]) Press(o, b[i]); else if (n == 1) o.Key(Keycaps::UNKNOWN);
}
// A sign with a letter F100 + n after it, from DS2Campaigns.dll, is key n on the keyboard, whatever the game has for that button; on a controller it is only the sign.
static bool IsOwn(wchar_t c) { return c >= 0xF100 && c < 0xF100 + Keycaps::END; }
static bool Wanted() { return g_fonts && g_binds && (buttonPrompts == KEYBOARD || (buttonPrompts != CONTROLLER && g_keyboard)); }
static const wchar_t* Write(const wchar_t* t) {
    static thread_local wchar_t room[8][2048]; static thread_local int next = 0; const wchar_t* s = t; while (*s && !IsSign(*s)) s++; if (!*s) return t;
    Out o = { room[next++ & 7], 0, 2048 }; AcquireSRWLockShared(&g_lock);
    for (s = t; *s;) { const wchar_t* e = s; bool sign = false; while (*e && *e != L'\n') sign |= IsSign(*e++); const bool world = sign && InWorld(s, e); for (; s < e; s++) if (IsSign(*s)) { if (IsOwn(s[1])) o.Key(*++s - 0xF100); else Sign(o, *s, world); } else o.Put(*s); if (*e) { o.Put(*e); s = e + 1; } }
    ReleaseSRWLockShared(&g_lock); if (o.n >= o.room) return t; o.p[o.n] = 0; InterlockedIncrement(&g_swapped); return o.p;
}
static const wchar_t* Bare(const wchar_t* t) {
    static thread_local wchar_t room[8][512]; static thread_local int next = 0; const wchar_t* s = t; while (*s && !IsOwn(*s)) s++; if (!*s) return t; wchar_t* const to = room[next++ & 7]; int n = 0; for (s = t; *s && n < 511; s++) if (!IsOwn(*s)) to[n++] = *s; to[n] = 0; return to;
}
static const wchar_t* Swap(const wchar_t* t) { if (!t) return t; if (!Wanted()) { __try { return Bare(t); } __except (EXCEPTION_EXECUTE_HANDLER) { return t; } } __try { return Write(t); } __except (EXCEPTION_EXECUTE_HANDLER) { return t; } }
static void* Draw(void* w, void* box, const wchar_t* t) { return ((void* (*)(void*, void*, const wchar_t*))(g_exe + RVA_DRAW))(w, box, Swap(t)); }
static void* Box(void* w, void* out, const wchar_t* t, float size, float scale) { return ((void* (*)(void*, void*, const wchar_t*, float, float))(g_exe + RVA_BOX))(w, out, Swap(t), size, scale); }
static void* Width(void* w, void* out, const wchar_t* t) { return ((void* (*)(void*, void*, const wchar_t*))(g_exe + RVA_WIDTH))(w, out, Swap(t)); }

static const struct { U64 at, to; void* ours; } PLACES[9] = { { 0xB67AA4, RVA_DRAW, (void*)&Draw }, { 0xB67B69, RVA_DRAW, (void*)&Draw }, { 0xB6E34A, RVA_DRAW, (void*)&Draw }, { 0xB6E496, RVA_BOX, (void*)&Box },
    { 0xB67964, RVA_WIDTH, (void*)&Width }, { 0xB67E48, RVA_WIDTH, (void*)&Width }, { 0xB67FC1, RVA_WIDTH, (void*)&Width }, { 0xB680F3, RVA_WIDTH, (void*)&Width }, { 0xB6E5A2, RVA_WIDTH, (void*)&Width } };
static Hooks::Patch g_patch[9] = {};
void Install(U64 exe, void (*log)(const char*, ...)) {
    g_exe = exe; Say = log; const bool here = Keycaps::Install(exe);      // the early DLL is in front of the loader already, if it is there
    __try { g_canRead = !memcmp((void*)(exe + RVA_TEXT), TEXT_IS, sizeof TEXT_IS); } __except (EXCEPTION_EXECUTE_HANDLER) { g_canRead = false; }
    BYTE* const room = Hooks::RoomNear(exe + PLACES[0].at); int n = 0; for (int i = 0; i < 9 && room; i++) n += Hooks::PutCall(g_patch[i], exe + PLACES[i].at, exe + PLACES[i].to, PLACES[i].ours, room + 16 * i);
    g_hooked = n == 9; if (!g_hooked) for (auto& p : g_patch) Hooks::Take(p);          // measured one way and drawn another would be worse than none
    if (Say) Say("prompts: text %s (%d of 9 places), fonts %s, names %s", g_hooked ? "hooked" : "NOT where expected", n, here ? "from here on" : "by the early DLL", g_canRead ? "ready" : "NOT found");
}
static Keycaps::Count Fonts() {
    Keycaps::Count c = Keycaps::Made(); static Keycaps::Count (*early)() = nullptr; static bool looked = false;
    if (!looked) { looked = true; if (const HMODULE m = GetModuleHandleA("DS2ConfiguratorEarly.dll")) early = (Keycaps::Count (*)())GetProcAddress(m, "DS2ConfiguratorEarly_Keys"); }
    if (early) { const Keycaps::Count e = early(); c.fonts += e.fonts; c.made += e.made; if (e.why && *e.why) c.why = e.why; } return c;
}
void Poll() {
    if (!g_hooked) return; static long fonts = -1, made = -1; const Keycaps::Count c = Fonts(); g_fonts = c.fonts > 0 && c.made == c.fonts;
    if (c.fonts != fonts || c.made != made) { fonts = c.fonts; made = c.made; if (Say) Say("prompts: %ld fonts loaded, %ld with keys%s%s", fonts, made, c.made == c.fonts ? "" : ", so the prompts stay the controller's: ", c.made == c.fonts ? "" : c.why); }
    static bool first = false, learned = false; if (!first && g_swapped) { first = true; if (Say) Say("prompts: the first one with keys was drawn, %d bindings", g_binds); }
    if (!learned && g_learned) { learned = true; if (Say) Say("prompts: %d lines are of the world", (int)(g_world.size() + g_begins.size())); }
    static LONG was = 0; static ULONGLONG at = 0; const LONG now = g_switches; if (now != was && GetTickCount64() - at > 2000) { at = GetTickCount64(); was = now; if (Say) Say("prompts: he uses the %s now (%ld changes)", g_keyboard ? "keyboard and mouse" : "controller", now); }
}
void Remove() { for (auto& p : g_patch) Hooks::Take(p); }
}
