#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

static uint32_t le32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

// Leave the file positioned on the first interleaved left/right sample.
bool wav_data(FILE *f, uint32_t *size, unsigned *rate, unsigned *channels)
{
    uint8_t h[16];
    if (fread(h, 1, 12, f) != 12 || memcmp(h, "RIFF", 4) || memcmp(h+8, "WAVE", 4)) return false;
    uint32_t left = le32(h+4);
    if (left < 4) return false;
    left -= 4;
    bool pcm = false;
    while (left >= 8 && fread(h, 1, 8, f) == 8) {
        uint32_t n = le32(h+4);
        left -= 8;
        if (n > left || (n & 1u) > left-n) return false;
        uint32_t padded = n + (n & 1u);
        left -= padded;
        if (!memcmp(h, "data", 4)) {
            *size = n;
            return pcm && n && n % (2 * *channels) == 0;
        }
        if (!memcmp(h, "fmt ", 4)) {
            if (n < 16 || fread(h, 1, 16, f) != 16) return false;
            *channels = h[2];
            *rate = le32(h+4);
            pcm = h[0]==1 && h[1]==0 && (*channels==1 || *channels==2) && h[3]==0 &&
                  *rate>=8000 && *rate<=48000 && h[12]==2 * *channels && h[13]==0 && h[14]==16 && h[15]==0;
            padded -= 16;
        }
        if (padded > INT32_MAX || fseek(f, (long)padded, SEEK_CUR)) return false;
    }
    return false;
}
