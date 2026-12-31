/* SPDX-License-Identifier: GPL-3.0-or-later (see LICENSE) */
#include <malloc.h>
// GameCube hardware layer for GoldenEye: cartridge (PI), video (VI), the RSP
// tasks (graphics and audio, run in software), controllers, EEPROM saves and
// rumble.

#include <gccore.h>
#include <stdio.h>
#include <string.h>

#include "n64types.h"

// ---------------------------------------------------------------------------
// Boot globals (normally set by the IPL3 boot code)
// ---------------------------------------------------------------------------

u32 osTvType = 1; // NTSC
u32 osRomType = 0;
u32 osRomBase = 0xB0000000;
u32 osResetType = 0;
u32 osCicId = 6102;
u32 osVersion = 0;
u32 osMemSize = 4 * 1024 * 1024;
u8 osAppNMIBuffer[64];
u64 osClockRate = 62500000;

// ---------------------------------------------------------------------------
// Cartridge: the ROM image linked at the top of RAM (gc/rom.S)
// ---------------------------------------------------------------------------

extern u8 gc_rom[], gc_rom_end[];

static u8 *rom_ptr(u32 devAddr, u32 size) {
    u32 off = devAddr >= 0x10000000 ? devAddr - 0x10000000 : devAddr;
    off &= 0x0FFFFFFF;
    if (off + size > (u32) (gc_rom_end - gc_rom)) {
        return NULL;
    }
    return gc_rom + off;
}

static void *k0(void *p) {
    u32 a = (u32) p;
    if (a < 0x02000000) {
        a |= 0x80000000;
    } else if ((a & 0xE0000000) == 0xA0000000) {
        a = (a & 0x1FFFFFFF) | 0x80000000;
    }
    return (void *) a;
}

#ifdef GC_TRACE
struct { u32 dev, dst, size; } gc_pitrace[16];
int gc_pitrace_n;
#endif
static void pi_copy(u32 devAddr, void *dst, u32 size, int write) {
    u8 *src = rom_ptr(devAddr, size);
    dst = k0(dst);
#ifdef GC_TRACE
    gc_pitrace[gc_pitrace_n & 15].dev = devAddr;
    gc_pitrace[gc_pitrace_n & 15].dst = (u32) dst;
    gc_pitrace[gc_pitrace_n & 15].size = size;
    gc_pitrace_n++;
    if ((u32) dst < 0x801a0000 && (u32) dst + size > 0x80180000) SYS_Report("PI WRITE INTO LOW DATA dst %p size %u dev %08x\n", dst, size, devAddr);
#endif
#ifdef GC_DEBUG
    if ((u32) dst < 0x80003100u) {
        static int r;
        if (r++ < 8) SYS_Report("PI WRITE TO LOW MEMORY dst %p size %u dev %08x from %p\n", dst, size, devAddr, __builtin_return_address(1));
    }
#endif
    if (src == NULL) {
        SYS_Report("PI: bad ROM read 0x%08x (%u bytes)\n", devAddr, size);
        memset(dst, 0, size);
        return;
    }
    if (!write) {
        memcpy(dst, src, size);
    }
}

s32 osPiStartDma(OSIoMesg *mb, s32 pri, s32 direction, u32 devAddr, void *vAddr, u32 nbytes, OSMesgQueue *mq) {
#ifdef GC_DEBUG
    { extern void gc_gm_check(const char *, void *); gc_gm_check("osPiStartDma-in", __builtin_return_address(0)); }
#endif
    (void) pri;
    mb->devAddr = devAddr;
    mb->dramAddr = vAddr;
    mb->size = nbytes;
    pi_copy(devAddr, vAddr, nbytes, direction == 1);
    if (mq != NULL) {
        u32 level = IRQ_Disable();
        gc_send_from_irq(mq, (OSMesg) mb);
        IRQ_Restore(level);
    }
    return 0;
}

s32 osEPiStartDma(void *handle, OSIoMesg *mb, s32 direction) {
    (void) handle;
    pi_copy(mb->devAddr, mb->dramAddr, mb->size, direction == 1);
    if (mb->hdr.retQueue != NULL) {
        u32 level = IRQ_Disable();
        gc_send_from_irq(mb->hdr.retQueue, (OSMesg) mb);
        IRQ_Restore(level);
    }
    return 0;
}

s32 osPiRawStartDma(s32 direction, u32 devAddr, void *vAddr, u32 nbytes) {
    pi_copy(devAddr, vAddr, nbytes, direction == 1);
    return 0;
}

s32 osPiReadIo(u32 devAddr, u32 *data) {
    u8 *p = rom_ptr(devAddr & ~3u, 4);
    *data = p ? *(u32 *) p : 0;
    return 0;
}

s32 osPiRawReadIo(u32 devAddr, u32 *data) {
    return osPiReadIo(devAddr, data);
}

u32 osPiGetStatus(void) {
    return 0;
}

void osCreatePiManager(OSPri pri, OSMesgQueue *cmdQ, OSMesg *cmdBuf, s32 cmdMsgCnt) {
    (void) pri;
    (void) cmdQ;
    (void) cmdBuf;
    (void) cmdMsgCnt;
}

// ---------------------------------------------------------------------------
// Video
// ---------------------------------------------------------------------------

extern void gc_present(void);

static OSMesgQueue *sViMq;
static OSMesg sViMsg;
static u32 sViRetraces = 1, sViCount;
static void *volatile sCurFb, *volatile sNextFb;
static volatile int sSwapPending;

// Called from the post-retrace interrupt (gc/fast3d/gfx_gx_wm.c).
extern void gc_check_threads(void);
volatile unsigned int *gc_watch_addr; unsigned int gc_watch_val;
unsigned int gc_watch_len, gc_watch_sum; int gc_watch_done2;
static unsigned int gc_watch_region_sum(void) { unsigned int k = 0, i; volatile unsigned int *p = gc_watch_addr; for (i = 0; i < gc_watch_len / 4; i++) k = (k ^ p[i]) * 16777619u; return k; }
void gc_watch_region(void *a, unsigned int len) { gc_watch_addr = (volatile unsigned int *) a; gc_watch_len = len; gc_watch_sum = gc_watch_region_sum(); gc_watch_val = *gc_watch_addr; gc_watch_done2 = 0; }
void gc_watch_check(const char *tag) { static int done; if (gc_watch_len) { if (!gc_watch_done2 && gc_watch_region_sum() != gc_watch_sum) { extern int get_currentmenu(void); gc_watch_done2 = 1; SYS_Report("WATCHR %s menu %d\n", tag, get_currentmenu()); } return; } if (gc_watch_addr && !done && *gc_watch_addr != gc_watch_val) { done = 1; SYS_Report("WATCH %s %08x -> %08x\n", tag, gc_watch_val, *gc_watch_addr); } }
int gc_dbg_room_hit, gc_dbg_room_miss, gc_dbg_vis_calls, gc_dbg_cur_room, gc_dbg_lvr, gc_dbg_pc, gc_bc, gc_dbg_rt, gc_dbg_pend, gc_dbg_done, gc_dbg_lvcalls, gc_dbg_lvstage;
static int sDbgGfx, sDbgSwap, sDbgAud, sDbgVi;
unsigned int gc_vi_count(void) { return sDbgVi; }
void gc_vi_retrace(void) {
#if defined(GC_HB) && !defined(GC_DEBUG)
    { static int n; extern int gc_bc; extern s32 g_GlobalTimer; if (++n % 60 == 0) { extern u32 gc_aud_drop, gc_aud_under, gc_aud_in, gc_aud_calls; extern u32 osAiGetLength(void); SYS_Report("HB2 bc %d timer %d gfx %d swap %d aud %d | in %u calls %u drop %u under %u len %u\n", gc_bc, g_GlobalTimer, sDbgGfx, sDbgSwap, sDbgAud, gc_aud_in, gc_aud_calls, gc_aud_drop, gc_aud_under, osAiGetLength()); } }
#endif
#ifdef GC_DEBUG
    gc_check_threads();
#endif
#ifdef GC_DEBUG
#ifdef GC_TEXLOG
    { extern int gc_tex_log; extern int g_StageNum; static int armed2, wait; if (!armed2 && g_StageNum != 90 && g_StageNum > 0 && ++wait > 1) { armed2 = 1; gc_tex_log = 3000; } }
#endif
    { extern int gc_tex_log; { extern int g_StageNum; static int armed; if (!armed && g_StageNum != 90 && g_StageNum > 0 && sDbgVi > 4800) { extern int gc_vtx_log; armed = 1; gc_vtx_log = 60; } } }
    { extern void gc_rr_check(const char *, void *); gc_rr_check("vi", 0); }
    {
        static u32 sum0; static int rep;
        u32 sum = 0, *v = (u32 *) 0x80000500; int k;
        for (k = 0; k < 0x40; k++) sum = sum * 31 + v[k];
        if (sDbgVi == 10) sum0 = sum;
        else if (sDbgVi > 10 && sum != sum0 && !rep) { rep = 1; SYS_Report("EXCEPTION VECTORS CHANGED at vi %d: %08x %08x %08x %08x\n", sDbgVi, v[0], v[1], v[2], v[3]); }
    }
    { extern s32 gamemode; static int rep; if (!rep && (gamemode < -1 || gamemode > 2)) { extern s32 current_menu; rep = 1; SYS_Report("GAMEMODE CORRUPT %08x at vi %d menu %d\n", (unsigned) gamemode, sDbgVi, current_menu); } }
    { extern int gc_cc_hist_on; static int t; if (gc_cc_hist_on == 1 && ++t == 2) gc_cc_hist_on = 2; }
    { extern volatile unsigned int *gc_watch_addr; extern unsigned int gc_watch_val; static int done; if (!gc_watch_len && gc_watch_addr && !done && *gc_watch_addr != gc_watch_val) { extern int gunbarrelTimer; extern int get_currentmenu(void); done = 1; SYS_Report("WATCHVI %p %08x -> %08x bc %d menu %d timer %d\n", gc_watch_addr, gc_watch_val, *gc_watch_addr, gc_bc, get_currentmenu(), gunbarrelTimer); } }
    { extern volatile int gc_bot_phase; static int last, same; extern int gc_bc; if (sDbgVi % 60 == 0) { SYS_Report("HB bc %d bot %d\n", gc_bc, gc_bot_phase); } }
    if (++sDbgVi % 120 == 0) { extern int gc_dbg_tris, gc_dbg_rects, gc_dbg_cmds, gc_dbg_unk, gc_dbg_cull; extern float gc_dbg_v[8], gc_dbg_vp[4]; { extern int g_StageNum, maybe_is_in_menu, g_BgNumberOfRoomsDrawn, num_visible_rooms_in_cur_global_vis_packet; extern float gc_dbg_wmin, gc_dbg_wmax; SYS_Report("stage %d inmenu %d w %f..%f rooms hit %d miss %d drawn %d vis %d viscalls %d room %d lvr %d pc %d bc %d rt %d pend %d done %d lvcalls %d lvstage %d\n", g_StageNum, maybe_is_in_menu, gc_dbg_wmin, gc_dbg_wmax, gc_dbg_room_hit, gc_dbg_room_miss, g_BgNumberOfRoomsDrawn, num_visible_rooms_in_cur_global_vis_packet, gc_dbg_vis_calls, gc_dbg_cur_room, gc_dbg_lvr, gc_dbg_pc, gc_bc, gc_dbg_rt, gc_dbg_pend, gc_dbg_done, gc_dbg_lvcalls, gc_dbg_lvstage); gc_dbg_wmin = 1e30f; gc_dbg_wmax = -1e30f; } { extern float gc_dbg_sc[4]; SYS_Report("sc %f %f %f %f w %u\n", gc_dbg_sc[0], gc_dbg_sc[1], gc_dbg_sc[2], gc_dbg_sc[3], 0); } { extern int gc_dbg_drawn; extern float gc_dbg_p[6]; SYS_Report("vp %f %f %f %f drawn %d persp %f %f %f %f gm %08x oml %08x\n", gc_dbg_vp[0], gc_dbg_vp[1], gc_dbg_vp[2], gc_dbg_vp[3], gc_dbg_drawn, gc_dbg_p[0], gc_dbg_p[1], gc_dbg_p[2], gc_dbg_p[3], (unsigned) gc_dbg_p[4], (unsigned) gc_dbg_p[5]); } SYS_Report("rej %d cull %d v %f %f %f %f c %f a %f gm %08x cc %08x\n", gc_dbg_unk, gc_dbg_cull, gc_dbg_v[0], gc_dbg_v[1], gc_dbg_v[2], gc_dbg_v[3], gc_dbg_v[4], gc_dbg_v[5], (unsigned) gc_dbg_v[6], (unsigned) gc_dbg_v[7]); SYS_Report("vi %d gfx %d swap %d aud %d cmds %d tris %d rects %d\n", sDbgVi, sDbgGfx, sDbgSwap, sDbgAud, gc_dbg_cmds, gc_dbg_tris, gc_dbg_rects);  { extern OSMesgQueue gfxFrameMsgQ; { extern int gc_vis_add[4]; extern struct player *g_CurrentPlayer; { extern int gc_dbg_fog[2]; extern float gc_dbg_fogz[2]; SYS_Report("FOG mul %d off %d zw %f..%f\n", gc_dbg_fog[0], gc_dbg_fog[1], gc_dbg_fogz[0], gc_dbg_fogz[1]); gc_dbg_fogz[0] = 1e9f; gc_dbg_fogz[1] = -1e9f; } SYS_Report("VISADD %d %d %d %d\n", gc_vis_add[0], gc_vis_add[1], gc_vis_add[2], gc_vis_add[3]); } SYS_Report("GFXQ valid %d count %d first %d\n", gfxFrameMsgQ.validCount, gfxFrameMsgQ.msgCount, gfxFrameMsgQ.first); { extern void gc_sched_report(void); gc_sched_report(); } } }
#endif
#ifdef GC_TRACE
    {
        extern unsigned long __stack_chk_guard;
        static int reported;
        if (!reported && __stack_chk_guard != 0x2A5F1D3C) {
            int i;
            reported = 1;
            SYS_Report("GUARD CHANGED to %08x\n", (unsigned) __stack_chk_guard);
            for (i = 0; i < 16; i++) {
                int k = (gc_pitrace_n - 16 + i) & 15;
                SYS_Report("  pi dev %08x dst %08x size %u\n", gc_pitrace[k].dev, gc_pitrace[k].dst, gc_pitrace[k].size);
            }
        }
    }
#endif
    if (sSwapPending) {
        sCurFb = sNextFb;
        sSwapPending = 0;
    }
    if (sViMq != NULL && ++sViCount >= sViRetraces) {
        sViCount = 0;
        gc_send_from_irq(sViMq, sViMsg);
    }
}

void osCreateViManager(OSPri pri) {
    (void) pri;
}

void osViSetEvent(OSMesgQueue *mq, OSMesg msg, u32 retraceCount) {
    sViMq = mq;
    sViMsg = msg;
    sViRetraces = retraceCount ? retraceCount : 1;
}

void osViSwapBuffer(void *fb) {
    sDbgSwap++;
    gc_present();
    sNextFb = fb;
    sSwapPending = 1;
}

void *osViGetCurrentFramebuffer(void) {
    return sCurFb;
}

void *osViGetNextFramebuffer(void) {
    return sNextFb;
}

void osViSetMode(void *mode) { (void) mode; }
void osViBlack(u8 black) { (void) black; }
void osViSetSpecialFeatures(u32 f) { (void) f; }
void osViSetXScale(float s) { (void) s; }
void osViSetYScale(float s) { (void) s; }
void osViRepeatLine(u8 on) { (void) on; }
u32 osViGetCurrentLine(void) { return 0; }
u32 osViGetStatus(void) { return 0; }

// ---------------------------------------------------------------------------
// RSP tasks: graphics through Fast3D -> GX, audio through the HLE mixer
// ---------------------------------------------------------------------------

extern void gfx_run(void *commands);
extern void pc_audio_hle_run(void *cmdList, s32 cmdLen, void *outBuf, s32 frameSamples);

void osSpTaskLoad(OSTask *t) { (void) t; }

void osSpTaskStartGo(OSTask *t) {
    if (t->t.type == M_GFXTASK) {
        sDbgGfx++;
#ifdef GC_DEBUG
        {
            extern u64 gc_ticks(void);
            extern u32 gc_ticks_us(u64, u64);
            extern u64 gc_ticks(void);
            static u32 acc, n, mx;
            u64 t0 = gc_ticks();
            gfx_run(k0(t->t.data_ptr));
            {
                u32 us = gc_ticks_us(t0, gc_ticks());
                acc += us; n++; if (us > mx) mx = us;
                if (n == 120) { extern uint64_t gc_import_ticks; extern uint32_t gc_import_count, gc_import_upload; { extern uint64_t gc_vtx_ticks, gc_flush_ticks; extern uint32_t gc_tm_fast, gc_tm_slow; { extern uint64_t gc_decode_ticks, gc_decode_slow_ticks; uint32_t f = gc_tm_fast ? gc_tm_fast : 1, sl = gc_tm_slow ? gc_tm_slow : 1;
  SYS_Report("TMPATH fast %u slow %u decode %u us/frame: fast %u ns/call slow %u ns/call\n", gc_tm_fast / n, gc_tm_slow / n, gc_ticks_us(0, gc_decode_ticks) / n,
    gc_ticks_us(0, (gc_decode_ticks - gc_decode_slow_ticks) * 1000 / f), gc_ticks_us(0, gc_decode_slow_ticks * 1000 / sl)); gc_decode_ticks = gc_decode_slow_ticks = 0; } gc_tm_fast = gc_tm_slow = 0; { extern uint64_t gc_tri_ticks; { extern uint32_t gc_dl_aborts; if (gc_dl_aborts) SYS_Report("DLGUARD aborted %u broken lists\n", gc_dl_aborts); } SYS_Report("PERF gfx_run avg %u us max %u us, import %u us/frame (%u calls, %u uploads) vtx %u tri %u flush %u\n", acc / n, mx, gc_ticks_us(0, gc_import_ticks) / n, gc_import_count / n, gc_import_upload / n, gc_ticks_us(0, gc_vtx_ticks) / n, gc_ticks_us(0, gc_tri_ticks) / n, gc_ticks_us(0, gc_flush_ticks) / n); gc_vtx_ticks = gc_flush_ticks = 0; gc_tri_ticks = 0; } } gc_import_ticks = 0; gc_import_count = gc_import_upload = 0; acc = n = mx = 0; { extern void gc_stack_report(void); static int sr; if (++sr % 5 == 0) gc_stack_report(); } { struct mallinfo mi = mallinfo(); SYS_Report("MEM heap %u used %u free %u arena1 %u\n", mi.arena, mi.uordblks, mi.fordblks, (u32) SYS_GetArena1Hi() - (u32) SYS_GetArena1Lo()); } }
            }
        }
#else
        gfx_run(k0(t->t.data_ptr));
#endif

        gc_post_event(OS_EVENT_SP);
        gc_post_event(OS_EVENT_DP);
    } else if (t->t.type == M_AUDTASK) {
        sDbgAud++;
        pc_audio_hle_run(k0(t->t.data_ptr), t->t.data_size / 8, NULL, 0);
        gc_post_event(OS_EVENT_SP);
    } else {
        gc_post_event(OS_EVENT_SP);
    }
}

void osSpTaskYield(void) {}
u32 osSpTaskYielded(OSTask *t) { (void) t; return 0; }
void osDpSetStatus(u32 s) { (void) s; }
s32 osDpSetNextBuffer(void *buf, u64 size) { (void) buf; (void) size; return 0; }
void osDpGetCounters(u32 *c) { c[0] = c[1] = c[2] = c[3] = 0; }
u32 osDpGetStatus(void) { return 0; }

// ---------------------------------------------------------------------------
// Controllers
// ---------------------------------------------------------------------------

#define BTN_A 0x8000
#define BTN_B 0x4000
#define BTN_Z 0x2000
#define BTN_START 0x1000
#define BTN_UP 0x0800
#define BTN_DOWN 0x0400
#define BTN_LEFT 0x0200
#define BTN_RIGHT 0x0100
#define BTN_L 0x0020
#define BTN_R 0x0010
#define BTN_CUP 0x0008
#define BTN_CDOWN 0x0004
#define BTN_CLEFT 0x0002
#define BTN_CRIGHT 0x0001

static OSContPad sPads[4];
static u32 sPadMask;
static int sPadInit;

static s8 stick(int v) {
    v = (v * 80) / 100;
    if (v > 80) v = 80;
    if (v < -80) v = -80;
    return (s8) v;
}

// Swiss / cubiboot style exit: A + Z + Start held on any controller, or the
// console's Reset button, leaves the game. With Swiss's reload stub in memory
// (Swiss puts it at 0x80001800, tagged "STUBHAXX") we return straight to
// Swiss; otherwise a full hardware reset lets the console's boot chain
// (cubiboot, PicoBoot, a modchip running Swiss) start again.
void gc_exit_to_loader(void) {
    extern void gc_audio_shutdown(void);
    gc_audio_shutdown();
    VIDEO_SetBlack(TRUE);
    VIDEO_Flush();
    VIDEO_WaitVSync();
    VIDEO_WaitVSync();
    if (*(volatile u32 *) 0x80001804 == 0x53545542 && *(volatile u32 *) 0x80001808 == 0x48415858) { // "STUBHAXX"
        u32 level = IRQ_Disable();
        (void) level;
        ((void (*)(void)) 0x80001800)();
    }
    // No Swiss stub: a full hardware reset, the same as pressing Reset, so the
    // console boots through its whole chain again (PicoBoot / cubiboot / a Swiss
    // modchip). The "hot" reset used before started the GameCube's own menu.
    {
        u32 level = IRQ_Disable();
        (void) level;
        *(volatile u32 *) 0xCC003024 = 0;
    }
    for (;;) {}
}

static void check_exit_combo(void) {
    static int sHeld;
    int i, want = 0;
    for (i = 0; i < 4; i++) {
        u16 b = PAD_ButtonsHeld(i);
        if ((b & (PAD_BUTTON_A | PAD_TRIGGER_Z | PAD_BUTTON_START)) == (PAD_BUTTON_A | PAD_TRIGGER_Z | PAD_BUTTON_START)) want = 1;
    }
    if (SYS_ResetButtonDown()) want = 1;
    {
        // Z + D-pad Up on controller 1 toggles the edge smoothing
        extern int gc_smooth_enabled;
        static int sTog;
        u16 b = PAD_ButtonsHeld(0);
        int on = (b & (PAD_TRIGGER_Z | PAD_BUTTON_UP)) == (PAD_TRIGGER_Z | PAD_BUTTON_UP);
        if (on && !sTog) gc_smooth_enabled ^= 1;
        sTog = on;
    }
    {
        // Z + D-pad Down on controller 1 switches rumble on or off
        extern int gc_rumble_enabled;
        static int sTogR;
        u16 b = PAD_ButtonsHeld(0);
        int on = (b & (PAD_TRIGGER_Z | PAD_BUTTON_DOWN)) == (PAD_TRIGGER_Z | PAD_BUTTON_DOWN);
        if (on && !sTogR) {
            gc_rumble_enabled ^= 1;
            if (!gc_rumble_enabled) {
                int k;
                for (k = 0; k < 4; k++) PAD_ControlMotor(k, PAD_MOTOR_STOP_HARD);
            }
        }
        sTogR = on;
    }
    // a few polls in a row, so a stray press while switching grips does not quit
    sHeld = want ? sHeld + 1 : 0;
    if (sHeld >= 3) gc_exit_to_loader();
}

static void read_pads(void) {
    int i;
    if (!sPadInit) {
        PAD_Init();
        sPadInit = 1;
    }
    {
        // PAD_ScanPads only reports pads that answered this poll; a pad can
        // miss a poll now and then, so keep a port "connected" until it has
        // been silent for about half a second.
        static u8 sSilent[4];
        u32 now = PAD_ScanPads() & 0xF;
        int p;
        for (p = 0; p < 4; p++) {
            if (now & (1u << p)) {
                sSilent[p] = 0;
                sPadMask |= 1u << p;
            } else if (sSilent[p] < 30) {
                sSilent[p]++;
            } else {
                sPadMask &= ~(1u << p);
            }
        }
    }
    check_exit_combo();
    for (i = 0; i < 4; i++) {
        u16 b = PAD_ButtonsHeld(i);
        u16 out = 0;
        int cx = PAD_SubStickX(i), cy = PAD_SubStickY(i);
        if (!((sPadMask >> i) & 1)) {
            memset(&sPads[i], 0, sizeof(sPads[i]));
            sPads[i].errnum = 0x8; // CONT_NO_RESPONSE_ERROR
            continue;
        }
        if (b & PAD_BUTTON_A) out |= BTN_A;
        if (b & PAD_BUTTON_B) out |= BTN_B;
        if ((b & PAD_TRIGGER_R) || PAD_TriggerR(i) > 100) out |= BTN_Z; // fire
        if ((b & PAD_TRIGGER_L) || PAD_TriggerL(i) > 100) out |= BTN_R; // aim
        if (b & PAD_TRIGGER_Z) out |= BTN_L;
        if (b & PAD_BUTTON_START) out |= BTN_START;
        if (b & PAD_BUTTON_UP) out |= BTN_UP;
        if (b & PAD_BUTTON_DOWN) out |= BTN_DOWN;
        if (b & PAD_BUTTON_LEFT) out |= BTN_LEFT;
        if (b & PAD_BUTTON_RIGHT) out |= BTN_RIGHT;
        if (b & PAD_BUTTON_X) out |= BTN_CRIGHT;
        if (b & PAD_BUTTON_Y) out |= BTN_CLEFT;
        if (cy > 40) out |= BTN_CUP;
        if (cy < -40) out |= BTN_CDOWN;
        if (cx < -40) out |= BTN_CLEFT;
        if (cx > 40) out |= BTN_CRIGHT;
        sPads[i].button = out;
        sPads[i].stick_x = stick(PAD_StickX(i));
        sPads[i].stick_y = stick(PAD_StickY(i));
        sPads[i].errnum = 0;
    }
}

// Bots plug in here: they overwrite the pads of the slots they play.
void (*gc_pad_hook)(OSContPad *pads) = NULL;

// Bots (gcgame/gebots.c) play the ports that have no real controller.
extern int gc_bots_enabled;
extern void gc_bots_pad_hook(OSContPad *pads, u32 botmask);
// How many of the players are human (set on the multiplayer options screen,
// 1 by default). Humans are players 1..N, bots take the slots after them,
// whatever controllers are plugged in.
#ifndef GC_TEST_HUMANS
#define GC_TEST_HUMANS 1
#endif
int gc_humans = GC_TEST_HUMANS;
static u32 bot_mask(void) {
    int h = gc_humans < 1 ? 1 : gc_humans > 4 ? 4 : gc_humans;
    return gc_bots_enabled ? (0xEu & ~((1u << h) - 1)) : 0; // ports 2-4 only
}
// Controllers plugged in (port 1 always counts): the most humans there can be.
int gc_pads_connected(void) {
    u32 m = sPadMask | 1;
    int n = 0;
    while (m) { n += m & 1; m >>= 1; }
    return n;
}
// A port played by a bot: menus that wait for every player to confirm
// (handicap, ...) must not wait for it.
int gc_slot_is_bot(int port) {
    return (bot_mask() >> port) & 1;
}
static u32 present_mask(void) {
    return (sPadMask | 1) | bot_mask();
}
u32 gc_pad_raw_held(int port) {
    return ((sPadMask >> port) & 1) ? PAD_ButtonsHeld(port) : 0;
}

s32 osContInit(OSMesgQueue *mq, u8 *bitpattern, OSContStatus *status) {
    int i;
    (void) mq;
    read_pads();
    *bitpattern = (u8) present_mask();
    for (i = 0; i < 4; i++) {
        int on = (present_mask() >> i) & 1;
        status[i].type = on ? 0x0005 : 0; // CONT_TYPE_NORMAL
        status[i].status = on ? 0x01 : 0; // CONT_CARD_ON (a pak is "present" for rumble)
        status[i].errnum = on ? 0 : 0x8;
    }
    return 0;
}

s32 osContStartQuery(OSMesgQueue *mq) {
    (void) mq;
    gc_post_event(OS_EVENT_SI);
    return 0;
}

void osContGetQuery(OSContStatus *status) {
    int i;
    read_pads();
    for (i = 0; i < 4; i++) {
        int on = (present_mask() >> i) & 1;
        status[i].type = on ? 0x0005 : 0;
        status[i].status = on ? 0x01 : 0;
        status[i].errnum = on ? 0 : 0x8;
    }
}

s32 osContStartReadData(OSMesgQueue *mq) {
    (void) mq;
    read_pads();
    if (bot_mask()) {
        gc_bots_pad_hook(sPads, bot_mask());
    }
#ifdef GC_DEBUG
    { static int n; extern s8 joyGetControllerCount(void); extern u8 g_ConnectedControllers;
      if ((n++ % 300) == 5) SYS_Report("CONT count %d mask %02x pad %x bots %x\n", joyGetControllerCount(), g_ConnectedControllers, sPadMask, bot_mask()); }
#endif
    if (gc_pad_hook) {
        gc_pad_hook(sPads);
    }
    gc_post_event(OS_EVENT_SI);
    return 0;
}

void osContGetReadData(OSContPad *pads) {
    memcpy(pads, sPads, sizeof(sPads));
}

s32 osContReset(OSMesgQueue *mq, OSContStatus *status) {
    return osContInit(mq, (u8[1]){ 0 }, status);
}

s32 osContSetCh(u8 ch) { (void) ch; return 0; }

// ---------------------------------------------------------------------------
// EEPROM: gc/gc_save.c (memory card)
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// Paks: no Controller Pak; every GameCube controller has a rumble motor
// ---------------------------------------------------------------------------

typedef struct {
    int status;
    void *queue;
    int channel;
} PfsHead;

s32 osPfsIsPlug(OSMesgQueue *mq, u8 *pattern) {
    (void) mq;
    *pattern = (u8) (sPadMask | 1);
    return 0;
}

s32 osPfsInit(OSMesgQueue *mq, void *pfs, s32 channel) {
    (void) mq;
    ((PfsHead *) pfs)->channel = channel;
    return 10; // PFS_ERR_ID_FATAL: not a Controller Pak (so: rumble)
}

s32 osMotorInit(OSMesgQueue *mq, void *pfs, s32 channel) {
    (void) mq;
    ((PfsHead *) pfs)->channel = channel;
    return ((sPadMask >> channel) & 1) ? 0 : 1;
}

// Rumble on/off: L on the multiplayer options screen, or Z + D-pad Down in
// game (controller 1). Applies to every player and to single player.
int gc_rumble_enabled = 1;

s32 osMotorStart(void *pfs) {
    int ch = ((PfsHead *) pfs)->channel;
    // a bot's port has no controller in it, and rumble can be switched off
    PAD_ControlMotor(ch, (gc_rumble_enabled && !gc_slot_is_bot(ch)) ? PAD_MOTOR_RUMBLE : PAD_MOTOR_STOP);
    return 0;
}

s32 osMotorStop(void *pfs) {
    PAD_ControlMotor(((PfsHead *) pfs)->channel, PAD_MOTOR_STOP);
    return 0;
}

// ---------------------------------------------------------------------------
// Startup
// ---------------------------------------------------------------------------

extern struct GfxWindowManagerAPI gfx_gx_wm_api;
extern struct GfxRenderingAPI gfx_gx_api;
extern void gfx_init(struct GfxWindowManagerAPI *wapi, struct GfxRenderingAPI *rapi, const char *game_name, int fs);

void gc_rom_check(int tag);
void gc_platform_init(void) {
    gfx_init(&gfx_gx_wm_api, &gfx_gx_api, "GoldenEye 007", 0);
    read_pads();
    SYS_Report("GE: ROM %u bytes at %p\n", (u32) (gc_rom_end - gc_rom), gc_rom);
#ifdef GC_DEBUG
    gc_rom_check(0);
#endif
}

#ifdef GC_DEBUG
// Debug: per-megabyte ROM checksums, to catch anything writing over the ROM image.
static u32 sRomSum[16];
static u32 rom_sum(int mb) {
    const u32 *p = (const u32 *) (gc_rom + (mb << 20));
    u32 h = 2166136261u;
    int i;
    for (i = 0; i < (1 << 18); i++) h = (h ^ p[i]) * 16777619u;
    return h;
}
void gc_rom_check(int tag) {
    int mb, n = (gc_rom_end - gc_rom) >> 20;
    for (mb = 0; mb < n && mb < 16; mb++) {
        u32 h = rom_sum(mb);
        if (tag == 0) sRomSum[mb] = h;
        else if (h != sRomSum[mb]) SYS_Report("ROMCHECK %d: MB %d changed\n", tag, mb);
    }
    if (tag) SYS_Report("ROMCHECK %d done\n", tag);
}
#endif


// Timebase (bus clock / 4 = 40.5 MHz) for debug timing
u64 gc_ticks(void) {
    u32 hi, lo, hi2;
    do {
        __asm__ volatile("mftbu %0" : "=r"(hi));
        __asm__ volatile("mftb %0" : "=r"(lo));
        __asm__ volatile("mftbu %0" : "=r"(hi2));
    } while (hi != hi2);
    return ((u64) hi << 32) | lo;
}

u32 gc_ticks_us(u64 a, u64 b) {
    return (u32) (((b - a) * 2) / 81); // 40.5 ticks per us
}
