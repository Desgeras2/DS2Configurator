#define NOMINMAX
// A stand-in d3d11.dll: the loader's drawing calls painted into memory, its input calls scripted.
#include <windows.h>
#include <vector>
#include <cmath>
#include <cstdio>
#include <algorithm>
#include "files/LoaderMod.h"
struct Spr { int w, h; std::vector<BYTE> px; };
static std::vector<Spr> sprites(1); struct Fnt { int spr, w, h, line; LoaderGlyphDesc g[128]; }; static std::vector<Fnt> fonts(1);
static int W = 1920, H = 1080; static std::vector<float> fb;
extern "C" { __declspec(dllexport) int T_mx, T_my, T_down, T_press, T_keys[256], T_pressed[256], T_block, T_own; }
static void Put(int x, int y, const float* c) { if (x < 0 || y < 0 || x >= W || y >= H) return; float* o = &fb[((size_t)y * W + x) * 3]; for (int i = 0; i < 3; i++) o[i] = c[i] + o[i] * (1 - c[3]); }
extern "C" {
__declspec(dllexport) void T_Begin(int w, int h) { W = w; H = h; fb.assign((size_t)w * h * 3, 0); for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) { float* o = &fb[((size_t)y * w + x) * 3]; float v = 0.25f + 0.12f * sinf(x * .01f) * cosf(y * .013f); o[0] = v; o[1] = v * 1.05f; o[2] = v * .9f; } }
__declspec(dllexport) void T_Save(const char* f) { FILE* o = fopen(f, "wb"); BITMAPFILEHEADER a = { 0x4D42, 0, 0, 0, 54 }; BITMAPINFOHEADER b = { 40, W, -H, 1, 24 }; fwrite(&a, 14, 1, o); fwrite(&b, 40, 1, o); std::vector<BYTE> r((W * 3 + 3) & ~3); for (int y = 0; y < H; y++) { for (int x = 0; x < W; x++) for (int i = 0; i < 3; i++) r[x * 3 + i] = (BYTE)(std::min(1.f, fb[((size_t)y * W + x) * 3 + 2 - i]) * 255); fwrite(r.data(), 1, r.size(), o); } fclose(o); }
void Loader_DrawRect(float x0, float y0, float x1, float y1, uint32_t c) { float k[4] = { (c >> 16 & 255) / 255.f, (c >> 8 & 255) / 255.f, (c & 255) / 255.f, (c >> 24) / 255.f }; for (int y = (int)ceilf(y0 - .5f); y + .5f < y1; y++) for (int x = (int)ceilf(x0 - .5f); x + .5f < x1; x++) Put(x, y, k); }
void Loader_DrawRectRounded(float a, float b, float c, float d, float, uint32_t k) { Loader_DrawRect(a, b, c, d, k); }
void Loader_DrawRectRoundedOutline(float a, float b, float c, float d, float, float t, uint32_t k) { Loader_DrawRect(a, b, c, b + t, k); Loader_DrawRect(a, d - t, c, d, k); Loader_DrawRect(a, b, a + t, d, k); Loader_DrawRect(c - t, b, c, d, k); }
void Loader_DrawSpriteUV(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, LoaderSprite s, uint32_t t) {
    if (!s || s >= sprites.size()) return; const Spr& p = sprites[s]; float tc[4] = { (t >> 16 & 255) / 255.f, (t >> 8 & 255) / 255.f, (t & 255) / 255.f, (t >> 24) / 255.f };
    for (int y = (int)ceilf(y0 - .5f); y + .5f < y1; y++) for (int x = (int)ceilf(x0 - .5f); x + .5f < x1; x++) {
        float u = (u0 + (u1 - u0) * (x + .5f - x0) / (x1 - x0)) * p.w - .5f, v = (v0 + (v1 - v0) * (y + .5f - y0) / (y1 - y0)) * p.h - .5f; int ix = (int)floorf(u), iy = (int)floorf(v); float c[4] = {};
        for (int j = 0; j < 2; j++) for (int i = 0; i < 2; i++) { float w = (i ? u - ix : 1 - u + ix) * (j ? v - iy : 1 - v + iy); const BYTE* q = &p.px[((size_t)std::clamp(iy + j, 0, p.h - 1) * p.w + std::clamp(ix + i, 0, p.w - 1)) * 4]; for (int n = 0; n < 4; n++) c[n] += w * q[n] / 255.f * tc[n]; }
        Put(x, y, c); } }
LoaderSprite Loader_RegisterSprite(int w, int h, const void* d) { Spr s = { w, h, std::vector<BYTE>((const BYTE*)d, (const BYTE*)d + (size_t)w * h * 4) }; sprites.push_back(s); return (LoaderSprite)sprites.size() - 1; }
LoaderFont Loader_RegisterFontAtlas(LoaderSprite a, int w, int h, int line, int, int, int, const LoaderGlyphDesc* g) { Fnt f = { (int)a, w, h, line }; memcpy(f.g, g, sizeof f.g); fonts.push_back(f); return (LoaderFont)fonts.size() - 1; }
void Loader_DrawTextFont(LoaderFont f, float x, float y, uint32_t c, const char* t) { if (!f) { for (; *t; t++, x += 9) if (*t != ' ') Loader_DrawRect(x, y + 4, x + 6, y + 14, c); return; } const Fnt& q = fonts[f]; for (; *t; t++) { const auto& g = q.g[*t & 127]; if (g.u1 > g.u0) Loader_DrawSpriteUV(x + g.xoff, y + g.yoff, x + g.xoff + g.u1 - g.u0, y + g.yoff + g.v1 - g.v0, (float)g.u0 / q.w, (float)g.v0 / q.h, (float)g.u1 / q.w, (float)g.v1 / q.h, q.spr, c); x += g.xadvance; } }
int Loader_TextWidthFont(LoaderFont f, const char* t) { int w = 0; for (; *t; t++) w += f ? fonts[f].g[*t & 127].xadvance : 9; return w; }
int Loader_TextHeightFont(LoaderFont f) { return f ? fonts[f].line : 18; }
void Loader_GetMouse(int* x, int* y) { *x = T_mx; *y = T_my; } int Loader_MouseDown(int b) { return !b && T_down; } int Loader_MousePressed(int b) { return !b && T_press; } int Loader_GetMouseWheel() { return 0; }
int Loader_KeyPressed(int k) { return T_pressed[k & 255]; } int Loader_KeyDown(int k) { return T_keys[k & 255]; } void Loader_SetModHotkeys(const unsigned char*, int) {}
void Loader_PushInputBlock() { T_block++; } void Loader_PopInputBlock() { T_block--; } int Loader_IsInputBlocked() { return T_block; } void Loader_SetOwnCursor(int o) { T_own = o; } int Loader_IsLoaderUIOpen() { return 0; }
}
