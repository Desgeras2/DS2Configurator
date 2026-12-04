#include "pch.h"
#include "firstperson.h"
#include <math.h>

namespace FirstPerson {

// --- what the scan finds ----------------------------------------------------

static unsigned long long g_base = 0;
// The log function, taken as a pointer so this file does not own the file
// handle. It is declared with the printf format attribute so the COMPILER
// checks every call: a format string that disagrees with its arguments walks
// the stack, and one did - a %s reading a byte value as a pointer crashed the
// game instantly. A format edit that silently fails to apply while the
// argument edit succeeds is exactly the kind of mistake a human review misses
// and a compiler never does.
#if defined(_MSC_VER)
#  include <sal.h>
static void (*Log)(_Printf_format_string_ const char*, ...) = nullptr;
#else
static void (*Log)(const char*, ...) __attribute__((format(printf, 1, 2))) = nullptr;
#endif

// The PlayerTurnCtrl vtable, found through the one constructor that installs
// it, plus the two slots we take over and the originals to put back.
static bool     g_hooked = false;
static bool     g_enabled = false;

// The camera yaw the configurator thread last read, and whether it was good.
// Written by that thread, read by the game thread. A float write is atomic on
// x86 and a stale frame is harmless here - this is a facing target, not a
// ledger - so it is a plain volatile rather than a lock the game thread would
// have to take on every turn update.
static volatile float g_cameraYaw = 0.0f;
static volatile LONG  g_cameraYawValid = 0;

// Probe state.
static bool          g_probe = false;
static unsigned      g_probeMs = 500;
static DWORD         g_probeLast = 0;

// The live turn-state struct, remembered by the hook so the probe can read it
// from the configurator thread without walking the player itself. Only ever
// the value the game just handed us.
static volatile void* g_turnState = nullptr;
// The priority the engine last used for a facing that was not the routine 0.
static volatile LONG g_lastPriority = 0;
// The player's character object, resolved every frame by the survey hook:
// [ [PlayerTurnCtrl+0x08] + 0xB8 ]. Its +0x680 is the facing.
static void* volatile g_surveyObject = nullptr;

// --- signature scanning -----------------------------------------------------
//
// Confined to the FIRST .text section. The executable also carries a second
// .text and a .bind that are the Steam DRM stub; scanning those would match
// packed data and resolve to addresses that are not code at rest.

static bool TextSection(unsigned long long base, unsigned char** start, size_t* size) {
    __try {
        const IMAGE_DOS_HEADER* dos = (const IMAGE_DOS_HEADER*)base;
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
        const IMAGE_NT_HEADERS64* nt =
            (const IMAGE_NT_HEADERS64*)(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
        const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
        for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; i++) {
            if (memcmp(sec[i].Name, ".text", 5) == 0) {
                *start = (unsigned char*)(base + sec[i].VirtualAddress);
                *size  = sec[i].Misc.VirtualSize;
                return true;   // the FIRST .text, deliberately
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return false;
}

// "48 8B ?? ??" - spaces optional, ?? is a wildcard byte.
static int ParseSig(const char* sig, unsigned char* bytes, bool* mask, int max) {
    int n = 0;
    for (const char* p = sig; *p && n < max; ) {
        if (*p == ' ') { p++; continue; }
        if (p[0] == '?') {
            bytes[n] = 0; mask[n] = false; n++;
            p += (p[1] == '?') ? 2 : 1;
        } else {
            int hi = -1, lo = -1;
            char c = p[0];
            if (c >= '0' && c <= '9') hi = c - '0';
            else if (c >= 'a' && c <= 'f') hi = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') hi = c - 'A' + 10;
            c = p[1];
            if (c >= '0' && c <= '9') lo = c - '0';
            else if (c >= 'a' && c <= 'f') lo = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') lo = c - 'A' + 10;
            if (hi < 0 || lo < 0) break;
            bytes[n] = (unsigned char)((hi << 4) | lo); mask[n] = true; n++;
            p += 2;
        }
    }
    return n;
}

// Returns the single match, or null. A signature that matches more than once
// is REFUSED rather than guessed at: a second match means the signature no
// longer identifies what it was written for, and taking the first would hand
// back an address in unrelated code.
static unsigned char* ScanUnique(const char* sig, const char* what) {
    unsigned char* text = nullptr; size_t size = 0;
    if (!TextSection(g_base, &text, &size)) {
        if (Log) Log("first person: no .text section - %s not scanned", what);
        return nullptr;
    }
    unsigned char pat[64]; bool mask[64];
    int n = ParseSig(sig, pat, mask, 64);
    if (n <= 0) return nullptr;

    unsigned char* found = nullptr;
    int hits = 0;
    __try {
        for (size_t i = 0; i + (size_t)n <= size; i++) {
            unsigned char* at = text + i;
            int k = 0;
            for (; k < n; k++) if (mask[k] && at[k] != pat[k]) break;
            if (k == n) {
                hits++;
                if (!found) found = at;
                if (hits > 1) break;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (Log) Log("first person: faulted scanning for %s", what);
        return nullptr;
    }
    if (hits != 1) {
        if (Log) Log("first person: %s matched %d times - REFUSED", what, hits);
        return nullptr;
    }
    if (Log) Log("first person: %s at exe+0x%llX", what,
                 (unsigned long long)(found - (unsigned char*)g_base));
    return found;
}

// --- where the facing really is ---------------------------------------------
//
// The first two builds hooked PlayerTurnCtrl slots 10 and 11 because they are
// the only two functions that write [turnstate+0xB0]. Measured in the game,
// they were entered ZERO times in a whole session while slot 4 was entered
// 4198 times, and the object slot 4 works on reads as all zeros at +0xB0. The
// class does not have one layout: slot 4 reaches its state through [self+0x08]
// and slots 10 and 11 through [self+0x30], which on the live player is NULL.
//
// What the probe DID find was a heading at +0x680 of the character that held
// still while standing and swung through the full circle while moving. Tracing
// that field in the executable gives the whole mechanism:
//
//   exe+0x31C9B0   SetFacing(character, const float* dir, int priority)
//       if (priority < [character+0x668]) return;      // a priority gate
//       [character+0x668] = priority;
//       [character+0x680] = *dir;                       // the facing, 16 bytes
//       [character+0x4C0] |= 0x200000;                  // "it changed"
//
//   exe+0x3851D0   PlayerMovementCtrl vtable slot 18, one of its 11 callers:
//       rcx = [[self+0x10] + 0xB8]                      // the turn state
//       if (([[self+0x10]+0xC0] +0x2F) & 6) == 6 and [rcx+0x9F] != 3:
//           SetFacing(character, &[rcx+0xB0], 0)        // <- +0xB0 IS the
//                                                       //    desired facing
//
// So +0xB0 was the right field all along and the route to it was wrong: it is
// [self+0x10], not +0x08 or +0x30. And there is a better seam than any of
// them. SetFacing is the ONE place the facing is committed, it is reached by
// all eleven callers, and it takes the direction as a plain pointer argument.
// Hooking it means the direction can be replaced whoever asked for it and
// whatever state the character is in - and the priority gate the engine uses
// to let some requests override others is available to us on the same terms.
//
// Its 38 bytes contain no relative operands at all, so the signature is
// position independent and needs no wildcards.

static const size_t OFF_OWNER_IN_TURNCTRL   = 0x30;
static const size_t OFF_TURNSTATE_IN_OWNER  = 0xB8;
static const size_t OFF_FACING_IN_TURNSTATE = 0xB0;
static const size_t OFF_TURNMODE_A          = 0x9F;
static const size_t OFF_TURNMODE_B          = 0xA0;
static const size_t OFF_TURNRATE            = 0xA4;
static const size_t OFF_MODEFLAG            = 0xC0;

// SetFacing(character, const float dir[4], int priority)
typedef void (*SetFacingFn)(void* character, const float* dir, int priority);

static unsigned char* g_setFacing = nullptr;   // the engine's own function
static unsigned char  g_setFacingOrig[16];     // the bytes we overwrite
static bool           g_setFacingSaved = false;

// What the engine's SetFacing does, reproduced exactly.
//
// The function is 38 bytes and its second instruction is a SHORT JUMP to its
// own tail, so the first 14 bytes cannot be relocated into a trampoline
// without rewriting that branch. Rather than build a decoder for one function
// whose whole body is already known, the four things it does are simply done
// here. This is not a guess at its behavior: it is the disassembly, written
// out, with every offset taken from the bytes.
static void CallOriginalSetFacing(void* character, const float* dir, int priority) {
    __try {
        unsigned char* c = (unsigned char*)character;
        int* gate = (int*)(c + 0x668);
        if (priority < *gate) return;          // cmp r8d,[rcx+0x668] / jl
        *gate = priority;                      // mov [rcx+0x668], r8d
        memcpy(c + 0x680, dir, 16);            // movdqa [rcx+0x680], xmm0
        *(unsigned long long*)(c + 0x4C0) |= 0x200000ull;   // the changed bit
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// How many times the engine asked to set a facing, and how many we replaced.
static volatile LONG g_setCalls = 0;
static volatile LONG g_setOverridden = 0;
// The last direction the engine itself wanted, kept for the log so the mod's
// effect can be compared against what the game would have done.
static volatile LONG g_lastEngineYawMilli = 0;

// Which character is the player.
//
// SetFacing is not the player's function - it is EVERY character's, and all
// eleven of its callers reach it for enemies too. Overriding it without this
// test would turn every hollow in the level to face the player's camera. The
// player is identified through the game singleton, whose player field the
// DS1-in-DS2 work already established as [[exe+0x16148F0] + 0xD0].
//
// The pointer is re-read every time rather than cached: the engine destroys
// and rebuilds the player across a level change, and a cached one would go
// stale exactly when a mod is most likely to be blamed for the crash.
static const uintptr_t RVA_GAME_SINGLETON = 0x16148F0;
static const size_t    OFF_PLAYER_IN_SINGLETON = 0xD0;

// The player object, or null. Re-read every time: the engine destroys and
// rebuilds the player across a level change.
static void* PlayerObject() {
    __try {
        void* singleton = *(void**)(g_base + RVA_GAME_SINGLETON);
        if (!singleton) return nullptr;
        return *(void**)((unsigned char*)singleton + OFF_PLAYER_IN_SINGLETON);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

// Which pointer SetFacing is handed for the player is NOT assumed any more.
//
// The first attempt accepted the player object or [player+0xB8] and rejected
// all 895 calls in a session, so neither is what arrives. Rather than guess a
// third relationship, the player object is SEARCHED for: every pointer-aligned
// field in the first 0x400 bytes of the incoming character is compared against
// the player, and the offset that matches is remembered and reported. If the
// character IS the player by some other route, that shows up as offset -1.
//
// This is the same discipline that found the facing: look for the thing by a
// property it must have, instead of at an address it was assumed to live at.
static volatile LONG g_playerLinkOffset = -2;   // -2 unknown, -1 identity, else offset

static bool IsPlayer(void* character) {
    void* player = PlayerObject();
    if (!player || !character) return false;
    __try {
        // The known route first. SetFacing's first argument is NOT a character
        // at all - slot 18 loads rcx = [[self+0x10]+0xB8] and passes THAT, so
        // the argument is the turn state, whose +0x680 is the facing the probe
        // watched move. The player object reaches its own turn state by the
        // same +0xB8 field that every other owner uses.
        if (character == *(void**)((unsigned char*)player + 0xB8)) {
            InterlockedExchange(&g_playerLinkOffset, -1);
            return true;
        }
        if (character == player) {
            InterlockedExchange(&g_playerLinkOffset, -1);
            return true;
        }
        LONG known = InterlockedCompareExchange(&g_playerLinkOffset, 0, 0);
        // A forward link already found: one comparison per call.
        if (known >= 0)
            return *(void**)((unsigned char*)character + known) == player;
        // A reverse link already found: the player points AT its character.
        if (known <= -100)
            return *(void**)((unsigned char*)player + (-known - 100)) == character;
        // Not yet known. Look for a field of the character that points at the
        // player object...
        for (size_t off = 0; off < 0x400; off += sizeof(void*)) {
            if (*(void**)((unsigned char*)character + off) == player) {
                InterlockedExchange(&g_playerLinkOffset, (LONG)off);
                return true;
            }
        }
        // ...or a field of the player that points at this character.
        for (size_t off = 0; off < 0x400; off += sizeof(void*)) {
            if (*(void**)((unsigned char*)player + off) == character) {
                InterlockedExchange(&g_playerLinkOffset, -(LONG)off - 100);
                return true;
            }
        }
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// The detour. Every request to face somewhere passes through here - for every
// character in the level, which is why the player test above gates it.
//
// Only x and z are replaced. y and w are passed through from whatever the
// caller supplied: what they carry has not been measured, and a field whose
// meaning is unknown is not ours to invent.
static void DetourSetFacing(void* character, const float* dir, int priority) {
    InterlockedIncrement(&g_setCalls);
    // Which priorities actually occur. Slot 18 passes 0; if a roll passes
    // something else, that is the signal to stand back on - and unlike the
    // stale-field test, it comes straight from the engine.
    if (priority != 0) InterlockedExchange(&g_lastPriority, priority);

    float use[4] = { 0, 0, 0, 0 };
    bool replaced = false;
    bool mine = false;
    __try {
        memcpy(use, dir, sizeof(use));
        // The survey hook resolves the player's character every frame through
        // the owner test, so the authoritative answer is already in hand. The
        // old IsPlayer searched for a link to the player OBJECT and rejected
        // all 550 calls in a session, because the argument is the CHARACTER,
        // which the player object reaches through +0xB8.
        void* known = g_surveyObject;
        mine = (known && character == known) || IsPlayer(character);
        if (mine)
            InterlockedExchange(&g_lastEngineYawMilli,
                                (LONG)(atan2f(use[0], use[2]) * 1000.0f));
        if (false && mine && g_enabled &&
            InterlockedCompareExchange((volatile LONG*)&g_cameraYawValid, 0, 0)) {
            float yaw = g_cameraYaw;
            use[0] = sinf(yaw);
            use[2] = cosf(yaw);
            replaced = true;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return; }

    if (replaced) InterlockedIncrement(&g_setOverridden);
    // Only the player's object is kept for the probe, so the report describes
    // the character this feature steers and not whichever hollow last turned.
    if (mine) g_turnState = character;
    CallOriginalSetFacing(character, use, priority);
}

// How often each slot has actually been entered. Without these, "no turn state
// yet" cannot distinguish a hook that was never installed from one that was
// installed and never called - two different bugs with the same symptom.
// --- installing it ----------------------------------------------------------
//
// A plain absolute jump over the first 14 bytes. There is no trampoline and
// none is needed: the whole of the original is reproduced in
// CallOriginalSetFacing above, so nothing has to be relocated. That matters
// here because the second instruction is a short jump to the function's own
// tail, which a naive trampoline would carry off to the wrong address - the
// exact class of bug that makes hand-rolled hooks write to 0.

static const char* SIG_SET_FACING =
    "44 3B 81 68 06 00 00 7C 1D 44 89 81 68 06 00 00 0F 28 02 66 0F 7F 81 "
    "80 06 00 00 48 81 89 C0 04 00 00 00 00 20 00";

// --- counting the candidates ------------------------------------------------
//
// SetFacing was chosen because it has eleven direct callers while the rival
// had none. Measured in the game, SetFacing ran ZERO times in a whole session
// and the rival ran 4198 times. The control settles what that means: slot 4,
// PROVEN to run 4198 times, and slot 10, proven to run zero, have the SAME
// reference profile - no direct calls, one pointer reference each. So in this
// binary a reference count says nothing about whether code executes.
//
// The only instrument that has produced a fact here is a counter in the
// running game, so every remaining candidate is counted AT ONCE rather than
// hooked one per session. Each entry is a function that writes or commits a
// facing somewhere; whichever the game actually enters is the seam, and the
// ranking arrives in a single run.
struct Candidate {
    const char*    what;
    const char*    sig;
    unsigned char* at;
    unsigned char  saved[16];
    bool           hooked;
    volatile LONG  calls;
};

// These are counters, not overrides, so they take the safest possible form: a
// breakpoint-free hook that RESTORES the original bytes the first time it
// fires and then jumps back to the function's own entry. It records that the
// function is live and immediately gets out of the way, so it cannot corrupt
// state no matter what the function does or which thread runs it - and it
// costs nothing after the first hit.
//
// The restore is done with an interlocked flag so that two threads entering
// the same function at once cannot both write the bytes back.
static void CountAndRestore(int which);

static Candidate g_cands[] = {
    // PlayerTurnCtrl slot 4: the control. Known to run 4198 times in a
    // session, so if this does NOT count, the counting itself is broken.
    { "turnctrl update (control)",
      "48 8B C4 48 89 58 10 48 89 70 18 48 89 78 20 55 41 54 41 55 41 56 41 57 "
      "48 8D 68 A1", nullptr, {0}, false, 0 },
    // The one writer of the facing field that is not SetFacing: the object
    // initializer. If THIS is what runs, the facing is being set wholesale
    // rather than through the setter.
    // The function that contains the wholesale facing initializer. The
    // initializer itself is 0x362 bytes inside it, so the ENTRY is counted -
    // a patch lands on a function entry or it does not land at all.
    // The function containing the wholesale facing initializer. That store is
    // 0x362 bytes inside it, so the ENTRY is counted - a patch lands on a
    // function entry or it does not land at all. Its first 16 bytes are a
    // stock prologue matching 326 places and its first 20 match 123, so the
    // signature runs to 24.
    { "character init (exe+0x31BCF0)",
      "48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 48 83 EC 20 33 ED BB 01",
      nullptr, {0}, false, 0 },
    // PlayerMovementCtrl slot 18, the caller that reads [turnstate+0xB0] and
    // hands it to SetFacing. It is the only one of the eleven with a vtable
    // reference, so it is the likeliest of them to be live.
    { "movementctrl slot18",
      "48 83 EC 48 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 30 48 8B 41 10",
      nullptr, {0}, false, 0 },
};
static const int CAND_COUNT = (int)(sizeof(g_cands) / sizeof(g_cands[0]));

// --- the turn survey --------------------------------------------------------
//
// Five attempts to name the per-frame facing writer by reading the executable
// all failed, and each cost a play session. So it is measured instead, from
// the ONE function proven to run on the player's own per-frame path:
// PlayerTurnCtrl slot 4, entered 4198 times in a session.
//
//     slot4(PlayerTurnCtrl* self, float dt)
//         owner = [self+0x08]
//         state = [owner+0xB8]      <- the object it works on, every frame
//
// The survey snapshots that object each frame and reports the offsets whose
// values MOVED, as angles where they look like angles. Turning on the spot and
// then standing still separates the heading from everything that merely looks
// like one - the same discipline that found the camera basis vector, which is
// the one measurement in this whole effort that has held up.
//
// It reports OFFSETS IN A NAMED OBJECT, never a bare offset: "+0x680" meant
// nothing useful because 41 unrelated classes have a field there. What makes a
// finding here real is that the object is the one slot 4 holds.

static void* g_turnSelf = nullptr;         // the PlayerTurnCtrl slot 4 was given
static void* volatile g_probeOwner = nullptr;   // the player's character, for the jerk probe
static volatile LONG g_slot4Calls = 0;

static bool WriteCodeBytes(void* at, const void* bytes, size_t n);

// Called from the slot 4 stub, once per frame, with the PlayerTurnCtrl the
// engine is updating. It only records pointers - the reading and reporting is
// done later on the mod's own thread, so nothing slow happens on the game
// thread and a fault in the survey cannot take the frame down with it.
// The offset, WITHIN the object slot 4 holds, of the heading the survey has
// identified. -1 until it is known. Once it is known this same hook WRITES it
// every frame, so the run that finds the field is also the run that steers -
// there is no separate build to wait for, which matters because every wrong
// guess so far has cost a whole play session.
static volatile LONG g_headingOffset = -1;
static volatile LONG g_headingIsAngle = 0;
static volatile LONG g_bodyYawMilli = 0;
static volatile LONG g_speedMilli = 0;
static volatile LONG g_modeByte = 0;
static volatile LONG g_modeForced = 0;
static volatile LONG g_stepMilli = 0;
// Frames in which the facing was deliberately NOT written because an action
// (a roll, a backstep) owns the direction.
static volatile LONG g_rollFrames = 0;
static volatile LONG g_act1 = 0, g_act2 = 0, g_act3 = 0;
static volatile LONG g_dodgeYawMilli = 0;
static volatile LONG g_dodgeMode = 0;
// The dodge object, captured by the dodge hook. PlayerTurnCtrl cannot reach it.
static void* volatile g_dodgeObject = nullptr;
static volatile LONG g_dodgeBodyMilli = 0;
// Radians added to the camera yaw before it becomes the body facing.
static float g_facingOffset = -1.5707963f;   // -90 degrees
// Fall back to slamming the committed facing if the request route is missing.
static bool  g_slamFacing = true;
// Radians added to the camera yaw for the REQUEST, separately from the slam.
static float g_requestOffset = 0.0f;
static volatile LONG g_reqMilli = 0;
static volatile LONG g_turnModeSeen = 0;
// Whether to force the locked-on movement mode, which is what gives
// backpedalling and side-stepping.
static bool g_strafe = true;
// The player's character object, resolved every frame by the survey hook.
// How many turn updates were the player's, and how many were other creatures.
// If the player count stays zero the owner test is wrong and the log says so,
// instead of silently surveying a hollow for a whole session.
static volatile LONG g_playerFrames = 0;
static volatile LONG g_otherCharacters = 0;
// -2 unknown, -1 the owner IS the player, >=0 the owner is at player+offset.
static volatile LONG g_ownerLink = -2;

// The camera object and the offset of its view basis vector, handed over by
// the configurator. The heading is read HERE, on the game thread, in the same
// frame it is used.
//
// The previous build sampled the camera on the mod's own 50 ms thread and
// passed the result across. Compared against a survey that reported every
// 500 ms, that made the camera look FROZEN - 38 identical samples in a row -
// and every "does this field follow the camera" test was therefore matching
// against a stale constant. The field was never wrong; the sampling was.
static void* volatile g_cameraObject2 = nullptr;
static const size_t CAMERA_BASIS = 0x510;   // the RIGHT vector, row 0
// The camera's transform, laid out as 16-byte rows starting at +0x510:
//     +0x510  right   (x,y,z)      <- the yaw read here needed a -90 degree
//                                     correction, which is exactly what a
//                                     RIGHT vector needs to become a forward
//                                     one: the two facts corroborate.
//     +0x520  up
//     +0x530  forward
//     +0x540  POSITION             <- never seen by the old probe because it
//                                     filtered to |v| <= 7 and a world
//                                     coordinate is far outside that.
static const size_t CAMERA_FORWARD = 0x530;
static const size_t CAMERA_POS     = 0x540;

// How far to push the eye forward along the view direction, in meters. The
// boom cannot be shortened to nothing - a distance of 0 makes the camera
// undriveable, because the engine normalizes by it - so the boom is left at a
// small working length and the camera is then MOVED UP IT, which puts the eye
// where the head is without ever dividing by zero.
static float g_eyePush = 0.0f;

// The action yield. g_actionGap is how far the engine has to move the facing
// away from our value before we treat it as the engine aiming something, and
// g_actionHold is how many frames to stand back for. Both are settings,
// because the right numbers depend on the turn rate and the roll length.
static float g_lastWrote = 0.0f;
static bool  g_hadLastWrite = false;
static int   g_yieldFrames = 0;
// 5 degrees. The override holds the body within a TENTH of a degree of the
// camera - measured, "cam +77.3 | body +77.2" - so five degrees is already an
// enormous disagreement and can only mean the engine has aimed the body
// itself. The old 20 and 60 degree thresholds never fired at all: the facing
// is rewritten every frame, so the engine never gets to move it far enough to
// trip them, and the roll was overwritten before it could be noticed.
static float g_actionGap = 0.087f;
static bool  g_yielding = false;
static int   g_stable = 0;
static float g_prevFacing = 0.0f;
static int   g_actionHold = 40;      // about two thirds of a second

// The camera's heading this instant, or false if it cannot be read.
static bool CameraYawNow(float* out) {
    void* cam = g_cameraObject2;
    if (!cam) return false;
    __try {
        const float* m = (const float*)((const unsigned char*)cam + CAMERA_BASIS);
        float x = m[0], z = m[2];
        if (x != x || z != z) return false;
        float len = x * x + z * z;
        if (len < 0.97f || len > 1.03f) return false;
        *out = atan2f(x, z);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// Scores every candidate pair in the object slot 4 holds, once per frame.
//
// A heading is a unit pair (x, z) whose angle changes SMOOTHLY: between two
// frames a turning body moves a few degrees, never a hundred, and never zero
// forever. Three facts are required of a winner:
//   - unit length on every frame seen (a direction, not a position)
//   - it actually moves (a constant cannot be a facing)
//   - each step is small (continuity - it is a body, not a random number)
// and it must satisfy them over hundreds of frames, so noise cannot win.
static const size_t HEAD_SCAN = 0x800;
static float  g_headPrev[HEAD_SCAN / 4];
// The lowest and highest value each candidate has ever shown. Continuity alone
// picked +0x2F8, a value that oscillates over 20 degrees - the SMOOTHEST thing
// in the object and therefore the winner of a smoothness contest, but a lean or
// a sway, not a facing. A heading must also RANGE over the circle, so the
// extremes are tracked and a candidate that never leaves a narrow band is
// refused no matter how smooth it is.
static float  g_headMin[HEAD_SCAN / 4];
static float  g_headMax[HEAD_SCAN / 4];
static int    g_headScore[HEAD_SCAN / 4];
static bool   g_headHave = false;
static int    g_headFrames = 0;

// The facing on the PLAYER's turn object is NOT a unit vector.
//
// Measured on the player's own object (run 10, once the owner gate was in
// place): there is not a single unit-length float pair anywhere in it. The
// earlier unit-pair candidates all belonged to other creatures. What IS there
// are values spanning roughly -2pi..+2pi - angles in radians.
//
// So both forms are tested, per frame, by the same property: a facing turns
// CONTINUOUSLY. It moves a little each frame, it does not sit still forever,
// and it never jumps. A candidate scores when its step is small and non-zero,
// and is reset when it jumps. Only a real heading survives hundreds of frames.
//
// Two shapes are scored side by side and the better one wins, so a wrong guess
// about the storage format cannot cost another session.
static void FindHeading(void* obj, float camYaw) {
    (void)camYaw;
    static float now[HEAD_SCAN / 4];
    __try { memcpy(now, obj, HEAD_SCAN); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return; }
    if (!g_headHave) {
        memcpy(g_headPrev, now, sizeof(now));
        for (size_t k = 0; k < HEAD_SCAN / 4; k++) { g_headMin[k] = now[k]; g_headMax[k] = now[k]; }
        g_headHave = true;
        return;
    }
    for (size_t k = 0; k < HEAD_SCAN / 4; k++) {
        float v = now[k];
        if (v != v) continue;
        if (v < g_headMin[k]) g_headMin[k] = v;
        if (v > g_headMax[k]) g_headMax[k] = v;
    }
    g_headFrames++;
    int bestOff = -1, bestScore = 0; bool bestIsAngle = false;

    for (size_t i = 0; i + 2 < HEAD_SCAN / 4; i++) {
        float v = now[i], pv = g_headPrev[i];
        if (v != v || pv != pv) { g_headScore[i] = 0; continue; }

        // Shape A: an angle in radians.
        //
        // A heading WRAPS at +/-pi, so it never leaves that band. Measured on
        // the player's object, +0x6A0 and +0x6A8 spend a third of their
        // samples beyond pi (up to 6.14) - they are angular velocities or
        // unwrapped accumulators, not facings, and a band of +/-6.3 let them
        // in. The band is the wrap range, nothing wider.
        bool angleOk = (v >= -3.2f && v <= 3.2f) && (pv >= -3.2f && pv <= 3.2f);
        float step = 1e9f;
        if (angleOk) {
            float d = v - pv;
            while (d >  3.14159265f) d -= 6.28318531f;
            while (d < -3.14159265f) d += 6.28318531f;
            step = d < 0 ? -d : d;
        }
        // Shape B: a unit pair (x, z) two floats apart.
        float x = now[i], z = now[i + 2], px = g_headPrev[i], pz = g_headPrev[i + 2];
        float len = x * x + z * z, plen = px * px + pz * pz;
        bool pairOk = (z == z) && (pz == pz) &&
                      len > 0.98f && len < 1.02f && plen > 0.98f && plen < 1.02f;
        float pstep = 1e9f;
        if (pairOk) {
            float d = atan2f(x, z) - atan2f(px, pz);
            while (d >  3.14159265f) d -= 6.28318531f;
            while (d < -3.14159265f) d += 6.28318531f;
            pstep = d < 0 ? -d : d;
        }

        bool asAngle = (pstep > 1.0f) || (angleOk && step <= pstep);
        float use = asAngle ? step : pstep;
        if (use > 1e8f) { g_headScore[i] = 0; continue; }

        if (use > 0.0005f && use < 0.20f) {
            g_headScore[i]++;
            // A facing sweeps. Anything that has never covered at least a
            // quarter turn is a lean, a sway or a blend weight, however
            // smoothly it moves. For a vector the components themselves swing
            // between -1 and 1, so the same span test applies to both shapes.
            float span = g_headMax[i] - g_headMin[i];
            if (span < 1.5f) { if (g_headScore[i] > 3) g_headScore[i] = 3; }
            if (g_headScore[i] > bestScore) {
                bestScore = g_headScore[i]; bestOff = (int)(i * 4); bestIsAngle = asAngle;
            }
        } else if (use >= 0.20f) {
            g_headScore[i] = 0;
        }
    }
    memcpy(g_headPrev, now, sizeof(now));

    // 180 smooth frames is about three seconds of turning at 60fps. Long
    // enough that noise cannot win, short enough to lock early in a session -
    // the last build locked on the SECOND TO LAST tick and so never wrote a
    // single frame, which looked exactly like the feature not working.
    if (bestOff >= 0 && bestScore >= 180) {
        InterlockedExchange(&g_headingIsAngle, bestIsAngle ? 1 : 0);
        InterlockedExchange(&g_headingOffset, bestOff);
        if (Log) Log("survey: the player's heading is at +0x%03X as %s "
                     "(%d smooth frames of %d) - STEERING NOW",
                     bestOff, bestIsAngle ? "an ANGLE" : "a VECTOR",
                     bestScore, g_headFrames);
    }
}

// --- strafing --------------------------------------------------------------
//
// The byte at character+0x119 is what makes the character strafe: held down it
// gives side-stepping and backing up, but it also makes him genuinely locked
// on to nothing, which sends every roll forward and caps the sprint. Setting
// the animation graph's IsLockOn parameter instead was tried and was worse -
// walking left and right moved him FORWARD, because that parameter picks the
// blend while this byte picks the MOVEMENT.
//
// So it is raised only at the entry of the one function that needs it
// (exe+0x363A20 reads it at exe+0x363A8C to choose the locomotion path) and
// dropped again at the dodge, which must not see it.
static unsigned char* g_locoAt = nullptr;
static unsigned char  g_locoSaved[16];
static bool           g_locoHooked = false;
static volatile LONG  g_strafeSets = 0;

static void NoteLocomotion(void* self) {
    // The turn hook owns obj+0x119 now: one owner per field.
    (void)self;
    if (self) return;
    if (!g_strafe || g_yielding) return;
    __try {
        // Measured: requiring the locomotion call's own character to equal
        // the turn survey's left the counter at "forced 0" for a whole
        // session - the two do not resolve to the same object. Only the
        // PLAYER'S byte is ever written, so it is safe to write it whenever
        // any locomotion runs; the player's own call then sees it set.
        void* chr = (void*)g_surveyObject;
        if (!chr) return;
        unsigned char* mode = (unsigned char*)chr + 0x119;
        if (*mode == 0) { *mode = 1; InterlockedIncrement(&g_strafeSets); }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// --- hiding the head, and the only post-camera hook there is ----------------
//
// ChrAsmModelParts (RTTI, vtable exe+0x10E0FF8) is one equipment part. Its
// vtable slot 4, exe+0x342D20, is the per-frame DRAW, and it is three draw
// calls each guarded by a null test - so a part with null draw pointers is a
// state the engine already handles by drawing nothing.
//
// Hooking that slot solves both problems at once:
//
//   * every part of every character arrives as an argument, so the head part
//     is HANDED to us instead of being searched for. The recursive search that
//     replaced it walked thousands of pointers on the game thread and was the
//     stutter; nothing is searched any more.
//
//   * it runs during RENDERING, which is AFTER the camera update. That is the
//     one place the camera's POSITION can be written and survive: every
//     earlier attempt wrote it from the character update, before the camera
//     recomputed it, so it was overwritten every single frame.
//
// The head is the FIRST part in its array: the parts are contiguous at stride
// 0x548 (from `imul rdx,rdx,0x548` in the loader at exe+0x37829A) and the name
// table at exe+0x10E356C orders them Head, Body, Arm, Leg. So "is this the
// head" is "is the slot before me not a part", which is checked by vtable and
// cannot be fooled.
static const uintptr_t RVA_PARTS_VTABLE = 0x10E0FF8;
static const size_t    PART_STRIDE = 0x548;
static void* volatile  g_headPart = nullptr;
static bool            g_hideHead = false;
static void*           g_headSaved[3] = { nullptr, nullptr, nullptr };
static bool            g_headStashed = false;
// How many parts from the head onward to hide. 1 is the helmet alone; 2 also
// takes the head mesh.
static int             g_hideParts = 2;
// Saved draw pointers, per hidden part.
static void*           g_partSaved[8][3];
static bool            g_partStashed[8] = { false, false, false, false,
                                            false, false, false, false };
static const size_t    PART_DRAW[3] = { 0x300, 0x308, 0x310 };
// The part's transform, rebuilt by slot 4 every frame - slot 4 passes
// [part+0x30] and [part+0x90] to the matrix helper at exe+0xBD0F00, so +0x30
// is where the world matrix lives.
static const size_t    PART_XFORM = 0x30;

typedef void (*PartDrawFn)(void* part, void* arg);
static PartDrawFn  g_origPartDraw = nullptr;
static void**      g_partVtable = nullptr;
static volatile LONG g_partDraws = 0;
static volatile LONG g_headSkips = 0;

static bool LooksLikePart(void* p) {
    if (!p) return false;
    __try {
        return *(uintptr_t*)p == (uintptr_t)(g_base + RVA_PARTS_VTABLE);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// Does this part belong to the player? Answered ONCE per part and remembered,
// so the per-frame cost is a pointer compare. The part is scanned for a
// reference to the player's character, which is the object the turn hook
// already resolves every frame.
static void*  g_knownParts[64];
static bool   g_knownMine[64];
static float  g_knownY[64];
static bool   g_knownHasY[64];
static int    g_partsWithY = 0;
static void*  g_drawSaved[64][3];
static bool   g_drawStashed[64];
static bool   g_censusDone = false;
// A character has a head, a chest, arms and legs at the very least, so until
// this many heights are known there is nothing to rank against.
static const int MIN_PARTS_BEFORE_HIDING = 2;
static int    g_knownCount = 0;

// The model a part belongs to. slot 5 (exe+0x342DA0) uses [part+0x10] as an
// object with a vtable, and slot 2 (exe+0x341EE0) uses [part+0x18]; parts of
// one character share them. Grouping on that is what finds ALL of a
// character's parts - the old test looked for a pointer back to the character
// and only 2 parts of 29 carried one, so the helmet and head were never even
// candidates.
static void* PartOwner(void* part) {
    __try { return *(void**)((unsigned char*)part + 0x10); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

static void* volatile g_playerOwner = nullptr;

static bool PartIsPlayers(void* part) {
    for (int i = 0; i < g_knownCount; i++)
        if (g_knownParts[i] == part) return g_knownMine[i];
    bool mine = false;
    void* chr = (void*)g_surveyObject;
    if (chr) {
        __try {
            for (size_t o = 0; o < PART_STRIDE && !mine; o += sizeof(void*)) {
                void* q = *(void**)((unsigned char*)part + o);
                if (!q) continue;
                if (q == chr) { mine = true; break; }
                // one level: the part points at its model, the model at the
                // character.
                __try {
                    for (size_t k = 0; k < 0x200; k += sizeof(void*))
                        if (*(void**)((unsigned char*)q + k) == chr) { mine = true; break; }
                } __except (EXCEPTION_EXECUTE_HANDLER) {}
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    // A part that links to the character names the player's model; from then
    // on every part sharing that model is the player's too.
    if (mine && !g_playerOwner) g_playerOwner = PartOwner(part);
    if (!mine && g_playerOwner && PartOwner(part) == (void*)g_playerOwner)
        mine = true;
    if (g_knownCount < 64) {
        g_knownParts[g_knownCount] = part;
        g_knownMine[g_knownCount] = mine;
        g_knownCount++;
    }
    return mine;
}

// Slide the camera up its own boom, from the draw hook.
//
// The boom cannot be shortened to nothing - the engine normalizes by it and
// the camera stops turning - and a negative length sends it out the far side
// and mirrors the view, which is what swapped up and down. So the boom keeps a
// working length and the camera is MOVED ALONG IT instead, which puts the eye
// where the head is.
//
// This is the same arithmetic an earlier build did and which did nothing at
// all, for one reason: it ran from the character update, BEFORE the camera
// recomputed its transform. Here it runs from the draw, after. The camera's
// transform is 16-byte rows from +0x510 - right, up, forward, position - and
// the forward row is checked for unit length before anything is moved, so a
// wrong guess about the layout cannot send the camera to infinity.
static void CameraToHead() {
    if (g_eyePush <= 0.0f) return;
    __try {
        unsigned char* cam = (unsigned char*)g_cameraObject2;
        if (!cam) return;
        const float* fwd = (const float*)(cam + CAMERA_FORWARD);
        float l = fwd[0] * fwd[0] + fwd[1] * fwd[1] + fwd[2] * fwd[2];
        if (l < 0.9f || l > 1.1f) return;
        float* pos = (float*)(cam + CAMERA_POS);
        pos[0] += fwd[0] * g_eyePush;
        pos[1] += fwd[1] * g_eyePush;
        pos[2] += fwd[2] * g_eyePush;
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

static void HookedPartDraw(void* part, void* arg) {
    InterlockedIncrement(&g_partDraws);

    // The camera is written here because here is after the camera update.
    CameraToHead();

    if (false) {
        void* head = (void*)g_headPart;
        if (!head) {
            // Identify it once: the first part of the player's own array.
            if (!LooksLikePart((unsigned char*)part - PART_STRIDE) &&
                PartIsPlayers(part)) {
                g_headPart = part;
                head = part;
                if (Log) Log("head: the player's head part is %p", part);
            }
        }
        // Hide the TOPMOST parts - the head is whatever sits highest.
        //
        // Ranking by address hid the chest, so allocation order has nothing to
        // do with Head/Body/Arm/Leg. Ranking by HEIGHT cannot be wrong about
        // which part is the head: on a standing character the head is the part
        // with the greatest world Y, whatever order it was allocated in and
        // whatever is worn. The position comes from the part's own transform,
        // read after the engine has updated it this frame.
        bool hideThis = false;
        if (part && PartIsPlayers(part)) {
            // Put any pointers we nulled last frame back, so the engine's own
            // update sees an ordinary part and places it correctly.
            __try {
                for (int i = 0; i < g_knownCount; i++)
                    if (g_knownParts[i] == part && g_drawStashed[i]) {
                        unsigned char* h = (unsigned char*)part;
                        for (int k = 0; k < 3; k++)
                            *(void**)(h + PART_DRAW[k]) = g_drawSaved[i][k];
                        break;
                    }
            } __except (EXCEPTION_EXECUTE_HANDLER) {}

            if (g_origPartDraw) g_origPartDraw(part, arg);
            // Rank by DRAW ORDER, not by height and not by address.
            //
            // Measured: every player part reported y = 10.00 from part+0x30,
            // so that offset is not a world matrix and ranking by it was
            // sorting a constant. Address order hid the chest. What DID work
            // was hiding the first part encountered - that turned out to be
            // the helmet - so the order the engine draws them in is the one
            // ordering with evidence behind it. First is the helmet, and the
            // head is the next one along.
            int rank = 0;
            for (int i = 0; i < g_knownCount; i++) {
                if (!g_knownMine[i]) continue;
                if (g_knownParts[i] == part) break;
                rank++;
            }
            hideThis = (rank < g_hideParts);

            if (!g_censusDone && g_knownCount > 8) {
                g_censusDone = true;
                if (Log) {
                    char line[900]; int used = 0, n = 0;
                    for (int i = 0; i < g_knownCount && n < 12; i++) {
                        if (!g_knownMine[i]) continue;
                        int k = _snprintf_s(line + used, sizeof(line) - used,
                                _TRUNCATE, "%s#%d=%p", used ? " " : "", n,
                                g_knownParts[i]);
                        if (k <= 0) break;
                        used += k; n++;
                    }
                    Log("head census: %d of %d parts are the player's, in draw "
                        "order | %s", n, g_knownCount, line);
                }
            }
            if (!hideThis) { InterlockedIncrement(&g_partDraws); return; }
        }
        if (hideThis) {
            // Restore, update, null. This is the sequence that WORKED -
            // the helmet vanished with it, and only the helmet because the
            // part selection was wrong, not because the hiding was.
            //
            // Nulling the three draw pointers and skipping the update froze
            // the helmet in mid-air (slot 4 is what places the part). NaN in
            // the transform took the whole body permanently. Zeroing the 3x3
            // hid nothing. Putting the pointers back, letting the engine
            // update the part exactly as it would, then nulling them again is
            // the one thing that both positioned it correctly and stopped it
            // drawing.
            __try {
                unsigned char* h = (unsigned char*)part;
                int slot = -1;
                for (int i = 0; i < g_knownCount; i++)
                    if (g_knownParts[i] == part) { slot = i; break; }
                if (slot >= 0 && slot < 64) {
                    if (g_drawStashed[slot])
                        for (int i = 0; i < 3; i++)
                            *(void**)(h + PART_DRAW[i]) = g_drawSaved[slot][i];
                    else {
                        for (int i = 0; i < 3; i++)
                            g_drawSaved[slot][i] = *(void**)(h + PART_DRAW[i]);
                        g_drawStashed[slot] = true;
                    }
                    for (int i = 0; i < 3; i++) *(void**)(h + PART_DRAW[i]) = nullptr;
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
            InterlockedIncrement(&g_headSkips);
            return;
        }
    }
    if (g_origPartDraw) g_origPartDraw(part, arg);
}

static bool WritePtr(void** slot, void* value) {
    DWORD old;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old)) return false;
    bool ok = false;
    __try { *slot = value; ok = (*slot == value); }
    __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
    DWORD ignored;
    VirtualProtect(slot, sizeof(void*), old, &ignored);
    return ok;
}

static void InstallPartDrawHook() {
    if (g_origPartDraw) return;
    g_partVtable = (void**)(g_base + RVA_PARTS_VTABLE);
    __try {
        g_origPartDraw = (PartDrawFn)g_partVtable[4];
        // The slot must hold the draw we decoded, or this is not the vtable
        // we think it is and nothing is patched.
        if ((uintptr_t)g_origPartDraw != (uintptr_t)(g_base + 0x342D20)) {
            if (Log) Log("head: part vtable slot 4 is %p, expected exe+0x342D20 "
                         "- NOT hooked", (void*)g_origPartDraw);
            g_origPartDraw = nullptr;
            return;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { g_origPartDraw = nullptr; return; }
    if (WritePtr(&g_partVtable[4], (void*)&HookedPartDraw)) {
        if (Log) Log("head: model part draw hooked");
    } else {
        g_origPartDraw = nullptr;
    }
}

static void RemovePartDrawHook() {
    if (!g_origPartDraw || !g_partVtable) return;
    WritePtr(&g_partVtable[4], (void*)g_origPartDraw);
    g_origPartDraw = nullptr;
}

static void ApplyHeadHide();   // defined below; called from the turn hook

// --- the roll hand-off, the smooth return, and the head camera --------------

// Set by the dodge hook the instant a roll or backstep picks its direction,
// cleared once the game has closed and reopened the free-movement flag (the
// roll ran and ended). The timeout only matters if the flag never closes.
static volatile LONG     g_dodgeLatch = 0;
static volatile LONGLONG g_dodgeAtMs = 0;
static volatile bool     g_sawBusy = false;
static const ULONGLONG   DODGE_LATCH_MAX_MS = 1200;

// The facing we are holding, and whether it has caught up with the camera.
static bool  g_steering = false;
// Roll trace: frames left to log after a roll starts, and its number.
static int   g_traceFrames = 0;
static int   g_traceRoll = 0;
static ULONGLONG g_handsOffAt = 0;
static bool  g_caughtUp = false;
static float g_steerYaw = 0.0f;
static float g_prevCamYaw = 0.0f;
static float g_liveOffset = 0.0f;
static const float RETURN_EASE = 14.0f;       // 1/s
static const float BODY_FOLLOW = 9.0f;        // 1/s, the body following the view while moving
static const float BODY_TURN_IN_PLACE = 7.0f; // 1/s, turning to face the view while standing
static const float BODY_PLANT = 0.87f;        // rad (50 deg): standing, the feet stay put until this
static const float BODY_MAX_LAG = 1.4f;       // rad (80 deg): never further behind the view than this
static bool  g_bodyTurning = false;
static const float RETURN_MIN_RATE = 3.0f;    // rad/s
static LARGE_INTEGER g_qpcFreq = {}, g_qpcPrev = {};

static volatile LONG g_freeFrames = 0, g_busyFrames = 0;
static volatile float g_facingJitterMax = 0.0f;
static volatile float g_turnFightMax = 0.0f;
static float g_prevLiveYaw = 0.0f, g_prevAskYaw = 0.0f, g_prevPrevAskYaw = 0.0f;
static bool  g_haveTurnPrev = false;
static volatile LONG g_rollsSeen = 0, g_latchTimeouts = 0;
static volatile LONG g_liveOffsetMilli = 0;

static float WrapAngle(float a) {
    while (a >  3.14159265f) a -= 6.28318531f;
    while (a < -3.14159265f) a += 6.28318531f;
    return a;
}

// The same test the engine's own turn update makes before it lets the stick
// turn the body (exe+0x38A525..0x38A55A), plus "not locked on".
static bool EngineAllowsTurning(void* owner, void* obj) {
    __try {
        const unsigned char* flags = *(const unsigned char**)((const unsigned char*)owner + 0xC0);
        if (!flags) return false;
        if ((flags[0x24] & 2) == 0) return false;
        if (*(const int*)((const unsigned char*)obj + 0x564) != 0) return false;
        if (*(const int*)((const unsigned char*)obj + 0x58C) != 0) return false;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// The body's LIVE facing, from the character's own getter - virtual slot
// 0x240, which the turn update calls on the same object to compare the stick
// against where he points (exe+0x38A63B). obj+0x680 is only an input and
// reads back stale, so it cannot say where a roll left him.
typedef float* (*FacingGetterFn)(void* self, float* out);
static bool LiveFacingYaw(void* owner, float* yawOut) {
    __declspec(align(16)) float buf[8] = { 0 };
    __try {
        void** vt = *(void***)owner;
        if (!vt) return false;
        FacingGetterFn fn = (FacingGetterFn)vt[0x240 / sizeof(void*)];
        if (!fn) return false;
        const float* r = fn(owner, buf);
        if (!r) return false;
        float x = r[0], z = r[2];
        if (x != x || z != z) return false;
        float len = x * x + z * z;
        if (len < 0.9f || len > 1.1f) return false;
        *yawOut = atan2f(x, z);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// THE HEAD CAMERA.
//
// PlayerLookAtCtrl (vtable exe+0x10E6078) is the game's own head look-at.
// Its eye-point function, exe+0x398870, takes the model's current pose and
// returns the point between the eyes from the HEAD BONE (index [lookAt+0x60]),
// in model space: the bone's model transform applied to a small offset. Its y
// is the height of the eyes above his feet, this frame, whatever he is doing -
// standing, walking, crouched in a roll.
//
// The camera is still the game's camera: it pivots around his position plus
// Height (cam+0xD40), so driving Height from the head bone every frame puts
// the pivot at his eyes and lets it bob, dip and rise with the animation.
// This hook is the only writer of Height while it is live; the configurator
// thread stands back (HeadCameraLive).
typedef void* (*EyePointFn)(void* lookAt, float* out);
static unsigned char* g_eyeFn = nullptr;
static const uintptr_t RVA_LOOKAT_VTABLE = 0x10E6078;
static const size_t    OFF_CAMERA_HEIGHT = 0xD40;
// THE PIVOT OFFSET. The camera orbits a point given in the CHARACTER'S OWN
// FRAME: exe+0x49D1AC builds cam+0x710 = (param+0x0C, param+0x10, param+0x14, 1)
// from the camera parameter block, and exe+0x49B8E5 multiplies it by his world
// matrix to get the pivot. The block is the one this mod has always written:
// param+0x10 is Height at cam+0xD40, so param+0x0C (cam+0xD3C) is sideways and
// param+0x14 (cam+0xD44) is FORWARD. Model +Z is forward - the head bone's z
// grows as he leans into a run or a roll (measured, +0.1 to +0.66).
static const size_t    OFF_CAMERA_SIDE    = 0xD3C;
static const size_t    OFF_CAMERA_FORWARD = 0xD44;
// How far in front of the head bone's center the eye sits, in meters.
// FIXED, not taken from the head bone. The head's side and forward position
// come from PlayerLookAtCtrl - the game's own head IK, which turns the head
// toward where the CAMERA looks - so moving the camera with them is a
// feedback loop: camera moves, head follows, camera moves again. That was the
// constant jerk, even standing still. The height stays on the bone.
// Measured from the head bone, not from his feet: the boom is 0.10 (see
// dllmain), so 0.24 puts the eye 14 cm in front of the head's center. 0.18
// (8 cm) still showed the inside of his collar; 0.30 (20 cm) was too far.
static float  g_eyeForward = 0.24f;
// From the head bone's center to his eyes, meters, along his head's forward.
static const float EYE_AHEAD = 0.10f;
static const float HEAD_FILTER = 10.0f;   // 1/s
static float g_headF[3] = { 0, 0, 0 };
static bool  g_headHaveF = false;
static float  g_eyeSide = 0.0f, g_eyeAhead = 0.0f;
static float  g_savedSide = 0.0f, g_savedAhead = 0.0f;
static bool   g_offsetSaved = false;
// Set while first person drives the pivot offset; read by the pivot stub.
static volatile unsigned char g_pivotFromBody = 0;
static bool  g_pivHaveS = false, g_pivHavePrev = false;
static bool  g_trkHave = false;
// The eye's forward step in WORLD space, (x, 0, z, 0): the view heading times
// the forward distance. Added to the pivot inside the camera update, so the
// eye is always in front of where he LOOKS, whatever his body is doing.
__declspec(align(16)) static float g_eyeVec[4] = { 0, 0, 0, 0 };
// The head bone's side (x) and forward (z) offset from his feet, in his own
// model space, this frame. The camera stub turns them into world space with
// his body matrix, so the eye goes where his head goes - leaning into a run,
// ducking into a roll - instead of staying above his feet while his body runs
// ahead into the view.
static volatile float g_eyeModelX = 0.0f, g_eyeModelZ = 0.0f;
static float g_eyeLean = 0.0f;
static bool  g_eyeLeanHave = false;
static const float EYE_LEAN_FOLLOW = 6.0f;   // 1/s: a sprint lean arrives in ~0.15 s
static bool   g_headCamera = false;
static float  g_headBias = 0.0f;
static float  g_eyeHeight = 0.0f;
static bool   g_eyeHave = false;
// How fast the eye height follows the head bone, 1/s: about a tenth of a
// second, which keeps a roll's dip and drops the walk cycle's bob.
static const float EYE_FOLLOW = 9.0f;
static void*  g_lookAtOwner = nullptr;   // the character the cached lookAt belongs to
static void*  g_lookAt = nullptr;
static ULONGLONG g_lookAtNextSearch = 0;
static volatile LONGLONG g_headWriteMs = 0;
static volatile LONG g_eyeXMilli = 0, g_eyeYMilli = 0, g_eyeZMilli = 0;
static volatile LONG g_eyeRejects = 0, g_lookAtSearches = 0;
static volatile LONG g_lookAtWhere = -1;

static bool IsLookAt(void* p) {
    uintptr_t v = (uintptr_t)p;
    if (v < 0x10000 || v > 0x7FFFFFFFFFFFull || (v & 7)) return false;
    __try { return *(uintptr_t*)p == g_base + RVA_LOOKAT_VTABLE; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// Find the character's look-at controller: a pointer in the character (it
// was built into the controller table at +0x190, exe+0x37CC93), or one level
// down. Searched once per character, cached, and re-checked by vtable every
// frame.
static void* FindLookAt(void* owner) {
    if (owner == g_lookAtOwner && g_lookAt && IsLookAt(g_lookAt)) return g_lookAt;
    ULONGLONG now = GetTickCount64();
    if (owner == g_lookAtOwner && now < g_lookAtNextSearch) return nullptr;
    // A search that keeps failing is not repeated forever: the fixed height
    // is the fallback, and a search on the game thread every two seconds
    // would be a hitch every two seconds.
    if (InterlockedCompareExchange(&g_lookAtSearches, 0, 0) >= 8) return nullptr;
    g_lookAtOwner = owner;
    g_lookAt = nullptr;
    g_lookAtNextSearch = now + 2000;
    InterlockedIncrement(&g_lookAtSearches);
    __try {
        void** a = (void**)owner;
        for (size_t i = 0; i < 0x1000 / sizeof(void*); i++) {
            if (IsLookAt(a[i])) {
                g_lookAt = a[i];
                InterlockedExchange(&g_lookAtWhere, (LONG)(i * sizeof(void*)));
                return g_lookAt;
            }
        }
        for (size_t i = 0; i < 0x400 / sizeof(void*); i++) {
            uintptr_t v = (uintptr_t)a[i];
            if (v < 0x10000 || v > 0x7FFFFFFFFFFFull || (v & 7)) continue;
            void** b = (void**)v;
            for (size_t k = 0; k < 0x400 / sizeof(void*); k++) {
                void* q;
                __try { q = b[k]; } __except (EXCEPTION_EXECUTE_HANDLER) { break; }
                if (IsLookAt(q)) {
                    g_lookAt = q;
                    InterlockedExchange(&g_lookAtWhere, (LONG)(0x10000 + i * 0x1000 + k * 8));
                    return g_lookAt;
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return nullptr;
}

// The lock-on mode is ours only while we set it; a real lock-on is the game's.
static bool  g_ownLockMode = false;
static float g_lastB0[4] = { 0, 0, 0, 0 };
static bool  g_haveLastB0 = false;
static float g_buttonHeldFor = 0.0f;
static const float SPRINT_HOLD_S = 0.3f;
static float g_lastPos[3] = { 0, 0, 0 };
static bool  g_havePos = false;
static float g_speed = 0.0f;

// Horizontal speed in m/s: the velocity the camera stub's tracker keeps
// (PivotLookAt), measured on his real position inside the camera update.
// Reading it through the configurator's camera pointer does NOT work - that
// pointer reaches the camera's parameter block, not the camera itself, so
// +0x640/+0x650 there never moved (measured: speed 0.00 all session).
static volatile float g_camSpeed = 0.0f;
static float GroundSpeed(float dt) {
    (void)dt;
    g_speed = g_camSpeed;
    return g_speed;
}
static bool  g_sprintOn = false;
static volatile LONG g_sprintFrames = 0, g_stickFails = 0;

// The engine's own "is this a real lock-on" test (exe+0x38A550..0x38A574):
// mode 2, or mode 1 with a target from [chr+0x3A0] vtable +0x20.
typedef void* (*TargetFn)(void* self);
static bool RealLockOn(void* owner, void* obj) {
    __try {
        unsigned char m = *((const unsigned char*)obj + 0x119);
        if (m == 2) return true;
        if (m != 1) return false;
        void* ctl = *(void**)((unsigned char*)owner + 0x3A0);
        if (!ctl) return false;
        void** vt = *(void***)ctl;
        return ((TargetFn)vt[0x20 / sizeof(void*)])(ctl) != nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

typedef float* (*StickFn)(void* input, float* out, int mode);
static bool StickWorld(void* owner, float* out4) {
    __declspec(align(16)) float buf[8] = { 0 };
    __try {
        void* pad = *(void**)((unsigned char*)owner + 0xE8);
        if (!pad) return false;
        void* input = *(void**)((unsigned char*)pad + 0x18);
        if (!input) return false;
        void** vt = *(void***)input;
        const float* r = ((StickFn)vt[0x70 / sizeof(void*)])(input, buf, 5);
        if (!r) r = buf;
        for (int k = 0; k < 4; k++) out4[k] = r[k];
        if (out4[0] != out4[0] || out4[2] != out4[2]) return false;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { InterlockedIncrement(&g_stickFails); return false; }
}

// exe+0x365EB0(input, action) - "is this action's button down". Resolved from
// the call the dodge setter itself makes at +0x46, for the log only.
typedef bool (*ActionFn)(void* input, int action);
static ActionFn g_actionHeld = nullptr;

// THE SPRINT BUTTON, as the game itself tracks it.
//
// exe+0x365EB0 - the "is this button down" query - is not plain code: it
// jumps straight into the Steam DRM section. Calling it from here every frame
// is not a read the game expects, and with it in place the sprint flickered
// on for two or four frames at a time (measured) and never held. So it is not
// called any more. PlayerDodgeCtrl (vtable exe+0x10E53E8) runs that query
// itself every frame in its slot 3 (exe+0x328D10) and keeps the answer:
//     +0x10  button down this frame      +0x14  seconds it has been held
// The controller is found the same way as the look-at: a pointer in the
// character whose vtable is PlayerDodgeCtrl's.
static const uintptr_t RVA_DODGE_VTABLE = 0x10E53E8;
static void*     g_dodgeCtl = nullptr;
static void*     g_dodgeCtlOwner = nullptr;
static ULONGLONG g_dodgeCtlNext = 0;
static volatile LONG g_dodgeCtlWhere = -1;

static bool IsDodgeCtl(void* p) {
    uintptr_t v = (uintptr_t)p;
    if (v < 0x10000 || v > 0x7FFFFFFFFFFFull || (v & 7)) return false;
    __try { return *(uintptr_t*)p == g_base + RVA_DODGE_VTABLE; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

static void* FindDodgeCtl(void* owner) {
    if (owner == g_dodgeCtlOwner && g_dodgeCtl && IsDodgeCtl(g_dodgeCtl)) return g_dodgeCtl;
    ULONGLONG now = GetTickCount64();
    if (owner == g_dodgeCtlOwner && now < g_dodgeCtlNext) return nullptr;
    g_dodgeCtlOwner = owner;
    g_dodgeCtl = nullptr;
    g_dodgeCtlNext = now + 2000;
    __try {
        void** a = (void**)owner;
        for (size_t i = 0; i < 0x1000 / sizeof(void*); i++) {
            if (IsDodgeCtl(a[i])) {
                g_dodgeCtl = a[i];
                InterlockedExchange(&g_dodgeCtlWhere, (LONG)(i * sizeof(void*)));
                return g_dodgeCtl;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return nullptr;
}

// Seconds the dodge/sprint button has been held, or -1 when it is up.
static float DodgeButtonHeldFor(void* owner) {
    void* dc = FindDodgeCtl(owner);
    if (!dc) return -1.0f;
    __try {
        if (*((const unsigned char*)dc + 0x10) == 0) return -1.0f;
        return *(const float*)((const unsigned char*)dc + 0x14);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1.0f; }
}

static volatile unsigned char g_forceStrafe = 0;

static void RestorePivotOffset() {
    if (!g_offsetSaved) return;
    void* cam = g_cameraObject2;
    if (cam) {
        __try {
            *(float*)((unsigned char*)cam + OFF_CAMERA_SIDE) = g_savedSide;
            *(float*)((unsigned char*)cam + OFF_CAMERA_FORWARD) = g_savedAhead;
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    g_offsetSaved = false;
    g_pivotFromBody = 0;
    g_pivHaveS = false;
    g_pivHavePrev = false;
    g_trkHave = false;
}

// ONE PIVOT FOR BOTH HALVES OF THE CAMERA.
//
// exe+0x49B8C0 turns the pivot offset into two world points: +0x650 through
// the CHARACTER's matrix, and the look-at +0x660 through the camera's OWN
// frame (+0x610). The camera then sits on the line from +0x660 toward a point
// orbiting +0x650. With the offset at (0, height, 0) the two agree, but a
// forward offset sends them different ways, and with a short boom the line
// between them swings wildly: the left-right shake seen standing still.
// While first person drives the offset, the look-at is taken from the
// character's point instead, so both are the same point in front of his face.
// The 0x45 bytes replaced are relocated as they are (all rbx-relative), and a
// flag chooses between them, so third person is untouched.
static unsigned char* g_pivotAt = nullptr;
static unsigned char  g_pivotSaved[16];
static bool           g_pivotHooked = false;
static const size_t   PIVOT_BLOCK = 0x45;

static void EmitJump(unsigned char*& w, unsigned long long to) {
    *w++ = 0x68; *(unsigned int*)w = (unsigned int)(to & 0xFFFFFFFF); w += 4;
    *w++ = 0xC7; *w++ = 0x44; *w++ = 0x24; *w++ = 0x04;
    *(unsigned int*)w = (unsigned int)(to >> 32); w += 4;
    *w++ = 0xC3;
}

// THE CAMERA ARM. The view direction is the arm from the look-at to an
// orbit point (+0x680), which exe+0x49B9AC drags along by the camera's OWN
// estimate of his motion. Once the look-at is ours (his position + eye step),
// the two ends moved by different amounts every frame, and with a 10 cm boom
// a millimeter of mismatch is a visible twist of the view: the jerk while
// strafing, and the shake at the top and bottom of the pitch range where the
// arm is nearly vertical. While first person drives the look-at, the arm's
// other end and the camera position are carried rigidly with it instead, so
// only the player's own input turns the view.
__declspec(align(16)) static float g_armDelta[4] = { 0, 0, 0, 0 };
static float g_pivS[4] = { 0, 0, 0, 0 };      // look-at this frame
static float g_pivPrev[4] = { 0, 0, 0, 0 };   // look-at the arm was last carried to
static LARGE_INTEGER g_pivQpc = {}, g_pivFreq = {};
// How fast the head's forward/sideways offset is followed, 1/s. The head
// sways with every step of the strafe and backpedal cycles; followed at 20/s
// that sway came straight through as jank. At 5/s the lean into a run or a
// roll still arrives (a fifth of a second) and the step-by-step sway does not.
// His POSITION is not filtered at all, so the view never trails him.
static const float PIVOT_FOLLOW = 5.0f;

static void JerkProbeRaw(unsigned char* cam, float dt);
static void JerkProbeLook(unsigned char* cam, float dt);
static float g_pivOff[3] = { 0, 0, 0 };        // smoothed head + eye offset, world
static float g_trkX[3] = { 0, 0, 0 }, g_trkV[3] = { 0, 0, 0 }, g_trkRawPrev[3] = { 0, 0, 0 };
static volatile float g_judderMax = 0.0f;
// Tracker bandwidth, 1/s. Higher follows faster changes of speed (a stop, a
// start) more tightly; lower takes out more unevenness.
static const float TRACK_RATE = 22.0f;
static float g_camSpeedF = 0.0f;
// CamTail: the head offset as placed this frame, and the heading it used.
static float g_tailW[2] = { 0, 0 };
static float g_tailYaw = 0.0f;
static bool  g_tailOk = false;
static volatile LONG g_tailFixes = 0;
static volatile LONG g_tailCalls = 0, g_tailB1 = 0, g_tailB2 = 0, g_tailB3 = 0, g_tailB4 = 0;
static volatile bool g_bodyLocked = false;

// CAMERA RECORD (first person only; reads the camera's own last look point
// and position, nothing of the character's). Per tick: the largest per-frame
// change in heading and in pitch, how many frames the heading turned AGAINST
// the frame before (a camera fighting the mouse), and the largest per-frame
// jump of the camera position.
static float g_crYawPrev = 0.0f, g_crPitchPrev = 0.0f, g_crYawStepPrev = 0.0f;
static float g_crPos[3] = { 0, 0, 0 };
static bool  g_crHave = false;
static volatile float g_crYawStepMax = 0.0f, g_crPitchStepMax = 0.0f, g_crPosStepMax = 0.0f;
static volatile LONG  g_crReversals = 0, g_crFrames = 0;
static void CamRecord(const float* look, const float* pos, float dt) {
    (void)dt;
    float f[3] = { look[0] - pos[0], look[1] - pos[1], look[2] - pos[2] };
    float h = sqrtf(f[0] * f[0] + f[2] * f[2]);
    if (h < 1e-5f && fabsf(f[1]) < 1e-5f) return;
    float yaw = atan2f(f[0], f[2]);
    float pitch = atan2f(f[1], h);
    if (g_crHave) {
        float ys = WrapAngle(yaw - g_crYawPrev);
        float ps = pitch - g_crPitchPrev;
        if (fabsf(ys) > g_crYawStepMax) g_crYawStepMax = fabsf(ys);
        if (fabsf(ps) > g_crPitchStepMax) g_crPitchStepMax = fabsf(ps);
        if (fabsf(ys) > 0.002f && fabsf(g_crYawStepPrev) > 0.002f && (ys > 0) != (g_crYawStepPrev > 0))
            InterlockedIncrement(&g_crReversals);
        g_crYawStepPrev = ys;
        float dx = pos[0] - g_crPos[0], dy = pos[1] - g_crPos[1], dz = pos[2] - g_crPos[2];
        float st = sqrtf(dx * dx + dy * dy + dz * dz);
        if (st < 2.0f && st > g_crPosStepMax) g_crPosStepMax = st;
        InterlockedIncrement(&g_crFrames);
    }
    g_crYawPrev = yaw; g_crPitchPrev = pitch;
    g_crPos[0] = pos[0]; g_crPos[1] = pos[1]; g_crPos[2] = pos[2];
    g_crHave = true;
}
static const float FP_BOOM = 0.10f;      // must match dllmain's first person distance

static void PivotLookAt(unsigned char* cam) {
    float* p = (float*)(cam + 0x650);
    float dt = 1.0f / 60.0f;
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    if (!g_pivFreq.QuadPart) QueryPerformanceFrequency(&g_pivFreq);
    if (g_pivQpc.QuadPart && g_pivFreq.QuadPart)
        dt = (float)(now.QuadPart - g_pivQpc.QuadPart) / (float)g_pivFreq.QuadPart;
    g_pivQpc = now;
    if (dt < 0.0f) dt = 0.0f;
    if (dt > 0.1f) dt = 0.1f;
    // p is already his eye point in the world: the game built it from the
    // head bone offsets with his body matrix. Nothing is filtered.
    //
    // The camera sits BOOM meters back from its look point along the view,
    // so the look point is moved that far forward along the view to put the
    // camera itself on his eyes. The view direction is taken from last
    // frame's camera: from its position (+0x670) to its look point (+0x660).
    const float* lookPrev = (const float*)(cam + 0x660);
    const float* posPrev  = (const float*)(cam + 0x670);
    CamRecord(lookPrev, posPrev, dt);
    float f[3] = { lookPrev[0] - posPrev[0], lookPrev[1] - posPrev[1], lookPrev[2] - posPrev[2] };
    float fl = sqrtf(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
    float comp[3] = { 0, 0, 0 };
    if (fl > 0.001f && fl < 5.0f)
        for (int i = 0; i < 3; i++) comp[i] = f[i] / fl * FP_BOOM;
    float body[3] = { p[0], p[1], p[2] };
    // Remember what the offset rows were this frame, for CamTail below.
    {
        const float* rx = (const float*)(cam + 0x610);
        const float* rz = (const float*)(cam + 0x630);
        float lx = rx[0] * rx[0] + rx[1] * rx[1] + rx[2] * rx[2];
        float lz = rz[0] * rz[0] + rz[1] * rz[1] + rz[2] * rz[2];
        g_tailOk = (lx > 0.8f && lx < 1.2f && lz > 0.8f && lz < 1.2f);
        if (g_tailOk) {
            float ox = g_headF[0], oz = g_headF[2] + EYE_AHEAD;
            g_tailW[0] = ox * rx[0] + oz * rz[0];
            g_tailW[1] = ox * rx[2] + oz * rz[2];
            g_tailYaw = atan2f(rz[0], rz[2]);
        }
    }
    float jumpB = fabsf(body[0] - g_trkX[0]) + fabsf(body[1] - g_trkX[1]) + fabsf(body[2] - g_trkX[2]);
    if (!g_trkHave || jumpB > 3.0f) g_pivHavePrev = false;   // a teleport: re-seat the arm
    // Speed for the sprint test, from how far the point moved.
    if (g_trkHave && dt > 0.0005f) {
        float vx = (body[0] - g_trkX[0]) / dt, vz = (body[2] - g_trkX[2]) / dt;
        float v = sqrtf(vx * vx + vz * vz);
        if (v < 30.0f) g_camSpeedF += (v - g_camSpeedF) * (1.0f - expf(-dt * 10.0f));
        g_camSpeed = g_camSpeedF;
    }
    for (int i = 0; i < 3; i++) g_trkX[i] = body[i];
    g_trkHave = true;
    p[0] = g_pivS[0] = body[0] + comp[0];
    p[1] = g_pivS[1] = body[1] + comp[1];
    p[2] = g_pivS[2] = body[2] + comp[2];
}

// MOTION PROBE - every camera frame, first person OR third person, so the two
// can be compared (the working case is measured too). It records the frame
// time and how far his body point moved, and counts frames where the step
// is far from the recent average: a "stall" (under a quarter of it) or a
// "burst" (over 1.75x). If third person shows the same counts, the
// unevenness is the game's, not this mod's.
static LARGE_INTEGER g_prbQpc = {};
static float g_prbPrev[3] = { 0, 0, 0 };
static bool  g_prbHave = false;
static float g_prbAvgStep = 0.0f;
static volatile LONG g_prbFrames = 0, g_prbStalls = 0, g_prbBursts = 0;
static volatile float g_prbDtMin = 1.0f, g_prbDtMax = 0.0f;
static int   g_prbTrace = 0;
static ULONGLONG g_prbNextTrace = 0;
struct PrbRow { float dt, step, avg; unsigned char fp; };
static PrbRow g_prbRows[120];
static volatile LONG g_prbRowCount = 0;
static volatile LONG g_prbRowsReady = 0;

static void ProbeBody(unsigned char* cam) {
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    if (!g_pivFreq.QuadPart) QueryPerformanceFrequency(&g_pivFreq);
    float dt = 0.0f;
    if (g_prbQpc.QuadPart && g_pivFreq.QuadPart)
        dt = (float)(now.QuadPart - g_prbQpc.QuadPart) / (float)g_pivFreq.QuadPart;
    g_prbQpc = now;
    const float* p = (const float*)(cam + 0x650);
    float x = p[0], y = p[1], z = p[2];
    if (x != x || z != z) return;
    JerkProbeRaw(cam, dt);
    if (g_prbHave && dt > 0.0f && dt < 0.25f) {
        float dx = x - g_prbPrev[0], dz = z - g_prbPrev[2];
        float step = sqrtf(dx * dx + dz * dz);
        if (step < 2.0f) {
            InterlockedIncrement(&g_prbFrames);
            if (dt < g_prbDtMin) g_prbDtMin = dt;
            if (dt > g_prbDtMax) g_prbDtMax = dt;
            // Compare speed, not step, so a longer frame is not a "burst".
            float v = step / dt;
            if (g_prbAvgStep > 1.0f) {
                if (v < 0.25f * g_prbAvgStep) InterlockedIncrement(&g_prbStalls);
                else if (v > 1.75f * g_prbAvgStep) InterlockedIncrement(&g_prbBursts);
            }
            g_prbAvgStep += (v - g_prbAvgStep) * 0.25f;
            // One trace of 120 frames at most every 20 s, while he moves.
            ULONGLONG ms = GetTickCount64();
            if (g_prbTrace == 0 && g_prbAvgStep > 2.0f && ms >= g_prbNextTrace &&
                InterlockedCompareExchange(&g_prbRowsReady, 0, 0) == 0) {
                g_prbTrace = 120; g_prbRowCount = 0; g_prbNextTrace = ms + 20000;
            }
            if (g_prbTrace > 0) {
                PrbRow& r = g_prbRows[g_prbRowCount++];
                r.dt = dt; r.step = step; r.avg = g_prbAvgStep; r.fp = g_pivotFromBody;
                if (--g_prbTrace == 0) InterlockedExchange(&g_prbRowsReady, 1);
            }
        }
    }
    g_prbPrev[0] = x; g_prbPrev[1] = y; g_prbPrev[2] = z;
    g_prbHave = true;
}

// JERK PROBE. For each thing that moves on screen, the change in its
// per-frame step (a second difference, normalized to 144 fps): a smooth
// motion keeps that near zero however fast it goes; a jerk is a spike.
//   raw   - his body point as the game computes it (before this mod)
//   look  - the camera's look point after this mod (first person only)
//   h     - the camera height after this mod (first person only)
//   cam   - the view's heading (from the camera basis the mod reads)
//   body  - his body's heading (the character's own facing getter)
struct JerkCh { float prev, prev2; bool n1, n2; float maxAbs, sumAbs; LONG n; };
static JerkCh g_jRawX, g_jRawZ, g_jLookX, g_jLookZ, g_jH, g_jCam, g_jBody;
static void JerkFeed(JerkCh& c, float v, float dtN, bool angle) {
    if (c.n1 && c.n2) {
        float s1 = v - c.prev, s0 = c.prev - c.prev2;
        if (angle) { s1 = WrapAngle(s1); s0 = WrapAngle(s0); }
        float a = fabsf(s1 - s0) * dtN;
        if (a < 5.0f) {
            if (a > c.maxAbs) c.maxAbs = a;
            c.sumAbs += a; c.n++;
        }
    }
    c.prev2 = c.prev; c.n2 = c.n1; c.prev = v; c.n1 = true;
}
static void JerkReset(JerkCh& c) { c.maxAbs = 0.0f; c.sumAbs = 0.0f; c.n = 0; }
static float JerkAvg(const JerkCh& c) { return c.n ? c.sumAbs / (float)c.n : 0.0f; }

static void JerkProbeRaw(unsigned char* cam, float dt) {
    if (dt <= 0.0f || dt > 0.1f) return;
    float dtN = 0.0069f / dt;                 // steps rescaled to a 144 fps frame
    dtN *= dtN;
    const float* p = (const float*)(cam + 0x650);
    JerkFeed(g_jRawX, p[0], dtN, false);
    JerkFeed(g_jRawZ, p[2], dtN, false);
    float yaw;
    if (CameraYawNow(&yaw)) JerkFeed(g_jCam, yaw, dtN, true);
    void* owner = g_probeOwner;
    float live;
    if (owner && LiveFacingYaw(owner, &live)) JerkFeed(g_jBody, live, dtN, true);
}

static void JerkProbeLook(unsigned char* cam, float dt) {
    if (dt <= 0.0f || dt > 0.1f) return;
    float dtN = 0.0069f / dt; dtN *= dtN;
    const float* p = (const float*)(cam + 0x650);
    JerkFeed(g_jLookX, p[0], dtN, false);
    JerkFeed(g_jLookZ, p[2], dtN, false);
    JerkFeed(g_jH, p[1], dtN, false);
}

static void PivotArm(unsigned char* cam) {
    float* look = (float*)(cam + 0x650);
    float* pos  = (float*)(cam + 0x670);
    float* orb  = (float*)(cam + 0x680);
    if (!g_pivHavePrev) {
        // First frame: the game's own step, then remember where we are.
        for (int i = 0; i < 3; i++) { pos[i] += g_armDelta[i]; orb[i] += g_armDelta[i]; }
        for (int i = 0; i < 3; i++) g_pivPrev[i] = look[i];
        g_pivHavePrev = true;
        return;
    }
    for (int i = 0; i < 3; i++) {
        float move = look[i] - g_pivPrev[i];
        pos[i] += move;
        orb[i] += move;
        g_pivPrev[i] = look[i];
    }
}

// Calls fn(rbx) from inside game code, saving every volatile register.
static void EmitCallC(unsigned char*& w, void* fn) {
    const unsigned char pushes[] = { 0x50, 0x51, 0x52, 0x41, 0x50, 0x41, 0x51, 0x41, 0x52, 0x41, 0x53 };
    memcpy(w, pushes, sizeof(pushes)); w += sizeof(pushes);          // rax rcx rdx r8-r11
    const unsigned char sub[] = { 0x48, 0x81, 0xEC, 0x88, 0x00, 0x00, 0x00 };
    memcpy(w, sub, sizeof(sub)); w += sizeof(sub);                  // sub rsp,0x88
    for (int r = 0; r < 6; r++) {                                    // movups [rsp+0x20+16r], xmmr
        *w++ = 0x0F; *w++ = 0x11; *w++ = (unsigned char)(0x44 | (r << 3)); *w++ = 0x24;
        *w++ = (unsigned char)(0x20 + 16 * r);
    }
    *w++ = 0x48; *w++ = 0x89; *w++ = 0xD9;                           // mov rcx, rbx
    *w++ = 0x48; *w++ = 0xB8; memcpy(w, &fn, 8); w += 8;             // mov rax, fn
    *w++ = 0xFF; *w++ = 0xD0;                                        // call rax
    for (int r = 0; r < 6; r++) {                                    // movups xmmr, [rsp+0x20+16r]
        *w++ = 0x0F; *w++ = 0x10; *w++ = (unsigned char)(0x44 | (r << 3)); *w++ = 0x24;
        *w++ = (unsigned char)(0x20 + 16 * r);
    }
    const unsigned char add[] = { 0x48, 0x81, 0xC4, 0x88, 0x00, 0x00, 0x00 };
    memcpy(w, add, sizeof(add)); w += sizeof(add);                   // add rsp,0x88
    const unsigned char pops[] = { 0x41, 0x5B, 0x41, 0x5A, 0x41, 0x59, 0x41, 0x58, 0x5A, 0x59, 0x58 };
    memcpy(w, pops, sizeof(pops)); w += sizeof(pops);
}

// EmitCallC with rcx taken from another register: modrm 0xD9 = rbx, 0xF9 = rdi.
static void EmitCallCWith(unsigned char*& w, void* fn, unsigned char modrm) {
    unsigned char* start = w;
    EmitCallC(w, fn);
    // EmitCallC wrote "48 89 D9" (mov rcx, rbx); swap the source register.
    for (unsigned char* q = start; q + 2 < w; q++) {
        if (q[0] == 0x48 && q[1] == 0x89 && q[2] == 0xD9) { q[2] = modrm; break; }
    }
}

static void EmitFlagTest(unsigned char*& w, unsigned char** jneAt) {
    void* flag = (void*)&g_pivotFromBody;
    *w++ = 0x50;
    *w++ = 0x48; *w++ = 0xB8; memcpy(w, &flag, 8); w += 8;
    *w++ = 0x80; *w++ = 0x38; *w++ = 0x00;
    *w++ = 0x58;
    *w++ = 0x75; *jneAt = w++;
}

static unsigned char* g_armAt = nullptr;
static unsigned char  g_armSaved[31];
static bool           g_armHooked = false;
static const size_t   ARM_BLOCK = 31;

static void InstallArmHook() {
    if (g_armHooked) return;
    g_armAt = ScanUnique(
        "0F 28 C2 0F 58 83 70 06 00 00 0F 29 83 70 06 00 00 0F 58 93 80 06 00 00 "
        "0F 29 93 80 06 00 00", "camera arm follow");
    if (!g_armAt) return;
    unsigned char* st = (unsigned char*)VirtualAlloc(nullptr, 512, MEM_COMMIT | MEM_RESERVE,
                                                     PAGE_EXECUTE_READWRITE);
    if (!st) return;
    unsigned char* w = st;
    unsigned long long back = (unsigned long long)(g_armAt + ARM_BLOCK);
    unsigned char* jne;
    EmitFlagTest(w, &jne);
    memcpy(w, g_armAt, ARM_BLOCK); w += ARM_BLOCK;                  // the game's own follow
    EmitJump(w, back);
    unsigned char* custom = w;
    *jne = (unsigned char)(custom - (jne + 1));
    // push rax ; mov rax,&g_armDelta ; movups [rax],xmm2 ; pop rax
    *w++ = 0x50;
    void* dp = (void*)g_armDelta;
    *w++ = 0x48; *w++ = 0xB8; memcpy(w, &dp, 8); w += 8;
    *w++ = 0x0F; *w++ = 0x11; *w++ = 0x10;
    *w++ = 0x58;
    EmitCallC(w, (void*)&PivotArm);
    EmitJump(w, back);
    FlushInstructionCache(GetCurrentProcess(), st, 512);

    memcpy(g_armSaved, g_armAt, sizeof(g_armSaved));
    unsigned char patch[31];
    memset(patch, 0x90, sizeof(patch));
    unsigned char* pw = patch;
    EmitJump(pw, (unsigned long long)st);
    if (WriteCodeBytes(g_armAt, patch, sizeof(patch))) {
        g_armHooked = true;
        if (Log) Log("camera: arm carried with the look-at in first person");
    }
}

static void RemoveArmHook() {
    if (!g_armHooked || !g_armAt) return;
    WriteCodeBytes(g_armAt, g_armSaved, sizeof(g_armSaved));
    g_armHooked = false;
}

// THE STRAFE, AT ITS SOURCE.
//
// PlayerMovementCtrl's update (exe+0x385FE0) decides every frame between the
// normal movement - which turns the body toward the stick and runs that way -
// and the locked-on movement, which walks in any direction while the body
// keeps its heading (exe+0x386FBE: mode 1, or [[chr+0xE0]+0x10] set, takes
// the locked-on branch at exe+0x38715C). It then writes the stance byte
// chr+0x119 to match. Forcing that byte from outside only fooled the
// animation: the movement itself still ran the normal path and turned him
// toward the stick every frame, the facing write turned him back, and his
// body twitched between the two whenever the stick was not straight ahead.
// While first person wants strafing, the branch is taken here instead, so
// the game runs its own locked-on movement start to finish. The locked-on
// path reads no target (exe+0x389100 is movement math only).
static unsigned char* g_moveAt = nullptr;
static unsigned char  g_moveSaved[14];
static bool           g_moveHooked = false;
static volatile LONG  g_forcedMoves = 0;

// SMOOTH KEYBOARD DIRECTION. With WASD the stick the game sees is one of
// eight directions and flips instantly when a key goes down or up. In the
// locked-on movement his body keeps its heading and walks exactly that way,
// so every key change was an instant switch of walking direction and of
// strafe animation. The world stick (xmm8 here, read at exe+0x386157 and
// used by the locked path at exe+0x38715C) is eased instead: its heading
// swings toward the keys' heading and its length follows the keys' length,
// both over about a sixth of a second.
// [0..3] the world stick (xmm8), [4..7] the body rotation quaternion the
// locked-on path converts it with (xmm14, x y z w - see exe+0x38718D, which
// conjugates it to take the stick into his body's frame).
__declspec(align(16)) static float g_stickIn[8] = { 0, 0, 0, 0, 0, 0, 0, 1 };
static float g_moveYawQ = 0.0f;         // heading of that quaternion, this frame
// The keys' direction relative to his body this frame (degrees), from
// MoveDecide, and the sign relation to the game's own angle, learned on
// frames the view is not turning.
static volatile float g_keyRelDeg = 0.0f;
static volatile bool  g_keyRelOk = false;
static volatile bool  g_viewStill = false;
static float g_keyPrevView = 0.0f;
static float g_dirSignVote = 0.0f;           // > 0: same sign, < 0: opposite
static volatile LONG g_dirFromKeys = 0;
static bool  g_moveYawQOk = false;
static volatile LONG g_qUsed = 0, g_qRejected = 0;
static const int QCANDS = 6;
static float g_qErr[QCANDS] = { 9, 9, 9, 9, 9, 9 };
static float g_qScore[QCANDS] = { 0, 0, 0, 0, 0, 0 };
static float g_qPrevSteer = 0.0f;
static volatile int g_qBest = -1;
// Six ways to read a heading out of the register: as a quaternion x y z w or
// w x y z, each as is and conjugated, or as a plain direction vector (x, z)
// either sign.
static void QHeadings(float v0, float v1, float v2, float v3, float* h, bool* ok) {
    float n = v0 * v0 + v1 * v1 + v2 * v2 + v3 * v3;
    bool unit = n > 0.9f && n < 1.1f;
    auto fromQ = [&](float x, float y, float z, float w, int i) {
        float fx = 2.0f * (x * z + w * y), fz = 1.0f - 2.0f * (x * x + y * y);
        ok[i] = unit && (fx * fx + fz * fz > 0.25f);
        h[i] = atan2f(fx, fz);
    };
    fromQ(v0, v1, v2, v3, 0);          // x y z w
    fromQ(-v0, -v1, -v2, v3, 1);       // conjugate
    fromQ(v1, v2, v3, v0, 2);          // w x y z
    fromQ(-v1, -v2, -v3, v0, 3);       // conjugate
    float l = v0 * v0 + v2 * v2;
    ok[4] = ok[5] = (l > 0.8f && l < 1.2f);
    h[4] = atan2f(v0, v2);             // a direction (x, _, z)
    h[5] = atan2f(-v0, -v2);
}
static volatile unsigned char g_moveForce = 0;
static float g_stkAng = 0.0f, g_stkMag = 0.0f;
static bool  g_stkHave = false;
static LARGE_INTEGER g_stkQpc = {}, g_stkFreq = {};
static const float STICK_EASE = 12.0f;      // 1/s

static void MoveDecide(unsigned char* moveCtl) {
    g_moveForce = 0;
    if (!g_forceStrafe) { g_stkHave = false; return; }
    // Only the player's own movement controller: the same code runs for
    // every player character in the world, summons and invaders included.
    void* owner = nullptr;
    __try { owner = *(void**)(moveCtl + 8); } __except (EXCEPTION_EXECUTE_HANDLER) { return; }
    if (!owner || owner != g_probeOwner) return;
    g_moveForce = 1;

    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    if (!g_stkFreq.QuadPart) QueryPerformanceFrequency(&g_stkFreq);
    float dt = 1.0f / 60.0f;
    if (g_stkQpc.QuadPart && g_stkFreq.QuadPart)
        dt = (float)(now.QuadPart - g_stkQpc.QuadPart) / (float)g_stkFreq.QuadPart;
    g_stkQpc = now;
    if (dt < 0.0f) dt = 0.0f;
    if (dt > 0.1f) dt = 0.1f;

    float x = g_stickIn[0], z = g_stickIn[2];
    if (x != x || z != z) return;
    // THE KEYS, EXACTLY, RELATIVE TO HIS BODY.
    //
    // The locked-on walk animations are made for the eight keyboard
    // directions relative to his body (the graph is fed his body-relative
    // side and forward speed, exe+0x363DB9). Any angle in between blends
    // two clips and the legs go janky. Easing the keys produced such angles,
    // and so did a body that trails the view. So the keys' direction relative
    // to the view (exactly one of the eight) is applied relative to the
    // heading his BODY is being given this frame: always a clean clip, and
    // his walking direction turns smoothly with his body.
    (void)dt;
    float view;
    if (!CameraYawNow(&view)) return;
    view = view + g_facingOffset;
    float mag = sqrtf(x * x + z * z);
    if (mag < 0.01f) { g_keyRelOk = false; return; }
    float rel = WrapAngle(atan2f(x, z) - view);
    g_keyRelDeg = rel * 57.2958f;
    g_keyRelOk = true;
    g_viewStill = fabsf(WrapAngle(view - g_keyPrevView)) < 0.002f;
    g_keyPrevView = view;
    // Relative to the rotation the locked-on path will convert with - read
    // from its own register - not the heading we asked for. The two differ
    // by one frame of mouse movement whenever the view turns, and the keys
    // then landed a little off his forward every frame of a turn, so the game
    // re-aimed his walk: smooth moving, smooth turning, awful doing both
    // (his words). Now the keys are exact in the frame the game uses.
    float base = g_steerYaw;
    {
        // Which layout the register holds is LEARNED, not assumed: the first
        // guess (x y z w, forward = q * +Z) was rejected 73 times out of 73.
        // Six readings are scored against his heading on frames the view is
        // not turning; the one that agrees is used.
        float v0 = g_stickIn[4], v1 = g_stickIn[5], v2 = g_stickIn[6], v3 = g_stickIn[7];
        float cand[QCANDS];
        bool  ok[QCANDS];
        QHeadings(v0, v1, v2, v3, cand, ok);
        bool steady = fabsf(WrapAngle(g_steerYaw - g_qPrevSteer)) < 0.002f;
        g_qPrevSteer = g_steerYaw;
        for (int c = 0; c < QCANDS; c++) {
            if (!ok[c]) { g_qScore[c] *= 0.99f; continue; }
            if (steady) {
                float e = fabsf(WrapAngle(cand[c] - g_steerYaw));
                g_qErr[c] += (e - g_qErr[c]) * 0.05f;
                g_qScore[c] = g_qScore[c] * 0.99f + 1.0f;
            }
        }
        int best = -1; float bestErr = 0.05f;
        for (int c = 0; c < QCANDS; c++)
            if (g_qScore[c] > 30.0f && g_qErr[c] < bestErr) { bestErr = g_qErr[c]; best = c; }
        g_qBest = best;
        g_moveYawQOk = false;
        if (best >= 0 && ok[best]) {
            g_moveYawQ = cand[best];
            g_moveYawQOk = true;
            // Proven: layout 1 (conjugated x y z w) matched his heading to
            // 0.000 rad on every steady frame of a whole session.
            if (fabsf(WrapAngle(g_moveYawQ - g_steerYaw)) < 0.5f) { base = g_moveYawQ; InterlockedIncrement(&g_qUsed); }
            else InterlockedIncrement(&g_qRejected);
        } else InterlockedIncrement(&g_qRejected);
    }
    float out = base + rel;
    g_stickIn[0] = sinf(out) * mag;
    g_stickIn[2] = cosf(out) * mag;
}

// SMOOTH LOCKED-ON VELOCITY.
//
// Normal movement moves him by his run animation, which is smooth by design.
// The locked-on movement instead builds a velocity every frame (exe+0x389100)
// and hands it to the mover (exe+0x335860, called at exe+0x38936F). Measured:
// his per-frame position steps were 3-5x less even in the locked-on movement
// than in normal movement (10-20 mm spikes vs about 4). The world velocity is
// eased here, for the player only while first person forces this movement,
// so he moves at an even speed and heading frame to frame.
__declspec(align(16)) static float g_velIn[4] = { 0, 0, 0, 0 };
static float g_velS[3] = { 0, 0, 0 };
static float g_velLocal[2] = { 0, 0 };          // forward, side - eased
static bool  g_velHave = false;
static LARGE_INTEGER g_velQpc = {};
static const float VEL_EASE = 14.0f;              // 1/s
static volatile float g_velJitterMax = 0.0f;      // raw frame-to-frame change, m/s
static float g_velPrev[3] = { 0, 0, 0 };

static void VelSmooth(unsigned char* moveCtl) {
    (void)moveCtl;
    if (!g_moveForce) { g_velHave = false; return; }
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    if (!g_stkFreq.QuadPart) QueryPerformanceFrequency(&g_stkFreq);
    float dt = 1.0f / 60.0f;
    if (g_velQpc.QuadPart && g_stkFreq.QuadPart)
        dt = (float)(now.QuadPart - g_velQpc.QuadPart) / (float)g_stkFreq.QuadPart;
    g_velQpc = now;
    if (dt < 0.0f) dt = 0.0f;
    if (dt > 0.1f) dt = 0.1f;
    float v[3] = { g_velIn[0], g_velIn[1], g_velIn[2] };
    if (v[0] != v[0] || v[1] != v[1] || v[2] != v[2]) return;
    if (!g_velHave) {
        for (int i = 0; i < 3; i++) { g_velS[i] = v[i]; g_velPrev[i] = v[i]; }
        float a0 = g_steerYaw;
        g_velLocal[0] = v[0] * sinf(a0) + v[2] * cosf(a0);
        g_velLocal[1] = v[0] * cosf(a0) - v[2] * sinf(a0);
        g_velHave = true;
        return;
    }
    float jx = v[0] - g_velPrev[0], jz = v[2] - g_velPrev[2];
    float j = sqrtf(jx * jx + jz * jz);
    if (j > g_velJitterMax) g_velJitterMax = j;
    for (int i = 0; i < 3; i++) g_velPrev[i] = v[i];
    float k = 1.0f - expf(-dt * VEL_EASE);
    // Eased RELATIVE TO HIS HEADING, not in the world. In world terms the
    // eased velocity trailed every turn of the view: holding W and turning,
    // he kept drifting the old way for a moment, and with the camera on his
    // head that felt like the view skating sideways. In his own frame a turn
    // carries his velocity round with him at once; only a change of keys is
    // eased. Horizontal only; vertical (gravity, slopes) is the game's.
    float a = g_steerYaw;
    float fx = sinf(a), fz = cosf(a);          // forward
    float rx = fz, rz = -fx;                   // side (orthogonal to forward)
    float vf = v[0] * fx + v[2] * fz, vs = v[0] * rx + v[2] * rz;
    g_velLocal[0] += (vf - g_velLocal[0]) * k;
    g_velLocal[1] += (vs - g_velLocal[1]) * k;
    g_velIn[0] = g_velLocal[0] * fx + g_velLocal[1] * rx;
    g_velIn[2] = g_velLocal[0] * fz + g_velLocal[1] * rz;
}

static unsigned char* g_velAt = nullptr;
static unsigned char  g_velSaved[14];
static bool           g_velHooked = false;

static void InstallVelHook() {
    if (g_velHooked) return;
    unsigned char* at = ScanUnique(
        "41 0F 58 D1 0F 29 54 24 60 E8 ?? ?? ?? ?? 48 8B 4C 24 70 48 33 CC",
        "locked-on velocity hand-off");
    if (!at) return;
    unsigned char* mover = at + 14 + *(int*)(at + 10);       // exe+0x335860
    unsigned char* back = at + 14;
    unsigned char* st = (unsigned char*)VirtualAlloc(nullptr, 512, MEM_COMMIT | MEM_RESERVE,
                                                     PAGE_EXECUTE_READWRITE);
    if (!st) return;
    unsigned char* w = st;
    *w++ = 0x41; *w++ = 0x0F; *w++ = 0x58; *w++ = 0xD1;     // addps xmm2, xmm9
    void* vin = (void*)g_velIn;
    *w++ = 0x50; *w++ = 0x48; *w++ = 0xB8; memcpy(w, &vin, 8); w += 8;
    *w++ = 0x0F; *w++ = 0x11; *w++ = 0x10; *w++ = 0x58;     // movups [rax],xmm2 ; pop rax
    EmitCallC(w, (void*)&VelSmooth);                         // VelSmooth(rbx)
    *w++ = 0x50; *w++ = 0x48; *w++ = 0xB8; memcpy(w, &vin, 8); w += 8;
    *w++ = 0x0F; *w++ = 0x10; *w++ = 0x10; *w++ = 0x58;     // movups xmm2,[rax] ; pop rax
    *w++ = 0x0F; *w++ = 0x29; *w++ = 0x54; *w++ = 0x24; *w++ = 0x60;   // movaps [rsp+0x60],xmm2
    *w++ = 0x48; *w++ = 0xB8; memcpy(w, &mover, 8); w += 8;  // mov rax, mover
    *w++ = 0xFF; *w++ = 0xD0;                                // call rax
    EmitJump(w, (unsigned long long)back);
    FlushInstructionCache(GetCurrentProcess(), st, 512);

    g_velAt = at;
    memcpy(g_velSaved, at, sizeof(g_velSaved));
    unsigned char patch[14];
    unsigned char* pw = patch;
    EmitJump(pw, (unsigned long long)st);
    if (WriteCodeBytes(at, patch, sizeof(patch))) {
        g_velHooked = true;
        if (Log) Log("strafe: locked-on velocity eased for the player in first person");
    }
}

static void RemoveVelHook() {
    if (!g_velHooked || !g_velAt) return;
    WriteCodeBytes(g_velAt, g_velSaved, sizeof(g_velSaved));
    g_velHooked = false;
}

// EASED WALK-DIRECTION ANIMATION.
//
// The locomotion update (exe+0x363A20) sets animation parameter 7 to the
// angle, in degrees, between the way he is moving and the way his body faces
// ([[chr+0xE0]] +0x1F0 against [chr+0x398] +0x18, at exe+0x363E9B and
// exe+0x36409B). The locked-on walk clips are chosen by that angle. With keys
// it jumps at once - W to D is 0 to 90 - while his speed ramps smoothly, so
// changing direction MID-MOVE snapped his legs from one clip to another
// (his report: fine starting from a stop in any direction, very janky when
// changing direction while already moving). For the player in first person
// the angle is eased instead, so the clips sweep through the directions in
// between.
__declspec(align(16)) static float g_dirIn[4] = { 0, 0, 0, 0 };
static float g_dirS = 0.0f;
static bool  g_dirHave = false;
static LARGE_INTEGER g_dirQpc = {};
static const float DIR_EASE = 12.0f;              // 1/s

static float WrapDeg(float a) {
    while (a > 180.0f) a -= 360.0f;
    while (a < -180.0f) a += 360.0f;
    return a;
}

static void DirSmooth(unsigned char* loco) {
    void* chr = nullptr;
    __try { chr = *(void**)(loco + 8); } __except (EXCEPTION_EXECUTE_HANDLER) { return; }
    if (!g_forceStrafe || !chr || chr != g_probeOwner) {
        if (chr == g_probeOwner) g_dirHave = false;
        return;
    }
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    if (!g_stkFreq.QuadPart) QueryPerformanceFrequency(&g_stkFreq);
    float dt = 1.0f / 60.0f;
    if (g_dirQpc.QuadPart && g_stkFreq.QuadPart)
        dt = (float)(now.QuadPart - g_dirQpc.QuadPart) / (float)g_stkFreq.QuadPart;
    g_dirQpc = now;
    if (dt < 0.0f) dt = 0.0f;
    if (dt > 0.1f) dt = 0.1f;
    float a = g_dirIn[0];
    if (a != a) return;
    // THE ANGLE FROM THE KEYS, NOT FROM HIS LAGGING VELOCITY. The game
    // measures this angle from his actual movement, which catches up with a
    // turn a moment after his body does. Holding W+A (between two clips) every
    // mouse movement swung the blend between them and jolted his body - and
    // the camera on his head. The keys' angle to his body does not change
    // when the view turns.
    if (g_keyRelOk) {
        float k = g_keyRelDeg;
        if (g_viewStill && fabsf(k) > 20.0f && fabsf(a) > 20.0f) {
            if (fabsf(WrapDeg(a - k)) < 15.0f) g_dirSignVote = fminf(g_dirSignVote + 1.0f, 50.0f);
            else if (fabsf(WrapDeg(a + k)) < 15.0f) g_dirSignVote = fmaxf(g_dirSignVote - 1.0f, -50.0f);
        }
        if (g_dirSignVote >= 10.0f) { a = k; InterlockedIncrement(&g_dirFromKeys); }
        else if (g_dirSignVote <= -10.0f) { a = -k; InterlockedIncrement(&g_dirFromKeys); }
    }
    if (!g_dirHave || g_camSpeed < 0.3f) {
        // From a stop the new direction is taken at once - that already looks right.
        g_dirS = a; g_dirHave = true;
    } else {
        float k = 1.0f - expf(-dt * DIR_EASE);
        g_dirS = WrapDeg(g_dirS + WrapDeg(a - g_dirS) * k);
    }
    g_dirIn[0] = g_dirS;
}

static unsigned char* g_dirAt[4] = { nullptr, nullptr, nullptr, nullptr };
static unsigned char  g_dirSaved[4][14];
static int            g_dirHooks = 0;

static void InstallDirHook() {
    if (g_dirHooks) return;
    unsigned char* text = nullptr; size_t size = 0;
    if (!TextSection(g_base, &text, &size)) return;
    // lea rcx,[rdi+0x68] ; mov edx,7 ; movss xmm2,[rax] ; mulss xmm2,xmm9 ; call SetParam
    static const unsigned char pat[] = { 0x48, 0x8D, 0x4F, 0x68, 0xBA, 0x07, 0x00, 0x00, 0x00,
                                         0xF3, 0x0F, 0x10, 0x10, 0xF3, 0x41, 0x0F, 0x59, 0xD1, 0xE8 };
    unsigned char* found[4]; int n = 0;
    __try {
        for (size_t i = 0; i + sizeof(pat) <= size && n < 4; i++)
            if (memcmp(text + i, pat, sizeof(pat)) == 0) found[n++] = text + i;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return; }
    if (n < 1 || n > 2) {
        if (Log) Log("strafe: walk-direction parameter matched %d times - REFUSED", n);
        return;
    }
    for (int h = 0; h < n; h++) {
        unsigned char* at = found[h] + 4;                    // mov edx,7
        unsigned char* back = at + 14;                       // the SetParam call
        unsigned char* st = (unsigned char*)VirtualAlloc(nullptr, 512, MEM_COMMIT | MEM_RESERVE,
                                                         PAGE_EXECUTE_READWRITE);
        if (!st) return;
        unsigned char* w = st;
        memcpy(w, at, 14); w += 14;                          // mov edx,7 ; movss ; mulss (all plain)
        void* din = (void*)g_dirIn;
        *w++ = 0x50; *w++ = 0x48; *w++ = 0xB8; memcpy(w, &din, 8); w += 8;
        *w++ = 0x0F; *w++ = 0x11; *w++ = 0x10; *w++ = 0x58;  // movups [rax],xmm2 ; pop rax
        EmitCallCWith(w, (void*)&DirSmooth, 0xF9);            // DirSmooth(rdi)
        *w++ = 0x50; *w++ = 0x48; *w++ = 0xB8; memcpy(w, &din, 8); w += 8;
        *w++ = 0x0F; *w++ = 0x10; *w++ = 0x10; *w++ = 0x58;  // movups xmm2,[rax] ; pop rax
        EmitJump(w, (unsigned long long)back);
        FlushInstructionCache(GetCurrentProcess(), st, 512);
        memcpy(g_dirSaved[h], at, 14);
        unsigned char patch[14];
        unsigned char* pw = patch;
        EmitJump(pw, (unsigned long long)st);
        if (WriteCodeBytes(at, patch, sizeof(patch))) { g_dirAt[h] = at; g_dirHooks++; }
    }
    if (Log) Log("strafe: walk-direction animation eased at %d site(s)", g_dirHooks);
}

static void RemoveDirHook() {
    for (int h = 0; h < 4; h++)
        if (g_dirAt[h]) { WriteCodeBytes(g_dirAt[h], g_dirSaved[h], 14); g_dirAt[h] = nullptr; }
    g_dirHooks = 0;
}

static void InstallMoveHook() {
    if (g_moveHooked) return;
    unsigned char* sig = ScanUnique(
        "8B 87 B0 00 00 00 0F 28 E0 F3 0F 11 64 24 38 83 F8 01 0F 84 ?? ?? ?? ?? "
        "45 84 ED 74 ??", "movement mode branch");
    if (!sig) return;
    g_moveAt = sig + 0x0F;                                   // cmp eax,1
    unsigned char* lockedPath = g_moveAt + 9 + *(int*)(g_moveAt + 5);
    unsigned char* afterTest  = g_moveAt + 14;              // past test r13b / je
    unsigned char* normalGate = afterTest + (signed char)g_moveAt[13];
    unsigned char* st = (unsigned char*)VirtualAlloc(nullptr, 256, MEM_COMMIT | MEM_RESERVE,
                                                     PAGE_EXECUTE_READWRITE);
    if (!st) return;
    unsigned char* w = st;
    void* stickIn = (void*)g_stickIn;
    // push rax ; mov rax,&g_stickIn ; movups [rax],xmm8 ; movups [rax+0x10],xmm14 ; pop rax
    *w++ = 0x50;
    *w++ = 0x48; *w++ = 0xB8; memcpy(w, &stickIn, 8); w += 8;
    *w++ = 0x44; *w++ = 0x0F; *w++ = 0x11; *w++ = 0x00;
    *w++ = 0x44; *w++ = 0x0F; *w++ = 0x11; *w++ = 0x70; *w++ = 0x10;
    *w++ = 0x58;
    EmitCallCWith(w, (void*)&MoveDecide, 0xF9);              // MoveDecide(rdi)
    void* flag = (void*)&g_moveForce;
    *w++ = 0x50;
    *w++ = 0x48; *w++ = 0xB8; memcpy(w, &flag, 8); w += 8;
    *w++ = 0x80; *w++ = 0x38; *w++ = 0x00;                  // cmp byte [rax],0
    *w++ = 0x58;
    *w++ = 0x75; unsigned char* jneForced = w++;            // jne forced
    // The original: cmp eax,1 ; je lockedPath ; test r13b,r13b ; je normalGate
    *w++ = 0x83; *w++ = 0xF8; *w++ = 0x01;
    *w++ = 0x75; unsigned char* jneNot1 = w++;
    EmitJump(w, (unsigned long long)lockedPath);
    *jneNot1 = (unsigned char)(w - (jneNot1 + 1));
    *w++ = 0x45; *w++ = 0x84; *w++ = 0xED;
    *w++ = 0x75; unsigned char* jneR13 = w++;
    EmitJump(w, (unsigned long long)normalGate);
    *jneR13 = (unsigned char)(w - (jneR13 + 1));
    EmitJump(w, (unsigned long long)afterTest);
    *jneForced = (unsigned char)(w - (jneForced + 1));
    // forced: the eased stick back into xmm8, count it, then the locked-on path
    *w++ = 0x50;
    *w++ = 0x48; *w++ = 0xB8; memcpy(w, &stickIn, 8); w += 8;
    *w++ = 0x44; *w++ = 0x0F; *w++ = 0x10; *w++ = 0x00;     // movups xmm8,[rax]
    *w++ = 0x58;
    *w++ = 0x50;
    void* cnt = (void*)&g_forcedMoves;
    *w++ = 0x48; *w++ = 0xB8; memcpy(w, &cnt, 8); w += 8;
    *w++ = 0xF0; *w++ = 0xFF; *w++ = 0x00;                  // lock inc dword [rax]
    *w++ = 0x58;
    EmitJump(w, (unsigned long long)lockedPath);
    FlushInstructionCache(GetCurrentProcess(), st, 256);

    memcpy(g_moveSaved, g_moveAt, sizeof(g_moveSaved));
    unsigned char patch[14];
    unsigned char* pw = patch;
    EmitJump(pw, (unsigned long long)st);
    if (WriteCodeBytes(g_moveAt, patch, sizeof(patch))) {
        g_moveHooked = true;
        if (Log) Log("strafe: movement branch hooked at exe+0x%llX",
                     (unsigned long long)(g_moveAt - (unsigned char*)g_base));
    }
}

static void RemoveMoveHook() {
    if (!g_moveHooked || !g_moveAt) return;
    WriteCodeBytes(g_moveAt, g_moveSaved, sizeof(g_moveSaved));
    g_moveHooked = false;
}

// NO HEAD LOOK-AT IN FIRST PERSON.
//
// PlayerLookAtCtrl aims his head (and the spine under it) at a point. With no
// lock-on target that point follows the CAMERA's pitch (exe+0x3989E0, used
// when [[chr+0xC0]+0x54] or [[chr+0xB8]+0x520] is set); otherwise it is a
// neutral point straight ahead (exe+0x398B2A). In third person the camera is
// far behind him and the turn is gentle. In first person the camera is in his
// head, so every mouse movement bent his neck and upper body with it - "his
// body moves almost instantly with the camera" - and the view, which sits on
// that head, moved with it too. While first person is on, the neutral aim is
// used. The original test is rebuilt below (it holds relative jumps).
static unsigned char* g_lookAimAt = nullptr;
static unsigned char  g_lookAimSaved[15];
static bool           g_lookAimHooked = false;

static void InstallLookAimHook() {
    if (g_lookAimHooked) return;
    unsigned char* at = ScanUnique(
        "48 8B 4E 08 48 8B 81 C0 00 00 00 83 78 54 00 75 14 48 8B 81 B8 00 00 00 "
        "83 B8 20 05 00 00 00 0F 84 ?? ?? ?? ??", "head look-at aim test");
    if (!at) return;
    unsigned char* cameraAim  = at + 0x25;                      // exe+0x398A3D
    unsigned char* neutralAim = at + 0x25 + *(int*)(at + 0x21);  // exe+0x398B2A
    unsigned char* st = (unsigned char*)VirtualAlloc(nullptr, 256, MEM_COMMIT | MEM_RESERVE,
                                                     PAGE_EXECUTE_READWRITE);
    if (!st) return;
    unsigned char* w = st;
    unsigned char* jneNeutral;
    EmitFlagTest(w, &jneNeutral);                               // first person -> neutral
    const unsigned char a[] = { 0x48, 0x8B, 0x4E, 0x08,         // mov rcx,[rsi+8]
                                0x48, 0x8B, 0x81, 0xC0, 0, 0, 0, // mov rax,[rcx+0xC0]
                                0x83, 0x78, 0x54, 0x00 };       // cmp dword [rax+0x54],0
    memcpy(w, a, sizeof(a)); w += sizeof(a);
    *w++ = 0x74; unsigned char* je1 = w++;                      // je L1
    EmitJump(w, (unsigned long long)cameraAim);
    *je1 = (unsigned char)(w - (je1 + 1));
    const unsigned char b[] = { 0x48, 0x8B, 0x81, 0xB8, 0, 0, 0, // mov rax,[rcx+0xB8]
                                0x83, 0xB8, 0x20, 0x05, 0, 0, 0 };// cmp dword [rax+0x520],0
    memcpy(w, b, sizeof(b)); w += sizeof(b);
    *w++ = 0x75; unsigned char* jne2 = w++;                     // jne L2
    EmitJump(w, (unsigned long long)neutralAim);
    *jne2 = (unsigned char)(w - (jne2 + 1));
    EmitJump(w, (unsigned long long)cameraAim);                 // L2
    *jneNeutral = (unsigned char)(w - (jneNeutral + 1));
    EmitJump(w, (unsigned long long)neutralAim);                // neutral
    FlushInstructionCache(GetCurrentProcess(), st, 256);

    g_lookAimAt = at;
    memcpy(g_lookAimSaved, at, sizeof(g_lookAimSaved));
    unsigned char patch[15];
    unsigned char* pw = patch;
    EmitJump(pw, (unsigned long long)st);
    *pw++ = 0x90;
    if (WriteCodeBytes(at, patch, sizeof(patch))) {
        g_lookAimHooked = true;
        if (Log) Log("head: look-at held straight ahead in first person");
    }
}

static void RemoveLookAimHook() {
    if (!g_lookAimHooked || !g_lookAimAt) return;
    WriteCodeBytes(g_lookAimAt, g_lookAimSaved, sizeof(g_lookAimSaved));
    g_lookAimHooked = false;
}

// THE CAMERA'S POSITION WITHOUT A FRAME OF LAG.
//
// The eye point is placed (PivotLookAt) from his body's rotation BEFORE the
// camera applies this frame's mouse turn - so the camera's position was always
// one frame of turning behind the direction it looks, then caught up: the
// 30-85 mm per-frame position jumps measured while turning and walking, felt
// as the camera fighting the mouse and micro-teleporting. At the end of the
// camera update (exe+0x4A0CF9, after the turn is applied and the position
// written) the head offset is turned to the heading the camera now has, and
// the whole camera - look point, position, orbit point - moves by that
// difference. The view direction is untouched; nothing is eased or delayed.
// Only while his body is locked to the view (not sprinting or rolling).
static void CamTail(unsigned char* cam) {
    InterlockedIncrement(&g_tailCalls);
    if (!g_pivotFromBody) { InterlockedIncrement(&g_tailB1); return; }
    if (!g_tailOk) { InterlockedIncrement(&g_tailB2); return; }
    if (!g_bodyLocked) { InterlockedIncrement(&g_tailB3); return; }
    float* look = (float*)(cam + 0x660);
    float* pos  = (float*)(cam + 0x670);
    float vx = look[0] - pos[0], vz = look[2] - pos[2];
    if (vx * vx + vz * vz < 1e-8f) return;
    float yawNow = atan2f(vx, vz);
    float d = WrapAngle(yawNow - g_tailYaw);
    if (fabsf(d) > 0.35f) { InterlockedIncrement(&g_tailB4); return; }   // not a one-frame turn
    float c = cosf(d), sn = sinf(d);
    // Turn the offset about the vertical by d, in the same sense the heading
    // atan2(x, z) turned.
    float wx = g_tailW[0], wz = g_tailW[1];
    float nx = wx * c + wz * sn, nz = -wx * sn + wz * c;
    float dx = nx - wx, dz = nz - wz;
    if (dx * dx + dz * dz < 1e-10f) return;
    float* a650 = (float*)(cam + 0x650);
    float* a680 = (float*)(cam + 0x680);
    a650[0] += dx; a650[2] += dz;
    look[0] += dx; look[2] += dz;
    pos[0]  += dx; pos[2]  += dz;
    a680[0] += dx; a680[2] += dz;
    g_pivPrev[0] += dx; g_pivPrev[2] += dz;           // keep PivotArm's reference in step
    InterlockedIncrement(&g_tailFixes);
}

static unsigned char* g_tailAt = nullptr;
static unsigned char  g_tailSaved[18];
static bool           g_tailHooked = false;

static void InstallTailHook() {
    if (g_tailHooked) return;
    unsigned char* sig = ScanUnique(
        "66 0F 7F 83 70 06 00 00 EB 0A C7 83 94 07 00 00 00 00 00 00 44 0F 28 9C 24 F0 00 00 00 "
        "44 0F 28 94 24 00 01 00 00 44 0F 28 8C 24 10 01 00 00", "camera update tail");
    if (!sig) return;
    unsigned char* at = sig + 0x14;                      // movaps xmm11,[rsp+0xF0]
    unsigned char* st = (unsigned char*)VirtualAlloc(nullptr, 256, MEM_COMMIT | MEM_RESERVE,
                                                     PAGE_EXECUTE_READWRITE);
    if (!st) return;
    unsigned char* w = st;
    EmitCallC(w, (void*)&CamTail);                       // CamTail(rbx)
    memcpy(w, at, 18); w += 18;                          // the two rsp-relative restores
    EmitJump(w, (unsigned long long)(at + 18));
    FlushInstructionCache(GetCurrentProcess(), st, 256);
    g_tailAt = at;
    memcpy(g_tailSaved, at, sizeof(g_tailSaved));
    unsigned char patch[18];
    memset(patch, 0x90, sizeof(patch));
    unsigned char* pw = patch;
    EmitJump(pw, (unsigned long long)st);
    if (WriteCodeBytes(at, patch, sizeof(patch))) {
        g_tailHooked = true;
        if (Log) Log("camera: position re-seated after the turn, no frame of lag");
    }
}

static void RemoveTailHook() {
    if (!g_tailHooked || !g_tailAt) return;
    WriteCodeBytes(g_tailAt, g_tailSaved, sizeof(g_tailSaved));
    g_tailHooked = false;
}

static void InstallPivotHook() {
    if (g_pivotHooked) return;
    g_pivotAt = ScanUnique(
        "0F 28 93 10 07 00 00 0F 28 DA 0F 28 C2 0F 28 CA 0F C6 CA 55 0F C6 DA FF "
        "0F C6 C2 AA 0F 59 8B 20 06 00 00 0F 59 9B 40 06 00 00 0F 59 83 30 06 00 00 "
        "0F 58 D8 0F C6 D2 00 0F 59 93 10 06 00 00 0F 58 CA 0F 58 D9",
        "camera look-at from the pivot offset");
    if (!g_pivotAt) return;
    unsigned char* st = (unsigned char*)VirtualAlloc(nullptr, 512, MEM_COMMIT | MEM_RESERVE,
                                                     PAGE_EXECUTE_READWRITE);
    if (!st) return;
    unsigned char* w = st;
    unsigned long long back = (unsigned long long)(g_pivotAt + PIVOT_BLOCK);
    // (No probe call here any more: it ran in third person too and called the
    // character's facing getter from inside the camera update - not a call
    // the game makes there - and third person got janky with it in.)
    void* flag = (void*)&g_pivotFromBody;
    *w++ = 0x50;                                   // push rax
    *w++ = 0x48; *w++ = 0xB8; memcpy(w, &flag, 8); w += 8;   // mov rax, &flag
    *w++ = 0x80; *w++ = 0x38; *w++ = 0x00;         // cmp byte [rax], 0
    *w++ = 0x58;                                   // pop rax
    *w++ = 0x75; unsigned char* jne = w++;         // jne body
    memcpy(w, g_pivotAt, PIVOT_BLOCK); w += PIVOT_BLOCK;     // the original math
    EmitJump(w, back);
    *jne = (unsigned char)(w - (jne + 1));
    // PivotLookAt(rbx) rewrites +0x650 as his position + the head's offset +
    // the eye step; then movaps xmm3,[rbx+0x650] makes it the look-at too.
    EmitCallC(w, (void*)&PivotLookAt);
    const unsigned char fromBody[] = { 0x0F, 0x28, 0x9B, 0x50, 0x06, 0x00, 0x00 };
    memcpy(w, fromBody, sizeof(fromBody)); w += sizeof(fromBody);
    EmitJump(w, back);
    FlushInstructionCache(GetCurrentProcess(), st, 512);

    memcpy(g_pivotSaved, g_pivotAt, sizeof(g_pivotSaved));
    unsigned char patch[16];
    unsigned char* pw = patch;
    EmitJump(pw, (unsigned long long)st);
    *pw++ = 0x90; *pw++ = 0x90;
    if (WriteCodeBytes(g_pivotAt, patch, sizeof(patch))) {
        g_pivotHooked = true;
        if (Log) Log("camera: look-at follows the pivot offset in first person");
    }
}

static void RemovePivotHook() {
    if (!g_pivotHooked || !g_pivotAt) return;
    WriteCodeBytes(g_pivotAt, g_pivotSaved, sizeof(g_pivotSaved));
    g_pivotHooked = false;
}

static void DriveHeadCamera(void* owner, float dt) {
    if (!g_headCamera || !g_eyeFn) { g_eyeHave = false; g_headHaveF = false; RestorePivotOffset(); return; }
    void* cam = g_cameraObject2;
    if (!cam) return;
    void* lookAt = FindLookAt(owner);
    if (!lookAt) return;
    __declspec(align(16)) float eye[8] = { 0 };
    __try {
        ((EyePointFn)g_eyeFn)(lookAt, eye);
    } __except (EXCEPTION_EXECUTE_HANDLER) { InterlockedIncrement(&g_eyeRejects); return; }
    float x = eye[0], y = eye[1], z = eye[2];
    InterlockedExchange(&g_eyeXMilli, (LONG)(x * 1000.0f));
    InterlockedExchange(&g_eyeYMilli, (LONG)(y * 1000.0f));
    InterlockedExchange(&g_eyeZMilli, (LONG)(z * 1000.0f));
    // Model space: eyes between ankle height and a little over two meters,
    // and never far from his feet sideways. Anything else is not this, and
    // the configurator's fixed height takes over again.
    if (x != x || y != y || z != z || y < 0.2f || y > 2.6f ||
        x < -1.5f || x > 1.5f || z < -1.5f || z > 1.5f) {
        InterlockedIncrement(&g_eyeRejects);
        return;
    }
    float target = y + g_headBias;
    // SIDEWAYS: never. FORWARD: only his lean, slowly.
    //
    // The head's side-to-side position sways with every step of the walk
    // cycles, and the game's own head look-at turns the head toward wherever
    // the view points, which moves the eye point every time the view turns.
    // Following either put that motion into the camera - and against a
    // camera that sways, the body looks like it jerks. Measured: his position
    // advances evenly every frame (2-3 cm at 144 fps, no stalls) in first
    // person exactly as in third person, so the motion was never his body's.
    // The lean into a run (+0.13 to +0.17 m, more at a sprint) is kept. At
    // 1.5/s it arrived too late: sprinting, his body ran ahead into the view.
    {
        float kz = 1.0f - expf(-dt * EYE_LEAN_FOLLOW);
        if (!g_eyeLeanHave) { g_eyeLean = z; g_eyeLeanHave = true; }
        else g_eyeLean += (z - g_eyeLean) * kz;
    }
    g_eyeModelX = 0.0f;
    g_eyeModelZ = g_eyeLean;
    if (!g_eyeHave) { g_eyeHeight = target; g_eyeHave = true; }
    g_eyeSide = 0.0f;
    g_eyeAhead = g_eyeForward;
    if (!g_offsetSaved) {
        __try {
            g_savedSide  = *(float*)((unsigned char*)cam + OFF_CAMERA_SIDE);
            g_savedAhead = *(float*)((unsigned char*)cam + OFF_CAMERA_FORWARD);
            g_offsetSaved = true;
        } __except (EXCEPTION_EXECUTE_HANDLER) { return; }
    }
    if (g_pivotHooked) {
        // PINNED TO THE HEAD BONE. The camera's pivot offset is given in HIS
        // frame and the game turns it into a world point with his own body
        // matrix (exe+0x49B8E5), so writing the head bone's model-space
        // position straight into it puts the pivot exactly on his head - no
        // smoothing, no heading of ours. EYE_AHEAD moves it from the head
        // bone's center to his eyes, along his head's own forward.
        // (Earlier this shook: the look-at and orbit came from two different
        // body matrices and the arm was dragged by the game's own follow.
        // Both are fixed - PivotLookAt makes the look-at this point and
        // PivotArm carries the arm rigidly - and the head look-at IK that fed
        // the camera back into the head is held neutral.)
        g_eyeVec[0] = g_eyeVec[1] = g_eyeVec[2] = g_eyeVec[3] = 0.0f;
        g_pivotFromBody = 1;
        // The head's jolts RELATIVE TO HIS BODY are taken out, nothing else.
        // His recording (new video.mp4, frames 100-111): on diagonals the
        // head bone swings and bobs with every step and a camera pinned to it
        // copied each jolt. Only the head's offset from his body is filtered
        // (HEAD_FILTER, about a tenth of a second); his body's position and
        // turning still move the camera exactly, so it cannot fall behind him.
        float kh = 1.0f - expf(-dt * HEAD_FILTER);
        // SIDEWAYS: NEVER. Strafing leans his head to the side, and when the
        // view turns mid-strafe the animation re-blends over a moment - the
        // pinned camera slid left/right with it "for a second" (his words:
        // strafe left, then move the camera). Height and forward still follow
        // the head bone, which keeps the camera on his head and out of his
        // body at a sprint.
        x = 0.0f;
        if (!g_headHaveF) { g_headF[0] = x; g_headF[1] = target; g_headF[2] = z; g_headHaveF = true; }
        else {
            g_headF[0] += (x - g_headF[0]) * kh;
            g_headF[1] += (target - g_headF[1]) * kh;
            g_headF[2] += (z - g_headF[2]) * kh;
        }
        __try {
            *(float*)((unsigned char*)cam + OFF_CAMERA_SIDE) = g_headF[0];
            *(float*)((unsigned char*)cam + OFF_CAMERA_FORWARD) = g_headF[2] + EYE_AHEAD;
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
        target = g_headF[1];
    }
    g_eyeHeight = target;
    __try { *(float*)((unsigned char*)cam + OFF_CAMERA_HEIGHT) = g_eyeHeight; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return; }
    InterlockedExchange64(&g_headWriteMs, (LONGLONG)GetTickCount64());
}

static void NoteTurnSelf(void* self) {
    InterlockedIncrement(&g_slot4Calls);
    __try {
        void* owner = *(void**)((unsigned char*)self + 0x08);
        if (!owner) return;

        // ONLY THE PLAYER.
        //
        // PlayerTurnCtrl is per character, not a singleton: this runs for
        // every character in the level, so most calls are some hollow. Eight
        // sessions of surveying "the turn object" were surveying whichever
        // character happened to update last, which is why a field moved
        // convincingly in one session and never moved in the next - it was a
        // different creature each time. The owner is compared against the
        // player the game singleton names, the same chain the DS1-in-DS2 work
        // established: [[exe+0x16148F0] + 0xD0].
        void* singleton = *(void**)(g_base + RVA_GAME_SINGLETON);
        if (!singleton) return;
        void* player = *(void**)((unsigned char*)singleton + OFF_PLAYER_IN_SINGLETON);
        if (!player) return;

        // owner == player is the expected relationship. If it never holds, the
        // owner may sit one field away from the player object rather than BE
        // it, so the link is searched for once and then used directly. Without
        // this the whole session is wasted on a single wrong guess about a
        // pointer relationship - which has now happened four times.
        bool mine;
        LONG link = InterlockedCompareExchange(&g_ownerLink, -2, -2);
        if (owner == player) { mine = true; if (link == -2) InterlockedExchange(&g_ownerLink, -1); }
        else if (link >= 0)  { mine = (*(void**)((unsigned char*)player + link) == owner); }
        else if (link == -2) {
            mine = false;
            for (size_t o = 0; o < 0x400; o += sizeof(void*)) {
                if (*(void**)((unsigned char*)player + o) == owner) {
                    InterlockedExchange(&g_ownerLink, (LONG)o);
                    if (Log) Log("survey: the player's turn owner is at player+0x%zX", o);
                    mine = true;
                    break;
                }
            }
        } else mine = false;

        if (!mine) { InterlockedIncrement(&g_otherCharacters); return; }
        InterlockedIncrement(&g_playerFrames);

        g_turnSelf = self;
        g_probeOwner = owner;
        void* obj = *(void**)((unsigned char*)owner + 0xB8);
        g_surveyObject = obj;
        if (!obj) return;

        ApplyHeadHide();


        float yaw;
        if (!CameraYawNow(&yaw)) { g_steering = false; return; }
        g_cameraYaw = yaw;
        InterlockedExchange((volatile LONG*)&g_cameraYawValid, 1);

        // Frame time, for the smooth return and the head camera.
        float dt = 1.0f / 60.0f;
        {
            LARGE_INTEGER nowQpc;
            QueryPerformanceCounter(&nowQpc);
            if (!g_qpcFreq.QuadPart) QueryPerformanceFrequency(&g_qpcFreq);
            if (g_qpcPrev.QuadPart && g_qpcFreq.QuadPart)
                dt = (float)(nowQpc.QuadPart - g_qpcPrev.QuadPart) / (float)g_qpcFreq.QuadPart;
            g_qpcPrev = nowQpc;
            if (dt < 0.0f) dt = 0.0f;
            if (dt > 0.1f) dt = 0.1f;
        }

        // Numbers for the survey line.
        __try {
            const float* cur = (const float*)((const unsigned char*)obj + 0x680);
            InterlockedExchange(&g_bodyYawMilli, (LONG)(atan2f(cur[0], cur[2]) * 1000.0f));
            InterlockedExchange(&g_speedMilli,
                (LONG)(*(const float*)((const unsigned char*)obj + 0x150) * 1000.0f));
            InterlockedExchange(&g_modeByte, *((const unsigned char*)obj + 0x119));
            InterlockedExchange(&g_turnModeSeen, *((const unsigned char*)obj + 0x9F));
        } __except (EXCEPTION_EXECUTE_HANDLER) {}

        // The head camera runs whether or not the facing is steered: it only
        // decides how high the eye sits.
        DriveHeadCamera(owner, dt);

        // First person off: give back the lock-on mode if it is ours, once,
        // and touch nothing else. Leaving it set is the "stuck in combat
        // stance" the V key used to leave behind.
        if (!g_enabled) {
            if (g_ownLockMode) {
                __try { *((unsigned char*)obj + 0x119) = 0; }
                __except (EXCEPTION_EXECUTE_HANDLER) {}
                g_ownLockMode = false;
            }
            g_steering = false;
            g_haveLastB0 = false;
            g_forceStrafe = 0;
            return;
        }

        // A REAL lock-on - the game set the mode and there is a target - is
        // the game's in full: it faces the target and aims its own rolls.
        if (RealLockOn(owner, obj)) {
            g_ownLockMode = false;
            g_steering = false;
            g_haveLastB0 = false;
            g_forceStrafe = 0;
            return;
        }

        // The stick, in world space, exactly as the dodge setter reads it
        // (input vtable +0x70, mode 5), and the dodge/sprint button (action 0,
        // the same query the game's own hold timer makes at exe+0x328D39).
        float stick[4] = { 0, 0, 0, 0 };
        // Not read any more: calling into the input object from here is not
        // something the game expects, and nothing needs it now.
        bool haveStick = false;
        float tilt = haveStick ? sqrtf(stick[0] * stick[0] + stick[2] * stick[2]) : 0.0f;
        float heldFor = DodgeButtonHeldFor(owner);
        bool button = heldFor >= 0.0f;
        g_buttonHeldFor = button ? heldFor : 0.0f;

        // SPRINT is the game's own: hold the button while moving and the
        // lock-on mode is released, so he runs at full sprint speed in the
        // stick direction exactly as he does without this mod. The lock-on
        // mode caps the sprint, which is why it cannot stay on through it.
        // "Moving" is the locomotion blend, obj+0x150: measured 0.00 still,
        // 0.30 walking, 1.00 running. The stick read (input +0x70, mode 5)
        // is NOT usable for this - measured near zero while walking - which
        // is why sprint never engaged and stayed capped.
        float blendNow = 0.0f;
        __try { blendNow = *(const float*)((const unsigned char*)obj + 0x150); }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
        // Hysteresis: a sprint starts after the hold time a roll never
        // reaches, and then lasts until the button is let go or he stops.
        // Without it the movement mode flipped every few frames - the body
        // turned toward the stick, then back - which is jank, not a sprint.
        //
        // "Moving" is his measured ground SPEED, from his position in the
        // camera's copy of his matrix (cam+0x640). The locomotion blend at
        // obj+0x150 cannot be used for it: it restarts from zero when the
        // movement mode changes, so the moment the sprint began the blend
        // said he had stopped, and the sprint ended two frames later -
        // measured, 2 to 8 sprint frames per half second with the button
        // held for over three seconds.
        float speed = GroundSpeed(dt);
        (void)blendNow; (void)tilt;
        bool sprinting;
        if (g_sprintOn) sprinting = g_strafe && button && speed > 0.4f;
        else            sprinting = g_strafe && button && g_buttonHeldFor > SPRINT_HOLD_S &&
                                    speed > 0.8f;
        g_sprintOn = sprinting;
        if (sprinting) InterlockedIncrement(&g_sprintFrames);

        bool free = EngineAllowsTurning(owner, obj);
        if (free) InterlockedIncrement(&g_freeFrames); else InterlockedIncrement(&g_busyFrames);

        // ROLL TRACE. Every frame of a roll, relative to the camera heading:
        // the stance byte, the roll direction field, the body's live facing,
        // the committed facing, the gate, and the turn mode. Three builds
        // guessed at the roll; this one measures it.
        if (g_traceFrames > 0 && Log) {
            float a = yaw + g_facingOffset;
            float liveT = 0.0f; bool okT = LiveFacingYaw(owner, &liveT);
            const float* b0 = (const float*)((unsigned char*)obj + 0xB0);
            const float* f6 = (const float*)((unsigned char*)obj + 0x680);
            float bAng = atan2f(b0[0], b0[2]), fAng = atan2f(f6[0], f6[2]);
            Log("roll %d f%02d: stance %u | B0 %+6.1f len %.2f | live %+6.1f%s | committed %+6.1f | free %d latch %ld | turnmode %u speed %.2f",
                g_traceRoll, 60 - g_traceFrames,
                (unsigned)*((unsigned char*)obj + 0x119),
                WrapAngle(bAng - a) * 57.2958f, sqrtf(b0[0] * b0[0] + b0[2] * b0[2]),
                WrapAngle(liveT - a) * 57.2958f, okT ? "" : "?",
                WrapAngle(fAng - a) * 57.2958f,
                free ? 1 : 0, (long)g_dodgeLatch,
                (unsigned)*((unsigned char*)obj + 0x9F), *(float*)((unsigned char*)obj + 0xA4));
            g_traceFrames--;
        }

        // A ROLL WAS AIMED if obj+0xB0 no longer holds what we left there:
        // only the dodge setters write it. Measured in the lock-on stance, the
        // setters ran six times while the identity test in NoteDodge matched
        // none of them, so the write itself is the signal.
        if (g_haveLastB0) {
            bool changed = false;
            __try { changed = memcmp((unsigned char*)obj + 0xB0, g_lastB0, sizeof(g_lastB0)) != 0; }
            __except (EXCEPTION_EXECUTE_HANDLER) {}
            if (changed) {
                g_sawBusy = false;
                InterlockedExchange64(&g_dodgeAtMs, (LONGLONG)GetTickCount64());
                InterlockedExchange(&g_dodgeLatch, 1);
                InterlockedIncrement(&g_rollsSeen);
                g_haveLastB0 = false;
                if (g_traceFrames == 0) { g_traceFrames = 60; g_traceRoll++; }
                if (g_ownLockMode) {
                    __try { *((unsigned char*)obj + 0x119) = 0; }
                    __except (EXCEPTION_EXECUTE_HANDLER) {}
                }
            }
        }
        if (g_dodgeLatch) {
            if (!free) g_sawBusy = true;
            ULONGLONG age = GetTickCount64() - (ULONGLONG)g_dodgeAtMs;
            if ((g_sawBusy && free) || age > DODGE_LATCH_MAX_MS) {
                g_dodgeLatch = 0;
                if (!g_sawBusy) InterlockedIncrement(&g_latchTimeouts);
            }
        }

        // THE LOCK-ON MODE (obj+0x119 = 1) is what walks him backwards and
        // sideways while he faces forward - the game's own strafe and
        // backpedal - and it is also what makes a roll use DodgeDirection,
        // the angle between obj+0xB0 and his facing, so a roll goes left,
        // right or back while he keeps facing the camera. It stays set the
        // whole time first person is on (a roll reads it when it starts),
        // except while sprinting.
        __try {
            unsigned char* mode = (unsigned char*)obj + 0x119;
            g_forceStrafe = (g_strafe && !sprinting && !g_dodgeLatch) ? 1 : 0;
            if (g_strafe && !sprinting && !g_dodgeLatch) {
                if (*mode == 0) *mode = 1;
                g_ownLockMode = true;
            } else if (g_dodgeLatch && g_ownLockMode) {
                // Keep the stance off for the whole roll; ownership is kept
                // so it comes back the moment the roll ends.
                *mode = 0;
            } else if (g_ownLockMode && free) {
                *mode = 0;
                g_ownLockMode = false;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}

        if (g_dodgeLatch || !free || sprinting) {
            g_bodyLocked = false;
            // A roll, a backstep, an attack, a ladder, a lever, a door, a
            // sprint: the game aims the body itself. Nothing is written.
            if (g_steering) g_handsOffAt = GetTickCount64();
            g_haveTurnPrev = false;
            g_steering = false;
            return;
        }

        // THE ROLL DIRECTION is the game's. The dodge setters write the stick
        // there the moment a roll or backstep is chosen (measured: back, left
        // and right rolls stored vectors at -180, -90 and +90 degrees from the
        // facing). Between rolls it is held at the facing; the latch above
        // sees the setter's write and keeps it from being overwritten.
        __try {
            float a = yaw + g_facingOffset;
            float* b = (float*)((unsigned char*)obj + 0xB0);
            b[0] = sinf(a); b[1] = 0.0f; b[2] = cosf(a); b[3] = 0.0f;
            memcpy(g_lastB0, b, sizeof(g_lastB0));
            g_haveLastB0 = true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {}

        // STEER, facing where the camera looks.
        //
        // a is the facing angle in the facing field's own convention: the
        // camera basis read at +0x510 is its RIGHT vector, so -90 turns it
        // into forward (measured).
        float target = yaw + g_facingOffset;
        float live;
        bool haveLive = LiveFacingYaw(owner, &live);

        if (!g_steering) {
            // Coming back from a roll or any action: start from where the body
            // actually IS, and swing to the camera smoothly rather than
            // snapping in one frame.
            g_steerYaw = haveLive ? WrapAngle(live - g_liveOffset) : target;
            g_caughtUp = !haveLive;
            // A gap of a few frames is the engine's gate flickering, not an
            // action: easing back from it is a visible lag-and-catch-up, the
            // jerk seen while turning mid-strafe. Only a real action (longer
            // than a fifth of a second) eases.
            // (It still starts from where his body is and follows at the
            // normal rate, so even the short gap is not a jump.)
            if (GetTickCount64() - g_handsOffAt < 200) g_caughtUp = true;
            g_steering = true;
        }

        if (g_caughtUp) {
            // FOLLOW, DO NOT SNAP. Snapping him to the camera's exact heading
            // every frame turned his body in the mouse's own uneven steps, and
            // the strafe and backpedal animations re-blended on every one:
            // the body jank (his position was measured steady, about a
            // centimeter of unevenness). He now turns toward the view at a
            // fast, even rate - a twentieth of a second to close most of any
            // gap - and never trails it by more than a quarter turn.
            // HIS BODY TURNS EXACTLY WITH THE VIEW.
            //
            // A body that trails the view (tried: 9/s moving, feet planted to
            // 50 deg standing) swings his shoulders and neck across the
            // screen whenever the view turns - seen frame by frame in his
            // recording (2026-09-23 15:19, frames 150-161: the ground barely
            // moves while his shoulder jumps across the view). With the torso
            // locked under the view that cannot happen. What made the locked
            // body feel "instant" before was the head look-at bending his neck
            // with every mouse move, which is now held neutral.
            g_steerYaw = target;
            g_bodyLocked = true;
        } else {
            float diff = WrapAngle(target - g_steerYaw);
            // Ease out, with a floor so it always finishes: a quarter turn
            // takes about a tenth of a second, a half turn about a fifth.
            float step = diff * (1.0f - expf(-dt * RETURN_EASE));
            float minStep = RETURN_MIN_RATE * dt;
            float ad = fabsf(diff);
            if (fabsf(step) < minStep) step = (diff < 0.0f) ? -minStep : minStep;
            if (ad <= fabsf(step) || ad < 0.0175f) { g_steerYaw = target; g_caughtUp = true; }
            else g_steerYaw = WrapAngle(g_steerYaw + step);
        }

        __try {
            float* f = (float*)((unsigned char*)obj + 0x680);
            f[0] = sinf(g_steerYaw);
            f[2] = cosf(g_steerYaw);
            *(unsigned long long*)((unsigned char*)obj + 0x4C0) |= 0x200000ull;
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
        InterlockedIncrement(&g_setOverridden);

        // Learn the constant difference, if any, between the engine's live
        // facing and the value we write, while the two are settled and the
        // view is not swinging. It is what the smooth return starts from, so
        // a convention mismatch cannot turn into a visible swing.
        if (haveLive && g_caughtUp) {
            float fj = fabsf(WrapAngle(live - g_steerYaw - g_liveOffset));
            if (fj > g_facingJitterMax) g_facingJitterMax = fj;
            // Does his body turn by what we asked last frame? A difference
            // here is something else in the game turning him too.
            if (g_haveTurnPrev) {
                float liveStep = WrapAngle(live - g_prevLiveYaw);
                float askStep  = WrapAngle(g_prevAskYaw - g_prevPrevAskYaw);
                float fight = fabsf(liveStep - askStep);
                if (fight > g_turnFightMax) g_turnFightMax = fight;
            }
            g_prevLiveYaw = live;
            g_prevPrevAskYaw = g_prevAskYaw;
            g_prevAskYaw = g_steerYaw;
            g_haveTurnPrev = true;
            float camStep = fabsf(WrapAngle(yaw - g_prevCamYaw));
            if (camStep < 0.01f) {
                float d = WrapAngle(live - g_steerYaw);
                g_liveOffset = WrapAngle(g_liveOffset + WrapAngle(d - g_liveOffset) * 0.05f);
                InterlockedExchange(&g_liveOffsetMilli, (LONG)(g_liveOffset * 1000.0f));
            }
        }
        g_prevCamYaw = yaw;
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// One trampoline per candidate. Each restores its own function and returns to
// it, so the very first call runs the real function unmodified.
static void CountAndRestore(int which) {
    Candidate& c = g_cands[which];
    InterlockedIncrement(&c.calls);
    if (c.hooked) {
        c.hooked = false;
        WriteCodeBytes(c.at, c.saved, sizeof(c.saved));
    }
}

// The stubs cannot simply return - they must continue into the function they
// interrupted, with every register and the stack exactly as the caller left
// them. Doing that from C is not possible, so each stub is a tiny piece of
// machine code built at runtime: save the volatile registers, call the
// counter, restore them, then jump to the now-restored function entry.
static unsigned char* g_stubs = nullptr;
static const size_t STUB_SIZE = 96;

static unsigned char* BuildStub(int which, unsigned char* target) {
    if (!g_stubs) {
        g_stubs = (unsigned char*)VirtualAlloc(nullptr, STUB_SIZE * 8,
                                               MEM_COMMIT | MEM_RESERVE,
                                               PAGE_EXECUTE_READWRITE);
        if (!g_stubs) return nullptr;
    }
    unsigned char* s = g_stubs + STUB_SIZE * which;
    unsigned char* w = s;
    // Preserve the argument registers the interrupted function still needs.
    const unsigned char save[] = {
        0x51,                          // push rcx
        0x52,                          // push rdx
        0x41, 0x50,                    // push r8
        0x41, 0x51,                    // push r9
        0x48, 0x83, 0xEC, 0x28         // sub rsp,0x28  (shadow space, aligned)
    };
    memcpy(w, save, sizeof(save)); w += sizeof(save);
    // mov ecx, which ; movabs rax, CountAndRestore ; call rax
    *w++ = 0xB9; *(int*)w = which; w += 4;
    *w++ = 0x48; *w++ = 0xB8;
    void* fn = (void*)&CountAndRestore;
    memcpy(w, &fn, 8); w += 8;
    *w++ = 0xFF; *w++ = 0xD0;
    const unsigned char restore[] = {
        0x48, 0x83, 0xC4, 0x28,        // add rsp,0x28
        0x41, 0x59,                    // pop r9
        0x41, 0x58,                    // pop r8
        0x5A,                          // pop rdx
        0x59                           // pop rcx
    };
    memcpy(w, restore, sizeof(restore)); w += sizeof(restore);
    // movabs rax, target ; jmp rax
    *w++ = 0x48; *w++ = 0xB8;
    memcpy(w, &target, 8); w += 8;
    *w++ = 0xFF; *w++ = 0xE0;
    FlushInstructionCache(GetCurrentProcess(), s, STUB_SIZE);
    return s;
}

// The slot 4 stub. Unlike the counters this one STAYS installed, so it must
// preserve everything the function it precedes will use - including xmm1,
// which is slot 4's float argument and which a plain C call would destroy.
static unsigned char* g_slot4At = nullptr;
// FIFTEEN bytes, not fourteen. The patch needs 14, but slot 4's fourth
// instruction ends at 15, and a patch that splits an instruction leaves three
// bytes of its tail to be executed as whatever they happen to decode to. The
// extra byte is overwritten with a nop so the patched site stays decodable.
static unsigned char  g_slot4Saved[15];
static bool           g_slot4Hooked = false;

static unsigned char* BuildTurnStub(unsigned char* target) {
    unsigned char* s = (unsigned char*)VirtualAlloc(nullptr, 128,
                                                    MEM_COMMIT | MEM_RESERVE,
                                                    PAGE_EXECUTE_READWRITE);
    if (!s) return nullptr;
    unsigned char* w = s;
    const unsigned char save[] = {
        0x51,                               // push rcx
        0x52,                               // push rdx
        0x41, 0x50,                         // push r8
        0x41, 0x51,                         // push r9
        0x48, 0x83, 0xEC, 0x38,             // sub rsp,0x38 (shadow + xmm slot)
        0x0F, 0x11, 0x4C, 0x24, 0x20        // movups [rsp+0x20], xmm1
    };
    memcpy(w, save, sizeof(save)); w += sizeof(save);
    // rcx already holds `self`, which is what NoteTurnSelf takes.
    *w++ = 0x48; *w++ = 0xB8;
    void* fn = (void*)&NoteTurnSelf;
    memcpy(w, &fn, 8); w += 8;
    *w++ = 0xFF; *w++ = 0xD0;               // call rax
    const unsigned char restore[] = {
        0x0F, 0x10, 0x4C, 0x24, 0x20,       // movups xmm1, [rsp+0x20]
        0x48, 0x83, 0xC4, 0x38,             // add rsp,0x38
        0x41, 0x59,                         // pop r9
        0x41, 0x58,                         // pop r8
        0x5A,                               // pop rdx
        0x59                                // pop rcx
    };
    memcpy(w, restore, sizeof(restore)); w += sizeof(restore);

    // Run the bytes the patch replaced, then continue past them.
    //
    // THE TAIL JUMP MUST NOT USE RAX. The relocated prologue is
    //     mov rax, rsp ; mov [rax+0x10], rbx ; ... ; mov [rax+0x20], rdi
    // and slot 4 goes on using RAX as its saved stack pointer: at +0x23 it
    // does `movaps [rax-0x38], xmm6`. A `movabs rax, cont; jmp rax` tail
    // overwrites exactly that value with a code address, so the movaps writes
    // 16 bytes into the executable image and the game dies with an access
    // violation. That is the crash this build caused, and the Windows crash
    // record named the instruction outright: fault at exe+0x38A493, which IS
    // that movaps. Reading the record first is what found it in one step.
    //
    // A push/ret tail jumps without touching a single register.
    memcpy(w, g_slot4Saved, sizeof(g_slot4Saved)); w += sizeof(g_slot4Saved);
    void* cont = target + sizeof(g_slot4Saved);
    unsigned long long c = (unsigned long long)cont;
    *w++ = 0x68; *(unsigned int*)w = (unsigned int)(c & 0xFFFFFFFF); w += 4;
    *w++ = 0xC7; *w++ = 0x44; *w++ = 0x24; *w++ = 0x04;
    *(unsigned int*)w = (unsigned int)(c >> 32); w += 4;
    *w++ = 0xC3;                            // ret -> continues at cont
    FlushInstructionCache(GetCurrentProcess(), s, 128);
    return s;
}

// The DODGE hook.
//
// PlayerDodgeCtrl's vtable (0x1410E53E8) slots 4 and 5 are exe+0x38E440 and
// exe+0x38E5D0 - the very two functions chased at the start of this work and
// wrongly called dead. They are not dead and they are not the facing: they are
// the ROLL. Slot 4 fetches the stick direction in WORLD space (it calls
// [rax+0x70] with r8d=5) and stores it at [rdi+0xB0], where
// rdi = [[self+0x30] + 0xB8] - the dodge object, which has no route from
// PlayerTurnCtrl. So it is captured here, from the function that owns it.
static unsigned char* g_dodgeAt = nullptr;
static unsigned char  g_dodgeSaved[16];
static bool           g_dodgeHooked = false;
static volatile LONG  g_dodgeCalls = 0;

// Both setters (slot 4, exe+0x38E440, and slot 5, exe+0x38E5D0) land here,
// on the game thread, BEFORE the setter runs. The roll then belongs to the
// game until it is over: the turn hook sees the latch and writes nothing, so
// the setter's stick direction at obj+0xB0 stands, the dodge animation
// parameters are computed from it, and he rolls, backsteps and turns exactly
// as he would without this mod.
static void NoteDodge(void* self) {
    InterlockedIncrement(&g_dodgeCalls);
    __try {
        void* o = *(void**)((unsigned char*)self + 0x30);
        if (!o) return;
        void* dodge = *(void**)((unsigned char*)o + 0xB8);
        if (!dodge) return;
        g_dodgeObject = dodge;
        // NOT filtered by object any more: in the lock-on stance the test
        // "dodge object == the player's turn object" matched none of six
        // real rolls. PlayerDodgeCtrl is the player's class.
        //
        // THE ROLL IS THE GAME'S NORMAL ROLL. The stance is dropped before
        // the setter even runs, so the roll is chosen exactly as it is
        // without this mod: he turns to the stick and rolls that way. In the
        // lock-on stance with no target every roll went right whatever the
        // stick said, even with the correct direction in obj+0xB0.
        if (g_ownLockMode) {
            void* chr = (void*)g_surveyObject;
            if (chr) *((unsigned char*)chr + 0x119) = 0;
        }
        g_sawBusy = false;
        g_forceStrafe = 0;
        InterlockedExchange64(&g_dodgeAtMs, (LONGLONG)GetTickCount64());
        InterlockedExchange(&g_dodgeLatch, 1);
        InterlockedIncrement(&g_rollsSeen);
        if (g_traceFrames == 0) { g_traceFrames = 60; g_traceRoll++; }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// A counting stub that preserves everything and continues into the function.
// The tail is push/ret, which touches NO register: a movabs rax/jmp rax tail
// destroyed the stack pointer a relocated prologue had just saved in rax and
// crashed the game outright. See the note on the turn stub.
static unsigned char* BuildNoteStub(unsigned char* target, void* fn,
                                    const unsigned char* saved, size_t savedLen) {
    unsigned char* st = (unsigned char*)VirtualAlloc(nullptr, 128,
                                                     MEM_COMMIT | MEM_RESERVE,
                                                     PAGE_EXECUTE_READWRITE);
    if (!st) return nullptr;
    unsigned char* w = st;
    const unsigned char save[] = {
        0x51, 0x52, 0x41, 0x50, 0x41, 0x51,
        0x48, 0x83, 0xEC, 0x38,
        0x0F, 0x11, 0x4C, 0x24, 0x20
    };
    memcpy(w, save, sizeof(save)); w += sizeof(save);
    *w++ = 0x48; *w++ = 0xB8;
    memcpy(w, &fn, 8); w += 8;
    *w++ = 0xFF; *w++ = 0xD0;
    const unsigned char rest[] = {
        0x0F, 0x10, 0x4C, 0x24, 0x20,
        0x48, 0x83, 0xC4, 0x38,
        0x41, 0x59, 0x41, 0x58, 0x5A, 0x59
    };
    memcpy(w, rest, sizeof(rest)); w += sizeof(rest);
    memcpy(w, saved, savedLen); w += savedLen;
    unsigned long long c = (unsigned long long)(target + savedLen);
    *w++ = 0x68; *(unsigned int*)w = (unsigned int)(c & 0xFFFFFFFF); w += 4;
    *w++ = 0xC7; *w++ = 0x44; *w++ = 0x24; *w++ = 0x04;
    *(unsigned int*)w = (unsigned int)(c >> 32); w += 4;
    *w++ = 0xC3;
    FlushInstructionCache(GetCurrentProcess(), st, 128);
    return st;
}

static void InstallLocomotionHook() {
    if (g_locoHooked) return;
    // The setter, found by its own bytes so nothing is hardcoded.
    g_locoAt = ScanUnique(
        "48 8B C4 48 89 58 10 48 89 70 18 48 89 78 20 55 41 54 41 55 41 56 41 57 "
        "48 8D 6C 24 90 48 81 EC", "locomotion parameters");
    if (!g_locoAt) return;
    __try { memcpy(g_locoSaved, g_locoAt, sizeof(g_locoSaved)); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return; }
    unsigned char* stub = BuildNoteStub(g_locoAt, (void*)&NoteLocomotion,
                                        g_locoSaved, sizeof(g_locoSaved));
    if (!stub) return;
    unsigned char patch[16];
    memset(patch, 0x90, sizeof(patch));
    patch[0] = 0x48; patch[1] = 0xB8;
    memcpy(patch + 2, &stub, sizeof(stub));
    patch[10] = 0xFF; patch[11] = 0xE0;
    if (WriteCodeBytes(g_locoAt, patch, sizeof(patch))) {
        g_locoHooked = true;
        if (Log) Log("strafe: locomotion hooked, IsLockOn will be set on the "
                     "player's animation graph only");
    }
}

static void RemoveLocomotionHook() {
    if (!g_locoHooked || !g_locoAt) return;
    WriteCodeBytes(g_locoAt, g_locoSaved, sizeof(g_locoSaved));
    g_locoHooked = false;
}

static void InstallDodgeHook() {
    if (g_dodgeHooked) return;
    g_dodgeAt = ScanUnique(
        "48 89 5C 24 10 48 89 6C 24 18 56 57 41 54 41 56 41 57 48 83 EC 40 "
        "48 8B 05 ?? ?? ?? ?? 48 33 C4", "dodge direction (PlayerDodgeCtrl slot 4)");
    if (!g_dodgeAt) return;
    __try { memcpy(g_dodgeSaved, g_dodgeAt, sizeof(g_dodgeSaved)); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return; }
    unsigned char* stub = BuildNoteStub(g_dodgeAt, (void*)&NoteDodge,
                                        g_dodgeSaved, sizeof(g_dodgeSaved));
    if (!stub) return;
    unsigned char patch[16];
    memset(patch, 0x90, sizeof(patch));
    patch[0] = 0x48; patch[1] = 0xB8;
    memcpy(patch + 2, &stub, sizeof(stub));
    patch[10] = 0xFF; patch[11] = 0xE0;
    if (WriteCodeBytes(g_dodgeAt, patch, sizeof(patch))) {
        g_dodgeHooked = true;
        if (Log) Log("dodge: watching the roll direction");
    }
}

// The second setter, slot 5. Its prologue is three 5-byte stores, so the
// patch takes exactly 15 bytes and never splits an instruction.
static unsigned char* g_dodge2At = nullptr;
static unsigned char  g_dodge2Saved[15];
static bool           g_dodge2Hooked = false;

static void InstallDodge2Hook() {
    if (g_dodge2Hooked) return;
    g_dodge2At = ScanUnique(
        "48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 41 56 41 57 48 83 EC 40 "
        "48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 30 48 8B E9 48 8B 49 30",
        "dodge direction (PlayerDodgeCtrl slot 5)");
    if (!g_dodge2At) return;
    __try { memcpy(g_dodge2Saved, g_dodge2At, sizeof(g_dodge2Saved)); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return; }
    unsigned char* stub = BuildNoteStub(g_dodge2At, (void*)&NoteDodge,
                                        g_dodge2Saved, sizeof(g_dodge2Saved));
    if (!stub) return;
    unsigned char patch[15];
    memset(patch, 0x90, sizeof(patch));
    patch[0] = 0x48; patch[1] = 0xB8;
    memcpy(patch + 2, &stub, sizeof(stub));
    patch[10] = 0xFF; patch[11] = 0xE0;
    if (WriteCodeBytes(g_dodge2At, patch, sizeof(patch))) {
        g_dodge2Hooked = true;
        if (Log) Log("dodge: watching the second roll setter");
    }
}

static void RemoveDodgeHook() {
    if (g_dodge2Hooked && g_dodge2At) {
        WriteCodeBytes(g_dodge2At, g_dodge2Saved, sizeof(g_dodge2Saved));
        g_dodge2Hooked = false;
    }
    if (!g_dodgeHooked || !g_dodgeAt) return;
    WriteCodeBytes(g_dodgeAt, g_dodgeSaved, sizeof(g_dodgeSaved));
    g_dodgeHooked = false;
}

static void InstallTurnSurvey() {
    if (g_slot4Hooked) return;
    g_slot4At = ScanUnique(
        "48 8B C4 48 89 58 10 48 89 70 18 48 89 78 20 55 41 54 41 55 41 56 41 57 "
        "48 8D 68 A1", "turn survey site (PlayerTurnCtrl slot 4)");
    if (!g_slot4At) return;
    __try { memcpy(g_slot4Saved, g_slot4At, sizeof(g_slot4Saved)); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return; }
    // The first 15 bytes of slot 4 are four register saves - no relative
    // operands - so they can be copied into the stub and run there unchanged.
    unsigned char* stub = BuildTurnStub(g_slot4At);
    if (!stub) return;
    unsigned char patch[15] = { 0x48, 0xB8, 0,0,0,0,0,0,0,0, 0xFF, 0xE0, 0x90, 0x90, 0x90 };
    memcpy(patch + 2, &stub, sizeof(stub));
    if (WriteCodeBytes(g_slot4At, patch, sizeof(patch))) {
        g_slot4Hooked = true;
        if (Log) Log("survey: watching the player's per-frame turn update");
    }
}

static void RemoveTurnSurvey() {
    if (!g_slot4Hooked || !g_slot4At) return;
    WriteCodeBytes(g_slot4At, g_slot4Saved, sizeof(g_slot4Saved));
    g_slot4Hooked = false;
    if (Log) Log("survey: turn update restored - %ld updates, %ld the PLAYER, "
                 "%ld other characters, %ld facing writes",
                 g_slot4Calls, g_playerFrames, g_otherCharacters, g_setOverridden);
}

static void InstallCounters() {
    for (int i = 0; i < CAND_COUNT; i++) {
        Candidate& c = g_cands[i];
        c.at = ScanUnique(c.sig, c.what);
        if (!c.at) continue;
        unsigned char* stub = BuildStub(i, c.at);
        if (!stub) { if (Log) Log("counter: no memory for %s", c.what); continue; }
        __try { memcpy(c.saved, c.at, sizeof(c.saved)); }
        __except (EXCEPTION_EXECUTE_HANDLER) { continue; }
        unsigned char patch[14] = { 0x48, 0xB8, 0,0,0,0,0,0,0,0, 0xFF, 0xE0, 0x90, 0x90 };
        memcpy(patch + 2, &stub, sizeof(stub));
        if (WriteCodeBytes(c.at, patch, sizeof(patch))) {
            c.hooked = true;
            if (Log) Log("counter: watching %s at exe+0x%llX", c.what,
                         (unsigned long long)(c.at - (unsigned char*)g_base));
        }
    }
}

// The survey report. Snapshots the object slot 4 works on and names the
// offsets that MOVED since the last tick, showing each as an angle when it
// looks like one and as a raw float otherwise. What makes this usable is that
// the object is identified - it is whatever the player's own per-frame turn
// update is holding - so an offset here means something, unlike a bare offset
// matched across the whole executable.
static const size_t SURVEY_BYTES = 0x800;
static float g_surveyPrev[SURVEY_BYTES / 4];
static bool  g_surveyHave = false;

// Lock-on differ.
//
// Strafing - backpedalling and side-stepping while still facing forward - is
// what the game already does in lock-on. The difference between normal and
// lock-on movement is some state on the character, and rather than deduce
// which, both states are SNAPSHOT and compared: hold a snapshot while not
// locked on, take another while locked on, and report every byte that differs.
// That names the flag in one session instead of a session per guess.
static unsigned char g_lockSnapA[0x800];
static unsigned char g_lockSnapB[0x800];
static bool g_haveA = false, g_haveB = false;

static void ReportLockDiff(void* obj) {
    if (!obj) return;
    unsigned char now[0x800];
    __try { memcpy(now, obj, sizeof(now)); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return; }
    // The first snapshot is the baseline; every later one is compared against
    // it and the bytes that changed are listed. Walking around normally
    // changes little; toggling lock-on changes the flag we are looking for.
    if (!g_haveA) { memcpy(g_lockSnapA, now, sizeof(now)); g_haveA = true; return; }
    char line[900]; int used = 0, shown = 0;
    for (size_t i = 0; i < sizeof(now) && shown < 24; i++) {
        if (now[i] == g_lockSnapA[i]) continue;
        // Skip the float-heavy regions that change constantly: positions,
        // timers and the facing we ourselves write.
        if (i >= 0x660 && i < 0x700) continue;
        if (i >= 0x140 && i < 0x180) continue;
        int n = _snprintf_s(line + used, sizeof(line) - used, _TRUNCATE,
                            "%s+0x%03X:%02X>%02X", shown ? " " : "",
                            (unsigned)i, g_lockSnapA[i], now[i]);
        if (n <= 0) break;
        used += n; shown++;
    }
    if (shown && Log) Log("lockdiff: %s", line);
    memcpy(g_lockSnapA, now, sizeof(now));
}

// The anchors.
//
// The address that hid the head was a heap address and is worthless on its
// own - the heap moves every launch. It becomes permanent the moment it is
// expressed as an OFFSET from something the mod can find again, and these are
// the objects the mod resolves every frame. Printed together, any address
// found in a debugger can be converted: offset = thatAddress - whichever of
// these it sits inside.
// HIDE THE HEAD - the offset, at last, instead of a guess.
//
// The user found, in a live session, that writing NaN to one address hid the
// head AND the helmet completely. That address was 00007FF3F559A27C and the
// player object in the same session was 00007FF3F5599A40, so it is
//
//     player + 0x83C
//
// which is a fixed offset and works on every launch, unlike the raw address.
// One float hiding two meshes is the giveaway that it belongs to the HEAD
// BONE, which the head mesh, the hair and the helmet are all skinned to -
// every earlier attempt was aimed at model parts, the wrong object entirely,
// and one of them stretched the character because nulling a single part's
// transform drags the skin to its neighbors.
//
// It is restored on the way out, so turning it off puts the head straight
// back. The original is captured before the first write, never after.
static const size_t OFF_HEAD_IN_PLAYER = 0x83C;
static float g_headOriginal = 0.0f;
static bool  g_headTaken = false;

static void ApplyHeadHide() {
    void* player = PlayerObject();
    if (!player) return;
    float* v = (float*)((unsigned char*)player + OFF_HEAD_IN_PLAYER);
    __try {
        if (g_hideHead) {
            if (!g_headTaken) {
                g_headOriginal = *v;
                // Never capture a NaN as "the original" - if a previous write
                // is still standing, restoring it would restore the hiding.
                if (g_headOriginal != g_headOriginal) return;
                g_headTaken = true;
                if (Log) Log("head: hiding via player+0x%zX (was %.3f)",
                             OFF_HEAD_IN_PLAYER, g_headOriginal);
            }
            const unsigned int qnan = 0x7FC00000u;
            memcpy(v, &qnan, 4);
        } else if (g_headTaken) {
            *v = g_headOriginal;
            g_headTaken = false;
            if (Log) Log("head: restored to %.3f", g_headOriginal);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

static void ReportAnchors() {
    if (!Log) return;
    static DWORD last = 0;
    DWORD now = GetTickCount();
    if (now - last < 3000) return;
    last = now;
    Log("anchors: character %p | player %p | model %p | camera %p",
        (void*)g_surveyObject, PlayerObject(), (void*)g_playerOwner,
        (void*)g_cameraObject2);
}

static void ReportSurvey() {
    ReportAnchors();
    void* obj = g_surveyObject;
    if (!obj) {
        if (Log) Log("survey: no player object yet - %ld turn updates, %ld were "
                     "the player, %ld were other characters",
                     g_slot4Calls, g_playerFrames, g_otherCharacters);
        return;
    }
    static float now[SURVEY_BYTES / 4];
    __try { memcpy(now, obj, SURVEY_BYTES); }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        if (Log) Log("survey: object unreadable this tick");
        g_surveyHave = false;
        return;
    }
    if (!g_surveyHave) {
        memcpy(g_surveyPrev, now, sizeof(now));
        g_surveyHave = true;
        if (Log) Log("survey: baseline taken on the player's turn object %p "
                     "(%ld frames) - now turn on the spot", obj, g_slot4Calls);
        return;
    }
    // The heading is chosen ONLY by the per-frame continuity test in
    // FindHeading, which runs on the game thread inside the player's own turn
    // update. A second chooser used to live here, on the 500 ms thread, using
    // the discredited "agrees with the camera" rule - and it WON the race,
    // locking the offset onto +0x77C, a field that merely happened to sit near
    // the view angle. Two owners for one decision, and the wrong one spoke
    // first. One owner per value.

    char line[1400];
    int used = 0, shown = 0;
    for (size_t i = 0; i < SURVEY_BYTES / 4 && shown < 16; i++) {
        float v = now[i], was = g_surveyPrev[i];
        if (v != v || was != was) continue;
        float dv = v - was; if (dv < 0) dv = -dv;
        if (dv < 0.002f) continue;
        // Only values in a plausible range for an angle or a unit component;
        // anything huge is a position or a timer, not a heading.
        if (v < -7.0f || v > 7.0f) continue;
        int n = _snprintf_s(line + used, sizeof(line) - used, _TRUNCATE,
                            "%s+0x%03X=%+.3f", shown ? " " : "",
                            (unsigned)(i * 4), v);
        if (n <= 0) break;
        used += n; shown++;
    }
    memcpy(g_surveyPrev, now, sizeof(now));
    if (!Log) return;
    if (shown)
        Log("survey: cam %+.1f | body %+.1f | ASKED %+.1f | blend %.2f | mode %u forced %ld | yield %d | turnmode %u | prio %ld | %s",
            g_cameraYaw * 57.2957795f,
            (float)InterlockedCompareExchange(&g_bodyYawMilli, 0, 0) / 1000.0f * 57.2957795f,
            (float)InterlockedCompareExchange(&g_reqMilli, 0, 0) / 1000.0f * 57.2957795f,
            (float)InterlockedCompareExchange(&g_speedMilli, 0, 0) / 1000.0f,
            (unsigned)InterlockedCompareExchange(&g_modeByte, 0, 0),
            g_modeForced,
            g_yielding ? 1 : 0,
            (unsigned)InterlockedCompareExchange(&g_turnModeSeen, 0, 0),
            InterlockedCompareExchange(&g_lastPriority, 0, 0), line);
    else
        Log("survey: cam %+.1f | body %+.1f | ASKED %+.1f | blend %.2f | mode %u forced %ld | yield %d | turnmode %u | prio %ld",
            g_cameraYaw * 57.2957795f,
            (float)InterlockedCompareExchange(&g_bodyYawMilli, 0, 0) / 1000.0f * 57.2957795f,
            (float)InterlockedCompareExchange(&g_reqMilli, 0, 0) / 1000.0f * 57.2957795f,
            (float)InterlockedCompareExchange(&g_speedMilli, 0, 0) / 1000.0f,
            (unsigned)InterlockedCompareExchange(&g_modeByte, 0, 0),
            g_modeForced,
            g_yielding ? 1 : 0,
            (unsigned)InterlockedCompareExchange(&g_turnModeSeen, 0, 0),
            InterlockedCompareExchange(&g_lastPriority, 0, 0));
}

static void ReportCounters() {
    if (!Log) return;
    for (int i = 0; i < CAND_COUNT; i++)
        Log("counter: %-30s entered %s", g_cands[i].what,
            g_cands[i].at ? (g_cands[i].calls ? "YES" : "no") : "(not found)");
}

static void RemoveCounters() {
    for (int i = 0; i < CAND_COUNT; i++) {
        Candidate& c = g_cands[i];
        if (c.hooked && c.at) { c.hooked = false; WriteCodeBytes(c.at, c.saved, sizeof(c.saved)); }
    }
}

static bool FindSetFacing() {
    g_setFacing = ScanUnique(SIG_SET_FACING, "SetFacing");
    return g_setFacing != nullptr;
}

static bool WriteCodeBytes(void* at, const void* bytes, size_t n) {
    DWORD old;
    if (!VirtualProtect(at, n, PAGE_EXECUTE_READWRITE, &old)) return false;
    bool ok = false;
    __try {
        memcpy(at, bytes, n);
        ok = (memcmp(at, bytes, n) == 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
    DWORD ignored;
    VirtualProtect(at, n, old, &ignored);
    FlushInstructionCache(GetCurrentProcess(), at, n);
    return ok;
}

static void InstallHook() {
    if (g_hooked || !g_setFacing) return;
    __try {
        memcpy(g_setFacingOrig, g_setFacing, sizeof(g_setFacingOrig));
        g_setFacingSaved = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (Log) Log("first person: could not read SetFacing - NOT hooked");
        return;
    }
    // movabs rax, <detour> ; jmp rax
    unsigned char patch[14] = { 0x48, 0xB8, 0,0,0,0,0,0,0,0, 0xFF, 0xE0, 0x90, 0x90 };
    void* detour = (void*)&DetourSetFacing;
    memcpy(patch + 2, &detour, sizeof(detour));
    if (WriteCodeBytes(g_setFacing, patch, sizeof(patch))) {
        g_hooked = true;
        if (Log) Log("first person: SetFacing hooked at exe+0x%llX",
                     (unsigned long long)(g_setFacing - (unsigned char*)g_base));
    } else {
        if (Log) Log("first person: could not patch SetFacing - NOT hooked");
    }
}

static void RemoveHook() {
    if (!g_hooked || !g_setFacing || !g_setFacingSaved) return;
    WriteCodeBytes(g_setFacing, g_setFacingOrig, sizeof(g_setFacingOrig));
    g_hooked = false;
    LONG link = InterlockedCompareExchange(&g_playerLinkOffset, 0, 0);
    if (Log) {
        if (link == -2)
            Log("first person: SetFacing restored (%ld calls, %ld overridden) - "
                "the player was never among them, and no link to the player "
                "object was found in either direction",
                g_setCalls, g_setOverridden);
        else if (link == -1)
            Log("first person: SetFacing restored (%ld calls, %ld overridden) - "
                "the character IS the player object",
                g_setCalls, g_setOverridden);
        else if (link >= 0)
            Log("first person: SetFacing restored (%ld calls, %ld overridden) - "
                "the player is at character+0x%lX", g_setCalls, g_setOverridden, link);
        else
            Log("first person: SetFacing restored (%ld calls, %ld overridden) - "
                "the character is at player+0x%lX",
                g_setCalls, g_setOverridden, -link - 100);
    }
}

// --- the public face --------------------------------------------------------

void Init(unsigned long long moduleBase, void (*log)(const char*, ...)) {
    g_base = moduleBase;
    Log = log;
    FindSetFacing();
    // The counters are NOT installed any more. They answered their question -
    // slot 4 runs every frame, SetFacing does not - and one of them patched
    // the very function the survey needs to scan for, so the survey found its
    // own hook instead of the original bytes and refused. One owner per patch
    // site: the survey owns slot 4 now.
    InstallTurnSurvey();
    InstallDodgeHook();
    InstallDodge2Hook();
    if (g_dodgeAt) {
        __try {
            unsigned char* c = g_dodgeAt + 0x46;
            if (c[0] == 0xE8) {
                unsigned char* t = c + 5 + *(int*)(c + 1);
                unsigned char* text = nullptr; size_t size = 0;
                if (TextSection(g_base, &text, &size) && t >= text && t < text + size)
                    g_actionHeld = (ActionFn)t;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
        if (Log) Log("first person: button query %s (not called; the dodge controller's own hold timer is read)",
                     g_actionHeld ? "found" : "NOT FOUND");
    }
    InstallLocomotionHook();
    g_eyeFn = ScanUnique(
        "48 89 5C 24 18 57 48 83 EC 50 48 8B D9 48 8B 49 08 0F 29 7C 24 40 "
        "48 8B 01 44 0F 29 44 24 30 48 8B FA", "head eye point (PlayerLookAtCtrl)");
    InstallPartDrawHook();
    InstallPivotHook();
    if (g_pivotHooked) InstallArmHook();
    if (g_pivotHooked) InstallTailHook();
    InstallMoveHook();
    // InstallVelHook() is NOT installed: easing his velocity put a sideways
    // lurch-and-return into the camera on every mouse movement while moving
    // (NewTest925.mp4 frames 284-288: near and far objects shift by different
    // amounts, then spring back). The body smoothness comes from the eased
    // walk-angle animation parameter, which stays.
    InstallDirHook();
    InstallLookAimHook();
}

void SetEnabled(bool on) {
    if (on == g_enabled) return;
    g_enabled = on;
    // SetFacing is NOT hooked any more. The roll trace showed why every roll
    // went right: the roll turns the body through SetFacing, and the detour
    // swapped the game's direction for the camera's RIGHT vector.
    // The hook stays installed once placed: it costs one predictable call per
    // turn update, and removing it while the game thread is inside it is a race
    // this mod has no way to win. With g_enabled false it writes nothing.
    if (Log) Log("first person: facing %s", on ? "ON" : "off");
}

void SetCameraYaw(float yaw, bool valid) {
    g_cameraYaw = yaw;
    InterlockedExchange((volatile LONG*)&g_cameraYawValid, valid ? 1 : 0);
}

void SetStrafe(bool on) { g_strafe = on; }

void SetEyePush(float meters) { g_eyePush = meters; }

void SetHeadCamera(bool on, float bias) {
    g_headCamera = on;
    g_headBias = bias;
    if (!on) g_eyeHave = false;
}

bool HeadCameraLive() {
    if (!g_headCamera || !g_eyeHave) return false;
    ULONGLONG last = (ULONGLONG)InterlockedCompareExchange64(&g_headWriteMs, 0, 0);
    return GetTickCount64() - last < 250;
}

void SetHideParts(int n) { if (n >= 0 && n <= 8) g_hideParts = n; }

void SetHideHead(bool on) {
    // Nothing to restore: the transform is rebuilt by the engine every frame,
    // so simply not writing NaN any more brings the part straight back.
    g_hideHead = on;
}

void SetActionYield(float degrees, int frames) {
    g_actionGap = degrees * 0.01745329252f;
    g_actionHold = frames;
}

void SetFacingOffset(float degrees) {
    g_facingOffset = degrees * 0.01745329252f;
}

void SetRequestOffset(float degrees) {
    g_requestOffset = degrees * 0.01745329252f;
}

void SetProbe(bool on, unsigned intervalMs) {
    g_probe = on;
    g_probeMs = intervalMs ? intervalMs : 500;
}

// --- hunting the camera yaw -------------------------------------------------
//
// The offset is known (+0x6CC of the camera orientation object) but the route
// to that object is not, so the field is found by watching instead: every
// angle-shaped float in the object the configurator DOES have is remembered,
// and the ones that MOVED since the last tick are printed beside the facing
// the engine chose. Standing still and then turning on the spot separates the
// view angle from everything that merely looks like one.
//
// A probe that only ever prints the failing case has no scale, so the report
// deliberately includes the engine's own facing on the same line: that is the
// working number this hunt is trying to match.

static void*  g_cameraObject = nullptr;
static const size_t CAM_SCAN_BYTES = 0xE00;   // past +0xD34, the furthest field the mod uses
static float  g_camPrev[CAM_SCAN_BYTES / 4];
static bool   g_camPrevValid = false;

void OfferCameraObject(void* cameraObject) {
    g_cameraObject = cameraObject;
    g_cameraObject2 = cameraObject;
}

// Find the facing by what a facing IS, not by where it was assumed to be.
//
// A heading on the ground is a pair of floats whose squares sum to one. That
// is a property the value has to have, so it can be searched for instead of
// guessed at - and unlike an offset, it cannot be wrong about which struct it
// belongs to. Each candidate is printed with the angle it represents, so the
// one that matches where the character actually points names itself.
static void ReportUnitPairs(void* obj, const char* what) {
    if (!obj) { if (Log) Log("probe: %s - no object", what); return; }
    const size_t bytes = 0x900;
    static float v[bytes / 4];
    __try {
        memcpy(v, obj, bytes);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (Log) Log("probe: %s unreadable", what);
        return;
    }
    char line[1024];
    int used = 0, shown = 0;
    const size_t words = bytes / 4;
    // x and z of a 16-byte vector are two floats apart, which is the layout the
    // engine's own movdqa store uses.
    for (size_t i = 0; i + 2 < words && shown < 10; i++) {
        float x = v[i], z = v[i + 2];
        if (x != x || z != z) continue;
        float len = x * x + z * z;
        if (len < 0.97f || len > 1.03f) continue;
        // A pair that is exactly (1,0) or (0,1) is far more likely to be an
        // identity matrix row than a heading, and every struct is full of them.
        if ((x > 0.999f || x < -0.999f) && z > -0.001f && z < 0.001f) continue;
        if ((z > 0.999f || z < -0.999f) && x > -0.001f && x < 0.001f) continue;
        int n = _snprintf_s(line + used, sizeof(line) - used, _TRUNCATE,
                            "%s+0x%03X=%+.1fdeg", shown ? " " : "",
                            (unsigned)(i * 4), atan2f(x, z) * 57.2957795f);
        if (n <= 0) break;
        used += n; shown++;
    }
    if (Log) {
        if (shown) Log("probe: %s headings: %s", what, line);
        else       Log("probe: %s - no unit pair found", what);
    }
}

static void ReportCameraCandidates(float engineYaw, bool haveEngineYaw) {
    void* cam = g_cameraObject;
    if (!cam) { if (Log) Log("probe: no camera object offered yet"); return; }

    const size_t words = CAM_SCAN_BYTES / 4;
    static float now[words];
    __try {
        memcpy(now, cam, CAM_SCAN_BYTES);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (Log) Log("probe: camera object unreadable this tick");
        g_camPrevValid = false;
        return;
    }

    if (!g_camPrevValid) {
        memcpy(g_camPrev, now, sizeof(now));
        g_camPrevValid = true;
        if (Log) Log("probe: camera baseline taken (%u floats) - now turn on the spot",
                     (unsigned)words);
        return;
    }

    // Report only fields that both LOOK like an angle in radians and actually
    // changed. A field that never moves cannot be the view angle, and one that
    // moves every tick while standing still is noise, not a heading.
    char line[1024];
    int used = 0;
    int shown = 0;
    for (size_t i = 0; i < words && shown < 12; i++) {
        float v = now[i], was = g_camPrev[i];
        if (v != v) continue;                          // not a number
        if (v < -6.3f || v > 6.3f) continue;           // not an angle in radians
        float d = v - was;
        if (d < 0) d = -d;
        if (d < 0.01f) continue;                       // did not move
        int n = _snprintf_s(line + used, sizeof(line) - used, _TRUNCATE,
                            "%s+0x%03X=%+.3f", shown ? " " : "", (unsigned)(i * 4), v);
        if (n <= 0) break;
        used += n; shown++;
    }
    memcpy(g_camPrev, now, sizeof(now));

    if (!shown) {
        if (Log) Log("probe: no camera float moved this tick"
                     "%s", haveEngineYaw ? "" : " (and no engine facing to compare)");
        return;
    }
    if (haveEngineYaw)
        Log("probe: engine facing %+.1f deg | moved: %s", engineYaw * 57.2957795f, line);
    else
        Log("probe: moved: %s", line);
}

// The measurement. It reports the facing vector the engine chose, the two turn
// mode bytes, the turn rate and the mode flag. Run it while standing still,
// while turning, and while LOCKED ON to something: lock-on is the working case
// this feature copies, so its numbers are the reference the rest is measured
// against rather than a theory about what they ought to be.
// One line per tick that says whether each part of first person is doing its
// job: how often the game let us steer, how many rolls were handed back to it
// (and whether any hand-back only ended on the timeout), and what the head
// bone says the eye height is.
static void ReportFirstPerson() {
    if (!Log) return;
    LONG freeF = InterlockedExchange(&g_freeFrames, 0);
    LONG busyF = InterlockedExchange(&g_busyFrames, 0);
    ULONGLONG lastHead = (ULONGLONG)InterlockedCompareExchange64(&g_headWriteMs, 0, 0);
    void* camObj = g_cameraObject2;
    uintptr_t camVt = 0;
    __try { if (camObj) camVt = *(uintptr_t*)camObj; } __except (EXCEPTION_EXECUTE_HANDLER) {}
    Log("fp: sprint %ld lockmode %d | strafe movement forced %ld | dodge ctrl %p at 0x%lX held %.2f | speed %.2f | judder %.3f m | facing off by up to %.1f deg | turn fight %.1f deg | velocity jitter %.2f m/s",
        InterlockedExchange(&g_sprintFrames, 0), g_ownLockMode ? 1 : 0,
        InterlockedExchange(&g_forcedMoves, 0), g_dodgeCtl,
        InterlockedCompareExchange(&g_dodgeCtlWhere, 0, 0), g_buttonHeldFor, g_speed,
        (float)g_judderMax, (float)g_facingJitterMax * 57.2958f, (float)g_turnFightMax * 57.2958f,
        (float)g_velJitterMax);
    g_velJitterMax = 0.0f;
    g_judderMax = 0.0f;
    g_facingJitterMax = 0.0f;
    g_turnFightMax = 0.0f;
    (void)camVt;
    Log("fp: steer free %ld busy %ld | rolls %ld (timeouts %ld, dodge calls %ld) latch %ld | "
        "live offset %+.1f | eye %+.2f %+.2f %+.2f height %.2f %s | lookAt %p at 0x%lX "
        "(searches %ld, rejects %ld)",
        freeF, busyF,
        InterlockedCompareExchange(&g_rollsSeen, 0, 0),
        InterlockedCompareExchange(&g_latchTimeouts, 0, 0),
        InterlockedCompareExchange(&g_dodgeCalls, 0, 0),
        InterlockedCompareExchange(&g_dodgeLatch, 0, 0),
        (float)InterlockedCompareExchange(&g_liveOffsetMilli, 0, 0) / 1000.0f * 57.2957795f,
        (float)InterlockedCompareExchange(&g_eyeXMilli, 0, 0) / 1000.0f,
        (float)InterlockedCompareExchange(&g_eyeYMilli, 0, 0) / 1000.0f,
        (float)InterlockedCompareExchange(&g_eyeZMilli, 0, 0) / 1000.0f,
        g_eyeHeight,
        (lastHead && GetTickCount64() - lastHead < 250) ? "LIVE" : "idle",
        g_lookAt, InterlockedCompareExchange(&g_lookAtWhere, 0, 0),
        InterlockedCompareExchange(&g_lookAtSearches, 0, 0),
        InterlockedCompareExchange(&g_eyeRejects, 0, 0));
}

static void ReportMotion() {
    if (!Log) return;
    if (g_crFrames) {
        Log("camera: walk angle from keys %ld (sign vote %.0f) | layout %d err %.3f/%.3f/%.3f/%.3f/%.3f/%.3f | keys from the game's rotation %ld (rejected %ld) | tail calls %ld blocked %ld/%ld/%ld/%ld | re-seated %ld | frames %ld | max turn %.2f deg/frame | max tilt %.2f deg/frame | turn reversals %ld | max position jump %.1f mm",
            InterlockedExchange(&g_dirFromKeys, 0), g_dirSignVote,
            (int)g_qBest, g_qErr[0], g_qErr[1], g_qErr[2], g_qErr[3], g_qErr[4], g_qErr[5],
            InterlockedExchange(&g_qUsed, 0), InterlockedExchange(&g_qRejected, 0),
            InterlockedExchange(&g_tailCalls, 0), InterlockedExchange(&g_tailB1, 0),
            InterlockedExchange(&g_tailB2, 0), InterlockedExchange(&g_tailB3, 0), InterlockedExchange(&g_tailB4, 0),
            InterlockedExchange(&g_tailFixes, 0), InterlockedExchange(&g_crFrames, 0), (float)g_crYawStepMax * 57.2958f,
            (float)g_crPitchStepMax * 57.2958f, InterlockedExchange(&g_crReversals, 0),
            (float)g_crPosStepMax * 1000.0f);
        g_crYawStepMax = 0.0f; g_crPitchStepMax = 0.0f; g_crPosStepMax = 0.0f;
    }
    {
        float rawMx = fmaxf(g_jRawX.maxAbs, g_jRawZ.maxAbs), rawAv = 0.5f * (JerkAvg(g_jRawX) + JerkAvg(g_jRawZ));
        float lkMx = fmaxf(g_jLookX.maxAbs, g_jLookZ.maxAbs), lkAv = 0.5f * (JerkAvg(g_jLookX) + JerkAvg(g_jLookZ));
        if (g_jRawX.n)
            Log("jerk (%s, avg/max per frame): raw pos %.1f/%.1f mm | look %.1f/%.1f mm | height %.1f/%.1f mm | view turn %.2f/%.2f deg | body turn %.2f/%.2f deg",
                g_pivotFromBody ? "FP" : "3P",
                rawAv * 1000.0f, rawMx * 1000.0f, lkAv * 1000.0f, lkMx * 1000.0f,
                JerkAvg(g_jH) * 1000.0f, g_jH.maxAbs * 1000.0f,
                JerkAvg(g_jCam) * 57.2958f, g_jCam.maxAbs * 57.2958f,
                JerkAvg(g_jBody) * 57.2958f, g_jBody.maxAbs * 57.2958f);
        JerkReset(g_jRawX); JerkReset(g_jRawZ); JerkReset(g_jLookX); JerkReset(g_jLookZ);
        JerkReset(g_jH); JerkReset(g_jCam); JerkReset(g_jBody);
    }
    LONG fr = InterlockedExchange(&g_prbFrames, 0);
    LONG st = InterlockedExchange(&g_prbStalls, 0);
    LONG bu = InterlockedExchange(&g_prbBursts, 0);
    float mn = g_prbDtMin, mx = g_prbDtMax;
    g_prbDtMin = 1.0f; g_prbDtMax = 0.0f;
    if (fr > 0)
        Log("motion: %s | frames %ld | frame time %.1f-%.1f ms | stalls %ld bursts %ld | avg speed %.2f",
            g_pivotFromBody ? "FIRST PERSON" : "third person", fr, mn * 1000.0f, mx * 1000.0f,
            st, bu, g_prbAvgStep);
    if (InterlockedCompareExchange(&g_prbRowsReady, 0, 0)) {
        LONG n = g_prbRowCount;
        char line[1024]; int used = 0;
        for (LONG i = 0; i < n; i++) {
            int k = _snprintf_s(line + used, sizeof(line) - used, _TRUNCATE, "%s%.1f/%.1f",
                                used ? " " : "", g_prbRows[i].dt * 1000.0f, g_prbRows[i].step * 100.0f);
            if (k <= 0 || used + k > 900) {
                Log("mtrace %s: %s", g_prbRows[0].fp ? "FP" : "3P", line);
                used = 0;
                k = _snprintf_s(line, sizeof(line), _TRUNCATE, "%.1f/%.1f",
                                g_prbRows[i].dt * 1000.0f, g_prbRows[i].step * 100.0f);
                if (k < 0) k = 0;
            }
            used += k;
        }
        if (used) Log("mtrace %s: %s  (ms/cm per frame)", g_prbRows[0].fp ? "FP" : "3P", line);
        InterlockedExchange(&g_prbRowsReady, 0);
    }
}

void Poll() {
    if (!g_probe) return;
    DWORD now = GetTickCount();
    if (now - g_probeLast < g_probeMs) return;
    g_probeLast = now;

    // The survey is the measurement now. The old probe reported a facing at
    // an offset that five sessions proved was not the player's, so it has been
    // replaced by the one instrument that reads an object KNOWN to be on the
    // player's per-frame path.
    ReportSurvey();
    ReportLockDiff((void*)g_surveyObject);
    ReportFirstPerson();
    ReportMotion();
}

void Shutdown() {
    g_enabled = false;
    RemoveTurnSurvey();
    RemoveDodgeHook();
    RemoveLocomotionHook();
    RemovePartDrawHook();
    g_forceStrafe = 0;
    RemoveLookAimHook();
    RemoveDirHook();
    RemoveVelHook();
    RemoveMoveHook();
    RemoveTailHook();
    RemoveArmHook();
    RemovePivotHook();
    RemoveHook();
}

} // namespace FirstPerson
