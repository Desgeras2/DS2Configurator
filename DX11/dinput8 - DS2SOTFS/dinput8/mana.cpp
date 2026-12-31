// MP INSTEAD OF CASTINGS
//
// Read from the executable (offsets from its base):
//
//   The player's bag (vtable 0x10C4408, controls.cpp finds it the same way)
//     + 0x25910  the attuned spells, + 0x259EC of them, + 0x259EF the one in hand
//     + 0x259EA  the one being cast, -1 none        + 0x259C8  the list they are in
//     + 0x20     looks an item's numbers up (0x1BB0F0; + 0x38, + 0x24: its spell)
//   A spell: + 0x14 its item number, + 0x1C its place in the bag, + 0x20 castings left
//     1B3B10  (bag) a cast begins: takes the spell in hand if it has a casting left
//     1B4670  (bag) the spell leaves the hand: one casting less, 0 if there was none
//     1B1A90  (bag) castings left of the spell in hand: the number on the HUD, and
//             whether the game lets a cast begin at all
//     1B2E80  (bag, percent, round up) gives castings back: herbs, bonfires, a new
//             life; with 0 percent as a character is loaded, to fit them to his stats
//     1AEE80  (list, spell, how many) changes the castings of one, within 0 and its most
//     1AB750  (spell) the most castings he has of it
//   The player: + 0x490 -> 38B990 his stats: + 0x1C attunement, + 0x2F its step, 1 to 10
//     + 0xB8 -> + 0x484 what his gear multiplies his castings by
//   4FF820  (windows) the numbers of the game's bars (FeHpStSetting). Health's (used at
//             611A0) and stamina's: + 0x00, + 0x04 how fast the yellow part goes, + 0x08,
//             + 0x0C the least that leaves one, + 0x10, + 0x14 how long it waits (in 30ths
//             of a second); + 0x28, + 0x30 the length of the stamina bar with the least
//             and with the most stamina
//
// The game still does the casting. It is asked with castings that say what the MP
// allow, and the MP are paid when it says that the spell left the hand. So an herb
// gives back the same part of the MP as of the castings (35, 50 and 70 percent), and
// a ring for more castings gives as much more MP.
//
// The castings follow the MP: half the MP left, half of each spell's castings. They
// are what the game saves, so the MP are there again after a restart without a file of
// ours, and switching this off goes on in the game's own way from where it stood.
#include <windows.h>
#include <cmath>
#include <cstring>
#include "hook.h"
#include "hud.h"
#include "mana.h"
#include "settings.h"

namespace Mana {
namespace {
typedef unsigned long long U64;
const U64 CHOOSE = 0x1B3B10, SPEND = 0x1B4670, COUNT = 0x1B1A90, RESTORE = 0x1B2E80, CHANGE = 0x1AEE80, LOOK_UP = 0x1BB0F0, MOST_OF = 0x1AB750, STATS = 0x38B990, BARS = 0x4FF820;
const U64 WORLD = 0x16148F0, BAG = 0x10C4408;
const BYTE CHOOSE_IS[16] = { 0x40,0x53, 0x48,0x83,0xEC,0x20, 0x48,0x8B,0xD9, 0x0F,0xBE,0x89,0xEF,0x59,0x02,0x00 };
const BYTE SPEND_IS[17] = { 0x48,0x89,0x5C,0x24,0x10, 0x57, 0x48,0x83,0xEC,0x20, 0x0F,0xB7,0x91,0xEA,0x59,0x02,0x00 };
const BYTE COUNT_IS[14] = { 0x0F,0xB6,0x81,0xEF,0x59,0x02,0x00, 0x45,0x33,0xC9, 0x84,0xC0, 0x78,0x46 };
const BYTE RESTORE_IS[19] = { 0x40,0x55, 0x53, 0x41,0x54, 0x41,0x55, 0x48,0x8D,0x6C,0x24,0xC1, 0x48,0x81,0xEC,0x88,0x00,0x00,0x00 };
const BYTE CHANGE_IS[9] = { 0x40,0x53, 0x55, 0x56, 0x57, 0x41,0x56, 0x48,0x83 }, MOST_IS[4] = { 0x48,0x89,0x5C,0x24 };
enum { SPELLS_AT = 0x25910, LIST_AT = 0x259C8, CASTING_AT = 0x259EA, SLOTS_AT = 0x259EC, NOW_AT = 0x259EF, SLOTS = 14 };

U64 g_exe = 0;
void (*g_log)(const char*, ...) = nullptr;
Hooks::Patch g_patch[4] = {};
bool g_ready = false;

// ---- what it costs -----------------------------------------------------------------
// In vanilla a slot of a small spell and a slot of a great one are worth about the same:
// 30 Soul Arrows, or 2 Soul Spears. So the castings the game gives each spell set its
// price, a little less steeply - all MP can go into the best spell, a slot could not -
// and spells of one family are put in the order of what they do.
struct Price { int spell; BYTE mp; };
const Price PRICES[] = {
    // sorceries
    { 31010000,  4 }, { 31020000,  8 }, { 31030000,  6 }, { 31040000, 11 }, { 31050000, 10 }, { 31060000, 13 }, { 31070000, 20 }, { 31080000, 26 },
    { 31090000, 28 }, { 31100000, 42 }, { 31110000, 18 }, { 31120000, 20 }, { 31130000, 17 }, { 31140000, 24 }, { 31150000, 22 }, { 31160000, 24 },
    { 31170000, 45 }, { 31180000, 14 }, { 31190000, 24 }, { 31200000, 40 }, { 31210000, 20 }, { 31220000, 10 }, { 31230000,  8 }, { 31240000,  8 },
    { 31250000,  8 }, { 31260000, 25 }, { 31270000,  8 }, { 31280000,  8 }, { 31290000, 50 }, { 31300000, 20 }, { 31310000, 42 },
    // miracles
    { 32010000, 24 }, { 32020000, 34 }, { 32030000, 50 }, { 32040000, 46 }, { 32050000, 60 }, { 32060000, 25 }, { 32070000, 35 }, { 32080000, 50 },
    { 32090000,  8 }, { 32100000, 10 }, { 32110000, 50 }, { 32120000, 18 }, { 32130000, 16 }, { 32140000, 18 }, { 32150000, 28 }, { 32160000, 42 },
    { 32170000, 22 }, { 32180000, 24 }, { 32190000, 25 }, { 32200000, 42 }, { 32210000, 30 }, { 32220000,  6 }, { 32230000, 55 }, { 32240000,  8 },
    { 32250000, 14 }, { 32260000, 45 }, { 32300000, 80 }, { 32310000, 28 },
    // pyromancies
    { 33010000, 13 }, { 33020000, 18 }, { 33030000, 25 }, { 33040000, 40 }, { 33050000, 22 }, { 33060000, 32 }, { 33070000, 36 }, { 33080000, 10 },
    { 33090000, 17 }, { 33100000, 18 }, { 33110000, 20 }, { 33120000, 24 }, { 33130000, 22 }, { 33140000, 22 }, { 33150000, 26 }, { 33160000, 55 },
    { 33170000, 22 }, { 33180000, 16 }, { 33190000, 30 }, { 33200000, 25 }, { 33210000, 13 }, { 33300000, 34 }, { 33310000, 24 }, { 33320000, 60 },
    // hexes
    { 34010000,  6 }, { 34020000, 15 }, { 34030000, 24 }, { 34040000, 20 }, { 34050000, 15 }, { 34060000, 22 }, { 34070000, 25 }, { 34080000, 12 },
    { 34090000,  8 }, { 34100000, 28 }, { 34300000, 30 }, { 34310000, 16 },
    { 35010000, 20 }, { 35020000, 32 }, { 35030000,  8 }, { 35040000, 24 }, { 35050000, 45 }, { 35060000, 32 }, { 35070000, 34 }, { 35080000, 24 },
    { 35090000, 45 }, { 35300000, 32 }, { 35310000, 28 } };
const int UNKNOWN = 25;

// MP by attunement. The first slot comes at 10: about what one slot holds. More slots
// and more castings come with more of it, and the MP grow by about half as much.
const struct { int at, mp; } GROWTH[] = { { 1, 60 }, { 10, 110 }, { 20, 190 }, { 30, 260 }, { 40, 320 }, { 50, 370 }, { 60, 420 }, { 75, 480 }, { 99, 560 } };
// The attunement at which each of the game's ten steps begins (PhysicalStatsPerLevelStatValuesParam).
const BYTE STEPS[10] = { 1, 15, 26, 32, 38, 43, 49, 58, 79, 94 };

// ---- the game's things ---------------------------------------------------------------
BYTE* At(BYTE* p, int off) { return p ? *(BYTE**)(p + off) : nullptr; }
BYTE* World() { return *(BYTE**)(g_exe + WORLD); }
BYTE* Player() { return At(World(), 0xD0); }
BYTE* Bag() { BYTE* p = At(World(), 0xA8); for (int i = 0; i < 3; ++i) p = At(p, 0x10); return p && *(U64*)p == g_exe + BAG ? p : nullptr; }
BYTE** Spells(BYTE* bag) { return (BYTE**)(bag + SPELLS_AT); }
int Slots(BYTE* bag) { return bag[SLOTS_AT] > SLOTS ? SLOTS : bag[SLOTS_AT]; }
int IdOf(BYTE* spell) { return *(int*)(spell + 0x14); }
BYTE* InHand(BYTE* bag) { const signed char i = (signed char)bag[NOW_AT]; return i >= 0 && i < SLOTS ? Spells(bag)[i] : nullptr; }
int MostOf(BYTE* bag, BYTE* spell) {
    BYTE* const look = At(bag, 0x20); if (!look) return -1;
    ((void(*)(BYTE*, int))(g_exe + LOOK_UP))(look, IdOf(spell)); BYTE* const row = At(look, 0x38);
    return row ? ((int(*)(int))(g_exe + MOST_OF))(*(int*)(row + 0x24)) : -1;
}
void SetCastings(BYTE* bag, BYTE* spell, int to) { if (spell[0x20] != to) ((int(*)(BYTE*, BYTE*, int))(g_exe + CHANGE))(At(bag, LIST_AT), spell, to - spell[0x20]); }

// ---- the MP, on the game's own thread --------------------------------------------------
bool g_known = false, g_ask = true;     // g_ask: he was just loaded, the castings say how much he has
float g_mp = 0, g_most = 0;
BYTE *g_bag = nullptr, *g_player = nullptr;
int g_attunement = 0; float g_gear = 1;
volatile LONG g_casts = 0, g_refused = 0, g_restored = 0, g_faults = 0;

float MostNow(BYTE* player) {
    BYTE* const holder = At(player, 0x490); BYTE* const stats = holder ? ((BYTE*(*)(BYTE*))(g_exe + STATS))(holder) : nullptr; if (!stats) return 0;
    int level = *(short*)(stats + 0x1C); const int step = stats[0x2F]; if (step < 1 || step > 10) return 0;
    int is = 1; while (is < 10 && level >= STEPS[is]) ++is;
    if (level < 1 || level > 99 || is != step) level = STEPS[step - 1];            // not where it was expected: the step the game itself uses
    BYTE* const gear = At(player, 0xB8); float by = gear ? *(float*)(gear + 0x484) : 1; if (!(by >= 0.1f && by <= 10)) by = 1;
    g_attunement = level; g_gear = by; return floorf(Most(level) * by + 0.5f);
}
int Share(int most) { return (int)(most * (g_most > 0 ? g_mp / g_most : 0) + 0.5f); }

// How much he has, from the castings the game loaded: the spell with the most says it finest.
void FromCastings(BYTE* bag) {
    int best = 0, has = 0; bool fits = g_known;
    for (int i = 0; i < Slots(bag); ++i) {
        BYTE* const s = Spells(bag)[i]; if (!s || !IdOf(s)) continue; const int most = MostOf(bag, s); if (most <= 0) continue;
        if (s[0x20] != Share(most)) fits = false; if (most > best) { best = most; has = s[0x20]; }
    }
    if (!fits) g_mp = !best ? (g_known ? g_mp : g_most) : g_most * min(1.0f, (float)has / best);
    if (!g_known || !fits) g_log("mana: %.0f of %.0f MP, attunement %d, gear x%.2f", g_mp, g_most, g_attunement, g_gear);
    g_known = true;
}
void Follow(BYTE* bag) {                // the castings of what he has attuned
    for (int i = 0; i < Slots(bag); ++i) {
        BYTE* const s = Spells(bag)[i]; if (!s || !IdOf(s)) continue; const int most = MostOf(bag, s); if (most > 0) SetCastings(bag, s, Share(most));
    }
}
bool Look() {                           // false: nobody is playing
    BYTE* const bag = Bag(); BYTE* const player = Player(); if (!bag || !player) { g_ask = true; return false; }
    if (bag != g_bag || player != g_player) { g_bag = bag; g_player = player; g_ask = true; }
    const float most = MostNow(player); if (most <= 0) return false;
    if (most != g_most) { if (g_known) g_log("mana: at most %.0f MP, attunement %d, gear x%.2f", most, g_attunement, g_gear); g_most = most; }
    if (g_ask) { FromCastings(bag); g_ask = false; }
    g_mp = max(0.0f, min(g_most, g_mp)); return true;
}

// ---- in front of the game's four ---------------------------------------------------------
typedef void(*ChooseFn)(BYTE*); typedef BYTE(*SpendFn)(BYTE*); typedef unsigned(*CountFn)(BYTE*); typedef void(*RestoreFn)(BYTE*, float, BYTE);
ChooseFn g_choose = nullptr; SpendFn g_spend = nullptr; CountFn g_count = nullptr; RestoreFn g_restore = nullptr;
bool Ours(BYTE* bag) { __try { return spellMana && bag && bag == Bag() && Look(); } __except (EXCEPTION_EXECUTE_HANDLER) { InterlockedIncrement(&g_faults); return false; } }

// While the game looks, every copy of this spell has `n` castings.
struct Shown { BYTE *spell[SLOTS], was[SLOTS]; int n = 0; };
void Show(BYTE* bag, int id, int n, Shown& k) { for (int i = 0; i < Slots(bag); ++i) { BYTE* const s = Spells(bag)[i]; if (s && IdOf(s) == id) { k.spell[k.n] = s; k.was[k.n++] = s[0x20]; s[0x20] = (BYTE)n; } } }
void Back(BYTE* bag, Shown& k) { while (k.n) { BYTE* const s = k.spell[--k.n]; s[0x20] = k.was[k.n]; } (void)bag; }

void OnChoose(BYTE* bag) {
    BYTE* const s = Ours(bag) ? InHand(bag) : nullptr; if (!s) { g_choose(bag); return; }
    const bool can = g_mp >= Cost(IdOf(s)); Shown k; Show(bag, IdOf(s), can, k); g_choose(bag); Back(bag, k);
    if (!can) InterlockedIncrement(&g_refused);
}
BYTE OnSpend(BYTE* bag) {
    const short place = *(short*)(bag + CASTING_AT); BYTE* s = nullptr;
    if (place >= 0 && Ours(bag)) for (int i = 0; i < Slots(bag); ++i) { BYTE* const p = Spells(bag)[i]; if (p && *(short*)(p + 0x1C) == place) s = p; }
    if (!s) return g_spend(bag);
    const int cost = Cost(IdOf(s)); const bool can = g_mp >= cost, again = g_mp >= 2 * cost;
    Shown k; Show(bag, IdOf(s), can ? again ? 2 : 1 : 0, k);           // the game lets go of a spell with its last casting
    const BYTE cast = g_spend(bag); Back(bag, k); ((int(*)(BYTE*, BYTE*, int))(g_exe + CHANGE))(At(bag, LIST_AT), s, 0);     // the bag's own record of it follows
    if (cast) { g_mp -= cost; InterlockedIncrement(&g_casts); g_log("mana: spell %d for %d MP, %.0f of %.0f left", IdOf(s), cost, g_mp, g_most); }
    __try { Follow(bag); } __except (EXCEPTION_EXECUTE_HANDLER) { InterlockedIncrement(&g_faults); }
    return cast;
}
unsigned OnCount(BYTE* bag) { BYTE* const s = Ours(bag) ? InHand(bag) : nullptr; return s ? (unsigned)min(99.0f, g_mp / Cost(IdOf(s))) : g_count(bag); }
void OnRestore(BYTE* bag, float percent, BYTE up) {
    const bool ours = percent != 0 && Ours(bag); g_restore(bag, percent, up);
    if (!ours) { g_ask = true; return; }                                // loaded, or not with MP: the castings say it
    const float was = g_mp; g_mp = max(0.0f, min(g_most, g_mp + g_most * percent / 100)); InterlockedIncrement(&g_restored);
    if (g_mp != was) g_log("mana: %.0f percent back, %.0f of %.0f MP", percent, g_mp, g_most);
    __try { Follow(bag); } __except (EXCEPTION_EXECUTE_HANDLER) { InterlockedIncrement(&g_faults); }
}

// ---- the bar -------------------------------------------------------------------------------
volatile float g_length = 0, g_filled = 0, g_lost = 0; volatile LONG g_show = 0;
void OnBars(float dt) {                 // with every update of the game's own bars
    static float lost = 0, wait = 0, had = 0; static bool going = false; static BYTE* of = nullptr; static int turn = 0; static LONG cast = 0;
    __try {
        if (!spellMana || !g_ready) { g_show = 0; g_known = false; g_ask = true; of = nullptr; return; }
        if (!Look()) { g_show = 0; return; }
        if (++turn % 8 == 0) Follow(g_bag);                              // a spell he attuned, a ring he put on
        BYTE* const windows = At(World(), 0x22E0); const float* const set = windows ? ((const float*(*)(BYTE*))(g_exe + BARS))(windows) : nullptr;
        // A spell takes its MP all at once, as a blow takes health: the yellow part waits and goes as health's does, and there is one for every spell, however few MP it costs.
        const float speed = set ? set[0] : 0.007f, least = set ? set[2] : 0.015f, rest = (set ? set[4] : 40.0f) / 30, lo = set ? set[10] : 0.1634f, hi = set ? set[12] : 0.3667f;
        const float length = min(1.0f, lo + (hi - lo) * (g_most - Most(1)) / (Most(99) - Most(1))), is = length * (g_mp / g_most);
        const LONG casts = g_casts; const bool spell = casts != cast; cast = casts; if (of != g_player) { of = g_player; lost = had = is; going = false; }
        if (is >= lost) { lost = is; going = false; }
        else if (is < had) { if (!going) wait = rest; if (spell || lost - is > least) going = true; else if (!going) lost = is; }
        if (going && (wait -= dt) < 0) { lost -= speed * 30 * dt; if (lost <= is) { lost = is; going = false; } }
        had = is; g_length = length; g_filled = is; g_lost = min(length, lost); g_show = 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { InterlockedIncrement(&g_faults); g_show = 0; }
}
} // namespace

int Cost(int spell) { for (const Price& p : PRICES) if (p.spell == spell) return p.mp; return UNKNOWN; }
int Most(int level) {
    const int n = sizeof GROWTH / sizeof *GROWTH; if (level <= GROWTH[0].at) return GROWTH[0].mp;
    for (int i = 1; i < n; ++i) if (level <= GROWTH[i].at) { const auto &a = GROWTH[i - 1], &b = GROWTH[i]; return a.mp + (b.mp - a.mp) * (level - a.at) / (b.at - a.at); }
    return GROWTH[n - 1].mp;
}
bool Bar(float& length, float& filled, float& lost) { length = g_length; filled = g_filled; lost = g_lost; return spellMana && g_show; }

void Install(U64 exeBase, void (*log)(const char*, ...)) {
    g_exe = exeBase; g_log = log; BYTE* const room = Hooks::Room(); if (!room) return;
    // COUNT's first bytes end in a jump 0x46 on: there, behind the copy, stands one to where it went.
    { const BYTE jump[6] = { 0xFF, 0x25, 0, 0, 0, 0 }; const U64 to = g_exe + COUNT + 14 + 0x46; memcpy(room + 256 + 14 + 0x46, jump, 6); memcpy(room + 256 + 14 + 0x46 + 6, &to, 8); }
    bool ok = false; __try { ok = !memcmp((void*)(g_exe + CHANGE), CHANGE_IS, sizeof CHANGE_IS) && !memcmp((void*)(g_exe + MOST_OF), MOST_IS, sizeof MOST_IS); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    ok = ok && Hooks::Put(g_patch[0], g_exe + CHOOSE, CHOOSE_IS, 16, (void*)&OnChoose, room, (void**)&g_choose) &&
        Hooks::Put(g_patch[1], g_exe + SPEND, SPEND_IS, 17, (void*)&OnSpend, room + 128, (void**)&g_spend) &&
        Hooks::Put(g_patch[2], g_exe + COUNT, COUNT_IS, 14, (void*)&OnCount, room + 256, (void**)&g_count) &&
        Hooks::Put(g_patch[3], g_exe + RESTORE, RESTORE_IS, 19, (void*)&OnRestore, room + 512, (void**)&g_restore);
    if (!ok) Remove();
    g_ready = ok; Hud::OnBars(ok ? &OnBars : nullptr);
    if (g_log) g_log("mana: %s", ok ? spellMana ? "ready, on" : "ready, off" : "this version of the game is not the one it was made for - castings stay");
}
void Remove() { g_ready = false; Hud::OnBars(nullptr); for (Hooks::Patch& p : g_patch) Hooks::Take(p); }
void Poll() {
    static ULONGLONG at = 0; static LONG was = 0; const ULONGLONG now = GetTickCount64(); if (!g_log || now - at < 5000) return; at = now;
    const LONG sum = g_casts + g_refused + g_restored + g_faults; if (sum != was) { was = sum; g_log("mana: %ld cast, %ld refused, %ld times given back, %ld faults", g_casts, g_refused, g_restored, g_faults); }
}
} // namespace Mana
