// NXRec Gallery by MZee: browse, play, delete and send recordings to a phone.
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <SDL_ttf.h>
#include <switch.h>
#include "../../common/lang.h"
#include "library.h"
#include "titles.h"
#include "player.h"
#include "mp4.h"
#include "qrcodegen.h"
#include "share.h"
#include "cut.h"
#include "photo.h"
#include "../../common/locks.h"

#define VIDEO_DIR "sdmc:/videos/NXRec"
#define GRID_X 32
#define GRID_Y 72
#define FOOT_Y 674
#define SLOTS 40

typedef struct { int cols, rows, cell_w, cell_h, pic_w, pic_h; } Grid;
static const Grid GRIDS[3] = {        // small, medium, large
    { 5, 4, 243, 150, 208, 117 },
    { 4, 3, 304, 200, 272, 153 },
    { 3, 2, 405, 296, 384, 216 },     // comfortable on a TV
};
static int g_grid = 1, g_view = VIEW_MONTH, g_oldest = 0;
static int g_theme, g_accent;          // theme: 0 dark, 1 light, 2 OLED black
static int g_autodel;                  // delete a recording once the phone has it
#define COLS (GRIDS[g_grid].cols)
#define SHOWN (GRIDS[g_grid].cols * GRIDS[g_grid].rows)

static int           g_sel, g_top;
static char          g_current[NX_NAME_MAX];   // file the recorder is writing
static SDL_Renderer *g_ren;
static TTF_Font     *g_big, *g_mid, *g_small, *g_icon;   // g_icon: the system's button symbols
static Mp4           g_mp4[SHARE_MAX_FILES];   // one for each recording being sent
static char          g_mark[SHARE_MAX_FILES][NX_NAME_MAX];
static int           g_marks, g_selecting;     // picking several recordings to send
static uint64_t      g_used_bytes;             // all recordings together
static int64_t       g_free_bytes = -1;

typedef struct { char name[NX_NAME_MAX]; SDL_Texture *tex; uint32_t used; } Thumb;
static Thumb g_thumbs[SLOTS];

static void text(TTF_Font *f, int x, int y, SDL_Color c, const char *s) {
    SDL_Surface *surf = TTF_RenderUTF8_Blended(f, s, c);
    if (!surf) return;
    SDL_Texture *t = SDL_CreateTextureFromSurface(g_ren, surf);
    SDL_Rect dst = { x, y, surf->w, surf->h };
    SDL_RenderCopy(g_ren, t, NULL, &dst);
    SDL_DestroyTexture(t);
    SDL_FreeSurface(surf);
}

static void box(int x, int y, int w, int h, int r, int g, int b, int a) {
    SDL_Rect rc = { x, y, w, h };
    SDL_SetRenderDrawColor(g_ren, r, g, b, a);
    SDL_RenderFillRect(g_ren, &rc);
}

static const SDL_Color WHITE = { 255, 255, 255, 255 }, GREY = { 160, 160, 175, 255 };

static void clock_text(char *out, size_t n, int s) {
    if (s >= 3600) snprintf(out, n, "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
    else           snprintf(out, n, "%02d:%02d", s / 60, s % 60);
}

static void nice_name(char *out, size_t n, const char *name) {
    NxName f;
    if (nx_parse_name(name, &f))
        snprintf(out, n, "%02d/%02d  %02d:%02d:%02d", f.day, f.month, f.hour, f.min, f.sec);
    else
        snprintf(out, n, "%s", name);
}

static void read_current(void) {
    g_current[0] = 0;
    FILE *f = fopen("sdmc:/config/nxrec/hud.txt", "r");
    if (!f) return;
    int state;
    unsigned long long ts;
    unsigned limit, elapsed;
    char name[NX_NAME_MAX];
    if (fscanf(f, "%d %llu %u %u %159[^\r\n]", &state, &ts, &limit, &elapsed, name) == 5 && state)
        snprintf(g_current, sizeof(g_current), "%s", name);
    fclose(f);
}

// Length stored in the MKV header; 0 if the file was never closed.
static int mkv_seconds(const char *path) {
    unsigned char h[256];
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    size_t n = fread(h, 1, sizeof(h), f);
    fclose(f);
    for (size_t i = 0; i + 11 <= n; i++) {
        if (h[i] != 0x44 || h[i + 1] != 0x89 || h[i + 2] != 0x88) continue;
        uint64_t bits = 0;
        for (int k = 0; k < 8; k++) bits = (bits << 8) | h[i + 3 + k];
        double ms;
        memcpy(&ms, &bits, sizeof(ms));
        return ms > 0 && ms < 1e9 ? (int)(ms / 1000) : 0;
    }
    return 0;
}



static void item_path(char *out, size_t n, int i) { snprintf(out, n, VIDEO_DIR "/%s", g_items[i].name); }

// The console's name for a game; if it has none, the one stored in a file name.
static const char *game_label(uint64_t key) {
    static char from_file[80];
    if (!key) return TR("Game tidak diketahui", "Unknown game");
    const char *name = title_name(key);
    if (strncmp(name, "Game ", 5) || strlen(name) != 21) return name;
    for (int i = 0; i < g_total; i++) {
        NxName f;
        if (nx_parse_name(g_all[i].name, &f) && f.game == key && f.title[0]) {
            snprintf(from_file, sizeof(from_file), "%s", f.title);
            return from_file;
        }
    }
    return name;
}
static int is_locked(const char *name) { return nx_locked(base_name(name)); }

// Rewrites the list without "name", or with it added.
static void toggle_lock(const char *name) {
    const char *base = base_name(name);
    const bool was = nx_locked(base);
    mkdir("sdmc:/config", 0777);
    mkdir("sdmc:/config/nxrec", 0777);
    FILE *in = fopen(NX_LOCK_PATH, "r"), *out = fopen(NX_LOCK_PATH ".new", "w");
    if (out) {
        char line[256];
        while (in && fgets(line, sizeof(line), in)) {
            line[strcspn(line, "\r\n")] = 0;
            if (line[0] && strcmp(line, base)) fprintf(out, "%s\n", line);
        }
        if (!was) fprintf(out, "%s\n", base);
    }
    if (in) fclose(in);
    if (out && fclose(out) == 0) {
        remove(NX_LOCK_PATH);
        rename(NX_LOCK_PATH ".new", NX_LOCK_PATH);
    }
}

static int mark_of(const char *name) {
    for (int i = 0; i < g_marks; i++)
        if (!strcmp(g_mark[i], name)) return i;
    return -1;
}

// False if ten are marked already.
static bool toggle_mark(const char *name) {
    const int at = mark_of(name);
    if (at >= 0) {
        memmove(g_mark[at], g_mark[at + 1], (g_marks - at - 1) * NX_NAME_MAX);
        g_marks--;
    } else if (g_marks < SHARE_MAX_FILES) {
        snprintf(g_mark[g_marks++], NX_NAME_MAX, "%s", name);
    } else return false;
    return true;
}

static void measure_storage(void) {
    g_used_bytes = 0;
    for (int i = 0; i < g_total; i++) {
        char path[256];
        struct stat st;
        snprintf(path, sizeof(path), VIDEO_DIR "/%s", g_all[i].name);
        if (stat(path, &st) == 0) g_used_bytes += st.st_size;
    }
    struct statvfs vfs;
    g_free_bytes = statvfs("sdmc:/", &vfs) == 0 ? (int64_t)vfs.f_bavail * vfs.f_frsize : -1;
}

static int is_recording(const Item *it) { return strcmp(base_name(it->name), g_current) == 0; }
static void clamp_top(int top);

// Rebuilds the shown list and reads sizes and lengths for it.
static void show_view(void) {
    library_view(g_view, g_oldest);
    for (int i = 0; i < g_count; i++) {
        char path[256];
        struct stat st;
        item_path(path, sizeof(path), i);
        g_items[i].size = stat(path, &st) == 0 ? (uint64_t)st.st_size : 0;
        g_items[i].seconds = is_recording(&g_items[i]) ? 0 : mkv_seconds(path);
    }
    if (g_sel >= g_count) g_sel = g_count ? g_count - 1 : 0;
    clamp_top(g_top);
}

static void scan(void) {
    read_current();
    library_scan(VIDEO_DIR);
    show_view();
    measure_storage();
}

static void month_label(char *out, size_t n, uint64_t key) {
    static const char *const id[12] = { "Januari", "Februari", "Maret", "April", "Mei", "Juni", "Juli",
                                        "Agustus", "September", "Oktober", "November", "Desember" };
    static const char *const en[12] = { "January", "February", "March", "April", "May", "June", "July",
                                        "August", "September", "October", "November", "December" };
    if (key) snprintf(out, n, "%s %d", TR(id[key % 100 - 1], en[key % 100 - 1]), (int)(key / 100));
    else     snprintf(out, n, "%s", TR("Lainnya", "Other"));
}

// Title over the player and the send screens: the game, then date and time.
static void video_title(char *out, size_t n, const char *name) {
    NxName f;
    char when[64];
    nice_name(when, sizeof(when), name);
    if (nx_parse_name(name, &f) && (f.game || f.title[0]))
        snprintf(out, n, "%.80s  \u00B7  %s", f.title[0] ? f.title : game_label(f.game), when);
    else
        snprintf(out, n, "%s", when);
}

static void group_title(char *out, size_t n) {
    uint64_t key = g_group < g_group_count ? g_groups[g_group] : 0;
    if (g_view == VIEW_ALL)       snprintf(out, n, "%s", TR("Semua rekaman", "All recordings"));
    else if (g_view == VIEW_GAME) snprintf(out, n, "%s", game_label(key));
    else                          month_label(out, n, key);
}

static void save_settings(void) {
    mkdir("sdmc:/config", 0777);
    mkdir("sdmc:/config/nxrec", 0777);
    FILE *f = fopen("sdmc:/config/nxrec/gallery.txt", "w");
    if (f) { fprintf(f, "%d %d %d %d %d %d\n", g_grid, g_view, g_oldest, g_theme, g_accent, g_autodel); fclose(f); }
    f = fopen("sdmc:/config/nxrec/lang.txt", "w");
    if (f) { fprintf(f, "%d\n", g_lang); fclose(f); }
}

static void load_settings(void) {
    FILE *f = fopen("sdmc:/config/nxrec/lang.txt", "r");
    if (f) {
        if (fscanf(f, "%d", &g_lang) != 1 || g_lang != 1) g_lang = 0;
        fclose(f);
    }
    f = fopen("sdmc:/config/nxrec/gallery.txt", "r");
    if (f) {
        int grid, view, oldest, theme, accent, autodel;
        int n = fscanf(f, "%d %d %d %d %d %d", &grid, &view, &oldest, &theme, &accent, &autodel);
        if (n >= 2 && grid >= 0 && grid < 3 && view >= 0 && view < VIEW_MODES) {
            g_grid = n == 2 ? 2 - grid : grid;      // v0.4.4 counted from large to small
            g_view = view;
            g_oldest = n >= 3 && oldest == 1;
            if (n >= 5 && theme >= 0 && theme < 3 && accent >= 0 && accent < 3) { g_theme = theme; g_accent = accent; }
            g_autodel = n >= 6 && autodel == 1;
        }
        fclose(f);
    }
}

// The grid scrolls a whole row at a time.
static void clamp_top(int top) {
    int last = g_count > SHOWN ? (g_count - SHOWN + COLS - 1) / COLS * COLS : 0;
    g_top = top < 0 ? 0 : top > last ? last : top;
}

static void select_item(int i) {
    if (!g_count) return;
    g_sel = i < 0 ? 0 : i >= g_count ? g_count - 1 : i;
    int row = g_sel / COLS * COLS;
    if (row < g_top) g_top = row;
    if (row >= g_top + SHOWN) g_top = row - SHOWN + COLS;
}

static bool is_current(void) { return g_count && is_recording(&g_items[g_sel]); }

static Thumb *find_thumb(const char *name) {
    for (int i = 0; i < SLOTS; i++)
        if (g_thumbs[i].used && !strcmp(g_thumbs[i].name, name)) return &g_thumbs[i];
    return NULL;
}

// Loads at most one missing picture per frame so the screen stays responsive.
static void load_one_thumb(void) {
    static uint8_t y[THUMB_W * THUMB_H], u[THUMB_W * THUMB_H / 4], v[THUMB_W * THUMB_H / 4];
    for (int i = g_top; i < g_count && i < g_top + SHOWN; i++) {
        if (find_thumb(g_items[i].name) || is_recording(&g_items[i])) continue;
        Thumb *slot = &g_thumbs[0];
        for (int k = 1; k < SLOTS; k++)
            if (g_thumbs[k].used < slot->used) slot = &g_thumbs[k];
        if (slot->tex) SDL_DestroyTexture(slot->tex);
        slot->tex = NULL;
        snprintf(slot->name, sizeof(slot->name), "%s", g_items[i].name);
        slot->used = SDL_GetTicks() + 1;
        char path[256];
        item_path(path, sizeof(path), i);
        if (thumb_decode(path, y, u, v)) {
            slot->tex = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_IYUV, SDL_TEXTUREACCESS_STREAMING, THUMB_W, THUMB_H);
            if (slot->tex) SDL_UpdateYUVTexture(slot->tex, NULL, y, THUMB_W, u, THUMB_W / 2, v, THUMB_W / 2);
        }
        return;                                  // a failed one keeps its slot, no retry
    }
}

static int text_width(TTF_Font *f, const char *s) {
    int w = 0, h = 0;
    TTF_SizeUTF8(f, s, &w, &h);
    return w;
}

// ---- look: themes, accent and rounded shapes ----
typedef struct { SDL_Color bg, card, field, text, sub; } Theme;
static const Theme THEMES[3] = {
    { { 16, 16, 24, 255 },    { 32, 32, 46, 255 },    { 48, 48, 66, 255 },    { 255, 255, 255, 255 }, { 160, 160, 178, 255 } },
    { { 240, 240, 245, 255 }, { 255, 255, 255, 255 }, { 226, 226, 234, 255 }, { 22, 22, 30, 255 },    { 100, 100, 116, 255 } },
    { { 0, 0, 0, 255 },       { 18, 18, 22, 255 },    { 36, 36, 42, 255 },    { 255, 255, 255, 255 }, { 150, 150, 160, 255 } },
};
static const SDL_Color ACCENTS[3] = { { 232, 45, 80, 255 }, { 40, 112, 235, 255 }, { 24, 154, 94, 255 } };
#define TH     THEMES[g_theme]
#define ACCENT ACCENTS[g_accent]

static void fill(int x, int y, int w, int h, SDL_Color c) { box(x, y, w, h, c.r, c.g, c.b, c.a); }

// How far a rounded corner of radius rad is inset on its row number "row".
static float inset(int rad, int row) {
    float d = rad - row - 0.5f;
    return rad - sqrtf(rad * rad - d * d);
}

static void rbox(int x, int y, int w, int h, int rad, SDL_Color c) {
    for (int row = 0; row < rad; row++) {
        float in = inset(rad, row);
        int whole = (int)ceilf(in), a = (int)(c.a * (whole - in));
        int ys[2] = { y + row, y + h - 1 - row };
        for (int k = 0; k < 2; k++) {
            box(x + whole, ys[k], w - 2 * whole, 1, c.r, c.g, c.b, c.a);
            if (a && whole) {                                   // soft edge
                box(x + whole - 1, ys[k], 1, 1, c.r, c.g, c.b, a);
                box(x + w - whole, ys[k], 1, 1, c.r, c.g, c.b, a);
            }
        }
    }
    fill(x, y + rad, w, h - 2 * rad, c);
}

// Rounds a picture by painting the background color over its corners.
static void round_corners(int x, int y, int w, int h, int rad, SDL_Color bg) {
    for (int row = 0; row < rad; row++) {
        float in = inset(rad, row);
        int whole = (int)in, a = (int)(bg.a * (in - whole));
        int ys[2] = { y + row, y + h - 1 - row };
        for (int k = 0; k < 2; k++) {
            box(x, ys[k], whole, 1, bg.r, bg.g, bg.b, bg.a);
            box(x + w - whole, ys[k], whole, 1, bg.r, bg.g, bg.b, bg.a);
            box(x + whole, ys[k], 1, 1, bg.r, bg.g, bg.b, a);
            box(x + w - whole - 1, ys[k], 1, 1, bg.r, bg.g, bg.b, a);
        }
    }
}

static void center_text(TTF_Font *f, int cx, int y, SDL_Color c, const char *s) { text(f, cx - text_width(f, s) / 2, y, c, s); }

// The line box of a font has uneven space above and below, so text is placed by the middle
// of the letters themselves: "glyph" says which shape to measure.
static int ink_middle(TTF_Font *f, uint16_t glyph) {
    int minx, maxx, miny, maxy, advance;
    if (TTF_GlyphMetrics(f, glyph, &minx, &maxx, &miny, &maxy, &advance)) return TTF_FontAscent(f) / 2;
    return TTF_FontAscent(f) - (maxy + miny) / 2;
}
static void mid_text(TTF_Font *f, int x, int cy, SDL_Color c, const char *s) { text(f, x, cy - ink_middle(f, 'H'), c, s); }
static void mid_center(TTF_Font *f, int cx, int cy, SDL_Color c, const char *s) { mid_text(f, cx - text_width(f, s) / 2, cy, c, s); }

// Cuts long names on whole UTF-8 characters.
static void fit_text(char *out, size_t n, const char *s, TTF_Font *f, int max) {
    char cut[96];
    snprintf(cut, sizeof(cut), "%.95s", s);
    snprintf(out, n, "%s", cut);
    for (size_t len = strlen(cut); len > 1 && text_width(f, out) > max; ) {
        do len--; while (len && ((unsigned char)cut[len] & 0xC0) == 0x80);
        cut[len] = 0;
        snprintf(out, n, "%s...", cut);
    }
}

// ---- screens ----
// Footer: small button symbols with short labels, on the right. Also touch targets.
enum { ACT_NONE, ACT_OPEN, ACT_DELETE, ACT_SEND, ACT_SETTINGS, ACT_EXIT, ACT_BACK, ACT_SELECT, ACT_LOCK };
typedef struct { int act; const char *icon, *key, *label; } Hint;   // key: shown if the symbol font is missing
typedef struct { int x0, x1, act; } Zone;
static Zone g_foot[10];
static int  g_foot_count;

#define HINT_OPEN(text)     { ACT_OPEN,     "\uE0E0", "A", text }
#define HINT_BACK(text)     { ACT_BACK,     "\uE0E1", "B", text }
#define HINT_DELETE         { ACT_DELETE,   "\uE0E2", "X", TR("Hapus", "Delete") }
#define HINT_SEND           { ACT_SEND,     "\uE0E3", "Y", TR("Kirim", "Send") }
#define HINT_SETTINGS       { ACT_SETTINGS, "\uE0B6", "-", TR("Pengaturan", "Settings") }
#define HINT_SELECT         { ACT_SELECT,   "\uE0E6", "ZL", TR("Pilih", "Select") }
#define HINT_LOCK           { ACT_LOCK,     "\uE0E7", "ZR", TR("Kunci", "Lock") }
#define HINT_EXIT           { ACT_EXIT,     "\uE0B5", "+", TR("Keluar", "Exit") }

// Draws one symbol and label at x; returns the width used.
static int hint(int x, int y, SDL_Color c, const Hint *h, bool paint) {
    TTF_Font *f = g_icon ? g_icon : g_small;
    const char *icon = g_icon ? h->icon : h->key;
    int iw = text_width(f, icon), tw = text_width(g_small, h->label);
    if (paint) {
        if (g_icon) text(f, x, y - ink_middle(f, 0xE0E0), c, icon);
        else        mid_text(f, x, y, c, icon);
        mid_text(g_small, x + iw + 7, y, c, h->label);
    }
    return iw + 7 + tw;
}

static int foot_action(int x, int y) {
    if (y < FOOT_Y - 8) return ACT_NONE;
    for (int i = 0; i < g_foot_count; i++)
        if (x >= g_foot[i].x0 && x < g_foot[i].x1) return g_foot[i].act;
    return ACT_NONE;
}

static void draw_footer(const char *message, const Hint *hints, int count) {
    fill(24, FOOT_Y - 8, 1232, 1, TH.field);
    g_foot_count = 0;
    int x = 1248;
    for (int i = count - 1; i >= 0; i--) {
        x -= hint(0, 0, TH.text, &hints[i], false);
        hint(x, FOOT_Y + 19, TH.text, &hints[i], true);
        g_foot[g_foot_count].x0 = x - 13;
        g_foot[g_foot_count].x1 = x + hint(0, 0, TH.text, &hints[i], false) + 13;
        g_foot[g_foot_count++].act = hints[i].act;
        x -= 24;
    }
    if (message) {                                   // a small note above the footer
        const int w = text_width(g_small, message);
        const SDL_Color shade = { 0, 0, 0, 220 };
        rbox(640 - w / 2 - 20, FOOT_Y - 56, w + 40, 40, 20, shade);
        mid_center(g_small, 640, FOOT_Y - 36, WHITE, message);
    }
}

enum { SET_THEME, SET_ACCENT, SET_GRID, SET_SORT, SET_LANG, SET_AUTODEL, SET_ROWS };
#define PANEL_W 470
#define SET_Y 82
#define SET_STEP 56
#define VIEW_X 1012                // the view button, top right
#define VIEW_W 236
#define VIEW_STEP 52
static int g_menu_row = -1;        // open view menu
static int g_choose = -1, g_choice;   // the setting whose list is open, and the highlighted entry

static const char *view_name(int view) {
    return view == VIEW_ALL ? TR("Semua", "All") : view == VIEW_GAME ? TR("Per game", "By game") : TR("Per bulan", "By month");
}

static int *setting_value(int row) {
    int *const value[SET_ROWS] = { &g_theme, &g_accent, &g_grid, &g_oldest, &g_lang, &g_autodel };
    return value[row];
}

static int setting_count(int row) { return row <= SET_GRID ? 3 : 2; }

static const char *setting_name(int row) {
    const char *const name[SET_ROWS] = { TR("Tema", "Theme"), TR("Warna aksen", "Accent color"), TR("Ukuran grid", "Grid size"),
        TR("Urutan", "Order"), TR("Bahasa", "Language"), TR("Hapus setelah terkirim", "Delete after sending") };
    return name[row];
}

static const char *choice_name(int row, int i) {
    static const char *const themes[2][3] = { { "Gelap", "Terang", "Hitam OLED" }, { "Dark", "Light", "OLED black" } };
    static const char *const accents[2][3] = { { "Merah", "Biru", "Hijau" }, { "Red", "Blue", "Green" } };
    static const char *const grids[2][3] = { { "Kecil (5 x 4)", "Sedang (4 x 3)", "Besar (3 x 2)" },
                                             { "Small (5 x 4)", "Medium (4 x 3)", "Large (3 x 2)" } };
    if (row == SET_THEME)  return themes[g_lang][i];
    if (row == SET_ACCENT) return accents[g_lang][i];
    if (row == SET_GRID)   return grids[g_lang][i];
    if (row == SET_SORT)   return i ? TR("Terlama dulu", "Oldest first") : TR("Terbaru dulu", "Newest first");
    if (row == SET_LANG)   return i ? "English" : "Indonesia";
    return i ? TR("Ya", "Yes") : TR("Tidak", "No");
}

static void set_setting(int row, int value) {
    *setting_value(row) = value;
    if (row == SET_GRID || row == SET_SORT) g_sel = g_top = 0;
    if (row == SET_SORT) show_view();
    save_settings();
}

// The list of a setting with more than two choices, in the middle of the screen.
#define LIST_X 420
#define LIST_W 440
static int choice_top(void) { return (720 - (setting_count(g_choose) * VIEW_STEP + 70)) / 2; }

static void draw_choices(void) {
    if (g_choose < 0) return;
    int top = choice_top();
    box(0, 0, 1280, 720, 0, 0, 0, 100);
    rbox(LIST_X, top, LIST_W, setting_count(g_choose) * VIEW_STEP + 70, 18, TH.card);
    text(g_mid, LIST_X + 28, top + 16, TH.text, setting_name(g_choose));
    for (int i = 0; i < setting_count(g_choose); i++) {
        int y = top + 58 + i * VIEW_STEP;
        if (i == g_choice) rbox(LIST_X + 12, y, LIST_W - 24, VIEW_STEP - 6, 12, TH.field);
        mid_text(g_mid, LIST_X + 30, y + 23, TH.text, choice_name(g_choose, i));
        rbox(LIST_X + LIST_W - 56, y + 12, 22, 22, 11, TH.sub);
        rbox(LIST_X + LIST_W - 53, y + 15, 16, 16, 8, TH.card);
        if (i == *setting_value(g_choose)) rbox(LIST_X + LIST_W - 51, y + 17, 12, 12, 6, ACCENT);
    }
}

// Settings slide in from the left, as plain rows: name left, value right.
static void draw_settings(int row) {
    static float slide;
    if (row < 0) { slide = 0; return; }
    slide += (1.0f - slide) * 0.35f;
    int x = (int)(PANEL_W * slide + 0.5f) - PANEL_W;
    box(x + PANEL_W, 0, 1280 - x - PANEL_W, 720, 0, 0, 0, 80);
    fill(x, 0, PANEL_W, 720, TH.card);
    text(g_big, x + 28, 20, TH.text, TR("Pengaturan", "Settings"));
    text(g_small, x + PANEL_W - 28 - text_width(g_small, "v0.6.2 - MZee"), 31, TH.sub, "v0.6.2 - MZee");
    fill(x + 18, 70, PANEL_W - 36, 1, TH.field);
    for (int i = 0; i < SET_ROWS; i++) {
        int y = SET_Y + i * SET_STEP;
        if (i == row) {
            rbox(x + 14, y, PANEL_W - 28, SET_STEP - 4, 11, ACCENT);
            rbox(x + 17, y + 3, PANEL_W - 34, SET_STEP - 10, 9, TH.field);
        } else {
            fill(x + 24, y + SET_STEP - 2, PANEL_W - 48, 1, TH.field);
        }
        mid_text(g_mid, x + 30, y + 26, TH.text, setting_name(i));
        if (i == SET_AUTODEL) {                                        // a switch
            rbox(x + PANEL_W - 84, y + 13, 52, 26, 13, g_autodel ? ACCENT : TH.sub);
            rbox(x + PANEL_W - 84 + (g_autodel ? 29 : 3), y + 16, 20, 20, 10, WHITE);
        } else {
            const char *value = choice_name(i, *setting_value(i));
            mid_text(g_mid, x + PANEL_W - 30 - text_width(g_mid, value), y + 26, ACCENT, value);
        }
    }
    const Hint back = HINT_BACK(TR("Kembali", "Back")), ok = HINT_OPEN("OK");
    fill(x + 18, FOOT_Y - 8, PANEL_W - 36, 1, TH.field);
    hint(x + 30, FOOT_Y + 19, TH.text, &back, true);
    hint(x + 190, FOOT_Y + 19, TH.text, &ok, true);
}

static void draw_view_menu(void) {
    if (g_menu_row < 0) return;
    box(0, 0, 1280, 720, 0, 0, 0, 90);
    rbox(VIEW_X, 58, VIEW_W, VIEW_MODES * VIEW_STEP + 12, 16, TH.card);
    for (int i = 0; i < VIEW_MODES; i++) {
        int y = 64 + i * VIEW_STEP;
        if (i == g_menu_row) rbox(VIEW_X + 8, y, VIEW_W - 16, VIEW_STEP - 6, 12, ACCENT);
        mid_text(g_mid, VIEW_X + 24, y + 23, i == g_menu_row ? WHITE : TH.text, view_name(i));
        if (i == g_view) rbox(VIEW_X + VIEW_W - 38, y + 18, 10, 10, 5, i == g_menu_row ? WHITE : ACCENT);
    }
}

static void draw_header(const char *title, int count) {
    char line[128], info[128];
    fit_text(line, sizeof(line), title, g_big, 520);
    text(g_big, 32, 16, TH.text, line);
    int n = snprintf(info, sizeof(info), "%d  \u00B7  %.1f GB", count, g_used_bytes / 1073741824.0);
    if (g_free_bytes >= 0)
        snprintf(info + n, sizeof(info) - n, "  \u00B7  %s %.1f GB", TR("SD sisa", "SD free"), g_free_bytes / 1073741824.0);
    text(g_small, 52 + text_width(g_big, line), 27, TH.sub, info);
    rbox(VIEW_X, 14, VIEW_W, 40, 20, TH.card);
    mid_text(g_small, VIEW_X + 16, 34, TH.sub, "R3");
    mid_text(g_mid, VIEW_X + 56, 34, TH.text, view_name(g_view));
    text(g_small, VIEW_X + VIEW_W - 32, 34 - ink_middle(g_small, 0x25BC), ACCENT, "\u25BC");
}

// "By month" and "By game": a list first, then the recordings of the chosen entry.
#define PICK_Y 70
#define PICK_STEP 64
#define PICK_ROWS 9
static int g_picking, g_pick, g_pick_top;

static int pick_group(int row) { return g_oldest ? g_group_count - 1 - row : row; }

static void pick_select(int row) {
    if (row >= g_group_count) row = g_group_count - 1;
    if (row < 0) row = 0;
    g_pick = row;
    if (g_pick < g_pick_top) g_pick_top = g_pick;
    if (g_pick >= g_pick_top + PICK_ROWS) g_pick_top = g_pick - PICK_ROWS + 1;
}

static void open_picker(void) {
    g_picking = 1;
    g_pick_top = 0;
    pick_select(pick_group(g_group));
}

static void open_entry(void) {
    if (!g_group_count) return;
    g_group = pick_group(g_pick);
    g_sel = g_top = 0;
    g_picking = 0;
    show_view();
}

static void draw_picker(const char *message, int settings_row) {
    char line[160], when[64], name[96];
    fill(0, 0, 1280, 720, TH.bg);
    draw_header(g_view == VIEW_GAME ? TR("Pilih game", "Choose a game") : TR("Pilih bulan", "Choose a month"), g_group_count);
    if (!g_group_count) text(g_big, 36, 120, TH.sub, TR("Belum ada rekaman di videos/NXRec", "No recordings in videos/NXRec"));
    for (int i = 0; i < PICK_ROWS && g_pick_top + i < g_group_count; i++) {
        uint64_t key = g_groups[pick_group(g_pick_top + i)];
        int y = PICK_Y + i * PICK_STEP, count = 0, on = g_pick_top + i == g_pick;
        when[0] = 0;
        for (int k = 0; k < g_total; k++) {
            uint64_t its = g_view == VIEW_GAME ? game_of(g_all[k].name) : (uint64_t)month_of(g_all[k].name);
            if (its != key) continue;
            if (!count++) nice_name(when, sizeof(when), g_all[k].name);    // the newest one
        }
        if (g_view == VIEW_GAME) snprintf(name, sizeof(name), "%s", game_label(key));
        else                     month_label(name, sizeof(name), key);
        rbox(32, y, 1216, PICK_STEP - 8, 14, on ? ACCENT : TH.card);
        fit_text(line, sizeof(line), name, g_mid, 700);
        mid_text(g_mid, 52, y + 28, on ? WHITE : TH.text, line);
        snprintf(line, sizeof(line), "%d %s", count, TR("rekaman", count == 1 ? "video" : "videos"));
        mid_text(g_small, 830, y + 28, on ? WHITE : TH.text, line);
        mid_text(g_small, 1040, y + 28, on ? WHITE : TH.sub, when);
    }
    const Hint hints[] = { HINT_OPEN(TR("Buka", "Open")), HINT_SETTINGS, HINT_EXIT };
    draw_footer(message, hints, 3);
    draw_view_menu();
    draw_settings(settings_row);
    draw_choices();
    SDL_RenderPresent(g_ren);
}

static void draw_grid(bool confirm, const char *message, int settings_row) {
    char line[128], name[64], month[96];
    const Grid *gr = &GRIDS[g_grid];
    if (g_picking) { draw_picker(message, settings_row); return; }
    fill(0, 0, 1280, 720, TH.bg);
    group_title(month, sizeof(month));
    draw_header(month, g_count);
    if (!g_count) text(g_big, 36, 120, TH.sub, TR("Belum ada rekaman di videos/NXRec", "No recordings in videos/NXRec"));
    for (int i = 0; i < SHOWN && g_top + i < g_count; i++) {
        const Item *it = &g_items[g_top + i];
        int x = GRID_X + i % COLS * gr->cell_w, y = GRID_Y + i / COLS * gr->cell_h;
        int px = x + (gr->cell_w - gr->pic_w) / 2, py = y + 6, on = g_top + i == g_sel;
        if (on) rbox(px - 4, py - 4, gr->pic_w + 8, gr->pic_h + 8, 16, ACCENT);
        fill(px, py, gr->pic_w, gr->pic_h, TH.field);
        const Thumb *t = find_thumb(it->name);
        if (t && t->tex) {
            SDL_Rect dst = { px, py, gr->pic_w, gr->pic_h };
            SDL_RenderCopy(g_ren, t->tex, NULL, &dst);
        }
        round_corners(px, py, gr->pic_w, gr->pic_h, 12, on ? ACCENT : TH.bg);
        const SDL_Color shade = { 0, 0, 0, 190 };
        if (is_recording(it)) {
            mid_center(g_small, px + gr->pic_w / 2, py + gr->pic_h / 2, TH.text, TR("sedang direkam", "recording now"));
        } else {
            char len[16] = "--:--";
            if (it->seconds) clock_text(len, sizeof(len), it->seconds);
            int w = text_width(g_small, len);
            rbox(px + gr->pic_w - w - 20, py + gr->pic_h - 31, w + 14, 26, 13, shade);
            mid_text(g_small, px + gr->pic_w - w - 13, py + gr->pic_h - 18, WHITE, len);
            snprintf(line, sizeof(line), "%.0f MB", it->size / 1048576.0);
            w = text_width(g_small, line);
            rbox(px + 6, py + gr->pic_h - 31, w + 14, 26, 13, shade);
            mid_text(g_small, px + 13, py + gr->pic_h - 18, WHITE, line);
        }
        if (g_selecting) {                             // a tick box
            const int at = mark_of(it->name);
            rbox(px + 8, py + 8, 30, 30, 15, WHITE);
            rbox(px + 11, py + 11, 24, 24, 12, at >= 0 ? ACCENT : TH.field);
        } else if (strstr(it->name, " (clip)")) {
            rbox(px + 6, py + 6, text_width(g_small, "KLIP") + 16, 26, 13, shade);
            mid_text(g_small, px + 14, py + 19, WHITE, g_lang ? "CLIP" : "KLIP");
        }
        if (is_locked(it->name)) {
            const char *tag = TR("Terkunci", "Locked");
            const int w = text_width(g_small, tag);
            rbox(px + gr->pic_w - w - 20, py + 6, w + 14, 26, 13, ACCENT);
            mid_text(g_small, px + gr->pic_w - w - 13, py + 19, WHITE, tag);
        }
        nice_name(name, sizeof(name), it->name);
        text(g_small, px + 2, py + gr->pic_h + 6, on ? TH.text : TH.sub, name);
    }
    if (g_selecting) {
        char send[48];
        snprintf(send, sizeof(send), "%s %d/%d", TR("Kirim", "Send"), g_marks, SHARE_MAX_FILES);
        const Hint pick[] = { HINT_BACK(TR("Batal", "Cancel")), HINT_OPEN(TR("Tandai", "Mark")),
                              { ACT_SEND, "\uE0E3", "Y", send } };
        draw_footer(message, pick, 3);
    } else {
        const Hint all[] = { HINT_BACK(TR("Daftar", "List")), HINT_OPEN(TR("Putar", "Play")), HINT_DELETE, HINT_SEND,
                             HINT_SELECT, HINT_LOCK, HINT_SETTINGS, HINT_EXIT };
        if (g_view == VIEW_ALL) draw_footer(message, all + 1, 7);
        else                    draw_footer(message, all, 8);
    }
    if (confirm) {
        box(0, 0, 1280, 720, 0, 0, 0, 130);
        rbox(360, 240, 560, 230, 22, TH.card);
        text(g_big, 396, 266, TH.text, TR("Hapus rekaman ini?", "Delete this video?"));
        nice_name(name, sizeof(name), g_items[g_sel].name);
        text(g_mid, 396, 322, TH.sub, name);
        rbox(396, 386, 232, 54, 27, ACCENT);
        mid_center(g_mid, 512, 413, WHITE, TR("A  Hapus", "A  Delete"));
        rbox(652, 386, 232, 54, 27, TH.field);
        mid_center(g_mid, 768, 413, TH.text, TR("B  Batal", "B  Cancel"));
    }
    draw_view_menu();
    draw_settings(settings_row);
    draw_choices();
    SDL_RenderPresent(g_ren);
}

// Shown while the recording is scanned, before the QR code appears.
static void draw_prepare(const char *title, int percent) {
    char line[64];
    fill(0, 0, 1280, 720, TH.bg);
    center_text(g_big, 640, 280, TH.text, TR("Menyiapkan MP4...", "Preparing MP4..."));
    center_text(g_small, 640, 332, TH.sub, title);
    rbox(340, 380, 600, 10, 5, TH.field);
    if (percent > 2) rbox(340, 380, 6 * percent, 10, 5, ACCENT);
    snprintf(line, sizeof(line), "%d%%", percent);
    center_text(g_mid, 640, 404, TH.text, line);
    const Hint hints[] = { HINT_BACK(TR("Batal", "Cancel")) };
    draw_footer(NULL, hints, 1);
    SDL_RenderPresent(g_ren);
}

static void draw_share(const uint8_t *qr, const char *url, const char *title) {
    fill(0, 0, 1280, 720, TH.bg);
    text(g_big, 60, 40, TH.text, TR("Kirim ke HP", "Send to phone"));
    text(g_mid, 60, 100, TH.sub, title);
    int size = qrcodegen_getSize(qr), dot = 420 / (size + 8), side = dot * (size + 8);
    int left = 60, top = 170;
    box(left, top, side, side, 255, 255, 255, 255);           // white border is part of the code
    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++)
            if (qrcodegen_getModule(qr, x, y)) box(left + (x + 4) * dot, top + (y + 4) * dot, dot, dot, 0, 0, 0, 255);
    rbox(530, 170, 710, 420, 24, TH.card);
    text(g_mid, 560, 190, TH.text, TR("1. HP dan Switch di Wi-Fi yang sama", "1. Phone and Switch on the same Wi-Fi"));
    text(g_mid, 560, 240, TH.text, TR("2. Scan QR ini dengan kamera HP", "2. Scan this QR with the phone camera"));
    text(g_mid, 560, 290, TH.text, TR("3. Tekan Unduh di browser", "3. Tap Download in the browser"));
    text(g_small, 560, 360, TH.sub, TR("Atau ketik alamat ini:", "Or type this address:"));
    text(g_mid, 560, 396, TH.text, url);
    char line[96];
    double total = 0;
    int arrived = 0;
    for (int i = 0; i < g_share.count; i++) {
        total += g_share.file[i].size;
        arrived += SDL_AtomicGet(&g_share.file[i].done) != 0;
    }
    snprintf(line, sizeof(line), "MP4 %.1f MB  -  %s %.1f MB", total / 1048576.0,
             TR("terkirim", "sent"), SDL_AtomicGet(&g_share.sent_kb) / 1024.0);
    text(g_mid, 560, 460, ACCENT, line);
    snprintf(line, sizeof(line), "%d / %d %s", arrived, g_share.count, TR("selesai terkirim", "transferred"));
    text(g_mid, 560, 500, arrived ? ACCENT : TH.sub, line);
    text(g_small, 560, 540, TH.sub, g_autodel
         ? TR("Video yang selesai diunduh akan DIHAPUS dari Switch.", "Downloaded videos will be DELETED from the Switch.")
         : TR("Tetap di layar ini sampai unduhan selesai.", "Stay on this screen until the download ends."));
    const Hint hints[] = { HINT_BACK(TR("Selesai", "Done")) };
    draw_footer(NULL, hints, 1);
    SDL_RenderPresent(g_ren);
}

// What the player is doing besides playing.
typedef struct {
    bool    cutting, saving;
    int64_t from, to;                  // -1 = not chosen: the start / the end
    int     percent;                   // while saving
    const char *note;
} Edit;

// The buttons at the top right of the player, from right to left.
#define TOOL_W 112
#define TOOL_X(i) (1256 - (TOOL_W + 8) * ((i) + 1))

// Player controls, always dark over the picture.
static void draw_player(const Player *p, SDL_Texture *tex, const char *title, bool osd, const Edit *e) {
    SDL_SetRenderDrawColor(g_ren, 0, 0, 0, 255);
    SDL_RenderClear(g_ren);
    if (tex) SDL_RenderCopy(g_ren, tex, NULL, NULL);
    const SDL_Color shade = { 0, 0, 0, 150 }, track = { 255, 255, 255, 80 };
    if (osd) {
        char now[16], end[16], name[160];
        int64_t pos = p->pos_ms < 0 ? p->skip_ms : p->pos_ms;
        rbox(24, 22, 60, 60, 30, shade);
        text(g_big, 54 - text_width(g_big, "<") / 2, 52 - ink_middle(g_big, '<'), WHITE, "<");
        fit_text(name, sizeof(name), title, g_mid, e->cutting ? 560 : 680);
        rbox(100, 28, text_width(g_mid, name) + 40, 48, 24, shade);
        mid_text(g_mid, 120, 52, WHITE, name);
        const char *speed = p->speed == 200 ? "2x" : p->speed == 50 ? "0.5x" : "1x";
        const char *normal[] = { TR("Potong", "Cut"), TR("Foto", "Photo"), speed };
        const char *cut[] = { TR("Simpan", "Save"), TR("Akhir", "End"), TR("Awal", "Start") };
        for (int i = 0; i < 3; i++) {
            rbox(TOOL_X(i), 28, TOOL_W, 48, 24, e->cutting && i == 0 ? ACCENT : shade);
            mid_center(g_mid, TOOL_X(i) + TOOL_W / 2, 52, WHITE, e->cutting ? cut[i] : normal[i]);
        }
        rbox(584, 304, 112, 112, 56, shade);
        if (p->paused) {                                              // play triangle
            for (int i = 0; i < 44; i++) box(624 + i, 334 + (i * 26) / 44, 1, 52 - (i * 52) / 44, 255, 255, 255, 255);
        } else {
            rbox(616, 334, 16, 52, 6, WHITE);
            rbox(648, 334, 16, 52, 6, WHITE);
        }
        rbox(400, 320, 80, 80, 40, shade);
        rbox(800, 320, 80, 80, 40, shade);
        mid_center(g_mid, 440, 360, WHITE, e->cutting ? "-1" : "-10");
        mid_center(g_mid, 840, 360, WHITE, e->cutting ? "+1" : "+10");
        text(g_small, 64, 586, WHITE, e->cutting
             ? TR("ZL  Awal    ZR  Akhir    A  Simpan    B  Batal    Kiri/Kanan  1 dtk    L/R  10 dtk",
                  "ZL  Start    ZR  End    A  Save    B  Cancel    Left/Right  1 s    L/R  10 s")
             : TR("A  Bersihkan   X  Jeda   Y  Kecepatan   ZR  Foto   -  Potong   L/R  1 mnt",
                  "A  Clear   X  Pause   Y  Speed   ZR  Photo   -  Cut   L/R  1 min"));
        rbox(40, 622, 1200, 68, 34, shade);
        clock_text(now, sizeof(now), (int)(pos / 1000));
        clock_text(end, sizeof(end), (int)(p->dur_ms / 1000));
        mid_center(g_mid, 114, 656, WHITE, now);
        mid_center(g_mid, 1164, 656, WHITE, end);
        int w = p->dur_ms ? (int)(900 * pos / p->dur_ms) : 0;
        if (w > 900) w = 900;
        rbox(190, 653, 900, 6, 3, track);
        if (e->cutting && p->dur_ms) {                               // the chosen part
            const int a = e->from < 0 ? 0 : (int)(900 * e->from / p->dur_ms);
            const int b = e->to < 0 ? 900 : (int)(900 * e->to / p->dur_ms);
            if (b > a) box(190 + a, 648, b - a, 16, ACCENT.r, ACCENT.g, ACCENT.b, 190);
        } else if (w > 6) rbox(190, 653, w, 6, 3, ACCENT);
        rbox(190 + w - 11, 645, 22, 22, 11, WHITE);
    }
    char line[64];
    const char *note = e->note;
    if (e->saving) {
        snprintf(line, sizeof(line), "%s %d%%", TR("Menyimpan klip...", "Saving the clip..."), e->percent);
        note = line;
    }
    if (note) {
        const int w = text_width(g_mid, note);
        rbox(640 - w / 2 - 24, 514, w + 48, 52, 26, shade);
        mid_center(g_mid, 640, 540, WHITE, note);
    }
    SDL_RenderPresent(g_ren);
}

// Where a clip is saved: beside its source, named for the moment it starts.
static void clip_path(char *out, size_t n, const char *name, int64_t from_ms) {
    char folder[16] = "";
    const char *slash = strrchr(name, '/');
    if (slash && slash - name < (int)sizeof(folder) - 1) snprintf(folder, sizeof(folder), "%.*s/", (int)(slash - name), name);
    NxName f;
    struct stat st;
    for (int extra = 0; extra < 100; extra++) {
        if (nx_parse_name(name, &f)) {
            struct tm t = { 0 };
            t.tm_year = f.year - 1900; t.tm_mon = f.month - 1; t.tm_mday = f.day;
            t.tm_hour = f.hour; t.tm_min = f.min; t.tm_sec = f.sec + (int)(from_ms / 1000) + extra;
            t.tm_isdst = -1;
            mktime(&t);
            snprintf(out, n, VIDEO_DIR "/%s%.70s%s%s%04d-%02d-%02d %02d.%02d.%02d [%016llX].mkv", folder, f.title,
                     strstr(f.title, "(clip)") ? "" : " (clip)", " ", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday,
                     t.tm_hour, t.tm_min, t.tm_sec, (unsigned long long)f.game);
        } else {
            snprintf(out, n, VIDEO_DIR "/%s%.*s (clip %d).mkv", folder, (int)(strlen(base_name(name)) - 4), base_name(name), extra + 1);
        }
        if (stat(out, &st) != 0) break;
    }
}

typedef struct { bool down, up; int x, y, start_x, start_y; bool moved; } Touch;

static void read_touch(Touch *t) {
    HidTouchScreenState s = { 0 };
    hidGetTouchScreenStates(&s, 1);
    t->up = false;
    if (s.count > 0) {
        t->x = s.touches[0].x;
        t->y = s.touches[0].y;
        if (!t->down) {
            t->down = true;
            t->moved = false;
            t->start_x = t->x;
            t->start_y = t->y;
        }
        if (abs(t->x - t->start_x) > 20 || abs(t->y - t->start_y) > 20) t->moved = true;
    } else if (t->down) {
        t->down = false;
        t->up = true;
    }
}

int main(void) {
    SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_TIMER);
    TTF_Init();
    plInitialize(PlServiceType_User);
    PlFontData font;
    plGetSharedFontByType(&font, PlSharedFontType_Standard);
    g_big = TTF_OpenFontRW(SDL_RWFromMem(font.address, font.size), 1, 30);
    g_mid = TTF_OpenFontRW(SDL_RWFromMem(font.address, font.size), 1, 23);
    g_small = TTF_OpenFontRW(SDL_RWFromMem(font.address, font.size), 1, 19);
    PlFontData symbols;
    if (R_SUCCEEDED(plGetSharedFontByType(&symbols, PlSharedFontType_NintendoExt)))
        g_icon = TTF_OpenFontRW(SDL_RWFromMem(symbols.address, symbols.size), 1, 24);
    nifmInitialize(NifmServiceType_User);
    load_settings();
    SDL_Window *win = SDL_CreateWindow("NXRec", 0, 0, 1280, 720, 0);
    g_ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    SDL_SetRenderDrawBlendMode(g_ren, SDL_BLENDMODE_BLEND);
    SDL_SetYUVConversionMode(SDL_YUV_CONVERSION_BT709);
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    PadState pad;
    padInitializeDefault(&pad);
    hidInitializeTouchScreen();
    if (!g_big || !g_mid || !g_small || !g_ren) goto quit;

    static Player player;
    SDL_Texture *tex = NULL;
    Touch touch = { 0 };
    bool playing = false, confirm = false, sharing = false, sockets = false, preparing = false;
    static char send_path[SHARE_MAX_FILES][256], send_name[SHARE_MAX_FILES][128];
    int send_seconds[SHARE_MAX_FILES] = { 0 }, send_count = 0, send_at = 0;
    static Cut cut;
    Edit edit = { false, false, -1, -1, 0, NULL };
    uint32_t note_until = 0;
    char playing_name[NX_NAME_MAX] = "", playing_path[256] = "";
    uint32_t done_at = 0;
    static uint8_t qr[qrcodegen_BUFFER_LEN_MAX], qr_temp[qrcodegen_BUFFER_LEN_MAX];
    char url[96] = "";
    const char *message = NULL;
    char title[160] = "";
    int osd = 0, top_at_touch = 0, frames_since_check = 0, settings_row = -1, pick_top_at_touch = 0;
    scan();
    if (g_view != VIEW_ALL) open_picker();

    while (appletMainLoop()) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {}
        padUpdate(&pad);
        u64 down = padGetButtonsDown(&pad);
        bool was_down = touch.down;
        read_touch(&touch);
        if (touch.down && !was_down) { top_at_touch = g_top; pick_top_at_touch = g_pick_top; }
        bool tap = touch.up && !touch.moved;

        if (playing) {
            if (edit.note && SDL_GetTicks() > note_until) edit.note = NULL;
#define NOTE(words) (edit.note = (words), note_until = SDL_GetTicks() + 2500)
            const int photo = photo_poll(false);
            if (photo) {
                NOTE(photo > 0 ? TR("Foto disimpan di videos/NXRec/Foto", "Photo saved in videos/NXRec/Foto")
                               : TR("Gagal menyimpan foto", "Could not save the photo"));
                osd = 240;
            }
            if (edit.saving) {                                   // copying the clip
                if ((down & (HidNpadButton_B | HidNpadButton_Plus)) || (osd && tap && touch.x < 120 && touch.y < 110)) {
                    cut_close(&cut, false);
                    edit.saving = false;
                    NOTE(TR("Dibatalkan", "Cancelled"));
                } else {
                    const int r = cut_step(&cut, 2 * 1024 * 1024);
                    edit.percent = r ? 100 : cut_percent(&cut);
                    if (r) {
                        edit.saving = false;
                        if (r > 0) edit.cutting = false;
                        NOTE(r > 0 ? TR("Klip tersimpan", "Clip saved")
                                   : TR("Gagal menyimpan (cek sisa SD)", "Could not save (check SD space)"));
                    }
                }
                draw_player(&player, tex, title, true, &edit);
                osd = 240;
                continue;
            }
            int tool = -1;                                       // 0 cut/save, 1 photo/end, 2 speed/start
            if (osd && tap && touch.y >= 24 && touch.y < 84)
                for (int i = 0; i < 3; i++)
                    if (touch.x >= TOOL_X(i) && touch.x < TOOL_X(i) + TOOL_W) tool = i;
            bool back = (down & HidNpadButton_B) || (osd && tap && touch.x < 120 && touch.y < 110);
            if (back && edit.cutting) {
                edit.cutting = false;
                back = false;
                down &= ~(u64)HidNpadButton_B;
                tap = false;
                osd = 240;
            }
            if (back || (down & HidNpadButton_Plus)) {
                player_close(&player);
                if (tex) SDL_DestroyTexture(tex);
                tex = NULL;
                playing = false;
                appletSetMediaPlaybackState(false);
                scan();
                if (down & HidNpadButton_Plus) break;
                continue;
            }
            bool pause = down & HidNpadButton_X;
            int64_t pos = player.pos_ms < 0 ? player.skip_ms : player.pos_ms;
            int jump = 0;
            const int small = edit.cutting ? 1000 : 10000, big = edit.cutting ? 10000 : 60000;
            if (down & HidNpadButton_AnyLeft)  jump = -small;
            if (down & HidNpadButton_AnyRight) jump = small;
            if (down & HidNpadButton_L)        jump = -big;
            if (down & HidNpadButton_R)        jump = big;
            bool save = false;
            if (edit.cutting) {
                if ((down & HidNpadButton_ZL) || tool == 2) { edit.from = pos; if (edit.to >= 0 && edit.to <= pos) edit.to = -1; }
                if ((down & HidNpadButton_ZR) || tool == 1) { edit.to = pos; if (edit.from >= pos) edit.from = -1; }
                save = (down & HidNpadButton_A) || tool == 0;
            } else {
                if ((down & HidNpadButton_Y) || tool == 2) {
                    player.speed = player.speed == 100 ? 200 : player.speed == 200 ? 50 : 100;
                    player_seek(&player, pos);                   // drop what was queued at the old speed
                    osd = 240;
                }
                if ((down & HidNpadButton_ZR) || tool == 1) {
                    char base[NX_NAME_MAX];
                    snprintf(base, sizeof(base), "%.*s", (int)(strlen(base_name(playing_name)) - 4), base_name(playing_name));
                    if (photo_start(player.frame, VIDEO_DIR "/Foto", base, (int)pos))
                        NOTE(TR("Menyimpan foto...", "Saving the photo..."));
                }
                if ((down & HidNpadButton_Minus) || tool == 0) {
                    edit.cutting = true;
                    edit.from = edit.to = -1;
                    player_pause(&player, true);
                    osd = 240;
                }
                // one press shows the controls, the next clears the screen again
                if (down & HidNpadButton_A) {
                    if (player.ended) pause = true;
                    else              osd = osd ? 0 : 240;
                }
            }
            if (save) {
                appletSetMediaPlaybackState(true);       // stay on while the clip is copied
                const int64_t from = edit.from < 0 ? 0 : edit.from, to = edit.to < 0 ? player.dur_ms : edit.to;
                char target[512];
                if ((edit.from < 0 && edit.to < 0) || to - from < 1000) {
                    NOTE(TR("Tentukan Awal atau Akhir dulu (min. 1 dtk)", "Set Start or End first (at least 1 s)"));
                } else {
                    clip_path(target, sizeof(target), playing_name, from);
                    player_pause(&player, true);
                    if (cut_begin(&cut, playing_path, target, from, to)) { edit.saving = true; edit.percent = 0; }
                    else NOTE(TR("File tidak bisa dibuka", "Cannot open the file"));
                }
            }
            if (tap && tool < 0) {
                int dy = touch.y - 360;
                bool middle = dy > -70 && dy < 70;
                if (player.ended) pause = true;
                else if (!osd) osd = 240;
                else if (middle && touch.x >= 570 && touch.x < 710) pause = true;
                else if (middle && touch.x >= 390 && touch.x < 490) jump = -small;
                else if (middle && touch.x >= 790 && touch.x < 890) jump = small;
                else if (touch.y > 100 && touch.y < 610 && !edit.cutting) osd = 0;
            }
            if (touch.up && touch.start_y >= 610 && osd && player.dur_ms) {      // tap or drag on the bar
                int64_t to = player.dur_ms * (touch.x - 190) / 900;
                player_seek(&player, to < 0 ? 0 : to);
                osd = 240;
            }
            if (jump) { player_seek(&player, pos + jump); osd = 240; }
            if (pause) {
                if (player.ended) player_seek(&player, 0);
                else              player_pause(&player, !player.paused);
                osd = 240;
            }

            if (player_update(&player)) {
                const AVFrame *f = player.frame;
                if (f->format == AV_PIX_FMT_YUV420P || f->format == AV_PIX_FMT_YUVJ420P) {
                    if (!tex) tex = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_IYUV, SDL_TEXTUREACCESS_STREAMING,
                                                      f->width, f->height);
                    SDL_UpdateYUVTexture(tex, NULL, f->data[0], f->linesize[0], f->data[1], f->linesize[1],
                                         f->data[2], f->linesize[2]);
                }
            }
            if (edit.cutting) osd = 240;
            else if (osd > 0 && !player.paused) osd--;
            // the console may sleep while the video is paused or has ended
            static int awake = -1;
            if (awake != !player.paused) { awake = !player.paused; appletSetMediaPlaybackState(awake); }
            draw_player(&player, tex, title, osd > 0, &edit);
            continue;
        }

        if (preparing) {
            if ((down & (HidNpadButton_B | HidNpadButton_Plus)) || (tap && foot_action(touch.x, touch.y) == ACT_BACK)) {
                preparing = false;
                share_reset();
                for (int i = 0; i < SHARE_MAX_FILES; i++) mp4_free(&g_mp4[i]);
                appletSetMediaPlaybackState(false);
                continue;
            }
            const int state = mp4_step(&g_mp4[send_at], 3 * 1024 * 1024);
            if (!state) {
                draw_prepare(title, (send_at * 100 + mp4_percent(&g_mp4[send_at])) / send_count);
                continue;
            }
            if (state > 0) {
                static uint8_t y[THUMB_W * THUMB_H], u[THUMB_W * THUMB_H / 4], v[THUMB_W * THUMB_H / 4];
                const bool pic = thumb_decode(send_path[send_at], y, u, v);
                share_add(&g_mp4[send_at], send_name[send_at], send_seconds[send_at], pic ? y : NULL, u, v, THUMB_W, THUMB_H);
                if (++send_at < send_count) {
                    if (mp4_begin(&g_mp4[send_at], send_path[send_at])) continue;
                }
            }
            preparing = false;
            u32 ip = 0, secret = 0;
            randomGet(&secret, sizeof(secret));
            if (state < 0 || send_at < send_count) {
                message = TR("Ada file yang tidak bisa diubah ke MP4", "A file cannot be turned into MP4");
            } else if (R_FAILED(nifmGetCurrentIpAddress(&ip)) || !ip) {
                message = TR("Wi-Fi belum terhubung (matikan mode pesawat)", "Wi-Fi is not connected (turn off airplane mode)");
            } else if (!share_start(secret, g_lang)) {
                message = TR("Server tidak bisa dijalankan", "Could not start the server");
            } else {
                const uint8_t *q = (const uint8_t *)&ip;
                snprintf(url, sizeof(url), "http://%u.%u.%u.%u:%d/%s", q[0], q[1], q[2], q[3], g_share.port, g_share.token);
                if (qrcodegen_encodeText(url, qr_temp, qr, qrcodegen_Ecc_MEDIUM, qrcodegen_VERSION_MIN,
                                         qrcodegen_VERSION_MAX, qrcodegen_Mask_AUTO, true)) {
                    sharing = true;
                    done_at = 0;
                    g_selecting = g_marks = 0;
                    continue;
                }
            }
            share_reset();
            for (int i = 0; i < SHARE_MAX_FILES; i++) mp4_free(&g_mp4[i]);
            appletSetMediaPlaybackState(false);
            continue;
        }

        if (sharing) {
            bool leave = (down & (HidNpadButton_B | HidNpadButton_Plus)) || (tap && foot_action(touch.x, touch.y) == ACT_BACK);
            if (g_autodel && SDL_AtomicGet(&g_share.done)) {
                if (!done_at) done_at = SDL_GetTicks() + 1;
                else if (SDL_GetTicks() - done_at > 2000) leave = true;
            }
            if (leave) {
                share_stop();
                int removed = 0, failed = 0;
                read_current();
                for (int i = 0; g_autodel && i < g_share.count; i++) {
                    Item probe = { 0 };
                    snprintf(probe.name, sizeof(probe.name), "%s", nx_base(send_path[i]));
                    if (!SDL_AtomicGet(&g_share.file[i].done) || is_recording(&probe) || is_locked(probe.name)) continue;
                    if (remove(send_path[i]) == 0) removed++;
                    else                           failed++;
                }
                share_reset();
                for (int i = 0; i < SHARE_MAX_FILES; i++) mp4_free(&g_mp4[i]);
                sharing = false;
                appletSetMediaPlaybackState(false);
                if (removed || failed) {
                    message = failed ? TR("Terkirim, tetapi ada yang gagal dihapus", "Sent, but some could not be deleted")
                                     : TR("Terkirim, dan sudah dihapus dari Switch", "Sent, and deleted from the Switch");
                    scan();
                    if (g_view != VIEW_ALL && !g_count) open_picker();
                }
                continue;
            }
            draw_share(qr, url, title);
            continue;
        }

        if (++frames_since_check >= 120) { frames_since_check = 0; read_current(); }
        if (g_choose >= 0) {                                   // the list of one setting
            int pick = -1;
            const int count = setting_count(g_choose);
            if (down & (HidNpadButton_B | HidNpadButton_Minus | HidNpadButton_Plus)) g_choose = -1;
            else if (down & HidNpadButton_AnyUp)   g_choice = (g_choice + count - 1) % count;
            else if (down & HidNpadButton_AnyDown) g_choice = (g_choice + 1) % count;
            else if (down & HidNpadButton_A)       pick = g_choice;
            else if (tap) {
                const int y = choice_top() + 58;
                if (touch.x >= LIST_X && touch.x < LIST_X + LIST_W && touch.y >= y && (touch.y - y) / VIEW_STEP < count)
                    pick = (touch.y - y) / VIEW_STEP;
                else g_choose = -1;
            }
            if (pick >= 0) {
                set_setting(g_choose, pick);
                g_choose = -1;
            }
            draw_grid(false, NULL, settings_row);
            load_one_thumb();
            continue;
        }
        if (settings_row >= 0) {
            bool change = false;
            if (down & (HidNpadButton_B | HidNpadButton_Minus | HidNpadButton_Plus)) settings_row = -1;
            else if (down & HidNpadButton_AnyUp)   settings_row = (settings_row + SET_ROWS - 1) % SET_ROWS;
            else if (down & HidNpadButton_AnyDown) settings_row = (settings_row + 1) % SET_ROWS;
            else if (down & HidNpadButton_A)       change = true;
            else if (tap) {
                if (touch.x >= PANEL_W || (touch.y >= FOOT_Y - 8 && touch.x < 180)) settings_row = -1;
                else if (touch.y >= SET_Y && (touch.y - SET_Y) / SET_STEP < SET_ROWS) {
                    settings_row = (touch.y - SET_Y) / SET_STEP;
                    change = true;
                } else if (touch.y >= FOOT_Y - 8) change = true;
            }
            if (change) {
                if (setting_count(settings_row) == 2) set_setting(settings_row, !*setting_value(settings_row));
                else {
                    g_choose = settings_row;
                    g_choice = *setting_value(settings_row);
                }
            }
            draw_grid(false, NULL, settings_row);
            load_one_thumb();
            continue;
        }

        if (g_menu_row >= 0) {
            int pick = -1;
            if (down & (HidNpadButton_B | HidNpadButton_StickR | HidNpadButton_Plus)) g_menu_row = -1;
            else if (down & HidNpadButton_AnyUp)   g_menu_row = (g_menu_row + VIEW_MODES - 1) % VIEW_MODES;
            else if (down & HidNpadButton_AnyDown) g_menu_row = (g_menu_row + 1) % VIEW_MODES;
            else if (down & HidNpadButton_A)       pick = g_menu_row;
            else if (tap) {
                if (touch.x >= VIEW_X && touch.y >= 64 && (touch.y - 64) / VIEW_STEP < VIEW_MODES) pick = (touch.y - 64) / VIEW_STEP;
                else g_menu_row = -1;
            }
            if (pick >= 0) {
                g_view = pick;
                g_menu_row = -1;
                g_group_count = g_group = 0;    // months and games do not share positions
                g_sel = g_top = 0;
                g_picking = 0;
                g_selecting = g_marks = 0;
                save_settings();
                show_view();
                if (g_view != VIEW_ALL) open_picker();
            }
            draw_grid(false, NULL, -1);
            load_one_thumb();
            continue;
        }
        if (!confirm && ((down & HidNpadButton_StickR) || (tap && touch.y < 64 && touch.x >= VIEW_X))) {
            g_menu_row = g_view;
            message = NULL;
            continue;
        }

        if (g_picking) {
            bool open = down & HidNpadButton_A, settings = down & HidNpadButton_Minus;
            if (down & HidNpadButton_Plus) break;
            if (down || tap) message = NULL;
            if (down & HidNpadButton_AnyUp)    pick_select(g_pick - 1);
            if (down & HidNpadButton_AnyDown)  pick_select(g_pick + 1);
            if (down & HidNpadButton_AnyLeft)  pick_select(g_pick - PICK_ROWS);
            if (down & HidNpadButton_AnyRight) pick_select(g_pick + PICK_ROWS);
            if (touch.down && touch.moved && g_group_count > PICK_ROWS) {        // swipe to scroll
                int top = pick_top_at_touch + (touch.start_y - touch.y) / PICK_STEP;
                int max = g_group_count - PICK_ROWS;
                g_pick_top = top < 0 ? 0 : top > max ? max : top;
                if (g_pick < g_pick_top) g_pick = g_pick_top;
                if (g_pick >= g_pick_top + PICK_ROWS) g_pick = g_pick_top + PICK_ROWS - 1;
            }
            const int act = tap ? foot_action(touch.x, touch.y) : ACT_NONE;
            if (act) {
                if (act == ACT_OPEN)          open = true;
                else if (act == ACT_EXIT)     break;
                else if (act == ACT_SETTINGS) settings = true;
            } else if (tap && touch.y >= PICK_Y) {
                int row = g_pick_top + (touch.y - PICK_Y) / PICK_STEP;
                if (row < g_group_count && row < g_pick_top + PICK_ROWS) { g_pick = row; open = true; }
            }
            if (settings) { settings_row = 0; message = NULL; }
            else if (open) open_entry();
            draw_grid(false, message, -1);
            continue;
        }

        bool play = false, ask = false, send = false;
        if (confirm) {
            bool yes = (down & HidNpadButton_A) || (tap && touch.y >= 390 && touch.y < 452 && touch.x >= 370 && touch.x < 620);
            bool no = (down & HidNpadButton_B) || (tap && touch.y >= 390 && touch.y < 452 && touch.x >= 660 && touch.x < 910);
            if (yes) {
                char path[256];
                read_current();
                if (!is_current()) {
                    item_path(path, sizeof(path), g_sel);
                    message = remove(path) == 0 ? NULL : TR("Gagal menghapus", "Could not delete");
                    uint64_t entry = g_group_count ? g_groups[g_group] : 0;
                    scan();
                    // that was the last video of this month or game: back to the list
                    if (g_view != VIEW_ALL && (!g_group_count || g_groups[g_group] != entry)) open_picker();
                }
            }
            if (yes || no) confirm = false;
        } else {
            if (down & HidNpadButton_Plus) break;
            if (down || tap) message = NULL;
            if (down & HidNpadButton_AnyUp)    select_item(g_sel - COLS);
            if (down & HidNpadButton_AnyDown)  select_item(g_sel + COLS);
            if (down & HidNpadButton_AnyLeft)  select_item(g_sel - 1);
            if (down & HidNpadButton_AnyRight) select_item(g_sel + 1);
            if (down & HidNpadButton_L)        select_item(g_sel - SHOWN);
            if (down & HidNpadButton_R)        select_item(g_sel + SHOWN);
            if (down & HidNpadButton_A) play = true;
            if (down & HidNpadButton_X) ask = true;
            if (down & HidNpadButton_Y) send = true;
            bool settings = down & HidNpadButton_Minus, choose = down & HidNpadButton_ZL;
            bool lock = down & HidNpadButton_ZR, back_key = down & HidNpadButton_B;
            if (touch.down && touch.moved && g_count > SHOWN) {          // swipe to scroll
                clamp_top(top_at_touch + (touch.start_y - touch.y) / (GRIDS[g_grid].cell_h / 2) * COLS);
                if (g_sel < g_top) g_sel = g_top;
                if (g_sel >= g_top + SHOWN) g_sel = g_top + SHOWN - 1;
            }
            const Grid *gr = &GRIDS[g_grid];
            const int act = tap ? foot_action(touch.x, touch.y) : ACT_NONE;
            if (act) {
                if (act == ACT_OPEN)          play = true;
                else if (act == ACT_DELETE)   ask = true;
                else if (act == ACT_SEND)     send = true;
                else if (act == ACT_SETTINGS) settings = true;
                else if (act == ACT_BACK)     back_key = true;
                else if (act == ACT_SELECT)   choose = true;
                else if (act == ACT_LOCK)     lock = true;
                else break;
            } else if (tap && touch.x >= GRID_X && touch.y >= GRID_Y && (touch.x - GRID_X) / gr->cell_w < COLS) {
                int i = g_top + (touch.y - GRID_Y) / gr->cell_h * COLS + (touch.x - GRID_X) / gr->cell_w;
                if (i < g_count && i < g_top + SHOWN) { g_sel = i; play = true; }
            }
            if (settings) { settings_row = 0; message = NULL; }
            if (g_selecting) {                   // A marks, Y sends what is marked
                if (play && g_count && !is_current() && !toggle_mark(g_items[g_sel].name))
                    message = TR("Maksimal 10 video", "10 videos at most");
                play = ask = false;
                if (back_key || choose) g_selecting = g_marks = 0;
            } else {
                if (back_key && g_view != VIEW_ALL) { open_picker(); continue; }
                if (choose && g_count) { g_selecting = 1; g_marks = 0; }
                if (lock && g_count && !is_current()) toggle_lock(g_items[g_sel].name);
            }
        }
        if (ask && g_count && is_locked(g_items[g_sel].name)) {
            message = TR("Video terkunci, buka dulu dengan ZR", "This video is locked, press ZR to unlock");
            ask = false;
        }
        if (ask && g_count && !is_current()) confirm = true;
        if (send && g_count && (g_selecting ? g_marks > 0 : !is_current())) {
            u32 ip = 0;
            if (!sockets) {                  // bigger network buffers than usual: much faster sending
                SocketInitConfig config = *socketGetDefaultInitConfig();
                config.tcp_tx_buf_size = 0x40000;
                config.tcp_tx_buf_max_size = 0x100000;
                config.tcp_rx_buf_size = 0x10000;
                config.tcp_rx_buf_max_size = 0x40000;
                config.sb_efficiency = 8;
                config.num_bsd_sessions = 8;
                sockets = R_SUCCEEDED(socketInitialize(&config)) || R_SUCCEEDED(socketInitializeDefault());
            }
            send_count = g_selecting ? g_marks : 1;
            for (int i = 0; i < send_count; i++) {
                const char *item = g_selecting ? g_mark[i] : g_items[g_sel].name;
                const char *base = nx_base(item);
                snprintf(send_path[i], sizeof(send_path[i]), VIDEO_DIR "/%s", item);
                snprintf(send_name[i], sizeof(send_name[i]), "%.*s.mp4", (int)(strlen(base) - 4), base);
                send_seconds[i] = mkv_seconds(send_path[i]);
            }
            send_at = 0;
            share_reset();
            if (!sockets || R_FAILED(nifmGetCurrentIpAddress(&ip)) || !ip) {
                message = TR("Wi-Fi belum terhubung (matikan mode pesawat)", "Wi-Fi is not connected (turn off airplane mode)");
            } else if (!mp4_begin(&g_mp4[0], send_path[0])) {
                message = TR("File tidak bisa dibuka", "Cannot open the file");
            } else {
                if (send_count == 1) video_title(title, sizeof(title), g_selecting ? g_mark[0] : g_items[g_sel].name);
                else                 snprintf(title, sizeof(title), "%d video", send_count);
                preparing = true;
                message = NULL;
                appletSetMediaPlaybackState(true);
                continue;
            }
        }
        if (play && g_count && !is_current()) {
            char path[256];
            item_path(path, sizeof(path), g_sel);
            if (player_open(&player, path)) {
                if (!player.dur_ms) player.dur_ms = g_items[g_sel].size / 640;   // unfinished file: estimate
                video_title(title, sizeof(title), g_items[g_sel].name);
                snprintf(playing_name, sizeof(playing_name), "%s", g_items[g_sel].name);
                snprintf(playing_path, sizeof(playing_path), "%s", path);
                edit = (Edit){ false, false, -1, -1, 0, NULL };
                playing = true;
                osd = 240;
                message = NULL;
                appletSetMediaPlaybackState(true);       // keep the screen on
                continue;
            }
            message = g_player_error;
        }
        draw_grid(confirm, message, -1);
        load_one_thumb();
    }
    if (playing) player_close(&player);
    photo_poll(true);                                    // finish the file before quitting
    cut_close(&cut, false);
    share_reset();
    for (int i = 0; i < SHARE_MAX_FILES; i++) mp4_free(&g_mp4[i]);
    if (sockets) socketExit();

quit:
    nifmExit();
    plExit();
    TTF_Quit();
    SDL_Quit();
    return 0;
}
