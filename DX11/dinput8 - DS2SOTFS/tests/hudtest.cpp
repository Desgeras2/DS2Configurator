// hud.cpp against the game's own code: the exe is mapped (not started), its real
// scene, root and update functions are called, and what a root hands to the things
// under it is compared with where the element should be.
#include <windows.h>
#include <cstdio>
#include <cstdarg>
#include <cmath>
#include "hud.h"
#include "settings.h"
bool cutsceneLetterboxing = true, spellMana = false; float hudScale = 1, hudMargin = 1, hudX[6], hudY[6];
typedef unsigned long long U64;
static void Say(const char* f, ...) { va_list a; va_start(a, f); printf("  log: "); vprintf(f, a); va_end(a); printf("\n"); }
static int fails = 0; static void Check(bool ok, const char* w) { printf("  %s  %s\n", ok ? "ok  " : "FAIL", w); if (!ok) fails++; }
static float got[12]; static int gotDirty, calls;
static void Child(void*, float, int dirty, float* m) { memcpy(got, m, 48); gotDirty = dirty; calls++; }
static U64 Ret(void*) { return 7; }
static LONG WINAPI Crash(EXCEPTION_POINTERS* e) { printf("CRASH %lx at %p\n", e->ExceptionRecord->ExceptionCode, e->ExceptionRecord->ExceptionAddress); fflush(stdout); TerminateProcess(GetCurrentProcess(), 9); return 0; }
struct Fake { alignas(16) BYTE root[0x90], control[0x40], scene[0x40], owner[0x200]; void* childTable[64]; BYTE child[0x60]; };
int main(int, char** a) {
    setvbuf(stdout, 0, _IONBF, 0); SetUnhandledExceptionFilter(Crash);
    HMODULE x = LoadLibraryExA(a[1], nullptr, DONT_RESOLVE_DLL_REFERENCES); if (!x) { printf("not mapped %lu\n", GetLastError()); return 1; }
    const U64 b = (U64)x;
    // were its addresses moved with it? a table entry must point back into it
    const U64 slot = *(U64*)(b + 0x11DE158 + 0x168); printf("  mapped at %llx, update of a root at exe+%llx\n", b, slot - b);
    Check(slot - b == 0xB6BC40, "the exe is mapped with its addresses right");
    BYTE before[2][18]; memcpy(before[0], (void*)(b + 0xB508E0), 14); memcpy(before[1], (void*)(b + 0x505C50), 18);
    Hud::Install(b, &Say);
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
        for (int r = 0; r < 50; r++) for (int i = 0; i < 9; i++) { Tick(i); float k = 1, x = 0, y = 0; const float down = i == 1 || i == 2 ? Hud::MANA_BAR * 1.2f : 0; if (T[i].e >= 0) { spellMana = false; Hud::Placed(T[i].e, k, x, y); spellMana = true; } room &= fabsf(got[3] - (T[i].x * k + x)) < 2e-3f && fabsf(got[7] - (T[i].y * k + y + down)) < 2e-3f; }
        Check(room, "with an MP bar: the effects and the icon under the bars are one bar lower, nothing else moved"); Check(turns == 50 && fabsf(time - .016f) < 1e-6f, "it is told of every update of the bars, once"); Check(Hud::BarsShown(), "and they count as shown");
        for (int i : { 1, 3, 4 }) Tick(i); f[0].root[0x88] = 0; Sleep(150); for (int i = 0; i < 9; i++) Tick(i); Check(!Hud::BarsShown(), "the bars hidden: not, whatever else is up"); f[0].root[0x88] = 1; Hud::OnBars(nullptr);
        hudScale = 1; spellMana = false; for (int i = 0; i < 9; i++) { Tick(i); back &= got[0] == 1 && got[3] == T[i].x && got[7] == T[i].y; } Check(back, "switched off: exactly the game's again"); }
    {   // the bars of a cutscene: the real picture table, its update stood in for
        static Fake z; static BYTE text[0x60], rec1[8] = { 7 }, rec2[8] = { 9 }; void** pt = (void**)(b + 0x11DE318); void* tab2[1]; (void)tab2; DWORD old; VirtualProtect(pt, 0x300, PAGE_READWRITE, &old); const void* realUpdate = pt[0x168 / 8]; pt[0x168 / 8] = (void*)&Child;
        memset(&z, 0, sizeof z); ((void*(*)(void*))(b + 0xB6B730))(z.root); BYTE rec[40] = {}; ((void(*)(void*, void*))(b + 0xB6BAE0))(z.root, rec); z.root[0x88] = 1; z.root[0x31] = 0x11;
        *(void**)z.child = pt; *(void**)(z.child + 0x48) = rec1; *(void**)text = pt; *(void**)(text + 0x48) = rec2; *(void**)(z.child + 0x28) = text; *(void**)(z.root + 0x38) = z.child;
        *(float*)(z.control + 0x38) = 1 / 30.f; *(void**)(z.control + 0x30) = z.root; *(void**)(z.scene + 0x28) = z.control; U64* t = (U64*)(b + 0x10B0068); VirtualProtect(t, 48, PAGE_READWRITE, &old); t[2] = (U64)&Ret; *(U64*)z.owner = b + 0x10B0068;
        ((U64(*)(void*, void*, void*, unsigned, unsigned, int))(b + 0x505C50))(z.owner, nullptr, nullptr, 0, 0x11, 0); *(void**)(z.owner + 8) = z.scene;
        float textX = 0; auto Run = [&](bool on) { cutsceneLetterboxing = on; calls = 0; ((void(*)(void*, float))(b + 0xB508E0))(z.control, 0.016f); return calls; };
        Run(true); Check(calls == 2 && *(void**)z.child != pt && *(void**)text == pt, "letterbox: only the bars are taken over, not the text");
        *(void**)(z.child + 0x28) = nullptr; Run(true); bool shown = calls == 1 && got[7] == 0; Run(false); bool gone = got[7] > 9000 && (gotDirty & 7) == 7; Run(false); gone &= got[7] > 9000; Run(true); bool back = got[7] == 0 && (gotDirty & 7) == 7;
        Check(shown, "on: the bars are where the game has them"); Check(gone, "off: they are off the screen"); Check(back, "on again while it runs: they are back"); (void)textX; pt[0x168 / 8] = (void*)realUpdate;
    }
    LARGE_INTEGER q, t0, t1; QueryPerformanceFrequency(&q); QueryPerformanceCounter(&t0); for (int r = 0; r < 100000; r++) Tick(r % 9); QueryPerformanceCounter(&t1); printf("  %.2f us for all nine each frame\n", (t1.QuadPart - t0.QuadPart) * 1e6 / q.QuadPart / 100000 * 9);
    printf("  where they go at scale 1, margin 0 on 1920 x 1080:\n"); hudMargin = 0; for (int i = 0; i < Hud::COUNT; i++) { float r[4], ux, uy; Hud::Box(i, 1920, 1080, r, ux, uy); printf("   %-17s %5.0f %5.0f - %5.0f %5.0f\n", Hud::Get(i).name, r[0], r[1], r[2], r[3]); }
    Hud::Remove(); Check(!memcmp(before[0], (void*)(b + 0xB508E0), 14) && !memcmp(before[1], (void*)(b + 0x505C50), 18), "taken out, the game's code is as it was");
    printf(fails ? "%d FAILED\n" : "all passed\n", fails); fflush(stdout); TerminateProcess(GetCurrentProcess(), fails);
}


