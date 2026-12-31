/* SPDX-License-Identifier: GPL-3.0-or-later (see LICENSE) */
#include <string.h>
// Multiplayer bots for the GameCube port.
//
// A bot plays exactly like a human on a controller: it fills an empty
// controller port with stick and button input every poll, and the game treats
// it as that port's player. It reads the game's own player state (positions,
// facing, health) to decide what to press.
//
//   - Bots on/off and skill are toggled on the multiplayer options screen with
//     the X and Y buttons of controller 1 (shown at the bottom of the screen).
//   - With bots on, every port without a real controller counts as connected, so
//     multiplayer can be started with one controller. The player count on the
//     options screen decides how many bots join.
//   - On the character screen a bot scrolls to a random character and confirms.
//     Map, weapons, game type and limits are left to the human players.
//   - In the game a bot finds the nearest living opponent, walks to it (probing
//     walls ahead and steering around them, unsticking itself when blocked),
//     turns to face it when it can see it, and fires with a reaction delay and
//     aim error that depend on the skill setting. When dead it presses fire to
//     respawn.

#include <ultra64.h>
#include <math.h>
#include "bondtypes.h"
#include "bondconstants.h"
#include "game/bondview.h"
#include "game/player.h"
#include "game/front.h"
#include "game/stan.h"
#include "game/math_atan2f.h"
#ifdef GC_DEBUG
struct mallinfo { size_t arena, ordblks, smblks, hblks, hblkhd, usmblks, fsmblks, uordblks, fordblks, keepcost; };
extern struct mallinfo mallinfo(void);
#endif
#include "game/bondhead.h"
#include "game/chrai.h"
extern waypoint *chrlvStanPathRelated(coord3d *pos, StandTile *tile);
/* explicit prototypes: this file is built with -w, so a missing one would silently return int */
extern float sinf(float);
extern float cosf(float);
extern float sqrtf(float);
extern float fabsf(float);

extern void SYS_Report(const char *, ...);
extern s32 g_StageNum;
extern u32 gc_pad_raw_held(int port); // GameCube buttons of a real controller (gc/platform.c)

int gc_bots_enabled = 1;
int gc_bot_skill = 1; // 0 easy, 1 normal, 2 hard

#define BTN_A 0x8000
#define BTN_B 0x4000
#define BTN_Z 0x2000
#define BTN_START 0x1000
#define BTN_R 0x0010
#define BTN_CUP 0x0008
#define BTN_CDOWN 0x0004
#define BTN_CLEFT 0x0002
#define BTN_CRIGHT 0x0001

typedef struct {
    u16 button;
    s8 stick_x;
    s8 stick_y;
    u8 errnum;
} BotPad;

struct Bot {
    u32 tick;
    // menus
    s32 menu_moves, menu_wait, menu_phase;
    // game
    s32 target;
    s32 seen_frames;
    f32 last_x, last_z;
    // waypoint navigation
    s32 nav_pad;
    s32 dbg_stuck;
    f32 dbg_dist;
    s32 nav_timer;
    s32 still_frames;
    s32 unstick_frames;
    s32 unstick_dir;
    s32 strafe_frames;
    s32 strafe_dir;
    f32 aim_err;
    s32 fire_frames;
    s32 turn_sign_known;
    f32 turn_sign;
    f32 last_theta;
    s32 last_turn;
    s32 turn_votes;       // + / - samples of how stick x turns the view
    s32 backup_frames;    // stuck: back away before turning
    s32 dbg_wall, dbg_fire, dbg_vis;
    f32 dbg_err;
    s32 nav_ok;
    f32 nav_x, nav_z;
    StandTile *nav_from, *nav_next;
    f32 prev_theta2;
    f32 prev_tb;      // bearing to the target last tick (to follow a moving target)
    f32 tb_rate;
    s32 tile_timer;
    s32 armed_check, armed;
    PropRecord *goal, *goal_weapon;
    f32 nav_best;         // closest we've got to the current nav point
    s32 nav_noprog;       // ticks without getting closer
    s32 dbg_navok;
    s32 unseen_ticks;     // how long the current target has stayed out of sight
    s32 skip_target;      // a target given up on (unreachable), for a while
    s32 skip_ticks;
    // no wall hacks: a bot hunts someone it can see, the place it last saw
    // or heard them, or else roams the level over every route
    StandTile *roam_stan;     // tile we are roaming to
    f32 roam_x, roam_z;
    s32 roam_ticks;
    StandTile *mem_stan;      // where the target was last seen / heard
    f32 mem_x, mem_z;
    s32 mem_ticks;            // how long that memory lasts
    s32 hunch_timer;          // now and then a bot "hears" where someone is
    f32 last_health;
    s32 strafe_votes;     // which way C-right moves us relative to the heading (learned)
    s32 strafe_known;
    f32 strafe_off;       // heading offset of C-right: -90 or +90
    s32 strafe_stuck;     // frames strafing without sliding sideways
    f32 last_side;
    PropRecord *goal_seen;    // the goal being walked to, and for how long
    s32 goal_ticks;
    // personality (picked for each match): how a bot plays
    s32 pers;
    s32 hold_ticks;           // camper: time left holding a spot
    f32 anchor_x, anchor_z;   // where we were a few seconds ago
    s32 anchor_ticks, anchor_walk;
    // weapons (see the weapon brain below)
    s32 weapon, wclass;       // weapon in hand and its kind
    s32 shot_cool;            // single-shot weapons: ticks until the next shot
    s32 switch_cool;          // ticks until we may change weapon again
    s32 pitch_votes, pitch_known; f32 pitch_sign, last_verta; s32 pitch_pressed;
    s32 aim_hold;             // sniper: ticks spent zoomed in on the target
    s32 mine_spot;            // index of the place we're taking a mine to, -1 none
    s32 mine_ticks;           // how long we've been trying
    s32 det_phase;            // remote mines: 0 idle, 1 holding A, 2 pressing B
    s32 flee_ticks; f32 flee_x, flee_z; // timed mine / grenade thrown: get away
};

// Bot personalities. Each match the bots get different ones, so matches
// don't all play the same:
//  SOLDIER  - the all-rounder (how bots played before)
//  RUSHER   - charges in close, strafes a lot, short memory
//  CAMPER   - keeps its distance, holds a spot and watches, rarely chases
//  HUNTER   - long memory, follows every sound, keeps after its target
enum { PERS_SOLDIER, PERS_RUSHER, PERS_CAMPER, PERS_HUNTER, PERS_COUNT };
static const char *const sPersName[PERS_COUNT] = { "SOLDIER", "RUSHER", "CAMPER", "HUNTER" };

static struct Bot sBots[4];
static u32 sRng = 0x1234567;

static u32 rnd(void) {
    sRng = sRng * 1664525u + 1013904223u;
    return sRng >> 8;
}

static f32 rndf(void) {
    return (rnd() & 0xFFFF) / 65535.0f;
}

static f32 wrap180(f32 a) {
    // never loop: a bad angle must not be able to hang the game thread
    if (!(a > -1e6f && a < 1e6f)) {
        return 0.0f;
    }
    a += 180.0f;
    a -= 360.0f * (f32) (s32) (a / 360.0f); // truncates toward 0
    if (a < 0.0f) a += 360.0f;
    return a - 180.0f;
}

// Direction the player faces, as a yaw in degrees comparable to vv_theta:
// forward = (-sin theta, cos theta) on the x/z plane (see bondview2.c).
static f32 bearing_to(f32 dx, f32 dz) {
    return atan2f(-dx, dz) * (180.0f / 3.14159265f);
}

static int alive(struct player *p) {
    return p != NULL && p->prop != NULL && p->bondhealth > 0.0f;
}

static int line_clear(struct player *p, f32 x0, f32 z0, f32 x1, f32 z1) {
    StandTile *tile = p->prop->stan;
    int r;
    if (tile == NULL) {
        return 1;
    }
#ifdef GC_DEBUG
    { extern int gc_bc; extern void SYS_Report(const char*,...); static int n; gc_bc = 320; if (n++ < 6) SYS_Report("LINE tile %p %f,%f -> %f,%f\n", tile, x0, z0, x1, z1); }
#endif
    r = stanTestLineUnobstructed(&tile, x0, z0, x1, z1, 0x13, 0.0f, 1.0f, 0.0f, 1.0f) != 0;
#ifdef GC_DEBUG
    { extern int gc_bc; gc_bc = 321; }
#endif
    return r;
}

static int probe(struct player *p, f32 yaw, f32 dist) {
    f32 r = yaw * (3.14159265f / 180.0f);
    f32 x = p->prop->pos.x, z = p->prop->pos.z;
    return line_clear(p, x, z, x - sinf(r) * dist, z + cosf(r) * dist);
}

// ---- Navigation over the floor tiles ----
// Multiplayer-only maps (Temple, Complex, Caves...) have no waypoint graph,
// so bots path over the stand tiles instead: every tile edge links to the
// tile beside it, which makes the floor a graph that covers stairs and
// every floor of the map.
extern StandTile *standTileStart;
extern f32 inv_level_scale; // tile points are stored in stan units: world = point * inv_level_scale
#define NAV_CAP 8192 /* big solo-level floors have thousands of tiles: keep the table half empty */
static StandTile *sNavKey[NAV_CAP];
static u16 sNavGen[NAV_CAP];
static u16 sGen = 1;
static s16 sNavParent[NAV_CAP];
static s16 sNavQueue[NAV_CAP];

static int tile_points(StandTile *t) {
    return (t->tail.half >> 12) & 0xf;
}

static StandTile *tile_link(StandTile *t, int i) {
    u16 link = t->points[i].link;
    if ((link >> 4) == 0 || standTileStart == NULL) {
        return NULL;
    }
    return (StandTile *) (link + (StandTile *) standTileStart);
}

static f32 tile_height(StandTile *t) {
    int n = tile_points(t), i; f32 y = 0.0f;
    if (n == 0) return 0.0f;
    for (i = 0; i < n; i++) y += t->points[i].y;
    return y / n;
}

#ifndef GC_BOT_KP
#define GC_BOT_KP 3.6f // turn gain on a visible target (2.6 lagged: aim error 14 deg on average, now ~9)
#endif
#ifndef GC_BOT_KD
#define GC_BOT_KD 2.4f
#endif

// Links a bot found it could not cross (a ledge, a gap, a door that opens only
// from the other side): shared by every bot and kept for the whole match, so no
// bot goes back to the same dead end. (Blocks lasting 10 s had bots returning
// to the same door again and again.)
#define NAV_BLOCKS 64
static StandTile *sBlockA[NAV_BLOCKS], *sBlockB[NAV_BLOCKS];
static int sNumBlocks;
static u32 sNavClock;
static void *sBlockLevel; // the stand tiles of the match the blocks belong to
static int nav_blocked(StandTile *a, StandTile *b) {
    int i;
    for (i = 0; i < sNumBlocks; i++) {
        if (sBlockA[i] == a && sBlockB[i] == b) return 1;
    }
    return 0;
}
static void nav_block(StandTile *a, StandTile *b) {
    static int next;
#ifdef GC_DEBUG
    SYS_Report("NAVBLOCK %p -> %p %s (blocks %d)\n", a, b, nav_blocked(a, b) ? "again" : "new", sNumBlocks);
#endif
    if (nav_blocked(a, b)) return;
    sBlockA[next] = a; sBlockB[next] = b;
    next = (next + 1) % NAV_BLOCKS;
    if (sNumBlocks < NAV_BLOCKS) sNumBlocks++;
}

// Locked doors. In multiplayer nobody carries keys, so a door with lock flags
// (keyflags) never opens: the game itself refuses it (doorTestForInteract).
// Path-finding treats them as walls, so bots never set off towards one.
#define LOCKED_DOORS 48
static f32 sLockX[LOCKED_DOORS], sLockY[LOCKED_DOORS], sLockZ[LOCKED_DOORS];
static int sNumLocked;
static u32 sLockScan; // sNavClock of the last scan
#ifdef GC_DEBUG
static int gc_door_dbg_once = 1;
#endif
static void scan_locked_doors(void) {
    PropRecord *p;
    int guard = 0;
    sNumLocked = 0;
    for (p = g_ActivePropsHead; p != NULL && guard < 3000; p = p->next, guard++) {
        if (p->type != PROP_TYPE_DOOR || p->door == NULL) continue;
        {
            // the game's own rule (propdoorInteract): with no keys, a door opens
            // if it has no lock flags, or - one-way locks - from one side only;
            // a padlocked door never opens by hand
            extern bool doorIsPadlockFree(DoorRecord *door);
            DoorRecord *d = p->door;
            int oneway = ((d->flags2 & PROPFLAG2_10000000) != 0) != ((d->flags2 & PROPFLAG2_08000000) != 0);
            int locked = (d->keyflags != 0 && !oneway) || !doorIsPadlockFree(d);
#ifdef GC_DEBUG
            if (gc_door_dbg_once)
                SYS_Report("DOOR at %.0f %.0f %.0f keys %x flags2 %08x padfree %d open %.2f -> %s\n", p->pos.x, p->pos.y, p->pos.z,
                    (unsigned) d->keyflags, (unsigned) d->flags2, doorIsPadlockFree(d), d->openPosition, locked ? "LOCKED" : oneway ? "one-way" : "opens");
#endif
            if (!locked) continue; // one-way doors: the learned blocks cover the wrong side
        }
        if (sNumLocked >= LOCKED_DOORS) break;
        sLockX[sNumLocked] = p->pos.x; sLockY[sNumLocked] = p->pos.y; sLockZ[sNumLocked] = p->pos.z;
        sNumLocked++;
    }
#ifdef GC_DEBUG
    gc_door_dbg_once = 0;
    { static int last = -1; if (sNumLocked != last) { last = sNumLocked; SYS_Report("LOCKDOORS %d\n", sNumLocked); } }
#endif
}
// does the step from (ax,az) to (bx,bz) at height y go through a locked door?
static int through_locked_door(f32 ax, f32 ay, f32 az, f32 bx, f32 by, f32 bz) {
    int i;
    // tile centres are in the level's scaled units, door positions in world units
    ax *= inv_level_scale; ay *= inv_level_scale; az *= inv_level_scale;
    bx *= inv_level_scale; by *= inv_level_scale; bz *= inv_level_scale;
    for (i = 0; i < sNumLocked; i++) {
        f32 dx = bx - ax, dz = bz - az, l2 = dx * dx + dz * dz, t, px, pz, ex, ez;
        f32 y = (ay + by) * 0.5f;
        if (fabsf(sLockY[i] - y) > 250.0f) continue; // another floor
        t = l2 > 1.0f ? ((sLockX[i] - ax) * dx + (sLockZ[i] - az) * dz) / l2 : 0.0f;
        if (t < 0.0f) t = 0.0f;
        if (t > 1.0f) t = 1.0f;
        px = ax + dx * t; pz = az + dz * t;
        ex = sLockX[i] - px; ez = sLockZ[i] - pz;
        if (ex * ex + ez * ez < 70.0f * 70.0f) return 1; // a door is ~120-200 wide
    }
    return 0;
}

static int nav_slot(StandTile *t, int insert) {
    u32 h = ((u32) t >> 3) * 2654435761u >> 19; // 13 bits
    int k;
    for (k = 0; k < NAV_CAP; k++) {
        int i = (h + k) & (NAV_CAP - 1);
        if (sNavGen[i] != sGen) { // empty in this search
            if (!insert) return -1;
            sNavGen[i] = sGen;
            sNavKey[i] = t;
            return i;
        }
        if (sNavKey[i] == t) return i;
    }
    return -1;
}
static void nav_reset(void) {
    // a new search: bump the generation instead of clearing 32 KB
    if (++sGen == 0) { memset(sNavGen, 0, sizeof(sNavGen)); sGen = 1; }
}

// Point to walk to from `from` toward `goal`: the middle of the edge into the
// next tile on the shortest tile path. Returns 0 if no path was found.
static f32 sNavDist[NAV_CAP];
static f32 sNavF[NAV_CAP]; // A*: cost so far + straight-line estimate to the goal
static u8 sNavDone[NAV_CAP];
static s16 sHeap[NAV_CAP];
static int sHeapN;
static void heap_push(int slot) {
    int i = sHeapN++;
    while (i > 0) {
        int p = (i - 1) >> 1;
        if (sNavF[sHeap[p]] <= sNavF[slot]) break;
        sHeap[i] = sHeap[p]; i = p;
    }
    sHeap[i] = slot;
}
static int heap_pop(void) {
    int top = sHeap[0], last = sHeap[--sHeapN], i = 0;
    for (;;) {
        int c = i * 2 + 1;
        if (c >= sHeapN) break;
        if (c + 1 < sHeapN && sNavF[sHeap[c + 1]] < sNavF[sHeap[c]]) c++;
        if (sNavF[sHeap[c]] >= sNavF[last]) break;
        sHeap[i] = sHeap[c]; i = c;
    }
    if (sHeapN > 0) sHeap[i] = last;
    return top;
}
static void tile_centre(StandTile *t, f32 *x, f32 *y, f32 *z) {
    int n = tile_points(t), i; *x = *y = *z = 0.0f;
    for (i = 0; i < n; i++) { *x += t->points[i].x; *y += t->points[i].y; *z += t->points[i].z; }
    if (n) { *x /= n; *y /= n; *z /= n; }
}

// Can a player walk from tile `t` over its edge `i` into the next tile?
// Asks the game's own movement test (the one the player's moves go through,
// with the player's height), so ledges, too-high steps and low gaps are
// caught; cached per link.
static f32 sBotHeight = 0.0f, sBotA30 = 30.0f;
static u32 sWalkKey[16384];
static s8 sWalkVal[16384];
volatile int gc_bot_phase;
static int link_walkable(StandTile *t, int i, StandTile *nb) {
    u32 key = ((u32) t * 2654435761u) ^ (u32) i ^ ((u32) nb << 7);
    u32 h = (key * 2654435761u) >> 18; // 14 bits
    f32 ax, ay, az, bx, by, bz, ex, ez, sx, sz, tx, tz;
    int n = tile_points(t), j = (i + 1) % n, r;
    StandTile *tile = t;
    if (sWalkKey[h] == key && sWalkVal[h] != 0) return sWalkVal[h] > 0;
    tile_centre(t, &ax, &ay, &az);
    tile_centre(nb, &bx, &by, &bz);
    ex = (t->points[i].x + t->points[j].x) * 0.5f;
    ez = (t->points[i].z + t->points[j].z) * 0.5f;
    // from just inside this tile to just inside the next one
    sx = (ex + (ax - ex) * 0.15f) * inv_level_scale; sz = (ez + (az - ez) * 0.15f) * inv_level_scale;
    tx = (ex + (bx - ex) * 0.25f) * inv_level_scale; tz = (ez + (bz - ez) * 0.25f) * inv_level_scale;
    gc_bot_phase = 50;
    r = stanTestLineUnobstructed(&tile, sx, sz, tx, tz, 0, sBotHeight, sBotA30, 0.0f, 1.0f) != 0;
    gc_bot_phase = 51;
    sWalkKey[h] = key; sWalkVal[h] = r ? 1 : -1;
    return r;
}

// Every floor tile a bot can reach (gathered once a level, breadth first over
// the tile links): the places bots roam between, so they use all the routes.
#define ROAM_CAP 3072
static StandTile *sRoam[ROAM_CAP];
static int sRoamN;
static StandTile *sRoamLevel;
static void roam_collect(StandTile *start) {
    int head = 0, i;
    sRoamN = 0;
    nav_reset();
    if (start == NULL) return;
    if (nav_slot(start, 1) < 0) return;
    sRoam[sRoamN++] = start;
    while (head < sRoamN && sRoamN < ROAM_CAP - 16) {
        StandTile *t = sRoam[head++];
        int n = tile_points(t);
        for (i = 0; i < n; i++) {
            StandTile *nb = tile_link(t, i);
            if (nb == NULL || (u32) nb < 0x80000000u || (u32) nb >= 0x81800000u) continue;
            if (nav_slot(nb, 0) >= 0) continue;
            if (sNumLocked) {
                // places behind a locked door are no place to roam to
                f32 ax, ay, az, bx, by, bz;
                tile_centre(t, &ax, &ay, &az);
                tile_centre(nb, &bx, &by, &bz);
                if (through_locked_door(ax, ay, az, bx, by, bz)) continue;
            }
            if (nav_slot(nb, 1) < 0) break;
            sRoam[sRoamN++] = nb;
        }
    }
    nav_reset();
}
// Shared map memory, so bots spread over the whole map: the map is cut into
// 800-unit areas, each holding when any player was last there, when shots
// were last fired there, and which bot is heading there now.
#define AREA_N 512
#define AREA_SIZE 800.0f
static u32 sAreaSeen[4][AREA_N], sAreaShot[AREA_N]; // seen: per bot, its own exploring
static s8 sAreaHeading[AREA_N];   // bot slot heading there + 1, or 0
static int sCurBotSlot;           // the bot being run now
static StandTile *sAreaLevel;
static int area_of(f32 x, f32 z) {
    s32 cx = (s32) floorf(x / AREA_SIZE), cz = (s32) floorf(z / AREA_SIZE);
    return (int) ((u32) (cx * 73856093 ^ cz * 19349663) % AREA_N);
}
static void area_reset_if_new_level(void) {
    if (sAreaLevel != standTileStart) {
        sAreaLevel = standTileStart;
        memset(sAreaSeen, 0, sizeof(sAreaSeen));
        memset(sAreaShot, 0, sizeof(sAreaShot));
        memset(sAreaHeading, 0, sizeof(sAreaHeading));
    }
}
static void area_mark_seen(int slot, f32 x, f32 z) { sAreaSeen[slot & 3][area_of(x, z)] = sNavClock | 1; }
static void area_mark_shot(f32 x, f32 z) { sAreaShot[area_of(x, z)] = sNavClock | 1; }

// A roam goal: a random reachable tile, preferring ones well away from here
// (and from where the bot came from) so routes across the map get used.
static StandTile *roam_pick(f32 mx, f32 mz, f32 *ox, f32 *oz) {
    StandTile *best = NULL;
    f32 bestscore = -1.0f;
    int k;
    if (sRoamN == 0) return NULL;
    int besta = -1;
    for (k = 0; k < 14; k++) {
        StandTile *t = sRoam[rnd() % sRoamN];
        f32 x, y, z, dx, dz, d, score, stale, shot;
        int a;
        tile_centre(t, &x, &y, &z);
        x *= inv_level_scale; z *= inv_level_scale;
        dx = x - mx; dz = z - mz;
        d = sqrtf(dx * dx + dz * dz);
        a = area_of(x, z);
        // places this bot hasn't been for a while come first (up to 40 s),
        // so over a match it gets round the whole map (only its own visits
        // count: where the others are is where the fights are) ...
        stale = sAreaSeen[sCurBotSlot & 3][a] ? (f32) (sNavClock - sAreaSeen[sCurBotSlot & 3][a]) : 2400.0f;
        if (stale > 2400.0f) stale = 2400.0f;
        score = stale * 0.8f;
        // ... but not too far off: a fight is never more than a short walk
        score += (d > 2500.0f ? 2500.0f - (d - 2500.0f) * 0.5f : d) * 0.6f;
        // shots fired there lately: go and join in (fading over 15 s)
        {
            // (the area itself and the ones around it: a fight spreads)
            int ox2, oz2;
            s32 cx = (s32) floorf(x / AREA_SIZE), cz = (s32) floorf(z / AREA_SIZE);
            f32 hot = 0.0f;
            for (ox2 = -1; ox2 <= 1; ox2++) {
                for (oz2 = -1; oz2 <= 1; oz2++) {
                    int a2 = area_of((cx + ox2) * AREA_SIZE + 1.0f, (cz + oz2) * AREA_SIZE + 1.0f);
                    if (sAreaShot[a2] && sNavClock - sAreaShot[a2] < 900) {
                        shot = (f32) (900 - (sNavClock - sAreaShot[a2]));
                        if (ox2 || oz2) shot *= 0.6f;
                        if (shot > hot) hot = shot;
                    }
                }
            }
            score += hot * 4.0f;
        }
        // another bot is already on its way there: go somewhere else
        if (sAreaHeading[a] && sAreaHeading[a] != sCurBotSlot + 1) score -= 900.0f;
        if (d < 600.0f) score -= 3000.0f; // not right here
        score += rndf() * 600.0f;
        if (score > bestscore) { bestscore = score; best = t; besta = a; *ox = x; *oz = z; }
    }
    if (besta >= 0) {
        int a;
        for (a = 0; a < AREA_N; a++) if (sAreaHeading[a] == sCurBotSlot + 1) sAreaHeading[a] = 0;
        sAreaHeading[besta] = (s8) (sCurBotSlot + 1);
    }
    return best;
}

// Shortest walk (by distance, not tile count) from `from` to `goal` over the
// floor tiles; returns the point to walk to next. Dijkstra over tile centres.
static int nav_step(StandTile *from, StandTile *goal, f32 fx, f32 fz, f32 gx, f32 gz, f32 *ox, f32 *oz, StandTile **next_out) {
    int found = -1, i, n, start, pops = 0;
    if (from == NULL || goal == NULL) return 0;
    if (from == goal) {
        // same tile (tiles are convex): walk straight at it
        *ox = gx; *oz = gz;
        if (next_out) *next_out = NULL;
        return 1;
    }
    nav_reset();
    start = nav_slot(from, 1);
    sNavParent[start] = -1; sNavDist[start] = 0.0f; sNavDone[start] = 0; sNavF[start] = 0.0f;
    sHeapN = 0; heap_push(start);
    gc_bot_phase = 60;
    while (sHeapN > 0 && pops < 4000) { // (big maps: Complex, Caverns, the solo levels)
        int cur = heap_pop();
        StandTile *t = sNavKey[cur];
        f32 cx, cy, cz;
        if (sNavDone[cur]) continue;
        sNavDone[cur] = 1; pops++;
        if (t == goal) { found = cur; break; }
        tile_centre(t, &cx, &cy, &cz);
        n = tile_points(t);
        for (i = 0; i < n; i++) {
            StandTile *nb = tile_link(t, i);
            int slot;
            f32 nx, ny, nz, cost;
            if (nb == NULL || (u32) nb < 0x80000000u || (u32) nb >= 0x81800000u) continue;
            if (!link_walkable(t, i, nb)) continue;
            if (nav_blocked(t, nb)) continue;
            tile_centre(nb, &nx, &ny, &nz);
            if (sNumLocked && through_locked_door(cx, cy, cz, nx, ny, nz)) continue;
            cost = sNavDist[cur] + sqrtf((nx - cx) * (nx - cx) + (nz - cz) * (nz - cz) + (ny - cy) * (ny - cy));
            slot = nav_slot(nb, 0);
            if (slot < 0) {
                slot = nav_slot(nb, 1);
                if (slot < 0) continue;
                sNavDone[slot] = 0;
            } else if (sNavDone[slot] || sNavDist[slot] <= cost) {
                continue;
            }
            sNavDist[slot] = cost; sNavParent[slot] = cur;
            {
                f32 hx = gx / inv_level_scale - nx, hz = gz / inv_level_scale - nz;
                sNavF[slot] = cost + sqrtf(hx * hx + hz * hz);
            }
            if (sHeapN < NAV_CAP - 1) heap_push(slot);
        }
    }
    gc_bot_phase = 61;
#ifdef GC_DEBUG
    { static int n; if ((n++ % 20) == 0) SYS_Report("NAVSTEP %s pops %d heap %d\n", found < 0 ? "FAIL" : "ok", pops, sHeapN); }
#endif
    if (found < 0) return 0;
    {
        // the tile corridor, start to goal
        static StandTile *path[96];
        int np = 0, k;
        f32 lx[96], lz[96], rx[96], rz[96];
        int c = found, total = 0;
        // the whole chain goal -> start (it can be longer than we keep), then
        // the first stretch of it from the start: that's where we walk next
        while (c >= 0 && total < NAV_CAP) { sNavQueue[total++] = (s16) c; c = sNavParent[c]; }
        for (k = total - 1; k >= 0 && np < 96; k--) path[np++] = sNavKey[sNavQueue[k]];
        if (next_out) *next_out = np > 1 ? path[1] : NULL;
        if (np < 2) return 0;
        // portals between consecutive tiles, as left/right points seen walking
        // along the corridor, pulled in a little from the corners
        {
            int nport = 0, cut = 0;
            f32 h0 = 0.0f, endx = gx, endz = gz;
            if (total > np) {
                // corridor cut short: aim for the last tile we kept
                f32 qx, qy, qz; tile_centre(path[np - 1], &qx, &qy, &qz);
                endx = qx * inv_level_scale; endz = qz * inv_level_scale;
            }
            {
                f32 t0x, t0z; tile_centre(path[0], &t0x, &h0, &t0z); (void) t0x; (void) t0z;
            }
            for (k = 0; k + 1 < np && nport < 95 && !cut; k++) {
                StandTile *a = path[k], *bb = path[k + 1];
                int na = tile_points(a), e;
                for (e = 0; e < na; e++) {
                    if (tile_link(a, e) == bb) {
                        int e2 = (e + 1) % na;
                        f32 p0x = a->points[e].x * inv_level_scale, p0z = a->points[e].z * inv_level_scale;
                        f32 p1x = a->points[e2].x * inv_level_scale, p1z = a->points[e2].z * inv_level_scale;
                        f32 acx, acy, acz, ex = p1x - p0x, ez = p1z - p0z, el = sqrtf(ex * ex + ez * ez), sh;
                        tile_centre(a, &acx, &acy, &acz);
                        acx *= inv_level_scale; acz *= inv_level_scale;
                        // pull the ends in by up to 35 units (the player's width)
                        sh = el > 90.0f ? 35.0f / el : 0.38f;
                        p0x += ex * sh; p0z += ez * sh; p1x -= ex * sh; p1z -= ez * sh;
                        // order: from the centre of `a` looking across the edge,
                        // which end is on the left?
                        {
                            f32 mxp = (p0x + p1x) * 0.5f - acx, mzp = (p0z + p1z) * 0.5f - acz;
                            f32 cr = mxp * (p0z - acz) - mzp * (p0x - acx);
                            if (cr > 0.0f) { lx[nport] = p0x; lz[nport] = p0z; rx[nport] = p1x; rz[nport] = p1z; }
                            else { lx[nport] = p1x; lz[nport] = p1z; rx[nport] = p0x; rz[nport] = p0z; }
                        }
                        nport++;
                        // the string-pulling is 2-D: floors above or below (a
                        // switchback ramp) would look like a straight line, so
                        // only pull through the stretch at our own height and
                        // end at the first portal where the floor rises or falls
                        {
                            f32 ey = (a->points[e].y + a->points[e2].y) * 0.5f;
                            if (fabsf(ey - h0) * inv_level_scale > 45.0f) {
                                cut = 1;
                                endx = (lx[nport - 1] + rx[nport - 1]) * 0.5f;
                                endz = (lz[nport - 1] + rz[nport - 1]) * 0.5f;
                                nport--; // replaced by its midpoint as the end
                            }
                        }
                        break;
                    }
                }
            }
            // end portal: the goal point, or the foot of the slope
            lx[nport] = rx[nport] = endx; lz[nport] = rz[nport] = endz; nport++;
            // simple stupid funnel: the first corner of the taut string path
            {
                f32 ax = fx, az = fz, flx = lx[0], flz = lz[0], frx = rx[0], frz = rz[0];
                int il = 0, ir = 0, q;
#define TRI2(ax_, az_, bx_, bz_, cx_, cz_) (((bx_) - (ax_)) * ((cz_) - (az_)) - ((cx_) - (ax_)) * ((bz_) - (az_)))
                for (q = 1; q < nport; q++) {
                    // right side
                    if (TRI2(ax, az, frx, frz, rx[q], rz[q]) <= 0.0f) {
                        if ((ax == frx && az == frz) || TRI2(ax, az, flx, flz, rx[q], rz[q]) > 0.0f) {
                            frx = rx[q]; frz = rz[q]; ir = q;
                        } else {
                            *ox = flx; *oz = flz; return 1; // left corner is the first turn
                        }
                    }
                    // left side
                    if (TRI2(ax, az, flx, flz, lx[q], lz[q]) >= 0.0f) {
                        if ((ax == flx && az == flz) || TRI2(ax, az, frx, frz, lx[q], lz[q]) < 0.0f) {
                            flx = lx[q]; flz = lz[q]; il = q;
                        } else {
                            *ox = frx; *oz = frz; return 1;
                        }
                    }
                }
#undef TRI2
                (void) il; (void) ir;
                *ox = endx; *oz = endz; // straight line to the end
                return 1;
            }
        }
    }
}

// Is this bot holding a real weapon? (Multiplayer starts everyone unarmed.)
extern PropRecord *g_ActivePropsHead;
static int bot_armed(int slot) {
    extern s32 get_cur_playernum(void);
    extern void set_cur_player(s32);
    extern s32 getCurrentPlayerWeaponId(s32);
    extern s32 bondwalkItemHasAmmo(ITEM_IDS item);
    s32 prev = get_cur_playernum(), w, ammo;
    set_cur_player(slot);
    w = getCurrentPlayerWeaponId(0); // GUNRIGHT is 0
    // a gun with no ammo left is no weapon: go and find another one (picking
    // a weapon up also gives its ammo) instead of chasing people with it
    ammo = w > ITEM_FIST ? bondwalkItemHasAmmo((ITEM_IDS) w) : 0;
    set_cur_player(prev);
    return w > ITEM_FIST && w != ITEM_TRIGGER && ammo; // fists ("slappers") are what everyone starts with
}

// The nearest weapon lying on the floor.
// a weapon a bot failed to reach (on a ledge it can't climb): left alone a while
static PropRecord *sSkipWeapon[4];
static u32 sSkipWeaponUntil[4];
// (sCurBotSlot is declared with the area memory, above)
static PropRecord *nearest_weapon(f32 x, f32 y, f32 z) {
    PropRecord *p, *best = NULL;
    f32 bd = 1e30f;
    int guard = 0;
    for (p = g_ActivePropsHead; p != NULL && guard < 2000; p = p->next, guard++) {
        f32 dx, dz, dy, d;
        if (p->type != PROP_TYPE_WEAPON || p->parent != NULL || p->stan == NULL) continue;
        if (p == sSkipWeapon[sCurBotSlot & 3] && sSkipWeaponUntil[sCurBotSlot & 3] > sNavClock) continue;
        dx = p->pos.x - x; dz = p->pos.z - z; dy = p->pos.y - y;
        d = dx * dx + dz * dz + dy * dy * 4.0f; // prefer our own floor
        if (d < bd) { bd = d; best = p; }
    }
    return best;
}

static s8 clamp_stick(f32 v) {
    if (v > 80.0f) v = 80.0f;
    if (v < -80.0f) v = -80.0f;
    return (s8) v;
}

static void bot_menu(int slot, struct Bot *b, BotPad *pad) {
    if (current_menu != MENU_MP_CHAR_SELECT) {
        b->menu_phase = 0;
        return;
    }
    if (b->menu_phase == 0) {
        b->menu_moves = rnd() % 12;
        b->menu_wait = 20 + rnd() % 30 + slot * 10;
        b->menu_phase = 1;
    }
    if (b->menu_wait > 0) {
        b->menu_wait--;
        return;
    }
    if (b->menu_moves > 0) {
        // press right every other poll period, release in between
        if ((b->tick & 7) == 0) {
            pad->button |= 0x0100; // R_JPAD
            b->menu_moves--;
        }
        return;
    }
    if (b->menu_phase == 1 && (b->tick & 7) == 0) {
        pad->button |= BTN_A;
        b->menu_phase = 2;
    }
}

// ===========================================================================
// Weapon brain: how each kind of weapon is used.
// ===========================================================================
enum {
    WC_MELEE,    // slappers, knife, taser: close in
    WC_PISTOL,   // PP7, DD44, Klobb...: aimed shots, middle range
    WC_AUTO,     // KF7, ZMG, D5K, AR33, RCP90, laser: bursts
    WC_SHOTGUN,  // shotgun, auto shotgun: up close
    WC_POWER,    // Cougar Magnum, Golden Gun: one careful shot at a time
    WC_SNIPER,   // sniper rifle: long range, zoom in, single shots
    WC_ROCKET,   // rocket launcher: middle-long range, never up close
    WC_GLAUNCH,  // grenade launcher: lobbed, bounces, middle range
    WC_GRENADE,  // hand grenades: lobbed, middle range
    WC_KNIFE,    // throwing knives: short-middle range, slight lob
    WC_PROX,     // proximity mines: planted where people walk
    WC_REMOTE,   // remote mines: planted, set off when someone is near
    WC_TIMED,    // timed mines: thrown at people, then run
    WC_COUNT
};
typedef struct {
    f32 rmin;   // never fire closer than this (own blast)
    f32 rbest;  // the distance to fight from
    f32 rmax;   // no use beyond this
    s16 gap;    // single shots: ticks between shots (0 = bursts)
    f32 win;    // aim must be within this many degrees (0 = the usual window)
} WeaponPlay;
static const WeaponPlay sWPlay[WC_COUNT] = {
    /* MELEE   */ {    0.0f,   60.0f,   110.0f,  0, 0.0f },
    /* PISTOL  */ {    0.0f,  550.0f,  2500.0f,  0, 0.0f },
    /* AUTO    */ {    0.0f,  450.0f,  3000.0f,  0, 0.0f },
    /* SHOTGUN */ {    0.0f,  220.0f,   700.0f, 14, 0.0f },
    /* POWER   */ {    0.0f,  700.0f,  3500.0f, 22, 2.5f },
    /* SNIPER  */ {    0.0f, 1600.0f,  9000.0f, 30, 1.2f },
    /* ROCKET  */ {  450.0f, 1200.0f,  4000.0f, 70, 4.0f },
    /* GLAUNCH */ {  380.0f,  900.0f,  1800.0f, 40, 6.0f },
    /* GRENADE */ {  320.0f,  750.0f,  1300.0f, 60, 7.0f },
    /* KNIFE   */ {    0.0f,  400.0f,  1100.0f, 18, 4.0f },
    /* PROX    */ {  250.0f,  400.0f,   600.0f, 60, 8.0f },
    /* REMOTE  */ {  250.0f,  400.0f,   600.0f, 60, 8.0f },
    /* TIMED   */ {  260.0f,  450.0f,   700.0f, 90, 8.0f },
};
static int weapon_class(s32 w) {
    switch (w) {
    case ITEM_UNARMED: case ITEM_FIST: case ITEM_KNIFE: case ITEM_TASER: return WC_MELEE;
    case ITEM_THROWKNIFE: return WC_KNIFE;
    case ITEM_WPPK: case ITEM_WPPKSIL: case ITEM_TT33: case ITEM_SILVERWPPK: case ITEM_GOLDWPPK: return WC_PISTOL;
    case ITEM_SKORPION: case ITEM_AK47: case ITEM_UZI: case ITEM_MP5K: case ITEM_MP5KSIL:
    case ITEM_SPECTRE: case ITEM_M16: case ITEM_FNP90: case ITEM_LASER: return WC_AUTO;
    case ITEM_SHOTGUN: case ITEM_AUTOSHOT: return WC_SHOTGUN;
    case ITEM_RUGER: case ITEM_GOLDENGUN: return WC_POWER;
    case ITEM_SNIPERRIFLE: return WC_SNIPER;
    case ITEM_ROCKETLAUNCH: return WC_ROCKET;
    case ITEM_GRENADELAUNCH: return WC_GLAUNCH;
    case ITEM_GRENADE: return WC_GRENADE;
    case ITEM_PROXIMITYMINE: return WC_PROX;
    case ITEM_REMOTEMINE: return WC_REMOTE;
    case ITEM_TIMEDMINE: return WC_TIMED;
    default: return WC_PISTOL;
    }
}
static int class_is_mine(int c) { return c == WC_PROX || c == WC_REMOTE || c == WC_TIMED; }
static int class_is_blast(int c) { return c == WC_ROCKET || c == WC_GLAUNCH || c == WC_GRENADE || class_is_mine(c); }

// What the bot is carrying, with ammo (the game's own inventory).
static int bot_has(int slot, s32 item) {
    extern s32 get_cur_playernum(void);
    extern void set_cur_player(s32);
    extern s32 bondinvHasInvItem(s32);
    extern s32 bondwalkItemHasAmmo(ITEM_IDS item);
    s32 prev = get_cur_playernum(), r;
    set_cur_player(slot);
    r = bondinvHasInvItem(item);
    if (r) {
        // guns: the game's own ammo test; thrown things (mines, grenades,
        // knives) have no clip, so count what's left in the inventory
        extern s32 check_cur_player_ammo_amount_in_inventory(s32);
        extern s32 get_ammo_type_for_weapon(s32);
        s32 at = get_ammo_type_for_weapon(item);
        r = bondwalkItemHasAmmo((ITEM_IDS) item) || (at > 0 && check_cur_player_ammo_amount_in_inventory(at) > 0);
    }
    set_cur_player(prev);
    return r;
}
static s32 bot_weapon(int slot) {
    extern s32 get_cur_playernum(void);
    extern void set_cur_player(s32);
    extern s32 getCurrentPlayerWeaponId(s32);
    s32 prev = get_cur_playernum(), w;
    set_cur_player(slot);
    w = getCurrentPlayerWeaponId(0);
    set_cur_player(prev);
    return w;
}
static void bot_switch_to(int slot, s32 item) {
    extern s32 get_cur_playernum(void);
    extern void set_cur_player(s32);
    extern void gunRequestHandWeaponChange(s32, s32, s32);
    s32 prev = get_cur_playernum();
    set_cur_player(slot);
    gunRequestHandWeaponChange(0, item, 0); // as cycling to it with A would
    set_cur_player(prev);
}

// How good a weapon is at this distance (0 = useless or unsafe).
static f32 weapon_rating(s32 item, f32 dist, int visible) {
    int c = weapon_class(item);
    if (item == ITEM_TRIGGER || item == ITEM_WATCHLASER || item <= ITEM_FIST) {
        // the remote-mine detonator is no gun: never fight with it
        return item == ITEM_TRIGGER ? 0.0f : (visible && dist < 110.0f ? 1.0f : 0.2f);
    }
    const WeaponPlay *w = &sWPlay[c];
    static const f32 power[WC_COUNT] = {
        /* MELEE */ 1.0f, /* PISTOL */ 3.0f, /* AUTO */ 5.0f, /* SHOTGUN */ 6.0f,
        /* POWER */ 6.5f, /* SNIPER */ 5.5f, /* ROCKET */ 8.0f, /* GLAUNCH */ 7.0f,
        /* GRENADE */ 5.5f, /* KNIFE */ 3.0f, /* PROX */ 2.0f, /* REMOTE */ 2.0f, /* TIMED */ 5.0f };
    f32 r = power[c];
    if (!visible) {
        // nobody in sight: hold something good for whatever comes round the
        // corner (mines get used by the planting logic, not drawn for this)
        if (class_is_mine(c)) return 0.5f;
        if (c == WC_SNIPER) return 3.0f;
        return r;
    }
    if (dist < w->rmin) return 0.0f;           // would blow ourselves up
    if (c == WC_MELEE && dist > w->rmax) return 0.2f;
    if (dist > w->rmax) r *= 0.3f;
    // at its best range, full marks; falling off either side
    {
        f32 off = fabsf(dist - w->rbest) / (w->rbest + 300.0f);
        r *= off > 1.0f ? 0.4f : 1.0f - off * 0.6f;
    }
    if (c == WC_SNIPER && dist < 700.0f) r *= 0.4f; // no time to line up close shots
    if (c == WC_SHOTGUN && dist > 900.0f) r *= 0.3f;
    return r;
}
static const s32 sAllWeapons[] = {
    ITEM_ROCKETLAUNCH, ITEM_GRENADELAUNCH, ITEM_GOLDENGUN, ITEM_AUTOSHOT, ITEM_SHOTGUN, ITEM_RUGER,
    ITEM_SNIPERRIFLE, ITEM_FNP90, ITEM_M16, ITEM_AK47, ITEM_LASER, ITEM_SPECTRE, ITEM_MP5K, ITEM_MP5KSIL,
    ITEM_UZI, ITEM_SKORPION, ITEM_GRENADE, ITEM_GOLDWPPK, ITEM_SILVERWPPK, ITEM_TT33, ITEM_WPPKSIL, ITEM_WPPK,
    ITEM_THROWKNIFE, ITEM_TIMEDMINE, ITEM_REMOTEMINE, ITEM_PROXIMITYMINE, ITEM_KNIFE, ITEM_TASER,
};
// The best weapon we carry for this distance (ITEM_NOTHING if what we hold is fine).
static s32 pick_weapon(int slot, struct Bot *b, f32 dist, int visible) {
    f32 cur = weapon_rating(b->weapon, dist, visible), best = cur * 1.25f; // a margin: don't flip-flop
    s32 bw = ITEM_NOTHING;
    unsigned k;
    if (b->weapon <= ITEM_FIST || b->weapon == ITEM_TRIGGER) best = 0.5f;
    for (k = 0; k < sizeof(sAllWeapons) / sizeof(sAllWeapons[0]); k++) {
        s32 it = sAllWeapons[k];
        f32 r;
        if (it == b->weapon) continue;
        r = weapon_rating(it, dist, visible);
        if (r > best && bot_has(slot, it)) { best = r; bw = it; }
    }
    return bw;
}

// Mines on the map, as the bots know them: the ones they planted, and any
// they can see lying armed (anyone can see a mine stuck on a wall).
#define BOT_MINES 32
static struct { f32 x, y, z; s8 owner; s8 kind; u32 when; PropRecord *prop; } sMines[BOT_MINES];
static int sNumMines;
static StandTile *sMinesLevel;
static void mines_note(f32 x, f32 y, f32 z, int owner, int kind, PropRecord *prop) {
    int i, slot = -1;
    u32 oldest = 0xffffffffu;
    for (i = 0; i < sNumMines; i++) {
        f32 dx = sMines[i].x - x, dz = sMines[i].z - z;
        if (dx * dx + dz * dz < 40.0f * 40.0f) { if (prop) sMines[i].prop = prop; return; }
    }
    if (sNumMines < BOT_MINES) slot = sNumMines++;
    else for (i = 0; i < BOT_MINES; i++) if (sMines[i].when < oldest) { oldest = sMines[i].when; slot = i; }
    sMines[slot].x = x; sMines[slot].y = y; sMines[slot].z = z;
    sMines[slot].owner = (s8) owner; sMines[slot].kind = (s8) kind; sMines[slot].when = sNavClock; sMines[slot].prop = prop;
}
// Once a second: find the mines lying on the map (a planted mine is a
// weapon prop of a mine type that is armed: its timer runs), forget the
// ones that went off.
static void mines_scan(void) {
    PropRecord *p;
    int guard = 0, i;
    if (sMinesLevel != standTileStart) { sMinesLevel = standTileStart; sNumMines = 0; }
    for (i = 0; i < sNumMines; i++) sMines[i].kind |= 0x40; // not seen yet
    for (p = g_ActivePropsHead; p != NULL && guard < 3000; p = p->next, guard++) {
        WeaponObjRecord *w;
        if (p->type != PROP_TYPE_WEAPON || p->parent != NULL || p->weapon == NULL) continue;
        w = p->weapon;
        if (w->weaponnum != ITEM_PROXIMITYMINE && w->weaponnum != ITEM_REMOTEMINE && w->weaponnum != ITEM_TIMEDMINE) continue;
        // (in multiplayer mines never lie about as pick-ups, they come in ammo
        // crates: a mine on the floor is a planted one, whatever its timer)
        for (i = 0; i < sNumMines; i++) {
            f32 dx = sMines[i].x - p->pos.x, dz = sMines[i].z - p->pos.z;
            if (dx * dx + dz * dz < 120.0f * 120.0f) { sMines[i].kind &= ~0x40; sMines[i].x = p->pos.x; sMines[i].y = p->pos.y; sMines[i].z = p->pos.z; sMines[i].prop = p; break; }
        }
        if (i == sNumMines) mines_note(p->pos.x, p->pos.y, p->pos.z, -1, weapon_class(w->weaponnum), p);
    }
    // a mine not seen any more has gone off (or been picked up): drop it,
    // but keep the ones we planted a moment ago (their prop may not be found yet)
    for (i = 0; i < sNumMines; ) {
        // gone: one the scan had found and can't any more (it went off), or
        // a stranger's that's no longer seen; our own planted mines may be
        // stuck to a wall or a door, where the scan doesn't find them, so
        // those stay remembered (for 3 minutes) until we set them off
        if ((sMines[i].kind & 0x40) && ((sMines[i].prop != NULL) || (sMines[i].owner < 0 && sNavClock - sMines[i].when > 90)
                                        || sNavClock - sMines[i].when > 60 * 180)) { sMines[i] = sMines[--sNumMines]; continue; }
        sMines[i].kind &= ~0x40;
        i++;
    }
}
// Is there a proximity mine (anyone's) within r of here?
static int mine_near(f32 x, f32 z, f32 r) {
    int i;
    for (i = 0; i < sNumMines; i++) {
        f32 dx = sMines[i].x - x, dz = sMines[i].z - z;
        if (sMines[i].kind != WC_TIMED && dx * dx + dz * dz < r * r) return 1;
    }
    return 0;
}

// Good places for a mine: in front of doors (everyone goes through them) and
// on the weapon and ammo spawns (everyone goes for them).
#define MINE_SPOTS 48
static f32 sSpotX[MINE_SPOTS], sSpotY[MINE_SPOTS], sSpotZ[MINE_SPOTS];
static StandTile *sSpotStan[MINE_SPOTS];
static int sNumSpots;
static StandTile *sSpotsLevel;
static void mine_spots_collect(void) {
    PropRecord *p;
    int guard = 0;
    sNumSpots = 0;
    for (p = g_ActivePropsHead; p != NULL && guard < 3000 && sNumSpots < MINE_SPOTS; p = p->next, guard++) {
        int ok = 0;
        if (p->stan == NULL) continue;
        if (p->type == PROP_TYPE_DOOR && p->door != NULL) {
            extern bool doorIsPadlockFree(DoorRecord *door);
            ok = p->door->keyflags == 0 && doorIsPadlockFree(p->door);
        } else if (p->type == PROP_TYPE_WEAPON && p->parent == NULL && p->weapon != NULL && p->weapon->timer == -1) {
            s32 wn = p->weapon->weaponnum;
            ok = wn != ITEM_PROXIMITYMINE && wn != ITEM_REMOTEMINE && wn != ITEM_TIMEDMINE;
        }
        if (!ok) continue;
        sSpotX[sNumSpots] = p->pos.x; sSpotY[sNumSpots] = p->pos.y; sSpotZ[sNumSpots] = p->pos.z;
        sSpotStan[sNumSpots] = p->stan;
        sNumSpots++;
    }
#ifdef GC_DEBUG
    SYS_Report("MINESPOTS %d\n", sNumSpots);
#endif
}
// A spot to plant a mine: not too far, not already mined, not where we stand.
static int mine_spot_pick(f32 mx, f32 my, f32 mz) {
    int k, best = -1;
    f32 bs = -1.0f;
    if (sSpotsLevel != standTileStart) { sSpotsLevel = standTileStart; mine_spots_collect(); }
    for (k = 0; k < 8 && sNumSpots > 0; k++) {
        int i = rnd() % sNumSpots;
        f32 dx = sSpotX[i] - mx, dz = sSpotZ[i] - mz, d = sqrtf(dx * dx + dz * dz), sc;
        if (fabsf(sSpotY[i] - my) > 400.0f && d > 1500.0f) continue;
        if (d < 300.0f || d > 2500.0f) continue;
        if (mine_near(sSpotX[i], sSpotZ[i], 450.0f)) continue;
        sc = 2500.0f - d + rndf() * 800.0f;
        if (sc > bs) { bs = sc; best = i; }
    }
    return best;
}

// Look up / down (C-up / C-down) towards a pitch, in degrees above level.
// Which way C-up moves the view is learned, as with the turning stick.
static void aim_pitch(struct Bot *b, struct player *me, BotPad *pad, f32 want) {
    // In the game's default controls C-up looks down and C-down looks up
    // (vv_verta: degrees, above level positive); measured, not guessed.
    f32 err = want - me->vv_verta;
    (void) b;
    if (err > 2.5f) pad->button |= BTN_CDOWN;
    else if (err < -2.5f) pad->button |= BTN_CUP;
}
// How far above level to aim a lobbed weapon to reach `dist`.
static f32 lob_pitch(int c, f32 dist) {
    switch (c) {
    case WC_GRENADE: return dist < 300.0f ? 0.0f : (dist - 300.0f) * (32.0f / 1000.0f);
    case WC_GLAUNCH: return dist < 400.0f ? 0.0f : (dist - 400.0f) * (20.0f / 1400.0f);
    case WC_KNIFE:   return dist * (6.0f / 1000.0f);
    case WC_TIMED: case WC_PROX: case WC_REMOTE: return dist * (12.0f / 600.0f);
    default: return 0.0f;
    }
}

// The item an ammo box of this type hands over to someone who hasn't got it.
static s32 ammo_box_item(s32 ammo) {
    switch (ammo) {
    case AMMO_GRENADE: return ITEM_GRENADE;
    case AMMO_REMOTEMINE: return ITEM_REMOTEMINE;
    case AMMO_PROXMINE: return ITEM_PROXIMITYMINE;
    case AMMO_TIMEDMINE: return ITEM_TIMEDMINE;
    case AMMO_KNIFE: return ITEM_THROWKNIFE;
    default: return ITEM_NOTHING;
    }
}
// A weapon on the floor, not far off, clearly better than the one in hand.
static PropRecord *better_weapon_near(f32 x, f32 y, f32 z, s32 have) {
    PropRecord *p, *best = NULL;
    f32 cur = weapon_rating(have, 2000.0f, 0), bs = cur * 1.3f + 0.5f;
    int guard = 0;
    for (p = g_ActivePropsHead; p != NULL && guard < 2000; p = p->next, guard++) {
        f32 dx, dz, dy, d2, r;
        if (p->type == PROP_TYPE_OBJ && p->obj != NULL && (p->obj->type == PROPDEF_MAGAZINE || p->obj->type == PROPDEF_AMMO) && p->parent == NULL && p->stan != NULL) {
            // mines, grenades and throwing knives come in ammo crates (the
            // multiplayer weapon set fills the crate after each such slot), and
            // a crate hands the item to someone who hasn't got it: fetch it
            s32 it = ITEM_NOTHING;
            if (p->obj->type == PROPDEF_MAGAZINE) {
                it = ammo_box_item(((AmmoCrateRecord *) p->obj)->ammoType);
            } else {
                int k2;
                MultiAmmoCrateRecord *mc = (MultiAmmoCrateRecord *) p->obj;
                for (k2 = 0; k2 < AMMOTYPE_GLOBAL_MAX && it == ITEM_NOTHING; k2++) {
                    if (mc->slots[k2].quantity > 0) {
                        s32 i3 = ammo_box_item(k2 + 1);
                        if (i3 != ITEM_NOTHING && !bot_has(sCurBotSlot, i3)) it = i3;
                    }
                }
            }
            if (it == ITEM_NOTHING || bot_has(sCurBotSlot, it)) continue;
            if (p == sSkipWeapon[sCurBotSlot & 3] && sSkipWeaponUntil[sCurBotSlot & 3] > sNavClock) continue;
            dx = p->pos.x - x; dz = p->pos.z - z; dy = p->pos.y - y;
            d2 = dx * dx + dz * dz + dy * dy * 4.0f;
            if (d2 > 2600.0f * 2600.0f || mine_near(p->pos.x, p->pos.z, 200.0f)) continue;
            r = bs + 1.2f - sqrtf(d2) / 2600.0f;
            if (r > bs) { bs = r; best = p; }
            continue;
        }
        if (p->type != PROP_TYPE_WEAPON || p->parent != NULL || p->stan == NULL || p->weapon == NULL) continue;
        if (p->weapon->timer != -1) continue;                 // a pick-up's timer is -1 (else: a planted mine)
        if (p == sSkipWeapon[sCurBotSlot & 3] && sSkipWeaponUntil[sCurBotSlot & 3] > sNavClock) continue;
        if (p->weapon->weaponnum == have) continue;
        dx = p->pos.x - x; dz = p->pos.z - z; dy = p->pos.y - y;
        d2 = dx * dx + dz * dz + dy * dy * 4.0f;
        if (d2 > 2600.0f * 2600.0f) continue;
        if (mine_near(p->pos.x, p->pos.z, 200.0f)) continue;   // someone mined it
        r = weapon_rating(p->weapon->weaponnum, 2000.0f, 0);
        {
            // the set's special weapon (mines, grenades, launchers, the sniper
            // rifle, the shotguns, the magnum): worth fetching whenever we have
            // none, so the bots get to use it, not just their starting gun
            int c = weapon_class(p->weapon->weaponnum);
            if (class_is_mine(c) || c == WC_ROCKET || c == WC_GLAUNCH || c == WC_GRENADE || c == WC_SNIPER
                || c == WC_SHOTGUN || c == WC_POWER || c == WC_KNIFE) {
                if (bot_has(sCurBotSlot, p->weapon->weaponnum)) continue;
                if (r < bs + 1.2f - sqrtf(d2) / 2600.0f) r = bs + 1.2f - sqrtf(d2) / 2600.0f;
            }
        }
        r -= sqrtf(d2) / 2600.0f;                              // nearer is better
        if (r > bs) { bs = r; best = p; }
    }
    return best;
}

static void bot_game(int slot, struct Bot *b, BotPad *pad) {
    sCurBotSlot = slot;
    struct player *me = g_playerPointers[slot];
    struct player *tgt = NULL;
    f32 best = 1e30f;
    int i, n = getPlayerCount();
    f32 mx, mz, my;
    f32 skill_err = gc_bot_skill == 0 ? 14.0f : gc_bot_skill == 1 ? 7.0f : 3.0f;
    int reaction = gc_bot_skill == 0 ? 30 : gc_bot_skill == 1 ? 16 : 7;

    if (me == NULL || me->prop == NULL) {
        return;
    }
    if (!alive(me)) {
        // respawn
        if ((b->tick % 40) == 0) {
            pad->button |= BTN_Z;
        }
        b->seen_frames = 0;
        return;
    }
    mx = me->prop->pos.x;
    my = me->prop->pos.y;
    mz = me->prop->pos.z;
    {
        // was hit since last tick? (checked against last_health below)
        static f32 prev[4];
        b->last_health = prev[slot];
        prev[slot] = me->bondhealth;
    }
    {
        // the player's collision size, for the walkability test; and a new
        // level means a new floor, so forget what we learned about the old one
        static StandTile *level;
        f32 rad;
        extern void bondviewGetCollisionRadius(PropRecord *, f32 *, f32 *, f32 *);
        if (level != standTileStart) { level = standTileStart; memset(sWalkKey, 0, sizeof(sWalkKey)); sNumBlocks = 0; sNumLocked = 0; sLockScan = sNavClock - 1000; sRoamLevel = NULL;
            {
                // new match: deal the bots personalities, a different mix each
                // time (three bots never all get the same one)
                int k, first = rnd() % PERS_COUNT;
                for (k = 1; k < 4; k++) { sBots[k].pers = (first + k - 1) % PERS_COUNT; sBots[k].hold_ticks = 0; sBots[k].mine_spot = -1; sBots[k].det_phase = 0; sBots[k].flee_ticks = 0; }
#ifdef GC_DEBUG
                SYS_Report("BOTPERS %s %s %s\n", sPersName[sBots[1].pers], sPersName[sBots[2].pers], sPersName[sBots[3].pers]);
#endif
            }
        }
        // which doors are locked (rescanned every 5 s: a door's state can change)
        if (sNavClock - sLockScan >= 300) { sLockScan = sNavClock; scan_locked_doors(); }
        if (sRoamLevel != standTileStart && me->prop->stan != NULL) { sRoamLevel = standTileStart; roam_collect(me->prop->stan); }
        bondviewGetCollisionRadius(me->prop, &rad, &sBotHeight, &sBotA30);
    }
#ifdef GC_DEBUG
#ifdef GC_NAVDUMP
extern int sprintf(char *, const char *, ...);
    static int sNavDumped;
    if (slot == 1 && !sNavDumped && me->prop->stan != NULL && (sNavDumped = 1)) {
        // dump the whole floor graph reachable from here, once
        int head = 0, tail = 0, i, n;
        nav_reset();
        sNavQueue[tail++] = nav_slot(me->prop->stan, 1);
        SYS_Report("NAVSCALE %f\n", inv_level_scale);
        while (head < tail && tail < NAV_CAP - 16) {
            StandTile *t = sNavKey[sNavQueue[head++]];
            char line[400]; int o = 0;
            n = tile_points(t);
            o += sprintf(line + o, "NT %x", (u32) t);
            for (i = 0; i < n; i++) {
                StandTile *nb = tile_link(t, i);
                o += sprintf(line + o, " %d,%d,%d,%x,%d", t->points[i].x, t->points[i].y, t->points[i].z, (u32) nb, nb ? link_walkable(t, i, nb) : 0);
                if (nb && (u32) nb >= 0x80000000u && (u32) nb < 0x81800000u && nav_slot(nb, 0) < 0) {
                    int sl = nav_slot(nb, 1); if (sl >= 0) sNavQueue[tail++] = sl;
                }
            }
            SYS_Report("%s\n", line);
        }
        SYS_Report("NAVDONE %d\n", tail);
    }
#endif
    if (slot == 1 && b->tick > 1700 && b->tick < 2400 && (b->tick % 50) == 0) {
        StandTile *t = me->prop->stan; int q, nq = tile_points(t);
        SYS_Report("TILE %p n %d\n", t, nq);
        for (q = 0; q < nq; q++) {
            StandTile *nb = tile_link(t, q);
            SYS_Report("  pt %d %d %d %d link %p\n", q, t->points[q].x, t->points[q].y, t->points[q].z, nb);
            if (nb) { int r, nr = tile_points(nb); for (r = 0; r < nr; r++) SYS_Report("    nb %p pt %d %d %d %d link %p\n", nb, r, nb->points[r].x, nb->points[r].y, nb->points[r].z, tile_link(nb, r)); }
        }
    }
    if (slot == 1 && (b->tick % 15) == 0 && b->tick < 3000) {
        { static f32 lx, lz; f32 ddx = me->prop->pos.x - lx, ddz = me->prop->pos.z - lz; SYS_Report("TRACE t %u pos %.0f %.0f %.0f th %.0f mv %.0f tile %p from %p next %p nav %d %.0f %.0f np %d\n", b->tick, me->prop->pos.x, me->prop->pos.y, me->prop->pos.z, me->vv_theta, sqrtf(ddx*ddx+ddz*ddz), me->prop->stan, b->nav_from, b->nav_next, b->nav_ok, b->nav_x, b->nav_z, b->nav_noprog); lx = me->prop->pos.x; lz = me->prop->pos.z; }
    }
    if (slot == 1 && (b->tick % 120) == 60) {
        f32 th = me->vv_theta;
        if (g_playerPointers[0] && g_playerPointers[0]->prop) SYS_Report("NAVDBG me %.0f %.0f %.0f tgt %.0f %.0f %.0f nav %d %.0f %.0f theta %.0f\n", me->prop->pos.x, me->prop->pos.y, me->prop->pos.z, g_playerPointers[0]->prop->pos.x, g_playerPointers[0]->prop->pos.y, g_playerPointers[0]->prop->pos.z, b->nav_ok, b->nav_x, b->nav_z, me->vv_theta);
        SYS_Report("PROBE theta %f p50 %d p150 %d p400 %d p1000 %d back400 %d stan %p\n", th, probe(me, th, 50.0f), probe(me, th, 150.0f), probe(me, th, 400.0f), probe(me, th, 1000.0f), probe(me, th + 180.0f, 400.0f), me->prop->stan);
    }
    if ((b->tick % 1800) == 900) {
        int q;
        for (q = 0; q < n; q++) {
            struct player *o = g_playerPointers[q];
            SYS_Report("BOTSEE %d->%d o %p prop %p hp %f stan %p pos %f %f %f\n", slot, q, o, o ? o->prop : NULL, o ? o->bondhealth : -1.0f, (o && o->prop) ? o->prop->stan : NULL, (o && o->prop) ? o->prop->pos.x : 0.0f, (o && o->prop) ? o->prop->pos.y : 0.0f, (o && o->prop) ? o->prop->pos.z : 0.0f);
        }
    }
#endif

    // Pick a target: someone in sight beats someone merely close (as a
    // player would turn on whoever is shooting at them), the current target
    // is kept unless another is much better, and one we've chased for long
    // without ever seeing (another floor we can't find the way to) is dropped
    // for a while.
    if (b->skip_ticks > 0) b->skip_ticks--;
    for (i = 0; i < n; i++) {
        struct player *o = g_playerPointers[i];
        f32 dx, dz, d;
        if (i == slot || !alive(o) || o->prop == NULL) {
            continue;
        }
        if (b->skip_ticks > 0 && i == b->skip_target) {
            continue;
        }
        dx = o->prop->pos.x - mx;
        dz = o->prop->pos.z - mz;
        d = dx * dx + dz * dz;
        if (fabsf(o->prop->pos.y - my) < 180.0f && d < 6000.0f * 6000.0f && line_clear(me, mx, mz, o->prop->pos.x, o->prop->pos.z)
            && (i == b->target || d < 350.0f * 350.0f || fabsf(wrap180(bearing_to(dx, dz) - me->vv_theta)) <= 75.0f)) {
            d *= 0.05f; // in view: that's who to fight
        } else {
            d *= fabsf(o->prop->pos.y - my) >= 180.0f ? 6.0f : 3.0f; // out of sight
        }
        if (i == b->target) {
            d *= 0.7f; // keep the current target unless another is much better
        }
        if (d < best) {
            best = d;
            tgt = o;
            if (b->target != i) b->unseen_ticks = 0;
            b->target = i;
        }
    }

    {
        f32 theta = me->vv_theta;
#ifdef GC_DEBUG
        { static int n; if (n++ < 4) SYS_Report("BOT %d theta %f pos %f %f\n", slot, theta, mx, mz); }
#endif
        f32 want = theta;
        f32 fwd = 0.0f, side = 0.0f;
        int visible = 0;
        f32 dist = 0.0f;

        if (tgt != NULL) {
            f32 dx = tgt->prop->pos.x - mx, dz = tgt->prop->pos.z - mz;
            dist = sqrtf(dx * dx + dz * dz);
            want = bearing_to(dx, dz);
            // how fast the target is moving across our view (smoothed), so the
            // turn can keep up with a strafing target instead of trailing it
            {
                f32 r = wrap180(want - b->prev_tb);
                if (fabsf(r) > 20.0f) r = 0.0f; // new target or a respawn
                b->tb_rate = b->tb_rate * 0.6f + r * 0.4f;
                b->prev_tb = want;
            }
            // the floor test is 2-D: a target on the floor above or below would
            // pass it, so it also has to be at roughly the same height
            visible = fabsf(tgt->prop->pos.y - my) < 180.0f && line_clear(me, mx, mz, tgt->prop->pos.x, tgt->prop->pos.z);
            // eyes in front, not all round: someone behind us is only noticed
            // close up, while already being fought, or when they hurt us
            if (visible && b->seen_frames == 0 && dist > 350.0f && fabsf(wrap180(want - theta)) > 75.0f) {
                if (me->bondhealth < b->last_health - 0.001f) {
                    // shot from behind: turn to face it (a player would)
                } else {
                    visible = 0;
                    if (b->mem_ticks <= 0) { b->mem_stan = tgt->prop->stan; b->mem_x = tgt->prop->pos.x; b->mem_z = tgt->prop->pos.z; b->mem_ticks = 0; }
                }
            }
            (void) my;
        }

        // walking over a weapon picks it up for a person; the game's own test
        // also wants the exact floor tile the weapon was put on, which a bot
        // can miss by a hair (weapons on crates and tables), so a bot standing
        // on top of one picks it up the same way a player would
        if (!b->armed && b->goal_weapon != NULL && b->goal_weapon->type == PROP_TYPE_WEAPON && b->goal_weapon->parent == NULL) {
            PropRecord *w = b->goal_weapon;
            f32 wx = w->pos.x - mx, wz = w->pos.z - mz, wy = w->pos.y - my;
            if (wx * wx + wz * wz < 70.0f * 70.0f && wy > -220.0f && wy < 120.0f) {
                extern s32 get_cur_playernum(void);
                extern void set_cur_player(s32);
                extern s32 propPickupByPlayer(PropRecord *, s32);
                s32 prev = get_cur_playernum();
                set_cur_player(slot);
                propPickupByPlayer(w, TRUE);
                set_cur_player(prev);
                b->goal_weapon = NULL;
                b->armed_check = 0;
            }
        }
        if (--b->armed_check <= 0) {
            gc_bot_phase = 80;
            b->armed_check = 30; b->armed = bot_armed(slot);
            b->weapon = bot_weapon(slot);
            b->wclass = weapon_class(b->weapon);
            if (b->switch_cool <= 0 && b->det_phase == 0) {
                // the right tool for the distance (planting mines aside)
                s32 nw = (b->mine_spot >= 0 && class_is_mine(b->wclass)) ? ITEM_NOTHING : pick_weapon(slot, b, tgt != NULL ? dist : 2000.0f, visible);
                if (nw != ITEM_NOTHING) {
#ifdef GC_DEBUG
                    SYS_Report("BOTSWITCH %d from %d to %d dist %.0f vis %d\n", slot, b->weapon, nw, tgt != NULL ? dist : -1.0f, visible);
#endif
                    bot_switch_to(slot, nw);
                    b->switch_cool = 60 * 2;
                    b->armed_check = 20; // look again once it's drawn
                }
            }
#ifdef GC_DEBUG
            if ((b->tick % 1800) < 30) { PropRecord *q; int cnt[16] = {0}, g = 0; for (q = g_ActivePropsHead; q && g < 3000; q = q->next, g++) { if (q->type < 16) cnt[q->type]++; if (q->type == PROP_TYPE_WEAPON) SYS_Report("  WPN %p par %p stan %p %.0f %.0f %.0f wnum %d timer %d\n", q, q->parent, q->stan, q->pos.x, q->pos.y, q->pos.z, q->weapon ? q->weapon->weaponnum : -1, q->weapon ? q->weapon->timer : -9); } for (q = g_ActivePropsHead; q && g < 6000; q = q->next, g++) if (q->type == PROP_TYPE_OBJ && q->obj) SYS_Report("  OBJ type %d ammo %d at %.0f %.0f %.0f stan %p\n", q->obj->type, q->obj->type == PROPDEF_MAGAZINE ? ((AmmoCrateRecord *) q->obj)->ammoType : -1, q->pos.x, q->pos.y, q->pos.z, q->stan); SYS_Report("PROPCOUNT %d %d %d %d %d %d %d %d\n", cnt[0], cnt[1], cnt[2], cnt[3], cnt[4], cnt[5], cnt[6], cnt[7]); }
            if ((b->tick % 600) == 300 && b->goal_weapon) SYS_Report("BOTFETCH %d going for weapon %d\n", slot, b->goal_weapon->weapon ? b->goal_weapon->weapon->weaponnum : -1);
            if ((b->tick % 150) < 30) { PropRecord *w = nearest_weapon(mx, my, mz); if (w) { extern f32 bondviewGetPlayerPitchRadians(void); extern s32 get_cur_playernum(void); extern void set_cur_player(s32); s32 pv = get_cur_playernum(); f32 pitch; set_cur_player(slot); pitch = bondviewGetPlayerPitchRadians(); set_cur_player(pv); SYS_Report("PICK pitch %f mystan %p wstan %p\n", pitch, me->prop->stan, w->stan); }
                SYS_Report("ARMED bot %d armed %d weapon %p at %.0f %.0f %.0f me %.0f %.0f %.0f dist %.0f vis %d goal %p nav %d\n", slot, b->armed, w, w ? w->pos.x : 0.0f, w ? w->pos.y : 0.0f, w ? w->pos.z : 0.0f, mx, my, mz, dist, visible, b->goal, b->nav_ok); }
#endif
        }
        // unarmed: a weapon not far off beats slapping at someone across the room
        if (visible && !b->armed && dist > 400.0f) {
            PropRecord *w = nearest_weapon(mx, my, mz);
            if (w != NULL) {
                f32 wx = w->pos.x - mx, wz = w->pos.z - mz;
                if (wx * wx + wz * wz < 1200.0f * 1200.0f) visible = 0;
            }
        }
        if (tgt != NULL && visible) {
            // remember where they were, to look there once they slip away
            b->mem_stan = tgt->prop->stan; b->mem_x = tgt->prop->pos.x; b->mem_z = tgt->prop->pos.z;
            b->mem_ticks = 60 * (gc_bot_skill == 2 ? 12 : gc_bot_skill == 1 ? 8 : 5);
            if (b->pers == PERS_HUNTER) b->mem_ticks += b->mem_ticks / 2;
            else if (b->pers == PERS_CAMPER) b->mem_ticks /= 2;
            b->hold_ticks = 0;
        }
        if (tgt != NULL) {
            if (visible) {
                b->unseen_ticks = 0;
            } else if (++b->unseen_ticks > 60 * (b->pers == PERS_HUNTER ? 45 : b->pers == PERS_CAMPER ? 10 : 25) && n > 2) {
                // 25 s of chasing without a sight of them: try someone else
                b->skip_target = b->target;
                b->skip_ticks = 60 * 20;
                b->unseen_ticks = 0;
            }
        }
        if (visible) {
            b->seen_frames++;
            if ((b->tick % 30) == 0) {
                b->aim_err = (rndf() * 2.0f - 1.0f) * skill_err;
            }
            // the miss is a sideways distance at the target, not a fixed
            // angle: close up a sloppy aim still hits, far off it doesn't
            {
                f32 lateral = b->aim_err * 6.0f; // easy ~84, normal ~42, hard ~18 units
                want += atan2f(lateral, dist > 50.0f ? dist : 50.0f) * (180.0f / 3.14159265f);
            }
            if (b->armed) {
                {
                    // each weapon has its distance; the personality shifts it
                    const WeaponPlay *wp = &sWPlay[b->wclass];
                    f32 best = wp->rbest;
                    if (b->pers == PERS_RUSHER) best *= 0.7f;
                    else if (b->pers == PERS_CAMPER) best *= 1.4f;
                    else if (b->pers == PERS_HUNTER) best *= 0.9f;
                    if (best < wp->rmin + 150.0f) best = wp->rmin + 150.0f;
                    if (dist < wp->rmin + 60.0f) fwd = -80.0f;             // too close for this weapon: back off
                    else if (dist > best * 1.5f) fwd = 80.0f;
                    else if (dist > best * 1.1f) fwd = 45.0f;
                    else if (dist < best * 0.6f) fwd = -50.0f;
                    else fwd = b->pers == PERS_CAMPER ? 0.0f : 15.0f;
                    if (b->wclass == WC_SNIPER && b->aim_hold > 0) fwd = 0.0f; // stand still for the shot
                }
            } else {
                fwd = dist > 60.0f ? 80.0f : 0.0f; // no gun: close in and slap
            }
#ifdef GC_DEBUG
            b->dbg_vis++;
#endif
            if (b->strafe_frames <= 0) {
                b->strafe_frames = 30 + rnd() % 60;
                b->strafe_dir = (rnd() & 1) ? 1 : -1;
            }
            b->strafe_frames--;
            side = b->strafe_dir;
        } else {
            b->seen_frames = 0;
            fwd = 80.0f;
            // Out of sight: walk the level's waypoint graph toward the target
            // (the same graph GoldenEye's guards path along).
            {
                // what to walk to: a weapon first if we have none (multiplayer
                // starts unarmed and slapping only works up close), else the target
                PropRecord *goal = NULL;
                if (!b->armed) {
                    // stick with the weapon we're going for while it's still there
                    PropRecord *w = b->goal_weapon;
                    if (w == NULL || w->type != PROP_TYPE_WEAPON || w->parent != NULL || w->stan == NULL) {
                        w = nearest_weapon(mx, my, mz);
                    }
                    b->goal_weapon = w;
                    if (w != NULL) goal = w;
                } else if (!visible) {
                    // armed, nobody about: a better gun lying near (the rocket
                    // launcher, the sniper rifle...) is worth the walk
                    PropRecord *w = b->goal_weapon;
                    if (w == NULL || (w->type != PROP_TYPE_WEAPON && w->type != PROP_TYPE_OBJ) || w->parent != NULL || w->stan == NULL
                        || (b->tick % 30) == (u32) slot) {
                        gc_bot_phase = 81;
                        w = better_weapon_near(mx, my, mz, b->weapon);
                        gc_bot_phase = 82;
#ifdef GC_DEBUG
                        if (w != NULL) SYS_Report("BOTFETCH %d has %d going for %d\n", slot, b->weapon, w->weapon ? w->weapon->weaponnum : -1);
#endif
                    }
                    b->goal_weapon = w;
                    if (w != NULL) goal = w;
                } else {
                    b->goal_weapon = NULL;
                }
                b->goal = goal;
            }
            // Where to walk when nobody is in sight (no seeing through walls):
            // a weapon if unarmed; else where the target was last seen or
            // heard while that memory lasts; else roam the level.
            StandTile *gstan = NULL;
            f32 ggx = 0.0f, ggz = 0.0f;
            // a weapon we haven't reached in 20 s is somewhere we can't get to:
            // leave it for a while
            if (b->goal != NULL && b->goal == b->goal_seen) {
                if (++b->goal_ticks > 60 * 20) {
                    sSkipWeapon[slot & 3] = b->goal;
                    sSkipWeaponUntil[slot & 3] = sNavClock + 60 * 40;
                    b->goal = b->goal_weapon = NULL;
                    b->goal_ticks = 0;
                }
            } else {
                b->goal_seen = b->goal;
                b->goal_ticks = 0;
            }
            if (b->goal != NULL) {
                gstan = b->goal->stan; ggx = b->goal->pos.x; ggz = b->goal->pos.z;
#ifdef GC_DEBUG
                { f32 qx = b->goal->pos.x - mx, qz = b->goal->pos.z - mz;
                  if (qx * qx + qz * qz < 60.0f * 60.0f && (b->tick % 30) == 0)
                      SYS_Report("BOTATGOAL %d type %d objtype %d goal y %.0f me y %.0f has-remote %d\n", slot, b->goal->type, b->goal->obj ? b->goal->obj->type : -1, b->goal->pos.y, my, bot_has(slot, ITEM_REMOTEMINE)); }
#endif
            } else {
                if (b->mem_ticks > 0) {
                    b->mem_ticks--;
                    {
                        f32 qx = b->mem_x - mx, qz = b->mem_z - mz;
                        if (qx * qx + qz * qz < 150.0f * 150.0f) b->mem_ticks = 0; // got there: nobody
                    }
                }
                // now and then a bot hears a fight or footsteps and heads that way
                if (--b->hunch_timer <= 0) {
                    b->hunch_timer = 60 * (gc_bot_skill == 2 ? 4 : gc_bot_skill == 1 ? 7 : 12) + rnd() % 240;
                    int chance = gc_bot_skill == 2 ? 85 : gc_bot_skill == 1 ? 65 : 40;
                    if (b->pers == PERS_HUNTER) chance += 15;
                    else if (b->pers == PERS_CAMPER) chance -= 30;
                    if (tgt != NULL && (rnd() % 100) < chance) {
                        b->mem_stan = tgt->prop->stan; b->mem_x = tgt->prop->pos.x; b->mem_z = tgt->prop->pos.z;
                        b->mem_ticks = 60 * 10;
                    }
                }
                // alone too long (15 s without a sight of anyone): no more
                // exploring, head for where someone was last seen
                if (b->mem_ticks <= 0 && tgt != NULL && b->unseen_ticks > 60 * 15 && (b->unseen_ticks % (60 * 5)) == 0) {
                    b->mem_stan = tgt->prop->stan; b->mem_x = tgt->prop->pos.x; b->mem_z = tgt->prop->pos.z;
                    b->mem_ticks = 60 * 8;
                }
                if (b->mem_ticks > 0 && b->mem_stan != NULL) {
                    gstan = b->mem_stan; ggx = b->mem_x; ggz = b->mem_z;
                } else {
                    f32 qx = b->roam_x - mx, qz = b->roam_z - mz;
                    int arrived = b->roam_stan != NULL && qx * qx + qz * qz < 160.0f * 160.0f;
                    if (arrived && b->pers == PERS_CAMPER && b->hold_ticks == 0) {
                        b->hold_ticks = 60 * 6 + rnd() % (60 * 8); // a camper holds the spot 6-14 s
                    }
                    if (b->hold_ticks > 1) {
                        b->hold_ticks--;
                    } else if (b->roam_stan == NULL || --b->roam_ticks <= 0 || arrived) {
                        b->hold_ticks = 0;
                        b->roam_stan = roam_pick(mx, mz, &b->roam_x, &b->roam_z);
                        b->roam_ticks = 60 * 25;
                        b->tile_timer = 0;
                    }
                    gstan = b->roam_stan; ggx = b->roam_x; ggz = b->roam_z;
                }
            }
#ifdef GC_DEBUG
            if ((b->tick % 120) == 0) SYS_Report("BOTGOAL %d %s pos %.0f %.0f goal %.0f %.0f mem %d hunch %d tgt %d\n", slot, b->goal ? "weapon" : (b->mem_ticks > 0 && b->mem_stan) ? "memory" : "roam", mx, mz, ggx, ggz, b->mem_ticks, b->hunch_timer, b->target);
#endif
            gc_bot_phase = 77;
            if (!visible && b->det_phase == 0) {
                // carrying proximity or remote mines and nobody about: take one
                // to a door or a weapon spawn and plant it (at most 3 down at once)
                int mines_out = 0, i2;
                s32 mine_item = bot_has(slot, ITEM_PROXIMITYMINE) ? ITEM_PROXIMITYMINE : bot_has(slot, ITEM_REMOTEMINE) ? ITEM_REMOTEMINE : ITEM_NOTHING;
                for (i2 = 0; i2 < sNumMines; i2++) if (sMines[i2].owner == slot) mines_out++;
#ifdef GC_TEST_NOPLANT
                mine_item = ITEM_NOTHING;
#endif
                if (b->mine_spot < 0 && mine_item != ITEM_NOTHING && mines_out < 3 && (b->tick % 60) == (u32) slot * 7) {
                    b->mine_spot = mine_spot_pick(mx, my, mz);
                    b->mine_ticks = 0;
                }
                if (b->mine_spot >= 0) {
                    if (mine_item == ITEM_NOTHING || ++b->mine_ticks > 60 * 25 || mine_near(sSpotX[b->mine_spot], sSpotZ[b->mine_spot], 300.0f)) {
                        b->mine_spot = -1; // out of mines, took too long, or someone beat us to it
                    } else {
                        if (!class_is_mine(b->wclass) && b->switch_cool <= 0) {
                            bot_switch_to(slot, mine_item);
                            b->switch_cool = 60 * 2;
                            b->armed_check = 20;
                        }
                        gstan = sSpotStan[b->mine_spot]; ggx = sSpotX[b->mine_spot]; ggz = sSpotZ[b->mine_spot];
                        b->hold_ticks = 0;
                    }
                }
            } else if (visible) {
                b->mine_spot = -1; // fight first
            }
            if (b->hold_ticks > 1 && !visible) {
                // camper holding its spot: stand and look slowly left and right
                gstan = NULL;
                want = theta + (((b->tick / 150) & 1) ? 25.0f : -25.0f);
                fwd = 0.0f;
            }
            if (gstan != NULL) {
                // (the guards' waypoint graph was tried first, but its lookup
                // costs tens of milliseconds a call on the big levels, and the
                // multiplayer-only maps have none: the floor tiles cover all)
                b->nav_pad = -1;
                if (b->nav_pad < 0) {
                    // no waypoint graph (multiplayer maps): path over the floor tiles
                    // plan on entering a new tile, when the point is reached, or
                    // every half second (Dijkstra over the whole map isn't free)
                    // spread the planning over frames: one bot per frame, each
                    // at most every 12 frames (or when it walks onto a new tile)
                    --b->tile_timer;
                    if ((sNavClock % 3) == (u32) (slot - 1) && (b->tile_timer <= 0 || (me->prop->stan != b->nav_from && b->tile_timer < 8))) {
                        b->tile_timer = 12;
                        StandTile *nx = NULL;
                        StandTile *src = me->prop->stan;
                        // close to the edge we were heading for: plan on from the
                        // tile beyond it, so the target point moves on ahead of us

                        b->nav_ok = nav_step(src, gstan, mx, mz, ggx, ggz, &b->nav_x, &b->nav_z, &nx);
                        if (!b->nav_ok && src != me->prop->stan) {
                            src = me->prop->stan;
                            b->nav_ok = nav_step(src, gstan, mx, mz, ggx, ggz, &b->nav_x, &b->nav_z, &nx);
                        }
                        b->nav_from = me->prop->stan; b->nav_next = nx;
                        // (no corner cutting: the 2-D line test misses some walls,
                        // while the edge of the tile the bot is on is always reachable)
#ifdef GC_DEBUG
                        if (b->nav_ok) b->dbg_navok++;
#endif
                    }
                    if (b->nav_ok) {
                        f32 px = b->nav_x - mx, pz = b->nav_z - mz;
                        f32 d2 = px * px + pz * pz;
                        f32 dd = sqrtf(d2);
                        // no progress toward the next edge for a second: that
                        // link can't be crossed (ledge, rail, gap): avoid it
                        if (b->nav_from != me->prop->stan || dd < b->nav_best - 15.0f || b->nav_best == 0.0f) {
                            b->nav_best = dd; b->nav_noprog = 0;
                        } else if (b->nav_noprog == 45 || b->nav_noprog == 130) {
                            // something in the way (a pillar, a crate): side-step it
                            b->nav_noprog++;
                            b->unstick_frames = 18 + rnd() % 12;
                            b->unstick_dir = (rnd() & 1) ? 1 : -1;
                        } else if (++b->nav_noprog > 150) {
#ifdef GC_DEBUG
                            if (b->nav_from && b->nav_next) { f32 ax, ay, az, bx, by, bz; tile_centre(b->nav_from, &ax, &ay, &az); tile_centre(b->nav_next, &bx, &by, &bz); SYS_Report("NOPROG bot %d pos %.0f %.0f %.0f nav %.0f %.0f from %.0f %.0f %.0f next %.0f %.0f %.0f\n", slot, mx, my, mz, b->nav_x, b->nav_z, ax * inv_level_scale, ay * inv_level_scale, az * inv_level_scale, bx * inv_level_scale, by * inv_level_scale, bz * inv_level_scale); }
#endif
#ifdef GC_DEBUG
                            b->dbg_stuck++;
#endif
                            // that link can't be crossed after all (a rail, a ledge,
                            // a crate the floor doesn't know of): plan around it,
                            // and give up on a weapon we can't get to
                            if (b->nav_from && b->nav_next) nav_block(b->nav_from, b->nav_next);
                            if (b->goal_weapon != NULL && b->goal == b->goal_weapon) {
                                sSkipWeapon[slot & 3] = b->goal_weapon;
                                sSkipWeaponUntil[slot & 3] = sNavClock + 60 * 30;
                                b->goal_weapon = NULL;
                            }
                            b->roam_stan = NULL; // and pick another place to roam to
                            b->nav_noprog = 0; b->nav_best = 0.0f; b->tile_timer = 0;
                        }
                        if (d2 < 60.0f * 60.0f) {
                            if (me->prop->stan == b->nav_from && b->nav_next != NULL && b->nav_next != b->nav_from) {
                                // at the edge but still on this tile (the corridor's
                                // turning point sits on the edge): step across it,
                                // into the next tile, before planning again
                                f32 qx, qy, qz;
                                tile_centre(b->nav_next, &qx, &qy, &qz);
                                b->nav_x = qx * inv_level_scale; b->nav_z = qz * inv_level_scale;
                                b->tile_timer = 20;
                                b->nav_best = 0.0f;
                            } else {
                                b->tile_timer = 0; // reached it: plan the next step
                            }
                        }
                        want = bearing_to(px, pz);
                        if (d2 < 160.0f * 160.0f && fabsf(wrap180(want - theta)) > 50.0f) {
                            fwd = 0.0f; // close and facing away: turn on the spot, don't orbit
                        }
                    }
                }
                if (b->nav_pad >= 0) {
                    coord3d *pp = &g_CurrentSetup.pads[b->nav_pad].pos;
                    f32 px = pp->x - mx, pz = pp->z - mz;
                    if (px * px + pz * pz < 90.0f * 90.0f) {
                        b->nav_timer = 0; // reached it: pick the next one
                    }
                    want = bearing_to(px, pz);
                }
            }
            // steer around walls: if the way ahead is blocked, try angles either side
            // (on a planned path this is for pillars and props, which the floor
            // tiles don't know about)
            f32 pd = 220.0f;
            if (b->nav_ok) {
                // only look as far as the point we're walking to: the wall
                // beyond a doorway must not turn us away from the doorway
                f32 qx = b->nav_x - mx, qz = b->nav_z - mz, qd = sqrtf(qx * qx + qz * qz);
                pd = qd < pd ? qd : pd;
            }
            // (the floor-line test fails across the steps of a ramp, so on a
            // planned path it isn't used: no-progress recovery handles props)
            // on a planned path the floor tiles know nothing of crates and
            // pillars: once we stop getting closer, feel our way round them
            if (b->nav_ok && b->nav_noprog > 30) pd = pd < 160.0f ? pd : 160.0f;
            if ((!b->nav_ok || b->nav_noprog > 30) && pd > 40.0f && !probe(me, want, pd)) {
                static const f32 tries[6] = { 35.0f, -35.0f, 70.0f, -70.0f, 110.0f, -110.0f };
                int k;
                for (k = 0; k < 6; k++) {
                    if (probe(me, want + tries[k], pd)) {
                        want += tries[k];
                        break;
                    }
                }
                if (k == 6) {
                    want += 180.0f;
                }
            }
        }

        // feelers: keep clear of walls all the time, not only when the way
        // straight ahead is shut (fighting and strafing too)
        // (a planned tile path is already clear of walls: only steer with the
        // feelers while fighting or when there is no path)
        if ((fwd > 0.0f || side != 0.0f) && (visible || !b->nav_ok)) {
            int l = probe(me, want + 30.0f, 260.0f), r = probe(me, want - 30.0f, 260.0f), c = probe(me, want, 200.0f);
            if (visible) {
                // fighting: keep the sights on the target (the heading is the
                // aim); dodge walls with the strafe and by not walking into them
                if (!c && fwd > 0.0f) fwd = 0.0f;
            } else if (!c && !l && !r) {
                b->backup_frames = 12 + rnd() % 10;
            } else if (!l && r) {
                want -= 25.0f; // wall on the left of the heading: ease right
            } else if (!r && l) {
                want += 25.0f;
            } else if (!c) {
                want += (b->strafe_dir >= 0 ? 45.0f : -45.0f);
            }
#ifdef GC_DEBUG
            if (!c) b->dbg_wall++;
#endif
            if (side != 0.0f) {
                // where strafing takes us (learned once, below), and is it open?
                // the floor test is a thin line, so also look a little ahead and
                // behind on that side (the body is ~60 units wide)
                f32 off = b->strafe_known ? b->strafe_off : -90.0f;
                f32 sd = theta + (side > 0.0f ? off : -off);
                if (!probe(me, sd, 170.0f) || !probe(me, sd + 35.0f, 130.0f) || !probe(me, sd - 35.0f, 130.0f) || b->strafe_stuck > 6) {
                    b->strafe_dir = -b->strafe_dir; // strafing into a wall: go the other way
                    side = -side;
                    b->strafe_stuck = 0;
                    b->strafe_frames = 20 + rnd() % 30;
                }
            }
        }
        if (b->backup_frames > 0) {
            b->backup_frames--;
            fwd = -60.0f;
            if (b->backup_frames == 0) {
                b->unstick_frames = 20 + rnd() % 20;
                b->unstick_dir = (rnd() & 1) ? 1 : -1;
            }
        }

        // unstick: pushing forward but not moving
        {
            f32 moved = fabsf(mx - b->last_x) + fabsf(mz - b->last_z);
            if (b->last_side != 0.0f) {
                // strafing: learn which side C-right goes, and notice a wall
                f32 r = (theta - 90.0f) * (3.14159265f / 180.0f);
                f32 dot = (mx - b->last_x) * -sinf(r) + (mz - b->last_z) * cosf(r);
                if (fabsf(dot) > 0.8f && !b->strafe_known) {
                    b->strafe_votes += ((dot > 0.0f) == (b->last_side > 0.0f)) ? 1 : -1;
                    if (b->strafe_votes >= 6 || b->strafe_votes <= -6) {
                        b->strafe_known = 1;
                        b->strafe_off = b->strafe_votes > 0 ? -90.0f : 90.0f;
                        SYS_Report("bot: strafe right = heading %+d\n", (int) b->strafe_off);
                    }
                }
                b->strafe_stuck = fabsf(dot) < 0.6f ? b->strafe_stuck + 1 : 0;
            } else {
                b->strafe_stuck = 0;
            }
            if (fwd > 0.0f && moved < 0.5f) {
                b->still_frames++;
            } else {
                b->still_frames = 0;
            }
            // walking on the spot: pushing into a wall or a prop jiggles us
            // back and forth, which the per-tick check above doesn't see.
            // Every 3 s, if we meant to walk most of that time and got less
            // than 60 units from where we were, count it as stuck.
            if (fwd > 0.0f) b->anchor_walk++;
            if (++b->anchor_ticks >= 90) {
                f32 ax = mx - b->anchor_x, az = mz - b->anchor_z;
                if (b->anchor_walk > 60 && ax * ax + az * az < 60.0f * 60.0f) {
#ifdef GC_DEBUG
                    SYS_Report("BOTJIGGLE %d at %.0f %.0f\n", sCurBotSlot, mx, mz);
#endif
                    b->still_frames = 26;
                    b->nav_noprog += 40; // also lets the planner mark the way blocked
                    b->roam_stan = NULL;
                }
                b->anchor_x = mx; b->anchor_z = mz;
                b->anchor_ticks = 0; b->anchor_walk = 0;
            }
#ifdef GC_DEBUG
            b->dbg_dist += moved < 100.0f ? moved : 0.0f;
#endif
            b->last_x = mx;
            b->last_z = mz;

            if (b->still_frames > 25 && b->unstick_frames <= 0) {
#ifdef GC_DEBUG
                b->dbg_stuck++;
#endif
                b->unstick_frames = 25 + rnd() % 25;
                b->unstick_dir = (rnd() & 1) ? 1 : -1;
                b->still_frames = 0;
            }
            if (b->unstick_frames > 0) {
                b->unstick_frames--;
                want = theta + 90.0f * b->unstick_dir;
                side = b->unstick_dir;
                fwd = 60.0f;
            }
        }

        // learn which way stick x turns (once): theta change against stick direction
        {
            f32 dtheta = wrap180(theta - b->last_theta);
            // vote over many samples; one odd frame (respawn, knock-back) must
            // not leave the bot steering backwards for the rest of the match
            if (!b->turn_sign_known && b->last_turn != 0 && fabsf(dtheta) > 0.5f && fabsf(dtheta) < 30.0f) {
                b->turn_votes += (dtheta > 0.0f) == (b->last_turn > 0) ? 1 : -1;
                if (b->turn_votes >= 6 || b->turn_votes <= -6) {
                    b->turn_sign = b->turn_votes > 0 ? 1.0f : -1.0f;
                    b->turn_sign_known = 1;
                    SYS_Report("bot %d: stick x turn sign %d\n", slot, (int) b->turn_sign);
                }
            }
            b->last_theta = theta;
        }

        {
            f32 pitch_want = 0.0f;
            gc_bot_phase = 70;
            // planting: at the spot, face it, look down and drop the mine
            if (b->mine_spot >= 0 && !visible) {
                f32 qx = sSpotX[b->mine_spot] - mx, qz = sSpotZ[b->mine_spot] - mz;
                if (qx * qx + qz * qz < 170.0f * 170.0f) {
                    want = bearing_to(qx, qz);
                    fwd = 0.0f; side = 0.0f;
                    pitch_want = -60.0f; // steeply: onto the floor, not a crate or the door
                    if (class_is_mine(b->wclass) && fabsf(wrap180(want - theta)) < 15.0f && b->shot_cool <= 0
                        && (me->vv_verta < -45.0f || (b->mine_ticks % 90) == 89)) {
                        pad->button |= BTN_Z;
                        b->shot_cool = 40;
                        mines_note(sSpotX[b->mine_spot], sSpotY[b->mine_spot], sSpotZ[b->mine_spot], slot, b->wclass, NULL);
#ifdef GC_DEBUG
                        SYS_Report("BOTMINE %d planted %s at %.0f %.0f\n", slot, b->wclass == WC_PROX ? "proximity" : b->wclass == WC_REMOTE ? "remote" : "timed", sSpotX[b->mine_spot], sSpotZ[b->mine_spot]);
#endif
                        b->mine_spot = -1;
                        b->switch_cool = 30;
                        b->roam_stan = NULL; // and walk away from it
                    }
                }
            }
            gc_bot_phase = 71;
            // remote mines down: set one off when someone walks up to it (seen,
            // or close enough to hear), as long as we're clear of the blast
            if (b->det_phase == 0 && (b->tick & 3) == 0) {
                int i2, q;
                for (i2 = 0; i2 < sNumMines && b->det_phase == 0; i2++) {
                    f32 ex, ez, md;
                    if (sMines[i2].owner != slot || sMines[i2].kind != WC_REMOTE) continue;
                    ex = sMines[i2].x - mx; ez = sMines[i2].z - mz; md = ex * ex + ez * ez;
                    if (md < 480.0f * 480.0f) continue;
                    for (q = 0; q < n; q++) {
                        struct player *o = g_playerPointers[q];
                        f32 ox, oz, od;
                        if (q == slot || o == NULL || o->prop == NULL || !alive(o)) continue;
                        ox = o->prop->pos.x - sMines[i2].x; oz = o->prop->pos.z - sMines[i2].z;
                        od = (o->prop->pos.x - mx) * (o->prop->pos.x - mx) + (o->prop->pos.z - mz) * (o->prop->pos.z - mz);
                        if (ox * ox + oz * oz < 330.0f * 330.0f && fabsf(o->prop->pos.y - sMines[i2].y) < 250.0f
                            && ((visible && tgt == o) || od < 1500.0f * 1500.0f)) {
                            b->det_phase = 1;
#ifdef GC_DEBUG
                            SYS_Report("BOTMINE %d detonates (player %d by the mine)\n", slot, q);
#endif
                            break;
                        }
                    }
                }
            }
            gc_bot_phase = 72;
            if (b->det_phase > 0) {
                // the remote mine (or its detonator) in hand, then B held + A: boom
                s32 trig = b->weapon == ITEM_REMOTEMINE || b->weapon == ITEM_TRIGGER;
                if (!trig) {
                    if (b->switch_cool <= 0) {
                        bot_switch_to(slot, bot_has(slot, ITEM_REMOTEMINE) ? ITEM_REMOTEMINE : ITEM_TRIGGER);
                        b->switch_cool = 50; b->armed_check = 15;
                    }
                    if (++b->det_phase > 150) b->det_phase = 0; // couldn't: give up
                } else if (b->weapon == ITEM_TRIGGER) {
                    pad->button |= BTN_Z;
                    b->det_phase = 0;
                } else if (b->det_phase < 200) {
                    pad->button |= BTN_B; b->det_phase = 200;           // hold B ...
                } else {
                    pad->button |= BTN_B | BTN_A; b->det_phase = 0;   // ... and press A
                    {
                        int i2;
                        for (i2 = 0; i2 < sNumMines; ) {
                            if (sMines[i2].owner == slot && sMines[i2].kind == WC_REMOTE) { sMines[i2] = sMines[--sNumMines]; continue; }
                            i2++;
                        }
                    }
                }
            }
            gc_bot_phase = 73;
            // thrown a grenade or timed mine: get away from where it'll go off
            if (b->flee_ticks > 0) {
                f32 qx = mx - b->flee_x, qz = mz - b->flee_z;
                b->flee_ticks--;
                if (qx * qx + qz * qz < 700.0f * 700.0f) {
                    want = bearing_to(qx, qz);
                    fwd = 80.0f;
                }
            }
            gc_bot_phase = 74;
            // keep off mines: if the way ahead passes one, step round it
            if (sNumMines > 0 && fwd > 0.0f) {
                int i2;
                for (i2 = 0; i2 < sNumMines; i2++) {
                    f32 qx, qz, d2;
                    if (sMines[i2].kind == WC_TIMED || (sMines[i2].owner == slot && sMines[i2].kind == WC_REMOTE)) continue;
                    qx = sMines[i2].x - mx; qz = sMines[i2].z - mz; d2 = qx * qx + qz * qz;
                    if (d2 < 420.0f * 420.0f && fabsf(sMines[i2].y - my) < 200.0f) {
                        f32 rel = wrap180(bearing_to(qx, qz) - want);
                        if (fabsf(rel) < 40.0f) {
                            want += rel > 0.0f ? -55.0f : 55.0f; // go round the side it isn't on
                            if (d2 < 200.0f * 200.0f) fwd = -40.0f; // right on it: back off
                        }
                    }
                }
            }
            gc_bot_phase = 75;
            // look up for a lob, down to plant, level otherwise
            if (visible && b->armed && tgt != NULL && b->det_phase == 0) {
                f32 lp = lob_pitch(b->wclass, dist);
                if (lp > 0.0f) {
                    f32 dy = tgt->prop->pos.y - my;
                    pitch_want = lp + atan2f(dy, dist > 50.0f ? dist : 50.0f) * (180.0f / 3.14159265f) * 0.8f;
                }
            }
            if (b->switch_cool > 0) b->switch_cool--;
            // (a level look is left to the game's auto-aim while fighting)
            if (pitch_want != 0.0f || (!visible && fabsf(me->vv_verta) > 8.0f)) aim_pitch(b, me, pad, pitch_want);

            gc_bot_phase = 76;
            f32 err = wrap180(want - theta);
            // proportional turn with damping on how fast we are already
            // turning, so the bot settles on a heading instead of overshooting
            // and circling its target point
            f32 rate = wrap180(theta - b->prev_theta2);
            // fighting: turn harder so the aim gets on target quickly
            f32 kp = visible ? GC_BOT_KP : 1.6f, kd = visible ? GC_BOT_KD : 3.0f;
            f32 ff = visible ? b->tb_rate : 0.0f;
            f32 turn = (err * kp - (rate - ff) * kd + ff * 1.5f) * (b->turn_sign_known ? b->turn_sign : 1.0f);
            b->prev_theta2 = theta;
            {
                // the game turns by (stick / 70)^2: take the square root so
                // the turn rate is proportional to what the controller asks
                // (small corrections were nearly dead and the aim drifted)
                f32 r = turn / 70.0f;
                if (r > 1.0f) r = 1.0f;
                if (r < -1.0f) r = -1.0f;
                // (plus the game's dead zone of 5)
                f32 v = r >= 0.0f ? sqrtf(r) * 70.0f : -sqrtf(-r) * 70.0f;
                if (v > 0.5f) v += 5.0f;
                else if (v < -0.5f) v -= 5.0f;
                pad->stick_x = clamp_stick(v);
            }
            if (fwd > 0.0f) {
                // turn first, then run: full speed only once roughly lined up
                f32 k = 1.0f - fabsf(err) / 75.0f;
                if (k < 0.1f) k = 0.1f;
                fwd *= k;
            }
#ifdef GC_DEBUG
            if (0) SYS_Report("BOTSTEER %d want %f theta %f err %f turn %f vis %d dist %f\n", slot, want, theta, err, turn, visible, dist);
#endif
            b->last_turn = pad->stick_x > 8 ? 1 : pad->stick_x < -8 ? -1 : 0;
            // still on fists: cycle weapons, in case we've picked one up (a
            // pick-up isn't drawn automatically; players switch with A)
            if (!b->armed && (b->tick % 40) == 20) {
                pad->button |= BTN_A;
            }
            // blocked for a moment: try the action button, which opens doors
            if (b->nav_ok && b->nav_noprog > 15 && (b->tick % 10) == 0) {
                pad->button |= 0x4000; // B
            }
            pad->stick_y = clamp_stick(fwd);
            b->last_side = side;
            if (side > 0.0f) pad->button |= BTN_CRIGHT;
            if (side < 0.0f) pad->button |= BTN_CLEFT;

#ifdef GC_DEBUG
            if (visible) b->dbg_err += fabsf(err);
#endif
            // fire when the sights are on them: the window shrinks with
            // distance (a body is ~60 units wide), with some slack for the
            // game's auto-aim
            f32 fire_win = dist > 1.0f ? atan2f(90.0f, dist) * (180.0f / 3.14159265f) + 3.0f : 15.0f;
            const WeaponPlay *wp = &sWPlay[b->armed ? b->wclass : WC_MELEE];
            int c = b->armed ? b->wclass : WC_MELEE;
            if (fire_win > 15.0f) fire_win = 15.0f;
            if (wp->win > 0.0f && wp->win < fire_win) fire_win = wp->win;
            if (b->shot_cool > 0) b->shot_cool--;
            if (c == WC_SNIPER) {
                // sniper: line up, zoom in (hold R) with the stick still, then
                // one shot; up close it is fired from the hip like any rifle
                if (visible && dist > 700.0f && fabsf(err) < 6.0f && b->seen_frames > reaction) {
                    b->aim_hold++;
                    pad->button |= BTN_R;
                    pad->stick_x = 0;
                } else {
                    b->aim_hold = 0;
                }
            } else {
                b->aim_hold = 0;
            }
            if (visible && b->seen_frames > reaction && fabsf(err) < fire_win && dist < (b->armed ? wp->rmax * 1.5f : 110.0f)
                && dist >= wp->rmin && b->flee_ticks <= 0 && b->det_phase == 0 && b->weapon != ITEM_TRIGGER) {
                if (wp->gap > 0) {
                    // single shots / throws: one press, then wait for the weapon
                    int ready = b->shot_cool <= 0 && (c != WC_SNIPER || dist <= 700.0f || b->aim_hold > 12);
                    if (ready) {
                        pad->button |= BTN_Z;
                        area_mark_shot(mx, mz);
                        b->shot_cool = wp->gap + rnd() % 8;
#ifdef GC_DEBUG
                        b->dbg_fire++;
#endif
                        if (c == WC_TIMED || c == WC_GRENADE) {
                            // thrown something that's going off: get clear
                            b->flee_ticks = c == WC_TIMED ? 60 * 4 : 60 * 2;
                            b->flee_x = tgt->prop->pos.x; b->flee_z = tgt->prop->pos.z;
                        }
                    }
                } else if (b->fire_frames <= 0) {
                    // automatic weapons: bursts (longer for the automatics)
                    b->fire_frames = c == WC_AUTO ? 10 + rnd() % 24 : 8 + rnd() % 14;
                }
            }
            if (b->weapon == ITEM_TRIGGER) b->fire_frames = 0; // (it would set our mines off)
            if (b->fire_frames > 0) {
                b->fire_frames--;
                if ((b->fire_frames & 3) != 0) {
                    pad->button |= BTN_Z;
                    area_mark_shot(mx, mz); // others can hear this
#ifdef GC_DEBUG
                    b->dbg_fire++;
#endif
                }
            }
        }
    }
}

// Called by the platform on every controller poll with the four pads; real
// controllers are already filled in. A bot drives each port in `botmask`.
// The bot brains run on the game thread (gc_bots_think, called once per
// game frame from joyConsumeSamplesWrapper) so they only ever see
// consistent game state. The pad hook, which runs on the scheduler
// thread, just hands the latest decisions to the joy code.
static OSContPad sBotPads[4];
static volatile u32 sBotMask;

static void gc_bots_think_inner(void);
void gc_bots_think(void) {
#ifdef GC_DEBUG
    extern u64 gc_ticks(void); extern u32 gc_ticks_us(u64, u64);
    static u32 acc, mx; static int n;
    u64 t0 = gc_ticks(); u32 us;
    gc_bots_think_inner();
    us = gc_ticks_us(t0, gc_ticks()); acc += us; if (us > mx) mx = us;
    if (++n % 120 == 0) { SYS_Report("BOTTIME avg %u max %u us/frame\n", acc / 120, mx); acc = 0; mx = 0; }
#else
    gc_bots_think_inner();
#endif
}
int gc_dbg_deaths;
static void gc_bots_think_inner(void) {
    int s;
    sNavClock++;
    if (g_StageNum != LEVELID_TITLE && getPlayerCount() >= 2) {
        // everyone's whereabouts, for the shared map memory
        int q;
        area_reset_if_new_level();
#ifndef GC_TEST_NOSCAN
        if ((sNavClock % 60) == 0) { gc_bot_phase = 78; mines_scan(); gc_bot_phase = 79; }
#endif

        if ((sNavClock & 7) == 0) {
            for (q = 1; q < getPlayerCount(); q++) {
                struct player *pl = g_playerPointers[q];
                if ((sBotMask >> q) & 1 && pl != NULL && pl->prop != NULL && alive(pl)) area_mark_seen(q, pl->prop->pos.x, pl->prop->pos.z);
            }
        }
    }
#ifdef GC_DEBUG
    {
        static u32 memtick;
        if ((++memtick % 1800) == 0) { struct mallinfo mi = mallinfo(); SYS_Report("MEMWATCH t %u used %u free %u heap %u\n", memtick, mi.uordblks, mi.fordblks, mi.arena); }
    }
    {
        static int was[4];
        int q;
        if (g_StageNum != LEVELID_TITLE) for (q = 0; q < 4 && q < getPlayerCount(); q++) {
            int a = alive(g_playerPointers[q]);
            if (was[q] && !a) { gc_dbg_deaths++; SYS_Report("BOTDEATH %d total %d\n", q, gc_dbg_deaths); }
            was[q] = a;
        }
    }
#endif
    static u32 lastHeld;
    u32 botmask = sBotMask;
    u32 held = gc_pad_raw_held(0);

    // Options screen: X toggles bots, Y cycles the skill.
    if (g_StageNum == LEVELID_TITLE && current_menu == MENU_MP_OPTIONS) {
        u32 down = held & ~lastHeld;
        if (down & 0x0400) gc_bots_enabled ^= 1;          // PAD_BUTTON_X
        if (down & 0x0800) gc_bot_skill = (gc_bot_skill + 1) % 3; // PAD_BUTTON_Y
        if (down & 0x0040) { extern int gc_rumble_enabled; gc_rumble_enabled ^= 1; } // PAD_TRIGGER_L
        {
            // D-pad left / right: how many humans; the bots fill the rest
            extern int gc_humans, gc_pads_connected(void);
            extern s32 selected_num_players;
            int most = gc_pads_connected();
            if (selected_num_players > 0 && most > selected_num_players) most = selected_num_players;
            if (down & 0x0002) gc_humans++;               // PAD_BUTTON_RIGHT
            if (down & 0x0001) gc_humans--;               // PAD_BUTTON_LEFT
            if (gc_humans > most) gc_humans = most;
            if (gc_humans < 1) gc_humans = 1;
        }
    }
    lastHeld = held;

#ifdef GC_TESTBOOM
    {
        // Test only: in solo, set off an explosion ahead of Bond now and then
        static u32 boomTick;
        extern s32 getPlayerCount(void);
        extern s32 explosionCreate(PropRecord *, struct coord3d *, StandTile *, s16, s32, s32, u8 *, s32);
        struct player *p0 = g_playerPointers[0];
        if (g_StageNum != LEVELID_TITLE && getPlayerCount() == 1 && p0 != NULL && p0->prop != NULL && (++boomTick % 200) == 100) {
            struct coord3d pos;
            f32 th = p0->vv_theta * (3.14159265f / 180.0f);
            pos.x = p0->prop->pos.x - sinf(th) * 500.0f;
            pos.y = p0->prop->pos.y;
            pos.z = p0->prop->pos.z + cosf(th) * 500.0f;
            explosionCreate(NULL, &pos, p0->prop->stan, GC_TESTBOOM, 0, 0, p0->prop->rooms, 0);
        }
    }
#endif
#ifdef GC_GIVEWEAPON
    {
        // Test only: in solo, hand Bond a given weapon a few seconds in.
        static u32 giveTick;
        extern s32 getPlayerCount(void);
        extern int bondinvAddInvItem(s32);
        extern void gunRequestHandWeaponChange(s32, s32, s32);
        if (g_StageNum != LEVELID_TITLE && getPlayerCount() == 1 && g_playerPointers[0] != NULL && g_playerPointers[0]->prop != NULL) {
            if (++giveTick == 120) {
                bondinvAddInvItem(GC_GIVEWEAPON);
                gunRequestHandWeaponChange(0, GC_GIVEWEAPON, 0);
            }
        }
    }
#endif
#ifdef GC_TEST_KILL
    {
        // Test only: in solo, kill Bond once so the death sting can be checked.
        static u32 soloTick;
        extern s32 getPlayerCount(void);
        if (g_StageNum != LEVELID_TITLE && getPlayerCount() == 1 && g_playerPointers[0] != NULL && g_playerPointers[0]->prop != NULL) {
            if (++soloTick == 900) {
                extern void record_damage_kills(f32, f32, f32, s32, s32);
                record_damage_kills(100.0f, 0.0f, 1.0f, -1, 1);
                SYS_Report("TESTKILL solo\n");
            }
        }
    }
#endif
    for (s = 1; s < 4; s++) {
        OSContPad out;
        BotPad *pad = (BotPad *) &out;
        struct Bot *b = &sBots[s];
        if (!(botmask & (1u << s))) {
            continue;
        }
        memset(&out, 0, sizeof(out));
        b->tick++;
        if (g_StageNum == LEVELID_TITLE || getPlayerCount() < 2 || s >= getPlayerCount()
            || g_playerPointers[s] == NULL || g_playerPointers[s]->prop == NULL) {
            bot_menu(s, b, pad);
        } else {
#ifdef GC_DEBUG
            { extern int gc_bc; gc_bc = 300 + s; }
#endif
            // Once the match is over (or frozen for the end), or while this
            // bot's pause/score menu is up, a bot touches nothing: its
            // fire, action and Start presses would otherwise drive the
            // end-of-match screens at random.
            extern s32 g_gameOverFlag, g_stopPlayFlag;
            if (g_gameOverFlag || g_stopPlayFlag || g_playerPointers[s]->mpmenuon) {
                b->tick--;
            } else {
                bot_game(s, b, pad);
            }
#ifdef GC_TEST_BOTITEM
            // test only: hand each bot an item (with its ammo) once, to
            // check how bots use it without waiting for a pick-up
            {
                static u32 given[4];
                if (given[s] == 0 && b->tick > 200) {
                    extern int bondinvAddInvItem(s32);
                    extern s32 get_cur_playernum(void);
                    extern void set_cur_player(s32);
                    extern void give_cur_player_ammo(s32, s32);
                    s32 pv = get_cur_playernum();
                    set_cur_player(s);
                    bondinvAddInvItem(GC_TEST_BOTITEM);
                    if (GC_TEST_BOTITEM == ITEM_REMOTEMINE) bondinvAddInvItem(ITEM_TRIGGER);
                    give_cur_player_ammo(GC_TEST_BOTITEM == ITEM_REMOTEMINE ? AMMO_REMOTEMINE : GC_TEST_BOTITEM == ITEM_PROXIMITYMINE ? AMMO_PROXMINE :
                                         GC_TEST_BOTITEM == ITEM_TIMEDMINE ? AMMO_TIMEDMINE : GC_TEST_BOTITEM == ITEM_GRENADE ? AMMO_GRENADE :
                                         GC_TEST_BOTITEM == ITEM_THROWKNIFE ? AMMO_KNIFE : GC_TEST_BOTITEM == ITEM_ROCKETLAUNCH ? AMMO_ROCKETS : AMMO_GRENADEROUND, 6);
                    set_cur_player(pv);
                    given[s] = 1;
                    SYS_Report("BOTITEM %d given %d\n", s, GC_TEST_BOTITEM);
                }
            }
#endif
#ifdef GC_TEST_KILL
            // Test only: kill this bot now and then so the death blood and
            // sting can be checked without waiting for a real fight.
            if (s == 1 && (b->tick % 900) == 600) {
                extern void record_damage_kills(f32, f32, f32, s32, s32);
                extern void set_cur_player(s32);
                extern s32 get_cur_playernum(void);
                s32 prev = get_cur_playernum();
                set_cur_player(s);
                record_damage_kills(100.0f, 0.0f, 1.0f, 0, 1);
                set_cur_player(prev);
                SYS_Report("TESTKILL bot %d tick %u\n", s, b->tick);
            }
#endif
#ifdef GC_DEBUG
            if ((b->tick % 600) == 0) {
                struct player *me2 = g_playerPointers[s];
                SYS_Report("BOTW %d weapon %d class %d has-remote %d has-prox %d verta %.1f mines %d spot %d goal %p\n", s, b->weapon, b->wclass, bot_has(s, ITEM_REMOTEMINE), bot_has(s, ITEM_PROXIMITYMINE), me2 ? me2->vv_verta : 0.0f, sNumMines, b->mine_spot, b->goal);
            }
            if ((b->tick % 1800) == 0) {
                SYS_Report("BOTQ %d stuck %d dist %f wall %d vis %d fire %d sign %d/%d nav %d err %.1f arm %d\n", s, b->dbg_stuck, b->dbg_dist, b->dbg_wall, b->dbg_vis, b->dbg_fire, b->turn_sign_known, (int) b->turn_sign, b->dbg_navok, b->dbg_vis ? b->dbg_err / b->dbg_vis : 0.0f, b->armed); b->dbg_navok = 0; b->dbg_err = 0.0f;
                b->dbg_stuck = 0; b->dbg_dist = 0.0f; b->dbg_wall = b->dbg_vis = b->dbg_fire = 0;
            }
            if ((b->tick % 120) == 0 && 0) {
                struct player *me = g_playerPointers[s];
                SYS_Report("BOTST %d verta %f p0verta %f fovy %f p0fovy %f alive %d hp %f pos %f %f %f th %f stick %d %d btn %04x tgt %d\n", s, me->vv_verta, g_playerPointers[0]->vv_verta, me->zoominfovy, g_playerPointers[0]->zoominfovy, alive(me), me->bondhealth,
                           me->prop->pos.x, me->prop->pos.y, me->prop->pos.z, me->vv_theta, pad->stick_x, pad->stick_y, pad->button, b->target);
            }
#endif
#ifdef GC_DEBUG
            { extern int gc_bc; gc_bc = 310 + s; }
#endif
        }
        sBotPads[s] = out;
    }
}

void gc_bots_pad_hook(OSContPad *pads, u32 botmask) {
    int s;
    sBotMask = botmask;
    for (s = 1; s < 4; s++) {
        if (botmask & (1u << s)) {
            pads[s] = sBotPads[s];
            pads[s].errno = 0;
        }
    }
}

// Text for the options screen
const char *gc_bots_status_text(void) {
    static const char *skill[3] = { "EASY", "NORMAL", "HARD" };
    static char buf[96];
    if (!gc_bots_enabled) {
        extern int gc_rumble_enabled;
        return gc_rumble_enabled ? "X: BOTS OFF\nL: RUMBLE ON\n" : "X: BOTS OFF\nL: RUMBLE OFF\n";
    }
    extern int gc_rumble_enabled, gc_humans;
    extern s32 selected_num_players;
    int bots = selected_num_players - gc_humans;
    sprintf(buf, "X: BOTS ON   Y: %s\nHUMANS < %d >  BOTS %d\nL: RUMBLE %s\n", skill[gc_bot_skill], gc_humans, bots < 0 ? 0 : bots, gc_rumble_enabled ? "ON" : "OFF");
    return buf;
}
