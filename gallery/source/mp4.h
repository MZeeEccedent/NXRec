// Offers an NXRec MKV as an MP4 without writing a copy: the H.264 and AAC data is
// reused as it is, only the container differs. First the file is scanned for its
// samples, then the MP4 header is built in memory and the samples are read on demand.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MP4_WINDOW (256 * 1024)

typedef struct { uint32_t off, size, ms; uint8_t track, key; } Mp4Sample;   // recordings stay below 4 GB

typedef struct {
    char       path[256];
    FILE      *f;                 // open while scanning
    uint64_t   file_size, pos;
    uint8_t   *win;
    uint64_t   win_pos;
    size_t     win_len;
    uint32_t   cluster_ms;
    Mp4Sample *s;
    size_t     n, cap;
    uint8_t    avcc[160], asc[16];
    size_t     avcc_len, asc_len;
    uint8_t   *head;              // ftyp + moov + mdat header
    size_t     head_len;
    uint64_t  *out;               // where each sample starts in the MP4
    uint64_t   total;             // size of the whole MP4
} Mp4;

// ---------------- reading the MKV ----------------
static const uint8_t *mp4_peek(Mp4 *m, uint64_t pos, size_t len, size_t *loaded) {
    if (pos + len > m->file_size) return NULL;
    if (pos < m->win_pos || pos + len > m->win_pos + m->win_len) {
        if (fseeko(m->f, pos, SEEK_SET) != 0) return NULL;
        m->win_pos = pos;
        m->win_len = fread(m->win, 1, MP4_WINDOW, m->f);
        if (loaded) *loaded += m->win_len;
        if (len > m->win_len) return NULL;
    }
    return m->win + (pos - m->win_pos);
}

// EBML variable number; returns its length, 0 if broken. IDs keep the marker bit.
static int mp4_vint(const uint8_t *p, size_t avail, uint64_t *v, bool is_id) {
    if (!avail || !p[0]) return 0;
    int len = 1;
    while (!(p[0] & (0x80 >> (len - 1)))) len++;
    if ((size_t)len > avail) return 0;
    *v = is_id ? p[0] : p[0] & (0xFF >> len);
    for (int i = 1; i < len; i++) *v = *v << 8 | p[i];
    return len;
}

static void mp4_tracks(Mp4 *m, const uint8_t *p, size_t len) {
    size_t at = 0;
    int number = 0;
    while (at < len) {
        uint64_t id, size;
        int a = mp4_vint(p + at, len - at, &id, true);
        if (!a) return;
        int b = mp4_vint(p + at + a, len - at - a, &size, false);
        if (!b || size > len - at - a - b) return;
        const uint8_t *data = p + at + a + b;
        if (id == 0xAE) { at += a + b; continue; }                 // step into the track entry
        if (id == 0xD7 && size) number = data[size - 1];
        if (id == 0x63A2 && number == 1 && size <= sizeof(m->avcc)) { memcpy(m->avcc, data, size); m->avcc_len = size; }
        if (id == 0x63A2 && number == 2 && size <= sizeof(m->asc))  { memcpy(m->asc, data, size); m->asc_len = size; }
        at += a + b + size;
    }
}

static void mp4_free(Mp4 *m) {
    if (m->f) fclose(m->f);
    free(m->win);
    free(m->s);
    free(m->head);
    free(m->out);
    memset(m, 0, sizeof(*m));
}

static bool mp4_begin(Mp4 *m, const char *path) {
    mp4_free(m);
    snprintf(m->path, sizeof(m->path), "%s", path);
    m->f = fopen(path, "rb");
    m->win = (uint8_t *)malloc(MP4_WINDOW);
    if (!m->f || !m->win || fseeko(m->f, 0, SEEK_END) != 0) { mp4_free(m); return false; }
    m->file_size = (uint64_t)ftello(m->f);
    if (m->file_size > 0xFFFFFFFFULL) { mp4_free(m); return false; }
    return true;
}

static int mp4_percent(const Mp4 *m) { return m->file_size ? (int)(m->pos * 100 / m->file_size) : 0; }

// ---------------- writing the MP4 header ----------------
typedef struct { uint8_t *p; size_t n, cap; bool bad; } Mp4Buf;

static void mp4_put(Mp4Buf *b, const void *d, size_t n) {
    if (b->bad) return;
    if (b->n + n > b->cap) {
        size_t cap = b->cap ? b->cap : 4096;
        while (cap < b->n + n) cap *= 2;
        uint8_t *p = (uint8_t *)realloc(b->p, cap);
        if (!p) { b->bad = true; return; }
        b->p = p;
        b->cap = cap;
    }
    if (d) memcpy(b->p + b->n, d, n);
    else   memset(b->p + b->n, 0, n);
    b->n += n;
}
static void mp4_u8(Mp4Buf *b, uint8_t v)   { mp4_put(b, &v, 1); }
static void mp4_u16(Mp4Buf *b, uint16_t v) { mp4_u8(b, v >> 8); mp4_u8(b, v); }
static void mp4_u32(Mp4Buf *b, uint32_t v) { mp4_u16(b, v >> 16); mp4_u16(b, v); }
static void mp4_u64(Mp4Buf *b, uint64_t v) { mp4_u32(b, v >> 32); mp4_u32(b, v); }
static void mp4_zero(Mp4Buf *b, size_t n)  { mp4_put(b, NULL, n); }
static void mp4_patch(Mp4Buf *b, size_t at, uint32_t v) {
    if (b->bad) return;
    for (int i = 0; i < 4; i++) b->p[at + i] = v >> (24 - 8 * i);
}
static size_t mp4_open_box(Mp4Buf *b, const char *type) {
    size_t at = b->n;
    mp4_u32(b, 0);
    mp4_put(b, type, 4);
    return at;
}
static void mp4_end(Mp4Buf *b, size_t at) { mp4_patch(b, at, (uint32_t)(b->n - at)); }

static void mp4_matrix(Mp4Buf *b) {
    static const uint32_t unity[9] = { 0x10000, 0, 0, 0, 0x10000, 0, 0, 0, 0x40000000 };
    for (int i = 0; i < 9; i++) mp4_u32(b, unity[i]);
}

// Length of each sample. Audio counts in 1/48000 s and only jumps after a real gap.
static uint64_t mp4_durations(const Mp4 *m, int track, uint32_t *d, size_t count) {
    const uint32_t scale = track == 1 ? 1 : 48, usual = track == 1 ? 33 : 1024;
    uint64_t first = 0, at = 0;
    size_t k = 0;
    for (size_t i = 0; i < m->n && k < count; i++) {
        if (m->s[i].track != track) continue;
        uint64_t t = (uint64_t)m->s[i].ms * scale;
        if (!k) first = at = t;
        else {
            uint64_t next = track == 1 ? t : at + usual;
            if (track == 2 && (t > next + 4800 || t + 4800 < next)) next = t;
            if (next <= at) next = at + 1;
            d[k - 1] = (uint32_t)(next - at);
            at = next;
        }
        k++;
    }
    if (k) d[k - 1] = usual;
    return k ? at + usual - first : 0;
}

static void mp4_trak(Mp4 *m, Mp4Buf *b, int track, uint64_t base, uint32_t start_ms) {
    size_t count = 0;
    for (size_t i = 0; i < m->n; i++) count += m->s[i].track == track;
    uint32_t *dur = (uint32_t *)malloc((count ? count : 1) * sizeof(uint32_t));
    if (!dur) { b->bad = true; return; }
    const uint32_t scale = track == 1 ? 1000 : 48000;
    const uint64_t media = mp4_durations(m, track, dur, count);
    const uint32_t ms = (uint32_t)(media * 1000 / scale);

    size_t trak = mp4_open_box(b, "trak");
    size_t tkhd = mp4_open_box(b, "tkhd");
    mp4_u32(b, 3); mp4_u32(b, 0); mp4_u32(b, 0); mp4_u32(b, track); mp4_u32(b, 0);
    mp4_u32(b, start_ms + ms); mp4_zero(b, 8); mp4_u16(b, 0); mp4_u16(b, 0);
    mp4_u16(b, track == 2 ? 0x100 : 0); mp4_u16(b, 0);
    mp4_matrix(b);
    mp4_u32(b, track == 1 ? 1280 << 16 : 0); mp4_u32(b, track == 1 ? 720 << 16 : 0);
    mp4_end(b, tkhd);
    if (start_ms) {                                        // starts later than the other track
        size_t edts = mp4_open_box(b, "edts"), elst = mp4_open_box(b, "elst");
        mp4_u32(b, 0); mp4_u32(b, 2);
        mp4_u32(b, start_ms); mp4_u32(b, 0xFFFFFFFF); mp4_u32(b, 0x10000);
        mp4_u32(b, ms); mp4_u32(b, 0); mp4_u32(b, 0x10000);
        mp4_end(b, elst); mp4_end(b, edts);
    }
    size_t mdia = mp4_open_box(b, "mdia"), mdhd = mp4_open_box(b, "mdhd");
    mp4_u32(b, 0); mp4_u32(b, 0); mp4_u32(b, 0); mp4_u32(b, scale); mp4_u32(b, (uint32_t)media);
    mp4_u16(b, 0x55C4); mp4_u16(b, 0);
    mp4_end(b, mdhd);
    size_t hdlr = mp4_open_box(b, "hdlr");
    mp4_u32(b, 0); mp4_u32(b, 0); mp4_put(b, track == 1 ? "vide" : "soun", 4); mp4_zero(b, 12); mp4_put(b, "NXRec", 6);
    mp4_end(b, hdlr);
    size_t minf = mp4_open_box(b, "minf");
    if (track == 1) { size_t h = mp4_open_box(b, "vmhd"); mp4_u32(b, 1); mp4_zero(b, 8); mp4_end(b, h); }
    else            { size_t h = mp4_open_box(b, "smhd"); mp4_u32(b, 0); mp4_u32(b, 0); mp4_end(b, h); }
    size_t dinf = mp4_open_box(b, "dinf"), dref = mp4_open_box(b, "dref");
    mp4_u32(b, 0); mp4_u32(b, 1);
    size_t url = mp4_open_box(b, "url "); mp4_u32(b, 1); mp4_end(b, url);
    mp4_end(b, dref); mp4_end(b, dinf);

    size_t stbl = mp4_open_box(b, "stbl"), stsd = mp4_open_box(b, "stsd");
    mp4_u32(b, 0); mp4_u32(b, 1);
    if (track == 1) {
        size_t e = mp4_open_box(b, "avc1");
        mp4_zero(b, 6); mp4_u16(b, 1); mp4_zero(b, 16);
        mp4_u16(b, 1280); mp4_u16(b, 720);
        mp4_u32(b, 0x480000); mp4_u32(b, 0x480000); mp4_u32(b, 0); mp4_u16(b, 1);
        mp4_zero(b, 32); mp4_u16(b, 0x18); mp4_u16(b, 0xFFFF);
        size_t c = mp4_open_box(b, "avcC"); mp4_put(b, m->avcc, m->avcc_len); mp4_end(b, c);
        mp4_end(b, e);
    } else {
        size_t e = mp4_open_box(b, "mp4a");
        mp4_zero(b, 6); mp4_u16(b, 1); mp4_zero(b, 8);
        mp4_u16(b, 2); mp4_u16(b, 16); mp4_u32(b, 0); mp4_u32(b, 48000u << 16);
        size_t c = mp4_open_box(b, "esds");
        uint8_t a = (uint8_t)m->asc_len;
        mp4_u32(b, 0);
        mp4_u8(b, 0x03); mp4_u8(b, 23 + a); mp4_u16(b, 2); mp4_u8(b, 0);
        mp4_u8(b, 0x04); mp4_u8(b, 15 + a); mp4_u8(b, 0x40); mp4_u8(b, 0x15); mp4_zero(b, 3);
        mp4_u32(b, 128000); mp4_u32(b, 128000);
        mp4_u8(b, 0x05); mp4_u8(b, a); mp4_put(b, m->asc, a);
        mp4_u8(b, 0x06); mp4_u8(b, 1); mp4_u8(b, 2);
        mp4_end(b, c);
        mp4_end(b, e);
    }
    mp4_end(b, stsd);

    size_t stts = mp4_open_box(b, "stts");
    mp4_u32(b, 0);
    size_t at = b->n, entries = 0;
    mp4_u32(b, 0);
    for (size_t i = 0; i < count; ) {
        size_t j = i;
        while (j < count && dur[j] == dur[i]) j++;
        mp4_u32(b, (uint32_t)(j - i)); mp4_u32(b, dur[i]);
        entries++;
        i = j;
    }
    mp4_patch(b, at, (uint32_t)entries);
    mp4_end(b, stts);
    free(dur);

    if (track == 1) {                                       // keyframes, for seeking
        size_t stss = mp4_open_box(b, "stss");
        mp4_u32(b, 0);
        at = b->n; entries = 0;
        mp4_u32(b, 0);
        size_t k = 0;
        for (size_t i = 0; i < m->n; i++) {
            if (m->s[i].track != 1) continue;
            k++;
            if (m->s[i].key) { mp4_u32(b, (uint32_t)k); entries++; }
        }
        mp4_patch(b, at, (uint32_t)entries);
        mp4_end(b, stss);
    }

    size_t stsz = mp4_open_box(b, "stsz");
    mp4_u32(b, 0); mp4_u32(b, 0); mp4_u32(b, (uint32_t)count);
    for (size_t i = 0; i < m->n; i++)
        if (m->s[i].track == track) mp4_u32(b, m->s[i].size);
    mp4_end(b, stsz);

    // a chunk is a run of samples of this track that sit next to each other
    size_t stsc = mp4_open_box(b, "stsc");
    mp4_u32(b, 0);
    at = b->n; entries = 0;
    mp4_u32(b, 0);
    uint32_t chunk = 0, run = 0, last = 0;
    for (size_t i = 0; i <= m->n; i++) {
        if (i < m->n && m->s[i].track == track) { run++; continue; }
        if (!run) continue;
        chunk++;
        if (run != last) { mp4_u32(b, chunk); mp4_u32(b, run); mp4_u32(b, 1); entries++; last = run; }
        run = 0;
    }
    mp4_patch(b, at, (uint32_t)entries);
    mp4_end(b, stsc);

    size_t co64 = mp4_open_box(b, "co64");
    mp4_u32(b, 0); mp4_u32(b, chunk);
    for (size_t i = 0; i < m->n; i++)
        if (m->s[i].track == track && (!i || m->s[i - 1].track != track)) mp4_u64(b, base + m->out[i]);
    mp4_end(b, co64);

    mp4_end(b, stbl); mp4_end(b, minf); mp4_end(b, mdia); mp4_end(b, trak);
}

static bool mp4_build(Mp4 *m) {
    uint32_t first[3] = { 0, 0, 0 }, last[3] = { 0, 0, 0 };
    bool has[3] = { false, false, false };
    uint64_t data = 0;
    m->out = (uint64_t *)malloc((m->n ? m->n : 1) * sizeof(uint64_t));
    if (!m->out) return false;
    for (size_t i = 0; i < m->n; i++) {
        int t = m->s[i].track;
        if (!has[t]) { first[t] = m->s[i].ms; has[t] = true; }
        last[t] = m->s[i].ms;
        m->out[i] = data;                   // within the data for now
        data += m->s[i].size;
    }
    if (!has[1] || !m->avcc_len) return false;
    if (!m->asc_len) has[2] = false;
    if (!has[2] && m->n) {                  // no usable sound: leave those samples out
        size_t k = 0;
        data = 0;
        for (size_t i = 0; i < m->n; i++) {
            if (m->s[i].track != 1) continue;
            m->s[k] = m->s[i];
            m->out[k++] = data;
            data += m->s[i].size;
        }
        m->n = k;
    }
    const uint32_t zero = has[2] && first[2] < first[1] ? first[2] : first[1];
    uint32_t duration = last[1] - zero + 33;
    if (has[2] && last[2] - zero + 21 > duration) duration = last[2] - zero + 21;

    Mp4Buf b = { 0 };
    uint64_t base = 0;
    for (int pass = 0; pass < 2; pass++) {  // the first pass only measures the header
        b.n = 0;
        size_t ftyp = mp4_open_box(&b, "ftyp");
        mp4_put(&b, "isom", 4); mp4_u32(&b, 512); mp4_put(&b, "isomiso2avc1mp41", 16);
        mp4_end(&b, ftyp);
        size_t moov = mp4_open_box(&b, "moov"), mvhd = mp4_open_box(&b, "mvhd");
        mp4_u32(&b, 0); mp4_u32(&b, 0); mp4_u32(&b, 0); mp4_u32(&b, 1000); mp4_u32(&b, duration);
        mp4_u32(&b, 0x10000); mp4_u16(&b, 0x100); mp4_zero(&b, 10);
        mp4_matrix(&b);
        mp4_zero(&b, 24); mp4_u32(&b, 3);
        mp4_end(&b, mvhd);
        mp4_trak(m, &b, 1, base, first[1] - zero);
        if (has[2]) mp4_trak(m, &b, 2, base, first[2] - zero);
        mp4_end(&b, moov);
        mp4_u32(&b, 1); mp4_put(&b, "mdat", 4); mp4_u64(&b, data + 16);
        base = b.n;
    }
    if (b.bad) { free(b.p); return false; }
    m->head = b.p;
    m->head_len = b.n;
    for (size_t i = 0; i < m->n; i++) m->out[i] += base;
    m->total = base + data;
    return true;
}

// Scans about "budget" bytes. 0 = more to do, 1 = the MP4 is ready, -1 = cannot convert.
static int mp4_step(Mp4 *m, size_t budget) {
    size_t loaded = 0;
    bool done = false;
    while (!done && loaded < budget) {
        size_t avail = m->file_size - m->pos < 16 ? (size_t)(m->file_size - m->pos) : 16;
        const uint8_t *p = avail ? mp4_peek(m, m->pos, avail, &loaded) : NULL;
        uint64_t id, size;
        int a = p ? mp4_vint(p, avail, &id, true) : 0;
        int b = a ? mp4_vint(p + a, avail - a, &size, false) : 0;
        if (!b) { done = true; break; }                    // the end, or a cut-off file
        if (id == 0x18538067 || id == 0x1F43B675) { m->pos += a + b; continue; }
        const uint64_t body = m->pos + a + b;
        if (size > m->file_size - body) { done = true; break; }
        if (id == 0xE7 && size <= 8) {
            const uint8_t *d = mp4_peek(m, body, size, &loaded);
            if (d) { uint64_t v = 0; for (uint64_t i = 0; i < size; i++) v = v << 8 | d[i]; m->cluster_ms = (uint32_t)v; }
        } else if (id == 0x1654AE6B && size <= 2048) {
            const uint8_t *d = mp4_peek(m, body, size, &loaded);
            if (d) mp4_tracks(m, d, size);
        } else if (id == 0xA3 && size > 4) {
            const uint8_t *d = mp4_peek(m, body, 4, &loaded);
            const int track = d ? d[0] & 0x7F : 0;
            if (track == 1 || track == 2) {
                if (m->n == m->cap) {
                    size_t cap = m->cap ? m->cap * 2 : 4096;
                    Mp4Sample *s = (Mp4Sample *)realloc(m->s, cap * sizeof(*s));
                    if (!s) return -1;
                    m->s = s;
                    m->cap = cap;
                }
                int64_t ms = (int64_t)m->cluster_ms + (int16_t)(d[1] << 8 | d[2]);
                Mp4Sample *s = &m->s[m->n++];
                s->off = (uint32_t)(body + 4);
                s->size = (uint32_t)(size - 4);
                s->ms = ms < 0 ? 0 : (uint32_t)ms;
                s->track = track;
                s->key = (d[3] & 0x80) != 0;
            }
        }
        m->pos = body + size;
    }
    if (!done) return 0;
    fclose(m->f);
    m->f = NULL;
    m->pos = m->file_size;
    return mp4_build(m) ? 1 : -1;
}

// ---------------- serving bytes of the MP4 ----------------
// Each reader has its own file handle and window, so several can run at once.
typedef struct { FILE *f; uint8_t *win; uint64_t pos; size_t len; } Mp4Reader;

static bool mp4_reader_open(Mp4Reader *r, const Mp4 *m) {
    memset(r, 0, sizeof(*r));
    r->f = fopen(m->path, "rb");
    r->win = (uint8_t *)malloc(MP4_WINDOW);
    return r->f && r->win;
}

static void mp4_reader_close(Mp4Reader *r) {
    if (r->f) fclose(r->f);
    free(r->win);
}

// Copies up to "len" bytes starting at MP4 position "from"; returns how many.
static size_t mp4_read(const Mp4 *m, Mp4Reader *r, uint64_t from, uint8_t *dst, size_t len) {
    size_t done = 0;
    while (done < len && from < m->total) {
        size_t n = len - done;
        if (from < m->head_len) {
            if (n > m->head_len - from) n = m->head_len - from;
            memcpy(dst + done, m->head + from, n);
        } else {
            size_t lo = 0, hi = m->n;                       // the last sample starting at or before "from"
            while (hi - lo > 1) {
                size_t mid = (lo + hi) / 2;
                if (m->out[mid] <= from) lo = mid;
                else                     hi = mid;
            }
            const uint64_t inside = from - m->out[lo], src = (uint64_t)m->s[lo].off + inside;
            if (n > m->s[lo].size - inside) n = m->s[lo].size - inside;
            if (src < r->pos || src >= r->pos + r->len) {
                if (fseeko(r->f, src, SEEK_SET) != 0) break;
                r->pos = src;
                r->len = fread(r->win, 1, MP4_WINDOW, r->f);
                if (!r->len) break;
            }
            if (n > r->pos + r->len - src) n = r->pos + r->len - src;
            memcpy(dst + done, r->win + (src - r->pos), n);
        }
        done += n;
        from += n;
    }
    return done;
}
