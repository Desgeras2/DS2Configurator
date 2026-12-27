#include "pch.h"
#include "firstperson.h"
DWORD64 AOBScan(DWORD64,DWORD64,const BYTE*,const BYTE*,size_t);
DWORD64 ResolveRIP(DWORD64,int,int);
bool IsValidPointer(void*,size_t);
bool WriteProtectedMemory(void*,const void*,size_t);
void HideLetterbox(DWORD64 lbPtrAddr);
#include <fstream>
#include <string>
#include <stdarg.h>
#include <math.h>

DWORD64 baseAddress = 0;
HANDLE modThread = nullptr;
bool threadRunning = true;

// --- the log ----------------------------------------------------------------
//
// Off unless the config asks for it, so the shipping mod still writes nothing
// to disk. One handle is opened and held: a log that opens and closes the file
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

static void Log(const char* fmt, ...) {
    if (!g_logReady || !g_log) return;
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

#define FOV_OFFSET 0xD34
#define CAMERA_DISTANCE_OFFSET_RELATIVE_TO_FOV 0x14
#define CAMERA_HEIGHT_OFFSET_RELATIVE_TO_FOV 0xC
#define CAMERA_FOLLOW_RATE_OFFSET_RELATIVE_TO_FOV 0x28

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
float firstPersonHandDrop = 0.24f;
float firstPersonWristBend = 25.0f;
float firstPersonHeadBob = 0.25f;
float firstPersonSway = 1.0f;
float firstPersonSmoothing = 1.0f;
bool  firstPersonLateFix = true;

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

/*moved*/

// Resolve a RIP-relative MOV instruction: addr points to the opcode byte (e.g. 48 8B 05),
// instrLen is the full instruction length (7 for 48 8B 05 xx xx xx xx),
// dispOffset is the byte offset of the 4-byte displacement within the instruction.
/*moved*/

bool HasConfigChanged() {
    WIN32_FILE_ATTRIBUTE_DATA fileData;
    char dllPath[MAX_PATH];
    GetModuleFileNameA(GetModuleHandleA("DS2Configurator.dll"), dllPath, MAX_PATH);
    std::string path = dllPath;
    size_t last_slash = path.find_last_of("\\");
    if (last_slash != std::string::npos) path = path.substr(0, last_slash + 1);
    if (GetFileAttributesExA((path + "DS2Configurator.txt").c_str(), GetFileExInfoStandard, &fileData)) {
        if (CompareFileTime(&fileData.ftLastWriteTime, &lastConfigWrite) != 0) {
            lastConfigWrite = fileData.ftLastWriteTime;
            return true;
        }
    }
    return false;
}

void LoadConfig() {
    char dllPath[MAX_PATH];
    GetModuleFileNameA(GetModuleHandleA("DS2Configurator.dll"), dllPath, MAX_PATH);
    std::string path = dllPath;
    size_t last_slash = path.find_last_of("\\");
    if (last_slash != std::string::npos) path = path.substr(0, last_slash + 1);
    std::ifstream config(path + "DS2Configurator.txt");
    if (!config.is_open()) return;
    std::string line;
    while (std::getline(config, line)) {
        if (!line.empty() && line[0] == '#') continue;
        size_t equalPos = line.find('=');
        if (equalPos == std::string::npos) continue;
        std::string keyStr = line.substr(0, equalPos);
        keyStr.erase(0, keyStr.find_first_not_of(" \t"));
        keyStr.erase(keyStr.find_last_not_of(" \t") + 1);
        std::string valueStr = line.substr(equalPos + 1);
        valueStr.erase(0, valueStr.find_first_not_of(" \t"));
        valueStr.erase(valueStr.find_last_not_of(" \t") + 1);
        if      (keyStr == "FOV")                   { try { customFOV      = std::stof(valueStr); } catch (...) {} }
        else if (keyStr == "First Person FOV")      { try { firstPersonFOV = std::stof(valueStr); } catch (...) {} }
        else if (keyStr == "Distance")              { try { cameraDistance = std::stof(valueStr); } catch (...) {} }
        else if (keyStr == "Height")                { try { customHeight   = std::stof(valueStr); } catch (...) {} }
        else if (keyStr == "Follow Rate")           { try { followRate     = std::stof(valueStr); } catch (...) {} }
        else if (keyStr == "Camera Auto Rotation")  { disableAutoRotation  = (valueStr == "False" || valueStr == "false"); }
        else if (keyStr == "Cutscene Letterboxing") { cutsceneLetterboxing = !(valueStr == "False" || valueStr == "false"); }
        else if (keyStr == "First Person Facing")   { firstPersonFacing = (valueStr == "True" || valueStr == "true"); }
        else if (keyStr == "First Person Probe")    { firstPersonProbe  = (valueStr == "True" || valueStr == "true"); }
        else if (keyStr == "Log")                   { enableLog = (valueStr == "True" || valueStr == "true"); }
        else if (keyStr == "First Person Facing Offset") { try { firstPersonOffset = std::stof(valueStr); } catch (...) {} }
        else if (keyStr == "First Person Request Offset") { try { firstPersonRequestOffset = std::stof(valueStr); } catch (...) {} }
        else if (keyStr == "First Person Strafe")    { firstPersonStrafe = !(valueStr == "False" || valueStr == "false"); }
        else if (keyStr == "First Person View")      { firstPersonView = (valueStr == "True" || valueStr == "true"); }
        else if (keyStr == "First Person Distance")  { try { firstPersonDistance = std::stof(valueStr); } catch (...) {} }
        else if (keyStr == "First Person Height")    { try { firstPersonHeight = std::stof(valueStr); } catch (...) {} }
        else if (keyStr == "First Person Hide Head") { firstPersonHideHead = !(valueStr == "False" || valueStr == "false"); }
        else if (keyStr == "First Person Hide Parts") { try { firstPersonHideParts = (int)std::stof(valueStr); } catch (...) {} }
        else if (keyStr == "First Person Head Camera") { firstPersonHeadCamera = !(valueStr == "False" || valueStr == "false"); }
        else if (keyStr == "First Person Eye Bias")  { try { firstPersonEyeBias = std::stof(valueStr); } catch (...) {} }
        else if (keyStr == "First Person Follow Rate") { try { firstPersonFollowRate = std::stof(valueStr); } catch (...) {} }
        else if (keyStr == "First Person Arm Raise")   { try { firstPersonArmRaise = std::stof(valueStr); } catch (...) {} }
        else if (keyStr == "First Person Arm Forward") { try { firstPersonArmForward = std::stof(valueStr); } catch (...) {} }
        else if (keyStr == "First Person Arm Follow")  { try { firstPersonArmFollow = std::stof(valueStr); } catch (...) {} }
        else if (keyStr == "First Person Look Down Lean") { try { firstPersonLookDownLean = std::stof(valueStr); } catch (...) {} }
        else if (keyStr == "First Person Hand Drop")  { try { firstPersonHandDrop = std::stof(valueStr); } catch (...) {} }
        else if (keyStr == "First Person Wrist Bend") { try { firstPersonWristBend = std::stof(valueStr); } catch (...) {} }
        else if (keyStr == "First Person Head Bob")   { try { firstPersonHeadBob = std::stof(valueStr); } catch (...) {} }
        else if (keyStr == "First Person Sway")       { try { firstPersonSway = std::stof(valueStr); } catch (...) {} }
        else if (keyStr == "First Person Smoothing")  { try { firstPersonSmoothing = std::stof(valueStr); } catch (...) {} }
        else if (keyStr == "First Person Turn With View") { firstPersonLateFix = !(valueStr == "False" || valueStr == "false"); }
        else if (keyStr == "First Person Eye Push")  { try { firstPersonEyePush = std::stof(valueStr); } catch (...) {} }
        else if (keyStr == "First Person Action Gap")  { try { firstPersonActionGap = std::stof(valueStr); } catch (...) {} }
        else if (keyStr == "First Person Action Hold") { try { firstPersonActionHold = (int)std::stof(valueStr); } catch (...) {} }
    }
    config.close();
}

/*moved*/

/*moved*/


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
    if (HasConfigChanged()) {
        LoadConfig();
        ApplyNOPs();
    }

    if (!camPtrAddr) return;
    DWORD64* basePtr = (DWORD64*)camPtrAddr;
    if (!IsValidPointer(basePtr, sizeof(DWORD64)) || !*basePtr) return;
    DWORD64* nextPtr = (DWORD64*)(*basePtr + 0x58);
    if (!IsValidPointer(nextPtr, sizeof(DWORD64)) || !*nextPtr) return;

    float* fovPtr = (float*)(*nextPtr + FOV_OFFSET);
    if (IsValidPointer(fovPtr, sizeof(float)))
    {
        float useFOV = (firstPersonActive && firstPersonFOV > 0.0f) ? firstPersonFOV : customFOV;
        WriteProtectedMemory(fovPtr, &useFOV, sizeof(float));
        FirstPerson::SetFieldOfView(useFOV);
    }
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
    float useDistance = cameraDistance;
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
    float useHeight   = firstPersonActive ? firstPersonHeight   : customHeight;

    float* distancePtr = (float*)(*nextPtr + FOV_OFFSET + CAMERA_DISTANCE_OFFSET_RELATIVE_TO_FOV);
    if (IsValidPointer(distancePtr, sizeof(float)))
        WriteProtectedMemory(distancePtr, &useDistance, sizeof(float));
    float* heightPtr = (float*)(*nextPtr + FOV_OFFSET + CAMERA_HEIGHT_OFFSET_RELATIVE_TO_FOV);
    if (IsValidPointer(heightPtr, sizeof(float)))
        WriteProtectedMemory(heightPtr, &useHeight, sizeof(float));
    // In first person the camera must not lag the character at all, so the
    // follow rate is pinned to 1 - anything less leaves the view swimming
    // behind the head.
    float useFollow = firstPersonActive ? firstPersonFollowRate : followRate;
    float* followRatePtr = (float*)(*nextPtr + FOV_OFFSET + CAMERA_FOLLOW_RATE_OFFSET_RELATIVE_TO_FOV);
    if (IsValidPointer(followRatePtr, sizeof(float)))
        WriteProtectedMemory(followRatePtr, &useFollow, sizeof(float));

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

    if (!cutsceneLetterboxing && lbPtrAddr) {
        HideLetterbox(lbPtrAddr);
    }
}

DWORD WINAPI MonitorThreadProc(LPVOID lpParam) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    // The config decides whether there is a log at all, so it is read before
    // anything that would want to write one.
    LoadConfig();
    if (enableLog || firstPersonProbe) OpenLog();
    Log("DS2Configurator: base %p", (void*)baseAddress);

    FindAddresses();
    Log("camera ptr %s, letterbox ptr %s, auto-rotation sites %s",
        camPtrAddr ? "found" : "NOT FOUND",
        lbPtrAddr ? "found" : "NOT FOUND",
        (nopAddr1 && nopAddr2 && nopAddr3) ? "found" : "NOT FOUND");
    ApplyNOPs();

    FirstPerson::Init(baseAddress, &Log);
    FirstPerson::SetFacingOffset(firstPersonOffset);
    FirstPerson::SetRequestOffset(firstPersonRequestOffset);
    FirstPerson::SetStrafe(firstPersonActive);
    FirstPerson::SetEyePush(firstPersonActive ? firstPersonEyePush : 0.0f);
    FirstPerson::SetHideParts(firstPersonHideParts);
    FirstPerson::SetHideHead(firstPersonActive && firstPersonHideHead);
    FirstPerson::SetActionYield(firstPersonActionGap, firstPersonActionHold);
    FirstPerson::SetProbe(firstPersonProbe, firstPersonProbeMs);
    firstPersonActive = firstPersonView;
    FirstPerson::SetEnabled(firstPersonFacing && firstPersonActive);
    FirstPerson::SetHeadCamera(firstPersonActive && firstPersonHeadCamera, firstPersonEyeBias);

    bool lastFacing = firstPersonFacing;
    bool lastProbe  = firstPersonProbe;
    while (threadRunning) {
        // The V key toggles first person. Edge triggered - the key has to be
        // released and pressed again - so holding it does not flicker the
        // camera every 50 ms. GetAsyncKeyState is read, never written, so the
        // game's own input is untouched.
        {
            static bool wasDown = false;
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
            bool down = active &&
                        (GetAsyncKeyState(firstPersonToggleKey) & 0x8000) != 0;
            if (down && !wasDown) {
                firstPersonActive = !firstPersonActive;
                Log("first person: %s (V)", firstPersonActive ? "ON" : "off");
            }
            wasDown = down;
        }
        // Before UpdateCamera, so a V press hands Height back in the same tick.
        FirstPerson::SetHeadCamera(firstPersonActive && firstPersonHeadCamera, firstPersonEyeBias);
        UpdateCamera();
        // The config is re-read inside UpdateCamera; act on any change here.
        FirstPerson::SetEnabled(firstPersonFacing && firstPersonActive);
        FirstPerson::SetHeadCamera(firstPersonActive && firstPersonHeadCamera, firstPersonEyeBias);

        if (firstPersonProbe != lastProbe) {
            if (firstPersonProbe) OpenLog();
            FirstPerson::SetFacingOffset(firstPersonOffset);
        FirstPerson::SetRequestOffset(firstPersonRequestOffset);
    FirstPerson::SetRequestOffset(firstPersonRequestOffset);
    FirstPerson::SetStrafe(firstPersonActive);
    FirstPerson::SetProbe(firstPersonProbe, firstPersonProbeMs);
            lastProbe = firstPersonProbe;
        }
        FirstPerson::SetFacingOffset(firstPersonOffset);
        FirstPerson::SetRequestOffset(firstPersonRequestOffset);
    FirstPerson::SetRequestOffset(firstPersonRequestOffset);
        FirstPerson::SetStrafe(firstPersonActive);
        FirstPerson::SetEyePush(firstPersonActive ? firstPersonEyePush : 0.0f);
        FirstPerson::SetHideParts(firstPersonHideParts);
    FirstPerson::SetHideHead(firstPersonActive && firstPersonHideHead);
        FirstPerson::SetActionYield(firstPersonActionGap, firstPersonActionHold);
        FirstPerson::SetArms(firstPersonArmRaise, firstPersonArmForward, firstPersonArmFollow, firstPersonLookDownLean);
        FirstPerson::SetHands(firstPersonHandDrop, firstPersonWristBend);
        FirstPerson::SetFeel(firstPersonHeadBob, firstPersonSway, firstPersonSmoothing, firstPersonLateFix);
        FirstPerson::Poll();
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
        }
        // Put the vtable back before the module goes away: leaving our own
        // function pointers in the game's vtable after this DLL unloads is a
        // call into freed memory the next time the player turns.
        FirstPerson::Shutdown();
        break;
    }
    return TRUE;
}
