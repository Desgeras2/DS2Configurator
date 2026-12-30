// Runs the built DS2Configurator.dll against the stand-in loader, in a hidden test folder: uitest <loader> <mod> <outdir>
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <fstream>
#include <sstream>
struct Pad { WORD b; BYTE lt, rt; SHORT lx, ly, rx, ry; }; struct St { DWORD p; Pad g; }; extern "C" __declspec(dllimport) DWORD WINAPI XInputGetState(DWORD, St*);
static int *mx, *my, *down, *press_, *keys, *pressed, *block; static void (*Draw)(); static void (*BeginF)(int, int); static void (*Save)(const char*);
static int W = 1920, H = 1080; static HWND wnd; static int* own;
static void Frame() { BeginF(W, H); Draw(); for (int i = 0; i < 256; i++) pressed[i] = 0; *press_ = 0; }
static void Key(int vk) { pressed[vk] = keys[vk] = 1; Frame(); keys[vk] = 0; Frame(); }
static void Click(int x, int y) { *mx = x; *my = y; Frame(); *down = *press_ = 1; Frame(); *down = 0; Frame(); }
static std::string out; static int fails = 0;
static void Shot(const char* n) { Frame(); Save((out + "\\" + n + ".bmp").c_str()); }
static void Check(bool ok, const char* what) { printf("  %s  %s\n", ok ? "ok  " : "FAIL", what); if (!ok) fails++; }
static LONG WINAPI Crash(EXCEPTION_POINTERS* e) { HMODULE m = 0; GetModuleHandleExA(6, (LPCSTR)e->ExceptionRecord->ExceptionAddress, &m); char n[260]; GetModuleFileNameA(m, n, 260); printf("CRASH %lx at %s+0x%llx\n", e->ExceptionRecord->ExceptionCode, strrchr(n, 92), (char*)e->ExceptionRecord->ExceptionAddress - (char*)m); fflush(stdout); TerminateProcess(GetCurrentProcess(), 99); return 0; }
int main(int, char** a) { setvbuf(stdout, 0, _IONBF, 0); SetUnhandledExceptionFilter(Crash);
    out = a[3];
    // a real window so the menu has a size; never shown
    HMODULE L = LoadLibraryA(a[1]), M = LoadLibraryA(a[2]); if (!L || !M) { printf("load failed %lu\n", GetLastError()); return 1; }
    auto P = [&](const char* n) { return GetProcAddress(L, n); };
    mx = (int*)P("T_mx"); my = (int*)P("T_my"); down = (int*)P("T_down"); press_ = (int*)P("T_press"); keys = (int*)P("T_keys"); pressed = (int*)P("T_pressed"); block = (int*)P("T_block"); own = (int*)P("T_own");
    BeginF = (void(*)(int, int))P("T_Begin"); Save = (void(*)(const char*))P("T_Save"); Draw = (void(*)())GetProcAddress(M, "LoaderMod_OnDrawUI");
    auto Init = (void(*)(void*))GetProcAddress(M, "LoaderMod_Init"); auto Test = (void(*)(int, int))GetProcAddress(M, "TestScreen"); auto Get = (float(*)(const char*))GetProcAddress(M, "TestGet"); auto Load = (void(*)(int))GetProcAddress(M, "TestSaveLoad");
    Load(0); Init(nullptr); Test(W, H); for (int i = 0; i < 60; i++) { Frame(); Sleep(20); }
    LARGE_INTEGER f, t0, t1; QueryPerformanceFrequency(&f);
    Check(*block == 0, "closed: the game keeps its input");
    QueryPerformanceCounter(&t0); Key(VK_OEM_3); QueryPerformanceCounter(&t1); printf("  opening took %.0f ms (drawn on the processor here)\n", (t1.QuadPart - t0.QuadPart) * 1e3 / f.QuadPart);
    Check(*block == 1, "` opens it and the game's input is held");
    Check(*own == 1, "the loader is told not to draw its arrow"); Shot("1_camera"); { float s = Get("side"), f = Get("fov"), l = Get("letter"); for (int i = 0; i < 5; i++) Key(VK_DOWN); Key(VK_DOWN); Key(VK_RETURN); Check(Get("letter") != l, "Cutscene Letterboxing switches"); Key(VK_RETURN); Check(Get("letter") == l, "and back"); for (int i = 0; i < 3; i++) Key(VK_UP); for (int i = 0; i < 6; i++) Key(VK_RIGHT); Check(fabsf(Get("side") - s - 0.30f) < 0.001f && Get("fov") == f, "Horizontal Offset: six steps right are 30 cm"); for (int i = 0; i < 6; i++) Key(VK_LEFT); for (int i = 0; i < 3; i++) Key(VK_UP); } Key(VK_TAB); Shot("2_first"); Key(VK_TAB); Shot("3_hands");
    float v0 = Get("vm"); Key(VK_RIGHT); Check(v0 < 0 && Get("vm") > 1.5f, "the viewmodel FOV is its own once moved");
    Key('7'); Key('0'); Shot("4_typing"); Key(VK_RETURN); Check(fabsf(Get("vm") - 1.2217f) < 0.001f, "70 typed in is 70 degrees");
    Key(VK_DOWN); for (int i = 0; i < 5; i++) Key(VK_RIGHT); Check(fabsf(Get("right") - 0.05f) < 0.0001f, "five steps right are 5 cm");
    Key(VK_DOWN); for (int i = 0; i < 3; i++) Key(VK_LEFT); Check(fabsf(Get("up") + 0.03f) < 0.0001f, "three steps left on Vertical Offset are -3 cm");
    Shot("5_hands_set");
    Key(VK_TAB); Shot("6_hud"); for (int i = 0; i < 5; i++) Key(VK_RIGHT); Check(fabsf(Get("hudscale") - 1.25f) < 0.001f, "HUD Scale: five steps right are 125%");
    Key(VK_DOWN); for (int i = 0; i < 10; i++) Key(VK_LEFT); Check(fabsf(Get("margin") - 0.5f) < 0.001f, "Edge Margin: ten steps left are 50%");
    Key(VK_DOWN); Key(VK_RETURN); Shot("6_layout");
    { *mx = 1650; *my = 975; Frame(); *down = *press_ = 1; Frame(); for (int i = 1; i <= 10; i++) { *mx = 1650 - 60 * i; *my = 975 - 30 * i; Frame(); } *down = 0; Frame(); Check(fabsf(Get("soulx") + 400) < 1.5f && fabsf(Get("souly") + 200) < 1.5f, "dragging the souls 600, 300 pixels moves them 400, 200 units"); Shot("6_dragged");
      Key(VK_RIGHT); Key(VK_RIGHT); Check(fabsf(Get("soulx") + 396) < 1.5f, "arrow keys nudge the one last taken"); Key(VK_TAB); Key(VK_TAB); Key(VK_LEFT); Check(Get("buildx") == -2 && Get("healthx") == 0, "Tab goes to the next one");
      Key(VK_DELETE); Check(Get("buildx") == 0, "Delete puts it back"); }
    Key(VK_ESCAPE); Check(*block == 1, "Esc leaves the layout, not the menu"); Shot("6_back"); Load(1); Load(0); Check(fabsf(Get("soulx") + 396) < 1.5f && fabsf(Get("hudscale") - 1.25f) < 0.001f, "the HUD settings are saved and read back");
    Key(VK_DOWN); { const float m = Get("mana"); Key(VK_RETURN); Check(Get("mana") != m, "MP Bar switches on"); Shot("6_mp"); Load(1); Load(0); Check(Get("mana") != m, "and is kept"); Key(VK_RETURN); Check(Get("mana") == m, "and off"); }
    Key(VK_DOWN); Key(VK_RETURN); Check(Get("soulx") == 0 && Get("hudscale") == 1 && Get("margin") == 1, "Restore Defaults puts the HUD back");
    Key(VK_TAB); Shot("6_hotkeys");
    { Key(VK_RETURN); Frame(); Key('G'); Check((int)Get("kick") == 'G', "the kick key becomes G"); Key(VK_DOWN); Key(VK_RIGHT); Check((int)Get("item1") == 10000, "right on Hotkey 1: the first spell, Soul Arrow"); Key(VK_RIGHT); Check((int)Get("item1") == 80000, "again: Homing Crystal Soulmass"); Key(VK_LEFT); Key(VK_LEFT); Check(Get("item1") == 0, "back to none"); Key(VK_LEFT); Check((int)Get("item1") == 10000 % 100000, "left from none: the last, Lifegem"); Key(VK_RIGHT); Key(VK_RIGHT);
      Key(VK_DOWN); for (int i = 0; i < 3; i++) Key(VK_RIGHT); Check((int)Get("item2") == 601550, "Hotkey 2 holds the Estus Flask"); Key(VK_RETURN); Shot("7_hot_capture"); Key('H'); Check((int)Get("hot2") == 'H', "and is on H"); Key(VK_RETURN); Frame(); Key('G'); Check((int)Get("hot2") == 'G' && (int)Get("kick") == 'H', "a key the kick has: they trade places"); Shot("7_hotkeys_set");
      Click(1330, 1); Load(1); Load(0); Check((int)Get("hot2") == 'G' && (int)Get("item1") == 10000 && (int)Get("item2") == 601550, "hotkeys saved, and read back"); }
    Key(VK_TAB); Shot("6_keys"); Key(VK_DOWN); Key(VK_RETURN); Shot("7_capture"); Key('V'); Check((int)Get("menukey") == 'V' && (int)Get("fpkey") == VK_OEM_3, "a key already used: the two trade places");
    Key(VK_RETURN); Frame(); Key(VK_F2); Check((int)Get("menukey") == VK_F2, "the menu's key becomes F2");
    Key(VK_UP); Key(VK_RETURN); Frame(); Key(VK_ESCAPE); Check(*block == 1 && (int)Get("fpkey") == VK_OEM_3, "Esc while choosing a key keeps it and the menu open");
    { Key(VK_DOWN); Key(VK_DOWN); Key(VK_RETURN); Shot("7_recommended"); Check(Get("preset") == 0 && *block == 1, "Recommended Controls: shown, nothing changed yet"); Key(VK_ESCAPE); Check(*block == 1 && Get("preset") == 0, "Esc goes back to the System page"); Shot("7_back"); }
    Load(1); Load(0); Check((int)Get("menukey") == VK_F2 && fabsf(Get("vm") - 1.222f) < 0.001f && fabsf(Get("right") - 0.05f) < 0.0001f && (int)Get("fpkey") == VK_OEM_3, "saved, and read back the same");
    keys[VK_ESCAPE] = pressed[VK_ESCAPE] = 1; Frame(); Frame(); Check(*block == 1, "closed, but Esc still held: the game does not see it"); keys[VK_ESCAPE] = 0; Frame(); Check(*block == 0, "Esc up: the game has its input back");
    float on = Get("fp"); Key(VK_OEM_3); Check(Get("fp") != on, "the first person key works with the menu closed");
    Key(VK_F2); Check(*block == 1, "F2 opens it"); Click(W / 2 - 200, H / 2 - 280); Shot("8_mouse"); { int ty = 0, tx = 0; for (int s = 0; s < 45; s++) { *mx = 1080; *my = 200; Frame(); if (s == 8) Shot("8_hover_a"); if (s == 36) Shot("8_hover_b"); Sleep(33); } *mx = 400; Frame(); (void)ty; (void)tx; } keys[VK_ESCAPE] = pressed[VK_ESCAPE] = 1; *down = 1; Frame(); keys[VK_ESCAPE] = 0; Frame(); Check(*block == 1, "closed with a mouse button down: the game does not see it"); *down = 0; Frame(); Check(*block == 0, "button up: the game has the mouse back"); Check(*own == 1, "the pointer stays the mods own for a moment"); for (int i = 0; i < 14; i++) Frame(); Check(*own == 0, "and is then given back, without an arrow"); Key(VK_F2); Check(*block == 1, "open again"); Key(VK_F2); Check(*block == 0, "F2 closes it");
    for (auto s : { std::pair<int,int>{1280,720}, {2560,1440}, {3840,2160}, {1024,768} }) { W = s.first; H = s.second; Test(W, H); Key(VK_F2); char n[40]; sprintf(n, "9_%d", W); Shot(n); Key(VK_F2); }
    W = 1920; H = 1080; Test(W, H); Pad* pad = (Pad*)GetProcAddress(GetModuleHandleA("XINPUT1_3.dll"), "T_pad"); St st;
    auto Btn = [&](WORD b) { pad->b = b; Frame(); pad->b = 0; Frame(); };
    pad->b = 0x1000; XInputGetState(0, &st); Check(st.g.b == 0x1000, "closed: the game sees the controller"); pad->b = 0; Frame();
    Btn(0xC0); Check(*block == 1, "both sticks open it"); pad->b = 0x1000; XInputGetState(0, &st); Check(st.g.b == 0, "open: the game sees a controller at rest"); pad->b = 0; Frame();
    Btn(0x200); Btn(0x200); Btn(2); Shot("a_pad"); Btn(0x100);
    pad->b = 0x2000; Frame(); Frame(); XInputGetState(0, &st); Check(st.g.b == 0, "closed with B still held: the game does not see it"); pad->b = 0; Frame(); pad->b = 0x2000; XInputGetState(0, &st); Check(st.g.b == 0x2000 && *block == 0, "B up: the game has the controller back"); pad->b = 0;
    { auto Sight = (void(*)(float))GetProcAddress(M, "TestSight"); Sight(1); Shot("b_sight"); Sight(2); Shot("b_sight2"); Sight(0); }
    { auto Ask = (void(*)(int))GetProcAddress(M, "TestAskFor"); for (int i = 0; i < 20; i++) Frame(); Ask(1); Frame(); Frame(); Check(*block == 1, "the question comes up by itself"); Shot("c_ask"); Key(VK_RETURN); Check(*block == 1 && Get("preset") == 0, "a key pressed as it appears is not an answer"); Ask(0); Sleep(650); Key(VK_DOWN); Key(VK_RETURN); for (int i = 0; i < 20; i++) Frame(); Check(*block == 0 && Get("preset") == 2, "Keep: closed, his controls kept"); float k0 = Get("kick"); Load(1); Load(0); Check(Get("preset") == 2 && Get("kick") == k0, "remembered");
      Load(0); Key(VK_F2); ((void(*)(int))GetProcAddress(M, "TestTab"))(6); Frame(); Key(VK_DOWN); Key(VK_DOWN); Key(VK_RETURN); Key(VK_RETURN); Check(Get("preset") == 1 && (int)Get("kick") == 'F' && *block == 1, "Yes from the System page: in force, kick on F, still open"); Key(VK_ESCAPE); for (int i = 0; i < 20; i++) Frame(); Check(*block == 0, "closed");
      Check(((int(*)())GetProcAddress(M, "TestBig"))() == 1, "an item's number survives the file"); }
    {   // the campaigns' page: there only with DS2Campaigns.dll (here a stand-in that remembers what it is told)
        W = 1920; H = 1080; Test(W, H); auto Tab = (void(*)(int))GetProcAddress(M, "TestTab"); auto At = (int(*)())GetProcAddress(M, "TestAt"); for (int i = 0; i < 20; i++) Frame();
        Key(VK_F2); Tab(4); Key(VK_TAB); Check(At() == 6, "without the campaigns: System comes after Hotkeys"); Key(VK_PRIOR); Check(At() == 4, "and back");
        HMODULE D = LoadLibraryA((out + "\\DS2Campaigns.dll").c_str()); auto I = [&](const char* n) { return (int*)GetProcAddress(D, n); }; if (!D) { printf("no stand-in\n"); return 1; } int *play = I("T_play"), *edit = I("T_edit"), *made = I("T_new"), *yes = I("T_opens");
        Key(VK_TAB); Check(At() == 5, "with them: the Campaigns page"); Shot("d_campaigns"); Key(VK_DOWN); Key(VK_DOWN); Key(VK_RETURN); Check(*edit == -9, "Dark Souls II itself cannot be edited");
        Key(VK_UP); Key(VK_UP); Key(VK_RIGHT); Shot("d_campaign"); Check(*play == -9, "looking through them plays nothing"); Key(VK_DOWN); Key(VK_RETURN); Check(*play == 0, "Play: the first campaign");
        Key(VK_UP); Key(VK_RIGHT); Key(VK_DOWN); *play = -9; Key(VK_RETURN); Check(*play == -9, "one that was never built is not played"); Shot("d_unbuilt"); Key(VK_UP); Key(VK_RIGHT); Key(VK_DOWN); Key(VK_RETURN); Check(*play == -1, "after the last comes Dark Souls II again");
        Key(VK_UP); Key(VK_RIGHT); Key(VK_DOWN); Key(VK_DOWN); *yes = 0; Key(VK_RETURN); Check(*edit == 0 && *block == 1, "the editor cannot open now: the menu stays and says why"); Shot("d_why");
        *yes = 1; Key(VK_RETURN); Check(*block == 1, "the editor opens: only it has the input"); for (int i = 0; i < 20; i++) Frame(); Check(*block == 1 && *own == 1, "and the pointer stays the editor's"); Key(VK_F2); for (int i = 0; i < 5; i++) Frame(); Check(*block == 1, "while something is typed or dragged in the editor, the menu does not open over it"); { int* editing = I("T_editing"); auto Up = (int(*)())GetProcAddress(M, "DS2Configurator_MenuOpen"); *editing = 1; Check(!Up(), "the editor is told that no menu is open"); Key(VK_F2); Check(*block == 2 && Up() == 1, "else it does, and the editor is told"); Shot("d_over"); Key(VK_ESCAPE); for (int i = 0; i < 20; i++) Frame(); Check(*block == 1 && *own == 1 && !Up(), "Esc closes it: the editor has the input and its own pointer"); *editing = 0; }
        *block = 0; *own = 0; Key(VK_F2); Key(VK_DOWN); *yes = 0; Key(VK_RETURN); Check(*made == 1, "New Campaign");
        {   int *k = I("T_keys"), *fov = I("T_fov"), *kept = I("T_kept"), *first = I("T_first"); *yes = 0; Key(VK_DOWN); const int at = *kept; Key(VK_RIGHT); Key(VK_RIGHT); Check(*fov == 77 && *kept > at, "the editor's field of view, and it is kept"); Shot("d_fov"); Key(VK_DOWN); Key(VK_RETURN); Shot("d_keys");
            Key(VK_DOWN); Key(VK_RETURN); Frame(); Frame(); Key('K'); Check(k[0] == 'K', "a key for the editor: press it"); Key(VK_DOWN); Key(VK_RETURN); Frame(); Frame(); Key(VK_CONTROL); Check(k[1] == VK_CONTROL, "Ctrl can be one, for what is held"); Key(VK_RETURN); Frame(); Frame(); Key(VK_ESCAPE); Check(k[1] == VK_CONTROL && At() == 5, "Esc leaves it as it was, and the page open"); Key(VK_UP); Key(VK_UP); Key(VK_RIGHT); Key(VK_DOWN); Key(VK_RETURN); Frame(); Frame(); Key(VK_SHIFT); Key('U'); Check(k[2] == 'U', "the next group; what the editor refuses is waited past"); Shot("d_keys2"); Key(VK_DOWN); Key(VK_RETURN); Check(*first == 1 && k[0] == 'W', "Restore Defaults"); Key(VK_ESCAPE); Shot("d_back"); Check(*block != 0, "Esc: back to the campaigns, not out of the menu"); }
        Key(VK_F2); for (int i = 0; i < 20; i++) Frame(); Check(*block == 0 && *own == 0, "closed, all given back"); }
    // the MP bar: full, spent with the yellow of what was just lost, the longest, on other screens
    { auto Mp = (void(*)(int, float, float, float))GetProcAddress(M, "TestMana"); auto Bar = [&](const char* n, int w, int h, float l, float f, float y) { W = w; H = h; Test(w, h); Mp(1, l, f, y); Frame(); Sleep(200); Frame(); Mp(2, l, f, y); Frame(); Sleep(200); Shot(n); };
      Bar("e_full", 1920, 1080, .216f, 1, 1); Bar("e_spent", 1920, 1080, .216f, .45f, .7f); Bar("e_longest", 1920, 1080, .3667f, .8f, .8f); Bar("e_empty", 1280, 720, .1634f, 0, 0); Bar("e_wide", 2560, 1080, .25f, .6f, .6f); Mp(0, 0, 0, 0); W = 1920; H = 1080; Test(W, H); Frame(); }
    auto Trip = (int(*)())GetProcAddress(M, "TestKeys"); Check(Trip() == 0, "every key's name saves and reads back as the same key");
    printf(fails ? "%d FAILED\n" : "all passed\n", fails); fflush(stdout); TerminateProcess(GetCurrentProcess(), fails);
}


