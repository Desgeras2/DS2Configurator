// The menu's letters and pictures: the game's own, read from the player's
// install while the game starts. Nothing of the game's is in this mod, and
// nothing is written to disk.
//
//   font\English\FeFont_Small / _Big.fontbnd.dcx
//        .ccm: the glyph table - u16 line height at 0x08, glyph count at 0x10,
//        glyphs at u32 0x18, 24 bytes each: character, where its box is in this
//        file (4 x u16, in 256ths of the sheet), sheet, space before, width, step
//        _0000: the controller's buttons and marks; _0001, _0002: the letters
//   GameDataEbl  /menu/40.febnd.dcx  In-game_01    window, slider bar, icons
//                /menu/99.febnd.dcx  waku_02       name plate, value box, arrows
//                                    waku_03       the strip help is written on
//                                    message-sign  tabs, the glow of what is chosen
//                                    cursor        the pointer
//                /menu/01.febnd.dcx  10_bloodymail the bow's sight: a ring, and one
//                                    stroke the game draws on all four diagonals
//                                    FE_HPgage_01  the bars of health and stamina
//
// What goes where is the game's own settings screen, l42_01_OptionSetting.flo in
// /menu/42.febnd.dcx: menu.cpp draws the same pieces at the same places.
//
// Anything missing or not as described: Ok() is false and plain shapes and the
// loader's letters are used.
#pragma once
#include <windows.h>
#include <cmath>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>
#include "files/LoaderMod.h"
#include "files/dcx.h"
#include "files/bnd.h"
#include "files/ds2archive.h"
#include "settings.h"
#include "hud.h"

namespace gameart {
using souls::Bytes;

struct Sheet { Bytes file; size_t at = 0; int w = 0, h = 0, fmt = 0; };     // fmt 1 DXT1, 3 DXT3, 5 DXT5, 0 BGRA

inline unsigned U32(const Bytes& b, size_t at) { unsigned v = 0; if (at + 4 <= b.size()) memcpy(&v, &b[at], 4); return v; }
inline unsigned U16(const Bytes& b, size_t at) { return at + 2 <= b.size() ? b[at] | b[at + 1] << 8 : 0u; }

inline std::string Lower(std::string s) { for (char& c : s) if (c >= 'A' && c <= 'Z') c += 32; return s; }
inline std::string BaseName(const std::string& s) {
    size_t a = s.find_last_of("\\/"); std::string n = a == std::string::npos ? s : s.substr(a + 1);
    return Lower(n.substr(0, n.find('.')));
}

// The picture `name` in a TPF (a list of DDS files), or its first when name is null.
inline bool FromTpf(const unsigned char* d, size_t n, const char* name, Sheet& s) {
    Bytes b(d, d + n);
    if (n < 0x24 || memcmp(d, "TPF", 3)) return false;
    const unsigned count = U32(b, 8);
    for (unsigned i = 0; i < count && i < 256; ++i) {
        const size_t e = 16 + i * 20; const unsigned at = U32(b, e), size = U32(b, e + 4), nameAt = U32(b, e + 12);
        if (at + (size_t)size > n || size < 128 || memcmp(&b[at], "DDS ", 4)) continue;
        if (name) {
            std::string have; size_t p = nameAt;
            const bool wide = p + 1 < n && b[p + 1] == 0;
            for (; p < n && b[p]; p += wide ? 2 : 1) have += (char)b[p];
            if (BaseName(have) != Lower(name)) continue;
        }
        s.h = U32(b, at + 12); s.w = U32(b, at + 16);
        const unsigned cc = U32(b, at + 84);
        s.fmt = cc == 0x31545844 ? 1 : cc == 0x33545844 ? 3 : cc == 0x35545844 ? 5 : 0;
        if (s.w < 4 || s.h < 4 || s.w > 4096 || s.h > 4096) { s = Sheet(); return false; }
        const size_t need = s.fmt == 1 ? (size_t)s.w * s.h / 2 : s.fmt ? (size_t)s.w * s.h : (size_t)s.w * s.h * 4;
        if (128 + need > size || (cc && !s.fmt)) { s = Sheet(); return false; }
        s.file.assign(b.begin() + at + 128, b.begin() + at + 128 + need);
        return true;
    }
    return false;
}

inline void Texel(const Sheet& s, int x, int y, BYTE* o) {                  // r, g, b, a
    if (x < 0 || y < 0 || x >= s.w || y >= s.h) { memset(o, 0, 4); return; }
    if (!s.fmt) { const BYTE* p = &s.file[((size_t)y * s.w + x) * 4]; o[0] = p[2]; o[1] = p[1]; o[2] = p[0]; o[3] = p[3]; return; }
    const int size = s.fmt == 1 ? 8 : 16, i = (y & 3) * 4 + (x & 3);
    const BYTE* const b = &s.file[((size_t)(y >> 2) * (s.w >> 2) + (x >> 2)) * size]; const BYTE* const c = b + size - 8;
    const int c0 = c[0] | c[1] << 8, c1 = c[2] | c[3] << 8, k = c[4 + (i >> 2)] >> ((i & 3) * 2) & 3;
    const int e0[3] = { (c0 >> 11) * 255 / 31, (c0 >> 5 & 63) * 255 / 63, (c0 & 31) * 255 / 31 }, e1[3] = { (c1 >> 11) * 255 / 31, (c1 >> 5 & 63) * 255 / 63, (c1 & 31) * 255 / 31 };
    const bool four = size == 16 || c0 > c1;
    for (int n = 0; n < 3; ++n) o[n] = (BYTE)(k == 0 ? e0[n] : k == 1 ? e1[n] : four ? (k == 2 ? (2 * e0[n] + e1[n]) / 3 : (e0[n] + 2 * e1[n]) / 3) : k == 2 ? (e0[n] + e1[n]) / 2 : 0);
    o[3] = !four && k == 3 ? 0 : 255;
    if (s.fmt == 3) o[3] = (BYTE)((b[i >> 1] >> ((i & 1) * 4) & 15) * 17);
    if (s.fmt == 5) {
        unsigned long long bits = 0; memcpy(&bits, b + 2, 6);
        const int a0 = b[0], a1 = b[1], a = (int)(bits >> (i * 3) & 7);
        o[3] = (BYTE)(a == 0 ? a0 : a == 1 ? a1 : a0 > a1 ? ((8 - a) * a0 + (a - 1) * a1) / 7 : a == 6 ? 0 : a == 7 ? 255 : ((6 - a) * a0 + (a - 1) * a1) / 5);
    }
}

// ---- pictures ----------------------------------------------------------------
enum Id { kWindow, kSideRule, kFootRule, kPlate, kPlateMid, kBoxLine, kBoxSide, kArrow, kArrowGlow, kTrack, kFill, kGlow,
          kSlot, kSlotGlow, kStripEnd, kHelp, kHelpMid, kTitleIcon, kPointer, kCam, kBody, kHand, kHud, kBag, kQuill, kKeys,
          kBtnA, kBtnB, kBtnLB, kBtnRB, kBtnPad, kSight, kBars, kClasp, kCount };
struct Piece { int w = 0, h = 0; std::vector<BYTE> px; LoaderSprite sprite = 0; bool made = false; };

// ---- letters -----------------------------------------------------------------
struct Glyph { bool have = false; int sheet = 0, x = 0, y = 0, w = 0, pre = 0, step = 0; };
struct Face { bool ok = false; int line = 0; Glyph g[128]; Sheet sheet[3]; };

struct Set { bool ok = false; Piece p[kCount]; Face small_, big; };

// How a piece is taken from its sheet. ADD: the game adds it to what is behind it
// (no cover of its own). STAND: the settings screen turns this one upright.
enum { PLAIN = 0, ADD = 1, STAND = 2 };
inline void Cut(Piece& p, const Sheet& s, int x0, int y0, int x1, int y1, int how = PLAIN) {
    const bool up = (how & STAND) != 0;
    p.w = up ? y1 - y0 : x1 - x0; p.h = up ? x1 - x0 : y1 - y0; p.px.assign((size_t)p.w * p.h * 4, 0);
    for (int y = 0; y < p.h; ++y) for (int x = 0; x < p.w; ++x) {
        BYTE c[4]; if (up) Texel(s, x1 - 1 - y, y0 + x, c); else Texel(s, x0 + x, y0 + y, c);
        BYTE* const o = &p.px[((size_t)y * p.w + x) * 4];
        for (int n = 0; n < 3; ++n) o[n] = (BYTE)(c[n] * c[3] / 255);
        o[3] = how & ADD ? 0 : c[3];
    }
}

// The bow's sight in one picture, `size` across: the ring and the four strokes
// where 01_l01_18_bow_sights.flo has them, each dot the mean of 8 x 8 samples.
inline void Sight(Piece& p, const Sheet& s, int size) {
    p.w = p.h = size; p.px.assign((size_t)size * size * 4, 0); const float k = 146.0f / size;
    for (int y = 0; y < size; ++y) for (int x = 0; x < size; ++x) {
        float sum[4] = {};
        for (int n = 0; n < 64; ++n) {
            const float dx = (x + (n % 8 + 0.5f) / 8) * k - 73, dy = (y + (n / 8 + 0.5f) / 8) * k - 73; float best[4] = {};
            auto take = [&](float u, float v, float u0, float v0, float u1, float v1) {
                if (u < u0 || u >= u1 || v < v0 || v >= v1) return;
                BYTE c[4]; Texel(s, (int)u, (int)v, c); if (c[3] > best[3]) for (int i = 0; i < 4; ++i) best[i] = i < 3 ? c[i] * c[3] / 255.0f : c[3];
            };
            take(389.5f + dx, 57.8f + dy, 329.8f, 0, 449.2f, 115.6f);
            const float ax = fabsf(dx), ay = fabsf(dy), along = (ax + ay) * 0.7071f, across = (ax - ay) * 0.7071f;
            take(369.5f + along - 19, 121.8f + across, 369.5f, 115.6f, 449.2f, 128);
            for (int i = 0; i < 4; ++i) sum[i] += best[i];
        }
        for (int i = 0; i < 4; ++i) p.px[((size_t)y * size + x) * 4 + i] = (BYTE)(sum[i] / 64 + 0.5f);
    }
}

// The sheet of the health and stamina bars, for the MP bar: the same picture, its
// green part made blue. The gray in a color stays, what is over the gray turns.
inline void Bars(Piece& p, const Sheet& s) {
    Cut(p, s, 0, 0, s.w, s.h);
    for (int y = 106; y < 124; ++y) for (int x = 34; x < 96; ++x) {
        BYTE* const o = &p.px[((size_t)y * p.w + x) * 4]; const float lo = min(o[0], min(o[1], o[2])), over = max(o[0], max(o[1], o[2])) - lo, most = o[3];
        o[0] = (BYTE)min(most, lo * 0.8f + over * 0.15f); o[1] = (BYTE)min(most, lo * 0.95f + over * 0.62f); o[2] = (BYTE)min(most, lo * 1.05f + over * 1.75f);
    }
}

// What holds the bars at the left, for three of them: the piece beside the ring (from 84 of the sheet on) and
// the bracket over it, as shape 37 of l01_01_hp.flo lays them on each other, taller by one bar about the middle
// of the bars. The prongs and the lines keep their thickness: only what is between them is drawn out, and the arms
// at the ring lead into it. CLASP is where, in the 1280 x 720 the game lays its HUD out on; three dots to a unit.
// The picture has one unit more at its left, which is not drawn: there it meets the ring without a seam.
const float CLASP[4] = { 173.25f, 56, 209.25f, 118 }, CLASP_MIDDLE = 85.2f;
inline void Clasp(Piece& p, const Sheet& s, float more) {
    const int k = 3; p.w = (int)((CLASP[2] - CLASP[0] + 1) * k); p.h = (int)((CLASP[3] - CLASP[1]) * k); p.px.assign((size_t)p.w * p.h * 4, 0);
    const auto at = [&](float u, float v, float* o) {                           // between four dots of the sheet, times how solid each is
        u -= .5f; v -= .5f; const int x = (int)floorf(u), y = (int)floorf(v); const float fx = u - x, fy = v - y; for (int n = 0; n < 4; ++n) o[n] = 0;
        for (int i = 0; i < 4; ++i) { BYTE c[4]; Texel(s, x + (i & 1), y + (i >> 1), c); const float w = (i & 1 ? fx : 1 - fx) * (i >> 1 ? fy : 1 - fy); for (int n = 0; n < 4; ++n) o[n] += w * (n < 3 ? c[n] * c[3] / 255.0f : c[3]); }
    };
    for (int y = 0; y < p.h; ++y) for (int x = 0; x < p.w; ++x) {
        const float X = CLASP[0] - 1 + (x + .5f) / k, away = CLASP[1] + (y + .5f) / k - CLASP_MIDDLE; float in = max(0.0f, min(1.0f, (X - CLASP[0]) / 7)); in = in * in * (3 - 2 * in);
        const float half = 13, push = more / 2 * in, Y = CLASP_MIDDLE + (fabsf(away) <= half + push ? away * half / (half + push) : away > 0 ? away - push : away + push);
        float a[4] = {}, b[4] = {}; const float u0 = X - 89.25f, u1 = X - 183.2f, v1 = Y + 22.8f; if (u0 < 102.75f) at(u0, Y - 43.1f, a); if (u1 >= 0 && u1 < 25.85f && v1 >= 84.5f && v1 < 128) at(max(u1, .5f), v1, b);
        for (int n = 0; n < 4; ++n) p.px[((size_t)y * p.w + x) * 4 + n] = (BYTE)min(255.0f, b[n] + a[n] * (1 - b[3] / 255) + .5f);
    }
}

inline bool ReadFile(const std::string& path, Bytes& out) {
    std::ifstream f(path, std::ios::binary); if (!f) return false;
    f.seekg(0, std::ios::end); out.resize((size_t)f.tellg()); f.seekg(0);
    f.read((char*)out.data(), (std::streamsize)out.size()); return (bool)f;
}

inline bool ReadFace(const char* name, Face& f) {
    Bytes packed, raw; std::vector<souls::BndEntry> in;
    if (!ReadFile(GameDirectory() + "font\\English\\" + name + ".fontbnd.dcx", packed) ||
        !souls::Decompress(packed.data(), packed.size(), raw) || !souls::ReadBnd(raw.data(), raw.size(), in)) return false;
    Bytes t;
    for (const auto& e : in) {
        const std::string n = Lower(e.name);
        if (n.size() > 4 && n.compare(n.size() - 4, 4, ".ccm") == 0) t.assign(e.data, e.data + e.size);
        if (n.size() > 4 && n.compare(n.size() - 4, 4, ".tpf") == 0) {
            const size_t at = n.rfind("_000"); if (at == std::string::npos || at + 4 >= n.size()) continue;
            const int which = n[at + 4] - '0';
            if (which >= 0 && which < 3) FromTpf(e.data, e.size, nullptr, f.sheet[which]);
        }
    }
    f.line = U16(t, 8);
    const unsigned count = U16(t, 0x10), at = U32(t, 0x18);
    if (t.size() < 0x20 || f.line < 12 || f.line > 80 || count > 20000) return false;
    for (unsigned i = 0; i < count; ++i) {
        const size_t e = at + (size_t)i * 24; if (e + 24 > t.size()) return false;
        const unsigned code = U32(t, e), box = U32(t, e + 4); const int sheet = (short)U16(t, e + 8);
        const int slot = code == 0xB0 ? 127 : code < 127 ? (int)code : -1;
        if (slot < 32 || sheet < 1 || sheet > 2 || !f.sheet[sheet].w) continue;
        Glyph& g = f.g[slot]; const int k = f.sheet[sheet].w / 256;
        if (k < 1) return false;
        g = { true, sheet, (int)U16(t, box) * k, (int)U16(t, box + 2) * k, (int)(U16(t, box + 4) - U16(t, box)), (short)U16(t, e + 10), (short)U16(t, e + 14) };
        if (g.w < 0 || g.w > 80 || g.step < 0 || g.step > 80) return false;
    }
    f.g[127].step = f.g[127].pre + f.g[127].w + 1;                         // the game's degree sign is as wide as a letter
    return f.ok = f.g['A'].have && f.g['a'].have && f.g['0'].have;
}

inline void ReadInto(Set& r) {
    const DWORD t0 = GetTickCount();
    const bool letters = ReadFace("FeFont_Small", r.small_) && ReadFace("FeFont_Big", r.big);
    souls::Ds2Archive arc; std::string why;
    Sheet menu, plates, strip, signs, pointer;
    auto sheet = [&](const char* path, const char* name, Sheet& s) {
        const souls::Ds2Entry* e = arc.Find(path); Bytes packed, raw; std::vector<souls::BndEntry> in;
        if (!e || !arc.Read(*e, packed, &why) || !souls::Decompress(packed.data(), packed.size(), raw, nullptr, &why) || !souls::ReadBnd(raw.data(), raw.size(), in, &why)) return false;
        for (const auto& f : in) if (FromTpf(f.data, f.size, name, s)) return true;
        why = std::string("no picture ") + name; return false;
    };
    bool ok = arc.Open(GameDirectory(), "GameDataEbl", &why) &&
        sheet("/menu/40.febnd.dcx", "In-game_01", menu) && sheet("/menu/99.febnd.dcx", "waku_02", plates) &&
        sheet("/menu/99.febnd.dcx", "waku_03", strip) && sheet("/menu/99.febnd.dcx", "message-sign", signs) && sheet("/menu/99.febnd.dcx", "cursor", pointer);
    Sheet sight; const bool haveSight = ok && sheet("/menu/01.febnd.dcx", "10_bloodymail", sight) && sight.w == 512 && sight.h == 128;
    Sheet bars; const bool haveBars = ok && sheet("/menu/01.febnd.dcx", "FE_HPgage_01", bars) && bars.w == 256 && bars.h == 128;
    // A few places that must be solid, or clear, where they were measured.
    auto a = [](const Sheet& s, int x, int y) { BYTE c[4]; Texel(s, x, y, c); return (int)c[3]; };
    const Sheet& btn = r.small_.sheet[0];
    if (ok) ok = menu.w == 1024 && menu.h == 1024 && plates.w == 1024 && plates.h == 512 && strip.w == 1024 && signs.w == 2048 && signs.h == 512 && btn.w == 512 &&
        a(menu, 450, 300) > 180 && a(menu, 900, 300) < 40 && a(menu, 100, 973) > 180 && a(menu, 500, 1012) > 100 && a(strip, 400, 180) > 100 && a(signs, 800, 489) > 100 && a(btn, 97, 13) > 180;
    Log("menu: letters %s, pictures %s%s%s, read in %lu ms", letters ? "ready" : "NOT found", ok ? "ready" : "NOT found",
        ok || why.empty() ? "" : " - ", ok ? "" : why.c_str(), GetTickCount() - t0);
    if (!ok || !letters) return;
    Piece* const p = r.p;
    Cut(p[kWindow], menu, 0, 1, 908, 553); Cut(p[kSideRule], menu, 0, 707, 452, 721, STAND); Cut(p[kFootRule], menu, 277, 707, 728, 721);
    Cut(p[kPlate], plates, 785, 130, 942, 162); Cut(p[kPlateMid], plates, 925, 130, 942, 162);
    Cut(p[kBoxLine], plates, 3, 81, 229, 85); Cut(p[kBoxSide], plates, 202, 81, 229, 85, STAND);
    Cut(p[kArrow], plates, 162, 90, 176, 120); Cut(p[kArrowGlow], plates, 176, 90, 198, 120, ADD);
    Cut(p[kTrack], menu, 356, 1002, 669, 1023); Cut(p[kFill], menu, 3, 962, 316, 984); Cut(p[kGlow], signs, 630, 466, 966, 512, ADD);
    Cut(p[kSlotGlow], signs, 1239, 302, 1320, 394, ADD); Cut(p[kStripEnd], signs, 1215, 302, 1236, 391);
    Cut(p[kHelp], strip, 228, 146, 652, 208); Cut(p[kHelpMid], strip, 619, 146, 652, 208);
    Cut(p[kTitleIcon], menu, 977, 977, 1000, 1000); Cut(p[kPointer], pointer, 0, 0, pointer.w, pointer.h);
    Cut(p[kCam], menu, 528, 723, 570, 765); Cut(p[kBody], menu, 740, 723, 782, 765); Cut(p[kHand], menu, 870, 790, 922, 856); Cut(p[kHud], menu, 829, 723, 871, 765); Cut(p[kBag], menu, 784, 723, 826, 765); Cut(p[kQuill], menu, 915, 723, 957, 765); Cut(p[kKeys], menu, 625, 769, 667, 811);
    // a tab's frame is three cuts of one picture: head, a stretch between, foot
    Piece& slot = p[kSlot]; slot.w = 77; slot.h = 87; slot.px.assign(77 * 87 * 4, 0);
    for (int y = 0; y < 87; ++y) for (int x = 0; x < 77; ++x) {
        BYTE c[4]; Texel(signs, 1476 + x, y < 37 ? 432 + y : y < 47 ? 469 + (y - 37) * 8 / 10 : 469 + y - 47, c);
        BYTE* const o = &slot.px[(y * 77 + x) * 4]; for (int n = 0; n < 3; ++n) o[n] = (BYTE)(c[n] * c[3] / 255); o[3] = c[3];
    }
    Cut(p[kBtnA], btn, 84, 0, 110, 26); Cut(p[kBtnB], btn, 56, 0, 82, 26); Cut(p[kBtnRB], btn, 168, 0, 198, 26); Cut(p[kBtnLB], btn, 228, 0, 258, 26); Cut(p[kBtnPad], btn, 112, 0, 138, 26);
    if (haveSight) Sight(p[kSight], sight, 72); else Log("menu: the bow's sight was not found - no reticle");
    if (haveBars) { Bars(p[kBars], bars); Clasp(p[kClasp], bars, Hud::MANA_BAR); } else Log("menu: the picture of the bars was not found - no MP bar");
    r.ok = true;
}
inline volatile LONG g_ready = 0;
inline Set& Mine() { static Set s; static const bool once = (ReadInto(s), InterlockedExchange(&g_ready, 1), true); (void)once; return s; }
inline bool Ok() { return Mine().ok; }

inline LoaderSprite Get(int id, decltype(&Loader_RegisterSprite) reg) {
    Set& s = Mine(); Piece& p = s.p[id];
    if (!s.ok || !reg || !p.w) return 0;
    if (!p.made) { p.made = true; p.sprite = reg(p.w, p.h, p.px.data()); std::vector<BYTE>().swap(p.px); }
    return p.sprite;
}
// Once a frame, one texture: the first opening does not make them all at once.
inline void Pump(decltype(&Loader_RegisterSprite) reg) { static int s_next = 0; if (g_ready && reg && s_next < kCount) Get(s_next++, reg); }

// A font of `px` lines from the game's letters; 0 when they are not there. The
// big face is the source of anything larger than the small one.
inline float Overlap(int dst, int src, float scale) {
    const float a = dst / scale, b = (dst + 1) / scale, lo = a > src ? a : (float)src, hi = b < src + 1 ? b : (float)(src + 1);
    return hi > lo ? hi - lo : 0.0f;
}
inline LoaderFont Font(int px, decltype(&Loader_RegisterSprite) reg, decltype(&Loader_RegisterFontAtlas) font) {
    static LoaderFont s_made[129] = {};
    if (!reg || !font || px < 8 || px > 128) return 0;
    if (s_made[px]) return s_made[px];
    const Set& s = Mine(); if (!s.small_.ok || !s.big.ok) return 0;
    const Face& f = px > s.small_.line ? s.big : s.small_;
    const float k = (float)px / f.line; const int W = px > 60 ? 1024 : 512;
    LoaderGlyphDesc d[128] = {}; int x = 4, y = 0;
    struct Place { int c, x, y, w; }; std::vector<Place> at;
    for (int c = 33; c < 128; ++c) {
        if (!f.g[c].have) continue;
        const int w = (int)ceilf(f.g[c].w * k) + 1;
        if (x + w > W) { x = 0; y += px + 1; }
        at.push_back({ c, x, y, w }); x += w + 1;
    }
    int H = 64; while (H < y + px + 1) H <<= 1;
    std::vector<BYTE> a((size_t)W * H * 4, 0);
    for (int i = 0; i < 4; ++i) memset(&a[((size_t)(i >> 1) * W + (i & 1)) * 4], 255, 4);       // the loader's solid shapes sample this
    for (const Place& p : at) {
        const Glyph& g = f.g[p.c]; const Sheet& sh = f.sheet[g.sheet];
        for (int ty = 0; ty < px; ++ty) for (int tx = 0; tx < p.w; ++tx) {
            float sum[4] = {}, area = 0;
            // shrinking: every source pixel under this one; growing: between the nearest
            if (k <= 1.0f) {
                for (int sy = (int)(ty / k); sy < (int)ceilf((ty + 1) / k) && sy < f.line; ++sy) for (int sx = (int)(tx / k); sx < (int)ceilf((tx + 1) / k); ++sx) {
                    const float w = Overlap(ty, sy, k) * Overlap(tx, sx, k); area += w;
                    if (sx >= g.w) continue;
                    BYTE c[4]; Texel(sh, g.x + sx, g.y + sy, c); for (int n = 0; n < 4; ++n) sum[n] += w * c[n] * (n < 3 ? c[3] / 255.0f : 1);
                }
            } else {
                const float fx = (tx + 0.5f) / k - 0.5f, fy = (ty + 0.5f) / k - 0.5f; const int bx = (int)floorf(fx), by = (int)floorf(fy);
                for (int j = 0; j < 2; ++j) for (int i = 0; i < 2; ++i) {
                    const float w = (i ? fx - bx : 1 - fx + bx) * (j ? fy - by : 1 - fy + by); area += w;
                    if (bx + i < 0 || by + j < 0 || bx + i >= g.w || by + j >= f.line) continue;
                    BYTE c[4]; Texel(sh, g.x + bx + i, g.y + by + j, c); for (int n = 0; n < 4; ++n) sum[n] += w * c[n] * (n < 3 ? c[3] / 255.0f : 1);
                }
            }
            BYTE* o = &a[((size_t)(p.y + ty) * W + p.x + tx) * 4];
            for (int n = 0; n < 4; ++n) o[n] = area > 0 ? (BYTE)min(255.0f, sum[n] / area + 0.5f) : 0;
        }
        LoaderGlyphDesc& q = d[p.c];
        q.u0 = (unsigned short)p.x; q.v0 = (unsigned short)p.y; q.u1 = (unsigned short)(p.x + p.w); q.v1 = (unsigned short)(p.y + px);
        q.xoff = (short)floorf(g.pre * k + 0.5f); q.xadvance = (short)floorf(g.step * k + 0.5f);
    }
    d[' '].xadvance = (short)floorf(max((float)f.g[' '].step, f.line * 0.3f) * k + 0.5f);
    const LoaderSprite sheet = reg(W, H, a.data()); if (!sheet) return 0;
    return s_made[px] = font(sheet, W, H, px, (int)(px * 0.78f), 0, 0, d);
}
} // namespace gameart
