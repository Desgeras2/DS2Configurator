// Raw reads and writes of game memory, kept apart from the C++ library code.
#include "pch.h"
#include <windows.h>
#include <string.h>
DWORD64 AOBScan(DWORD64,DWORD64,const BYTE*,const BYTE*,size_t);
DWORD64 ResolveRIP(DWORD64,int,int);
bool IsValidPointer(void*,size_t);
bool WriteProtectedMemory(void*,const void*,size_t);
void ShowLetterbox(DWORD64 lbPtrAddr, bool show);
bool SetFloat(void* at, float v);
DWORD64 AOBScan(DWORD64 start, DWORD64 end, const BYTE* sig, const BYTE* mask, size_t len) {
    for (DWORD64 addr = start; addr < end - len; addr++) {
        bool match = true;
        for (size_t i = 0; i < len && match; i++) {
            __try {
                if (mask[i] == 0xFF && *(BYTE*)(addr + i) != sig[i]) match = false;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) { match = false; }
        }
        if (match) return addr;
    }
    return 0;
}

DWORD64 ResolveRIP(DWORD64 instrAddr, int instrLen, int dispOffset) {
    __try {
        INT32 disp = *(INT32*)(instrAddr + dispOffset);
        return instrAddr + instrLen + disp;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

bool IsValidPointer(void* ptr, size_t size) {
    if (!ptr) return false;
    __try {
        volatile char dummy = *((char*)ptr);
        if (size > 1) dummy = *(((char*)ptr) + size - 1);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool WriteProtectedMemory(void* address, const void* data, size_t size) {
    DWORD oldProtect;
    if (!VirtualProtect(address, size, PAGE_EXECUTE_READWRITE, &oldProtect)) return false;
    bool success = false;
    __try {
        memcpy(address, data, size);
        success = memcmp(address, data, size) == 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { success = false; }
    VirtualProtect(address, size, oldProtect, &oldProtect);
    return success;
}

// A float of the game's own data: written only when it is something else.
bool SetFloat(void* at, float v) {
    __try {
        if (memcmp(at, &v, sizeof v)) *(float*)at = v;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// The bars' blend byte in the menu data. What the game had there is kept, so
// switching the bars back on puts it back.
void ShowLetterbox(DWORD64 lbPtrAddr, bool show) {
    const BYTE OFF = 0x42; static BYTE* where = nullptr; static BYTE was = 0;
    if (show && !where) return;
    __try {
        DWORD64 p = *(DWORD64*)lbPtrAddr;
        const int path[] = { 0x8, 0x20, 0xE0, 0x8, 0x70, 0x38 };
        for (int step : path) { if (!p) return; p = *(DWORD64*)(p + step); }
        if (!p) return;
        BYTE* const at = (BYTE*)(p + 0xC3);
        if (!show) { if (*at != OFF) { was = *at; where = at; *at = OFF; } }
        else { if (at == where && *at == OFF) *at = was; where = nullptr; }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
