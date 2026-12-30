// NXRec HUD v0.7.0 by MZee: Tesla/Ultrahand style panel, recording list, draggable capsule. Hidden from recordings unless chosen.
#define TESLA_INIT_IMPL
#include <tesla.hpp>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <dirent.h>
#include <sys/stat.h>
#include "../../common/keys.h"
#include "../../common/sysset.h"
#include "../../common/lang.h"
#include "../../common/names.h"
#include "../../common/locks.h"

namespace {
constexpr s32 FB_W = 448, FB_H = 720;               // same size as other Tesla panels
constexpr s32 CARD_X = 16, CARD_W = 416;             // the menu is made of cards
constexpr s32 FOOTER_Y = 647;
constexpr s32 LIST_Y = 104, LIST_STEP = 66, LIST_H = 66, LIST_SHOWN = 8, LIST_MAX = 120;
constexpr s32 PICK_Y = 100, PICK_STEP = 58, PICK_SHOWN = 9;
#define VIDEO_DIR "sdmc:/videos/NXRec"

const u32   LIMITS[] = { 30, 60, 300, 600, 1800, 2700, 3600, 0 };
constexpr int LIMIT_COUNT = 8;
const char *LIMIT_NAMES[2][LIMIT_COUNT] = {
    { "30 detik", "1 menit", "5 menit", "10 menit", "30 menit", "45 menit", "1 jam", "Tanpa batas" },
    { "30 sec", "1 min", "5 min", "10 min", "30 min", "45 min", "1 hour", "No limit" } };
const u32   SPLITS[] = { 0, 30, 60, 300, 600, 900, 1800 };
constexpr int SPLIT_COUNT = 7;
const char *SPLIT_NAMES[2][SPLIT_COUNT] = {
    { "Mati", "30 detik", "1 menit", "5 menit", "10 menit", "15 menit", "30 menit" },
    { "Off", "30 sec", "1 min", "5 min", "10 min", "15 min", "30 min" } };
const char *POS_NAMES[2][5] = { { "Atas", "Bawah", "Kiri", "Kanan", "Atur sendiri" }, { "Top", "Bottom", "Left", "Right", "Custom" } };
const char *VIBE_NAMES[2][4] = { { "Mati", "Lemah", "Sedang", "Kuat" }, { "Off", "Weak", "Medium", "Strong" } };
const u32   MIN_FREE[] = { 512, 1024, 2048 };          // MB kept free on the SD card
const char *FREE_NAMES[] = { "500 MB", "1 GB", "2 GB" };
const char *THEME_NAMES[2][4] = { { "Ikuti Ultrahand", "Gelap", "Hitam OLED", "Terang" },
                                  { "Follow Ultrahand", "Dark", "OLED black", "Light" } };
enum { SHAPE_PILL, SHAPE_BOX, SHAPE_TIME };
const char *SHAPE_NAMES[2][3] = { { "Kapsul", "Kotak", "Angka saja" }, { "Capsule", "Box", "Time only" } };
const float SCALES[] = { 0.55f, 0.62f, 0.7f, 0.775f, 0.85f, 0.925f, 1.0f, 1.05f, 1.1f, 1.15f };
constexpr int SIZE_LEVELS = 10, ALPHA_LEVELS = 10;

// Order of the key list, like the one in Ultrahand; values index NX_KEY_LIST.
const int KEY_ORDER[] = { 15, 7, 5, 6,  1, 2, 0, 16,  17, 18,  9, 4, 8, 3,  19, 20, 21, 22, 23,
                          24, 25, 26, 27, 28, 29, 30, 31, 32,  10, 11, 12, 13, 14 };
constexpr int KEY_COUNT = sizeof(KEY_ORDER) / sizeof(KEY_ORDER[0]);
// Pairs that belong together: picking one for record proposes the other for pause.
const int KEY_PAIRS[][2] = { { 0, 1 }, { 5, 15 }, { 4, 3 }, { 9, 8 }, { 7, 6 }, { 10, 11 }, { 13, 12 },
                             { 2, 16 }, { 17, 18 }, { 21, 19 }, { 22, 20 }, { 26, 27 }, { 28, 29 }, { 30, 31 } };

enum { PAGE_MAIN, PAGE_MORE, PAGE_PICK, PAGE_LIST, PAGE_VIDEO, PAGE_EXTRA };
enum { ROW_RECORD, ROW_PAUSE, ROW_FILES, ROW_CAPSULE, ROW_LIMIT, ROW_SPLIT, ROW_RECKEY, ROW_PAUSEKEY, ROW_MORE, ROW_QUIT, MAIN_ROWS };
enum { SET_THEME, SET_SHAPE, SET_POS, SET_SIZE, SET_MALPHA, SET_CALPHA, SET_VIS, SET_EXTRA, SET_VIDEO, SET_LANG, SET_ROWS };
enum { EX_FADE, EX_VIBE, EX_FREE, EX_LOCK, EX_TRIM, EX_ROWS };
enum { VID_FPS, VID_RATE, VID_ROWS };
enum { PK_LIMIT, PK_SPLIT, PK_RECKEY, PK_PAUSEKEY, PK_THEME, PK_SHAPE, PK_POS, PK_LANG, PK_VIBE, PK_FREE };

struct Item { char name[NX_NAME_MAX]; u64 size; u32 seconds; bool locked; };
Item g_items[LIST_MAX];
int  g_count = 0, g_sel = 0, g_top = 0;
s32  g_capW = 260, g_placedW = 260;
int  g_page = PAGE_MAIN, g_row = ROW_RECORD;
int  g_pick = PK_LIMIT, g_pickSel = 0, g_pickTop = 0, g_pickFrom = PAGE_MAIN;
bool g_confirm = false;

bool g_recording = false, g_paused = false, g_menu = true, g_docked = false;
u64  g_start = 0, g_now = 0;
u32  g_activeLimit = 0, g_elapsed = 0;
char g_current[NX_NAME_MAX] = "-";                   // file being recorded
s64  g_freeBytes = -1;
int  g_limit = 7, g_split = 0, g_pos = 0, g_size = 5, g_rec = NX_REC_DEFAULT, g_pauseKey = NX_PAUSE_DEFAULT;
int  g_theme = 0, g_shape = SHAPE_PILL, g_vis = 0;   // g_vis: capsule shows in recordings
int  g_menuLevel = 7, g_capLevel = 6;                // background strength, 1..10
bool g_inRec = false;
int  g_fade = 0, g_vibe = 0, g_minFree = 1;          // fade while recording, vibration level, MIN_FREE index
u32  g_blink = 0;                                    // frames drawn
u32  g_touched = 0;                                  // frame of the last thing the user did
bool g_edit = false;                                 // placing the capsule on a darkened screen
struct Saved { s32 x, y; int pos, size, shape, level; } g_before;
constexpr s32 HINT_W = 340, HINT_H = 172;
u64  g_ultraCombo = 0;                               // the Ultrahand key combo, to warn about clashes
int  g_starting = 0;                                 // frames left to show 00:00 while the recorder starts
bool g_keysNeedHud = true;                           // record keys only work with the HUD on screen
bool g_trim = true;                                  // leave out the first 0.5 s when the capsule is recorded
s32  g_x = 0, g_y = 0;                               // capsule position, 1280x720 screen
s32  g_offX = 0, g_offY = 0;                         // capsule position inside the framebuffer
float g_layerScale = 1.0f;
int   g_fps60 = 0, g_highRate = 0;                  // what system_settings.ini asks for
bool  g_videoChanged = false, g_videoFailed = false;

const tsl::Color WHITE{ 0xF, 0xF, 0xF, 0xF }, RED{ 0xF, 0x2, 0x3, 0xF }, WARN{ 0xF, 0xB, 0x0, 0xF };

struct Theme { tsl::Color bg, card, text, sub, line, value, hl1, hl2; };
Theme g_th{ 0, 0, 0, 0, 0, 0, 0, 0 };

tsl::Color rgb(u32 v) { return { (u8)(v >> 20 & 0xF), (u8)(v >> 12 & 0xF), (u8)(v >> 4 & 0xF), 0xF }; }
u32 mixRgb(u32 a, u32 b, int percent) {
    u32 out = 0;
    for (int shift = 0; shift < 24; shift += 8)
        out |= (((a >> shift & 0xFF) * (100 - percent) + (b >> shift & 0xFF) * percent) / 100) << shift;
    return out;
}

// Calls f(key, value) for every "key = value" line. Already inside the SD handle.
template<typename F> void readIni(const char *path, F f) {
    FILE *file = fopen(path, "r");
    if (!file) return;
    char line[128];
    while (fgets(line, sizeof(line), file)) {
        char key[40], value[64];
        if (sscanf(line, " %39[^= \t\r\n] = %63[^\r\n]", key, value) == 2) f(key, value);
    }
    fclose(file);
}

u64 comboMask(const char *text) {
    static const struct { const char *name; u64 key; } NAMES[] = {
        { "ZL", HidNpadButton_ZL }, { "ZR", HidNpadButton_ZR }, { "L", HidNpadButton_L }, { "R", HidNpadButton_R },
        { "DUP", HidNpadButton_Up }, { "DDOWN", HidNpadButton_Down }, { "DLEFT", HidNpadButton_Left },
        { "DRIGHT", HidNpadButton_Right }, { "PLUS", HidNpadButton_Plus }, { "MINUS", HidNpadButton_Minus },
        { "LS", HidNpadButton_StickL }, { "RS", HidNpadButton_StickR } };
    u64 mask = 0;
    char part[12];
    int used = 0;
    while (sscanf(text, " %11[A-Z]%n", part, &used) == 1) {
        for (const auto &n : NAMES) if (!strcmp(part, n.name)) mask |= n.key;
        text += used;
        while (*text == '+' || *text == ' ') text++;
    }
    return mask;
}

void loadTheme() {
    u32 bg = 0x000000, text = 0xFFFFFF, sub = 0xAAAAAA, line = 0x404040, value = 0x00FFDD, hl1 = 0x2288CC, hl2 = 0x88FFFF;
    if (g_theme == 1) { bg = 0x11111A; line = 0x444455; value = 0xBBBBCC; hl1 = 0x3399FF; hl2 = 0x9966FF; }
    if (g_theme == 2) { line = 0x333333; value = 0xBBBBBB; hl1 = 0x3399FF; hl2 = 0x9966FF; }
    if (g_theme == 3) { bg = 0xEEEEF2; text = 0x111118; sub = 0x555566; line = 0xBBBBC4; value = 0x2255BB; hl1 = 0x2266DD; hl2 = 0x8844DD; }
    tsl::hlp::doWithSDCardHandle([&] {
        if (g_theme == 0) {
            readIni("sdmc:/config/ultrahand/theme.ini", [&](const char *key, const char *v) {
                if (*v == '#') v++;
                u32 c = strtoul(v, nullptr, 16);
                if      (!strcmp(key, "bg_color"))          bg = c;
                else if (!strcmp(key, "text_color"))        text = c;
                else if (!strcmp(key, "off_text_color"))    sub = c;
                else if (!strcmp(key, "separator_color"))   line = c;
                else if (!strcmp(key, "on_text_color"))     value = c;
                else if (!strcmp(key, "highlight_color_1")) hl1 = c;
                else if (!strcmp(key, "highlight_color_2")) hl2 = c;
            });
        }
        readIni("sdmc:/config/ultrahand/config.ini", [](const char *key, const char *v) {
            if (!strcmp(key, "key_combo")) g_ultraCombo = comboMask(v);
        });
    });
    u32 card = g_theme == 3 ? 0xFFFFFF : mixRgb(bg, text, 14);
    g_th = { rgb(bg), rgb(card), rgb(text), rgb(sub), rgb(line), rgb(value), rgb(hl1), rgb(hl2) };
}

tsl::Color faded(tsl::Color c, int level) { c.a = (u8)(5 + level); return c; }
tsl::Color panelColor() { return faded(g_th.bg, g_menuLevel); }
tsl::Color cardColor()  { return faded(g_th.card, std::min(ALPHA_LEVELS, g_menuLevel + 1)); }

const char *posFile() { return g_docked ? "sdmc:/config/nxrec/pos_dock.txt" : "sdmc:/config/nxrec/pos_hand.txt"; }

// Tells the recorder that the HUD is on screen.
void markOpen(bool open) {
    tsl::hlp::doWithSDCardHandle([open] {
        const char *path = "sdmc:/config/nxrec/hud_open.txt";
        if (!open) remove(path);
        else if (FILE *f = fopen(path, "w")) fclose(f);
    });
}

void refresh(bool space = true) {
    tsl::hlp::doWithSDCardHandle([space] {
        if (FILE *f = fopen("sdmc:/config/nxrec/hud.txt", "r")) {
            int state = 0;
            unsigned long long ts = 0;
            unsigned limit = 0, elapsed = 0;
            char name[NX_NAME_MAX] = "-";
            if (fscanf(f, "%d %llu %u %u %159[^\r\n]", &state, &ts, &limit, &elapsed, name) == 5) {
                strcpy(g_current, "-");
                g_recording = state == 1 || state == 2;
                static bool remote = false;          // start seen from the recorder, not yet running
                if (state == 3) { g_starting = 240; remote = true; }
                else if (remote) { g_starting = 0; remote = false; }
                g_paused = state == 2;
                g_start = ts;
                g_activeLimit = limit;
                g_elapsed = elapsed;
                if (g_recording) strcpy(g_current, name);
            }
            fclose(f);
        }
        if (!space) return;
        FsFileSystem *fs = fsdevGetDeviceFileSystem("sdmc");
        if (!fs || R_FAILED(fsFsGetFreeSpace(fs, "/", &g_freeBytes))) g_freeBytes = -1;
    });
    if (R_FAILED(timeGetCurrentTime(TimeType_LocalSystemClock, &g_now))) g_now = 0;
}

// Length stored in the MKV header; 0 if the file was never closed.
u32 mkvSeconds(const char *path) {
    unsigned char h[256];
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    size_t n = fread(h, 1, sizeof(h), f);
    fclose(f);
    for (size_t i = 0; i + 11 <= n; i++) {
        if (h[i] != 0x44 || h[i + 1] != 0x89 || h[i + 2] != 0x88) continue;
        u64 bits = 0;
        for (int k = 0; k < 8; k++) bits = (bits << 8) | h[i + 3 + k];
        double ms;
        memcpy(&ms, &bits, sizeof(ms));
        return ms > 0 && ms < 1e9 ? (u32)(ms / 1000) : 0;
    }
    return 0;
}

const char *baseName(const char *name) {
    const char *slash = strrchr(name, '/');
    return slash ? slash + 1 : name;
}

// Keeps the newest LIST_MAX recordings.
void addFile(const char *folder, const char *file) {
    size_t len = strlen(file);
    char full[sizeof(Item::name)];
    if (len < 5 || strcmp(file + len - 4, ".mkv")) return;
    if (snprintf(full, sizeof(full), "%s%s", folder, file) >= (int)sizeof(full)) return;
    const u64 stamp = nx_stamp(file);
    int at = 0;
    while (at < g_count && nx_stamp(g_items[at].name) > stamp) at++;
    if (at >= LIST_MAX) return;
    if (g_count < LIST_MAX) g_count++;
    memmove(&g_items[at + 1], &g_items[at], (g_count - 1 - at) * sizeof(Item));
    strcpy(g_items[at].name, full);
}

void scanFiles() {
    g_count = 0;
    tsl::hlp::doWithSDCardHandle([] {
        DIR *d = opendir(VIDEO_DIR);
        if (!d) return;
        while (dirent *e = readdir(d)) {
            if (strlen(e->d_name) != 7 || e->d_name[4] != '-') { addFile("", e->d_name); continue; }
            char sub[96], folder[12];                       // a month folder, "2026-12"
            snprintf(sub, sizeof(sub), VIDEO_DIR "/%.7s", e->d_name);
            snprintf(folder, sizeof(folder), "%.7s/", e->d_name);
            if (DIR *m = opendir(sub)) {
                while (dirent *f = readdir(m)) addFile(folder, f->d_name);
                closedir(m);
            }
        }
        closedir(d);
        for (int i = 0; i < g_count; i++) {
            char path[256];
            snprintf(path, sizeof(path), VIDEO_DIR "/%s", g_items[i].name);
            struct stat st;
            g_items[i].size = stat(path, &st) == 0 ? st.st_size : 0;
            g_items[i].seconds = mkvSeconds(path);
            g_items[i].locked = nx_locked(nx_base(g_items[i].name));
        }
    });
    g_sel = std::max(0, std::min(g_sel, g_count - 1));
    g_top = std::max(0, std::min(g_top, g_count - LIST_SHOWN));
}

void deleteSelected() {
    if (g_sel < 0 || g_sel >= g_count || g_items[g_sel].locked) return;
    refresh();                                       // never delete the file being written
    if (strcmp(nx_base(g_items[g_sel].name), g_current) == 0) return;
    char path[256];
    snprintf(path, sizeof(path), VIDEO_DIR "/%s", g_items[g_sel].name);
    tsl::hlp::doWithSDCardHandle([&] { remove(path); });
    scanFiles();
    refresh();
}

void writeText(const char *path, const char *text) {
    tsl::hlp::doWithSDCardHandle([&] {
        for (int i = 0; i < 10; i++) {          // busy while the recorder reads it
            if (FILE *f = fopen(path, "w")) {
                fputs(text, f);
                fclose(f);
                break;
            }
            svcSleepThread(5000000);
        }
    });
}

void writeNumber(const char *path, u32 v) {
    char text[16];
    snprintf(text, sizeof(text), "%u\n", v);
    writeText(path, text);
}

// Reads a settings file into "buf" (NXSET_MAX bytes). -1 if unreadable or too big, 0 if absent.
int readSettingsFile(const char *path, char *buf, size_t *len) {
    *len = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return errno == ENOENT ? 0 : -1;
    *len = fread(buf, 1, NXSET_MAX, f);
    const bool ok = !ferror(f) && *len < NXSET_MAX;
    fclose(f);
    return ok ? 1 : -1;
}

bool writeWhole(const char *path, const char *data, size_t len) {
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    const bool ok = fwrite(data, 1, len, f) == len && fflush(f) == 0;
    return fclose(f) == 0 && ok;
}

// Changes only our lines. The new file gets its name only after it was read back complete.
bool editSettingsFile(const char *path, const char *backup, bool required, int fps60, int high) {
    char *old = (char *)malloc(NXSET_MAX), *out = (char *)malloc(NXSET_MAX), *check = (char *)malloc(NXSET_MAX);
    bool ok = false;
    size_t len = 0, outLen = 0, got = 0;
    char tmp[96];
    snprintf(tmp, sizeof(tmp), "%s.nxtmp", path);
    do {
        if (!old || !out || !check) break;
        const int there = readSettingsFile(path, old, &len);
        if (there < 0) break;
        if (!there && !required) { ok = true; break; }
        if (!nxset_edit(old, len, fps60, high, out, NXSET_MAX - 1, &outLen)) break;
        if (outLen == len && !memcmp(out, old, len)) { ok = true; break; }
        struct stat st;
        if (there && stat(backup, &st) != 0 && !writeWhole(backup, old, len)) break;   // the original, kept once
        if (!writeWhole(tmp, out, outLen) || readSettingsFile(tmp, check, &got) != 1 ||
            got != outLen || memcmp(check, out, got)) break;
        if (there && remove(path) != 0) break;
        ok = rename(tmp, path) == 0;
    } while (false);
    remove(tmp);
    free(old);
    free(out);
    free(check);
    return ok;
}

void setVideo(int fps60, int high) {
    bool ok = false;
    tsl::hlp::doWithSDCardHandle([&] {
        mkdir("sdmc:/config", 0777);
        mkdir("sdmc:/config/nxrec", 0777);
        mkdir("sdmc:/atmosphere/config", 0777);
        ok = editSettingsFile(NXSET_PATH, "sdmc:/config/nxrec/system_settings.ini.bak", true, fps60, high) &&
             editSettingsFile(NXSET_PATH_CFW, "sdmc:/config/nxrec/cfw_system_settings.ini.bak", false, fps60, high);
    });
    g_videoFailed = !ok;
    if (ok) {
        g_fps60 = fps60;
        g_highRate = high;
        g_videoChanged = true;
    }
}

void loadVideo() {                                   // call with the SD card open
    char *buf = (char *)malloc(NXSET_MAX);
    size_t len = 0;
    if (buf && readSettingsFile(NXSET_PATH, buf, &len) == 1) nxset_read(buf, len, &g_fps60, &g_highRate);
    free(buf);
}

void saveKeys() {
    char text[16];
    snprintf(text, sizeof(text), "%d %d\n", g_rec, g_pauseKey);
    writeText("sdmc:/config/nxrec/buttons.txt", text);
}

void writePair(const char *path, int a, int b) {
    char text[16];
    snprintf(text, sizeof(text), "%d %d\n", a, b);
    writeText(path, text);
}

// The layer is as tall as the screen at 100 %, so it cannot grow further: above that the capsule
// itself is drawn bigger inside it.
// While placing by hand the layer stays at 100 % and only the capsule is drawn smaller or
// bigger, so the instruction card keeps one size.
float scale() { return g_edit ? 1.0f : std::min(SCALES[g_size], 1.0f); }          // of the layer
float zoom()  { return g_edit ? SCALES[g_size] : std::max(SCALES[g_size], 1.0f); }  // of the drawing
s32 zoomed(float v) { return (s32)(v * zoom() + 0.5f); }
s32 capH() { return zoomed(g_shape == SHAPE_TIME ? 52 : 72); }       // its width follows the text
bool sdFull() { return g_freeBytes >= 0 && g_freeBytes < ((s64)MIN_FREE[g_minFree] << 20); }

void preset() {
    s32 w = g_capW * scale(), h = capH() * scale();
    if (g_pos == 0) { g_x = (1280 - w) / 2; g_y = 10; }
    if (g_pos == 1) { g_x = (1280 - w) / 2; g_y = 720 - h - 10; }
    if (g_pos == 2) { g_x = 10;             g_y = (720 - h) / 2; }
    if (g_pos == 3) { g_x = 1280 - w - 10;  g_y = (720 - h) / 2; }
}

void applyVisibility() {
    bool want = g_vis && !g_menu && !g_edit;
    if (want != g_inRec && tsl::gfx::Renderer::setInRecording(want)) g_inRec = want;
}

// The panel sits on the left edge; the capsule uses the saved size and position.
// The layer is as tall as the screen, so it is kept on screen and the capsule is
// moved inside the framebuffer instead.
void place() {
    applyVisibility();
    float s = g_menu ? 1.0f : scale();
    if (s != g_layerScale) {
        // Back to the corner first: growing a layer where the capsule was would
        // push it off the screen, and the system then keeps the small size.
        tsl::gfx::Renderer::moveTo(0, 0);
        tsl::gfx::Renderer::resize(FB_W * 1.5f * s, FB_H * 1.5f * s);
        g_layerScale = s;
    }
    if (g_menu) {
        tsl::gfx::Renderer::moveTo(0, 0);
        return;
    }
    g_x = std::max<s32>(0, std::min<s32>(g_x, 1280 - g_capW * s));
    g_y = std::max<s32>(0, std::min<s32>(g_y, 720 - capH() * s));
    s32 lx = std::max<s32>(0, std::min<s32>(g_x, 1280 - FB_W * s));
    s32 ly = std::max<s32>(0, std::min<s32>(g_y, 720 - FB_H * s));
    if (g_edit && g_y + capH() * s / 2 > 360)          // room for the instructions above the capsule
        ly = std::max<s32>(0, std::min<s32>(g_y - (HINT_H + 12) * s, 720 - FB_H * s));
    g_placedW = g_capW;
    g_offX = std::min<s32>((g_x - lx) / s, FB_W - g_capW);
    g_offY = std::min<s32>((g_y - ly) / s, FB_H - capH() - 34);   // room for the SD warning
    tsl::gfx::Renderer::moveTo(lx * 1.5f, ly * 1.5f);
}

// Size and position are remembered separately for docked and handheld.
void loadPosition() {
    g_pos = 0;
    g_size = g_docked ? 3 : 5;
    int pos = 0, size = 0, x = 0, y = 0, version = 0, n = 0;
    tsl::hlp::doWithSDCardHandle([&] {
        if (FILE *f = fopen(posFile(), "r")) {
            n = fscanf(f, "%d %d %d %d %d", &pos, &size, &x, &y, &version);
            fclose(f);
        }
    });
    if (n == 4 && size >= 0 && size < 3) size *= 2;          // older files had three sizes
    if (n == 4 || (n == 5 && version == 2)) size += 2;       // ... then five, now ten
    if (n >= 4 && pos >= 0 && pos < 5 && size >= 0 && size < SIZE_LEVELS) { g_pos = pos; g_size = size; g_x = x; g_y = y; }
    preset();
}

void savePosition() {
    char text[48];
    snprintf(text, sizeof(text), "%d %d %d %d 3\n", g_pos, g_size, g_x, g_y);
    writeText(posFile(), text);
}

void loadSettings() {
    tsl::hlp::doWithSDCardHandle([] {
        auto number = [](const char *path, unsigned &v) {
            FILE *f = fopen(path, "r");
            if (!f) return false;
            bool ok = fscanf(f, "%u", &v) == 1;
            fclose(f);
            return ok;
        };
        unsigned v, m, c, r, p;
        loadVideo();
        if (number("sdmc:/config/nxrec/limit.txt", v))
            for (int i = 0; i < LIMIT_COUNT; i++) if (LIMITS[i] == v) g_limit = i;
        if (number("sdmc:/config/nxrec/split.txt", v))
            for (int i = 0; i < SPLIT_COUNT; i++) if (SPLITS[i] == v) g_split = i;
        if (number("sdmc:/config/nxrec/lang.txt", v))       g_lang = v == 1;
        if (number("sdmc:/config/nxrec/record_vis.txt", v)) g_vis = v != 0;
        if (number("sdmc:/config/nxrec/fade.txt", v))       g_fade = v != 0;
        if (number("sdmc:/config/nxrec/combo_lock.txt", v)) g_keysNeedHud = v != 0;
        if (number("sdmc:/config/nxrec/trim.txt", v))       g_trim = v != 0;
        if (number("sdmc:/config/nxrec/vibe.txt", v) && v < 4) g_vibe = v;
        if (number("sdmc:/config/nxrec/minfree.txt", v))
            for (int i = 0; i < 3; i++) if (MIN_FREE[i] == v) g_minFree = i;
        if (number("sdmc:/config/nxrec/theme.txt", v) && v < 4) g_theme = v;
        if (number("sdmc:/config/nxrec/shape.txt", v) && v < 3) g_shape = v;
        if (FILE *f = fopen("sdmc:/config/nxrec/levels.txt", "r")) {
            if (fscanf(f, "%u %u", &m, &c) == 2 && m >= 1 && m <= ALPHA_LEVELS && c >= 1 && c <= ALPHA_LEVELS) {
                g_menuLevel = m;
                g_capLevel = c;
            }
            fclose(f);
        } else if (FILE *f2 = fopen("sdmc:/config/nxrec/alpha.txt", "r")) {   // v0.4.7
            static const int MENU[] = { 10, 7, 4 }, CAP[] = { 9, 6, 2 };
            if (fscanf(f2, "%u %u", &m, &c) == 2 && m < 3 && c < 3) { g_menuLevel = MENU[m]; g_capLevel = CAP[c]; }
            fclose(f2);
        }
        if (FILE *f = fopen("sdmc:/config/nxrec/buttons.txt", "r")) {
            if (fscanf(f, "%u %u", &r, &p) == 2 && r < (unsigned)NX_KEYS && p < (unsigned)NX_KEYS) { g_rec = r; g_pauseKey = p; }
            fclose(f);
        }
    });
}

bool docked() {
    ApmPerformanceMode mode = ApmPerformanceMode_Normal;
    return R_SUCCEEDED(apmGetPerformanceMode(&mode)) && mode == ApmPerformanceMode_Boost;
}

// Placing the capsule: the game gets no input, and nothing is kept until A.
void endEdit(bool keep) {
    if (!g_edit) return;
    const float was = scale();
    g_edit = false;
    g_capW = g_capW * was / scale();       // same size on screen, in the new units
    if (keep) {
        savePosition();
        writeNumber("sdmc:/config/nxrec/shape.txt", g_shape);
        writePair("sdmc:/config/nxrec/levels.txt", g_menuLevel, g_capLevel);
    } else {
        g_x = g_before.x; g_y = g_before.y; g_pos = g_before.pos;
        g_size = g_before.size; g_shape = g_before.shape; g_capLevel = g_before.level;
        preset();
    }
    g_touched = g_blink;
    tsl::hlp::requestForeground(false);
    place();
}

void startEdit() {
    g_before = { g_x, g_y, g_pos, g_size, g_shape, g_capLevel };
    const float was = scale();
    g_edit = true;
    g_capW = g_capW * was / scale();
    g_menu = false;
    g_page = PAGE_MAIN;
    tsl::hlp::requestForeground(true);
    place();
}

void openMenu(bool open) {
    endEdit(false);
    g_touched = g_blink;
    g_menu = open;
    g_page = PAGE_MAIN;
    g_confirm = false;
    g_row = ROW_RECORD;
    if (open) loadTheme();               // the Ultrahand theme may have changed
    tsl::hlp::requestForeground(open);   // buttons stay out of the game while the menu is up
    place();
}

void clockText(char *out, size_t n, u64 s) {
    if (s >= 3600) snprintf(out, n, "%lu:%02lu:%02lu", s / 3600, s / 60 % 60, s % 60);
    else           snprintf(out, n, "%02lu:%02lu", s / 60, s % 60);
}

// Anti-aliased rounded rectangle. onClear: nothing is under it yet, so edge
// pixels are written directly to avoid a dark fringe.
void roundRect(tsl::gfx::Renderer *r, s32 x, s32 y, s32 w, s32 h, s32 rad, tsl::Color c, bool onClear = false) {
    if (rad > 0) {
        for (s32 row = 0; row < rad; row++) {
            for (s32 col = 0; col < rad; col++) {
                float dx = rad - col - 0.5f, dy = rad - row - 0.5f;
                float cover = rad + 0.5f - std::sqrt(dx * dx + dy * dy);
                if (cover <= 0) continue;
                tsl::Color p = c;
                if (cover < 1) p.a = (u8)(c.a * cover + 0.5f);
                const s32 px[2] = { x + col, x + w - 1 - col }, py[2] = { y + row, y + h - 1 - row };
                for (int i = 0; i < 4; i++) {
                    if (onClear) r->setPixel(px[i & 1], py[i >> 1], p);
                    else         r->drawRect(px[i & 1], py[i >> 1], 1, 1, p);
                }
            }
        }
    }
    auto fill = [&](s32 fx, s32 fy, s32 fw, s32 fh) {
        if (fw <= 0 || fh <= 0) return;
        if (!onClear) { r->drawRect(fx, fy, fw, fh, c); return; }
        for (s32 i = 0; i < fw; i++)
            for (s32 j = 0; j < fh; j++) r->setPixel(fx + i, fy + j, c);
    };
    fill(x + rad, y, w - 2 * rad, rad);
    fill(x, y + rad, w, h - 2 * rad);
    fill(x + rad, y + h - rad, w - 2 * rad, rad);
}

// How much of the pixel (col,row) of a rounded corner is inside, 0..1.
float corner(s32 col, s32 row, s32 rad) {
    float dx = rad - col - 0.5f, dy = rad - row - 0.5f;
    return std::max(0.0f, std::min(1.0f, rad + 0.5f - std::sqrt(dx * dx + dy * dy)));
}
// Rounded card written straight over the panel, so its transparency stays as chosen
// (blending a card on top of the panel would add up to solid).
void card(tsl::gfx::Renderer *r, s32 x, s32 y, s32 w, s32 h, s32 rad, tsl::Color c, tsl::Color under) {
    auto mix = [](u8 a, u8 b, float t) { return (u8)(a + (b - a) * t + 0.5f); };
    for (s32 j = 0; j < h; j++) {
        s32 row = std::min(j, h - 1 - j);
        for (s32 i = 0; i < w; i++) {
            s32 col = std::min(i, w - 1 - i);
            float t = col < rad && row < rad ? corner(col, row, rad) : 1.0f;
            if (t <= 0) continue;
            tsl::Color p = c;
            if (t < 1) { p.r = mix(under.r, c.r, t); p.g = mix(under.g, c.g, t);
                         p.b = mix(under.b, c.b, t); p.a = mix(under.a, c.a, t); }
            r->setPixel(x + i, y + j, p);
        }
    }
}

// Glowing frame around the selected item, as in the other overlays.
void ring(tsl::gfx::Renderer *r, s32 x, s32 y, s32 w, s32 h, s32 rad, tsl::Color c) {
    constexpr s32 T = 3;
    for (s32 j = 0; j < h; j++) {
        s32 row = std::min(j, h - 1 - j);
        for (s32 i = 0; i < w; i++) {
            s32 col = std::min(i, w - 1 - i);
            float outer = col < rad && row < rad ? corner(col, row, rad) : 1.0f, inner = 0;
            if (col >= T && row >= T)
                inner = col - T < rad - T && row - T < rad - T ? corner(col - T, row - T, rad - T) : 1.0f;
            float t = outer - inner;
            if (t <= 0) continue;
            tsl::Color p = c;
            p.a = (u8)(c.a * t + 0.5f);
            r->drawRect(x + i, y + j, 1, 1, p);
        }
    }
}

u32 g_tick = 0;                                      // for the pulsing cursor

tsl::Color glow() {
    int phase = g_tick / 6 % 16;
    int t = phase < 8 ? phase : 15 - phase;          // between the two highlight colors
    auto mix = [t](u8 a, u8 b) { return (u8)((a * (7 - t) + b * t) / 7); };
    return { mix(g_th.hl1.r, g_th.hl2.r), mix(g_th.hl1.g, g_th.hl2.g), mix(g_th.hl1.b, g_th.hl2.b), 0xF };
}

s32 textWidth(tsl::gfx::Renderer *r, const char *text, float size) {
    return r->drawString(text, false, 0, 0, size, { 0x0, 0x0, 0x0, 0x0 }).first;   // measure only
}

void textRight(tsl::gfx::Renderer *r, const char *text, s32 right, s32 y, float size, tsl::Color c) {
    r->drawString(text, false, right - textWidth(r, text, size), y, size, c);
}

void centerText(tsl::gfx::Renderer *r, const char *text, s32 center, s32 y, float size, tsl::Color c) {
    r->drawString(text, false, center - textWidth(r, text, size) / 2, y, size, c);
}

void footer(tsl::gfx::Renderer *r, const char *left, const char *right) {
    r->drawRect(15, FOOTER_Y, FB_W - 30, 1, g_th.text);
    r->drawString(left, false, 30, FOOTER_Y + 47, 24, g_th.text);
    r->drawString(right, false, 200, FOOTER_Y + 47, 24, g_th.text);
}

void toggle(tsl::gfx::Renderer *r, s32 x, s32 y, bool on) {
    roundRect(r, x, y, 56, 28, 14, on ? g_th.hl1 : g_th.line);
    roundRect(r, x + (on ? 31 : 3), y + 3, 22, 22, 11, WHITE);
}

int rowCount() { return g_page == PAGE_EXTRA ? (int)EX_ROWS : g_page == PAGE_MORE ? (int)SET_ROWS : g_page == PAGE_VIDEO ? (int)VID_ROWS : (int)MAIN_ROWS; }

struct Rect { s32 x, y, w, h; };

bool isSlider(int row) { return g_page == PAGE_MORE && (row == SET_SIZE || row == SET_MALPHA || row == SET_CALPHA); }

// Where each item of the two menu pages is, for drawing and touch.
Rect rowRect(int i) {
    if (g_page == PAGE_MORE) {
        if (i < SET_SIZE) return { CARD_X, 96 + i * 50, CARD_W, 50 };
        if (i < SET_VIS)  return { CARD_X, 246 + (i - SET_SIZE) * 66, CARD_W, 66 };
        return { CARD_X, 444 + (i - SET_VIS) * 50, CARD_W, 50 };
    }
    if (g_page == PAGE_EXTRA) return { CARD_X, 96 + i * 54, CARD_W, 54 };
    if (g_page == PAGE_VIDEO) return { CARD_X, 96 + i * 62, CARD_W, 62 };
    if (i == ROW_RECORD) return { CARD_X, 96, CARD_W, 80 };
    if (i <= ROW_CAPSULE) return { CARD_X + (i - ROW_PAUSE) * 142, 188, 132, 60 };
    if (i <= ROW_MORE) return { CARD_X, 260 + (i - ROW_LIMIT) * 56, CARD_W, 56 };
    return { CARD_X, 556, CARD_W, 60 };
}

int sliderMax(int row) { return row == SET_SIZE ? SIZE_LEVELS : ALPHA_LEVELS; }
int sliderValue(int row) { return row == SET_SIZE ? g_size + 1 : row == SET_MALPHA ? g_menuLevel : g_capLevel; }

const char *rowName(int i, const char **value) {
    *value = nullptr;
    if (g_page == PAGE_MORE) {
        switch (i) {
            case SET_THEME:  *value = THEME_NAMES[g_lang][g_theme]; return TR("Tema", "Theme");
            case SET_SHAPE:  *value = SHAPE_NAMES[g_lang][g_shape]; return TR("Bentuk kapsul", "Capsule shape");
            case SET_POS:    *value = POS_NAMES[g_lang][g_pos];     return TR("Posisi kapsul", "Capsule position");
            case SET_SIZE:   return TR("Ukuran kapsul", "Capsule size");
            case SET_MALPHA: return TR("Kepekatan menu", "Menu opacity");
            case SET_CALPHA: return TR("Kepekatan kapsul", "Capsule opacity");
            case SET_VIS:    return TR("Kapsul di rekaman", "Capsule in video");
            case SET_VIDEO:  *value = ">"; return "Video";
            case SET_EXTRA:  *value = ">"; return TR("Tambahan", "Extras");
            default:         *value = g_lang ? "English" : "Indonesia"; return TR("Bahasa", "Language");
        }
    }
    if (g_page == PAGE_EXTRA) {
        if (i == EX_FADE) return TR("Kapsul memudar", "Fade capsule");
        if (i == EX_VIBE) { *value = VIBE_NAMES[g_lang][g_vibe]; return TR("Getar", "Vibration"); }
        if (i == EX_LOCK) return TR("Kombo perlu HUD", "Keys need HUD");
        if (i == EX_TRIM) return TR("Potong awal 0,5 dtk", "Trim first 0.5 s");
        *value = FREE_NAMES[g_minFree];
        return TR("Stop jika sisa SD", "Stop when SD has");
    }
    if (g_page == PAGE_VIDEO) {
        if (i == VID_FPS) { *value = g_fps60 ? "60 fps" : "30 fps"; return "Frame rate"; }
        *value = g_highRate ? TR("Tinggi", "High") : TR("Standar", "Standard");
        return "Bitrate";
    }
    switch (i) {
        case ROW_RECORD:   return g_recording ? TR("Stop rekam", "Stop recording") : TR("Mulai rekam", "Start recording");
        case ROW_PAUSE:    return g_paused ? TR("Lanjut", "Resume") : "Pause";
        case ROW_FILES:    return TR("Rekaman", "Videos");
        case ROW_CAPSULE:  return TR("Kapsul", "Capsule");
        case ROW_LIMIT:    *value = LIMIT_NAMES[g_lang][g_limit]; return "Timer";
        case ROW_SPLIT:    *value = SPLIT_NAMES[g_lang][g_split]; return TR("Pecah file", "Split file");
        case ROW_RECKEY:   *value = TR(NX_KEY_LIST[g_rec].id, NX_KEY_LIST[g_rec].en); return TR("Tombol rekam", "Record keys");
        case ROW_PAUSEKEY: *value = TR(NX_KEY_LIST[g_pauseKey].id, NX_KEY_LIST[g_pauseKey].en); return TR("Tombol jeda", "Pause keys");
        case ROW_MORE:     *value = ">"; return TR("Lainnya", "More");
        default:           return TR("Keluar NXRec", "Exit NXRec");
    }
}

// ---- the list of choices opened with A ----
int pickCount() {
    switch (g_pick) {
        case PK_LIMIT: return LIMIT_COUNT;
        case PK_SPLIT: return SPLIT_COUNT;
        case PK_THEME: return 4;
        case PK_SHAPE: return 3;
        case PK_POS:   return 5;
        case PK_LANG:  return 2;
        case PK_VIBE:  return 4;
        case PK_FREE:  return 3;
        default:       return KEY_COUNT;
    }
}

int pickCurrent() {
    switch (g_pick) {
        case PK_LIMIT: return g_limit;
        case PK_SPLIT: return g_split;
        case PK_THEME: return g_theme;
        case PK_SHAPE: return g_shape;
        case PK_POS:   return g_pos;
        case PK_LANG:  return g_lang;
        case PK_VIBE:  return g_vibe;
        case PK_FREE:  return g_minFree;
        default:
            for (int i = 0; i < KEY_COUNT; i++)
                if (KEY_ORDER[i] == (g_pick == PK_RECKEY ? g_rec : g_pauseKey)) return i;
            return 0;
    }
}

const char *pickName(int i) {
    switch (g_pick) {
        case PK_LIMIT: return LIMIT_NAMES[g_lang][i];
        case PK_SPLIT: return SPLIT_NAMES[g_lang][i];
        case PK_THEME: return THEME_NAMES[g_lang][i];
        case PK_SHAPE: return SHAPE_NAMES[g_lang][i];
        case PK_POS:   return POS_NAMES[g_lang][i];
        case PK_LANG:  return i ? "English" : "Indonesia";
        case PK_VIBE:  return VIBE_NAMES[g_lang][i];
        case PK_FREE:  return FREE_NAMES[i];
        default:       return TR(NX_KEY_LIST[KEY_ORDER[i]].id, NX_KEY_LIST[KEY_ORDER[i]].en);
    }
}

// A warning only: the choice stays possible.
const char *pickNote(int i) {
    if (g_pick != PK_RECKEY && g_pick != PK_PAUSEKEY) return nullptr;
    const u64 mask = NX_KEY_LIST[KEY_ORDER[i]].mask;
    if (!mask || NX_KEY_LIST[KEY_ORDER[i]].hold_ms) return nullptr;
    if (mask == g_ultraCombo) return TR("bentrok: Ultrahand", "clash: Ultrahand");
    if (mask == (HidNpadButton_L | HidNpadButton_R | HidNpadButton_Left)) return TR("bentrok: menu", "clash: menu");
    if (mask == (HidNpadButton_StickL | HidNpadButton_StickR)) return TR("bentrok: keluar", "clash: exit");
    return nullptr;
}

const char *pickTitle() {
    switch (g_pick) {
        case PK_LIMIT:    return "Timer";
        case PK_SPLIT:    return TR("Pecah file", "Split file");
        case PK_RECKEY:   return TR("Tombol rekam", "Record keys");
        case PK_PAUSEKEY: return TR("Tombol jeda", "Pause keys");
        case PK_THEME:    return TR("Tema", "Theme");
        case PK_SHAPE:    return TR("Bentuk kapsul", "Capsule shape");
        case PK_LANG:     return TR("Bahasa", "Language");
        case PK_VIBE:     return TR("Getar", "Vibration");
        case PK_FREE:     return TR("Batas sisa SD", "SD space kept free");
        default:          return TR("Posisi kapsul", "Capsule position");
    }
}

void pickSelect(int i) {
    g_pickSel = std::max(0, std::min(i, pickCount() - 1));
    if (g_pickSel < g_pickTop) g_pickTop = g_pickSel;
    if (g_pickSel >= g_pickTop + PICK_SHOWN) g_pickTop = g_pickSel - PICK_SHOWN + 1;
}

void openPick(int what) {
    g_pick = what;
    g_pickFrom = g_page;
    g_page = PAGE_PICK;
    g_pickTop = 0;
    pickSelect(pickCurrent());
}

int partnerKey(int key) {
    for (const auto &pair : KEY_PAIRS) {
        if (pair[0] == key) return pair[1];
        if (pair[1] == key) return pair[0];
    }
    return -1;
}

void applyPick() {
    const int i = g_pickSel;
    switch (g_pick) {
        case PK_LIMIT: g_limit = i; writeNumber("sdmc:/config/nxrec/limit.txt", LIMITS[i]); break;
        case PK_SPLIT: g_split = i; writeNumber("sdmc:/config/nxrec/split.txt", SPLITS[i]); break;
        case PK_THEME: g_theme = i; writeNumber("sdmc:/config/nxrec/theme.txt", i); loadTheme(); break;
        case PK_SHAPE: g_shape = i; writeNumber("sdmc:/config/nxrec/shape.txt", i); preset(); break;
        case PK_POS:
            if (i == 4) { startEdit(); return; }       // place it by hand
            g_pos = i; preset(); savePosition(); break;
        case PK_VIBE:  g_vibe = i; writeNumber("sdmc:/config/nxrec/vibe.txt", i); break;
        case PK_FREE:  g_minFree = i; writeNumber("sdmc:/config/nxrec/minfree.txt", MIN_FREE[i]); break;
        case PK_LANG:  g_lang = i; writeNumber("sdmc:/config/nxrec/lang.txt", g_lang); break;
        case PK_RECKEY: {
            const int old = g_rec, key = KEY_ORDER[i];
            g_rec = key;
            if (partnerKey(key) >= 0) g_pauseKey = partnerKey(key);
            else if (key == g_pauseKey && key != NX_KEY_OFF) g_pauseKey = old;   // they must differ
            saveKeys();
            break;
        }
        case PK_PAUSEKEY: {
            const int old = g_pauseKey, key = KEY_ORDER[i];
            g_pauseKey = key;
            if (key == g_rec && key != NX_KEY_OFF) g_rec = old;
            saveKeys();
            break;
        }
    }
    g_page = g_pickFrom;
}

void drawPick(tsl::gfx::Renderer *r) {
    r->drawString(pickTitle(), false, 22, 56, 32, g_th.text);
    const tsl::Color panel = panelColor(), face = cardColor();
    const int shown = std::min<int>(PICK_SHOWN, pickCount());
    card(r, CARD_X, PICK_Y, CARD_W, shown * PICK_STEP, 16, face, panel);
    for (int k = 0; k < shown; k++) {
        const int i = g_pickTop + k;
        const s32 y = PICK_Y + k * PICK_STEP;
        if (k) r->drawRect(CARD_X + 16, y, CARD_W - 32, 1, g_th.line);
        r->drawString(pickName(i), false, CARD_X + 18, y + 37, 24, g_th.text);
        if (const char *note = pickNote(i)) textRight(r, note, CARD_X + CARD_W - 58, y + 36, 16, WARN);
        const s32 cx = CARD_X + CARD_W - 44, cy = y + 16;
        if (i == pickCurrent()) {
            roundRect(r, cx, cy, 26, 26, 13, g_th.hl1);
            roundRect(r, cx + 8, cy + 8, 10, 10, 5, WHITE);
        } else {
            roundRect(r, cx, cy, 26, 26, 13, g_th.sub);
            roundRect(r, cx + 3, cy + 3, 20, 20, 10, g_th.card);
        }
        if (i == g_pickSel) ring(r, CARD_X, y, CARD_W, PICK_STEP, 16, glow());
    }
    if (pickCount() > shown) {                        // scroll position
        const s32 track = shown * PICK_STEP, h = track * shown / pickCount();
        r->drawRect(FB_W - 9, PICK_Y + (track - h) * g_pickTop / (pickCount() - shown), 4, h, g_th.sub);
    }
    footer(r, TR("\uE0E1  Batal", "\uE0E1  Back"), TR("\uE0E0  Pilih", "\uE0E0  Select"));
}

// What the two video settings cost, below them.
void drawVideoNotes(tsl::gfx::Renderer *r) {
    const char *const id[] = { "60 fps masih eksperimen: game berat", "bisa melambat.", "",
                               "Bitrate tinggi lebih tajam, file", "sekitar 1,5x lebih besar.", "",
                               "Klip tombol Capture ikut berubah.", "Game 30 fps tidak jadi lebih mulus." };
    const char *const en[] = { "60 fps is experimental: heavy games", "may slow down.", "",
                               "High bit rate is sharper, files are", "about 1.5x bigger.", "",
                               "Capture button clips change too.", "30 fps games do not get smoother." };
    s32 y = 258;
    for (int i = 0; i < 8; i++, y += 27)
        r->drawString(TR(id[i], en[i]), false, 26, y, 20, g_th.sub);
    if (g_videoFailed)
        r->drawString(TR("Gagal menyimpan setelan!", "Could not save the setting!"), false, 26, y + 24, 22, WARN);
    else
        r->drawString(TR("Berlaku setelah Switch di-reboot.", "Applies after a reboot."), false, 26, y + 24, 22,
                      g_videoChanged ? WARN : g_th.text);
}

void drawMenu(tsl::gfx::Renderer *r) {
    char line[48];
    const bool more = g_page == PAGE_MORE;
    const bool video = g_page == PAGE_VIDEO, extra = g_page == PAGE_EXTRA, root = !more && !video && !extra;
    r->drawString(extra ? TR("Tambahan", "Extras") : video ? "Video" : more ? TR("Lainnya", "More") : "NXRec", false, 22, 52, 36, g_th.text);
    r->drawString("v0.7.0  -  MZee", false, 22, 80, 18, g_th.sub);
    if (root && g_freeBytes >= 0) {
        bool full = sdFull();
        if (full) snprintf(line, sizeof(line), "%s", TR("SD penuh!", "SD full!"));
        else      snprintf(line, sizeof(line), "SD %.1f GB", g_freeBytes / 1073741824.0);
        textRight(r, line, FB_W - 24, 50, 20, full ? WARN : g_th.sub);
    }
    // the shared cards behind the rows
    const tsl::Color panel = panelColor(), face = cardColor();
    if (video)      card(r, CARD_X, 96, CARD_W, VID_ROWS * 62, 16, face, panel);
    else if (extra) card(r, CARD_X, 96, CARD_W, EX_ROWS * 54, 16, face, panel);
    else if (more)  card(r, CARD_X, 96, CARD_W, 3 * 50 + 3 * 66 + 4 * 50, 16, face, panel);
    else      card(r, CARD_X, 260, CARD_W, 5 * 56, 16, face, panel);

    for (int i = 0; i < rowCount(); i++) {
        const Rect b = rowRect(i);
        const char *value;
        const char *name = rowName(i, &value);
        bool selected = i == g_row;
        if (root && i == ROW_RECORD) {
            card(r, b.x, b.y, b.w, b.h, 22, RED, panel);
            s32 w = textWidth(r, name, 28);
            s32 sx = b.x + (b.w - w - 40) / 2;
            if (g_recording) roundRect(r, sx + 2, b.y + 30, 20, 20, 4, WHITE);
            else             roundRect(r, sx, b.y + 28, 24, 24, 12, WHITE);
            r->drawString(name, false, sx + 40, b.y + 50, 28, WHITE);
        } else if (root && (i <= ROW_CAPSULE || i == ROW_QUIT)) {
            card(r, b.x, b.y, b.w, b.h, 16, face, panel);
            centerText(r, name, b.x + b.w / 2, b.y + b.h / 2 + 8, 23, i == ROW_PAUSE && !g_recording ? g_th.sub : g_th.text);
        } else {
            if (i != (root ? (int)ROW_LIMIT : 0)) r->drawRect(b.x + 16, b.y, b.w - 32, 1, g_th.line);
            if (isSlider(i)) {
                const s32 left = b.x + 24, width = b.w - 48, top = b.y + 48;
                const s32 at = width * (sliderValue(i) - 1) / (sliderMax(i) - 1);
                r->drawString(name, false, b.x + 18, b.y + 28, 22, g_th.text);
                snprintf(line, sizeof(line), "%d", sliderValue(i));
                textRight(r, line, b.x + b.w - 18, b.y + 28, 22, g_th.value);
                roundRect(r, left, top, width, 6, 3, g_th.line);
                if (at > 6) roundRect(r, left, top, at, 6, 3, g_th.hl1);
                roundRect(r, left + at - 12, top - 9, 24, 24, 12, g_th.hl1);
                roundRect(r, left + at - 8, top - 5, 16, 16, 8, WHITE);
            } else {
                r->drawString(name, false, b.x + 18, b.y + b.h / 2 + 8, 23, g_th.text);
                if ((more && i == SET_VIS) || (extra && (i == EX_FADE || i == EX_LOCK || i == EX_TRIM)))
                    toggle(r, b.x + b.w - 74, b.y + b.h / 2 - 14, !extra ? g_vis : i == EX_FADE ? g_fade : i == EX_LOCK ? g_keysNeedHud : g_trim);
                else if (value)
                    textRight(r, value, b.x + b.w - 18, b.y + b.h / 2 + 8, 21, g_th.value);
            }
        }
        if (selected) ring(r, b.x, b.y, b.w, b.h, i == ROW_RECORD && root ? 22 : 16, glow());
    }
    if (video) drawVideoNotes(r);
    if (extra) {
        const char *const id[] = { "Memudar 3 detik setelah disentuh", "saat merekam. Timer tetap jelas.", "Getar: mulai, jeda, dan berhenti.",
                                   "Kombo perlu HUD: tombol rekam hanya", "jalan saat kapsul tampil.",
                                   "Potong awal: hanya saat kapsul ikut", "terekam, agar REC tidak terlihat." };
        const char *const en[] = { "Fades 3 seconds after a touch while", "recording. The timer stays clear.", "Vibration: start, pause and stop.",
                                   "Keys need HUD: record keys only work", "while the capsule is shown.",
                                   "Trim: only when the capsule is recorded,", "so that REC is not seen." };
        for (int i = 0; i < 7; i++)
            r->drawString(TR(id[i], en[i]), false, 26, 396 + i * 27, 20, g_th.sub);
    }
    footer(r, "\uE0E1  Back", "\uE0E0  OK");
}

// ---- recording list ----
void niceName(char *out, size_t n, const char *name) {
    NxName f;
    if (nx_parse_name(name, &f))
        snprintf(out, n, "%02d/%02d  %02d:%02d:%02d", f.day, f.month, f.hour, f.min, f.sec);
    else
        snprintf(out, n, "%.24s", nx_base(name));
}

void drawList(tsl::gfx::Renderer *r) {
    char line[160], text[48];
    snprintf(line, sizeof(line), "%d %s", g_count, TR("rekaman", "videos"));
    r->drawString(TR("Rekaman", "Recordings"), false, 20, 52, 36, g_th.text);
    r->drawString(line, false, 20, 84, 19, g_th.sub);
    if (!g_count) r->drawString(TR("Belum ada rekaman", "No recordings yet"), false, 28, LIST_Y + 40, 24, g_th.sub);
    for (int i = 0; i < LIST_SHOWN && g_top + i < g_count; i++) {
        const Item &it = g_items[g_top + i];
        s32 y = LIST_Y + i * LIST_STEP;
        if (g_top + i == g_sel) ring(r, 12, y, FB_W - 24, LIST_H, 12, glow());
        else                    r->drawRect(20, y + LIST_H - 1, FB_W - 40, 1, g_th.line);
        niceName(text, sizeof(text), it.name);
        r->drawString(text, false, 28, y + 30, 26, g_th.text);
        if (it.locked) textRight(r, TR("terkunci", "locked"), FB_W - 30, y + 28, 18, WARN);
        if (strcmp(nx_base(it.name), g_current) == 0) {
            snprintf(line, sizeof(line), "%s", TR("sedang direkam", "recording now"));
        } else {
            char len[16];
            NxName f;
            if (it.seconds) clockText(len, sizeof(len), it.seconds);
            else            snprintf(len, sizeof(len), "--:--");
            nx_parse_name(it.name, &f);
            snprintf(line, sizeof(line), "%s   %.0f MB   %s", len, it.size / 1048576.0, f.title);
        }
        r->drawString(line, false, 28, y + 56, 19, g_th.sub, FB_W - 70);
    }
    if (g_confirm) {
        roundRect(r, 40, 270, FB_W - 80, 130, 14, g_th.card);
        r->drawString(TR("Hapus rekaman ini?", "Delete this video?"), false, 62, 320, 26, g_th.text);
        niceName(text, sizeof(text), g_items[g_sel].name);
        r->drawString(text, false, 62, 366, 22, g_th.sub);
        footer(r, TR("\uE0E1  Batal", "\uE0E1  Cancel"), TR("\uE0E0  Hapus", "\uE0E0  Delete"));
    } else {
        footer(r, "\uE0E1  Back", TR("\uE0E2  Hapus", "\uE0E2  Delete"));
    }
}
}  // namespace

class HudElement : public tsl::elm::Element {
public:
    void draw(tsl::gfx::Renderer *r) override {
        r->fillScreen({ 0x0, 0x0, 0x0, 0x0 });

        if (g_menu) {
            g_tick++;
            card(r, 0, 0, FB_W, FB_H, 0, panelColor(), panelColor());
            if (g_page == PAGE_LIST)      drawList(r);
            else if (g_page == PAGE_PICK) drawPick(r);
            else                          drawMenu(r);
            return;
        }

        drawCapsule(r);
    }

    // Big round (or square) buttons; the width is measured with every digit as 0 so it does not jitter.
    void drawCapsule(tsl::gfx::Renderer *r) {
        char line[64];
        const bool rec = g_recording || g_starting, mini = g_shape == SHAPE_TIME, box = g_shape == SHAPE_BOX;
        u64 s = !g_recording ? 0 : g_paused ? g_elapsed : ((g_start && g_now >= g_start) ? g_now - g_start : 0);
        float size = 28;                             // before zooming
        if (rec) {
            char now[16], end[16];
            clockText(now, sizeof(now), s);
            u32 limit = g_recording ? g_activeLimit : LIMITS[g_limit];
            if (limit && !mini) {
                clockText(end, sizeof(end), limit);
                snprintf(line, sizeof(line), "%s / %s", now, end);
            } else {
                snprintf(line, sizeof(line), "%s", now);
            }
            size = mini ? 30 : (limit >= 3600 || s >= 3600) ? 30 : 36;
        } else {
            snprintf(line, sizeof(line), "%s", LIMITS[g_limit] && !mini ? LIMIT_NAMES[g_lang][g_limit] : "REC");
            if (!LIMITS[g_limit] || mini) size = mini ? 30 : 36;
        }
        char shape[64];
        snprintf(shape, sizeof(shape), "%s", line);
        if (rec)
            for (char *p = shape; *p; p++) if (*p >= '0' && *p <= '9') *p = '0';
        const auto z = [](float v) { return zoomed(v); };
        const float px = size * zoom();
        const s32 textW = textWidth(r, shape, px), h = capH();
        // Idle: the same gap (18) between the button and the text as between the text and the end.
        g_capW = std::min<s32>(textW + z(mini ? 60 : rec ? 190 : 102), FB_W);

        const s32 x = std::min<s32>(g_offX, FB_W - g_capW), y = g_offY;
        const s32 round = z(box ? 10 : mini ? 16 : 36), button = z(box ? 10 : 30);
        const s32 middle = y + h / 2 + (s32)(px * 0.36f);        // baseline that centers the text
        const bool blinkOn = (g_blink / 30) % 2 == 0;
        // While recording and left alone the capsule fades; the timer stays clear.
        const bool dimmed = g_fade && !g_edit && g_recording && !g_paused && g_blink - g_touched > 180;
        const auto soft = [dimmed](tsl::Color c) { if (dimmed) c.a = 4; return c; };
        const tsl::Color timer = g_paused ? WARN : dimmed ? WHITE : g_th.text;
        const auto time = [&](s32 tx) {
            if (dimmed) r->drawString(line, false, tx + 2, middle + 2, px, { 0x0, 0x0, 0x0, 0xC });
            r->drawString(line, false, tx, middle, px, timer);
        };
        roundRect(r, x, y, g_capW, h, round, faded(g_th.bg, dimmed ? 0 : g_capLevel), true);
        if (mini) {
            if (!rec || g_paused || blinkOn) roundRect(r, x + z(16), y + z(19), z(14), z(14), z(7), (g_paused ? WARN : RED));
            if (!g_paused || blinkOn) time(x + z(40));
        } else if (rec) {
            const tsl::Color second = g_theme == 3 ? g_th.sub : g_th.card;
            roundRect(r, x + z(6), y + z(6), z(60), z(60), button, soft(RED));           // stop
            roundRect(r, x + z(25), y + z(25), z(22), z(22), z(5), soft(WHITE));
            roundRect(r, x + z(72), y + z(6), z(60), z(60), button, soft(second));
            if (g_paused) {                                                  // play triangle
                for (s32 i = 0; i < z(24); i++) {
                    const s32 half = z(13) * (z(24) - i) / z(24);
                    r->drawRect(x + z(93) + i, y + z(36) - half, 1, half * 2, soft(WHITE));
                }
            } else {
                roundRect(r, x + z(90), y + z(23), z(8), z(26), z(3), soft(WHITE));
                roundRect(r, x + z(106), y + z(23), z(8), z(26), z(3), soft(WHITE));
            }
            if (g_paused || blinkOn)                                         // red light, steady while paused
                roundRect(r, x + z(146), y + z(30), z(12), z(12), z(6), (g_paused ? WARN : RED));
            if (!g_paused || blinkOn) time(x + z(168));                      // blinks while paused
        } else {
            roundRect(r, x + z(6), y + z(6), z(60), z(60), button, WHITE);
            roundRect(r, x + z(14), y + z(14), z(44), z(44), z(box ? 7 : 22), RED);
            r->drawString(line, false, x + z(84), middle, px, g_th.text);
        }
        if (g_edit) {
            drawHint(r, x, y, h);
        } else if (sdFull()) {
            const char *warn = TR("SD penuh, tidak bisa merekam", "SD full, cannot record");
            s32 w = textWidth(r, warn, 20);
            s32 wx = std::max<s32>(0, std::min<s32>(x + 8, FB_W - w - 12));
            roundRect(r, wx, y + h + 4, w + 12, 28, 8, { 0x0, 0x0, 0x0, 0xC }, true);
            r->drawString(warn, false, wx + 6, y + h + 25, 20, WARN);
        }
    }
    void drawHint(tsl::gfx::Renderer *r, s32 capX, s32 capY, s32 h) {
        const bool above = g_y + capH() * scale() / 2 > 360;
        const s32 x = std::max<s32>(0, std::min<s32>(capX + g_capW / 2 - HINT_W / 2, FB_W - HINT_W));
        const s32 y = above ? capY - HINT_H - 10 : capY + h + 10;
        roundRect(r, x, y, HINT_W, HINT_H, 16, { 0x1, 0x1, 0x2, 0xE }, true);
        char size[48], level[48];
        snprintf(size, sizeof(size), "\uE0E4 \uE0E5  %s %d", TR("Ukuran", "Size"), g_size + 1);
        snprintf(level, sizeof(level), "\uE0E6 \uE0E7  %s %d", TR("Kepekatan", "Opacity"), g_capLevel);
        const char *const text[] = { TR("Analog / sentuh: geser", "Stick / touch: move"), size, level,
                                     TR("\uE0E3  Ganti bentuk", "\uE0E3  Change shape"),
                                     TR("\uE0E0  Simpan     \uE0E1  Batal", "\uE0E0  Save     \uE0E1  Cancel") };
        for (int i = 0; i < 5; i++) r->drawString(text[i], false, x + 16, y + 31 + i * 32, 21, WHITE);
    }
    void layout(u16, u16, u16, u16) override {}
};

class HudGui : public tsl::Gui {
    u32  m_frame = 0, m_fast = 0;
    bool m_down = false, m_ours = false, m_drag = false, m_combo = false;
    s32  m_startX = 0, m_startY = 0, m_lastX = 0, m_lastY = 0, m_baseX = 0, m_baseY = 0, m_baseTop = 0;
    int  m_slider = -1;                  // slider row being dragged
    u64  m_shown[8] = {};                // what the capsule picture was drawn from
    u32  m_force = 60;                   // frames to draw regardless (start, shown again)

    void choose() {
        const bool vibe = g_pick == PK_VIBE;
        applyPick();
        if (vibe && g_vibe) send("BUZZ");
    }

    void send(const char *cmd) {
        writeText("sdmc:/config/nxrec/cmd.txt", cmd);
        m_fast = 180;                          // poll quickly until the state changes
    }
    void command() {
        if (g_recording || g_starting) {
            send("STOP");
            g_starting = 0;
        } else {
            send("START");
            if (!sdFull()) g_starting = 240;
        }
    }
    void pause() { if (g_recording) send(g_paused ? "RESUME" : "PAUSE"); }

    void setSlider(int row, int v) {
        v = std::max(1, std::min(v, sliderMax(row)));
        if (v == sliderValue(row)) return;
        if (row == SET_SIZE)        { g_size = v - 1; preset(); }
        else if (row == SET_MALPHA) g_menuLevel = v;
        else                        g_capLevel = v;
    }
    void saveSlider(int row) {       // once, not on every step of a drag
        if (row == SET_SIZE) savePosition();
        else                 writePair("sdmc:/config/nxrec/levels.txt", g_menuLevel, g_capLevel);
    }
    void sliderTouch(int row, s32 x) {
        const Rect b = rowRect(row);
        const s32 width = b.w - 48, steps = sliderMax(row) - 1;
        setSlider(row, 1 + ((x - b.x - 24) * steps + width / 2) / width);
    }

    void leaveMore() {
        g_page = PAGE_MAIN;
        g_row = ROW_MORE;
    }

    // Same as the other overlays: B on the first page returns to the Ultrahand menu.
    // The recorder is a separate sysmodule, so a running recording continues.
    void back() {
        if (g_page == PAGE_PICK)      g_page = g_pickFrom;
        else if (g_page == PAGE_LIST) g_page = PAGE_MAIN;
        else if (g_page == PAGE_MORE) leaveMore();
        else if (g_page == PAGE_VIDEO) { g_page = PAGE_MORE; g_row = SET_VIDEO; }
        else if (g_page == PAGE_EXTRA) { g_page = PAGE_MORE; g_row = SET_EXTRA; }
        else {
            tsl::setNextOverlay("sdmc:/switch/.overlays/ovlmenu.ovl");
            tsl::Overlay::get()->close();
        }
    }

    void openList() {
        g_page = PAGE_LIST;
        g_confirm = false;
        g_sel = g_top = 0;
        refresh();
        scanFiles();
    }

    void select(int i) {
        if (!g_count) return;
        g_sel = std::max(0, std::min(i, g_count - 1));
        if (g_sel < g_top) g_top = g_sel;
        if (g_sel >= g_top + LIST_SHOWN) g_top = g_sel - LIST_SHOWN + 1;
    }

    void askDelete() {
        if (g_count && !g_items[g_sel].locked && strcmp(nx_base(g_items[g_sel].name), g_current)) g_confirm = true;
    }

    // A, or a tap on the row.
    void activate(int row) {
        if (g_page == PAGE_VIDEO) {                  // two values each: A switches
            if (row == VID_FPS) setVideo(!g_fps60, g_highRate);
            else                setVideo(g_fps60, !g_highRate);
            return;
        }
        if (g_page == PAGE_EXTRA) {
            if (row == EX_FADE) { g_fade = !g_fade; writeNumber("sdmc:/config/nxrec/fade.txt", g_fade); }
            else if (row == EX_TRIM) {
                g_trim = !g_trim;
                writeNumber("sdmc:/config/nxrec/trim.txt", g_trim);
            } else if (row == EX_LOCK) {
                g_keysNeedHud = !g_keysNeedHud;
                writeNumber("sdmc:/config/nxrec/combo_lock.txt", g_keysNeedHud);
            } else openPick(row == EX_VIBE ? PK_VIBE : PK_FREE);
            return;
        }
        if (g_page == PAGE_MORE) {
            if (row == SET_EXTRA) { g_page = PAGE_EXTRA; g_row = 0; return; }
            if (row == SET_VIDEO) { g_page = PAGE_VIDEO; g_row = 0; g_videoFailed = false; return; }
            if (row == SET_THEME)      openPick(PK_THEME);
            else if (row == SET_SHAPE) openPick(PK_SHAPE);
            else if (row == SET_POS)   openPick(PK_POS);
            else if (row == SET_VIS) {
                g_vis = !g_vis;
                writeNumber("sdmc:/config/nxrec/record_vis.txt", g_vis);
                applyVisibility();
            } else if (row == SET_LANG) openPick(PK_LANG);
            return;
        }
        if (row == ROW_RECORD)        { command(); openMenu(false); }
        else if (row == ROW_PAUSE)    { if (g_recording) { pause(); openMenu(false); } }
        else if (row == ROW_FILES)    openList();
        else if (row == ROW_CAPSULE)  openMenu(false);
        else if (row == ROW_LIMIT)    openPick(PK_LIMIT);
        else if (row == ROW_SPLIT)    openPick(PK_SPLIT);
        else if (row == ROW_RECKEY)   openPick(PK_RECKEY);
        else if (row == ROW_PAUSEKEY) openPick(PK_PAUSEKEY);
        else if (row == ROW_MORE)     { g_page = PAGE_MORE; g_row = 0; }
        else if (row == ROW_QUIT)     tsl::Overlay::get()->close();
    }

    void tapMenu(s32 x, s32 y) {
        if (g_page == PAGE_LIST) {
            if (g_confirm) {
                if (y >= FOOTER_Y && x >= 190) deleteSelected();
                g_confirm = false;
            } else if (y >= FOOTER_Y) {
                if (x < 190) back();
                else         askDelete();
            } else if (y >= LIST_Y) {
                int i = g_top + (y - LIST_Y) / LIST_STEP;
                if (i < g_count) g_sel = i;
            }
            return;
        }
        if (g_page == PAGE_PICK) {
            if (y >= FOOTER_Y) {
                if (x < 190) back();
                else         choose();
            } else if (y >= PICK_Y) {
                int i = g_pickTop + (y - PICK_Y) / PICK_STEP;
                if (i < pickCount() && i < g_pickTop + PICK_SHOWN) { g_pickSel = i; choose(); }
            }
            return;
        }
        if (y >= FOOTER_Y) {
            if (x >= 190) activate(g_row);
            else          back();
            return;
        }
        for (int i = 0; i < rowCount(); i++) {
            const Rect b = rowRect(i);
            if (x < b.x || x >= b.x + b.w || y < b.y || y >= b.y + b.h) continue;
            g_row = i;
            activate(i);
            return;
        }
    }

    void touch() {
        HidTouchScreenState state = {};
        if (!hidGetTouchScreenStates(&state, 1)) return;
        if (state.count > 0) {
            s32 x = state.touches[0].x, y = state.touches[0].y;
            if (!m_down) {
                m_down = true;
                m_drag = false;
                m_slider = -1;
                s32 rx = x - g_x, ry = y - g_y;
                g_touched = g_blink;
                m_ours = g_menu ? x < FB_W
                                : (rx >= 0 && rx < g_capW * scale() && ry >= 0 && ry < capH() * scale());
                m_startX = x; m_startY = y; m_baseX = g_x; m_baseY = g_y;
                m_baseTop = g_page == PAGE_PICK ? g_pickTop : g_top;
                if (g_menu && m_ours && g_page == PAGE_MORE)
                    for (int i = 0; i < rowCount(); i++) {
                        const Rect b = rowRect(i);
                        if (isSlider(i) && y >= b.y && y < b.y + b.h && x >= b.x && x < b.x + b.w) m_slider = g_row = i;
                    }
            }
            m_lastX = x; m_lastY = y;
            if (m_ours && (std::abs(x - m_startX) > 14 || std::abs(y - m_startY) > 14)) m_drag = true;
            if (m_slider >= 0) {
                sliderTouch(m_slider, x);
            } else if (m_drag && !g_menu) {
                g_x = m_baseX + x - m_startX;
                g_y = m_baseY + y - m_startY;
                place();
            } else if (m_drag && g_page == PAGE_LIST && !g_confirm) {       // swipe to scroll
                g_top = std::max(0, std::min<int>(m_baseTop + (m_startY - y) / LIST_STEP, g_count - LIST_SHOWN));
                if (g_count) g_sel = std::max(g_top, std::min(g_sel, g_top + LIST_SHOWN - 1));
            } else if (m_drag && g_page == PAGE_PICK && pickCount() > PICK_SHOWN) {
                g_pickTop = std::max(0, std::min<int>(m_baseTop + (m_startY - y) / PICK_STEP, pickCount() - PICK_SHOWN));
                g_pickSel = std::max(g_pickTop, std::min<int>(g_pickSel, g_pickTop + PICK_SHOWN - 1));
            }
            return;
        }
        if (!m_down) return;
        m_down = false;
        if (!m_ours) return;
        if (m_slider >= 0) {
            saveSlider(m_slider);
            m_slider = -1;
        } else if (m_drag) {
            if (!g_menu) {
                g_pos = 4;                      // custom position
                if (!g_edit) savePosition();
            }
        } else if (g_menu) {
            tapMenu(m_lastX, m_lastY);
        } else if (!g_edit) {
            s32 x = (m_lastX - g_x) / (scale() * zoom());
            if (g_shape == SHAPE_TIME)               openMenu(true);
            else if (x < 70)                         command();
            else if (g_recording && x < 140)         pause();
            else                                     openMenu(true);
        }
    }

    float m_moveX = 0, m_moveY = 0;
    void editInput(u64 down, u64 held, HidAnalogStickState a, HidAnalogStickState b) {
        auto axis = [](s32 v) { return std::abs(v) < 4000 ? 0.0f : v / 32767.0f; };
        float dx = (axis(a.x) + axis(b.x)) * 9, dy = -(axis(a.y) + axis(b.y)) * 9;
        if (down & HidNpadButton_Left)  dx -= 2;
        if (down & HidNpadButton_Right) dx += 2;
        if (down & HidNpadButton_Up)    dy -= 2;
        if (down & HidNpadButton_Down)  dy += 2;
        m_moveX += dx; m_moveY += dy;
        const s32 stepX = (s32)m_moveX, stepY = (s32)m_moveY;
        m_moveX -= stepX; m_moveY -= stepY;
        bool changed = false;
        if (stepX || stepY) { g_x += stepX; g_y += stepY; g_pos = 4; changed = true; }
        const int size = std::max(0, std::min<int>(g_size + !!(down & HidNpadButton_R) - !!(down & HidNpadButton_L), SIZE_LEVELS - 1));
        if (size != g_size) { g_size = size; preset(); changed = true; }
        g_capLevel = std::max(1, std::min<int>(g_capLevel + !!(down & HidNpadButton_ZR) - !!(down & HidNpadButton_ZL), ALPHA_LEVELS));
        if (down & HidNpadButton_Y) { g_shape = (g_shape + 1) % 3; preset(); changed = true; }
        if (changed) place();
        if (down & HidNpadButton_A)      endEdit(true);
        else if (down & HidNpadButton_B) endEdit(false);
    }

    void buttons(u64 down) {
        if (g_page == PAGE_LIST) {
            if (g_confirm) {
                if (down & HidNpadButton_A)      { deleteSelected(); g_confirm = false; }
                else if (down & HidNpadButton_B) g_confirm = false;
                return;
            }
            if (down & HidNpadButton_AnyUp)    select(g_sel - 1);
            if (down & HidNpadButton_AnyDown)  select(g_sel + 1);
            if (down & HidNpadButton_AnyLeft)  select(g_sel - LIST_SHOWN);
            if (down & HidNpadButton_AnyRight) select(g_sel + LIST_SHOWN);
            if (down & HidNpadButton_X)        askDelete();
            else if (down & HidNpadButton_B)   back();
            return;
        }
        if (g_page == PAGE_PICK) {
            if (down & HidNpadButton_AnyUp)    pickSelect(g_pickSel - 1);
            if (down & HidNpadButton_AnyDown)  pickSelect(g_pickSel + 1);
            if (down & HidNpadButton_AnyLeft)  pickSelect(g_pickSel - PICK_SHOWN);
            if (down & HidNpadButton_AnyRight) pickSelect(g_pickSel + PICK_SHOWN);
            if (down & HidNpadButton_A)        choose();
            else if (down & HidNpadButton_B)   back();
            return;
        }
        const bool three = g_page == PAGE_MAIN && g_row >= ROW_PAUSE && g_row <= ROW_CAPSULE;   // side by side
        if (down & HidNpadButton_AnyUp)    g_row = three ? (int)ROW_RECORD
                                               : g_page == PAGE_MAIN && g_row == ROW_LIMIT ? (int)ROW_PAUSE
                                               : (g_row + rowCount() - 1) % rowCount();
        else if (down & HidNpadButton_AnyDown) g_row = three ? (int)ROW_LIMIT : (g_row + 1) % rowCount();
        else if (down & (HidNpadButton_AnyLeft | HidNpadButton_AnyRight)) {
            const int dir = down & HidNpadButton_AnyLeft ? -1 : 1;
            if (three) g_row = ROW_PAUSE + (g_row - ROW_PAUSE + dir + 3) % 3;
            else if (isSlider(g_row)) { setSlider(g_row, sliderValue(g_row) + dir); saveSlider(g_row); }
        }
        if (down & HidNpadButton_A)        activate(g_row);
        else if (down & HidNpadButton_B)   back();
    }

public:
    tsl::elm::Element *createUI() override {
        g_docked = docked();
        loadSettings();
        loadTheme();
        loadPosition();
        markOpen(true);
        refresh();
        place();
        return new HudElement();
    }
    void update() override {
        if (m_frame % 60 == 0) {
            if (!g_menu && !g_edit) tsl::hlp::requestForeground(false);   // give input back to the game
            if (docked() != g_docked) {
                g_docked = !g_docked;
                endEdit(false);
                loadPosition();
                place();
            }
        }
        // often, so the capsule follows the record keys; free space only once a second
        if (m_frame % 10 == 0) refresh(m_frame % 60 == 0);
        if (m_fast) m_fast--;
        if (g_starting && (g_recording || --g_starting == 0)) g_starting = 0;
        m_frame++;
        if (!g_menu && g_capW != g_placedW && !m_drag) {   // the text grew or shrank
            preset();
            place();
        }
        touch();
    }
    // The menu and the placing mode are drawn every frame. The capsule alone is
    // drawn only when something on it changes, or it flashes in recordings.
    bool needsRedraw() override {
        g_blink++;
        if (g_menu || g_edit) { m_force = 2; return true; }
        const bool rec = g_recording || g_starting;
        const bool dimmed = g_fade && g_recording && !g_paused && g_blink - g_touched > 180;
        const u64 now[8] = {
            (u64)g_recording | (u64)(g_starting != 0) << 1 | (u64)g_paused << 2 | (u64)dimmed << 3 |
                (u64)sdFull() << 4 | (u64)(rec && (g_blink / 30) % 2) << 5,
            (u64)g_now, (u64)g_start, (u64)g_elapsed,
            (u64)g_activeLimit << 32 | (u64)g_limit << 16 | (u64)g_lang,
            (u64)g_shape << 32 | (u64)g_theme << 16 | (u64)g_capLevel,
            (u64)(u32)g_offX << 32 | (u32)g_offY,
            (u64)(u32)g_capW << 32 | (u32)(g_layerScale * 1000),
        };
        bool changed = false;
        for (int i = 0; i < 8; i++) { changed |= now[i] != m_shown[i]; m_shown[i] = now[i]; }
        if (m_force) { m_force--; return true; }
        return changed;
    }
    void redraw() override { m_force = 60; }
    bool handleInput(u64 down, u64 held, const HidTouchState &, HidAnalogStickState left, HidAnalogStickState right) override {
        const u64 quit = HidNpadButton_StickL | HidNpadButton_StickR;
        if ((held & quit) == quit) { endEdit(false); tsl::Overlay::get()->close(); }
        if (g_edit) {
            editInput(down, held, left, right);
            m_combo = true;                  // the menu combo waits until edit mode is left
            return true;
        }

        const u64 menuCombo = HidNpadButton_L | HidNpadButton_R | HidNpadButton_Left;
        bool combo = (held & menuCombo) == menuCombo;
        if (combo && !m_combo) openMenu(!g_menu);
        m_combo = combo;

        if (g_menu && !combo) buttons(down);
        return true;
    }
};

class HudOverlay : public tsl::Overlay {
public:
    void initServices() override { timeInitialize(); apmInitialize(); }
    void exitServices() override { markOpen(false); apmExit(); timeExit(); }
    // Shown again after being hidden with the Tesla combo: bring the menu back
    void onShow() override {
        markOpen(true);
        if (m_shown) openMenu(true);
        m_shown = true;
    }
    void onHide() override { endEdit(false); markOpen(false); }
    std::unique_ptr<tsl::Gui> loadInitialGui() override { return initially<HudGui>(); }
private:
    bool m_shown = false;
};

int main(int argc, char **argv) { return tsl::loop<HudOverlay>(argc, argv); }
