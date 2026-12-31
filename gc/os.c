/* SPDX-License-Identifier: GPL-3.0-or-later (see LICENSE) */
// libultra OS layer for GoldenEye on GameCube: threads, message queues, events,
// interrupt masking, timers and time, on top of libogc's LWP kernel.
//
// The N64 runs one CPU with priority-preemptive threads; so does the GameCube.
// So every libultra thread is a real LWP thread at a mapped priority, a thread
// blocked on a message queue sleeps on an LWP thread queue, and "interrupts
// off" (osSetIntMask(OS_IM_NONE)) really disables interrupts, which on a
// single CPU makes the region atomic exactly as on the N64.

#include <gccore.h>
#include <ogc/lwp.h>
#include <ogc/lwp_queue.h>
#include <ogc/machine/processor.h>
#include <stdio.h>
#include <stdlib.h>
#include <malloc.h>
#include <string.h>

#include "n64types.h"
#include <tuxedo/thread.h>

// ---------------------------------------------------------------------------
// Threads
// ---------------------------------------------------------------------------

#define MAX_THREADS 16
#define THREAD_STACK (256 * 1024)

typedef struct {
    OSThread *t;
    KThread *kt;
    lwp_t lwp;
    void (*entry)(void *);
    void *arg;
    int pri;
    int started;
    void *stack;
    u32 stack_size;
} GcThread;

static GcThread sThreads[MAX_THREADS];
static int sNumThreads;

static int map_pri(int p) {
    // N64 0..255 (higher runs first) -> LWP 1..120, keeping the order.
    int q = 8 + p / 2;
    if (q > 120) {
        q = 120;
    }
    return q;
}

static GcThread *find_thread(OSThread *t) {
    int i;
    for (i = 0; i < sNumThreads; i++) {
        if (sThreads[i].t == t) {
            return &sThreads[i];
        }
    }
    return NULL;
}

static void *thread_wrapper(void *arg) {
    GcThread *g = arg;
    // The decomp has a few small stack-buffer overruns that were harmless on
    // the N64 (they hit spare stack). libogc keeps the thread object right
    // above the stack, so leave a pad between it and the game's frames.
    volatile u8 pad[4096];
    pad[0] = 0;
    g->kt = KThreadGetSelf();
    g->entry(g->arg);
    SYS_Report("thread %d returned from its entry\n", g->t ? (int) g->t->id : -1);
    pad[1] = pad[0];
    return NULL;
}

void osCreateThread(OSThread *t, OSId id, void (*entry)(void *), void *arg, void *sp, OSPri pri) {
    GcThread *g = find_thread(t);
    (void) sp;
    if (g == NULL) {
        if (sNumThreads == MAX_THREADS) {
            SYS_Report("osCreateThread: too many threads\n");
            return;
        }
        g = &sThreads[sNumThreads++];
        memset(g, 0, sizeof(*g));
    }
    g->t = t;
    g->entry = entry;
    g->arg = arg;
    g->pri = pri;
    t->id = id;
    t->priority = pri;
    t->state = 1; // OS_STATE_STOPPED
}

extern void rmonMain(void *);

void osStartThread(OSThread *t) {
    GcThread *g = find_thread(t);
    if (g == NULL || g->started) {
        return;
    }
    if (g->entry == rmonMain) {
        return; // no debugger monitor on GameCube
    }
#ifdef GC_NOAUDIO
    if (t->id == 4) return;
#endif
    g->started = 1;
    t->state = 2; // OS_STATE_RUNNABLE
    // Measured peaks: the game's main thread ~34 KB (4-player), the others
    // under 9 KB. 256 KB each cost a quarter of the heap that textures need.
    g->stack_size = t->id == 3 ? 128 * 1024 : 32 * 1024;
    g->stack = memalign(32, g->stack_size);
#ifdef GC_DEBUG
    memset(g->stack, 0xA5, g->stack_size);
#endif
    LWP_CreateThread(&g->lwp, thread_wrapper, g, g->stack, g->stack_size, map_pri(g->pri));
    SYS_Report("thread id %d pri %d stack %p-%p lwp %08x entry %p\n", (int) t->id, (int) g->pri, g->stack,
               (u8 *) g->stack + g->stack_size, (unsigned) g->lwp, g->entry);
}

#ifdef GC_DEBUG
// How deep each thread's stack has gone (bytes), from the 0xA5 fill.
void gc_stack_report(void) {
    int i;
    for (i = 0; i < sNumThreads; i++) {
        const u8 *st = sThreads[i].stack;
        u32 k = 0;
        if (st == NULL) continue;
        while (k < sThreads[i].stack_size && st[k] == 0xA5) k++;
        SYS_Report("STACK thread %d used %u of %u\n", sThreads[i].t ? (int) sThreads[i].t->id : -1, (unsigned) (sThreads[i].stack_size - k), (unsigned) sThreads[i].stack_size);
    }
}
#endif

void osStopThread(OSThread *t) {
    GcThread *g = find_thread(t);
    if (g && g->started) {
        LWP_SuspendThread(g->lwp);
    }
}

void osDestroyThread(OSThread *t) {
    osStopThread(t);
}

void osYieldThread(void) {
    LWP_YieldThread();
}

static GcThread *current(void) {
    lwp_t self = LWP_GetSelf();
    int i;
    for (i = 0; i < sNumThreads; i++) {
        if (sThreads[i].started && sThreads[i].lwp == self) {
            return &sThreads[i];
        }
    }
    return NULL;
}

OSPri osGetThreadPri(OSThread *t) {
    GcThread *g = t ? find_thread(t) : current();
    return g ? g->pri : 10;
}

void osSetThreadPri(OSThread *t, OSPri pri) {
    GcThread *g = t ? find_thread(t) : current();
    if (g == NULL) {
        return;
    }
    g->pri = pri;
    if (g->t) {
        g->t->priority = pri;
    }
    if (g->started) {
        LWP_SetThreadPriority(g->lwp, map_pri(pri));
    }
}

OSId osGetThreadId(OSThread *t) {
    GcThread *g = t ? find_thread(t) : current();
    return (g && g->t) ? g->t->id : 0;
}

// ---------------------------------------------------------------------------
// Message queues. The queue's own mtqueue/fullqueue pointers hold our LWP
// thread queues (the game never reads them).
// ---------------------------------------------------------------------------

// Two global wait queues (libogc has only 64 queue slots): a blocked thread
// sleeps until any queue changes and then re-checks its own condition.
static lwpq_t sWaitRecv = LWP_TQUEUE_NULL, sWaitSend = LWP_TQUEUE_NULL;

static void queues_init(void) {
    if (sWaitRecv == LWP_TQUEUE_NULL) {
        LWP_InitQueue(&sWaitRecv);
        LWP_InitQueue(&sWaitSend);
    }
}

#define MQ_EMPTYQ(mq) (sWaitRecv)
#define MQ_FULLQ(mq) (sWaitSend)
#define LWP_ThreadSignal LWP_ThreadBroadcast

void osCreateMesgQueue(OSMesgQueue *mq, OSMesg *msg, s32 count) {
    queues_init();
    mq->mtqueue = NULL;
    mq->fullqueue = NULL;
    mq->validCount = 0;
    mq->first = 0;
    mq->msgCount = count;
    mq->msg = msg;
}

#ifdef GC_DEBUG
extern s32 gamemode;
void gc_gm_check(const char *tag, void *ra) {
    static int rep;
    static s32 last = -1;
    if (!rep && (gamemode < -1 || gamemode > 2)) {
        rep = 1;
        SYS_Report("GM CORRUPT %08x (was %d) seen in %s, caller %p\n", (unsigned) gamemode, (int) last, tag, ra);
    }
    if (!rep) last = gamemode;
}
extern s32 g_ramromPlayBackFlag, g_ramromRecordFlag;
extern void *ptr_active_demofile;
extern char ramrom_data_target[];
extern void *g_ContPlaybackFunc, *g_ContRecordFunc;
extern char __text_start[] __attribute__((weak)), _etext[] __attribute__((weak));
void gc_rr_check(const char *tag, void *ra) {
    static int rep, rep2;
    if (!rep2 && ((g_ContPlaybackFunc && ((u32) g_ContPlaybackFunc < 0x80003000u || (u32) g_ContPlaybackFunc > 0x80180000u))
               || (g_ContRecordFunc && ((u32) g_ContRecordFunc < 0x80003000u || (u32) g_ContRecordFunc > 0x80180000u)))) {
        rep2 = 1;
        SYS_Report("CONTFUNC CORRUPT play %p rec %p seen in %s caller %p\n", g_ContPlaybackFunc, g_ContRecordFunc, tag, ra);
    }
    if (rep) return;
    if ((u32) g_ramromPlayBackFlag > 1 || (u32) g_ramromRecordFlag > 1
        || (ptr_active_demofile != NULL && ((u8 *) ptr_active_demofile < (u8 *) ramrom_data_target || (u8 *) ptr_active_demofile > (u8 *) ramrom_data_target + 0x380))) {
        rep = 1;
        SYS_Report("RR CORRUPT play %08x rec %08x ptr %p seen in %s caller %p\n", (unsigned) g_ramromPlayBackFlag, (unsigned) g_ramromRecordFlag, ptr_active_demofile, tag, ra);
    }
}
#define GMC(t) do { gc_gm_check(t, __builtin_return_address(0)); gc_rr_check(t, __builtin_return_address(0)); } while (0)
#else
#define GMC(t)
#endif
s32 osSendMesg(OSMesgQueue *mq, OSMesg msg, s32 flag) {
    GMC("osSendMesg");
    u32 level = IRQ_Disable();
    while (mq->validCount >= mq->msgCount) {
        if (flag == 0) { // OS_MESG_NOBLOCK
            IRQ_Restore(level);
            return -1;
        }
        LWP_ThreadSleep(MQ_FULLQ(mq));
    }
    mq->msg[(mq->first + mq->validCount) % mq->msgCount] = msg;
    mq->validCount++;
    LWP_ThreadBroadcast(MQ_EMPTYQ(mq));
    IRQ_Restore(level);
    return 0;
}

s32 osJamMesg(OSMesgQueue *mq, OSMesg msg, s32 flag) {
    GMC("osJamMesg");
    u32 level = IRQ_Disable();
    while (mq->validCount >= mq->msgCount) {
        if (flag == 0) {
            IRQ_Restore(level);
            return -1;
        }
        LWP_ThreadSleep(MQ_FULLQ(mq));
    }
    mq->first = (mq->first + mq->msgCount - 1) % mq->msgCount;
    mq->msg[mq->first] = msg;
    mq->validCount++;
    LWP_ThreadBroadcast(MQ_EMPTYQ(mq));
    IRQ_Restore(level);
    return 0;
}

s32 osRecvMesg(OSMesgQueue *mq, OSMesg *msg, s32 flag) {
    GMC("osRecvMesg");
    u32 level = IRQ_Disable();
    while (mq->validCount == 0) {
        if (flag == 0) {
            IRQ_Restore(level);
            return -1;
        }
        LWP_ThreadSleep(MQ_EMPTYQ(mq));
    }
    if (msg != NULL) {
        *msg = mq->msg[mq->first];
    }
    mq->first = (mq->first + 1) % mq->msgCount;
    mq->validCount--;
    LWP_ThreadBroadcast(MQ_FULLQ(mq));
    IRQ_Restore(level);
    return 0;
}

// Interrupt-safe send used by our interrupt handlers (retrace, timers, DMA).
void gc_send_from_irq(OSMesgQueue *mq, OSMesg msg) {
    if (mq == NULL || mq->msgCount == 0) {
        return;
    }
    if (mq->validCount < mq->msgCount) {
        mq->msg[(mq->first + mq->validCount) % mq->msgCount] = msg;
        mq->validCount++;
        LWP_ThreadBroadcast(MQ_EMPTYQ(mq));
    }
}

// ---------------------------------------------------------------------------
// System events
// ---------------------------------------------------------------------------

static struct {
    OSMesgQueue *mq;
    OSMesg msg;
} sEvents[16];

void osSetEventMesg(OSEvent e, OSMesgQueue *mq, OSMesg msg) {
    if (e < 16) {
        sEvents[e].mq = mq;
        sEvents[e].msg = msg;
    }
}

void gc_post_event(int e) {
    if (e >= 0 && e < 16 && sEvents[e].mq != NULL) {
        u32 level = IRQ_Disable();
        gc_send_from_irq(sEvents[e].mq, sEvents[e].msg);
        IRQ_Restore(level);
    }
}

// ---------------------------------------------------------------------------
// Interrupt mask: OS_IM_NONE disables interrupts, anything else restores.
// ---------------------------------------------------------------------------

#define OS_IM_NONE 0x00000001
#define OS_IM_ALL 0x003FFF01

// The mask is global, as on the N64 CPU. Only "everything off" matters here:
// moving into OS_IM_NONE disables interrupts, moving out of it restores them.
static u32 sIrqLevel;
static OSIntMask sMask = OS_IM_ALL;

OSIntMask osSetIntMask(OSIntMask mask) {
    OSIntMask old = sMask;
    if (mask == OS_IM_NONE && old != OS_IM_NONE) {
        sIrqLevel = IRQ_Disable();
        sMask = mask;
    } else if (mask != OS_IM_NONE && old == OS_IM_NONE) {
        sMask = mask;
        IRQ_Restore(sIrqLevel);
    } else {
        sMask = mask;
    }
    return old;
}

OSIntMask osGetIntMask(void) {
    return sMask;
}

s32 __osDisableInt(void) {
    return (s32) IRQ_Disable();
}

void __osRestoreInt(s32 level) {
    IRQ_Restore((u32) level);
}

// ---------------------------------------------------------------------------
// Time. The N64 count register runs at 46.875 MHz, the GameCube timebase at
// 40.5 MHz.
// ---------------------------------------------------------------------------

static u64 tb(void) {
    u32 hi, lo, hi2;
    do {
        __asm__ volatile("mftbu %0; mftb %1; mftbu %2" : "=r"(hi), "=r"(lo), "=r"(hi2));
    } while (hi != hi2);
    return ((u64) hi << 32) | lo;
}

static u64 sTimeBase;

u32 osGetCount(void) {
    return (u32) ((tb() * 125ull) / 108ull);
}

OSTime osGetTime(void) {
    return ((tb() - sTimeBase) * 125ull) / 108ull;
}

void osSetTime(OSTime t) {
    sTimeBase = tb() - (t * 108ull) / 125ull;
}

// ---------------------------------------------------------------------------
// Timers, on libogc alarms (their callbacks run in interrupt context).
// ---------------------------------------------------------------------------

#define MAX_TIMERS 16
static struct {
    OSTimer *t;
    syswd_t alarm;
    int used;
} sTimers[MAX_TIMERS];

static void timer_cb(syswd_t alarm, void *arg) {
    OSTimer *t = arg;
    (void) alarm;
    gc_send_from_irq(t->mq, t->msg);
}

static void count_to_ts(OSTime count, struct timespec *ts) {
    u64 ns = (count * 1000ull) / 46875ull * 1000ull; // count / 46.875 MHz
    if (ns == 0) {
        ns = 1000;
    }
    ts->tv_sec = ns / 1000000000ull;
    ts->tv_nsec = ns % 1000000000ull;
}

int osSetTimer(OSTimer *t, OSTime countdown, OSTime interval, OSMesgQueue *mq, OSMesg msg) {
    struct timespec first, period;
    int i, slot = -1;

    t->mq = mq;
    t->msg = msg;
    t->interval = interval;
    t->value = countdown;
    for (i = 0; i < MAX_TIMERS; i++) {
        if (sTimers[i].used && sTimers[i].t == t) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        for (i = 0; i < MAX_TIMERS; i++) {
            if (!sTimers[i].used) {
                slot = i;
                sTimers[i].used = 1;
                sTimers[i].t = t;
                SYS_CreateAlarm(&sTimers[i].alarm);
                break;
            }
        }
    }
    if (slot < 0) {
        return -1;
    }
    count_to_ts(countdown ? countdown : interval, &first);
    if (interval) {
        count_to_ts(interval, &period);
        SYS_SetPeriodicAlarm(sTimers[slot].alarm, &first, &period, timer_cb, t);
    } else {
        SYS_SetAlarm(sTimers[slot].alarm, &first, timer_cb, t);
    }
    return 0;
}

int osStopTimer(OSTimer *t) {
    int i;
    for (i = 0; i < MAX_TIMERS; i++) {
        if (sTimers[i].used && sTimers[i].t == t) {
            SYS_CancelAlarm(sTimers[i].alarm);
            return 0;
        }
    }
    return -1;
}

// ---------------------------------------------------------------------------
// Misc
// ---------------------------------------------------------------------------

void osInitialize(void) {}
void osWritebackDCache(void *p, s32 n) { (void) p; (void) n; }
void osWritebackDCacheAll(void) {}
void osInvalDCache(void *p, s32 n) { (void) p; (void) n; }
void osInvalICache(void *p, s32 n) { (void) p; (void) n; }
// From 16 MB up a physical address (0x01xxxxxx) would be read by the display
// list code as RSP segment 1 (the font): keep the KSEG0 form for those.
u32 osVirtualToPhysical(void *p) { u32 a = (u32) p & 0x1FFFFFFF; return a >= 0x01000000 ? (a | 0x80000000) : a; }
void *osPhysicalToVirtual(u32 p) { return (void *) (p | 0x80000000); }
u32 __osGetFpcCsr(void) { return 0; }
u32 __osSetFpcCsr(u32 v) { (void) v; return 0; }
u32 __osGetSR(void) { return 0; }
void __osSetSR(u32 v) { (void) v; }
void osMapTLB(s32 a, OSPageMask b, void *c, u32 d, u32 e, s32 f) { (void) a; (void) b; (void) c; (void) d; (void) e; (void) f; }
void osMapTLBRdb(void) {}
void osUnmapTLB(s32 i) { (void) i; }
void osUnmapTLBAll(void) {}
void osSetUpMempakWrite(s32 a, void *b) { (void) a; (void) b; }
void osSyncPrintf(const char *fmt, ...) { (void) fmt; }
void rmonPrintf(const char *fmt, ...) { (void) fmt; }
void rmonMain(void *arg) { (void) arg; }

// Debug: watch our threads' kernel objects for corruption (called at each retrace).
void gc_check_threads(void) {
    static int sReported;
    int i;
    if (sReported) return;
    for (i = 0; i < sNumThreads; i++) {
        KThread *k = sThreads[i].kt;
        u32 w;
        if (!k) continue;
        w = (u32) k->waiters.next;
        if (k->state == KTHR_STATE_WAITING || k->state == KTHR_STATE_WAITING_MUTEX) {
            u32 l = (u32) k->wait.link.next;
            if (l != 0 && (l < 0x80000000 || l >= 0x81800000)) w = l;
        }
        if (w != 0 && (w < 0x80000000 || w >= 0x81800000)) {
            u32 *p = (u32 *) &k->waiters;
            int j;
            sReported = 1;
            SYS_Report("KTHREAD CORRUPT thread id %d kt %p waiters %08x self %08x\n", (int) sThreads[i].t->id, k, w,
                       (unsigned) LWP_GetSelf());
            for (j = -16; j < 16; j += 4) {
                SYS_Report("  %p: %08x %08x %08x %08x\n", p + j, p[j], p[j + 1], p[j + 2], p[j + 3]);
            }
        }
    }
}
