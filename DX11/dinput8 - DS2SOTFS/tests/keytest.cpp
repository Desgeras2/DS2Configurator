// The pictures of keys, made from the game's own fonts: every language, both sizes.
#include "keycaps.cpp"
#include "files/dcx.h"
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
using namespace Keycaps;
static int bad = 0; static void Ck(bool ok, const char* w) { printf("  %s  %s\n", ok ? "ok  " : "FAIL", w); if (!ok) bad++; }
static std::vector<BYTE> Read(const std::string& p) { std::ifstream f(p, std::ios::binary); return std::vector<BYTE>((std::istreambuf_iterator<char>(f)), {}); }
static void Bmp(const char* path, const Pic& p) {
    std::vector<BYTE> b(54 + p.w * p.h * 4); b[0] = 'B'; b[1] = 'M'; Set(b, 2, (DWORD)b.size()); Set(b, 10, 54); Set(b, 14, 40); Set(b, 18, p.w); Set(b, 22, -p.h); Set(b, 26, (WORD)1); Set(b, 28, (WORD)32);
    for (int i = 0; i < p.w * p.h; i++) { const Px& q = p.p[i]; b[54 + i * 4] = (BYTE)(q.b * 255 + .5f); b[55 + i * 4] = (BYTE)(q.g * 255 + .5f); b[56 + i * 4] = (BYTE)(q.r * 255 + .5f); b[57 + i * 4] = 255; }
    std::ofstream(path, std::ios::binary).write((char*)b.data(), b.size());
}
static void Open(const BYTE* file, Font& l) {
    const int count = At<int>(file, 0xC); for (int i = 0; i < count; i++) { const BYTE* const e = file + 0x40 + i * 0x24; l.files.push_back({ file + At<DWORD>(e, 0x18), (size_t)At<U64>(e, 8), (const char*)file + At<DWORD>(e, 0x20), e }); }
    const BYTE* c = l.files[0].p; l.line = At<WORD>(c, 8); l.letters.resize(At<int>(c, 0x10)); memcpy(l.letters.data(), c + At<DWORD>(c, 0x18), 24 * l.letters.size());
}
// A line as the game sets it: each letter's box drawn `wide` by a line high, then on by its step.
static float Line(Pic& to, const Font& l, const wchar_t* t, float x, float y, float s) {
    for (; *t; ++t) {
        const Letter* q = l.Find(*t); if (!q) continue; Pic g;
        if (l.Cut(*t, g)) {
            const float w = q->wide * s, h = l.line * s, x0 = x + q->before * s;
            for (int b = max(0, (int)y); b < min((float)to.h, y + h); b++) for (int a = max(0, (int)x0); a < min((float)to.w, x0 + w); a++) {
                const float u = (a + .5f - x0) / w * g.w - .5f, v = (b + .5f - y) / h * g.h - .5f; const int iu = (int)floorf(u), iv = (int)floorf(v); const float fu = u - iu, fv = v - iv; Px c;
                for (int k = 0; k < 4; k++) { const Px p = g.get(iu + (k & 1), iv + (k >> 1)); const float m = (k & 1 ? fu : 1 - fu) * (k >> 1 ? fv : 1 - fv); c.r += p.r * m; c.g += p.g * m; c.b += p.b * m; c.a += p.a * m; }
                Over(to.at(a, b), c);
            }
        }
        x += q->step * s;
    }
    return x;
}
static Pic Dark(int w, int h) { Pic p(w, h); for (Px& q : p.p) { q.r = q.g = .12f; q.b = .13f; q.a = 1; } return p; }
int main(int n, char** v) {
    if (n < 3) return 2; const std::string G = v[1], out = v[2]; int fonts = 0;
    for (const char* lang : { "English", "French", "Germany", "Italian", "Spanish", "NeutralSpanish", "Portuguese", "Polish", "Russian", "Korean", "Chinese" }) for (const char* face : { "Small", "Big" }) {
        const auto packed = Read(G + "/font/" + lang + "/FeFont_" + face + ".fontbnd.dcx"); if (packed.empty()) continue; std::vector<BYTE> file; if (!souls::Decompress(packed.data(), packed.size(), file)) { Ck(false, "unpacked"); continue; }
        std::vector<BYTE> more; const char* why = ""; const DWORD t = GetTickCount(); const bool ok = Extend(file.data(), more, &why); fonts++; char w[200]; sprintf(w, "%s %s: %zu KB became %zu KB in %lu ms %s", lang, face, file.size() / 1024, more.size() / 1024, GetTickCount() - t, why); Ck(ok, w); if (!ok) continue;
        Font a, b; Open(file.data(), a); Open(more.data(), b); bool same = b.letters.size() > a.letters.size(), sorted = true; int pics = 0;
        for (size_t i = 0, k = 0; i < a.letters.size(); i++) { while (k < b.letters.size() && b.letters[k].code < a.letters[i].code) k++; const Letter& l = a.letters[i]; same = same && k < b.letters.size() && !memcmp(&b.letters[k], &l, 24) && !memcmp(b.files[0].p + l.box, a.files[0].p + l.box, 8); }
        for (size_t i = 1; i < a.files.size(); i++) same = same && a.files[i].n == b.files[i].n && !memcmp(a.files[i].p, b.files[i].p, a.files[i].n) && !strcmp(a.files[i].name, b.files[i].name);
        for (size_t i = 1; i < b.letters.size(); i++) sorted = sorted && b.letters[i - 1].code < b.letters[i].code;
        for (int k = 0; k < END; k++) { Pic p; if (Has(k)) { if (b.Cut(FIRST + k, p)) pics++; else same = false; } }
        sprintf(w, "   every letter and sheet of the game's is as it was, %d pictures more", pics); Ck(same && sorted && pics > 100, w);
        if (strcmp(lang, "English") && strcmp(lang, "Italian")) continue;
        int W, H; const BYTE* d = Font::Dds(b.files[b.Find(FIRST)->sheet + 1], &W, &H); Pic sheet = Dark(W, H);
        for (int y = 0; y < H; y += 4) for (int x = 0; x < W; x += 4) { Px q[16]; Block(d + 128 + ((size_t)(y / 4) * (W / 4) + x / 4) * 16, q); for (int i = 0; i < 16; i++) Over(sheet.at(x + i % 4, y + i / 4), q[i]); }
        Bmp((out + "/keys_" + lang + "_" + face + ".bmp").c_str(), sheet);
        const auto K = [](int k) { return std::wstring(1, (wchar_t)(FIRST + k)); }; const float z = strcmp(face, "Small") ? 1.f : 1.5f; Pic s = Dark(1000, 420); float y = 8; const auto put = [&](const std::wstring& t) { Line(s, b, t.c_str(), 14, y, z); y += b.line * z + 8; };
        put(L"\u2472:Talk   \u2460:Toggle   \u2466 \u2467 \u2468 \u2469 \u246B \u246D \u2471");
        put(K(0x57) + L":Talk   " + K(0x76) + L":Toggle   " + K(0x55) + L":Back   " + K(0x61) + L":Confirm   " + K(0x46) + L":Menu");
        put(K(LEFT) + L": Attack   " + K(CTRL) + L"+" + K(LEFT) + L": Strong Attack   " + K(RIGHT) + L": Guard");
        put(K(0x56) + K(0x63) + K(0x64) + K(0x65) + L": Move   " + K(MOVE) + L": Move camera   " + K(0x7E) + L": Jump");
        put(K(CTRL) + L"+" + K(WHEEL_UP) + L"/" + K(WHEEL_DOWN) + L": Switch weapon   " + K(MIDDLE) + L": Lock on   " + K(0x6F) + L": Roll");
        put(K(ARROWS) + L":Select   " + K(ARROWS_ACROSS) + L":Modify   " + K(ARROWS_UPDOWN) + L":Select   " + K(0xBE) + K(0xC3) + K(0xC0) + K(0xC1));
        put(K(0x54) + K(0x47) + K(0x51) + K(0xBF) + K(0x8C) + K(0x7F) + K(0x89) + K(0xC8) + K(0x55) + K(0x6A) + K(0x68)); Bmp((out + "/lines_" + lang + "_" + face + ".bmp").c_str(), s);
    }
    Ck(fonts >= 20, "all of the game's fonts"); printf(bad ? "%d FAILED\n" : "all passed\n", bad); return bad != 0;
}
