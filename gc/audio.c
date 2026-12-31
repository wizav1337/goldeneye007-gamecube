/* SPDX-License-Identifier: GPL-3.0-or-later (see LICENSE) */
// Audio output through AI DMA: the game mixes at 32 kHz stereo s16 (big-endian,
// the GameCube's native order) and hands each frame to osAiSetNextBuffer.
#include <gccore.h>
#include <ogc/lwp_watchdog.h>
#include <malloc.h>
#include <string.h>


#define GC_AUDIO_RATE 32000
#define BUFFER_COUNT 8
#define BUFFER_BYTES (8192)
static u32 sGameRate = 22050;
static u32 sLastIn;
#define GAME_RATE sGameRate

static s16 *sBuf[BUFFER_COUNT];
static u32 sLen[BUFFER_COUNT];
static volatile u8 sState[BUFFER_COUNT]; // 0 free, 1 queued, 2 playing
static volatile int sQueue[BUFFER_COUNT];
static volatile int sQRead, sQWrite, sQCount;
static volatile int sVoiceStarted;
static volatile int sQueuedBytes;
static int sReady;

// Output is plain AI DMA (no DSP): ASND's DSP task could stall inside its
// interrupt handler waiting for a mailbox reply, freezing the console (seen
// on Streets). Each buffer is handed to the DMA from the AI interrupt.
static volatile int sPlaying = -1, sPrev = -1;
static volatile u32 sPrevLen;     // bytes of the block now playing
static volatile u64 sPrevStart;   // timebase when it started
u32 gc_aud_drop, gc_aud_under, gc_aud_in, gc_aud_calls;
static s16 *sSilence;
static s16 *sFade;           // used instead of silence when the queue runs dry
static int sWasDry;

static int pop(void) {
    int idx = -1;
    u32 lvl = IRQ_Disable();
    if (sQCount > 0) {
        idx = sQueue[sQRead];
        sQRead = (sQRead + 1) % BUFFER_COUNT;
        sQCount--;
        sState[idx] = 2;
    }
    IRQ_Restore(lvl);
    return idx;
}

static void free_buf(int idx) {
    if (idx >= 0 && sState[idx] == 2) {
        sState[idx] = 0;
        sQueuedBytes -= sLen[idx];
        if (sQueuedBytes < 0) sQueuedBytes = 0;
    }
}

// AI interrupt: the block set last time has started; queue the one after it.
static void dma_cb(void) {
    int idx;
    free_buf(sPrev);
    sPrev = sPlaying;
    sPrevLen = sPlaying >= 0 ? sLen[sPlaying] : 1024;
    sPrevStart = gettime();
    idx = pop();
    if (idx >= 0) {
        if (sWasDry) {
            // coming back after a gap: ramp the start in, so it doesn't click
            int k, n = sLen[idx] / 4 < 64 ? sLen[idx] / 4 : 64;
            for (k = 0; k < n; k++) {
                sBuf[idx][k * 2] = (s16) ((s32) sBuf[idx][k * 2] * k / n);
                sBuf[idx][k * 2 + 1] = (s16) ((s32) sBuf[idx][k * 2 + 1] * k / n);
            }
            DCFlushRange(sBuf[idx], n * 4);
            sWasDry = 0;
        }
        AUDIO_InitDMA((u32) sBuf[idx], sLen[idx]);
        sPlaying = idx;
    } else {
        // nothing queued (a slow frame): rather than cut straight to digital
        // silence, which clicks, fade from the last sample heard to zero
        if (!sWasDry && sPlaying >= 0 && sLen[sPlaying] >= 4) {
            s16 l = sBuf[sPlaying][sLen[sPlaying] / 2 - 2], r = sBuf[sPlaying][sLen[sPlaying] / 2 - 1];
            int k;
            for (k = 0; k < 256; k++) {
                sFade[k * 2] = (s16) ((s32) l * (255 - k) / 256);
                sFade[k * 2 + 1] = (s16) ((s32) r * (255 - k) / 256);
            }
            DCFlushRange(sFade, 1024);
            AUDIO_InitDMA((u32) sFade, 1024);
        } else {
            AUDIO_InitDMA((u32) sSilence, 1024);
        }
        sWasDry = 1;
        sPlaying = -1;
        gc_aud_under++;
    }
}

static void release(void) {}
static void feed(void) {}

s32 osAiSetFrequency(u32 frequency) {
    int i;
    if (frequency >= 8000 && frequency <= 48000) {
        sGameRate = frequency;
    }
    if (!sReady) {
        for (i = 0; i < BUFFER_COUNT; i++) {
            sBuf[i] = memalign(32, BUFFER_BYTES);
            memset(sBuf[i], 0, BUFFER_BYTES);
        }
        sSilence = memalign(32, 1024);
        memset(sSilence, 0, 1024);
        DCFlushRange(sSilence, 1024);
        sFade = memalign(32, 1024);
        memset(sFade, 0, 1024);
        DCFlushRange(sFade, 1024);
        AUDIO_Init(NULL);
        AUDIO_SetDSPSampleRate(AI_SAMPLERATE_32KHZ);
        AUDIO_RegisterDMACallback(dma_cb);
        AUDIO_InitDMA((u32) sSilence, 1024);
        AUDIO_StartDMA();
        sReady = 1;
    }
    return GAME_RATE;
}

// The game mixes at its native 22050 Hz; ASND plays 32 kHz. Linear resample,
// with the fractional position carried from one buffer to the next.
static s16 sPrevL, sPrevR;
static u32 sFrac; // 16.16 position between sPrev and the first input frame

static u32 resample(const s16 *in, u32 frames, s16 *out, u32 maxOut) {
    u32 step = (u32) (((u64) GAME_RATE << 16) / GC_AUDIO_RATE);
    {
        // Keep the queue near two blocks by playing up to 0.6% slower or
        // faster (inaudible): the game's output rate drifts a little from
        // the AI's (32029 Hz) and a fixed ratio runs dry or overflows.
        s32 level = 0, i;
        u32 lvl = IRQ_Disable();
        for (i = 0; i < sQCount; i++) level += sLen[sQueue[(sQRead + i) % BUFFER_COUNT]];
        if (sPlaying >= 0) level += sLen[sPlaying];
        IRQ_Restore(lvl);
        {
            s32 target = 12288, err = level - target; // bytes of output
            s32 adj = err / 32;                        // in 1/65536 units of the step
            if (adj > 600) adj = 600;
            if (adj < -600) adj = -600;
            step = (u32) ((s64) step * (65536 + adj) >> 16);
        }
    }
    u32 n = 0;
    u32 pos = sFrac; // position in input frames, 16.16, relative to "previous" frame at -1... see below
    // pos is measured from the previous buffer's last frame (index -1).
    while (n < maxOut) {
        u32 i = pos >> 16;      // 0 = prev, k = in[k-1]
        u32 f = pos & 0xFFFF;
        s32 l0, r0, l1, r1;
        if (i >= frames) break;
        if (i == 0) { l0 = sPrevL; r0 = sPrevR; } else { l0 = in[(i - 1) * 2]; r0 = in[(i - 1) * 2 + 1]; }
        l1 = in[i * 2]; r1 = in[i * 2 + 1];
        out[n * 2] = (s16) (l0 + (((l1 - l0) * (s32) f) >> 16));
        out[n * 2 + 1] = (s16) (r0 + (((r1 - r0) * (s32) f) >> 16));
        n++;
        pos += step;
    }
    sFrac = pos - (frames << 16);
    sPrevL = in[(frames - 1) * 2];
    sPrevR = in[(frames - 1) * 2 + 1];
    return n;
}

static void ai_next(void *buf, u32 size) {
    int idx = -1, i;
    u32 lvl, outBytes;

    if (!sReady || buf == NULL || size < 4) {
        return;
    }
    sLastIn = size;
    gc_aud_in += size; gc_aud_calls++;
    release();
    lvl = IRQ_Disable();
    for (i = 0; i < BUFFER_COUNT; i++) {
        if (sState[i] == 0) {
            idx = i;
            sState[i] = 1;
            break;
        }
    }
    IRQ_Restore(lvl);
    if (idx < 0) {
        gc_aud_drop++;
        // Queue full: drop the input but keep the resampler phase consistent.
        s16 scratch[2];
        (void) scratch;
        sPrevL = ((s16 *) buf)[size / 2 - 2];
        sPrevR = ((s16 *) buf)[size / 2 - 1];
        return;
    }
    outBytes = resample(buf, size / 4, sBuf[idx], BUFFER_BYTES / 4 - 8) * 4;
    // the AI reads whole 32-byte blocks: pad with the last frame
    while (outBytes & 31) {
        sBuf[idx][outBytes / 2] = sBuf[idx][outBytes / 2 - 2];
        sBuf[idx][outBytes / 2 + 1] = sBuf[idx][outBytes / 2 - 1];
        outBytes += 4;
    }
    DCFlushRange(sBuf[idx], outBytes);
    lvl = IRQ_Disable();
    sLen[idx] = outBytes;
    sQueuedBytes += outBytes;
    sQueue[sQWrite] = idx;
    sQWrite = (sQWrite + 1) % BUFFER_COUNT;
    sQCount++;
    IRQ_Restore(lvl);
    feed();
}

static u32 queued(void) {
    // what is still to be heard: the rest of the playing block, the block
    // already handed to the DMA, and the queue
    u32 lvl = IRQ_Disable();
    s32 q = 0, i;
    u32 us = ticks_to_microsecs(gettime() - sPrevStart);
    s32 rem = (s32) sPrevLen - (s32) (((u64) us * GC_AUDIO_RATE / 1000000) * 4);
    if (rem > 0 && sPrev >= 0) q += rem;
    if (sPlaying >= 0) q += sLen[sPlaying];
    for (i = 0; i < sQCount; i++) q += sLen[sQueue[(sQRead + i) % BUFFER_COUNT]];
    IRQ_Restore(lvl);
    return (u32) (((u64) q * GAME_RATE) / GC_AUDIO_RATE) & ~3u;
}

// The N64 reports what is left of the buffer now playing; the game adds one
// buffer ahead of that. Report the queued audio beyond the newest buffer.
u32 osAiGetLength(void) {
    // The N64 register holds what is left of the block playing now; the
    // buffer the game handed over just before this call is queued behind it.
    // Our DMA pipeline always holds one more block than the N64's AI FIFO,
    // so leave that much out too: otherwise the game, aiming to top the
    // register up to one frame, falls ~2% short and the output runs dry.
    // (two blocks, not three: the game then keeps about one more frame of
    // sound queued, so a slow frame no longer empties it)
    u32 q = queued(), ahead = sLastIn * 2;
    return q > ahead ? q - ahead : 0;
}

u32 osAiGetStatus(void) {
    return 0;
}


s32 osAiSetNextBuffer(void *buf, u32 size) {
    if ((u32) buf < 0x02000000) {
        buf = (void *) ((u32) buf | 0x80000000);
    }
    ai_next(buf, size);
    return 0;
}

// Stop the audio DMA before leaving the game (gc_exit_to_loader).
void gc_audio_shutdown(void) {
    AUDIO_StopDMA();
    AUDIO_RegisterDMACallback(NULL);
}
