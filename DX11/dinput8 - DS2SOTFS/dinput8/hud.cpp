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
//   scene   + 0x18   how many times over it is hidden. The game hides its HUD by
//                    counting it up on every element and shows it by counting it
//                    down (0x505D30, 0x505D20), and draws one only while it is 0
//                    or less (0xAFD9C0, 0xAFD9E0)
//     root    + 0x88   0: this one alone is hidden
//   0x505C50  opens the scene of an element
//   0xB508E0  updates one control: the root hands its matrix down to everything
//             under it - pictures, masks and texts alike
//
// So each element is placed by that one matrix, set just before its update. The
// layout gives some roots an offset of their own (the equipped items: 15, -5), so
// ours is multiplied onto what the game had there, never onto our own result.
//
// What is under a root is built from the layout by 0xB50F20:
//     sprite (0x11DE318): a timeline, with places under it, each over a stretch of it
//     place  (0x11DDFA8): puts one thing there, a sprite or a shape. Its keys move and
//                         fade that: how a bar comes and goes is in them
//     shape  (0x11DEA18): pictures on one sheet
//     any    + 0x28    the next one beside it
//     root, sprite, place + 0x38   the first one under it
//     sprite, place + 0x48         the layout's record, the id first (a place's: of what it holds)
//     shape  + 0x40    the same
//     place  + 0x50    the key it is at, 0 while it is not there; + 0x60 its matrix, + 0x98 how solid it is, 0 to 255
//     table  + 0x168   update(it, time, what changed, matrix)
// A place that does nothing is left out and what it holds put right under the sprite.
//
// The black bars of a cutscene are such a scene too, FeDemoTalk (its text is a scene
// of its own). They are shape 7, in sprite 9 under the root; that sprite gets a table of
// its own, whose update draws it far off the screen while the bars are switched off.
#include "hud.h"
#include "hook.h"
#include "settings.h"
#include <cmath>
#include <cstring>

namespace Hud {
namespace {

typedef unsigned long long U64;
const U64 CREATE = 0x505C50, UPDATE = 0xB508E0;
const U64 SPRITE_TABLE = 0x11DE318, PLACE_TABLE = 0x11DDFA8, SHAPE_TABLE = 0x11DEA18; const int BARS_IN = 9, BARS_ID = 7, BARS = COUNT;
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
    { 0x10FA810, BUILDUP },             // FeSceneToleranceGuage: poison, bleed...
    { 0x10B0068, BARS } };              // FeDemoTalk

const Element ELEMENTS[COUNT] = {
    { "Health & Stamina",  90,  46,  404, 128,  125,  69, -1, -1, 0x11 },
    { "Status Effects",   167,  84,  463, 146,  125,  69, -1, -1, 0x00 },     // under the bars: goes with them
    { "Equipment",        106, 428,  352, 666,  110, 651, -1,  1, 0x21 },
    { "Souls",            961, 631, 1191, 669, 1258, 672,  1,  1, 0x00 },
    { "Boss Health",      344, 590, 1054, 644,  704, 640,  0,  1, 0x00 },
    { "Status Buildup",   537, 447,  714, 513,  625, 513,  0,  0, 0x00 } };

U64 g_exe = 0;
void (*g_log)(const char*, ...) = nullptr;

struct Seen { BYTE* owner; U64 table; int element; BYTE* root; float base[12], mine[12]; };
Seen g_seen[24] = {};                   // only the game's own thread touches these
volatile LONG64 g_shownMs = 0;          // when one of the three that are always there was last updated and not hidden
volatile LONG64 g_barsMs = 0;           // and the bars
void (*volatile g_with)(float) = nullptr;
volatile LONG g_found[COUNT + 1] = {}, g_anchor[COUNT + 1] = {}, g_writes = 0, g_updates = 0, g_faults = 0;

typedef U64(*CreateFn)(BYTE*, void*, void*, unsigned, unsigned, int);
typedef void(*UpdateFn)(BYTE*, float);
CreateFn g_create = nullptr; UpdateFn g_update = nullptr;

volatile LONG g_canThree = 0; bool Three() { return spellMana && g_canThree; }
float Sane(float v, float lo, float hi, float otherwise) { return v >= lo && v <= hi ? v : otherwise; }     // not a number: otherwise

// FeSceneTestCharaMaking. The game makes it as the character creator opens and destroys
// it as it closes, and in between the camera and the player are as in play.
const U64 CREATOR_TABLE = 0x10BB2F0;
BYTE* volatile g_creator = nullptr;

void Remember(BYTE* owner) {
    const U64 table = *(U64*)owner - g_exe;
    if (table == CREATOR_TABLE) { g_creator = owner; return; }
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

// ---- what lies under a root ----
typedef U64(*PictureFn)(BYTE*, float, int, float*);
const int SLOTS = 96;
void* g_barsTable[SLOTS + 1] = {}, *g_lowTable[SLOTS + 1] = {};      // the class record in front of the table comes along
PictureFn g_picture = nullptr;
bool IsSprite(BYTE* p) { void** const t = *(void***)p; return t == (void**)(g_exe + SPRITE_TABLE) || t == g_barsTable + 1 || t == g_lowTable + 1; }
bool IsShape(BYTE* p) { return *(U64*)p == g_exe + SHAPE_TABLE; }
int IdOf(BYTE* p, int at) { const unsigned short* const record = *(const unsigned short**)(p + at); return record ? *record : -1; }
// Sprite or shape `id` right under `p`, in its place or without one.
BYTE* Under(BYTE* p, bool shape, int id, BYTE** place = nullptr) {
    int left = 64; if (p) for (BYTE* c = *(BYTE**)(p + 0x38); c && left; c = *(BYTE**)(c + 0x28), --left) {
        const bool in = *(U64*)c == g_exe + PLACE_TABLE; BYTE* const is = in ? *(BYTE**)(c + 0x38) : c;
        if (!is || !(shape ? IsShape(is) : IsSprite(is)) || IdOf(is, shape ? 0x40 : 0x48) != id) continue;
        if (place) *place = in ? c : nullptr; return is;
    }
    return nullptr;
}
bool Take(BYTE* sprite, void** ours, PictureFn with) {
    void** const table = (void**)(g_exe + SPRITE_TABLE); if (*(void***)sprite != table) return false;
    if (!ours[1]) { memcpy(ours, table - 1, sizeof g_lowTable); g_picture = (PictureFn)table[0x168 / 8]; ours[1 + 0x168 / 8] = (void*)with; }
    *(void***)sprite = ours + 1; return true;
}

// ---- the bars of a cutscene ----
volatile LONG g_barsHidden = 0, g_barsShown = 0, g_barsFound = 0;
U64 OnBars(BYTE* picture, float dt, int changed, float* matrix) {
    static bool was = true; static BYTE* last = nullptr; const bool show = cutsceneLetterboxing;
    if (show != was || picture != last) { was = show; last = picture; changed |= 7; }
    if (show || !matrix) { InterlockedIncrement(&g_barsShown); return g_picture(picture, dt, changed, matrix); }
    alignas(16) float m[16]; memcpy(m, matrix, 48); m[7] += 20000; InterlockedIncrement(&g_barsHidden);
    return g_picture(picture, dt, changed, m);
}
void Bars(BYTE* root) { BYTE* const p = Under(root, false, BARS_IN); if (p && Under(p, true, BARS_ID) && Take(p, g_barsTable, &OnBars)) InterlockedIncrement(&g_barsFound); }

// ---- health and stamina ----
// Under the root of their scene lies sprite 46, whose timeline brings both bars in and takes them away: it
// moves and fades the place of sprite 45, which holds the pieces of both. The first five are stamina's: frame,
// what is empty, what was just lost, what is left, and its end. The other five are the same of health.
// Everything a sprite holds, masks too, goes by its matrix.
const int BARS_OUTER = 46, BARS_INNER = 45, PIECES[10] = { 11, 17, 21, 24, 33, 14, 18, 27, 30, 36 };
volatile LONG g_lowFound = 0, g_lowMissing = 0;
bool Lower() { return Three() && manaSecond; }
U64 OnPiece(BYTE* picture, float dt, int changed, float* matrix) {
    static BYTE* seen[16] = {}; static float was[16] = {}; const int id = IdOf(picture, 0x48); bool stamina = false; for (int i = 0; i < 5; ++i) stamina |= PIECES[i] == id;
    const float by = !Three() ? 0 : stamina && Lower() ? MANA_BAR / 2 : -MANA_BAR / 2; int at = 0; while (at < 15 && seen[at] != picture && seen[at]) ++at;
    if (seen[at] != picture || was[at] != by) { seen[at] = picture; was[at] = by; changed |= 7; }
    if (!by || !matrix) return g_picture(picture, dt, changed, matrix);
    alignas(16) float m[16]; memcpy(m, matrix, 48); m[3] += m[1] * by; m[7] += m[5] * by; return g_picture(picture, dt, changed, m);
}
// What holds the bars on the left is shape 37, two pictures of the bars' sheet over each other: the ring with
// the piece beside it, and a bracket. Both are as high as two bars. With three the game draws the ring alone (to
// 84 of the sheet, not 102.75) and none of the bracket, and the menu draws the rest, a bar taller (ManaBar).
// + 0x50 of a shape: where its pictures are, + 0x58: what of the sheet they show, both left, top, right, bottom;
// it draws from these two every frame.
const int HOLDER = 37; const float RING = 84, BESIDE = 102.75f, BRACKET = 25.85f; volatile LONG g_heldFound = 0;
void Holder(BYTE* inner) {
    BYTE* const p = Under(inner, true, HOLDER); if (!p) return; const int n = (*(const unsigned short**)(p + 0x40))[1]; float* const at = *(float**)(p + 0x50), *const on = *(float**)(p + 0x58); if (!at || !on || n != 2) return;
    const auto same = [](float a, float b) { return fabsf(a - b) < .01f; }; const bool three = Three();
    if (!same(on[1], 84) || !same(on[3], 128) || !same(at[1], 84) || (!same(on[2], BRACKET) && on[2] != 0) || !same(on[5], 0) || !same(at[5], 0) || (!same(on[6], BESIDE) && on[6] != RING)) return;
    const float bracket = three ? 0 : BRACKET, ring = three ? RING : BESIDE; if (on[2] == bracket && on[6] == ring) return;
    at[2] = on[2] = bracket; at[6] = on[6] = ring; InterlockedIncrement(&g_heldFound);
}
BYTE* BarsIn(BYTE* root, BYTE** place = nullptr) { BYTE* const outer = Under(root, false, BARS_OUTER); return Under(outer ? outer : root, false, BARS_INNER, place); }
void Pieces(BYTE* root) {
    if (!Three() && !g_lowFound && !g_heldFound) return;
    BYTE* const inner = BarsIn(root); if (!inner) { if (*(BYTE**)(root + 0x38) && Three()) g_lowMissing = 1; return; }
    Holder(inner); for (const int id : PIECES) { BYTE* const p = Under(inner, false, id); if (p && Take(p, g_lowTable, &OnPiece)) InterlockedIncrement(&g_lowFound); }
}
// Where the game has the two bars right now on their way in or out, and how solid: for the MP bar, which goes along.
// Read after the game's own update, so it is what this frame shows. Both in one piece: the menu draws on another thread.
struct Way { float x, alpha; }; volatile LONG64 g_way = 0;
void Along(BYTE* root, bool shown) {
    Way w = {}; BYTE* place = nullptr;
    if (shown && BarsIn(root, &place)) {
        const float* const r = (const float*)(root + 0x50);
        if (!place) w.alpha = 1;
        else if (*(BYTE**)(place + 0x50) && r[0]) { w.x = (*(float*)(place + 0x6C) - r[3]) / r[0]; w.alpha = place[0x98] / 255.f; }
    }
    LONG64 as; memcpy(&as, &w, 8); InterlockedExchange64(&g_way, as);
}

const U64 HEALTH_TABLE = 0x10FAB70;
BYTE* Move(BYTE* control, float dt, bool& shown) {        // the root of the two bars, if this is them
    for (Seen& s : g_seen) {
        if (!s.owner) continue;
        BYTE* const root = RootOf(s, control); if (!root) continue;
        if (s.element == BARS) { Bars(root); return nullptr; }
        if ((s.element == HEALTH || s.element == EQUIPMENT || s.element == SOULS) && *(int*)(*(BYTE**)(s.owner + 8) + 0x18) <= 0 && root[0x88]) g_shownMs = (LONG64)GetTickCount64();
        if (s.table == HEALTH_TABLE) { shown = *(int*)(*(BYTE**)(s.owner + 8) + 0x18) <= 0 && root[0x88]; if (shown) g_barsMs = (LONG64)GetTickCount64(); if (auto* const with = g_with) with(dt); Pieces(root); }
        float* const m = (float*)(root + 0x50);
        if (root != s.root || memcmp(m, s.mine, 48)) { memcpy(s.base, m, 48); s.root = root; g_anchor[s.element] = root[0x31] | 0x100; }
        float k, x, y, to[12]; Placed(s.element, k, x, y); if (Three() && s.element == HEALTH && s.table != HEALTH_TABLE) y += MANA_BAR / 2 * k;
        for (int i = 0; i < 4; i++) { to[i] = s.base[i] * k; to[4 + i] = s.base[4 + i] * k; to[8 + i] = s.base[8 + i]; }
        to[3] += x; to[7] += y;
        if (memcmp(to, m, 48)) { memcpy(m, to, 48); root[0x30] |= 7; InterlockedIncrement(&g_writes); }
        memcpy(s.mine, to, 48); InterlockedIncrement(&g_updates);
        return s.table == HEALTH_TABLE ? root : nullptr;
    }
    return nullptr;
}

U64 OnCreate(BYTE* owner, void* a, void* b, unsigned id, unsigned anchor, int order) {
    __try { Remember(owner); } __except (EXCEPTION_EXECUTE_HANDLER) { InterlockedIncrement(&g_faults); }
    return g_create(owner, a, b, id, anchor, order);
}
void OnUpdate(BYTE* control, float dt) {
    BYTE* bars = nullptr; bool shown = false;
    __try { bars = Move(control, dt, shown); } __except (EXCEPTION_EXECUTE_HANDLER) { InterlockedIncrement(&g_faults); }
    g_update(control, dt);
    if (bars && spellMana) __try { Along(bars, shown); } __except (EXCEPTION_EXECUTE_HANDLER) { InterlockedIncrement(&g_faults); }
}

Hooks::Patch g_patch[2] = {};
} // namespace

const Element& Get(int i) { return ELEMENTS[i]; }

void Placed(int i, float& k, float& x, float& y) {
    const Element& e = ELEMENTS[i];
    k = Sane(hudScale, 0.25f, 3.0f, 1.0f); const float m = Sane(hudMargin, 0.0f, 4.0f, 1.0f);
    // the point keeps its distance to its edges, times the margin; the rest grows from there
    const float px = e.ex < 0 ? e.px * m : e.ex > 0 ? 1280 - (1280 - e.px) * m : e.px, py = e.ey < 0 ? e.py * m : e.ey > 0 ? 720 - (720 - e.py) * m : e.py;
    x = px - e.px * k + Sane(hudX[i], -1280, 1280, 0); y = py - e.py * k + Sane(hudY[i], -720, 720, 0);
    if (i == EFFECTS && Three()) y += MANA_BAR / 2 * k;
}

static void Fit(int i, float W, float H, float& ox, float& oy, float& ux, float& uy) {
    const Element& e = ELEMENTS[i]; const int a = g_anchor[i] ? g_anchor[i] & 0xFF : e.anchor;
    const float s = min(W / 1280, H / 720); ox = oy = 0;
    ux = a & 8 ? 1 : a & 7 ? s : W / 1280; uy = a & 0x80 ? 1 : a & 0x70 ? s : H / 720;
    if (!(a & 1)) ox = a & 2 ? W - 1280 * s : a & 4 ? (W - 1280 * s) / 2 : 0;
    if (!(a & 0x10)) oy = a & 0x20 ? H - 720 * s : a & 0x40 ? (H - 720 * s) / 2 : 0;
}
void Spot(int i, float W, float H, float x, float y, float& px, float& py) {
    float ox, oy, ux, uy, k, dx, dy; Fit(i, W, H, ox, oy, ux, uy); Placed(i, k, dx, dy); px = ox + (x * k + dx) * ux; py = oy + (y * k + dy) * uy;
}
void Box(int i, float W, float H, float b[4], float& ux, float& uy) {
    const Element& e = ELEMENTS[i]; float ox, oy, k, x, y; Fit(i, W, H, ox, oy, ux, uy); Placed(i, k, x, y);
    b[0] = ox + (e.x0 * k + x) * ux; b[1] = oy + (e.y0 * k + y) * uy; b[2] = ox + (e.x1 * k + x) * ux; b[3] = oy + (e.y1 * k + y) * uy;
}

void Install(U64 exeBase, void (*log)(const char*, ...)) {
    g_exe = exeBase; g_log = log;
    BYTE* const room = Hooks::Room(); if (!room) return;
    // The update hook does nothing until an element is known, so it goes first.
    const bool ok = Hooks::Put(g_patch[0], g_exe + UPDATE, UPDATE_IS, 14, (void*)&OnUpdate, room, (void**)&g_update) &&
                    Hooks::Put(g_patch[1], g_exe + CREATE, CREATE_IS, 18, (void*)&OnCreate, room + 64, (void**)&g_create);
    if (!ok) Remove();
    if (g_log) g_log("hud: %s", ok ? "ready" : "this version of the game is not the one it was made for - the HUD stays as it is");
}
bool InCreator() {
    BYTE* const c = g_creator; if (!c) return false;
    // Closing takes its scene (+8) away and its table with it.
    __try { if (*(U64*)c - g_exe == CREATOR_TABLE && *(BYTE**)(c + 8)) return true; } __except (EXCEPTION_EXECUTE_HANDLER) {}
    InterlockedCompareExchangePointer((void* volatile*)&g_creator, nullptr, c); return false;
}
bool InCreatorsBox() {
    // The windows are at World + 0x22E0; + 0x304 is how high the one with the input lies: 1 the creator itself, 2 a box or a list over it.
    if (!InCreator()) return false;
    __try { const BYTE* const world = *(BYTE**)(g_exe + 0x16148F0); const BYTE* const w = world ? *(BYTE**)(world + 0x22E0) : nullptr; return w && *(int*)(w + 0x304) >= 2; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool Shown() { return g_shownMs && GetTickCount64() - (ULONGLONG)g_shownMs <= 150; }
bool BarsShown() { return g_barsMs && GetTickCount64() - (ULONGLONG)g_barsMs <= 100; }
bool BarsAt(float& x, float& alpha) {
    const LONG64 as = g_way; Way w; memcpy(&w, &as, 8); x = w.x; alpha = w.alpha; return BarsShown() && alpha > 0;
}
bool StaminaLow() { return Lower() && g_lowFound; }
void Three(bool ready) { g_canThree = ready; }
void OnBars(void (*with)(float)) { g_with = with; }
void Remove() { for (Hooks::Patch& p : g_patch) Hooks::Take(p); }

void Poll() {
    static bool shown = false; if (g_log && shown != Shown()) { shown = !shown; g_log("hud: %s", shown ? "on screen" : "off screen, and the reticle with it"); }
    static ULONGLONG at = 0; static LONG was[COUNT] = {}, wrote = 0; const ULONGLONG now = GetTickCount64();
    if (!g_log || now - at < 5000) return; at = now;
    for (int i = 0; i < COUNT; i++) if (g_anchor[i] && was[i] != g_anchor[i]) { was[i] = g_anchor[i]; g_log("hud: %s placed (made %ld times, anchor %02lX)", ELEMENTS[i].name, g_found[i], g_anchor[i] & 0xFF); }
    static LONG bars = 0; if (bars != g_barsHidden + g_barsShown) { bars = g_barsHidden + g_barsShown; g_log("letterbox: found %ld times, hidden %ld updates, shown %ld", g_barsFound, g_barsHidden, g_barsShown); }
    static LONG low = 0; if (low != g_lowFound) { low = g_lowFound; g_log("hud: three bars, %ld pieces of the game's two are placed for them, what holds them changed %ld times", low, g_heldFound); }
    static bool told = false; if (g_lowMissing && !g_lowFound && !told) { told = true; g_log("hud: the pieces of the bars are not where they should be - they stay"); }
    if (g_writes != wrote) { wrote = g_writes; g_log("hud: scale %.2f, margin %.2f | %ld moves in %ld updates, %ld faults", hudScale, hudMargin, wrote, g_updates, g_faults); }
}
} // namespace Hud
