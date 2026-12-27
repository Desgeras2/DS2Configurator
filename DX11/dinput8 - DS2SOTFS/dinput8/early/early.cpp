// DS2ConfiguratorEarly.dll, in DLLMods\Early: borderless at the screen's real size.
//
// A game that does not tell Windows it knows about screen scaling is given a smaller
// screen than there is (1536 x 864 on a 1920 x 1080 screen at 125%) and its picture
// is stretched. That can only be told before the first window, and the configurator
// itself is loaded on the first frame. So this does that one thing, when the
// configurator's file asks for borderless, and nothing else. Without it borderless
// still works, only softer on a scaled screen.
#include <windows.h>
#include <stdio.h>
#include <string.h>

static bool WantsBorderless(HMODULE self) {
    char path[MAX_PATH] = { 0 }; static char text[16384]; DWORD n = 0;
    const DWORD len = GetModuleFileNameA(self, path, MAX_PATH); if (!len || len >= MAX_PATH) return false;
    for (int up = 0; up < 2; up++) { char* const cut = strrchr(path, '\\'); if (!cut) return false; *cut = 0; }
    if (strlen(path) > MAX_PATH - 24) return false; strcat(path, "\\DS2Configurator.txt");
    const HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr); if (f == INVALID_HANDLE_VALUE) return false;
    ReadFile(f, text, sizeof text - 1, &n, nullptr); CloseHandle(f);
    bool on = false;
    for (const char* l = text; l; l = strchr(l, '\n'), l = l ? l + 1 : l) { char v[16] = { 0 }; if (sscanf(l, " Borderless = %15s", v) == 1) on = !_stricmp(v, "True"); }
    return on;
}
BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) { DisableThreadLibraryCalls(self); if (WantsBorderless(self)) SetProcessDPIAware(); }
    return TRUE;
}
