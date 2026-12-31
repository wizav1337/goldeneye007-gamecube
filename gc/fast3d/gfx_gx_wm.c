/* SPDX-License-Identifier: GPL-3.0-or-later (see LICENSE) */
#ifdef TARGET_GX

#include <stdlib.h>
#include <string.h>

#include "macros.h" // for UNUSED

#include "gfx_gx_wm.h"


static GXRModeObj *rmode;
static void *framebuffer[2];
static bool fb;
static volatile uint32_t retrace_count;

extern void gc_vi_retrace(void);

static void on_retrace(UNUSED u32 count)
{
    retrace_count++;
    gc_vi_retrace();
}

static void gfx_gx_wm_init(UNUSED const char *game_name, UNUSED bool start_in_fullscreen)
{
    VIDEO_Init();
    VIDEO_SetBlack(true);

#ifdef __gamecube__
    // NTSC-U at 60 Hz: 480p whenever the console reports a cable or adapter that
    // can carry progressive scan, 480i otherwise.
    {
        static GXRModeObj mode;
        int prog = VIDEO_HaveComponentCable();
        // A PAL console gets PAL60 (EURGB60): the same 60 Hz timing as NTSC,
        // so the game, music and voices run at the right speed, in a signal
        // PAL TVs take. (A 50 Hz picture would need the whole game slowed
        // to 50 frames, as the N64 PAL release did.)
        int tv = VIDEO_GetCurrentTvMode();
        int pal = (tv == VI_PAL || tv == VI_EURGB60);
#ifdef GC_TEST_PAL
        pal = 1; // test only: act as a PAL console
#endif
        if (prog) {
            mode = pal ? TVEurgb60Hz480Prog : TVNtsc480Prog;
        } else {
            mode = pal ? TVEurgb60Hz480IntDf : TVNtsc480IntDf;
        }
        {
            // A very light vertical filter on the EFB->XFB copy (about 8% of each
            // neighbouring line), in 480p and 480i alike. The stock 480i
            // "deflicker" filter mixes 25% of the line above and 25% of the line
            // below into every line, which smeared text and the HUD up and down.
            static const u8 soft[7] = { 2, 3, 17, 20, 17, 3, 2 };
            memcpy(mode.vfilter, soft, sizeof(soft));
        }
        rmode = &mode;
        SYS_Report("Video mode: %s%s\n", prog ? "480p" : "480i", pal ? " (PAL60)" : "");
    }
#else
    rmode = VIDEO_GetPreferredMode(NULL);
#endif

    // double-buffering
    framebuffer[0] = MEM_K0_TO_K1(SYS_AllocateFramebuffer(rmode));
    framebuffer[1] = MEM_K0_TO_K1(SYS_AllocateFramebuffer(rmode));

    VIDEO_Configure(rmode);
    VIDEO_SetPostRetraceCallback(on_retrace);

    VIDEO_SetNextFramebuffer(framebuffer[fb]);
    VIDEO_SetBlack(false);
    VIDEO_Flush();
    VIDEO_WaitVSync();
    if (rmode->viTVMode & VI_NON_INTERLACE)
        VIDEO_WaitVSync();
}

GXRModeObj *gfx_gx_wm_get_rmode(void)
{
    return rmode;
}

void *gc_current_xfb(void)
{
    return framebuffer[fb];
}

static void gfx_gx_wm_set_keyboard_callbacks(UNUSED bool (*on_key_down)(int scancode), UNUSED bool (*on_key_up)(int scancode), UNUSED void (*on_all_keys_up)(void))
{
}

static void gfx_gx_wm_set_fullscreen_changed_callback(UNUSED void (*on_fullscreen_changed)(bool is_now_fullscreen))
{
}

static void gfx_gx_wm_set_fullscreen(UNUSED bool enable)
{
}

static void gfx_gx_wm_main_loop(void (*run_one_game_iter)(void))
{
    run_one_game_iter();
}

static void gfx_gx_wm_get_dimensions(uint32_t *width, uint32_t *height)
{
    *width = rmode->fbWidth;
    *height = rmode->xfbHeight;
}

static void gfx_gx_wm_handle_events(void)
{
}

static bool gfx_gx_wm_start_frame(void)
{
    return true;
}

static void gfx_gx_wm_swap_buffers_begin(void)
{
    // GoldenEye presents on osViSwapBuffer (gc_present), not at the end of a task.
}

// Copy the finished frame to the next external framebuffer and show it from
// the next retrace on.
void gc_present(void)
{
    extern void gx_smooth_efb(void);
    extern int gc_smooth_enabled;
    gx_smooth_efb();
    if (!rmode->field_rendering)
        GX_SetCopyFilter(rmode->aa, rmode->sample_pattern, GX_TRUE, rmode->vfilter); // (the smoothing does its own vertical part, on the 3-D only)
    fb ^= 1;
    GX_CopyDisp(framebuffer[fb], GX_TRUE);
    GX_DrawDone();
#ifndef GC_MIN_FIELDS
#define GC_MIN_FIELDS 2
#endif
    {
        // Steady pacing: a new picture at most every GC_MIN_FIELDS retraces.
        // The game's frame rate is variable (as on the N64, whose CPU rarely
        // managed a frame within one field); here frames often alternated
        // between 1 and 2 fields, a visible judder. A steady 30 is smoother.
        static uint32_t last_shown;
        // Only in a level, though: the intro (Rare logo, gun barrel, title)
        // and the menus run as fast as the game draws them, 60 fps as on
        // the N64, so they play at their proper speed.
        extern int32_t g_StageNum;
        uint32_t min_fields = (g_StageNum == 90 /* LEVELID_TITLE */) ? 1 : GC_MIN_FIELDS;
#ifdef GC_PERF_REPORT
        // headroom: how long each frame waits for its retrace (more = spare CPU)
        extern void SYS_Report(const char *, ...);
        static uint32_t n, late, waits;
        uint32_t w = 0;
        if ((uint32_t) (retrace_count - last_shown) > min_fields) late++;
#endif
        while ((uint32_t) (retrace_count - last_shown) < min_fields) {
            VIDEO_WaitVSync();
#ifdef GC_PERF_REPORT
            w++;
#endif
        }
#ifdef GC_PERF_REPORT
        waits += w;
        if (++n == 300) { SYS_Report("PACE frames %u late %u (missed 30fps) idle-fields %u\n", n, late, waits); n = late = waits = 0; }
#endif
        last_shown = retrace_count;
    }
    VIDEO_SetNextFramebuffer(framebuffer[fb]);
    VIDEO_Flush();
}

uint32_t gc_retrace_count(void)
{
    return retrace_count;
}

static void gfx_gx_wm_swap_buffers_end(void)
{
}

static double gfx_gx_wm_get_time(void)
{
    return 0.0;
}

struct GfxWindowManagerAPI gfx_gx_wm_api =
{
    gfx_gx_wm_init,
    gfx_gx_wm_set_keyboard_callbacks,
    gfx_gx_wm_set_fullscreen_changed_callback,
    gfx_gx_wm_set_fullscreen,
    gfx_gx_wm_main_loop,
    gfx_gx_wm_get_dimensions,
    gfx_gx_wm_handle_events,
    gfx_gx_wm_start_frame,
    gfx_gx_wm_swap_buffers_begin,
    gfx_gx_wm_swap_buffers_end,
    gfx_gx_wm_get_time
};

#endif
