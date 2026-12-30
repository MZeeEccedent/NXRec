// The list of recordings: scanning the folders, months, and the current view.
#pragma once
#include <dirent.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "../../common/names.h"

#define MAX_ITEMS 1024
#define MAX_GROUPS 256

enum { TYPE_ALL, TYPE_VIDEO, TYPE_PHOTO };
enum { BY_NONE, BY_GAME, BY_MONTH };

// name: "2026-12/….mkv" or "Foto/… 1234.jpg"
typedef struct { char name[NX_NAME_MAX]; uint64_t size; int seconds; bool photo, marked; } Item;

static Item g_all[MAX_ITEMS], g_items[MAX_ITEMS];       // everything / what is shown
static int  g_total, g_count;
static uint64_t g_groups[MAX_GROUPS];                   // months (yyyymm) or game IDs, newest first
static int  g_group_size[MAX_GROUPS], g_group_count;

static const char *base_name(const char *name) {
    const char *slash = strrchr(name, '/');
    return slash ? slash + 1 : name;
}

// Like nx_parse_name, also for a photo: it is named after its video, plus the moment in ms.
static int item_parse(const char *name, NxName *n, int *ms) {
    if (ms) *ms = 0;
    if (nx_parse_name(name, n)) return 1;
    const char *base = base_name(name), *dot = strrchr(base, '.');
    if (!dot || (strcmp(dot, ".jpg") && strcmp(dot, ".bmp"))) return 0;
    const char *space = dot;
    while (space > base && space[-1] >= '0' && space[-1] <= '9') space--;
    if (space == dot || space <= base + 1 || space[-1] != ' ') return 0;
    char video[NX_NAME_MAX + 8];
    snprintf(video, sizeof(video), "%.*s.mkv", (int)(space - 1 - base), base);
    if (ms) *ms = atoi(space);
    return nx_parse_name(video, n);
}

static uint64_t item_stamp(const char *name) {
    NxName n;
    if (!item_parse(name, &n, NULL)) return 0;
    return ((((n.year * 100ULL + n.month) * 100 + n.day) * 100 + n.hour) * 100 + n.min) * 100 + n.sec;
}

// The month (yyyymm) or the title ID; 0 if unknown.
static uint64_t key_of(const char *name, int by) {
    NxName n;
    if (!item_parse(name, &n, NULL)) return 0;
    return by == BY_GAME ? n.game : (uint64_t)(n.year * 100 + n.month);
}

static int newest_first(const void *a, const void *b) {
    const char *x = ((const Item *)a)->name, *y = ((const Item *)b)->name;
    const uint64_t sx = item_stamp(x), sy = item_stamp(y);
    return sx != sy ? (sx < sy ? 1 : -1) : strcmp(base_name(y), base_name(x));
}

static void add_file(const char *folder, const char *file, bool photo) {
    size_t len = strlen(file);
    if (g_total >= MAX_ITEMS || len < 5) return;
    const char *ext = file + len - 4;
    if (photo ? strcmp(ext, ".jpg") && strcmp(ext, ".bmp") : strcmp(ext, ".mkv") != 0) return;
    Item *it = &g_all[g_total];
    memset(it, 0, sizeof(*it));
    if (snprintf(it->name, sizeof(it->name), "%s%s", folder, file) >= (int)sizeof(it->name)) return;
    it->photo = photo;
    g_total++;
}

static void scan_folder(const char *root, const char *folder, bool photo) {
    char path[160], prefix[16];
    snprintf(path, sizeof(path), "%s/%s", root, folder);
    snprintf(prefix, sizeof(prefix), "%s/", folder);
    DIR *d = opendir(path);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) add_file(prefix, e->d_name, photo);
    closedir(d);
}

// Videos in the main folder (older ones) and the month folders, photos in Foto.
static void library_scan(const char *root) {
    g_total = 0;
    DIR *d = opendir(root);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            if (strlen(e->d_name) != 7 || e->d_name[4] != '-') { add_file("", e->d_name, false); continue; }
            char folder[8];
            snprintf(folder, sizeof(folder), "%.7s", e->d_name);
            scan_folder(root, folder, false);
        }
        closedir(d);
    }
    scan_folder(root, "Foto", true);
    qsort(g_all, g_total, sizeof(Item), newest_first);
}

static bool type_fits(const Item *it, int type) {
    return type == TYPE_ALL || (type == TYPE_PHOTO) == it->photo;
}

// The months or games there are, among items of one type.
static void library_groups(int by, int type) {
    g_group_count = 0;
    for (int i = 0; i < g_total; i++) {
        if (!type_fits(&g_all[i], type)) continue;
        const uint64_t key = key_of(g_all[i].name, by);
        int k = 0;
        while (k < g_group_count && g_groups[k] != key) k++;
        if (k == g_group_count) {
            if (k == MAX_GROUPS) continue;
            g_groups[k] = key;
            g_group_size[k] = 0;
            g_group_count++;
        }
        g_group_size[k]++;
    }
}

// Fills g_items with what passes the filter.
static void library_view(int type, int by, uint64_t key, int oldest_first) {
    g_count = 0;
    for (int n = 0; n < g_total; n++) {
        const Item *it = &g_all[oldest_first ? g_total - 1 - n : n];
        if (type_fits(it, type) && (by == BY_NONE || key_of(it->name, by) == key)) g_items[g_count++] = *it;
    }
}
