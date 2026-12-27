// THE HUD, MOVED AND SCALED
//
// Read from the executable (offsets from its base):
//
//   Every HUD element is a "scene": one layout file (/menu/01.febnd.dcx) and one
//   object of its own class - FeSceneHpGuage, FeSceneSoul, FeScenePanelLEquip...
//     element + 0x08   its scene          (0 once it is closed)
//     scene   + 0x28   its control
//     control + 0x30   the root of its tree of pictures and texts
//     root    + 0x50   the root's own matrix, 3 rows of 4 floats, in 1280 x 720
//     root    + 0x30   what changed; the game's SetMatrix (0xB6BAB0) leaves 7
//   0x505C50  opens the scene of an element
//   0xB508E0  updates one control: the root hands its matrix down to everything
//             under it - pictures, masks and texts alike
//
// So each element is placed by that one matrix, set just before its update. The
// layout gives some roots an offset of their own (the equipped items: 15, -5), so
// ours is multiplied onto what the game had there, never onto our own result.
#include "hud.h"
#include "settings.h"
#include <cmath>
#include <cstring>

namespace Hud {
namespace {

typedef unsigned long long U64;
const U64 CREATE = 0x505C50, UPDATE = 0xB508E0;
const BYTE CREATE_IS[18] = { 0x48,0x89,0x5C,0x24,0x08, 0x57, 0x48,0x83,0xEC,0x30, 0x41,0x8B,0xC1, 0x44,0x8B,0x4C,0x24,0x68 };
const BYTE UPDATE_IS[14] = { 0x48,0x83,0xEC,0x58, 0xF3,0x0F,0x58,0x49,0x3C, 0xF3,0x0F,0x10,0x41,0x38 };
const U64 ROOT_TABLE = 0x11DE158;

const struct { U64 table; int element; } CLASSES[] = {
    { 0x10FAB70, HEALTH },              // FeSceneHpGuage: health and stamina
    { 0x10FA688, HEALTH },              // FeScenePlayerVoiceChatIcon  \ two small icons under
    { 0x10FA720, HEALTH },              // FeScenePlayerNetCurrentKeyword / the bars, same file
    { 0x10B1278, EFFECTS },             // FeSceneSpecialEffectIcon
    { 0x10FACD8, EQUIPMENT },           // FeScenePanelLEquip
    { 0x10FAD70, SOULS },               // FeSceneSoul
    { 0x10B0C68, BOSS },                // FeSceneBossHpGuage, up to three
    { 0x10FA810, BUILDUP } };           // FeSceneToleranceGuage: poison, bleed...

const Element ELEMENTS[COUNT] = {
    { "Health & Stamina", 120,  64,  470, 108,  125,  69, -1, -1, 0x11 },
    { "Status Effects",   125, 112,  455, 168,  125,  69, -1, -1, 0x00 },     // under the bars: goes with them
    { "Equipment",        110, 404,  346, 651,  110, 651, -1,  1, 0x21 },
    { "Souls",           1015, 628, 1258, 672, 1258, 672,  1,  1, 0x00 },
    { "Boss Health",      340, 596, 1068, 640,  704, 640,  0,  1, 0x00 },
    { "Status Buildup",   537, 446,  714, 513,  625, 513,  0,  0, 0x00 } };

U64 g_exe = 0;
void (*g_log)(const char*, ...) = nullptr;

struct Seen { BYTE* owner; U64 table; int element; BYTE* root; float base[12], mine[12]; };
Seen g_seen[24] = {};                   // only the game's own thread touches these
volatile LONG g_found[COUNT] = {}, g_anchor[COUNT] = {}, g_writes = 0, g_updates = 0, g_faults = 0;

typedef U64(*CreateFn)(BYTE*, void*, void*, unsigned, unsigned, int);
typedef void(*UpdateFn)(BYTE*, float);
CreateFn g_create = nullptr; UpdateFn g_update = nullptr;

float Sane(float v, float lo, float hi, float otherwise) { return v >= lo && v <= hi ? v : otherwise; }     // not a number: otherwise

void Remember(BYTE* owner) {
    const U64 table = *(U64*)owner - g_exe;
    for (const auto& c : CLASSES) {
        if (c.table != table) continue;
        Seen* put = nullptr;
        for (Seen& s : g_seen) if (s.owner == owner) { put = &s; break; }
        for (Seen& s : g_seen) if (!put && !s.owner) put = &s;
        if (!put) {                     // full: one whose element is gone. A closed one may be opened again, so it is asked, not guessed
            for (Seen& s : g_seen) { __try { if (*(U64*)s.owner - g_exe != s.table) { put = &s; break; } } __except (EXCEPTION_EXECUTE_HANDLER) { put = &s; break; } }
        }
        if (!put) return;
        memset(put, 0, sizeof *put); put->owner = owner; put->table = table; put->element = c.element;
        InterlockedIncrement(&g_found[c.element]);
        return;
    }
}

BYTE* RootOf(const Seen& s, BYTE* control) {
    __try {
        if (*(U64*)s.owner - g_exe != s.table) return nullptr;
        BYTE* const scene = *(BYTE**)(s.owner + 8);
        if (!scene || *(BYTE**)(scene + 0x28) != control) return nullptr;
        BYTE* const root = *(BYTE**)(control + 0x30);
        return root && *(U64*)root - g_exe == ROOT_TABLE ? root : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

void Move(BYTE* control) {
    for (Seen& s : g_seen) {
        if (!s.owner) continue;
        BYTE* const root = RootOf(s, control); if (!root) continue;
        float* const m = (float*)(root + 0x50);
        if (root != s.root || memcmp(m, s.mine, 48)) { memcpy(s.base, m, 48); s.root = root; g_anchor[s.element] = root[0x31] | 0x100; }
        float k, x, y, to[12]; Placed(s.element, k, x, y);
        for (int i = 0; i < 4; i++) { to[i] = s.base[i] * k; to[4 + i] = s.base[4 + i] * k; to[8 + i] = s.base[8 + i]; }
        to[3] += x; to[7] += y;
        if (memcmp(to, m, 48)) { memcpy(m, to, 48); root[0x30] |= 7; InterlockedIncrement(&g_writes); }
        memcpy(s.mine, to, 48); InterlockedIncrement(&g_updates);
        return;
    }
}

U64 OnCreate(BYTE* owner, void* a, void* b, unsigned id, unsigned anchor, int order) {
    __try { Remember(owner); } __except (EXCEPTION_EXECUTE_HANDLER) { InterlockedIncrement(&g_faults); }
    return g_create(owner, a, b, id, anchor, order);
}
void OnUpdate(BYTE* control, float dt) {
    __try { Move(control); } __except (EXCEPTION_EXECUTE_HANDLER) { InterlockedIncrement(&g_faults); }
    g_update(control, dt);
}

// The first `n` bytes move into code of our own that carries on behind them; none
// of them depends on where it stands (they are compared first).
struct Patch { BYTE* at; int n; BYTE was[18]; } g_patch[2] = {};
bool Write(BYTE* at, const void* what, int n) {
    DWORD old; if (!VirtualProtect(at, n, PAGE_EXECUTE_READWRITE, &old)) return false;
    memcpy(at, what, n); VirtualProtect(at, n, old, &old); FlushInstructionCache(GetCurrentProcess(), at, n); return true;
}
bool Hook(Patch& p, U64 at, const BYTE* is, int n, void* ours, BYTE* room, void** back) {
    BYTE* const f = (BYTE*)(g_exe + at);
    __try { if (memcmp(f, is, n)) return false; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    const U64 rest = (U64)f + n, to = (U64)ours; const BYTE jump[6] = { 0xFF, 0x25, 0, 0, 0, 0 };
    memcpy(room, f, n); memcpy(room + n, jump, 6); memcpy(room + n + 6, &rest, 8); *back = room;
    BYTE over[18]; memset(over, 0x90, sizeof over); memcpy(over, jump, 6); memcpy(over + 6, &to, 8);
    p.n = n; memcpy(p.was, f, n);
    if (!Write(f, over, n)) return false;
    p.at = f; return true;
}
} // namespace

const Element& Get(int i) { return ELEMENTS[i]; }

void Placed(int i, float& k, float& x, float& y) {
    const Element& e = ELEMENTS[i];
    k = Sane(hudScale, 0.25f, 3.0f, 1.0f); const float m = Sane(hudMargin, 0.0f, 4.0f, 1.0f);
    // the point keeps its distance to its edges, times the margin; the rest grows from there
    const float px = e.ex < 0 ? e.px * m : e.ex > 0 ? 1280 - (1280 - e.px) * m : e.px, py = e.ey < 0 ? e.py * m : e.ey > 0 ? 720 - (720 - e.py) * m : e.py;
    x = px - e.px * k + Sane(hudX[i], -1280, 1280, 0); y = py - e.py * k + Sane(hudY[i], -720, 720, 0);
}

void Box(int i, float W, float H, float b[4], float& ux, float& uy) {
    const Element& e = ELEMENTS[i]; const int a = g_anchor[i] ? g_anchor[i] & 0xFF : e.anchor;
    const float s = min(W / 1280, H / 720); float ox = 0, oy = 0, k, x, y;
    ux = a & 8 ? 1 : a & 7 ? s : W / 1280; uy = a & 0x80 ? 1 : a & 0x70 ? s : H / 720;
    if (!(a & 1)) ox = a & 2 ? W - 1280 * s : a & 4 ? (W - 1280 * s) / 2 : 0;
    if (!(a & 0x10)) oy = a & 0x20 ? H - 720 * s : a & 0x40 ? (H - 720 * s) / 2 : 0;
    Placed(i, k, x, y);
    b[0] = ox + (e.x0 * k + x) * ux; b[1] = oy + (e.y0 * k + y) * uy; b[2] = ox + (e.x1 * k + x) * ux; b[3] = oy + (e.y1 * k + y) * uy;
}

void Install(U64 exeBase, void (*log)(const char*, ...)) {
    g_exe = exeBase; g_log = log;
    BYTE* const room = (BYTE*)VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE); if (!room) return;
    // The update hook does nothing until an element is known, so it goes first.
    const bool ok = Hook(g_patch[0], UPDATE, UPDATE_IS, 14, (void*)&OnUpdate, room, (void**)&g_update) &&
                    Hook(g_patch[1], CREATE, CREATE_IS, 18, (void*)&OnCreate, room + 64, (void**)&g_create);
    if (!ok) Remove();
    if (g_log) g_log("hud: %s", ok ? "ready" : "this version of the game is not the one it was made for - the HUD stays as it is");
}
void Remove() { for (Patch& p : g_patch) if (p.at) { Write(p.at, p.was, p.n); p.at = nullptr; } }

void Poll() {
    static ULONGLONG at = 0; static LONG was[COUNT] = {}, wrote = 0; const ULONGLONG now = GetTickCount64();
    if (!g_log || now - at < 5000) return; at = now;
    for (int i = 0; i < COUNT; i++) if (g_anchor[i] && was[i] != g_anchor[i]) { was[i] = g_anchor[i]; g_log("hud: %s placed (made %ld times, anchor %02lX)", ELEMENTS[i].name, g_found[i], g_anchor[i] & 0xFF); }
    if (g_writes != wrote) { wrote = g_writes; g_log("hud: scale %.2f, margin %.2f | %ld moves in %ld updates, %ld faults", hudScale, hudMargin, wrote, g_updates, g_faults); }
}
} // namespace Hud
