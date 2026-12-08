// FFPhysicsFix.asi
// Fatal Frame: Maiden of Black Water (PC) - frame-rate independent character physics.
//
// The game reads a physics-speed float once per rendered frame without scaling it by
// frame time. The game already computes a frame scale (1.0 = one frame at 30 fps) in
// xmm0 at that point, so this plugin makes the read return  value * xmm0  (capped).
//
// Load it with an ASI loader (e.g. Ultimate ASI Loader). Writes FFPhysicsFix.log next
// to the .asi. Optional FFPhysicsFix.ini:
//   [Settings]
//   Enabled=1
//   MaxValue=0.5
#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

static char g_logPath[MAX_PATH];
static char g_iniPath[MAX_PATH];

static void Log(const char* fmt, ...) {
    FILE* f = nullptr;
    if (fopen_s(&f, g_logPath, "a") != 0 || !f) return;
    SYSTEMTIME st;
    GetLocalTime(&st);
    fprintf(f, "[%02d:%02d:%02d] ", st.wHour, st.wMinute, st.wSecond);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

// call exe+4061 (E8 42 02 76 FF) ; movss xmm3,[rbx+60] ; movaps xmm1,xmm6 ; movaps xmm9,xmm10
static const uint8_t kPattern[] = {
    0xE8, 0x42, 0x02, 0x76, 0xFF,
    0xF3, 0x0F, 0x10, 0x5B, 0x60,
    0x0F, 0x28, 0xCE,
    0x45, 0x0F, 0x28, 0xCA
};
static const size_t kHookOffset = 5;   // the movss instruction inside the pattern
static const uint8_t kOrigMovss[5] = { 0xF3, 0x0F, 0x10, 0x5B, 0x60 };

// Scans one readable range. Kept free of C++ objects so __try is allowed.
static int ScanRange(const uint8_t* start, size_t len, const uint8_t** hits, int maxHits, int count) {
    __try {
        if (len < sizeof(kPattern)) return count;
        const uint8_t* end = start + len - sizeof(kPattern);
        for (const uint8_t* p = start; p <= end; ++p) {
            if (p[0] == kPattern[0] && memcmp(p, kPattern, sizeof(kPattern)) == 0) {
                if (count < maxHits) hits[count] = p;
                ++count;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return count;
}

static int FindAll(const uint8_t* base, size_t size, const uint8_t** hits, int maxHits) {
    int count = 0;
    const uint8_t* addr = base;
    const uint8_t* end = base + size;
    while (addr < end) {
        MEMORY_BASIC_INFORMATION mbi;
        if (VirtualQuery(addr, &mbi, sizeof(mbi)) == 0) break;
        const uint8_t* rb = (const uint8_t*)mbi.BaseAddress;
        const uint8_t* re = rb + mbi.RegionSize;
        bool readable = mbi.State == MEM_COMMIT &&
                        !(mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) &&
                        (mbi.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
                                        PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE |
                                        PAGE_EXECUTE_WRITECOPY));
        if (readable) {
            const uint8_t* s = rb < base ? base : rb;
            const uint8_t* e = re > end ? end : re;
            if (e > s) count = ScanRange(s, (size_t)(e - s), hits, maxHits, count);
        }
        if (re <= addr) break;
        addr = re;
    }
    return count;
}

// Allocates executable memory within +/- ~1.8 GB of 'target' so a 5-byte jmp can reach it.
static uint8_t* AllocNear(const uint8_t* target, size_t size) {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    const uintptr_t gran = si.dwAllocationGranularity;
    const uintptr_t t = ((uintptr_t)target) & ~(gran - 1);
    const uintptr_t range = 0x70000000;
    for (uintptr_t d = gran; d < range; d += gran) {
        void* p = VirtualAlloc((void*)(t + d), size, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        if (p) return (uint8_t*)p;
        if (t > d + 0x10000) {
            p = VirtualAlloc((void*)(t - d), size, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
            if (p) return (uint8_t*)p;
        }
    }
    return nullptr;
}

static bool Install(uint8_t* hook, float maxVal) {
    if (memcmp(hook, kOrigMovss, sizeof(kOrigMovss)) != 0) {
        Log("Hook site does not contain the expected instruction; aborting.");
        return false;
    }
    uint8_t* cave = AllocNear(hook, 0x1000);
    if (!cave) {
        Log("Could not allocate memory near the hook; aborting.");
        return false;
    }

    uint8_t code[32];
    memset(code, 0xCC, sizeof(code));
    // movss xmm3,[rbx+60]       (the instruction we replaced)
    const uint8_t i0[] = { 0xF3, 0x0F, 0x10, 0x5B, 0x60 };
    // mulss xmm3,xmm0           (scale by the game's frame scale)
    const uint8_t i1[] = { 0xF3, 0x0F, 0x59, 0xD8 };
    // minss xmm3,[rip+7]        (cap at maxVal, stored at code+24)
    const uint8_t i2[] = { 0xF3, 0x0F, 0x5D, 0x1D, 0x07, 0x00, 0x00, 0x00 };
    memcpy(code + 0, i0, sizeof(i0));
    memcpy(code + 5, i1, sizeof(i1));
    memcpy(code + 9, i2, sizeof(i2));
    // jmp back to hook+5, placed at code+17 (ends at code+22)
    code[17] = 0xE9;
    int32_t back = (int32_t)((intptr_t)(hook + 5) - (intptr_t)(cave + 22));
    memcpy(code + 18, &back, 4);
    memcpy(code + 24, &maxVal, 4);
    memcpy(cave, code, sizeof(code));
    FlushInstructionCache(GetCurrentProcess(), cave, sizeof(code));

    // jmp hook -> cave
    uint8_t jmp[5];
    jmp[0] = 0xE9;
    int32_t fwd = (int32_t)((intptr_t)cave - (intptr_t)(hook + 5));
    memcpy(jmp + 1, &fwd, 4);

    DWORD oldProt = 0;
    if (!VirtualProtect(hook, 5, PAGE_EXECUTE_READWRITE, &oldProt)) {
        Log("VirtualProtect failed (error %lu); aborting.", GetLastError());
        return false;
    }
    memcpy(hook, jmp, 5);
    DWORD tmp = 0;
    VirtualProtect(hook, 5, oldProt, &tmp);
    FlushInstructionCache(GetCurrentProcess(), hook, 5);
    Log("Hook installed. cave=%p cap=%g", (void*)cave, (double)maxVal);
    return true;
}

static DWORD WINAPI Worker(LPVOID) {
    HMODULE exe = GetModuleHandleW(nullptr);
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(exe, path, MAX_PATH);
    const wchar_t* fn = wcsrchr(path, L'\\');
    fn = fn ? fn + 1 : path;
    if (_wcsicmp(fn, L"FATAL_FRAME_MOBW.exe") != 0) {
        Log("Loaded into %ls, not the game; doing nothing.", fn);
        return 0;
    }

    if (GetPrivateProfileIntA("Settings", "Enabled", 1, g_iniPath) == 0) {
        Log("Disabled in the ini; doing nothing.");
        return 0;
    }
    char buf[64];
    GetPrivateProfileStringA("Settings", "MaxValue", "0.5", buf, sizeof(buf), g_iniPath);
    float maxVal = (float)atof(buf);
    if (!(maxVal > 0.0f && maxVal < 100.0f)) maxVal = 0.5f;

    const uint8_t* base = (const uint8_t*)exe;
    const IMAGE_DOS_HEADER* dos = (const IMAGE_DOS_HEADER*)base;
    const IMAGE_NT_HEADERS* nt = (const IMAGE_NT_HEADERS*)(base + dos->e_lfanew);
    size_t imageSize = nt->OptionalHeader.SizeOfImage;
    Log("Started. Game base=%p size=0x%zX. Waiting for the game code to become readable...", (const void*)base, imageSize);

    // The game's code is encrypted on disk and only readable after its DRM wrapper
    // has run, so keep retrying for a while.
    for (int attempt = 0; attempt < 600; ++attempt) {
        const uint8_t* hits[4] = {};
        int n = FindAll(base, imageSize, hits, 4);
        if (n == 1) {
            Log("Pattern found at exe+0x%llX (attempt %d).", (unsigned long long)(hits[0] - base), attempt + 1);
            Install((uint8_t*)(hits[0] + kHookOffset), maxVal);
            return 0;
        }
        if (n > 1) {
            Log("Found %d matches, expected exactly 1; aborting without changes.", n);
            return 0;
        }
        Sleep(1000);
    }
    Log("Gave up after 10 minutes: pattern not found. The game version may differ.");
    return 0;
}

BOOL APIENTRY DllMain(HMODULE hMod, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hMod);
        char base[MAX_PATH];
        GetModuleFileNameA(hMod, base, MAX_PATH);
        char* dot = strrchr(base, '.');
        if (dot) *dot = 0;
        sprintf_s(g_logPath, MAX_PATH, "%s.log", base);
        sprintf_s(g_iniPath, MAX_PATH, "%s.ini", base);
        HANDLE t = CreateThread(nullptr, 0, Worker, nullptr, 0, nullptr);
        if (t) CloseHandle(t);
    }
    return TRUE;
}
