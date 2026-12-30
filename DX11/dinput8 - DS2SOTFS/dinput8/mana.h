// Spells cost MP instead of having castings each. mana.cpp says how.
#pragma once

namespace Mana {
void Install(unsigned long long exeBase, void (*log)(const char*, ...));
void Remove();
void Poll();                            // from the mod's own thread: the log

// What the bar shows, each a part of the longest it can be, as the game counts its
// own: how long it is, how far it is filled, and how far the yellow behind it is.
// False while there is nothing to show.
bool Bar(float& length, float& filled, float& lost);

int  Cost(int spell);                   // MP for one casting; the spell by its item's number
int  Most(int attunement);              // MP of a character with that much attunement, wearing nothing for it
}
