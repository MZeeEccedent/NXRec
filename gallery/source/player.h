// Playback engine: demux, decode and A/V sync. No drawing or input here.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <SDL.h>
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/error.h>

#define VQ_SIZE 128
#define AUDIO_RATE 48000

typedef struct {
    AVFormatContext *fmt;
    AVCodecContext  *vdec, *adec;
    int              vi, ai;
    AVPacket        *pkt, *vq[VQ_SIZE];
    int              vq_head, vq_count;
    AVFrame         *frame, *aframe;
    bool             have_frame, eof, flushed, paused, ended;
    int64_t          frame_ms, pos_ms, dur_ms, skip_ms;
    int64_t          audio_end_ms, base_ms;
    int              speed;                  // percent: 50, 100 or 200
    uint32_t         base_tick;
    SDL_AudioDeviceID audio;
} Player;

static int64_t stream_ms(const Player *p, int si, int64_t ts) {
    if (ts == AV_NOPTS_VALUE) return 0;
    return av_rescale_q(ts, p->fmt->streams[si]->time_base, (AVRational){ 1, 1000 });
}

static AVCodecContext *open_decoder(AVStream *st, int threads) {
    const AVCodec *c = avcodec_find_decoder(st->codecpar->codec_id);
    if (!c) return NULL;
    AVCodecContext *ctx = avcodec_alloc_context3(c);
    if (!ctx) return NULL;
    ctx->thread_count = threads;
    if (avcodec_parameters_to_context(ctx, st->codecpar) < 0 || avcodec_open2(ctx, c, NULL) < 0)
        avcodec_free_context(&ctx);
    return ctx;
}

// Why the last player_open failed, shown on screen.
static char g_player_error[128];

static void player_close(Player *p) {
    if (p->audio) SDL_CloseAudioDevice(p->audio);
    for (int i = 0; i < VQ_SIZE; i++) av_packet_free(&p->vq[i]);
    av_packet_free(&p->pkt);
    av_frame_free(&p->frame);
    av_frame_free(&p->aframe);
    avcodec_free_context(&p->vdec);
    avcodec_free_context(&p->adec);
    if (p->fmt) avformat_close_input(&p->fmt);
    memset(p, 0, sizeof(*p));
}

static bool player_open(Player *p, const char *path) {
    memset(p, 0, sizeof(*p));
    p->vi = p->ai = -1;
    p->speed = 100;
    // Without "file:" FFmpeg reads "sdmc:" as the name of a protocol.
    char url[160];
    snprintf(url, sizeof(url), "file:%s", path);
    int err = avformat_open_input(&p->fmt, url, NULL, NULL);
    if (err < 0) {
        char why[64] = "";
        av_strerror(err, why, sizeof(why));
        snprintf(g_player_error, sizeof(g_player_error), TR("Gagal membuka file: %s (%d)", "Cannot open file: %s (%d)"), why, err);
        return false;
    }
    avformat_find_stream_info(p->fmt, NULL);
    for (unsigned i = 0; i < p->fmt->nb_streams; i++) {
        enum AVMediaType t = p->fmt->streams[i]->codecpar->codec_type;
        if (t == AVMEDIA_TYPE_VIDEO && p->vi < 0) p->vi = i;
        if (t == AVMEDIA_TYPE_AUDIO && p->ai < 0) p->ai = i;
    }
    if (p->vi >= 0) p->vdec = open_decoder(p->fmt->streams[p->vi], 4);
    // 720p at 60 is heavy for the console: skip the smoothing filter so pictures arrive in time.
    if (p->vdec && av_q2d(p->fmt->streams[p->vi]->avg_frame_rate) > 45) {
        p->vdec->skip_loop_filter = AVDISCARD_ALL;
        p->vdec->flags2 |= AV_CODEC_FLAG2_FAST;
    }
    p->pkt = av_packet_alloc();
    p->frame = av_frame_alloc();
    p->aframe = av_frame_alloc();
    for (int i = 0; i < VQ_SIZE; i++) p->vq[i] = av_packet_alloc();
    if (!p->vdec || !p->pkt || !p->frame || !p->aframe || !p->vq[VQ_SIZE - 1]) {
        snprintf(g_player_error, sizeof(g_player_error), TR("Gagal menyiapkan video (trek %d, decoder %s)", "Cannot set up video (track %d, decoder %s)"),
                 p->vi, p->vdec ? TR("ada", "found") : TR("tidak ada", "missing"));
        player_close(p);
        return false;
    }
    if (p->ai >= 0) p->adec = open_decoder(p->fmt->streams[p->ai], 1);
    if (p->adec) {
        SDL_AudioSpec want = { 0 }, got;
        want.freq = AUDIO_RATE;
        want.format = AUDIO_S16SYS;
        want.channels = 2;
        want.samples = 1024;
        p->audio = SDL_OpenAudioDevice(NULL, 0, &want, &got, 0);
        if (p->audio) SDL_PauseAudioDevice(p->audio, 0);
    }
    p->dur_ms = p->fmt->duration > 0 ? p->fmt->duration / 1000 : 0;
    p->base_tick = SDL_GetTicks();
    return true;
}

static int64_t audio_queued_ms(const Player *p) {
    // in the recording's time, not the time it takes to play
    return p->audio ? (int64_t)(SDL_GetQueuedAudioSize(p->audio) / (AUDIO_RATE * 4 / 1000)) * p->speed / 100 : 0;
}

// Decoder output may be planar float (AAC) or packed 16 bit (old PCM files).
static void queue_audio_frame(Player *p, int64_t ms) {
    static int16_t out[8192 * 2];
    const AVFrame *f = p->aframe;
    int n = f->nb_samples > 8192 ? 8192 : f->nb_samples;
    int ch = f->ch_layout.nb_channels;
    enum AVSampleFormat fmt = (enum AVSampleFormat)f->format;
    bool planar = av_sample_fmt_is_planar(fmt);
    for (int i = 0; i < n; i++) {
        for (int c = 0; c < 2; c++) {
            int src = c < ch ? c : 0;
            const uint8_t *d = f->extended_data[planar ? src : 0];
            int at = planar ? i : i * ch + src;
            if (fmt == AV_SAMPLE_FMT_FLT || fmt == AV_SAMPLE_FMT_FLTP) {
                float v = ((const float *)d)[at] * 32767.0f;
                out[i * 2 + c] = v > 32767 ? 32767 : v < -32768 ? -32768 : (int16_t)v;
            } else if (fmt == AV_SAMPLE_FMT_S16 || fmt == AV_SAMPLE_FMT_S16P) {
                out[i * 2 + c] = ((const int16_t *)d)[at];
            } else {
                out[i * 2 + c] = 0;
            }
        }
    }
    if (p->speed == 100) {
        SDL_QueueAudio(p->audio, out, n * 4);
    } else {                                     // skip or repeat samples (the pitch follows)
        static int16_t scaled[8192 * 2 * 2];
        const int count = n * 100 / p->speed;
        for (int i = 0; i < count; i++) memcpy(scaled + i * 2, out + (int64_t)i * p->speed / 100 * 2, 4);
        SDL_QueueAudio(p->audio, scaled, count * 4);
    }
    p->audio_end_ms = ms + n * 1000 / AUDIO_RATE;
}

static void read_ahead(Player *p) {
    // Stop when there is enough sound queued and video waiting, or the queue is full.
    while (!p->eof && p->vq_count < VQ_SIZE &&
           (p->vq_count < 8 || (p->audio && audio_queued_ms(p) < 300))) {
        if (av_read_frame(p->fmt, p->pkt) < 0) {
            p->eof = true;
            break;
        }
        if (p->pkt->stream_index == p->vi) {
            av_packet_move_ref(p->vq[(p->vq_head + p->vq_count) % VQ_SIZE], p->pkt);
            p->vq_count++;
        } else if (p->audio && p->pkt->stream_index == p->ai) {
            if (avcodec_send_packet(p->adec, p->pkt) == 0) {
                while (avcodec_receive_frame(p->adec, p->aframe) == 0) {
                    int64_t ms = stream_ms(p, p->ai, p->aframe->best_effort_timestamp);
                    if (ms >= p->skip_ms) queue_audio_frame(p, ms);
                }
            }
        }
        av_packet_unref(p->pkt);
    }
}

static bool decode_frame(Player *p) {
    for (;;) {
        int r = avcodec_receive_frame(p->vdec, p->frame);
        if (r == 0) {
            p->frame_ms = stream_ms(p, p->vi, p->frame->best_effort_timestamp);
            return true;
        }
        if (r != AVERROR(EAGAIN)) return false;
        if (!p->vq_count) read_ahead(p);
        if (p->vq_count) {
            avcodec_send_packet(p->vdec, p->vq[p->vq_head]);
            av_packet_unref(p->vq[p->vq_head]);
            p->vq_head = (p->vq_head + 1) % VQ_SIZE;
            p->vq_count--;
        } else if (p->eof && !p->flushed) {
            avcodec_send_packet(p->vdec, NULL);
            p->flushed = true;
        } else {
            return false;
        }
    }
}

// Returns true when p->frame holds a new picture to show.
static bool player_update(Player *p) {
    if (p->ended) return false;
    uint32_t now = SDL_GetTicks();
    int64_t clock = p->base_ms;
    if (!p->paused) {
        read_ahead(p);
        int64_t queued = audio_queued_ms(p);
        if (queued > 0) {                        // sound is the clock while there is some
            clock = p->audio_end_ms - queued;
            p->base_ms = clock;
            p->base_tick = now;
        } else {
            clock = p->base_ms + (int64_t)(now - p->base_tick) * p->speed / 100;
        }
    }
    // After a seek (also while paused) decode up to the target first.
    for (int i = 0; i < 12 && !p->have_frame; i++) {
        if (!decode_frame(p)) break;
        p->have_frame = p->frame_ms + 20 >= p->skip_ms;
    }
    if (!p->have_frame) {
        if (p->eof && p->flushed && !audio_queued_ms(p)) {
            p->ended = p->paused = true;
            if (p->dur_ms) p->pos_ms = p->dur_ms;
        }
        return false;
    }
    bool first = p->skip_ms >= 0 && p->frame_ms + 20 >= p->skip_ms && p->pos_ms < 0;
    // Behind the sound (a heavy 60 fps file): skip pictures, at most three, to catch up.
    for (int i = 0; i < 3 && !first && !p->paused && p->frame_ms < clock - 50; i++)
        if (!decode_frame(p)) {                  // the picture is gone: try again next time
            p->have_frame = false;
            return false;
        }
    if (!first && (p->paused || p->frame_ms > clock + 10)) return false;
    p->have_frame = false;
    p->pos_ms = p->frame_ms;
    if (first) {
        p->base_ms = p->frame_ms;
        p->base_tick = now;
    }
    if (p->pos_ms > p->dur_ms) p->dur_ms = p->pos_ms;
    return true;
}

static void player_pause(Player *p, bool pause) {
    p->paused = pause;
    p->base_tick = SDL_GetTicks();
    if (p->audio) SDL_PauseAudioDevice(p->audio, pause);
}

static void player_seek(Player *p, int64_t ms) {
    if (ms > p->dur_ms - 500) ms = p->dur_ms - 500;
    if (ms < 0) ms = 0;
    av_seek_frame(p->fmt, -1, ms * 1000, AVSEEK_FLAG_BACKWARD);
    avcodec_flush_buffers(p->vdec);
    if (p->adec) avcodec_flush_buffers(p->adec);
    if (p->audio) SDL_ClearQueuedAudio(p->audio);
    while (p->vq_count) {
        av_packet_unref(p->vq[p->vq_head]);
        p->vq_head = (p->vq_head + 1) % VQ_SIZE;
        p->vq_count--;
    }
    p->eof = p->flushed = p->have_frame = false;
    p->skip_ms = p->base_ms = p->audio_end_ms = ms;
    p->pos_ms = -1;                              // show the next frame at once
    p->base_tick = SDL_GetTicks();
    if (p->ended) {
        p->ended = false;
        player_pause(p, false);
    }
}

// 30 or 60 from the first pictures of a recording; 0 if it cannot be read.
static int video_fps(const char *path) {
    char url[160];
    snprintf(url, sizeof(url), "file:%s", path);
    AVFormatContext *fmt = NULL;
    if (avformat_open_input(&fmt, url, NULL, NULL) < 0) return 0;
    int vi = -1;
    for (unsigned i = 0; i < fmt->nb_streams; i++)
        if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) { vi = i; break; }
    AVPacket *pkt = av_packet_alloc();
    int64_t first = 0, last = 0;
    int n = 0;
    for (int i = 0; vi >= 0 && pkt && i < 80 && n < 16 && av_read_frame(fmt, pkt) >= 0; i++) {
        if (pkt->stream_index == vi && pkt->pts != AV_NOPTS_VALUE) {
            last = av_rescale_q(pkt->pts, fmt->streams[vi]->time_base, (AVRational){ 1, 1000 });
            if (!n++) first = last;
        }
        av_packet_unref(pkt);
    }
    av_packet_free(&pkt);
    avformat_close_input(&fmt);
    if (n < 4 || last <= first) return 0;
    return (last - first) / (n - 1) < 25 ? 60 : 30;
}

#define THUMB_W 384
#define THUMB_H 216

// Decodes the first picture of a recording into a small YUV420 image.
static bool thumb_decode_at(const char *path, int64_t ms, uint8_t *y, uint8_t *u, uint8_t *v) {
    char url[160];
    snprintf(url, sizeof(url), "file:%s", path);
    AVFormatContext *fmt = NULL;
    if (avformat_open_input(&fmt, url, NULL, NULL) < 0) return false;
    int vi = -1;
    for (unsigned i = 0; i < fmt->nb_streams; i++)
        if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) { vi = i; break; }
    AVCodecContext *dec = vi >= 0 ? open_decoder(fmt->streams[vi], 1) : NULL;
    AVPacket *pkt = av_packet_alloc();
    AVFrame *f = av_frame_alloc();
    bool ok = false;
    if (dec && pkt && f) {
        if (ms > 0) av_seek_frame(fmt, -1, ms * 1000, AVSEEK_FLAG_BACKWARD);
        for (int i = 0; i < 200 && !ok && av_read_frame(fmt, pkt) >= 0; i++) {
            if (pkt->stream_index == vi && avcodec_send_packet(dec, pkt) == 0)
                ok = avcodec_receive_frame(dec, f) == 0;
            av_packet_unref(pkt);
        }
        if (!ok) {
            avcodec_send_packet(dec, NULL);
            ok = avcodec_receive_frame(dec, f) == 0;
        }
        ok = ok && (f->format == AV_PIX_FMT_YUV420P || f->format == AV_PIX_FMT_YUVJ420P) &&
             f->width >= THUMB_W && f->height >= THUMB_H;
        if (ok) {
            uint8_t *out[3] = { y, u, v };
            for (int p = 0; p < 3; p++) {
                int w = p ? THUMB_W / 2 : THUMB_W, h = p ? THUMB_H / 2 : THUMB_H;
                int sw = p ? f->width / 2 : f->width, sh = p ? f->height / 2 : f->height;
                for (int ty = 0; ty < h; ty++) {
                    const uint8_t *row = f->data[p] + (ty * sh / h) * f->linesize[p];
                    for (int tx = 0; tx < w; tx++) out[p][ty * w + tx] = row[tx * sw / w];
                }
            }
        }
    }
    av_frame_free(&f);
    av_packet_free(&pkt);
    avcodec_free_context(&dec);
    avformat_close_input(&fmt);
    return ok;
}

static bool thumb_decode(const char *path, uint8_t *y, uint8_t *u, uint8_t *v) { return thumb_decode_at(path, 0, y, u, v); }
