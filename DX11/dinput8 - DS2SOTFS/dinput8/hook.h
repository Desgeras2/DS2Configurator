// Putting a function of ours in front of one of the game's.
#pragma once
#include <windows.h>
#include <cstring>

namespace Hooks {
struct Patch { BYTE* at; int n; BYTE was[24]; };

inline bool Write(void* at, const void* what, size_t n) {
    DWORD old; if (!VirtualProtect(at, n, PAGE_EXECUTE_READWRITE, &old)) return false;
    memcpy(at, what, n); VirtualProtect(at, n, old, &old); FlushInstructionCache(GetCurrentProcess(), at, n); return true;
}
// The first `n` bytes (14 to 24) must be `is`, and none of them may depend on
// where it stands. They move into `room` (n + 14 bytes, executable), which carries
// on behind them and is what `back` then calls.
inline bool Put(Patch& p, unsigned long long at, const BYTE* is, int n, void* ours, BYTE* room, void** back) {
    BYTE* const f = (BYTE*)at;
    __try { if (memcmp(f, is, n)) return false; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    const unsigned long long rest = at + n, to = (unsigned long long)ours; const BYTE jump[6] = { 0xFF, 0x25, 0, 0, 0, 0 };
    memcpy(room, f, n); memcpy(room + n, jump, 6); memcpy(room + n + 6, &rest, 8); *back = room;
    BYTE over[24]; memset(over, 0x90, sizeof over); memcpy(over, jump, 6); memcpy(over + 6, &to, 8);
    p.n = n; memcpy(p.was, f, n);
    if (!Write(f, over, n)) return false;
    p.at = f; return true;
}
inline void Take(Patch& p) { if (p.at) { Write(p.at, p.was, p.n); p.at = nullptr; } }
inline BYTE* Room() { return (BYTE*)VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE); }
}
