// Button choices shared by the recorder and the overlay.
// config/nxrec/buttons.txt holds "<record index> <pause index>".
#pragma once
#include <switch.h>

#define NX_HOLD_MS 1500
#define NX_SHOULDERS (HidNpadButton_L | HidNpadButton_R | HidNpadButton_ZL | HidNpadButton_ZR)

typedef struct {
    u64 mask;            // 0 = no button, touch and panel only
    int hold_ms;         // how long it must be held
    const char *id, *en; // label with the system's button icons
} NxKey;

#define L_   HidNpadButton_L
#define R_   HidNpadButton_R
#define ZL_  HidNpadButton_ZL
#define ZR_  HidNpadButton_ZR
#define UP_  HidNpadButton_Up
#define DN_  HidNpadButton_Down
#define LT_  HidNpadButton_Left
#define RT_  HidNpadButton_Right
#define PL_  HidNpadButton_Plus
#define MI_  HidNpadButton_Minus
#define LS_  HidNpadButton_StickL
#define RS_  HidNpadButton_StickR

#define IL  "\uE0E4"
#define IR  "\uE0E5"
#define IZL "\uE0E6"
#define IZR "\uE0E7"
#define IUP "\uE0EB"
#define IDN "\uE0EC"
#define ILT "\uE0ED"
#define IRT "\uE0EE"
#define ILS "\uE08A"
#define IRS "\uE08B"
#define IMI "\uE0B6"
#define IPL "\uE0B5"
#define AND " + "
#define C(mask, label) { mask, 0, label, label }

// The position in this list is what gets saved, so new entries only go at the end.
static const NxKey NX_KEY_LIST[] = {
    C(L_|R_|UP_,   IL AND IR AND IUP),        //  0
    C(L_|R_|DN_,   IL AND IR AND IDN),
    C(L_|R_|RT_,   IL AND IR AND IRT),
    C(L_|R_|MI_,   IL AND IR AND IMI),
    C(L_|R_|PL_,   IL AND IR AND IPL),
    C(ZL_|ZR_|UP_, IZL AND IZR AND IUP),      //  5
    C(ZL_|ZR_|LT_, IZL AND IZR AND ILT),
    C(ZL_|ZR_|RT_, IZL AND IZR AND IRT),
    C(ZL_|ZR_|MI_, IZL AND IZR AND IMI),
    C(ZL_|ZR_|PL_, IZL AND IZR AND IPL),
    { RS_, NX_HOLD_MS, "Tahan " IRS, "Hold " IRS },   // 10
    { LS_, NX_HOLD_MS, "Tahan " ILS, "Hold " ILS },
    { MI_, NX_HOLD_MS, "Tahan " IMI, "Hold " IMI },
    { PL_, NX_HOLD_MS, "Tahan " IPL, "Hold " IPL },
    { 0, 0, "Mati", "Off" },                  // 14
    C(ZL_|ZR_|DN_, IZL AND IZR AND IDN),
    C(L_|R_|LT_,   IL AND IR AND ILT),        // 16
    C(L_|DN_,      IL AND IDN),
    C(R_|DN_,      IR AND IDN),
    C(ZL_|MI_,     IZL AND IMI),
    C(ZR_|MI_,     IZR AND IMI),              // 20
    C(ZL_|PL_,     IZL AND IPL),
    C(ZR_|PL_,     IZR AND IPL),
    C(MI_|PL_,     IMI AND IPL),
    C(LS_|RS_,     ILS AND IRS),              // 24
    C(L_|DN_|RS_,  IL AND IDN AND IRS),
    C(L_|R_|LS_,   IL AND IR AND ILS),
    C(L_|R_|RS_,   IL AND IR AND IRS),
    C(ZL_|ZR_|LS_, IZL AND IZR AND ILS),      // 28
    C(ZL_|ZR_|RS_, IZL AND IZR AND IRS),
    C(ZL_|ZR_|L_,  IZL AND IZR AND IL),
    C(ZL_|ZR_|R_,  IZL AND IZR AND IR),
    C(ZL_|ZR_|LS_|RS_, IZL AND IZR AND ILS AND IRS),   // 32
};
#undef C
#undef L_
#undef R_
#undef ZL_
#undef ZR_
#undef UP_
#undef DN_
#undef LT_
#undef RT_
#undef PL_
#undef MI_
#undef LS_
#undef RS_

#define NX_KEYS ((int)(sizeof(NX_KEY_LIST) / sizeof(NX_KEY_LIST[0])))
#define NX_KEY_OFF 14
#define NX_REC_DEFAULT 0
#define NX_PAUSE_DEFAULT 1

// True while the combination is down. Extra L/R/ZL/ZR make it a different one,
// so "L + Down" does not fire on "L + R + Down".
static inline int nx_combo_down(u64 buttons, const NxKey *k) {
    if (!k->mask || (buttons & k->mask) != k->mask) return 0;
    return (buttons & NX_SHOULDERS) == (k->mask & NX_SHOULDERS);
}
