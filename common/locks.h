// Locked recordings: base names, one per line. The gallery and the overlay never delete them.
#pragma once
#include <stdio.h>
#include <string.h>

#define NX_LOCK_PATH "sdmc:/config/nxrec/locked.txt"

static inline int nx_locked_in(const char *path, const char *base) {
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    char line[256];
    int found = 0;
    while (!found && fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = 0;
        found = !strcmp(line, base);
    }
    fclose(f);
    return found;
}
static inline int nx_locked(const char *base) { return nx_locked_in(NX_LOCK_PATH, base); }
