// Tiny web server that offers up to ten recordings, as MP4, to a phone on the same network.
#pragma once
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#include <SDL.h>
#include "mp4.h"
#include "library.h"

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

#define SHARE_CHUNK (128 * 1024)
#define SHARE_MAX_FILES 10
#define SHARE_MAX_CLIENTS 8               // the preview opens connections of its own

#define SHARE_PARTS 32

typedef struct {
    char         name[128];
    const Mp4   *mp4;                    // NULL for a photo, sent as the file it is
    char         path[256];              // of a photo
    long long    size, reached;
    long long    part[SHARE_PARTS][2];   // byte ranges the phone is known to have
    int          parts, seconds;
    SDL_atomic_t done;
    uint8_t     *bmp;                    // the thumbnail, or NULL
    size_t       bmp_len;
} ShareFile;

static struct {
    int          sock;
    SDL_Thread  *thread;
    SDL_atomic_t stop, clients, sent_kb, done;   // done: every file has arrived
    char         token[12];
    int          port, english, count;
    SDL_mutex   *lock;
    ShareFile    file[SHARE_MAX_FILES];
} g_share;

// Remembers [from, to) of one file and marks it once the ranges cover all of it.
static void share_cover(ShareFile *f, long long from, long long to) {
    SDL_LockMutex(g_share.lock);
    for (int i = 0; i < f->parts; ) {
        if (f->part[i][0] <= to && from <= f->part[i][1]) {      // merge
            if (f->part[i][0] < from) from = f->part[i][0];
            if (f->part[i][1] > to)   to = f->part[i][1];
            f->part[i][0] = f->part[f->parts - 1][0];
            f->part[i][1] = f->part[f->parts - 1][1];
            f->parts--;
            i = 0;
        } else i++;
    }
    if (f->parts < SHARE_PARTS) {
        f->part[f->parts][0] = from;
        f->part[f->parts++][1] = to;
    }
    if (from <= 0 && to >= f->size) {
        SDL_AtomicSet(&f->done, 1);
        int all = 1;
        for (int i = 0; i < g_share.count; i++) all &= SDL_AtomicGet(&g_share.file[i].done);
        SDL_AtomicSet(&g_share.done, all);
    }
    SDL_UnlockMutex(g_share.lock);
}

// Percent-encodes everything that is not plainly safe in a header value.
static void share_escape(char *out, size_t n, const char *in) {
    size_t k = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p && k + 4 < n; p++) {
        if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '.' || *p == '-')
            out[k++] = *p;
        else k += snprintf(out + k, n - k, "%%%02X", *p);
    }
    out[k] = 0;
}

static bool share_wait(int fd, bool writing) {
    for (int i = 0; i < 150 && !SDL_AtomicGet(&g_share.stop); i++) {   // 30 s of silence at most
        fd_set set;
        FD_ZERO(&set);
        FD_SET(fd, &set);
        struct timeval tv = { 0, 200000 };
        int r = select(fd + 1, writing ? NULL : &set, writing ? &set : NULL, NULL, &tv);
        if (r > 0) return true;
        if (r < 0) return false;
    }
    return false;
}

static bool share_send(int fd, const char *data, size_t len) {
    while (len) {
        if (!share_wait(fd, true)) return false;
        ssize_t n = send(fd, data, len, MSG_NOSIGNAL);
        if (n <= 0) return false;
        data += n;
        len -= n;
    }
    return true;
}

static void share_le(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

// The picture (YUV 4:2:0) as a BMP, which every browser shows.
static uint8_t *share_bmp(const uint8_t *y, const uint8_t *u, const uint8_t *v, int w, int h, size_t *out_len) {
    const size_t row = ((size_t)w * 3 + 3) & ~(size_t)3, len = 54 + row * h;
    uint8_t *b = (uint8_t *)calloc(1, len);
    if (!b) return NULL;
    b[0] = 'B'; b[1] = 'M';
    share_le(b + 2, len);  share_le(b + 10, 54); share_le(b + 14, 40);
    share_le(b + 18, w);   share_le(b + 22, h);
    b[26] = 1; b[28] = 24; share_le(b + 34, row * h);
    for (int j = 0; j < h; j++) {
        uint8_t *out = b + 54 + row * (h - 1 - j);              // BMP rows go bottom up
        for (int i = 0; i < w; i++) {
            const int c = 298 * (y[j * w + i] - 16) + 128;
            const int d = u[j / 2 * (w / 2) + i / 2] - 128, e = v[j / 2 * (w / 2) + i / 2] - 128;
            const int bgr[3] = { (c + 541 * d) >> 8, (c - 55 * d - 136 * e) >> 8, (c + 459 * e) >> 8 };
            for (int k = 0; k < 3; k++) *out++ = bgr[k] < 0 ? 0 : bgr[k] > 255 ? 255 : bgr[k];
        }
    }
    *out_len = len;
    return b;
}

static void share_html(char *out, size_t n, const char *in) {
    size_t k = 0;
    for (; *in && k + 7 < n; in++) {
        const char *as = *in == '&' ? "&amp;" : *in == '<' ? "&lt;" : *in == '>' ? "&gt;" : *in == '\'' ? "&#39;" : NULL;
        if (as) k += snprintf(out + k, n - k, "%s", as);
        else out[k++] = *in;
    }
    out[k] = 0;
}

static void share_page(int fd, bool head) {
    static const char *const month[2][12] = {
        { "Jan", "Feb", "Mar", "Apr", "Mei", "Jun", "Jul", "Agu", "Sep", "Okt", "Nov", "Des" },
        { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" } };
    const int en = g_share.english ? 1 : 0;
    const size_t cap = 4096 + SHARE_MAX_FILES * 1200;
    char *body = (char *)malloc(cap), top[256];
    if (!body) return;
    size_t n = snprintf(body, cap,
        "<!doctype html><html lang=%s><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
        "<title>NXRec</title><style>"
        "body{margin:0;font-family:system-ui,sans-serif;background:#0e0f14;color:#f2f2f5;display:flex;justify-content:center;padding:24px 14px}"
        "main{width:100%%;max-width:440px}header{font-weight:700;letter-spacing:1px;margin:0 4px 14px}header i{color:#e92d4e;font-style:normal}"
        ".card{background:#1a1c24;border-radius:22px;overflow:hidden;box-shadow:0 12px 40px #0008;margin-bottom:18px}"
        "video{display:block;width:100%%;aspect-ratio:16/9;background:#000}.info{padding:18px}h1{font-size:19px;margin:0 0 6px}"
        "p{margin:0;color:#9a9daa;font-size:14px}.chips{display:flex;gap:8px;margin:14px 0 18px}"
        ".chips b{background:#262935;border-radius:20px;padding:6px 12px;font-size:13px;font-weight:500}"
        ".go{display:block;text-align:center;background:#e92d4e;color:#fff;text-decoration:none;font-size:18px;font-weight:600;padding:16px;border-radius:16px}"
        "small{display:block;text-align:center;color:#6e7180;margin-top:14px}</style>"
        "<main><header><i>&#9679;</i> NXRec &middot; %d file</header>",
        en ? "en" : "id", g_share.count);
    for (int i = 0; i < g_share.count && n < cap; i++) {
        const ShareFile *file = &g_share.file[i];
        char title[256], when[64] = "", length[32] = "", poster[64] = "";
        NxName f;
        const int known = item_parse(file->name, &f, NULL);
        share_html(title, sizeof(title), known && f.title[0] ? f.title : en ? "NXRec video" : "Rekaman NXRec");
        if (known) snprintf(when, sizeof(when), "%d %s %d &middot; %02d:%02d", f.day, month[en][f.month - 1], f.year, f.hour, f.min);
        if (file->seconds > 0) snprintf(length, sizeof(length), "<b>%d:%02d</b>", file->seconds / 60, file->seconds % 60);
        if (file->bmp) snprintf(poster, sizeof(poster), "poster='/%s/%d/thumb.bmp'", g_share.token, i);
        if (!file->mp4) {
            n += snprintf(body + n, cap - n,
                "<div class=card><img style='display:block;width:100%%' src='/%s/%d/view'>"
                "<div class=info><h1>%s</h1><p>%s</p><div class=chips><b>%.1f MB</b><b>%s</b></div>"
                "<a class=go href='/%s/%d/get' download>&#8595; %s</a></div></div>",
                g_share.token, i, title, when, file->size / 1048576.0, strstr(file->name, ".bmp") ? "BMP" : "JPG",
                g_share.token, i, en ? "Download" : "Unduh");
            continue;
        }
        n += snprintf(body + n, cap - n,
            "<div class=card><video controls playsinline preload=none controlslist=nodownload %s src='/%s/%d/view'></video>"
            "<div class=info><h1>%s</h1><p>%s</p><div class=chips>%s<b>%.1f MB</b><b>MP4</b></div>"
            "<a class=go href='/%s/%d/get' download>&#8595; %s</a></div></div>",
            poster, g_share.token, i, title, when, length, file->size / 1048576.0, g_share.token, i,
            en ? "Download" : "Unduh");
    }
    if (n < cap)
        n += snprintf(body + n, cap - n, "<small>%s</small></main></html>",
                      en ? "Keep the send screen open on the Switch." : "Biarkan layar kirim di Switch tetap terbuka.");
    if (n >= cap) n = cap - 1;
    const int t = snprintf(top, sizeof(top), "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n"
                           "Content-Length: %zu\r\nConnection: close\r\n\r\n", n);
    if (share_send(fd, top, t) && !head) share_send(fd, body, n);
    free(body);
}

static void share_thumb(int fd, const ShareFile *file, bool head) {
    char top[256];
    const int t = snprintf(top, sizeof(top), "HTTP/1.1 200 OK\r\nContent-Type: image/bmp\r\n"
                           "Content-Length: %zu\r\nConnection: close\r\n\r\n", file->bmp_len);
    if (share_send(fd, top, t) && !head) share_send(fd, (const char *)file->bmp, file->bmp_len);
}

// Sends the video, honouring "Range:" so a phone can resume.
static void share_file(int fd, ShareFile *file, const char *request, bool head, bool preview) {
    long long from = 0, to = file->size - 1;
    bool partial = false;
    const char *range = strstr(request, "\r\nRange: bytes=");
    if (!range) range = strstr(request, "\r\nrange: bytes=");
    if (range) {
        range += 15;
        char *end;
        if (*range == '-') {                                   // the last N bytes
            long long n = strtoll(range + 1, NULL, 10);
            if (n > 0 && n < file->size) from = file->size - n;
            partial = true;
        } else {
            from = strtoll(range, &end, 10);
            if (*end == '-' && end[1] >= '0' && end[1] <= '9') to = strtoll(end + 1, NULL, 10);
            partial = true;
        }
    }
    if (to > file->size - 1) to = file->size - 1;
    char top[512];
    if (from < 0 || from > to) {
        int t = snprintf(top, sizeof(top), "HTTP/1.1 416 Range Not Satisfiable\r\nContent-Range: bytes */%lld\r\n"
                         "Content-Length: 0\r\nConnection: close\r\n\r\n", file->size);
        share_send(fd, top, t);
        return;
    }
    // a resume: the phone says it already has everything before "from"
    if (!preview && partial && from > 0) {
        SDL_LockMutex(g_share.lock);
        const bool seen = from <= file->reached;
        SDL_UnlockMutex(g_share.lock);
        if (seen) share_cover(file, 0, from);
    }
    Mp4Reader reader;
    FILE *photo = NULL;
    bool ready;
    if (file->mp4) ready = mp4_reader_open(&reader, file->mp4);
    else           ready = (photo = fopen(file->path, "rb")) != NULL;
    char *buf = (char *)malloc(SHARE_CHUNK);
    if (ready && buf) {
        char wide[400], plain[128];
        share_escape(wide, sizeof(wide), file->name);
        snprintf(plain, sizeof(plain), "%s", file->name);
        for (char *p = plain; *p; p++) if ((unsigned char)*p >= 0x80 || *p == '"') *p = '_';
        char head_text[1024];
        const char *kind = file->mp4 ? "video/mp4" : strstr(file->name, ".bmp") ? "image/bmp" : "image/jpeg";
        int t = snprintf(head_text, sizeof(head_text), "HTTP/1.1 %s\r\nContent-Type: %s\r\n"
                         "Content-Disposition: %s; filename=\"%s\"; filename*=UTF-8''%s\r\nAccept-Ranges: bytes\r\n"
                         "Content-Length: %lld\r\nConnection: close\r\n",
                         partial ? "206 Partial Content" : "200 OK", kind, preview ? "inline" : "attachment", plain, wide, to - from + 1);
        if (partial)
            t += snprintf(head_text + t, sizeof(head_text) - t, "Content-Range: bytes %lld-%lld/%lld\r\n", from, to, file->size);
        t += snprintf(head_text + t, sizeof(head_text) - t, "\r\n");
        if (share_send(fd, head_text, t) && !head) {
            long long at = from;
            while (at <= to) {
                const long long left = to - at + 1;
                const size_t want = left < SHARE_CHUNK ? (size_t)left : SHARE_CHUNK;
                size_t n = 0;
                if (file->mp4)                             n = mp4_read(file->mp4, &reader, at, (uint8_t *)buf, want);
                else if (fseeko(photo, at, SEEK_SET) == 0) n = fread(buf, 1, want, photo);
                if (!n || !share_send(fd, buf, n)) break;
                at += n;
                if (preview) continue;
                SDL_LockMutex(g_share.lock);
                if (at > file->reached) file->reached = at;
                SDL_UnlockMutex(g_share.lock);
                SDL_AtomicAdd(&g_share.sent_kb, (int)(n / 1024));
            }
            if (!preview && at > to) {           // counts only once the phone closes normally
                shutdown(fd, SHUT_WR);
                char rest[64];
                ssize_t got = -1;
                while (share_wait(fd, false) && (got = recv(fd, rest, sizeof(rest), 0)) > 0) {}
                if (got == 0) share_cover(file, from, to + 1);
            }
        }
    }
    free(buf);
    if (photo) fclose(photo);
    if (file->mp4) mp4_reader_close(&reader);
}

static int share_client(void *arg) {
    int fd = (int)(intptr_t)arg;
    char req[2048];
    size_t len = 0;
    req[0] = 0;
    while (len < sizeof(req) - 1 && !strstr(req, "\r\n\r\n") && share_wait(fd, false)) {
        ssize_t n = recv(fd, req + len, sizeof(req) - 1 - len, 0);
        if (n <= 0) break;
        len += n;
        req[len] = 0;
    }
    bool head = strncmp(req, "HEAD ", 5) == 0;
    if (head || strncmp(req, "GET ", 4) == 0) {
        const char *url = req + (head ? 5 : 4);
        char page[32];
        snprintf(page, sizeof(page), "/%s", g_share.token);
        const size_t len_page = strlen(page);
        int found = 0;
        if (!strncmp(url, page, len_page)) {
            const char *rest = url + len_page;
            if (*rest == ' ') { share_page(fd, head); found = 1; }
            else if (rest[0] == '/' && rest[1] >= '0' && rest[1] <= '9' && rest[2] == '/' && rest[1] - '0' < g_share.count) {
                ShareFile *file = &g_share.file[rest[1] - '0'];
                const char *what = rest + 3;
                found = 1;
                if (!strncmp(what, "get ", 4))                    share_file(fd, file, req, head, false);
                else if (!strncmp(what, "view ", 5))              share_file(fd, file, req, head, true);
                else if (file->bmp && !strncmp(what, "thumb.bmp ", 10)) share_thumb(fd, file, head);
                else found = 0;
            }
        }
        if (!found) {
            const char *no = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
            share_send(fd, no, strlen(no));
        }
    }
    close(fd);
    SDL_AtomicAdd(&g_share.clients, -1);
    return 0;
}

static int share_accept(void *arg) {
    (void)arg;
    while (!SDL_AtomicGet(&g_share.stop)) {
        fd_set set;
        FD_ZERO(&set);
        FD_SET(g_share.sock, &set);
        struct timeval tv = { 0, 200000 };
        if (select(g_share.sock + 1, &set, NULL, NULL, &tv) <= 0) continue;
        int fd = accept(g_share.sock, NULL, NULL);
        if (fd < 0) continue;
        if (SDL_AtomicGet(&g_share.clients) >= SHARE_MAX_CLIENTS) { close(fd); continue; }
        SDL_AtomicAdd(&g_share.clients, 1);
        SDL_Thread *t = SDL_CreateThread(share_client, "client", (void *)(intptr_t)fd);
        if (t) SDL_DetachThread(t);
        else { close(fd); SDL_AtomicAdd(&g_share.clients, -1); }
    }
    return 0;
}

static void share_stop(void) {
    if (!g_share.thread) return;
    SDL_AtomicSet(&g_share.stop, 1);
    SDL_WaitThread(g_share.thread, NULL);
    while (SDL_AtomicGet(&g_share.clients) > 0) SDL_Delay(20);
    close(g_share.sock);
    g_share.thread = NULL;
}

// Stops the server and forgets the files.
static void share_reset(void) {
    share_stop();
    for (int i = 0; i < g_share.count; i++) free(g_share.file[i].bmp);
    memset(g_share.file, 0, sizeof(g_share.file));
    g_share.count = 0;
}

// Call before share_start, once per recording; y = NULL means no picture.
static bool share_add(const Mp4 *mp4, const char *name, int seconds,
                      const uint8_t *y, const uint8_t *u, const uint8_t *v, int w, int h) {
    if (g_share.thread || g_share.count >= SHARE_MAX_FILES) return false;
    ShareFile *f = &g_share.file[g_share.count++];
    snprintf(f->name, sizeof(f->name), "%s", name);
    f->mp4 = mp4;
    f->size = (long long)mp4->total;
    f->seconds = seconds;
    f->bmp = y ? share_bmp(y, u, v, w, h, &f->bmp_len) : NULL;
    return true;
}

// A photo is sent as it lies on the card. False if it cannot be read.
static bool share_add_photo(const char *path, const char *name) {
    struct stat st;
    if (g_share.thread || g_share.count >= SHARE_MAX_FILES || stat(path, &st) != 0 || st.st_size <= 0) return false;
    ShareFile *f = &g_share.file[g_share.count++];
    snprintf(f->name, sizeof(f->name), "%s", name);
    snprintf(f->path, sizeof(f->path), "%s", path);
    f->size = (long long)st.st_size;
    return true;
}

// The token keeps others on the network from guessing the address.
static bool share_start(unsigned secret, int english) {
    share_stop();
    if (!g_share.count) return false;
    if (!g_share.lock) g_share.lock = SDL_CreateMutex();
    snprintf(g_share.token, sizeof(g_share.token), "%06x", secret & 0xFFFFFF);
    g_share.english = english;
    SDL_AtomicSet(&g_share.done, 0);
    SDL_AtomicSet(&g_share.stop, 0);
    SDL_AtomicSet(&g_share.sent_kb, 0);
    g_share.sock = socket(AF_INET, SOCK_STREAM, 0);
    if (g_share.sock < 0) return false;
    int yes = 1;
    setsockopt(g_share.sock, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    for (g_share.port = 8080; g_share.port < 8090; g_share.port++) {
        struct sockaddr_in a;
        memset(&a, 0, sizeof(a));
        a.sin_family = AF_INET;
        a.sin_port = htons(g_share.port);
        a.sin_addr.s_addr = htonl(INADDR_ANY);
        if (bind(g_share.sock, (struct sockaddr *)&a, sizeof(a)) == 0) break;
    }
    if (g_share.port < 8090 && listen(g_share.sock, 8) == 0)
        g_share.thread = SDL_CreateThread(share_accept, "share", NULL);
    if (!g_share.thread) close(g_share.sock);
    return g_share.thread != NULL;
}
