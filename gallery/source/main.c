// NXRec Gallery by MZee: browse, play, delete and send recordings to a phone.
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <SDL_ttf.h>
#include <switch.h>
#include "../../common/lang.h"
#include "library.h"
#include "titles.h"
#include "player.h"
#include "qrcodegen.h"
#include "share.h"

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
#define COLS (GRIDS[g_grid].cols)
#define SHOWN (GRIDS[g_grid].cols * GRIDS[g_grid].rows)

static int           g_sel, g_top;
static char          g_current[64];      // file the recorder is writing
static SDL_Renderer *g_ren;
static TTF_Font     *g_big, *g_mid, *g_small;

typedef struct { char name[64]; SDL_Texture *tex; uint32_t used; } Thumb;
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
    int y, mo, d, h, mi, s;
    if (sscanf(name, "rec_%4d%2d%2d_%2d%2d%2d", &y, &mo, &d, &h, &mi, &s) == 6)
        snprintf(out, n, "%02d/%02d  %02d:%02d:%02d", d, mo, h, mi, s);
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
    char name[64];
    if (fscanf(f, "%d %llu %u %u %63s", &state, &ts, &limit, &elapsed, name) == 5 && state)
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
static int is_recording(const Item *it) { return strcmp(base_name(it->name), g_current) == 0; }
static void clamp_top(int top);

// Rebuilds the shown list and reads sizes and lengths for it.
static void show_view(void) {
    library_view(g_view, g_oldest);
    for (int i = 0; i < g_count; i++) {
        char path[128];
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
}

static void change_group(int dir) {
    if (g_view == VIEW_GAME || g_group_count < 2) return;     // games are picked from a list
    g_group = (g_group + dir + g_group_count) % g_group_count;
    g_sel = g_top = 0;
    show_view();
}

static void group_title(char *out, size_t n) {
    static const char *const id[12] = { "Januari", "Februari", "Maret", "April", "Mei", "Juni", "Juli",
                                        "Agustus", "September", "Oktober", "November", "Desember" };
    static const char *const en[12] = { "January", "February", "March", "April", "May", "June", "July",
                                        "August", "September", "October", "November", "December" };
    uint64_t key = g_group < g_group_count ? g_groups[g_group] : 0;
    if (g_view == VIEW_ALL)         snprintf(out, n, "%s", TR("Semua rekaman", "All recordings"));
    else if (g_view == VIEW_GAME)   snprintf(out, n, "%s", key ? title_name(key) : TR("Game tidak diketahui", "Unknown game"));
    else if (key)                   snprintf(out, n, "%s %d", TR(id[key % 100 - 1], en[key % 100 - 1]), (int)(key / 100));
    else                            snprintf(out, n, "%s", TR("Lainnya", "Other"));
}

static void save_settings(void) {
    mkdir("sdmc:/config", 0777);
    mkdir("sdmc:/config/nxrec", 0777);
    FILE *f = fopen("sdmc:/config/nxrec/gallery.txt", "w");
    if (f) { fprintf(f, "%d %d %d\n", g_grid, g_view, g_oldest); fclose(f); }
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
        int grid, view, oldest;
        int n = fscanf(f, "%d %d %d", &grid, &view, &oldest);
        if (n >= 2 && grid >= 0 && grid < 3 && view >= 0 && view < VIEW_MODES) {
            g_grid = n == 2 ? 2 - grid : grid;      // v0.4.4 counted from large to small
            g_view = view;
            g_oldest = n == 3 && oldest == 1;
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
        char path[128];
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

// Footer buttons, also touch targets.
enum { BTN_PLAY, BTN_DELETE, BTN_SEND, BTN_SETTINGS, BTN_EXIT, BTNS };
static const int BTN_X[BTNS + 1] = { 32, 224, 440, 760, 1070, 1280 };
enum { SET_GRID, SET_VIEW, SET_SORT, SET_LANG, SET_ROWS };
#define SET_Y 250
#define SET_STEP 80

static void draw_settings(int row) {
    static const char *const grids_id[3] = { "Kecil (5 x 4)", "Sedang (4 x 3)", "Besar (3 x 2)" };
    static const char *const grids_en[3] = { "Small (5 x 4)", "Medium (4 x 3)", "Large (3 x 2)" };
    const char *name[SET_ROWS] = { TR("Ukuran grid", "Grid size"), TR("Tampilan", "View"), TR("Urutan", "Order"),
                                   TR("Bahasa", "Language") };
    const char *value[SET_ROWS] = { TR(grids_id[g_grid], grids_en[g_grid]),
                                    g_view == VIEW_ALL ? TR("Semua", "All") :
                                    g_view == VIEW_GAME ? TR("Per game", "By game") : TR("Per bulan", "By month"),
                                    g_oldest ? TR("Terlama dulu", "Oldest first") : TR("Terbaru dulu", "Newest first"),
                                    TR("Indonesia", "English") };
    box(0, 0, 1280, 720, 0, 0, 0, 170);
    box(280, 150, 720, 490, 30, 30, 46, 255);
    text(g_big, 320, 176, WHITE, TR("Pengaturan", "Settings"));
    for (int i = 0; i < SET_ROWS; i++) {
        int y = SET_Y + i * SET_STEP;
        if (i == row) box(300, y, 680, SET_STEP - 8, 150, 32, 64, 255);
        text(g_mid, 328, y + 18, WHITE, name[i]);
        text(g_mid, 660, y + 18, WHITE, value[i]);
    }
    text(g_small, 320, 594, GREY, TR("A / Kiri / Kanan  Ganti        B  Tutup", "A / Left / Right  Change        B  Close"));
}

// "By game": a list of games first, then the recordings of the chosen one.
#define PICK_Y 80
#define PICK_STEP 72
#define PICK_ROWS 8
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

static void open_game(void) {
    if (!g_group_count) return;
    g_group = pick_group(g_pick);
    g_sel = g_top = 0;
    g_picking = 0;
    show_view();
}

static void draw_picker(const char *message, int settings_row) {
    char line[160], name[96], when[64];
    SDL_SetRenderDrawColor(g_ren, 16, 16, 24, 255);
    SDL_RenderClear(g_ren);
    snprintf(line, sizeof(line), "%s   (%d)", TR("Pilih game", "Choose a game"), g_group_count);
    text(g_big, 36, 18, WHITE, line);
    text(g_small, 1100, 28, GREY, "v0.4.6  MZee");
    if (!g_group_count) text(g_big, 36, 120, GREY, TR("Belum ada rekaman di videos/NXRec", "No recordings in videos/NXRec"));
    for (int i = 0; i < PICK_ROWS && g_pick_top + i < g_group_count; i++) {
        uint64_t key = g_groups[pick_group(g_pick_top + i)];
        int y = PICK_Y + i * PICK_STEP, count = 0;
        when[0] = 0;
        for (int k = 0; k < g_total; k++) {
            if (game_of(g_all[k].name) != key) continue;
            if (!count++) nice_name(when, sizeof(when), base_name(g_all[k].name));    // the newest one
        }
        box(32, y, 1216, PICK_STEP - 8, 36, 36, 50, 255);
        if (g_pick_top + i == g_pick) box(32, y, 1216, PICK_STEP - 8, 180, 36, 70, 255);
        snprintf(name, sizeof(name), "%s", key ? title_name(key) : TR("Game tidak diketahui", "Unknown game"));
        snprintf(line, sizeof(line), "%s", name);
        for (size_t len = strlen(name); len > 1 && text_width(g_mid, line) > 680; ) {
            do len--; while (len && ((unsigned char)name[len] & 0xC0) == 0x80);
            name[len] = 0;
            snprintf(line, sizeof(line), "%s...", name);
        }
        text(g_mid, 56, y + 16, WHITE, line);
        snprintf(line, sizeof(line), "%d %s", count, TR("rekaman", count == 1 ? "video" : "videos"));
        text(g_mid, 790, y + 16, WHITE, line);
        text(g_small, 1000, y + 20, GREY, when);
    }
    if (message) {
        box(0, FOOT_Y - 2, 1280, 48, 120, 40, 40, 255);
        text(g_mid, 36, FOOT_Y + 4, WHITE, message);
    } else {
        text(g_mid, BTN_X[BTN_PLAY], FOOT_Y + 4, WHITE, TR("A  Buka", "A  Open"));
        text(g_mid, BTN_X[BTN_SETTINGS], FOOT_Y + 4, WHITE, TR("-  Pengaturan", "-  Settings"));
        text(g_mid, BTN_X[BTN_EXIT], FOOT_Y + 4, WHITE, TR("+  Keluar", "+  Exit"));
    }
    if (settings_row >= 0) draw_settings(settings_row);
    SDL_RenderPresent(g_ren);
}

static void draw_grid(bool confirm, const char *message, int settings_row) {
    char line[128], name[64], month[96];
    const Grid *gr = &GRIDS[g_grid];
    if (g_picking) { draw_picker(message, settings_row); return; }
    SDL_SetRenderDrawColor(g_ren, 16, 16, 24, 255);
    SDL_RenderClear(g_ren);
    group_title(month, sizeof(month));
    snprintf(line, sizeof(line), "%s   (%d)", month, g_count);
    // long game names must not run into the ZL/ZR hint; cut on whole UTF-8 characters
    for (size_t len = strlen(month); len > 1 && text_width(g_big, line) > 560; ) {
        do len--; while (len && ((unsigned char)month[len] & 0xC0) == 0x80);
        month[len] = 0;
        snprintf(line, sizeof(line), "%s...   (%d)", month, g_count);
    }
    text(g_big, 36, 18, WHITE, line);
    if (g_view == VIEW_GAME)    text(g_mid, 620, 24, WHITE, TR("B  Daftar game", "B  Game list"));
    else if (g_group_count > 1) text(g_mid, 620, 24, WHITE, TR("ZL  Bulan  ZR", "ZL  Month  ZR"));
    text(g_small, 1100, 28, GREY, "v0.4.6  MZee");
    if (!g_count) text(g_big, 36, 120, GREY, TR("Belum ada rekaman di videos/NXRec", "No recordings in videos/NXRec"));
    for (int i = 0; i < SHOWN && g_top + i < g_count; i++) {
        const Item *it = &g_items[g_top + i];
        int x = GRID_X + i % COLS * gr->cell_w, y = GRID_Y + i / COLS * gr->cell_h;
        int px = x + (gr->cell_w - gr->pic_w) / 2, py = y + 6;
        if (g_top + i == g_sel) box(px - 8, y, gr->pic_w + 16, gr->cell_h - 4, 180, 36, 70, 255);
        box(px, py, gr->pic_w, gr->pic_h, 36, 36, 50, 255);
        const Thumb *t = find_thumb(it->name);
        if (t && t->tex) {
            SDL_Rect dst = { px, py, gr->pic_w, gr->pic_h };
            SDL_RenderCopy(g_ren, t->tex, NULL, &dst);
        }
        if (is_recording(it)) {
            text(g_small, px + 12, py + gr->pic_h / 2 - 14, WHITE, TR("sedang direkam", "recording now"));
        } else {
            char len[16] = "--:--";
            if (it->seconds) clock_text(len, sizeof(len), it->seconds);
            int w = text_width(g_small, len);
            box(px + gr->pic_w - w - 16, py + gr->pic_h - 34, w + 12, 30, 0, 0, 0, 190);
            text(g_small, px + gr->pic_w - w - 10, py + gr->pic_h - 33, WHITE, len);
            snprintf(line, sizeof(line), "%.0f MB", it->size / 1048576.0);
            w = text_width(g_small, line);
            box(px + 4, py + gr->pic_h - 34, w + 12, 30, 0, 0, 0, 190);
            text(g_small, px + 10, py + gr->pic_h - 33, WHITE, line);
        }
        nice_name(name, sizeof(name), base_name(it->name));
        text(g_small, px, py + gr->pic_h + 2, WHITE, name);
    }
    if (message) {
        box(0, FOOT_Y - 2, 1280, 48, 120, 40, 40, 255);
        text(g_mid, 36, FOOT_Y + 4, WHITE, message);
    } else {
        const char *label[BTNS] = { TR("A  Putar", "A  Play"), TR("X  Hapus", "X  Delete"),
                                    TR("Y  Kirim ke HP", "Y  Send to phone"), TR("-  Pengaturan", "-  Settings"),
                                    TR("+  Keluar", "+  Exit") };
        for (int i = 0; i < BTNS; i++) text(g_mid, BTN_X[i], FOOT_Y + 4, WHITE, label[i]);
    }
    if (confirm) {
        box(330, 240, 620, 240, 40, 40, 60, 255);
        text(g_big, 370, 270, WHITE, TR("Hapus rekaman ini?", "Delete this video?"));
        nice_name(name, sizeof(name), base_name(g_items[g_sel].name));
        text(g_mid, 370, 326, GREY, name);
        box(370, 390, 250, 62, 150, 35, 60, 255);
        text(g_mid, 420, 404, WHITE, TR("A  Hapus", "A  Delete"));
        box(660, 390, 250, 62, 70, 70, 90, 255);
        text(g_mid, 710, 404, WHITE, TR("B  Batal", "B  Cancel"));
    }
    if (settings_row >= 0) draw_settings(settings_row);
    SDL_RenderPresent(g_ren);
}

static void draw_share(const uint8_t *qr, const char *url, const char *title) {
    SDL_SetRenderDrawColor(g_ren, 16, 16, 24, 255);
    SDL_RenderClear(g_ren);
    text(g_big, 60, 40, WHITE, TR("Kirim ke HP", "Send to phone"));
    text(g_mid, 60, 100, GREY, title);
    int size = qrcodegen_getSize(qr), dot = 420 / (size + 8), side = dot * (size + 8);
    int left = 60, top = 170;
    box(left, top, side, side, 255, 255, 255, 255);           // white border is part of the code
    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++)
            if (qrcodegen_getModule(qr, x, y)) box(left + (x + 4) * dot, top + (y + 4) * dot, dot, dot, 0, 0, 0, 255);
    text(g_mid, 560, 190, WHITE, TR("1. HP dan Switch di Wi-Fi yang sama", "1. Phone and Switch on the same Wi-Fi"));
    text(g_mid, 560, 240, WHITE, TR("2. Scan QR ini dengan kamera HP", "2. Scan this QR with the phone camera"));
    text(g_mid, 560, 290, WHITE, TR("3. Tekan Unduh di browser", "3. Tap Download in the browser"));
    text(g_small, 560, 360, GREY, TR("Atau ketik alamat ini:", "Or type this address:"));
    text(g_mid, 560, 396, WHITE, url);
    char line[96];
    snprintf(line, sizeof(line), "%s: %.1f MB", TR("Terkirim", "Sent"), SDL_AtomicGet(&g_share.sent_kb) / 1024.0);
    text(g_mid, 560, 470, WHITE, line);
    text(g_small, 560, 530, GREY, TR("Tetap di layar ini sampai unduhan selesai.", "Stay on this screen until the download ends."));
    text(g_mid, 60, FOOT_Y, WHITE, TR("B  Selesai", "B  Done"));
    SDL_RenderPresent(g_ren);
}

static void draw_player(const Player *p, SDL_Texture *tex, const char *title, bool osd) {
    SDL_SetRenderDrawColor(g_ren, 0, 0, 0, 255);
    SDL_RenderClear(g_ren);
    if (tex) SDL_RenderCopy(g_ren, tex, NULL, NULL);
    if (osd) {
        char now[16], end[16], line[48];
        int64_t pos = p->pos_ms < 0 ? p->skip_ms : p->pos_ms;
        box(0, 0, 1280, 70, 0, 0, 0, 160);
        text(g_mid, 30, 18, WHITE, TR("B  Kembali", "B  Back"));
        text(g_mid, 250, 18, GREY, title);
        box(0, 610, 1280, 110, 0, 0, 0, 160);
        box(100, 640, 1080, 8, 90, 90, 100, 255);
        int w = p->dur_ms ? (int)(1080 * pos / p->dur_ms) : 0;
        box(100, 640, w, 8, 235, 50, 75, 255);
        box(100 + w - 7, 634, 14, 20, 255, 255, 255, 255);
        clock_text(now, sizeof(now), (int)(pos / 1000));
        clock_text(end, sizeof(end), (int)(p->dur_ms / 1000));
        snprintf(line, sizeof(line), "%s / %s", now, end);
        text(g_mid, 100, 666, WHITE, line);
        text(g_mid, 460, 666, GREY, p->paused ? TR("A  Putar", "A  Play") : "A  Pause");
        text(g_mid, 660, 666, GREY, TR("Kiri/Kanan 10 dtk    L/R 1 mnt", "Left/Right 10 s    L/R 1 min"));
    }
    SDL_RenderPresent(g_ren);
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
    g_big = TTF_OpenFontRW(SDL_RWFromMem(font.address, font.size), 1, 36);
    g_mid = TTF_OpenFontRW(SDL_RWFromMem(font.address, font.size), 1, 28);
    g_small = TTF_OpenFontRW(SDL_RWFromMem(font.address, font.size), 1, 22);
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
    bool playing = false, confirm = false, sharing = false, sockets = false;
    static uint8_t qr[qrcodegen_BUFFER_LEN_MAX], qr_temp[qrcodegen_BUFFER_LEN_MAX];
    char url[96] = "";
    const char *message = NULL;
    char title[64] = "";
    int osd = 0, top_at_touch = 0, frames_since_check = 0, settings_row = -1, pick_top_at_touch = 0;
    scan();
    if (g_view == VIEW_GAME) open_picker();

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
            if (down || touch.down) osd = 240;
            bool back = (down & HidNpadButton_B) || (tap && touch.y < 70 && touch.x < 200);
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
            bool toggle = (down & HidNpadButton_A) || (tap && touch.y >= 70 && touch.y < 600);
            if (toggle) {
                if (player.ended) player_seek(&player, 0);
                else              player_pause(&player, !player.paused);
            }
            int64_t pos = player.pos_ms < 0 ? player.skip_ms : player.pos_ms;
            if (down & HidNpadButton_AnyLeft)  player_seek(&player, pos - 10000);
            if (down & HidNpadButton_AnyRight) player_seek(&player, pos + 10000);
            if (down & HidNpadButton_L)        player_seek(&player, pos - 60000);
            if (down & HidNpadButton_R)        player_seek(&player, pos + 60000);
            if (touch.up && touch.start_y >= 610 && player.dur_ms)      // tap or drag on the bar
                player_seek(&player, player.dur_ms * (touch.x - 100) / 1080);

            if (player_update(&player)) {
                const AVFrame *f = player.frame;
                if (f->format == AV_PIX_FMT_YUV420P || f->format == AV_PIX_FMT_YUVJ420P) {
                    if (!tex) tex = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_IYUV, SDL_TEXTUREACCESS_STREAMING,
                                                      f->width, f->height);
                    SDL_UpdateYUVTexture(tex, NULL, f->data[0], f->linesize[0], f->data[1], f->linesize[1],
                                         f->data[2], f->linesize[2]);
                }
            }
            if (osd > 0 && !player.paused) osd--;
            draw_player(&player, tex, title, osd > 0 || player.paused);
            continue;
        }

        if (sharing) {
            if ((down & (HidNpadButton_B | HidNpadButton_Plus)) || (tap && touch.y >= FOOT_Y - 10 && touch.x < 300)) {
                share_stop();
                sharing = false;
                appletSetMediaPlaybackState(false);
                continue;
            }
            draw_share(qr, url, title);
            continue;
        }

        if (++frames_since_check >= 120) { frames_since_check = 0; read_current(); }
        if (settings_row >= 0) {
            int change = 0;
            if (down & (HidNpadButton_B | HidNpadButton_Minus | HidNpadButton_Plus)) settings_row = -1;
            else if (down & HidNpadButton_AnyUp)   settings_row = (settings_row + SET_ROWS - 1) % SET_ROWS;
            else if (down & HidNpadButton_AnyDown) settings_row = (settings_row + 1) % SET_ROWS;
            else if (down & (HidNpadButton_A | HidNpadButton_AnyRight)) change = 1;
            else if (down & HidNpadButton_AnyLeft) change = -1;
            else if (tap) {
                if (touch.x < 280 || touch.x >= 1000 || touch.y < 150 || touch.y >= 640) settings_row = -1;
                else if (touch.y >= SET_Y && (touch.y - SET_Y) / SET_STEP < SET_ROWS) {
                    settings_row = (touch.y - SET_Y) / SET_STEP;
                    change = 1;
                }
            }
            if (change) {
                if (settings_row == SET_GRID)      g_grid = (g_grid + change + 3) % 3;
                else if (settings_row == SET_VIEW) {
                    g_view = (g_view + change + VIEW_MODES) % VIEW_MODES;
                    g_group_count = g_group = 0;    // months and games do not share positions
                }
                else if (settings_row == SET_SORT) g_oldest = !g_oldest;
                else                               g_lang = !g_lang;
                save_settings();
                g_sel = g_top = 0;
                show_view();
                if (settings_row == SET_VIEW) {
                    g_picking = 0;
                    if (g_view == VIEW_GAME) open_picker();
                }
            }
            draw_grid(false, NULL, settings_row);
            load_one_thumb();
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
            if (tap && touch.y >= FOOT_Y - 4) {
                if (touch.x < BTN_X[BTN_DELETE])        open = true;
                else if (touch.x >= BTN_X[BTN_EXIT])    break;
                else if (touch.x >= BTN_X[BTN_SETTINGS]) settings = true;
            } else if (tap && touch.y >= PICK_Y) {
                int row = g_pick_top + (touch.y - PICK_Y) / PICK_STEP;
                if (row < g_group_count && row < g_pick_top + PICK_ROWS) { g_pick = row; open = true; }
            }
            if (settings) { settings_row = 0; message = NULL; }
            else if (open) open_game();
            draw_grid(false, message, -1);
            continue;
        }

        bool play = false, ask = false, send = false;
        if (confirm) {
            bool yes = (down & HidNpadButton_A) || (tap && touch.y >= 390 && touch.y < 452 && touch.x >= 370 && touch.x < 620);
            bool no = (down & HidNpadButton_B) || (tap && touch.y >= 390 && touch.y < 452 && touch.x >= 660 && touch.x < 910);
            if (yes) {
                char path[128];
                read_current();
                if (!is_current()) {
                    item_path(path, sizeof(path), g_sel);
                    message = remove(path) == 0 ? NULL : TR("Gagal menghapus", "Could not delete");
                    uint64_t game = g_group_count ? g_groups[g_group] : 0;
                    scan();
                    // that was the game's last video: back to the list
                    if (g_view == VIEW_GAME && (!g_group_count || g_groups[g_group] != game)) open_picker();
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
            bool settings = down & HidNpadButton_Minus;
            if (g_view == VIEW_GAME && (down & HidNpadButton_B)) { open_picker(); continue; }
            if (down & HidNpadButton_ZL) change_group(1);       // older
            if (down & HidNpadButton_ZR) change_group(-1);      // newer
            if (touch.down && touch.moved && g_count > SHOWN) {          // swipe to scroll
                clamp_top(top_at_touch + (touch.start_y - touch.y) / (GRIDS[g_grid].cell_h / 2) * COLS);
                if (g_sel < g_top) g_sel = g_top;
                if (g_sel >= g_top + SHOWN) g_sel = g_top + SHOWN - 1;
            }
            const Grid *gr = &GRIDS[g_grid];
            if (tap && touch.y >= FOOT_Y - 4) {
                if (touch.x < BTN_X[BTN_DELETE])        play = true;
                else if (touch.x < BTN_X[BTN_SEND])     ask = true;
                else if (touch.x < BTN_X[BTN_SETTINGS]) send = true;
                else if (touch.x < BTN_X[BTN_EXIT])     settings = true;
                else break;
            } else if (tap && touch.y < GRID_Y && touch.x >= 600 && touch.x < 820) {
                if (g_view == VIEW_GAME) { open_picker(); continue; }
                change_group(touch.x < 710 ? 1 : -1);
            } else if (tap && touch.x >= GRID_X && touch.y >= GRID_Y && (touch.x - GRID_X) / gr->cell_w < COLS) {
                int i = g_top + (touch.y - GRID_Y) / gr->cell_h * COLS + (touch.x - GRID_X) / gr->cell_w;
                if (i < g_count && i < g_top + SHOWN) { g_sel = i; play = true; }
            }
            if (settings) { settings_row = 0; message = NULL; }
        }
        if (ask && g_count && !is_current()) confirm = true;
        if (send && g_count && !is_current()) {
            u32 ip = 0;
            if (!sockets) sockets = R_SUCCEEDED(socketInitializeDefault());
            char path[128];
            item_path(path, sizeof(path), g_sel);
            u32 secret = 0;
            randomGet(&secret, sizeof(secret));
            if (!sockets || R_FAILED(nifmGetCurrentIpAddress(&ip)) || !ip) {
                message = TR("Wi-Fi belum terhubung (matikan mode pesawat)", "Wi-Fi is not connected (turn off airplane mode)");
            } else if (!share_start(path, base_name(g_items[g_sel].name), (long long)g_items[g_sel].size, secret, g_lang)) {
                message = TR("Server tidak bisa dijalankan", "Could not start the server");
            } else {
                const uint8_t *b = (const uint8_t *)&ip;
                snprintf(url, sizeof(url), "http://%u.%u.%u.%u:%d/%s", b[0], b[1], b[2], b[3], g_share.port, g_share.token);
                if (qrcodegen_encodeText(url, qr_temp, qr, qrcodegen_Ecc_MEDIUM, qrcodegen_VERSION_MIN,
                                         qrcodegen_VERSION_MAX, qrcodegen_Mask_AUTO, true)) {
                    nice_name(title, sizeof(title), base_name(g_items[g_sel].name));
                    sharing = true;
                    message = NULL;
                    appletSetMediaPlaybackState(true);
                    continue;
                }
                share_stop();
            }
        }
        if (play && g_count && !is_current()) {
            char path[128];
            item_path(path, sizeof(path), g_sel);
            if (player_open(&player, path)) {
                if (!player.dur_ms) player.dur_ms = g_items[g_sel].size / 640;   // unfinished file: estimate
                nice_name(title, sizeof(title), base_name(g_items[g_sel].name));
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
    share_stop();
    if (sockets) socketExit();

quit:
    nifmExit();
    plExit();
    TTF_Quit();
    SDL_Quit();
    return 0;
}
