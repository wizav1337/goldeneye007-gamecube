/* SPDX-License-Identifier: GPL-3.0-or-later (see LICENSE) */
// Minimal GameCube apploader: loads the DOL and the FST of this disc image.
typedef unsigned int u32;
typedef unsigned char u8;
#define ALIGN32(x) (((x) + 31) & ~31u)

static u32 sHdr[16] __attribute__((aligned(32))); // disc header 0x400..0x43F; 0x418 = "GEM0", 0x41C = ROM image offset
#define sDisc (&sHdr[8])
static u32 sDol[0x40] __attribute__((aligned(32)));
static int sStep;

static void init(void (*report)(const char *, ...)) {
    (void) report;
    sStep = 0;
}

static int load(void **dst, int *size, int *offset) {
    if (sStep == 0) {
        *dst = sHdr; *size = 64; *offset = 0x400;
    } else if (sStep == 1) {
        *dst = sDol; *size = 0x100; *offset = sDisc[0];
    } else {
        int i = sStep - 2;
        while (i < 18 && sDol[0x90 / 4 + i] == 0) {
            i++;
        }
        if (i < 18) { // 7 text + 11 data sections
            *dst = (void *) sDol[0x48 / 4 + i];
            *size = ALIGN32(sDol[0x90 / 4 + i]);
            *offset = sDisc[0] + sDol[i];
            sStep = i + 2;
        } else if (i == 18) {
            u32 fst = (0x81800000 - ALIGN32(sDisc[3])) & ~31u;
            *(volatile u32 *) 0x80000034 = fst - 0x2000; // arena high
            *(volatile u32 *) 0x80000038 = fst;
            *(volatile u32 *) 0x8000003C = sDisc[3];
            *(volatile u32 *) 0x800000F4 = fst - 0x2000; // bi2
            *dst = (void *) (fst - 0x2000); *size = 0x2000; *offset = 0x440;
            sStep = 20;
        } else if (i == 19) {
            *dst = (void *) *(volatile u32 *) 0x80000038; *size = ALIGN32(sDisc[2]); *offset = sDisc[1];
        } else {
            return 0;
        }
    }
    sStep++;
    return 1;
}

static void *finish(void) {
    for (int i = 0; i < 7; i++) {
        u32 p = sDol[0x48 / 4 + i], end = p + sDol[0x90 / 4 + i];
        for (; p < end; p += 32) {
            __asm__ volatile("dcbst 0,%0; sync; icbi 0,%0" : : "r"(p));
        }
    }
    __asm__ volatile("sync; isync");
    return (void *) sDol[0xE0 / 4];
}

__attribute__((section(".entry"))) void entry(void (**i)(void (*)(const char *, ...)), int (**m)(void **, int *, int *), void *(**c)(void)) {
    *i = init; *m = load; *c = finish;
}
