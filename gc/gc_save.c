/* SPDX-License-Identifier: GPL-3.0-or-later (see LICENSE) */
// Save storage on an original GameCube memory card.
//
// One file, "GoldenEye 007", 2 blocks, with its own banner and icon in the
// memory card screen. It holds the game's EEPROM (4 Kbit: the four save folders
// and the settings). Block 0 holds the banner, icon and copy A, block 1 holds
// copy B. Each save goes to the older copy and is read back to verify it, so a
// pulled card or a power cut mid-save keeps the previous save intact.
//
// The game calls the libultra EEPROM functions below. Writing to the card
// happens on a background thread, so the game never stalls.

#include <gccore.h>
#include <ogc/card.h>
#include <ogc/lwp.h>
#include <ogc/mutex.h>
#include <ogc/semaphore.h>
#include <malloc.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "gc_save.h"
#include "gc_card_art.inc.c" // gCardBanner[96*32] (CI8), gCardBannerTlut[256], gCardIcon[32*32], gCardIconTlut[256]

#define GAME_CODE "G7GE"
#define MAKER_CODE "01"
#define MAIN_NAME "GoldenEye 007"
#define SECTOR 0x2000

#define EEPROM_BYTES 512

#define COMMENT_OFFSET 0
#define BANNER_OFFSET 64
#define BANNER_TLUT_OFFSET (BANNER_OFFSET + 96 * 32)
#define ICON_OFFSET (BANNER_TLUT_OFFSET + 512)
#define ICON_TLUT_OFFSET (ICON_OFFSET + 32 * 32)
#define COPY_A_OFFSET 0x1800 // copy A shares block 0 with the header

#define MAIN_MAGIC 0x47453037 // GE07

typedef struct {
    u32 magic;
    u32 counter;
    u32 checksum;
    u32 pad;
    u8 eeprom[EEPROM_BYTES];
} MainCopy;

static u8 sEeprom[EEPROM_BYTES];
static int sMainDirty;

static s32 sChannel = -1;
static int sMainExists;
static u32 sMainCounter;
static int sNextCopy;
static GcSaveState sState = GC_SAVE_NO_CARD;
static s32 sFreeBlocks;

static u8 sWorkArea[CARD_WORKAREA_SIZE] __attribute__((aligned(32)));
static u8 sSector[SECTOR] __attribute__((aligned(32)));

static lwp_t sThread;
static mutex_t sMutex;
static sem_t sWake;
static volatile int sBusy;
static int sInit;

static u32 fnv(const void *data, u32 len, u32 seed) {
    const u8 *p = data;
    u32 h = 2166136261u ^ seed;
    u32 i;
    for (i = 0; i < len; i++) {
        h = (h ^ p[i]) * 16777619u;
    }
    return h;
}

static void build_header(u8 *sector) {
    memset(sector, 0, SECTOR);
    strcpy((char *) sector + COMMENT_OFFSET, "GoldenEye 007");
    strcpy((char *) sector + COMMENT_OFFSET + 32, "Save Data");
    memcpy(sector + BANNER_OFFSET, gCardBanner, sizeof(gCardBanner));
    memcpy(sector + BANNER_TLUT_OFFSET, gCardBannerTlut, sizeof(gCardBannerTlut));
    memcpy(sector + ICON_OFFSET, gCardIcon, sizeof(gCardIcon));
    memcpy(sector + ICON_TLUT_OFFSET, gCardIconTlut, sizeof(gCardIconTlut));
}

static void set_status(card_file *file) {
    card_stat st;
    if (CARD_GetStatus(file->chn, file->filenum, &st) < 0) {
        return;
    }
    st.banner_fmt = CARD_BANNER_CI;
    st.icon_addr = BANNER_OFFSET;
    st.icon_fmt = CARD_ICON_CI;
    st.icon_speed = CARD_SPEED_SLOW;
    st.comment_addr = COMMENT_OFFSET;
    CARD_SetStatus(file->chn, file->filenum, &st);
}

static s32 card_mount(s32 chn) {
    s32 memSize, sectorSize, result;
    int tries;

    for (tries = 0; (result = CARD_ProbeEx(chn, &memSize, &sectorSize)) == CARD_ERROR_BUSY && tries < 60; tries++) {
        usleep(20000);
    }
    if (result < 0) {
        return result;
    }
    if (sectorSize != SECTOR) {
        return CARD_ERROR_WRONGDEVICE;
    }
    result = CARD_Mount(chn, sWorkArea, NULL);
    if (result < 0 && result != CARD_ERROR_BROKEN && result != CARD_ERROR_ENCODING) {
        CARD_Unmount(chn);
    }
    return result;
}

static s32 free_blocks(s32 chn) {
    u16 freeBlocks = 0;
    if (CARD_GetFreeBlocks(chn, &freeBlocks) < 0) {
        return 0;
    }
    return freeBlocks;
}

static int main_copy_valid(const MainCopy *c) {
    return c->magic == MAIN_MAGIC && c->checksum == fnv(c->eeprom, EEPROM_BYTES, c->counter);
}

static int load_main(s32 chn) {
    card_file file;
    MainCopy a, b;
    int va, vb;

    if (CARD_Open(chn, MAIN_NAME, &file) < 0) {
        return 0;
    }
    sMainExists = 1;
    memset(&a, 0, sizeof(a));
    memset(&b, 0, sizeof(b));
    if (CARD_Read(&file, sSector, SECTOR, 0) >= 0) {
        memcpy(&a, sSector + COPY_A_OFFSET, sizeof(a));
    }
    if (CARD_Read(&file, sSector, SECTOR, SECTOR) >= 0) {
        memcpy(&b, sSector, sizeof(b));
    }
    CARD_Close(&file);
    va = main_copy_valid(&a);
    vb = main_copy_valid(&b);
    if (va && (!vb || a.counter >= b.counter)) {
        memcpy(sEeprom, a.eeprom, EEPROM_BYTES);
        sMainCounter = a.counter;
        sNextCopy = 1;
        return 1;
    }
    if (vb) {
        memcpy(sEeprom, b.eeprom, EEPROM_BYTES);
        sMainCounter = b.counter;
        sNextCopy = 0;
        return 1;
    }
    sNextCopy = 0;
    return 1; // file exists but holds no valid copy yet: start fresh
}

static s32 write_main(void) {
    card_file file;
    static MainCopy copy, check;
    s32 r;
    u32 pos;

    if (!sMainExists) {
        r = CARD_Create(sChannel, MAIN_NAME, 2 * SECTOR, &file);
        if (r < 0) {
            return r;
        }
        sMainExists = 1;
        build_header(sSector);
        r = CARD_Write(&file, sSector, SECTOR, 0);
        if (r >= 0) {
            set_status(&file);
        }
        CARD_Close(&file);
        if (r < 0) {
            return r;
        }
        sNextCopy = 0;
    }
    if (CARD_Open(sChannel, MAIN_NAME, &file) < 0) {
        sMainExists = 0;
        return CARD_ERROR_NOFILE;
    }

    copy.magic = MAIN_MAGIC;
    copy.counter = sMainCounter + 1;
    copy.pad = 0;
    LWP_MutexLock(sMutex);
    memcpy(copy.eeprom, sEeprom, EEPROM_BYTES);
    LWP_MutexUnlock(sMutex);
    copy.checksum = fnv(copy.eeprom, EEPROM_BYTES, copy.counter);

    if (sNextCopy == 0) {
        build_header(sSector);
        memcpy(sSector + COPY_A_OFFSET, &copy, sizeof(copy));
        pos = 0;
    } else {
        memset(sSector, 0, SECTOR);
        memcpy(sSector, &copy, sizeof(copy));
        pos = SECTOR;
    }
    r = CARD_Write(&file, sSector, SECTOR, pos);
    if (r >= 0) {
        r = CARD_Read(&file, sSector, SECTOR, pos);
        memcpy(&check, sSector + (pos == 0 ? COPY_A_OFFSET : 0), sizeof(check));
        if (r >= 0 && main_copy_valid(&check) && check.counter == copy.counter) {
            sMainCounter = copy.counter;
            sNextCopy ^= 1;
        } else if (r >= 0) {
            r = CARD_ERROR_IOERROR;
        }
    }
    if (pos == 0 && r >= 0) {
        set_status(&file);
    }
    CARD_Close(&file);
    return r;
}

static void *writer(void *arg) {
    (void) arg;
    for (;;) {
        int doMain;
        LWP_SemWait(sWake);
        usleep(300000); // let a burst of EEPROM block writes finish
        LWP_MutexLock(sMutex);
        doMain = sMainDirty;
        sMainDirty = 0;
        LWP_MutexUnlock(sMutex);
        if (sChannel < 0 || !doMain) {
            continue;
        }
        sBusy = 1;
        {
            s32 r = write_main();
            SYS_Report("SAVE main -> %d (copy %d)\n", (int) r, sNextCopy);
            if (r < 0) sState = GC_SAVE_ERROR;
        }
        sFreeBlocks = free_blocks(sChannel);
        sBusy = 0;
    }
    return NULL;
}

static void wake_writer(void) {
    if (sInit) {
        LWP_SemPost(sWake);
    }
}

static int sCardInited;
volatile int gc_save_step; // last memory-card step reached (shown if the card stops answering)

GcSaveState gc_save_probe(GcSaveInfo *info) {
    s32 chn;

    gc_save_step = 1;
    if (!sCardInited) {
        CARD_Init(GAME_CODE, MAKER_CODE);
        sCardInited = 1;
    }
    memset(info, 0, sizeof(*info));
    info->mainBlocks = 2;
    info->pakBlocks = 0;
    if (sChannel >= 0) {
        CARD_Unmount(sChannel);
        sChannel = -1;
    }
    sMainExists = 0;
    memset(sEeprom, 0, sizeof(sEeprom)); // a fresh EEPROM: the game formats it

    for (chn = 0; chn < 2; chn++) {
        s32 r;
        gc_save_step = 2 + chn * 10; // mounting slot A (2) / B (12)
        r = card_mount(chn);
        if (r == CARD_ERROR_BROKEN || r == CARD_ERROR_ENCODING) {
            info->slot = chn;
            CARD_Unmount(chn);
            return sState = GC_SAVE_DAMAGED;
        }
        if (r == CARD_ERROR_WRONGDEVICE) {
            info->slot = chn;
            continue;
        }
        if (r < 0) {
            continue;
        }
        sChannel = chn;
        info->slot = chn;
        gc_save_step = 3 + chn * 10; // reading slot A (3) / B (13)
        info->freeBlocks = sFreeBlocks = free_blocks(chn);
        if (load_main(chn)) {
            info->hasSave = 1;
            return sState = GC_SAVE_OK;
        }
        return sState = (sFreeBlocks >= 2) ? GC_SAVE_NO_FILE : GC_SAVE_FULL;
    }
    return sState = GC_SAVE_NO_CARD;
}

int gc_save_create(void) {
    s32 r;
    if (sChannel < 0) {
        return 0;
    }
    r = write_main();
    sFreeBlocks = free_blocks(sChannel);
    if (r < 0) {
        sState = GC_SAVE_ERROR;
        return 0;
    }
    sState = GC_SAVE_OK;
    return 1;
}

void gc_save_abandon(void) {
    // the card stopped answering mid-probe: never touch it again this session
    sChannel = -1;
    sState = GC_SAVE_DISABLED;
}

void gc_save_disable(void) {
    if (sChannel >= 0) {
        CARD_Unmount(sChannel);
    }
    sChannel = -1;
    sState = GC_SAVE_DISABLED;
}

void gc_save_start(void) {
    if (sInit) {
        return;
    }
    LWP_MutexInit(&sMutex, false);
    LWP_SemInit(&sWake, 0, 1000);
    LWP_CreateThread(&sThread, writer, NULL, NULL, 32 * 1024, 40);
    sInit = 1;
#ifdef GC_SAVETEST
    SYS_Report("SAVETEST loaded byte %d counter %d\n", sEeprom[500], (int) sMainCounter);
    sEeprom[500] = (u8) (sMainCounter + 1);
    sMainDirty = 1;
    wake_writer();
#endif
}

int gc_save_busy(void) {
    return sBusy;
}

// ---------------------------------------------------------------------------
// libultra EEPROM (4 Kbit, 64 blocks of 8 bytes)
// ---------------------------------------------------------------------------

typedef void OSMesgQueue;

s32 osEepromProbe(OSMesgQueue *mq) {
    (void) mq;
    return 1; // EEPROM_TYPE_4K
}

s32 osEepromRead(OSMesgQueue *mq, u8 address, u8 *buffer) {
    (void) mq;
    if (address >= EEPROM_BYTES / 8) {
        memset(buffer, 0, 8);
        return 0;
    }
    memcpy(buffer, &sEeprom[address * 8], 8);
    return 0;
}

s32 osEepromWrite(OSMesgQueue *mq, u8 address, u8 *buffer) {
    (void) mq;
    if (address < EEPROM_BYTES / 8 && memcmp(&sEeprom[address * 8], buffer, 8) != 0) {
        if (sInit) LWP_MutexLock(sMutex);
        memcpy(&sEeprom[address * 8], buffer, 8);
        sMainDirty = 1;
        if (sInit) LWP_MutexUnlock(sMutex);
        if (sChannel >= 0) {
            wake_writer();
        }
    }
    return 0;
}

s32 osEepromLongRead(OSMesgQueue *mq, u8 address, u8 *buffer, int nbytes) {
    while (nbytes > 0) {
        osEepromRead(mq, address++, buffer);
        buffer += 8;
        nbytes -= 8;
    }
    return 0;
}

s32 osEepromLongWrite(OSMesgQueue *mq, u8 address, u8 *buffer, int nbytes) {
    while (nbytes > 0) {
        u8 tmp[8];
        memcpy(tmp, buffer, nbytes < 8 ? nbytes : 8);
        if (nbytes < 8) memcpy(tmp + nbytes, &sEeprom[(address * 8 + nbytes) % EEPROM_BYTES], 8 - nbytes);
        osEepromWrite(mq, address++, tmp);
        buffer += 8;
        nbytes -= 8;
    }
    return 0;
}
