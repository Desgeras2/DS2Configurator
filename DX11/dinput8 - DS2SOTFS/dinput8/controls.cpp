// A KICK, HOTKEYS, AND KEYBOARD CONTROLS.
//
// Nothing here plays an animation or changes the inventory. The keys go in where
// the game's own buttons do, and the game does the rest: stamina, sounds, the HUD,
// what is allowed when.
//
//     364E40   (pad, device, map)   reads the buttons; not called while the game
//              takes no input
//         pad + 0x010  device buttons that are off now
//         pad + 0x128  buttons pressed this frame; 12 next spell, 13 next item
//     manipulator (player + 0xE8, + 0x18)
//         + 0x20  the pad        + 0xC4  how long a queued action waits, seconds
//         + 0xC0  an action waiting to be allowed: 1 a left hand's light attack,
//                 2 the right hand's
//     396680   (attacks, hand, press) says which attack a button means right now.
//              Pushing the stick and attacking makes it 0x10, the guard break, or
//              0x11 with both hands. The kick key asks for exactly those.
//     1B27C0, 1B2870   (bag) next item, next spell; the bag's own two bytes at
//              0x259EE and 0x259EF say which one it is now
//     503620   (file, id) the text of an id; file 8 is the names of items and spells
//
// THE KEY BINDINGS. [[exe + 0x16751F8] + 0x60] leads to them: [+8] has the list at
// +0x60 and how many at +0x68, each one an action, a key and a modifier. A key is
// its scan code + 0x45, below that the mouse: 0 left, 1 right, 6 wheel up, 7 wheel
// down, 0xB and 0xC a double click of either, 0xD nothing.
//     B084F0   (bindings, list, count) puts a list in force. The game's own Key
//              Bindings screen ends with this call, and what is in force is what
//              the game saves with its other settings
//     B08660   (input, time) reads every device, once a frame
//     B09B5B   in it, for each device: rbx + 8 has the actions held, a bit each
//
// THE START MENU. A5DD0 is its update; + 0x60 of it is the screen opened from it.
#include <windows.h>
#include <cmath>
#include <cstdio>
#include "controls.h"
#include "firstperson.h"
#include "hook.h"
#include "hud.h"
#include "prompts.h"
#include "settings.h"

namespace Controls {
typedef unsigned long long U64;
static U64 g_exe = 0;
static void (*Say)(const char*, ...) = nullptr;

static const BYTE PAD_IS[15]   = { 0x48,0x89,0x5C,0x24,0x08,0x48,0x89,0x74,0x24,0x10,0x57,0x48,0x83,0xEC,0x40 };
static const BYTE KIND_IS[16]  = { 0x48,0x89,0x5C,0x24,0x20,0x55,0x57,0x41,0x56,0x48,0x8B,0xEC,0x48,0x83,0xEC,0x40 };
static const BYTE ITEM_IS[16]  = { 0x40,0x53,0x48,0x83,0xEC,0x20,0x80,0xB9,0xEE,0x59,0x02,0x00,0xFF,0x48,0x8B,0xD9 };
static const BYTE SPELL_IS[16] = { 0x40,0x53,0x48,0x83,0xEC,0x30,0x0F,0xB6,0x81,0xEF,0x59,0x02,0x00,0x48,0x8B,0xD9 };
static const BYTE INPUT_IS[15] = { 0x4C,0x8B,0xDC,0x48,0x81,0xEC,0xF8,0x00,0x00,0x00,0x45,0x0F,0x29,0x4B,0x88 };
static const BYTE HELD_IS[18]  = { 0x48,0x89,0x83,0x00,0x01,0x00,0x00,0x48,0x8B,0x43,0x28,0x48,0x89,0x83,0x20,0x01,0x00,0x00 };
static const BYTE BIND_IS[15]  = { 0x48,0x89,0x5C,0x24,0x08,0x48,0x89,0x74,0x24,0x10,0x57,0x48,0x83,0xEC,0x20 };
static const BYTE TEXT_IS[16]  = { 0x48,0x89,0x6C,0x24,0x18,0x48,0x89,0x74,0x24,0x20,0x41,0x56,0x48,0x83,0xEC,0x20 };
static const BYTE DEFAULTS_IS[16] = { 0x48,0x89,0x54,0x24,0x10,0x48,0x89,0x4C,0x24,0x08,0x55,0x53,0x56,0x57,0x41,0x55 };
static const BYTE HEAP_IS[16] = { 0x48,0x83,0xEC,0x28,0xE8,0xC7,0x0D,0x00,0x00,0x48,0x83,0xC0,0x28,0x48,0x83,0xC4 };
static const BYTE GAME_IS[16] = { 0x48,0x8B,0x02,0x48,0x89,0x01,0x48,0x8B,0x42,0x08,0x48,0x89,0x41,0x08,0x48,0x8B };
static const BYTE SENSE_IS[16] = { 0x48,0x8B,0x02,0x48,0x89,0x41,0x14,0x48,0x8B,0x42,0x08,0x48,0x89,0x41,0x1C,0x8B };
static const U64 RVA_INPUT = 0xB08660, RVA_HELD = 0xB09B5B, RVA_BIND = 0xB084F0, RVA_BINDINGS = 0x16751F8, RVA_TEXT = 0x503620, RVA_DEFAULTS = 0x2EC290, RVA_HEAP = 0x833DC0, RVA_SETSENSE = 0x19D870, RVA_SETGAME = 0x19D7D0;
static const U64 RVA_TOP_SLOT = 0x10B6808, RVA_TOP = 0xA5DD0, RVA_BAG = 0x10C4408;
static const U64 RVA_PAD = 0x364E49;            // behind its test for no device
static const U64 RVA_KIND = 0x396680, RVA_ITEM = 0x1B27C0, RVA_SPELL = 0x1B2870;
static const U64 RVA_SINGLETON = 0x16148F0, RVA_STANCE = 0x34E6F0, RVA_ATTACKS = 0x1F9CA0, RVA_HAS = 0x397530, RVA_PARAM = 0x358E20;
enum { BUTTON_SPELL = 12, BUTTON_ITEM = 13, ITEM_NOW = 0x259EE, SPELL_NOW = 0x259EF, SPELL_COUNT = 0x259EC, ITEMS = 10, SPELLS = 14 };

typedef void (*PadFn)(BYTE*, void*, const int*);
typedef int (*KindFn)(void**, int, int);
typedef BYTE (*NextFn)(BYTE*);
static PadFn g_pad = nullptr; static KindFn g_kind = nullptr; static NextFn g_nextItem = nullptr, g_nextSpell = nullptr;
static Hooks::Patch g_patch[8] = {};
static bool g_canKick = false, g_canItem = false, g_canSpell = false;
static volatile LONG g_kickKeys = 0, g_kicks = 0, g_noKick = 0, g_items = 0, g_spells = 0, g_hotkeys = 0, g_absent = 0;
static int  g_kick = 0;                         // 1: this frame's, 2: waiting in the queue
static int  g_wantItem = 0, g_wantSpell = 0;    // "next" is to end at this one,
static int  g_itemFor = 0, g_spellFor = 0;      // for this many frames more

static BYTE* Player() { BYTE* s = *(BYTE**)(g_exe + RVA_SINGLETON); return s ? *(BYTE**)(s + 0xD0) : nullptr; }

// Pressed just now, in the game's window and not in one of ours.
static int g_down[1 + HOTKEYS] = {};
static bool Tapped(int i, int vk, bool listen) {
    const bool down = vk > 0 && (GetAsyncKeyState(vk) & 0x8000) != 0, was = g_down[i] != 0;
    g_down[i] = down;
    return down && !was && listen;
}

static int Stance(BYTE* player) { BYTE* s = ((BYTE* (*)(void*))(g_exe + RVA_STANCE))(player); return s ? *(int*)(s + 0x10) : 0; }

static float QueueTime() {
    BYTE* s = *(BYTE**)(g_exe + RVA_SINGLETON); void* p = s ? *(void**)(s + 0x18) : nullptr;
    const float* v = p ? ((const float* (*)(void*))(g_exe + RVA_PARAM))(p) : nullptr;
    const float t = v ? v[0x64 / 4] : 0; return t > 0.05f && t < 2.0f ? t : 0.4f;
}

// ---- what he carries ready --------------------------------------------------------
static BYTE* g_bagSeen = nullptr;
static BYTE* Bag() {
    __try {
        BYTE* p = *(BYTE**)(g_exe + RVA_SINGLETON); p = p ? *(BYTE**)(p + 0xA8) : nullptr;
        for (int i = 0; i < 3 && p; ++i) p = *(BYTE**)(p + 0x10);
        if (p && *(U64*)p == g_exe + RVA_BAG) return p;
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return g_bagSeen;
}
static void** ItemsOf(BYTE* bag)  { return (*(void** (***)(void*, int))bag)[9](bag, 4); }
static void** SpellsOf(BYTE* bag) { return (*(void** (***)(void*, int))bag)[9](bag, 5); }
static int IdOf(void* thing) { return thing ? *(int*)((BYTE*)thing + 0x14) : 0; }
static int SpellSlots(BYTE* bag) { const int n = bag[SPELL_COUNT]; return n > SPELLS ? 0 : n; }

static SRWLOCK g_nameLock = SRWLOCK_INIT;
static Choice g_choice[ITEMS + SPELLS]; static int g_choiceN = 0;
static struct { int id; char name[56]; } g_hotName[HOTKEYS];
static bool g_canName = false;

static void NameOf(int id, char* out, int size) {
    out[0] = 0;
    __try {
        const wchar_t* w = g_canName ? ((const wchar_t* (*)(int, int))(g_exe + RVA_TEXT))(8, id) : nullptr;
        int n = 0; for (; w && w[n] && n < size - 1; ++n) out[n] = w[n] < 127 ? (char)w[n] : w[n] == 0x2019 ? '\'' : '?';
        out[n] = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { out[0] = 0; }
    if (!out[0]) _snprintf_s(out, size, _TRUNCATE, "No. %d", id);
}
static void LookIn() {                          // on the game's thread, now and then
    static ULONGLONG at = 0; const ULONGLONG now = GetTickCount64(); if (now - at < 500) return; at = now;
    static Choice c[ITEMS + SPELLS]; int n = 0;
    __try {
        BYTE* bag = Bag(); if (!bag) return;
        auto add = [&](void** list, int slots, bool spell) {
            for (int i = 0; list && i < slots; ++i) {
                const int id = IdOf(list[i]); bool had = id == 0; for (int k = 0; k < n; ++k) had |= c[k].id == id;
                if (!had) { c[n].id = id; c[n].spell = spell; NameOf(id, c[n].name, sizeof c[n].name); ++n; }
            }
        };
        add(SpellsOf(bag), SpellSlots(bag), true); add(ItemsOf(bag), ITEMS, false);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return; }
    static bool said = false; if (!said && n && Say) { said = true; Say("hotkeys: %d spells and items ready, the first is %s", n, c[0].name); }
    AcquireSRWLockExclusive(&g_nameLock);
    memcpy(g_choice, c, sizeof c); g_choiceN = n;
    for (int i = 0; i < HOTKEYS; ++i) if (hotkeyItem[i] && g_hotName[i].id != hotkeyItem[i]) { g_hotName[i].id = hotkeyItem[i]; NameOf(hotkeyItem[i], g_hotName[i].name, sizeof g_hotName[i].name); }
    ReleaseSRWLockExclusive(&g_nameLock);
}
int Choices(Choice* out, int most) {
    AcquireSRWLockShared(&g_nameLock); const int n = g_choiceN < most ? g_choiceN : most; memcpy(out, g_choice, n * sizeof(Choice)); ReleaseSRWLockShared(&g_nameLock); return n;
}
void HotkeyName(int i, char* out, int size) {
    out[0] = 0; if (i < 0 || i >= HOTKEYS || !hotkeyItem[i]) return;
    AcquireSRWLockShared(&g_nameLock);
    if (g_hotName[i].id == hotkeyItem[i]) strncpy_s(out, size, g_hotName[i].name, _TRUNCATE);
    else for (int k = 0; k < g_choiceN; ++k) if (g_choice[k].id == hotkeyItem[i]) strncpy_s(out, size, g_choice[k].name, _TRUNCATE);
    ReleaseSRWLockShared(&g_nameLock);
}
// 1: a quick item, 2: a spell, 0: neither, -1: the one he already has out.
static int Where(int id) {
    BYTE* bag = Bag(); if (!bag) return 0;
    void** list = SpellsOf(bag); const int n = SpellSlots(bag), spell = (signed char)bag[SPELL_NOW], item = (signed char)bag[ITEM_NOW];
    if (list && spell >= 0 && spell < n && IdOf(list[spell]) == id) return -1;
    for (int i = 0; list && i < n; ++i) if (IdOf(list[i]) == id) return 2;
    list = ItemsOf(bag);
    if (list && item >= 0 && item < ITEMS && IdOf(list[item]) == id) return -1;
    for (int i = 0; list && i < ITEMS; ++i) if (IdOf(list[i]) == id) return 1;
    return 0;
}

// ---- when to ask --------------------------------------------------------------------
static volatile ULONGLONG g_playAt = 0; static volatile bool g_calm = false;
static void Calm(BYTE* player, bool busy) {
    static ULONGLONG since = 0, still = 0; static float was[3] = {}; const ULONGLONG now = GetTickCount64();
    if (now - g_playAt > 1000) since = still = now;         // just came into the world, or out of a menu
    __declspec(align(16)) float buf[16] = {}; const float* m = (*(float* (***)(void*, float*))player)[0x138 / 8](player, buf); if (!m) m = buf;
    const float dx = m[12] - was[0], dy = m[13] - was[1], dz = m[14] - was[2]; was[0] = m[12]; was[1] = m[13]; was[2] = m[14];
    if (busy || dx * dx + dy * dy + dz * dz > 1e-5f) still = now;
    g_calm = now - since > 6000 && now - still > 2000; g_playAt = now;
}
bool AskNow() { return keyboardPreset == 0 && g_calm && GetTickCount64() - g_playAt < 300; }

static void Keys(BYTE* pad, const int* map) {
    BYTE* const player = Player();
    BYTE* const input = player ? *(BYTE**)(player + 0xE8) : nullptr;
    BYTE* const hand = input ? *(BYTE**)(input + 0x18) : nullptr;
    if (!hand || *(BYTE**)(hand + 0x20) != pad) return;
    { const BYTE* const c = *(BYTE**)(player + 0xB8); if (c && c[0x4CB] != 1) Prompts::Playing(); }      // with a menu open the pad is still read, and the buttons mean what they do in menus
    int& queued = *(int*)(hand + 0xC0);
    DWORD& pressed = *(DWORD*)(pad + 0x128);
    if (g_itemFor && !--g_itemFor) g_wantItem = 0;
    if (g_spellFor && !--g_spellFor) g_wantSpell = 0;
    // A kick is over once its place in the queue is; an attack of his own takes that place.
    if (g_kick && ((queued != 1 && queued != 2) || (pressed & 0xF))) g_kick = 0;

    DWORD whose = 0; const HWND front = GetForegroundWindow(); if (front) GetWindowThreadProcessId(front, &whose);
    const BYTE* chr = *(BYTE**)(player + 0xB8);
    const bool playing = chr && chr[0x4CB] != 1, listen = whose == GetCurrentProcessId() && !MenuTakesKeys() && playing;
    LookIn(); if (keyboardPreset == 0) Calm(player, !playing || pressed);
    const U64 off = *(U64*)(pad + 0x10);
    auto on = [&](int button) { return !((off >> (map[button] & 63)) & 1); };

    if (Tapped(0, kickKey, listen) && g_canKick) {
        // The hand with the weapon: the right one, or the left when both hold the left one's.
        const int left = Stance(player) == 2;
        if (on(left)) { queued = left ? 1 : 2; *(float*)(hand + 0xC4) = QueueTime(); g_kick = 1; InterlockedIncrement(&g_kickKeys); }
    }
    for (int i = 0; i < HOTKEYS; ++i) {
        if (!Tapped(1 + i, hotkey[i], listen) || !hotkeyItem[i]) continue;
        InterlockedIncrement(&g_hotkeys);
        const int where = Where(hotkeyItem[i]);
        if (where == 1 && g_canItem && on(BUTTON_ITEM)) { pressed |= 1u << BUTTON_ITEM; g_wantItem = hotkeyItem[i]; g_itemFor = 3; }
        else if (where == 2 && g_canSpell && on(BUTTON_SPELL)) { pressed |= 1u << BUTTON_SPELL; g_wantSpell = hotkeyItem[i]; g_spellFor = 3; }
        else if (!where) InterlockedIncrement(&g_absent);
    }
}
static void Pad(BYTE* pad, void* device, const int* map) {
    g_pad(pad, device, map);
    __try { if (map) Keys(pad, map); } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// Which attack the queued press is: the guard break, whatever the stick and his
// speed say. In the air, in a roll, or with a weapon that has none: no attack.
static int KickKind(void** attacks, int hand, int kind) {
    BYTE* const player = Player();
    if (!player || *attacks != player) return kind;
    if (!kind) return 0;                        // not allowed yet: it stays in the queue
    if (kind == 0x10 || kind == 0x11) return kind;
    if (kind == 6 || kind == 8 || kind == 10) return 0;
    __declspec(align(16)) BYTE of[64] = {};
    ((void* (*)(void*, void*, int))(g_exe + RVA_ATTACKS))(of, player, hand);
    void* const list = *(void**)(of + 8); const int slot = *(signed char*)(of + 0x19), stance = Stance(player);
    auto has = [&](int k) { return list && ((int (*)(void*, BYTE, int))(g_exe + RVA_HAS))(list, (BYTE)k, slot) != 1; };
    return (stance == 2 || stance == 3) && has(0x11) ? 0x11 : has(0x10) ? 0x10 : 0;
}
static int Kind(void** attacks, int hand, int press) {
    int kind = g_kind(attacks, hand, press);
    if (g_kick && press == 1) {
        const int was = kind;
        __try { kind = KickKind(attacks, hand, was); } __except (EXCEPTION_EXECUTE_HANDLER) { kind = 0; }
        if (kind) InterlockedIncrement(&g_kicks); else if (was) InterlockedIncrement(&g_noKick);
    }
    return kind;
}

// The game only knows "next", which goes on from the slot it is told he is at. So
// it is told the slot before the one he should get.
static void AimItem(BYTE* bag, int id) {
    void** const list = ItemsOf(bag); if (!list || (signed char)bag[ITEM_NOW] < 0) return;
    for (int i = 0; i < ITEMS; ++i) if (IdOf(list[i]) == id) { bag[ITEM_NOW] = (BYTE)((i + ITEMS - 1) % ITEMS); return; }
}
static void AimSpell(BYTE* bag, int id) {
    void** const list = SpellsOf(bag); const int n = SpellSlots(bag), now = (signed char)bag[SPELL_NOW]; if (!list || n < 2 || now < 0) return;
    for (int i = 0; i < n; ++i) {
        if (IdOf(list[i]) != id) continue;
        // the first of several of the same: "next" steps over those
        int at = i; for (int k = 0; k < n; ++k) { const int before = (at + n - 1) % n; if (IdOf(list[before]) != id) break; at = before; }
        bag[SPELL_NOW] = (BYTE)((at + n - 1) % n); return;
    }
}
static BYTE NextItem(BYTE* bag) {
    g_bagSeen = bag; const int id = g_wantItem; g_wantItem = 0;
    if (id) { __try { AimItem(bag, id); } __except (EXCEPTION_EXECUTE_HANDLER) {} InterlockedIncrement(&g_items); }
    return g_nextItem(bag);
}
static BYTE NextSpell(BYTE* bag) {
    g_bagSeen = bag; const int id = g_wantSpell; g_wantSpell = 0;
    if (id) { __try { AimSpell(bag, id); } __except (EXCEPTION_EXECUTE_HANDLER) {} InterlockedIncrement(&g_spells); }
    return g_nextSpell(bag);
}

// ---- the key bindings ----------------------------------------------------------------
struct Bind { int action, key, with; };
enum { NOTHING = 0xD, KEYBOARD = 0x46, MOST = 0x40, SHIFT = 0x2A, CTRL = 0x2B, CLICK_LEFT = 0, CLICK_RIGHT = 1, WHEEL_UP = 6, WHEEL_DOWN = 7,
       K_TAB = 0x54, K_Q = 0x55, K_E = 0x57, K_R = 0x58, K_ENTER = 0x61, K_F = 0x66, K_SHIFT = 0x6F, K_C = 0x73, K_N = 0x76, K_ALT = 0x7D, K_SPACE = 0x7E,
       A_LEFT_LIGHT = 6, A_RIGHT_LIGHT = 7, A_LEFT_HEAVY = 8, A_RIGHT_HEAVY = 9,
       A_LEFT = 2, A_RIGHT = 3, A_START = 4, A_JUMP = 0xA, A_INTERACT = 0xC, A_ROLL = 0xD, A_USE = 0xE, A_TWO_HANDS = 0xF, A_CONFIRM = 0x10, A_CANCEL = 0x11, A_MENU_USE = 0x27, A_WALK = 0x29 };
static bool InMenus(int action) { return action == 0x10 || action == 0x11 || (action >= 0x21 && action <= 0x28); }

// One mouse button or wheel step for an action, alone or with a key held. The game
// has one mouse entry for each action, so the action's old one is written over.
static int Mouse(Bind* b, int n, int action, int key, int with) {
    int at = -1; for (int i = 0; i < n; ++i) if (b[i].key == key && b[i].with == with && !InMenus(b[i].action)) { b[i].key = NOTHING; b[i].with = 0; }
    for (int i = 0; i < n && at < 0; ++i) if (b[i].action == action && b[i].key < KEYBOARD) at = i;
    if (at < 0) { if (n >= MOST) return n; at = n++; }
    b[at] = { action, key, with }; return n;
}
// The left button is the right hand's and the right button the left hand's; with
// Ctrl held the same button is the heavy attack, so no double click means one.
static int Attacks(Bind* b, int n) {
    n = Mouse(b, n, A_RIGHT_LIGHT, CLICK_LEFT, 0); n = Mouse(b, n, A_LEFT_LIGHT, CLICK_RIGHT, 0);
    n = Mouse(b, n, A_RIGHT_HEAVY, CLICK_LEFT, CTRL); return Mouse(b, n, A_LEFT_HEAVY, CLICK_RIGHT, CTRL);
}

// E says yes to a message, a pickup and a choice, as it does to what stands before
// him; the key that did (Enter) goes on doing it. The game has them on one key too.
// What E did in the menus (Remove, in the equipment) goes to R.
static int Confirm(Bind* b, int n) {
    auto clear = [&](int key, int but) { for (int i = 0; i < n; ++i) if (b[i].key == key && !b[i].with && b[i].action != but && InMenus(b[i].action)) b[i].key = NOTHING; };
    auto find = [&](int action, int key) { for (int i = 0; i < n; ++i) if (b[i].action == action && !b[i].with && (key ? b[i].key == key : b[i].key >= KEYBOARD || b[i].key == NOTHING)) return i; return -1; };
    if (find(A_MENU_USE, K_R) < 0) { clear(K_R, A_MENU_USE); int at = find(A_MENU_USE, 0); if (at < 0 && n < MOST) at = n++; if (at >= 0) b[at] = { A_MENU_USE, K_R, 0 }; }
    clear(K_E, A_CONFIRM); if (find(A_CONFIRM, K_E) >= 0) return n;
    int at = find(A_CONFIRM, 0), also = at >= 0 && b[at].key >= KEYBOARD ? b[at].key : K_ENTER; if (at < 0) { if (n >= MOST) return n; at = n++; }
    b[at] = { A_CONFIRM, K_E, 0 };
    bool taken = false; for (int i = 0; i < n; ++i) taken |= b[i].key == also && !b[i].with && InMenus(b[i].action);
    if (!taken && n < MOST) b[n++] = { A_CONFIRM, also, 0 };
    return n;
}

// The recommended controls, written into a copy of his own: what is not named here
// stays as he has it, and a key that is needed is taken from what had it.
static int Recommend(Bind* b, int n) {
    auto free = [&](int key, bool menus) { for (int i = 0; i < n; ++i) if (b[i].key == key && !b[i].with && InMenus(b[i].action) == menus) b[i].key = NOTHING; };
    auto set = [&](int action, int key) {
        free(key, InMenus(action)); int at = -1;
        for (int i = 0; i < n && at < 0; ++i) if (b[i].action == action && b[i].key >= KEYBOARD) at = i;
        for (int i = 0; i < n && at < 0; ++i) if (b[i].action == action && b[i].key == NOTHING) at = i;
        if (at < 0) { if (n >= MOST) return; at = n++; }
        b[at] = { action, key, 0 };
    };
    // Shift is a key of its own now: what the mouse did with it held goes.
    for (int i = 0; i < n; ++i) if (b[i].with == SHIFT && b[i].key < KEYBOARD && (b[i].action == A_INTERACT || b[i].action == A_USE || b[i].action == A_JUMP)) { b[i].key = NOTHING; b[i].with = 0; }
    set(A_TWO_HANDS, K_ALT); set(A_WALK, K_N); set(A_INTERACT, K_E); set(A_USE, K_C); set(A_JUMP, K_SPACE); set(A_ROLL, K_SHIFT); set(A_CANCEL, K_Q); n = Confirm(b, n);
    free(K_F, false); free(K_TAB, false);
    n = Mouse(b, n, A_RIGHT, WHEEL_UP, CTRL); n = Mouse(b, n, A_LEFT, WHEEL_DOWN, CTRL);
    return Attacks(b, n);
}
static int HashOf(const Bind* b, int n) { DWORD h = 2166136261u; for (int i = 0; i < n * (int)sizeof(Bind); ++i) h = (h ^ ((const BYTE*)b)[i]) * 16777619u; h &= 0xFFFFFF; return h ? (int)h : 1; }

// 2: with the attacks. 3: E confirms, and the mouse sensitivity. 4: R removes in the menus, and Auto-Target is off.
enum { VERSION = 4 };
static void Current() { if (keyboardVersion != VERSION) { keyboardVersion = VERSION; SettingChanged("Keyboard Version"); } if (!doubleClickFix) { doubleClickFix = true; SettingChanged("Double Click Fix"); } }

static bool g_canBind = false, g_canReset = false, g_canSense = false, g_canTarget = false; static volatile LONG g_apply = 0, g_bound = 0;
static BYTE* Bindings() { BYTE* g = *(BYTE**)(g_exe + RVA_BINDINGS); BYTE** p = g ? *(BYTE***)(g + 0x60) : nullptr; return p ? *p : nullptr; }
static bool ReadBinds(BYTE* o, Bind* b, int* n) {
    BYTE* const has = o ? *(BYTE**)(o + 8) : nullptr; const Bind* list = has ? *(Bind**)(has + 0x60) : nullptr; *n = has ? *(int*)(has + 0x68) : 0;
    if (!list || *n < 20 || *n > MOST) return false;
    for (int i = 0; i < *n; ++i) { b[i] = list[i]; if ((unsigned)b[i].action > 0x30) return false; }
    return true;
}
static void PutBinds(BYTE* o, const Bind* b, int n) { ((void (*)(BYTE*, const Bind*, int))(g_exe + RVA_BIND))(o, b, n); InterlockedIncrement(&g_bound); }

// The game's own set, from where its Key Bindings screen takes it for a reset.
static int g_defaults = 0; static Bind g_default[MOST];
static void ReadDefaults() {
    static int tries = 0; if (g_defaults || !g_canReset || tries >= 3) return; ++tries;
    BYTE* const g = *(BYTE**)(g_exe + RVA_BINDINGS); if (!g) return;
    void** const of = *(void***)g; if (of[0x100 / 8] != (void*)(g_exe + RVA_DEFAULTS)) return;
    void* const heap = ((void* (*)())(g_exe + RVA_HEAP))(); if (!heap) return;
    void** const can = *(void***)heap; DWORD room = 0; const DWORD* const what = ((const DWORD* (*)(void*, DWORD*, int))can[0x18 / 8])(heap, &room, 0); if (!what || !(*what >> 5 & 1)) return;
    struct { Bind *first, *last, *end; void* heap; } list = { nullptr, nullptr, nullptr, heap };
    ((void (*)(BYTE*, void*))of[0x100 / 8])(g, &list);
    const int n = list.first ? (int)(list.last - list.first) : 0; if (n >= 20 && n <= MOST) { memcpy(g_default, list.first, n * sizeof(Bind)); g_defaults = n; }
    if (list.first) ((void (*)(void*, void*))can[0x68 / 8])(heap, list.first);
}
static bool IsDefault(const Bind* b, int n) { return g_defaults && n == g_defaults && !memcmp(b, g_default, n * sizeof(Bind)); }
static bool Has(const Bind* b, int n, int action, int key) { for (int i = 0; i < n; ++i) if (b[i].action == action && b[i].key == key && !b[i].with) return true; return false; }
static bool Ours(const Bind* b, int n) { return Has(b, n, A_TWO_HANDS, K_ALT) && Has(b, n, A_WALK, K_N) && Has(b, n, A_INTERACT, K_E) && Has(b, n, A_USE, K_C) && Has(b, n, A_JUMP, K_SPACE) && Has(b, n, A_ROLL, K_SHIFT) && Has(b, n, A_CANCEL, K_Q); }

// The mouse sensitivity: 0 to 100 in the save's settings, 50 in a new one, ten a step
// in the game's own menu. It is set by the game's own setter for that block.
enum { SENSE = 0x14, SENSE_NEW = 50 };
static BYTE* Options() { BYTE* s = *(BYTE**)(g_exe + RVA_SINGLETON); s = s ? *(BYTE**)(s + 0xA8) : nullptr; return s ? *(BYTE**)(s + 0xC8) : nullptr; }
static void SetSense(int v) {
    BYTE* const o = Options(); if (!g_canSense || !o || v < 0 || v > 100 || o[SENSE] > 100 || o[SENSE] == v) return;
    BYTE block[0x14]; memcpy(block, o + SENSE, sizeof block); const int was = block[0]; block[0] = (BYTE)v;
    ((void (*)(BYTE*, const BYTE*))(g_exe + RVA_SETSENSE))(o, block); if (Say) Say("keyboard: mouse sensitivity %d, was %d", o[SENSE], was);
}

// "Auto-Target" of the Game Settings: an attack at close range turns to an enemy by
// itself. Its byte is read by what turns him to a target (30F430).
enum { TARGET = 8 };
static void NoTarget() {
    BYTE* const o = Options(); if (!g_canTarget || !o || o[TARGET] != 1) return;
    BYTE block[0x10]; memcpy(block, o, sizeof block); block[TARGET] = 0;
    ((void (*)(BYTE*, const BYTE*))(g_exe + RVA_SETGAME))(o, block); if (Say) Say("keyboard: auto-target is %s", o[TARGET] ? "still on" : "off");
}

// The controls belong to a save. So with the recommended ones on, each save that
// still has the game's own set gets them as it is loaded: a new character, a new
// campaign. A set of his own is never written over. In the middle of play nothing
// is touched: the game's Key Bindings screen is his.
static void Apply() {
    static ULONGLONG at = 0, met = 0; static int sense = -1, tries = 0; static bool ours = false, reset = false; const ULONGLONG now = GetTickCount64();
    const bool asked = InterlockedExchange(&g_apply, 0) != 0;
    if (!asked && (keyboardPreset != 1 || now - at < 500)) return;
    at = now; BYTE* const o = Bindings(); Bind b[MOST]; int n = 0;
    if (!g_canBind || !ReadBinds(o, b, &n)) { if (asked) InterlockedExchange(&g_apply, 1); return; }
    const int was = HashOf(b, n);
    if (asked) {
        n = Recommend(b, n); PutBinds(o, b, n); reset = false; ours = true; tries = 0;
        keyboardBefore = HashOf(b, n) == was ? 0 : was; SettingChanged("Keyboard Before"); Current();
        if (keyboardSense != SENSE_BEST) { keyboardSense = SENSE_BEST; SettingChanged("Keyboard Sensitivity"); } SetSense(keyboardSense); NoTarget(); sense = -1;
        if (Say) Say("keyboard: recommended controls in force, %d bindings", n);
        return;
    }
    ReadDefaults(); const bool own = IsDefault(b, n);
    if (!Player()) met = 0; else if (!met) met = now;
    if (met && now - met > 3000) {                       // he plays
        if (own && ours) { reset = true; if (Say) Say("keyboard: he reset the key bindings, they stay that way"); }
        ours = !own;
        if (keyboardBefore && was != keyboardBefore && now - met > 5000) { keyboardBefore = 0; SettingChanged("Keyboard Before"); }      // the game kept them
        const BYTE* const s = Options(); const int v = g_canSense && s && s[SENSE] <= 100 ? s[SENSE] : -1;
        if (sense >= 0 && v >= 0 && v != sense && v != keyboardSense) { keyboardSense = v; SettingChanged("Keyboard Sensitivity"); }      // what he chose is what a new save gets
        sense = v; return;
    }
    sense = -1; const char* what = nullptr;
    if (own ? !reset : keyboardBefore && was == keyboardBefore) {
        if (tries >= 5) return; ++tries;
        n = Recommend(b, n); what = own ? "a save with the game's own keys" : "the game had not kept them";
    } else {
        tries = 0;
        if (Ours(b, n) && (Has(b, n, A_MENU_USE, K_E) || Has(b, n, A_MENU_USE, K_C))) { if (keyboardVersion < 2) n = Attacks(b, n); n = Confirm(b, n); what = "R removes in the menus now"; }        // from before that was part of it
    }
    if (what) { PutBinds(o, b, n); NoTarget(); Current(); if (Say) Say("keyboard: recommended controls in force, %d bindings (%s)", n, what); }
    ours = !own || what;
    if (Ours(b, n)) { const BYTE* const s = Options(); if (s && s[SENSE] == SENSE_NEW) SetSense(keyboardSense); }
}
void UseRecommended() {
    keyboardPreset = 1; SettingChanged("Keyboard Preset"); InterlockedExchange(&g_apply, 1);
    for (int i = 0; i < HOTKEYS; ++i) if (hotkey[i] == 'F') { hotkey[i] = kickKey; char k[24]; sprintf_s(k, "Hotkey %d Key", i + 1); SettingChanged(k); }
    kickKey = 'F'; SettingChanged("Kick Key");
}
typedef U64 (*InputFn)(BYTE*, float);
static InputFn g_input = nullptr;
static U64 Input(BYTE* self, float dt) {
    const U64 r = g_input(self, dt);
    __try { Apply(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return r;
}

// ---- Tab and Esc ------------------------------------------------------------------------
typedef void (*TopFn)(BYTE*, float, void*);
static TopFn g_top = nullptr;
static ULONGLONG g_topAt = 0, g_wantEquipment = 0;      // the Start Menu's last update; until when Tab waits for it
static bool g_child = false, g_byTab = false; static int g_topSeen = 0;
static volatile LONG g_equipment = 0, g_backs = 0;

static void OpenEquipment(BYTE* top) {                  // as choosing the first entry does
    const U64 e = g_exe;
    ((void (*)(BYTE*))(e + 0x21C70))(top); ((void (*)(BYTE*, int))(e + 0xA6C30))(top, 0); ((void (*)(BYTE*))(e + 0xA6BB0))(top);
    BYTE* const at = ((BYTE* (*)(BYTE*))(e + 0xA66D0))(top);
    if (at && !(*(int (***)(BYTE*))at)[0x110 / 8](at)) ((void (*)(BYTE*, int))(e + 0xA6090))(top, 0);
}
static void Top(BYTE* self, float dt, void* input) {
    const ULONGLONG now = GetTickCount64();
    if (now - g_topAt > 300) { g_topSeen = 0; g_byTab = false; }
    g_topAt = now; ++g_topSeen;
    g_top(self, dt, input);
    __try {
        g_child = *(void**)(self + 0x60) != nullptr;
        if (g_wantEquipment && g_topSeen >= 2 && !g_child) {
            const bool wanted = now < g_wantEquipment; g_wantEquipment = 0;
            if (wanted) { OpenEquipment(self); g_child = *(void**)(self + 0x60) != nullptr; g_byTab = true; InterlockedIncrement(&g_equipment); }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { g_wantEquipment = 0; }
}

static int CodeOf(int vk) { const UINT s = MapVirtualKeyA(vk, MAPVK_VK_TO_VSC); return s && s < 0x80 ? (int)s + 0x45 : -1; }
static bool Down(int vk) { return vk > 0 && (GetAsyncKeyState(vk) & 0x8000) != 0; }

// The keyboard's and mouse's actions, held this frame.
static void Held(BYTE* pad) {
    if (*(int*)pad != 0) return;
    U64& bits = *(U64*)(pad + 8);
    static int esc = 0, steps = 0; static bool tabWas = false; static ULONGLONG start = 0, back = 0, wait = 0;       // esc: 1 a step back, 2 as the game has it
    const ULONGLONG now = GetTickCount64();
    BYTE* const player = Player(); DWORD whose = 0; const HWND front = GetForegroundWindow(); if (front) GetWindowThreadProcessId(front, &whose);
    if (!player || whose != GetCurrentProcessId() || MenuTakesKeys()) { esc = steps = 0; tabWas = false; start = back = 0; return; }
    const BYTE* chr = *(BYTE**)(player + 0xB8);
    const bool menu = now - g_topAt < 150, other = FirstPerson::GameView() == 8 || (chr && chr[0x4CB] == 1) || Hud::InCreatorsBox();      // in the creator itself Esc finishes, as its own help line says

    if (keyboardPreset == 1) {
        if (!Down(VK_ESCAPE)) esc = 0; else if (!esc) { esc = menu || other ? 1 : 2; if (esc == 1) InterlockedIncrement(&g_backs); }
        if (esc == 1) bits = (bits & ~(1ull << A_START)) | 1ull << A_CANCEL;
        const bool tab = Down(VK_TAB) && !Down(VK_MENU), tapped = tab && !tabWas; tabWas = tab;
        if (tapped && menu) { steps = g_child && g_byTab ? 2 : 1; back = 0; wait = now; }
        else if (tapped && !other && !Hud::InCreator() && g_top) { start = now + 60; g_wantEquipment = now + 2000; g_topSeen = 0; }
        if (now < start) bits |= 1ull << A_START;
        // One press of Cancel for each step out, each let go of before the next.
        if (steps && !back && now >= wait) back = now + 60;
        if (back) {
            if (now < back) bits |= 1ull << A_CANCEL;
            else { back = 0; --steps; wait = now + 120; }
        }
        if (steps && !menu) steps = 0;
    }
    if (menu || other) return;
    // A key of ours does only what it is ours for.
    const BYTE* const has = *(BYTE**)(pad + 0x1F8); if (!has) return;
    const Bind* list = *(Bind**)(has + 0x60); const int n = *(int*)(has + 0x68); if (!list || n < 0 || n > MOST) return;
    auto mute = [&](int vk) { if (!Down(vk)) return; const int code = CodeOf(vk); for (int i = 0; i < n; ++i) if (list[i].key == code && !InMenus(list[i].action) && list[i].action != A_START && (unsigned)list[i].action < 64) bits &= ~(1ull << list[i].action); };
    mute(kickKey); for (int i = 0; i < HOTKEYS; ++i) if (hotkeyItem[i]) mute(hotkey[i]);
}
static void HeldIn(BYTE* pad) { Prompts::Frame(pad); __try { Held(pad); } __except (EXCEPTION_EXECUTE_HANDLER) {} }

// In the middle of a function: everything it may still need is kept.
static bool PutHeld(BYTE* room, BYTE* st) {
    static const BYTE in[] = { 0x51,0x52,0x41,0x50,0x41,0x51,0x41,0x52,0x41,0x53,0x55, 0x48,0x89,0xE5, 0x48,0x83,0xE4,0xF0, 0x48,0x81,0xEC,0x80,0,0,0,      // push rcx rdx r8-r11 rbp; rbp = rsp; align; room
        0x0F,0x11,0x44,0x24,0x20, 0x0F,0x11,0x4C,0x24,0x30, 0x0F,0x11,0x54,0x24,0x40, 0x0F,0x11,0x5C,0x24,0x50, 0x0F,0x11,0x64,0x24,0x60, 0x0F,0x11,0x6C,0x24,0x70,       // xmm0-5
        0x48,0x89,0xD9, 0x48,0xB8 };                                                                                                                   // mov rcx,rbx; mov rax,HeldIn
    static const BYTE out[] = { 0xFF,0xD0, 0x0F,0x10,0x44,0x24,0x20, 0x0F,0x10,0x4C,0x24,0x30, 0x0F,0x10,0x54,0x24,0x40, 0x0F,0x10,0x5C,0x24,0x50, 0x0F,0x10,0x64,0x24,0x60, 0x0F,0x10,0x6C,0x24,0x70,
        0x48,0x89,0xEC, 0x5D,0x41,0x5B,0x41,0x5A,0x41,0x59,0x41,0x58,0x5A,0x59, 0x48,0x8B,0x43,0x08, 0xFF,0x25,0,0,0,0 };                               // back out; mov rax,[rbx+8]; on to what was there
    const U64 ours = (U64)&HeldIn, rest = (U64)room; BYTE* w = st;
    memcpy(w, in, sizeof in); w += sizeof in; memcpy(w, &ours, 8); w += 8; memcpy(w, out, sizeof out); w += sizeof out; memcpy(w, &rest, 8);
    void* back = nullptr; return Hooks::Put(g_patch[5], g_exe + RVA_HELD, HELD_IS, sizeof HELD_IS, st, room, &back);
}

// ---- a jump without a run-up ------------------------------------------------------------
// The game asks for a jump when its button is pressed and he runs fast enough, and he takes off with
// his speed, 6 m/s at the least. The player has that one jump: the network his body is played from has
// no other. Without the run-up it is the same jump, the same height, with the speed he has: straight up
// when he stands. Where one button is roll and jump, the run-up is what tells them apart: that stays.
static const BYTE JUMP_IS[15] = { 0x40,0x53,0x48,0x83,0xEC,0x20,0x8B,0x82,0x28,0x01,0x00,0x00,0x48,0x8B,0xD9 };
static const BYTE LEAP_IS[15] = { 0x48,0x89,0x5C,0x24,0x08,0x48,0x89,0x74,0x24,0x10,0x57,0x48,0x83,0xEC,0x50 };
static const BYTE STANDS_IS[16] = { 0x48,0x8B,0x89,0x00,0x01,0x00,0x00,0x48,0x85,0xC9,0x74,0x09,0x48,0x8B,0x49,0x10 };
static const U64 RVA_JUMP = 0x38E810, RVA_LEAP = 0x31E590, RVA_STANDS = 0x3144C0, RVA_MOVES = 0x312AD0;
typedef bool (*JumpFn)(void**, BYTE*); typedef float* (*LeapFn)(BYTE*, float*);
static JumpFn g_jump = nullptr; static LeapFn g_leap = nullptr; static bool g_short = false; static volatile LONG g_shorts = 0; static float g_shortSpeed = 0;
static bool Jump(void** self, BYTE* pad) {
    const bool yes = g_jump(self, pad); g_short = false; if (yes || !jumpAnytime || !g_leap) return yes;
    __try {
        const DWORD pressed = *(DWORD*)(pad + 0x128); if (!(pressed >> 6 & 1) || (pressed >> 5 & 1) || !*self || *self != (void*)Player()) return false;
        if (!((bool (*)(void*))(g_exe + RVA_STANDS))(*self)) return false;          // as the game asks it: on the ground
        return g_short = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
static float* Leap(BYTE* self, float* out) {            // how he takes off: x and z over the ground, y up
    float* const v = g_leap(self, out); if (!g_short) return v;
    __try {
        BYTE* const player = Player(); if (!player || *(BYTE**)(self + 8) != player) return v; g_short = false;
        const BYTE* const moves = ((BYTE* (*)(void*))(g_exe + RVA_MOVES))(player); const float* const m = (const float*)(moves + 0x30);
        const float speed = sqrtf(m[0] * m[0] + m[2] * m[2]), leap = sqrtf(v[0] * v[0] + v[2] * v[2]);
        if (!(speed >= 0) || !(leap > 0)) return v;
        const float k = speed < 0.1f ? 0 : speed < leap ? speed / leap : 1; v[0] *= k; v[2] *= k; g_shortSpeed = leap * k; InterlockedIncrement(&g_shorts);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return v;
}

static bool Is(U64 at, const BYTE* b, size_t n) { __try { return !memcmp((void*)(g_exe + at), b, n); } __except (EXCEPTION_EXECUTE_HANDLER) { return false; } }
static void TakeTop() {
    __try {
        void** slot = (void**)(g_exe + RVA_TOP_SLOT); if (*slot != (void*)(g_exe + RVA_TOP)) return;
        g_top = (TopFn)*slot; void* mine = (void*)&Top; if (!Hooks::Write(slot, &mine, 8)) g_top = nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) { g_top = nullptr; }
}
void Install(U64 exe, void (*log)(const char*, ...)) {
    g_exe = exe; Say = log;
    static BYTE* room = Hooks::Room(); if (!room) return;
    const bool kind = Hooks::Put(g_patch[1], exe + RVA_KIND, KIND_IS, sizeof KIND_IS, (void*)&Kind, room + 64, (void**)&g_kind);
    const bool item = Hooks::Put(g_patch[2], exe + RVA_ITEM, ITEM_IS, sizeof ITEM_IS, (void*)&NextItem, room + 128, (void**)&g_nextItem);
    const bool spell = Hooks::Put(g_patch[3], exe + RVA_SPELL, SPELL_IS, sizeof SPELL_IS, (void*)&NextSpell, room + 192, (void**)&g_nextSpell);
    g_canKick = kind; g_canItem = item; g_canSpell = spell;
    g_canName = Is(RVA_TEXT, TEXT_IS, sizeof TEXT_IS); g_canBind = Is(RVA_BIND, BIND_IS, sizeof BIND_IS);
    g_canReset = Is(RVA_DEFAULTS, DEFAULTS_IS, sizeof DEFAULTS_IS) && Is(RVA_HEAP, HEAP_IS, sizeof HEAP_IS); g_canSense = Is(RVA_SETSENSE, SENSE_IS, sizeof SENSE_IS); g_canTarget = Is(RVA_SETGAME, GAME_IS, sizeof GAME_IS);
    if (Say) Say("keyboard: the game's own set %s, sensitivity %s, auto-target %s", g_canReset ? "ready" : "NOT found", g_canSense ? "ready" : "NOT found", g_canTarget ? "ready" : "NOT found");
    const bool input = g_canBind && Hooks::Put(g_patch[4], exe + RVA_INPUT, INPUT_IS, sizeof INPUT_IS, (void*)&Input, room + 256, (void**)&g_input);
    const bool held = PutHeld(room + 320, room + 384);
    if (held) TakeTop();
    if (Say) Say("keyboard: bindings %s, held keys %s, start menu %s, names %s", input ? "ready" : "NOT found", held ? "hooked" : "NOT where expected", g_top ? "hooked" : "NOT where expected", g_canName ? "ready" : "NOT found");
    if (Is(RVA_STANDS, STANDS_IS, sizeof STANDS_IS) && Is(RVA_JUMP, JUMP_IS, sizeof JUMP_IS) && Hooks::Put(g_patch[6], exe + RVA_LEAP, LEAP_IS, sizeof LEAP_IS, (void*)&Leap, room + 1024, (void**)&g_leap) && !Hooks::Put(g_patch[7], exe + RVA_JUMP, JUMP_IS, sizeof JUMP_IS, (void*)&Jump, room + 1088, (void**)&g_jump)) Hooks::Take(g_patch[6]);
    if (Say) Say("controls: a jump without running %s", g_patch[7].at ? "ready" : "NOT found");
    const bool pad = Hooks::Put(g_patch[0], exe + RVA_PAD, PAD_IS, sizeof PAD_IS, (void*)&Pad, room, (void**)&g_pad);
    if (Say) Say("controls: buttons %s, kick %s, items %s, spells %s", pad ? "hooked" : "NOT where expected", kind ? "ready" : "NOT found", item ? "ready" : "NOT found", spell ? "ready" : "NOT found");
}
void Poll() {
    static LONG jumps = 0; if (g_shorts != jumps) { jumps = g_shorts; if (Say) Say("controls: a jump without running, %.1f m/s forward (%ld so far)", g_shortSpeed, jumps); }
    static LONG was = 0; const LONG now = g_kickKeys + g_kicks + g_noKick + g_items + g_spells + g_hotkeys + g_bound + g_equipment + g_backs;
    if (now == was) return; was = now;
    if (Say) Say("controls: kick key %ld times, %ld kicks, %ld with nothing to kick with | hotkeys %ld, %ld items and %ld spells selected, %ld not on him | bindings %ld, equipment by Tab %ld, back by Esc %ld",
        g_kickKeys, g_kicks, g_noKick, g_hotkeys, g_items, g_spells, g_absent, g_bound, g_equipment, g_backs);
}
void Remove() {
    for (auto& p : g_patch) Hooks::Take(p);
    __try { void** slot = (void**)(g_exe + RVA_TOP_SLOT); if (g_top && *slot == (void*)&Top) Hooks::Write(slot, &g_top, 8); } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
}
