// Tiny web server that offers one recording, as MP4, to a phone on the same network.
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

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

#define SHARE_CHUNK (64 * 1024)
#define SHARE_MAX_CLIENTS 4

#define SHARE_PARTS 32

static struct {
    int          sock;
    SDL_Thread  *thread;
    SDL_atomic_t stop, clients, sent_kb, done;
    char         name[128], token[12];
    const Mp4   *mp4;
    long long    size, reached;
    int          port, english, parts;
    long long    part[SHARE_PARTS][2];   // byte ranges the phone is known to have
    SDL_mutex   *lock;
} g_share;

// Remembers [from, to) and sets "done" once the ranges cover the whole file.
static void share_cover(long long from, long long to) {
    SDL_LockMutex(g_share.lock);
    for (int i = 0; i < g_share.parts; ) {
        if (g_share.part[i][0] <= to && from <= g_share.part[i][1]) {      // merge
            if (g_share.part[i][0] < from) from = g_share.part[i][0];
            if (g_share.part[i][1] > to)   to = g_share.part[i][1];
            g_share.part[i][0] = g_share.part[g_share.parts - 1][0];
            g_share.part[i][1] = g_share.part[g_share.parts - 1][1];
            g_share.parts--;
            i = 0;
        } else i++;
    }
    if (g_share.parts < SHARE_PARTS) {
        g_share.part[g_share.parts][0] = from;
        g_share.part[g_share.parts++][1] = to;
    }
    if (from <= 0 && to >= g_share.size) SDL_AtomicSet(&g_share.done, 1);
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

static void share_page(int fd, bool head) {
    char body[1024], top[256];
    int n = snprintf(body, sizeof(body),
        "<!doctype html><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
        "<title>NXRec</title><body style='font-family:sans-serif;background:#111;color:#eee;text-align:center;padding:40px 16px'>"
        "<h2>NXRec</h2><p>%s</p><p>%.1f MB</p>"
        "<a href='/%s/get' download style='display:inline-block;background:#e92d4e;color:#fff;padding:16px 36px;"
        "border-radius:30px;text-decoration:none;font-size:20px'>%s</a></body>",
        g_share.name, g_share.size / 1048576.0, g_share.token,
        g_share.english ? "Download" : "Unduh");
    int t = snprintf(top, sizeof(top), "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n"
                     "Content-Length: %d\r\nConnection: close\r\n\r\n", n);
    if (share_send(fd, top, t) && !head) share_send(fd, body, n);
}

// Sends the video, honouring "Range:" so a phone can resume.
static void share_file(int fd, const char *request, bool head) {
    long long from = 0, to = g_share.size - 1;
    bool partial = false;
    const char *range = strstr(request, "\r\nRange: bytes=");
    if (!range) range = strstr(request, "\r\nrange: bytes=");
    if (range) {
        range += 15;
        char *end;
        if (*range == '-') {                                   // the last N bytes
            long long n = strtoll(range + 1, NULL, 10);
            if (n > 0 && n < g_share.size) from = g_share.size - n;
            partial = true;
        } else {
            from = strtoll(range, &end, 10);
            if (*end == '-' && end[1] >= '0' && end[1] <= '9') to = strtoll(end + 1, NULL, 10);
            partial = true;
        }
    }
    if (to > g_share.size - 1) to = g_share.size - 1;
    char top[512];
    if (from < 0 || from > to) {
        int t = snprintf(top, sizeof(top), "HTTP/1.1 416 Range Not Satisfiable\r\nContent-Range: bytes */%lld\r\n"
                         "Content-Length: 0\r\nConnection: close\r\n\r\n", g_share.size);
        share_send(fd, top, t);
        return;
    }
    // a resume: the phone says it already has everything before "from"
    if (partial && from > 0) {
        SDL_LockMutex(g_share.lock);
        const bool seen = from <= g_share.reached;
        SDL_UnlockMutex(g_share.lock);
        if (seen) share_cover(0, from);
    }
    Mp4Reader reader;
    const bool ready = mp4_reader_open(&reader, g_share.mp4);
    char *buf = (char *)malloc(SHARE_CHUNK);
    if (ready && buf) {
        char wide[400], plain[128];
        share_escape(wide, sizeof(wide), g_share.name);
        snprintf(plain, sizeof(plain), "%s", g_share.name);
        for (char *p = plain; *p; p++) if ((unsigned char)*p >= 0x80 || *p == '"') *p = '_';
        char head_text[1024];
        int t = snprintf(head_text, sizeof(head_text), "HTTP/1.1 %s\r\nContent-Type: video/mp4\r\n"
                         "Content-Disposition: attachment; filename=\"%s\"; filename*=UTF-8''%s\r\nAccept-Ranges: bytes\r\n"
                         "Content-Length: %lld\r\nConnection: close\r\n",
                         partial ? "206 Partial Content" : "200 OK", plain, wide, to - from + 1);
        if (partial)
            t += snprintf(head_text + t, sizeof(head_text) - t, "Content-Range: bytes %lld-%lld/%lld\r\n", from, to, g_share.size);
        t += snprintf(head_text + t, sizeof(head_text) - t, "\r\n");
        if (share_send(fd, head_text, t) && !head) {
            long long at = from;
            while (at <= to) {
                const long long left = to - at + 1;
                size_t n = mp4_read(g_share.mp4, &reader, at, (uint8_t *)buf, left < SHARE_CHUNK ? (size_t)left : SHARE_CHUNK);
                if (!n || !share_send(fd, buf, n)) break;
                at += n;
                SDL_LockMutex(g_share.lock);
                if (at > g_share.reached) g_share.reached = at;
                SDL_UnlockMutex(g_share.lock);
                SDL_AtomicAdd(&g_share.sent_kb, (int)(n / 1024));
            }
            if (at > to) {                       // counts only once the phone closes normally
                shutdown(fd, SHUT_WR);
                char rest[64];
                ssize_t got = -1;
                while (share_wait(fd, false) && (got = recv(fd, rest, sizeof(rest), 0)) > 0) {}
                if (got == 0) share_cover(from, to + 1);
            }
        }
    }
    free(buf);
    mp4_reader_close(&reader);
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
        char page[32], file[32];
        snprintf(page, sizeof(page), "/%s ", g_share.token);
        snprintf(file, sizeof(file), "/%s/get ", g_share.token);
        if (!strncmp(url, file, strlen(file)))      share_file(fd, req, head);
        else if (!strncmp(url, page, strlen(page))) share_page(fd, head);
        else {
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

// The token keeps others on the network from guessing the address.
static bool share_start(const Mp4 *mp4, const char *name, unsigned secret, int english) {
    share_stop();
    if (!g_share.lock) g_share.lock = SDL_CreateMutex();
    snprintf(g_share.name, sizeof(g_share.name), "%s", name);
    g_share.mp4 = mp4;
    snprintf(g_share.token, sizeof(g_share.token), "%06x", secret & 0xFFFFFF);
    g_share.size = (long long)mp4->total;
    g_share.english = english;
    g_share.parts = 0;
    g_share.reached = 0;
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
    if (g_share.port < 8090 && listen(g_share.sock, 4) == 0)
        g_share.thread = SDL_CreateThread(share_accept, "share", NULL);
    if (!g_share.thread) close(g_share.sock);
    return g_share.thread != NULL;
}
