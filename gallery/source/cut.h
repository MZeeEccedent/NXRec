// Saves a part of a recording as a new one. Nothing is re-encoded: the pictures and sound
// are copied, so the clip starts on the last keyframe before the chosen time (within 1 s).
#pragma once
#include "mp4.h"
#include "../../sysmodule/source/mkv_muxer.c"

typedef struct {
    Mp4       src;               // the scan of the source file
    Mp4Reader in;
    MkvMuxer  out;
    char      path[512];
    int64_t   from_ms, to_ms;
    uint32_t  zero;              // time of the first copied picture
    size_t    first, next;
    int       state;             // 0 idle, 1 scanning, 2 copying
    uint8_t  *data;
    size_t    data_cap;
    uint8_t   io[MKV_WRITE_BUF_SIZE];
} Cut;

static void cut_close(Cut *c, bool keep) {
    if (c->out.is_open) mkv_close(&c->out);
    if (!keep && c->state == 2) remove(c->path);
    if (c->in.f) fclose(c->in.f);
    free(c->in.win);
    free(c->data);
    mp4_free(&c->src);
    memset(&c->in, 0, sizeof(c->in));
    c->data = NULL;
    c->data_cap = 0;
    c->state = 0;
}

static bool cut_begin(Cut *c, const char *source, const char *target, int64_t from_ms, int64_t to_ms) {
    cut_close(c, true);
    if (!mp4_begin(&c->src, source)) return false;
    snprintf(c->path, sizeof(c->path), "%s", target);
    c->from_ms = from_ms;
    c->to_ms = to_ms;
    c->state = 1;
    return true;
}

static bool cut_open_output(Cut *c) {
    const Mp4 *m = &c->src;
    bool found = false;
    for (size_t i = 0; i < m->n; i++)
        if (m->s[i].track == 1 && m->s[i].key && (!found || m->s[i].ms <= c->from_ms)) {
            c->first = i;
            c->zero = m->s[i].ms;
            found = true;
        }
    if (!found || c->zero >= c->to_ms) return false;
    // the parameter sets of the source
    const uint8_t *a = m->avcc;
    if (m->avcc_len < 12) return false;
    const size_t sps = (size_t)a[6] << 8 | a[7];
    if (8 + sps + 3 > m->avcc_len) return false;
    const size_t pps = (size_t)a[8 + sps + 1] << 8 | a[8 + sps + 2];
    if (8 + sps + 3 + pps > m->avcc_len) return false;
    if (!mp4_reader_open(&c->in, m)) return false;
    if (!mkv_open(&c->out, c->path, c->io, sizeof(c->io), false, a + 8, sps, a + 8 + sps + 3, pps, 1280, 720))
        return false;
    c->next = c->first;
    c->state = 2;
    return true;
}

// One sample of the source, read straight from its place in the file.
static const uint8_t *cut_sample(Cut *c, const Mp4Sample *s) {
    if (s->size > c->data_cap) {
        uint8_t *p = (uint8_t *)realloc(c->data, s->size);
        if (!p) return NULL;
        c->data = p;
        c->data_cap = s->size;
    }
    if (fseeko(c->in.f, s->off, SEEK_SET) != 0 || fread(c->data, 1, s->size, c->in.f) != s->size) return NULL;
    return c->data;
}

static int cut_percent(const Cut *c) {
    if (c->state == 1) return mp4_percent(&c->src) / 2;
    const int64_t all = c->to_ms - c->zero;
    if (!c->src.n || c->next >= c->src.n || all <= 0) return 99;
    const int64_t done = (int64_t)c->src.s[c->next].ms - c->zero;
    return 50 + (int)(done < 0 ? 0 : done > all ? 49 : done * 49 / all);
}

// 0 = more to do, 1 = saved, -1 = failed (the partial file is removed).
static int cut_step(Cut *c, size_t budget) {
    if (c->state == 1) {
        const int r = mp4_step(&c->src, budget);
        if (!r) return 0;
        if (r < 0 || !cut_open_output(c)) { cut_close(c, false); return -1; }
        return 0;
    }
    if (c->state != 2) return -1;
    size_t copied = 0;
    while (c->next < c->src.n && copied < budget) {
        const Mp4Sample *s = &c->src.s[c->next];
        if (s->ms > c->to_ms + 500) { c->next = c->src.n; break; }
        c->next++;
        if (s->ms < c->zero || s->ms > c->to_ms) continue;
        if (s->track == 2 && !c->src.asc_len) continue;
        const uint8_t *d = cut_sample(c, s);
        bool ok = d != NULL;
        if (ok && s->track == 1) ok = s->size > 4 && mkv_write_video_nal(&c->out, d + 4, s->size - 4, s->ms - c->zero, s->key);
        else if (ok)             ok = mkv_write_audio_mix(&c->out, (const int16_t *)d, s->size, s->ms - c->zero);
        if (!ok) { cut_close(c, false); return -1; }
        copied += s->size;
    }
    if (c->next < c->src.n) return 0;
    const bool flushed = mkv_flush(&c->out);
    cut_close(c, flushed);
    return flushed ? 1 : -1;
}
