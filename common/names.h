// Recording file names.
//   "Game Name 2026-12-29 06.31.05 [0100ABCD01234000].mkv"  (v0.4.8)
//   "2026-12-29 06.31.05 [0100ABCD01234000].mkv"            (game name unknown)
//   "rec_20261229_063105_0100ABCD01234000.mkv"              (older)
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NX_NAME_MAX 160          // with the month folder

typedef struct { int year, month, day, hour, min, sec; uint64_t game; char title[80]; } NxName;

static inline const char *nx_base(const char *name) {
    const char *slash = strrchr(name, '/');
    return slash ? slash + 1 : name;
}

// 0 if the name is not one of ours.
static inline int nx_parse_name(const char *path, NxName *n) {
    const char *s = nx_base(path);
    size_t len = strlen(s);
    memset(n, 0, sizeof(*n));
    if (sscanf(s, "rec_%4d%2d%2d_%2d%2d%2d", &n->year, &n->month, &n->day, &n->hour, &n->min, &n->sec) == 6) {
        if (len == 40 && s[19] == '_') n->game = strtoull(s + 20, NULL, 16);
        return n->month >= 1 && n->month <= 12;
    }
    // tail: "YYYY-MM-DD HH.MM.SS [16 hex].mkv" = 19 + 19 + 4 characters
    if (len < 42 || s[len - 4] != '.' || s[len - 5] != ']' || s[len - 22] != '[') return 0;
    const char *date = s + len - 42;
    if (sscanf(date, "%4d-%2d-%2d %2d.%2d.%2d", &n->year, &n->month, &n->day, &n->hour, &n->min, &n->sec) != 6) return 0;
    n->game = strtoull(s + len - 21, NULL, 16);
    size_t t = date > s ? (size_t)(date - s - 1) : 0;
    if (t >= sizeof(n->title)) t = sizeof(n->title) - 1;
    memcpy(n->title, s, t);
    n->title[t] = 0;
    return n->month >= 1 && n->month <= 12;
}

// Sorts by date and time; 0 for other files.
static inline uint64_t nx_stamp(const char *path) {
    NxName n;
    if (!nx_parse_name(path, &n)) return 0;
    return ((((n.year * 100ULL + n.month) * 100 + n.day) * 100 + n.hour) * 100 + n.min) * 100 + n.sec;
}

// Makes a game title safe for a file name, at most "max" bytes, cut on a whole character.
static inline void nx_clean_title(char *out, size_t max, const char *in) {
    size_t n = 0;
    const unsigned char *p = (const unsigned char *)in;
    while (*p) {
        int more = *p < 0x80 ? 0 : (*p & 0xE0) == 0xC0 ? 1 : (*p & 0xF0) == 0xE0 ? 2 : (*p & 0xF8) == 0xF0 ? 3 : -1;
        if (more < 0) { n = 0; break; }                        // not UTF-8: give up
        int ok = 1;
        for (int i = 1; i <= more; i++) if ((p[i] & 0xC0) != 0x80) ok = 0;
        if (!ok) { n = 0; break; }
        int drop = *p < 0x20 || (!more && strchr("\\/:*?\"<>|[]", *p)) ||
                   (more == 1 && p[0] == 0xC2 && (p[1] == 0xAE || p[1] == 0xA9)) ||   // (R) (C)
                   (more == 2 && p[0] == 0xE2 && p[1] == 0x84 && p[2] == 0xA2);       // TM
        if (!drop && !(*p == ' ' && (!n || out[n - 1] == ' '))) {
            if (n + more + 1 >= max) break;
            memcpy(out + n, p, more + 1);
            n += more + 1;
        }
        p += more + 1;
    }
    while (n && (out[n - 1] == ' ' || out[n - 1] == '.')) n--;
    out[n] = 0;
}
