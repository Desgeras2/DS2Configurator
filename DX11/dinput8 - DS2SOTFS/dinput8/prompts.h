// The game's button prompts with keys in place of the controller's buttons: the keys that
// are bound, whatever they are, in the pictures of keycaps.h.
#pragma once
#include <windows.h>

namespace Prompts {
enum { AUTOMATIC = 0, CONTROLLER = 1, KEYBOARD = 2 };         // the setting: what he used last, or always one of them
void Install(unsigned long long exe, void (*log)(const char*, ...));
void Poll();
void Remove();
// Once a frame on the game's thread, with the game's state of the first player's devices.
void Frame(unsigned char* pad);
// The world took his buttons just now: he is not in a menu.
void Playing();
}
