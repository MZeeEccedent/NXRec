// The console's own recorder takes its frame rate and bit rate from system settings, which
// Atmosphere lets us override in system_settings.ini. They are read when the console starts.
// Setting names as used by SwitchStudio (GPL-3.0).
#pragma once
#include <stddef.h>
#include <string.h>

#define NXSET_PATH      "sdmc:/atmosphere/config/system_settings.ini"
#define NXSET_PATH_CFW  "sdmc:/atmosphere/config/cfw_system_settings.ini"   // some packs copy it over at boot
#define NXSET_MAX       (48 * 1024)

// Atmosphere stops the console on a malformed value, so these are fixed text.
#define NXSET_K_FPS     "continuous_recording_fps"
#define NXSET_K_RATE    "continuous_recording_video_bit_rate"
#define NXSET_K_IDR     "continuous_recording_key_frame_count"

enum { NXSET_NONE, NXSET_FPS, NXSET_RATE, NXSET_IDR };

typedef struct { const char *p; size_t n; } NxStr;

static inline NxStr nxset_trim(const char *p, size_t n) {
    while (n && (*p == ' ' || *p == '\t')) { p++; n--; }
    while (n && (p[n - 1] == ' ' || p[n - 1] == '\t' || p[n - 1] == '\r' || p[n - 1] == '\n')) n--;
    NxStr s = { p, n };
    return s;
}

static inline int nxset_is(NxStr s, const char *lit) { return s.n == strlen(lit) && !memcmp(s.p, lit, s.n); }

// Is this line "[...]"? "ours" tells whether it is [am.debug].
static inline int nxset_section(NxStr s, int *ours) {
    if (!s.n || s.p[0] != '[') return 0;
    const char *end = (const char *)memchr(s.p, ']', s.n);
    if (!end) return 0;
    *ours = nxset_is(nxset_trim(s.p + 1, (size_t)(end - s.p) - 1), "am.debug");
    return 1;
}

// Which of our keys the line sets; comments never match.
static inline int nxset_key(NxStr s, NxStr *value) {
    const char *eq = s.n ? (const char *)memchr(s.p, '=', s.n) : NULL;
    if (!eq) return NXSET_NONE;
    NxStr k = nxset_trim(s.p, (size_t)(eq - s.p));
    if (value) *value = nxset_trim(eq + 1, s.n - (size_t)(eq - s.p) - 1);
    if (nxset_is(k, NXSET_K_FPS))  return NXSET_FPS;
    if (nxset_is(k, NXSET_K_RATE)) return NXSET_RATE;
    if (nxset_is(k, NXSET_K_IDR))  return NXSET_IDR;
    return NXSET_NONE;
}

static inline size_t nxset_line(const char *p, size_t n) {
    const char *nl = (const char *)memchr(p, '\n', n);
    return nl ? (size_t)(nl - p) + 1 : n;
}

// What the file asks for now.
static inline void nxset_read(const char *text, size_t len, int *fps60, int *high) {
    int in = 0;
    *fps60 = *high = 0;
    size_t at = len >= 3 && !memcmp(text, "\xEF\xBB\xBF", 3) ? 3 : 0;
    while (at < len) {
        size_t n = nxset_line(text + at, len - at);
        NxStr s = nxset_trim(text + at, n), v;
        int ours;
        if (nxset_section(s, &ours)) in = ours;
        else if (in) {
            int k = nxset_key(s, &v);
            if (k == NXSET_FPS)  *fps60 = v.n >= 6 && !memcmp(v.p, "u32!60", 6);
            if (k == NXSET_RATE) *high  = v.n >= 12 && !memcmp(v.p, "u32!0x780000", 12);
        }
        at += n;
    }
}

typedef struct { char *p; size_t n, cap; int bad; } NxOut;

static inline void nxset_put(NxOut *o, const char *p, size_t n) {
    if (o->bad || n > o->cap - o->n) { o->bad = 1; return; }
    memcpy(o->p + o->n, p, n);
    o->n += n;
}

static inline void nxset_puts(NxOut *o, const char *s) { nxset_put(o, s, strlen(s)); }

static inline void nxset_values(NxOut *o, const char *nl, int fps60, int high) {
    if (fps60) {
        nxset_puts(o, NXSET_K_FPS " = u32!60");       nxset_puts(o, nl);
        nxset_puts(o, NXSET_K_IDR " = u32!30");       nxset_puts(o, nl);
    }
    if (high) {
        nxset_puts(o, NXSET_K_RATE " = u32!0x780000"); nxset_puts(o, nl);
    }
}

// Copies the text to "out" with only our lines changed; every other byte is kept.
// Both off removes our lines, which gives the console's own behaviour. 0 if "out" is too small.
static inline int nxset_edit(const char *text, size_t len, int fps60, int high, char *out, size_t cap, size_t *out_len) {
    NxOut o = { out, 0, cap, 0 };
    const char *first = len ? (const char *)memchr(text, '\n', len) : NULL;
    const char *nl = first && first > text && first[-1] == '\r' ? "\r\n" : "\n";
    int in = 0, done = !(fps60 || high);
    size_t at = len >= 3 && !memcmp(text, "\xEF\xBB\xBF", 3) ? 3 : 0;
    nxset_put(&o, text, at);
    while (at < len) {
        size_t n = nxset_line(text + at, len - at);
        NxStr s = nxset_trim(text + at, n);
        int ours;
        if (nxset_section(s, &ours)) {
            in = ours;
            nxset_put(&o, text + at, n);
            if (in && !done) {
                if (text[at + n - 1] != '\n') nxset_puts(&o, nl);
                nxset_values(&o, nl, fps60, high);
                done = 1;
            }
        } else if (!(in && nxset_key(s, NULL))) {
            nxset_put(&o, text + at, n);
        }
        at += n;
    }
    if (!done) {
        if (o.n && !o.bad && out[o.n - 1] != '\n') nxset_puts(&o, nl);
        if (o.n) nxset_puts(&o, nl);
        nxset_puts(&o, "[am.debug]");
        nxset_puts(&o, nl);
        nxset_values(&o, nl, fps60, high);
    }
    *out_len = o.n;
    return !o.bad;
}
