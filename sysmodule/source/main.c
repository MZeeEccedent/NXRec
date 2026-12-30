// NXRec: game recorder only. Derived from SwitchStudio by angekko (GPL-3.0).
#include <stdalign.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <switch.h>

#include "../../common/keys.h"
#include "../../common/names.h"
#include "aac.h"
#include "grcd.h"
#include "led.h"
#include "mkv_muxer.h"

#define SPLIT_BYTES    3900000000ULL   // stay below the FAT32 4 GB limit
#define IDLE_STOP_MS   120000ULL
#define DISK_RING_SIZE (1024 * 1024)

u32 __nx_applet_type = AppletType_None;
u32 __nx_fs_num_sessions = 2;

#define INNER_HEAP_SIZE 0x80000
static char nx_inner_heap[INNER_HEAP_SIZE];
void __libnx_initheap(void) {
    extern char *fake_heap_start, *fake_heap_end;
    fake_heap_start = nx_inner_heap;
    fake_heap_end   = nx_inner_heap + INNER_HEAP_SIZE;
}

static bool g_fs_ok, g_time_ok, g_hid_ok, g_hidsys_ok;

void __appInit(void) {
    if (R_FAILED(smInitialize())) return;
    if (R_SUCCEEDED(setsysInitialize())) {
        SetSysFirmwareVersion fw;
        if (R_SUCCEEDED(setsysGetFirmwareVersion(&fw)))
            hosversionSet(MAKEHOSVERSION(fw.major, fw.minor, fw.micro));
        setsysExit();
    }
    if (R_SUCCEEDED(fsInitialize()) && R_SUCCEEDED(fsdevMountSdmc())) g_fs_ok = true;
    if (R_SUCCEEDED(timeInitialize())) g_time_ok = true;
}

void __appExit(void) {
    if (g_hidsys_ok) hidsysExit();
    if (g_hid_ok)    hidExit();
    if (g_time_ok)   timeExit();
    if (g_fs_ok)     { fsdevUnmountAll(); fsExit(); }
    smExit();
}

static alignas(0x1000) uint8_t g_video_buf[GRCD_VIDEO_BUF_SIZE];
static alignas(0x1000) uint8_t g_audio_buf[GRCD_AUDIO_BUF_SIZE];
static uint8_t g_mkv_io_buf[MKV_WRITE_BUF_SIZE];
static uint8_t g_disk_ring[DISK_RING_SIZE];

static Mutex  g_disk_mutex;
static Event  g_disk_wake;
static FILE  *g_disk_fp;
static size_t g_disk_rd, g_disk_wr;
static bool   g_disk_writing;
static volatile bool     g_disk_err;
static volatile size_t   g_disk_peak_fill;
static volatile uint32_t g_disk_flushes;
static volatile bool     g_running = true;

static StudioGrcd g_grcd;
static MkvMuxer   g_mkv;
static Mutex      g_mkv_mutex;
static bool       g_want;       // user asked to record
static bool       g_fail;       // write error, stop from the main loop
static uint64_t   g_base_us, g_last_us, g_off_ms, g_last_frame_ms;
static uint32_t   g_limit_s;    // 0 = no limit
static uint32_t   g_split_s;    // 0 = only the FAT32 split
static uint32_t   g_min_free_mb = 1024;   // stop (or refuse to start) below this
static uint64_t   g_start_ms;   // first recorded frame
static uint64_t   g_trim_us;    // left out at the start, while the capsule still changes
static uint64_t   g_first_us;   // time of the first picture that arrived, 0 = none yet
static bool       g_paused;     // frames are read but not written
static bool       g_need_idr;   // just resumed: wait for a keyframe
static uint64_t   g_pause_at_ms, g_paused_total_ms;
static char       g_name[NX_NAME_MAX];   // file being written, for the overlay
static char       g_title[64];           // game name for file names, "" if unknown
static u64        g_title_id;
static unsigned   g_rec_key, g_pause_key;

static uint64_t now_ms(void) { return armTicksToNs(armGetSystemTick()) / 1000000ULL; }

static Result safe_enable_sysmodule_input(void) {
    const struct {
        u8 permit_input;
        u8 pad[7];
        u64 aruid;
    } in = { 1, {0}, 0 };
    return serviceDispatchIn(hidsysGetServiceSession(), 503, in);
}

static Result safe_init_npad(void) {
    u32 rev = 0x0;
    if (hosversionAtLeast(5, 0, 0))  rev = 0x1;
    if (hosversionAtLeast(6, 0, 0))  rev = 0x2;
    if (hosversionAtLeast(8, 0, 0))  rev = 0x3;
    if (hosversionAtLeast(18, 0, 0)) rev = 0x5;

    Result rc;
    if (hosversionBefore(5, 0, 0)) {
        u64 aruid = 0;
        rc = serviceDispatchIn(hidGetServiceSession(), 103, aruid, .in_send_pid = true);
    } else {
        const struct {
            u32 revision;
            u32 pad;
            u64 aruid;
        } in = { rev, 0, 0 };
        rc = serviceDispatchIn(hidGetServiceSession(), 109, in, .in_send_pid = true);
    }
    if (R_FAILED(rc)) return rc;

    static const HidNpadIdType id_set[9] = {
        HidNpadIdType_No1, HidNpadIdType_No2, HidNpadIdType_No3, HidNpadIdType_No4,
        HidNpadIdType_No5, HidNpadIdType_No6, HidNpadIdType_No7, HidNpadIdType_No8,
        HidNpadIdType_Handheld
    };
    rc = hidSetSupportedNpadIdType(id_set, 9);
    if (R_FAILED(rc)) return rc;

    return hidSetSupportedNpadStyleSet(HidNpadStyleSet_NpadStandard | HidNpadStyleTag_NpadSystemExt);
}

static void disk_queue_attach(FILE *fp) {
    mutexLock(&g_disk_mutex);
    g_disk_fp      = fp;
    g_disk_rd      = 0;
    g_disk_wr      = 0;
    g_disk_writing = false;
    g_disk_err     = false;
    mutexUnlock(&g_disk_mutex);
}

static bool disk_queue_write(void *ctx, const void *data, size_t len) {
    (void)ctx;
    if (!data || len == 0) return true;
    const uint8_t *src = (const uint8_t *)data;
    size_t rem = len;
    int retries = 0;

    while (rem > 0) {
        mutexLock(&g_disk_mutex);
        if (g_disk_err || !g_disk_fp) {
            mutexUnlock(&g_disk_mutex);
            return false;
        }
        size_t used = (g_disk_wr >= g_disk_rd)
                          ? (g_disk_wr - g_disk_rd)
                          : (DISK_RING_SIZE - g_disk_rd + g_disk_wr);
        size_t free_sp = (DISK_RING_SIZE - 1) - used;
        if (free_sp == 0) {
            mutexUnlock(&g_disk_mutex);
            eventFire(&g_disk_wake);
            if (++retries > 1000) return false; // > 2 s SD freeze safety abort
            svcSleepThread(2000000ULL);
            continue;
        }

        size_t chunk = (rem < free_sp) ? rem : free_sp;
        size_t first = DISK_RING_SIZE - g_disk_wr;
        if (first > chunk) first = chunk;
        memcpy(g_disk_ring + g_disk_wr, src, first);
        if (chunk > first) {
            memcpy(g_disk_ring, src + first, chunk - first);
        }
        g_disk_wr = (g_disk_wr + chunk) % DISK_RING_SIZE;

        size_t new_used = used + chunk;
        if (new_used > g_disk_peak_fill) g_disk_peak_fill = new_used;
        mutexUnlock(&g_disk_mutex);

        src += chunk;
        rem -= chunk;
        eventFire(&g_disk_wake);
    }
    return true;
}

static void disk_queue_flush_sync(void *ctx) {
    (void)ctx;
    eventFire(&g_disk_wake);
    for (int i = 0; i < 2500; i++) { // Up to 5 seconds to drain <=384 KB to SD
        mutexLock(&g_disk_mutex);
        bool done = (g_disk_rd == g_disk_wr && !g_disk_writing) || g_disk_err || !g_disk_fp;
        if (done) {
            g_disk_fp = NULL;
            mutexUnlock(&g_disk_mutex);
            return;
        }
        mutexUnlock(&g_disk_mutex);
        eventFire(&g_disk_wake);
        svcSleepThread(2000000ULL);
    }
    mutexLock(&g_disk_mutex);
    g_disk_fp = NULL;
    mutexUnlock(&g_disk_mutex);
}

static void disk_thread_func(void *arg) {
    (void)arg;
    size_t bytes_since_flush = 0;

    while (g_running) {
        mutexLock(&g_disk_mutex);
        size_t used = (g_disk_wr >= g_disk_rd)
                          ? (g_disk_wr - g_disk_rd)
                          : (DISK_RING_SIZE - g_disk_rd + g_disk_wr);
        FILE *fp = g_disk_fp;
        if (used == 0 || !fp || g_disk_err) {
            mutexUnlock(&g_disk_mutex);
            eventWait(&g_disk_wake, 25000000ULL);
            continue;
        }

        size_t cur_rd = g_disk_rd;
        size_t contig = (g_disk_wr > cur_rd) ? (g_disk_wr - cur_rd) : (DISK_RING_SIZE - cur_rd);
        if (contig > 65536U) contig = 65536U; // 64 KB aligned sequential chunks
        g_disk_writing = true;
        mutexUnlock(&g_disk_mutex);

        // Perform blocking SD card write with ZERO mutexes held!
        size_t written = fwrite(g_disk_ring + cur_rd, 1, contig, fp);
        bytes_since_flush += written;
        if (bytes_since_flush >= (512 * 1024)) {
            fflush(fp);
            bytes_since_flush = 0;
            g_disk_flushes++;
        }

        mutexLock(&g_disk_mutex);
        if (written != contig) {
            g_disk_err = true;
        }
        g_disk_rd = (cur_rd + contig) % DISK_RING_SIZE;
        g_disk_writing = false;
        mutexUnlock(&g_disk_mutex);
    }
}

static uint64_t sd_free_mb(void) {
    struct statvfs st;
    if (statvfs("sdmc:/", &st) != 0) return 999999ULL;
    return (uint64_t)st.f_bavail * st.f_frsize / (1024 * 1024);
}

static unsigned read_setting(const char *path, unsigned fallback) {
    unsigned v = fallback;
    FILE *f = fopen(path, "r");
    if (f) {
        if (fscanf(f, "%u", &v) != 1) v = fallback;
        fclose(f);
    }
    return v;
}

// Short pulses on whatever controller is in use; vibe.txt holds 0 (off) to 3 (strong).
static void buzz(int pulses) {
    static const float AMP[] = { 0.0f, 0.2f, 0.45f, 0.85f };
    const unsigned level = read_setting("sdmc:/config/nxrec/vibe.txt", 0);
    if (!g_hid_ok || level < 1 || level > 3) return;
    HidNpadIdType id = HidNpadIdType_Handheld;
    u32 styles = hidGetNpadStyleSet(id);
    if (!styles) { id = HidNpadIdType_No1; styles = hidGetNpadStyleSet(id); }
    if (!styles) return;
    const u32 style = styles & (~styles + 1);       // one of the connected styles
    const s32 count = style == HidNpadStyleTag_NpadJoyLeft || style == HidNpadStyleTag_NpadJoyRight ? 1 : 2;
    HidVibrationDeviceHandle h[2];
    if (R_FAILED(hidInitializeVibrationDevices(h, count, id, (HidNpadStyleTag)style))) return;
    HidVibrationValue on = { AMP[level], 160.0f, AMP[level], 320.0f }, off = { 0.0f, 160.0f, 0.0f, 320.0f };
    for (int p = 0; p < pulses; p++) {
        for (s32 i = 0; i < count; i++) hidSendVibrationValue(h[i], &on);
        svcSleepThread(110000000ULL);
        for (s32 i = 0; i < count; i++) hidSendVibrationValue(h[i], &off);
        if (p + 1 < pulses) svcSleepThread(90000000ULL);
    }
}

static uint64_t recorded_ms(uint64_t t) {
    if (!g_start_ms) return 0;
    uint64_t end = g_paused ? g_pause_at_ms : t;
    return end - g_start_ms - g_paused_total_ms;
}

// "state startTime limit elapsed file"; state 0 = idle, 1 = recording, 2 = paused
// Fails while the overlay is reading the file, so the caller tries again.
#define HUD_OPEN_PATH "sdmc:/config/nxrec/hud_open.txt"

static bool write_hud(int state) {
    FILE *f = fopen("sdmc:/config/nxrec/hud.txt", "w");
    if (!f) return false;
    u64 ts = 0;
    uint32_t elapsed = (uint32_t)(recorded_ms(now_ms()) / 1000);
    if (state && g_time_ok) timeGetCurrentTime(TimeType_LocalSystemClock, &ts);
    fprintf(f, "%d %llu %u %u %s\n", state, (unsigned long long)(ts > elapsed ? ts - elapsed : 0), g_limit_s,
            elapsed, state ? g_name : "-");
    return fclose(f) == 0;
}

static void load_keys(void) {
    unsigned r = NX_REC_DEFAULT, p = NX_PAUSE_DEFAULT;
    FILE *f = fopen("sdmc:/config/nxrec/buttons.txt", "r");
    if (f) {
        if (fscanf(f, "%u %u", &r, &p) != 2) { r = NX_REC_DEFAULT; p = NX_PAUSE_DEFAULT; }
        fclose(f);
    }
    g_rec_key = r < (unsigned)NX_KEYS ? r : NX_REC_DEFAULT;
    g_pause_key = p < (unsigned)NX_KEYS ? p : NX_PAUSE_DEFAULT;
}

typedef struct { uint64_t since; bool fired; } Trigger;

// True once per press; hold choices wait for hold_ms and ignore presses made with L/R/ZL/ZR.
static bool triggered(Trigger *tr, u64 buttons, const NxKey *k, uint64_t t) {
    if (!nx_combo_down(buttons, k)) {
        tr->since = 0;
        tr->fired = false;
        return false;
    }
    if (!tr->since) tr->since = t;
    if (tr->fired || t - tr->since < (uint64_t)k->hold_ms) return false;
    tr->fired = true;
    return true;
}

// Title ID of the running game, 0 if none. The gallery turns it into a name.
static u64 game_id(void) {
    u64 pid = 0, id = 0;
    if (R_FAILED(pmdmntInitialize())) return 0;
    Result rc = pmdmntGetApplicationProcessId(&pid);
    pmdmntExit();
    if (R_FAILED(rc) || R_FAILED(pminfoInitialize())) return 0;
    if (R_FAILED(pminfoGetProgramId(&id, pid))) id = 0;
    pminfoExit();
    return id;
}

// The name of the running game. Nothing is being written while this runs, so the
// idle disk ring serves as the (large) buffer the system wants.
_Static_assert(DISK_RING_SIZE >= sizeof(NsApplicationControlData), "ring too small");
static void load_title(void) {
    u64 id = game_id();
    if (id == g_title_id && g_title[0]) return;
    g_title_id = id;
    g_title[0] = 0;
    if (!id || R_FAILED(nsInitialize())) return;
    NsApplicationControlData *data = (NsApplicationControlData *)g_disk_ring;
    u64 size = 0;
    memset(data, 0, sizeof(*data));
    if (R_SUCCEEDED(nsGetApplicationControlData(NsApplicationControlSource_Storage, id, data, sizeof(*data), &size))) {
        // 16 language entries of 0x300 bytes at the start of the NACP: take the first one filled in
        const char *entry = (const char *)&data->nacp;
        for (int i = 0; i < 16 && !g_title[0]; i++) {
            char raw[0x201];
            memcpy(raw, entry + i * 0x300, 0x200);
            raw[0x200] = 0;
            nx_clean_title(g_title, sizeof(g_title), raw);
        }
    }
    nsExit();
}

// Call with g_mkv_mutex held.
static bool open_file(void) {
    char path[256];
    u64 ts = 0;
    TimeCalendarTime c;
    if (g_time_ok && R_SUCCEEDED(timeGetCurrentTime(TimeType_LocalSystemClock, &ts)) &&
        R_SUCCEEDED(timeToCalendarTimeWithMyRule(ts, &c, NULL)))
    {
        snprintf(path, sizeof(path), "sdmc:/videos/NXRec/%04u-%02u", c.year, c.month);
        mkdir(path, 0777);
        snprintf(path, sizeof(path), "sdmc:/videos/NXRec/%04u-%02u/%s%s%04u-%02u-%02u %02u.%02u.%02u [%016llX].mkv",
                 c.year, c.month, g_title, g_title[0] ? " " : "", c.year, c.month, c.day, c.hour, c.minute, c.second,
                 (unsigned long long)g_title_id);
    }
    else
        snprintf(path, sizeof(path), "sdmc:/videos/NXRec/rec_%llu.mkv", (unsigned long long)armGetSystemTick());

    if (!mkv_open(&g_mkv, path, g_mkv_io_buf, sizeof(g_mkv_io_buf), false, NULL, 0, NULL, 0, 1280, 720))
        return false;
    disk_queue_attach(g_mkv.fp);
    snprintf(g_name, sizeof(g_name), "%s", strrchr(path, '/') + 1);
    mkv_set_async_writer(&g_mkv, disk_queue_write, disk_queue_flush_sync, NULL);
    return true;
}

static void video_thread(void *arg) {
    (void)arg;
    while (g_running) {
        if (!__atomic_load_n(&g_want, __ATOMIC_ACQUIRE)) { svcSleepThread(50000000ULL); continue; }
        u32 sz = 0; u64 ts = 0;
        Result rc = studio_grcd_transfer_video(&g_grcd, g_video_buf, GRCD_VIDEO_BUF_SIZE, &sz, &ts);
        if (R_FAILED(rc) || sz < 5) { svcSleepThread(5000000ULL); continue; }
        if (memcmp(g_video_buf, "\0\0\0\1", 4) != 0) continue;
        uint8_t type = g_video_buf[4] & 0x1F;
        if (type != 1 && type != 5) continue;
        bool idr = type == 5;

        mutexLock(&g_mkv_mutex);
        if (g_want && !g_fail && !g_paused) {
            if (!g_mkv.is_open) {
                if (!g_first_us) g_first_us = ts;
                if (idr && ts >= g_first_us + g_trim_us) {      // every file starts on a keyframe
                    if (open_file()) { g_base_us = ts; g_off_ms = 0; }
                    else g_fail = true;
                }
            } else if (g_need_idr) {             // continue the file right after the pause
                if (idr) {
                    g_need_idr = false;
                    g_off_ms = g_mkv.last_video_ts_ms + 33;
                    g_base_us = ts;
                }
            } else if (idr && (g_mkv.bytes_written >= SPLIT_BYTES ||
                               (g_split_s && g_off_ms + (ts - g_base_us) / 1000 >= (uint64_t)g_split_s * 1000))) {
                mkv_close(&g_mkv);
                if (open_file()) { g_base_us = ts; g_off_ms = 0; }
                else g_fail = true;
            } else if (ts < g_base_us || ts > g_last_us + 5000000ULL) {
                g_off_ms = g_mkv.last_video_ts_ms + 33;   // loading screen or clock reset
                g_base_us = ts;
            }
            if (g_mkv.is_open && !g_need_idr) {
                g_last_us = ts;
                g_last_frame_ms = now_ms();
                if (!mkv_write_video_nal(&g_mkv, g_video_buf, sz, g_off_ms + (ts - g_base_us) / 1000, idr))
                    g_fail = true;
            }
        }
        mutexUnlock(&g_mkv_mutex);
    }
}

static int16_t g_pcm[1024 * 2];
static uint8_t g_aac[2048];

static void audio_thread(void *arg) {
    (void)arg;
    bool fresh = true;
    size_t fill = 0;          // stereo frames waiting in g_pcm
    uint64_t block_ms = 0;
    while (g_running) {
        if (!__atomic_load_n(&g_want, __ATOMIC_ACQUIRE)) { fresh = true; svcSleepThread(50000000ULL); continue; }
        if (fresh) { fresh = false; fill = 0; aac_init(); }
        u32 sz = 0; u64 ts = 0;
        Result rc = studio_grcd_transfer_audio(&g_grcd, g_audio_buf, GRCD_AUDIO_BUF_SIZE, &sz, &ts);
        if (R_FAILED(rc) || sz < 4) { svcSleepThread(5000000ULL); continue; }

        mutexLock(&g_mkv_mutex);
        bool ok = g_want && !g_fail && !g_paused && !g_need_idr && g_mkv.is_open && ts >= g_base_us;
        uint64_t pts = ok ? g_off_ms + (ts - g_base_us) / 1000 : 0;
        mutexUnlock(&g_mkv_mutex);
        if (!ok) { fill = 0; continue; }

        const int16_t *src = (const int16_t *)g_audio_buf;
        size_t frames = sz / 4, off = 0;
        while (off < frames) {
            if (fill == 0) block_ms = pts + off * 1000 / 48000;
            size_t n = 1024 - fill;
            if (n > frames - off) n = frames - off;
            memcpy(g_pcm + fill * 2, src + off * 2, n * 4);
            fill += n;
            off += n;
            if (fill < 1024) break;
            fill = 0;
            size_t len = aac_encode(g_pcm, g_aac, sizeof(g_aac));   // outside the lock
            if (!len) continue;
            mutexLock(&g_mkv_mutex);
            if (g_want && !g_fail && !g_paused && !g_need_idr && g_mkv.is_open &&
                !mkv_write_audio_mix(&g_mkv, (const int16_t *)g_aac, len, block_ms))
                g_fail = true;
            mutexUnlock(&g_mkv_mutex);
        }
    }
}

static void start_recording(void) {
    load_title();
    g_min_free_mb = read_setting("sdmc:/config/nxrec/minfree.txt", 1024);
    if (g_min_free_mb < 512 || g_min_free_mb > 4096) g_min_free_mb = 1024;
    if (sd_free_mb() < g_min_free_mb || R_FAILED(studio_grcd_open(&g_grcd))) {
        if (g_hidsys_ok) studio_led_set(STUDIO_LED_ERROR, true);
        return;
    }
    g_fail = false;
    g_limit_s = 0;
    FILE *lf = fopen("sdmc:/config/nxrec/limit.txt", "r");
    if (lf) {
        if (fscanf(lf, "%u", &g_limit_s) != 1) g_limit_s = 0;
        fclose(lf);
    }
    g_split_s = 0;
    FILE *sf = fopen("sdmc:/config/nxrec/split.txt", "r");
    if (sf) {
        if (fscanf(sf, "%u", &g_split_s) != 1) g_split_s = 0;
        fclose(sf);
    }
    g_start_ms = 0;
    // only needed when the capsule shows in recordings; trim.txt can turn it off
    g_trim_us = read_setting("sdmc:/config/nxrec/record_vis.txt", 0) &&
                read_setting("sdmc:/config/nxrec/trim.txt", 1) ? 500000 : 0;
    g_first_us = 0;
    g_paused = g_need_idr = false;
    g_paused_total_ms = 0;
    g_last_frame_ms = now_ms();
    __atomic_store_n(&g_want, true, __ATOMIC_RELEASE);
    if (g_hidsys_ok) studio_led_set(STUDIO_LED_WAITING, true);
    buzz(1);
}

static void stop_recording(void) {
    __atomic_store_n(&g_want, false, __ATOMIC_RELEASE);
    mutexLock(&g_mkv_mutex);
    g_paused = g_need_idr = false;
    if (g_mkv.is_open) mkv_close(&g_mkv);
    mutexUnlock(&g_mkv_mutex);
    if (g_hidsys_ok) studio_led_set(STUDIO_LED_SAVED, true);
    buzz(2);
}

static void set_pause(bool pause) {
    bool changed = false;
    mutexLock(&g_mkv_mutex);
    if (g_want && g_mkv.is_open && g_start_ms && pause != g_paused) {
        uint64_t t = now_ms();
        if (pause) {
            g_pause_at_ms = t;
        } else {
            g_paused_total_ms += t - g_pause_at_ms;
            g_need_idr = true;
            g_last_frame_ms = t;
        }
        g_paused = pause;
        changed = true;
    }
    mutexUnlock(&g_mkv_mutex);
    if (changed) buzz(1);
}

// Requests from the overlay
static void check_command(void) {
    FILE *f = fopen("sdmc:/config/nxrec/cmd.txt", "r");
    if (!f) return;
    char cmd[8] = {0};
    if (fscanf(f, "%7s", cmd) != 1) cmd[0] = 0;
    fclose(f);
    remove("sdmc:/config/nxrec/cmd.txt");
    if (strcmp(cmd, "START") == 0 && !g_want) start_recording();
    else if (strcmp(cmd, "STOP") == 0 && g_want) stop_recording();
    else if (strcmp(cmd, "PAUSE") == 0) set_pause(true);
    else if (strcmp(cmd, "RESUME") == 0) set_pause(false);
    else if (strcmp(cmd, "BUZZ") == 0) buzz(1);
}

int main(void) {
    svcSleepThread(8000000000ULL);   // let the system finish booting
    if (!g_fs_ok) return 0;

    mkdir("sdmc:/config", 0777);
    mkdir("sdmc:/config/nxrec", 0777);
    mkdir("sdmc:/videos", 0777);
    mkdir("sdmc:/videos/NXRec", 0777);
    write_hud(0);                    // clear state left over from a crash
    remove("sdmc:/config/nxrec/cmd.txt");
    remove(HUD_OPEN_PATH);           // set again by the HUD when it is on screen

    mutexInit(&g_mkv_mutex);
    mutexInit(&g_disk_mutex);
    eventCreate(&g_disk_wake, true);
    studio_grcd_init(&g_grcd);

    for (int i = 0; i < 20 && (!g_hid_ok || !g_hidsys_ok); i++) {
        if (!g_hid_ok && R_SUCCEEDED(hidInitialize())) g_hid_ok = true;
        if (!g_hidsys_ok && R_SUCCEEDED(hidsysInitialize())) g_hidsys_ok = true;
        if (!g_hid_ok || !g_hidsys_ok) svcSleepThread(500000000ULL);
    }
    PadState pad;
    memset(&pad, 0, sizeof(pad));
    if (g_hidsys_ok) safe_enable_sysmodule_input();
    if (g_hid_ok) { safe_init_npad(); padInitializeAny(&pad); }

    Thread ta, tv, td;
    if (R_FAILED(threadCreate(&ta, audio_thread, NULL, NULL, 0x6000, 40, 3)) || R_FAILED(threadStart(&ta)) ||
        R_FAILED(threadCreate(&tv, video_thread, NULL, NULL, 0x4000, 43, 3)) || R_FAILED(threadStart(&tv)) ||
        R_FAILED(threadCreate(&td, disk_thread_func, NULL, NULL, 0x4000, 50, 3)) || R_FAILED(threadStart(&td)))
        return 0;

    Trigger rec_trigger = {0, false}, pause_trigger = {0, false};
    int hud = 0;
    char hud_name[NX_NAME_MAX] = {0};
    uint64_t last_check = 0, last_cmd = 0, last_keys = 0;
    load_keys();

    while (g_running) {
        uint64_t t = now_ms();
        if (t - last_keys >= 2000) { last_keys = t; load_keys(); }
        if (g_hid_ok && hidGetSharedmemAddr() != NULL) {
            padUpdate(&pad);
            u64 buttons = padGetButtons(&pad);
            if (triggered(&rec_trigger, buttons, &NX_KEY_LIST[g_rec_key], t)) {
                // Starting by keys can be limited to when the HUD is on screen; stopping always works.
                struct stat hud_file;
                if (g_want) stop_recording();
                else if (!read_setting("sdmc:/config/nxrec/combo_lock.txt", 1) || stat(HUD_OPEN_PATH, &hud_file) == 0)
                    start_recording();
            }
            if (triggered(&pause_trigger, buttons, &NX_KEY_LIST[g_pause_key], t)) set_pause(!g_paused);
        }
        if (t - last_cmd >= 200) { last_cmd = t; check_command(); t = now_ms(); }
        if (g_want && g_mkv.is_open && g_start_ms == 0) g_start_ms = t;
        if (g_paused) g_last_frame_ms = t;    // a pause is not an idle recording
        if (g_want && !g_paused && g_limit_s && g_start_ms && recorded_ms(t) >= (uint64_t)g_limit_s * 1000) stop_recording();
        if (g_want) {
            if (g_fail || (g_mkv.is_open && t > g_last_frame_ms + IDLE_STOP_MS)) stop_recording();
            else if (t - last_check >= 10000) {
                last_check = t;
                if (sd_free_mb() < g_min_free_mb) stop_recording();
            }
        }
        int state = !g_want ? 0 : !g_mkv.is_open ? 3 : g_paused ? 2 : 1;   // 3: starting
        if (state != hud || (state && strcmp(hud_name, g_name) != 0)) {
            bool began = (state == 1 || state == 2) && hud != 1 && hud != 2;
            if (write_hud(state)) {              // otherwise retry on the next pass
                hud = state;
                memcpy(hud_name, g_name, sizeof(hud_name));
                if (began && g_hidsys_ok) studio_led_set(STUDIO_LED_RECORDING, true);
            }
        }
        svcSleepThread(20000000ULL);
    }
    return 0;
}
