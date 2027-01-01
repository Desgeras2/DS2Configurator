// See keycaps.h. This file is in both DLLs: the early one is there before the game loads
// its fonts, the configurator itself only from the first frame on.
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include "hook.h"
#include "keycaps.h"

namespace Keycaps {
// The game's list of keys, by scan code (0x80 added for the second set), as its bindings number them.
static const BYTE CODES[145] = { 1,2,3,4,5,6,7,8,9,0xA,0xB,0xC,0xD,0xE,0xF,0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17,0x18,0x19,0x1A,0x1B,0x1C,0x1D,0x1E,0x1F,0x20,0x21,0x22,0x23,0x24,0x25,0x26,0x27,0x28,0x29,0x2A,0x2B,0x2C,0x2D,0x2E,0x2F,
    0x30,0x31,0x32,0x33,0x34,0x35,0x36,0x37,0x38,0x39,0x3A,0x3B,0x3C,0x3D,0x3E,0x3F,0x40,0x41,0x42,0x43,0x44,0x45,0x46,0x47,0x48,0x49,0x4A,0x4B,0x4C,0x4D,0x4E,0x4F,0x50,0x51,0x52,0x53,0x56,0x57,0x58,0x64,0x65,0x66,0x70,0x73,0x79,0x7B,0x7D,0x7E,0x8D,
    0x90,0x91,0x92,0x93,0x94,0x95,0x96,0x97,0x99,0x9C,0x9D,0xA0,0xA1,0xA2,0xA4,0xAE,0xB0,0xB2,0xB3,0xB5,0xB7,0xB8,0xC5,0xC7,0xC8,0xC9,0xCB,0xCD,0xCF,0xD0,0xD1,0xD2,0xD3,0xDB,0xDC,0xDD,0xDE,0xDF,0xE3,0xE5,0xE6,0xE7,0xE8,0xE9,0xEA,0xEB,0xEC,0xED };
static int CodeOf(int key) { return key >= KEYS && key < KEYS_END ? CODES[key - KEYS] : 0; }
static int ArrowOf(int key) { switch (CodeOf(key)) { case 0xC8: return 1; case 0xD0: return 2; case 0xCB: return 4; case 0xCD: return 8; } return key == ARROWS ? 15 : key == ARROWS_ACROSS ? 12 : key == ARROWS_UPDOWN ? 3 : 0; }
static bool IsMouse(int key) { return (key >= LEFT && key <= MIDDLE) || key == WHEEL_UP || key == WHEEL_DOWN || key == MOVE; }

const wchar_t* Label(int key, wchar_t* room) {
    static const struct { BYTE code; const wchar_t* text; } NAMES[] = { { 1, L"Esc" }, { 0xE, L"Bksp" }, { 0xF, L"Tab" }, { 0x1C, L"Enter" }, { 0x1D, L"Ctrl" }, { 0x2A, L"Shift" }, { 0x36, L"R Shift" }, { 0x38, L"Alt" }, { 0x39, L"Space" }, { 0x3A, L"Caps" },
        { 0x57, L"F11" }, { 0x58, L"F12" }, { 0x45, L"Num Lk" }, { 0x46, L"Scr Lk" }, { 0x47, L"Num 7" }, { 0x48, L"Num 8" }, { 0x49, L"Num 9" }, { 0x4A, L"Num -" }, { 0x4B, L"Num 4" }, { 0x4C, L"Num 5" }, { 0x4D, L"Num 6" }, { 0x4E, L"Num +" }, { 0x4F, L"Num 1" },
        { 0x50, L"Num 2" }, { 0x51, L"Num 3" }, { 0x52, L"Num 0" }, { 0x53, L"Num ." }, { 0x37, L"Num *" }, { 0xB5, L"Num /" }, { 0x9C, L"Num Ent" }, { 0x9D, L"R Ctrl" }, { 0xB8, L"R Alt" }, { 0xB7, L"PrtSc" }, { 0xC5, L"Pause" }, { 0xC7, L"Home" }, { 0xC9, L"PgUp" },
        { 0xCF, L"End" }, { 0xD1, L"PgDn" }, { 0xD2, L"Ins" }, { 0xD3, L"Del" }, { 0xDB, L"Win" }, { 0xDC, L"R Win" }, { 0xDD, L"Menu" } };
    if (key == SHIFT) return L"Shift"; if (key == CTRL) return L"Ctrl"; if (key == ALT) return L"Alt"; if (key == UNKNOWN) return L"?";
    const int code = CodeOf(key); if (!code) return L"";
    for (const auto& n : NAMES) if (n.code == code) return n.text;
    if (code >= 0x3B && code <= 0x44) { const int f = code - 0x3A; room[0] = L'F'; room[1] = (wchar_t)(f == 10 ? L'1' : L'0' + f); room[2] = f == 10 ? L'0' : 0; room[3] = 0; return room; }
    if (code > 0x56) return L"";
    // What stands on the key depends on the keyboard: a German Z is where the American Y is.
    static const char US[] = "??1234567890-=??QWERTYUIOP[]??ASDFGHJKL;'`?\\ZXCVBNM,./"; const UINT vk = MapVirtualKeyW(code, MAPVK_VSC_TO_VK); UINT c = vk ? MapVirtualKeyW(vk, MAPVK_VK_TO_CHAR) & 0xFFFF : 0;
    if (c < 33 || c == 127) c = code < (int)sizeof US - 1 ? US[code] : code == 0x56 ? '\\' : 0;
    room[0] = (wchar_t)c; room[1] = 0; return room;
}
bool Has(int key) { if (IsMouse(key) || ArrowOf(key)) return true; wchar_t r[8]; return Label(key, r)[0] != 0; }

// ---- pictures --------------------------------------------------------------------------
struct Px { float r = 0, g = 0, b = 0, a = 0; };
struct Pic { int w = 0, h = 0; std::vector<Px> p; Pic() {} Pic(int W, int H) : w(W), h(H), p(W * H) {} Px& at(int x, int y) { return p[y * w + x]; }
    Px get(int x, int y) const { return x < 0 || y < 0 || x >= w || y >= h ? Px() : p[y * w + x]; } };
static void Over(Px& d, const Px& s) { const float a = s.a + d.a * (1 - s.a); if (a <= 0) return; const float k = s.a / a; d.r += (s.r - d.r) * k; d.g += (s.g - d.g) * k; d.b += (s.b - d.b) * k; d.a = a; }

static void Block(const BYTE* o, Px* out, bool dxt3 = false) {      // one of DXT5; the English small font has sheets in DXT3
    float al[8] = { o[0] / 255.f, o[1] / 255.f }; for (int k = 2; k < 8; k++) al[k] = o[0] > o[1] ? ((8 - k) * al[0] + (k - 1) * al[1]) / 7 : k < 6 ? ((6 - k) * al[0] + (k - 1) * al[1]) / 5 : k == 6 ? 0.f : 1.f;
    U64 bits = 0; memcpy(&bits, o + 2, 6); WORD c[2]; DWORD pick; memcpy(c, o + 8, 4); memcpy(&pick, o + 12, 4); Px pal[4];
    for (int k = 0; k < 2; k++) { pal[k].r = (c[k] >> 11) / 31.f; pal[k].g = (c[k] >> 5 & 63) / 63.f; pal[k].b = (c[k] & 31) / 31.f; }
    for (int k = 2; k < 4; k++) { const float t = k == 2 ? 1 / 3.f : 2 / 3.f; pal[k].r = pal[0].r + (pal[1].r - pal[0].r) * t; pal[k].g = pal[0].g + (pal[1].g - pal[0].g) * t; pal[k].b = pal[0].b + (pal[1].b - pal[0].b) * t; }
    for (int i = 0; i < 16; i++) { out[i] = pal[pick >> (2 * i) & 3]; out[i].a = dxt3 ? (o[i >> 1] >> (i & 1) * 4 & 15) / 15.f : al[bits >> (3 * i) & 7]; }
}
static void Pack(const Px* in, BYTE* o) {                // and back; what cannot be seen has no say in the colors
    float lo = 1, hi = 0; for (int i = 0; i < 16; i++) { lo = min(lo, in[i].a); hi = max(hi, in[i].a); }
    o[0] = (BYTE)(hi * 255 + .5f); o[1] = (BYTE)(lo * 255 + .5f); U64 bits = 0;
    if (o[0] > o[1]) for (int i = 0; i < 16; i++) { const int k = (int)((in[i].a * 255 - o[1]) * 7 / (o[0] - o[1]) + .5f); bits |= (U64)(k >= 7 ? 0 : k <= 0 ? 1 : 8 - k) << (3 * i); }
    memcpy(o + 2, &bits, 6);
    float mean[3] = {}, n = 0; for (int i = 0; i < 16; i++) { const float w = in[i].a; mean[0] += in[i].r * w; mean[1] += in[i].g * w; mean[2] += in[i].b * w; n += w; }
    if (n <= 0) { memset(o + 8, 0, 8); return; } for (float& m : mean) m /= n;
    float cov[6] = {}; for (int i = 0; i < 16; i++) { const float w = in[i].a, r = in[i].r - mean[0], g = in[i].g - mean[1], b = in[i].b - mean[2]; cov[0] += w * r * r; cov[1] += w * r * g; cov[2] += w * r * b; cov[3] += w * g * g; cov[4] += w * g * b; cov[5] += w * b * b; }
    float ax[3] = { 1, 1, 1 }; for (int k = 0; k < 8; k++) { const float x = cov[0] * ax[0] + cov[1] * ax[1] + cov[2] * ax[2], y = cov[1] * ax[0] + cov[3] * ax[1] + cov[4] * ax[2], z = cov[2] * ax[0] + cov[4] * ax[1] + cov[5] * ax[2], l = sqrtf(x * x + y * y + z * z); if (l < 1e-9f) break; ax[0] = x / l; ax[1] = y / l; ax[2] = z / l; }
    const float l2 = ax[0] * ax[0] + ax[1] * ax[1] + ax[2] * ax[2]; float t0 = 1e9f, t1 = -1e9f;
    for (int i = 0; i < 16; i++) if (in[i].a > .02f) { const float t = ((in[i].r - mean[0]) * ax[0] + (in[i].g - mean[1]) * ax[1] + (in[i].b - mean[2]) * ax[2]) / l2; t0 = min(t0, t); t1 = max(t1, t); }
    if (t0 > t1) t0 = t1 = 0;
    const auto to = [&](float t) { const auto q = [&](int k, int m) { return (int)(max(0.f, min(1.f, mean[k] + ax[k] * t)) * m + .5f); }; return (WORD)(q(0, 31) << 11 | q(1, 63) << 5 | q(2, 31)); };
    WORD c[2] = { to(t1), to(t0) }; if (c[0] < c[1]) std::swap(c[0], c[1]); memcpy(o + 8, c, 4); memset(o + 12, 0, 4); if (c[0] == c[1]) return;
    Px pal[16]; Block(o, pal); DWORD pick = 0; BYTE t[16]; memcpy(t, o, 16); const DWORD all = 0xE4; memcpy(t + 12, &all, 4); Block(t, pal);      // its first four are the four colors
    for (int i = 0; i < 16; i++) { int best = 0; float d = 1e9f; for (int k = 0; k < 4; k++) { const float r = in[i].r - pal[k].r, g = in[i].g - pal[k].g, b = in[i].b - pal[k].b, e = r * r + g * g + b * b; if (e < d) { d = e; best = k; } } pick |= (DWORD)best << (2 * i); }
    memcpy(o + 12, &pick, 4);
}

// ---- the font ----------------------------------------------------------------------------
// .ccm: + 4 size, + 8 line height, + 0xE boxes, + 0x10 letters, + 0x14 where the boxes are (x0 y0 x1 y1), + 0x18 where the letters are, + 0x1E sheets.
struct Letter { DWORD code, box; short sheet, before, wide, step; DWORD pairs, pairsAt; };
template <class T> static T At(const BYTE* p, size_t o) { T v; memcpy(&v, p + o, sizeof v); return v; }
template <class T> static void Set(std::vector<BYTE>& b, size_t o, T v) { memcpy(&b[o], &v, sizeof v); }
struct Font {
    struct File { const BYTE* p; size_t n; const char* name; const BYTE* entry; }; std::vector<File> files; std::vector<Letter> letters; int line = 0;
    const Letter* Find(DWORD code) const { for (const Letter& l : letters) if (l.code == code) return &l; return nullptr; }
    static const BYTE* Dds(const File& f, int* w, int* h) { for (size_t i = 16; i + 128 < f.n && i < 512; i++) if (!memcmp(f.p + i, "DDS ", 4)) { *h = At<int>(f.p, i + 12); *w = At<int>(f.p, i + 16); return (!memcmp(f.p + i + 84, "DXT5", 4) || !memcmp(f.p + i + 84, "DXT3", 4)) && *w > 0 && *h > 0 && *w <= 4096 && *h <= 4096 && i + 128 + (size_t)*w * *h <= f.n ? f.p + i : nullptr; } return nullptr; }
    bool Cut(DWORD code, Pic& out) const {               // a letter's picture, its box as it is on the sheet
        const Letter* const l = Find(code); if (!l || l->sheet < 0 || (size_t)l->sheet + 1 >= files.size()) return false; const File& c = files[0]; if (l->box + 8 > c.n) return false;
        int w = 0, h = 0; const BYTE* d = Dds(files[l->sheet + 1], &w, &h); if (!d) return false; const bool dxt3 = d[87] == '3'; d += 128;
        const int x0 = At<short>(c.p, l->box), y0 = At<short>(c.p, l->box + 2), x1 = At<short>(c.p, l->box + 4), y1 = At<short>(c.p, l->box + 6); if (x1 <= x0 || y1 <= y0 || x1 - x0 > 256 || y1 - y0 > 256) return false;
        out = Pic(x1 - x0, y1 - y0); Px b[16];
        for (int y = 0; y < out.h; y++) for (int x = 0; x < out.w; x++) { const int sx = x0 + x, sy = y0 + y; if (sx < 0 || sy < 0 || sx >= w || sy >= h) continue; Block(d + ((size_t)(sy / 4) * (w / 4) + sx / 4) * 16, b, dxt3); out.at(x, y) = b[(sy & 3) * 4 + (sx & 3)]; }
        return true;
    }
};

// ---- the metal ---------------------------------------------------------------------------
// From the right bumper's sign (2466), whose left half is a plain plate behind its letters:
// one color for each line of it, the letters left out. A key has it as its edge; its face is
// the same metal, dark, so that what stands on it is read at a glance. Keys are a little higher
// than the game's own signs, as high as the line has room for.
struct Metal { std::vector<Px> line; int top = 0, bottom = 0, h = 0; float unit = 1; Px yellow; };
static float Light(const Px& p) { return p.r * .3f + p.g * .59f + p.b * .11f; }
static bool Melt(const Font& f, Metal& m) {
    Pic rb; if (!f.Cut(0x2466, rb) || rb.w < 20 || rb.h < 20) return false; m.h = rb.h;
    m.line.assign(rb.h, Px()); int top = -1, bottom = -1;
    for (int y = 0; y < rb.h; y++) { if (rb.get(1, y).a > .75f) { if (top < 0) top = y; bottom = y; } }
    if (top < 0 || bottom - top < rb.h / 2) return false; const int n = bottom - top + 1, clean = max(2, n / 7);
    // The lines over and under its letters are the metal alone; between them it goes evenly from one to the other.
    const auto mean = [&](int y) { Px s; float k = 0; for (int x = 4; x < rb.w * 2 / 5; x++) { const Px p = rb.get(x, y); s.r += p.r; s.g += p.g; s.b += p.b; s.a += p.a; k++; } s.r /= k; s.g /= k; s.b /= k; s.a /= k; return s; };
    int a = top + clean, b = bottom - clean; const auto flat = [&](int y) { float lo = 9, hi = 0; for (int x = 4; x < rb.w * 2 / 5; x++) { const float l = Light(rb.get(x, y)); lo = min(lo, l); hi = max(hi, l); } return hi - lo < .12f; };
    a = top; while (a + 1 < b && flat(a + 1)) a++; b = bottom; while (b - 1 > a && flat(b - 1)) b--; if (a - top < 1 || bottom - b < 1) return false;
    for (int y = 0; y < rb.h; y++) if (y <= a || y >= b) m.line[y] = mean(y); const Px pa = m.line[a], pb = m.line[b];
    for (int y = a + 1; y < b; y++) { const float t = (float)(y - a) / (b - a); Px& p = m.line[y]; p.r = pa.r + (pb.r - pa.r) * t; p.g = pa.g + (pb.g - pa.g) * t; p.b = pa.b + (pb.b - pa.b) * t; p.a = 1; }
    m.unit = n / 28.f;                                   // the plate is 28 high in the big font
    const int grow = (int)(2.2f * m.unit + .5f); m.top = max(0, top - grow); m.bottom = min(rb.h - 1, bottom + grow); const std::vector<Px> was = m.line;
    for (int y = 0; y < rb.h; y++) { m.line[y] = was[max(top, min(bottom, top + (int)((y - m.top + .5f) * n / (m.bottom - m.top + 1))))]; m.line[y].a = 1; }
    // The yellow of its arrows, from the stick's sign: what is far more yellow than blue.
    Pic st; m.yellow.r = .97f; m.yellow.g = .97f; m.yellow.b = .47f; m.yellow.a = 1; if (f.Cut(0x2471, st)) { Px s; float k = 0; for (const Px& p : st.p) if (p.a > .9f && p.r > .85f && p.g > .85f && p.b < p.r * .7f) { s.r += p.r; s.g += p.g; s.b += p.b; k++; } if (k > 8) { m.yellow.r = s.r / k; m.yellow.g = s.g / k; m.yellow.b = s.b / k; } }
    return true;
}
static float Box(float x, float y, float x0, float y0, float x1, float y1, float r) { const float dx = max(max(x0 + r - x, x - x1 + r), 0.f), dy = max(max(y0 + r - y, y - y1 + r), 0.f); return dx > 0 || dy > 0 ? r - sqrtf(dx * dx + dy * dy) : min(min(x - x0, x1 - x), min(y - y0, y1 - y)); }
// A dot of a key or a mouse that is `in` within its outline: the edge of light metal, a dark line inside it, the dark face.
static Px Iron(const Metal& m, int y, float in, bool lit) {
    const Px& metal = m.line[max(m.top, min(m.bottom, y))]; const float u = m.unit, rim = max(1.15f, 1.7f * u), line = max(.7f, .9f * u); const float t = (float)(y - m.top) / max(1, m.bottom - m.top); Px c; c.a = 1;
    const float k = in < rim ? (lit ? .98f : .72f) : in < rim + line ? .05f : .235f - .10f * t; c.r = min(1.f, metal.r * k); c.g = min(1.f, metal.g * k * .985f); c.b = min(1.f, metal.b * k * .94f); return c;
}
static void Mix(Px& d, const Px& c) { const float A = d.a + c.a / 16; if (A > 0) { const float t = c.a / 16 / A; d.r += (c.r - d.r) * t; d.g += (c.g - d.g) * t; d.b += (c.b - d.b) * t; } d.a = A; }
static Pic Plate(const Metal& m, int w) {
    Pic p(w, m.h); const float y0 = (float)m.top, y1 = (float)m.bottom + 1;
    for (int y = 0; y < m.h; y++) for (int x = 0; x < w; x++) for (int k = 0; k < 16; k++) { const float a = x + (k % 4 + .5f) / 4, b = y + (k / 4 + .5f) / 4, in = Box(a, b, 0, y0, (float)w, y1, 3.6f * m.unit); if (in > 0) Mix(p.at(x, y), Iron(m, y, in, a - 0 < w - a ? a < w * .5f && b - y0 < y1 - b + 2 : b - y0 < y1 - b && w - a > b - y0)); }
    return p;
}

// ---- drawing on it -------------------------------------------------------------------------
// `inside` says how far a point is within a shape, in dots. Yellow with the dark edge the signs' letters have.
template <class F> static void Shape(Pic& p, const Px& color, float rim, F inside) {
    for (int pass = 0; pass < 2; pass++) { if (!pass && rim <= 0) continue; for (int y = 0; y < p.h; y++) for (int x = 0; x < p.w; x++) { float in = 0; for (int k = 0; k < 16; k++) in += inside(x + (k % 4 + .5f) / 4, y + (k / 4 + .5f) / 4) > (pass ? 0 : -rim) ? 1 / 16.f : 0; if (in <= 0) continue; Px c = pass ? color : Px(); c.a = in * (pass ? color.a : .95f); Over(p.at(x, y), c); } }
}
static float Triangle(float x, float y, float cx, float cy, float r, int way) {      // way 1 up, 2 down, 4 left, 8 right
    float u = x - cx, v = y - cy; if (way == 2) v = -v; if (way == 4) { const float t = u; u = v; v = t; } if (way == 8) { const float t = u; u = v; v = -t; }
    const float a = (v + r * .6f), b = r * .6f - v; return min(b, (a - fabsf(u) * 1.15f) * .656f);
}
static void Arrows(Pic& p, const Metal& m, int ways) {
    const float cx = p.w * .5f, cy = (m.top + m.bottom + 1) * .5f, u = m.unit, one = ways & (ways - 1) ? 5.2f * u : 9.4f * u, off = ways & (ways - 1) ? 8.2f * u : 0;
    for (int w = 1; w < 16; w <<= 1) if (ways & w) { const float x = cx + (w == 4 ? -off : w == 8 ? off : 0), y = cy + (w == 1 ? -off : w == 2 ? off : 0); Shape(p, m.yellow, 1.5f * u, [&](float a, float b) { return Triangle(a, b, x, y, one, w); }); }
}
static Pic Mouse(const Metal& m, int key) {
    const float u = m.unit; const bool moves = key == MOVE, turns = key == WHEEL_UP || key == WHEEL_DOWN; const int w = (int)((moves ? 36 : turns ? 32 : 24) * u + .5f); Pic p(w, m.h); const float scale = moves ? .62f : 1.f, cy = (m.top + m.bottom + 1) * .5f, hh = (m.bottom - m.top + 1) * .5f * scale, hw = 10.2f * u * scale, cx = turns ? hw + 1.2f * u : w * .5f;
    const float x0 = cx - hw, x1 = cx + hw, y0 = cy - hh, y1 = cy + hh, split = y0 + hh * .86f, round = hw * .92f; const auto body = [&](float x, float y) { return Box(x, y, x0, y0, x1, y1, round); };
    const Px& mid = m.line[(m.top + m.bottom) / 2]; Px light; light.r = mid.r * .85f; light.g = mid.g * .84f; light.b = mid.b * .8f; light.a = 1; const float seam = max(.5f, .6f * u), wx = 1.9f * u * scale, wy0 = y0 + hh * .26f, wy1 = y0 + hh * .74f;
    for (int y = 0; y < p.h; y++) for (int x = 0; x < w; x++) for (int k = 0; k < 16; k++) {
        const float a = x + (k % 4 + .5f) / 4, b = y + (k / 4 + .5f) / 4, in = body(a, b); if (in <= 0) continue; Px c = Iron(m, (int)(m.top + (b - y0) / (2 * hh) * (m.bottom - m.top + 1)), in, a < cx || b < cy); const float rim = max(1.15f, 1.7f * u);
        const float wheel = Box(a, b, cx - wx, wy0, cx + wx, wy1, wx); const bool button = b < split, left = a < cx;
        if (in > rim) {
            if (wheel > 0) c = key == MIDDLE || turns ? m.yellow : light;
            else if (wheel < -seam * 1.6f && button && ((key == LEFT && left) || (key == RIGHT && !left)) && fabsf(a - cx) >= seam && split - b >= seam) c = m.yellow;
            else if (wheel < -seam * 1.6f && (fabsf(b - split) < seam || (button && fabsf(a - cx) < seam))) c = light;
        }
        Mix(p.at(x, y), c);
    }
    if (turns) { const int way = key == WHEEL_UP ? 1 : 2; const float ax = x1 + (w - x1) * .5f - .3f * u; Shape(p, m.yellow, 1.3f * u, [&](float a, float b) { return Triangle(a, b, ax, cy, 5.2f * u, way); }); }
    if (moves) for (int way = 1; way < 16; way <<= 1) { const float ox = way == 4 ? -hw - 5.f * u : way == 8 ? hw + 5.f * u : 0, oy = way == 1 ? -hh - 3.6f * u : way == 2 ? hh + 3.6f * u : 0; Shape(p, m.yellow, 1.1f * u, [&](float a, float b) { return Triangle(a, b, cx + ox, cy + oy, 3.6f * u, way); }); }
    return p;
}

// The font's own letters, a little heavier and the color of old ivory: they are thin, and on a
// key they are smaller than in a line.
struct Script { const Font& f; int capTop = 0, capBottom = 0; bool ok = false;
    explicit Script(const Font& font) : f(font) { Pic h; if (!f.Cut('H', h)) return; capTop = -1; for (int y = 0; y < h.h; y++) { bool on = false; for (int x = 0; x < h.w; x++) { const Px p = h.get(x, y); on |= p.a > .5f && Light(p) > .5f; } if (on) { if (capTop < 0) capTop = y; capBottom = y + 1; } } ok = capTop >= 0 && capBottom - capTop > 6; }
    static float Ink(const Pic& g, float x, float y) { x -= .5f; y -= .5f; const int ix = (int)floorf(x), iy = (int)floorf(y); const float fx = x - ix, fy = y - iy; const auto v = [&](int a, int b) { const Px p = g.get(a, b); return p.a * min(1.f, Light(p) * 1.15f); }; return (v(ix, iy) * (1 - fx) + v(ix + 1, iy) * fx) * (1 - fy) + (v(ix, iy + 1) * (1 - fx) + v(ix + 1, iy + 1) * fx) * fy; }
    struct Run { std::vector<Pic> g; std::vector<float> x; float wide = 0, scale = 1; };
    Run Lay(const wchar_t* t, float cap) const {
        Run r; r.scale = cap / (capBottom - capTop); float at = 0, first = 1e9f, last = 0;
        for (; *t; ++t) { const Letter* const l = f.Find(*t); if (!l) continue; Pic g; if (*t == L' ' || !f.Cut(*t, g)) { at += l->step * r.scale * .7f; continue; }
            int a = g.w, b = 0; for (int y = 0; y < g.h; y++) for (int x = 0; x < g.w; x++) if (g.get(x, y).a > .5f && Light(g.get(x, y)) > .5f) { a = min(a, x); b = max(b, x + 1); } if (a >= b) { a = 0; b = g.w; }
            r.x.push_back(at - a * r.scale); first = min(first, at); last = max(last, at + (b - a) * r.scale); at += (b - a) * r.scale + max(1.1f, 1.7f * cap / 15); r.g.push_back(g); }
        r.wide = last > 0 ? last : 0; return r;
    }
    void Write(Pic& p, const Run& r, float x0, float middle, float u) const {
        const float y0 = middle - (capTop + capBottom) * .5f * r.scale, bold = .45f * u; std::vector<float> ink(p.w * p.h);
        for (int y = 0; y < p.h; y++) for (int x = 0; x < p.w; x++) { float s = 0; for (int k = 0; k < 16; k++) { const float a = x + (k % 4 + .5f) / 4, b = y + (k / 4 + .5f) / 4; float best = 0; for (size_t g = 0; g < r.g.size(); g++) for (int o = -1; o < 2; o++) best = max(best, Ink(r.g[g], (a - x0 - r.x[g] + o * bold) / r.scale, (b - y0) / r.scale)); s += min(1.f, max(0.f, (best - .3f) * 2.2f)); } ink[y * p.w + x] = s / 16; }
        for (int y = 0; y < p.h; y++) for (int x = 0; x < p.w; x++) if (ink[y * p.w + x] > 0) { Px c; c.r = 1; c.g = .975f; c.b = .90f; c.a = ink[y * p.w + x]; Over(p.at(x, y), c); }
    }
};
static bool Draw(const Metal& m, const Script& s, int key, Pic& out) {
    if (IsMouse(key)) { out = Mouse(m, key); return true; }
    const float u = m.unit, middle = (m.top + m.bottom + 1) * .5f; const int square = m.bottom - m.top + 1;
    if (const int ways = ArrowOf(key)) { out = Plate(m, ways & (ways - 1) ? (int)(36 * u + .5f) : square); Arrows(out, m, ways); return true; }
    wchar_t room[8]; const wchar_t* t = Label(key, room); if (!t[0]) return false; const bool one = !t[1];
    Script::Run r = s.Lay(t, (one ? 20.5f : 17.5f) * u); if (r.g.empty()) r = s.Lay(L"?", 20.5f * u); if (r.g.empty()) return false;
    const int w = max(square, (int)ceilf(r.wide + 11 * u)); out = Plate(m, w); s.Write(out, r, (w - r.wide) * .5f, middle + (one ? 0 : -.3f * u), u); return true;
}

// ---- the file ----------------------------------------------------------------------------
bool Extend(const BYTE* file, std::vector<BYTE>& out, const char** why) {
    *why = "not a font file"; if (!file || memcmp(file, "BND4", 4)) return false; const int count = At<int>(file, 0xC); const size_t each = (size_t)At<U64>(file, 0x20); if (count < 2 || count > 200 || each != 0x24) return false;
    Font f; for (int i = 0; i < count; i++) { const BYTE* const e = file + 0x40 + i * each; f.files.push_back({ file + At<DWORD>(e, 0x18), (size_t)At<U64>(e, 8), (const char*)file + At<DWORD>(e, 0x20), e }); }
    const BYTE* const ccm = f.files[0].p; const size_t size = f.files[0].n; if (size < 0x20 || At<DWORD>(ccm, 0) != 0x20000 || At<DWORD>(ccm, 4) != size) return false;
    const int boxes = At<WORD>(ccm, 0xE), letters = At<int>(ccm, 0x10), sheets = At<WORD>(ccm, 0x1E); const DWORD boxAt = At<DWORD>(ccm, 0x14), letterAt = At<DWORD>(ccm, 0x18); f.line = At<WORD>(ccm, 8);
    *why = "another layout of the letters"; if (sheets + 1 != count || letters < 100 || boxAt + 8u * boxes > letterAt || letterAt + 24u * letters > size) return false;
    f.letters.resize(letters); memcpy(f.letters.data(), ccm + letterAt, 24u * letters); for (const Letter& l : f.letters) if ((l.code >= FIRST && l.code < FIRST + END) || l.pairs) return false;
    *why = "no metal in its signs"; Metal m; if (!Melt(f, m)) return false; const Script s(f); *why = "no letters"; if (!s.ok) return false;
    // The sheet: rows of pictures, each a line high, with room between them.
    struct One { int key; Pic p; int x, y; }; std::vector<One> all; for (int k = 0; k < END; k++) { if (!Has(k)) continue; One o; o.key = k; if (!Draw(m, s, k, o.p)) continue; all.push_back(o); }
    const int W = 1024; int x = 2, y = 2; for (One& o : all) { if (x + o.p.w + 2 > W) { x = 2; y += m.h + 3; } o.x = x; o.y = y; x += o.p.w + 3; } int H = 128; while (H < y + m.h + 2) H *= 2; *why = "too many pictures"; if (H > 2048 || boxes + all.size() > 0xFFFF) return false;
    Pic sheet(W, H); for (One& o : all) for (int b = 0; b < o.p.h; b++) for (int a = 0; a < o.p.w; a++) sheet.at(o.x + a, o.y + b) = o.p.at(a, b);
    // Its file is the first sheet's, with another picture.
    int w0 = 0, h0 = 0; const Font::File& like = f.files[1]; const BYTE* const dds = Font::Dds(like, &w0, &h0); *why = "another kind of sheet"; if (!dds || dds[87] != '5') return false; const size_t head = dds - like.p, tail = like.n - head - 128 - (size_t)w0 * h0; if (memcmp(like.p, "TPF", 4) || tail > 64) return false;
    std::vector<BYTE> tpf(head + 128 + (size_t)W * H); memcpy(tpf.data(), like.p, head + 128); Set(tpf, head + 12, H); Set(tpf, head + 16, W); if (At<DWORD>(like.p, head + 20)) Set(tpf, head + 20, (DWORD)(W * H)); Set(tpf, 4, At<DWORD>(like.p, 4) + (DWORD)(W * H - w0 * h0)); if (At<DWORD>(like.p, 0x14) != (DWORD)(128 + w0 * h0) || At<DWORD>(like.p, 0x10) != head) return false; Set(tpf, 0x14, (DWORD)(128 + W * H));
    for (size_t i = 0x1C; i + 1 < head; i++) if (like.p[i] == '0' && !like.p[i + 1] && i > 0x24) { tpf[i] = 'K'; break; }      // ..._0 is ..._K
    for (int by = 0; by < H / 4; by++) for (int bx = 0; bx < W / 4; bx++) { Px b[16]; for (int i = 0; i < 16; i++) b[i] = sheet.at(bx * 4 + i % 4, by * 4 + i / 4); Pack(b, &tpf[head + 128 + ((size_t)by * (W / 4) + bx) * 16]); }
    // The letters, in the order of their codes. As wide on the screen as the signs beside them.
    const Letter* const rb = f.Find(0x2466); const float k = (float)rb->wide / (At<short>(ccm, rb->box + 4) - At<short>(ccm, rb->box)); std::vector<BYTE> c(ccm, ccm + boxAt + 8 * boxes); const DWORD more = (DWORD)(8 * all.size());
    std::vector<Letter> mine; for (const One& o : all) { const short b[4] = { (short)o.x, (short)o.y, (short)(o.x + o.p.w), (short)(o.y + o.p.h) }; Letter l = {}; l.code = FIRST + o.key; l.box = (DWORD)c.size(); c.insert(c.end(), (const BYTE*)b, (const BYTE*)b + 8); l.sheet = (short)sheets; l.before = rb->before; l.wide = (short)(o.p.w * k + .5f); l.step = (short)(l.wide + max(1, rb->step - rb->wide)); mine.push_back(l); }
    c.insert(c.end(), ccm + boxAt + 8 * boxes, ccm + letterAt); std::vector<Letter> merged = f.letters; merged.insert(merged.end(), mine.begin(), mine.end()); std::stable_sort(merged.begin(), merged.end(), [](const Letter& a, const Letter& b) { return a.code < b.code; });
    c.insert(c.end(), (const BYTE*)merged.data(), (const BYTE*)merged.data() + 24 * merged.size()); c.insert(c.end(), ccm + letterAt + 24 * letters, ccm + size);
    Set(c, 4, (DWORD)c.size()); Set(c, 0xE, (WORD)(boxes + all.size())); Set(c, 0x10, (int)merged.size()); Set(c, 0x18, letterAt + more); Set(c, 0x1E, (WORD)(sheets + 1));
    // The pack: as it was, one file longer.
    out.assign(file, file + 0x40); Set(out, 0xC, count + 1); out.resize(0x40 + each * (count + 1)); std::vector<DWORD> names; for (int i = 0; i <= count; i++) { names.push_back((DWORD)out.size()); const char* n = i < count ? f.files[i].name : "FeFont_Keys.tpf"; out.insert(out.end(), (const BYTE*)n, (const BYTE*)n + strlen(n) + 1); }
    Set(out, 0x28, (U64)out.size());
    for (int i = 0; i <= count; i++) { const BYTE* const p = !i ? c.data() : i < count ? f.files[i].p : tpf.data(); const size_t n = !i ? c.size() : i < count ? f.files[i].n : tpf.size(); while (out.size() & 15) out.push_back(0); const size_t at = out.size(), e = 0x40 + i * each; out.insert(out.end(), p, p + n);
        memcpy(&out[e], f.files[min(i, count - 1)].entry, each); Set(out, e + 8, (U64)n); Set(out, e + 0x10, (U64)n); Set(out, e + 0x18, (DWORD)at); if (i == count) Set(out, e + 0x1C, i); Set(out, e + 0x20, names[i]); }
    *why = ""; return true;
}

// ---- in front of the loader ------------------------------------------------------------------
static const U64 RVA_LOAD = 0xB5F740;
static const BYTE LOAD_IS[18] = { 0x40,0x55,0x41,0x54,0x41,0x55,0x48,0x8D,0x6C,0x24,0x90,0x48,0x81,0xEC,0x70,0x01,0x00,0x00 };
typedef BYTE (*LoadFn)(void*, const BYTE*);
static LoadFn g_load = nullptr; static Hooks::Patch g_patch = {}; static volatile LONG g_fonts = 0, g_made = 0; static const char* volatile g_why = "";
static const BYTE* Made(const BYTE* file) {
    // Kept for good: a texture may be read from it after the loader is back. Two fonts, a megabyte each.
    auto* const more = new std::vector<BYTE>(); const char* why = ""; bool ok = false; try { ok = Extend(file, *more, &why); } catch (...) { why = "no memory"; } g_why = why; if (ok) return more->data(); delete more; return nullptr;
}
static const BYTE* Try(const BYTE* file) { __try { return Made(file); } __except (EXCEPTION_EXECUTE_HANDLER) { g_why = "it could not be read"; return nullptr; } }
static BYTE Load(void* font, const BYTE* file) {
    if (!file) return g_load(font, file); InterlockedIncrement(&g_fonts); const BYTE* const more = Try(file); const BYTE ok = g_load(font, more ? more : file); if (more && ok) { InterlockedIncrement(&g_made); return ok; }
    return more ? g_load(font, file) : ok;               // not taken: as the game has it
}
bool Install(U64 exe) { if (g_load) return true; BYTE* const room = Hooks::Room(); return room && Hooks::Put(g_patch, exe + RVA_LOAD, LOAD_IS, sizeof LOAD_IS, (void*)&Load, room, (void**)&g_load); }
Count Made() { return { g_fonts, g_made, g_why }; }
}
