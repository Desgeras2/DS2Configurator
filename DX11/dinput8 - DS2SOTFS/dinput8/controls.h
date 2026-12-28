// Keys the game does not have: a kick, one key for one spell or item, and a set of
// keyboard and mouse controls put into the game's own key bindings.
#pragma once

namespace Controls {
void Install(unsigned long long exe, void (*log)(const char*, ...));
void Poll();
void Remove();

enum { HOTKEYS = 8, SENSE_BEST = 10 };       // SENSE_BEST: one step above the lowest mouse sensitivity
struct Choice { int id; bool spell; char name[56]; };
// What he has in his quick item slots and attuned now, each once; how many.
int  Choices(Choice* out, int most);
// The name of what hotkey `i` selects; empty when it is not known yet.
void HotkeyName(int i, char* out, int size);

// He is in the world, has been for a while, stands still, and was never asked.
bool AskNow();
// Puts the recommended keyboard and mouse controls into the game's bindings, now and
// in every save that still has the game's own.
void UseRecommended();
}
