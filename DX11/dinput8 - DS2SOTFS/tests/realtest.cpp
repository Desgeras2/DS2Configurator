// The mod's new hooks on the REAL game's own code, copied out of the exe into this test.
#include <windows.h>
#include <stdio.h>
#include <thread>
#include <algorithm>
#include <cmath>
static bool t_key[256]; static bool t_front = true, t_menu = false;
static SHORT TKey(int vk) { return t_key[vk & 255] ? (SHORT)0x8000 : 0; }
static DWORD TPid(HWND, DWORD* p) { *p = t_front ? GetCurrentProcessId() : 4; return 1; }
static HWND TFront() { return (HWND)1; }
#include "firstperson.cpp"
#define GetAsyncKeyState TKey
#define GetWindowThreadProcessId TPid
#define GetForegroundWindow TFront
#include "controls.cpp"
#undef GetAsyncKeyState
int kickKey = 'C', hotkey[8] = { '1', '2', '3', '4', '5', '6', '7', '8' }, hotkeyItem[8], keyboardPreset = 1, keyboardBefore = 0, keyboardVersion = 1, keyboardSense = 10; bool doubleClickFix = true, jumpAnytime = false; static int t_saved = 0; void SettingChanged(const char*) { t_saved++; }
bool MenuTakesKeys() { return t_menu; } static bool t_creator, t_box, t_hud = true; namespace Hud { bool InCreator() { return t_creator; } bool InCreatorsBox() { return t_creator && t_box; } bool Shown() { return t_hud; } }
namespace Prompts { void Frame(unsigned char*) {} static int t_plays = 0; void Playing() { t_plays++; } } using namespace FirstPerson; typedef unsigned long long U64;
static void SayT(const char* f, ...) { va_list a; va_start(a, f); printf("   log: "); vprintf(f, a); va_end(a); printf("\n"); }
static int bad = 0; static void Ck(bool ok, const char* w) { printf("  %s  %s\n", ok ? "ok  " : "FAIL", w); if (!ok) bad++; }
static BYTE* E = (BYTE*)0x140000000ull;
static bool Map(const char* path) {
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, 0, OPEN_EXISTING, 0, 0); if (f == INVALID_HANDLE_VALUE) return false;
    HANDLE m = CreateFileMappingA(f, 0, PAGE_READONLY, 0, 0, 0); BYTE* d = (BYTE*)MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0); if (!d) return false;
    auto* n = (IMAGE_NT_HEADERS64*)(d + *(int*)(d + 0x3C));
    if (VirtualAlloc(E, n->OptionalHeader.SizeOfImage, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE) != E) return false;
    auto* s = IMAGE_FIRST_SECTION(n); for (int i = 0; i < n->FileHeader.NumberOfSections; i++, s++) memcpy(E + s->VirtualAddress, d + s->PointerToRawData, min(s->SizeOfRawData, s->Misc.VirtualSize));
    return true;
}
static void JumpAt(uintptr_t rva, void* to) { BYTE* p = E + rva; p[0] = 0x48; p[1] = 0xB8; memcpy(p + 2, &to, 8); p[10] = 0xFF; p[11] = 0xE0; }

static BYTE single[0x3000], player[0x1000], chr[0x1000], ctrl[0x1000], input[0x100], hand[0x200], pad[0x200], attacks[0x200], stance[0x100], obj[0x40], dev[0x200];
static void *pv[120], *ov[40]; static float body[16]; static int map_[32];
static void* RetObj(void*) { return obj; } static void* RetStance(void*) { return stance; }
static float* World(void*, float* o) { memcpy(o, body, 64); return o; } static float* Where(void*, float* o) { memcpy(o, body + 12, 16); return o; }
static bool gate = true; static BYTE Gate(void*, int, int) { return gate; }
static int have[32]; static int Has(void*, BYTE k, int) { return have[k] ? 7 : 1; }
static void Fill(BYTE* o, void*) { *(void**)(o + 8) = o; }
static int One(void*, int) { return 1; } static void* Null(void*, int) { return nullptr; }
static float par[64]; static float* Par(void*) { return par; }
// the queue's own caller is the game's; the attack it asks for lands here
static int asked = 0, askedHand = -1, askedPress = 0;
static void Ask(void** a, int h, int press) { askedHand = h; askedPress = press; asked = ((int (*)(void**, int, int))(E + 0x396680))(a, h, press); if (asked) { attacks[h * 24 + 9] = (BYTE)press; attacks[h * 24 + 10] = (BYTE)asked; } }
static BYTE False3(void*, int, int) { return 0; } static void Nop() {}

static BYTE* bag; static void **items, **spells; static BYTE thing[24][64];
static const wchar_t* Text(int file, int id) { static wchar_t w[40]; if (file != 8) return nullptr; swprintf(w, 40, L"Dragon\x2019s %d", id); return w; }
static void Buttons() { memset(pad + 0x128, 0, 12); ((void (*)(BYTE*, void*, const int*))(E + 0x364E40))(pad, dev, map_); }
static DWORD Press(int vk) { t_key[vk] = true; Buttons(); DWORD p = *(DWORD*)(pad + 0x128); t_key[vk] = false; return p; }
static void Queue() { attacks[9] = attacks[10] = attacks[33] = attacks[34] = 0; asked = 0; askedHand = -1; ((void (*)(BYTE*))(E + 0x367B60))(hand); }

static LONG WINAPI Crash(EXCEPTION_POINTERS* e) { HMODULE m = GetModuleHandleA(nullptr); printf("CRASH %lx at %p (test+0x%llx) touching %p\n", e->ExceptionRecord->ExceptionCode, e->ExceptionRecord->ExceptionAddress, (U64)e->ExceptionRecord->ExceptionAddress - (U64)m, (void*)e->ExceptionRecord->ExceptionInformation[1]); TerminateProcess(GetCurrentProcess(), 99); return 0; }
int main(int c, char** v) { setvbuf(stdout, 0, _IONBF, 0); SetUnhandledExceptionFilter(Crash);
    if (c < 2 || !Map(v[1])) { printf("cannot map the exe\n"); return 1; }
    Controls::Install((unsigned long long)E, SayT); g_base = (decltype(g_base))E; FirstPerson::Log = SayT;
    *(void**)(E + 0x16148F0) = single; *(void**)(single + 0xD0) = player; *(void**)(single + 0x18) = dev;
    for (auto& f : pv) f = (void*)&RetObj; for (auto& f : ov) f = (void*)&RetStance;
    pv[0x138 / 8] = (void*)&World; pv[0x148 / 8] = (void*)&Where; pv[0x118 / 8] = (void*)&RetObj; *(void***)player = pv; *(void***)obj = ov;
    *(void**)(player + 0xB8) = chr; *(void**)(player + 0xC0) = ctrl; *(void**)(player + 0xE8) = input; *(void**)(player + 0x378) = obj; *(void**)(player + 0xE0) = attacks + 0x100;
    *(void**)(input + 0x18) = hand; *(void**)(hand + 0x20) = pad; *(void**)(hand + 0x10) = player; *(void**)(hand + 0x98) = attacks; static BYTE bits[0x100]; *(void**)(hand + 0x18) = bits; *(void**)attacks = player; *(int*)(stance + 0x10) = 1;
    for (int i = 0; i < 32; i++) map_[i] = i; map_[0] = 7; map_[1] = 6; map_[2] = 9; map_[3] = 8; map_[12] = 0; map_[13] = 1;
    JumpAt(0x396070, (void*)&Gate); JumpAt(0x397530, (void*)&Has); JumpAt(0x397A80, (void*)&One); JumpAt(0x1FA030, (void*)&Fill); JumpAt(0x349360, (void*)&Null); JumpAt(0x358E20, (void*)&Par); par[0x64 / 4] = 0.3f; JumpAt(0x395B40, (void*)&Ask); JumpAt(0x395930, (void*)&Nop); JumpAt(0x367A80, (void*)&False3);

    printf("== buttons, read by the game's own code\n");
    Buttons(); Ck(!*(DWORD*)(pad + 0x128), "nothing pressed: nothing");
    *(U64*)(dev + 0x108) = 1ull << 7; Buttons(); Ck((*(DWORD*)(pad + 0x128) & 0xF) == 1, "his attack button still comes through"); *(U64*)(dev + 0x108) = 0; Buttons();
    // his bag, of the game's own class, where the game keeps it
    bag = (BYTE*)calloc(1, 0x26000); *(void**)bag = E + 0x10C4408; *(void**)(bag + 0x25990) = calloc(1, 0x10000); items = ((void** (*)(void*, int))(E + 0x1B1C10))(bag, 4); spells = ((void** (*)(void*, int))(E + 0x1B1C10))(bag, 5); Ck((BYTE*)items == bag + 0x258C0 && (BYTE*)spells == bag + 0x25910, "the game's own lists of quick items and spells");
    static void *w1[40], *w2[8], *w3[8]; *(void**)(single + 0xA8) = w1; w1[2] = w2; w2[2] = w3; w3[2] = bag; Ck(Controls::Bag() == bag, "his bag is found, and is the right kind of thing"); w3[2] = w1; Ck(!Controls::Bag(), "something else there: not taken for it"); w3[2] = bag;
    { BYTE* now = E + 0x503620; JumpAt(0x503620, (void*)&Text); (void)now; }
    for (int i = 0; i < 24; i++) *(int*)(thing[i] + 0x14) = 1000 + i;
    items[0] = thing[0]; items[3] = thing[1]; items[7] = thing[2]; bag[0x259EE] = 0; bag[0x259EC] = 5; spells[0] = thing[10]; spells[1] = thing[10]; spells[3] = thing[11]; spells[4] = thing[12]; bag[0x259EF] = 0;
    hotkeyItem[0] = 1011; hotkeyItem[1] = 1001; hotkeyItem[2] = 1020;
    Buttons(); Ck(Press('2') == 1u << 13, "an item's hotkey presses the game's own item button"); t_key['2'] = true; Buttons(); Buttons(); Ck(!*(DWORD*)(pad + 0x128), "held: once only"); t_key['2'] = false; Buttons();
    Ck(Press('1') == 1u << 12, "a spell's hotkey presses its spell button"); Buttons(); Ck(!Press('3'), "one he does not have ready: nothing"); Buttons(); Ck(!Press('4'), "a key with nothing on it: nothing"); Buttons();
    t_menu = true; Ck(!Press('2'), "the configurator open: nothing"); t_menu = false; Buttons(); t_front = false; Ck(!Press('2'), "another window in front: nothing"); t_front = true; Buttons();
    chr[0x4CB] = 1; Ck(!Press('2'), "a game menu open: nothing"); chr[0x4CB] = 0; Buttons(); *(U64*)(pad + 0x10) = 2; Ck(!Press('2'), "that button switched off by the game: nothing"); *(U64*)(pad + 0x10) = 0; Buttons();
    static BYTE other[0x200]; t_key['2'] = true; ((void (*)(BYTE*, void*, const int*))(E + 0x364E40))(other, dev, map_); Ck(!*(DWORD*)(other + 0x128), "someone else's buttons: left alone"); t_key['2'] = false; Buttons();
    { Sleep(520); Buttons(); Controls::Choice c[24]; int n = Controls::Choices(c, 24); printf("   ready: %d - %s, %s ... %s\n", n, c[0].name, c[1].name, c[n - 1].name); Ck(n == 6 && c[0].id == 1010 && c[0].spell && c[1].id == 1011 && c[3].id == 1000 && !c[3].spell && !strcmp(c[0].name, "Dragon's 1010"), "what he has ready, each once, by the game's names"); char nm[56]; Controls::HotkeyName(2, nm, 56); Ck(!strcmp(nm, "Dragon's 1020"), "and the name of one he put away"); }

    printf("== one key, one spell or item, switched by the game's own code\n");
    auto item = [&]() { DWORD p = Press('2'); if (p) ((void (*)(BYTE*))(E + 0x1B27C0))(bag); Buttons(); Buttons(); Buttons(); return (int)(signed char)bag[0x259EE]; };
    auto spell = [&]() { DWORD p = Press('1'); if (p) ((void (*)(BYTE*))(E + 0x1B2870))(bag); Buttons(); Buttons(); Buttons(); return (int)(signed char)bag[0x259EF]; };
    int wrong = 0, tried = 0; for (int mask = 1; mask < 1024; mask++) for (int at = 0; at < 10; at++) { if (!(mask >> at & 1)) continue; for (int i = 0; i < 10; i++) items[i] = mask >> i & 1 ? thing[i] : nullptr;
        for (int to = 0; to < 10; to++) { hotkeyItem[1] = 1000 + to; bag[0x259EE] = (BYTE)at; const int got = item(); tried++; if (got != (mask >> to & 1 ? to : at)) wrong++; } }
    printf("   every set of 10 slots, from every slot to every other: %d tried, %d wrong\n", tried, wrong); Ck(!wrong, "exactly the item asked for; one not there changes nothing");
    wrong = tried = 0; srand(5); for (int k = 0; k < 60000; k++) { int n = 1 + rand() % 14, at; for (int i = 0; i < 14; i++) spells[i] = i < n && rand() % 4 ? thing[10 + (rand() % 4 ? i : 0)] : nullptr; at = rand() % n; if (!spells[at]) continue; bag[0x259EC] = (BYTE)n; tried++;
        const int to = rand() % 14; hotkeyItem[0] = 1010 + to; bool there = false; for (int i = 0; i < n; i++) there |= spells[i] == thing[10 + to]; void* now = spells[at];
        bag[0x259EF] = (BYTE)at; const int g = spell(); if (there ? g < 0 || g >= n || spells[g] != thing[10 + to] : g != at || spells[g] != now) wrong++; }
    printf("   %d sets of spells, some attuned twice: %d wrong\n", tried, wrong); Ck(!wrong, "exactly the spell asked for");
    { bag[0x259EC] = 3; spells[0] = thing[10]; spells[1] = thing[11]; spells[2] = thing[12]; bag[0x259EF] = 0; hotkeyItem[0] = 1012; Press('1'); for (int i = 0; i < 6; i++) Buttons(); ((void (*)(BYTE*))(E + 0x1B2870))(bag); Ck(bag[0x259EF] == 1, "the game's own next spell is still the next one"); }
    memset(items, 0, 80); bag[0x259EE] = 0xFF; hotkeyItem[1] = 1001; Ck(item() == -1, "no items at all: stays that way"); bag[0x259EC] = 0; bag[0x259EF] = 0xFF; Ck(spell() == -1, "no spells: stays that way"); memset(hotkeyItem, 0, sizeof hotkeyItem);

    printf("== the game's own shaking of the view\n"); {
        // One thing that shakes, as a heavy one of a map does, in the game's own list; the game's own code makes the turn of it.
        static BYTE rumble[0x100], op[0x800], frame[0x40]; static BYTE list[0x50 * 0x40 + 0x40]; static float still[12] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 }; void* const was = *(void**)(single + 0x88); *(void**)(single + 0x88) = rumble; *(void**)(rumble + 0x20) = list; *(void**)(frame + 0x10) = player; static float by = .02f; static int calls = 0;
        *(void**)(list + 0x28) = rumble; list[0x4C] = 1; JumpAt(0x4892E0, (void*)+[](BYTE*, float* o, float*) -> float* { calls++; o[0] = by; o[1] = by * .5f; o[2] = -by; o[3] = 0; return o; });
        memcpy(op + 0x10, still, 48); ((BYTE (*)(BYTE*, void*))(E + 0x49B770))(op, frame); float plain[12]; memcpy(plain, op + 0x10, 48); const auto turned = [&](const float* m) { return acosf(Clamp((m[0] + m[5] + m[10] - 1) / 2, -1, 1)) * 57.3f; }; printf("   the game turns the view by %.2f degrees\n", turned(plain)); Ck(turned(plain) > .3f && calls == 1, "the game's own code shakes the view");
        g_base = (decltype(g_base))E; InstallShake(); Ck(g_shakePatch.at == E + 0x49B15D, "the hook is where the follow camera asks for it"); typedef BYTE (*Fn)(BYTE*, void*); const Fn hooked = (Fn)(E + 0x49B162 + *(int*)(E + 0x49B15E));
        g_pivotFromBody = 0; memcpy(op + 0x10, still, 48); hooked(op, frame); Ck(!memcmp(op + 0x10, plain, 48), "third person: as the game has it"); g_pivotFromBody = 1; g_viewOurs = true; memcpy(op + 0x10, still, 48); SetShake(0); hooked(op, frame); Ck(!memcmp(op + 0x10, still, 48), "first person: the view stays perfectly still");
        SetShake(.5f); memcpy(op + 0x10, still, 48); hooked(op, frame); const float half = turned((float*)(op + 0x10)); const float* m = (float*)(op + 0x10); Ck(fabsf(half - turned(plain) / 2) < .03f && fabsf(m[0] * m[0] + m[1] * m[1] + m[2] * m[2] - 1) < 1e-4f && fabsf(m[4] * m[8] + m[5] * m[9] + m[6] * m[10]) < 1e-4f, "Screen Shake at 50%: half of it, and still a true turn"); SetShake(1); memcpy(op + 0x10, still, 48); hooked(op, frame); Ck(!memcmp(op + 0x10, plain, 48), "at 100%: the game's own");
        SetShake(0); Hooks::Take(g_shakePatch); Ck((U64)E + 0x49B162 + *(int*)(E + 0x49B15E) == (U64)E + 0x49B770, "taken out again: as it was"); g_pivotFromBody = 0; *(void**)(single + 0x88) = was; }
    printf("== a jump without running\n");
    {   // the game's own test for it, its own speed for the take-off, its own numbers for the player
        static BYTE ask[0x20], mv[0x80], shape[0x200], calc[0x20], load[0x40]; static void* vv[70]; static BYTE vo[0x10]; static bool stands = true; static float vel[4]; float out[4];
        *(void**)ask = player; void* const was[6] = { *(void**)(player + 0x48), *(void**)(player + 0x398), *(void**)(player + 0xE0), *(void**)(player + 0xB0), pv[0x240 / 8], *(void**)(player + 0x3A0) }; vv[0x1C8 / 8] = (void*)+[](void*, float* o) { memcpy(o, vel, 16); return o; }; *(void***)vo = vv; *(void**)(player + 0xE0) = vo;
        static void* cv[80]; memcpy(cv, E + 0x10E4EC8, sizeof cv); cv[0x100 / 8] = (void*)+[](void*) { return 3.45f; }; cv[0x260 / 8] = (void*)+[](BYTE*, float* o, float least, float most, float up) { const float s = fmaxf(least, fminf(most, sqrtf(vel[0] * vel[0] + vel[2] * vel[2]))); o[0] = s * .6f; o[1] = up; o[2] = s * .8f; o[3] = 0; };
        *(void**)calc = cv; *(void**)(calc + 8) = *(void**)(calc + 0x10) = player; *(void**)(player + 0x398) = calc; *(void**)(player + 0x48) = shape; *(float*)(shape + 0x12C) = 6; *(float*)(shape + 0x130) = 11; const float run = par[7]; par[7] = 4.4f; for (int i = 0; i < 7; i++) *(float*)(chr + 0x11C + i * 4) = 1;
        JumpAt(0x312AD0, (void*)+[](void*) -> BYTE* { memcpy(mv + 0x30, vel, 16); return mv; }); JumpAt(0x36DA20, (void*)+[](void*) { return stands; });
        auto may = [&](float speed, DWORD keys) { vel[0] = speed * .6f; vel[2] = speed * .8f; *(DWORD*)(pad + 0x128) = keys; return ((bool (*)(void*, BYTE*))(E + 0x38E810))(ask, pad); }; auto go = [&]() { ((float* (*)(BYTE*, float*))(E + 0x31E590))(calc, out); return sqrtf(out[0] * out[0] + out[2] * out[2]); };
        jumpAnytime = false; Ck(!may(0, 64) && !may(2, 64) && !may(4.3f, 64) && may(4.5f, 64) && !may(9, 0), "off: only at a run, as the game has it"); bool own = may(4.5f, 64); own &= fabsf(go() - 6) < .01f; own &= may(9, 64); Ck(own && fabsf(go() - 9) < .01f, "and with its own speed");
        jumpAnytime = true; bool ok = may(0, 64); float g0 = go(); Ck(ok && g0 == 0 && out[1] == 3.45f, "on, standing: straight up, the game's own height"); ok = may(2, 64); g0 = go(); Ck(ok && fabsf(g0 - 2) < .01f && out[1] == 3.45f, "walking: at his walking speed"); ok = may(4.5f, 64); g0 = go(); Ck(ok && fabsf(g0 - 6) < .01f, "running: the game's own jump, unchanged");
        Ck(!may(0, 0), "no button, no jump"); Ck(!may(0, 64 | 32) && may(5, 64 | 32), "roll and jump on one button: standing it is a roll, running a jump"); stands = false; Ck(!may(0, 64) && !may(9, 64), "not in the air"); stands = true; static BYTE npc[0x500]; *(void**)ask = player; may(0, 64); *(void**)(calc + 8) = npc; *(void**)(npc + 0xB8) = chr; *(void**)(npc + 0x48) = shape; Ck(fabsf(go() - 6) < .01f, "someone else's jump is left alone"); *(void**)(calc + 8) = player;
        Controls::Poll(); jumpAnytime = false; par[7] = run; *(void**)(player + 0x48) = was[0]; *(void**)(player + 0x398) = was[1]; *(void**)(player + 0xE0) = was[2]; *(void**)(player + 0xB0) = was[3]; *(DWORD*)(pad + 0x128) = 0;
    }
    printf("== the recommended controls\n"); using namespace Controls;
    static const Bind def[] = { {0x1A,0x56},{0x1B,0x64},{0x1C,0x63},{0x1D,0x65},{0x29,0x7D},{0xD,0x7E},{0xA,0x66},{0x1F,0x71},{0x1E,0x72},{0x16,0x5C},{0x17,0x6A},{0x18,0x69},{0x19,0x6B},{0xB,0x5D},{0x20,0x77},{0,0xBE},{1,0xC3},{3,0xC1},{2,0xC0},{7,0x68},{9,0x67},{6,0x5B},{8,0x5A},{0xE,0x57},{0xC,0x61},{0xF,0x76},{4,0x46},{5,0x59},{0x21,0xBE},{0x22,0xC3},{0x23,0xC0},{0x24,0xC1},{0x10,0x61},{0x11,0x53},{0x25,0xC0,0x2A},{0x26,0xC1,0x2A},{0x27,0x57},{0x28,0x76},
        {0xD,0xD},{0xA,2,0x2A},{0xB,2},{0,6},{1,7},{3,1,0x2B},{2,0,0x2B},{7,1},{9,0xC},{6,0},{8,0xB},{0xE,1,0x2A},{0xC,0,0x2A},{0xF,2,0x2B} };
    auto keyOf = [](const Bind* b, int n, int action) { int k = -1; for (int i = 0; i < n; i++) if (b[i].action == action && b[i].key >= 0x46) k = b[i].key; return k; };
    auto good = [&](const Bind* b, int n, const char* w) {
        bool ok = keyOf(b, n, 0xF) == 0x7D && keyOf(b, n, 0xC) == 0x57 && keyOf(b, n, 0xE) == 0x73 && keyOf(b, n, 0xA) == 0x7E && keyOf(b, n, 0xD) == 0x6F && keyOf(b, n, 0x11) == 0x55 && keyOf(b, n, 0x29) == 0x76 && n <= 0x40;
        for (int i = 0; i < n; i++) for (int k = 0; k < i; k++) if (b[i].key != 0xD && b[i].key != 0xFF && b[i].key == b[k].key && b[i].with == b[k].with && InMenus(b[i].action) == InMenus(b[k].action) && b[i].action != b[k].action) { printf("   key %x twice: %x %x\n", b[i].key, b[i].action, b[k].action); ok = false; }
        for (int i = 0; i < n; i++) if ((b[i].key == 0x66 || b[i].key == 0x54) && !b[i].with && !InMenus(b[i].action)) ok = false; Ck(ok, w); };
    Bind b[64]; int nb = sizeof def / sizeof *def; memcpy(b, def, sizeof def); int nn = Recommend(b, nb); good(b, nn, "from the game's defaults: every key as asked, none used twice, F and Tab free"); printf("   %d bindings, were %d\n", nn, nb);
    Ck(keyOf(b, nn, 0x1A) == 0x56 && keyOf(b, nn, 4) == 0x46 && keyOf(b, nn, 0x10) == 0x61 && keyOf(b, nn, 5) == 0x59, "moving, Esc, Enter and gestures as they were"); Ck(Has(b, nn, 0x10, 0x57) && Has(b, nn, 0x10, 0x61) && keyOf(b, nn, 0x27) == 0x58 && keyOf(b, nn, 0x28) == 0x76, "E confirms, and so does Enter; what E did in the menus is on R");
    for (int i = 0; i < nn; i++) if (b[i].action == 0x10) { Ck(b[i].key == 0x57, "E comes first, so it is the key the game names"); break; }
    { Bind again[64]; memcpy(again, b, sizeof b); const int n2 = Recommend(again, nn); Ck(n2 == nn && !memcmp(again, b, nn * sizeof(Bind)), "asked twice: the same"); }
    { static BYTE cfg[0x80], p2[0x288]; *(void**)(cfg + 0x60) = b; *(int*)(cfg + 0x68) = nn; ((void (*)(BYTE*, BYTE*))(E + 0xB09010))(p2, cfg); const BYTE* T = p2 + 0x269; int up = -1, dn = -1; for (int i = 0; i < 7; i++) { if (T[i * 4 + 1] == 3) up = i; if (T[i * 4 + 1] == 2) dn = i; }
      printf("   the game's own mouse table: with Ctrl, row %d right weapon, row %d left weapon; those rows alone: %d, %d; with Shift: left click %d, right click %d\n", up, dn, T[up * 4], T[dn * 4], T[2], T[6]); Ck(up >= 0 && dn >= 0 && T[up * 4] == 0 && T[dn * 4] == 1 && T[0] == 7 && T[4] == 6 && T[1] == 9 && T[5] == 8 && T[2] == 7 && T[6] == 6 && T[3] == 7 && T[7] == 6, "read by the game: left click right hand, right click left hand, Ctrl heavy, the same with Shift or Alt, Ctrl + wheel the weapons"); }
    int badSets = 0; for (int k = 0; k < 20000; k++) { memcpy(b, def, sizeof def); for (int i = 0; i < 12; i++) b[rand() % nb].key = rand() % 3 ? 0x46 + rand() % 0x40 : 0xD; int n2 = Recommend(b, nb); for (auto w : { std::pair<int, int>{ 0xF, 0x7D }, { 0xD, 0x6F }, { 0xC, 0x57 }, { 0x11, 0x55 }, { 0x10, 0x57 }, { 0x27, 0x58 } }) { bool h = false; int others = 0; for (int i = 0; i < n2; i++) { h |= b[i].action == w.first && b[i].key == w.second; others += b[i].key == w.second && !b[i].with && b[i].action != w.first && InMenus(b[i].action) == InMenus(w.first); } if ((!h && n2 < 64) || others) badSets++; } if (n2 > 64) badSets++; for (int i = 0; i < n2; i++) if ((unsigned)b[i].action > 0x30) badSets++; }
    Ck(!badSets, "from 20000 mixed-up sets of bindings too");
    // put in force on the game's thread
    static Bind live[64]; static int liveN; static BYTE G[0x100], cfg2[0x80], bo[0x20]; static void* gp[1]; memcpy(live, def, sizeof def); liveN = nb; *(void**)(E + 0x16751F8) = G; *(void**)(G + 0x60) = gp; gp[0] = bo; *(void**)(bo + 8) = cfg2; *(void**)(cfg2 + 0x60) = live; *(int*)(cfg2 + 0x68) = liveN;
    static int applied = 0; JumpAt(0xB084F0, (void*)+[](BYTE*, const Bind* l, int n) { applied++; memcpy(live, l, n * sizeof(Bind)); *(int*)(cfg2 + 0x68) = n; }); g_input = +[](BYTE*, float) -> U64 { return 7; };
    auto tick = [&]() { return ((U64 (*)(BYTE*, float))(E + 0xB08660))(nullptr, 0.016f); };
    keyboardPreset = 0; tick(); Ck(!applied, "not asked yet: nothing is touched"); kickKey = 'C'; UseRecommended(); Ck(tick() == 7 && applied == 1 && keyboardPreset == 1 && kickKey == 'F' && keyboardBefore != 0, "yes: put in force once, kick on F, the old set remembered"); good(live, *(int*)(cfg2 + 0x68), "and what is in force is right"); tick(); Ck(applied == 1, "only once"); Ck(keyboardVersion == 4 && doubleClickFix, "marked as the new set, every click counted"); kickKey = 'C';

    printf("== every new save\n");
    { static void* gv[40]; gv[0x100 / 8] = (void*)(E + 0x2EC290); *(void***)G = gv; static int freed = 0, given = 0; static void* hv[20]; static void* heap[1] = { hv };
      hv[0x18 / 8] = (void*)+[](void*, DWORD* o, int) -> DWORD* { *o = 1u << 5; return o; }; hv[0x68 / 8] = (void*)+[](void*, void* p) { freed++; free(p); };
      JumpAt(0x833DC0, (void*)+[]() -> void* { return heap; }); struct L { Bind *a, *z, *e; void* heap; };
      JumpAt(0x2EC290, (void*)+[](void*, L* l) { given++; l->a = (Bind*)malloc(sizeof def); memcpy(l->a, def, sizeof def); l->z = l->e = l->a + sizeof def / sizeof *def; });
      static BYTE opt[0x3C], pads[0x80]; *(void**)(cfg2 + 8) = pads; memset(opt, 0, sizeof opt); auto fresh = [&](const Bind* l, int n, int sense) { memcpy(live, l, n * sizeof(Bind)); *(int*)(cfg2 + 0x68) = n; for (int i = 0; i < 0x3C; i++) opt[i] = (BYTE)(i * 7 + 1); opt[0x14] = (BYTE)sense; opt[8] = 1; };
      static BYTE inner[8][0x80]; *(void**)bo = nullptr; w1[0xC8 / 8] = opt; (void)inner;
      auto go = [&](int ms) { const ULONGLONG t0 = GetTickCount64(); while (GetTickCount64() - t0 < (ULONGLONG)ms) { tick(); Sleep(10); } }; auto N = [&]() { return *(int*)(cfg2 + 0x68); };
      auto rest = [&]() { for (int i = 0; i < 0x3C; i++) if (i != 0x14 && i != 8 && opt[i] != (BYTE)(i * 7 + 1)) return false; return true; };
      void* const he = *(void**)(single + 0xD0); auto in = [&](bool y) { *(void**)(single + 0xD0) = y ? he : nullptr; };
      keyboardPreset = 1; keyboardBefore = 0; in(false); fresh(def, nb, 50); go(1200); good(live, N(), "a save with the game's own set: it has the recommended controls before he is in the world"); Ck(Has(live, N(), 0x10, 0x57), "with E to confirm"); Ck(opt[0x14] == 10 && rest(), "and the mouse one step above the lowest, nothing else in his settings touched"); Ck(opt[8] == 0, "auto-target is off, by the game's own setter"); Ck(given == 1 && freed == 1, "the game's list was asked for once and given back");
      const int once = applied; go(1200); in(true); go(3600); Ck(applied == once, "once a save"); opt[8] = 1; go(1200); in(false); go(700); in(true); go(3600); Ck(opt[8] == 1 && applied == once, "he turns auto-target on again: it stays on");
      in(false); go(600); fresh(def, nb, 50); in(true); go(1200); good(live, N(), "another new save in the same session, met when he is in the world already"); Ck(opt[0x14] == 10, "its mouse too");
      go(3000); opt[0x14] = 30; go(1100); Ck(keyboardSense == 30 && opt[0x14] == 30, "he moves the slider: it stays, and is what new saves get"); in(false); go(600); fresh(def, nb, 50); go(600); Ck(opt[0x14] == 30, "as here"); fresh(live, N(), 70); go(1100); Ck(opt[0x14] == 70, "a save with a sensitivity of its own keeps it"); keyboardSense = 10;
      { Bind mine[64]; memcpy(mine, def, sizeof def); mine[0].key = 0x6C; fresh(mine, nb, 50); const int a = applied; go(1200); in(true); go(1200); Ck(applied == a && !memcmp(live, mine, nb * sizeof(Bind)) && opt[0x14] == 50 && opt[8] == 1, "a save with keys of his own: not touched, nor its mouse, nor auto-target"); in(false); go(600); }
      { Bind two[64]; memcpy(two, def, sizeof def); int n = Recommend(two, nb); int k = 0; for (int i = 0; i < n; i++) { if (two[i].action == 0x10 && two[i].key == 0x57) two[i].key = 0x61; else if (two[i].action == 0x10) continue; if (two[i].action == 0x27) two[i].key = 0x57; two[k++] = two[i]; } two[0].key = 0x6C; fresh(two, k, 20); const int a = applied; keyboardVersion = 2; go(1200); Ck(applied == a + 1 && Has(live, N(), 0x10, 0x57) && Has(live, N(), 0x10, 0x61) && live[0].key == 0x6C && opt[0x14] == 20, "his save from before: E confirms now, the rest is as he had it"); good(live, N(), "and no key is used twice"); go(1200); Ck(applied == a + 1, "once"); }
      { Bind two[64]; memcpy(two, def, sizeof def); const int n = Recommend(two, nb); for (int i = 0; i < n; i++) if (two[i].action == 0x27) two[i].key = 0x73; fresh(two, n, 20); const int a = applied; keyboardVersion = 3; go(1200); Ck(applied == a + 1 && Has(live, N(), 0x27, 0x58) && !Has(live, N(), 0x27, 0x73) && Has(live, N(), 0xE, 0x73) && opt[8] == 0 && opt[0x14] == 20 && keyboardVersion == 4, "his save of today: R removes, C only uses an item, auto-target off"); go(1200); Ck(applied == a + 1, "once"); }
      in(true); go(3600); { const int a = applied; memcpy(live, def, sizeof def); *(int*)(cfg2 + 0x68) = nb; go(1200); in(false); go(700); in(true); go(1200); Ck(applied == a, "he resets the keys in the game's own screen: they stay reset"); }
      keyboardPreset = 2; in(false); go(600); fresh(def, nb, 50); const int a = applied; go(1200); Ck(applied == a && opt[0x14] == 50, "turned off: a new save keeps the game's own"); keyboardPreset = 1; UseRecommended(); go(100); Ck(applied == a + 1 && opt[0x14] == 10, "asked for again: in force at once, mouse too"); fresh(def, nb, 50); go(700); good(live, N(), "and on new saves again");
      in(true); gv[0x100 / 8] = nullptr; g_defaults = 0; kickKey = 'C'; keyboardBefore = 0; }

    { int left = 0, right = 0; for (int i = 0; i < nn; i++) { left += b[i].key == 0 || b[i].key == 0xB; right += b[i].key == 1 || b[i].key == 0xC; } printf("   entries on the left button %d, on the right %d (menus too)\n", left, right); }
    printf("== Tab, Esc and keys of ours\n");
    { // a frame of the game's input, from the place the hook is in to right behind it
      static BYTE p3[0x300], out[64]; *(void**)(p3 + 0x1F8) = cfg2; memset(E + 0xB09B5B + 18, 0xC3, 1);
      static const BYTE th[] = { 0x53,0x56,0x48,0x89,0xD6,0x48,0x89,0xCB,0x48,0xC7,0xC1,0x11,0x11,0,0,0x49,0xC7,0xC1,0x22,0x22,0,0,0x0F,0x10,0x0E,0x48,0x83,0xEC,0x30,0x48,0xB8,0x5B,0x9B,0xB0,0x40,1,0,0,0,0xFF,0xD0,0x48,0x83,0xC4,0x30,0x48,0x89,0x4E,0x10,0x4C,0x89,0x4E,0x18,0x0F,0x11,0x4E,0x20,0x5E,0x5B,0xC3 };
      BYTE* x = (BYTE*)VirtualAlloc(0, 4096, MEM_COMMIT, PAGE_EXECUTE_READWRITE); memcpy(x, th, sizeof th); auto run = (void (*)(BYTE*, BYTE*))x;
      auto frame = [&](U64 held) { *(U64*)(p3 + 8) = held; *(U64*)(p3 + 0x28) = 0x55; run(p3, out); return *(U64*)(p3 + 0x100); };
      memcpy(out, "0123456789abcdef", 16); Ck(frame(0x1234) == 0x1234 && *(U64*)(p3 + 0x120) == 0x55 && *(U64*)(out + 16) == 0x1111 && *(U64*)(out + 24) == 0x2222 && !memcmp(out + 32, out, 16), "nothing of ours held: the frame as the game made it, every register kept");
      const U64 START = 1ull << 4, BACK = 1ull << 0x11; static BYTE top[0x100]; static int upd, opened, which; upd = opened = 0;
      g_top = +[](BYTE*, float, void*) { upd++; }; JumpAt(0x21C70, (void*)&Nop); JumpAt(0xA6C30, (void*)&Nop); JumpAt(0xA6BB0, (void*)&Nop); static BYTE entry[8]; static void* ev[40]; ev[0x110 / 8] = (void*)+[](void*) -> int { return 0; }; *(void***)entry = ev; JumpAt(0xA66D0, (void*)+[](BYTE*) -> BYTE* { return entry; });
      JumpAt(0xA6090, (void*)+[](BYTE* t, int i) { opened++; which = i; *(void**)(t + 0x60) = t; });
      auto menu = [&]() { ((void (*)(BYTE*, float, void*))*(void**)(E + 0x10B6808))(top, 0.016f, nullptr); };
      Ck(*(void**)(E + 0x10B6808) == (void*)&Top, "the Start Menu's update is ours to follow"); keyboardPreset = 1; g_viewNow = 0;
      t_key[VK_ESCAPE] = true; Ck(frame(START) == START, "Esc while playing: the Start Menu, as before"); for (int i = 0; i < 3; i++) { menu(); if (frame(START) != START) Ck(false, "that same press does not go back"); } t_key[VK_ESCAPE] = false; frame(0);
      menu(); t_key[VK_ESCAPE] = true; Ck(frame(START) == BACK, "Esc in the menu: one step back"); t_key[VK_ESCAPE] = false; frame(0); Sleep(200); g_viewNow = 8; t_key[VK_ESCAPE] = true; Ck(frame(START) == BACK, "and in the equipment screen"); g_viewNow = 0; Ck(frame(START) == BACK, "still held when it has closed: it does not open again"); t_key[VK_ESCAPE] = false; frame(0);
      Sleep(200); t_creator = true; t_key[VK_ESCAPE] = true; Ck(frame(START) == START, "Esc in the character creator: finish, as its help line says"); t_key[VK_ESCAPE] = false; frame(0); t_box = true; t_key[VK_ESCAPE] = true; Ck(frame(START) == BACK, "with a box or a list open there: one step back"); t_box = false; Ck(frame(START) == BACK, "still held when it has closed: it does not ask again"); t_key[VK_ESCAPE] = false; frame(0); t_creator = false; Sleep(200);
      t_key[VK_TAB] = true; U64 f = frame(0); Ck(f == START, "Tab while playing opens the Start Menu"); Sleep(80); f = frame(0); Ck(!f, "with one short press"); menu(); Ck(!opened, "it opens first"); menu(); Ck(opened == 1 && which == 0, "then its first entry, Equipment"); for (int i = 0; i < 5; i++) menu(); Ck(opened == 1, "once"); t_key[VK_TAB] = false; frame(0);
      int presses = 0; bool was = false; t_key[VK_TAB] = true; for (int i = 0; i < 60; i++) { menu(); const bool b_ = (frame(0) & BACK) != 0; if (b_ && !was) { presses++; if (presses == 1) *(void**)(top + 0x60) = nullptr; } was = b_; Sleep(10); if (i == 5) t_key[VK_TAB] = false; } Ck(presses == 2, "Tab again: out of Equipment and out of the menu"); Sleep(320);
      frame(0); t_key[VK_MENU] = t_key[VK_TAB] = true; Ck(!frame(0), "Alt + Tab: nothing"); t_key[VK_MENU] = t_key[VK_TAB] = false; frame(0); g_wantEquipment = 0;
      keyboardPreset = 2; menu(); t_key[VK_ESCAPE] = t_key[VK_TAB] = true; Ck(frame(START) == START, "he kept his own controls: Esc and Tab are the game's"); t_key[VK_ESCAPE] = t_key[VK_TAB] = false; frame(0); Sleep(200);
      hotkeyItem[0] = 1010; hotkey[0] = 'E'; t_key['E'] = true; Ck(frame(1ull << 0xC | 1ull << 0x1A) == 1ull << 0x1A, "a hotkey on E does not interact as well"); menu(); Ck(frame(1ull << 0xC) == 1ull << 0xC, "in a menu that key is the game's"); t_key['E'] = false; hotkeyItem[0] = 0; hotkey[0] = '1'; Sleep(200);
      *(int*)p3 = 1; keyboardPreset = 1; t_key[VK_ESCAPE] = true; menu(); Ck(frame(START) == START, "a controller's buttons: left alone"); t_key[VK_ESCAPE] = false; keyboardPreset = 2; Controls::Poll(); }
    { keyboardPreset = 0; body[12] = 5; ULONGLONG t0 = GetTickCount64(); bool early = false; int asked_ = -1; while (GetTickCount64() - t0 < 7000) { Buttons(); int ms = (int)(GetTickCount64() - t0); if (ms < 2500 && ms > 2000) body[12] += 0.1f; if (AskNow()) { asked_ = ms; break; } early |= ms < 6000 && AskNow(); Sleep(15); } printf("   asked after %d ms\n", asked_); Ck(!early && asked_ > 6000, "the question comes once he has been in the world a while and stands still"); body[12] += 1; Buttons(); Ck(!AskNow(), "not while he walks"); keyboardPreset = 2; Ck(!AskNow(), "and never again once answered"); }

    { const int a = Prompts::t_plays; chr[0x4CB] = 1; Buttons(); Ck(Prompts::t_plays == a, "a menu is open, and the game reads the pad all the same: the prompts are told of no play"); chr[0x4CB] = 0; Buttons(); Ck(Prompts::t_plays == a + 1, "closed: they are"); }
    printf("== the kick, chosen by the game's own code\n"); for (int& h : have) h = 1;
    auto kick = [&]() { DWORD p = Press('C'); Ck(!p, "no button is pressed for it"); Queue(); };
    kick(); printf("   attack %X, hand %d\n", asked, askedHand); Ck(asked == 0x10 && askedHand == 1 && askedPress == 1, "standing: the guard break, right hand"); Ck(*(int*)(hand + 0xC0) == 0, "and out of the queue"); Buttons(); Queue(); Ck(!asked, "once");
    *(int*)(hand + 0xC0) = 2; Queue(); Ck(asked == 1, "a normal attack is still a normal attack"); Buttons();
    gate = false; kick(); Ck(!asked && *(int*)(hand + 0xC0) == 2 && fabsf(*(float*)(hand + 0xC4) - 0.3f) < 0.001f, "busy: it waits as long as any attack does"); for (int i = 0; i < 5; i++) { Buttons(); Queue(); } gate = true; Buttons(); Queue(); Ck(asked == 0x10, "and comes when he can"); Buttons();
    gate = false; kick(); *(U64*)(dev + 0x108) = 1ull << 7; Buttons(); *(U64*)(dev + 0x108) = 0; gate = true; *(int*)(hand + 0xC0) = 2; Queue(); Ck(asked == 1, "an attack pressed after it: that attack instead"); Buttons();
    *(int*)(stance + 0x10) = 3; kick(); Ck(asked == 0x11 && askedHand == 1, "both hands on the right weapon: the two-handed one"); Buttons();
    *(int*)(stance + 0x10) = 2; kick(); Ck(asked == 0x11 && askedHand == 0, "both hands on the left weapon: by that button"); Buttons();
    have[0x11] = 0; kick(); Ck(asked == 0x10, "a weapon without it uses the other"); Buttons(); *(int*)(stance + 0x10) = 1; have[0x10] = 0; kick(); Ck(!asked, "a weapon with none: no attack at all"); *(int*)(hand + 0xC0) = 0; Buttons();
    t_menu = true; Press('C'); Ck(!*(int*)(hand + 0xC0), "the configurator open: no kick"); t_menu = false; Buttons(); Controls::Poll();

    printf("== the equipment screen\n");
    { static BYTE ig[0x2000]; *(uintptr_t*)ig = (uintptr_t)g_base + RVA_INGAME_VTABLE; *(uintptr_t*)(ig + 0x1160) = (uintptr_t)g_base + RVA_MENU_CAMERA; static V3 eye, aim_; static bool his; his = true;
      auto look = [](BYTE* m, V3 e, V3 at) { V3 f = at - e; f = f * (1 / Length(f)); V3 r = Cross(V3{ 0, 1, 0 }, f); r = r * (1 / Length(r)); V3 u = Cross(f, r); float* o = (float*)m; memset(o, 0, 64); *(V3*)o = r; *(V3*)(o + 4) = u; *(V3*)(o + 8) = f; *(V3*)(o + 12) = e; o[15] = 1; }; static auto look_ = look;
      g_ingameUpdate = +[](unsigned char* op, float) { look_(op + 0x10, eye, aim_); look_(op + 0x1160 + 0x10, eye, aim_); }; g_headHaveF = false; float worst = 0, slip = 0, step = 0; int n = 0; const float keep = g_menuTurn; (void)keep; FirstPerson::Log = nullptr;
      for (int from = 0; from < 24; from++) for (int face = 0; face < 24; face++) { const float by = face * 0.2618f - 3.1f, a = from * 0.2618f; memset(body, 0, 64); body[0] = cosf(by); body[2] = -sinf(by); body[5] = 1; body[8] = sinf(by); body[10] = cosf(by); body[12] = 10; body[13] = 2; body[14] = -7; body[15] = 1; const V3 at = { 10, 2, -7 };
          eye = at + V3{ sinf(a) * 2.6f, 1.3f, cosf(a) * 2.6f }; aim_ = at + V3{ sinf(a + 1.57f) * 0.5f, 1.1f, cosf(a + 1.57f) * 0.5f }; g_pivotFromBody = 1; *(int*)(ig + 0xD0) = 0; *(int*)(ig + 0xD4) = 0; IngameUpdate(ig, 0.016f);
          float* m = (float*)(ig + 0x10); V3 last = *(V3*)(m + 12); const V3 native = last; *(int*)(ig + 0xD0) = 8; *(int*)(ig + 0xD4) = 1; *(int*)(ig + 0xD8) = 0; *(float*)(ig + 0xE0) = 0.3f;
          for (int i = 0; i < 90; i++) { const float left = 0.3f - i * 0.016f; *(float*)(ig + 0xDC) = left > 0 ? left : 0; if (left <= 0) *(int*)(ig + 0xD4) = 0; IngameUpdate(ig, 0.016f); const V3 e = *(V3*)(m + 12); step = max(step, Length(e - last)); last = e; }
          const V3 e = *(V3*)(m + 12) - at; float off = fabsf(WrapAngle(atan2f(e.x, e.z) - by)); worst = max(worst, off); n++;
          // the same picture: distance, height and where he is on the screen
          const V3 d0 = at - native, d1 = at - *(V3*)(m + 12); BYTE q[64]; look(q, native, aim_); for (int k = 0; k < 3; k++) slip = max(slip, fabsf(Dot(d0, *(V3*)((float*)q + k * 4)) - Dot(d1, *(V3*)(m + k * 4))));
          if (!from && !face) { // the right stick, once it is open
              for (int i = 0; i < 20; i++) IngameUpdate(ig, 0.016f); const V3 e0 = *(V3*)(m + 12) - at; eye = at + V3{ sinf(a + 0.8f) * 2.6f, 1.3f, cosf(a + 0.8f) * 2.6f }; for (int i = 0; i < 60; i++) IngameUpdate(ig, 0.016f); const V3 e1 = *(V3*)(m + 12) - at; Ck(fabsf(WrapAngle(atan2f(e1.x, e1.z) - atan2f(e0.x, e0.z)) - 0.8f) < 0.01f, "the right stick turns the view around him as the game does"); }
          g_pivotFromBody = 0; IngameUpdate(ig, 0.016f); if (Length(*(V3*)(m + 12) - eye) > 1e-5f) Ck(false, "third person: the game's own"); }
      printf("   %d openings, his back or side or face to the camera: at most %.1f deg from in front of his face, he moves %.4f m on the screen, largest step %.2f m\n", n, worst * 57.3f, slip, step); Ck(worst < 0.36f, "his face, every time"); Ck(slip < 0.001f, "the same picture, only from the front"); Ck(step < 0.9f, "no jump on the way"); g_pivotFromBody = 1; FirstPerson::Log = SayT; }

    printf("== his head: out of his view, in his shadow\n");
    { InstallSkins(); Ck(g_skinsReady, "the game's three draw calls are where they were measured");
      // The bones of the game's own models BD_1010_M, HD_1010_M, FG_1001_M and a pair of boots, by their parents. A face or helmet whose head is none is NOT drawn by the game.
      struct Kind { int n; short up[24]; int head; bool whole; };
      static const Kind KIND[5] = { { 24, { -1,0,1,2,3,4,5,4,7,8,9,8,8,4,13,14,15,14,14,2,2,0,0,5 }, 6, false }, { 11, { -1,0,1,2,3,4,5,6,6,6,0 }, 6, true }, { 12, { -1,0,1,2,3,4,2,6,7,0,0,0 }, -1, false }, { 8, { -1,0,1,2,3,4,5,6 }, 7, true }, { 24, { -1,0,1,2,3,4,5,4,7,8,9,8,8,4,13,14,15,14,14,2,2,0,0,5 }, 6, false } };
      struct Item { __declspec(align(16)) BYTE c[0x300]; float pal[40][12], own[40][12], rel[40][12]; BoneLink link[40]; __declspec(align(16)) BYTE skel[0x40]; bool gone[40]; int n; float t; }; static Item it[5]; static BYTE pose[5][0x40], list[0x200]; static float& hv = *(float*)(player + OFF_HEAD_IN_PLAYER); hv = 0; static int fr = 100; static int& gf = *(int*)(single + 0x104);
      static float when = 0;
      for (int k = 0; k < 5; k++) { Item& i = it[k]; i.n = KIND[k].n; memset(i.link, -1, sizeof i.link); for (int b = 0; b < i.n; b++) { i.link[b].parent = KIND[k].up[b]; const bool under = KIND[k].head >= 0 && (b == KIND[k].head || (b > KIND[k].head && KIND[k].up[b] >= 0 && i.gone[KIND[k].up[b]])); i.gone[b] = under; }
        *(void**)(i.skel + 0x20) = i.link; *(void**)(i.c + 0x78) = i.skel; *(int*)(i.c + 0x80) = i.n; *(void**)(i.c + 0x90) = i.rel; *(void**)(i.c + 0x98) = i.own; *(void**)(i.c + 0xA8) = i.pal;
        static BYTE nobody[0x400]; *(void**)(pose[k] + 8) = k < 4 ? (void*)player : (void*)nobody; *(void**)(pose[k] + 0x18) = i.c; }
      const auto hides = [&](int k, int b) { return k < 4 && (KIND[k].whole || it[k].gone[b]); };          // what must be missing from his view
      g_poseUpdate = +[](unsigned char* self, void*, void*, void*) -> void* { for (int k = 0; k < 5; k++) if (self == pose[k]) { Item& i = it[k]; for (int b = 0; b < i.n; b++) for (int f = 0; f < 12; f++) { float v = when + k * 100 + b * 3 + f; const bool none = k < 4 && hv != hv; i.rel[b][f] = none && b == KIND[k].head && f < 3 ? hv : v; if (none && i.gone[b]) v = hv; i.pal[b][f] = v; i.own[b][f] = v; } } return nullptr; };
      g_pivotFromBody = 0; g_hideHead = true; g_viewOurs = true; g_headTaken = false; int worn = 3;      // the face comes later
      auto frame = [&]() { gf = ++fr; when = fr * 0.01f; g_eyesPlacedMs = GetTickCount64(); for (int k = 0; k < 5; k++) if (k != 3 || worn == 4) PoseUpdate(pose[k], 0, 0, 0); };
      static const float *gotPal, *gotOwn; static BYTE* gotPiece; g_drawOne = g_drawNow = +[](unsigned char* p, unsigned char*, U64) -> U64 { gotPiece = p; gotPal = *(float**)(p + 0xA8); gotOwn = *(float**)(p + 0x98); return 5; };
      static float seen[40][12], seenOwn[40][12];
      auto draw = [&](int k, int kind, bool now) { *(int*)(list + 0x114) = kind; gotPal = nullptr; U64 r = ((DrawFn)(E + (now ? RVA_DRAW_NOW : RVA_DRAW_ONE)))(it[k].c, list, 9); memcpy(seen, gotPal, it[k].n * 48); memcpy(seenOwn, gotOwn, it[k].n * 48); return r == 5; };
      auto check = [&](int k, const float (*p)[12], bool gone) { int bad_ = 0; for (int b = 0; b < it[k].n; b++) for (int f = 0; f < 12; f++) { const bool h = gone && hides(k, b); if (h ? p[b][f] == p[b][f] : p[b][f] != it[k].pal[b][f]) bad_++; } return !bad_; };
      // What reaches the screen this frame: is any of his head on it? A whole piece without a head bone is dropped by the game.
      auto onScreen = [&](int k) { if (KIND[k].whole && hv != hv) return false; draw(k, 0x22, false); for (int b = 0; b < it[k].n; b++) if ((KIND[k].whole || it[k].gone[b]) && seen[b][0] == seen[b][0]) return true; return false; };
      // the batch's place, called with the registers it has there
      static const BYTE th[] = { 0x57,0x56,0x41,0x54,0x48,0x89,0xCF,0x48,0x89,0xD6,0x45,0x89,0xC4,0x48,0x81,0xEC,0xA0,0,0,0,0x48,0xB8,0x16,0x30,0x2F,0x40,1,0,0,0,0xFF,0xE0,0x0F,0x94,0xC2,0x48,0x8B,0x44,0x24,0x78,0x48,0x81,0xC4,0xA0,0,0,0,0x0F,0xB6,0xD2,0x48,0xC1,0xE2,0x3F,0x48,0x09,0xD0,0x41,0x5C,0x5E,0x5F,0xC3 };
      BYTE* x = (BYTE*)VirtualAlloc(0, 4096, MEM_COMMIT, PAGE_EXECUTE_READWRITE); memcpy(x, th, sizeof th); { const BYTE j[6] = { 0xFF, 0x25, 0, 0, 0, 0 }; const U64 to = (U64)x + 32; memcpy(E + 0x2F3026, j, 6); memcpy(E + 0x2F302C, &to, 8); } auto note = [&](int k, int kind, int lod, bool* five) { *(int*)(list + 0x114) = kind; U64 r = ((U64 (*)(BYTE*, BYTE*, int))x)(it[k].c, list, lod); *five = r >> 63; return (const float (*)[12])(r & ~(1ull << 63)); };
      worn = 4; frame(); Ck(hv != hv && g_headMode == HEAD_LEARN, "first: gone everywhere, for a moment"); int took = 0, shown = 0; while (g_headMode == HEAD_LEARN && took < 100) { frame(); took++; for (int k = 0; k < 4; k++) shown += onScreen(k); } printf("   learned in %d frames, nothing drawn of his face meanwhile\n", took); Ck(g_headMode == HEAD_SPLIT && took < 8, "then learned, without a single draw of the face"); frame(); Ck(hv == 0.0f, "his head is back in the game's own numbers");
      for (int i = 0; i < 300; i++) { frame(); for (int k = 0; k < 4; k++) shown += onScreen(k); } Ck(!shown && g_headMode == HEAD_SPLIT, "300 frames: face, helmet and neck never on his screen"); Ck(onScreen(4), "someone else keeps his head");
      bool ok = true, sh = true, bat = true, fl = true, bs = true; for (int i = 0; i < 40; i++) { frame(); for (int k = 0; k < 5; k++) { const bool his = k < 4; for (int kind : { 0x22, 0, 0x1F, 0x30 }) { draw(k, kind, false); ok &= check(k, seen, his) && check(k, seenOwn, his); } draw(k, 0, true); ok &= check(k, seen, his); for (int kind : { 2, 9, 0x1E }) { draw(k, kind, false); sh &= gotPiece == it[k].c && check(k, seen, false); }
          bool five; auto p = note(k, 0x22, 5, &five); bat &= check(k, p, his); fl &= five; p = note(k, 0x1E, 2, &five); bs &= p == it[k].pal; fl &= !five; } }
      Ck(ok, "his view: face, helmet and neck gone, arms, body and boots whole, others untouched"); Ck(sh, "his shadow: the real head"); Ck(bat, "a batch for his view: gone too"); Ck(bs, "a batch for his shadow: the real head"); Ck(fl, "and the comparison behind that place still holds");
      { bool five; auto p = note(1, 0x22, 0, &five); static float was[40][12]; memcpy(was, p, 11 * 48); frame(); draw(1, 0x22, false); frame(); draw(1, 0x22, false); Ck(!memcmp(was, p, 11 * 48), "a batch noted earlier still has its own frame's bones"); }
      g_viewOurs = false; frame(); Ck(hv == 0 && g_headMode == HEAD_SHOWN && onScreen(0) && onScreen(1) && onScreen(3), "seen from outside: the head is there"); g_viewOurs = true;
      // The level editor's camera: the game's camera manager says another one, or the editor says so itself.
      { static BYTE ing[0x1200], man[0x100]; *(uintptr_t*)ing = g_base + RVA_INGAME_VTABLE; void* const was = *(void**)(single + 0x20); const auto up = g_ingameUpdate; *(void**)(single + 0x20) = man; if (!up) g_ingameUpdate = +[](unsigned char*, float) {}; int& cam = *(int*)(man + 0x48); const float sp = g_camSpeed; const bool act = g_actionFree; const auto gone = [&]() { for (int i = 0; i < 14; i++) frame(); return g_headMode == HEAD_SPLIT && !onScreen(0) && !onScreen(1); }; const auto there = [&]() { frame(); return hv == 0 && g_headMode == HEAD_SHOWN && onScreen(0) && onScreen(1); };
        cam = 2; ReadView(ing, 0.016f); Ck(g_viewOurs && gone(), "the player's camera: his eyes"); cam = 0; ReadView(ing, 0.016f); Ck(!g_viewOurs && there(), "the free camera: his head is there");
        DS2Configurator_StandAside(1); g_actionFree = true; g_camSpeed = 4; for (int i = 0; i < 1200; i++) ReadView(ing, 0.016f); Ck(!g_viewOurs && there(), "the editor opened while he ran, for 19 seconds: still not taken for his eyes"); cam = 2; ReadView(ing, 0.016f); Ck(!g_viewOurs && there(), "it is the editor's until the editor says otherwise");
        DS2Configurator_StandAside(0); ReadView(ing, 0.016f); Ck(g_viewOurs && gone(), "closed: his eyes again"); g_camSpeed = sp; g_actionFree = act; g_ingameUpdate = up; *(void**)(single + 0x20) = was; g_viewNow = 0; g_viewOurs = true; }
      worn = 3; shown = 0; for (int i = 0; i < 14; i++) { frame(); for (int k = 0; k < 3; k++) shown += onScreen(k); } Ck(!shown && g_headMode == HEAD_SPLIT, "back in his eyes: gone from the first frame"); worn = 4; for (int i = 0; i < 14; i++) { frame(); shown += onScreen(3); } printf("   a face that came late: seen for %d frames\n", shown); Ck(shown <= 1 && g_headMode == HEAD_SPLIT && !onScreen(3), "a face that comes late is hidden as well"); draw(3, 5, false); Ck(check(3, seen, false), "but not from the light");
      { int again = 0; for (int i = 0; i < 200; i++) { frame(); again += g_headMode != HEAD_SPLIT; } Ck(again == 0, "and then it stays learned"); }
      { g_viewOurs = false; frame(); g_viewOurs = true; for (int k = 0; k < 4; k++) for (int b = 0; b < it[k].n; b++) it[k].pal[b][0] = 1; for (int i = 0; i < 300; i++) frame(); shown = 0; for (int i = 0; i < 40; i++) { frame(); for (int k = 0; k < 4; k++) shown += onScreen(k); } Ck(!shown && g_headMode == HEAD_SPLIT, "a new game: 300 frames behind a loading screen, then nothing of his head to be seen"); }
      // The game makes another character from him while he is hidden: it starts out with a hidden head.
      t_creator = true; frame(); Ck(hv == 0 && onScreen(0) && onScreen(1) && onScreen(3) && !ShowReticle(), "in the character creator: his head is there, no reticle"); hv = NAN; frame(); Ck(hv == 0, "a character made from him while hidden gets his head back"); t_creator = false; for (int i = 0; i < 14; i++) frame();
      { const auto pf = g_pivotFromBody; const bool vh = g_viewHave, im = g_inMenu, av = g_aimView; const float na = g_natural; const auto frame = [&] { g_pivotFromBody = 1; g_viewHave = true; g_inMenu = g_aimView = false; g_natural = 0; g_eyesPlacedMs = GetTickCount64(); }; frame(); Ck(ShowReticle(), "in play, with the HUD on screen: the reticle is there"); t_hud = false; frame(); Ck(!ShowReticle(), "the game hides its HUD: no reticle"); t_hud = true; frame(); Ck(ShowReticle(), "the HUD is back: so is the reticle");
        DS2Configurator_StandAside(1); frame(); Ck(!ShowReticle(), "the level editor opens again after a Playtest: no reticle"); DS2Configurator_StandAside(0); frame(); Ck(ShowReticle(), "back in play: the reticle is there"); g_pivotFromBody = pf; g_viewHave = vh; g_inMenu = im; g_aimView = av; g_natural = na; }
      std::thread th4[4]; static volatile LONG torn = 0; for (auto& t : th4) t = std::thread([&]() { for (int i = 0; i < 20000; i++) { const float* b = nullptr; if (HeadAway(it[1].c, 0x22, &b, nullptr) && (b[0] == b[0])) InterlockedIncrement(&torn); } }); for (auto& t : th4) t.join(); Ck(!torn, "four threads drawing at once");
      { LARGE_INTEGER f, a, b_; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&a); const float* b = nullptr; for (int i = 0; i < 100000; i++) HeadAway(it[0].c, 0x22, &b, nullptr); QueryPerformanceCounter(&b_); printf("   a draw costs %.2f microseconds more\n", (b_.QuadPart - a.QuadPart) * 1e6 / f.QuadPart / 100000); }
      g_hideHead = false; frame(); Ck(hv == 0 && g_headMode == HEAD_SHOWN, "off: as the game has it"); }
    Controls::Remove(); for (auto& p : g_skinPatch) Hooks::Take(p); Ck(!memcmp(E + 0xB09B5B, Controls::HELD_IS, 18) && !memcmp(E + RVA_DRAW_NOTE, DRAW_NOTE_IS, 16) && !memcmp(E + RVA_DRAW_ONE, DRAW_ONE_IS, 14), "taken out again: the game as it was");
    printf(bad ? "%d FAILED\n" : "all passed\n", bad); return bad;
}
