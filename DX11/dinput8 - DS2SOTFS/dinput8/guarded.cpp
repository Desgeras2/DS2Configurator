// Raw reads and writes of game memory, kept apart from the C++ library code.
#include "pch.h"
#include <windows.h>
#include <string.h>
DWORD64 AOBScan(DWORD64,DWORD64,const BYTE*,const BYTE*,size_t);
DWORD64 ResolveRIP(DWORD64,int,int);
bool IsValidPointer(void*,size_t);
bool WriteProtectedMemory(void*,const void*,size_t);
void HideLetterbox(DWORD64 lbPtrAddr);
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

void HideLetterbox(DWORD64 lbPtrAddr) {
        __try {
            DWORD64 p = *(DWORD64*)lbPtrAddr;    if (!p) goto lb_done;
            p = *(DWORD64*)(p + 0x8);  if (!p) goto lb_done;
            p = *(DWORD64*)(p + 0x20); if (!p) goto lb_done;
            p = *(DWORD64*)(p + 0xE0); if (!p) goto lb_done;
            p = *(DWORD64*)(p + 0x8);  if (!p) goto lb_done;
            p = *(DWORD64*)(p + 0x70); if (!p) goto lb_done;
            p = *(DWORD64*)(p + 0x38); if (!p) goto lb_done;
            *((BYTE*)(p + 0xC3)) = 0x42;
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
        lb_done:;
}
