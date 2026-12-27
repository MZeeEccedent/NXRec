// Tiny web server that offers one recording to a phone on the same network.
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

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

#define SHARE_CHUNK (64 * 1024)
#define SHARE_MAX_CLIENTS 4

static struct {
    int          sock;
    SDL_Thread  *thread;
    SDL_atomic_t stop, clients, sent_kb;
    char         path[160], name[64], token[12];
    long long    size;
    int          port, english;
} g_share;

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
        "<a href='/%s/%s' download style='display:inline-block;background:#e92d4e;color:#fff;padding:16px 36px;"
        "border-radius:30px;text-decoration:none;font-size:20px'>%s</a></body>",
        g_share.name, g_share.size / 1048576.0, g_share.token, g_share.name,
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
    FILE *f = fopen(g_share.path, "rb");
    char *buf = (char *)malloc(SHARE_CHUNK);
    if (f && buf && fseeko(f, from, SEEK_SET) == 0) {
        int t = snprintf(top, sizeof(top), "HTTP/1.1 %s\r\nContent-Type: video/x-matroska\r\n"
                         "Content-Disposition: attachment; filename=\"%s\"\r\nAccept-Ranges: bytes\r\n"
                         "Content-Length: %lld\r\nConnection: close\r\n",
                         partial ? "206 Partial Content" : "200 OK", g_share.name, to - from + 1);
        if (partial)
            t += snprintf(top + t, sizeof(top) - t, "Content-Range: bytes %lld-%lld/%lld\r\n", from, to, g_share.size);
        t += snprintf(top + t, sizeof(top) - t, "\r\n");
        if (share_send(fd, top, t) && !head) {
            long long left = to - from + 1;
            while (left > 0) {
                size_t n = fread(buf, 1, left < SHARE_CHUNK ? (size_t)left : SHARE_CHUNK, f);
                if (!n || !share_send(fd, buf, n)) break;
                left -= n;
                SDL_AtomicAdd(&g_share.sent_kb, (int)(n / 1024));
            }
        }
    }
    free(buf);
    if (f) fclose(f);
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
        char page[32], file[96];
        snprintf(page, sizeof(page), "/%s ", g_share.token);
        snprintf(file, sizeof(file), "/%s/%s ", g_share.token, g_share.name);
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
static bool share_start(const char *path, const char *name, long long size, unsigned secret, int english) {
    share_stop();
    snprintf(g_share.path, sizeof(g_share.path), "%s", path);
    snprintf(g_share.name, sizeof(g_share.name), "%s", name);
    snprintf(g_share.token, sizeof(g_share.token), "%06x", secret & 0xFFFFFF);
    g_share.size = size;
    g_share.english = english;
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
