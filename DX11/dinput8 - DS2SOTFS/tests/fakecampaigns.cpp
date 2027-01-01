// A stand-in DS2Campaigns.dll for uitest: two campaigns, and it remembers what the page asks for.
#include <windows.h>
#define E extern "C" __declspec(dllexport)
E int T_play = -9, T_edit = -9, T_new = 0, T_opens = 0;
static const char* g_say = "";
static int Opens() { g_say = T_opens ? "" : "Go to the main menu first."; if (T_opens) { const HMODULE l = GetModuleHandleA("d3d11.dll"); ((void (*)())GetProcAddress(l, "Loader_PushInputBlock"))(); ((void (*)(int))GetProcAddress(l, "Loader_SetOwnCursor"))(1); } return T_opens; }
E int CampaignsMenu_Look() { g_say = ""; return 2; }
E const char* CampaignsMenu_Name(int i) { return i ? "New Campaign" : "Test Room"; }
E int CampaignsMenu_CanPlay(int i) { return i == 0; }
E int CampaignsMenu_CanEdit(int) { return 1; }
E int CampaignsMenu_Playing() { return -1; }
E int CampaignsMenu_Chosen() { return -1; }
E void CampaignsMenu_Play(int i) { T_play = i; }
E int CampaignsMenu_Edit(int i) { T_edit = i; return Opens(); }
E int T_editing = 0; E int CampaignsMenu_Editing() { return T_editing; }
E int T_open = 0; E int CampaignsMenu_Open() { return T_open; }
E int CampaignsMenu_New() { ++T_new; return Opens(); }
E const char* CampaignsMenu_Status() { return g_say; }
// the editor's keys: two groups, and Undo is held with Ctrl
E int T_keys[3] = { 'W', 0x10, 'Z' }; E int T_first = 0; E int T_fov = 75; E int T_kept = 0; static char g_text[16];
E int CampaignsMenu_Keys() { return 3; }
E const char* CampaignsMenu_KeyLabel(int i) { return i == 0 ? "Move Forward" : i == 1 ? "Move Fast (Hold)" : "Undo"; }
E const char* CampaignsMenu_KeyGroup(int i) { return i < 2 ? "Camera" : "Shortcuts"; }
E const char* CampaignsMenu_KeyText(int i) { char* p = g_text; if (i == 2) for (const char* c = "Ctrl+"; *c;) *p++ = *c++; if (T_keys[i] == 0x10) { for (const char* c = "Shift"; *c;) *p++ = *c++; } else *p++ = (char)T_keys[i]; *p = 0; return g_text; }
E int CampaignsMenu_SetKey(int i, int vk) { if (vk == 13 || (i == 2 && vk < 32)) return 0; T_keys[i] = vk; return 1; }
E void CampaignsMenu_FirstKeys() { T_keys[0] = 'W'; T_keys[1] = 0x10; T_keys[2] = 'Z'; ++T_first; }
E float CampaignsMenu_Fov() { return (float)T_fov; }
E void CampaignsMenu_SetFov(float f, int keep) { T_fov = (int)f; T_kept += keep; }
