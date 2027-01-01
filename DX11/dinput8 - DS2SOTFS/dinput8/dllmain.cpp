#include "pch.h"
#include "firstperson.h"
#include "hud.h"
#include "settings.h"
#include "window.h"
#include "controls.h"
#include "mana.h"
#include "prompts.h"
DWORD64 AOBScan(DWORD64,DWORD64,const BYTE*,const BYTE*,size_t);
DWORD64 ResolveRIP(DWORD64,int,int);
bool IsValidPointer(void*,size_t);
bool WriteProtectedMemory(void*,const void*,size_t);
void ShowLetterbox(DWORD64 lbPtrAddr, bool show);
bool SetFloat(void* at, float v);
#include <fstream>
#include <string>
#include <stdarg.h>
#include <math.h>
#include <vector>

DWORD64 baseAddress = 0;
HANDLE modThread = nullptr;
bool threadRunning = true;

// --- the log ----------------------------------------------------------------
//
// Off unless the config asks for it, save for the few lines about his head and
// menus (KeyLine), which are always written. One handle is opened and held: a log that opens and closes the file
// per line is a log that changes the timing of what it is measuring, and the
// probe below runs while the game is walking.
static FILE*           g_log = nullptr;
static CRITICAL_SECTION g_logLock;
static bool            g_logReady = false;

static std::string ModDirectory() {
    char dllPath[MAX_PATH] = { 0 };
    GetModuleFileNameA(GetModuleHandleA("DS2Configurator.dll"), dllPath, MAX_PATH);
    std::string path = dllPath;
    size_t last_slash = path.find_last_of("\\");
    if (last_slash != std::string::npos) path = path.substr(0, last_slash + 1);
    return path;
}

static bool KeyLine(const char* fmt) { return !strncmp(fmt, "head: ", 6) || !strncmp(fmt, "hands: ", 7) || !strncmp(fmt, "menu: ", 6); }
void Log(const char* fmt, ...) {
    if (!g_logReady || !g_log || !(enableLog || firstPersonProbe || KeyLine(fmt))) return;
    EnterCriticalSection(&g_logLock);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_log, fmt, ap);
    va_end(ap);
    fputc('\n', g_log);
    fflush(g_log);
    LeaveCriticalSection(&g_logLock);
}

// The log APPENDS, and says where a run begins.
//
// The first version truncated. Editing the config while the game was running
// made the mod reload it, and the run's own startup lines - whether the vtable
// was found, whether the hook installed - were gone by the time the file was
// read. The answer to "did it hook" was written and then thrown away, which
// left "the hook never ran" and "the hook was never installed" impossible to
// tell apart. A log that cannot say which of those happened is not a
// measurement.
static void OpenLog() {
    if (g_logReady) return;
    InitializeCriticalSection(&g_logLock);
    g_log = fopen((ModDirectory() + "DS2Configurator.log").c_str(), "a");
    g_logReady = (g_log != nullptr);
    if (g_logReady) {
        SYSTEMTIME t; GetLocalTime(&t);
        fprintf(g_log, "\n=== run started %04u-%02u-%02u %02u:%02u:%02u ===\n",
                t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
        fflush(g_log);
    }
}

// The game's camera settings, from the start of its camera object.
static const int CAM_FOV = 0xD34, CAM_HEIGHT = 0xD40, CAM_DISTANCE = 0xD48, CAM_FOLLOW = 0xD5C;

// NOP1: movss [rbx+6D0h],xmm0  (auto-rotation write 1)
// Pattern: E8 ?? ?? ?? ?? F3 0F 11 83 D0 06 00 00 — hit+5 = target
static const BYTE AOB_NOP1_SIG[]  = { 0xE8, 0xFF, 0xFF, 0xFF, 0xFF, 0xF3, 0x0F, 0x11, 0x83, 0xD0, 0x06, 0x00, 0x00 };
static const BYTE AOB_NOP1_MASK[] = { 0xFF, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

// NOP2: movss [rbx+6CCh],xmm0  (auto-rotation write 2)
// Pattern: 45 0F 57 DB 41 0F 2E F3 F3 0F 11 83 CC 06 00 00 — hit+8 = target
static const BYTE AOB_NOP2_SIG[]  = { 0x45, 0x0F, 0x57, 0xDB, 0x41, 0x0F, 0x2E, 0xF3, 0xF3, 0x0F, 0x11, 0x83, 0xCC, 0x06, 0x00, 0x00 };
static const BYTE AOB_NOP2_MASK[] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

// NOP3: movss [rbx+6C8h],xmm0  (auto-rotation write 3)
// Pattern: 41 0F 2F C1 F3 0F 11 83 C8 06 00 00 — hit+4 = target
static const BYTE AOB_NOP3_SIG[]  = { 0x41, 0x0F, 0x2F, 0xC1, 0xF3, 0x0F, 0x11, 0x83, 0xC8, 0x06, 0x00, 0x00 };
static const BYTE AOB_NOP3_MASK[] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

// Camera base ptr: 8B D9 0F 84 E7 00 00 00 48 8B 05 ?? ?? ?? ?? 4C 89 74 24 40
// hit+8 = 48 8B 05 instruction, RIP disp at hit+11 → camPtrAddr
static const BYTE AOB_CAM_SIG[]   = { 0x8B, 0xD9, 0x0F, 0x84, 0xE7, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x05, 0xFF, 0xFF, 0xFF, 0xFF, 0x4C, 0x89, 0x74, 0x24, 0x40 };
static const BYTE AOB_CAM_MASK[]  = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

// Letterbox ptr: 48 83 EC 28 48 8B 05 ?? ?? ?? ?? 4C 8B C9 48 85 C0 74 1E
// hit+4 = 48 8B 05 instruction, RIP disp at hit+7 → lbPtrAddr
static const BYTE AOB_LB_SIG[]    = { 0x48, 0x83, 0xEC, 0x28, 0x48, 0x8B, 0x05, 0xFF, 0xFF, 0xFF, 0xFF, 0x4C, 0x8B, 0xC9, 0x48, 0x85, 0xC0, 0x74, 0x1E };
static const BYTE AOB_LB_MASK[]   = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

static const BYTE NOP1_ORIG[] = { 0xF3, 0x0F, 0x11, 0x83, 0xD0, 0x06, 0x00, 0x00 };
static const BYTE NOP2_ORIG[] = { 0xF3, 0x0F, 0x11, 0x83, 0xCC, 0x06, 0x00, 0x00 };
static const BYTE NOP3_ORIG[] = { 0xF3, 0x0F, 0x11, 0x83, 0xC8, 0x06, 0x00, 0x00 };
static const BYTE NOP8[]      = { 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90 };

DWORD64 nopAddr1   = 0;
DWORD64 nopAddr2   = 0;
DWORD64 nopAddr3   = 0;
DWORD64 camPtrAddr = 0; // points to the global ptr: *(DWORD64*)camPtrAddr = camera base
DWORD64 lbPtrAddr  = 0; // points to the global ptr: *(DWORD64*)lbPtrAddr  = letterbox base

float customFOV       = 1.22f;
// The field of view while first person is on. Below zero means "the same as
// FOV", so a config without the key behaves exactly as before.
float firstPersonFOV  = -1.0f;
float cameraDistance  = 3.0f;
float customHeight    = 1.52f;
float cameraSide      = 0.0f;                   // over the shoulder: right of him, meters
bool  borderlessWindow = false;
bool  doubleClickFix   = false;
bool  reticle          = false;
float reticleSize      = 1.0f;
bool  spellMana        = false;
bool  manaSecond       = true;
bool  jumpAnytime      = true;
bool  swimming = true, crouching = true, realJumping = true;
bool  fpsCounter = false;                        // frames a second, in a corner
bool  crouchCamera = true;                       // the third-person camera comes down with him
int   crouchKey        = VK_LCONTROL;
float followRate      = 0.150f;
bool disableAutoRotation = false;
bool cutsceneLetterboxing = true;
bool hasAppliedNOPs   = false;
bool lastAutoRotationState = true;
FILETIME lastConfigWrite = { 0, 0 };

// First person. Facing only so far: the character is pointed where the camera
// looks. The strafing half - holding back to walk backwards while still facing
// forward - is the game's own lock-on movement and is not wired up yet, so
// with this on and nothing else changed he turns to face the camera and still
// runs in the direction he faces.
bool firstPersonFacing = false;
bool firstPersonProbe  = false;
unsigned firstPersonProbeMs = 500;
bool enableLog = false;
// Degrees added to the camera heading to get the body facing. -90 was measured
// from a screenshot: with no offset the character stood ninety degrees right of
// the view.
float firstPersonOffset = -90.0f;
// The same thing for the REQUEST write, which goes to a different field and
// has never been shown to need the -90.
float firstPersonRequestOffset = 0.0f;
// The first person view: the camera pulled all the way in to the head.
// Distance is ZERO - see the note at the write site for why it must never go
// negative - and height is eye level for a standing character.
bool  firstPersonView = false;
float firstPersonDistance = 0.25f;
// Meters to slide the camera forward along its own view direction each frame.
// This is what actually puts the eye at the head; the boom above only has to
// stay long enough for the engine's own math to work.
// Meters to slide the camera along its own boom, applied from the model-part
// DRAW - the one hook that runs after the camera update, so the write sticks.
// Matching the boom distance cancels it exactly and leaves the eye at the head.
float firstPersonEyePush = 0.25f;
// How far the engine must swing the body away from what we wrote before we
// treat it as the engine aiming an action - a roll - and stand back. 0 never
// yields, which restores the old always-override behavior.
float firstPersonActionGap = 60.0f;
int   firstPersonActionHold = 40;
// Eye level. The camera pivots around the character's ROOT plus this, so if
// it is set below the head the head sits above the camera and stays in shot.
// Dark Souls II's player capsule is about 1.9 m, which puts the eyes near
// 1.75 - see the capsule note in the DS1-in-DS2 work.
float firstPersonHeight = 1.70f;
// Hide the character's head so it does not fill the screen in first person.
// OFF. Every part-based attempt at this was aimed at the wrong object: the
// head, the hair and the helmet are all skinned to the HEAD BONE, which is why
// one float hid all three at once. Hiding a model part instead distorted the
// mesh, because nulling one part's transform while its neighbors keep theirs
// drags the skin between them - that is the stretched shoulder in the
// screenshot. It stays off until the bone itself is found.
bool firstPersonHideHead = false;
// How many parts from the head onward to hide: 1 the helmet, 2 also the head.
int  firstPersonHideParts = 2;
// The camera must keep up with the head exactly in first person.
float firstPersonFollowRate = 1.0f;
// The V key toggles between the original camera and first person. The config
// value is the STARTING state; the key flips it from then on.
bool  firstPersonActive = false;
int   firstPersonToggleKey = 'V';
// Walk backwards and side-step while facing forward, by forcing the game's own
// locked-on movement mode.
// OFF by default. Forcing the lock-on mode byte is the only way found to make
// him side-step and back up, and it has a cost the user hit every time: it
// makes him genuinely locked on to nothing, which sends rolls forward and
// stops the sprint accelerating. Rolling and sprinting matter more than
// strafing, so the trade is made the other way until it can be had without
// the side effects.
bool firstPersonStrafe = false;
// The eye height comes from the HEAD BONE every frame instead of the fixed
// First Person Height, which stays as the fallback when the bone cannot be
// read. Eye Bias lifts or lowers the eye from that bone, in meters.
bool  firstPersonHeadCamera = true;
float firstPersonEyeBias = 0.0f;
// The arms and weapon in first person: raised, moved forward (meters), and how
// much they follow the view up and down.
float firstPersonArmRaise   = 0.24f;
float firstPersonArmForward = 0.15f;
float firstPersonArmFollow  = 0.8f;
float firstPersonLookDownLean = 0.14f;
float firstPersonHandRest = 0.18f;      // under his eyes, meters; "Hand Drop" in older files had them at 0.24, nearly out of the picture
float firstPersonWristBend = 25.0f;
float firstPersonHeadBob = 0.25f;
float firstPersonSway = 1.0f;
float firstPersonSmoothing = 1.0f;
float firstPersonShake = 0.0f;                  // of the game's own shaking of the view
bool  firstPersonLateFix = true;
// The hands and weapon alone: their own field of view (radians; below zero, the
// camera's), and where they are held (meters from where they rest).
float viewmodelFOV = -1.0f;
float viewmodelRight = 0.0f, viewmodelUp = 0.0f, viewmodelForward = 0.0f;
float dualWieldSpacing = 0.58f;                 // between the hands, meters
float weaponTilt = 80.0f;                       // a weapon at rest points at least this far up, degrees
float dualWieldAngle = 8.0f;                    // each weapon outward, degrees
// The HUD: its size, how much of its distance to the screen's edges it keeps, and
// where each element was dragged to (1280 x 720 units from its usual place).
float hudScale = 1.0f, hudMargin = 1.0f, hudX[6] = {}, hudY[6] = {};
int   menuKey = VK_OEM_3;                       // ` on a US keyboard
int   kickKey = 'C', hotkey[8] = { '1', '2', '3', '4', '5', '6', '7', '8' }, hotkeyItem[8] = {};
int   buttonPrompts = 0;                        // 0 what he used last, 1 the controller's buttons, 2 his keys
int   keyboardPreset = 0, keyboardBefore = 0, keyboardVersion = 1, keyboardSense = 10;

// The camera's yaw, in radians, at +0x6CC of the camera ORIENTATION object.
//
// READ FROM THE EXECUTABLE, not guessed. At exe+0x49EA20 the camera update
// takes its own look direction - [cam+0x660] minus [cam+0x670], a look-at
// point minus a position - converts it to an angle through exe+0x49A480
// (which computes sqrt(x*x + z*z) and branches on it, a vector-to-angle
// conversion) and stores the result to [cam+0x6CC]. The sibling path at
// exe+0x49E9A9 does the same through the CRT's atan2f at exe+0x832750. It is
// the same field the mod already NOPs for Camera Auto Rotation: those three
// stores are +0x6C8, +0x6CC and +0x6D0, the orientation triple.
//
// IT IS NOT THE SAME OBJECT AS THE FOV. The function holding the +0x6CC store
// (exe+0x49E93D..0x49F852) does not reference +0xD34 even once, so the object
// the configurator walks for FOV, distance and height is a DIFFERENT object
// from the one holding the yaw. Reading *nextPtr+0x6CC would be reading a
// field of one struct at an offset belonging to another - garbage that happens
// to be readable.
//
// So the route from the singleton to the orientation object is NOT yet known,
// and nothing here pretends otherwise. The probe below dumps candidate words
// from the object the mod does have, and the hook reports the facing the
// engine itself chose; comparing the two while turning is what will name the
// field. Until then the camera yaw is reported as NOT VALID and the facing
// hook writes nothing, which is why First Person Facing defaults to off.
// The camera's forward basis vector: x at +0x510, z at +0x518.
#define CAMERA_BASIS_OFFSET 0x510

// --- keys by name --------------------------------------------------------------
static const struct { int vk; const char* name; } KEY_NAMES[] = {
    { VK_OEM_3, "`" }, { VK_OEM_MINUS, "-" }, { VK_OEM_PLUS, "=" }, { VK_OEM_4, "[" }, { VK_OEM_6, "]" }, { VK_OEM_5, "\\" },
    { VK_OEM_1, ";" }, { VK_OEM_7, "'" }, { VK_OEM_COMMA, "," }, { VK_OEM_PERIOD, "." }, { VK_OEM_2, "/" },
    { VK_TAB, "Tab" }, { VK_SPACE, "Space" }, { VK_RETURN, "Enter" }, { VK_BACK, "Backspace" }, { VK_CAPITAL, "Caps Lock" },
    { VK_INSERT, "Insert" }, { VK_DELETE, "Delete" }, { VK_HOME, "Home" }, { VK_END, "End" }, { VK_PRIOR, "Page Up" }, { VK_NEXT, "Page Down" },
    { VK_UP, "Up" }, { VK_DOWN, "Down" }, { VK_LEFT, "Left" }, { VK_RIGHT, "Right" }, { VK_PAUSE, "Pause" }, { VK_SCROLL, "Scroll Lock" },
    { VK_LSHIFT, "Left Shift" }, { VK_RSHIFT, "Right Shift" }, { VK_LCONTROL, "Left Ctrl" }, { VK_RCONTROL, "Right Ctrl" },
    { VK_LMENU, "Left Alt" }, { VK_RMENU, "Right Alt" }, { VK_MULTIPLY, "Num *" }, { VK_ADD, "Num +" }, { VK_SUBTRACT, "Num -" },
    { VK_DECIMAL, "Num ." }, { VK_DIVIDE, "Num /" }, { VK_NUMLOCK, "Num Lock" } };
std::string KeyName(int vk) {
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) return std::string(1, (char)vk);
    char b[16];
    if (vk >= VK_F1 && vk <= VK_F24) { sprintf(b, "F%d", vk - VK_F1 + 1); return b; }
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) { sprintf(b, "Num %d", vk - VK_NUMPAD0); return b; }
    for (const auto& k : KEY_NAMES) if (k.vk == vk) return k.name;
    sprintf(b, "0x%02X", vk & 0xFF); return b;
}
int KeyFromName(const std::string& name) {
    if (name.size() > 2 && name[0] == '0' && (name[1] == 'x' || name[1] == 'X')) { int v = (int)strtol(name.c_str(), nullptr, 16); return v > 7 && v < 255 ? v : 0; }
    for (int vk = 8; vk < 255; vk++) if (_stricmp(KeyName(vk).c_str(), name.c_str()) == 0) return vk;
    return 0;
}

std::string GameDirectory() {
    char over[MAX_PATH] = { 0 };                // the tests run outside the game
    if (GetEnvironmentVariableA("DS2CONFIGURATOR_GAME", over, MAX_PATH)) return std::string(over) + "\\";
    char exe[MAX_PATH] = { 0 }; GetModuleFileNameA(nullptr, exe, MAX_PATH);
    std::string p = exe; return p.substr(0, p.find_last_of('\\') + 1);
}

// --- saving what the menu changed ------------------------------------------------
//
// Only the changed keys' own lines are rewritten, so his comments, his order and
// keys this mod does not know stay in the file. It is written beside it first and
// then put in place whole.
static CRITICAL_SECTION g_saveLock;
static struct SaveLockInit { SaveLockInit() { InitializeCriticalSection(&g_saveLock); } } g_saveLockInit;
static std::vector<std::string> g_changed;
static ULONGLONG g_changedAt = 0;
static volatile LONGLONG g_menuReads = 0;
void MenuReadsKeys() { InterlockedExchange64(&g_menuReads, (LONGLONG)GetTickCount64()); }

// ---- the view key ----------------------------------------------------------------
static volatile LONGLONG g_shipAt = 0;          // the campaigns' boat camera is on: the wheel is its
void ViewKey(bool down, bool mine) {
    static bool was = false, ready = false, turned = false; static ULONGLONG at = 0; static long wheel = 0;
    if (!mine) { was = ready = false; return; }
    const ULONGLONG now = GetTickCount64(); if (!down) ready = true;
    if (!ready) return;                         // it went down for something else
    if (down) {
        if (!was) { at = now; turned = false; wheel = Window::Wheel(); }
        Window::TakeWheel();                    // the game's own use of the wheel, the next spell or item, waits
        const long w = Window::Wheel(), by = w - wheel; wheel = w;
        if (by) turned = true;
        if (by < 0 && firstPersonActive && now - (ULONGLONG)g_shipAt > 300) { firstPersonActive = false; Log("first person: off (wheel)"); }      // out of his head: the third person, as far away as it was
        else if (by && !firstPersonActive && now - (ULONGLONG)g_shipAt > 300) {
            // a tenth of the way with each notch, up is nearer; the menu's own limits
            const float to = cameraDistance * powf(1.1f, -by / 120.0f);
            cameraDistance = floorf(max(0.5f, min(10.0f, to)) * 100 + 0.5f) / 100; SettingChanged("Distance");
        }
    } else if (was) {
        if (turned) Log("camera: %.2f m away (wheel)", cameraDistance);
        else if (now - at < 500) { firstPersonActive = !firstPersonActive; Log("first person: %s", firstPersonActive ? "ON" : "off"); }
    }
    was = down;
}
// For the campaigns' boat camera (DS2Campaigns.dll), which finds it by this name: once a
// frame with 1 while the player steers. The wheel is then the boat's; *wheel is all it has
// turned, 120 a notch. The answer: 1 in first person, where the view is not the boat's.
extern "C" __declspec(dllexport) int DS2Configurator_ShipView(int on, int* wheel) {
    const bool first = firstPersonActive; InterlockedExchange64(&g_shipAt, on ? (LONGLONG)GetTickCount64() : 0);
    if (on) Window::TakeWheel();
    FirstPerson::HandsTaken(on != 0);
    if (wheel) *wheel = (int)Window::Wheel();
    return first;
}

// The same for who swims: once a frame, 1 while he does, and how far his eyes are over his feet.
extern "C" __declspec(dllexport) void DS2Configurator_Swims(int on, float eyes) { FirstPerson::Swims(on != 0, eyes); }

// What the player may do in a custom campaign: 1 swim, 2 crouch, 4 really jump; 8 while a
// menu of ours has the keyboard; 16 the third-person camera stays up when he crouches; 32 he sees through his own eyes, and his arms stay as they are when he jumps. *key is the one he crouches with.
extern "C" __declspec(dllexport) int DS2Configurator_Moves(int* key) { if (key) *key = crouchKey; return (swimming ? 1 : 0) | (crouching ? 2 : 0) | (realJumping ? 4 : 0) | (MenuTakesKeys() ? 8 : 0) | (crouchCamera ? 0 : 16) | (firstPersonView ? 32 : 0); }
// Once a frame while he crouches, how far his head is lower than it was, meters; 0 when he stands.
extern "C" __declspec(dllexport) void DS2Configurator_Crouches(float lowered) { FirstPerson::Crouches(lowered); }

// Every key of the file. `flipped`: the file says the opposite of the variable.
static const struct { const char* key; float* number; bool* flag; bool flipped; int* vk; int* whole; } SAVED[] = {
    { "Borderless", nullptr, &borderlessWindow }, { "Double Click Fix", nullptr, &doubleClickFix },
    { "FOV", &customFOV }, { "First Person FOV", &firstPersonFOV }, { "Distance", &cameraDistance }, { "Height", &customHeight }, { "Side Offset", &cameraSide }, { "Follow Rate", &followRate },
    { "Camera Auto Rotation", nullptr, &disableAutoRotation, true }, { "Cutscene Letterboxing", nullptr, &cutsceneLetterboxing },
    { "First Person View", nullptr, &firstPersonView }, { "Log", nullptr, &enableLog }, { "First Person Probe", nullptr, &firstPersonProbe },
    { "First Person Arm Follow", &firstPersonArmFollow }, { "First Person Look Down Lean", &firstPersonLookDownLean }, { "First Person Wrist Bend", &firstPersonWristBend },
    { "First Person Head Bob", &firstPersonHeadBob }, { "First Person Sway", &firstPersonSway }, { "First Person Smoothing", &firstPersonSmoothing }, { "First Person Screen Shake", &firstPersonShake },
    { "First Person Viewmodel FOV", &viewmodelFOV }, { "First Person Hands Right", &viewmodelRight }, { "First Person Hands Up", &viewmodelUp }, { "First Person Hands Forward", &viewmodelForward },
    { "First Person Dual Wield Spacing", &dualWieldSpacing }, { "First Person Dual Wield Angle", &dualWieldAngle }, { "First Person Weapon Angle", &weaponTilt },
    { "Reticle", nullptr, &reticle }, { "Reticle Size", &reticleSize }, { "MP Bar", nullptr, &spellMana }, { "MP Bar Above Stamina", nullptr, &manaSecond }, { "Jump Without Running", nullptr, &jumpAnytime },
    { "Swimming", nullptr, &swimming }, { "Crouching", nullptr, &crouching }, { "Crouch Lowers Camera", nullptr, &crouchCamera }, { "Real Jumping", nullptr, &realJumping }, { "Crouch Key", nullptr, nullptr, false, &crouchKey }, { "Button Prompts", nullptr, nullptr, false, nullptr, &buttonPrompts }, { "FPS Counter", nullptr, &fpsCounter },
    { "HUD Scale", &hudScale }, { "HUD Edge Margin", &hudMargin },
    { "HUD Health X", &hudX[0] }, { "HUD Health Y", &hudY[0] },
    { "HUD Status Effects X", &hudX[1] }, { "HUD Status Effects Y", &hudY[1] },
    { "HUD Equipment X", &hudX[2] }, { "HUD Equipment Y", &hudY[2] },
    { "HUD Souls X", &hudX[3] }, { "HUD Souls Y", &hudY[3] },
    { "HUD Boss Health X", &hudX[4] }, { "HUD Boss Health Y", &hudY[4] },
    { "HUD Status Buildup X", &hudX[5] }, { "HUD Status Buildup Y", &hudY[5] },
    { "First Person Key", nullptr, nullptr, false, &firstPersonToggleKey }, { "Menu Key", nullptr, nullptr, false, &menuKey },
    { "Kick Key", nullptr, nullptr, false, &kickKey }, { "Keyboard Preset", nullptr, nullptr, false, nullptr, &keyboardPreset }, { "Keyboard Before", nullptr, nullptr, false, nullptr, &keyboardBefore }, { "Keyboard Version", nullptr, nullptr, false, nullptr, &keyboardVersion }, { "Keyboard Sensitivity", nullptr, nullptr, false, nullptr, &keyboardSense },
    { "Hotkey 1 Key", nullptr, nullptr, false, &hotkey[0] }, { "Hotkey 1 Item", nullptr, nullptr, false, nullptr, &hotkeyItem[0] },
    { "Hotkey 2 Key", nullptr, nullptr, false, &hotkey[1] }, { "Hotkey 2 Item", nullptr, nullptr, false, nullptr, &hotkeyItem[1] },
    { "Hotkey 3 Key", nullptr, nullptr, false, &hotkey[2] }, { "Hotkey 3 Item", nullptr, nullptr, false, nullptr, &hotkeyItem[2] },
    { "Hotkey 4 Key", nullptr, nullptr, false, &hotkey[3] }, { "Hotkey 4 Item", nullptr, nullptr, false, nullptr, &hotkeyItem[3] },
    { "Hotkey 5 Key", nullptr, nullptr, false, &hotkey[4] }, { "Hotkey 5 Item", nullptr, nullptr, false, nullptr, &hotkeyItem[4] },
    { "Hotkey 6 Key", nullptr, nullptr, false, &hotkey[5] }, { "Hotkey 6 Item", nullptr, nullptr, false, nullptr, &hotkeyItem[5] },
    { "Hotkey 7 Key", nullptr, nullptr, false, &hotkey[6] }, { "Hotkey 7 Item", nullptr, nullptr, false, nullptr, &hotkeyItem[6] },
    { "Hotkey 8 Key", nullptr, nullptr, false, &hotkey[7] }, { "Hotkey 8 Item", nullptr, nullptr, false, nullptr, &hotkeyItem[7] },
    // from here on in the file only
    { "First Person Facing", nullptr, &firstPersonFacing }, { "First Person Strafe", nullptr, &firstPersonStrafe }, { "First Person Head Camera", nullptr, &firstPersonHeadCamera },
    { "First Person Hide Head", nullptr, &firstPersonHideHead }, { "First Person Turn With View", nullptr, &firstPersonLateFix },
    { "First Person Facing Offset", &firstPersonOffset }, { "First Person Request Offset", &firstPersonRequestOffset },
    { "First Person Distance", &firstPersonDistance }, { "First Person Height", &firstPersonHeight }, { "First Person Eye Bias", &firstPersonEyeBias },
    { "First Person Eye Push", &firstPersonEyePush }, { "First Person Follow Rate", &firstPersonFollowRate }, { "First Person Action Gap", &firstPersonActionGap },
    { "First Person Arm Raise", &firstPersonArmRaise }, { "First Person Arm Forward", &firstPersonArmForward }, { "First Person Hand Rest", &firstPersonHandRest },
    { "First Person Hide Parts", nullptr, nullptr, false, nullptr, &firstPersonHideParts }, { "First Person Action Hold", nullptr, nullptr, false, nullptr, &firstPersonActionHold } };

void SettingChanged(const char* key) {
    EnterCriticalSection(&g_saveLock);
    bool have = false;
    for (const auto& k : g_changed) have |= k == key;
    if (!have) g_changed.push_back(key);
    g_changedAt = GetTickCount64();
    LeaveCriticalSection(&g_saveLock);
}

static std::string ConfigPath();
static std::string Trimmed(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r"), b = s.find_last_not_of(" \t\r");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}

static bool HasUnsaved() { EnterCriticalSection(&g_saveLock); bool r = !g_changed.empty(); LeaveCriticalSection(&g_saveLock); return r; }

static void SaveChanged(bool now) {
    std::vector<std::string> keys;
    EnterCriticalSection(&g_saveLock);
    if (!g_changed.empty() && (now || GetTickCount64() - g_changedAt > 400)) keys.swap(g_changed);
    LeaveCriticalSection(&g_saveLock);
    if (keys.empty()) return;
    const std::string path = ConfigPath(), fresh = path + ".new";
    std::vector<std::string> lines;
    { std::ifstream f(path); std::string l; while (std::getline(f, l)) { if (!l.empty() && l.back() == '\r') l.pop_back(); lines.push_back(l); } }
    size_t end = lines.size();                  // new keys go above the notes the file ends with
    for (size_t i = 0; i < lines.size(); i++) if (Trimmed(lines[i]) == "# Default Settings") { end = i; break; }
    for (const auto& key : keys) for (const auto& s : SAVED) {
        if (key != s.key) continue;
        char v[32];
        if (s.number) sprintf(v, "%.4g", *s.number);
        else if (s.flag) strcpy(v, *s.flag != s.flipped ? "True" : "False");
        else if (s.whole) sprintf(v, "%d", *s.whole);
        else strcpy(v, KeyName(*s.vk).c_str());
        const std::string line = key + " = " + v;
        bool put = false;
        for (auto& l : lines) {
            const size_t eq = l.find('=');
            if (l.empty() || l[0] == '#' || eq == std::string::npos || Trimmed(l.substr(0, eq)) != key) continue;
            l = line; put = true;               // a key given twice: the last one counts, so all are set
        }
        if (!put) { lines.insert(lines.begin() + end, line); end++; }
    }
    bool good = false;
    { std::ofstream f(fresh, std::ios::trunc); for (const auto& l : lines) f << l << '\n'; f.flush(); good = f.good(); }
    good = good && MoveFileExA(fresh.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    Log("settings: %d saved%s", (int)keys.size(), good ? "" : " - FAILED, kept for this run only");
    if (good) { WIN32_FILE_ATTRIBUTE_DATA d; if (GetFileAttributesExA(path.c_str(), GetFileExInfoStandard, &d)) lastConfigWrite = d.ftLastWriteTime; }
}

static std::string ConfigPath() { return ModDirectory() + "DS2Configurator.txt"; }

bool HasConfigChanged() {
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExA(ConfigPath().c_str(), GetFileExInfoStandard, &d) || CompareFileTime(&d.ftLastWriteTime, &lastConfigWrite) == 0) return false;
    lastConfigWrite = d.ftLastWriteTime;
    return true;
}

// A key the file does not have keeps its value; so does one that makes no sense.
void LoadConfig() {
    std::ifstream config(ConfigPath());
    std::string line;
    while (std::getline(config, line)) {
        const size_t eq = line.find('=');
        if (line.empty() || line[0] == '#' || eq == std::string::npos) continue;
        const std::string key = Trimmed(line.substr(0, eq)), value = Trimmed(line.substr(eq + 1));
        for (const auto& s : SAVED) {
            if (key != s.key) continue;
            if (s.flag) {
                const bool yes = !_stricmp(value.c_str(), "True"), no = !_stricmp(value.c_str(), "False");
                if (yes || no) *s.flag = yes != s.flipped;
            } else if (s.vk) {
                const int vk = KeyFromName(value); if (vk) *s.vk = vk;
            } else {
                char* end = nullptr;
                if (s.whole) { const long n = strtol(value.c_str(), &end, 10); if (end != value.c_str()) *s.whole = (int)n; continue; }
                const float v = strtof(value.c_str(), &end);
                if (end == value.c_str() || !isfinite(v)) continue;
                *s.number = v;
            }
        }
    }
}

void FindAddresses() {
    DWORD64 scanStart = baseAddress + 0x400000;
    DWORD64 scanEnd   = baseAddress + 0x800000;
    DWORD64 wideEnd   = baseAddress + 0x2000000;

    // NOP1
    DWORD64 hit1 = AOBScan(scanStart, scanEnd, AOB_NOP1_SIG, AOB_NOP1_MASK, sizeof(AOB_NOP1_SIG));
    if (hit1) nopAddr1 = hit1 + 5;

    // NOP2
    DWORD64 hit2 = AOBScan(scanStart, scanEnd, AOB_NOP2_SIG, AOB_NOP2_MASK, sizeof(AOB_NOP2_SIG));
    if (hit2) nopAddr2 = hit2 + 8;

    // NOP3
    DWORD64 hit3 = AOBScan(scanStart, scanEnd, AOB_NOP3_SIG, AOB_NOP3_MASK, sizeof(AOB_NOP3_SIG));
    if (hit3) nopAddr3 = hit3 + 4;

    // Camera base ptr — AOB hit+8 = 48 8B 05 instruction (7 bytes), disp at +3 within it
    DWORD64 camHit = AOBScan(scanStart, scanEnd, AOB_CAM_SIG, AOB_CAM_MASK, sizeof(AOB_CAM_SIG));
    if (camHit) camPtrAddr = ResolveRIP(camHit + 8, 7, 3);

    // Letterbox base ptr — AOB hit+4 = 48 8B 05 instruction (7 bytes), disp at +3 within it
    DWORD64 lbHit = AOBScan(scanStart, wideEnd, AOB_LB_SIG, AOB_LB_MASK, sizeof(AOB_LB_SIG));
    if (lbHit) lbPtrAddr = ResolveRIP(lbHit + 4, 7, 3);
}

void ApplyNOPs() {
    if (!nopAddr1 || !nopAddr2 || !nopAddr3) return;
    bool stateChanged = (lastAutoRotationState != disableAutoRotation);
    lastAutoRotationState = disableAutoRotation;
    if (disableAutoRotation && (!hasAppliedNOPs || stateChanged)) {
        WriteProtectedMemory((void*)nopAddr1, NOP8, sizeof(NOP8));
        WriteProtectedMemory((void*)nopAddr2, NOP8, sizeof(NOP8));
        WriteProtectedMemory((void*)nopAddr3, NOP8, sizeof(NOP8));
        hasAppliedNOPs = true;
    }
    else if (!disableAutoRotation && hasAppliedNOPs) {
        WriteProtectedMemory((void*)nopAddr1, NOP1_ORIG, sizeof(NOP1_ORIG));
        WriteProtectedMemory((void*)nopAddr2, NOP2_ORIG, sizeof(NOP2_ORIG));
        WriteProtectedMemory((void*)nopAddr3, NOP3_ORIG, sizeof(NOP3_ORIG));
        hasAppliedNOPs = false;
    }
}

void UpdateCamera() {
    if (!baseAddress) return;
    // The menu's changes are saved first: the file must not be read back over them.
    SaveChanged(false);
    if (!HasUnsaved() && HasConfigChanged()) LoadConfig();
    ApplyNOPs();

    if (!camPtrAddr) return;
    DWORD64* basePtr = (DWORD64*)camPtrAddr;
    if (!IsValidPointer(basePtr, sizeof(DWORD64)) || !*basePtr) return;
    DWORD64* nextPtr = (DWORD64*)(*basePtr + 0x58);
    if (!IsValidPointer(nextPtr, sizeof(DWORD64)) || !*nextPtr) return;

    BYTE* const cam = (BYTE*)*nextPtr;
    const float useFOV = (firstPersonActive && firstPersonFOV > 0.0f) ? firstPersonFOV : customFOV;
    if (SetFloat(cam + CAM_FOV, useFOV)) FirstPerson::SetFieldOfView(useFOV);
    // FIRST PERSON is these two numbers, not a camera mode.
    //
    // The mod already owns the camera: distance at cam+0xD48 and height at
    // cam+0xD40. Because nothing switches camera classes the BODY STAYS
    // VISIBLE, which is the whole point - look down and he is there.
    //
    // DISTANCE MUST NOT GO NEGATIVE. It is a boom length measured BACKWARDS
    // from the character. At 0 the camera sits on the boom origin; positive
    // puts it behind him; negative sends the boom through the origin and out
    // the far side, which MIRRORS the view - pitch inverts while yaw stays
    // correct. That is exactly the "up is down, left and right are normal"
    // the user reported, and it is why a negative value can never place the
    // eye in front of the face. Zero is the only correct first person
    // distance, so the setting is clamped to zero at the bottom.
    //
    // At zero the camera sits inside the head. A closed mesh viewed from
    // inside is entirely back-facing, so with backface culling the head
    // should simply not draw - no model surgery needed. If it does draw,
    // raising the height a little lifts the eye clear of it.
    float useDistance = FirstPerson::ThirdPersonDistance(firstPersonActive ? 0.0f : cameraDistance);
    if (firstPersonActive) {
        useDistance = firstPersonDistance;
        // With the head camera live the eyes are placed after the camera update,
        // so the game's arm keeps a normal length and turns the view smoothly.
        if (FirstPerson::HeadCameraLive()) useDistance = 1.8f;
        // A distance of ZERO makes the camera undriveable - the engine
        // normalizes by the boom length, so it cannot be nothing. Negative
        // mirrors the view. The boom therefore keeps a small working length
        // and the EYE IS MOVED UP IT instead, by First Person Eye Push.
        // 0 stops the camera turning entirely and negative mirrors the
        // view, so the floor is the smallest value that still drives it.
        if (useDistance < 0.01f) useDistance = 0.01f;
    }
    // In first person the camera must not lag the character at all, so the follow
    // rate is pinned to 1 - anything less leaves the view swimming behind the head.
    SetFloat(cam + CAM_DISTANCE, useDistance);
    SetFloat(cam + CAM_HEIGHT, firstPersonActive ? firstPersonHeight : customHeight);
    SetFloat(cam + CAM_FOLLOW, firstPersonActive ? firstPersonFollowRate : followRate);

    // The camera's heading, taken from its ROTATION MATRIX.
    //
    // MEASURED, in the probe run of 2026-09-22: +0x510 and +0x518 moved
    // together through the whole range as the view turned, always with
    // x*x + z*z == 1, which is a matrix basis vector and not an angle. The
    // yaw scalar the executable computes at +0x6CC lives on a different object
    // whose route from the singleton is still unknown, so the matrix - which
    // is in the object this mod already holds - is what gets used.
    //
    // +0xA10 carries an identical copy and is deliberately not read: one
    // owner per value, and the first copy is as good as the second.
    {
        const float* m = (const float*)(*nextPtr + CAMERA_BASIS_OFFSET);
        if (IsValidPointer((void*)m, sizeof(float) * 3)) {
            float x = m[0], z = m[2];
            float len = x * x + z * z;
            bool sane = (x == x) && (z == z) && len > 0.97f && len < 1.03f;
            FirstPerson::SetCameraYaw(sane ? atan2f(x, z) : 0.0f, sane);
        } else {
            FirstPerson::SetCameraYaw(0.0f, false);
        }
    }

    // The search for it. Every float in the camera object this mod DOES have
    // is printed with its offset, filtered to plausible angles, so the one
    // that tracks the view can be picked out by watching it change. It runs
    // only while the probe is on and only every probe interval, because it is
    // a few hundred reads.
    FirstPerson::OfferCameraObject((void*)*nextPtr);

    if (lbPtrAddr) ShowLetterbox(lbPtrAddr, cutsceneLetterboxing);
}

// Everything the settings say, handed to first person. Cheap, and done every tick:
// the menu, the file and the toggle key all change the same variables.
static void ApplyFirstPerson() {
    using namespace FirstPerson;
    const bool on = firstPersonActive;
    SetHeadCamera(on && firstPersonHeadCamera, firstPersonEyeBias);
    SetEnabled(firstPersonFacing && on);
    SetFacingOffset(firstPersonOffset);
    SetRequestOffset(firstPersonRequestOffset);
    SetStrafe(on);
    SetEyePush(on ? firstPersonEyePush : 0.0f);
    SetHideParts(firstPersonHideParts);
    SetHideHead(on && firstPersonHideHead);
    SetActionYield(firstPersonActionGap, firstPersonActionHold);
    SetArms(firstPersonArmRaise, firstPersonArmForward, firstPersonArmFollow, firstPersonLookDownLean);
    SetHands(firstPersonHandRest, firstPersonWristBend);
    SetShake(firstPersonShake);
    SetDualWield(dualWieldSpacing, dualWieldAngle);
    SetWeaponTilt(weaponTilt);
    SetViewmodel(viewmodelFOV, viewmodelRight, viewmodelUp, viewmodelForward);
    SetFeel(firstPersonHeadBob, firstPersonSway, firstPersonSmoothing, firstPersonLateFix);
    SetThirdPerson(on ? 0.0f : cameraSide);
    SetProbe(firstPersonProbe, firstPersonProbeMs);
}

DWORD WINAPI MonitorThreadProc(LPVOID lpParam) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    // The config decides how much is logged, so it is read before the first line.
    LoadConfig();
    OpenLog();
    Log("DS2Configurator: base %p", (void*)baseAddress);

    FindAddresses();
    Log("camera ptr %s, letterbox ptr %s, auto-rotation sites %s",
        camPtrAddr ? "found" : "NOT FOUND",
        lbPtrAddr ? "found" : "NOT FOUND",
        (nopAddr1 && nopAddr2 && nopAddr3) ? "found" : "NOT FOUND");
    ApplyNOPs();

    Hud::Install(baseAddress, &Log);
    FirstPerson::Init(baseAddress, &Log);
    Window::Install(baseAddress, &Log);
    Controls::Install(baseAddress, &Log);
    Mana::Install(baseAddress, &Log);
    Prompts::Install(baseAddress, &Log);
    firstPersonActive = firstPersonView;
    ApplyFirstPerson();
    while (threadRunning) {
        // The view key, see ViewKey. GetAsyncKeyState is read, never written, so the
        // game's own input is untouched.
        {
            // Only when the game is the window you are actually typing into -
            // otherwise pressing V in a browser or an editor would flip the
            // camera behind your back.
            bool active = false;
            {
                DWORD pid = 0;
                HWND fg = GetForegroundWindow();
                if (fg) GetWindowThreadProcessId(fg, &pid);
                active = (pid == GetCurrentProcessId());
            }
            // While the loader draws the menu, the menu reads this key: the loader
            // keeps it from GetAsyncKeyState when it holds the keyboard.
            if (GetTickCount64() - (ULONGLONG)g_menuReads >= 500) ViewKey((GetAsyncKeyState(firstPersonToggleKey) & 0x8000) != 0, active);
        }
        // Before UpdateCamera, so a V press hands Height back in the same tick.
        FirstPerson::SetHeadCamera(firstPersonActive && firstPersonHeadCamera, firstPersonEyeBias);
        UpdateCamera();                         // reads the file again when it was changed
        ApplyFirstPerson();
        FirstPerson::Poll();
        Hud::Poll();
        Window::Poll();
        Controls::Poll();
        Mana::Poll();
        Prompts::Poll();
        Sleep(50);
    }
    return 0;
}

extern "C" HRESULT WINAPI DirectInput8Create(
    HINSTANCE hinst, DWORD dwVersion, REFIID riidltf, LPVOID* ppvOut, LPUNKNOWN punkOuter)
{
    char systemDir[MAX_PATH];
    GetSystemDirectoryA(systemDir, MAX_PATH);
    HMODULE hOriginalDll = LoadLibraryA((std::string(systemDir) + "\\dinput8.dll").c_str());
    if (!hOriginalDll) return E_FAIL;
    typedef HRESULT(WINAPI* DirectInput8Create_t)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
    DirectInput8Create_t originalFunction = (DirectInput8Create_t)GetProcAddress(hOriginalDll, "DirectInput8Create");
    if (!originalFunction) { FreeLibrary(hOriginalDll); return E_FAIL; }
    return originalFunction(hinst, dwVersion, riidltf, ppvOut, punkOuter);
}

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved) {
    switch (fdwReason) {
    case DLL_PROCESS_ATTACH:
        DisableThreadLibraryCalls(hinstDLL);
        baseAddress = (DWORD64)GetModuleHandle(L"DarkSoulsII.exe");
        if (baseAddress) {
            threadRunning = true;
            modThread = CreateThread(NULL, 0, MonitorThreadProc, NULL, 0, NULL);
        }
        break;
    case DLL_PROCESS_DETACH:
        if (modThread) {
            threadRunning = false;
            WaitForSingleObject(modThread, 1000);
            CloseHandle(modThread);
            SaveChanged(true);
        }
        // Put the vtable back before the module goes away: leaving our own
        // function pointers in the game's vtable after this DLL unloads is a
        // call into freed memory the next time the player turns.
        FirstPerson::Shutdown();
        Mana::Remove();                 // before the HUD: it is called from there
        Hud::Remove();
        Window::Remove(); Prompts::Remove(); Controls::Remove();
        break;
    }
    return TRUE;
}
