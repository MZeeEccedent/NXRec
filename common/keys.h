// Button choices shared by the recorder and the overlay.
// config/nxrec/buttons.txt holds "<record index> <pause index>".
#pragma once
#include <switch.h>

#define NX_HOLD_MS 1500
#define NX_SHOULDERS (HidNpadButton_L | HidNpadButton_R | HidNpadButton_ZL | HidNpadButton_ZR)

typedef struct {
    u64 mask;            // 0 = no button, touch and panel only
    int hold_ms;         // how long it must be held
    const char *id, *en; // label
} NxKey;

#define LR   (HidNpadButton_L  | HidNpadButton_R)
#define ZLZR (HidNpadButton_ZL | HidNpadButton_ZR)

// L+R+Left is taken (opens the panel). ZL+ZR+Down is also the usual Ultrahand combo.
static const NxKey NX_KEY_LIST[] = {
    { LR   | HidNpadButton_Up,    0, "L+R+↑",   "L+R+↑" },
    { LR   | HidNpadButton_Down,  0, "L+R+↓",   "L+R+↓" },
    { LR   | HidNpadButton_Right, 0, "L+R+→",   "L+R+→" },
    { LR   | HidNpadButton_Minus, 0, "L+R+-",   "L+R+-" },
    { LR   | HidNpadButton_Plus,  0, "L+R++",   "L+R++" },
    { ZLZR | HidNpadButton_Up,    0, "ZL+ZR+↑", "ZL+ZR+↑" },
    { ZLZR | HidNpadButton_Left,  0, "ZL+ZR+←", "ZL+ZR+←" },
    { ZLZR | HidNpadButton_Right, 0, "ZL+ZR+→", "ZL+ZR+→" },
    { ZLZR | HidNpadButton_Minus, 0, "ZL+ZR+-", "ZL+ZR+-" },
    { ZLZR | HidNpadButton_Plus,  0, "ZL+ZR++", "ZL+ZR++" },
    { HidNpadButton_StickR, NX_HOLD_MS, "Tahan R3", "Hold R3" },
    { HidNpadButton_StickL, NX_HOLD_MS, "Tahan L3", "Hold L3" },
    { HidNpadButton_Minus,  NX_HOLD_MS, "Tahan -",  "Hold -" },
    { HidNpadButton_Plus,   NX_HOLD_MS, "Tahan +",  "Hold +" },
    { 0, 0, "Mati", "Off" },
    { ZLZR | HidNpadButton_Down,  0, "ZL+ZR+↓", "ZL+ZR+↓" },   // added last so saved choices keep their number
};
#undef LR
#undef ZLZR

#define NX_KEYS ((int)(sizeof(NX_KEY_LIST) / sizeof(NX_KEY_LIST[0])))
#define NX_KEY_OFF 14
#define NX_REC_DEFAULT 0
#define NX_PAUSE_DEFAULT 1

// Record and pause are picked together so they always match. Numbers index NX_KEY_LIST.
typedef struct { int rec, pause; const char *id, *en; } NxPair;
static const NxPair NX_PAIRS[] = {
    { 0, 1,   "L+R+↑ / ↓",    "L+R+↑ / ↓" },
    { 5, 15,  "ZL+ZR+↑ / ↓",  "ZL+ZR+↑ / ↓" },
    { 4, 3,   "L+R++ / -",    "L+R++ / -" },
    { 9, 8,   "ZL+ZR++ / -",  "ZL+ZR++ / -" },
    { 7, 6,   "ZL+ZR+→ / ←",  "ZL+ZR+→ / ←" },
    { 10, 11, "Tahan R3 / L3", "Hold R3 / L3" },
    { 13, 12, "Tahan + / -",   "Hold + / -" },
    { 14, 14, "Mati",          "Off" },
};
#define NX_PAIR_COUNT ((int)(sizeof(NX_PAIRS) / sizeof(NX_PAIRS[0])))
