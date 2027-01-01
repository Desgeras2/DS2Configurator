// The settings the menu changes. They live in dllmain.cpp, which reads them from
// DS2Configurator.txt and applies them; the menu writes the variable, then calls
// SettingChanged with the key's name in that file.
#pragma once
#include <string>

extern float customFOV, firstPersonFOV, cameraDistance, customHeight, cameraSide, followRate;
extern bool  disableAutoRotation, cutsceneLetterboxing, enableLog, firstPersonProbe;
extern bool  firstPersonView, firstPersonActive;
extern bool  borderlessWindow, doubleClickFix;
extern bool  reticle; extern float reticleSize;
extern bool  spellMana;                                // spells cost MP, not castings (mana.h)
extern bool  manaSecond;                               // health, MP, stamina from top to bottom; or MP last
extern float firstPersonArmFollow, firstPersonLookDownLean, firstPersonWristBend;
extern float firstPersonHeadBob, firstPersonSway, firstPersonSmoothing, firstPersonShake;
extern float viewmodelFOV, viewmodelRight, viewmodelUp, viewmodelForward;
extern float dualWieldSpacing, dualWieldAngle, weaponTilt;
extern float hudScale, hudMargin, hudX[6], hudY[6];     // hud.h names the six
extern bool  jumpAnytime;                              // the jump button is enough, he need not run
extern bool  swimming, crouching, crouchCamera, realJumping;          // DS2Campaigns.dll asks for them
extern int   crouchKey;
extern int   buttonPrompts;                             // prompts.h: 0 what he used last, 1 the controller's, 2 keys
extern bool  fpsCounter;                               // in play and in the level editor
extern int   firstPersonToggleKey, menuKey;
extern int   kickKey, hotkey[8], hotkeyItem[8];         // a key each, and the item or spell it selects (0 none)
extern int   keyboardSense;                             // the mouse sensitivity a new save gets, 0 to 100 as the game counts
extern int   keyboardPreset, keyboardBefore, keyboardVersion;           // 0 not asked, 1 recommended controls, 2 his own; the bindings they replaced

// Saved a moment after the last change: only that key's line in the file is
// rewritten, everything else in it stays as it is.
void SettingChanged(const char* key);
// The menu reads the first person key itself while the loader draws it; this
// tells the other thread to leave the key alone.
void MenuReadsKeys();
// The view key, once a frame, down or not. A tap switches between first and third
// person; held, the mouse wheel moves the third person camera in and out. `mine`: in
// play, so the key means that.
void ViewKey(bool down, bool mine);
bool MenuTakesKeys();                 // the menu or the loader's own window has the keyboard
void Log(const char* fmt, ...);
std::string GameDirectory();          // with its last backslash

std::string KeyName(int vk);          // "V", "F2", "`", "0xNN" for one without a name
int KeyFromName(const std::string& name);   // 0 when it is none
