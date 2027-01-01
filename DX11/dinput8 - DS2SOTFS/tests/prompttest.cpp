// The button prompts on the REAL game's own code, copied out of the exe into this test: its
// file reader and its letter lookup on a font with keys in it, the nine places its text goes
// through, and what a prompt becomes with the game's own bindings and the recommended ones.
#include "keycaps.cpp"
#include "prompts.cpp"
#include "files/dcx.h"
#include <cstdio>
#include <cstdarg>
#include <fstream>
#include <iterator>
int buttonPrompts = 0;
static int bad = 0; static void Ck(bool ok, const char* w) { printf("  %s  %s\n", ok ? "ok  " : "FAIL", w); if (!ok) bad++; }
static void SayT(const char* f, ...) { va_list a; va_start(a, f); printf("   log: "); vprintf(f, a); va_end(a); printf("\n"); }
static BYTE* E = (BYTE*)0x140000000ull;
static bool Map(const char* path) {
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, 0, OPEN_EXISTING, 0, 0); if (f == INVALID_HANDLE_VALUE) return false;
    HANDLE m = CreateFileMappingA(f, 0, PAGE_READONLY, 0, 0, 0); BYTE* d = (BYTE*)MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0); if (!d) return false;
    auto* n = (IMAGE_NT_HEADERS64*)(d + *(int*)(d + 0x3C)); if (VirtualAlloc(E, n->OptionalHeader.SizeOfImage, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE) != E) return false;
    auto* s = IMAGE_FIRST_SECTION(n); for (int i = 0; i < n->FileHeader.NumberOfSections; i++, s++) memcpy(E + s->VirtualAddress, d + s->PointerToRawData, min(s->SizeOfRawData, s->Misc.VirtualSize)); return true;
}
static void JumpAt(uintptr_t rva, void* to) { BYTE* p = E + rva; p[0] = 0x48; p[1] = 0xB8; memcpy(p + 2, &to, 8); p[10] = 0xFF; p[11] = 0xE0; }
static std::vector<BYTE> Read(const std::string& p) { std::ifstream f(p, std::ios::binary); return std::vector<BYTE>((std::istreambuf_iterator<char>(f)), {}); }

static std::wstring drawn; static float sizes[2]; static int calls[3];
static void* DrawT(void*, void*, const wchar_t* t) { drawn = t; calls[0]++; return (void*)1; }
static void* BoxT(void*, void*, const wchar_t* t, float a, float b) { drawn = t; sizes[0] = a; sizes[1] = b; calls[1]++; return (void*)2; }
static void* WidthT(void*, void*, const wchar_t* t) { drawn = t; calls[2]++; return (void*)3; }
static const wchar_t* TextT(int file, int id) { return file == 2 && id == 104 ? L"\u2472:Thing" : file == 2 && id == 122 ? L"\u2473:Stop" : file == 2 && id == 505 ? L"\u2472:Hand over %s" : file == 6 && id == 3012 ? L"\u32A7\u32A8: Weapon\n\u2466: Swing" : L""; }
// Through the place in the game's code itself: where its call goes now.
static void* Through(int i, const wchar_t* t) { BYTE* const c = E + Prompts::PLACES[i].at; BYTE* const to = c + 5 + *(int*)(c + 1); return ((void* (*)(void*, void*, const wchar_t*, float, float))to)(nullptr, nullptr, t, 3.5f, .25f); }
static std::string Plain(const std::wstring& t) {
    std::string s; for (wchar_t c : t) { if (c >= Keycaps::FIRST && c < Keycaps::FIRST + Keycaps::END) { const int k = c - Keycaps::FIRST; wchar_t r[8]; const wchar_t* l = Keycaps::Label(k, r); s += '['; if (*l) while (*l) s += (char)*l++; else s += k == 0 ? "left" : k == 1 ? "right" : k == 2 ? "middle" : k == 6 ? "wheel up" : k == 7 ? "wheel down" : k == Keycaps::MOVE ? "mouse" : k == Keycaps::ARROWS ? "arrows" : k == Keycaps::ARROWS_ACROSS ? "<>" : k == Keycaps::ARROWS_UPDOWN ? "^v" : k == 0xBE ? "^" : k == 0xC3 ? "v" : k == 0xC0 ? "<" : k == 0xC1 ? ">" : "??"; s += ']'; } else if (c < 128) s += (char)c; else { char b[8]; sprintf(b, "{%X}", c); s += b; } } return s;
}
static void Is(const wchar_t* t, const char* want) { Through(0, t); const std::string is = Plain(drawn); char w[300]; sprintf(w, "%s%s%s", is.c_str(), is == want ? "" : "   but it should be ", is == want ? "" : want); Ck(is == want, w); }

static BYTE pad[0x300], has[0x100], stick[0x80], board[0x80]; static DWORD padKeys[4], keys[8]; static float axes[8];
static void Hold(const Prompts::Bind* b, int n) { *(const Prompts::Bind**)(has + 0x60) = b; *(int*)(has + 0x68) = n; }
static void Quiet() { memset(keys, 0, sizeof keys); memset(padKeys, 0, sizeof padKeys); memset(axes, 0, sizeof axes); Prompts::Frame(pad); }

static bool Files(const std::vector<BYTE>& file) {        // the pack, read by the game
    typedef unsigned long long U; __declspec(align(16)) static BYTE of[0x400], one[0x100]; bool ok = true; const int count = *(const int*)&file[0xC];
    __try {
        ((void* (*)(void*, void*, U, U))(E + 0x9109D0))(of, nullptr, 0, 0); if (((int (*)(void*, const BYTE*, U, U, int))(E + 0x910AC0))(of, file.data(), 0, 0, 0)) return false;
        for (int i = 0; i < count; i++) {
            ((void* (*)(void*, void*, U))(E + 0x92B350))(one, nullptr, 0); if (((int (*)(void*, int, void*))(E + 0x9110B0))(of, i, one)) { printf("   file %d is not found\n", i); return false; }
            const BYTE* e = &file[0x40 + i * 0x24]; const unsigned at = ((unsigned (*)(void*))(E + 0x92B610))(one), size = ((unsigned (*)(void*))(E + 0x92B560))(one);
            ok = ok && ((BYTE(*)(void*))(E + 0x92B490))(one) && !((BYTE(*)(void*))(E + 0x92B4C0))(one) && at == *(const unsigned*)(e + 0x18) && size == *(const unsigned*)(e + 8) && at + size <= file.size();
        }
        return ok && ((int (*)(void*, int, void*))(E + 0x9110B0))(of, count, one) != 0;
    } __except (printf("   it stopped at %llx: %lx\n", (U)GetExceptionInformation()->ExceptionRecord->ExceptionAddress, GetExceptionCode()), EXCEPTION_EXECUTE_HANDLER) { return false; }
}
int main(int n, char** v) { setvbuf(stdout, nullptr, _IONBF, 0); AddVectoredExceptionHandler(1, [](EXCEPTION_POINTERS* e) -> LONG { static int k = 0; if (k++ < 3) printf("   at %p: %lx, %llx, rcx %llx rdx %llx rax %llx, from %p\n", e->ExceptionRecord->ExceptionAddress, e->ExceptionRecord->ExceptionCode, (unsigned long long)e->ExceptionRecord->ExceptionInformation[1], e->ContextRecord->Rcx, e->ContextRecord->Rdx, e->ContextRecord->Rax, *(void**)e->ContextRecord->Rsp); return EXCEPTION_CONTINUE_SEARCH; });
    if (n < 3 || !Map(v[1])) { printf("no exe\n"); return 2; } const std::string G = v[2];
    {   // the game's memory manager: what its reader asks of it
        static void* can[40]; static void* heap[1] = { can }; for (void*& c : can) c = (void*)+[]() -> void* { return nullptr; }; can[0x18 / 8] = (void*)+[](void*, DWORD* o, int) { *o = 1 << 5; return o; }; can[0x48 / 8] = can[0x50 / 8] = (void*)+[](void*, size_t size) { return calloc(1, size + 64); };
        *(void**)(E + 0x16681A8) = heap; JumpAt(0x833320, (void*)+[](size_t size, size_t, void*) { return calloc(1, size + 64); }); JumpAt(0x833DC0, (void*)+[]() -> void* { return heap; }); }
    printf("== the fonts, read by the game's own code\n");
    for (const char* face : { "Small", "Big" }) {
        const auto packed = Read(G + "/font/English/FeFont_" + face + ".fontbnd.dcx"); std::vector<BYTE> file, more; const char* why; if (!souls::Decompress(packed.data(), packed.size(), file)) return 2;
        Ck(Files(file), "its pack reader reads the game's file here"); Ck(Keycaps::Extend(file.data(), more, &why) && Files(more), "and the one with keys, every file of it");
        // A font object as its lookup needs it: the .ccm at + 20. It gives what a letter measures, and the letter.
        const BYTE* ccm = &more[*(int*)&more[0x40 + 0x18]]; static BYTE font[0x100]; *(const BYTE**)(font + 0x20) = ccm; int right = 0, all = 0, old = 0; struct M { short w, line, before, x, step; short pad_[3]; const BYTE* letter; } m;
        for (int k = 0; k < Keycaps::END; k++) if (Keycaps::Has(k)) { all++; memset(&m, 0, sizeof m); const bool ok = ((BYTE(*)(void*, int, int, void*))(E + 0xF46560))(font, Keycaps::FIRST + k, 'A', &m) != 0; right += ok && m.w > 8 && m.step >= m.w && m.line == *(short*)(ccm + 8) && *(int*)m.letter == Keycaps::FIRST + k && *(short*)(m.letter + 8) == *(short*)(ccm + 0x1E) - 1; }
        for (int c : { 0x41, 0x7A, 0x2466, 0x2472, 0xFF1A }) old += ((BYTE(*)(void*, int, int, void*))(E + 0xF46560))(font, c, 0, &m) != 0; char w[100]; sprintf(w, "its lookup finds %d of %d keys on the new sheet, and the game's letters", right, all); Ck(right == all && old == 5, w);
        Ck(!((BYTE(*)(void*, int, int, void*))(E + 0xF46560))(font, Keycaps::FIRST + 0x30, 0, &m), "and says no to one that has no picture");
    }
    printf("== the places\n"); JumpAt(0x503620, (void*)&TextT);
    { BYTE keep[16]; memcpy(keep, Prompts::TEXT_IS, 16); memcpy(E + 0x503620, keep, 16); Prompts::Install((unsigned long long)E, SayT); JumpAt(0x503620, (void*)&TextT); } Ck(Prompts::g_hooked && Prompts::g_canRead, "all nine");
    JumpAt(0xB67070, (void*)&DrawT); JumpAt(0xB67260, (void*)&BoxT); JumpAt(0xB671B0, (void*)&WidthT);
    static const Prompts::Bind game[] = { {0x1A,0x56},{0x1B,0x64},{0x1C,0x63},{0x1D,0x65},{0x29,0x7D},{0xD,0x7E},{0xA,0x66},{0xB,0x5D},{0,0xBE},{1,0xC3},{3,0xC1},{2,0xC0},{7,0x68},{9,0x67},{6,0x5B},{8,0x5A},{0xE,0x57},{0xC,0x61},{0xF,0x76},{4,0x46},{5,0x59},{0x21,0xBE},{0x22,0xC3},{0x23,0xC0},{0x24,0xC1},{0x10,0x61},{0x11,0x53},{0x25,0xC0,0x2A},{0x26,0xC1,0x2A},{0x27,0x57},{0x28,0x76},{7,0},{9,0xB},{6,1},{8,0xC},{0xB,2} };
    static const Prompts::Bind his[] = { {0x1A,0x56},{0x1B,0x64},{0x1C,0x63},{0x1D,0x65},{0x29,0x76},{0xD,0x6F},{0xA,0x7E},{0,0xBE},{1,0xC3},{3,0xC1},{2,0xC0},{0xE,0x73},{0xC,0x57},{0xF,0x7D},{4,0x46},{5,0x59},{0x21,0xBE},{0x22,0xC3},{0x23,0xC0},{0x24,0xC1},{0x10,0x57},{0x10,0x61},{0x11,0x55},{0x25,0xC0,0x2A},{0x26,0xC1,0x2A},{0x27,0x58},{0x28,0x76},{7,0},{9,0,0x2B},{6,1},{8,1,0x2B},{3,6,0x2B},{0xB,0xD} };
    *(BYTE**)(pad + 0x1F8) = has; *(BYTE**)(has + 8) = stick; *(BYTE**)(has + 0x28) = board; *(DWORD**)(stick + 0x50) = padKeys; *(float**)(stick + 0x20) = axes; *(DWORD**)(board + 0x50) = keys; Hold(game, _countof(game));
    Is(L"\u2472:Open", "{2472}:Open"); Ck(calls[0] == 1, "without keys in the fonts the prompts stay the controller's");
    Quiet(); Prompts::g_fonts = true; Ck(Prompts::g_learned && Prompts::g_world.size() == 4 && Prompts::g_begins.size() == 1, "it knows the lines of the world");
    for (int i = 0; i < 9; i++) { drawn.clear(); sizes[0] = 0; void* const r = Through(i, L"\u2472:Thing"); const int kind = Prompts::PLACES[i].to == Prompts::RVA_DRAW ? 1 : Prompts::PLACES[i].to == Prompts::RVA_BOX ? 2 : 3; char w[80]; sprintf(w, "place %d: the text with keys, the answer as it was", i + 1); Ck(Plain(drawn) == "[Enter]:Thing" && r == (void*)(size_t)kind && (kind != 2 || (sizes[0] == 3.5f && sizes[1] == .25f)), w); }
    printf("== the game's own keys\n");
    Is(L"no button here", "no button here"); Is(L"\u2473:Stop", "[Space]:Stop"); Is(L"\u2472:Hand over a ring", "[Enter]:Hand over a ring"); Is(L"\u32A7\u32A8: Weapon", "[<][>]: Weapon"); Is(L"\u2466: Swing", "[left]: Swing");
    Is(L"\u2464\uFF1ASelect \u2472\uFF1ADone \u2473\uFF1ABack \u2461\uFF1ARemove \u2460\uFF1ASwitch", "[arrows]{FF1A}Select [Enter]{FF1A}Done [Bksp]{FF1A}Back [E]{FF1A}Remove [N]{FF1A}Switch"); Is(L"\u2468 \u2466:Page", "[Shift]+[<] [Shift]+[>]:Page"); Is(L"\u246D:Modify \u246E:Select \u246F:Finish", "[<>]:Modify [^v]:Select [Esc]:Finish");
    Prompts::Playing(); Is(L"\u2473:x", "[Space]:x"); Is(L"\u2467 \u2469", "[left]x2 [right]x2"); Is(L"\u2471 + Hold \u2473, \u2470, \u246A", "[W][A][S][D] + Hold [Space], [mouse], [O]"); Is(L"\u2460:Toggle\n\u32A4 \u32A6 \u246B \u2465", "[N]:Toggle\n[^] [v] [F] [T]"); Sleep(150);
    printf("== the recommended ones\n"); Hold(his, _countof(his)); Quiet();
    Is(L"\u2472:Thing", "[E]:Thing"); Is(L"\u2472:Done \u2473:Back \u2461:Remove \u2460:Switch", "[E]:Done [Q]:Back [R]:Remove [N]:Switch"); Is(L"\u2464\uFF1ASelect \u2472\uFF1AConfirm \u2473\uFF1ABack \u2460\uFF1ASwitch \u2461\uFF1ARemove \u2465\uFF1AHelp", "[arrows]{FF1A}Select [E]{FF1A}Confirm [Q]{FF1A}Back [N]{FF1A}Switch [R]{FF1A}Remove [T]{FF1A}Help"); Prompts::Playing(); Is(L"\u2472:Let go  \u2460:Drop anchor", "[E]:Let go  [Alt]:Drop anchor"); Is(L"\u2472:Let go  \u2460\uF17E:Drop anchor", "[E]:Let go  [Space]:Drop anchor"); Prompts::g_fonts = false; Is(L"\u2472:Let go  \u2460\uF17E:Drop anchor", "{2472}:Let go  {2460}:Drop anchor"); Prompts::g_fonts = true; Prompts::Playing(); Is(L"\u2467 \u2469 \u2473 \u246B \u246A", "[Ctrl]+[left] [Ctrl]+[right] [Shift] [Space] [?]");
    { std::wstring lots(3000, L'\u2472'); Through(0, lots.c_str()); Ck(drawn == lots, "a text too long for the room stays as it is"); }
    printf("== the devices\n"); const wchar_t* const t = L"\u2472:Thing"; Is(t, "[E]:Thing"); padKeys[0] = 1 << 12; Prompts::Frame(pad); Is(t, "{2472}:Thing"); Quiet(); Is(t, "{2472}:Thing"); keys[2] = 1; Prompts::Frame(pad); Is(t, "[E]:Thing"); Quiet(); axes[1] = -.8f; Prompts::Frame(pad); Is(t, "{2472}:Thing"); axes[1] = .1f; Prompts::Frame(pad); Is(t, "{2472}:Thing");
    int* const m = (int*)(pad + 0x21C); const auto move = [&](int by) { m[4] = m[0]; m[0] += by; Prompts::Frame(pad); }; move(8); move(0); Is(t, "{2472}:Thing"); for (int i = 0; i < 10; i++) move(9); Is(t, "[E]:Thing"); move(0); padKeys[0] = 1; keys[1] = 1; Prompts::Frame(pad); Is(t, "[E]:Thing"); Quiet(); padKeys[0] = 1; Prompts::Frame(pad); Quiet(); Is(t, "{2472}:Thing");
    buttonPrompts = 2; Is(t, "[E]:Thing"); buttonPrompts = 1; keys[1] = 1; Prompts::Frame(pad); Is(t, "{2472}:Thing"); buttonPrompts = 0; Is(t, "[E]:Thing"); keys[0] = 1 << 13; padKeys[0] = 0; Prompts::Frame(pad);
    { LARGE_INTEGER f, a, b; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&a); for (int i = 0; i < 100000; i++) Prompts::Swap(L"\u2464\uFF1ASelect \u2472\uFF1ADone \u2473\uFF1ABack"); QueryPerformanceCounter(&b); const double us = (b.QuadPart - a.QuadPart) * 1e6 / f.QuadPart / 100000; char w[80]; sprintf(w, "%.2f microseconds for a line", us); Ck(us < 5, w); }
    Prompts::Remove(); int back = 0; for (const auto& p : Prompts::PLACES) back += E + p.at + 5 + *(int*)(E + p.at + 1) == E + p.to; Ck(back == 9, "taken out again: the game's code is as it was");
    printf(bad ? "%d FAILED\n" : "all passed\n", bad); return bad != 0;
}
