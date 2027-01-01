#include "pch.h"
#include "firstperson.h"
#include "hook.h"
#include "hud.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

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
static bool g_pivotFromBodyLive();
static void CameraToHead() {
    if (g_eyePush <= 0.0f || g_pivotFromBodyLive()) return;     // the eyes are placed after the camera update now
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

static bool InMenu();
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
// From the head bone's center to his eyes, meters, along his head's forward.
static const float EYE_AHEAD = 0.10f;
static const float HEAD_FILTER = 10.0f;   // 1/s
static float g_headF[3] = { 0, 0, 0 };
static bool  g_headHaveF = false;
static float  g_savedSide = 0.0f, g_savedAhead = 0.0f;
static bool   g_offsetSaved = false;
// Set while first person places the camera; read by the code stubs.
static volatile unsigned char g_pivotFromBody = 0;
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
}

static void EmitJump(unsigned char*& w, unsigned long long to) {
    *w++ = 0x68; *(unsigned int*)w = (unsigned int)(to & 0xFFFFFFFF); w += 4;
    *w++ = 0xC7; *w++ = 0x44; *w++ = 0x24; *w++ = 0x04;
    *(unsigned int*)w = (unsigned int)(to >> 32); w += 4;
    *w++ = 0xC3;
}

// True while his body is held to the view (not sprinting, rolling or acting).
static volatile bool g_bodyLocked = false;
static LARGE_INTEGER g_pivFreq = {};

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

// THE FIRST PERSON CAMERA.
//
// The game's follow camera turns the view, and it does that well as long as its
// arm has a normal length. So the arm keeps its length and the game's own update
// runs untouched; when it has finished, only the POSITION it produced is
// replaced, once, with his eyes. The rotation is never written, so nothing here
// can twist the view, and both his position and the heading used to place the
// eyes are this frame's, so nothing trails.
//
//     operator    ExFollowCameraOperator, update = vtable slot 4
//     +0x10       final camera matrix: right, up, forward, position (+0x40)
static const uintptr_t RVA_FOLLOW_SLOT4  = 0x10F4AB8;
static const uintptr_t RVA_FOLLOW_UPDATE = 0x49AFB0;
typedef void (*FollowUpdateFn)(unsigned char* op, float dt);
typedef float* (*WorldMatrixFn)(void* self, float* out);
static FollowUpdateFn g_followUpdate = nullptr;
struct V3 { float x, y, z; };
struct Q4 { float x, y, z, w; };
static V3 operator+(V3 a, V3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
static V3 operator-(V3 a, V3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
static V3 operator*(V3 a, float k) { return { a.x * k, a.y * k, a.z * k }; }
static float Dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static V3 Cross(V3 a, V3 b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
static float Length(V3 a) { return sqrtf(Dot(a, a)); }
static V3 Rotate(Q4 q, V3 v) {
    V3 u = { q.x, q.y, q.z };
    V3 t = Cross(u, v) * 2.0f;
    return v + t * q.w + Cross(u, t);
}
static Q4 Multiply(Q4 a, Q4 b) {
    return { a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
             a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z };
}
static Q4 Between(V3 from, V3 to) {                              // the shortest turn from one to the other
    V3 c = Cross(from, to);
    float w = Length(from) * Length(to) + Dot(from, to);
    float n = sqrtf(Dot(c, c) + w * w);
    if (n < 1e-6f) return { 0, 0, 0, 1 };
    return { c.x / n, c.y / n, c.z / n, w / n };
}

static Q4 Toward(Q4 a, Q4 b, float t) {                          // part of the way from a to b
    float side = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w < 0.0f ? -t : t;
    Q4 q = { a.x * (1 - t) + b.x * side, a.y * (1 - t) + b.y * side, a.z * (1 - t) + b.z * side, a.w * (1 - t) + b.w * side };
    float n = 1.0f / sqrtf(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    return { q.x * n, q.y * n, q.z * n, q.w * n };
}


static bool g_pivotFromBodyLive() { return g_pivotFromBody != 0; }

// THE RIG. How a first person game is put together, on top of a body that was
// animated for a camera behind him:
//
//   1. The EYES ride on where he stands, not on his animated head. Running
//      drops that head 15 cm and throws it 20 cm forward at every start and
//      stop; glued to it the view lurched, and trailing it showed his neck.
//      His ground position goes through a filter with no lag at a steady speed
//      (it carries a velocity), never more than a few centimeters from the
//      truth. Only part of the head's rise and fall is kept.
//   2. The drawn BODY is hung from the eyes: every frame all of it is moved so
//      the base of his neck sits under and behind them. The neck opening is
//      then outside the view at every pitch, whatever the animation does.
//   3. The body is posed BEFORE the camera takes this frame's mouse movement,
//      so everything drawn is turned with the view once the camera is final.
//
// Only what is drawn moves. Attacks, blocks, collisions are the game's own.
struct Piece { Q4 turn; V3 from, to; };                         // to + turn * (p - from)
static V3 Apply(const Piece& p, V3 v) { return p.to + Rotate(p.turn, v - p.from); }
static Q4 YawQ(float a) { return { 0, sinf(a * 0.5f), 0, cosf(a * 0.5f) }; }
static float Clamp(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
static float Smooth01(float t) { t = Clamp(t, 0, 1); return t * t * (3 - 2 * t); }
static void Spring(float& x, float& v, float target, float w, float dt) {   // critically damped
    float e = x - target, t = (v + w * e) * dt, k = expf(-w * dt);
    v = (v - w * t) * k; x = target + (e + t) * k;
}

static const float EYE_FORWARD = 0.08f;         // eyes ahead of the point he stands on
static const float NECK_BACK = 0.10f;           // the neck behind the eyes, looking level
static float g_headBob = 0.25f, g_swayScale = 1.0f, g_smoothing = 1.0f;
static bool  g_lateFix = true;
static float g_rawHead[3] = { 0, 1.6f, 0 };     // his animated head, body space

static bool  g_rigHave = false;
static V3    g_rigP = { 0, 0, 0 }, g_rigV = { 0, 0, 0 };    // filtered ground position, velocity
static V3    g_rigOff = { 0, 0, 0 };            // filtered minus true
static float g_eyeH = 1.6f, g_eyeHV = 0.0f, g_standH = 1.6f, g_bobK = 0.25f, g_busyFor = 0.0f, g_lowPose = 0.0f;
static volatile LONG64 g_swimAt = 0;            // when the campaigns last said that he swims
static volatile float g_swimSaid = 1.6f;        // and where his eyes are then, over his feet
static volatile LONG64 g_lowAt = 0; static volatile float g_lowSaid = 0.0f;     // he crouches: when that was last said, and how far his head is down
static float g_swim = 0.0f, g_swimEye = 1.6f, g_swimMid = 1.6f;    // 1: he swims; his eyes; the same without the strokes
static float g_neckUnder = 0.19f;               // the neck below the eyes
static float g_duck = 0.0f;                     // 1: the body is out of the view, in a roll
static float g_rigWeight = 0.0f;                // 0 in menus, which show him from outside
static float g_shownYaw = 0.0f;                 // his drawn heading relative to the view
static volatile LONG g_serial = 1;              // goes up when the camera is final
static LONG  g_stepped = 0;
static float g_frameDt = 1.0f / 60.0f;
static float g_viewYaw = 0.0f, g_yawRate = 0.0f, g_pitchRate = 0.0f;
static bool  g_viewHave = false;
static float g_bodyYawNow = 0.0f;
static V3    g_planEye = { 0, 0, 0 };           // where the body was hung this frame...
static float g_planYaw = 0.0f, g_planPitch = 0.0f;          // ...and for which view
static volatile LONG g_lateDone = 0, g_lateSkipped = 0, g_lateOther = 0;
static float g_lateYawMost = 0.0f, g_mismatchMost = 0.0f;
static DWORD g_poseThread = 0;

static float g_lastEyePos[3] = { 0, 0, 0 };
static bool  g_lastEyeHave = false;
static float g_speedF = 0.0f;
static volatile LONG g_cameraFrames = 0;
static float g_viewPitch = 0.0f;        // up is positive, radians
static ULONGLONG g_eyesPlacedMs = 0;    // when the eyes were last placed
static float g_armDt = 0.0f;            // this frame's time, used once by the arms
static volatile bool g_actionFree = false;  // walking, running or standing: no attack, roll or item
static volatile bool g_inMenu = false;  // the menu shows him from outside
static bool  g_headTaken = false;       // his head is hidden (ApplyHeadHide)
static float g_menuAhead = 0.0f;
static float g_downAhead = 0.14f;       // extra step forward looking straight down, meters

static float g_halfView = 0.77f;                // half the vertical field of view, radians
static float g_handHalf = 0.0f;                 // the same for the hands and weapon; 0: the camera's
static float g_seenHalf = 0.77f;                // half of what is on screen now, a bow's zoom included
static float HandHalf() { return g_handHalf > 0.05f ? g_handHalf : g_halfView; }

// Where the neck sits from the eyes. Looking down, a head tips forward over its
// neck, so the neck ends up level with the eyes and behind them. It goes exactly
// as far back as this field of view needs to keep the rim of its opening out of
// the picture, so a wider view never uncovers it.
static const float NECK_RIM = 0.13f, VIEW_MARGIN = 0.12f;
static float DownPart() { return g_viewPitch < 0.0f ? sinf(-g_viewPitch) : 0.0f; }
static float NeckUnderLook() { float d = DownPart(); return g_neckUnder + (0.06f - g_neckUnder) * d * d; }
// HIS CLOTHES OUT OF HIS EYES. Measured on every chest and helmet of the game, his
// torso turned as a walk turns it: with the neck 14 cm under and 10 cm behind the
// eyes, 83 of them come into the view closer than 30 cm; with 8 more under and 14 more
// behind, one does. Half of that is his whole body. The rest is all but his arms, whose
// shoulders are behind the eyes: any further and his hands would not reach. Looking
// down it is given back, there he is meant to be seen.
static const float CLEAR_UNDER = 0.08f, CLEAR_BACK = 0.14f;
static float g_clear = 0.0f, g_clearArms = 0.0f;       // all of it, and the arms' share; set as the body is hung
static V3    g_torsoStep = { 0, 0, 0 };                // the rest of it, for all but his arms, in his own space
static float NeckUnder() { return NeckUnderLook() + 0.25f * g_duck + CLEAR_UNDER * g_clearArms; }
static float NeckBack() {
    float d = DownPart(), back = NECK_BACK + (g_downAhead + 0.06f) * d * d;
    float past = Clamp(-g_viewPitch + (g_seenHalf > HandHalf() ? g_seenHalf : HandHalf()) + VIEW_MARGIN - 1.5708f, 0.0f, 1.36f);
    float need = NECK_RIM + NeckUnder() * tanf(past);
    if (past > 0.0f && need > back) back = need;
    return back + 0.9f * g_duck + CLEAR_BACK * g_clearArms;
}

// HIS HANDS ON SOMETHING.
//
// Climbing a ladder, pushing a door, opening a chest, getting up where he spawns:
// his hands have to stay where the animation puts them, on the thing. The body is
// then drawn exactly as it is animated, and the eyes go to his real head instead.
//
//     [player+0xE0]         his action controller
//       +0xC8               ladders: +0x1A on one, +0x2C the step he is at
//       +0x1A0              doors, chests, levers, bonfires: +0x20 the one in use,
//                           +0xB0 1 while it holds him
//     [player+0xB8]+0x4C8   bit 34: the animation he appears with
enum Held { HELD_NONE, HELD_LADDER, HELD_EVENT, HELD_SPAWN, HELD_HELM };
static const char* const HELD_NAMES[] = { "nothing", "a ladder", "a door, chest or lever", "appearing", "a ship's wheel" };
static float g_natural = 0.0f;                  // 1: drawn as animated
static float g_atHelm = 0.0f;                   // 1: at a ship's wheel, which he has close before him: the eyes are back in his head, to see his hands on it
static const float HELM_BACK = 0.12f;
static bool  g_naturalOn = false;
static volatile LONG g_naturalFrames = 0;

static volatile LONG64 g_takenAt = 0;                 // when a ship last said that his hands are on its wheel
static int WhatHolds() {
    if (GetTickCount64() - (ULONGLONG)g_takenAt < 300) return HELD_HELM;
    __try {
        unsigned char* player = (unsigned char*)PlayerObject();
        if (!player) return HELD_NONE;
        unsigned char* chr = *(unsigned char**)(player + 0xB8);
        unsigned char* act = *(unsigned char**)(player + 0xE0);
        if (chr && (*(unsigned long long*)(chr + 0x4C8) & 0x400000000ULL)) return HELD_SPAWN;
        if (!act) return HELD_NONE;
        unsigned char* ladder = *(unsigned char**)(act + 0xC8);
        if (ladder && (ladder[0x1A] || *(int*)(ladder + 0x2C))) return HELD_LADDER;
        unsigned char* event = *(unsigned char**)(act + 0x1A0);
        if (event && (event[0xB0] == 1 || (*(void**)(event + 0x20) && !g_actionFree))) return HELD_EVENT;
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return HELD_NONE;
}
static void NaturalStep(float dt) {
    static int last = HELD_NONE; static float walking = 0.0f; static bool wrong = false;
    int what = WhatHolds();
    if (what != last) {
        if (Log) Log("hands on: %s", HELD_NAMES[what]);
        last = what; walking = 0.0f; wrong = false;
    }
    // Nobody walks about while something holds him (a ship takes him along). If he does, it does not.
    walking = what && what != HELD_HELM && g_actionFree && g_camSpeed > 1.0f ? walking + dt : 0.0f;
    if (walking > 0.7f && !wrong) { wrong = true; if (Log) Log("hands on: he walks - ignored until it ends"); }
    g_naturalOn = what != HELD_NONE && !wrong;
    if (g_naturalOn) InterlockedIncrement(&g_naturalFrames);
    g_natural += ((g_naturalOn ? 1.0f : 0.0f) - g_natural) * (1.0f - expf(-dt * (g_naturalOn ? 12.0f : 7.0f)));
    if (g_natural < 0.001f) g_natural = 0.0f;
    g_atHelm += ((what == HELD_HELM ? 1.0f : 0.0f) - g_atHelm) * (1.0f - expf(-dt * 7.0f));
    if (g_atHelm < 0.001f) g_atHelm = 0.0f;
}

static bool Swimming() { return GetTickCount64() - (ULONGLONG)g_swimAt < 300; }
void FirstPerson::Swims(bool on, float eyes) {
    if (on && eyes > 0.2f && eyes < 4.0f) { g_swimSaid = eyes; InterlockedExchange64(&g_swimAt, (LONG64)GetTickCount64()); }
    else InterlockedExchange64(&g_swimAt, 0);
}

static float Crouched() { return GetTickCount64() - (ULONGLONG)g_lowAt < 300 ? g_lowSaid : 0.0f; }
void FirstPerson::Crouches(float lowered) {
    if (lowered > 0.0f && lowered < 1.0f) { g_lowSaid = lowered; InterlockedExchange64(&g_lowAt, (LONG64)GetTickCount64()); }
    else InterlockedExchange64(&g_lowAt, 0);
}

// Once a frame, from whichever comes first, the body or the camera.
static void RigStep(V3 root, float bodyYaw) {
    LONG serial = g_serial;
    if (g_stepped == serial && g_rigHave) return;
    g_stepped = serial;
    float dt = Clamp(g_frameDt, 0.0005f, 0.1f);
    g_bodyYawNow = bodyYaw;
    NaturalStep(dt);
    // Crouching: how high he stands stays as it was learned, and all of the way down is his eyes'.
    // The game's eye point may have it in it already; whichever is nearer to him standing is meant.
    const float low_ = Crouched(); float raw = g_rawHead[1];
    if (low_ > 0.0f && fabsf(raw + low_ - g_standH) < fabsf(raw - g_standH)) raw += low_;
    V3 miss = root - g_rigP;
    if (!g_rigHave || Length(miss) > 1.0f) {                    // a load, a warp: start there
        g_rigP = root; g_rigV = { 0, 0, 0 };
        if (!g_rigHave) {
            g_eyeH = raw; g_eyeHV = 0.0f; g_busyFor = 2.0f; g_shownYaw = 0.0f; g_duck = 0.0f;
            g_lowPose = raw < g_standH * 0.8f ? 1.0f : 0.0f;
        }
        g_rigHave = true;
    } else {
        // Predict with the carried velocity, then correct both from the miss.
        // Pressed against something that moves, he is pushed off it and back again frame after
        // frame. Then the eyes follow only where he is on the whole.
        static V3 rootWas = { 0, 0, 0 }, stepWas = { 0, 0, 0 }; static float shiver = 0.0f; const V3 stepNow = root - rootWas; rootWas = root;
        const float turned = Dot(stepNow, stepWas), least = 0.002f; stepWas = stepNow;
        shiver = Clamp(shiver + (turned < -least * least ? dt * 9.0f : -dt * 2.0f), 0.0f, 1.0f); const float calm = 1.0f - 0.8f * Smooth01(shiver) * (g_smoothing > 0.0f ? 1.0f : 0.0f);
        auto track = [&](float& p, float& v, float x, float w) {
            float q = expf(-w * dt);
            p += v * dt;
            float r = x - p;
            p += (1.0f - q * q) * r;
            v += (1.0f - q) * (1.0f - q) / dt * r;
        };
        track(g_rigP.x, g_rigV.x, root.x, 16.0f * calm);
        track(g_rigP.z, g_rigV.z, root.z, 16.0f * calm);
        track(g_rigP.y, g_rigV.y, root.y, 14.0f * calm);
        V3 off = g_rigP - root;
        float flat = sqrtf(off.x * off.x + off.z * off.z), most = 0.06f * g_smoothing;
        if (flat > most) { float k = flat > 1e-6f ? most / flat : 0.0f; off.x *= k; off.z *= k; }
        off.y = Clamp(off.y, -0.10f * g_smoothing, 0.10f * g_smoothing);
        g_rigP = root + off;
    }
    g_rigOff = g_rigP - root;

    bool free = g_actionFree && !g_dodgeLatch;
    if (free && low_ <= 0.0f && g_camSpeed < 0.05f && fabsf(raw - g_standH) < 0.25f)
        g_standH += (raw - g_standH) * (1.0f - expf(-dt * 2.0f));
    g_busyFor = free ? 0.0f : g_busyFor + dt;
    // Sitting, lying down, dead: the eyes go all the way with him.
    float low = g_naturalOn || (g_busyFor > 0.6f && raw < g_standH * 0.8f && !g_dodgeLatch) ? 1.0f : 0.0f;
    g_lowPose += (low - g_lowPose) * (1.0f - expf(-dt * (g_naturalOn ? 12.0f : 5.0f)));
    float bob = g_dodgeLatch ? 0.6f : free ? g_headBob : 0.45f;
    g_bobK += (bob - g_bobK) * (1.0f - expf(-dt * 8.0f));
    float k = g_bobK + (1.0f - g_bobK) * g_lowPose;
    // In deep water his feet hang under him, and how high he floats is told. Of the rise and
    // fall of his strokes as much is kept as of his steps on land.
    const bool swims = Swimming();
    if (swims) {
        const float said = g_swimSaid;
        if (g_swim < 0.01f) g_swimMid = said;
        g_swimMid += (said - g_swimMid) * (1.0f - expf(-dt * 1.5f));
        g_swimEye = g_swimMid + (said - g_swimMid) * g_headBob;
    }
    g_swim += ((swims ? 1.0f : 0.0f) - g_swim) * (1.0f - expf(-dt * 6.0f));
    if (g_swim < 0.001f) g_swim = 0.0f;
    const float land = g_standH + (raw - g_standH) * k - low_;
    Spring(g_eyeH, g_eyeHV, land + (g_swimEye - land) * g_swim, 14.0f, dt);
    static float duckV = 0.0f;
    Spring(g_duck, duckV, g_dodgeLatch ? 1.0f : 0.0f, g_dodgeLatch ? 20.0f : 10.0f, dt);
    g_rigWeight += ((g_inMenu || g_naturalOn ? 0.0f : 1.0f) - g_rigWeight) * (1.0f - expf(-dt * 15.0f));
    if (g_rigWeight > 0.999f) g_rigWeight = 1.0f;
    g_menuAhead += ((g_inMenu ? 0.14f : 0.0f) - g_menuAhead) * (1.0f - expf(-dt * 20.0f));

    // His drawn body faces the view. Past a third of a turn away - running back
    // toward the camera - it is let go, smoothly, instead of being twisted.
    float rel = WrapAngle(bodyYaw - g_viewYaw);
    float shown = rel * Smooth01((fabsf(rel) - 1.05f) / 1.05f);
    g_shownYaw = WrapAngle(g_shownYaw + WrapAngle(shown - g_shownYaw) * (1.0f - expf(-dt * 14.0f)));
}

static V3 EyeAt(V3 root, float bodyYaw, float viewYaw) {
    float a = EYE_FORWARD + g_menuAhead + 0.12f * DownPart() * g_natural - HELM_BACK * g_atHelm;     // the body is not hung then: past its collar
    V3 e = root + g_rigOff;
    e.x += sinf(viewYaw) * a; e.z += cosf(viewYaw) * a; e.y += g_eyeH;
    if (g_lowPose > 0.001f) {                                   // his head is not over his feet then
        V3 h = Rotate(YawQ(bodyYaw), { g_rawHead[0], 0, g_rawHead[2] });
        e.x += h.x * g_lowPose; e.z += h.z * g_lowPose;
    }
    return e;
}

// Everything drawn of him this frame, so it can be turned with the final view.
static const int DRAWN_MOST = 48;
static unsigned char* g_drawn[DRAWN_MOST];
static int   g_drawnN = 0;
static LONG  g_drawnSerial = 0;
struct Moved { unsigned char* model; float was[16], mine[16]; };
static Moved g_moved[DRAWN_MOST];
static int   g_movedN = 0;
static SRWLOCK g_rigLock = SRWLOCK_INIT;

static void NoteDrawn(unsigned char* model) {
    if (g_drawnSerial != g_serial) { g_drawnSerial = g_serial; g_drawnN = 0; }
    for (int i = 0; i < g_drawnN; i++) if (g_drawn[i] == model) return;
    if (g_drawnN < DRAWN_MOST) g_drawn[g_drawnN++] = model;
}

// Remember what the game had there, through any number of changes of ours.
static void NoteMoved(unsigned char* model, const float* was) {
    const float* m = (const float*)(model + 0x10);
    Moved* r = nullptr;
    for (int i = 0; i < g_movedN; i++) if (g_moved[i].model == model) r = &g_moved[i];
    if (!r) {
        if (g_movedN == DRAWN_MOST) { memmove(g_moved, g_moved + 1, sizeof(Moved) * (DRAWN_MOST - 1)); g_movedN--; }
        r = &g_moved[g_movedN++];
        r->model = model;
        memcpy(r->was, was, sizeof(r->was));
    }
    memcpy(r->mine, m, sizeof(r->mine));
}

// Give the game back its own matrix before it uses the model again. If it has
// already written a new one, that one stands.
static void GiveBack(unsigned char* model) {
    for (int i = 0; i < g_movedN; i++) {
        if (g_moved[i].model != model) continue;
        float* m = (float*)(model + 0x10);
        if (memcmp(m, g_moved[i].mine, sizeof(g_moved[i].mine)) == 0) memcpy(m, g_moved[i].was, sizeof(g_moved[i].was));
        g_moved[i] = g_moved[--g_movedN];
        return;
    }
}

static const uintptr_t RVA_MODEL_MOVED       = 0xAF5740;     // the game's own "this model moved", ends both updates
static void ModelMoved(unsigned char* model) {
    *(model + 0xC0) = 1;
    ((void (*)(void*))(g_base + RVA_MODEL_MOVED))(model);
}

// THE HANDS' OWN FIELD OF VIEW.
//
// A view angle for the hands and weapon alone is the drawn body stretched or
// squeezed across the line of sight, about the eyes: something at the edge of a
// 70 degree view then lands at the edge of the 88 degree one. Depth is left
// alone, so nothing gets nearer to the eyes or pokes through them. The place
// the hands rest at is kept, so the slider changes their size and perspective
// and not where they are. Looking down at himself he is drawn as he is.
static V3    g_gripSeen = { 0, -0.24f, 0.4f };  // where the hands rest, from the eyes, in the view
static float g_bow = 0.0f;                      // 1 while a bow is drawn or aimed
static float g_handScale = 1.0f;                // for the log
static volatile LONG g_scaledFrames = 0;
// How much wider everything is drawn, and the part of the hands' resting place
// that is given back so they stay put. A bow's zoom is only the first: the bow
// then keeps its place on the screen while the world comes closer.
static float HandScale(float* give) {
    float keep = Clamp((1.0f - Smooth01((DownPart() - 0.45f) / 0.45f)) * g_rigWeight * (1.0f - g_duck), 0.0f, 1.0f);
    float normal = tanf(Clamp(g_halfView, 0.1f, 1.4f));
    float zoom = 1.0f + (Clamp(tanf(Clamp(g_seenHalf, 0.1f, 1.4f)) / normal, 0.2f, 4.0f) - 1.0f) * keep;
    float own = 1.0f + (Clamp(normal / tanf(Clamp(HandHalf(), 0.1f, 1.4f)), 0.2f, 4.0f) - 1.0f) * keep;
    // Looking down, giving it back would lift his neck into the view.
    float most = 1.4f - 1.15f * Smooth01(DownPart() / 0.35f), g = (own - 1.0f) * zoom;
    *give = g > most ? most : g;
    return zoom * own;
}

// The same, kept for what is not a model (PlaceGlow).
static struct { Piece turn; V3 eye, ahead, keep; float more; LONG serial; } g_late = {};
static void TurnWithView(V3 eye, float yaw, float pitch, V3 right, V3 ahead) {
    g_late.serial = 0;
    if (g_drawnSerial != g_serial || g_drawnN == 0) return;
    if (GetCurrentThreadId() != g_poseThread) { InterlockedIncrement(&g_lateOther); return; }
    // The arrow points exactly where the view does, so with a bow all of the tilt is his.
    float dy = WrapAngle(yaw - g_planYaw), dp = (pitch - g_planPitch) * (0.8f + 0.2f * g_bow);
    V3 step = eye - g_planEye;
    bool turn = g_lateFix && g_rigWeight >= 1.0f;
    if (turn && (fabsf(dy) > 0.6f || fabsf(dp) > 0.6f || Length(step) > 0.5f)) { InterlockedIncrement(&g_lateSkipped); turn = false; }
    float give = 0.0f, scale = HandScale(&give), more = scale - 1.0f;
    g_handScale = scale;
    bool stretch = fabsf(more) > 0.002f;
    if (!turn && !stretch) return;
    Piece p = { { 0, 0, 0, 1 }, eye, eye };
    if (turn) {
        if (fabsf(dy) > g_lateYawMost) g_lateYawMost = fabsf(dy);
        if (Length(step) > g_mismatchMost) g_mismatchMost = Length(step);
        float s = -sinf(dp * 0.5f);
        Q4 tilt = { right.x * s, right.y * s, right.z * s, cosf(dp * 0.5f) };
        p = { Multiply(tilt, YawQ(dy)), g_planEye, eye };
    }
    V3 above = Cross(ahead, right);
    V3 keep = (right * g_gripSeen.x + above * g_gripSeen.y) * -give;
    auto wide = [&](V3 v) { return v + (v - ahead * Dot(v, ahead)) * more; };
    g_late = { p, eye, ahead, stretch ? keep : V3{ 0, 0, 0 }, stretch ? more : 0.0f, g_serial };
    for (int i = 0; i < g_drawnN; i++) {
        __try {
            float* m = (float*)(g_drawn[i] + 0x10);
            float was[16];
            memcpy(was, m, sizeof(was));
            for (int k = 0; k < 3; k++) *(V3*)(m + k * 4) = Rotate(p.turn, *(V3*)(m + k * 4));
            *(V3*)(m + 12) = Apply(p, *(V3*)(m + 12));
            if (stretch) {
                for (int k = 0; k < 3; k++) *(V3*)(m + k * 4) = wide(*(V3*)(m + k * 4));
                *(V3*)(m + 12) = eye + wide(*(V3*)(m + 12) - eye) + keep;
            }
            NoteMoved(g_drawn[i], was);
            ModelMoved(g_drawn[i]);
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    if (turn) InterlockedIncrement(&g_lateDone);
    if (stretch) InterlockedIncrement(&g_scaledFrames);
}

// A record of every frame, written out by the configurator's own thread.
struct FrameRow { float v[26]; };
static const int ROWS = 4096;
static FrameRow g_rows[ROWS];
static volatile LONG g_rowAt = 0;
static V3 g_planRoot = { 0, 0, 0 };
static float g_neckSeen[3] = { 0, 0, 0 };

// AIMING A BOW, OR LOOKING THROUGH THE BINOCULARS.
//
// The game has a view of its own for that, a second operator beside the follow
// camera, and the in-game camera moves from one to the other. Its position is
// the game's: the arrow is aimed with it, so it is never written. His body is
// hung from THAT view instead, by carrying how far it stands from ours.
//
//     operator    IngameCameraOperator, update = vtable slot 4
//     +0x10       the matrix on screen, +0x90 its vertical field of view
//     +0xD0 +0xD4 +0xD8   the view in use, "on the way to another", the other
//     +0x500      the follow operator, inside it
static const uintptr_t RVA_INGAME_SLOT4  = 0x10F4788;
static const uintptr_t RVA_INGAME_UPDATE = 0x495B60;
static const uintptr_t RVA_INGAME_VTABLE = 0x10F4768;
static const int OFF_FOLLOW_IN_INGAME = 0x500, VIEW_AIM = 2;
static FollowUpdateFn g_ingameUpdate = nullptr;
static V3    g_aimOff = { 0, 0, 0 };            // the aiming view, from where his eyes would be
static bool  g_aimView = false;                 // that view is on screen
static bool  g_aimWaits = false;                // this frame's body waits for it
static volatile LONG g_aimFrames = 0;

// WHOSE VIEW IT IS. The in-game camera has ten views; the first five are him being
// played, the others look at him from outside or tell a story:
//     0 action, 1 default, 2 aiming, 3 follow, 4 normal
//     5 cutscene, 6 fallen to his death, 7 grabbed, 8 menu, 9 event
// And the camera manager, [singleton+0x20], has cameras beside the in-game one
// (+0x48, 2 is that one): the character creator's, a cutscene's.
static int  g_viewNow = -1, g_cameraNow = -1;
static bool g_viewOurs = true;
static volatile LONG g_aside = 0;                // the level editor has a camera of its own up
static void ReadView(const unsigned char* ingame, float dt) {
    int view = -1, other = -1, camera = -1; bool ours = true;
    __try {
        if (g_ingameUpdate && *(const uintptr_t*)ingame == g_base + RVA_INGAME_VTABLE) {
            view = *(const int*)(ingame + 0xD0);
            if (*(const int*)(ingame + 0xD4)) other = *(const int*)(ingame + 0xD8);
        }
        unsigned char* singleton = *(unsigned char**)(g_base + RVA_GAME_SINGLETON);
        unsigned char* manager = singleton ? *(unsigned char**)(singleton + 0x20) : nullptr;
        if (manager) camera = *(int*)(manager + 0x48);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    static int home = 2; static float walked = 0.0f;
    // Walked about with another number for seconds: then that is the in-game one here.
    walked = !g_aside && camera >= 0 && camera != home && view >= 0 && view <= 4 && g_actionFree && g_camSpeed > 1.0f ? walked + dt : 0.0f;
    if (walked > 5.0f) { home = camera; if (Log) Log("view: camera %d is the in-game one", camera); }
    ours = (view <= 4 && other <= 4) && (camera < 0 || camera == home) && !g_aside;
    if ((view != g_viewNow || camera != g_cameraNow || ours != g_viewOurs) && Log) Log("view: %d of camera %d - %s", view, camera, ours ? "his eyes" : "seen from outside, head shown");
    g_viewNow = view; g_cameraNow = camera; g_viewOurs = ours;
}

static bool Aiming(const unsigned char* ingame) {
    __try {
        if (!g_ingameUpdate || *(const uintptr_t*)ingame != g_base + RVA_INGAME_VTABLE) return false;
        return *(const int*)(ingame + 0xD0) == VIEW_AIM ||
               (*(const int*)(ingame + 0xD4) != 0 && *(const int*)(ingame + 0xD8) == VIEW_AIM);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

static void PlaceEyes(unsigned char* op, float dt, bool aim) {
    void* singleton = *(void**)(g_base + RVA_GAME_SINGLETON);
    void* player = singleton ? *(void**)((unsigned char*)singleton + OFF_PLAYER_IN_SINGLETON) : nullptr;
    if (!player) { g_rigHave = false; return; }
    __declspec(align(16)) float buf[16] = { 0 };
    const float* body = (*(WorldMatrixFn**)player)[0x138 / sizeof(void*)](player, buf);
    if (!body) body = buf;

    // Forward from the view's RIGHT row: it stays level at any pitch, so it is
    // still exact when he looks straight up or down.
    const float* right = (const float*)(op + 0x10);
    float len = sqrtf(right[0] * right[0] + right[2] * right[2]);
    if (!(len > 0.5f && len < 1.5f)) return;
    float yaw = atan2f(-right[2], right[0]);
    float pitch = asinf(Clamp(((const float*)(op + 0x30))[1], -1.0f, 1.0f));

    V3 root = { body[12], body[13], body[14] };
    float bodyYaw = atan2f(body[8], body[10]);
    if (dt > 0.0f && dt < 0.5f) g_frameDt = dt;
    bool posedFirst = g_stepped == g_serial && g_drawnSerial == g_serial;
    RigStep(root, bodyYaw);
    V3 eye = EyeAt(root, bodyYaw, yaw);
    V3 was = *(V3*)(op + 0x40);
    g_seenHalf = g_halfView;
    if (aim) {
        float fov = *(const float*)(op + 0x90);
        if (fov > 0.05f && fov < 2.8f) g_seenHalf = fov * 0.5f;
        V3 off = was - eye;
        if (Length(off) < 3.0f) { g_aimOff = off; eye = was; }  // further off it is not on him at all
        else g_aimOff = { 0, 0, 0 };
        InterlockedIncrement(&g_aimFrames);
    } else {
        g_aimOff = { 0, 0, 0 };
        *(V3*)(op + 0x40) = eye;
    }
    g_aimView = aim;
    TurnWithView(eye, yaw, pitch, { right[0] / len, right[1], right[2] / len }, *(const V3*)(op + 0x30));

    if (Log) {
        FrameRow& r = g_rows[(unsigned)g_rowAt % ROWS];
        float v[26] = { dt, root.x, root.y, root.z, bodyYaw, yaw, pitch, eye.x, eye.y, eye.z,
                        g_rawHead[0], g_rawHead[1], g_rawHead[2], g_eyeH, g_rigOff.x, g_rigOff.z,
                        root.x - g_planRoot.x, root.z - g_planRoot.z, g_planYaw, g_shownYaw,
                        (float)((g_actionFree ? 1 : 0) | (g_dodgeLatch ? 2 : 0) | (g_inMenu ? 4 : 0) | (posedFirst ? 8 : 0) | (g_sprintOn ? 16 : 0) | (aim ? 32 : 0)),
                        (float)g_drawnN, was.x, was.z, g_neckSeen[1], g_neckSeen[2] };
        memcpy(r.v, v, sizeof(v));
        InterlockedIncrement(&g_rowAt);
    }

    if (g_viewHave && dt > 0.0005f) {
        g_yawRate   = Clamp(WrapAngle(yaw - g_viewYaw) / dt, -12.0f, 12.0f);
        g_pitchRate = Clamp((pitch - g_viewPitch) / dt, -12.0f, 12.0f);
    }
    g_viewYaw = yaw; g_viewPitch = pitch; g_viewHave = true;
    g_eyesPlacedMs = GetTickCount64();
    g_armDt = dt;

    // His ground speed, for the sprint test and the walk animation.
    if (g_lastEyeHave && dt > 0.0005f) {
        float vx = (body[12] - g_lastEyePos[0]) / dt, vz = (body[14] - g_lastEyePos[2]) / dt;
        float v = sqrtf(vx * vx + vz * vz);
        if (v < 30.0f) g_speedF += (v - g_speedF) * (1.0f - expf(-dt * 10.0f));
        g_camSpeed = g_speedF;
    }
    for (int i = 0; i < 3; i++) g_lastEyePos[i] = body[12 + i];
    g_lastEyeHave = true;
    InterlockedIncrement(&g_cameraFrames);
}

static void HangWithoutHands();
static void FinishFrame(unsigned char* op, float dt, bool aim) {
    AcquireSRWLockExclusive(&g_rigLock);
    __try { HangWithoutHands(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    __try { PlaceEyes(op, dt, aim); }
    __except (EXCEPTION_EXECUTE_HANDLER) { g_rigHave = false; }
    InterlockedIncrement(&g_serial);
    ReleaseSRWLockExclusive(&g_rigLock);
}

// OVER THE SHOULDER. The game's own sideways setting (cam+0xD3C) is measured from
// the way HE faces, so the camera would swing across whenever he turns around. This
// moves the finished camera to its own right. Closer to him than a meter, pushed in
// by a wall, less of it is used, and none right behind his neck.
static float g_side3 = 0.0f;
static volatile LONG g_sideFrames = 0;
static void Shoulder(unsigned char* op) {
    if (fabsf(g_side3) < 0.004f) return;
    __try {
        void* player = PlayerObject();
        if (!player) return;
        __declspec(align(16)) float buf[16] = { 0 };
        const float* body = (*(WorldMatrixFn**)player)[0x138 / sizeof(void*)](player, buf);
        if (!body) body = buf;
        const V3 right = *(const V3*)(op + 0x10);
        V3& at = *(V3*)(op + 0x40);
        const float len = Length(right), away = Length(at - V3{ body[12], body[13] + 1.4f, body[14] });
        if (!(len > 0.5f && len < 1.5f) || !(away < 40.0f)) return;
        at = at + right * (g_side3 / len * Smooth01((away - 0.3f) / 0.9f));
        InterlockedIncrement(&g_sideFrames);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// Nearer or farther: the game's own number for it (operator +0x348, the camera's +0xD48)
// goes there within a fifth of a second, on the game's own frames.
static volatile float g_farWant = 0.0f, g_farNow = 0.0f;
static volatile ULONGLONG g_farAt = 0;
static void Farther(unsigned char* op, float dt) {
    if (g_farNow <= 0.0f || g_farWant <= 0.0f || !(dt > 0.0f && dt < 1.0f)) return;
    const float left = g_farWant - g_farNow, now = fabsf(left) < 0.002f ? g_farWant : g_farNow + left * (1.0f - expf(-12.0f * dt));
    __try { *(float*)(op + 0x348) = now; g_farNow = now; g_farAt = GetTickCount64(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
static void FollowUpdate(unsigned char* op, float dt) {
    Farther(op, dt);
    g_followUpdate(op, dt);
    ReadView(op - OFF_FOLLOW_IN_INGAME, dt);
    if (!g_pivotFromBody) Shoulder(op);
    if (!g_pivotFromBody || !g_headHaveF) { g_rigHave = g_lastEyeHave = g_viewHave = g_aimView = false; return; }
    if (Aiming(op - OFF_FOLLOW_IN_INGAME)) {
        // The view he aims through is finished after this. The follow camera
        // still goes to his eyes: the way in and out is a blend with it.
        __try {
            float a = atan2f(-((const float*)(op + 0x10))[2], ((const float*)(op + 0x10))[0]);
            V3 root = { g_lastEyePos[0], g_lastEyePos[1], g_lastEyePos[2] };
            if (g_rigHave && g_lastEyeHave) *(V3*)(op + 0x40) = EyeAt(root, g_bodyYawNow, a);
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
        g_aimWaits = true;
        return;
    }
    FinishFrame(op, dt, false);
}

// THE EQUIPMENT SCREEN, FROM IN FRONT OF HIM.
//
// The game turns its own camera over to these menus as view 8 and leaves it on the
// side it was on, which in first person is behind his head. While that view is up
// first person lets go of him altogether (NoteTurnSelf), and the picture the game
// made is swung around him, as a whole, until it is his face it looks at. That is
// done to the finished view, so where he stands on the screen, the distance and the
// right stick stay the game's own. It fades with the game's own blend in and out.
//     +0x0D0 the view   +0x0D4 blending   +0x0D8 from   +0x0DC / +0x0E0 time left of
//     +0x1160 the menus' camera, inside it
static const int VIEW_MENU = 8, OFF_MENU_IN_INGAME = 0x1160;
static const uintptr_t RVA_MENU_CAMERA = 0x10ACA98;
static float g_menuTurn = 0.0f;
static volatile LONG g_menuViews = 0, g_menuFrames = 0;

static bool BodyYaw(V3* at, float* yaw) {
    void* player = PlayerObject(); if (!player) return false;
    __declspec(align(16)) float buf[16] = { 0 };
    const float* m = (*(WorldMatrixFn**)player)[0x138 / sizeof(void*)](player, buf); if (!m) m = buf;
    *at = { m[12], m[13], m[14] }; *yaw = atan2f(m[8], m[10]);
    return m[8] * m[8] + m[10] * m[10] > 0.5f;
}
static void FaceHim(unsigned char* op, float dt) {
    static bool open = false, have = false; static float since = 0.0f;
    if (*(const uintptr_t*)op != g_base + RVA_INGAME_VTABLE) return;
    const int view = *(const int*)(op + 0xD0), from = *(const int*)(op + 0xD4) ? *(const int*)(op + 0xD8) : -1;
    if (view != VIEW_MENU && from != VIEW_MENU) { open = have = false; g_menuTurn = 0.0f; return; }
    const float all = *(const float*)(op + 0xE0), left = from >= 0 && all > 0.001f ? Clamp(*(const float*)(op + 0xDC) / all, 0.0f, 1.0f) : 0.0f;
    const float much = view == VIEW_MENU ? 1.0f - left : left;
    V3 at; float body; if (!BodyYaw(&at, &body)) return;
    if (!open) { open = true; have = false; since = 0.0f; InterlockedIncrement(&g_menuViews); }
    // Where the game's own menu camera stands. He may still be turning as it opens;
    // after that the right stick is free to go around him.
    if (view == VIEW_MENU && since < 1.2f) {
        const unsigned char* menu = op + OFF_MENU_IN_INGAME;
        const bool his = *(const uintptr_t*)menu == g_base + RVA_MENU_CAMERA;
        const V3 d = *(const V3*)((his ? menu : op) + 0x40) - at;
        since += dt;
        if (d.x * d.x + d.z * d.z > 0.04f && (his || from < 0)) {
            float to = WrapAngle(body - atan2f(d.x, d.z)); if (fabsf(to) < 0.35f) to = 0.0f;     // already in front
            if (!have) { have = true; g_menuTurn = to; if (Log) Log("menu view: %.0f deg around him from the game's own, to his face", to * 57.3f); }
            else g_menuTurn = WrapAngle(g_menuTurn + WrapAngle(to - g_menuTurn) * (1.0f - expf(-dt * 10.0f)));
        }
    }
    const float a = g_menuTurn * much; if (fabsf(a) < 0.0005f) return;
    float* m = (float*)(op + 0x10);
    for (int i = 0; i < 3; i++) *(V3*)(m + i * 4) = Rotate(YawQ(a), *(V3*)(m + i * 4));
    *(V3*)(m + 12) = at + Rotate(YawQ(a), *(V3*)(m + 12) - at);
    InterlockedIncrement(&g_menuFrames);
}

static void IngameUpdate(unsigned char* op, float dt) {
    g_aimWaits = false;
    LONG serial = g_serial;
    g_ingameUpdate(op, dt);
    if (g_pivotFromBody) { __try { FaceHim(op, dt); } __except (EXCEPTION_EXECUTE_HANDLER) {} }
    if (!g_pivotFromBody || !g_headHaveF) { g_aimWaits = false; return; }
    if (g_serial == serial && (g_aimWaits || Aiming(op))) FinishFrame(op, dt, true);
    g_aimWaits = false;
}

// THE ARMS AND WEAPON, HELD UP IN VIEW.
//
// The body is animated for a camera behind him, so his hands sit below the
// view. ChrAsmModelPoseBone copies his skeleton into the model that is DRAWN,
// once per armor piece, and the weapon hangs off that model. After the copy both
// hands are moved together: up, forward, and around his eyes with the view's
// pitch. His shoulders stay where they are and the elbows bend to reach, so
// nothing tears and shoulder armor stays out of the view. Both hands always get
// the same movement, so a two-handed grip and every swing keep their shape.
// The skeleton that attacks, blocks and collisions use is not touched.
static const uintptr_t RVA_DRAWN_POSE_SLOT4  = 0x10E1408;
static const uintptr_t RVA_DRAWN_POSE_UPDATE = 0x343A20;
static const uintptr_t RVA_HELD_SLOT4        = 0x10E13B8;    // what hangs on the drawn body: weapon, shield, flask
static const uintptr_t RVA_HELD_UPDATE       = 0x3441F0;
typedef void* (*PoseUpdateFn)(unsigned char* self, void* a, void* b, void* c);
static PoseUpdateFn g_poseUpdate = nullptr;
static PoseUpdateFn g_heldUpdate = nullptr;
static float g_armUp = 0.24f, g_armAhead = 0.15f, g_armPitch = 0.8f;
static float g_armWeight = 0.0f;
// A lifted hand turns with its forearm. The wrist may bend at most this much
// more than the animation bends it.
static float g_wristMost = 0.44f;       // radians
static float g_twoHands = 0.0f;         // 1 while both hands share one grip
static float g_wristWas = 0.0f, g_wristNow = 0.0f;   // for the log
// Between actions the hands are kept at least this far under and ahead of his
// eyes. A swing is left as it was animated.
static float HOLD_BELOW = 0.18f;
static const float HOLD_AHEAD = 0.34f, HOLD_MOST = 0.35f, HOLD_RATE = 5.0f, UPPER_BELOW = 0.08f;
// In a wide view the same place is nearer to the middle of the picture, and his arms stood high
// in it. So they rest at least this far down from the middle to the lower edge.
static const float REST_DOWN = 0.80f, UPPER_DOWN = 0.60f;
static float HoldBelow() { return max(HOLD_BELOW, REST_DOWN * HOLD_AHEAD * tanf(Clamp(HandHalf(), 0.1f, 1.0f))); }
static float UpperBelow() { return max(UPPER_BELOW, UPPER_DOWN * HOLD_AHEAD * tanf(Clamp(HandHalf(), 0.1f, 1.0f))); }
static float g_holdUp = 0.0f, g_holdAhead = 0.0f;
// Running carries the weapon low and pointing behind him, out of view. While he
// moves, most of the grip he stands with is kept, so what is left of the run is
// its sway. A hand up near his face is a guard or a drink and is never touched.
static const float CARRY = 0.985f, GUARD_BELOW = 0.27f, ONE_GRIP = 0.27f;
static float g_carry = 0.0f, g_standFor = 0.0f;
// Between actions the weapon is also turned inward about his grip, so its head
// is in view and not past the edge of it.
static const float INWARD = 0.24f;
static float g_inward = 0.0f;
// The hands trail a turn of the view a little and settle after it.
static float g_swayYaw = 0.0f, g_swayPitch = 0.0f;
static bool  g_restHave = false;
static volatile LONG g_carryFrames = 0;
static volatile LONG g_armFrames = 0;
static LONGLONG g_armTicks = 0;
static const int MAX_BONES = 256;
struct BoneLink { short parent, child, next, pad[5]; };
struct Arm { int collar, upper, fore, hand; };
static const void* g_armSkeleton = nullptr;
static int  g_armCount = 0;
static Arm  g_arms[2];
// Which piece of an arm each bone moves with: 0 none, then for each arm
// upper arm, forearm, hand (1 2 3 and 4 5 6), then what bends the skin between them (BendSkin): 7 8 the forearms' twist, 9 10 the elbows.
static unsigned char g_armPart[MAX_BONES];
static int g_skin[2][2] = { { -1, -1 }, { -1, -1 } };           // each arm's twist bone and elbow bone, once they are told apart

// The arms are the two branches of one bone that carry whole hands (over twenty
// bones each); nothing else on a human skeleton does. Parents come first.
static bool FindArmsWith(const unsigned char* skeleton, int count, int leastArm, int leastHand);
static bool FindArms(const unsigned char* skeleton, int count) {
    if (skeleton == g_armSkeleton && count == g_armCount) return true;
    return FindArmsWith(skeleton, count, 20, 10) || FindArmsWith(skeleton, count, 8, 4);
}
static bool FindArmsWith(const unsigned char* skeleton, int count, int leastArm, int leastHand) {
    if (count < 40 || count > MAX_BONES) return false;
    const BoneLink* link = *(const BoneLink* const*)(skeleton + 0x20);
    int below[MAX_BONES] = { 0 }, collar[2], found = 0;
    for (int i = count - 1; i > 0; i--) {
        if (link[i].parent >= i) return false;
        if (link[i].parent >= 0) below[link[i].parent] += below[i] + 1;
    }
    for (int i = 1; i < count && !found; i++)
        for (int k = i + 1; k < count && !found && below[i] >= leastArm && link[i].parent >= 0; k++)
            if (link[k].parent == link[i].parent && below[k] >= leastArm) { collar[0] = i; collar[1] = k; found = 1; }
    if (!found) return false;
    auto next = [&](int from) {                                 // the child that carries the hand
        int best = -1;
        for (int i = from + 1; i < count; i++)
            if (link[i].parent == from && (best < 0 || below[i] > below[best])) best = i;
        return best;
    };
    memset(g_armPart, 0, sizeof(g_armPart));
    for (int a = 0; a < 2; a++) {
        Arm& m = g_arms[a];
        m.collar = collar[a]; m.upper = next(collar[a]); if (m.upper < 0) return false; m.fore = next(m.upper); if (m.fore < 0) return false; m.hand = next(m.fore); if (m.hand < 0) return false;
        if (below[m.hand] < leastHand) return false;
        for (int i = collar[a] + 1; i < count; i++) {
            int up = link[i].parent;
            if (up < 0) continue;
            unsigned char part = 0;
            if (i == m.hand || g_armPart[up] == a * 3 + 3) part = 3;
            else if (i == m.fore || up == m.upper || up == m.fore) part = 2;
            else if (up == collar[a]) part = 1;
            if (part) g_armPart[i] = (unsigned char)(a * 3 + part);
        }
    }
    g_armSkeleton = skeleton; g_armCount = count; g_skin[0][0] = g_skin[0][1] = g_skin[1][0] = g_skin[1][1] = -1;
    return true;
}

struct Grip { V3 at; Q4 turn; };                                // a hand, measured from the eyes
static Grip g_rest[2];
static V3   g_shoulder[2], g_restShoulder[2];    // where his arms begin, from the eyes: now, and as he stood

// WHAT HE HOLDS. [player+0x378] is the game's ChrAsmCtrl, and [+0x28] of that keeps what
// is in his hands: which of a hand's three slots is out (+0x14 and +0x18) and the item in
// each, 72 bytes apart from +0x50 on. THE LEFT HAND IS THE FIRST in all of it: a Knight, who
// begins with one sword in his right hand, has nothing (3400000) out in the first and the
// sword in the second. [player+0xB8]+0x2E8 is the slot last used, counted slot * 2 + hand the
// same way. (The six numbers at [player+0x38]+0x4C are 0 for the player. They were what this
// was once compared with, and so no weapon was ever known.)
enum Holding { HOLD_OTHER = 0, HOLD_BOW = 1, HOLD_CATALYST = 2 };
static int g_holding = HOLD_OTHER, g_slotUsed = -1, g_idUsed = 0;
static bool g_ownsBow = false;                  // a bow in any of the six
static bool  g_twoWeapons = false;               // a weapon in each hand, no shield
static float g_dual = 0.0f;                      // eased, 1 while it is
static float g_dualSide = 0.29f, g_dualAngle = 0.14f;    // the menu's: from the middle, meters; outward, radians
static const float DUAL_RIGHT = 0.16f;
static bool IsShield(int id) { return id >= 11000000 && id < 12000000; }
static bool IsWeapon(int id) { return id > 0 && id != 3400000 && !IsShield(id); }     // 3400000: bare fists
static int KindOf(int id) {
    if ((id >= 4200000 && id < 4300000) || (id >= 4400000 && id < 4500000)) return HOLD_BOW;
    if ((id >= 3800000 && id < 4150000) || (id >= 4150000 && id < 4160000) ||
        (id >= 5400000 && id < 5420000) || (id >= 5540000 && id < 5550000)) return HOLD_CATALYST;
    return HOLD_OTHER;
}
enum Sort { SORT_NONE, SORT_WEAPON, SORT_SHIELD, SORT_BOW, SORT_UNSURE };
static int   g_sortOf[2] = { SORT_NONE, SORT_NONE };
static int SortOf(int id) { return id <= 0 || id == 3400000 ? SORT_NONE : IsShield(id) ? SORT_SHIELD : KindOf(id) == HOLD_BOW ? SORT_BOW : SORT_WEAPON; }
static const uintptr_t RVA_EQUIP = 0x10E0A38;
static int g_outNow[2] = { -1, -1 };            // right, left: the item; -1: not known
static int g_stance = 0;                        // how he holds them: 1 one in each hand, 2 and 3 both hands on the left or the right one
static bool g_guards = false;                   // the button of his left hand is held: that is how one blocks
static bool Items(const unsigned char* player, int out[2], int six[6]) {      // six: right and left of each slot
    const unsigned char* equip = *(const unsigned char* const*)(player + 0x378);
    if (!equip || *(const uintptr_t*)equip != g_base + RVA_EQUIP) return false;
    const unsigned char* e = *(const unsigned char* const*)(equip + 0x28);
    if (!e) return false;
    g_stance = *(const int*)(e + 0x10);
    for (int h = 0; h < 2; h++) {
        const int game = 1 - h, slot = *(const int*)(e + 0x14 + game * 4);
        for (int s = 0; s < 3; s++) six[s * 2 + h] = *(const int*)(e + 0x50 + (s + game * 3) * 72);
        out[h] = slot >= 0 && slot <= 2 ? six[slot * 2 + h] : -1;
    }
    return true;
}
static int g_usesNow = 0;                       // the item in use, by its animation (PlaceUsed)
// The buttons he holds, as controls.cpp has them: [[player+0xE8]+0x18]+0x20 is the pad, +0x12C what is
// held. Bits 1 and 3 are the left hand's light and strong attack.
static bool Guards(const unsigned char* player) {
    __try {
        const unsigned char* p = *(const unsigned char* const*)(player + 0xE8);
        if (p) p = *(const unsigned char* const*)(p + 0x18);
        if (p) p = *(const unsigned char* const*)(p + 0x20);
        return p && (*(const unsigned int*)(p + 0x12C) & 0xA) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
static void ReadHolding() {
    int slot = -1, id = 0, uses = 0; bool bow = false, dual = false; int out[2] = { -1, -1 };
    __try {
        unsigned char* player = (unsigned char*)PlayerObject();
        unsigned char* chr = player ? *(unsigned char**)(player + 0xB8) : nullptr;
        if (chr && *(int*)(chr + 0x520) > 0) uses = *(int*)(chr + 0x6E0);
        int six[6]; g_stance = 0; g_guards = player && Guards(player);
        if (chr && Items(player, out, six)) {
            for (int i = 0; i < 6; i++) bow |= KindOf(six[i]) == HOLD_BOW;
            dual = IsWeapon(out[0]) && IsWeapon(out[1]);
            // The hand he used last; before that, or if there is nothing in it, the one with a weapon.
            if (chr[0x2E8] < 6) slot = chr[0x2E8];
            int hand = slot >= 0 ? 1 - (slot & 1) : 0;
            if (!IsWeapon(out[hand]) && IsWeapon(out[1 - hand])) hand = 1 - hand;
            id = out[hand] > 0 ? out[hand] : 0;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { slot = -1; id = 0; bow = false; dual = false; uses = 0; out[0] = out[1] = -1; }
    for (int h = 0; h < 2; h++) { g_outNow[h] = out[h]; g_sortOf[h] = out[h] < 0 ? SORT_UNSURE : SortOf(out[h]); }
    if (id != g_idUsed && Log) Log("holds: right %d, left %d; slot %d used, item %d (%s)", out[0], out[1], slot, id,
        KindOf(id) == HOLD_BOW ? "a bow" : KindOf(id) == HOLD_CATALYST ? "casts spells" : "a weapon");
    if (dual != g_twoWeapons && Log) Log("holds: %s", dual ? "a weapon in each hand" : "one weapon");
    g_twoWeapons = dual;
    g_slotUsed = slot; g_idUsed = id; g_ownsBow = bow; g_holding = KindOf(id);
    g_usesNow = uses;
}

static V3    g_handOffset = { 0, 0, 0 };        // the position sliders: right, up, ahead, meters
// One weapon in each hand: the game's stance has one hand low by the hip and
// the other half raised. Between actions both come most of the way to an even
// place in the view.
static const float EVEN_SIDE = 0.23f, EVEN_PART = 0.9f, EVEN_MOST = 0.42f;
static V3    g_even[2] = { { 0, 0, 0 }, { 0, 0, 0 } };
static float g_side[2] = { 1.0f, -1.0f };       // which side of him each arm is on
// A bow: the arrow this far to its own side, and between shots the bow in front of him.
static const float BOW_SIDE = 0.06f, BOW_REST = 0.10f;
static bool HoldsBow(int a);
// A cast lifts the hand over his head, for a camera behind him.
static const float CAST_BELOW = 0.10f, CAST_MOST = 0.5f;
static float g_castDown[2] = { 0, 0 }, g_castAhead[2] = { 0, 0 };
static volatile LONG g_bowFrames = 0, g_castFrames = 0, g_evenFrames = 0, g_dualFrames = 0;
static float g_arrowOff = 0.0f;                 // for the log: the arrow against the view, radians

// A drawn bow is one thing in two hands. The line from the string hand to the
// bow hand is the arrow: it is laid along the view, a little under it and to
// its own side, and nothing about the grip or the draw changes.
static void PlaceBow(const Grip* now, Grip* out) {
    int rear = now[0].at.z < now[1].at.z ? 0 : 1, front = 1 - rear;
    Q4 look = Multiply(YawQ(-g_shownYaw), { -sinf(g_viewPitch * 0.5f), 0, 0, cosf(g_viewPitch * 0.5f) });
    V3 arrow = now[front].at - now[rear].at;
    Q4 turn = Between(arrow, Rotate(look, { 0, 0, 1 }));
    out[rear].at  = Rotate(look, V3{ g_side[rear] * BOW_SIDE, -0.16f, 0.12f } + g_handOffset);
    out[front].at = out[rear].at + Rotate(turn, arrow);
    for (int a = 0; a < 2; a++) out[a].turn = Multiply(turn, now[a].turn);
}

// WHAT HE USES. A lifegem, a herb, his flask: he lifts it beside his face, for a camera
// behind him. With the lift his arms have in first person it would be over his eyes, out of
// the picture. While the game says that he uses something, the hand that comes up is brought
// before his eyes instead, and half of what it does there is kept: the squeeze, the shake.
//
//     [player+0xB8]+0x520   over 0 while he uses an item
//                 +0x6E0    how: the number of its animation (c0001's a00_18_00NN)
struct Use { int motion; V3 held, at; };        // where the animation holds it, from the eyes, and where it is shown: to its own side, up, ahead
static const Use USES[] = {
    { 30, { 0.12f, -0.12f, 0.24f }, { 0.13f, -0.19f, 0.36f } },          // eats it
    { 40, { 0.12f, -0.12f, 0.24f }, { 0.13f, -0.19f, 0.36f } },          // drinks it
    { 50, { 0.20f, -0.20f, 0.33f }, { 0.06f, -0.10f, 0.33f } },          // crushes it
    { 190, { 0.20f, -0.20f, 0.33f }, { 0.06f, -0.10f, 0.33f } },         // takes it in
    { 200, { 0.12f, -0.12f, 0.24f }, { 0.13f, -0.19f, 0.36f } } };       // his flask
static const float USE_KEPT = 0.5f, USE_MOST = 0.06f;
static int   g_using = 0;                       // the animation's number, 0: nothing, or something thrown or laid down
static float g_use[2] = { 0, 0 };
static float g_useFor = 0.0f, g_useShown = 0.0f; static V3 g_useSeen = { 0, 0, 0 };     // for the log
static volatile LONG g_glows = 0;
static const Use* UseOf(int motion) { for (const Use& u : USES) if (u.motion == motion) return &u; return nullptr; }
static void PlaceUsed(const Grip* now, float k, Grip* out) {
    static const Use* last = &USES[2]; if (const Use* u = UseOf(g_using)) last = u;
    const Q4 look = Multiply(YawQ(-g_shownYaw), { -sinf(g_viewPitch * 0.5f), 0, 0, cosf(g_viewPitch * 0.5f) });
    for (int a = 0; a < 2; a++) {
        if (g_use[a] < 0.001f) continue;
        V3 more = (now[a].at - V3{ g_side[a] * last->held.x, last->held.y, last->held.z }) * USE_KEPT; const float len = Length(more); if (len > USE_MOST) more = more * (USE_MOST / len);
        const V3 goal = Rotate(look, V3{ g_side[a] * last->at.x, last->at.y, last->at.z } + g_handOffset + more);
        out[a].at = out[a].at + (goal - out[a].at) * (g_use[a] * k);
        out[a].turn = Toward(out[a].turn, Multiply(look, now[a].turn), g_use[a] * k);
    }
}

// Where both hands go: toward the standing grip, up and forward, around the
// eyes by the view's pitch, then closer to the eyes by `near`. k is how much of
// all of it to use; none of it is the animation as it was.
static void PlaceHands(const Grip* now, float k, float nearer, Grip* out) {
    float half = g_viewPitch * g_armPitch * k * 0.5f;
    Q4 turn = { -sinf(half), 0, 0, cosf(half) };
    V3 step = (g_handOffset + V3{ 0, g_armUp + g_holdUp, g_armAhead + g_holdAhead }) * k;
    for (int a = 0; a < 2; a++) {
        float c = g_carry * k;
        out[a].at   = Rotate(turn, now[a].at * (1.0f - c) + g_rest[a].at * c + step + (g_even[a] + V3{ 0, -g_castDown[a], g_castAhead[a] }) * k);
        out[a].turn = Multiply(turn, Toward(now[a].turn, g_rest[a].turn, c < 0.8f ? c * 1.2f : 0.96f));
    }
    // One weapon is turned inward to stay in view. With one in each hand that would
    // cross them, so each is turned to its own side instead (after the wrists).
    float in = g_inward * (1.0f - g_dual) * k * 0.5f;
    Q4 inward = { 0, -sinf(in), 0, cosf(in) };
    Q4 sway = Multiply(YawQ(g_swayYaw * k), { -sinf(g_swayPitch * k * 0.5f), 0, 0, cosf(g_swayPitch * k * 0.5f) });
    V3 grip = (out[0].at + out[1].at) * 0.5f;
    for (int a = 0; a < 2; a++) {
        out[a].at   = grip + Rotate(inward, out[a].at - grip);
        out[a].turn = Multiply(inward, out[a].turn);
        out[a].at   = Rotate(sway, out[a].at);
        out[a].turn = Multiply(sway, out[a].turn);
    }
    if (g_bow > 0.001f) {
        Grip bow[2];
        PlaceBow(now, bow);
        for (int a = 0; a < 2; a++) {
            out[a].at   = out[a].at + (bow[a].at - out[a].at) * (g_bow * k);
            out[a].turn = Toward(out[a].turn, bow[a].turn, g_bow * k);
        }
    }
    V3 pull = (out[0].at + out[1].at) * (-0.5f * nearer * k);
    out[0].at = out[0].at + pull;
    out[1].at = out[1].at + pull;
}

// WHERE A WEAPON POINTS. Every weapon of the game is made with its blade down its own -y
// from the grip (measured on their models), so what is drawn in a hand says where the
// blade points from that hand. Between actions it is raised to at least g_weaponTilt over
// the line he looks along; one that is held higher stays. Shields and bows are not.
static float g_weaponTilt = 1.40f;              // the menu's, radians
static V3    g_blade[2] = { { 0, 0, 0 }, { 0, 0, 0 } };        // in the hand's own space
static Q4    g_handTurn[2] = { { 0, 0, 0, 1 }, { 0, 0, 0, 1 } };
static LONG  g_bladeAt[2] = { 0, 0 };
static float g_raise = 0.0f, g_bladeWas = 0.0f, g_bladeNow = 0.0f;      // eased; for the log, radians over the view
static volatile LONG g_raisedFrames = 0;
static bool Holds(int a) { return g_bladeAt[a] && g_serial - g_bladeAt[a] < 10; }
static int  HandOf(int a) { return g_side[a] > 0.0f ? 0 : 1; }
static bool HoldsBow(int a) {
    if (!Holds(a)) return false;
    if (g_sortOf[HandOf(a)] == SORT_BOW) return true;
    return g_sortOf[1 - HandOf(a)] == SORT_BOW && !Holds(1 - a);        // drawn with the other hand, it is held in this one
}
static bool HoldsBlade(int a) {
    if (!Holds(a) || HoldsBow(a)) return false;
    const int own = g_sortOf[HandOf(a)], other = g_sortOf[1 - HandOf(a)];
    return own == SORT_WEAPON || (g_twoHands > 0.5f && other == SORT_WEAPON && own != SORT_UNSURE);
}
// How a hand is turned on so that its blade points high enough. `turn` is the hand's.
static Q4 Raise(int a, Q4 turn, Q4 look) {
    const Q4 none = { 0, 0, 0, 1 }, back = { -look.x, -look.y, -look.z, look.w };
    V3 d = Rotate(back, Rotate(turn, g_blade[a]));
    const float over = asinf(Clamp(d.y, -1.0f, 1.0f));
    g_bladeWas = g_bladeNow = over;
    if (over >= g_weaponTilt && d.z >= 0.0f) return none;               // high enough
    // Up in front of him, over the line he looks along. One that rests on his shoulder or hangs
    // down behind him comes to the front as well.
    const float to = over > g_weaponTilt ? over : g_weaponTilt, z = d.z > 0.25f ? d.z : 0.25f, flat = sqrtf(d.x * d.x + z * z);
    g_bladeNow = to;
    const V3 goal = { d.x / flat * cosf(to), sinf(to), z / flat * cosf(to) };
    // First as one lifts it, up in the plane he looks along; what is left is to the side. The shorter
    // way from pointing down to pointing up may be any way around.
    const float deep = sqrtf(d.y * d.y + d.z * d.z); float lift = atan2f(goal.y, goal.z) - atan2f(d.y, d.z);
    lift *= Smooth01((deep - 0.1f) / 0.3f);
    const Q4 first = { -sinf(lift * 0.5f), 0, 0, cosf(lift * 0.5f) };
    const Q4 all = Multiply(Between(Rotate(first, d), goal), first);
    return Multiply(look, Multiply(all, back));
}

// AN EMPTY HAND. Nothing was drawn in it for a while (MoveHeld notes what is). Its
// fist hangs from the wrist in his stance; at rest it is turned to go on from the
// forearm and forward, as a guard is held.
static LONG  g_heldAt[2] = { 0, 0 };            // the frame something was last in it
static float g_empty[2] = { 0, 0 };
static float g_fistWas = 0.0f, g_fistNow = 0.0f;       // for the log: down from the view, radians
static volatile LONG g_emptyFrames = 0;
void FirstPerson::HandsTaken(bool taken) { InterlockedExchange64(&g_takenAt, taken ? (LONG64)GetTickCount64() : 0); }

// Once a frame: learn the standing grip, and ease what depends on time.
static void EaseArms(const Grip* now, float dt) {
    if (dt > 0.1f) dt = 0.1f;
    static float weightV = 0.0f;
    Spring(g_armWeight, weightV, g_dodgeLatch || g_inMenu || g_naturalOn || Swimming() ? 0.0f : 1.0f, g_dodgeLatch ? 18.0f : 12.0f, dt);
    g_armWeight = Clamp(g_armWeight, 0.0f, 1.0f);

    float sf = 1.0f - expf(-dt * 9.0f);
    g_swayYaw   += (Clamp(-g_yawRate * 0.014f, -0.038f, 0.038f) * g_swayScale - g_swayYaw) * sf;
    g_swayPitch += (Clamp(-g_pitchRate * 0.011f, -0.031f, 0.031f) * g_swayScale - g_swayPitch) * sf;

    ReadHolding();
    // He may walk while he uses something, which is not to stand with his weapon.
    if ((g_usesNow != 0) != (g_useFor > 0.0f) && Log) {
        if (g_usesNow) Log("items: he uses something (animation %d)%s", g_usesNow, UseOf(g_usesNow) ? ", his hand is brought before his eyes" : "");
        else Log("items: done after %.1f s, before his eyes for %.1f s at %.2f %.2f %.2f, its light moved with it %ld times", g_useFor, g_useShown, g_useSeen.x, g_useSeen.y, g_useSeen.z, InterlockedExchange(&g_glows, 0));
        if (g_usesNow) g_useShown = 0.0f;
    }
    g_useFor = g_usesNow ? g_useFor + dt : 0.0f;
    g_using = UseOf(g_usesNow) && !g_dodgeLatch && g_armUp > 0.0f ? g_usesNow : 0;
    const bool free = g_actionFree && !g_usesNow;
    for (int a = 0; a < 2; a++) {
        const float want = g_using ? Smooth01((now[a].at.y + 0.46f) / 0.16f) : 0.0f;
        g_use[a] += (want - g_use[a]) * (1.0f - expf(-dt * (want > g_use[a] ? 12.0f : 7.0f)));
        if (g_use[a] > 0.9f) g_useShown += dt;
    }
    // A bow is drawn when both hands are on it, apart, one ahead of the other.
    static float bowV = 0.0f;
    V3 line = now[1].at - now[0].at;
    float apart = Length(line), least = g_bow > 0.3f ? 0.22f : 0.30f;
    bool isBow = g_holding == HOLD_BOW || (g_aimView && g_ownsBow);
    bool bow = isBow && !g_dodgeLatch && g_armUp > 0.0f && (g_aimView || !free) &&
               apart > least && fabsf(line.z) > apart * (g_bow > 0.3f ? 0.45f : 0.6f);
    Spring(g_bow, bowV, bow ? 1.0f : 0.0f, 14.0f, dt);
    g_bow = Clamp(g_bow, 0.0f, 1.0f);
    if (bow) InterlockedIncrement(&g_bowFrames);

    bool still = free && !g_dodgeLatch && g_camSpeed < 0.05f && !bow && !g_aimView;
    // A hand up near his face is a guard only while the button for it is held: he swings
    // his arms as high as that when he runs, and was let go of with every step.
    static float guardFor = 0.0f; guardFor = g_guards ? 0.25f : guardFor > dt ? guardFor - dt : 0.0f;       // the shield is a moment longer on its way down
    bool guard = guardFor > 0.0f && (now[0].at.y > -GUARD_BELOW || now[1].at.y > -GUARD_BELOW);
    g_standFor = still && !guard ? g_standFor + dt : 0.0f;
    if (g_standFor > 0.5f) {
        float learn = g_carry > 0.05f ? 1.0f - expf(-dt * 5.0f) : 1.0f;      // in use: change it gently
        for (int a = 0; a < 2; a++) {
            g_rest[a].at = g_rest[a].at + (now[a].at - g_rest[a].at) * learn;
            g_rest[a].turn = Toward(g_rest[a].turn, now[a].turn, learn);
            g_restShoulder[a] = g_restShoulder[a] + (g_shoulder[a] - g_restShoulder[a]) * learn;
        }
        g_restHave = true;
    }
    // One hand on the weapon or two: a grip learned with the other is no use.
    static bool restTwo = false; const bool nowTwo = g_stance > 0 && g_stance < 4 ? g_stance > 1 : Length(now[0].at - now[1].at) < ONE_GRIP;
    if (g_standFor > 0.5f) restTwo = nowTwo;
    bool same = nowTwo == restTwo;
    bool carry = g_restHave && same && !guard && free && !g_dodgeLatch && g_armUp > 0.0f && !bow;
    // A roll takes the arms out of the view as they are; an attack lets go of the
    // steady grip quickly, but not all in one frame.
    static float carryV = 0.0f, inwardV = 0.0f;
    if (!g_dodgeLatch) { Spring(g_carry, carryV, carry ? CARRY : 0.0f, carry ? 12.0f : 26.0f, dt); g_carry = Clamp(g_carry, 0.0f, CARRY); }
    if (carry) InterlockedIncrement(&g_carryFrames);
    bool settle = free && !guard && !g_dodgeLatch && g_armUp > 0.0f && !bow;
    if (!g_dodgeLatch) Spring(g_inward, inwardV, settle ? INWARD : 0.0f, settle ? 9.0f : 24.0f, dt);

    g_raise += ((settle ? 1.0f : 0.0f) - g_raise) * (1.0f - expf(-dt * (settle ? 7.0f : 18.0f)));

    V3 mid = (now[0].at + now[1].at) * (0.5f * (1.0f - g_carry)) + (g_rest[0].at + g_rest[1].at) * (0.5f * g_carry);
    bool hold = free && g_armUp > 0.0f;
    float up = -HoldBelow() - (mid.y + g_armUp), ahead = HOLD_AHEAD - (mid.z + g_armAhead);
    up    = !hold || up < 0.0f ? 0.0f : up > HOLD_MOST ? HOLD_MOST : up;
    ahead = !hold || ahead < 0.0f ? 0.0f : ahead > HOLD_MOST ? HOLD_MOST : ahead;
    float two = nowTwo ? 1.0f : 0.0f;
    g_twoHands += (two - g_twoHands) * (1.0f - expf(-dt * 12.0f));
    float f = 1.0f - expf(-dt * HOLD_RATE);
    g_holdUp += (up - g_holdUp) * f;
    g_holdAhead += (ahead - g_holdAhead) * f;

    // One weapon in each hand, at rest: both to an even place.
    bool even = carry && settle && g_twoHands < 0.5f;
    if (even) InterlockedIncrement(&g_evenFrames);
    float ef = 1.0f - expf(-dt * (even ? 5.0f : 16.0f));
    bool dual = even && g_twoWeapons;
    g_dual += ((dual ? 1.0f : 0.0f) - g_dual) * (1.0f - expf(-dt * (dual ? 6.0f : 14.0f)));
    if (dual) InterlockedIncrement(&g_dualFrames);
    for (int a = 0; a < 2; a++) {
        V3 want = { 0, 0, 0 };
        if (even) {
            V3 at = g_rest[a].at + V3{ 0, g_armUp + up, g_armAhead + ahead };
            want = (V3{ g_side[a] * EVEN_SIDE, -HoldBelow(), HOLD_AHEAD } - at) * EVEN_PART;
            if (dual) want = V3{ g_side[a] * g_dualSide, -HoldBelow(), HOLD_AHEAD } - at;     // all the way, to where the menu says
            else if (HoldsBow(a)) want = V3{ g_side[a] * BOW_REST, -HoldBelow(), HOLD_AHEAD } - at;
            float len = Length(want);
            if (len > EVEN_MOST && !HoldsBow(a)) want = want * (EVEN_MOST / len);
        }
        g_even[a] = g_even[a] + (want - g_even[a]) * ef;
    }

    for (int a = 0; a < 2; a++) {
        bool empty = g_serial - g_heldAt[a] > 10 && g_twoHands < 0.3f && free && !guard && !bow && g_armUp > 0.0f && !g_dodgeLatch;
        g_empty[a] += ((empty ? 1.0f : 0.0f) - g_empty[a]) * (1.0f - expf(-dt * (empty ? 7.0f : 16.0f)));
        if (empty) InterlockedIncrement(&g_emptyFrames);
    }

    // A spell: a hand over his eyes comes down under them, and out in front.
    // Two hands on one staff come down as one.
    bool casting = g_holding == HOLD_CATALYST && !g_actionFree && !g_usesNow && !g_dodgeLatch && g_armUp > 0.0f;
    float down[2] = { 0, 0 }, out[2] = { 0, 0 };
    if (casting) {
        InterlockedIncrement(&g_castFrames);
        for (int a = 0; a < 2; a++) {
            down[a] = Clamp(now[a].at.y + g_armUp + g_holdUp + CAST_BELOW, 0.0f, CAST_MOST);
            out[a]  = down[a] > 0.0f ? Clamp(HOLD_AHEAD - (now[a].at.z + g_armAhead + g_holdAhead), 0.0f, HOLD_MOST) : 0.0f;
        }
    }
    for (int a = 0; a < 2; a++) {
        int b = 1 - a;
        float d = down[a] + (down[b] > down[a] ? down[b] - down[a] : 0.0f) * g_twoHands;
        float o = out[a] + (out[b] > out[a] ? out[b] - out[a] : 0.0f) * g_twoHands;
        g_castDown[a]  += (d - g_castDown[a]) * (1.0f - expf(-dt * (d > g_castDown[a] ? 16.0f : 5.0f)));
        g_castAhead[a] += (o - g_castAhead[a]) * (1.0f - expf(-dt * (o > g_castAhead[a] ? 12.0f : 5.0f)));
    }
}

// What was done to each hand this frame, in his own space, for what it holds.
static Piece g_handPiece[2];
static bool  g_handMoved = false;
static V3    g_bodyAxis[4];                                     // right, up, forward, position
static volatile LONG g_heldFrames = 0;
static float g_heldGap = 0.0f;

// The game's own "standing in a menu" flag, [[player+0xB8]+0x4CB]. The character
// creator does not set it.
static bool InMenu() {
    static bool was = false;
    bool now = false;
    __try {
        void* player = PlayerObject();
        unsigned char* chr = player ? *(unsigned char**)((unsigned char*)player + 0xB8) : nullptr;
        now = chr && chr[0x4CB] == 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) { now = false; }
    now = now || Hud::InCreator();
    if (now != was && Log) Log("menu: %s", now ? "open - head shown, arms at rest" : "closed");
    was = now;
    return now;
}

static bool IsPlayers(unsigned char* self) {
    void* singleton = *(void**)(g_base + RVA_GAME_SINGLETON);
    void* player = singleton ? *(void**)((unsigned char*)singleton + OFF_PLAYER_IN_SINGLETON) : nullptr;
    void* whose = *(void**)(self + 0x08);
    return player && whose && (whose == player || whose == (void*)g_probeOwner || whose == (void*)g_surveyObject);
}

// WHY THE ARMS DID NOT MOVE. Each distinct drawn body is described once.
static void ArmReport(unsigned char* self, const char* why) {
    static void* seen[40]; static char seenWhy[40]; static int n = 0, others = 0;
    if (!Log || n >= 40) return;
    for (int i = 0; i < n; i++) if (seen[i] == self && seenWhy[i] == why[0]) return;
    if (why[0] == 'o' && ++others > 12) { others = 12; return; }
    seen[n] = self; seenWhy[n++] = why[0];
    __try {
        void** q = (void**)self;
        Log("armdiag %s: body %p +08 %p +10 %p +18 %p +20 %p +28 %p | player %p owner %p chr %p | pivot %d head %d eyes %llu ms",
            why, (void*)self, q[1], q[2], q[3], q[4], q[5], PlayerObject(), g_probeOwner, g_surveyObject,
            (int)g_pivotFromBody, (int)g_headHaveF, GetTickCount64() - g_eyesPlacedMs);
        unsigned char* pose = *(unsigned char**)(self + 0x18) + 0x70;
        const unsigned char* sk = *(const unsigned char**)(pose + 0x08);
        int count = *(const int*)(pose + 0x10);
        float* bone = *(float**)(pose + 0x28);
        Log("armdiag   skeleton %p bones %d pose %p", (const void*)sk, count, (void*)bone);
        if (!sk || count < 1 || count > 400) return;
        const BoneLink* link = *(const BoneLink* const*)(sk + 0x20);
        for (int i = 0; i < count; i += 6) {
            char line[400]; int at = 0;
            for (int k = i; k < i + 6 && k < count; k++)
                at += sprintf(line + at, " %d<%d(%.2f %.2f %.2f)", k, (int)link[k].parent,
                              bone ? bone[k * 12] : 0.0f, bone ? bone[k * 12 + 1] : 0.0f, bone ? bone[k * 12 + 2] : 0.0f);
            Log("armdiag  %s", line);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { Log("armdiag   (unreadable)"); }
}

// THE DRAWN BODY.
//
// He is drawn as several models - boots, trousers, chest, gloves, hair - each
// with its own copy of the bones it needs. The one with both hands is solved;
// every other one follows it bone for bone, so a sleeve goes with its arm.
static Piece g_piece[11];                                       // what each part of an arm did
static bool  g_armsOn = false;
static float g_reachK = 1.0f, g_reachNear = 0.0f;
static Piece g_hang;                                            // the whole body, hung from the eyes
static LONG  g_bodySerial = 0;
static unsigned char* g_waiting[DRAWN_MOST];                    // models that came before the hands
static int   g_waitingN = 0;
static unsigned char* g_waitingHeld[DRAWN_MOST];
static int   g_waitingHeldN = 0;
static LONG  g_waitingSerial = 0;
static float g_was[MAX_BONES * 12];                             // the solved model's bones before
static int   g_wasN = 0;
struct PartMap { const void* skeleton; int count; const void* of; unsigned char part[MAX_BONES]; };
static PartMap g_maps[32];
static int   g_mapN = 0;
static volatile LONG g_piecesMoved = 0, g_mapped = 0, g_noHands = 0;

// THE SKIN OF AN ARM. Two bones at the elbow only bend skin, and the game makes them out of
// the others (0x24DA20, rules in c0001.flvpwv): the forearm's twist is the forearm turned about
// its length by half of what the hand is turned, the elbow the forearm turned back by half of
// its bend. A hand that is turned here without them is wrung off at the wrist and looks thin.
// So once the hands are placed the same rules are followed again. They are known by what they
// do: both start where the forearm does, and only the twist is a pure turn about its length.
static Q4 Inverse(Q4 q) { return { -q.x, -q.y, -q.z, q.w }; }
static float TurnAboutX(Q4 q) { return WrapAngle(2.0f * atan2f(q.x, q.w)); }
static Q4 AboutX(float a) { return { sinf(a * 0.5f), 0, 0, cosf(a * 0.5f) }; }
static const float WRIST_TWIST = 0.55f, FORE_ROLL = 1.4f;       // what stays between hand and forearm; the most a forearm is rolled for the rest, radians
static float g_twistWas = 0.0f, g_twistNow = 0.0f;              // for the log
static void FindSkin(const float* bone, int count) {
    const BoneLink* link = *(const BoneLink* const*)((const unsigned char*)g_armSkeleton + 0x20);
    for (int a = 0; a < 2; a++) {
        if (g_skin[a][0] >= 0) continue;
        int two[2] = { -1, -1 }, n = 0; const int fore = g_arms[a].fore;
        for (int i = fore + 1; i < count; i++) if (link[i].parent == g_arms[a].upper && Length(*(const V3*)(bone + i * 12) - *(const V3*)(bone + fore * 12)) < 0.002f) { if (n < 2) two[n] = i; n++; }
        if (n != 2) continue;
        float off[2]; for (int k = 0; k < 2; k++) { const Q4 q = Multiply(Inverse(*(const Q4*)(bone + fore * 12 + 4)), *(const Q4*)(bone + two[k] * 12 + 4)); off[k] = sqrtf(q.y * q.y + q.z * q.z); }
        const int twist = off[0] < off[1] ? 0 : 1; if (off[twist] > 0.01f || off[1 - twist] < 0.03f) continue;      // a straight arm does not tell
        g_skin[a][0] = two[twist]; g_skin[a][1] = two[1 - twist]; g_armPart[two[twist]] = (unsigned char)(7 + a); g_armPart[two[1 - twist]] = (unsigned char)(9 + a); g_mapN = 0;
        if (Log) Log("arm %d: its twist is bone %d, its elbow bone %d", a, two[twist], two[1 - twist]);
    }
}
// After the hands: the forearm is rolled for what the wrist should not take, and both skin bones are made again.
static void BendSkin(const float* bone, int a) {
    const auto turn = [&](int i) { return *(const Q4*)(bone + i * 12 + 4); };
    const Q4 upper = turn(g_arms[a].upper), fore = turn(g_arms[a].fore), hand = turn(g_arms[a].hand); Piece* const p = g_piece + a * 3; const V3 wrist = *(const V3*)(bone + g_arms[a].hand * 12) - *(const V3*)(bone + g_arms[a].fore * 12);
    p[7 - 2 * a] = p[9 - 2 * a] = p[2];
    if (g_skin[a][0] < 0 || Dot(Rotate(fore, { 1, 0, 0 }), wrist) < 0.98f * Length(wrist)) return;
    const Q4 twist = turn(g_skin[a][0]), elbow = turn(g_skin[a][1]), upperNew = Multiply(p[1].turn, upper), handNew = Multiply(p[3].turn, hand); Q4 foreNew = Multiply(p[2].turn, fore);
    const float had = WrapAngle(2.0f * TurnAboutX(Multiply(Inverse(fore), twist))), now = had + WrapAngle(TurnAboutX(Multiply(Inverse(foreNew), handNew)) - TurnAboutX(Multiply(Inverse(fore), hand)));
    const float keep = max(WRIST_TWIST, min(fabsf(had), 1.0f)), roll = Clamp(now - Clamp(now, -keep, keep), -FORE_ROLL, FORE_ROLL) * (1.0f - g_bow); if (a == 1) { g_twistWas = now; g_twistNow = now - roll; }
    foreNew = Multiply(foreNew, AboutX(roll)); p[2].turn = Multiply(foreNew, Inverse(fore));
    const Q4 half = Multiply(Inverse(fore), elbow), back = Multiply(Inverse(half), Inverse(half)), made = Multiply(Multiply(Inverse(upper), fore), Inverse(back));      // back: how it is bent; made: how it was made, straight
    Q4 bend = Multiply(Inverse(made), Multiply(Inverse(upperNew), foreNew)); if (bend.w < 0) bend = { -bend.x, -bend.y, -bend.z, -bend.w };
    const Q4 twistNew = Multiply(foreNew, AboutX((now - roll) * 0.5f)), elbowNew = Multiply(foreNew, Inverse(Toward({ 0, 0, 0, 1 }, bend, 0.5f)));
    p[7 - 2 * a].turn = Multiply(twistNew, Inverse(twist)); p[9 - 2 * a].turn = Multiply(elbowNew, Inverse(elbow));
}

static bool SolveArms(float* bone, int count, V3 neck) {
    auto at = [&](int i) { return *(V3*)(bone + i * 12); };
    // Measured from the neck the arms hang on. Where the hands go is set by the
    // eyes, which stand further ahead of the neck the more he looks down.
    V3 eye0 = neck + V3{ 0, g_neckUnder, NECK_BACK };
    Grip now[2], to[2];
    for (int a = 0; a < 2; a++) now[a] = { at(g_arms[a].hand) - eye0, *(Q4*)(bone + g_arms[a].hand * 12 + 4) };
    for (int a = 0; a < 2; a++) g_side[a] = at(g_arms[a].upper).x < neck.x ? -1.0f : 1.0f;
    for (int a = 0; a < 2; a++) g_shoulder[a] = at(g_arms[a].upper) - eye0;
    if (g_armDt > 0.0f) { EaseArms(now, g_armDt); g_armDt = 0.0f; }    // on the first piece of armor
    FindSkin(bone, count); if (g_armWeight < 0.005f) {
        // At a ship's wheel his arms are as the ship has them; they are still known from the rest of him (Hang).
        if (g_atHelm > 0.005f) for (int a = 0; a < 2; a++) for (int i = 0; i < 3; i++) { const V3 p = at(i == 0 ? g_arms[a].upper : i == 1 ? g_arms[a].fore : g_arms[a].hand); g_piece[a * 3 + 1 + i] = { { 0, 0, 0, 1 }, p, p }; if (i == 1) {
            // The plates on his shoulders would stand before his eyes: the shoulder goes back with his chest, around an elbow that stays.
            g_piece[7 + a] = g_piece[9 + a] = g_piece[a * 3 + 2]; const V3 arm = p - at(g_arms[a].upper); g_piece[a * 3 + 1] = { Between(arm, arm - g_torsoStep), p, p };
        } }
        return g_atHelm > 0.005f;
    }
    V3 eye = eye0 + (neck + Rotate(YawQ(-g_shownYaw), { 0, NeckUnder(), NeckBack() }) - eye0) * g_armWeight;
    // His shoulders go to and fro with every step, and took the hands along wherever these were
    // at the end of their reach. While the grip is steady the arms begin where they did as he
    // stood; that is out of the view unless he looks down at himself.
    V3 root[2];
    for (int a = 0; a < 2; a++) {
        V3 d = eye0 + g_restShoulder[a] - at(g_arms[a].upper); const float l = Length(d), most = 0.16f;
        if (l > most) d = d * (most / l);
        root[a] = at(g_arms[a].upper) + d * (g_restHave ? g_carry / CARRY * g_armWeight * (1.0f - Smooth01((DownPart() - 0.3f) / 0.4f)) : 0.0f);
    }
    float upperLen[2], foreLen[2];
    for (int a = 0; a < 2; a++) {
        upperLen[a] = Length(at(g_arms[a].fore) - at(g_arms[a].upper));
        foreLen[a]  = Length(at(g_arms[a].hand) - at(g_arms[a].fore));
        if (upperLen[a] < 0.05f || foreLen[a] < 0.05f) return false;
    }
    // Both hands move as one, so a weapon held in two stays in both. Out of
    // reach they come closer to the eyes first, which keeps them where they are
    // in the view; only past that is less of the movement used.
    auto fits = [&](float k, float nearer) {
        PlaceHands(now, k, nearer, to);
        for (int a = 0; a < 2; a++) {
            if (g_use[a] > 0.5f) continue;                      // it goes to a place of its own (PlaceUsed)
            float d = Length(eye + to[a].at - root[a]);
            if (d > (upperLen[a] + foreLen[a]) * 0.985f || d < fabsf(upperLen[a] - foreLen[a]) + 0.12f) return false;
        }
        return true;
    };
    float k = 1.0f, nearer = 0.0f;
    if (!fits(1.0f, 0.0f)) {
        const float MOST = 0.4f;
        bool enough = fits(1.0f, MOST);
        float good = enough ? MOST : 0.0f, bad = enough ? 0.0f : 1.0f;
        for (int i = 0; i < 8; i++) {
            float mid = (good + bad) * 0.5f;
            if (enough ? fits(1.0f, mid) : fits(mid, MOST)) good = mid; else bad = mid;
        }
        if (enough) nearer = good; else { k = good; nearer = MOST; }
    }
    // A bow is not shrunk toward the eyes: it is moved whole, further down.
    k += (1.0f - k) * g_bow; nearer *= 1.0f - g_bow;
    // The answer can switch from one frame to the next when he tumbles; the hands
    // glide to it, and are kept within reach of the shoulders on the way.
    static LONG easedAt = 0;
    if (easedAt != g_serial) {
        bool fresh = g_serial - easedAt > 10;
        easedAt = g_serial;
        float f = fresh ? 1.0f : 1.0f - expf(-g_frameDt * 14.0f);
        g_reachK += (k - g_reachK) * f;
        g_reachNear += (nearer - g_reachNear) * f;
    }
    PlaceHands(now, g_reachK * g_armWeight, g_reachNear, to); PlaceUsed(now, g_armWeight, to);
    const int passes = g_bow > 0.01f ? 20 : 3;                  // a bow is kept whole
    const float joined = 0.5f * g_twoHands + (1.0f - 0.5f * g_twoHands) * g_bow;
    const Q4 viewed = Multiply(YawQ(-g_shownYaw), { -sinf(g_viewPitch * 0.5f), 0, 0, cosf(g_viewPitch * 0.5f) });
    const V3 arrowWay = Rotate(viewed, { 0, 0, 1 });
    for (int pass = 0; pass < passes; pass++) {
        V3 pull[2] = { { 0, 0, 0 }, { 0, 0, 0 } };
        for (int a = 0; a < 2; a++) {
            V3 r = eye + to[a].at - root[a];
            float d = Length(r), most = (upperLen[a] + foreLen[a]) * 0.985f, least = fabsf(upperLen[a] - foreLen[a]) + 0.12f;
            if (d > most) {
                pull[a] = r * (most / d - 1.0f);
                // A drawn bow comes straight back along the arrow. Toward the shoulder of the
                // arm that holds it, it would leave the middle of the view for that side.
                float along = Dot(r, arrowWay), off2 = d * d - along * along;
                if (g_bow > 0.001f && off2 < most * most) pull[a] = pull[a] + (arrowWay * (sqrtf(most * most - off2) - along) - pull[a]) * g_bow;
            }
            else if (d < least && d > 1e-4f) pull[a] = r * (least / d - 1.0f);
        }
        for (int a = 0; a < 2; a++) to[a].at = to[a].at + pull[a] + pull[1 - a] * (pass < passes - 1 ? joined : 0.0f);
    }
    static bool told = false;
    if (!told && g_standFor > 1.5f && Log) {
        told = true;
        for (int a = 0; a < 2; a++) {
            V3 u = at(g_arms[a].upper), f = at(g_arms[a].fore), h = at(g_arms[a].hand); Q4 q = now[a].turn;
            Log("stand arm %d: shoulder %.3f %.3f %.3f elbow %.3f %.3f %.3f wrist %.3f %.3f %.3f turn %.3f %.3f %.3f %.3f eye %.3f %.3f",
                a, u.x, u.y, u.z, f.x, f.y, f.z, h.x, h.y, h.z, q.x, q.y, q.z, q.w, eye.y, eye.z);
            for (int i = g_arms[a].hand + 1; i < count; i++)
                if (g_armPart[i] == a * 3 + 3) { V3 p = at(i) - h; Log("stand   bone %d %.3f %.3f %.3f", i, p.x, p.y, p.z); }
        }
    }

    // Where the elbow goes for a wrist at `hand`; false when out of reach.
    auto bendArm = [&](int a, V3 hand, V3* out) {
        V3 shoulder = root[a], elbow = root[a] + (at(g_arms[a].fore) - at(g_arms[a].upper));
        V3 reach = hand - shoulder;
        float d = Length(reach);
        if (d > (upperLen[a] + foreLen[a]) * 0.995f || d < fabsf(upperLen[a] - foreLen[a]) + 0.05f) return false;
        V3 dir = reach * (1.0f / d);
        V3 bend = elbow - shoulder;
        bend = bend - dir * Dot(bend, dir);                     // the elbow keeps the side it bends to
        float bl = Length(bend);
        if (bl < 0.01f) { bend = V3{ 0, -1, 0 } - dir * -dir.y; bl = Length(bend); if (bl < 0.01f) return false; }
        // An arm that is empty, or on a big weapon's grip, has its elbow out in front as the game holds it:
        // lifted, the upper arm would cross the picture. Between actions it hangs, a little to its own side.
        const float hang = max(g_twoHands, g_empty[a]) * g_raise * g_armWeight * 0.85f * (1.0f - g_bow);
        if (hang > 0.001f) {
            V3 low = { g_side[a] * 0.45f, -1.0f, 0.0f }; low = low - dir * Dot(low, dir); const float ll = Length(low);
            if (ll > 0.05f) { const V3 to = bend * ((1.0f - hang) / bl) + low * (hang / ll); if (Length(to) > 0.05f) { bend = to; bl = Length(bend); } }
        }
        float along = (upperLen[a] * upperLen[a] - foreLen[a] * foreLen[a] + d * d) / (2.0f * d);
        float side2 = upperLen[a] * upperLen[a] - along * along;
        *out = shoulder + dir * along + bend * ((side2 > 0.0f ? sqrtf(side2) : 0.0f) / bl);
        return true;
    };
    V3 newElbow[2];
    for (int a = 0; a < 2; a++) if (!bendArm(a, eye + to[a].at, &newElbow[a])) return false;

    // TWO HANDS ON ONE WEAPON are one thing: wherever the hand goes that has it, the other is
    // where the game's grip has it from there. Both are then moved, together, to where they reach.
    const float onGrip = g_twoHands * (1.0f - g_bow) * (1.0f - max(g_use[0], g_use[1]));
    const auto together = [&](float upright) {
        if (onGrip < 0.01f) return true;
        const int w = Holds(0) == Holds(1) ? (g_side[0] > 0.0f ? 0 : 1) : Holds(0) ? 0 : 1, o = 1 - w; const Q4 own = Inverse(now[w].turn);
        to[o].at = to[o].at + (to[w].at + Rotate(Multiply(to[w].turn, own), now[o].at - now[w].at) - to[o].at) * onGrip;
        to[o].turn = Toward(to[o].turn, Multiply(Multiply(to[w].turn, own), now[o].turn), onGrip);
        // Upright, one hand is over the other: the upper one is kept under the eyes and out in front.
        if (upright > 0.001f) {
            const V3 h = Rotate(Inverse(viewed), to[to[0].at.y > to[1].at.y ? 0 : 1].at);
            const V3 step = Rotate(viewed, V3{ 0, min(0.0f, -UpperBelow() - h.y), max(0.0f, HOLD_AHEAD - h.z) } * (upright * onGrip));
            for (int a = 0; a < 2; a++) to[a].at = to[a].at + step;
        }
        for (int pass = 0; pass < 24; pass++) for (int a = 0; a < 2; a++) {
            const V3 r = eye + to[a].at - root[a]; const float d = Length(r), most = (upperLen[a] + foreLen[a]) * 0.985f, least = fabsf(upperLen[a] - foreLen[a]) + 0.12f;
            const V3 pull = d > most ? r * (most / d - 1.0f) : d < least && d > 1e-4f ? r * (least / d - 1.0f) : V3{ 0, 0, 0 };
            to[a].at = to[a].at + pull; if (pass < 22) to[1 - a].at = to[1 - a].at + pull * onGrip;
        }
        for (int a = 0; a < 2; a++) if (!bendArm(a, eye + to[a].at, &newElbow[a])) return false;
        return true;
    };

    // THE WRISTS. Lifting a hanging arm swings the forearm from down to forward.
    // A hand that kept its own angle would be left pointing at the ground on a
    // wrist folded in half, so it turns with the forearm, all but g_wristMost of
    // the way. Hands sharing one grip turn together around the grip.
    Q4 fix[2];
    for (int a = 0; a < 2; a++) {
        Q4 fore = Between(at(g_arms[a].hand) - at(g_arms[a].fore), eye + to[a].at - newElbow[a]);
        Q4 was = Multiply(to[a].turn, { -now[a].turn.x, -now[a].turn.y, -now[a].turn.z, now[a].turn.w });
        Q4 e = Multiply(fore, { -was.x, -was.y, -was.z, was.w });
        if (e.w < 0.0f) e = { -e.x, -e.y, -e.z, -e.w };
        float s = sqrtf(e.x * e.x + e.y * e.y + e.z * e.z);
        float angle = 2.0f * atan2f(s, e.w);
        // Looking up or down, the wrist takes part of the tilt, so the weapon follows the view.
        float most = g_wristMost + fabsf(g_viewPitch) * g_armPitch * 0.5f;
        float use = angle > most ? angle - most : 0.0f;
        if (a == 1) { g_wristWas = angle; g_wristNow = angle - use; }
        float half = use * 0.5f, m = s > 1e-5f ? sinf(half) / s : 0.0f;
        fix[a] = { e.x * m, e.y * m, e.z * m, cosf(half) };
        if (g_bow > 0.001f) fix[a] = Toward(fix[a], { 0, 0, 0, 1 }, g_bow);     // the hands stay on the string and the bow
    }
    if (g_twoHands > 0.01f) {
        Q4 both = Toward(fix[0], fix[1], 0.5f);
        fix[0] = Toward(fix[0], both, g_twoHands);
        fix[1] = Toward(fix[1], both, g_twoHands);
        V3 grip = (to[0].at + to[1].at) * 0.5f;
        const Q4 q = Toward({ 0, 0, 0, 1 }, both, onGrip);
        for (int a = 0; a < 2; a++) to[a].at = grip + Rotate(q, to[a].at - grip);
    }
    for (int a = 0; a < 2; a++) to[a].turn = Multiply(fix[a], to[a].turn);
    if (!together(0.0f)) return false;
    // A weapon in each hand: outward, on top of what the wrists allow. The stance
    // holds the right one further across, so it is turned more.
    if (g_dual > 0.001f) for (int a = 0; a < 2; a++) {
        float h = g_side[a] * (g_dualAngle + (g_side[a] > 0.0f ? DUAL_RIGHT : 0.0f)) * g_dual * g_armWeight * 0.5f, s = sinf(h), c = cosf(h);
        to[a].turn = Multiply({ 0, s, 0, c }, Multiply({ 0, 0, -s, c }, to[a].turn));
    }

    const auto Knuckles = [&](int a) {                          // the roots of the fingers, from the wrist
        const BoneLink* link = *(const BoneLink* const*)((const unsigned char*)g_armSkeleton + 0x20); V3 sum = { 0, 0, 0 }; int n = 0;
        for (int i = g_arms[a].hand + 1; i < count; i++) if (link[i].parent == g_arms[a].hand) { const V3 v = at(i) - at(g_arms[a].hand); if (Length(v) > 0.01f) { sum = sum + v; n++; } }
        return n ? sum * (1.0f / n) : sum; };
    // The blades, last of all: up, as far as the menu says.
    if (g_raise * g_armWeight > 0.002f) {
        const float much = g_raise * g_armWeight * (1.0f - g_bow);
        bool any = false; Q4 up[2] = { { 0, 0, 0, 1 }, { 0, 0, 0, 1 } }; float over[2] = { 0, 0 };
        const auto Points = [&](int a) { return asinf(Clamp(Rotate(Inverse(viewed), Rotate(to[a].turn, g_blade[a])).y, -1.0f, 1.0f)) * 57.29578f; };
        for (int a = 0; a < 2; a++) if (Holds(a)) over[a] = Points(a);
        for (int a = 0; a < 2; a++) if (HoldsBlade(a)) {
            Q4 all = Raise(a, to[a].turn, viewed);
            // Then around the blade, which stays where it points, until the hand goes on from the forearm.
            const V3 blade = Rotate(Multiply(all, to[a].turn), g_blade[a]), along = eye + to[a].at - newElbow[a], fist = Rotate(Multiply(Multiply(all, to[a].turn), Inverse(now[a].turn)), Knuckles(a));
            const V3 f = along - blade * Dot(along, blade), h = fist - blade * Dot(fist, blade); const float fl = Length(f), hl = Length(h);
            if (Rotate(Inverse(viewed), blade).z > -0.2f && fl > 0.03f && hl > 0.02f) all = Multiply(Toward({ 0, 0, 0, 1 }, Between(h * (1 / hl), f * (1 / fl)), Clamp((fl / Length(along) - 0.1f) * 5.0f, 0, 1) * (1.0f - g_twoHands)), all);
            up[a] = Toward(up[a], all, much); any = true;
        }
        if (any && g_twoHands > 0.01f) {                        // both hands on it: they go around the grip with it
            const int with = HoldsBlade(0) ? 0 : 1;
            up[1 - with] = Toward(up[1 - with], up[with], g_twoHands);
            V3 grip = (to[0].at + to[1].at) * 0.5f;
            const Q4 q = Toward({ 0, 0, 0, 1 }, up[with], onGrip);
            for (int a = 0; a < 2; a++) to[a].at = grip + Rotate(q, to[a].at - grip);
        }
        if (any) { InterlockedIncrement(&g_raisedFrames); for (int a = 0; a < 2; a++) to[a].turn = Multiply(up[a], to[a].turn); if (!together(much)) return false; }
        // Once for each thing he takes in a hand: how it is held.
        static int said[2] = { -2, -2 }, sort[2] = { -1, -1 };
        if (much > 0.98f) for (int a = 0; a < 2; a++) {
            const int h = HandOf(a); if (!Holds(a) || (said[h] == g_outNow[h] && sort[h] == g_sortOf[h])) continue;
            said[h] = g_outNow[h]; sort[h] = g_sortOf[h]; static const char* const is[] = { "nothing", "a weapon", "a shield", "a bow", "not known what" };
            if (Log) Log("hands: %s: %d, %s, points %.0f degrees up, %.0f as the game holds it", h ? "left" : "right", g_outNow[h], is[g_sortOf[h]], Points(a), over[a]);
        }
    }
    for (int a = 0; a < 2; a++) g_handTurn[a] = now[a].turn;

    for (int a = 0; a < 2; a++) {
        if (g_empty[a] < 0.002f) continue;
        const BoneLink* link = *(const BoneLink* const*)((const unsigned char*)g_armSkeleton + 0x20);
        V3 knuckles = { 0, 0, 0 };                              // the roots of the fingers, from the wrist
        for (int i = g_arms[a].hand + 1; i < count; i++) if (link[i].parent == g_arms[a].hand) knuckles = knuckles + (at(i) - at(g_arms[a].hand));
        V3 fore = eye + to[a].at - newElbow[a];
        if (Length(knuckles) < 0.01f || Length(fore) < 0.05f) continue;
        Q4 look = Multiply(YawQ(-g_shownYaw), { -sinf(g_viewPitch * 0.5f), 0, 0, cosf(g_viewPitch * 0.5f) });
        V3 is = Rotate(Multiply(to[a].turn, { -now[a].turn.x, -now[a].turn.y, -now[a].turn.z, now[a].turn.w }), knuckles * (1.0f / Length(knuckles)));
        V3 want = fore * (0.40f / Length(fore)) + Rotate(look, { 0, 0.12f, 0.60f });
        Q4 q = Toward({ 0, 0, 0, 1 }, Between(is, want), g_empty[a] * g_armWeight);
        to[a].turn = Multiply(q, to[a].turn);
        g_fistWas = -asinf(Clamp(is.y, -1, 1)); g_fistNow = -asinf(Clamp(Rotate(q, is).y, -1, 1));
    }

    // Where the hands rest in the view, for their own field of view.
    {
        Q4 look = Multiply(YawQ(-g_shownYaw), { -sinf(g_viewPitch * 0.5f), 0, 0, cosf(g_viewPitch * 0.5f) });
        V3 seen = Rotate({ -look.x, -look.y, -look.z, look.w }, (to[0].at + to[1].at) * 0.5f);
        for (int a = 0; a < 2; a++) if (g_use[a] > 0.9f) g_useSeen = Rotate({ -look.x, -look.y, -look.z, look.w }, to[a].at);
        if ((g_actionFree && !g_usesNow) || g_bow > 0.5f) g_gripSeen = g_gripSeen + (seen - g_gripSeen) * (1.0f - expf(-g_frameDt * 4.0f));
        if (g_bow > 0.99f) {
            int rear = now[0].at.z < now[1].at.z ? 0 : 1;
            V3 d = Rotate({ -look.x, -look.y, -look.z, look.w }, to[1 - rear].at - to[rear].at);
            g_arrowOff = atan2f(sqrtf(d.x * d.x + d.y * d.y), d.z);
        }
    }

    Piece* piece = g_piece;
    for (int a = 0; a < 2; a++) {
        V3 shoulder = at(g_arms[a].upper), elbow = at(g_arms[a].fore), wrist = at(g_arms[a].hand);
        V3 hand = eye + to[a].at;
        piece[a * 3 + 1] = { Between(elbow - shoulder, newElbow[a] - root[a]), shoulder, root[a] };
        piece[a * 3 + 2] = { Between(wrist - elbow, hand - newElbow[a]), elbow, newElbow[a] };
        piece[a * 3 + 3] = { Multiply(to[a].turn, { -now[a].turn.x, -now[a].turn.y, -now[a].turn.z, now[a].turn.w }), wrist, hand };
        BendSkin(bone, a);
    }
    return true;
}

static const unsigned char* PartsOf(const unsigned char* skeleton, int count, const float* bone) {
    for (int i = 0; i < g_mapN; i++)
        if (g_maps[i].skeleton == skeleton && g_maps[i].count == count && g_maps[i].of == g_armSkeleton) return g_maps[i].part;
    if (!g_wasN) return nullptr;
    static int turn = 0;
    PartMap& m = g_maps[g_mapN < 32 ? g_mapN++ : turn++ % 32];
    m.skeleton = skeleton; m.count = count; m.of = g_armSkeleton;
    const BoneLink* link = *(const BoneLink* const*)(skeleton + 0x20);
    int same = 0; bool sure = true;
    for (int i = 0; i < count; i++) {
        V3 p = *(const V3*)(bone + i * 12);
        float best = 1e9f; int with = -1;
        for (int k = 0; k < g_wasN; k++) {
            float d = Length(p - *(const V3*)(g_was + k * 12));
            if (!(d < 0.004f)) continue;
            const float *a = bone + i * 12 + 4, *q = g_was + k * 12 + 4;
            float turned = 1.0f - fabsf(a[0] * q[0] + a[1] * q[1] + a[2] * q[2] + a[3] * q[3]);
            if (with >= 0 && g_armPart[k] != g_armPart[with] && fabsf(d + turned - best) < 2e-5f) sure = false;
            if (d + turned < best) { best = d + turned; with = k; }
        }
        int up = link[i].parent;
        m.part[i] = with >= 0 ? g_armPart[with] : up >= 0 && up < i ? m.part[up] : 0;
        if (m.part[i]) same++;
    }
    if (!sure) { m.of = nullptr; return m.part; }      // two bones that cannot be told apart in this pose: asked again the next time
    InterlockedIncrement(&g_mapped);
    if (Log) Log("body: a model of %d bones follows, %d of them with the arms", count, same);
    return m.part;
}

static void MovePieces(unsigned char* self, bool solved) {
    unsigned char* model = *(unsigned char**)(self + 0x18);
    unsigned char* pose = model + 0x70;
    const unsigned char* skeleton = *(const unsigned char**)(pose + 0x08);
    int count = *(const int*)(pose + 0x10);
    float* bone = *(float**)(pose + 0x28);
    if (!skeleton || !bone || count < 1 || count > MAX_BONES) return;
    const unsigned char* part = solved ? g_armPart : PartsOf(skeleton, count, bone);
    for (int i = 0; i < count; i++) {
        V3& p = *(V3*)(bone + i * 12);
        Q4& r = *(Q4*)(bone + i * 12 + 4);
        if (p.x != p.x || p.y != p.y || p.z != p.z) continue;   // the hidden head
        const bool arm = g_armsOn && part && part[i];
        if (arm) { const Piece& q = g_piece[part[i]]; p = Apply(q, p); r = Multiply(q.turn, r); }
        p = Apply(g_hang, p);
        if (!arm && g_armsOn) p = p + g_torsoStep;
        r = Multiply(g_hang.turn, r);
    }
    NoteDrawn(model);
    InterlockedIncrement(&g_piecesMoved);
}

// The game hangs a weapon on the animated hand, not on the drawn one, so it is
// moved with the hand that holds it. What is not in a hand - on his back, at
// his belt - goes with his body.
static void MoveHeld(unsigned char* self) {
    unsigned char* model = *(unsigned char**)(self + 0x18);
    float* m = (float*)(model + 0x10);
    auto into = [](V3 v) { return V3{ Dot(v, g_bodyAxis[0]), Dot(v, g_bodyAxis[1]), Dot(v, g_bodyAxis[2]) }; };
    auto back = [](V3 v) { return g_bodyAxis[0] * v.x + g_bodyAxis[1] * v.y + g_bodyAxis[2] * v.z; };
    V3 at = into(*(V3*)(m + 12) - g_bodyAxis[3]);
    if (!(Length(at) < 6.0f)) return;
    Piece none = { { 0, 0, 0, 1 }, at, at };
    const Piece* p = &none;
    if (g_armsOn) {
        float d0 = Length(at - g_handPiece[0].from), d1 = Length(at - g_handPiece[1].from);
        float gap = d1 < d0 ? d1 : d0;
        if (gap < 0.14f) { p = &g_handPiece[d1 < d0 ? 1 : 0]; g_heldAt[d1 < d0 ? 1 : 0] = g_serial; g_heldGap = gap; InterlockedIncrement(&g_heldFrames);
            const int a = d1 < d0 ? 1 : 0; const V3 down = into(*(V3*)(m + 4)); const float len = Length(down); const Q4 q = g_handTurn[a];
            if (len > 0.1f) {
                g_blade[a] = Rotate({ -q.x, -q.y, -q.z, q.w }, down * (-1.0f / len)); g_bladeAt[a] = g_serial;
                
            }
        }
    }
    float was[16];
    memcpy(was, m, sizeof(was));
    Q4 turn = Multiply(g_hang.turn, p->turn);
    for (int i = 0; i < 3; i++) *(V3*)(m + i * 4) = back(Rotate(turn, into(*(V3*)(m + i * 4))));
    *(V3*)(m + 12) = g_bodyAxis[3] + back(Apply(g_hang, Apply(*p, at)) + (p == &none && g_armsOn ? g_torsoStep : V3{ 0, 0, 0 }));
    NoteMoved(model, was);
    ModelMoved(model);
    NoteDrawn(model);
}

// THE LIGHT IN HIS HAND. A lifegem's glow, a spell's: the game puts it at a bone of the
// animated body (CharacterSfxSlotCtrl, +0x58 whose), not of the drawn one. While he uses
// something or casts, what is at a hand of his goes with the hand that is seen.
//     337680(slots, out, bone), 3373C0(slots, out, point): out is a place and a turn
static const uintptr_t RVA_GLOW_SLOT5 = 0x10E0900, RVA_GLOW_BONE = 0x337680, RVA_GLOW_SLOT6 = 0x10E0908, RVA_GLOW_POINT = 0x3373C0;
typedef float* (*GlowFn)(unsigned char*, float*, int);
static GlowFn g_glowBone = nullptr, g_glowPoint = nullptr;
static const float GLOW_REACH = 0.24f;          // from the wrist past the finger tips
static bool RigLive();
static void PlaceGlow(float* out) {
    if (!g_armsOn || !g_handMoved || g_serial - g_bodySerial > 2 || !(g_usesNow || (g_holding == HOLD_CATALYST && !g_actionFree))) return;
    auto into = [](V3 v) { return V3{ Dot(v, g_bodyAxis[0]), Dot(v, g_bodyAxis[1]), Dot(v, g_bodyAxis[2]) }; };
    auto back = [](V3 v) { return g_bodyAxis[0] * v.x + g_bodyAxis[1] * v.y + g_bodyAxis[2] * v.z; };
    const V3 at = into(*(V3*)out - g_bodyAxis[3]); const float d0 = Length(at - g_handPiece[0].from), d1 = Length(at - g_handPiece[1].from);
    const Piece& p = g_handPiece[d1 < d0 ? 1 : 0]; if (!((d1 < d0 ? d1 : d0) < GLOW_REACH)) return;
    const Q4 turn = Multiply(g_hang.turn, p.turn), was = *(Q4*)(out + 4);
    V3 x = back(Rotate(turn, into(Rotate(was, { 1, 0, 0 })))), z = back(Rotate(turn, into(Rotate(was, { 0, 0, 1 })))), to = g_bodyAxis[3] + back(Apply(g_hang, Apply(p, at)));
    if (g_late.serial && g_serial - g_late.serial <= 2) {
        x = Rotate(g_late.turn.turn, x); z = Rotate(g_late.turn.turn, z); to = Apply(g_late.turn, to);
        const V3 v = to - g_late.eye; to = g_late.eye + v + (v - g_late.ahead * Dot(v, g_late.ahead)) * g_late.more + g_late.keep;
    }
    const Q4 first = Between(Rotate(was, { 0, 0, 1 }), z); const V3 now = Rotate(first, Rotate(was, { 1, 0, 0 }));
    const float c = Dot(now, x), s = Dot(Cross(now, x), z), half = atan2f(s, c) * 0.5f;
    *(Q4*)(out + 4) = Multiply(Multiply({ z.x * sinf(half), z.y * sinf(half), z.z * sinf(half), cosf(half) }, first), was);
    *(V3*)out = to; InterlockedIncrement(&g_glows);
}
static float* Glow(GlowFn game, unsigned char* self, float* out, int which) {
    float* const r = game(self, out, which);
    if (!g_pivotFromBody || !r) return r;
    AcquireSRWLockExclusive(&g_rigLock);
    __try { if (*(void**)(self + 0x58) == PlayerObject() && RigLive()) PlaceGlow(r); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    ReleaseSRWLockExclusive(&g_rigLock);
    return r;
}
static float* GlowBone(unsigned char* self, float* out, int bone) { return Glow(g_glowBone, self, out, bone); }
static float* GlowPoint(unsigned char* self, float* out, int point) { return Glow(g_glowPoint, self, out, point); }

static bool RigLive() {
    return g_pivotFromBody && g_headHaveF && g_viewHave && GetTickCount64() - g_eyesPlacedMs <= 150;
}

// Hang the body: his neck, wherever the animation put it, goes under the eyes.
static void Hang(V3 neck) {
    V3 root = g_bodyAxis[3];
    float bodyYaw = atan2f(g_bodyAxis[2].x, g_bodyAxis[2].z);
    g_clear = (1.0f - Smooth01(DownPart() / 0.5f)) * (1.0f - g_duck);
    g_clearArms = g_clear * 0.5f * (1.0f - g_bow) * (1.0f - g_raise);      // a bow needs all of his reach, and so do hands held up in front of him
    V3 eye = EyeAt(root, bodyYaw, g_viewYaw) + g_aimOff;
    g_planRoot = root; g_planEye = eye; g_planYaw = g_viewYaw; g_planPitch = g_viewPitch;
    float heading = g_viewYaw + g_shownYaw;
    V3 goal = eye + Rotate(YawQ(g_viewYaw), { 0, -NeckUnder(), -NeckBack() }) - root;    // behind the VIEW, whichever way he faces
    V3 into = { Dot(goal, g_bodyAxis[0]), Dot(goal, g_bodyAxis[1]), Dot(goal, g_bodyAxis[2]) };
    g_hang = { YawQ(WrapAngle(heading - bodyYaw) * g_rigWeight), neck, neck + (into - neck) * g_rigWeight };
    g_neckSeen[0] = neck.x; g_neckSeen[1] = neck.y; g_neckSeen[2] = neck.z;
    V3 step = Rotate(YawQ(g_viewYaw), V3{ 0, -CLEAR_UNDER, -CLEAR_BACK } * ((g_clear - g_clearArms) * g_rigWeight * g_armWeight));
    step = step + (g_bodyAxis[1] * -0.26f + g_bodyAxis[2] * -0.26f) * (g_atHelm * (1.0f - g_armWeight));      // his eyes are behind his collar then
    g_torsoStep = { Dot(step, g_bodyAxis[0]), Dot(step, g_bodyAxis[1]), Dot(step, g_bodyAxis[2]) };
}

static void TakeAxes(unsigned char* self) {
    const float* world = (const float*)(*(unsigned char**)(self + 0x18) + 0x10);
    for (int i = 0; i < 4; i++) g_bodyAxis[i] = *(const V3*)(world + i * 4);
    RigStep(g_bodyAxis[3], atan2f(g_bodyAxis[2].x, g_bodyAxis[2].z));
}

static void Release() {                                         // the models that were waiting
    if (g_waitingSerial == g_serial) {
        for (int i = 0; i < g_waitingN; i++) { __try { MovePieces(g_waiting[i], false); } __except (EXCEPTION_EXECUTE_HANDLER) {} }
        for (int i = 0; i < g_waitingHeldN; i++) { __try { MoveHeld(g_waitingHeld[i]); } __except (EXCEPTION_EXECUTE_HANDLER) {} }
    }
    g_waitingN = g_waitingHeldN = 0;
}

static void Wait(unsigned char* self, bool held) {
    if (g_waitingSerial != g_serial) { g_waitingSerial = g_serial; g_waitingN = g_waitingHeldN = 0; }
    if (held) { if (g_waitingHeldN < DRAWN_MOST) g_waitingHeld[g_waitingHeldN++] = self; }
    else if (g_waitingN < DRAWN_MOST) g_waiting[g_waitingN++] = self;
}

static void DrawnPose(unsigned char* self) {
    if (!IsPlayers(self)) return;
    if (!RigLive()) { g_armWeight = g_carry = 0.0f; g_armsOn = g_handMoved = false; return; }
    g_poseThread = GetCurrentThreadId();
    unsigned char* pose = *(unsigned char**)(self + 0x18) + 0x70;
    const unsigned char* skeleton = *(const unsigned char**)(pose + 0x08);
    int count = *(const int*)(pose + 0x10);
    float* bone = *(float**)(pose + 0x28);                      // position, rotation, scale
    if (!skeleton || !bone) return;
    if (g_bodySerial == g_serial) { MovePieces(self, false); return; }
    if (!FindArms(skeleton, count)) { Wait(self, false); return; }

    TakeAxes(self);
    V3 neck = (*(V3*)(bone + g_arms[0].collar * 12) + *(V3*)(bone + g_arms[1].collar * 12)) * 0.5f;
    if (g_actionFree && !g_dodgeLatch && g_camSpeed < 0.05f && Crouched() <= 0.0f) {
        float under = Clamp(g_standH - neck.y, 0.14f, 0.28f);
        g_neckUnder += (under - g_neckUnder) * (1.0f - expf(-g_frameDt * 2.0f));
    }
    memcpy(g_was, bone, count * 12 * sizeof(float)); g_wasN = count;
    Hang(neck);
    g_armsOn = SolveArms(bone, count, neck);
    if (g_armsOn) {
        for (int a = 0; a < 2; a++) g_handPiece[a] = g_piece[a * 3 + 3];
        InterlockedIncrement(&g_armFrames);
    }
    g_handMoved = true;
    g_bodySerial = g_serial;
    MovePieces(self, true);
    Release();
}

// No model with hands this frame (an odd costume): hang the rest by the head.
static void HangWithoutHands() {
    if (g_waitingSerial != g_serial || g_bodySerial == g_serial || !g_waitingN || !RigLive()) return;
    TakeAxes(g_waiting[0]);
    g_armsOn = false;
    Hang({ g_rawHead[0], g_rawHead[1] - g_neckUnder, g_rawHead[2] });
    InterlockedIncrement(&g_noHands);
    Release();
}

static void* HeldUpdate(unsigned char* self, void* a, void* b, void* c) {
    AcquireSRWLockExclusive(&g_rigLock);
    __try { if (g_movedN) GiveBack(*(unsigned char**)(self + 0x18)); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    ReleaseSRWLockExclusive(&g_rigLock);
    void* r = g_heldUpdate(self, a, b, c);
    if (g_pivotFromBody) {
        AcquireSRWLockExclusive(&g_rigLock);
        __try {
            if (IsPlayers(self) && RigLive()) { if (g_bodySerial == g_serial) MoveHeld(self); else Wait(self, true); }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
        ReleaseSRWLockExclusive(&g_rigLock);
    }
    return r;
}

// HIS HEAD, GONE FROM HIS OWN VIEW AND STILL IN HIS SHADOW.
//
// Not a number in his head's size hides it, but in everything that is drawn, his
// shadow too. So that is done for a few frames only, to learn which bones of which
// drawn piece it reaches - face, hair, helmet, beard, the collar that hangs on them.
// Then his head is put back, and those bones are taken out for his view alone: the
// draw is given a copy of the piece's bone matrices without them. The light's own
// draws get the real ones.
//
// They are read from the pose of each piece, right after the game has made it
// (PoseUpdate), never from what is drawn: a face without a head bone is not drawn at
// all, so a draw never shows which bones it is missing. Every piece of him has a pose
// of its own, the ten of his face (AppFgCtrl +0x28) like his armor.
// A face or a helmet has no bones but the way up to his head: all of it goes. A body
// has shoulders too: only what hangs on the head goes.
//     drawn piece  +0x070 skeleton (+0x28 of it, +0x098: bones in his own space)
//                  +0x080 how many   +0x0A8 bone matrices, 3 x 4 each
//     draw list    +0x114 what is being drawn: 2 to 0x1E are the shadow maps
//     2F2780       (piece, list, command) one draw, when its command runs
//     2F1910       (piece, device, kind) one draw at once, never a shadow
//     2F3016       in 2F2CB0, noting a draw for a batch: rdi piece, rsi list
static const uintptr_t RVA_DRAW_ONE = 0x2F2780, RVA_DRAW_NOW = 0x2F1910, RVA_DRAW_NOTE = 0x2F3016;
static const unsigned char DRAW_ONE_IS[14]  = { 0x40,0x55,0x56,0x57,0x41,0x57,0x48,0x8D,0xAC,0x24,0x28,0xFD,0xFF,0xFF };
static const unsigned char DRAW_NOW_IS[16]  = { 0x40,0x55,0x53,0x56,0x41,0x56,0x41,0x57,0x48,0x8D,0xAC,0x24,0x70,0xFD,0xFF,0xFF };
static const unsigned char DRAW_NOTE_IS[16] = { 0x48,0x8B,0x87,0xA8,0x00,0x00,0x00,0x48,0x89,0x44,0x24,0x78,0x41,0x83,0xFC,0x05 };
typedef unsigned long long (*DrawFn)(unsigned char*, unsigned char*, unsigned long long);
static DrawFn g_drawOne = nullptr, g_drawNow = nullptr;
static Hooks::Patch g_skinPatch[3] = {};
static bool g_skinsReady = false;
enum { HEAD_SHOWN, HEAD_LEARN, HEAD_SPLIT, HEAD_OLD };          // old: gone from the shadow as well
static volatile int g_headMode = HEAD_SHOWN;
static const int MAX_SKINS = 64, MAX_SKIN = 512, SKIN_SIZE = 0x2D0, ROW = 48;
struct NoHead { float* raw; float* out[4]; int now; bool filled; };      // four: a batch is drawn some time after it is noted
struct Skin { unsigned char* piece; const float* bones; int n, room, hidden; ULONGLONG seen; unsigned char gone[MAX_SKIN]; NoHead of[2]; };
static Skin g_skins[MAX_SKINS];
static int  g_skinN = 0;
static SRWLOCK g_skinLock = SRWLOCK_INIT;
static volatile LONG g_headAway = 0, g_headLit = 0;
static const int LEARN_FRAMES = 3;                               // every piece is posed once a frame
static int  g_learnFrames = 0, g_learnLast = -1;                 // frames in which a pose of his had bones gone, and the last of them
static volatile LONG g_headLate = 0;                             // pieces that came after his head was learned

static int GameFrame() { unsigned char* s = *(unsigned char**)(g_base + RVA_GAME_SINGLETON); return s ? *(int*)(s + 0x104) : 0; }

static Skin* FindSkin(const unsigned char* piece) {
    for (int i = 0; i < g_skinN; i++) if (g_skins[i].piece == piece) return &g_skins[i];
    return nullptr;
}
static void Relearn() { g_learnFrames = 0; g_learnLast = -1; g_headMode = HEAD_LEARN; }
// Which of a piece's bones are his head, from a pose made while the head's own number is none.
static int HeadBones(const unsigned char* piece, int n, unsigned char* gone) {
    const unsigned char* skeleton = *(const unsigned char* const*)(piece + 0x78);
    const float *own = *(const float* const*)(piece + 0x90), *whole = *(const float* const*)(piece + 0x98);
    if (!skeleton || !whole) return 0;
    const BoneLink* link = *(const BoneLink* const*)(skeleton + 0x20); if (!link) return 0;
    const auto none = [](const float* b) { for (int k = 0; k < 11; k++) if (k != 3 && b[k] != b[k]) return true; return false; };      // place, turn, size
    unsigned char now[MAX_SKIN] = {}, way[MAX_SKIN] = {}; int first = -1, many = 0;
    for (int i = 0; i < n; i++) {
        const int up = link[i].parent;
        now[i] = none(whole + i * 12) || (own && none(own + i * 12)) || (up >= 0 && up < i && now[up]);
        if (now[i]) { many++; if (first < 0) first = i; }
    }
    if (!many) return 0;
    for (int i = link[first].parent, k = 0; i >= 0 && i < n && k < n; i = link[i].parent, k++) way[i] = 1;
    bool body = false;                                          // a limb: a bone off the way to the head, with one of its own below it
    for (int i = 1; i < n && !body; i++) { const int up = link[i].parent; body = !now[i] && !way[i] && up >= 0 && up < n && !now[up] && !way[up]; }
    if (!body) { memset(now, 1, n); many = n; }
    int fresh = 0; for (int i = 0; i < n; i++) if (now[i] && !gone[i]) { gone[i] = 1; fresh++; }
    return fresh;
}
// A piece of him, just posed.
static void SeePiece(unsigned char* piece) {
    if (!piece) return;
    const float* bones = *(const float* const*)(piece + 0xA8); const int n = *(const int*)(piece + 0x80);
    if (!bones || n <= 0 || n > MAX_SKIN) return;
    AcquireSRWLockExclusive(&g_skinLock);
    __try {
        Skin* s = FindSkin(piece);
        if (!s || s->bones != bones || s->n != n) {
            if (!s && g_skinN < MAX_SKINS) s = &g_skins[g_skinN++];
            if (s) { s->piece = piece; s->bones = bones; s->n = n; s->hidden = 0; memset(s->gone, 0, sizeof(s->gone)); s->of[0].filled = s->of[1].filled = false; }
            if (g_headMode == HEAD_SPLIT && s) { InterlockedIncrement(&g_headLate); Relearn(); }      // he put something on
        }
        if (s) {
            s->seen = GetTickCount64();
            if (g_headMode == HEAD_LEARN) { s->hidden += HeadBones(piece, n, s->gone); if (s->hidden) { const int now = GameFrame(); if (now != g_learnLast) { g_learnLast = now; g_learnFrames++; } } }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    ReleaseSRWLockExclusive(&g_skinLock);
}
static void ForgetSkins() { AcquireSRWLockExclusive(&g_skinLock); for (int i = 0; i < g_skinN; i++) g_skins[i].piece = nullptr; g_skinN = 0; ReleaseSRWLockExclusive(&g_skinLock); }
static bool SkinsLearned() {
    int with = 0, bones = 0; bool room = true;
    AcquireSRWLockExclusive(&g_skinLock);
    for (int i = 0; i < g_skinN; i++) {
        Skin& s = g_skins[i]; if (!s.hidden) continue;
        with++; bones += s.hidden;
        if (s.room >= s.n) continue;
        // An old one is left alone: something noted earlier may still be drawn from it.
        unsigned char* m = (unsigned char*)VirtualAlloc(nullptr, (size_t)s.n * ROW * 10, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!m) { room = false; continue; }
        s.room = s.n;
        for (auto& of : s.of) { of.raw = (float*)m; m += s.n * ROW; for (auto& o : of.out) { o = (float*)m; m += s.n * ROW; } of.filled = false; }
    }
    ReleaseSRWLockExclusive(&g_skinLock);
    if (with && room && Log) {
        char each[400]; int used = 0; each[0] = 0;
        AcquireSRWLockShared(&g_skinLock);
        for (int i = 0; i < g_skinN && used < 380; i++) { const int k = _snprintf_s(each + used, sizeof(each) - used, _TRUNCATE, " %d/%d", g_skins[i].hidden, g_skins[i].n); if (k <= 0) break; used += k; }
        ReleaseSRWLockShared(&g_skinLock);
        Log("head: out of his view only, still in his shadow - %d bones in %d of his %d pieces, %ld came late; hidden of each:%s", bones, with, g_skinN, g_headLate, each);
    }
    return with && room;
}
static const float* WithoutHead(Skin& s, int which, const float* now) {
    NoHead& of = s.of[which]; const size_t size = (size_t)s.n * ROW;
    if (!of.filled || memcmp(of.raw, now, size)) {
        of.filled = true; of.now = (of.now + 1) & 3; memcpy(of.raw, now, size);
        float* o = of.out[of.now]; memcpy(o, of.raw, size);
        const unsigned int none = 0x7FC00000u;
        for (int i = 0; i < s.n; i++) if (s.gone[i]) for (int k = 0; k < 12; k++) memcpy(o + i * 12 + k, &none, 4);
    }
    return of.out[of.now];
}
// The matrices a draw is to use, when they are not the piece's own.
static bool HeadAway(unsigned char* piece, int kind, const float** bones, const float** own) {
    const bool view = kind < 2 || kind > 0x1E;
    if (g_headMode != HEAD_SPLIT) return false;
    bool swap = false;
    AcquireSRWLockExclusive(&g_skinLock);
    __try {
        Skin* s = FindSkin(piece);
        if (s && s->hidden && s->room >= s->n && *(const float* const*)(piece + 0xA8) == s->bones && *(const int*)(piece + 0x80) == s->n && GetTickCount64() - s->seen < 500) {
            if (!view) InterlockedIncrement(&g_headLit);
            else {
                *bones = WithoutHead(*s, 0, s->bones);
                const float* o = own ? *(const float* const*)(piece + 0x98) : nullptr;
                if (own) *own = o ? WithoutHead(*s, 1, o) : nullptr;
                InterlockedIncrement(&g_headAway); swap = true;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { swap = false; }
    ReleaseSRWLockExclusive(&g_skinLock);
    return swap;
}
static unsigned long long DrawAs(DrawFn draw, unsigned char* piece, unsigned char* list, unsigned long long c, int kind) {
    __declspec(align(16)) unsigned char as[SKIN_SIZE]; unsigned char* use = piece;
    __try {
        const float *bones = nullptr, *own = nullptr;
        if (HeadAway(piece, kind, &bones, &own)) {
            memcpy(as, piece, SKIN_SIZE); *(const float**)(as + 0xA8) = bones; if (own) *(const float**)(as + 0x98) = own; use = as;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { use = piece; }
    return draw(use, list, c);
}
static unsigned long long DrawOne(unsigned char* piece, unsigned char* list, unsigned long long command) {
    int kind = 2; if (g_headMode) { __try { kind = *(int*)(list + 0x114); } __except (EXCEPTION_EXECUTE_HANDLER) {} }
    return DrawAs(g_drawOne, piece, list, command, kind);
}
static unsigned long long DrawNow(unsigned char* piece, unsigned char* device, unsigned long long c) { return DrawAs(g_drawNow, piece, device, c, 0x22); }
static const float* DrawNote(unsigned char* piece, unsigned char* list) {
    const float* bones = *(const float* const*)(piece + 0xA8);
    if (g_headMode) { __try { HeadAway(piece, *(int*)(list + 0x114), &bones, nullptr); } __except (EXCEPTION_EXECUTE_HANDLER) {} }
    return bones;
}
static void InstallSkins() {
    static unsigned char* room = Hooks::Room(); if (!room) return;
    const bool one = Hooks::Put(g_skinPatch[0], g_base + RVA_DRAW_ONE, DRAW_ONE_IS, sizeof(DRAW_ONE_IS), (void*)&DrawOne, room, (void**)&g_drawOne);
    const bool now = Hooks::Put(g_skinPatch[1], g_base + RVA_DRAW_NOW, DRAW_NOW_IS, sizeof(DRAW_NOW_IS), (void*)&DrawNow, room + 64, (void**)&g_drawNow);
    // In the middle of a function: only rax and the comparison behind it matter there.
    unsigned char* st = room + 128; unsigned char* w = st; const unsigned long long ours = (unsigned long long)&DrawNote, back = g_base + RVA_DRAW_NOTE + 16;
    const unsigned char a[] = { 0x48,0x89,0xF9, 0x48,0x89,0xF2, 0x48,0xB8 }; memcpy(w, a, 8); w += 8; memcpy(w, &ours, 8); w += 8;    // mov rcx,rdi; mov rdx,rsi; mov rax,DrawNote
    const unsigned char b[] = { 0xFF,0xD0, 0x48,0x89,0x44,0x24,0x78, 0x41,0x83,0xFC,0x05, 0xFF,0x25,0,0,0,0 }; memcpy(w, b, 17); w += 17; memcpy(w, &back, 8);    // call rax; mov [rsp+78h],rax; cmp r12d,5; jmp back
    void* unused = nullptr;
    const bool note = one && now && Hooks::Put(g_skinPatch[2], g_base + RVA_DRAW_NOTE, DRAW_NOTE_IS, sizeof(DRAW_NOTE_IS), st, room + 256, &unused);
    g_skinsReady = one && now && note;
    if (!g_skinsReady) for (auto& p : g_skinPatch) Hooks::Take(p);
    if (Log) Log("head: %s", g_skinsReady ? "draws hooked, his shadow keeps it" : "draws not where expected - NOT hooked, his shadow has none");
}

static void ApplyHeadHide();
static void* PoseUpdate(unsigned char* self, void* a, void* b, void* c) {
    // Here too: in some menus the turn hook, which also does this, does not run.
    __try { if ((g_hideHead || g_headTaken || g_headMode) && IsPlayers(self)) { ApplyHeadHide(); } } __except (EXCEPTION_EXECUTE_HANDLER) {}
    AcquireSRWLockExclusive(&g_rigLock);
    __try { if (g_movedN) GiveBack(*(unsigned char**)(self + 0x18)); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    ReleaseSRWLockExclusive(&g_rigLock);
    void* r = g_poseUpdate(self, a, b, c);
    __try { if ((g_headMode == HEAD_LEARN || g_headMode == HEAD_SPLIT) && IsPlayers(self)) SeePiece(*(unsigned char**)(self + 0x18)); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    if (g_pivotFromBody) {
        LARGE_INTEGER t0, t1;
        QueryPerformanceCounter(&t0);
        AcquireSRWLockExclusive(&g_rigLock);
        __try { DrawnPose(self); } __except (EXCEPTION_EXECUTE_HANDLER) { ArmReport(self, "crashed"); }
        ReleaseSRWLockExclusive(&g_rigLock);
        QueryPerformanceCounter(&t1);
        g_armTicks += t1.QuadPart - t0.QuadPart;
    }
    return r;
}

static void SwapSlot(uintptr_t slotRva, uintptr_t expectRva, void* mine, void** original, const char* what) {
    void** slot = (void**)(g_base + slotRva);
    __try {
        if (*slot != (void*)(g_base + expectRva)) {
            if (Log) Log("%s: not where expected - NOT hooked", what);
            return;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { return; }
    *original = *slot;
    if (!WriteCodeBytes(slot, &mine, sizeof(mine))) { *original = nullptr; return; }
    if (Log) Log("%s: hooked", what);
}

static void RestoreSlot(uintptr_t slotRva, void* mine, void* original) {
    void** slot = (void**)(g_base + slotRva);
    if (original && *slot == mine) WriteCodeBytes(slot, &original, sizeof(original));
}

// Near a wall the game swings the third person arm away from it (exe+0x4A0340),
// which turns the view by itself. That step runs only when the arm is blocked
// (+0x790), so in first person the flag is cleared on the way in and the step
// takes its own "nothing in the way" path.
static unsigned char* g_wallAt = nullptr;
static unsigned char  g_wallSaved[16];

// WHERE ARROWS AND SPELLS GO.
//
// Every bullet leaves through an emitter (exe+0x4404A0), which first asks for its
// starting matrix, exe+0x4402B0(emitter, matrix, request, whose, how), and then adds
// the spread. Through a bow's sight the game itself turns that matrix with
// exe+0x43FA80: a ray from the camera through the middle of the screen, and the
// bullet goes from his hand to what the ray hits. A spell or a throw instead leaves
// the way he faces, level, so looking up or down did nothing. In first person his
// own go where he looks, by that same function of the game. What is thrown in an
// arc keeps the rise it is thrown with.
//
//     emitter + 0x18   who it belongs to, a handle; exe+0x17B830 finds the object
//     matrix  + 0x20 the way it flies, + 0x30 where it starts
static const uintptr_t RVA_SHOT = 0x4402B0, RVA_AT_SIGHT = 0x43FA80, RVA_FROM_HANDLE = 0x17B830, RVA_FACING = 0xB0DF90;
static const unsigned char SHOT_IS[18] = { 0x40,0x55,0x53,0x57,0x41,0x56,0x48,0x8D,0x6C,0x24,0xC9,0x48,0x81,0xEC,0xB8,0x00,0x00,0x00 };
typedef void (*ShotFn)(unsigned char*, float*, void*, unsigned char, unsigned char);
static ShotFn g_shot = nullptr;
static Hooks::Patch g_shotPatch = {};
static volatile LONG g_shots = 0, g_shotsAimed = 0;
static float g_shotTurn = 0.0f, g_shotEye = 0.0f; static int g_shotWhose = 0, g_shotHow = 0;

static bool RigLive();
static void AimShot(unsigned char* emitter, float* m, unsigned char whose, unsigned char how) {
    void* player = PlayerObject();
    if (!player || ((void* (*)(void*))(g_base + RVA_FROM_HANDLE))(emitter + 0x18) != player) return;
    InterlockedIncrement(&g_shots); g_shotWhose = whose; g_shotHow = how;
    // From what he aims at, or along the ground: as the game has it.
    if (whose == 1 || how == 6 || ((how == 3 || how == 5) && emitter[0x13C])) return;
    V3 at = *(V3*)(m + 12), fwd = *(V3*)(m + 8);
    float len = Length(fwd), flat = sqrtf(fwd.x * fwd.x + fwd.z * fwd.z);
    if (!(len > 0.5f && len < 2.0f)) return;
    fwd = fwd * (1.0f / len); flat /= len;
    V3 view = { sinf(g_viewYaw) * cosf(g_viewPitch), sinf(g_viewPitch), cosf(g_viewYaw) * cosf(g_viewPitch) };
    // Only what leaves him, forward: not rain from above, not a ring around him.
    if (Length(at - V3{ g_lastEyePos[0], g_lastEyePos[1] + 1.0f, g_lastEyePos[2] }) > 4.0f || flat < 0.6f) return;
    if (how != 1 && (fwd.x * sinf(g_viewYaw) + fwd.z * cosf(g_viewYaw)) / flat < 0.7f) return;
    __declspec(align(16)) float t[16], pos[4] = { at.x, at.y, at.z, 1 }, dir[4];
    memcpy(t, m, sizeof(t));
    ((void (*)(void*, float*))(g_base + RVA_AT_SIGHT))(emitter, t);
    V3 to = *(V3*)(t + 8);
    len = Length(to);
    // A wall closer than his hand: along the view.
    if (!(len > 0.5f && len < 2.0f) || Dot(to, view) < 0.6f * len) to = view; else to = to * (1.0f / len);
    float rise = asinf(Clamp(fwd.y, -1.0f, 1.0f));
    if (how != 1 && rise > 0.10f) {
        float up = Clamp(asinf(Clamp(to.y, -1.0f, 1.0f)) + rise, -1.4f, 1.4f), yaw = atan2f(to.x, to.z);
        to = { sinf(yaw) * cosf(up), sinf(up), cosf(yaw) * cosf(up) };
    }
    dir[0] = to.x; dir[1] = to.y; dir[2] = to.z; dir[3] = 0;
    ((void (*)(float*, float*, float*))(g_base + RVA_FACING))(t, pos, dir);
    V3 made = *(V3*)(t + 8);
    if (!(Dot(made, to) > 0.99f)) return;
    memcpy(m, t, sizeof(t));
    g_shotTurn = acosf(Clamp(Dot(fwd, to), -1.0f, 1.0f));
    InterlockedIncrement(&g_shotsAimed);
}
static void Shot(unsigned char* emitter, float* m, void* request, unsigned char whose, unsigned char how) {
    g_shot(emitter, m, request, whose, how);
    if (!g_pivotFromBody || !RigLive() || g_inMenu) return;
    __try { AimShot(emitter, m, whose, how); } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
static void InstallShots() {
    static unsigned char* room = Hooks::Room();
    bool ok = room && Hooks::Put(g_shotPatch, g_base + RVA_SHOT, SHOT_IS, sizeof(SHOT_IS), (void*)&Shot, room, (void**)&g_shot);
    if (Log) Log("shots: %s", ok ? "hooked" : "not where expected - NOT hooked, spells go the way he faces");
}

// THE GAME SHAKES THE VIEW, in third person from three meters behind him: whatever is
// heavy near him, a thing of the map as well as a giant, turns the finished camera a
// little each frame, more the nearer he is to it. From his own eyes the whole world
// trembles with it, and so do his hands, which follow the view. So in first person only
// as much of it is kept as the menu says, none unless asked for.
//     49B15D  in the follow camera's update: 49B770(operator, frame) turns +0x10..+0x30
static const uintptr_t RVA_SHAKE_CALL = 0x49B15D, RVA_SHAKE = 0x49B770;
static Hooks::Patch g_shakePatch = {};
static float g_shakeKept = 0.0f;
static volatile LONG g_shakeFrames = 0; static float g_shakeMost = 0.0f;
static unsigned char Shake(unsigned char* op, void* frame) {
    float was[12]; memcpy(was, op + 0x10, sizeof was);
    const unsigned char r = ((unsigned char (*)(unsigned char*, void*))(g_base + RVA_SHAKE))(op, frame);
    if (!r || !g_pivotFromBody || !g_viewOurs) return r;
    float* const m = (float*)(op + 0x10); float most = 0;
    for (int i = 0; i < 12; i++) if (i % 4 != 3) { const float d = fabsf(m[i] - was[i]); if (d > most) most = d; }
    if (most < 0.00002f) return r;
    if (g_shakeKept <= 0.0f) memcpy(m, was, sizeof was);
    else if (g_shakeKept < 1.0f) {
        V3 a[3]; for (int i = 0; i < 3; i++) { const V3 o = *(const V3*)(was + i * 4); a[i] = o + (*(const V3*)(m + i * 4) - o) * g_shakeKept; }
        a[2] = a[2] * (1.0f / Length(a[2])); a[0] = a[0] - a[2] * Dot(a[0], a[2]); a[0] = a[0] * (1.0f / Length(a[0])); a[1] = Cross(a[2], a[0]);
        for (int i = 0; i < 3; i++) *(V3*)(m + i * 4) = a[i];
    }
    InterlockedIncrement(&g_shakeFrames); static ULONGLONG told = 0; const ULONGLONG t = GetTickCount64(); if (most > g_shakeMost) g_shakeMost = most;
    if (Log && (!told || t - told > 20000)) { told = t; Log("first person: the game shakes the view, by up to %.2f degrees; %.0f%% of it is kept", g_shakeMost * 57.3f, g_shakeKept * 100); g_shakeMost = 0; }
    return r;
}
static void InstallShake() {
    const bool ok = Hooks::PutCall(g_shakePatch, g_base + RVA_SHAKE_CALL, g_base + RVA_SHAKE, (void*)&Shake, Hooks::RoomNear(g_base));
    if (Log) Log("camera: the game's shaking %s", ok ? "hooked" : "is not where expected - NOT hooked, first person shakes with it");
}

static void InstallCamera() {    InstallShake(); SwapSlot(RVA_FOLLOW_SLOT4, RVA_FOLLOW_UPDATE, (void*)&FollowUpdate, (void**)&g_followUpdate, "camera: eyes");
    SwapSlot(RVA_INGAME_SLOT4, RVA_INGAME_UPDATE, (void*)&IngameUpdate, (void**)&g_ingameUpdate, "camera: aiming view");
    SwapSlot(RVA_DRAWN_POSE_SLOT4, RVA_DRAWN_POSE_UPDATE, (void*)&PoseUpdate, (void**)&g_poseUpdate, "arms: drawn pose");
    SwapSlot(RVA_HELD_SLOT4, RVA_HELD_UPDATE, (void*)&HeldUpdate, (void**)&g_heldUpdate, "arms: held weapon");
    SwapSlot(RVA_GLOW_SLOT5, RVA_GLOW_BONE, (void*)&GlowBone, (void**)&g_glowBone, "arms: lights at his bones");
    SwapSlot(RVA_GLOW_SLOT6, RVA_GLOW_POINT, (void*)&GlowPoint, (void**)&g_glowPoint, "arms: lights at his hands");

    unsigned char* at = ScanUnique(
        "40 55 53 57 48 8D 6C 24 B0 48 81 EC 50 01 00 00 80 B9 90 07 00 00 00", "camera wall step");
    if (!at) return;
    unsigned char* st = (unsigned char*)VirtualAlloc(nullptr, 128, MEM_COMMIT | MEM_RESERVE,
                                                     PAGE_EXECUTE_READWRITE);
    if (!st) return;
    unsigned char* w = st;
    unsigned char* jne;
    EmitFlagTest(w, &jne);
    *w++ = 0xEB; *w++ = 0x07;                                   // third person: skip the clear
    *jne = (unsigned char)(w - (jne + 1));
    const unsigned char clear[] = { 0xC6, 0x81, 0x90, 0x07, 0, 0, 0 };   // mov byte [rcx+0x790],0
    memcpy(w, clear, sizeof(clear)); w += sizeof(clear);
    memcpy(w, at, 16); w += 16;
    EmitJump(w, (unsigned long long)(at + 16));
    FlushInstructionCache(GetCurrentProcess(), st, 128);
    memcpy(g_wallSaved, at, sizeof(g_wallSaved));
    unsigned char patch[16];
    unsigned char* pw = patch;
    EmitJump(pw, (unsigned long long)st);
    *pw++ = 0x90; *pw++ = 0x90;
    if (WriteCodeBytes(at, patch, sizeof(patch))) g_wallAt = at;
}

static void RemoveCamera() {
    Hooks::Take(g_shakePatch);
    if (g_wallAt) { WriteCodeBytes(g_wallAt, g_wallSaved, sizeof(g_wallSaved)); g_wallAt = nullptr; }
    RestoreSlot(RVA_GLOW_SLOT6, (void*)&GlowPoint, (void*)g_glowPoint); RestoreSlot(RVA_GLOW_SLOT5, (void*)&GlowBone, (void*)g_glowBone);
    RestoreSlot(RVA_HELD_SLOT4, (void*)&HeldUpdate, (void*)g_heldUpdate);
    RestoreSlot(RVA_DRAWN_POSE_SLOT4, (void*)&PoseUpdate, (void*)g_poseUpdate);
    RestoreSlot(RVA_INGAME_SLOT4, (void*)&IngameUpdate, (void*)g_ingameUpdate);
    RestoreSlot(RVA_FOLLOW_SLOT4, (void*)&FollowUpdate, (void*)g_followUpdate);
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
    g_eyeHave = true;
    if (!g_offsetSaved) {
        __try {
            g_savedSide  = *(float*)((unsigned char*)cam + OFF_CAMERA_SIDE);
            g_savedAhead = *(float*)((unsigned char*)cam + OFF_CAMERA_FORWARD);
            g_offsetSaved = true;
        } __except (EXCEPTION_EXECUTE_HANDLER) { return; }
    }
    // Only the head's movement RELATIVE TO HIS BODY is filtered, about a tenth
    // of a second: it takes out the jolt of each step. His body's position and
    // the view are never filtered, so the camera cannot trail him. Sideways is
    // not followed at all: strafing leans the head, and the view slid with it.
    float kh = 1.0f - expf(-dt * HEAD_FILTER);
    if (!g_headHaveF) { g_headF[1] = target; g_headF[2] = z; g_headHaveF = true; }
    else {
        g_headF[1] += (target - g_headF[1]) * kh;
        g_headF[2] += (z - g_headF[2]) * kh;
    }
    g_eyeHeight = g_headF[1];
    g_rawHead[0] = x; g_rawHead[1] = target; g_rawHead[2] = z;
    // The arm turns around his own axis, so turning the view never moves it.
    __try {
        *(float*)((unsigned char*)cam + OFF_CAMERA_SIDE) = 0.0f;
        *(float*)((unsigned char*)cam + OFF_CAMERA_FORWARD) = 0.0f;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return; }
    g_pivotFromBody = 1;
    InterlockedExchange64(&g_headWriteMs, (LONGLONG)GetTickCount64());
}

// For the log: each attack button, and whether the arms were let go of for the swing.
static void NoteSwing(const unsigned char* owner, bool free, bool locked) {
    static ULONGLONG pressed = 0; static bool held = false, seen = false; static int lines = 0; if (!Log || lines >= 60) return;
    unsigned int pad = 0; __try { const unsigned char* q = *(const unsigned char* const*)(owner + 0xE8); if (q) q = *(const unsigned char* const*)(q + 0x18); if (q) q = *(const unsigned char* const*)(q + 0x20); if (q) pad = *(const unsigned int*)(q + 0x12C) & 0x5; } __except (EXCEPTION_EXECUTE_HANDLER) { return; }
    const ULONGLONG now = GetTickCount64(); if (pad && !held && !pressed) { pressed = now; seen = false; } held = pad != 0; if (!pressed) return; if (!free) seen = true;
    if (seen && !free) { lines++; Log("arms: an attack, they go with it after %llu ms%s", now - pressed, locked ? ", locked on" : ""); pressed = 0; }
    else if (now - pressed > 700) { lines++; Log("arms: an attack button, and nothing took him within 700 ms%s", locked ? ", locked on" : ""); pressed = 0; }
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

        // The equipment screen and the like: he is the game's, as in third person.
        if (g_viewNow == VIEW_MENU) {
            if (g_ownLockMode) {
                __try { *((unsigned char*)obj + 0x119) = 0; } __except (EXCEPTION_EXECUTE_HANDLER) {}
                g_ownLockMode = false;
            }
            g_steering = g_haveLastB0 = g_bodyLocked = g_haveTurnPrev = g_sprintOn = false;
            g_forceStrafe = 0;
            return;
        }

        // Whether an attack, a roll or anything else has him. Known before the lock-on below
        // goes its own way: while it was not, his arms were held as if he stood still through
        // every swing at a locked enemy, and only his wrist turned.
        const bool free = EngineAllowsTurning(owner, obj);
        g_actionFree = free;
        if (free) InterlockedIncrement(&g_freeFrames); else InterlockedIncrement(&g_busyFrames);

        // A REAL lock-on - the game set the mode and there is a target - is
        // the game's in full: it faces the target and aims its own rolls.
        const bool locked = RealLockOn(owner, obj); if (g_enabled) NoteSwing((const unsigned char*)owner, free, locked);
        if (locked) {
            if (g_dodgeLatch) {                 // a roll that began before it ends here as well
                if (!free) g_sawBusy = true;
                if ((g_sawBusy && free) || GetTickCount64() - (ULONGLONG)g_dodgeAtMs > DODGE_LATCH_MAX_MS) g_dodgeLatch = 0;
            }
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
static float g_headOriginal = 1.0f;              // what the game has there for everyone
static void* g_headOf = nullptr;                // a load makes a new one

static void ApplyHeadHide() {
    void* player = PlayerObject();
    if (!player) return;
    float* v = (float*)((unsigned char*)player + OFF_HEAD_IN_PLAYER);
    // Not only when the menu says so: also in every view that is not his own, and
    // whenever the eyes were not put in his head just now.
    g_inMenu = InMenu() || !g_viewOurs;
    const bool ours = !g_inMenu && GetTickCount64() - g_eyesPlacedMs <= 150;
    if (player != g_headOf) { g_headOf = player; g_headTaken = false; g_headMode = HEAD_SHOWN; }
    __try {
        if (!g_hideHead || !ours) g_headMode = HEAD_SHOWN;
        else if (g_headMode == HEAD_SHOWN) {
            ForgetSkins(); if (g_skinsReady) Relearn(); else g_headMode = HEAD_OLD;
        } else if (g_headMode == HEAD_LEARN && g_learnFrames >= LEARN_FRAMES && SkinsLearned()) g_headMode = HEAD_SPLIT;
        if (g_headMode == HEAD_LEARN || g_headMode == HEAD_OLD) {
            if (!g_headTaken) {
                // Never capture a NaN as "the original" - if a previous write
                // is still standing, restoring it would restore the hiding.
                if (*v == *v) g_headOriginal = *v;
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
        } else if (*v != *v) {
            // Made from him while he was hidden (a new character, the creator): it never had a head to give back.
            *v = g_headOriginal;
            if (Log) Log("head: a new character came without one - given back, %.3f", g_headOriginal);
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
    InstallCamera();
    InstallShots();
    InstallSkins();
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

void SetArms(float up, float ahead, float pitch, float downAhead) {
    g_armUp = up; g_armAhead = ahead; g_armPitch = pitch; g_downAhead = downAhead;
}

void SetShake(float kept) { g_shakeKept = Clamp(kept, 0.0f, 1.0f); }

void SetHands(float below, float wristDegrees) {
    if (below > 0.0f && below < 0.8f) HOLD_BELOW = below;
    if (wristDegrees >= 0.0f && wristDegrees <= 180.0f) g_wristMost = wristDegrees * 0.01745329252f;
}

void SetFeel(float bob, float sway, float smoothing, bool late) {
    g_headBob = Clamp(bob, 0.0f, 1.0f); g_swayScale = Clamp(sway, 0.0f, 4.0f);
    g_smoothing = Clamp(smoothing, 0.0f, 3.0f); g_lateFix = late;
}

void SetFieldOfView(float vertical) {
    if (vertical > 0.1f && vertical < 3.1f) g_halfView = vertical * 0.5f;
}

void SetWeaponTilt(float degrees) { g_weaponTilt = Clamp(degrees, -30.0f, 90.0f) * 0.01745329252f; }

void SetDualWield(float apart, float degrees) {
    g_dualSide = Clamp(apart, 0.2f, 1.0f) * 0.5f;
    g_dualAngle = Clamp(degrees, -45.0f, 45.0f) * 0.01745329252f;
}

void SetViewmodel(float vertical, float right, float up, float ahead) {
    g_handHalf = vertical > 0.2f && vertical < 2.6f ? vertical * 0.5f : 0.0f;
    g_handOffset = { Clamp(right, -0.4f, 0.4f), Clamp(up, -0.4f, 0.4f), Clamp(ahead, -0.4f, 0.4f) };
}

void SetHeadCamera(bool on, float bias) {
    g_headCamera = on;
    g_headBias = bias;
    if (!on) g_eyeHave = false;
}

float ThirdPersonDistance(float want) {
    g_farWant = want; if (want <= 0.0f || g_farNow <= 0.0f || GetTickCount64() - g_farAt > 300) g_farNow = want;      // no frames to do it on: at once
    return g_farNow;
}
void SetThirdPerson(float side) { g_side3 = Clamp(side, -1.5f, 1.5f); }

int GameView() { return g_viewNow; }

bool ShowReticle() {
    return Hud::Shown() && !g_aside && g_pivotFromBody && g_viewHave && !g_inMenu && !g_aimView && g_natural < 0.5f && GetTickCount64() - g_eyesPlacedMs <= 150;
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
    Log("fp: sprint %ld lockmode %d | strafe movement forced %ld | dodge ctrl %p at 0x%lX held %.2f | speed %.2f | facing off by up to %.1f deg | turn fight %.1f deg | velocity jitter %.2f m/s",
        InterlockedExchange(&g_sprintFrames, 0), g_ownLockMode ? 1 : 0,
        InterlockedExchange(&g_forcedMoves, 0), g_dodgeCtl,
        InterlockedCompareExchange(&g_dodgeCtlWhere, 0, 0), g_buttonHeldFor, g_speed,
        (float)g_facingJitterMax * 57.2958f, (float)g_turnFightMax * 57.2958f,
        (float)g_velJitterMax);
    g_velJitterMax = 0.0f;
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

// Every frame of the session, as a table next to the log.
static void WriteFrames() {
    static FILE* f = nullptr;
    static LONG done = 0;
    static long size = 0;
    if (!f) {
        char path[MAX_PATH];
        HMODULE me = GetModuleHandleA("DS2Configurator.dll");
        if (!GetModuleFileNameA(me, path, MAX_PATH)) return;
        char* cut = strrchr(path, '\\');
        if (!cut) return;
        strcpy(cut + 1, "DS2Configurator_frames.csv");
        f = fopen(path, "w");
        if (!f) return;
        size = fprintf(f, "dt,rootx,rooty,rootz,bodyyaw,viewyaw,pitch,eyex,eyey,eyez,headx,heady,headz,eyeh,offx,offz,missx,missz,planyaw,shown,flags,drawn,camx,camz,necky,neckz\n");
        done = g_rowAt;
    }
    LONG at = g_rowAt;
    if (at - done > ROWS - 64) done = at - (ROWS - 64);
    for (; done < at && size < 40000000; done++) {
        const FrameRow& r = g_rows[(unsigned)done % ROWS];
        for (int i = 0; i < 26; i++) size += fprintf(f, i ? ",%.4f" : "%.5f", r.v[i]);
        size += fprintf(f, "\n");
    }
    fflush(f);
}

static void ReportMotion() {
    if (!Log) return;
    LARGE_INTEGER f; QueryPerformanceFrequency(&f);
    LONG eyes = InterlockedExchange(&g_cameraFrames, 0), arms = InterlockedExchange(&g_armFrames, 0);
    LONGLONG ticks = InterlockedExchange64(&g_armTicks, 0);
    Log("camera: eyes placed %ld times | arms raised %ld times, weight %.2f, held up %.2f ahead %.2f, carried %ld (%.2f), held %ld gap %.3f, %.1f us a frame | speed %.2f",
        eyes, arms, g_armWeight, g_holdUp, g_holdAhead, InterlockedExchange(&g_carryFrames, 0), g_carry, InterlockedExchange(&g_heldFrames, 0), g_heldGap, eyes ? (double)ticks * 1e6 / (double)f.QuadPart / eyes : 0.0, g_camSpeed);
    Log("rig: late turns %ld (skipped %ld, other thread %ld) most %.1f deg %.0f mm | models moved %ld, no hands %ld | eye height %.2f stand %.2f neck under %.2f | drawn %d",
        InterlockedExchange(&g_lateDone, 0), InterlockedExchange(&g_lateSkipped, 0), InterlockedExchange(&g_lateOther, 0), g_lateYawMost * 57.3f, g_mismatchMost * 1000.0f,
        InterlockedExchange(&g_piecesMoved, 0), InterlockedExchange(&g_noHands, 0), g_eyeH, g_standH, g_neckUnder, g_drawnN);
    g_lateYawMost = g_mismatchMost = 0.0f;
    WriteFrames();
    Log("hands: own view %ld frames x%.2f | even %ld | bow %ld (%.2f, arrow off %.1f deg) | casts %ld down %.2f | aiming view %ld, %.2f m off, half %.0f deg | slot %d item %d",
        InterlockedExchange(&g_scaledFrames, 0), g_handScale, InterlockedExchange(&g_evenFrames, 0),
        InterlockedExchange(&g_bowFrames, 0), g_bow, g_arrowOff * 57.3f, InterlockedExchange(&g_castFrames, 0), g_castDown[0] > g_castDown[1] ? g_castDown[0] : g_castDown[1],
        InterlockedExchange(&g_aimFrames, 0), Length(g_aimOff), g_seenHalf * 57.3f, g_slotUsed, g_idUsed);
    Log("dual: %ld frames, %.2f | %.2f m apart, %.0f deg out", InterlockedExchange(&g_dualFrames, 0), g_dual, g_dualSide * 2.0f, g_dualAngle * 57.3f);
    Log("empty hands: %ld, %.0f deg down, now %.0f | as animated: %ld frames (%.2f) | shots %ld, aimed %ld, turned %.0f deg, whose %d how %d | camera to the side %ld | view %d camera %d",
        InterlockedExchange(&g_emptyFrames, 0), g_fistWas * 57.3f, g_fistNow * 57.3f, InterlockedExchange(&g_naturalFrames, 0), g_natural, g_shots, g_shotsAimed, g_shotTurn * 57.3f, g_shotWhose, g_shotHow,
        InterlockedExchange(&g_sideFrames, 0), g_viewNow, g_cameraNow);
    Log("head: %s, taken out of %ld draws, left in %ld shadow draws | menu views %ld, turned %ld frames, %.0f deg",
        g_headMode == HEAD_SPLIT ? "his view only" : g_headMode == HEAD_SHOWN ? "shown" : g_headMode == HEAD_LEARN ? "learning" : "gone everywhere",
        InterlockedExchange(&g_headAway, 0), InterlockedExchange(&g_headLit, 0), g_menuViews, InterlockedExchange(&g_menuFrames, 0), g_menuTurn * 57.3f);
    Log("wrists: extra bend %.0f deg, now %.0f | two hands %.2f | menu %d", g_wristWas * 57.3f, g_wristNow * 57.3f, g_twoHands, (int)g_inMenu);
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
    Hooks::Take(g_shotPatch); for (auto& p : g_skinPatch) Hooks::Take(p);
    RemoveCamera();
    RemoveHook();
}

} // namespace FirstPerson

// For the campaigns' level editor (DS2Campaigns.dll), which finds it by this name: 1 while its
// own camera is up, 0 after. The player is then seen from outside, whatever camera that is.
extern "C" __declspec(dllexport) void DS2Configurator_StandAside(int on) {
    if (InterlockedExchange(&FirstPerson::g_aside, on != 0) != (on != 0) && FirstPerson::Log) FirstPerson::Log("view: %s", on ? "the level editor's" : "the game's again");
}
