// FFPhysicsFix.asi
// Fatal Frame: Maiden of Black Water (PC) - frame-rate independent character physics.
//
// Three independent fixes (all on by default, each can be switched off in the ini):
//
// 1. Breast physics. The game reads a physics-speed float once per rendered frame without
//    scaling it by frame time. The game already computes a frame scale (1.0 = one frame at
//    30 fps) in xmm0 at that point, so this plugin makes the read return value * xmm0 (capped).
//
// 2. Hair / skirt / bow jitter. The cloth solver runs fixed 1/60 s steps (at most one per
//    frame) but, before every step, estimated the character's acceleration from a single
//    frame's movement. At high frame rates that estimate is tiny-dt noise. The fix makes the
//    estimate only on frames that actually step, using the time elapsed since the last step.
//
// 3. Wind on hair / skirt / bow. The wind vector pushed into every cloth object grows as the
//    frame time shrinks. The fix scales it by frame time * 30 (so 30 fps = original strength,
//    never more than that).
//
// 4. Breast "spawn kick". When a character first appears (or snaps to a new place), the
//    breast code compares this frame's movement with the previous frame's stale value and
//    pushes the breasts by the difference, capped at a fixed 2.5 at every frame rate. The
//    fix scales that cap by frame time * 30 (never more than 1), times BreastSpawnCap.
//
// 5. Subtitle timing (Mask of the Lunar Eclipse only). The script timer that runs tapes and
//    subtitles adds (int)(frame time x 6000) every frame and throws the fraction away, so at
//    high frame rates it falls behind real time (about 4% at 240 fps) and the subtitles lag
//    behind the voice. The fix carries the fraction over to the next frame.
//
// 6. Breast decay (BreastDecayScale, both games, optional). Not a frame-rate fix: the game's
//    decay (3.0) is already multiplied by the time step. This only lets players change how fast
//    the movement dies down: 1.0 = original game, lower = bouncier, higher = settles faster.
//
// 7. Lying-down camera turn speed (Black Water). Knocked to the ground with the camera raised, the left/right
//    turn is passed to the game's AddYaw as a fixed step per frame (made for 30 fps), so it turned 8x too fast at
//    240 fps. The fix multiplies that step by max(0.0625, frame time x 30), the same scaling the game's own tilt
//    and up/down code in that camera uses.
//
// Load it with an ASI loader (e.g. Ultimate ASI Loader). Writes FFPhysicsFix.log next
// to the .asi. Optional FFPhysicsFix.ini:
//   [Settings]
//   Enabled=1
//   MaxValue=0.5
//   FixBreast=1
//   FixClothJitter=1
//   FixWind=1
//   FixBreastSpawn=1
//   BreastSpawnCap=1.3
//   FixSubtitleTiming=1   ; Mask of the Lunar Eclipse only
//   BreastDecayScale=1.0  ; 1.0 = original game (0.1 to 4)
//   FixGroundCameraTurn=1 ; Black Water only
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

// ---------------------------------------------------------------------------------------
// Patterns. The game's code is only readable after its DRM wrapper has run, so each pattern
// is searched for at run time; a fix is installed only if its pattern matches exactly once.
// ---------------------------------------------------------------------------------------

// Breast: call exe+4061 ; movss xmm3,[rbx+60] ; movaps xmm1,xmm6 ; movaps xmm9,xmm10
static const uint8_t kPatBreast[] = {
    0xE8, 0x42, 0x02, 0x76, 0xFF,
    0xF3, 0x0F, 0x10, 0x5B, 0x60,
    0x0F, 0x28, 0xCE,
    0x45, 0x0F, 0x28, 0xCA
};
// Same code in Mask of the Lunar Eclipse, but the call target differs: wildcard those 4 bytes.
static const uint8_t kMaskBreastMol[sizeof(kPatBreast)] = {
    1, 0, 0, 0, 0,  1, 1, 1, 1, 1,  1, 1, 1,  1, 1, 1, 1
};
static const size_t kBreastHookOffset = 5;   // the movss instruction inside the pattern
static const uint8_t kOrigMovss[5] = { 0xF3, 0x0F, 0x10, 0x5B, 0x60 };

// Jitter: exe+1005B38  mov [rsp+20],r8 ; movaps xmm2,xmm7 ; call <motion input> ; test al,al ; jne +21
static const uint8_t kPatJitter[] = {
    0x4C, 0x89, 0x44, 0x24, 0x20,
    0x0F, 0x28, 0xD7,
    0xE8, 0xC7, 0xED, 0x00, 0xFF,
    0x84, 0xC0,
    0x75, 0x21,
    0x44, 0x0F, 0xB6, 0x8D, 0x48, 0x02, 0x00, 0x00
};
static const size_t kJitterHookOffset = 0;
static const uintptr_t kJitterRva = 0x1005B38;      // used only to locate nearby game data
static const uintptr_t kJitterRoundConstRva = 0x13BE2A8;

// Wind: exe+FFF6D0  function that copies one wind vector into every cloth object
static const uint8_t kPatWind[] = {
    0x4C, 0x8B, 0xC9, 0x45, 0x33, 0xD2, 0x41, 0x8B, 0xCA, 0x4C, 0x8B, 0xDA,
    0x41, 0x39, 0x49, 0x1C, 0x76, 0x39,
    0x0F, 0x1F, 0x40, 0x00,
    0x66, 0x66, 0x0F, 0x1F, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x49, 0x8B, 0x41, 0x40
};
static const size_t kWindHookOffset = 0;
static const uintptr_t kWindRva = 0xFFF6D0;
static const uintptr_t kFrameTimeRva = 0x19E60DC;   // the game's global frame time (seconds)

// Breast spawn kick: exe+8A3BAE  comiss xmm0,xmm3 ; ja +3 ; movaps xmm3,xmm0 ;
//   comiss xmm4,[13BE298]  <- hook (7 bytes) ; movss xmm12,[13BCC74]
static const uint8_t kPatSpawn[] = {
    0x0F, 0x2F, 0xC3, 0x77, 0x03, 0x0F, 0x28, 0xD8,
    0x0F, 0x2F, 0x25, 0xE3, 0xA6, 0xB1, 0x00,
    0xF3, 0x44, 0x0F, 0x10, 0x25, 0xB6, 0x90, 0xB1, 0x00
};
static const size_t kSpawnHookOffset = 8;
static const uint8_t kOrigComiss[7] = { 0x0F, 0x2F, 0x25, 0xE3, 0xA6, 0xB1, 0x00 };
static const uintptr_t kSpawnRva = 0x8A3BAE;
static const uintptr_t kThirtiethRva = 0x13BCC70;   // 1/30
static const uintptr_t kOneRva = 0x13BCC74;         // 1.0
static const uintptr_t kKickThresholdRva = 0x13BE298;

// Subtitle / script timer (Mask of the Lunar Eclipse, exe+1252A40):
//   mov eax,[rdi+40] ; xorps xmm0,xmm0 ; movss xmm1,[frame time] ; mulss xmm1,[6000.0] ;
//   mov r14,[rsp+B8] ; mov r12,[rsp+B0] ;
//   cvtsi2ss xmm0,rax ; addss xmm1,xmm0 ; cvttss2si rax,xmm1 ; mov [rdi+40],eax  <- hook (17 bytes)
//   mov al,1
static const uint8_t kPatSub[] = {
    0x8B, 0x47, 0x40, 0x0F, 0x57, 0xC0,
    0xF3, 0x0F, 0x10, 0x0D, 0x00, 0x00, 0x00, 0x00,
    0xF3, 0x0F, 0x59, 0x0D, 0x00, 0x00, 0x00, 0x00,
    0x4C, 0x8B, 0xB4, 0x24, 0xB8, 0x00, 0x00, 0x00,
    0x4C, 0x8B, 0xA4, 0x24, 0xB0, 0x00, 0x00, 0x00,
    0xF3, 0x48, 0x0F, 0x2A, 0xC0, 0xF3, 0x0F, 0x58, 0xC8, 0xF3, 0x48, 0x0F, 0x2C, 0xC1,
    0x89, 0x47, 0x40, 0xB0, 0x01
};
static const uint8_t kMaskSub[sizeof(kPatSub)] = {
    1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 0, 0, 0, 0,
    1, 1, 1, 1, 0, 0, 0, 0,
    1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1
};
static const size_t kSubHookOffset = 0x26;
static const size_t kSubHookLen = 17;
static const size_t kSubMulDisp = 0x12;   // rel32 of the mulss constant (6000.0), ends at +0x16

// Subtitle cave: carries the fraction of (frame time x 6000) over to the next frame.
//   push rdx ; addss xmm1,[frac] ; cvttss2si edx,xmm1 ; cvtsi2ss xmm0,edx ; subss xmm1,xmm0 ;
//   movss [frac],xmm1 ; add eax,edx ; mov [rdi+40],eax ; pop rdx ; jmp hook+17
static const uint8_t kSubCave[0x34] = {
    0x52, 0xF3, 0x0F, 0x58, 0x0D, 0x27, 0x00, 0x00, 0x00, 0xF3, 0x0F, 0x2C, 0xD1, 0xF3, 0x0F, 0x2A,
    0xC2, 0xF3, 0x0F, 0x5C, 0xC8, 0xF3, 0x0F, 0x11, 0x0D, 0x13, 0x00, 0x00, 0x00, 0x01, 0xD0, 0x89,
    0x47, 0x40, 0x5A, 0xE9, 0x00, 0x00, 0x00, 0x00, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
    0x00, 0x00, 0x00, 0x00
};
static const size_t kSubRelRet = 0x24, kSubEndRet = 0x28;

// Breast decay (both games: Black Water exe+8A3F2E, Mask exe+C2C189). The time step is loaded
// and multiplied by the decay [rbx+64] twice (one per axis):
//   movss xmm2,[rsp+20] ; movaps xmm1,xmm2   <- hook (9 bytes)
//   mulss xmm1,[rbx+64] ; mulss xmm1,xmm9 ; mulss xmm1,xmm0 ; subss xmm9,xmm1
// Scaling xmm2 here scales both decay terms; nothing else uses this copy of the time step.
static const uint8_t kPatDecay[] = {
    0xF3, 0x0F, 0x10, 0x54, 0x24, 0x20, 0x0F, 0x28, 0xCA,
    0xF3, 0x0F, 0x59, 0x4B, 0x64, 0xF3, 0x41, 0x0F, 0x59, 0xC9, 0xF3, 0x0F, 0x59, 0xC8,
    0xF3, 0x44, 0x0F, 0x5C, 0xC9
};
static const size_t kDecayHookOffset = 0;
static const size_t kDecayHookLen = 9;
// Cave: movss xmm2,[rsp+20] ; mulss xmm2,[scale] ; movaps xmm1,xmm2 ; jmp hook+9 ; scale at 0x20
static const uint8_t kDecayCave[0x24] = {
    0xF3, 0x0F, 0x10, 0x54, 0x24, 0x20, 0xF3, 0x0F, 0x59, 0x15, 0x12, 0x00, 0x00, 0x00, 0x0F, 0x28,
    0xCA, 0xE9, 0x00, 0x00, 0x00, 0x00, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
    0x00, 0x00, 0x80, 0x3F
};
static const size_t kDecayRelRet = 0x12, kDecayEndRet = 0x16, kDecayScaleOff = 0x20;

// Lying-down camera turn step (Black Water exe+98F1B2, inside the crawl camera update):
//   movaps xmm1,xmm11 ; mulss xmm1,xmm6 ; xorps xmm1,xmm14 ; mov rcx,rsi  <- hook (7 bytes) ; call AddYaw
// xmm1 = this frame's yaw step (radians), xmm14 = sign mask. The pattern ends at the call so it does not overlap
// FFGyro's lying-down camera hook (exe+98F1C6).
static const uint8_t kPatGround[] = {
    0x41, 0x0F, 0x28, 0xCB, 0xF3, 0x0F, 0x59, 0xCE, 0x41, 0x0F, 0x57, 0xCE, 0x48, 0x8B, 0xCE, 0xE8
};
static const size_t kGroundHookOffset = 8;
static const uint8_t kOrigGround[7] = { 0x41, 0x0F, 0x57, 0xCE, 0x48, 0x8B, 0xCE };

// ---------------------------------------------------------------------------------------
// Machine code for the two cloth fixes (assembled offline; position independent).
// ---------------------------------------------------------------------------------------

// Jitter cave: 0x180 bytes of code, then data and a zeroed 4-way table of per-object leftover
// time (256 sets x 4 entries x 16 bytes, least-recently-used entry replaced), all in one
// allocation. Fix-ups: rel32 at 0xF5 -> hook+0x32, rel32 at 0x12F -> hook+5, floats at 0x180/0x184.
static const uint8_t kJitterCave[0x180] = {
    0x4C, 0x89, 0x44, 0x24, 0x20, 0x50, 0x41, 0x52, 0x41, 0x53, 0x51, 0x52,
    0x48, 0x89, 0xD8, 0x48, 0xC1, 0xE8, 0x04, 0x48, 0x89, 0xC1, 0x48, 0xC1,
    0xE9, 0x08, 0x48, 0x31, 0xC8, 0x25, 0xFF, 0x00, 0x00, 0x00, 0xC1, 0xE0,
    0x06, 0x4C, 0x8D, 0x15, 0xD4, 0x03, 0x00, 0x00, 0x49, 0x01, 0xC2, 0x8B,
    0x05, 0x53, 0x01, 0x00, 0x00, 0xFF, 0xC0, 0x89, 0x05, 0x4B, 0x01, 0x00,
    0x00, 0x4D, 0x89, 0xD3, 0xB9, 0x04, 0x00, 0x00, 0x00, 0x49, 0x39, 0x1B,
    0x74, 0x5D, 0x49, 0x83, 0xC3, 0x10, 0xFF, 0xC9, 0x75, 0xF3, 0x49, 0x83,
    0xEB, 0x40, 0x4D, 0x89, 0xDA, 0x31, 0xD2, 0xB9, 0x04, 0x00, 0x00, 0x00,
    0x49, 0x83, 0x3B, 0x00, 0x74, 0x31, 0x8B, 0x05, 0x1C, 0x01, 0x00, 0x00,
    0x41, 0x2B, 0x43, 0x0C, 0x39, 0xD0, 0x76, 0x05, 0x89, 0xC2, 0x4D, 0x89,
    0xDA, 0x49, 0x83, 0xC3, 0x10, 0xFF, 0xC9, 0x75, 0xDF, 0xFF, 0x05, 0x05,
    0x01, 0x00, 0x00, 0x81, 0xFA, 0xA0, 0x0F, 0x00, 0x00, 0x77, 0x0B, 0xFF,
    0x05, 0xFB, 0x00, 0x00, 0x00, 0xEB, 0x03, 0x4D, 0x89, 0xDA, 0x49, 0x89,
    0x1A, 0x41, 0xC7, 0x42, 0x08, 0x00, 0x00, 0x00, 0x00, 0xEB, 0x03, 0x4D,
    0x89, 0xDA, 0x8B, 0x05, 0xD8, 0x00, 0x00, 0x00, 0x41, 0x89, 0x42, 0x0C,
    0xF3, 0x0F, 0x10, 0x83, 0x90, 0x01, 0x00, 0x00, 0xF3, 0x0F, 0x58, 0xC7,
    0xF3, 0x0F, 0x10, 0x8B, 0x80, 0x01, 0x00, 0x00, 0xF3, 0x0F, 0x59, 0xC8,
    0xF3, 0x0F, 0x58, 0x0D, 0xAC, 0x00, 0x00, 0x00, 0x0F, 0x2F, 0x0D, 0xA9,
    0x00, 0x00, 0x00, 0x73, 0x1C, 0xF3, 0x41, 0x0F, 0x10, 0x42, 0x08, 0xF3,
    0x0F, 0x58, 0xC7, 0xF3, 0x41, 0x0F, 0x11, 0x42, 0x08, 0x5A, 0x59, 0x41,
    0x5B, 0x41, 0x5A, 0x58, 0xE9, 0x00, 0x00, 0x00, 0x00, 0xF3, 0x41, 0x0F,
    0x10, 0x42, 0x08, 0xF3, 0x0F, 0x10, 0x8B, 0x90, 0x01, 0x00, 0x00, 0xF3,
    0x0F, 0x5C, 0xC8, 0xF3, 0x0F, 0x11, 0x8B, 0x90, 0x01, 0x00, 0x00, 0xF3,
    0x0F, 0x58, 0xF8, 0x41, 0xC7, 0x42, 0x08, 0x00, 0x00, 0x00, 0x00, 0x41,
    0x0F, 0x28, 0xDB, 0xF3, 0x0F, 0x5E, 0xDF, 0x5A, 0x59, 0x41, 0x5B, 0x41,
    0x5A, 0x58, 0xE9, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};
static const size_t kJitterRelSkip = 0xF5, kJitterEndSkip = 0xF9;
static const size_t kJitterRelStep = 0x12F, kJitterEndStep = 0x133;
static const size_t kJitterRoundConst = 0x180;   // float: the game's step rounding constant
static const size_t kJitterOne = 0x184;          // float: 1.0
static const size_t kJitterTick = 0x188;         // u32 calls counter
static const size_t kJitterEvict = 0x18C;        // u32 table entries replaced
static const size_t kJitterLiveEvict = 0x190;    // u32 entries replaced that were used recently
static const size_t kJitterAlloc = 0x5000;       // code + data + 4-way table (256 sets x 64 bytes at 0x400)
static uint8_t* g_jitterCave = nullptr;

// Wind cave (0x70 bytes, followed by zeroed scratch space). Fix-ups: imm64 at 9 -> address of
// the frame-time global, rel32 at 0x54 -> hook+6.
static const uint8_t kWindCave[0x70] = {
    0x49, 0x89, 0xC9, 0x45, 0x31, 0xD2, 0x50, 0x48, 0xB8, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0xF3, 0x0F, 0x10, 0x00, 0xF3, 0x0F, 0x59,
    0x05, 0x43, 0x00, 0x00, 0x00, 0xF3, 0x0F, 0x5D, 0x05, 0x3F, 0x00, 0x00,
    0x00, 0x48, 0x8D, 0x05, 0x44, 0x00, 0x00, 0x00, 0xF3, 0x0F, 0x11, 0x00,
    0xF3, 0x0F, 0x11, 0x40, 0x04, 0xF3, 0x0F, 0x11, 0x40, 0x08, 0xC7, 0x40,
    0x0C, 0x00, 0x00, 0x80, 0x3F, 0x0F, 0x10, 0x0A, 0x0F, 0x10, 0x10, 0x0F,
    0x59, 0xCA, 0x0F, 0x29, 0x48, 0x10, 0x48, 0x8D, 0x50, 0x10, 0x58, 0xE9,
    0x00, 0x00, 0x00, 0x00, 0x90, 0x0F, 0x1F, 0x80, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0xF0, 0x41, 0x00, 0x00, 0x80, 0x3F, 0x90, 0x0F, 0x1F, 0x80,
    0x00, 0x00, 0x00, 0x00,
};
static const size_t kWindImm64 = 0x09;
static const size_t kWindRelRet = 0x54, kWindEndRet = 0x58;

// ---------------------------------------------------------------------------------------

// Scans one readable range. Kept free of C++ objects so __try is allowed.
static int ScanRange(const uint8_t* start, size_t len, const uint8_t* pat, size_t patLen,
                     const uint8_t* mask, const uint8_t** hits, int maxHits, int count) {
    __try {
        if (len < patLen) return count;
        const uint8_t* end = start + len - patLen;
        for (const uint8_t* p = start; p <= end; ++p) {
            bool ok = true;
            if (mask == nullptr) {
                ok = (p[0] == pat[0]) && memcmp(p, pat, patLen) == 0;
            } else {
                for (size_t k = 0; k < patLen; ++k) {
                    if (mask[k] && p[k] != pat[k]) { ok = false; break; }
                }
            }
            if (ok) {
                if (count < maxHits) hits[count] = p;
                ++count;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return count;
}

static int FindAll(const uint8_t* base, size_t size, const uint8_t* pat, size_t patLen,
                   const uint8_t* mask, const uint8_t** hits, int maxHits) {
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
            if (e > s) count = ScanRange(s, (size_t)(e - s), pat, patLen, mask, hits, maxHits, count);
        }
        if (re <= addr) break;
        addr = re;
    }
    return count;
}

// Reads a float from game memory without crashing if it is not readable yet.
static bool SafeReadFloat(const void* p, float* out) {
    __try {
        *out = *(const volatile float*)p;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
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

static void PutRel32(uint8_t* cave, size_t relOff, size_t endOff, const uint8_t* target) {
    int32_t rel = (int32_t)((intptr_t)target - (intptr_t)(cave + endOff));
    memcpy(cave + relOff, &rel, 4);
}

// Writes jmp rel32 (plus nops up to 'len') at 'hook'.
static bool PatchJump(uint8_t* hook, const uint8_t* cave, size_t len) {
    uint8_t patch[8];
    memset(patch, 0x90, sizeof(patch));
    patch[0] = 0xE9;
    int32_t fwd = (int32_t)((intptr_t)cave - (intptr_t)(hook + 5));
    memcpy(patch + 1, &fwd, 4);
    DWORD oldProt = 0;
    if (!VirtualProtect(hook, len, PAGE_EXECUTE_READWRITE, &oldProt)) {
        Log("VirtualProtect failed (error %lu); aborting.", GetLastError());
        return false;
    }
    memcpy(hook, patch, len);
    DWORD tmp = 0;
    VirtualProtect(hook, len, oldProt, &tmp);
    FlushInstructionCache(GetCurrentProcess(), hook, len);
    return true;
}

static bool InstallBreast(uint8_t* hook, float maxVal) {
    if (memcmp(hook, kOrigMovss, sizeof(kOrigMovss)) != 0) {
        Log("Breast: hook site does not contain the expected instruction; skipped.");
        return false;
    }
    uint8_t* cave = AllocNear(hook, 0x1000);
    if (!cave) {
        Log("Breast: could not allocate memory near the hook; skipped.");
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

    if (!PatchJump(hook, cave, 5)) return false;
    Log("Breast fix installed. cave=%p cap=%g", (void*)cave, (double)maxVal);
    return true;
}

static bool InstallJitter(uint8_t* hook) {
    // The rounding constant used by the game's own step-count calculation.
    const uint8_t* constAddr = hook - kJitterRva + kJitterRoundConstRva;
    float roundConst = 0.0f;
    if (!SafeReadFloat(constAddr, &roundConst) || !(roundConst >= -1.0f && roundConst <= 1.0f)) {
        Log("Jitter: unexpected step rounding constant; skipped.");
        return false;
    }
    uint8_t* cave = AllocNear(hook, kJitterAlloc);
    if (!cave) {
        Log("Jitter: could not allocate memory near the hook; skipped.");
        return false;
    }
    memcpy(cave, kJitterCave, sizeof(kJitterCave));
    memcpy(cave + kJitterRoundConst, &roundConst, 4);
    const float one = 1.0f;
    memcpy(cave + kJitterOne, &one, 4);
    PutRel32(cave, kJitterRelSkip, kJitterEndSkip, hook + 0x32);
    PutRel32(cave, kJitterRelStep, kJitterEndStep, hook + 5);
    FlushInstructionCache(GetCurrentProcess(), cave, sizeof(kJitterCave));
    if (!PatchJump(hook, cave, 5)) return false;
    g_jitterCave = cave;
    Log("Cloth jitter fix installed. cave=%p", (void*)cave);
    return true;
}

static bool InstallWind(uint8_t* hook) {
    const uint8_t* dtAddr = hook - kWindRva + kFrameTimeRva;
    float probe = 0.0f;
    if (!SafeReadFloat(dtAddr, &probe)) {
        Log("Wind: frame time address not readable; skipped.");
        return false;
    }
    uint8_t* cave = AllocNear(hook, 0x1000);
    if (!cave) {
        Log("Wind: could not allocate memory near the hook; skipped.");
        return false;
    }
    memcpy(cave, kWindCave, sizeof(kWindCave));
    uint64_t imm = (uint64_t)(uintptr_t)dtAddr;
    memcpy(cave + kWindImm64, &imm, 8);
    PutRel32(cave, kWindRelRet, kWindEndRet, hook + 6);
    FlushInstructionCache(GetCurrentProcess(), cave, sizeof(kWindCave));
    if (!PatchJump(hook, cave, 6)) return false;
    Log("Cloth wind fix installed. cave=%p", (void*)cave);
    return true;
}

static bool InstallSpawn(uint8_t* hook, float cap) {
    if (memcmp(hook, kOrigComiss, sizeof(kOrigComiss)) != 0) {
        Log("BreastSpawn: hook site does not contain the expected instruction; skipped.");
        return false;
    }
    const uint8_t* mod = hook - kSpawnRva;
    float vDt = 0.0f, vThirtieth = 0.0f, vOne = 0.0f;
    if (!SafeReadFloat(mod + kFrameTimeRva, &vDt) ||
        !SafeReadFloat(mod + kThirtiethRva, &vThirtieth) ||
        !SafeReadFloat(mod + kOneRva, &vOne) ||
        !(vThirtieth > 0.0332f && vThirtieth < 0.0335f) || !(vOne > 0.999f && vOne < 1.001f)) {
        Log("BreastSpawn: unexpected game constants; skipped.");
        return false;
    }
    uint8_t* cave = AllocNear(hook, 0x1000);
    if (!cave) {
        Log("BreastSpawn: could not allocate memory near the hook; skipped.");
        return false;
    }
    uint8_t code[64];
    memset(code, 0xCC, sizeof(code));
    size_t o = 0;
    auto rip = [&](const uint8_t* pre, size_t preLen, const uint8_t* target, size_t tail) {
        memcpy(code + o, pre, preLen);
        o += preLen;
        int32_t rel = (int32_t)((intptr_t)target - (intptr_t)(cave + o + 4 + tail));
        memcpy(code + o, &rel, 4);
        o += 4;
    };
    const size_t capOff = 48;
    // movss xmm0,[frame time] ; divss xmm0,[1/30] ; minss xmm0,[1.0] ; mulss xmm0,[cap]
    const uint8_t a0[] = { 0xF3, 0x0F, 0x10, 0x05 };
    const uint8_t a1[] = { 0xF3, 0x0F, 0x5E, 0x05 };
    const uint8_t a2[] = { 0xF3, 0x0F, 0x5D, 0x05 };
    const uint8_t a3[] = { 0xF3, 0x0F, 0x59, 0x05 };
    rip(a0, 4, mod + kFrameTimeRva, 0);
    rip(a1, 4, mod + kThirtiethRva, 0);
    rip(a2, 4, mod + kOneRva, 0);
    rip(a3, 4, cave + capOff, 0);
    // minss xmm3,xmm0
    const uint8_t m0[] = { 0xF3, 0x0F, 0x5D, 0xD8 };
    memcpy(code + o, m0, 4); o += 4;
    // comiss xmm4,[13BE298]  (the instruction we replaced)
    const uint8_t c0[] = { 0x0F, 0x2F, 0x25 };
    rip(c0, 3, mod + kKickThresholdRva, 0);
    // jmp hook+7
    code[o] = 0xE9; o += 1;
    int32_t back = (int32_t)((intptr_t)(hook + 7) - (intptr_t)(cave + o + 4));
    memcpy(code + o, &back, 4); o += 4;
    if (o > capOff) { Log("BreastSpawn: internal size error; skipped."); return false; }
    memcpy(code + capOff, &cap, 4);
    memcpy(cave, code, sizeof(code));
    FlushInstructionCache(GetCurrentProcess(), cave, sizeof(code));
    if (!PatchJump(hook, cave, 7)) return false;
    Log("Breast spawn-kick fix installed. cave=%p cap=%g", (void*)cave, (double)cap);
    return true;
}

static bool InstallSubtitle(uint8_t* hook) {
    const uint8_t* pat = hook - kSubHookOffset;
    int32_t rel = 0;
    memcpy(&rel, pat + kSubMulDisp, 4);
    float mul = 0.0f;
    if (!SafeReadFloat(pat + kSubMulDisp + 4 + rel, &mul) || !(mul > 5999.0f && mul < 6001.0f)) {
        Log("SubtitleTiming: unexpected timer constant; skipped.");
        return false;
    }
    uint8_t* cave = AllocNear(hook, 0x1000);
    if (!cave) {
        Log("SubtitleTiming: could not allocate memory near the hook; skipped.");
        return false;
    }
    memcpy(cave, kSubCave, sizeof(kSubCave));
    PutRel32(cave, kSubRelRet, kSubEndRet, hook + kSubHookLen);
    FlushInstructionCache(GetCurrentProcess(), cave, sizeof(kSubCave));
    uint8_t patch[kSubHookLen];
    memset(patch, 0x90, sizeof(patch));
    patch[0] = 0xE9;
    int32_t fwd = (int32_t)((intptr_t)cave - (intptr_t)(hook + 5));
    memcpy(patch + 1, &fwd, 4);
    DWORD oldProt = 0;
    if (!VirtualProtect(hook, kSubHookLen, PAGE_EXECUTE_READWRITE, &oldProt)) {
        Log("SubtitleTiming: VirtualProtect failed (error %lu); skipped.", GetLastError());
        return false;
    }
    memcpy(hook, patch, kSubHookLen);
    DWORD tmp = 0;
    VirtualProtect(hook, kSubHookLen, oldProt, &tmp);
    FlushInstructionCache(GetCurrentProcess(), hook, kSubHookLen);
    Log("Subtitle timing fix installed. cave=%p", (void*)cave);
    return true;
}

static bool InstallDecay(uint8_t* hook, float scale) {
    // The second decay read must follow (mulss xmm2,[rbx+64]) or this is not the expected code.
    bool second = false;
    for (int k = 0x1C; k < 0x40 && !second; ++k)
        if (memcmp(hook + k, "\xF3\x0F\x59\x53\x64", 5) == 0) second = true;
    if (!second) {
        Log("BreastDecay: second decay read not found where expected; skipped.");
        return false;
    }
    uint8_t* cave = AllocNear(hook, 0x1000);
    if (!cave) {
        Log("BreastDecay: could not allocate memory near the hook; skipped.");
        return false;
    }
    memcpy(cave, kDecayCave, sizeof(kDecayCave));
    memcpy(cave + kDecayScaleOff, &scale, 4);
    PutRel32(cave, kDecayRelRet, kDecayEndRet, hook + kDecayHookLen);
    FlushInstructionCache(GetCurrentProcess(), cave, sizeof(kDecayCave));
    if (!PatchJump(hook, cave, kDecayHookLen)) return false;
    Log("Breast decay scale installed. cave=%p BreastDecayScale=%g", (void*)cave, (double)scale);
    return true;
}

static bool InstallGround(uint8_t* hook, const uint8_t* mod) {
    if (memcmp(hook, kOrigGround, sizeof(kOrigGround)) != 0) {
        Log("GroundCameraTurn: hook site does not contain the expected instructions; skipped.");
        return false;
    }
    float vDt = 0.0f, vThirtieth = 0.0f;
    if (!SafeReadFloat(mod + kFrameTimeRva, &vDt) || !SafeReadFloat(mod + kThirtiethRva, &vThirtieth) ||
        !(vThirtieth > 0.0332f && vThirtieth < 0.0335f)) {
        Log("GroundCameraTurn: unexpected game constants; skipped.");
        return false;
    }
    uint8_t* cave = AllocNear(hook, 0x1000);
    if (!cave) {
        Log("GroundCameraTurn: could not allocate memory near the hook; skipped.");
        return false;
    }
    uint8_t code[64];
    memset(code, 0xCC, sizeof(code));
    size_t o = 0;
    const size_t minOff = 48;
    auto rip = [&](const uint8_t* pre, size_t preLen, const uint8_t* target) {
        memcpy(code + o, pre, preLen);
        o += preLen;
        int32_t rel = (int32_t)((intptr_t)target - (intptr_t)(cave + o + 4));
        memcpy(code + o, &rel, 4);
        o += 4;
    };
    // movss xmm0,[frame time] ; divss xmm0,[1/30] ; maxss xmm0,[0.0625]
    const uint8_t a0[] = { 0xF3, 0x0F, 0x10, 0x05 };
    const uint8_t a1[] = { 0xF3, 0x0F, 0x5E, 0x05 };
    const uint8_t a2[] = { 0xF3, 0x0F, 0x5F, 0x05 };
    rip(a0, 4, mod + kFrameTimeRva);
    rip(a1, 4, mod + kThirtiethRva);
    rip(a2, 4, cave + minOff);
    // mulss xmm1,xmm0 ; then the replaced xorps xmm1,xmm14 ; mov rcx,rsi
    const uint8_t m0[] = { 0xF3, 0x0F, 0x59, 0xC8 };
    memcpy(code + o, m0, 4); o += 4;
    memcpy(code + o, kOrigGround, sizeof(kOrigGround)); o += sizeof(kOrigGround);
    // jmp hook+7
    code[o] = 0xE9; o += 1;
    int32_t back = (int32_t)((intptr_t)(hook + 7) - (intptr_t)(cave + o + 4));
    memcpy(code + o, &back, 4); o += 4;
    if (o > minOff) { Log("GroundCameraTurn: internal size error; skipped."); return false; }
    const float minScale = 0.0625f;   // the game's own lower limit for this scale (exe+13C6F48)
    memcpy(code + minOff, &minScale, 4);
    memcpy(cave, code, sizeof(code));
    FlushInstructionCache(GetCurrentProcess(), cave, sizeof(code));
    if (!PatchJump(hook, cave, 7)) return false;
    Log("Lying-down camera turn speed fix installed. cave=%p", (void*)cave);
    return true;
}

struct HookSpec {
    const char* name;
    const uint8_t* pat;
    size_t patLen;
    size_t hookOffset;
    bool wanted;
    bool done;
    const uint8_t* mask;
};

static DWORD WINAPI Worker(LPVOID) {
    HMODULE exe = GetModuleHandleW(nullptr);
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(exe, path, MAX_PATH);
    const wchar_t* fn = wcsrchr(path, L'\\');
    fn = fn ? fn + 1 : path;
    const bool isMol = _wcsicmp(fn, L"FATAL_FRAME_MOL.exe") == 0;
    if (!isMol && _wcsicmp(fn, L"FATAL_FRAME_MOBW.exe") != 0) {
        Log("Loaded into %ls, not a supported game; doing nothing.", fn);
        return 0;
    }
    if (isMol) Log("Running in Fatal Frame: Mask of the Lunar Eclipse (only the breast and subtitle timing fixes are on by default).");
    const int otherDefault = isMol ? 0 : 1;

    if (GetPrivateProfileIntA("Settings", "Enabled", 1, g_iniPath) == 0) {
        Log("Disabled in the ini; doing nothing.");
        return 0;
    }
    char buf[64];
    GetPrivateProfileStringA("Settings", "MaxValue", "0.5", buf, sizeof(buf), g_iniPath);
    float maxVal = (float)atof(buf);
    if (!(maxVal > 0.0f && maxVal < 100.0f)) maxVal = 0.5f;

    GetPrivateProfileStringA("Settings", "BreastSpawnCap", "1.3", buf, sizeof(buf), g_iniPath);
    float spawnCap = (float)atof(buf);
    if (!(spawnCap > 0.0f && spawnCap <= 2.5f)) spawnCap = 1.3f;

    GetPrivateProfileStringA("Settings", "BreastDecayScale", "1.0", buf, sizeof(buf), g_iniPath);
    float decayScale = (float)atof(buf);
    if (!(decayScale >= 0.1f && decayScale <= 4.0f)) {
        Log("BreastDecayScale=%s is outside 0.1..4; using 1.0.", buf);
        decayScale = 1.0f;
    }
    const bool wantDecay = decayScale != 1.0f;

    const int kSpecs = 7;
    HookSpec specs[kSpecs] = {
        { "Breast", kPatBreast, sizeof(kPatBreast), kBreastHookOffset,
          GetPrivateProfileIntA("Settings", "FixBreast", 1, g_iniPath) != 0, false,
          isMol ? kMaskBreastMol : nullptr },
        { "Jitter", kPatJitter, sizeof(kPatJitter), kJitterHookOffset,
          GetPrivateProfileIntA("Settings", "FixClothJitter", otherDefault, g_iniPath) != 0, false, nullptr },
        { "Wind", kPatWind, sizeof(kPatWind), kWindHookOffset,
          GetPrivateProfileIntA("Settings", "FixWind", otherDefault, g_iniPath) != 0, false, nullptr },
        { "BreastSpawn", kPatSpawn, sizeof(kPatSpawn), kSpawnHookOffset,
          GetPrivateProfileIntA("Settings", "FixBreastSpawn", otherDefault, g_iniPath) != 0, false, nullptr },
        { "SubtitleTiming", kPatSub, sizeof(kPatSub), kSubHookOffset,
          isMol && GetPrivateProfileIntA("Settings", "FixSubtitleTiming", 1, g_iniPath) != 0, false, kMaskSub },
        { "BreastDecay", kPatDecay, sizeof(kPatDecay), kDecayHookOffset, wantDecay, false, nullptr },
        { "GroundCameraTurn", kPatGround, sizeof(kPatGround), kGroundHookOffset,
          !isMol && GetPrivateProfileIntA("Settings", "FixGroundCameraTurn", 1, g_iniPath) != 0, false, nullptr },
    };
    for (int i = 0; i < kSpecs; ++i) {
        if (specs[i].wanted) continue;
        specs[i].done = true;
        if (i == 4 && !isMol) continue;   // Black Water's subtitles are already in sync
        if (i == 5) { Log("BreastDecayScale=1: breast decay left as in the original game."); continue; }
        if (i == 6 && isMol) continue;    // Black Water only
        Log("%s fix disabled in the ini.", specs[i].name);
    }

    const uint8_t* base = (const uint8_t*)exe;
    const IMAGE_DOS_HEADER* dos = (const IMAGE_DOS_HEADER*)base;
    const IMAGE_NT_HEADERS* nt = (const IMAGE_NT_HEADERS*)(base + dos->e_lfanew);
    size_t imageSize = nt->OptionalHeader.SizeOfImage;
    Log("Started. Game base=%p size=0x%zX. Waiting for the game code to become readable...", (const void*)base, imageSize);

    // The game's code is encrypted on disk and only readable after its DRM wrapper
    // has run, so keep retrying for a while.
    for (int attempt = 0; attempt < 600; ++attempt) {
        bool allDone = true;
        for (int i = 0; i < kSpecs; ++i) {
            HookSpec& s = specs[i];
            if (s.done) continue;
            const uint8_t* hits[4] = {};
            int n = FindAll(base, imageSize, s.pat, s.patLen, s.mask, hits, 4);
            if (n == 1) {
                uint8_t* hook = (uint8_t*)(hits[0] + s.hookOffset);
                Log("%s pattern found at exe+0x%llX (attempt %d).", s.name,
                    (unsigned long long)(hook - base), attempt + 1);
                if (i == 0) InstallBreast(hook, maxVal);
                else if (i == 1) InstallJitter(hook);
                else if (i == 2) InstallWind(hook);
                else if (i == 3) InstallSpawn(hook, spawnCap);
                else if (i == 4) InstallSubtitle(hook);
                else if (i == 5) InstallDecay(hook, decayScale);
                else InstallGround(hook, base);
                s.done = true;
            } else if (n > 1) {
                Log("%s: found %d matches, expected exactly 1; skipped.", s.name, n);
                s.done = true;
            } else {
                allDone = false;
            }
        }
        if (allDone) break;
        Sleep(1000);
        if (attempt == 599) break;
    }
    for (int i = 0; i < kSpecs; ++i)
        if (!specs[i].done) Log("Gave up after 10 minutes: %s pattern not found. The game version may differ.", specs[i].name);
    if (g_jitterCave) {
        // Keep an eye on the jitter fix's table: log if it ever has to drop an object that was
        // still in use (that would make the cloth misbehave).
        volatile uint32_t* ev = (volatile uint32_t*)(g_jitterCave + kJitterEvict);
        volatile uint32_t* live = (volatile uint32_t*)(g_jitterCave + kJitterLiveEvict);
        uint32_t lastEv = 0, lastLive = 0;
        for (;;) {
            Sleep(5000);
            uint32_t e = *ev, l = *live;
            if (l != lastLive || (e != lastEv && lastEv == 0)) {
                Log("Jitter table: %u old cloth entries replaced so far, %u of them still in use.", e, l);
                lastLive = l;
            }
            lastEv = e;
        }
    }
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
