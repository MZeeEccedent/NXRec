// Saves the picture on screen: JPEG if the video library can write it, otherwise BMP.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <libavcodec/avcodec.h>

static uint8_t photo_clip(int v) { return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)v; }

static bool photo_jpeg(const AVFrame *src, const char *path) {
    const AVCodec *codec = avcodec_find_encoder(AV_CODEC_ID_MJPEG);
    if (!codec) return false;
    AVCodecContext *c = avcodec_alloc_context3(codec);
    AVFrame *f = av_frame_alloc();
    AVPacket *pkt = av_packet_alloc();
    bool ok = false;
    if (c && f && pkt) {
        c->width = f->width = src->width;
        c->height = f->height = src->height;
        c->pix_fmt = AV_PIX_FMT_YUVJ420P;
        f->format = AV_PIX_FMT_YUVJ420P;
        c->time_base = (AVRational){ 1, 30 };
        c->flags |= AV_CODEC_FLAG_QSCALE;
        c->global_quality = f->quality = FF_QP2LAMBDA * 3;
        if (avcodec_open2(c, codec, NULL) == 0 && av_frame_get_buffer(f, 0) == 0) {
            for (int p = 0; p < 3; p++) {                // video levels to full-range JPEG levels
                const int w = p ? src->width / 2 : src->width, h = p ? src->height / 2 : src->height;
                for (int y = 0; y < h; y++) {
                    const uint8_t *in = src->data[p] + y * src->linesize[p];
                    uint8_t *out = f->data[p] + y * f->linesize[p];
                    for (int x = 0; x < w; x++)
                        out[x] = src->format == AV_PIX_FMT_YUVJ420P ? in[x]
                               : photo_clip(p ? (in[x] - 128) * 255 / 224 + 128 : (in[x] - 16) * 255 / 219);
                }
            }
            if (avcodec_send_frame(c, f) == 0 && avcodec_send_frame(c, NULL) == 0 &&
                avcodec_receive_packet(c, pkt) == 0) {
                FILE *out = fopen(path, "wb");
                if (out) {
                    ok = fwrite(pkt->data, 1, pkt->size, out) == (size_t)pkt->size;
                    ok = fclose(out) == 0 && ok;
                    if (!ok) remove(path);
                }
            }
        }
    }
    av_packet_free(&pkt);
    av_frame_free(&f);
    avcodec_free_context(&c);
    return ok;
}

static bool photo_bmp(const AVFrame *f, const char *path) {
    const int w = f->width, h = f->height;
    const size_t row = ((size_t)w * 3 + 3) & ~(size_t)3;
    uint8_t head[54] = { 'B', 'M' }, *line = (uint8_t *)calloc(1, row);
    const uint32_t fields[][2] = { { 2, (uint32_t)(54 + row * h) }, { 10, 54 }, { 14, 40 }, { 18, (uint32_t)w },
                                   { 22, (uint32_t)h }, { 26, 1 | 24 << 16 }, { 34, (uint32_t)(row * h) } };
    for (int i = 0; i < 7; i++)
        for (int k = 0; k < 4; k++) head[fields[i][0] + k] = fields[i][1] >> (8 * k);
    FILE *out = line ? fopen(path, "wb") : NULL;
    bool ok = out && fwrite(head, 1, 54, out) == 54;
    for (int j = h - 1; ok && j >= 0; j--) {
        const uint8_t *y = f->data[0] + j * f->linesize[0];
        const uint8_t *u = f->data[1] + j / 2 * f->linesize[1], *v = f->data[2] + j / 2 * f->linesize[2];
        for (int i = 0; i < w; i++) {
            const int c = 298 * (y[i] - 16) + 128, d = u[i / 2] - 128, e = v[i / 2] - 128;
            line[i * 3]     = photo_clip((c + 541 * d) >> 8);
            line[i * 3 + 1] = photo_clip((c - 55 * d - 136 * e) >> 8);
            line[i * 3 + 2] = photo_clip((c + 459 * e) >> 8);
        }
        ok = fwrite(line, 1, row, out) == row;
    }
    if (out) ok = fclose(out) == 0 && ok;
    if (!ok) remove(path);
    free(line);
    return ok;
}

// "name" without extension. False if nothing could be written.
static bool photo_save(const AVFrame *f, const char *folder, const char *name, int ms) {
    if (!f || !f->data[0] || (f->format != AV_PIX_FMT_YUV420P && f->format != AV_PIX_FMT_YUVJ420P)) return false;
    char path[512];
    mkdir(folder, 0777);
    snprintf(path, sizeof(path), "%s/%s %d.jpg", folder, name, ms);
    if (photo_jpeg(f, path)) return true;
    snprintf(path, sizeof(path), "%s/%s %d.bmp", folder, name, ms);
    return photo_bmp(f, path);
}
