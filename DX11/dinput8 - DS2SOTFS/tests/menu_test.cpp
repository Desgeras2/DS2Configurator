#include <windows.h>
static int tW = 1920, tH = 1080;
static HWND tFg() { return (HWND)1; }
static DWORD tPid(HWND, DWORD* p) { *p = GetCurrentProcessId(); return 1; }
static BOOL tRect(HWND, RECT* r) { *r = { 0, 0, tW, tH }; return 1; }
#define GetForegroundWindow tFg
#define GetWindowThreadProcessId tPid
#define GetClientRect tRect
#include "firstperson.h"
namespace FirstPerson { static bool TestReticle() { return true; } }
#define ShowReticle TestReticle
#include "controls.h"
#include <cstring>
namespace Controls { static bool t_ask = false; static bool TestAsk() { return t_ask; }
static int TestChoices(Choice* o, int) { const struct { int id; bool s; const char* n; } l[] = { { 31010000, true, "Soul Arrow" }, { 31080000, true, "Homing Crystal Soulmass" }, { 60155000, false, "Estus Flask" }, { 60010000, false, "Lifegem" } }; for (int i = 0; i < 4; i++) { o[i].id = l[i].id; o[i].spell = l[i].s; strcpy_s(o[i].name, l[i].n); } return 4; } }
#define AskNow TestAsk
#define Choices TestChoices
#include "menu.cpp"
extern "C" __declspec(dllexport) void TestSight(float s) { reticle = s > 0; reticleSize = s; }
extern "C" __declspec(dllexport) void TestScreen(int w, int h) { tW = w; tH = h; }
extern "C" __declspec(dllexport) void TestAskFor(int on) { Controls::t_ask = on != 0; }
extern "C" __declspec(dllexport) void TestTab(int t) { g_tab = t; g_focus = 0; }
extern "C" __declspec(dllexport) int TestAt() { return g_tab; }
