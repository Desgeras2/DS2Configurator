#include <windows.h>
struct Pad { WORD b; BYTE lt, rt; SHORT lx, ly, rx, ry; }; struct St { DWORD p; Pad g; };
extern "C" __declspec(dllexport) Pad T_pad = {}; static DWORD n;
extern "C" DWORD WINAPI XInputGetState(DWORD u, St* s) { if (u) return 1167; s->p = ++n; s->g = T_pad; return 0; }
