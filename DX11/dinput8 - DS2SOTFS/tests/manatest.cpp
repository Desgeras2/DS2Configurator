// mana.cpp on the game's own casting code: the exe is copied into this test and its
// functions called as the game calls them. manatest <DarkSoulsII.exe>
#include <windows.h>
#include <cstdio>
#include <cstdarg>
#include <cmath>
#include "mana.cpp"
bool spellMana = true;
static void (*t_with)(float) = nullptr; namespace Hud { void OnBars(void (*w)(float)) { t_with = w; } }
static BYTE* const E = (BYTE*)0x140000000ull; typedef unsigned long long U;
static void Say(const char* f, ...) { va_list a; va_start(a, f); printf("   log: "); vprintf(f, a); va_end(a); printf("\n"); }
static int bad = 0; static void Ck(bool ok, const char* w) { printf("  %s  %s\n", ok ? "ok  " : "FAIL", w); if (!ok) ++bad; }
static bool Map(const char* path) {
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, 0, OPEN_EXISTING, 0, 0); if (f == INVALID_HANDLE_VALUE) return false;
    HANDLE m = CreateFileMappingA(f, 0, PAGE_READONLY, 0, 0, 0); BYTE* d = (BYTE*)MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0); if (!d) return false;
    auto* n = (IMAGE_NT_HEADERS64*)(d + *(int*)(d + 0x3C)); if (VirtualAlloc(E, n->OptionalHeader.SizeOfImage, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE) != E) return false;
    auto* s = IMAGE_FIRST_SECTION(n); for (int i = 0; i < n->FileHeader.NumberOfSections; i++, s++) memcpy(E + s->VirtualAddress, d + s->PointerToRawData, min(s->SizeOfRawData, s->Misc.VirtualSize));
    return true;
}
static void JumpAt(U rva, void* to) { BYTE* p = E + rva; p[0] = 0x48; p[1] = 0xB8; memcpy(p + 2, &to, 8); p[10] = 0xFF; p[11] = 0xE0; }
// Only what looks numbers up in the game's tables is a stand-in; casting, counting and changing are the game's.
static BYTE world[0x3000], player[0x1000], gear[0x1000], stats[0x40], holder[8], look_[0x80], row[0x40], windows[8], list[0x80], list2[0x80], record[0x4000], *bag, item[16][0x40], a1[0x40], a2[0x40], a3[0x40];
static float set_[14] = { .007f, .01f, .015f, .015f, 40, 4, 1, .015f, 40, .1634f, .1634f, .55f, .3667f, 0 };
static void LookUp(BYTE*, int id) { *(int*)(row + 0x24) = id; }
static int most_[4][2] = { { 31010000, 30 }, { 31090000, 2 }, { 31170000, 1 }, { 32010000, 3 } };
static int MostT(int id) { for (auto& m : most_) if (m[0] == id) return (int)(m[1] * *(float*)(gear + 0x484) + 1e-4f); return -1; }
static BYTE* Stats(BYTE*) { return stats; } static const float* Bars(BYTE*) { return set_; }
static BYTE* First(BYTE* l) { return l == list ? item[0] : nullptr; } static BYTE* ByPlace(BYTE*, int i) { for (auto& s : item) if (*(short*)(s + 0x1C) == i) return s; return nullptr; }
static int kindOf = 0x20; static void* KindOf(void*) { return &kindOf; } static void* Get(void*, size_t n) { return calloc(1, n < 64 ? 64 : n); } static void Free(void*, void* p) { free(p); } static void* some[32]; static void** some_ = some; static void* Alloc(int) { return &some_; }
static float Percent(float v) { return ceilf(v); } static float Down_(float v) { return floorf(v); }
static void Attune(int i, int id, int n) { BYTE* s = item[i]; *(int*)(s + 0x14) = id; *(short*)(s + 0x1C) = (short)(0x20 + i); s[0x20] = (BYTE)n; s[0x21] = 1; s[0x1F] = 0; ((BYTE**)(bag + 0x25910))[i] = s; *(BYTE**)(s + 8) = i < 15 && *(int*)(item[i + 1] + 0x14) ? item[i + 1] : nullptr; }
static void Tick(int n = 9) { while (n--) t_with(1 / 30.0f); }
static bool Cast(int slot) { bag[0x259EF] = (BYTE)slot; ((void(*)(BYTE*))(E + 0x1B3B10))(bag); if (*(short*)(bag + 0x259EA) < 0) return false; return ((BYTE(*)(BYTE*))(E + 0x1B4670))(bag) != 0; }
static unsigned Left(int slot) { bag[0x259EF] = (BYTE)slot; return ((unsigned(*)(BYTE*))(E + 0x1B1A90))(bag) & 0xFFFF; }
static void Rest(float percent, int up = 1) { ((void(*)(BYTE*, float, BYTE))(E + 0x1B2E80))(bag, percent, (BYTE)up); }
static bool Recorded() { for (int i = 0; i < 16; ++i) { BYTE* s = ((BYTE**)(bag + 0x25910))[i & 7]; if (s && i < 4 && record[*(short*)(s + 0x1C) * 16 + 8] != s[0x20]) return false; } return true; }
static LONG WINAPI Crash(EXCEPTION_POINTERS* e) { if (e->ExceptionRecord->ExceptionCode != 0xC0000005) return 0; const U sp = e->ContextRecord->Rsp; printf("CRASH %lx at %p, address %llx\n", e->ExceptionRecord->ExceptionCode, e->ExceptionRecord->ExceptionAddress, (U)e->ExceptionRecord->ExceptionInformation[1]); for (int i = 0; i < 60; ++i) { const U q = ((U*)sp)[i]; if (q > (U)E && q < (U)E + 0x1000000) printf("  from %llx\n", q - (U)E); } fflush(stdout); TerminateProcess(GetCurrentProcess(), 9); return 0; }
int main(int c, char** v) { setvbuf(stdout, 0, _IONBF, 0); AddVectoredExceptionHandler(1, Crash);
    if (c < 2 || !Map(v[1])) { printf("cannot map the exe\n"); return 1; }
    BYTE was[4][24]; const U at[4] = { 0x1B3B10, 0x1B4670, 0x1B1A90, 0x1B2E80 }; for (int i = 0; i < 4; ++i) memcpy(was[i], E + at[i], 24);
    Mana::Install((U)E, Say); Ck(Mana::g_ready && t_with, "the game is the one it was made for: all four are in");
    JumpAt(0x1BB0F0, (void*)&LookUp); JumpAt(0x1AB750, (void*)&MostT); JumpAt(0x38B990, (void*)&Stats); JumpAt(0x4FF820, (void*)&Bars); JumpAt(0x1AD450, (void*)&First); JumpAt(0xAEE210, (void*)&Alloc); JumpAt(0x8327D0, (void*)&Percent); JumpAt(0x8327E0, (void*)&Down_); for (void*& p : some) p = (void*)&Get; some[3] = (void*)&KindOf; some[13] = (void*)&Free;
    bag = (BYTE*)calloc(1, 0x26000); *(BYTE**)bag = E + 0x10C4408; *(void**)(E + 0x10C4408 + 8) = (void*)&ByPlace; *(BYTE**)(bag + 0x20) = look_; *(BYTE**)(look_ + 0x38) = row; static BYTE kind[0x40]; *(BYTE**)(look_ + 0x40) = kind;
    *(BYTE**)(bag + 0x259C8) = list; *(BYTE**)(bag + 0x259D0) = list2; *(BYTE**)(list + 0x38) = look_; *(BYTE**)(list + 0x28) = record;
    *(BYTE**)(E + 0x16148F0) = world; *(BYTE**)(world + 0xA8) = a1; *(BYTE**)(a1 + 0x10) = a2; *(BYTE**)(a2 + 0x10) = a3; *(BYTE**)(a3 + 0x10) = bag; *(BYTE**)(world + 0x22E0) = windows;
    *(BYTE**)(player + 0x490) = holder; *(BYTE**)(player + 0xB8) = gear; *(float*)(gear + 0x484) = 1; *(short*)(stats + 0x1C) = 20; stats[0x2F] = 2; bag[0x259EC] = 4; memset(bag + 0x259EA, 0xFF, 2);
    Attune(3, 32010000, 3); Attune(2, 31170000, 1); Attune(1, 31090000, 2); Attune(0, 31010000, 30);
    float len, fill, lost;
    printf("== casting\n");
    Tick(); Ck(!Mana::Bar(len, fill, lost), "on the title screen: no bar"); *(BYTE**)(world + 0xD0) = player; Tick();
    Ck(Mana::Bar(len, fill, lost) && Mana::g_mp == 190 && Mana::g_most == 190 && fill == len, "attunement 20, all castings there: 190 of 190 MP");
    Ck(Left(0) == 47 && Left(1) == 6 && Left(2) == 4 && Left(3) == 7, "the number under a spell is how often the MP allow it");
    Ck(Cast(0) && Mana::g_mp == 186, "a Soul Arrow costs 4"); Ck(Cast(1) && Mana::g_mp == 158, "a Soul Spear 28"); Ck(Cast(1) && Cast(1) && Cast(1) && Mana::g_mp == 74, "and more of them than the 2 castings it has");
    Ck(item[0][0x20] == 12 && item[1][0x20] == 1 && item[3][0x20] == 1, "the castings the game saves follow: 74 of 190 are 12 of 30"); Ck(Recorded(), "also in the bag's own record");
    Ck(!!*(BYTE*)(bag + 0x259F0) == true && (bag[0x259F0] & 4), "the game notes that the spell left the hand");
    Ck(Cast(2) && Mana::g_mp == 29, "Soul Geyser 45"); Ck(!Cast(2) && Mana::g_mp == 29 && *(short*)(bag + 0x259EA) == -1, "29 MP left: no second one, nothing is paid"); Ck(Left(2) == 0 && Left(1) == 1 && Left(0) == 7, "0 under it, 1 and 7 under the smaller ones");
    Ck(Cast(1) && Mana::g_mp == 1 && *(short*)(bag + 0x259EA) == -1, "the last one: the spell leaves the hand for good"); Ck(!Cast(0), "1 MP: not even a Soul Arrow"); Ck(!((BYTE(*)(BYTE*))(E + 0x1B4670))(bag), "nothing in hand, nothing spent");
    printf("== herbs and rest\n");
    Rest(35); Ck(Mana::g_mp == 67.5f, "Amber Herb: 35 percent"); Rest(50); Ck(Mana::g_mp == 162.5f, "Twilight Herb: 50"); Rest(70); Ck(Mana::g_mp == 190, "Wilted Dusk Herb: 70, and never more than all");
    for (int i = 0; i < 20; ++i) Cast(0); Rest(100); Ck(Mana::g_mp == 190 && item[0][0x20] == 30 && item[1][0x20] == 2 && item[2][0x20] == 1 && item[3][0x20] == 3, "a bonfire: all MP, all castings");
    printf("== the bar\n");
    Tick(60); Mana::Bar(len, fill, lost); Ck(fabsf(len - (.1634f + .2033f * 130 / 500)) < 1e-4f && lost == len, "as long as the game makes stamina's, from least to most");
    Cast(2); Tick(1); Mana::Bar(len, fill, lost); Ck(fabsf(fill / len - 145 / 190.0f) < 1e-3f && fabsf(lost - len) < 1e-4f, "cast: blue is shorter, yellow stands"); Tick(38); Mana::Bar(len, fill, lost); Ck(fabsf(lost - len) < 1e-4f, "for 40 steps, as health's does"); Tick(4); Mana::Bar(len, fill, lost); Ck(lost < len && lost > fill, "then it goes"); Tick(30); Mana::Bar(len, fill, lost); Ck(lost == fill, "until it is gone");
    { float w = lost; Rest(35); Tick(1); Mana::Bar(len, fill, lost); Ck(fill > w && lost == fill, "given back: blue at once, no yellow"); }
    { Rest(100); Tick(60); const float mp = Mana::g_mp; Cast(0); Tick(1); Mana::Bar(len, fill, lost); const float wide = (lost - fill) * 980.8f * 1.5f; Ck(mp - Mana::g_mp < 7 && lost > fill && wide > 4, "the cheapest spell leaves its yellow too"); printf("   %.0f MP: %.1f pixels wide at 1920 x 1080\n", mp - Mana::g_mp, wide); Tick(35); Mana::Bar(len, fill, lost); Ck((lost - fill) * 980.8f * 1.5f > 4, "for more than a second"); Tick(20); Mana::Bar(len, fill, lost); Ck(lost == fill, "and then it is gone"); }
    printf("== a new start, rings, levels\n");
    Rest(100); for (int i = 0; i < 10; ++i) Cast(0); const float had = Mana::g_mp; *(BYTE**)(world + 0xD0) = nullptr; Tick(); *(BYTE**)(world + 0xD0) = player; Rest(0, 0); Tick(); Ck(Mana::g_mp == had, "travel: the MP are the same");
    Mana::g_known = false; Mana::g_ask = true; Mana::g_mp = 0; Tick(); Ck(fabsf(Mana::g_mp - had) <= 190 / 60.0f + .01f, "the game started again: the same MP, to within half a casting"); printf("   %.1f, was %.1f\n", Mana::g_mp, had);
    item[0][0x20] = 3; item[1][0x20] = 0; item[2][0x20] = 0; item[3][0x20] = 0; Rest(0, 0); Tick(); Ck(fabsf(Mana::g_mp - 19) < .1f, "another character with 3 of 30: a tenth");
    Rest(100); *(float*)(gear + 0x484) = 1.3f; Tick(); Ck(Mana::g_most == 247 && Mana::g_mp == 190, "a ring for 30 percent more castings: 30 percent more MP to fill"); Rest(100); Ck(Mana::g_mp == 247 && item[0][0x20] == 39, "filled: 247"); *(float*)(gear + 0x484) = 1; Tick(); Ck(Mana::g_mp == 190 && item[0][0x20] == 30, "taken off: 190");
    *(short*)(stats + 0x1C) = 99; stats[0x2F] = 10; Tick(); Mana::Bar(len, fill, lost); Ck(Mana::g_most == 560 && fabsf(len - .3667f) < 1e-4f, "attunement 99: 560 MP and the longest bar"); *(short*)(stats + 0x1C) = 20; stats[0x2F] = 2; Rest(100); Tick();
    printf("== off\n");
    Cast(1); Cast(1); Cast(1); Cast(1); Cast(1); spellMana = false; Tick(); const int n0 = item[0][0x20]; Ck(!Mana::Bar(len, fill, lost), "no bar"); Ck(Cast(0) && item[0][0x20] == n0 - 1 && Left(0) == (unsigned)n0 - 1, "castings again, from where the MP stood"); item[2][0x20] = 0; Ck(!Cast(2) && Left(2) == 0, "none left: none");
    bag[0x259EF] = 0xFF; Ck(((unsigned(*)(BYTE*))(E + 0x1B1A90))(bag) == 0, "no spell in hand: the game's own answer, 0"); spellMana = true; Tick(); Ck(fabsf(Mana::g_mp - Mana::g_most * item[0][0x20] / 30) < .1f, "on again: the MP those castings stand for");
    Ck(!Mana::g_faults, "no faults"); Mana::Remove(); bool back = true; for (int i = 0; i < 4; ++i) back &= !memcmp(was[i], E + at[i], 24); Ck(back && !t_with, "taken out: the game's code is as it was");
    printf("== balance\n");
    bool up = true; for (int i = 2; i < 100; ++i) up &= Mana::Most(i) >= Mana::Most(i - 1); Ck(up && Mana::Most(1) == 60 && Mana::Most(99) == 560, "MP only grow with attunement");
    { FILE* f = c > 2 ? fopen(v[2], "r") : nullptr; int id, slots, n = 0, unknown = 0; int cast[10]; float lo = 99, hi = 0; int loId = 0, hiId = 0;       // number, slots, castings by step: from the player's own install
      static const int SLOTS_BY[10] = { 1, 4, 5, 6, 6, 7, 7, 9, 10, 10 }, TYPICAL[10] = { 12, 20, 28, 35, 40, 46, 54, 65, 85, 99 }; float sum[10] = {}; int count[10] = {};
      while (f && fscanf(f, "%d %d", &id, &slots) == 2) { for (int& k : cast) if (fscanf(f, "%d", &k) != 1) k = 0; ++n; bool have = false; for (const auto& p : Mana::PRICES) have |= p.spell == id; unknown += !have;
          for (int s = 0; s < 10; ++s) { const float worth = (float)Mana::Cost(id) * cast[s] / slots; sum[s] += worth * SLOTS_BY[s]; ++count[s]; const float all = Mana::Most(TYPICAL[s]) / (float)Mana::Cost(id) / cast[s]; if (s == 1) { if (all < lo) { lo = all; loId = id; } if (all > hi) { hi = all; hiId = id; } } } }
      printf("   %d spells; a full bar at attunement 20 casts from %.1f (%d) to %.1f times (%d) what one filled spell holds\n", n, lo, loId, hi, hiId);
      for (int s = 0; s < 10 && n; ++s) printf("   attunement %d: %d MP, all slots filled hold %.0f MP worth of castings: %.0f%%\n", TYPICAL[s], Mana::Most(TYPICAL[s]), sum[s] / count[s], 100 * Mana::Most(TYPICAL[s]) / (sum[s] / count[s]));
      { bool fair = true; for (int s = 1; s < 10 && n; ++s) { const float share = Mana::Most(TYPICAL[s]) / (sum[s] / count[s]); fair &= share > .4f && share < 1; } if (c > 2) Ck(fair, "a bar is worth .4 to 1 of all slots filled: less in all, but any spell may have it"); }
      if (c > 2) { Ck(n == 106 && !unknown, "every spell of the game has its price"); Ck(lo >= 1, "from attunement 20 a full bar casts any spell at least as often as one filled spell does"); } }
    printf(bad ? "%d FAILED\n" : "all passed\n", bad); fflush(stdout); TerminateProcess(GetCurrentProcess(), bad); }
