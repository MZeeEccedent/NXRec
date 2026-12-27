// Game names for title IDs, read from the console.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <switch.h>

#define TITLE_CACHE 128

typedef struct { uint64_t id; char name[96]; } Title;
static Title g_titles[TITLE_CACHE];
static int   g_title_count;

// Newer games store names compressed; if libnx cannot read one it may give junk.
static int readable(const char *s) {
    const unsigned char *p = (const unsigned char *)s;
    if (!*p) return 0;
    while (*p) {
        int more = *p < 0x80 ? 0 : (*p & 0xE0) == 0xC0 ? 1 : (*p & 0xF0) == 0xE0 ? 2 : (*p & 0xF8) == 0xF0 ? 3 : -1;
        if (more < 0 || *p < 0x20) return 0;
        for (p++; more; more--, p++)
            if ((*p & 0xC0) != 0x80) return 0;
    }
    return 1;
}

static const char *title_name(uint64_t id) {
    for (int i = 0; i < g_title_count; i++)
        if (g_titles[i].id == id) return g_titles[i].name;
    Title *t = &g_titles[g_title_count < TITLE_CACHE ? g_title_count++ : TITLE_CACHE - 1];
    t->id = id;
    snprintf(t->name, sizeof(t->name), "Game %016llX", (unsigned long long)id);
    NsApplicationControlData *data = (NsApplicationControlData *)malloc(sizeof(*data));
    u64 size = 0;
    if (data && R_SUCCEEDED(nsInitialize())) {
        NacpLanguageEntry *lang = NULL;
        if (R_SUCCEEDED(nsGetApplicationControlData(NsApplicationControlSource_Storage, id, data, sizeof(*data), &size)) &&
            R_SUCCEEDED(nacpGetLanguageEntry(&data->nacp, &lang)) && lang && readable(lang->name))
            snprintf(t->name, sizeof(t->name), "%.95s", lang->name);
        nsExit();
    }
    free(data);
    return t->name;
}
