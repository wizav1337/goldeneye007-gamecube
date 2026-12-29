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
    return w > ITEM_FIST && ammo; // fists ("slappers") are what everyone starts with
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
                for (k = 1; k < 4; k++) { sBots[k].pers = (first + k - 1) % PERS_COUNT; sBots[k].hold_ticks = 0; }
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
            b->armed_check = 30; b->armed = bot_armed(slot);
#ifdef GC_DEBUG
            if ((b->tick % 1800) < 30) { PropRecord *q; int cnt[16] = {0}, g = 0; for (q = g_ActivePropsHead; q && g < 3000; q = q->next, g++) { if (q->type < 16) cnt[q->type]++; if (q->type == PROP_TYPE_WEAPON) SYS_Report("  WPN %p par %p stan %p %.0f %.0f %.0f wnum %d\n", q, q->parent, q->stan, q->pos.x, q->pos.y, q->pos.z, q->weapon ? q->weapon->weaponnum : -1); } SYS_Report("PROPCOUNT %d %d %d %d %d %d %d %d\n", cnt[0], cnt[1], cnt[2], cnt[3], cnt[4], cnt[5], cnt[6], cnt[7]); }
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
                switch (b->pers) {
                case PERS_RUSHER: // get in close
                    fwd = dist > 250.0f ? 85.0f : (dist < 110.0f ? -25.0f : 45.0f);
                    break;
                case PERS_CAMPER: // keep the range, back off if they come close
                    fwd = dist > 1500.0f ? 45.0f : (dist < 650.0f ? -60.0f : 0.0f);
                    break;
                case PERS_HUNTER: // press the attack, but not into their face
                    fwd = dist > 700.0f ? 80.0f : (dist < 250.0f ? -40.0f : 30.0f);
                    break;
                default:
                    fwd = dist > 900.0f ? 75.0f : (dist < 300.0f ? -40.0f : 20.0f);
                    break;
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
            if (fire_win > 15.0f) fire_win = 15.0f;
            if (visible && b->seen_frames > reaction && fabsf(err) < fire_win && dist < (b->armed ? 6000.0f : 110.0f)) {
                // fire in bursts
                if (b->fire_frames <= 0) {
                    b->fire_frames = 8 + rnd() % 20;
                }
            }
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
