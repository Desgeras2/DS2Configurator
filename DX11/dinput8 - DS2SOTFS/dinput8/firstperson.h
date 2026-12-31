#pragma once
//
// First person for Dark Souls II: Scholar of the First Sin
// =========================================================
//
// WHAT THE GAME ALREADY DOES
//
// The player has no yaw float to write. Facing is a 16-byte DESIRED DIRECTION
// that the engine then turns the body toward at a rate of its own choosing.
// That is the whole reason this is possible without fighting the animation
// system: we write where he SHOULD face, and Dark Souls II plays the turn.
//
//     player      [[DarkSoulsII.exe+0x16148F0] + 0xD0]   (the same singleton
//                                                         the camera hangs off
//                                                         at +0x58)
//     owner       [PlayerTurnCtrl + 0x30]
//     turn state  [owner + 0xB8]
//     FACING       turn state + 0xB0    <- 16 bytes, written with movdqa
//
// Exactly two functions in the whole executable write that field, and both are
// PlayerTurnCtrl methods - slot 10 (walking) and slot 11 (running). Neither is
// ever reached by a direct call; they are virtual only. So the hook is a
// vtable swap, which is also the cheapest and most reversible thing available:
// two pointers in .rdata, put back on shutdown.
//
// Read from the executable, not guessed:
//     slot 10   exe+0x38E440   store at exe+0x38E565
//     slot 11   exe+0x38E5D0   store at exe+0x38E6D9
// The enemy equivalents (ChrTurnCtrl, exe+0x328B10 / +0x328C20) have the same
// inner layout reached through [rcx+0x08] instead of [rcx+0x30]. Two owners of
// one system is the corroboration that +0xB0 is the real field and not a
// lookalike at a popular offset - scanning the exe for the offset ALONE gives
// 72 hits in unrelated classes, and one of those read convincingly as a
// consumer of this field while being a speed ramp on a different struct.
// Writers are identified by CLASS here: RTTI name -> vtable -> method.
//
// NOTHING IS HARDCODED
//
// Every address is found by signature at runtime, the way the rest of this mod
// finds the camera. The executable ships partly packed - there is a second
// .text at VA 0x1AAF000 and a .bind section that are the Steam DRM stub, and
// some helper functions tail-jump into it. All of our targets live in the
// FIRST .text, which is plain code, so the scan is confined to it.
//
// WHAT IS NOT DONE HERE YET
//
// Strafing. Dark Souls II's animation graph is Morpheme and its control
// parameters are plain strings in the executable; the locomotion table has
// LR_Speed and FB_Speed as SEPARATE inputs, which is a two-dimensional
// movement blend tree, gated by a parameter named IsLockOn. Backpedalling and
// strafing already ship with the game - they are what lock-on movement is. So
// the second half of first person is turning that parameter on, not authoring
// animation. It is deliberately not attempted until the facing half is proven,
// and until the probe below has measured a real lock-on, which is the working
// case to copy.
//

#include <windows.h>

namespace FirstPerson {

// Called once the module base is known. Scans for everything it needs and
// reports what it found to the log; safe to call when the player does not
// exist yet, because nothing is resolved through the player here.
void Init(unsigned long long moduleBase, void (*log)(const char*, ...));

// Turns the facing override on or off. Enabling installs the vtable hook the
// first time; disabling restores the original pointers immediately, so a bad
// build is one config edit away from being inert.
void SetEnabled(bool on);

// The camera's yaw, in radians, sampled by the configurator's own thread from
// the camera structure it already walks. The hook uses the most recent value
// rather than reading the camera itself, so it does no pointer walking on the
// game thread.
void SetCameraYaw(float yaw, bool valid);

// Writes one line describing the live turn state - the facing vector, the turn
// mode bytes and the turn rate - so the fields can be watched while standing,
// turning, and locked on to something. Does nothing unless the probe is on.
void SetProbe(bool on, unsigned intervalMs);
void Poll();

// Hands over the camera object the configurator already walks. Its rotation
// matrix is where the camera's heading comes from: +0x510 (x) and +0x518 (z)
// are a basis vector, MEASURED across a play session as always satisfying
// x*x + z*z == 1 while turning.
void OfferCameraObject(void* cameraObject);

// Degrees added to the camera's heading before it becomes the body's facing.
// The camera basis and the character facing measure from different axes, so a
// plain sin/cos write puts the body ninety degrees off. Exposed as a setting
// because it is a convention, not a discovery.
void SetFacingOffset(float degrees);

// The same, for the request written to the desired-direction field. It is
// separate because the -90 was measured for the committed facing and there is
// no evidence it applies here; a wrong value pulls the body constantly to one
// side, and a roll then travels along that pull.
void SetRequestOffset(float degrees);

// Force the game's locked-on movement mode, which is what lets the character
// walk backwards and side-step while still facing forward. The mode byte is
// character+0x119, found by diffing the character across a real lock-on.
void SetStrafe(bool on);

// Push the eye forward along the view direction, in meters, every frame. The
// camera boom cannot be shortened to zero - the engine normalizes by it and
// the camera stops responding - so the boom keeps a working length and the
// camera is moved up it instead, which is what puts the eye at the head.
void SetEyePush(float meters);
// How far the drawn arms and weapon are raised and moved forward (meters), how
// much they follow the view up and down (0 to 1), and how far the eyes lean
// forward when looking straight down (meters).
void SetArms(float up, float ahead, float pitch, float downAhead);

// How far below the eyes the hands rest (meters) and how much the wrists may bend.
void SetHands(float below, float wristDegrees);
    void SetShake(float kept);                // how much of the game's own shaking of the view stays in first person, 0 to 1

// How much of his head's movement reaches the view, how much the hands trail a
// turn, how much his steps are smoothed, and whether the body is turned with the
// final view.
void SetFieldOfView(float vertical);         // radians; keeps the neck out of any view
void SetFeel(float bob, float sway, float smoothing, bool late);

// The hands and weapon alone: their own vertical field of view (radians, below
// zero for the camera's), and where they are held, moved right, up and ahead of
// where they rest (meters).
void SetViewmodel(float vertical, float right, float up, float ahead);

// A weapon in each hand, at rest: how far apart the hands are (meters) and how
// far each weapon is turned to its own side (degrees).
void SetDualWield(float apart, float degrees);

// At rest a weapon points at least this far over where he looks, degrees.
void SetWeaponTilt(float degrees);

// Third person: the camera this far to the right, meters, whichever way he faces.
void SetThirdPerson(float side);
// How far away the third person camera is to be, meters; 0 in first person. The answer is
// what to write: it goes there in a moment, a little each frame.
float ThirdPersonDistance(float want);

// His hands hold something of the world, a ship's wheel: his arms are as the game has them.
void HandsTaken(bool taken);
// He swims: his arms are as whoever says so lays them, and his eyes this far over his feet, meters.
void Swims(bool on, float eyes);
    void Crouches(float lowered);      // the same for who crouches: how far his head is lower, meters

// Whether the middle of the view is where he would hit: first person, in play, and
// not looking through the game's own sight.
bool ShowReticle();

// Which of the game's views is on screen; 8 is the equipment screen and its like.
int GameView();

// Drive the camera's Height from the head bone every frame, on the game
// thread, so the view sits at his eyes and moves with the animation. `bias`
// is added to the eye height in meters.
void SetHeadCamera(bool on, float bias);

// True while the head camera is writing Height. The configurator's own camera
// thread must not write Height then: one owner per field.
bool HeadCameraLive();

// Hide the character's head. The three draw pointers on the head model part
// are saved and nulled; the engine's own per-frame draw already skips a null
// one, so this needs no engine call and is reversible.
void SetHideHead(bool on);

// How many model parts from the head onward to hide. The helmet and the head
// mesh are separate parts, so 1 hides the helmet alone and 2 also takes the
// head. Tunable because how many there are depends on what is worn.
void SetHideParts(int n);

// Stand back from the facing while the engine is aiming an action such as a
// roll. If the engine moves the body more than `degrees` away from what we
// last wrote, it is aiming something deliberately, and the override pauses
// for `frames`. Set degrees to 0 to never yield.
void SetActionYield(float degrees, int frames);

// Put every patched pointer back. Safe to call more than once.
void Shutdown();

} // namespace FirstPerson
