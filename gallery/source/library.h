// The list of recordings: scanning the folders, months, and the current view.
#pragma once
#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "../../common/names.h"

#define MAX_ITEMS 1024
#define MAX_GROUPS 256

enum { VIEW_MONTH, VIEW_ALL, VIEW_GAME, VIEW_MODES };

typedef struct { char name[NX_NAME_MAX]; uint64_t size; int seconds; } Item;   // name: "2026-12/….mkv"

static Item g_all[MAX_ITEMS], g_items[MAX_ITEMS];       // everything / what is shown
static int  g_total, g_count;
static uint64_t g_groups[MAX_GROUPS];                   // months (yyyymm) or game IDs, newest first
static int  g_group_count, g_group;                     // 0 = unknown month or game

static const char *base_name(const char *name) {
    const char *slash = strrchr(name, '/');
    return slash ? slash + 1 : name;
}

static int month_of(const char *name) {
    NxName n;
    return nx_parse_name(name, &n) ? n.year * 100 + n.month : 0;
}

// Title ID of the game; 0 for recordings made before v0.4.5.
static uint64_t game_of(const char *name) {
    NxName n;
    return nx_parse_name(name, &n) ? n.game : 0;
}

static int newest_first(const void *a, const void *b) {
    const char *x = ((const Item *)a)->name, *y = ((const Item *)b)->name;
    const uint64_t sx = nx_stamp(x), sy = nx_stamp(y);
    return sx != sy ? (sx < sy ? 1 : -1) : strcmp(base_name(y), base_name(x));
}

static void add_file(const char *folder, const char *file) {
    size_t len = strlen(file);
    if (g_total >= MAX_ITEMS || len < 5 || strcmp(file + len - 4, ".mkv")) return;
    Item *it = &g_all[g_total];
    if (snprintf(it->name, sizeof(it->name), "%s%s", folder, file) >= (int)sizeof(it->name)) return;
    it->size = 0;
    it->seconds = 0;
    g_total++;
}

// Looks in the main folder (older recordings) and in the month folders.
static void library_scan(const char *root) {
    g_total = 0;
    DIR *d = opendir(root);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            if (strlen(e->d_name) != 7 || e->d_name[4] != '-') { add_file("", e->d_name); continue; }
            char sub[128], folder[12];
            snprintf(sub, sizeof(sub), "%s/%.7s", root, e->d_name);
            snprintf(folder, sizeof(folder), "%.7s/", e->d_name);
            DIR *m = opendir(sub);
            if (!m) continue;
            struct dirent *f;
            while ((f = readdir(m))) add_file(folder, f->d_name);
            closedir(m);
        }
        closedir(d);
    }
    qsort(g_all, g_total, sizeof(Item), newest_first);
}

// Fills g_items with one month, one game, or everything.
static void library_view(int mode, int oldest_first) {
    uint64_t wanted = g_group < g_group_count ? g_groups[g_group] : 0;
    int had = g_group < g_group_count;
    g_group_count = g_group = 0;
    for (int i = 0; mode != VIEW_ALL && i < g_total && g_group_count < MAX_GROUPS; i++) {
        uint64_t key = mode == VIEW_GAME ? game_of(g_all[i].name) : (uint64_t)month_of(g_all[i].name);
        int known = 0;
        for (int k = 0; k < g_group_count; k++) known |= g_groups[k] == key;
        if (!known) g_groups[g_group_count++] = key;
    }
    for (int k = 0; had && k < g_group_count; k++)
        if (g_groups[k] == wanted) g_group = k;
    g_count = 0;
    for (int n = 0; n < g_total; n++) {
        const Item *it = &g_all[oldest_first ? g_total - 1 - n : n];
        uint64_t key = mode == VIEW_GAME ? game_of(it->name) : (uint64_t)month_of(it->name);
        if (mode == VIEW_ALL || (g_group_count && key == g_groups[g_group])) g_items[g_count++] = *it;
    }
}
