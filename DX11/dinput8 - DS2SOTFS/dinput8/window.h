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
// The mouse wheel is ours for the next quarter of a second and the game sees none of
// it: said once a frame for as long as it is wanted. Wheel: all it turned while it was
// ours, 120 a notch, up is more.
void TakeWheel();
long Wheel();
}
