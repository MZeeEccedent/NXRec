// NXRec HUD v0.4.7 by MZee: Tesla/Ultrahand style panel, recording list, draggable capsule. Hidden from recordings unless chosen.
#define TESLA_INIT_IMPL
#include <tesla.hpp>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <dirent.h>
#include <sys/stat.h>
#include "../../common/keys.h"
#include "../../common/lang.h"

namespace {
constexpr s32 FB_W = 448, FB_H = 720;               // same size as other Tesla panels
constexpr s32 CAP_H = 72;                           // capsule; its width follows the text
constexpr s32 CARD_X = 16, CARD_W = 416;             // the menu is made of cards
constexpr s32 FOOTER_Y = 647;
constexpr s32 LIST_Y = 104, LIST_STEP = 66, LIST_H = 66, LIST_SHOWN = 8, LIST_MAX = 120;
#define VIDEO_DIR "sdmc:/videos/NXRec"

const u32   LIMITS[] = { 30, 60, 300, 600, 1800, 2700, 3600, 0 };
const char *LIMIT_NAMES[2][8] = {
    { "30 detik", "1 menit", "5 menit", "10 menit", "30 menit", "45 menit", "1 jam", "Tanpa batas" },
    { "30 sec", "1 min", "5 min", "10 min", "30 min", "45 min", "1 hour", "No limit" } };
const u32   SPLITS[] = { 0, 30, 60, 300, 600, 900, 1800 };
constexpr int SPLIT_COUNT = 7;
const char *SPLIT_NAMES[2][SPLIT_COUNT] = {
    { "Mati", "30 detik", "1 menit", "5 menit", "10 menit", "15 menit", "30 menit" },
    { "Off", "30 sec", "1 min", "5 min", "10 min", "15 min", "30 min" } };
const char *VIS_NAMES[2][3] = { { "Tidak ada", "Kapsul saja", "Semua" }, { "None", "Capsule only", "All" } };
const char *POS_NAMES[2][5] = { { "Atas", "Bawah", "Kiri", "Kanan", "Geser" }, { "Top", "Bottom", "Left", "Right", "Custom" } };
const float SCALES[] = { 0.7f, 0.85f, 1.0f };
const char *SIZE_NAMES[2][3] = { { "Kecil", "Sedang", "Besar" }, { "Small", "Medium", "Large" } };
enum { ROW_RECORD, ROW_PAUSE, ROW_FILES, ROW_CAPSULE, ROW_LIMIT, ROW_SPLIT, ROW_KEYS, ROW_MORE, ROW_QUIT, MAIN_ROWS };
enum { SET_POS, SET_SIZE, SET_MALPHA, SET_CALPHA, SET_VIS, SET_LANG, SET_ROWS };
const char *ALPHA_NAMES[2][3] = { { "Pekat", "Sedang", "Tipis" }, { "Solid", "Medium", "Thin" } };
const u8 MENU_ALPHA[] = { 15, 12, 9 }, CAP_ALPHA[] = { 14, 11, 7 };   // background only, out of 15
struct Item { char name[64]; u64 size; u32 seconds; };
Item g_items[LIST_MAX];
int  g_count = 0, g_sel = 0, g_top = 0;
s32  g_capW = 260, g_placedW = 260;
bool g_list = false, g_confirm = false, g_settings = false;

bool g_recording = false, g_paused = false, g_menu = true, g_docked = false;
u64  g_start = 0, g_now = 0;
u32  g_activeLimit = 0, g_elapsed = 0;
char g_current[48] = "-";                            // file being recorded
s64  g_freeBytes = -1;
int  g_limit = 7, g_split = 0, g_pos = 0, g_size = 1, g_row = ROW_RECORD,
     g_pair = 0, g_vis = 0;              // g_vis: NXRec in the recording: none, capsule, all
bool g_inRec = false;
int  g_malpha = 1, g_calpha = 1, g_accent = 0;    // transparency; accent is set in the gallery
int  g_starting = 0;                   // frames left to show 00:00 while the recorder starts
s32  g_x = 0, g_y = 0;                               // capsule position, 1280x720 screen
s32  g_offX = 0, g_offY = 0;                         // capsule position inside the framebuffer

const char *posFile() { return g_docked ? "sdmc:/config/nxrec/pos_dock.txt" : "sdmc:/config/nxrec/pos_hand.txt"; }

void refresh() {
    tsl::hlp::doWithSDCardHandle([] {
        if (FILE *f = fopen("sdmc:/config/nxrec/hud.txt", "r")) {
            int state = 0;
            unsigned long long ts = 0;
            unsigned limit = 0, elapsed = 0;
            char name[48] = "-";
            if (fscanf(f, "%d %llu %u %u %47s", &state, &ts, &limit, &elapsed, name) == 5) {
                strcpy(g_current, "-");
                g_recording = state != 0;
                g_paused = state == 2;
                g_start = ts;
                g_activeLimit = limit;
                g_elapsed = elapsed;
                if (g_recording) strcpy(g_current, name);
            }
            fclose(f);
        }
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

// Keeps the newest LIST_MAX recordings (file names sort by date).
void addFile(const char *folder, const char *file) {
    size_t len = strlen(file);
    char full[sizeof(Item::name)];
    if (len < 5 || strcmp(file + len - 4, ".mkv")) return;
    if (snprintf(full, sizeof(full), "%s%s", folder, file) >= (int)sizeof(full)) return;
    int at = 0;
    while (at < g_count && strcmp(baseName(g_items[at].name), file) > 0) at++;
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
            char path[96];
            snprintf(path, sizeof(path), VIDEO_DIR "/%s", g_items[i].name);
            struct stat st;
            g_items[i].size = stat(path, &st) == 0 ? st.st_size : 0;
            g_items[i].seconds = mkvSeconds(path);
        }
    });
    g_sel = std::max(0, std::min(g_sel, g_count - 1));
    g_top = std::max(0, std::min(g_top, g_count - LIST_SHOWN));
}

void deleteSelected() {
    if (g_sel < 0 || g_sel >= g_count) return;
    refresh();                                       // never delete the file being written
    if (strcmp(baseName(g_items[g_sel].name), g_current) == 0) return;
    char path[96];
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

void saveKeys() {
    char text[16];
    snprintf(text, sizeof(text), "%d %d\n", NX_PAIRS[g_pair].rec, NX_PAIRS[g_pair].pause);
    writeText("sdmc:/config/nxrec/buttons.txt", text);
}

float scale() { return SCALES[g_size]; }

void preset() {
    s32 w = g_capW * scale(), h = CAP_H * scale();
    if (g_pos == 0) { g_x = (1280 - w) / 2; g_y = 10; }
    if (g_pos == 1) { g_x = (1280 - w) / 2; g_y = 720 - h - 10; }
    if (g_pos == 2) { g_x = 10;             g_y = (720 - h) / 2; }
    if (g_pos == 3) { g_x = 1280 - w - 10;  g_y = (720 - h) / 2; }
}

void applyVisibility() {
    bool want = g_vis == 2 || (g_vis == 1 && !g_menu);
    if (want != g_inRec && tsl::gfx::Renderer::setInRecording(want)) g_inRec = want;
}

// The panel sits on the left edge; the capsule uses the saved size and position.
// The layer is as tall as the screen, so it is kept on screen and the capsule is
// moved inside the framebuffer instead.
void place() {
    applyVisibility();
    float s = g_menu ? 1.0f : scale();
    tsl::gfx::Renderer::resize(FB_W * 1.5f * s, FB_H * 1.5f * s);
    if (g_menu) {
        tsl::gfx::Renderer::moveTo(0, 0);
        return;
    }
    g_x = std::max<s32>(0, std::min<s32>(g_x, 1280 - g_capW * s));
    g_y = std::max<s32>(0, std::min<s32>(g_y, 720 - CAP_H * s));
    s32 lx = std::max<s32>(0, std::min<s32>(g_x, 1280 - FB_W * s));
    s32 ly = std::max<s32>(0, std::min<s32>(g_y, 720 - FB_H * s));
    g_placedW = g_capW;
    g_offX = std::min<s32>((g_x - lx) / s, FB_W - g_capW);
    g_offY = std::min<s32>((g_y - ly) / s, FB_H - CAP_H - 34);   // room for the SD warning
    tsl::gfx::Renderer::moveTo(lx * 1.5f, ly * 1.5f);
}

// Size and position are remembered separately for docked and handheld.
void loadPosition() {
    g_pos = 0;
    g_size = g_docked ? 0 : 1;
    int pos = 0, size = g_size, x = 0, y = 0;
    bool found = false;
    tsl::hlp::doWithSDCardHandle([&] {
        if (FILE *f = fopen(posFile(), "r")) {
            found = fscanf(f, "%d %d %d %d", &pos, &size, &x, &y) == 4;
            fclose(f);
        }
    });
    if (found && pos >= 0 && pos < 5 && size >= 0 && size < 3) { g_pos = pos; g_size = size; g_x = x; g_y = y; }
    preset();
}

void savePosition() {
    char text[48];
    snprintf(text, sizeof(text), "%d %d %d %d\n", g_pos, g_size, g_x, g_y);
    writeText(posFile(), text);
}

void loadSettings() {
    tsl::hlp::doWithSDCardHandle([] {
        unsigned v;
        if (FILE *f = fopen("sdmc:/config/nxrec/limit.txt", "r")) {
            if (fscanf(f, "%u", &v) == 1)
                for (int i = 0; i < 8; i++) if (LIMITS[i] == v) g_limit = i;
            fclose(f);
        }
        if (FILE *f = fopen("sdmc:/config/nxrec/lang.txt", "r")) {
            if (fscanf(f, "%u", &v) == 1) g_lang = v == 1;
            fclose(f);
        }
        if (FILE *f = fopen("sdmc:/config/nxrec/record_vis.txt", "r")) {
            if (fscanf(f, "%u", &v) == 1 && v < 3) g_vis = v;
            fclose(f);
        }
        unsigned m, c;
        if (FILE *f = fopen("sdmc:/config/nxrec/alpha.txt", "r")) {
            if (fscanf(f, "%u %u", &m, &c) == 2 && m < 3 && c < 3) { g_malpha = m; g_calpha = c; }
            fclose(f);
        }
        if (FILE *f = fopen("sdmc:/config/nxrec/accent.txt", "r")) {
            if (fscanf(f, "%u", &v) == 1 && v < 3) g_accent = v;
            fclose(f);
        }
        if (FILE *f = fopen("sdmc:/config/nxrec/split.txt", "r")) {
            if (fscanf(f, "%u", &v) == 1)
                for (int i = 0; i < SPLIT_COUNT; i++) if (SPLITS[i] == v) g_split = i;
            fclose(f);
        }
    });
}

// Older versions saved record and pause separately: use the pair with the same record key.
void loadKeys() {
    unsigned r = NX_REC_DEFAULT, p = NX_PAUSE_DEFAULT;
    bool found = false;
    tsl::hlp::doWithSDCardHandle([&] {
        if (FILE *f = fopen("sdmc:/config/nxrec/buttons.txt", "r")) {
            found = fscanf(f, "%u %u", &r, &p) == 2;
            fclose(f);
        }
    });
    g_pair = 0;
    if (!found) return;
    for (int i = NX_PAIR_COUNT - 1; i >= 0; i--)
        if ((unsigned)NX_PAIRS[i].rec == r) g_pair = i;
    if ((unsigned)NX_PAIRS[g_pair].rec != r || (unsigned)NX_PAIRS[g_pair].pause != p) saveKeys();
}

bool docked() {
    ApmPerformanceMode mode = ApmPerformanceMode_Normal;
    return R_SUCCEEDED(apmGetPerformanceMode(&mode)) && mode == ApmPerformanceMode_Boost;
}

void openMenu(bool open) {
    g_menu = open;
    g_list = g_confirm = g_settings = false;
    g_row = ROW_RECORD;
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

const tsl::Color WHITE{ 0xF, 0xF, 0xF, 0xF }, GREY{ 0x9, 0x9, 0xA, 0xF }, RED{ 0xF, 0x2, 0x3, 0xF },
                 WARN{ 0xF, 0xC, 0x0, 0xF }, LINE{ 0x5, 0x5, 0x6, 0xF }, VALUE{ 0xB, 0xB, 0xC, 0xF };
const tsl::Color ACCENTS[] = { { 0xE, 0x2, 0x4, 0xF }, { 0x2, 0x6, 0xE, 0xF }, { 0x1, 0x9, 0x5, 0xF } };

tsl::Color panelColor() { return { 0x1, 0x1, 0x1, MENU_ALPHA[g_malpha] }; }
tsl::Color cardColor()  { return { 0x3, 0x3, 0x4, (u8)std::min(15, MENU_ALPHA[g_malpha] + 1) }; }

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
u32 g_blink = 0;

void header(tsl::gfx::Renderer *r, const char *title, const char *sub) {
    r->drawString(title, false, 20, 52, 38, WHITE);
    r->drawString(sub, false, 20, 84, 19, GREY);
}

tsl::Color glow() {
    int phase = g_tick / 6 % 16;
    u8 t = phase < 8 ? phase : 15 - phase;           // blue <-> purple
    return { (u8)(0x3 + t), (u8)(0x9 - t / 2), 0xF, 0xF };
}

// Recording list rows: separator lines, the selected one gets the glowing frame.
void rowFrame(tsl::gfx::Renderer *r, s32 y, s32 h, bool selected) {
    if (!selected) r->drawRect(20, y + h - 1, FB_W - 40, 1, LINE);
    else           ring(r, 12, y, FB_W - 24, h, 12, glow());
}

void textRight(tsl::gfx::Renderer *r, const char *text, s32 right, s32 y, float size, tsl::Color c) {
    s32 width = r->drawString(text, false, 0, 0, size, { 0x0, 0x0, 0x0, 0x0 }).first;   // measure only
    r->drawString(text, false, right - width, y, size, c);
}

void footer(tsl::gfx::Renderer *r, const char *left, const char *right) {
    r->drawRect(15, FOOTER_Y, FB_W - 30, 1, WHITE);
    r->drawString(left, false, 30, FOOTER_Y + 47, 26, WHITE);
    r->drawString(right, false, 200, FOOTER_Y + 47, 26, WHITE);
}

int rowCount() { return g_settings ? (int)SET_ROWS : (int)MAIN_ROWS; }

struct Rect { s32 x, y, w, h; };

// Where each item of the two menu pages is, for drawing and touch.
Rect rowRect(int i) {
    if (g_settings) return { CARD_X, 104 + i * 72, CARD_W, 72 };
    if (i == ROW_RECORD) return { CARD_X, 100, CARD_W, 84 };
    if (i <= ROW_CAPSULE) return { CARD_X + (i - ROW_PAUSE) * 142, 196, 132, 64 };
    if (i <= ROW_MORE) return { CARD_X, 272 + (i - ROW_LIMIT) * 64, CARD_W, 64 };
    return { CARD_X, 540, CARD_W, 64 };
}

const char *rowName(int i, const char **value) {
    *value = nullptr;
    if (g_settings) {
        switch (i) {
            case SET_POS:      *value = POS_NAMES[g_lang][g_pos];       return TR("Posisi kapsul", "Capsule position");
            case SET_SIZE:     *value = SIZE_NAMES[g_lang][g_size];     return TR("Ukuran kapsul", "Capsule size");
            case SET_MALPHA:   *value = ALPHA_NAMES[g_lang][g_malpha];  return TR("Transparansi menu", "Menu opacity");
            case SET_CALPHA:   *value = ALPHA_NAMES[g_lang][g_calpha];  return TR("Transparansi kapsul", "Capsule opacity");
            case SET_VIS:      *value = VIS_NAMES[g_lang][g_vis];       return TR("Di rekaman", "In video");
            default:           *value = TR("Indonesia", "English");     return TR("Bahasa", "Language");
        }
    }
    switch (i) {
        case ROW_RECORD:   return g_recording ? TR("Stop rekam", "Stop recording") : TR("Mulai rekam", "Start recording");
        case ROW_PAUSE:    return g_paused ? TR("Lanjut", "Resume") : "Pause";
        case ROW_FILES:    return TR("Rekaman", "Videos");
        case ROW_CAPSULE:  return TR("Kapsul", "Capsule");
        case ROW_LIMIT:    *value = LIMIT_NAMES[g_lang][g_limit]; return "Timer";
        case ROW_SPLIT:    *value = SPLIT_NAMES[g_lang][g_split]; return TR("Pecah file", "Split file");
        case ROW_KEYS:     *value = TR(NX_PAIRS[g_pair].id, NX_PAIRS[g_pair].en); return TR("Tombol", "Keys");
        case ROW_MORE:     *value = ">"; return TR("Lainnya", "More");
        default:           return TR("Keluar NXRec", "Exit NXRec");
    }
}

void centerText(tsl::gfx::Renderer *r, const char *text, s32 center, s32 y, float size, tsl::Color c) {
    s32 width = r->drawString(text, false, 0, 0, size, { 0x0, 0x0, 0x0, 0x0 }).first;
    r->drawString(text, false, center - width / 2, y, size, c);
}

void drawMenu(tsl::gfx::Renderer *r) {
    char line[48];
    r->drawString(g_settings ? TR("Lainnya", "More") : "NXRec", false, 22, 52, 36, WHITE);
    r->drawString("v0.4.7  -  MZee", false, 22, 80, 18, GREY);
    if (!g_settings && g_freeBytes >= 0) {
        bool full = g_freeBytes < (1LL << 30);
        if (full) snprintf(line, sizeof(line), "%s", TR("SD penuh!", "SD full!"));
        else      snprintf(line, sizeof(line), "SD %.1f GB", g_freeBytes / 1073741824.0);
        s32 w = r->drawString(line, false, 0, 0, 20, { 0x0, 0x0, 0x0, 0x0 }).first;
        r->drawString(line, false, FB_W - 24 - w, 50, 20, full ? WARN : GREY);
    }
    // the shared cards behind the rows
    const tsl::Color panel = panelColor(), face = cardColor();
    if (g_settings) card(r, CARD_X, 104, CARD_W, SET_ROWS * 72, 18, face, panel);
    else            card(r, CARD_X, 272, CARD_W, 4 * 64, 18, face, panel);

    for (int i = 0; i < rowCount(); i++) {
        const Rect b = rowRect(i);
        const char *value;
        const char *name = rowName(i, &value);
        bool selected = i == g_row;
        if (!g_settings && i == ROW_RECORD) {
            card(r, b.x, b.y, b.w, b.h, 22, ACCENTS[g_accent], panel);
            s32 w = r->drawString(name, false, 0, 0, 28, { 0x0, 0x0, 0x0, 0x0 }).first;
            s32 sx = b.x + (b.w - w - 40) / 2;
            if (g_recording) roundRect(r, sx + 2, b.y + 32, 20, 20, 4, WHITE);
            else             roundRect(r, sx, b.y + 30, 24, 24, 12, WHITE);
            r->drawString(name, false, sx + 40, b.y + 52, 28, WHITE);
        } else if (!g_settings && (i <= ROW_CAPSULE || i == ROW_QUIT)) {
            card(r, b.x, b.y, b.w, b.h, 16, face, panel);
            centerText(r, name, b.x + b.w / 2, b.y + b.h / 2 + 8, 23, i == ROW_PAUSE && !g_recording ? GREY : WHITE);
        } else {
            if (i != (g_settings ? 0 : (int)ROW_LIMIT)) r->drawRect(b.x + 16, b.y, b.w - 32, 1, LINE);
            r->drawString(name, false, b.x + 18, b.y + b.h / 2 + 8, 24, WHITE);
            if (value) textRight(r, value, b.x + b.w - 18, b.y + b.h / 2 + 8, 22, VALUE);
        }
        if (selected) ring(r, b.x, b.y, b.w, b.h, i == ROW_RECORD && !g_settings ? 22 : 16, glow());
    }
    footer(r, "\uE0E1  Back", "\uE0E0  OK");
}

// "rec_20261227_080639.mkv" -> "27/12 08:06"
void niceName(char *out, size_t n, const char *name) {
    int y, mo, d, h, mi, sec;
    if (sscanf(name, "rec_%4d%2d%2d_%2d%2d%2d", &y, &mo, &d, &h, &mi, &sec) == 6)
        snprintf(out, n, "%02d/%02d  %02d:%02d:%02d", d, mo, h, mi, sec);
    else
        snprintf(out, n, "%.24s", name);
}

void drawList(tsl::gfx::Renderer *r) {
    char line[64], text[48];
    snprintf(line, sizeof(line), "%d %s", g_count, TR("rekaman", "videos"));
    header(r, TR("Rekaman", "Recordings"), line);
    if (!g_count) r->drawString(TR("Belum ada rekaman", "No recordings yet"), false, 28, LIST_Y + 40, 24, GREY);
    for (int i = 0; i < LIST_SHOWN && g_top + i < g_count; i++) {
        const Item &it = g_items[g_top + i];
        s32 y = LIST_Y + i * LIST_STEP;
        rowFrame(r, y, LIST_H, g_top + i == g_sel);
        niceName(text, sizeof(text), baseName(it.name));
        r->drawString(text, false, 28, y + 30, 26, WHITE);
        if (strcmp(baseName(it.name), g_current) == 0) {
            snprintf(line, sizeof(line), "%s", TR("sedang direkam", "recording now"));
        } else {
            char len[16];
            if (it.seconds) clockText(len, sizeof(len), it.seconds);
            else            snprintf(len, sizeof(len), "--:--");
            snprintf(line, sizeof(line), "%s   %.0f MB", len, it.size / 1048576.0);
        }
        r->drawString(line, false, 28, y + 56, 20, GREY);
    }
    if (g_confirm) {
        roundRect(r, 40, 270, FB_W - 80, 130, 14, { 0x2, 0x2, 0x3, 0xF });
        r->drawString(TR("Hapus rekaman ini?", "Delete this video?"), false, 62, 320, 26, WHITE);
        niceName(text, sizeof(text), baseName(g_items[g_sel].name));
        r->drawString(text, false, 62, 366, 22, GREY);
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
        g_blink++;

        if (g_menu) {
            g_tick++;
            card(r, 0, 0, FB_W, FB_H, 0, panelColor(), panelColor());
            if (g_list) drawList(r);
            else        drawMenu(r);
            return;
        }

        drawCapsule(r);
    }

    // Big round buttons; the width is measured with every digit as 0 so it does not jitter.
    void drawCapsule(tsl::gfx::Renderer *r) {
        char line[64];
        const bool rec = g_recording || g_starting;
        u64 s = !g_recording ? 0 : g_paused ? g_elapsed : ((g_start && g_now >= g_start) ? g_now - g_start : 0);
        float size = 28;
        if (rec) {
            char now[16], end[16];
            clockText(now, sizeof(now), s);
            u32 limit = g_recording ? g_activeLimit : LIMITS[g_limit];
            if (limit) {
                clockText(end, sizeof(end), limit);
                snprintf(line, sizeof(line), "%s / %s", now, end);
            } else {
                snprintf(line, sizeof(line), "%s", now);
            }
            size = (limit >= 3600 || s >= 3600) ? 30 : 36;
        } else {
            snprintf(line, sizeof(line), "%s", LIMITS[g_limit] ? LIMIT_NAMES[g_lang][g_limit] : "REC");
            if (!LIMITS[g_limit]) size = 36;
        }
        char shape[64];
        snprintf(shape, sizeof(shape), "%s", line);
        if (rec)
            for (char *p = shape; *p; p++) if (*p >= '0' && *p <= '9') *p = '0';
        s32 textW = r->drawString(shape, false, 0, 0, size, { 0x0, 0x0, 0x0, 0x0 }).first;
        g_capW = std::min<s32>(rec ? 168 + textW + 22 : 80 + textW + 16 + 62, FB_W);

        const s32 x = std::min<s32>(g_offX, FB_W - g_capW), y = g_offY;
        roundRect(r, x, y, g_capW, CAP_H, CAP_H / 2, { 0x1, 0x1, 0x2, CAP_ALPHA[g_calpha] }, true);
        if (rec) {
            roundRect(r, x + 6, y + 6, 60, 60, 30, RED);                 // stop
            roundRect(r, x + 25, y + 25, 22, 22, 5, WHITE);
            roundRect(r, x + 72, y + 6, 60, 60, 30, { 0x4, 0x4, 0x5, 0xF });
            if (g_paused) {                                             // play triangle
                for (s32 i = 0; i < 24; i++) r->drawRect(x + 93 + i, y + 23 + (i + 1) / 2, 1, 26 - (i + 1), WHITE);
            } else {
                roundRect(r, x + 90, y + 23, 8, 26, 3, WHITE);
                roundRect(r, x + 106, y + 23, 8, 26, 3, WHITE);
            }
            bool blinkOn = (g_blink / 30) % 2 == 0;
            if (g_paused || blinkOn)                                     // red light, steady while paused
                roundRect(r, x + 146, y + 30, 12, 12, 6, g_paused ? WARN : RED);
            if (!g_paused || blinkOn)                                    // the timer blinks while paused
                r->drawString(line, false, x + 168, y + 36 + (s32)size / 3, size, g_paused ? WARN : WHITE);
        } else {
            roundRect(r, x + 6, y + 6, 60, 60, 30, WHITE);
            roundRect(r, x + 14, y + 14, 44, 44, 22, RED);
            r->drawString(line, false, x + 80, y + 46, size, WHITE);
            textRight(r, "X", x + g_capW - 24, y + 47, 30, GREY);
        }
        if (g_freeBytes >= 0 && g_freeBytes < (1LL << 30)) {
            const char *warn = TR("SD penuh, tidak bisa merekam", "SD full, cannot record");
            s32 w = r->drawString(warn, false, 0, 0, 20, { 0x0, 0x0, 0x0, 0x0 }).first;
            s32 wx = std::max<s32>(0, std::min<s32>(x + 8, FB_W - w - 12));
            roundRect(r, wx, y + CAP_H + 4, w + 12, 28, 8, { 0x0, 0x0, 0x0, 0xC }, true);
            r->drawString(warn, false, wx + 6, y + CAP_H + 25, 20, WARN);
        }
    }
    void layout(u16, u16, u16, u16) override {}
};

class HudGui : public tsl::Gui {
    u32  m_frame = 0, m_fast = 0;
    bool m_down = false, m_ours = false, m_drag = false, m_combo = false;
    s32  m_startX = 0, m_startY = 0, m_lastX = 0, m_lastY = 0, m_baseX = 0, m_baseY = 0, m_baseTop = 0;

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
            if (g_freeBytes < 0 || g_freeBytes >= (1LL << 30)) g_starting = 240;
        }
    }
    void pause() { if (g_recording) send(g_paused ? "RESUME" : "PAUSE"); }

    void change(int row, int dir) {
        if (!g_settings) {
            if (row == ROW_LIMIT) {
                g_limit = (g_limit + dir + 8) % 8;
                writeNumber("sdmc:/config/nxrec/limit.txt", LIMITS[g_limit]);
            } else if (row == ROW_SPLIT) {
                g_split = (g_split + dir + SPLIT_COUNT) % SPLIT_COUNT;
                writeNumber("sdmc:/config/nxrec/split.txt", SPLITS[g_split]);
            } else if (row == ROW_KEYS) {
                g_pair = (g_pair + dir + NX_PAIR_COUNT) % NX_PAIR_COUNT;
                saveKeys();
            }
            return;
        }
        if (row == SET_MALPHA || row == SET_CALPHA) {
            int &v = row == SET_MALPHA ? g_malpha : g_calpha;
            v = (v + dir + 3) % 3;
            char text[16];
            snprintf(text, sizeof(text), "%d %d\n", g_malpha, g_calpha);
            writeText("sdmc:/config/nxrec/alpha.txt", text);
        } else if (row == SET_POS) {
            g_pos = (g_pos >= 4 ? 0 : (g_pos + dir + 4) % 4);
            preset();
            savePosition();
        } else if (row == SET_SIZE) {
            g_size = (g_size + dir + 3) % 3;
            preset();
            savePosition();
        } else if (row == SET_VIS) {
            g_vis = (g_vis + dir + 3) % 3;
            writeNumber("sdmc:/config/nxrec/record_vis.txt", g_vis);
            applyVisibility();
        } else if (row == SET_LANG) {
            g_lang = !g_lang;
            writeNumber("sdmc:/config/nxrec/lang.txt", g_lang);
        }
    }

    void leaveSettings() {
        g_settings = false;
        g_row = ROW_MORE;
    }

    // Same as the other overlays: B on the first page returns to the Ultrahand menu.
    // The recorder is a separate sysmodule, so a running recording continues.
    void back() {
        tsl::setNextOverlay("sdmc:/switch/.overlays/ovlmenu.ovl");
        tsl::Overlay::get()->close();
    }

    void openList() {
        g_list = true;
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
        if (g_count && strcmp(baseName(g_items[g_sel].name), g_current)) g_confirm = true;
    }

    void listTap(s32 x, s32 y) {
        if (g_confirm) {
            if (y >= FOOTER_Y && x >= 190) deleteSelected();
            g_confirm = false;
        } else if (y >= FOOTER_Y) {
            if (x < 190) g_list = false;
            else         askDelete();
        } else if (y >= LIST_Y) {
            int i = g_top + (y - LIST_Y) / LIST_STEP;
            if (i < g_count) g_sel = i;
        }
    }

    void activate(int row, int dir) {
        if (g_settings)                { change(row, dir); return; }
        if (row == ROW_RECORD)         { command(); openMenu(false); }
        else if (row == ROW_PAUSE)     { if (g_recording) { pause(); openMenu(false); } }
        else if (row == ROW_FILES)     openList();
        else if (row == ROW_CAPSULE)   openMenu(false);
        else if (row == ROW_MORE)      { g_settings = true; g_row = 0; }
        else if (row == ROW_QUIT)      tsl::Overlay::get()->close();
        else                           change(row, dir);
    }

    void touch() {
        HidTouchScreenState state = {};
        if (!hidGetTouchScreenStates(&state, 1)) return;
        if (state.count > 0) {
            s32 x = state.touches[0].x, y = state.touches[0].y;
            if (!m_down) {
                m_down = true;
                m_drag = false;
                s32 rx = x - g_x, ry = y - g_y;
                m_ours = g_menu ? x < FB_W
                                : (rx >= 0 && rx < g_capW * scale() && ry >= 0 && ry < CAP_H * scale());
                m_startX = x; m_startY = y; m_baseX = g_x; m_baseY = g_y; m_baseTop = g_top;
            }
            m_lastX = x; m_lastY = y;
            if (m_ours && (std::abs(x - m_startX) > 14 || std::abs(y - m_startY) > 14)) m_drag = true;
            if (m_drag && !g_menu) {
                g_x = m_baseX + x - m_startX;
                g_y = m_baseY + y - m_startY;
                place();
            } else if (m_drag && g_list && !g_confirm) {       // swipe to scroll
                g_top = std::max(0, std::min<int>(m_baseTop + (m_startY - y) / LIST_STEP, g_count - LIST_SHOWN));
                if (g_count) g_sel = std::max(g_top, std::min(g_sel, g_top + LIST_SHOWN - 1));
            }
            return;
        }
        if (!m_down) return;
        m_down = false;
        if (!m_ours) return;
        if (m_drag) {
            if (!g_menu) {
                g_pos = 4;                      // custom position
                savePosition();
            }
        } else if (g_menu) {
            s32 x = m_lastX, y = m_lastY;
            if (g_list) { listTap(x, y); return; }
            if (y >= FOOTER_Y) {
                if (x >= 190)          activate(g_row, 1);
                else if (g_settings)   leaveSettings();
                else                   back();
                return;
            }
            for (int i = 0; i < rowCount(); i++) {
                const Rect b = rowRect(i);
                if (x < b.x || x >= b.x + b.w || y < b.y || y >= b.y + b.h) continue;
                g_row = i;
                activate(i, 1);
                return;
            }
        } else {
            s32 x = (m_lastX - g_x) / scale();
            if (x < 70)                              command();
            else if (g_recording && x < 140)         pause();
            else if (!g_recording && !g_starting && x >= g_capW - 68) tsl::Overlay::get()->close();
            else                                openMenu(true);
        }
    }

public:
    tsl::elm::Element *createUI() override {
        g_docked = docked();
        loadSettings();
        loadKeys();
        loadPosition();
        refresh();
        place();
        return new HudElement();
    }
    void update() override {
        if (m_frame % 60 == 0) {
            if (!g_menu) tsl::hlp::requestForeground(false);   // give input back to the game
            if (docked() != g_docked) {
                g_docked = !g_docked;
                loadPosition();
                place();
            }
        }
        if (m_frame % (m_fast ? 12 : 60) == 0) refresh();
        if (m_fast) m_fast--;
        if (g_starting && (g_recording || --g_starting == 0)) g_starting = 0;
        m_frame++;
        if (!g_menu && g_capW != g_placedW && !m_drag) {   // the text grew or shrank
            preset();
            place();
        }
        touch();
    }
    bool handleInput(u64 down, u64 held, const HidTouchState &, HidAnalogStickState, HidAnalogStickState) override {
        const u64 quit = HidNpadButton_StickL | HidNpadButton_StickR;
        if ((held & quit) == quit) tsl::Overlay::get()->close();

        const u64 menuCombo = HidNpadButton_L | HidNpadButton_R | HidNpadButton_Left;
        bool combo = (held & menuCombo) == menuCombo;
        if (combo && !m_combo) openMenu(!g_menu);
        m_combo = combo;

        if (g_menu && !combo && g_list) {
            if (g_confirm) {
                if (down & HidNpadButton_A)      { deleteSelected(); g_confirm = false; }
                else if (down & HidNpadButton_B) g_confirm = false;
            } else {
                if (down & HidNpadButton_AnyUp)    select(g_sel - 1);
                if (down & HidNpadButton_AnyDown)  select(g_sel + 1);
                if (down & HidNpadButton_AnyLeft)  select(g_sel - LIST_SHOWN);
                if (down & HidNpadButton_AnyRight) select(g_sel + LIST_SHOWN);
                if (down & HidNpadButton_X)        askDelete();
                else if (down & HidNpadButton_B)   g_list = false;
            }
        } else if (g_menu && !combo) {
            const bool three = !g_settings && g_row >= ROW_PAUSE && g_row <= ROW_CAPSULE;   // side by side
            if (down & HidNpadButton_AnyUp)    g_row = three ? (int)ROW_RECORD
                                                   : !g_settings && g_row == ROW_LIMIT ? (int)ROW_PAUSE
                                                   : (g_row + rowCount() - 1) % rowCount();
            else if (down & HidNpadButton_AnyDown) g_row = three ? (int)ROW_LIMIT : (g_row + 1) % rowCount();
            else if (down & HidNpadButton_AnyLeft) {
                if (three) g_row = g_row > ROW_PAUSE ? g_row - 1 : (int)ROW_CAPSULE;
                else       change(g_row, -1);
            } else if (down & HidNpadButton_AnyRight) {
                if (three) g_row = g_row < ROW_CAPSULE ? g_row + 1 : (int)ROW_PAUSE;
                else       change(g_row, 1);
            }
            if (down & HidNpadButton_A)        activate(g_row, 1);
            else if (down & HidNpadButton_B)   { if (g_settings) leaveSettings(); else back(); }
        }
        return true;
    }
};

class HudOverlay : public tsl::Overlay {
public:
    void initServices() override { timeInitialize(); apmInitialize(); }
    void exitServices() override { apmExit(); timeExit(); }
    // Shown again after being hidden with the Tesla combo: bring the menu back
    void onShow() override {
        if (m_shown) openMenu(true);
        m_shown = true;
    }
    std::unique_ptr<tsl::Gui> loadInitialGui() override { return initially<HudGui>(); }
private:
    bool m_shown = false;
};

int main(int argc, char **argv) { return tsl::loop<HudOverlay>(argc, argv); }
