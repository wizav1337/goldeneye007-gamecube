/* SPDX-License-Identifier: GPL-3.0-or-later (see LICENSE) */
// Memory card screen shown before the game starts, when there is something to
// decide: no card, no save file yet, a full card or a damaged one. Drawn
// straight into the external framebuffer (YUV), before GX takes over.

#include <gccore.h>
#include <ogc/lwp.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "gc_save.h"

extern u8 console_font_8x16[];
extern const u8 gc_disc_banner[]; // 96x32 RGB5A3, tiled (gc/assets.S)

static u32 *sFb;
static int sW, sH;

static u32 yuv2(u8 r1, u8 g1, u8 b1, u8 r2, u8 g2, u8 b2) {
    int y1 = (299 * r1 + 587 * g1 + 114 * b1) / 1000;
    int y2 = (299 * r2 + 587 * g2 + 114 * b2) / 1000;
    int cb = (-16874 * (r1 + r2) - 33126 * (g1 + g2) + 50000 * (b1 + b2)) / 200000 + 128;
    int cr = (50000 * (r1 + r2) - 41869 * (g1 + g2) - 8131 * (b1 + b2)) / 200000 + 128;
    y1 = 16 + y1 * 219 / 255;
    y2 = 16 + y2 * 219 / 255;
    return ((u32) y1 << 24) | ((u32) cb << 16) | ((u32) y2 << 8) | (u32) cr;
}

static void fill(int x0, int y0, int w, int h, u8 r, u8 g, u8 b) {
    u32 c = yuv2(r, g, b, r, g, b);
    int x, y;
    for (y = y0; y < y0 + h && y < sH; y++) {
        for (x = x0 / 2; x < (x0 + w) / 2 && x < sW / 2; x++) {
            sFb[y * (sW / 2) + x] = c;
        }
    }
}

// Draw a string at 2x scale (16x32 per glyph). Pixels are written in pairs.
static void text(int x, int y, const char *s, u8 r, u8 g, u8 b) {
    u32 on = yuv2(r, g, b, r, g, b);
    for (; *s; s++, x += 16) {
        const u8 *glyph = &console_font_8x16[(u8) *s * 16];
        int gy, gx;
        for (gy = 0; gy < 16; gy++) {
            u8 bits = glyph[gy];
            for (gx = 0; gx < 8; gx++) {
                if (bits & (0x80 >> gx)) {
                    int px = (x + gx * 2) / 2, py = y + gy * 2;
                    if (px < sW / 2 && py + 1 < sH) {
                        sFb[py * (sW / 2) + px] = on;
                        sFb[(py + 1) * (sW / 2) + px] = on;
                    }
                }
            }
        }
    }
}

static void text_center(int y, const char *s, u8 r, u8 g, u8 b) {
    text((sW - (int) strlen(s) * 16) / 2, y, s, r, g, b);
}

static void banner(int x0, int y0, int scale) {
    int x, y;
    for (y = 0; y < 32 * scale; y++) {
        for (x = 0; x < 96 * scale; x += 2) {
            u8 rgb[2][3];
            int k;
            for (k = 0; k < 2; k++) {
                int sx = (x + k) / scale, sy = y / scale;
                int t = ((sy >> 2) * 24 + (sx >> 2)) * 16 + (sy & 3) * 4 + (sx & 3);
                u16 p = (gc_disc_banner[t * 2] << 8) | gc_disc_banner[t * 2 + 1];
                if (p & 0x8000) {
                    rgb[k][0] = ((p >> 10) & 31) * 255 / 31;
                    rgb[k][1] = ((p >> 5) & 31) * 255 / 31;
                    rgb[k][2] = (p & 31) * 255 / 31;
                } else {
                    rgb[k][0] = ((p >> 8) & 15) * 17;
                    rgb[k][1] = ((p >> 4) & 15) * 17;
                    rgb[k][2] = (p & 15) * 17;
                }
            }
            if ((x0 + x) / 2 < sW / 2 && y0 + y < sH) {
                sFb[(y0 + y) * (sW / 2) + (x0 + x) / 2] =
                    yuv2(rgb[0][0], rgb[0][1], rgb[0][2], rgb[1][0], rgb[1][1], rgb[1][2]);
            }
        }
    }
}

static u16 wait_button(void) {
    u16 held, down;
    // Wait for release first, so a held button doesn't skip the screen.
    do {
        VIDEO_WaitVSync();
        PAD_ScanPads();
        held = PAD_ButtonsHeld(0) | PAD_ButtonsHeld(1) | PAD_ButtonsHeld(2) | PAD_ButtonsHeld(3);
    } while (held & (PAD_BUTTON_A | PAD_BUTTON_B));
    for (;;) {
        VIDEO_WaitVSync();
        PAD_ScanPads();
        down = PAD_ButtonsDown(0) | PAD_ButtonsDown(1) | PAD_ButtonsDown(2) | PAD_ButtonsDown(3);
        if (down & (PAD_BUTTON_A | PAD_BUTTON_B)) {
            return down;
        }
    }
}

static void screen(const char *title, const char *l1, const char *l2, const char *l3, const char *l4,
                   const char *a, const char *b) {
    fill(0, 0, sW, sH, 16, 24, 70);
    banner((sW - 96 * 3) / 2, 40, 3);
    text_center(150, title, 255, 220, 60);
    text_center(200, l1, 255, 255, 255);
    text_center(236, l2, 255, 255, 255);
    text_center(272, l3, 190, 210, 255);
    text_center(308, l4, 190, 210, 255);
    if (a) {
        char buf[48];
        snprintf(buf, sizeof(buf), "A: %s", a);
        text(90, 380, buf, 120, 255, 120);
    }
    if (b) {
        char buf[48];
        snprintf(buf, sizeof(buf), "B: %s", b);
        text(330, 380, buf, 255, 140, 120);
    }
    DCFlushRange(sFb, sW * sH * 2);
}

// The probe runs on its own thread: a Memory Card (or adapter) that stops
// answering must not leave the console on a black screen. Up to 6 seconds.
static GcSaveInfo *sProbeInfo;
static volatile GcSaveState sProbeState;
static volatile int sProbeDone;
static u8 sProbeStack[64 * 1024] __attribute__((aligned(32)));
static void *probe_thread(void *arg) {
    (void) arg;
    sProbeState = gc_save_probe(sProbeInfo);
    sProbeDone = 1;
    return NULL;
}
static int probe_with_timeout(GcSaveInfo *info, GcSaveState *st) {
    static int hung;
    lwp_t th;
    if (hung) return 0;
    sProbeInfo = info;
    sProbeDone = 0;
    if (LWP_CreateThread(&th, probe_thread, NULL, sProbeStack, sizeof(sProbeStack), 50) < 0) {
        *st = gc_save_probe(info);
        return 1;
    }
    for (int i = 0; i < 360 && !sProbeDone; i++) VIDEO_WaitVSync();
    if (!sProbeDone) {
        hung = 1;
        return 0;
    }
    LWP_JoinThread(th, NULL);
    *st = sProbeState;
    return 1;
}

// Runs the decisions; returns when the game can start.
void gc_boot_screen(void *xfb, int width, int height) {
    GcSaveInfo info;
    char l1[48], l2[48];
    const char slotName[2] = { 'A', 'B' };

    sFb = xfb;
    sW = width;
    sH = height;
    PAD_Init();

    // Every boot shows this screen at once (no green, uninitialised frame) and
    // gives the video signal time to settle before the game starts.
    screen("MEMORY CARD", "Checking the Memory Card...", "", "", "Hold B to start without saving.", NULL, NULL);
    for (int i = 0; i < 20; i++) VIDEO_WaitVSync();
    PAD_ScanPads();
    if ((PAD_ButtonsHeld(0) | PAD_ButtonsHeld(1) | PAD_ButtonsHeld(2) | PAD_ButtonsHeld(3)) & PAD_BUTTON_B) {
        gc_save_disable();
        goto done;
    }

    for (;;) {
        GcSaveState st;
        u16 btn;
        if (!probe_with_timeout(&info, &st)) {
            char l3[48];
            snprintf(l3, sizeof(l3), "(step %d)", gc_save_step);
            gc_save_abandon();
            screen("MEMORY CARD", "The Memory Card is not", "responding. The game will", "start without saving.", l3,
                   "Start", NULL);
            wait_button();
            break;
        }

        if (st == GC_SAVE_OK) {
            break;
        }
        if (st == GC_SAVE_NO_FILE) {
            snprintf(l1, sizeof(l1), "No save file on the Memory Card");
            snprintf(l2, sizeof(l2), "in Slot %c. Create one?", slotName[info.slot]);
            {
                char l3[48], l4[48];
                snprintf(l3, sizeof(l3), "Save file: %d blocks (%d free)", info.mainBlocks, info.freeBlocks);
                snprintf(l4, sizeof(l4), "Holds all four save folders.");
                screen("MEMORY CARD", l1, l2, l3, l4, "Create", "Don't save");
            }
            btn = wait_button();
            if (btn & PAD_BUTTON_A) {
                screen("MEMORY CARD", "Creating save file...", "Do not remove the Memory Card", "or turn off the power.", "",
                       NULL, NULL);
                if (gc_save_create()) {
                    break;
                }
                screen("MEMORY CARD", "The save file could not be", "created.", "", "", "Try again", "Don't save");
                if (wait_button() & PAD_BUTTON_B) {
                    gc_save_disable();
                    break;
                }
                continue;
            }
            gc_save_disable();
            break;
        }
        if (st == GC_SAVE_FULL) {
            char l3[48], l4[48];
            snprintf(l1, sizeof(l1), "The Memory Card in Slot %c", slotName[info.slot]);
            snprintf(l2, sizeof(l2), "does not have enough space.");
            snprintf(l3, sizeof(l3), "Needs %d free blocks (%d free).", info.mainBlocks, info.freeBlocks);
            snprintf(l4, sizeof(l4), "Free space in the Memory Card screen.");
            screen("MEMORY CARD FULL", l1, l2, l3, l4, "Try again", "Don't save");
        } else if (st == GC_SAVE_DAMAGED) {
            snprintf(l1, sizeof(l1), "The Memory Card in Slot %c", slotName[info.slot]);
            screen("MEMORY CARD ERROR", l1, "is damaged or not formatted.", "Format it in the GameCube's",
                   "Memory Card screen.", "Try again", "Don't save");
        } else {
            char l3[48];
            snprintf(l3, sizeof(l3), "Needs %d free blocks to save.", info.mainBlocks);
            screen("NO MEMORY CARD", "No Memory Card is inserted.", "Insert one in Slot A or B.", l3,
                   "", "Try again", "Don't save");
        }
        btn = wait_button();
        if (btn & PAD_BUTTON_B) {
            gc_save_disable();
            break;
        }
    }
done:
    fill(0, 0, sW, sH, 0, 0, 0);
    DCFlushRange(sFb, sW * sH * 2);
    for (int i = 0; i < 10; i++) VIDEO_WaitVSync();
    gc_save_start();
}
