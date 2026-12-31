#include "window.cpp"
// The mouse turns its wheel and the game asks how far: what it is told.
extern "C" __declspec(dllexport) int TestWheel(int by) {
    static int turn; static void* tab[32]; static void* dev = tab; turn = by;
    if (!Window::g_tableN) { Window::g_tables[0] = { tab, [](void*, DWORD n, void* o) -> HRESULT { memset(o, 0, n); ((DIMOUSESTATE*)o)->lZ = turn; return 0; }, nullptr }; Window::g_tableN = 1; }
    DIMOUSESTATE2 s; Window::OnState(&dev, sizeof s, &s); return s.lZ;
}
