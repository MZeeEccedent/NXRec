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
#define VERSION "v0.7.3 - MZee"
#define SLOTS 48
#define FOOT_Y 668

enum { LAYOUT_GRID, LAYOUT_FOLDER, LAYOUT_LIST };
static int g_layout, g_size, g_oldest;       // g_size: 0 five columns, 1 four, 2 three
static int g_theme, g_accent, g_autodel;     // theme: 0 dark, 1 light, 2 OLED black
static int g_folder_by = BY_GAME;            // what a folder stands for

static int      g_type, g_by;                // the filter
static uint64_t g_key;                       // the chosen game or month
static bool     g_in_folder;
static int      g_sel, g_top;                // in the items, or in the folders
static char     g_current[NX_NAME_MAX];      // file the recorder is writing
static SDL_Renderer *g_ren;
static TTF_Font     *g_big, *g_mid, *g_small, *g_icon;   // g_icon: the system's button symbols
static Mp4      g_mp4[SHARE_MAX_FILES];      // one for each recording being sent
static uint64_t g_used_bytes;
static int64_t  g_free_bytes = -1;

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

static void month_label(char *out, size_t n, uint64_t key) {
    static const char *const id[12] = { "Januari", "Februari", "Maret", "April", "Mei", "Juni", "Juli",
                                        "Agustus", "September", "Oktober", "November", "Desember" };
    static const char *const en[12] = { "January", "February", "March", "April", "May", "June", "July",
                                        "August", "September", "October", "November", "December" };
    if (key) snprintf(out, n, "%s %d", TR(id[key % 100 - 1], en[key % 100 - 1]), (int)(key / 100));
    else     snprintf(out, n, "%s", TR("Lainnya", "Other"));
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


// ---- items ----
static void item_path(char *out, size_t n, const char *name) { snprintf(out, n, VIDEO_DIR "/%s", name); }
static int is_recording(const Item *it) { return strcmp(base_name(it->name), g_current) == 0; }

static int marks(void) {
    int n = 0;
    for (int i = 0; i < g_count; i++) n += g_items[i].marked;
    return n;
}

static void measure_storage(void) {
    g_used_bytes = 0;
    for (int i = 0; i < g_total; i++) {
        char path[256];
        struct stat st;
        item_path(path, sizeof(path), g_all[i].name);
        if (stat(path, &st) == 0) g_used_bytes += st.st_size;
    }
    struct statvfs vfs;
    g_free_bytes = statvfs("sdmc:/", &vfs) == 0 ? (int64_t)vfs.f_bavail * vfs.f_frsize : -1;
}

// Folders are on screen: the folder layout, before one is opened.
static bool at_folders(void) { return g_layout == LAYOUT_FOLDER && !g_in_folder; }
static int  entries(void) { return at_folders() ? g_group_count : g_count; }

static void clamp_sel(void) {
    if (g_sel >= entries()) g_sel = entries() - 1;
    if (g_sel < 0) g_sel = 0;
}

// Rebuilds what is shown from the filter.
static void show(void) {
    if (at_folders()) {
        library_groups(g_folder_by, g_type);
        g_count = 0;
    } else {
        library_view(g_type, g_by, g_key, g_oldest);
        for (int i = 0; i < g_count; i++) {
            Item *it = &g_items[i];
            char path[256];
            struct stat st;
            item_path(path, sizeof(path), it->name);
            it->size = stat(path, &st) == 0 ? (uint64_t)st.st_size : 0;
            it->seconds = it->photo || is_recording(it) ? 0 : mkv_seconds(path);
        }
    }
    clamp_sel();
}

static void scan(void) {
    read_current();
    library_scan(VIDEO_DIR);
    show();
    measure_storage();
}

static void go_top(void) {
    g_sel = g_top = 0;
    show();
}

static void group_name(char *out, size_t n, int by, uint64_t key) {
    if (by == BY_GAME) snprintf(out, n, "%s", game_label(key));
    else               month_label(out, n, key);
}

static void filter_name(char *out, size_t n) {
    const char *type = g_type == TYPE_VIDEO ? TR("Video", "Videos") : g_type == TYPE_PHOTO ? TR("Foto", "Photos") : NULL;
    if (g_by != BY_NONE) {
        char name[96];
        group_name(name, sizeof(name), g_by, g_key);
        snprintf(out, n, type ? "%s  \u00B7  %s" : "%s", name, type);
    } else if (at_folders()) {
        snprintf(out, n, "%s", type ? type : g_folder_by == BY_GAME ? TR("Folder game", "Game folders") : TR("Folder bulan", "Month folders"));
    } else {
        snprintf(out, n, "%s", type ? type : TR("Semua", "All"));
    }
}

static void video_title(char *out, size_t n, const char *name) {
    NxName f;
    char when[64];
    if (item_parse(name, &f, NULL)) {
        snprintf(when, sizeof(when), "%02d/%02d  %02d:%02d:%02d", f.day, f.month, f.hour, f.min, f.sec);
        if (f.game || f.title[0])
            snprintf(out, n, "%.80s  \u00B7  %s", f.title[0] ? f.title : game_label(f.game), when);
        else
            snprintf(out, n, "%s", when);
    } else {
        snprintf(out, n, "%s", base_name(name));
    }
}

// ---- settings file ----
static void save_settings(void) {
    mkdir("sdmc:/config", 0777);
    mkdir("sdmc:/config/nxrec", 0777);
    FILE *f = fopen("sdmc:/config/nxrec/gallery2.txt", "w");
    if (f) {
        fprintf(f, "%d %d %d %d %d %d %d\n", g_layout, g_size, g_oldest, g_theme, g_accent, g_autodel, g_folder_by);
        fclose(f);
    }
    f = fopen("sdmc:/config/nxrec/lang.txt", "w");
    if (f) { fprintf(f, "%d\n", g_lang); fclose(f); }
}

static int within(int v, int low, int high) { return v < low || v > high ? low : v; }

static void load_settings(void) {
    FILE *f = fopen("sdmc:/config/nxrec/lang.txt", "r");
    if (f) {
        if (fscanf(f, "%d", &g_lang) != 1 || g_lang != 1) g_lang = 0;
        fclose(f);
    }
    int a, b, c, d, e, x, y;
    if ((f = fopen("sdmc:/config/nxrec/gallery2.txt", "r"))) {
        if (fscanf(f, "%d %d %d %d %d %d %d", &a, &b, &c, &d, &e, &x, &y) == 7) {
            g_layout = within(a, 0, 2);
            g_size = within(b, 0, 2);
            g_oldest = c == 1;
            g_theme = within(d, 0, 2);
            g_accent = within(e, 0, 2);
            g_autodel = x == 1;
            g_folder_by = y == BY_MONTH ? BY_MONTH : BY_GAME;
        }
        fclose(f);
    } else if ((f = fopen("sdmc:/config/nxrec/gallery.txt", "r"))) {     // keep the look chosen before 0.7
        if (fscanf(f, "%d %d %d %d %d %d", &a, &b, &c, &d, &e, &x) == 6) {
            g_oldest = c == 1;
            g_theme = within(d, 0, 2);
            g_accent = within(e, 0, 2);
            g_autodel = x == 1;
        }
        fclose(f);
    }
}

// ---- where things are ----
typedef struct { int x, y, w, h, cols, rows, cell_w, cell_h; } Layout;

// narrow: a side panel takes the right part of the screen.
static Layout layout(bool narrow) {
    Layout l = { 24, 80, narrow ? 912 : 1232, 576, 0, 0, 0, 0 };
    const int gap = 8;
    if (at_folders()) {
        l.cols = narrow ? 4 : 5;
        l.cell_w = l.w / l.cols;
        l.cell_h = 190;
    } else if (g_layout == LAYOUT_LIST) {
        l.cols = 1;
        l.cell_w = l.w;
        l.cell_h = 72;
    } else {
        l.cols = 5 - g_size - (narrow ? 1 : 0);
        if (l.cols < 2) l.cols = 2;
        l.cell_w = l.w / l.cols;
        l.cell_h = (l.cell_w - gap) * 9 / 16 + gap;
    }
    l.rows = l.h / l.cell_h;
    return l;
}

// Keeps the selection on screen; the view scrolls a whole row at a time.
static void follow(const Layout *l) {
    const int row = g_sel / l->cols;
    int top = g_top / l->cols;
    if (row < top) top = row;
    if (row >= top + l->rows) top = row - l->rows + 1;
    const int last = (entries() + l->cols - 1) / l->cols - l->rows;
    if (top > last) top = last;
    g_top = (top < 0 ? 0 : top) * l->cols;
}

static void select_entry(const Layout *l, int i) {
    if (!entries()) return;
    g_sel = i < 0 ? 0 : i >= entries() ? entries() - 1 : i;
    follow(l);
}

// ---- pictures ----
static Thumb *find_thumb(const char *name) {
    for (int i = 0; i < SLOTS; i++)
        if (g_thumbs[i].used && !strcmp(g_thumbs[i].name, name)) return &g_thumbs[i];
    return NULL;
}

static SDL_Texture *yuv_texture(const uint8_t *y, const uint8_t *u, const uint8_t *v) {
    SDL_Texture *t = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_IYUV, SDL_TEXTUREACCESS_STREAMING, THUMB_W, THUMB_H);
    if (t) SDL_UpdateYUVTexture(t, NULL, y, THUMB_W, u, THUMB_W / 2, v, THUMB_W / 2);
    return t;
}

static uint8_t g_y[THUMB_W * THUMB_H], g_u[THUMB_W * THUMB_H / 4], g_v[THUMB_W * THUMB_H / 4];

static SDL_Texture *item_picture(const char *name, bool photo) {
    char path[256];
    item_path(path, sizeof(path), name);
    if (!photo) return thumb_decode(path, g_y, g_u, g_v) ? yuv_texture(g_y, g_u, g_v) : NULL;
    SDL_Surface *full = photo_load(path);
    SDL_Surface *small = full ? SDL_CreateRGBSurfaceWithFormat(0, THUMB_W, THUMB_H, 24, SDL_PIXELFORMAT_BGR24) : NULL;
    SDL_Texture *t = NULL;
    if (small && SDL_BlitScaled(full, NULL, small, NULL) == 0) t = SDL_CreateTextureFromSurface(g_ren, small);
    SDL_FreeSurface(small);
    SDL_FreeSurface(full);
    return t;
}

// Loads at most one missing picture per frame so the screen stays responsive.
static bool load_thumb(const char *name, bool photo) {
    if (find_thumb(name)) return false;
    Thumb *slot = &g_thumbs[0];
    for (int k = 1; k < SLOTS; k++)
        if (g_thumbs[k].used < slot->used) slot = &g_thumbs[k];
    if (slot->tex) SDL_DestroyTexture(slot->tex);
    snprintf(slot->name, sizeof(slot->name), "%s", name);
    slot->used = SDL_GetTicks() + 1;
    slot->tex = item_picture(name, photo);       // a failed one keeps its slot, no retry
    return true;
}

// The newest item of a folder stands on its cover.
static const Item *folder_cover(uint64_t key) {
    for (int i = 0; i < g_total; i++)
        if (type_fits(&g_all[i], g_type) && key_of(g_all[i].name, g_folder_by) == key) return &g_all[i];
    return NULL;
}

static void load_one_thumb(const Layout *l) {
    for (int i = g_top; i < entries() && i < g_top + l->cols * l->rows; i++) {
        const Item *it = at_folders() ? folder_cover(g_groups[i]) : &g_items[i];
        if (it && !is_recording(it) && load_thumb(it->name, it->photo)) return;
    }
}

static void draw_picture(const char *name, int x, int y, int w, int h) {
    fill(x, y, w, h, TH.field);
    const Thumb *t = find_thumb(name);
    if (t && t->tex) {
        SDL_Rect dst = { x, y, w, h };
        SDL_RenderCopy(g_ren, t->tex, NULL, &dst);
    }
}

// ---- button hints: at the bottom, and as a bar over pictures. Touching one presses it. ----
typedef struct { u64 key; const char *icon, *alt, *label; } Hint;   // alt: if the symbol font is missing
typedef struct { int x0, x1, y0, y1; u64 key; } Zone;
static Zone g_zone[12];
static int  g_zones;

#define H_A(t)     { HidNpadButton_A,     "\uE0E0", "A",  t }
#define H_B(t)     { HidNpadButton_B,     "\uE0E1", "B",  t }
#define H_X(t)     { HidNpadButton_X,     "\uE0E2", "X",  t }
#define H_Y(t)     { HidNpadButton_Y,     "\uE0E3", "Y",  t }
#define H_ZL(t)    { HidNpadButton_ZL,    "\uE0E6", "ZL", t }
#define H_ZR(t)    { HidNpadButton_ZR,    "\uE0E7", "ZR", t }
#define H_PLUS(t)  { HidNpadButton_Plus,  "\uE0B5", "+",  t }
#define H_MINUS(t) { HidNpadButton_Minus, "\uE0B6", "-",  t }

// Draws one symbol and label at x; returns the width used.
static int hint(int x, int y, SDL_Color c, const Hint *h, bool paint) {
    TTF_Font *f = g_icon ? g_icon : g_small;
    const char *icon = g_icon ? h->icon : h->alt;
    int iw = text_width(f, icon), tw = text_width(g_small, h->label);
    if (paint) {
        if (g_icon) text(f, x, y - ink_middle(f, 0xE0E0), c, icon);
        else        mid_text(f, x, y, c, icon);
        mid_text(g_small, x + iw + 7, y, c, h->label);
    }
    return iw + 7 + tw;
}

static void add_zone(int x0, int x1, int y0, int y1, u64 key) {
    if (g_zones < 12) g_zone[g_zones++] = (Zone){ x0, x1, y0, y1, key };
}

static u64 zone_at(int x, int y) {
    for (int i = 0; i < g_zones; i++)
        if (x >= g_zone[i].x0 && x < g_zone[i].x1 && y >= g_zone[i].y0 && y < g_zone[i].y1) return g_zone[i].key;
    return 0;
}

static void draw_footer(const Hint *hints, int count) {
    fill(24, FOOT_Y - 4, 1232, 1, TH.field);
    int x = 1248;
    for (int i = count - 1; i >= 0; i--) {
        const int w = hint(0, 0, TH.text, &hints[i], false);
        x -= w;
        hint(x, FOOT_Y + 24, TH.text, &hints[i], true);
        add_zone(x - 13, x + w + 13, FOOT_Y - 8, 720, hints[i].key);
        x -= 26;
    }
}

// The same hints as pills on a dark bar, over a photo or video.
static void draw_bar(const Hint *hints, int count) {
    const SDL_Color shade = { 0, 0, 0, 165 }, pill = { 255, 255, 255, 30 };
    int total = 8;
    for (int i = 0; i < count; i++) total += hint(0, 0, WHITE, &hints[i], false) + 32 + 8;
    int x = 640 - total / 2;
    rbox(x, 640, total, 64, 32, shade);
    x += 8;
    for (int i = 0; i < count; i++) {
        const int w = hint(0, 0, WHITE, &hints[i], false) + 32;
        rbox(x, 648, w, 48, 24, pill);
        hint(x + 16, 672, WHITE, &hints[i], true);
        add_zone(x - 4, x + w + 4, 640, 712, hints[i].key);
        x += w + 8;
    }
}

static void draw_toast(const char *words, int y) {
    if (!words) return;
    const int w = text_width(g_small, words);
    const SDL_Color shade = { 0, 0, 0, 220 };
    rbox(640 - w / 2 - 20, y, w + 40, 40, 20, shade);
    mid_center(g_small, 640, y + 20, WHITE, words);
}

// ---- pop-up lists: filter, actions, settings, questions ----
enum { M_NONE, M_FILTER, M_GAMES, M_MONTHS, M_ACTIONS, M_SENDHOW, M_DELETE, M_INFO, M_SETTINGS, M_CHOICE, M_FPS60 };
enum { AT_CENTER, AT_LEFT, AT_RIGHT };
#define MENU_MAX (MAX_GROUPS + 8)
#define ROW_H 54
typedef struct { int id; bool on; char label[112], value[64]; } Row;   // on: the current choice
static struct { int kind, side, n, sel, top, setting; char title[96]; Row row[MENU_MAX]; } g_menu;

static void menu_open(int kind, int side, const char *title) {
    g_menu.kind = kind;
    g_menu.side = side;
    g_menu.n = g_menu.sel = g_menu.top = 0;
    snprintf(g_menu.title, sizeof(g_menu.title), "%s", title);
}

static Row *menu_add(int id, const char *label, const char *value) {
    if (g_menu.n >= MENU_MAX) return &g_menu.row[MENU_MAX - 1];
    Row *r = &g_menu.row[g_menu.n++];
    r->id = id;
    r->on = false;
    snprintf(r->label, sizeof(r->label), "%s", label);
    snprintf(r->value, sizeof(r->value), "%s", value ? value : "");
    return r;
}

static int menu_shown(void) { return g_menu.n < 9 ? g_menu.n : 9; }

static void menu_place(int *x, int *y, int *w, int *h) {
    *w = g_menu.side == AT_CENTER ? 560 : 440;
    *h = g_menu.side == AT_CENTER ? 72 + menu_shown() * ROW_H + 10 : 720;
    *x = g_menu.side == AT_CENTER ? 360 : g_menu.side == AT_LEFT ? 0 : 1280 - *w;
    *y = g_menu.side == AT_CENTER ? (720 - *h) / 2 : 0;
}

static void draw_menu(void) {
    if (g_menu.kind == M_NONE) return;
    int x, y, w, h;
    menu_place(&x, &y, &w, &h);
    g_zones = 0;                                      // what lies under the list cannot be touched
    box(0, 0, 1280, 720, 0, 0, 0, 120);
    if (g_menu.side == AT_CENTER) rbox(x, y, w, h, 22, TH.card);
    else                          fill(x, y, w, h, TH.card);
    char line[128];
    fit_text(line, sizeof(line), g_menu.title, g_big, w - 56);
    mid_text(g_big, x + 28, y + 40, TH.text, line);
    for (int i = 0; i < menu_shown(); i++) {
        const Row *r = &g_menu.row[g_menu.top + i];
        const int top = y + 72 + i * ROW_H;
        const bool sel = g_menu.top + i == g_menu.sel;
        if (sel) rbox(x + 12, top + 2, w - 24, ROW_H - 4, 14, ACCENT);
        else     fill(x + 28, top + ROW_H - 1, w - 56, 1, TH.field);
        const SDL_Color c = sel ? WHITE : TH.text;
        int room = w - 64;
        if (r->value[0]) {
            const int vw = text_width(g_small, r->value);
            mid_text(g_small, x + w - 30 - vw, top + ROW_H / 2, sel ? WHITE : TH.sub, r->value);
            room -= vw + 20;
        }
        if (r->on) {
            rbox(x + w - 40, top + ROW_H / 2 - 5, 10, 10, 5, sel ? WHITE : ACCENT);
            room -= 24;
        }
        fit_text(line, sizeof(line), r->label, g_mid, room);
        mid_text(g_mid, x + 30, top + ROW_H / 2, c, line);
    }
    if (g_menu.kind == M_SETTINGS) mid_text(g_small, x + 30, 692, TH.sub, VERSION);
}

// The id of the row picked, -2 if the list was closed, -1 otherwise.
static int menu_input(u64 down, bool tap, int tx, int ty) {
    int x, y, w, h;
    menu_place(&x, &y, &w, &h);
    if (down & (HidNpadButton_B | HidNpadButton_Plus)) return -2;
    if (!g_menu.n) return -1;
    if (down & HidNpadButton_AnyUp)   g_menu.sel = (g_menu.sel + g_menu.n - 1) % g_menu.n;
    if (down & HidNpadButton_AnyDown) g_menu.sel = (g_menu.sel + 1) % g_menu.n;
    if (g_menu.sel < g_menu.top) g_menu.top = g_menu.sel;
    if (g_menu.sel >= g_menu.top + menu_shown()) g_menu.top = g_menu.sel - menu_shown() + 1;
    if (down & HidNpadButton_A) return g_menu.row[g_menu.sel].id;
    if (tap) {
        if (tx < x || tx >= x + w || ty < y || ty >= y + h) return -2;
        const int i = (ty - y - 72) / ROW_H;
        if (ty >= y + 72 && i < menu_shown()) return g_menu.row[g_menu.sel = g_menu.top + i].id;
    }
    return -1;
}

// ---- settings: the rows depend on where they are opened ----
enum { SET_LAYOUT, SET_FOLDERBY, SET_SIZE, SET_SORT, SET_THEME, SET_ACCENT, SET_LANG, SET_AUTODEL };

static int *setting_value(int row) {
    int *const value[] = { &g_layout, &g_folder_by, &g_size, &g_oldest, &g_theme, &g_accent, &g_lang, &g_autodel };
    return value[row];
}

static int setting_count(int row) { return row == SET_LAYOUT || row == SET_SIZE || row == SET_THEME || row == SET_ACCENT ? 3 : 2; }
static int setting_first(int row) { return row == SET_FOLDERBY ? BY_GAME : 0; }

static const char *setting_name(int row) {
    const char *const name[] = { TR("Tampilan", "View"), TR("Folder per", "Folders by"), TR("Ukuran grid", "Grid size"),
        TR("Urutan", "Order"), TR("Tema", "Theme"), TR("Warna aksen", "Accent color"), TR("Bahasa", "Language"),
        TR("Hapus setelah terkirim", "Delete after sending") };
    return name[row];
}

static const char *choice_name(int row, int v) {
    switch (row) {
        case SET_LAYOUT:   return v == LAYOUT_GRID ? "Grid" : v == LAYOUT_FOLDER ? "Folder" : TR("Daftar", "List");
        case SET_FOLDERBY: return v == BY_GAME ? "Game" : TR("Bulan", "Month");
        case SET_SIZE:     return v == 0 ? TR("Kecil (5 kolom)", "Small (5 columns)") : v == 1 ? TR("Sedang (4 kolom)", "Medium (4 columns)")
                                                                                              : TR("Besar (3 kolom)", "Large (3 columns)");
        case SET_SORT:     return v ? TR("Terlama dulu", "Oldest first") : TR("Terbaru dulu", "Newest first");
        case SET_THEME:    return v == 0 ? TR("Gelap", "Dark") : v == 1 ? TR("Terang", "Light") : TR("Hitam OLED", "OLED black");
        case SET_ACCENT:   return v == 0 ? TR("Merah", "Red") : v == 1 ? TR("Biru", "Blue") : TR("Hijau", "Green");
        case SET_LANG:     return v ? "English" : "Indonesia";
        default:           return v ? TR("Ya", "Yes") : TR("Tidak", "No");
    }
}

// Inside a folder only what matters there; on the first page everything.
static void open_settings(int sel) {
    static const int home[] = { SET_LAYOUT, SET_FOLDERBY, SET_SIZE, SET_SORT, SET_THEME, SET_ACCENT, SET_LANG, SET_AUTODEL };
    static const int folder[] = { SET_SIZE, SET_SORT };
    menu_open(M_SETTINGS, AT_LEFT, g_in_folder ? TR("Pengaturan folder", "Folder settings") : TR("Pengaturan", "Settings"));
    const int *rows = g_in_folder ? folder : home;
    for (int i = 0; i < (g_in_folder ? 2 : 8); i++) {
        const int row = rows[i];
        if (row == SET_FOLDERBY && g_layout != LAYOUT_FOLDER) continue;
        if (row == SET_SIZE && g_layout == LAYOUT_LIST) continue;
        menu_add(row, setting_name(row), choice_name(row, *setting_value(row)));
    }
    g_menu.sel = sel < g_menu.n ? sel : 0;
}

static void open_choice(int row) {
    menu_open(M_CHOICE, AT_CENTER, setting_name(row));
    g_menu.setting = row;
    for (int i = 0; i < setting_count(row); i++) {
        const int v = setting_first(row) + i;
        menu_add(v, choice_name(row, v), NULL)->on = v == *setting_value(row);
        if (v == *setting_value(row)) g_menu.sel = i;
    }
}

static void set_setting(int row, int value) {
    *setting_value(row) = value;
    if (row == SET_LAYOUT || row == SET_FOLDERBY) {      // another arrangement: from the start
        g_in_folder = false;
        g_by = BY_NONE;
        g_sel = g_top = 0;
    }
    save_settings();
    show();
}

// ---- filter ----
enum { F_ALL, F_VIDEO, F_PHOTO, F_GAME, F_MONTH, F_SORT };

static void open_filter(void) {
    menu_open(M_FILTER, AT_RIGHT, "Filter");
    menu_add(F_ALL, TR("Semua", "All"), NULL)->on = g_type == TYPE_ALL && g_by == BY_NONE;
    menu_add(F_VIDEO, TR("Video saja", "Videos only"), NULL)->on = g_type == TYPE_VIDEO;
    menu_add(F_PHOTO, TR("Foto saja", "Photos only"), NULL)->on = g_type == TYPE_PHOTO;
    if (g_layout != LAYOUT_FOLDER) {                     // folders already sort by these
        menu_add(F_GAME, TR("Per game", "By game"), ">")->on = g_by == BY_GAME;
        menu_add(F_MONTH, TR("Per bulan", "By month"), ">")->on = g_by == BY_MONTH;
    }
    menu_add(F_SORT, TR("Urutan", "Order"), choice_name(SET_SORT, g_oldest));
}

static void open_groups(int by) {
    library_groups(by, g_type);
    menu_open(by == BY_GAME ? M_GAMES : M_MONTHS, AT_RIGHT, by == BY_GAME ? TR("Pilih game", "Choose a game") : TR("Pilih bulan", "Choose a month"));
    for (int k = 0; k < g_group_count; k++) {
        const int at = g_oldest && by == BY_MONTH ? g_group_count - 1 - k : k;
        char name[112], count[16];
        group_name(name, sizeof(name), by, g_groups[at]);
        snprintf(count, sizeof(count), "%d", g_group_size[at]);
        menu_add(at, name, count)->on = g_by == by && g_key == g_groups[at];
    }
}

// ---- the grid, the folders and the list ----
enum { MODE_BROWSE, MODE_SEND, MODE_DELETE };     // the last two: ticking items
static int g_mode;

static void item_date(char *out, size_t n, const char *name) {
    NxName f;
    if (item_parse(name, &f, NULL))
        snprintf(out, n, "%02d/%02d/%04d  %02d:%02d", f.day, f.month, f.year, f.hour, f.min);
    else
        snprintf(out, n, "-");
}

static void item_title(char *out, size_t n, const char *name) {
    NxName f;
    if (item_parse(name, &f, NULL) && (f.title[0] || f.game))
        snprintf(out, n, "%s", f.title[0] ? f.title : game_label(f.game));
    else
        snprintf(out, n, "%s", base_name(name));
}

static void tick(int x, int y, bool on) {
    rbox(x, y, 30, 30, 15, WHITE);
    rbox(x + 3, y + 3, 24, 24, 12, on ? ACCENT : TH.field);
}

static void length_of(char *out, size_t n, const Item *it) {
    if (it->photo)        snprintf(out, n, "%s", TR("Foto", "Photo"));
    else if (it->seconds) clock_text(out, n, it->seconds);
    else                  snprintf(out, n, "--:--");
}

// Frame rate of each recording seen, read once. Only one file is opened per screen drawn.
#define FPS_SLOTS 256
static struct { char name[NX_NAME_MAX]; int fps; } g_fps[FPS_SLOTS];
static int g_fps_next, g_fps_budget = 1;

static int fps_of(const Item *it, bool now) {
    if (it->photo || is_recording(it)) return 0;
    for (int i = 0; i < FPS_SLOTS; i++)
        if (!strcmp(g_fps[i].name, it->name)) return g_fps[i].fps;
    if (!now && g_fps_budget <= 0) return 0;
    g_fps_budget--;
    char path[256];
    item_path(path, sizeof(path), it->name);
    const int slot = g_fps_next++ % FPS_SLOTS;
    snprintf(g_fps[slot].name, sizeof(g_fps[slot].name), "%s", it->name);
    return g_fps[slot].fps = video_fps(path);
}

static void draw_tile(const Item *it, int x, int y, int w, int h, bool on) {
    const SDL_Color shade = { 0, 0, 0, 190 };
    char line[32];
    if (on) rbox(x - 4, y - 4, w + 8, h + 8, 12, ACCENT);
    draw_picture(it->name, x, y, w, h);
    round_corners(x, y, w, h, 8, on ? ACCENT : TH.bg);
    if (is_recording(it)) {
        mid_center(g_small, x + w / 2, y + h / 2, TH.text, TR("sedang direkam", "recording now"));
        return;
    }
    length_of(line, sizeof(line), it);
    int tw = text_width(g_small, line);
    rbox(x + w - tw - 20, y + h - 31, tw + 14, 26, 13, shade);
    mid_text(g_small, x + w - tw - 13, y + h - 18, WHITE, line);
    const int fps = fps_of(it, false);
    if (fps) {
        snprintf(line, sizeof(line), "%dfps", fps);
        rbox(x + 6, y + h - 31, text_width(g_small, line) + 14, 26, 13, fps == 60 ? ACCENT : shade);
        mid_text(g_small, x + 13, y + h - 18, WHITE, line);
    }
    if (g_mode != MODE_BROWSE) tick(x + 8, y + 8, it->marked);
    else if (strstr(it->name, " (clip)")) {
        const char *tag = g_lang ? "CLIP" : "KLIP";
        rbox(x + 6, y + 6, text_width(g_small, tag) + 16, 26, 13, shade);
        mid_text(g_small, x + 14, y + 19, WHITE, tag);
    }
    if (is_locked(it->name)) {
        const char *tag = TR("Terkunci", "Locked");
        tw = text_width(g_small, tag);
        rbox(x + w - tw - 20, y + 6, tw + 14, 26, 13, ACCENT);
        mid_text(g_small, x + w - tw - 13, y + 19, WHITE, tag);
    }
}

static void draw_row(const Item *it, int x, int y, int w, bool on) {
    char line[128], name[128];
    rbox(x, y, w, 66, 12, on ? ACCENT : TH.card);
    int tx = x + 8;
    if (g_mode != MODE_BROWSE) { tick(tx + 4, y + 18, it->marked); tx += 46; }
    draw_picture(it->name, tx, y + 6, 96, 54);
    const SDL_Color c = on ? WHITE : TH.text, s = on ? WHITE : TH.sub;
    item_title(name, sizeof(name), it->name);
    fit_text(line, sizeof(line), name, g_mid, w - 690);
    const int fps = fps_of(it, false);
    if (fps) {
        char rate[16];
        snprintf(rate, sizeof(rate), "%dfps", fps);
        mid_text(g_small, x + w - 540, y + 33, s, rate);
    }
    mid_text(g_mid, tx + 112, y + 33, c, line);
    item_date(line, sizeof(line), it->name);
    mid_text(g_small, x + w - 450, y + 33, s, line);
    length_of(line, sizeof(line), it);
    mid_text(g_small, x + w - 240, y + 33, s, line);
    snprintf(line, sizeof(line), "%.1f MB", it->size / 1048576.0);
    mid_text(g_small, x + w - 24 - text_width(g_small, line), y + 33, s, line);
    if (is_locked(it->name)) mid_text(g_small, x + w - 160, y + 33, s, TR("Kunci", "Lock"));
}

static void draw_folder(int i, int x, int y, int w, int h, bool on) {
    char line[128], name[112];
    if (on) rbox(x, y, w, h, 16, TH.card);
    const int fw = 164, fh = 112, fx = x + (w - fw) / 2, fy = y + 12;
    rbox(fx, fy, 74, 30, 10, ACCENT);                    // the tab
    rbox(fx, fy + 14, fw, fh, 12, ACCENT);
    const Item *cover = folder_cover(g_groups[i]);
    if (cover) {
        draw_picture(cover->name, fx + 10, fy + 30, fw - 20, fh - 26);
        round_corners(fx + 10, fy + 30, fw - 20, fh - 26, 8, ACCENT);
    }
    group_name(name, sizeof(name), g_folder_by, g_groups[i]);
    fit_text(line, sizeof(line), name, g_small, w - 16);
    mid_center(g_small, x + w / 2, y + 150, on ? TH.text : TH.sub, line);
    snprintf(line, sizeof(line), "%d", g_group_size[i]);
    mid_center(g_small, x + w / 2, y + 172, TH.sub, line);
}

static void draw_delete_panel(void) {
    uint64_t bytes = 0;
    for (int i = 0; i < g_count; i++)
        if (g_items[i].marked) bytes += g_items[i].size;
    rbox(960, 80, 296, 572, 18, TH.card);
    char line[64];
    const char *label[4] = { TR("Dipilih", "Selected"), TR("Akan dikosongkan", "Will be freed"),
                             TR("SD sisa sekarang", "SD free now"), TR("Sisa setelah dihapus", "Free afterwards") };
    for (int i = 0; i < 4; i++) {
        if (i == 0)      snprintf(line, sizeof(line), "%d", marks());
        else if (i == 1) snprintf(line, sizeof(line), bytes < 1073741824ULL ? "%.0f MB" : "%.2f GB",
                                  bytes < 1073741824ULL ? bytes / 1048576.0 : bytes / 1073741824.0);
        else if (g_free_bytes < 0) snprintf(line, sizeof(line), "-");
        else snprintf(line, sizeof(line), "%.2f GB", (g_free_bytes + (i == 3 ? (int64_t)bytes : 0)) / 1073741824.0);
        text(g_small, 984, 104 + i * 96, TH.sub, label[i]);
        text(g_big, 984, 134 + i * 96, i == 3 ? ACCENT : TH.text, line);
    }
}

static void draw_browse(const char *message) {
    const Layout l = layout(g_mode == MODE_DELETE);
    char line[160], name[128], info[96];
    fill(0, 0, 1280, 720, TH.bg);
    text(g_big, 32, 20, TH.text, "NXRec");
    if (g_free_bytes >= 0) {
        snprintf(info, sizeof(info), "%.1f GB  \u00B7  %s %.1f GB", g_used_bytes / 1073741824.0,
                 TR("SD sisa", "SD free"), g_free_bytes / 1073741824.0);
        text(g_small, 48 + text_width(g_big, "NXRec"), 31, TH.sub, info);
    }
    filter_name(name, sizeof(name));
    fit_text(line, sizeof(line), name, g_mid, 560);
    snprintf(info, sizeof(info), "  %d", entries());
    int right = 1248 - text_width(g_mid, info);
    text(g_mid, right, 27, ACCENT, info);
    text(g_mid, right - text_width(g_mid, line), 27, TH.text, line);
    if (g_mode == MODE_BROWSE) add_zone(right - text_width(g_mid, line) - 20, 1280, 0, 72, HidNpadButton_Y);
    fill(24, 68, 1232, 1, TH.field);

    if (!entries()) mid_center(g_big, 640, 340, TH.sub, TR("Belum ada apa-apa di sini", "Nothing here yet"));
    for (int i = g_top; i < entries() && i < g_top + l.cols * l.rows; i++) {
        const int at = i - g_top, x = l.x + at % l.cols * l.cell_w, y = l.y + at / l.cols * l.cell_h;
        if (at_folders())                draw_folder(i, x + 4, y, l.cell_w - 8, l.cell_h - 6, i == g_sel);
        else if (g_layout == LAYOUT_LIST) draw_row(&g_items[i], x, y, l.cell_w, i == g_sel);
        else                             draw_tile(&g_items[i], x + 4, y + 4, l.cell_w - 8, l.cell_h - 8, i == g_sel);
    }

    // what is selected, bottom left
    if (!at_folders() && g_count && g_mode == MODE_BROWSE && g_layout == LAYOUT_GRID) {
        char date[64], title[128];
        item_title(title, sizeof(title), g_items[g_sel].name);
        item_date(date, sizeof(date), g_items[g_sel].name);
        fit_text(name, sizeof(name), title, g_small, 300);
        snprintf(line, sizeof(line), "%s  \u00B7  %s", name, date);
        mid_text(g_small, 32, FOOT_Y + 24, TH.sub, line);
    }

    if (g_mode == MODE_SEND) {
        char send[48];
        snprintf(send, sizeof(send), "%s %d/%d", TR("Kirim", "Send"), marks(), SHARE_MAX_FILES);
        const Hint h[] = { H_B(TR("Batal", "Cancel")), H_A(TR("Tandai", "Mark")), H_Y(send) };
        draw_footer(h, 3);
    } else if (g_mode == MODE_DELETE) {
        draw_delete_panel();
        const Hint h[] = { H_B(TR("Batal", "Cancel")), H_A(TR("Tandai", "Mark")), H_X(TR("Hapus yang ditandai", "Delete marked")) };
        draw_footer(h, 3);
    } else if (at_folders()) {
        const Hint h[] = { H_PLUS(TR("Keluar", "Exit")), H_MINUS(TR("Pengaturan", "Settings")), H_Y("Filter"), H_A(TR("Buka", "Open")) };
        draw_footer(h, 4);
    } else {
        const Hint h[] = { H_B(TR("Kembali", "Back")), H_PLUS(TR("Keluar", "Exit")), H_MINUS(TR("Pengaturan", "Settings")),
                           H_Y("Filter"), H_X(TR("Hapus", "Delete")), H_A(TR("Buka", "Open")) };
        if (g_in_folder) draw_footer(h, 6);
        else             draw_footer(h + 1, 5);
    }
    draw_toast(message, FOOT_Y - 56);
}

// ---- preparing and sending ----
static void draw_prepare(const char *title, int percent) {
    char line[64];
    fill(0, 0, 1280, 720, TH.bg);
    center_text(g_big, 640, 280, TH.text, TR("Menyiapkan...", "Preparing..."));
    center_text(g_small, 640, 332, TH.sub, title);
    rbox(340, 380, 600, 10, 5, TH.field);
    if (percent > 2) rbox(340, 380, 6 * percent, 10, 5, ACCENT);
    snprintf(line, sizeof(line), "%d%%", percent);
    center_text(g_mid, 640, 404, TH.text, line);
    const Hint h[] = { H_B(TR("Batal", "Cancel")) };
    draw_footer(h, 1);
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
    snprintf(line, sizeof(line), "%.1f MB  -  %s %.1f MB", total / 1048576.0,
             TR("terkirim", "sent"), SDL_AtomicGet(&g_share.sent_kb) / 1024.0);
    text(g_mid, 560, 460, ACCENT, line);
    snprintf(line, sizeof(line), "%d / %d %s", arrived, g_share.count, TR("selesai terkirim", "transferred"));
    text(g_mid, 560, 500, arrived ? ACCENT : TH.sub, line);
    text(g_small, 560, 540, TH.sub, g_autodel
         ? TR("Yang selesai diunduh akan DIHAPUS dari Switch.", "Downloaded files will be DELETED from the Switch.")
         : TR("Tetap di layar ini sampai unduhan selesai.", "Stay on this screen until the download ends."));
    const Hint h[] = { H_B(TR("Selesai", "Done")) };
    draw_footer(h, 1);
}

// ---- full screen: a photo or a video, and cutting a clip ----
#define STRIP_N 10
#define STRIP_X 140
#define STRIP_W 1000
#define STRIP_Y 540
#define STRIP_H 64

typedef struct {
    bool         cutting, saving, previewing, buttons;
    int64_t      from, to;
    int          handle;                  // 0 start, 1 end: the one the sticks move
    int          drag;                    // handle held by a finger, -1 none
    int          percent, strip;          // strip: timeline pictures loaded
    SDL_Texture *strip_tex[STRIP_N];
    const char  *note;
    uint32_t     note_until;
} View;

static void note(View *v, const char *words) {
    v->note = words;
    v->note_until = SDL_GetTicks() + 2500;
}

static void strip_free(View *v) {
    for (int i = 0; i < STRIP_N; i++) {
        if (v->strip_tex[i]) SDL_DestroyTexture(v->strip_tex[i]);
        v->strip_tex[i] = NULL;
    }
    v->strip = 0;
}

static int strip_x(int64_t ms, int64_t dur) { return STRIP_X + (int)(dur > 0 ? ms * STRIP_W / dur : 0); }

static void draw_timeline(const Player *p, const View *v) {
    const SDL_Color shade = { 0, 0, 0, 150 };
    const int64_t pos = p->pos_ms < 0 ? p->skip_ms : p->pos_ms;
    const int each = STRIP_W / STRIP_N;
    rbox(STRIP_X - 28, STRIP_Y - 10, STRIP_W + 56, STRIP_H + 20, 16, (SDL_Color){ 24, 24, 30, 235 });
    for (int i = 0; i < STRIP_N; i++) {
        box(STRIP_X + i * each, STRIP_Y, each - 1, STRIP_H, 50, 50, 60, 255);
        if (v->strip_tex[i]) {
            SDL_Rect dst = { STRIP_X + i * each, STRIP_Y, each - 1, STRIP_H };
            SDL_RenderCopy(g_ren, v->strip_tex[i], NULL, &dst);
        }
    }
    const int a = strip_x(v->from, p->dur_ms), b = strip_x(v->to, p->dur_ms);
    box(STRIP_X, STRIP_Y, a - STRIP_X, STRIP_H, 0, 0, 0, 180);               // left out
    box(b, STRIP_Y, STRIP_X + STRIP_W - b, STRIP_H, 0, 0, 0, 180);
    box(a, STRIP_Y - 4, b - a, 4, ACCENT.r, ACCENT.g, ACCENT.b, 255);
    box(a, STRIP_Y + STRIP_H, b - a, 4, ACCENT.r, ACCENT.g, ACCENT.b, 255);
    for (int i = 0; i < 2; i++) {
        const int x = i ? b : a - 22;
        rbox(x, STRIP_Y - 4, 22, STRIP_H + 8, 7, i == v->handle ? WHITE : ACCENT);
        box(x + 10, STRIP_Y + 20, 3, STRIP_H - 40, i == v->handle ? ACCENT.r : 255,
            i == v->handle ? ACCENT.g : 255, i == v->handle ? ACCENT.b : 255, 255);
    }
    box(strip_x(pos, p->dur_ms) - 1, STRIP_Y - 8, 3, STRIP_H + 16, 255, 255, 255, 255);
    char from[16], to[16], len[16], line[96];
    clock_text(from, sizeof(from), (int)(v->from / 1000));
    clock_text(to, sizeof(to), (int)(v->to / 1000));
    clock_text(len, sizeof(len), (int)((v->to - v->from + 500) / 1000));
    snprintf(line, sizeof(line), "%s - %s     %s %s", from, to, TR("Klip", "Clip"), len);
    const int w = text_width(g_mid, line);
    rbox(640 - w / 2 - 18, STRIP_Y - 58, w + 36, 40, 20, shade);
    mid_center(g_mid, 640, STRIP_Y - 38, WHITE, line);
}

static void draw_view(const Player *p, SDL_Texture *tex, const char *title, const Item *it, const View *v) {
    const SDL_Color shade = { 0, 0, 0, 150 }, track = { 255, 255, 255, 80 };
    SDL_SetRenderDrawColor(g_ren, 0, 0, 0, 255);
    SDL_RenderClear(g_ren);
    if (tex) {
        SDL_Rect small = { 240, 72, 800, 450 };                        // room for the timeline
        SDL_RenderCopy(g_ren, tex, NULL, v->cutting ? &small : NULL);
    }
    const bool shown = v->buttons || v->cutting;
    if (shown) {
        char name[160];
        fit_text(name, sizeof(name), title, g_mid, 900);
        rbox(24, 16, text_width(g_mid, name) + 40, 44, 22, shade);
        mid_text(g_mid, 44, 38, WHITE, name);
        if (is_locked(it->name)) {
            const char *tag = TR("Terkunci", "Locked");
            const int w = text_width(g_small, tag);
            rbox(1256 - w - 32, 20, w + 32, 36, 18, ACCENT);
            mid_center(g_small, 1256 - w / 2 - 16, 38, WHITE, tag);
        }
    }
    if (v->cutting) {
        draw_timeline(p, v);
        const Hint h[] = { H_B(TR("Batal", "Cancel")), H_ZL(TR("Awal", "Start")), H_ZR(TR("Akhir", "End")),
                           H_X(TR("Coba", "Preview")), H_A(TR("Simpan klip", "Save clip")) };
        draw_bar(h, 5);
    } else if (v->buttons && it->photo) {
        const Hint h[] = { H_B(TR("Kembali", "Back")), H_PLUS(TR("Sembunyikan", "Hide")), H_A("Menu") };
        draw_bar(h, 3);
    } else if (v->buttons) {
        const int64_t pos = p->pos_ms < 0 ? p->skip_ms : p->pos_ms;
        char now[16], end[16];
        clock_text(now, sizeof(now), (int)(pos / 1000));
        clock_text(end, sizeof(end), (int)(p->dur_ms / 1000));
        rbox(40, 584, 1200, 44, 22, shade);
        mid_center(g_small, 114, 606, WHITE, now);
        mid_center(g_small, 1166, 606, WHITE, end);
        int w = p->dur_ms ? (int)(900 * pos / p->dur_ms) : 0;
        if (w > 900) w = 900;
        rbox(190, 603, 900, 6, 3, track);
        if (w > 6) rbox(190, 603, w, 6, 3, ACCENT);
        rbox(190 + w - 10, 596, 20, 20, 10, WHITE);
        const char *speed = p->speed == 200 ? "2x" : p->speed == 50 ? "0.5x" : "1x";
        const Hint h[] = { H_B(TR("Kembali", "Back")), H_X(p->paused ? TR("Putar", "Play") : TR("Jeda", "Pause")), H_Y(speed),
                           H_ZR(TR("Foto", "Photo")), H_MINUS(TR("Potong", "Cut")), H_PLUS(TR("Sembunyikan", "Hide")), H_A("Menu") };
        draw_bar(h, 7);
    }
    char line[64];
    const char *words = v->note;
    if (v->saving) {
        snprintf(line, sizeof(line), "%s %d%%", TR("Menyimpan klip...", "Saving the clip..."), v->percent);
        words = line;
    }
    draw_toast(words, v->cutting ? 420 : 520);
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


// ---- the program ----
typedef struct {
    Player       player;
    SDL_Texture *tex;
    Item         item;              // what is open
    char         path[256], title[160];
    int          osd;               // frames the buttons stay over a playing video
    bool         resume;            // was playing when the menu came up
    int64_t      sought;            // last place shown while dragging
    View         v;
} Screen;

enum { AC_SEND, AC_CUT, AC_PHOTO, AC_SPEED, AC_LOCK, AC_INFO, AC_DELETE };

static void reselect(const char *name) {
    for (int i = 0; i < g_count; i++)
        if (!strcmp(g_items[i].name, name)) g_sel = i;
    const Layout l = layout(false);
    follow(&l);
}

// Leaves a folder or a filter that has nothing left in it.
static void leave_empty(void) {
    if (entries() || (!g_in_folder && g_by == BY_NONE)) return;
    g_in_folder = false;
    g_by = BY_NONE;
    go_top();
}

static bool view_open(Screen *s, const Item *it) {
    s->item = *it;
    item_path(s->path, sizeof(s->path), it->name);
    video_title(s->title, sizeof(s->title), it->name);
    memset(&s->v, 0, sizeof(s->v));
    s->v.drag = -1;
    s->v.buttons = true;
    s->osd = 240;
    s->tex = NULL;
    if (it->photo) {
        SDL_Surface *p = photo_load(s->path);
        if (p) s->tex = SDL_CreateTextureFromSurface(g_ren, p);
        SDL_FreeSurface(p);
        return s->tex != NULL;
    }
    if (!player_open(&s->player, s->path)) return false;
    if (!s->player.dur_ms) s->player.dur_ms = it->size / 640;        // unfinished file: estimate
    appletSetMediaPlaybackState(true);
    return true;
}

static void view_close(Screen *s) {
    strip_free(&s->v);
    if (!s->item.photo) player_close(&s->player);
    if (s->tex) SDL_DestroyTexture(s->tex);
    s->tex = NULL;
    appletSetMediaPlaybackState(false);
}

static void open_actions(const Screen *s) {
    menu_open(M_ACTIONS, AT_RIGHT, TR("Pilihan", "Options"));
    menu_add(AC_SEND, TR("Kirim ke HP", "Send to phone"), ">");
    if (!s->item.photo) {
        menu_add(AC_CUT, TR("Potong klip", "Cut a clip"), NULL);
        menu_add(AC_PHOTO, TR("Ambil foto", "Take a photo"), NULL);
        menu_add(AC_SPEED, TR("Kecepatan", "Speed"), s->player.speed == 200 ? "2x" : s->player.speed == 50 ? "0.5x" : "1x");
    }
    menu_add(AC_LOCK, is_locked(s->item.name) ? TR("Buka kunci", "Unlock") : TR("Kunci", "Lock"), NULL);
    menu_add(AC_INFO, TR("Info file", "File info"), NULL);
    menu_add(AC_DELETE, TR("Hapus", "Delete"), NULL);
}

static void open_info(const Screen *s) {
    char line[128];
    menu_open(M_INFO, AT_CENTER, TR("Info file", "File info"));
    item_title(line, sizeof(line), s->item.name);
    menu_add(0, line, NULL);
    item_date(line, sizeof(line), s->item.name);
    menu_add(0, TR("Tanggal", "Date"), line);
    snprintf(line, sizeof(line), "%.1f MB", s->item.size / 1048576.0);
    menu_add(0, TR("Ukuran", "Size"), line);
    if (!s->item.photo) {
        clock_text(line, sizeof(line), (int)(s->player.dur_ms / 1000));
        menu_add(0, TR("Durasi", "Length"), line);
    }
    snprintf(line, sizeof(line), "%.*s", (int)(strrchr(s->item.name, '/') ? strrchr(s->item.name, '/') - s->item.name : 0), s->item.name);
    menu_add(0, TR("Folder", "Folder"), line[0] ? line : "NXRec");
}

static void ask_delete(int count) {
    char title[64];
    if (count == 1) snprintf(title, sizeof(title), "%s", TR("Hapus file ini?", "Delete this file?"));
    else            snprintf(title, sizeof(title), TR("Hapus %d file?", "Delete %d files?"), count);
    menu_open(M_DELETE, AT_CENTER, title);
    menu_add(1, TR("Hapus", "Delete"), NULL);
    menu_add(0, TR("Batal", "Cancel"), NULL);
    g_menu.sel = 1;
}

// Shown once before a 60 fps video, until "don't show again" is picked.
#define WARN60_PATH "sdmc:/config/nxrec/warn60.txt"
static bool warn60_wanted(void) {
    struct stat st;
    return stat(WARN60_PATH, &st) != 0;
}

static void warn60_off(void) {
    mkdir("sdmc:/config", 0777);
    mkdir("sdmc:/config/nxrec", 0777);
    FILE *f = fopen(WARN60_PATH, "w");
    if (f) { fputs("1\n", f); fclose(f); }
}

static void warn60_open(void) {
    menu_open(M_FPS60, AT_CENTER, "Video 60fps");
    menu_add(0, TR("Di Switch gambar bisa pecah", "The picture may break up"), NULL);
    menu_add(0, TR("atau tersendat. File tetap bagus.", "or stutter. The file is fine."), NULL);
    menu_add(1, TR("Putar", "Play"), NULL);
    menu_add(2, TR("Putar, jangan tampilkan lagi", "Play, do not show again"), NULL);
    menu_add(3, TR("Batal", "Cancel"), NULL);
    g_menu.sel = 2;
}

static void save_photo(Screen *s, int64_t pos) {
    char base[NX_NAME_MAX];
    const char *file = base_name(s->item.name);
    snprintf(base, sizeof(base), "%.*s", (int)(strlen(file) - 4), file);
    if (photo_start(s->player.frame, VIDEO_DIR "/Foto", base, (int)pos)) note(&s->v, TR("Menyimpan foto...", "Saving the photo..."));
}

static void start_cut(Screen *s) {
    s->v.cutting = true;
    s->v.previewing = false;
    s->v.from = 0;
    s->v.to = s->player.dur_ms;
    s->v.handle = 0;
    s->v.drag = -1;
    player_pause(&s->player, true);
}

// Moves one end of the clip and shows the picture there.
static void set_handle(Screen *s, int which, int64_t ms, bool show_now) {
    View *v = &s->v;
    const int64_t dur = s->player.dur_ms;
    if (which == 0) v->from = ms < 0 ? 0 : ms > v->to - 1000 ? (v->to > 1000 ? v->to - 1000 : 0) : ms;
    else            v->to = ms > dur ? dur : ms < v->from + 1000 ? v->from + 1000 : ms;
    v->handle = which;
    v->previewing = false;
    const int64_t at = which ? v->to : v->from;
    if (show_now || llabs(at - s->sought) >= 400) {
        player_seek(&s->player, at);                    // pause after: seeking from the end starts playing
        player_pause(&s->player, true);
        s->sought = at;
    }
}

static void next_speed(Screen *s) {
    const int64_t pos = s->player.pos_ms < 0 ? s->player.skip_ms : s->player.pos_ms;
    s->player.speed = s->player.speed == 100 ? 200 : s->player.speed == 200 ? 50 : 100;
    player_seek(&s->player, pos);                       // drop what was queued at the old speed
}

typedef struct {
    int  count, at;
    bool begun;
    char item[SHARE_MAX_FILES][NX_NAME_MAX];
    bool photo[SHARE_MAX_FILES];
    char title[160];
} Sending;

static void send_clear(void) {
    share_reset();
    for (int i = 0; i < SHARE_MAX_FILES; i++) mp4_free(&g_mp4[i]);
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

    static Screen view;
    static Sending out;
    static Cut cut;
    Touch touch = { 0 };
    bool viewing = false, preparing = false, sharing = false, sockets = false, send = false, awake = false;
    static uint8_t qr[qrcodegen_BUFFER_LEN_MAX], qr_temp[qrcodegen_BUFFER_LEN_MAX];
    char url[96] = "";
    const char *message = NULL;
    uint32_t message_until = 0, done_at = 0;
    int top_at_touch = 0, frames = 0, settings_sel = 0;
#define SAY(words) (message = (words), message_until = SDL_GetTicks() + 3000)
    scan();

    while (appletMainLoop()) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {}
        padUpdate(&pad);
        u64 down = padGetButtonsDown(&pad);
        const bool was_down = touch.down;
        read_touch(&touch);
        if (touch.down && !was_down) top_at_touch = g_top;
        bool tap = touch.up && !touch.moved;
        if (tap && g_menu.kind == M_NONE) {             // a touched button is a pressed button
            const u64 key = zone_at(touch.x, touch.y);
            if (key) { down |= key; tap = false; }
        }
        if (message && SDL_GetTicks() > message_until) message = NULL;
        if (++frames >= 120) { frames = 0; read_current(); }

        // ---- a pop-up list takes all input ----
        if (g_menu.kind != M_NONE && !preparing && !sharing) {
            const int kind = g_menu.kind;
            const int pick = menu_input(down, tap, touch.x, touch.y);
            down = 0;
            tap = false;
            if (pick != -1) g_menu.kind = M_NONE;
            if (pick == -2) {
                if (kind == M_CHOICE) open_settings(settings_sel);
                else if (kind == M_GAMES || kind == M_MONTHS) { open_filter(); show(); }
            } else if (pick >= 0) {
                if (kind == M_FILTER) {
                    if (pick == F_GAME)       open_groups(BY_GAME);
                    else if (pick == F_MONTH) open_groups(BY_MONTH);
                    else {
                        if (pick == F_ALL)   { g_type = TYPE_ALL; if (!g_in_folder) g_by = BY_NONE; }
                        if (pick == F_VIDEO) g_type = TYPE_VIDEO;
                        if (pick == F_PHOTO) g_type = TYPE_PHOTO;
                        if (pick == F_SORT)  { g_oldest = !g_oldest; save_settings(); }
                        go_top();
                        if (pick == F_SORT) { open_filter(); g_menu.sel = g_menu.n - 1; }
                    }
                } else if (kind == M_GAMES || kind == M_MONTHS) {
                    g_by = kind == M_GAMES ? BY_GAME : BY_MONTH;
                    g_key = g_groups[pick];
                    go_top();
                } else if (kind == M_SETTINGS) {
                    settings_sel = g_menu.sel;
                    if (pick == SET_AUTODEL) { set_setting(pick, !g_autodel); open_settings(settings_sel); }
                    else open_choice(pick);
                } else if (kind == M_CHOICE) {
                    set_setting(g_menu.setting, pick);
                    open_settings(settings_sel);
                } else if (kind == M_ACTIONS) {
                    if (pick == AC_SEND) {
                        menu_open(M_SENDHOW, AT_CENTER, TR("Kirim ke HP", "Send to phone"));
                        menu_add(1, TR("Hanya ini", "Only this one"), NULL);
                        menu_add(2, TR("Pilih banyak (maks 10)", "Send several (up to 10)"), NULL);
                    } else if (pick == AC_CUT) {
                        start_cut(&view);
                        view.resume = false;
                    } else if (pick == AC_PHOTO) {
                        save_photo(&view, view.player.pos_ms < 0 ? view.player.skip_ms : view.player.pos_ms);
                    } else if (pick == AC_SPEED) {
                        next_speed(&view);
                        open_actions(&view);
                        g_menu.sel = 3;
                    } else if (pick == AC_LOCK) {
                        toggle_lock(view.item.name);
                    } else if (pick == AC_INFO) {
                        open_info(&view);
                    } else if (pick == AC_DELETE) {
                        if (is_locked(view.item.name)) note(&view.v, TR("File terkunci, buka kuncinya dulu", "This file is locked, unlock it first"));
                        else ask_delete(1);
                    }
                } else if (kind == M_SENDHOW) {
                    view_close(&view);
                    viewing = false;
                    scan();
                    reselect(view.item.name);
                    if (pick == 1) {
                        out.count = 1;
                        snprintf(out.item[0], NX_NAME_MAX, "%s", view.item.name);
                        out.photo[0] = view.item.photo;
                        send = true;
                    } else {
                        g_mode = MODE_SEND;
                        for (int i = 0; i < g_count; i++) g_items[i].marked = !strcmp(g_items[i].name, view.item.name);
                    }
                } else if (kind == M_FPS60) {
                    if (pick == 0) warn60_open();
                    else if (pick != 3 && g_sel < g_count) {
                        if (pick == 2) warn60_off();
                        if (view_open(&view, &g_items[g_sel])) {
                            viewing = true;
                            awake = true;
                            message = NULL;
                        } else {
                            view_close(&view);
                            SAY(g_player_error);
                        }
                    }
                } else if (kind == M_DELETE && pick == 1) {
                    int failed = 0;
                    read_current();
                    if (viewing) {
                        view_close(&view);
                        viewing = false;
                        if (!is_recording(&view.item) && !is_locked(view.item.name)) failed += remove(view.path) != 0;
                    } else {
                        for (int i = 0; i < g_count; i++) {
                            char path[256];
                            if (!g_items[i].marked || is_recording(&g_items[i]) || is_locked(g_items[i].name)) continue;
                            item_path(path, sizeof(path), g_items[i].name);
                            failed += remove(path) != 0;
                        }
                        g_mode = MODE_BROWSE;
                    }
                    scan();
                    leave_empty();
                    if (failed) SAY(TR("Ada yang gagal dihapus", "Some could not be deleted"));
                }
            }
            // back from the menu to a video that was playing
            if (viewing && g_menu.kind == M_NONE && view.resume) {
                view.resume = false;
                player_pause(&view.player, false);
            }
        }

        // ---- full screen ----
        if (viewing) {
            View *v = &view.v;
            Player *p = &view.player;
            const bool video = !view.item.photo, open = g_menu.kind != M_NONE;
            if (v->note && SDL_GetTicks() > v->note_until) v->note = NULL;
            const int photo = photo_poll(false);
            if (photo) note(v, photo > 0 ? TR("Foto disimpan", "Photo saved") : TR("Gagal menyimpan foto", "Could not save the photo"));
            int64_t pos = video ? (p->pos_ms < 0 ? p->skip_ms : p->pos_ms) : 0;

            if (v->saving) {                                             // copying the clip
                if (down & (HidNpadButton_B | HidNpadButton_Plus)) {
                    cut_close(&cut, false);
                    v->saving = false;
                    note(v, TR("Dibatalkan", "Cancelled"));
                } else {
                    const int r = cut_step(&cut, 2 * 1024 * 1024);
                    v->percent = r ? 100 : cut_percent(&cut);
                    if (r) {
                        v->saving = false;
                        if (r > 0) { v->cutting = false; strip_free(v); }
                        note(v, r > 0 ? TR("Klip tersimpan", "Clip saved") : TR("Gagal menyimpan (cek sisa SD)", "Could not save (check SD space)"));
                    }
                }
                down = 0;
                tap = false;
            } else if (open) {
                down = 0;
                tap = false;
            } else if (v->cutting) {
                if (down & (HidNpadButton_B | HidNpadButton_Plus)) { v->cutting = v->previewing = false; strip_free(v); view.osd = 240; }
                if (down & HidNpadButton_ZL) set_handle(&view, 0, v->from, true);
                if (down & HidNpadButton_ZR) set_handle(&view, 1, v->to, true);
                int move = 0;
                if (down & HidNpadButton_AnyLeft)  move = -1000;
                if (down & HidNpadButton_AnyRight) move = 1000;
                if (down & HidNpadButton_L)        move = -10000;
                if (down & HidNpadButton_R)        move = 10000;
                if (move && v->cutting) set_handle(&view, v->handle, (v->handle ? v->to : v->from) + move, true);
                if (touch.down && !was_down && touch.y >= STRIP_Y - 16 && touch.y < STRIP_Y + STRIP_H + 16) {
                    const int a = strip_x(v->from, p->dur_ms) - 11, b = strip_x(v->to, p->dur_ms) + 11;
                    v->drag = abs(touch.x - a) <= abs(touch.x - b) ? 0 : 1;
                }
                if (v->drag >= 0 && v->cutting) {
                    int64_t ms = (int64_t)(touch.x - STRIP_X) * p->dur_ms / STRIP_W;
                    set_handle(&view, v->drag, ms, touch.up);
                    if (!touch.down) v->drag = -1;
                }
                if ((down & HidNpadButton_X) && v->cutting) {               // try the chosen part
                    player_seek(p, v->from);
                    player_pause(p, false);
                    v->previewing = true;
                }
                if (v->previewing && (pos >= v->to || p->ended)) { player_pause(p, true); v->previewing = false; }
                if ((down & HidNpadButton_A) && v->cutting) {
                    char target[512];
                    if (v->from < 500 && v->to > p->dur_ms - 500) {
                        note(v, TR("Geser dulu awal atau akhirnya", "Move the start or the end first"));
                    } else {
                        clip_path(target, sizeof(target), view.item.name, v->from);
                        player_pause(p, true);
                        v->previewing = false;
                        if (cut_begin(&cut, view.path, target, v->from, v->to)) { v->saving = true; v->percent = 0; }
                        else note(v, TR("File tidak bisa dibuka", "Cannot open the file"));
                    }
                }
            } else {
                bool leave = down & HidNpadButton_B;
                if (down & HidNpadButton_A) {
                    view.resume = video && !p->paused && !p->ended;
                    if (view.resume) player_pause(p, true);
                    open_actions(&view);
                }
                if (down & HidNpadButton_Plus) view.osd = v->buttons ? 0 : 240;
                if (tap) view.osd = v->buttons ? (video && touch.y >= 580 && touch.y < 632 ? 240 : 0) : 240;
                if (!video) {
                    int step = 0;
                    if (down & (HidNpadButton_AnyLeft | HidNpadButton_L))  step = -1;
                    if (down & (HidNpadButton_AnyRight | HidNpadButton_R)) step = 1;
                    if (step && g_sel + step >= 0 && g_sel + step < g_count && !is_recording(&g_items[g_sel + step])) {
                        const bool buttons = view.osd > 0;
                        view_close(&view);
                        g_sel += step;
                        viewing = view_open(&view, &g_items[g_sel]);
                        if (!viewing) { view_close(&view); SAY(g_player_error); continue; }
                        if (!buttons) view.osd = 0;
                        continue;
                    }
                } else {
                    int jump = 0;
                    if (down & HidNpadButton_AnyLeft)  jump = -10000;
                    if (down & HidNpadButton_AnyRight) jump = 10000;
                    if (down & HidNpadButton_L)        jump = -60000;
                    if (down & HidNpadButton_R)        jump = 60000;
                    if (jump) { player_seek(p, pos + jump); view.osd = 240; }
                    if (touch.up && touch.start_y >= 580 && touch.start_y < 632 && v->buttons && p->dur_ms) {   // the bar
                        const int64_t to = p->dur_ms * (touch.x - 190) / 900;
                        player_seek(p, to < 0 ? 0 : to);
                        view.osd = 240;
                    }
                    if (down & HidNpadButton_X) {
                        if (p->ended) player_seek(p, 0);
                        else          player_pause(p, !p->paused);
                        view.osd = 240;
                    }
                    if (down & HidNpadButton_Y)     { next_speed(&view); view.osd = 240; }
                    if (down & HidNpadButton_ZR)    save_photo(&view, pos);
                    if (down & HidNpadButton_Minus) start_cut(&view);
                }
                if (leave) {
                    view_close(&view);
                    viewing = false;
                    scan();
                    reselect(view.item.name);
                    continue;
                }
            }

            if (!view.item.photo) {
                if (player_update(p)) {
                    const AVFrame *f = p->frame;
                    if (f->format == AV_PIX_FMT_YUV420P || f->format == AV_PIX_FMT_YUVJ420P) {
                        if (!view.tex) view.tex = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_IYUV, SDL_TEXTUREACCESS_STREAMING,
                                                                    f->width, f->height);
                        SDL_UpdateYUVTexture(view.tex, NULL, f->data[0], f->linesize[0], f->data[1], f->linesize[1],
                                             f->data[2], f->linesize[2]);
                    }
                }
                if (view.osd > 0 && !p->paused) view.osd--;
                if (v->cutting && v->strip < STRIP_N) {                  // one timeline picture per frame
                    const int i = v->strip++;
                    if (thumb_decode_at(view.path, p->dur_ms * (2 * i + 1) / (2 * STRIP_N), g_y, g_u, g_v))
                        v->strip_tex[i] = yuv_texture(g_y, g_u, g_v);
                }
                // the console may sleep while the video is paused or has ended
                const bool busy = !p->paused || v->saving;
                if (busy != awake) { awake = busy; appletSetMediaPlaybackState(awake); }
            }
            v->buttons = view.osd > 0;
            g_zones = 0;
            draw_view(p, view.tex, view.title, &view.item, v);
            draw_menu();
            SDL_RenderPresent(g_ren);
            continue;
        }

        // ---- preparing the files ----
        if (preparing) {
            if (down & (HidNpadButton_B | HidNpadButton_Plus)) {
                preparing = false;
                send_clear();
                appletSetMediaPlaybackState(false);
                continue;
            }
            bool failed = false;
            char path[256], name[128];
            const int at = out.at;
            const char *base = base_name(out.item[at]);
            item_path(path, sizeof(path), out.item[at]);
            if (out.photo[at]) {
                failed = !share_add_photo(path, base);
                if (!failed) out.at++;
            } else if (!out.begun) {
                out.begun = mp4_begin(&g_mp4[at], path);
                failed = !out.begun;
            } else {
                const int state = mp4_step(&g_mp4[at], 3 * 1024 * 1024);
                failed = state < 0;
                if (state > 0) {
                    const bool pic = thumb_decode(path, g_y, g_u, g_v);
                    snprintf(name, sizeof(name), "%.*s.mp4", (int)(strlen(base) - 4), base);
                    failed = !share_add(&g_mp4[at], name, mkv_seconds(path), pic ? g_y : NULL, g_u, g_v, THUMB_W, THUMB_H);
                    out.at++;
                    out.begun = false;
                }
            }
            if (!failed && out.at < out.count) {
                g_zones = 0;
                draw_prepare(out.title, (out.at * 100 + (out.begun ? mp4_percent(&g_mp4[out.at]) : 0)) / out.count);
                SDL_RenderPresent(g_ren);
                continue;
            }
            preparing = false;
            u32 ip = 0, secret = 0;
            randomGet(&secret, sizeof(secret));
            if (failed) {
                SAY(TR("Ada file yang tidak bisa disiapkan", "A file cannot be prepared"));
            } else if (R_FAILED(nifmGetCurrentIpAddress(&ip)) || !ip) {
                SAY(TR("Wi-Fi belum terhubung (matikan mode pesawat)", "Wi-Fi is not connected (turn off airplane mode)"));
            } else if (!share_start(secret, g_lang)) {
                SAY(TR("Server tidak bisa dijalankan", "Could not start the server"));
            } else {
                const uint8_t *q = (const uint8_t *)&ip;
                snprintf(url, sizeof(url), "http://%u.%u.%u.%u:%d/%s", q[0], q[1], q[2], q[3], g_share.port, g_share.token);
                if (qrcodegen_encodeText(url, qr_temp, qr, qrcodegen_Ecc_MEDIUM, qrcodegen_VERSION_MIN,
                                         qrcodegen_VERSION_MAX, qrcodegen_Mask_AUTO, true)) {
                    sharing = true;
                    done_at = 0;
                    g_mode = MODE_BROWSE;
                    for (int i = 0; i < g_count; i++) g_items[i].marked = false;
                    continue;
                }
            }
            send_clear();
            appletSetMediaPlaybackState(false);
            continue;
        }

        if (sharing) {
            bool leave = down & (HidNpadButton_B | HidNpadButton_Plus);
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
                    char path[256];
                    snprintf(probe.name, sizeof(probe.name), "%s", out.item[i]);
                    if (!SDL_AtomicGet(&g_share.file[i].done) || is_recording(&probe) || is_locked(probe.name)) continue;
                    item_path(path, sizeof(path), probe.name);
                    if (remove(path) == 0) removed++;
                    else                   failed++;
                }
                send_clear();
                sharing = false;
                appletSetMediaPlaybackState(false);
                if (removed || failed) {
                    SAY(failed ? TR("Terkirim, tetapi ada yang gagal dihapus", "Sent, but some could not be deleted")
                               : TR("Terkirim, dan sudah dihapus dari Switch", "Sent, and deleted from the Switch"));
                    scan();
                    leave_empty();
                }
                continue;
            }
            g_zones = 0;
            draw_share(qr, url, out.title);
            SDL_RenderPresent(g_ren);
            continue;
        }

        // ---- the grid, folders or list ----
        if (g_menu.kind == M_NONE && !send) {
            const Layout l = layout(g_mode == MODE_DELETE);
            if (touch.down && touch.moved && entries() > l.cols * l.rows) {          // swipe to scroll
                const int last = ((entries() + l.cols - 1) / l.cols - l.rows) * l.cols;
                g_top = top_at_touch + (touch.start_y - touch.y) / (l.cell_h / 2 + 1) * l.cols;
                g_top = g_top < 0 ? 0 : g_top > last ? last : g_top;
                if (g_sel < g_top) g_sel = g_top;
                if (g_sel >= g_top + l.rows * l.cols) g_sel = g_top + l.rows * l.cols - 1;
                clamp_sel();
            }
            if (down & HidNpadButton_AnyUp)    select_entry(&l, g_sel - l.cols);
            if (down & HidNpadButton_AnyDown)  select_entry(&l, g_sel + l.cols);
            if (down & HidNpadButton_AnyLeft)  select_entry(&l, g_sel - (l.cols > 1 ? 1 : l.rows));
            if (down & HidNpadButton_AnyRight) select_entry(&l, g_sel + (l.cols > 1 ? 1 : l.rows));
            if (down & HidNpadButton_L)        select_entry(&l, g_sel - l.cols * l.rows);
            if (down & HidNpadButton_R)        select_entry(&l, g_sel + l.cols * l.rows);
            if (tap && touch.x >= l.x && touch.x < l.x + l.cols * l.cell_w && touch.y >= l.y && touch.y < l.y + l.rows * l.cell_h) {
                const int i = g_top + (touch.y - l.y) / l.cell_h * l.cols + (touch.x - l.x) / l.cell_w;
                if (i < entries()) { g_sel = i; down |= HidNpadButton_A; }
            }
            Item *it = !at_folders() && g_count ? &g_items[g_sel] : NULL;
            if (g_mode != MODE_BROWSE) {
                if (down & (HidNpadButton_B | HidNpadButton_Plus)) {
                    g_mode = MODE_BROWSE;
                    for (int i = 0; i < g_count; i++) g_items[i].marked = false;
                } else if ((down & HidNpadButton_A) && it && !is_recording(it)) {
                    if (it->marked) it->marked = false;
                    else if (g_mode == MODE_SEND && marks() >= SHARE_MAX_FILES) SAY(TR("Maksimal 10 file", "10 files at most"));
                    else if (g_mode == MODE_DELETE && is_locked(it->name)) SAY(TR("File terkunci", "This file is locked"));
                    else it->marked = true;
                } else if (g_mode == MODE_DELETE && (down & HidNpadButton_X) && marks()) {
                    ask_delete(marks());
                } else if (g_mode == MODE_SEND && (down & HidNpadButton_Y) && marks()) {
                    out.count = 0;
                    for (int i = 0; i < g_count && out.count < SHARE_MAX_FILES; i++) {
                        if (!g_items[i].marked) continue;
                        snprintf(out.item[out.count], NX_NAME_MAX, "%s", g_items[i].name);
                        out.photo[out.count++] = g_items[i].photo;
                    }
                    send = true;
                }
            } else {
                if (down & HidNpadButton_Plus) break;
                if ((down & HidNpadButton_B) && (g_in_folder || g_by != BY_NONE)) {
                    const uint64_t key = g_key;
                    const bool folder = g_in_folder;
                    g_in_folder = false;
                    g_by = BY_NONE;
                    go_top();
                    if (folder)                                     // back onto the folder just left
                        for (int i = 0; i < g_group_count; i++)
                            if (g_groups[i] == key) g_sel = i;
                    const Layout now = layout(false);
                    follow(&now);
                } else if (down & HidNpadButton_Y) {
                    open_filter();
                } else if (down & HidNpadButton_Minus) {
                    settings_sel = 0;
                    open_settings(0);
                } else if ((down & HidNpadButton_X) && it) {
                    if (is_recording(it))        SAY(TR("Sedang direkam", "Being recorded"));
                    else {
                        g_mode = MODE_DELETE;
                        it->marked = !is_locked(it->name);
                        if (!it->marked) SAY(TR("File terkunci, buka lewat menu di layar penuh", "Locked: unlock it from the full screen menu"));
                        const Layout narrow = layout(true);
                        follow(&narrow);
                    }
                } else if ((down & HidNpadButton_A) && at_folders() && g_group_count) {
                    g_key = g_groups[g_sel];
                    g_by = g_folder_by;
                    g_in_folder = true;
                    go_top();
                } else if ((down & HidNpadButton_A) && it && !is_recording(it)) {
                    if (warn60_wanted() && fps_of(it, true) == 60) {
                        warn60_open();
                    } else if (view_open(&view, it)) {
                        viewing = true;
                        awake = !view.item.photo;
                        message = NULL;
                        continue;
                    }
                    if (g_menu.kind != M_FPS60) {
                        view_close(&view);
                        SAY(view.item.photo ? TR("Foto tidak bisa dibuka", "Cannot open the photo") : g_player_error);
                    }
                }
            }
        }

        if (send) {
            send = false;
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
            send_clear();
            out.at = 0;
            out.begun = false;
            if (!sockets || R_FAILED(nifmGetCurrentIpAddress(&ip)) || !ip) {
                SAY(TR("Wi-Fi belum terhubung (matikan mode pesawat)", "Wi-Fi is not connected (turn off airplane mode)"));
            } else {
                if (out.count == 1) video_title(out.title, sizeof(out.title), out.item[0]);
                else                snprintf(out.title, sizeof(out.title), "%d file", out.count);
                preparing = true;
                message = NULL;
                appletSetMediaPlaybackState(true);
                continue;
            }
        }

        g_zones = 0;
        g_fps_budget = 1;
        draw_browse(message);
        draw_menu();
        SDL_RenderPresent(g_ren);
        const Layout l = layout(g_mode == MODE_DELETE);
        load_one_thumb(&l);
    }
    if (viewing) view_close(&view);
    photo_poll(true);                                    // finish the file before quitting
    cut_close(&cut, false);
    send_clear();
    for (int i = 0; i < SLOTS; i++)
        if (g_thumbs[i].tex) SDL_DestroyTexture(g_thumbs[i].tex);
    if (sockets) socketExit();

quit:
    nifmExit();
    plExit();
    TTF_Quit();
    SDL_Quit();
    return 0;
}
