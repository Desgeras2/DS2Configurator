// The game's window and its mouse: borderless, the double click fix, and keeping
// the menu's clicks and keys out of the game. window.cpp says how.
#pragma once
#include <windows.h>

namespace Window {
void Install(unsigned long long exeBase, void (*log)(const char*, ...));
void Remove();
void Poll();                            // from the mod's own thread: settings and the log
// While held, the game's own mouse and keyboard devices answer as if at rest.
void HoldInput(bool hold);
}
