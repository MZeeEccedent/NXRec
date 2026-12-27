// AAC-LC 48 kHz stereo 128 kbps via vo-aacenc, fixed memory arena (from SwitchStudio, GPL-3.0).
#include "aac.h"
#include <string.h>
#include <voAAC.h>
#include <voMem.h>

static _Alignas(32) uint8_t pool[64 * 1024];
static size_t used;
static VO_AUDIO_CODECAPI api;
static VO_HANDLE codec;

static VO_U32 take(VO_S32 id, VO_MEM_INFO *m) {
    (void)id;
    if (!m || m->Size <= 0 || (size_t)m->Size > sizeof pool - used) return VO_ERR_INVALID_ARG;
    m->VBuffer = pool + used;
    used = (used + m->Size + 31u) & ~(size_t)31u;
    return VO_ERR_NONE;
}
static VO_U32 release(VO_S32 id, VO_PTR p) { (void)id; (void)p; return VO_ERR_NONE; }
static VO_U32 fill(VO_S32 id, VO_PTR p, VO_U8 c, VO_U32 n) { (void)id; memset(p, c, n); return VO_ERR_NONE; }
static VO_U32 copy(VO_S32 id, VO_PTR p, VO_PTR s, VO_U32 n) { (void)id; memmove(p, s, n); return VO_ERR_NONE; }
static VO_U32 check(VO_S32 id, VO_PTR p, VO_U32 n) { (void)id; (void)n; return p ? VO_ERR_NONE : VO_ERR_INVALID_ARG; }
static VO_MEM_OPERATOR ops = { .Alloc = take, .Free = release, .Set = fill, .Copy = copy, .Move = copy, .Check = check };

int aac_init(void) {
    if (codec) api.Uninit(codec);
    codec = NULL;
    used = 0;
    VO_CODEC_INIT_USERDATA user = { .memflag = VO_IMF_USERMEMOPERATOR, .memData = &ops };
    AACENC_PARAM param = { .sampleRate = 48000, .bitRate = 128000, .nChannels = 2, .adtsUsed = 0 };
    if (voGetAACEncAPI(&api) != VO_ERR_NONE) return 1;
    if (api.Init(&codec, VO_AUDIO_CodingAAC, &user) != VO_ERR_NONE) { codec = NULL; return 2; }
    if (api.SetParam(codec, VO_PID_AAC_ENCPARAM, &param) != VO_ERR_NONE) return 3;
    return 0;
}

size_t aac_encode(const int16_t *pcm, uint8_t *out, size_t cap) {
    if (!codec) return 0;
    VO_CODECBUFFER in = { .Buffer = (uint8_t *)pcm, .Length = 4096 };
    VO_CODECBUFFER enc = { .Buffer = out, .Length = cap };
    VO_AUDIO_OUTPUTINFO info = { 0 };
    if (api.SetInputData(codec, &in) != VO_ERR_NONE ||
        api.GetOutputData(codec, &enc, &info) != VO_ERR_NONE || enc.Length > cap) return 0;
    return enc.Length;
}
