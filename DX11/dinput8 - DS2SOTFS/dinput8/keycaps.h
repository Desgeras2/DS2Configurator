// Pictures of keys and mouse buttons, as letters of the game's own fonts.
//
// The game's button signs are letters: its fonts have the controller's A at 2472, the
// right bumper at 2466 and so on, drawn on the font's first sheet. There are none for a
// keyboard. These are made when the game loads a font, out of what is in it: the metal
// of its bumper sign, its yellow for arrows, its own letters. Only the outline of the
// mouse has no original. They go on a sheet of their own behind the font's, so nothing
// of the game's is changed, and nothing is written to disk.
//
//     B5F740   (font, file) makes a font of an unpacked .fontbnd: the first file in it
//              is the .ccm (which letter is where), then a .tpf for each sheet
#pragma once
#include <windows.h>
#include <string>
#include <vector>

namespace Keycaps {
typedef unsigned long long U64;
enum { FIRST = 0xEE00,                                   // the letter for key n is FIRST + n, n as the game's key bindings count
       LEFT = 0, RIGHT = 1, MIDDLE = 2, WHEEL_UP = 6, WHEEL_DOWN = 7, SHIFT = 0x2A, CTRL = 0x2B, ALT = 0x2C, KEYS = 0x46, KEYS_END = KEYS + 145,
       MOVE = 0xE0, ARROWS, ARROWS_ACROSS, ARROWS_UPDOWN, UNKNOWN, END };

const wchar_t* Label(int key, wchar_t* room);            // what is written on key n; empty: a picture instead
bool Has(int key);                                       // there is a picture for it
// The same file with the pictures in it. False: it is not a font as expected, `why` says what.
bool Extend(const BYTE* file, std::vector<BYTE>& out, const char** why);

// Puts itself in front of the game's font loader. False: it is not where expected, or
// someone (the early DLL) is there already.
bool Install(U64 exe);
struct Count { long fonts, made; const char* why; };     // how many were loaded, and how many of them have the pictures
Count Made();
}
