// hud.cpp against the game's own code: the exe is mapped (not started), its real
// scene, root and update functions are called, and what a root hands to the things
// under it is compared with where the element should be.
#include <windows.h>
#include <cstdio>
#include <cstdarg>
#include <cmath>
#include <malloc.h>
#include <string>
#include <vector>
#include "hud.h"
#include "files/dcx.h"
#include "files/bnd.h"
#include "files/ds2archive.h"
#include "settings.h"
bool cutsceneLetterboxing = true, spellMana = false, manaSecond = true; float hudScale = 1, hudMargin = 1, hudX[6], hudY[6];
typedef unsigned long long U64;
static void Say(const char* f, ...) { va_list a; va_start(a, f); printf("  log: "); vprintf(f, a); va_end(a); printf("\n"); }
static int fails = 0; static void Check(bool ok, const char* w) { printf("  %s  %s\n", ok ? "ok  " : "FAIL", w); if (!ok) fails++; }
static float got[12]; static int gotDirty, calls;
static void Child(void*, float, int dirty, float* m) { memcpy(got, m, 48); gotDirty = dirty; calls++; }
static U64 Ret(void*) { return 7; }
static LONG WINAPI Crash(EXCEPTION_POINTERS* e) { printf("CRASH %lx at %p\n", e->ExceptionRecord->ExceptionCode, e->ExceptionRecord->ExceptionAddress); fflush(stdout); TerminateProcess(GetCurrentProcess(), 9); return 0; }
static size_t g_len = 0;
// A scene as the game builds it: the layout out of the player's own install, put together by the game's own code (0xB50F20).
static BYTE* Layout(const char* exe, const char* name) {
    std::string dir = exe, why; dir.resize(dir.find_last_of('\\') + 1); souls::Ds2Archive arc; souls::Bytes packed, raw; std::vector<souls::BndEntry> in;
    const souls::Ds2Entry* const e = arc.Open(dir, "GameDataEbl", &why) ? arc.Find("/menu/01.febnd.dcx") : nullptr;
    if (!e || !arc.Read(*e, packed, &why) || !souls::Decompress(packed.data(), packed.size(), raw, nullptr, &why) || !souls::ReadBnd(raw.data(), raw.size(), in, &why)) { printf("  %s\n", why.c_str()); return nullptr; }
    for (const auto& f : in) if (f.size > 0x60 && std::string(f.name.begin(), f.name.end()).find(name) != std::string::npos) { BYTE* const d = (BYTE*)_aligned_malloc(f.size, 16); memcpy(d, f.data, f.size); g_len = f.size; return d; }
    printf("  no %s\n", name); return nullptr;
}
static void* Room(void*, size_t n, size_t) { void* const p = _aligned_malloc(n + 1, 16); memset(p, 0, n + 1); return p; }
static void Free(void*, void* p) { _aligned_free(p); }
static bool Build(U64 b, BYTE* layout, int scene, BYTE* control, BYTE* root) {
    static void* table[32]; for (auto& v : table) v = (void*)&Ret; table[9] = table[10] = (void*)&Room; table[13] = (void*)&Free; static void* heap[1] = { table }; static BYTE sheets[64 * 24]; static U64 set[2][2]; static BYTE* had[2]; int k = had[0] && had[0] != layout; 
    if (had[k] != layout) { had[k] = layout; if (!((bool(*)(void*, void*, int))(b + 0xB546A0))(set[k], layout, (int)g_len)) return false; }
    for (int i = 0; i < *(unsigned short*)(layout + 0x50); ++i) { BYTE* const s = *(BYTE**)(layout + 0x28) + 0x28 * i; if (*(int*)s != scene) continue;
        *(void**)(control + 8) = heap; *(void**)(control + 0x18) = sheets; *(int*)(control + 0x24) = 0; control[0x28] = 0; *(void**)(root + 0x38) = nullptr; return ((bool(*)(void*, void*, void*, void*))(b + 0xB50F20))(control, set[k], *(void**)(s + 8), root); }
    return false;
}
// The way to one thing in it, by hand: "46/45/11" sprites, their places on the way.
static BYTE* At(U64 b, BYTE* p, std::initializer_list<int> ids, BYTE** place = nullptr) {
    for (int id : ids) { BYTE* next = nullptr; for (BYTE* c = *(BYTE**)(p + 0x38); c && !next; c = *(BYTE**)(c + 0x28)) { const bool in = *(U64*)c == b + 0x11DDFA8; BYTE* const is = in ? *(BYTE**)(c + 0x38) : c; const bool shape = *(U64*)is == b + 0x11DEA18; if (**(unsigned short**)(is + (shape ? 0x40 : 0x48)) == id) { next = is; if (place) *place = in ? c : nullptr; } } if (!next) return nullptr; p = next; }
    return p;
}
static void Stand(U64 b, BYTE* p) { const U64 t = *(U64*)p - b; if (t == 0x11DEA18 || t == 0x11DE848) return; if (t != 0x11DDFA8) (*(void(***)(BYTE*, float, bool))p)[0xB8 / 8](p, 1, true); for (BYTE* c = *(BYTE**)(p + 0x38); c; c = *(BYTE**)(c + 0x28)) Stand(b, c); }
struct Fake { alignas(16) BYTE root[0x90], control[0x40], scene[0x40], owner[0x200]; void* childTable[64]; BYTE child[0x60]; };
int main(int, char** a) {
    setvbuf(stdout, 0, _IONBF, 0); SetUnhandledExceptionFilter(Crash);
    HMODULE x = LoadLibraryExA(a[1], nullptr, DONT_RESOLVE_DLL_REFERENCES); if (!x) { printf("not mapped %lu\n", GetLastError()); return 1; }
    const U64 b = (U64)x;
    // were its addresses moved with it? a table entry must point back into it
    const U64 slot = *(U64*)(b + 0x11DE158 + 0x168); printf("  mapped at %llx, update of a root at exe+%llx\n", b, slot - b);
    Check(slot - b == 0xB6BC40, "the exe is mapped with its addresses right");
    BYTE before[2][18]; memcpy(before[0], (void*)(b + 0xB508E0), 14); memcpy(before[1], (void*)(b + 0x505C50), 18);
    Hud::Install(b, &Say); Hud::Three(true);
    Check(memcmp(before[0], (void*)(b + 0xB508E0), 14) && memcmp(before[1], (void*)(b + 0x505C50), 18), "both hooks are in");
    const struct { const char* n; U64 table; int e; float x, y; } T[] = { { "health", 0x10FAB70, 0, 0, 0 }, { "keyword icon", 0x10FA720, 0, 145.7f, 128.2f }, { "effects", 0x10B1278, 1, 0, 0 }, { "equipment", 0x10FACD8, 2, 15, -5 },
        { "souls", 0x10FAD70, 3, 0, 0 }, { "boss 1", 0x10B0C68, 4, 4.4f, -7.6f }, { "boss 2", 0x10B0C68, 4, 4.4f, -56.8f }, { "buildup", 0x10FA810, 5, 0, 0 }, { "something else", 0x10FA7E0, -1, 10, 20 } };
    static Fake f[9]; bool put = true, plain = true, same = true, scaled = true, quiet = true, ret = true;
    auto Make = [&](int i) {
        Fake& k = f[i]; memset(&k, 0, sizeof k);
        ((void*(*)(void*))(b + 0xB6B730))(k.root);                       // the game's own root, and its layout record
        BYTE rec[40] = {}; *(float*)(rec + 0x10) = T[i].x; *(float*)(rec + 0x14) = T[i].y; ((void(*)(void*, void*))(b + 0xB6BAE0))(k.root, rec);
        k.root[0x88] = 1; k.root[0x31] = 0x11;
        for (auto& c : k.childTable) c = (void*)&Ret; k.childTable[0x168 / 8] = (void*)&Child; *(void**)k.child = k.childTable; *(void**)(k.root + 0x38) = k.child;
        *(float*)(k.control + 0x38) = 1 / 30.f; *(void**)(k.control + 0x30) = k.root; *(void**)(k.scene + 0x28) = k.control;
        U64* t = (U64*)(b + T[i].table); DWORD old; VirtualProtect(t, 48, PAGE_READWRITE, &old); t[2] = (U64)&Ret;           // the element's own setup is not part of this
        *(U64*)k.owner = b + T[i].table;
        // opened with no file: the game's code gives it no scene, then we do
        ret &= ((U64(*)(void*, void*, void*, unsigned, unsigned, int))(b + 0x505C50))(k.owner, nullptr, nullptr, 0, 0x11, 0) == 7 && *(U64*)(k.owner + 8) == 0;
        *(void**)(k.owner + 8) = k.scene;
    };
    auto Tick = [&](int i) { calls = 0; ((void(*)(void*, float))(b + 0xB508E0))(f[i].control, 0.016f); };
    for (int i = 0; i < 9; i++) Make(i);
    Check(ret, "opening an element still runs the game's own code");
    for (int i = 0; i < 9; i++) { Tick(i); plain &= calls == 1 && got[0] == 1 && got[5] == 1 && fabsf(got[3] - T[i].x) < 1e-3f && fabsf(got[7] - T[i].y) < 1e-3f && got[1] == 0; }
    Check(plain, "at default settings every element is exactly where the game has it");
    auto Right = [&](int i) { float k, x, y; if (T[i].e < 0) { k = 1; x = y = 0; } else Hud::Placed(T[i].e, k, x, y); return fabsf(got[0] - k) < 1e-5f && fabsf(got[5] - k) < 1e-5f && fabsf(got[3] - (T[i].x * k + x)) < 2e-3f && fabsf(got[7] - (T[i].y * k + y)) < 2e-3f; };
    hudScale = 1.5f; hudMargin = 0.4f; hudX[2] = 30; hudY[3] = -100;
    for (int r = 0; r < 500; r++) for (int i = 0; i < 9; i++) { Tick(i); put &= Right(i); if (r == 0) scaled &= T[i].e < 0 || (gotDirty & 7) == 7; if (r > 1) quiet &= !gotDirty; }
    Check(put, "scale, margin and drag: all in place for 500 frames, nothing adds up"); Check(scaled, "a change is handed down the frame it is made"); Check(quiet, "and nothing is redone while nothing changes");
    // the game sets a root itself, with its own function
    float m[12] = { 1,0,0,50, 0,1,0,60, 0,0,1,0 }; ((void(*)(void*, void*, bool))(b + 0xB6BAB0))(f[4].root, m, false); float k, px, py; Hud::Placed(3, k, px, py);
    for (int r = 0; r < 5; r++) Tick(4); Check(fabsf(got[3] - (50 * k + px)) < 1e-3f && fabsf(got[7] - (60 * k + py)) < 1e-3f && got[0] == 1.5f, "the game moves one itself: ours is added to that");
    f[5].root[0x88] = 0; hudScale = 0.8f; Tick(5); Check(calls == 0, "a hidden one stays hidden"); f[5].root[0x88] = 1; Tick(5); Check(calls == 1 && Right(5) && (gotDirty & 7) == 7, "and is in place when it is shown again");
    {   // hidden the game's way: its own two functions, on every element
        auto Hide = [&](U64 fn) { for (int i = 0; i < 9; i++) ((void(*)(void*))(b + fn))(f[i].owner); }; auto All = [&] { for (int i = 0; i < 9; i++) Tick(i); }; bool in, out, twice, one;
        All(); in = Hud::Shown(); Hide(0x505D30); Sleep(200); All(); out = !Hud::Shown(); Hide(0x505D30); Hide(0x505D20); All(); twice = !Hud::Shown(); Hide(0x505D20); All(); in &= Hud::Shown();
        Sleep(200); Tick(5); Tick(6); one = !Hud::Shown(); All(); for (int i : { 0, 1, 3, 4 }) f[i].root[0x88] = 0; Sleep(200); All(); one &= !Hud::Shown(); for (int i : { 0, 1, 3, 4 }) f[i].root[0x88] = 1; All(); one &= Hud::Shown();
        Check(in, "the bars are up: the HUD counts as shown"); Check(out, "hidden by the game's own function: it does not"); Check(twice, "hidden twice and shown once: still hidden"); Check(one, "a boss bar alone is no HUD, and one hidden by itself does not count");
    }
    // closed and opened again, a loading screen later
    for (int r = 0; r < 40; r++) for (int i = 0; i < 9; i++) { *(void**)(f[i].owner + 8) = nullptr; Tick(i); Make(i); Tick(i); put &= Right(i); }
    Check(put, "closed and opened 40 times: still in place");
    hudScale = NAN; hudMargin = 1; hudX[2] = hudY[3] = 0; for (int i = 0; i < 9; i++) { Tick(i); same &= got[0] == 1 && fabsf(got[3] - T[i].x) < 1e-3f; } hudScale = 1; for (int i = 0; i < 9; i++) { Tick(i); same &= got[0] == 1 && got[3] == T[i].x && got[7] == T[i].y; }
    Check(same, "back at the defaults it is exactly the game's again");
    {   // the MP bar: what is under the bars makes room, nothing else moves, and back
        static int turns = 0; static float time = 0; Hud::OnBars([](float dt) { ++turns; time = dt; }); bool room = true, back = true; hudScale = 1.2f; spellMana = true;
        for (int r = 0; r < 50; r++) for (int i = 0; i < 9; i++) { Tick(i); float k = 1, x = 0, y = 0; const float down = i == 1 || i == 2 ? Hud::MANA_BAR / 2 * 1.2f : 0; if (T[i].e >= 0) { spellMana = false; Hud::Placed(T[i].e, k, x, y); spellMana = true; } room &= fabsf(got[3] - (T[i].x * k + x)) < 2e-3f && fabsf(got[7] - (T[i].y * k + y + down)) < 2e-3f; }
        Check(room, "with an MP bar: the effects and the icon under the bars are half a bar lower, nothing else moved"); Check(turns == 50 && fabsf(time - .016f) < 1e-6f, "it is told of every update of the bars, once"); Check(Hud::BarsShown(), "and they count as shown");
        for (int i : { 1, 3, 4 }) Tick(i); f[0].root[0x88] = 0; Sleep(150); for (int i = 0; i < 9; i++) Tick(i); Check(!Hud::BarsShown(), "the bars hidden: not, whatever else is up"); f[0].root[0x88] = 1; Hud::OnBars(nullptr);
        hudScale = 1; spellMana = false; for (int i = 0; i < 9; i++) { Tick(i); back &= got[0] == 1 && got[3] == T[i].x && got[7] == T[i].y; } Check(back, "switched off: exactly the game's again"); }
    {   // health and stamina as the game builds them: how they come and go, stamina one bar down and back, the holder
        BYTE* const file = Layout(a[1], "l01_01_hp"); BYTE* const root = f[0].root, *const control = f[0].control; bool built = file && Build(b, file, 0, control, root); Check(built, "the scene of health and stamina, from the game's own file, by the game's own code");
        if (built) {
            const int part[8] = { 11, 17, 21, 24, 33, 14, 18, 36 }; BYTE* place = nullptr, *outer = At(b, root, { 46 }), *inner = At(b, root, { 46, 45 }, &place); BYTE* holder = At(b, root, { 46, 45, 37 });
            const auto Shape = [&](int id) { BYTE* p = At(b, root, { 46, 45, id }); while (p && *(U64*)p != b + 0x11DEA18 && *(U64*)p != b + 0x11DE848) { BYTE* c = *(BYTE**)(p + 0x38), *n = nullptr; for (; c; c = *(BYTE**)(c + 0x28)) { n = *(U64*)c == b + 0x11DDFA8 ? *(BYTE**)(c + 0x38) : c; if (*(U64*)c != b + 0x11DDFA8 || *(U64*)(c + 0x50)) break; } p = n; } return p; };      // what is drawn, or the mask it is drawn behind
            const auto Y = [&](int id) { BYTE* const s = Shape(id); return *(U64*)s == b + 0x11DEA18 ? (*(float**)(s + 0x48))[7] : *(float*)(s + 0x5C); };
            const auto Goto = [&](float frame) { (*(void(***)(BYTE*, float, bool))outer)[0xB8 / 8](outer, frame, false); Stand(b, inner); };      // all under it stands at 1, a full bar
            const auto Step = [&](bool on, bool second, float k) { spellMana = on; manaSecond = second; hudScale = k; Tick(0); };
            printf("  the tree: sprite 46 %p, 45 %p in a place %p, holder %p\n", outer, inner, place, holder); Check(outer && inner && place && holder && Shape(11) && Shape(33) && Shape(14), "sprites, their places and the holder are where hud.cpp says");
            // the game's own way in, a step a frame: the MP bar is where the game has the others, and as solid
            float x = 0, al = 0; int in = 0, out = 0; bool with = true; const float WAY[5] = { -51, -24.75f, -6, 5.25f, 9 }, SOLID[5] = { 0, 0x70 / 255.f, 0xC0 / 255.f, 0xF0 / 255.f, 1 };
            const auto Same = [&] { const bool there = Hud::BarsAt(x, al); const float is = (*(float*)(place + 0x6C) - *(float*)(root + 0x5C)) / *(float*)(root + 0x50); const bool on = *(U64*)(place + 0x50) && place[0x98]; return there == on && (!on || (fabsf(x - is) < 1e-3f && fabsf(al - place[0x98] / 255.f) < 1e-3f)); };
            for (float k : { 1.f, .9f, 1.7f }) { Step(true, true, k); Goto(1); for (int i = 0; i < 30; ++i) { ((void(*)(void*, float))(b + 0xB508E0))(control, 1 / 60.f); with &= Same(); for (int n = 1; n < 5; ++n) if (Hud::BarsAt(x, al) && fabsf(x - WAY[n]) < 1e-2f && fabsf(al - SOLID[n]) < .01f) in |= 1 << n; }
                with &= Hud::BarsAt(x, al) && fabsf(x - 9) < 1e-2f && al == 1; Goto(12); for (int i = 0; i < 40; ++i) { ((void(*)(void*, float))(b + 0xB508E0))(control, 1 / 60.f); with &= Same(); if (Hud::BarsAt(x, al) && al > 0 && al < 1) ++out; } with &= !Hud::BarsAt(x, al); }
            Check(with && in == 30 && out > 6, "in and out, the MP bar goes along with the game's own two: every frame the same place and the same fade, and gone when they are"); if (!with || in != 30 || out <= 6) printf("    with %d in %x out %d\n", with, in, out);
            Goto(1); Step(true, true, 1); for (int i = 0; i < 30; ++i) Tick(0); const bool up = Hud::BarsAt(x, al); *(int*)(f[0].scene + 0x18) = 1; Tick(0); const bool gone = !Hud::BarsAt(x, al); *(int*)(f[0].scene + 0x18) = 0; Tick(0); Check(up && gone && Hud::BarsAt(x, al), "hidden by the game (a menu, a cutscene): gone in the same frame, and back in the same frame");
            // the order
            const auto Settle = [&](bool on, bool second, float k) { Step(on, second, k); Step(on, second, k); }; float was[8]; Settle(false, true, 1); for (int i = 0; i < 8; ++i) was[i] = Y(part[i]);
            const auto Right = [&](bool on, bool second, float k) { Settle(on, second, k); float s, X, Y0; Hud::Placed(0, s, X, Y0); bool ok = Hud::StaminaLow() == (on && second); for (int i = 0; i < 8; ++i) { const float want = Y0 + s * (was[i] + (!on ? 0 : i < 5 && second ? Hud::MANA_BAR / 2 : -Hud::MANA_BAR / 2)); if (fabsf(Y(part[i]) - want) > .01f) { printf("    piece %d at %.2f, not %.2f (on %d second %d scale %.1f)\n", part[i], Y(part[i]), want, on, second, k); ok = false; } } return ok; };
            float base = 0, bx = 0, by = 0; Hud::Placed(0, base, bx, by); for (float& w : was) w = (w - by) / base;
            Check(Right(true, true, 1) && Right(true, true, .9f) && Right(true, true, 1.6f), "MP above stamina: health half a bar up and all of stamina half a bar down at every size, so the three lie about the middle of the two"); Check(Right(true, false, .9f) && Right(true, true, .9f) && Right(false, true, .9f) && Right(false, false, 1), "MP below stamina, above again, and off: right every time it is switched");
            // the holder: what is drawn and what of the sheet
            const auto Ends = [&](bool three) { const float *a = *(float**)(holder + 0x50), *o = *(float**)(holder + 0x58); const float br = three ? 0 : 25.85f, ring = three ? 84.f : 102.75f; return fabsf(a[2] - br) < .01f && fabsf(o[2] - br) < .01f && fabsf(a[6] - ring) < .01f && fabsf(o[6] - ring) < .01f && a[3] == 128 && o[3] == 128 && fabsf(o[7] - 86.45f) < .01f; };
            Settle(true, true, 1); bool cut = Ends(true); Settle(true, false, 1); cut &= Ends(true); Settle(false, true, 1); bool whole = Ends(false); Settle(true, true, 1); cut &= Ends(true); Check(cut, "with an MP bar the game draws the ring and leaves what holds the bars to the menu, in both orders"); Check(whole, "and without one all of it is the game's again");
            Hud::Three(false); const bool none = Right(false, true, 1) && (Step(true, true, 1), Step(true, true, 1), Ends(false)) && !Hud::StaminaLow(); float at0 = Y(14); Settle(false, true, 1); Check(none && fabsf(at0 - Y(14)) < 1e-3f, "while the menu has no pictures to draw it with, everything stays the game's"); Hud::Three(true);
            // a loading screen: built anew
            built = Build(b, file, 0, control, root); outer = At(b, root, { 46 }); inner = At(b, root, { 46, 45 }, &place); holder = At(b, root, { 46, 45, 37 }); Goto(1); for (int i = 0; i < 30; ++i) Tick(0); Check(built && Right(true, true, 1) && Ends(true) && Hud::BarsAt(x, al) && al == 1, "built anew after a loading screen: right at once");
            Settle(false, true, 1); *(void**)(root + 0x38) = f[0].child; Tick(0);
        }
    }
    {   // the bars of a cutscene, the same way
        BYTE* const file = Layout(a[1], "l01_12_talk"); static Fake z; memset(&z, 0, sizeof z); ((void*(*)(void*))(b + 0xB6B730))(z.root); BYTE rec[40] = {}; ((void(*)(void*, void*))(b + 0xB6BAE0))(z.root, rec); z.root[0x88] = 1; z.root[0x31] = 0x11; DWORD old;
        *(float*)(z.control + 0x38) = 1 / 30.f; *(void**)(z.control + 0x30) = z.root; *(void**)(z.scene + 0x28) = z.control; U64* t = (U64*)(b + 0x10B0068); VirtualProtect(t, 48, PAGE_READWRITE, &old); t[2] = (U64)&Ret; *(U64*)z.owner = b + 0x10B0068;
        ((U64(*)(void*, void*, void*, unsigned, unsigned, int))(b + 0x505C50))(z.owner, nullptr, nullptr, 0, 0x11, 0); *(void**)(z.owner + 8) = z.scene; const bool built = file && Build(b, file, 1, z.control, z.root); Check(built, "the scene of the letterbox, from the game's own file");
        if (built) { BYTE* const bars = At(b, z.root, { 9 }), *const shape = At(b, z.root, { 9, 7 }); (*(void(***)(BYTE*, float, bool))bars)[0xB8 / 8](bars, 1, false); const auto Run = [&](bool on) { cutsceneLetterboxing = on; for (int i = 0; i < 2; ++i) ((void(*)(void*, float))(b + 0xB508E0))(z.control, 1 / 60.f); return (*(float**)(shape + 0x48))[7]; };
            const float is = Run(true); Check(fabsf(is) < 1000 && *(void**)bars != (void*)(b + 0x11DE318), "on: the bars are where the game has them"); Check(Run(false) > 9000 && Run(false) > 9000, "off: they are off the screen"); Check(fabsf(Run(true)) < 1000, "on again while it runs: they are back"); }
    }
    LARGE_INTEGER q, t0, t1; QueryPerformanceFrequency(&q); QueryPerformanceCounter(&t0); for (int r = 0; r < 100000; r++) Tick(r % 9); QueryPerformanceCounter(&t1); printf("  %.2f us for all nine each frame\n", (t1.QuadPart - t0.QuadPart) * 1e6 / q.QuadPart / 100000 * 9);
    printf("  where they go at scale 1, margin 0 on 1920 x 1080:\n"); hudMargin = 0; for (int i = 0; i < Hud::COUNT; i++) { float r[4], ux, uy; Hud::Box(i, 1920, 1080, r, ux, uy); printf("   %-17s %5.0f %5.0f - %5.0f %5.0f\n", Hud::Get(i).name, r[0], r[1], r[2], r[3]); }
    Hud::Remove(); Check(!memcmp(before[0], (void*)(b + 0xB508E0), 14) && !memcmp(before[1], (void*)(b + 0x505C50), 18), "taken out, the game's code is as it was");
    printf(fails ? "%d FAILED\n" : "all passed\n", fails); fflush(stdout); TerminateProcess(GetCurrentProcess(), fails);
}


