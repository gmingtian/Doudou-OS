// Host regression test for local playback. See audio_seek.sh.
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "esp_aac_dec.h"
#include "formats.h"
#include "track.h"

// The host does not link the ESP audio codecs.
esp_audio_err_t esp_aac_dec_open(void *cfg,uint32_t n,void **d) { abort(); }
esp_audio_err_t esp_aac_dec_reset(void *d) { abort(); }
esp_audio_err_t esp_aac_dec_close(void *d) { abort(); }
esp_audio_err_t esp_aac_dec_decode(void *d,esp_audio_dec_in_raw_t *in,esp_audio_dec_out_frame_t *out,esp_audio_dec_info_t *i) { abort(); }
bool codec_open(const char *s,unsigned *r,unsigned *c) { abort(); }
void codec_close(void) { abort(); }
int codec_read(int16_t *p,unsigned n) { abort(); }
int codec_progress(void) { abort(); }
int codec_kbps(void) { abort(); }

enum { RATE=48000, BLOCK=1024 };
static int16_t pcm[BLOCK][2], reference[142*RATE][2];
static size_t length, bytes_read, bytes_written, playback_bytes;
enum { PARTIAL=80*RATE };

// Simulate a fragmented heap after leaving the radio. The allocator may
// fail without setting errno, even when the file is perfectly readable.
static unsigned fail_at;
void *limited_realloc(void *p,size_t bytes)
{
    if (bytes>16*1024 || (fail_at && !--fail_at)) return NULL;
    return realloc(p,bytes);
}
void *limited_malloc(size_t bytes) { return limited_realloc(NULL,bytes); }

size_t counted_read(void *p,size_t size,size_t n,FILE *f)
{
    size_t count=fread(p,size,n,f);
    bytes_read+=count*size;
    return count;
}

size_t counted_write(const void *p,size_t size,size_t n,FILE *f)
{
    size_t count=fwrite(p,size,n,f);
    bytes_written+=count*size;
    return count;
}

static bool prepare(size_t target)
{
    size_t start=bytes_read;
    bool ready=track_prepare_seek(target);
    assert(bytes_read-start<=32768);
    return ready;
}

static void compare(size_t at)
{
    size_t want=length-at<BLOCK?length-at:BLOCK;
    assert(track_read(pcm[0],BLOCK)==(int)want);
    if (want) assert(!memcmp(pcm,reference[at],want*sizeof pcm[0]));
}

static void jump(size_t target)
{
    uint64_t pos=UINT64_MAX;
    unsigned steps=0;
    while (!prepare(target)) assert(++steps<512);
    assert(track_seek(target,&pos));
    assert(pos==(target>length?length:target));
    compare(pos);
}

static void check(const char *file)
{
    assert(track_open(file));
    length=0;
    bytes_read=0;
    for (;;) {
        assert(length+BLOCK<=142*RATE);
        int n=track_read(reference[length],BLOCK);
        assert(n>=0);
        if (!n) break;
        length+=n;
        if (length>=PARTIAL && length<PARTIAL+BLOCK) playback_bytes=bytes_read;
    }
    assert(length>140*RATE);

    // Playing normally must build the index, including after encoder delay.
    assert(track_open(file));
    for (size_t i=0;i<130*RATE;) {
        size_t n=130*RATE-i;
        if (n>BLOCK) n=BLOCK;
        assert(track_read(pcm[0],n)==(int)n);
        i+=n;
    }
    bytes_read=0;
    jump(120*RATE);
    assert(bytes_read<=128*1024);
    printf("%s: 130s -> 120s read %zu bytes\n",file,bytes_read);

    // Cancel a partial scan, then change direction during another scan.
    assert(track_open(file));
    compare(0);
    assert(!prepare(130*RATE));
    for (size_t i=1;i<24;i++) compare(i*BLOCK);
    assert(!prepare(135*RATE));
    jump(65*RATE+13);
    jump(55*RATE+13);
    jump(65*RATE+13);
    jump(0);
    jump(1);
    jump(length-1);
    jump(length);
    jump(length+RATE);
    jump(10*RATE);
    track_close();
}

static void check_cache(const char *file)
{
    // Make the cache writable. Playback alone must yield a partial index
    // without scanning ahead or writing anything until the track closes.
    assert(!mkdir("tf",0700));
    assert(track_open(file));
    bytes_read=bytes_written=0;
    for (size_t i=0;i<PARTIAL;i+=BLOCK) compare(i);
    assert(bytes_read>=512*1024 && bytes_read==playback_bytes);
    assert(!bytes_written);
    track_close();
    assert(bytes_written>0 && bytes_written<=1044);
    assert(track_open(file));
    bytes_read=bytes_written=0;
    jump(40*RATE);
    assert(bytes_read<=128*1024);

    // Extend the partial index by playback, then verify a warm seek and
    // ensure an unchanged replay does not rewrite the existing index.
    for (size_t i=40*RATE+BLOCK;i<length;i+=BLOCK) compare(i);
    assert(!bytes_written);
    track_close();
    assert(bytes_written>0 && bytes_written<=1044);
    assert(track_open(file));
    bytes_read=bytes_written=0;
    jump(120*RATE);
    assert(bytes_read<=128*1024);
    track_close();
    assert(!bytes_written);
}

int main(int argc,char **argv)
{
    assert(argc==2);
    assert(!track_open("missing.mp3") && track_open_error()==TRACK_OPEN_FILE);
    for (unsigned i=1;i<=3;i++) {
        fail_at=i;
        assert(!track_open(argv[1]) && track_open_error()==TRACK_OPEN_MEMORY);
        assert(!track_loaded() && !fail_at);
    }
    check(argv[1]);
    check_cache(argv[1]);
    puts("Seek, cancellation, passive indexing and cached replay match continuous stereo playback.");
    return 0;
}
