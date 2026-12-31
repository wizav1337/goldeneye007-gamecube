/* SPDX-License-Identifier: GPL-3.0-or-later (see LICENSE) */
// GoldenEye 007 for GameCube: replaces the N64 boot path (boot.s -> init()):
// set up the hardware, then run the game's mainproc() as the N64 main thread.
#include <gccore.h>
#include <stdlib.h>
#include "n64types.h"

extern void mainproc(void *args);
extern OSThread mainThread;
extern void osCreateThread(OSThread *t, OSId id, void (*entry)(void *), void *arg, void *sp, OSPri pri);
extern void osStartThread(OSThread *t);
extern void gc_platform_init(void);

#if 0 /* old disc build */
#include <ogc/dvd.h>
#include <string.h>
#include <malloc.h>
// The disc holds the ROM image after the DOL; gc/mkiso.py writes "GEM0" and
// its offset at 0x418. Read it to its fixed address before anything uses it.
static void load_rom_from_disc(void) {
    static dvdcmdblk cmd;
    static u32 hdr[8] __attribute__((aligned(32)));
    u8 *dst = (u8 *) 0x80BF0000;
    const u32 size = 0xC00000, chunk = 0x40000;
    u32 off, done;
    DVD_Init();
    DVD_Mount();
    if (DVD_ReadPrio(&cmd, hdr, 32, 0x400, 2) < 0 || hdr[6] != 0x47454D30) {
        SYS_Report("GE: ROM image not found on the disc\n");
        return;
    }
    off = hdr[7];
    for (done = 0; done < size; done += chunk) {
        DCInvalidateRange(dst + done, chunk);
        if (DVD_ReadPrio(&cmd, dst + done, chunk, off + done, 2) < 0) {
            SYS_Report("GE: disc read error at %u\n", done);
            return;
        }
    }
    SYS_Report("GE: ROM image read from the disc\n");
}
#endif

int main(void) {
    // The ROM image is loaded low with the DOL (Makefile.gc); the heap runs from
    // the end of .bss to just below what loaders keep at the top of RAM (the
    // disc FST and bi2, which nothing reads after boot).
    {
        u32 hi = 0x817F0000;
        u32 fst = *(volatile u32 *) 0x80000038;
        if (fst >= 0x81700000 && fst < 0x81800000 && fst - 0x2000 < hi) hi = (fst - 0x2000) & ~31u;
        SYS_SetArenaHi((void *) hi);
    }
    gc_platform_init();
    {
        // Memory card check (create the save file, full card, ...) before the game starts
        extern void gc_boot_screen(void *xfb, int width, int height);
        extern void *gc_current_xfb(void);
        extern GXRModeObj *gfx_gx_wm_get_rmode(void);
        GXRModeObj *m = gfx_gx_wm_get_rmode();
#ifdef GC_MEMCARD
        gc_boot_screen(gc_current_xfb(), m->fbWidth, m->xfbHeight);
#else
        // No Memory Card: everything is unlocked from the start and nothing is
        // saved, so the card is never touched (no checks, no waits, no hangs).
        extern void gc_save_disable(void);
        extern void gc_save_start(void);
        (void) m;
        gc_save_disable();
        gc_save_start();
#endif
    }
#ifdef GC_WATCH
    {
        extern unsigned long __stack_chk_guard;
        unsigned int v = ((unsigned int) &__stack_chk_guard & ~7u) | 6; // break on write
        __asm__ volatile("mtspr 1013, %0" : : "r"(v));
    }
#endif
    osCreateThread(&mainThread, 3, mainproc, NULL, NULL, 10);
    osStartThread(&mainThread);
    for (;;) {
        LWP_SuspendThread(LWP_GetSelf());
    }
    return 0;
}
