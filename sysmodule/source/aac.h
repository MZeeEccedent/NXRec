#pragma once
#include <stddef.h>
#include <stdint.h>
int    aac_init(void);                                  // 0 = ok
size_t aac_encode(const int16_t *pcm1024, uint8_t *out, size_t cap);  // 1024 stereo frames
