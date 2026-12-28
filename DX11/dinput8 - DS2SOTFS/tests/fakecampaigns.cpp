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
E int CampaignsMenu_New() { ++T_new; return Opens(); }
E const char* CampaignsMenu_Status() { return g_say; }
