#pragma once

// Private to track.c, which includes the dr_mp3 implementation. A point is
// the byte position of an MPEG frame, counted after ID3 and Xing/Info.
// Keep 1 KiB of points. Double the spacing for long recordings.
enum { MP3_POINTS=256, MP3_SPACING=64, MP3_PREROLL=DRMP3_SEEK_LEADING_MP3_FRAMES };
typedef struct {
    uint32_t offsets[MP3_POINTS], spacing, indexed, frontier, spf;
    // A scan borrows the decoder's compressed read-ahead, never its PCM.
    uint32_t frame, byte, warm[MP3_PREROLL];
    uint64_t target;
    bool scanning, borrowed, disabled;
} Mp3Index;

static void mp3_index_init(Mp3Index *idx,const drmp3 *d)
{
    memset(idx,0,sizeof *idx);
    idx->spacing=MP3_SPACING;
    idx->spf=d->sampleRate>=32000?1152:576;
    idx->disabled=d->streamLength>UINT32_MAX || d->streamStartOffset>=d->streamLength;
    idx->offsets[0]=idx->frontier=(uint32_t)d->streamStartOffset;
}

static void mp3_note_frame(Mp3Index *idx,uint32_t frame,uint32_t byte)
{
    if (frame<=idx->indexed) return;
    if (frame/idx->spacing>=MP3_POINTS) {
        for (unsigned i=1;i<MP3_POINTS/2;i++) idx->offsets[i]=idx->offsets[2*i];
        idx->spacing*=2;
    }
    if (frame%idx->spacing==0) idx->offsets[frame/idx->spacing]=byte;
    idx->indexed=frame;
    idx->frontier=byte;
}

// After an ordinary read, the compressed cursor points one MPEG frame past
// the PCM still in dr_mp3. Capture that boundary without any additional I/O.
static void mp3_note_playback(Mp3Index *idx,const drmp3 *d)
{
    if (idx->disabled) return;
    uint64_t raw=d->currentPCMFrame+d->pcmFramesRemainingInMP3Frame;
    // The first read also skips the encoder delay and can span several frames.
    // Subsequent 512-sample reads advance by at most one MPEG frame.
    uint64_t frame=raw/idx->spf;
    uint32_t next=(idx->indexed/idx->spacing+1)*idx->spacing;
    if (raw%idx->spf || frame<=idx->indexed || frame>next) return;
    mp3_note_frame(idx,(uint32_t)frame,(uint32_t)(d->streamCursor-d->dataSize));
}

// Esc can cancel a long scan. The decoder's PCM and bit reservoir are intact,
// so only the compressed read-ahead needs to be fetched again.
static bool mp3_cancel_scan(Mp3Index *idx,drmp3 *d)
{
    idx->scanning=false;
    if (!idx->borrowed) return true;
    if (!drmp3__on_seek_64(d,d->streamCursor-d->dataSize,DRMP3_SEEK_SET)) return false;
    d->dataConsumed=d->dataSize=0;
    idx->borrowed=false;
    return true;
}

static uint32_t mp3_frame_size(const uint8_t *h,const drmp3 *d,uint32_t byte)
{
    if (!drmp3_hdr_valid(h) || DRMP3_HDR_GET_LAYER(h)!=1 ||
        drmp3_hdr_sample_rate_hz(h)!=d->sampleRate || DRMP3_HDR_IS_FREE_FORMAT(h)) return 0;
    uint32_t size=drmp3_hdr_frame_bytes(h,0)+drmp3_hdr_padding(h);
    return size>=4 && size<=d->streamLength-byte?size:0;
}

// At most one sequential window per player loop. Check every frame size,
// including padding, rather than assuming a constant bitrate or a precise TOC.
static bool mp3_scan_step(Mp3Index *idx,drmp3 *d,uint64_t native)
{
    if (idx->disabled || !native) return true;
    uint64_t raw=native+d->delayInPCMFrames;
    if (raw>=d->totalPCMFrameCount-d->paddingInPCMFrames) return true;
    uint64_t goal=raw/idx->spf;
    if (!idx->scanning || idx->target!=native) {
        uint64_t first=goal>MP3_PREROLL?goal-MP3_PREROLL:0;
        if (first>=idx->indexed) {
            idx->frame=idx->indexed;
            idx->byte=idx->frontier;
        } else {
            unsigned slot=(uint32_t)first/idx->spacing;
            idx->frame=slot*idx->spacing;
            idx->byte=idx->offsets[slot];
        }
        idx->scanning=true;
        idx->target=native;
    }
    if (idx->frame>=goal) return true;

    uint32_t start=idx->byte;
    size_t bytes=(size_t)(d->streamLength-start);
    if (bytes>DRMP3_DATA_CHUNK_SIZE) bytes=DRMP3_DATA_CHUNK_SIZE;
    if (bytes>d->dataCapacity) bytes=d->dataCapacity;
    idx->borrowed=true;
    if (start>INT_MAX || !d->onSeek(d->pUserData,(int)start,DRMP3_SEEK_SET) ||
        (bytes && d->onRead(d->pUserData,d->pData,bytes)!=bytes)) goto invalid;
    while (idx->frame<goal && idx->byte-start+4<=bytes) {
        const uint8_t *h=d->pData+(idx->byte-start);
        uint32_t size=mp3_frame_size(h,d,idx->byte);
        if (!size) goto invalid;
        idx->warm[idx->frame%MP3_PREROLL]=idx->byte;
        idx->byte+=size;
        idx->frame++;
        mp3_note_frame(idx,idx->frame,idx->byte);
    }
    if (idx->byte==d->streamLength && d->totalPCMFrameCount==UINT64_MAX)
        d->totalPCMFrameCount=(uint64_t)idx->frame*idx->spf;
    if (idx->frame>=goal || idx->byte==d->streamLength) return true;
    if (idx->byte>start) return false;
invalid:
    // Nonstandard or damaged streams retain the player's sequential fallback.
    idx->disabled=true;
    return true;
}

static bool mp3_position(Mp3Index *idx,drmp3 *d,uint64_t native)
{
    uint64_t frame=(native+d->delayInPCMFrames)/idx->spf;
    if (native && idx->frame!=frame) return false;
    // Leave two complete frames for synthesis after filling the largest
    // possible Layer III reservoir. Subtract worst-case header, CRC and
    // stereo side information. At 128 kbps this usually needs just 4 frames.
    unsigned discard=frame<2?(unsigned)frame:2;
    unsigned overhead=idx->spf==1152?38:23;
    unsigned reservoir=idx->spf==1152?511:255;
    unsigned payload=0;
    while (discard<frame && discard<MP3_PREROLL && payload<reservoir) {
        unsigned i=(unsigned)frame-discard;
        uint32_t size=idx->warm[i%MP3_PREROLL]-idx->warm[(i-1)%MP3_PREROLL];
        if (size>overhead) payload+=size-overhead;
        discard++;
    }
    drmp3_seek_point point={
        .seekPosInBytes=frame<=discard?d->streamStartOffset:idx->warm[(frame-discard)%MP3_PREROLL],
        .pcmFrameIndex=frame*idx->spf,
        .mp3FramesToDiscard=discard,
    };
    // Decode the preceding frames to rebuild the reservoir and synthesis
    // filter. dr_mp3 accounts for encoder delay and the intra-frame offset.
    drmp3_bind_seek_table(d,1,&point);
    bool ok=drmp3_seek_to_pcm_frame(d,native);
    drmp3_bind_seek_table(d,0,NULL);
    idx->scanning=idx->borrowed=false;
    return ok;
}
