// The game's HUD, moved and scaled. hud.cpp says how.
#pragma once
#include <windows.h>

namespace Hud {
enum { HEALTH, EFFECTS, EQUIPMENT, SOULS, BOSS, BUILDUP, COUNT };

// The game lays its HUD out on a 1280 x 720 screen; everything here is in that.
struct Element {
    const char* name;
    float x0, y0, x1, y1;               // what the player sees of it, where the game puts it
    float px, py;                       // the point it is scaled about, and measured from the edge at
    int   ex, ey;                       // the edges it belongs to: -1 left / top, 1 right / bottom, 0 none
    int   anchor;                       // how the game fits it to other screens (Fit)
};
const Element& Get(int i);

void Install(unsigned long long exeBase, void (*log)(const char*, ...));
void Remove();
void Poll();                            // from the mod's own thread: the log
bool InCreator();                       // the character creator is on screen
bool InCreatorsBox();                   // and has a box or a list over it, which Esc goes back from
bool Shown();                           // the game shows its bars, its equipment or its souls right now
bool BarsShown();                       // health and stamina
bool BarsAt(float& x, float& alpha);    // where the game has them on their way in or out, and how solid; false: not on screen
void Three(bool ready);                 // the menu can draw the MP bar and what holds the three: only then the game's own make room
bool StaminaLow();                      // stamina is the lowest of the three, and the MP bar the one in the middle
void OnBars(void (*with)(float));       // called on the game's thread with every update of those two, and the time since the last
const float MANA_BAR = 12.15f;          // from one of the two thin bars to the next: a bar is 11 high, and 1.15 lie between health and stamina. The three stay about the middle of the two: health goes up by half of this, the lowest and what the game has under them down by half

// Where the settings put element `i`: a point p of it goes to p * scale + (x, y).
void  Placed(int i, float& scale, float& x, float& y);
// Its box on a W x H screen in pixels, and how many pixels one unit is there.
void  Box(int i, float W, float H, float box[4], float& ux, float& uy);
// The same for one spot: x, y of the element as it is laid out, made pixels.
void  Spot(int i, float W, float H, float x, float y, float& px, float& py);
}
