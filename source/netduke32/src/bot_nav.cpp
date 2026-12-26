//-------------------------------------------------------------------------
/*
Copyright (C) 2026 - NewDuke3DBot contributors

This file is part of NetDuke32.

NetDuke32 is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License version 2
as published by the Free Software Foundation.
*/
//-------------------------------------------------------------------------

// Nav graph construction. See bot_nav.h.
//
// DETERMINISM: this runs on every peer at map load and its output drives
// bot input inside the lockstep game tick. Only map state is read, loops run
// in a fixed order, and no floating point or wall-clock value may influence
// the result (wall-clock is only used for the buildMs statistic).

#include "bot_nav.h"

#include "bot_path.h"
#include "bot_sim.h"
#include "duke3d.h"
#include "osd.h"
#include "timer.h"

#include <algorithm>

NavGraph_t g_nav;
int32_t    bot_nav_show;

#define NAV_MAX_JUMP_UP     (84 << 8)  // Jump peak (63<<8 eye rise) + step tolerance (20<<8), measured.
#define NAV_JUMP_HANDICAP    80         // Upward speed a tall jump's test gives away (6 ticks of it: 480 z units at the peak).
#define NAV_WADE_HOP_MAX     (48 << 8)  // The highest bank a second jump out of shallow water is tried for.
#define NAV_DROP_MIN        (24 << 8)
#define NAV_DEDUPE_DIST     48
#define NAV_PUSH_MAX        96
#define NAV_SPRITE_FLOOR_MIN (24 << 8)  // A floor sprite this far over the floor is a walkway of its own.
#define NAV_SUBSTEP         64
#define NAV_HEADROOM_STAND  (44 << 8)
#define NAV_HEADROOM_CROUCH (22 << 8)
#define NAV_SHOT_MAX_VZ      (180 * 2000)  // Steepest shot at a switch, in hitscan z per 16384 xy.


// ---- Small helpers --------------------------------------------------------

static inline int32_t Nav_Dist2D(int32_t dx, int32_t dy)
{
    uint64_t const d2 = (uint64_t)((int64_t)dx * dx + (int64_t)dy * dy);
    return ksqrt((uint32_t)min<uint64_t>(d2, UINT32_MAX));
}

static inline int32_t Nav_SectLotag(int sect)
{
    int32_t const lotag = sector[sect].lotag & 0x3fff;  // Strip lock (16384) and toggle (32768) bits.
    // A platform strip that carries a fence is a door, not a lift to ride
    // (Nav_MoverStates).
    if ((lotag == ST_16_PLATFORM_DOWN || lotag == ST_17_PLATFORM_UP) && g_nav.sectSEDoor && (unsigned)sect < (unsigned)numsectors && g_nav.sectSEDoor[sect] == 2)
        return 0;
    return lotag;
}

// Sectors that end the level when entered (-1) or start the exit timer (-2).
// In deathmatch that ends the round for everyone: bots must never go there.
static inline bool Nav_IsExitSector(int sect)
{
    uint16_t const lotag = (uint16_t)sector[sect].lotag;
    return lotag == 65535 || lotag == 65534;
}

bool BotNav_IsSEDoor(int16_t sect)
{
    return g_nav.sectSEDoor && (unsigned)sect < (unsigned)numsectors && g_nav.sectSEDoor[sect];
}

bool BotNav_IsFenceDoor(int16_t sect)
{
    return g_nav.sectSEDoor && (unsigned)sect < (unsigned)numsectors && g_nav.sectSEDoor[sect] == 2;
}

// A pane of glass in one piece: a blocking masked wall that any bullet
// breaks (A_DamageWall: GLASS and STAINGLASS1 lose their block bits at a
// hit on the pane; a shot must be stopped by it, so the hitscan bit too).
// The graph is built as if every pane were broken: a bot with one in its way
// shoots it (Path_GlassAhead). E4L4's ticket booths hold the switches for
// the force fields at the park's gate, and E1L3 has a spawn room behind one.
bool BotNav_GlassWall(int32_t w)
{
    if ((unsigned)w >= (unsigned)numwalls || wall[w].nextwall < 0 || wall[w].nextsector < 0)
        return false;
    int32_t const need = CSTAT_WALL_BLOCK | CSTAT_WALL_MASKED | CSTAT_WALL_BLOCK_HITSCAN;
    if ((wall[w].cstat & need) != need || (wall[w].overpicnum != GLASS && wall[w].overpicnum != STAINGLASS1))
        return false;
    int16_t const ns = wall[w].nextsector;
    return sector[ns].floorz != sector[ns].ceilingz;
}

// Sectors with a pane of glass at map load, their neighbours and theirs:
// where a bot looks for a pane in its way (a bot up against the pane at the
// back of a counter still has its centre in the room in front of it).
static uint8_t navSectGlass[MAXSECTORS];

bool BotNav_GlassNear(int16_t sect)
{
    return (unsigned)sect < (unsigned)numsectors && navSectGlass[sect];
}

static void Nav_IndexGlass(void)
{
    Bmemset(navSectGlass, 0, sizeof(navSectGlass));
    for (int16_t s = 0; s < numsectors; s++)
        for (int32_t w = sector[s].wallptr, we = w + sector[s].wallnum; w < we; w++)
            if (BotNav_GlassWall(w))
                navSectGlass[s] = 3;
    for (int32_t level = 3; level > 1; level--)
        for (int16_t s = 0; s < numsectors; s++)
            if (navSectGlass[s] == level)
                for (int32_t w = sector[s].wallptr, we = w + sector[s].wallnum; w < we; w++)
                    if (wall[w].nextsector >= 0 && !navSectGlass[wall[w].nextsector])
                        navSectGlass[wall[w].nextsector] = (uint8_t)(level - 1);
}

// Not where its fence is out of the way (movers stop within two steps of
// their target).
bool BotNav_FenceShut(int16_t sect)
{
    if (!BotNav_IsFenceDoor(sect))
        return false;
    int32_t tol = 0;
    for (int32_t i = headspritesect[sect]; i >= 0; i = nextspritesect[i])
        if (sprite[i].statnum == STAT_EFFECTOR && sprite[i].lotag == SE_31_FLOOR_RISE_FALL)
            tol = max<int32_t>(tol, sprite[i].yvel * 2);
    return klabs(sector[sect].floorz - g_nav.sectFenceZ[sect]) > tol;
}

// Any SE31/SE32 mover of the sector on its way.
bool BotNav_MoversMoving(int16_t sect)
{
    if ((unsigned)sect >= (unsigned)numsectors)
        return false;
    for (int32_t i = headspritesect[sect]; i >= 0; i = nextspritesect[i])
        if (sprite[i].statnum == STAT_EFFECTOR && (sprite[i].lotag == SE_31_FLOOR_RISE_FALL || sprite[i].lotag == SE_32_CEILING_RISE_FALL)
            && actor[i].t_data[0] == 1)
            return true;
    return false;
}

// A switch on a riser: is its floor where the switch can be pressed?
bool BotNav_RiserUp(NavSwitch_t const *sw)
{
    if (sw->riser < 0)
        return true;
    int32_t tol = 0;
    for (int32_t i = headspritesect[sw->riser]; i >= 0; i = nextspritesect[i])
        if (sprite[i].statnum == STAT_EFFECTOR && sprite[i].lotag == SE_31_FLOOR_RISE_FALL)
            tol = max<int32_t>(tol, sprite[i].yvel * 2);
    return klabs(sector[sw->riser].floorz - sw->riserZ) <= tol;
}

bool BotNav_SEDoorMoving(int16_t sect)
{
    if (!BotNav_IsSEDoor(sect))
        return false;
    for (int32_t i = headspritesect[sect]; i >= 0; i = nextspritesect[i])
        if (sprite[i].statnum == STAT_EFFECTOR && (sprite[i].lotag == SE_31_FLOOR_RISE_FALL || sprite[i].lotag == SE_32_CEILING_RISE_FALL)
            && actor[i].t_data[0] == 1)
            return true;
    // A fence on a platform strip.
    return GetAnimationGoal(sect, SECTANIM_FLOOR) != -1;
}

// A floor that rises or falls a unit in four or less: where a jump off it
// begins decides how high it is.
bool BotNav_SteepFloor(int16_t sect)
{
    return (unsigned)sect < (unsigned)numsectors && (sector[sect].floorstat & 2) && klabs(sector[sect].floorheinum) >= 1024;
}

bool BotNav_IsOneShot(int16_t sect)
{
    return g_nav.sectOneShot && (unsigned)sect < (unsigned)numsectors && g_nav.sectOneShot[sect];
}

// A link records one door, so when it touches several, keep the one most
// likely to be shut when a bot takes the link. Rank 1: the door the link
// starts in; a bot taking the link stands in it, and the link that took it
// there checked it (E3L1: links in SE door 70 run along shut remote door 68).
// Rank 2: a one-shot room, open for good once it has arrived (E1L2: links in
// room 85 run along shut remote door 176). Rank 3: any other door the link
// enters, passes or brushes. Rank 0: none.
static int32_t Nav_DoorRank(int32_t door, NavNode_t const *a)
{
    if (door < 0)
        return 0;
    if (door == a->sect)
        return 1;
    return BotNav_IsOneShot(door) ? 2 : 3;
}

static int32_t Nav_PickDoor(int32_t const *cand, int32_t num, NavNode_t const *a)
{
    int32_t best = -1;
    for (int32_t i = 0; i < num; i++)
        if (Nav_DoorRank(cand[i], a) > Nav_DoorRank(best, a))
            best = cand[i];
    return best;
}

// Arrived: movers stopped, each surface within its mover's stopping distance
// of the final height (SE31/SE32 stop within twice their speed of it without
// snapping there).
bool BotNav_OneShotDone(int16_t sect)
{
    if (!BotNav_IsOneShot(sect) || BotNav_OneShotMoving(sect))
        return false;
    int32_t tolF = 1 << 8, tolC = 1 << 8;
    for (int32_t i = headspritesect[sect]; i >= 0; i = nextspritesect[i])
        if (sprite[i].statnum == STAT_EFFECTOR && sprite[i].lotag == SE_31_FLOOR_RISE_FALL)
            tolF = max<int32_t>(tolF, sprite[i].yvel * 2);
        else if (sprite[i].statnum == STAT_EFFECTOR && sprite[i].lotag == SE_32_CEILING_RISE_FALL)
            tolC = max<int32_t>(tolC, sprite[i].yvel * 2);
    return klabs(sector[sect].floorz - g_nav.sectOneShotZ[sect * 2]) <= tolF && klabs(sector[sect].ceilingz - g_nav.sectOneShotZ[sect * 2 + 1]) <= tolC;
}

bool BotNav_OneShotMoving(int16_t sect)
{
    if (!BotNav_IsOneShot(sect))
        return false;
    for (int32_t i = headspritesect[sect]; i >= 0; i = nextspritesect[i])
    {
        if (sprite[i].statnum == STAT_EFFECTOR && (sprite[i].lotag == SE_31_FLOOR_RISE_FALL || sprite[i].lotag == SE_32_CEILING_RISE_FALL)
            && actor[i].t_data[0] == 1)
            return true;
        if (sprite[i].picnum == MASTERSWITCH && sprite[i].statnum != MAXSTATUS && sprite[i].yvel == 1)
            return true;  // Fired, counting down its hitag.
    }
    return false;
}

// The two states of a sector's SE31 (floor) / SE32 (ceiling) movers: as they
// stand now (where spawning put them), and each at its other height (sprite z
// or the map's, t_data[1]). One activation runs every mover of the sector, so
// these are the only two; the floor and ceiling can move apart (a door) or the
// same way (E2L2's room 138 drops whole). False if the sector has none.
static bool Nav_MoverStates(int16_t s, int32_t *curF, int32_t *curC, int32_t *togF, int32_t *togC)
{
    *curF = *togF = sector[s].floorz;
    *curC = *togC = sector[s].ceilingz;
    bool movers   = false;
    for (int32_t i = headspritesect[s]; i >= 0; i = nextspritesect[i])
    {
        if (sprite[i].statnum != STAT_EFFECTOR || (sprite[i].lotag != SE_31_FLOOR_RISE_FALL && sprite[i].lotag != SE_32_CEILING_RISE_FALL))
            continue;
        bool const    floor = sprite[i].lotag == SE_31_FLOOR_RISE_FALL;
        int32_t const now = floor ? *curF : *curC, a = sprite[i].z, b = actor[i].t_data[1];
        int32_t const other = (now == a) ? b : a;
        if (floor)
            *togF = other;
        else
            *togC = other;
        movers = true;
    }
    // A platform strip (ST16, ST17) with an activator and a fence standing on
    // it: each firing sends its floor to the next neighbouring floor below,
    // or with none below, to the next one above (G_OperateSectors), and
    // everything on it rides along (E1L5 187: a strip 64 wide with bars the
    // length of a passage, which an access switch sinks 64 units).
    int32_t const lotag = sector[s].lotag & 0x3fff;
    if (!movers && (lotag == ST_16_PLATFORM_DOWN || lotag == ST_17_PLATFORM_UP))
    {
        bool activator = false, fence = false;
        for (int32_t i = headspritesect[s]; i >= 0; i = nextspritesect[i])
        {
            activator |= sprite[i].picnum == ACTIVATOR;
            fence |= (sprite[i].cstat & (CSTAT_SPRITE_BLOCK | CSTAT_SPRITE_ALIGNMENT_MASK)) == (CSTAT_SPRITE_BLOCK | CSTAT_SPRITE_ALIGNMENT_WALL);
        }
        int n = (activator && fence) ? nextsectorneighborz(s, sector[s].floorz, 1, 1) : -1;
        if (activator && fence && n < 0)
            n = nextsectorneighborz(s, sector[s].floorz, 1, -1);
        if (n >= 0)
        {
            *togF  = sector[n].floorz;
            movers = true;
        }
    }
    return movers;
}

// Swing doors (ST23): the panel sector holds an SE11 that turns it a quarter
// turn about the sprite, and every SE11 with the same hitag turns with it
// (partner panels need not be ST23 sectors themselves).
int16_t BotNav_SwingSE(int16_t sect)
{
    if ((unsigned)sect >= (unsigned)numsectors)
        return -1;
    for (int32_t i = headspritesect[sect]; i >= 0; i = nextspritesect[i])
        if (sprite[i].statnum == STAT_EFFECTOR && sprite[i].lotag == SE_11_SWINGING_DOOR)
            return (int16_t)i;
    return -1;
}

bool BotNav_SwingPartner(int32_t i, int16_t se)
{
    return sprite[i].lotag == SE_11_SWINGING_DOOR && sprite[i].hitag == sprite[se].hitag;
}

bool BotNav_SwingMoving(int16_t sect)
{
    int16_t const se = BotNav_SwingSE(sect);
    if (se < 0)
        return false;
    // Turning (T5), or held still for a player in the way (T6). Use does
    // nothing to it then (G_OperateSectors).
    for (int32_t i = headspritestat[STAT_EFFECTOR]; i >= 0; i = nextspritestat[i])
        if (BotNav_SwingPartner(i, se) && (actor[i].t_data[4] || actor[i].t_data[5] > 0))
            return true;
    return false;
}

// ST30 bridges: an SE0 (the sector's hitag, set at spawn) turns the sector
// about the SE's spot and moves its floor to the SE's z when its activator
// fires, and back to where it was (T4) the next time (actors.cpp).
int16_t BotNav_BridgeSE(int16_t sect)
{
    if ((unsigned)sect >= (unsigned)numsectors || sector[sect].lotag != ST_30_ROTATE_RISE_BRIDGE)
        return -1;
    int32_t const i = sector[sect].hitag;
    if ((unsigned)i >= MAXSPRITES || sprite[i].statnum != STAT_EFFECTOR || sprite[i].lotag != SE_0_ROTATING_SECTOR || sprite[i].sectnum != sect)
        return -1;
    return (int16_t)i;
}

// Where it was at map load: turned back and down.
bool BotNav_BridgeAtRest(int16_t sect)
{
    int16_t const i = BotNav_BridgeSE(sect);
    return i < 0 || (actor[i].tempang == 0 && sector[sect].floorz == actor[i].t_data[3]);
}

bool BotNav_IsGate(int16_t sect)
{
    return g_nav.sectGate && (unsigned)sect < (unsigned)numsectors && g_nav.sectGate[sect];
}

bool BotNav_GateOpen(int16_t sect)
{
    int16_t const i = BotNav_BridgeSE(sect);
    return i >= 0 && sprite[i].extra == 1;
}

// An open (or turning) panel stands across the floor it swings over; a
// bridge turned out of its place stands across the floor it turns over,
// and a gate that is not turning out stands where it rests.
bool BotNav_SwingInWay(int16_t sect)
{
    if (BotNav_BridgeSE(sect) >= 0)
        return BotNav_IsGate(sect) ? !BotNav_GateOpen(sect) : !BotNav_BridgeAtRest(sect);
    return (unsigned)sect < (unsigned)numsectors && ((sector[sect].lotag & 0x8000) || BotNav_SwingMoving(sect));
}

int16_t BotNav_LinkSwing(int32_t link)
{
    return (g_nav.linkSwing && (unsigned)link < (unsigned)g_nav.numLinks) ? g_nav.linkSwing[link] : -1;
}

int16_t BotNav_LinkDoor2(int32_t link, int32_t which)
{
    return (g_nav.linkDoor2 && (unsigned)link < (unsigned)g_nav.numLinks) ? g_nav.linkDoor2[link * 2 + (which & 1)] : -1;
}

// The SE15 of an ST25 sliding door: Use on an ST25 sector looks for one in
// that sector and slides every SE15 with its hitag (G_OperateSectors). An
// ST25 sector without one is a doorway the next sector's panel drags open,
// not a door: Use on it does nothing.
int16_t BotNav_SlideSE(int16_t sect)
{
    if ((unsigned)sect >= (unsigned)numsectors || (sector[sect].lotag & 0x3fff) != ST_25_SLIDING_DOOR)
        return -1;
    for (int32_t i = headspritesect[sect]; i >= 0; i = nextspritesect[i])
        if (sprite[i].statnum == STAT_EFFECTOR && sprite[i].lotag == SE_15_SLIDING_DOOR)
            return (int16_t)i;
    return -1;
}

// Sliding either way (t_data[4]: 1 opening, 2 closing). Its panel is only
// out of the way once it has slid all the way open.
bool BotNav_SlideMoving(int16_t sect)
{
    int16_t const se = BotNav_SlideSE(sect);
    return se >= 0 && actor[se].t_data[4] != 0;
}

// ST9 star doors, and the walls of ST26 split doors, slide the points of
// their two panels apart (G_OperateSectors in sector.cpp). The "middle"
// points are those level with the average of the sector's points; a door is
// shut while a middle point sits on that average, and Use moves each middle
// point with the points before and after it. The heights never change.
bool BotNav_IsStarDoor(int16_t sect)
{
    if ((unsigned)sect >= (unsigned)numsectors)
        return false;
    int32_t const lotag = Nav_SectLotag(sect);
    return lotag == ST_9_SLIDING_ST_DOOR || lotag == ST_26_SPLITTING_ST_DOOR;
}

static void Nav_StarDoorMiddle(int16_t sect, int32_t *cx, int32_t *cy, int32_t mid[2])
{
    int32_t const start = sector[sect].wallptr, end = start + sector[sect].wallnum - 1;
    int32_t       dax = 0, day = 0;
    for (int32_t i = start; i <= end; i++) dax += wall[i].x, day += wall[i].y;
    dax /= (end - start + 1);
    day /= (end - start + 1);
    mid[0] = mid[1] = -1;
    for (int32_t i = start; i <= end; i++)
        if (wall[i].x == dax || wall[i].y == day)
        {
            if (mid[0] == -1)
                mid[0] = i;
            else
                mid[1] = i;
        }
    *cx = dax, *cy = day;
}

bool BotNav_StarDoorShut(int16_t sect)
{
    if (!BotNav_IsStarDoor(sect) || sector[sect].wallnum <= 0)
        return false;
    int32_t cx, cy, mid[2];
    Nav_StarDoorMiddle(sect, &cx, &cy, mid);
    for (int j = 0; j < 2; j++)
        if (mid[j] >= 0 && wall[mid[j]].x == cx && wall[mid[j]].y == cy)
            return true;
    return false;
}

// Its panels sliding either way: Use now would turn them back.
bool BotNav_StarDoorMoving(int16_t sect)
{
    if (!BotNav_IsStarDoor(sect))
        return false;
    for (int32_t w = sector[sect].wallptr, we = w + sector[sect].wallnum; w < we; w++)
        if (GetAnimationGoal(w, SECTANIM_WALLX) >= 0 || GetAnimationGoal(w, SECTANIM_WALLY) >= 0)
            return true;
    return false;
}

static bool Nav_IsDoorLotag(int32_t lotag);

// ST27 stretch sectors you can stand in are doors or bridges: stretched out
// (SE20 "opening") they let you through. A flat one (no headroom) is a wall
// that closes in when stretched, never a way through.
static bool Nav_IsStretchDoor(int sect)
{
    return Nav_SectLotag(sect) == ST_27_STRETCH_BRIDGE && sector[sect].floorz - sector[sect].ceilingz >= NAV_HEADROOM_CROUCH;
}

// A flat ST27 sector (no headroom) is a wall; with an SE20 it can pull back
// to open a passage in the sector beside it (E1L2 81/82). Stretched out (lotag
// bit 0x8000) means the SE20 runs out to yvel rounded down to 64; it has
// stopped there while t_data[0] is 0 and t_data[3] > 0 (actors.cpp).
bool BotNav_IsFlatStretch(int16_t sect)
{
    return (unsigned)sect < (unsigned)numsectors && Nav_SectLotag(sect) == ST_27_STRETCH_BRIDGE && sector[sect].floorz - sector[sect].ceilingz < NAV_HEADROOM_CROUCH;
}

// The SE20 that Use on the sector starts (the first in the effector list, as
// G_OperateSectors picks it), or -1.
int16_t BotNav_StretchSE(int16_t sect)
{
    if ((unsigned)sect >= (unsigned)numsectors)
        return -1;
    for (int32_t i = headspritestat[STAT_EFFECTOR]; i >= 0; i = nextspritestat[i])
        if ((sprite[i].lotag & 0xff) == SE_20_STRETCH_BRIDGE && sprite[i].sectnum == sect)
            return (int16_t)i;
    return -1;
}

bool BotNav_StretchOut(int16_t sect)
{
    int16_t const se = BotNav_StretchSE(sect);
    return se >= 0 && actor[se].t_data[0] == 0 && actor[se].t_data[3] > 0;
}

bool BotNav_StretchMoving(int16_t sect)
{
    int16_t const se = BotNav_StretchSE(sect);
    return se >= 0 && actor[se].t_data[0] != 0;
}

// Twice the sector's area (outer loop less holes), whatever the winding.
static int64_t Nav_SectorArea2(int16_t sect)
{
    int64_t a = 0;
    for (int32_t w = sector[sect].wallptr, we = w + sector[sect].wallnum; w < we; w++)
    {
        auto const p = &wall[w], q = &wall[p->point2];
        a += (int64_t)p->x * q->y - (int64_t)q->x * p->y;
    }
    return a < 0 ? -a : a;
}

// Door lotags, plus SE31/SE32 movers that close a sector.
static bool Nav_IsDoorSector(int sect)
{
    // A sliding-door sector without its own SE15 is a doorway: the
    // wall-door test (Nav_TestMove) names the panel's sector instead.
    if (Nav_SectLotag(sect) == ST_25_SLIDING_DOOR)
        return BotNav_SlideSE((int16_t)sect) >= 0;
    return Nav_IsDoorLotag(Nav_SectLotag(sect)) || BotNav_IsSEDoor(sect) || Nav_IsStretchDoor(sect) || BotNav_IsOneShot(sect);
}

static bool Nav_IsDoorLotag(int32_t lotag)
{
    switch (lotag)
    {
        case ST_9_SLIDING_ST_DOOR:
        case ST_20_CEILING_DOOR:
        case ST_21_FLOOR_DOOR:
        case ST_22_SPLITTING_DOOR:
        case ST_23_SWINGING_DOOR:
        case ST_25_SLIDING_DOOR:
        case ST_26_SPLITTING_ST_DOOR:
        case ST_29_TEETH_DOOR: return true;
    }
    return false;
}

static bool Nav_IsLiftLotag(int32_t lotag)
{
    return (lotag >= ST_15_WARP_ELEVATOR && lotag <= ST_19_ELEVATOR_UP) || lotag == ST_28_DROP_FLOOR || lotag == ST_30_ROTATE_RISE_BRIDGE;
}

static bool Nav_IsHazardFloor(int sect)
{
    switch (tileGetMapping(sector[sect].floorpicnum))
    {
        case HURTRAIL__:
        case FLOORSLIME__:
        case FLOORPLASMA__: return true;
    }
    return false;
}

// Does standing at this height in the sector hurt? The game hurts a player
// on the ground within 16 units of the sector's own floor
// (P_HandleDamagingFloors): not one on a ledge's edge or a sprite walkway
// over the slime.
static bool Nav_HazardAt(int sect, int32_t x, int32_t y, int32_t standZ)
{
    return Nav_IsHazardFloor(sect) && getflorzofslope(sect, x, y) - standZ <= (16 << 8);
}

bool BotNav_IsPickup(int picnum)
{
    switch (tileGetMapping(picnum))
    {
        case FIRSTGUNSPRITE__:
        case RPGSPRITE__:
        case FREEZESPRITE__:
        case SHRINKERSPRITE__:
        case HEAVYHBOMB__:
        case CHAINGUNSPRITE__:
        case TRIPBOMBSPRITE__:
        case SHOTGUNSPRITE__:
        case DEVISTATORSPRITE__:
        case FREEZEAMMO__:
        case AMMO__:
        case BATTERYAMMO__:
        case DEVISTATORAMMO__:
        case RPGAMMO__:
        case CRYSTALAMMO__:
        case GROWAMMO__:
        case HBOMBAMMO__:
        case SHOTGUNAMMO__:
        case COLA__:
        case SIXPAK__:
        case FIRSTAID__:
        case SHIELD__:
        case STEROIDS__:
        case AIRTANK__:
        case JETPACK__:
        case HEATSENSOR__:
        case BOOTS__:
        case ATOMICHEALTH__:
        case HOLODUKE__: return true;
    }
    return false;
}

void BotNav_FallModel(int32_t dropZ, int32_t *ticks, int32_t *damage)
{
    // Mirrors the falling branch of P_ProcessInput: vel.z grows by
    // gravity+80 per tick, capped; falling_counter counts ticks above 2400.
    int32_t z = 0, vz = 0, t = 0, fc = 0;

    while (z < dropZ && t < 400)
    {
        vz = min(vz + g_spriteGravity + 80, ACTOR_MAXFALLINGZVEL);
        if (vz > 2400 && fc < 255)
            fc++;
        z += vz;
        t++;
    }

    *ticks = t;

    if (fc > 62)
        *damage = BOTSIM_DEATH_DAMAGE;
    else if (fc > 9)
        *damage = fc - 1;
    else
        *damage = 0;
}

// Force fields (see Nav_IndexForceFields).
struct NavField_t
{
    int16_t  wall, sect;
    uint16_t cstat, cstatNext;  // As they were before the build turned the field off.
};
static NavField_t *navFields;
static int32_t     navNumFields;
static bool        navFieldsOpen;

// ---- Graph storage --------------------------------------------------------

// The door faces near each sector (Nav_IndexDoorFaces).
static int32_t *navFaceFirst;  // [numsectors + 1]
static int32_t *navFaces;      // Wall numbers.

void BotNav_Free(void)
{
    DO_FREE_AND_NULL(g_nav.switches);
    DO_FREE_AND_NULL(g_nav.comboMembers);
    g_nav.numComboMembers = 0;
    DO_FREE_AND_NULL(g_nav.sectUnlockSwitch);
    DO_FREE_AND_NULL(g_nav.sectRemote);
    DO_FREE_AND_NULL(g_nav.sectRemoteLotag);
    DO_FREE_AND_NULL(g_nav.sectLockLotag);
    DO_FREE_AND_NULL(g_nav.sectField);
    DO_FREE_AND_NULL(navFields);
    navNumFields = 0;
    DO_FREE_AND_NULL(g_nav.sectSEDoor);
    DO_FREE_AND_NULL(navFaceFirst);
    DO_FREE_AND_NULL(navFaces);
    DO_FREE_AND_NULL(g_nav.sectFenceZ);
    DO_FREE_AND_NULL(g_nav.sectGate);
    DO_FREE_AND_NULL(g_nav.sectOneShot);
    DO_FREE_AND_NULL(g_nav.sectOneShotZ);
    DO_FREE_AND_NULL(g_nav.sectSecretArea);
    DO_FREE_AND_NULL(g_nav.sectBreakTag);
    DO_FREE_AND_NULL(g_nav.sectBreakOpen);
    DO_FREE_AND_NULL(g_nav.sectBreakFloor);
    DO_FREE_AND_NULL(g_nav.breakTriggers);
    g_nav.numBreakTriggers = 0;
    DO_FREE_AND_NULL(g_nav.secretNodes);
    DO_FREE_AND_NULL(g_nav.secretNeedsJet);
    DO_FREE_AND_NULL(g_nav.nodeTrap);
    DO_FREE_AND_NULL(g_nav.nodeShutBy);
    DO_FREE_AND_NULL(g_nav.nodeShutGate);
    DO_FREE_AND_NULL(g_nav.nodeFoot);
    DO_FREE_AND_NULL(g_nav.linkLockFar);
    DO_FREE_AND_NULL(g_nav.linkSwing);
    DO_FREE_AND_NULL(g_nav.linkDoor2);
    DO_FREE_AND_NULL(g_nav.trapRegion);
    DO_FREE_AND_NULL(g_nav.trapRegionSize);
    DO_FREE_AND_NULL(g_nav.trapExitFuel);
    g_nav.numTrapRegions = 0;
    g_nav.numSecretNodes = 0;
    for (int32_t i = 0; i < g_nav.numFrames; i++)
    {
        auto f = &g_nav.frames[i];
        DO_FREE_AND_NULL(f->p0);
        DO_FREE_AND_NULL(f->inner);
        DO_FREE_AND_NULL(f->outer);
        DO_FREE_AND_NULL(f->innerNext);
        DO_FREE_AND_NULL(f->outerNext);
    }
    DO_FREE_AND_NULL(g_nav.frames);
    g_nav.numFrames = 0;
    DO_FREE_AND_NULL(g_nav.sectFrame);
    DO_FREE_AND_NULL(g_nav.nodeBorder);
    DO_FREE_AND_NULL(g_nav.nodeOuterMask);
    for (int i = 0; i < 2; i++)
    {
        DO_FREE_AND_NULL(g_nav.liftZ[i]);
        DO_FREE_AND_NULL(g_nav.liftCeil[i]);
    }
    DO_FREE_AND_NULL(g_nav.nodes);
    DO_FREE_AND_NULL(g_nav.links);
    DO_FREE_AND_NULL(g_nav.sectFirstNode);
    DO_FREE_AND_NULL(g_nav.sectNumNodes);
    Bmemset(&g_nav, 0, sizeof(g_nav));
}

static NavNode_t *Nav_AddNode(void)
{
    if (g_nav.numNodes >= g_nav.maxNodes)
    {
        g_nav.maxNodes = max(g_nav.maxNodes * 2, 4096);
        g_nav.nodes    = (NavNode_t *)Xrealloc(g_nav.nodes, g_nav.maxNodes * sizeof(NavNode_t));
    }
    NavNode_t *n = &g_nav.nodes[g_nav.numNodes++];
    Bmemset(n, 0, sizeof(NavNode_t));
    return n;
}

// ---- Spatial hash (build time only) -------------------------------------------

#define NAV_HASH_BITS  16
#define NAV_HASH_SIZE  (1 << NAV_HASH_BITS)
#define NAV_CELL_SHIFT 7

static int32_t *navHashHead;
static int32_t *navHashNext;
static int32_t  navHashNextCap;

static inline uint32_t Nav_HashCell(int32_t cx, int32_t cy)
{
    return ((uint32_t)cx * 73856093u ^ (uint32_t)cy * 19349663u) & (NAV_HASH_SIZE - 1);
}

static void Nav_HashInsert(int32_t id)
{
    if (id >= navHashNextCap)
    {
        navHashNextCap = max(navHashNextCap * 2, 4096);
        navHashNext    = (int32_t *)Xrealloc(navHashNext, navHashNextCap * sizeof(int32_t));
    }
    auto const     n = &g_nav.nodes[id];
    uint32_t const h = Nav_HashCell(n->pos.x >> NAV_CELL_SHIFT, n->pos.y >> NAV_CELL_SHIFT);
    navHashNext[id]  = navHashHead[h];
    navHashHead[h]   = id;
}

// Calls f(id) for every node within the square [x-r, x+r] x [y-r, y+r].
// Iteration order is deterministic (depends only on insertion order).
template <typename F> static void Nav_HashQuery(int32_t x, int32_t y, int32_t r, F f)
{
    for (int32_t cy = (y - r) >> NAV_CELL_SHIFT, cye = (y + r) >> NAV_CELL_SHIFT; cy <= cye; cy++)
        for (int32_t cx = (x - r) >> NAV_CELL_SHIFT, cxe = (x + r) >> NAV_CELL_SHIFT; cx <= cxe; cx++)
            for (int32_t id = navHashHead[Nav_HashCell(cx, cy)]; id >= 0; id = navHashNext[id])
            {
                auto const n = &g_nav.nodes[id];
                if ((n->pos.x >> NAV_CELL_SHIFT) == cx && (n->pos.y >> NAV_CELL_SHIFT) == cy && klabs(n->pos.x - x) <= r && klabs(n->pos.y - y) <= r)
                    f(id);
            }
}

// Links are generated pair by pair into a temporary list, then grouped by
// source node with a stable counting sort.
typedef struct
{
    int32_t   from;
    NavLink_t link;
} NavTempLink_t;
static NavTempLink_t *navTemp;
static int32_t        navNumTemp, navMaxTemp;
static int32_t        navCurFrom;

// ---- Temporary world changes during the build -------------------------------
// Doors are opened and player sprites made non-blocking so the sweeps see the
// map as a bot moving through it would. Everything is restored afterwards.
// This happens at map load on every peer, identically.

typedef struct
{
    int16_t sect;
    int32_t floorz, ceilingz;
} NavSavedSector_t;
static NavSavedSector_t *navSavedSectors;
static int32_t           navNumSavedSectors;
static uint16_t          navSavedPlayerCstat[MAXPLAYERS];
static int16_t           navFanSprite[4096];  // Fans made non-blocking for the build...
static uint16_t          navFanCstat[4096];   // ...and their flags before.
static int32_t           navNumFans;
static int16_t           navBarWall[512];   // Walls of swing doors made of bars and of turnstiles, made non-blocking for the build...
static uint16_t          navBarCstat[512];  // ...and their flags before.
static int32_t           navNumBars;
static vec2_t           *navSavedWalls;  // Every wall's position, once a wall-moving door moved.

// Wall-moving doors the build opened: the walls each one moved, shut and open,
// and the box they sweep, so links near one can be tested with it shut.
typedef struct
{
    int16_t wall;
    vec2_t  shut, open;
} NavMovedWall_t;
typedef struct
{
    int16_t sect;
    int32_t first, num;  // Into navMovedWalls.
    int32_t x0, y0, x1, y1;
} NavWallDoor_t;
static NavMovedWall_t *navMovedWalls;
static int32_t         navNumMovedWalls;
static NavWallDoor_t  *navWallDoors;
static int32_t         navNumWallDoors;

// A moving floor carries the sprites on it (HandleSE31): where the build
// stands a floor somewhere else, what blocks goes with it, or its nodes are
// sampled inside a clip box that is not there yet (E1L2 85: the stage comes
// down 104 units with a dancer on it). Nav_RestoreWorld puts them back.
typedef struct
{
    int16_t sprite;
    int32_t z;
} NavCarried_t;
static NavCarried_t *navCarried;
static int32_t       navNumCarried;

// Floors that give way for good (Nav_SettleQuakes): what the build changed.
struct NavQuake_t
{
    int16_t sect;
    int16_t heinum;
    int32_t floorz;
};
static NavQuake_t *navQuakes;
static int32_t     navNumQuakes;

static void Nav_CarrySprites(int sect, int32_t dz)
{
    if (!dz)
        return;
    for (int32_t i = headspritesect[sect]; i >= 0; i = nextspritesect[i])
    {
        auto const s = &sprite[i];
        if (!(s->cstat & CSTAT_SPRITE_BLOCK) || s->zvel != 0 || s->statnum == STAT_EFFECTOR || s->statnum == STAT_PROJECTILE || s->statnum == STAT_PLAYER)
            continue;
        navCarried                       = (NavCarried_t *)Xrealloc(navCarried, (navNumCarried + 1) * sizeof(NavCarried_t));
        navCarried[navNumCarried].sprite = (int16_t)i;
        navCarried[navNumCarried].z      = s->z;
        navNumCarried++;
        s->z += dz;
    }
}

static void Nav_SaveSector(int sect)
{
    navSavedSectors                              = (NavSavedSector_t *)Xrealloc(navSavedSectors, (navNumSavedSectors + 1) * sizeof(NavSavedSector_t));
    navSavedSectors[navNumSavedSectors].sect     = sect;
    navSavedSectors[navNumSavedSectors].floorz   = sector[sect].floorz;
    navSavedSectors[navNumSavedSectors].ceilingz = sector[sect].ceilingz;
    navNumSavedSectors++;
}

static int32_t Nav_NeighborCeilingAbove(int sect)
{
    int const n = nextsectorneighborz(sect, sector[sect].ceilingz, -1, -1);
    return (n >= 0) ? sector[n].ceilingz : sector[sect].ceilingz;
}

static int32_t Nav_NeighborFloorBelow(int sect, int32_t refz)
{
    int const n = nextsectorneighborz(sect, refz, 1, 1);
    return (n >= 0) ? sector[n].floorz : sector[sect].floorz;
}

// Record the walls a door just moved (against `before`) as one wall door.
static void Nav_RecordWallDoor(int16_t sect, vec2_t const *before)
{
    int32_t const first = navNumMovedWalls;
    NavWallDoor_t d     = { sect, first, 0, INT32_MAX, INT32_MAX, INT32_MIN, INT32_MIN };
    for (int w = 0; w < numwalls; w++)
    {
        int32_t const x = wall[w].x, y = wall[w].y;
        if (x == before[w].x && y == before[w].y)
            continue;
        navMovedWalls = (NavMovedWall_t *)Xrealloc(navMovedWalls, (navNumMovedWalls + 1) * sizeof(NavMovedWall_t));
        navMovedWalls[navNumMovedWalls++] = { (int16_t)w, before[w], { x, y } };
        d.x0 = min(d.x0, min(before[w].x, x)), d.x1 = max(d.x1, max(before[w].x, x));
        d.y0 = min(d.y0, min(before[w].y, y)), d.y1 = max(d.y1, max(before[w].y, y));
    }
    d.num = navNumMovedWalls - first;
    if (!d.num)
        return;
    navWallDoors = (NavWallDoor_t *)Xrealloc(navWallDoors, (navNumWallDoors + 1) * sizeof(NavWallDoor_t));
    navWallDoors[navNumWallDoors++] = d;
}

// Doors that move walls instead of heights, opened the rest of the way, in
// effector-list order as the game moves them (shared corners end up where the
// game leaves them):
// - ST25 subway doors: an SE15 slides its whole sector (the door panel) by
//   yvel/8 steps of 16 units (ms() in actors.cpp);
// - ST27 stretch doors and bridges: an SE20 drags the sector's two corners
//   nearest to it by 8 units a tick along its angle while t_data[3] (+8 a
//   tick) stays below yvel rounded down to 64.
static void Nav_OpenWallDoors(void)
{
    vec2_t *before = NULL;
    for (int32_t i = headspritestat[STAT_EFFECTOR]; i >= 0; i = nextspritestat[i])
    {
        auto const spr = &sprite[i];
        if ((unsigned)spr->sectnum >= (unsigned)numsectors)
            continue;
        int16_t const sect  = spr->sectnum;
        int32_t const slotag = Nav_SectLotag(sect);
        bool const    slide = spr->lotag == SE_15_SLIDING_DOOR && slotag == ST_25_SLIDING_DOOR;
        bool const    stretchSE = (spr->lotag & 0xff) == SE_20_STRETCH_BRIDGE && slotag == ST_27_STRETCH_BRIDGE;
        bool const    stretch   = stretchSE && (Nav_IsStretchDoor(sect) || BotNav_IsFlatStretch(sect));
        if (!slide && !stretch)
            continue;

        int32_t dx, dy;
        if (slide)
        {
            int32_t const steps = (spr->yvel >> 3) - actor[i].t_data[3];
            if (steps <= 0)
                continue;
            // ang points the way it moves now: open while lotag bit 0x8000 is
            // set, otherwise the closing way, so open is the opposite.
            int32_t const ang = (sector[sect].lotag & 0x8000) ? spr->ang : spr->ang + 1024;
            dx                = steps * ((16 * sintable[(ang + 512) & 2047]) >> 14);
            dy                = steps * ((16 * sintable[ang & 2047]) >> 14);
        }
        else
        {
            int32_t const full = (spr->yvel >> 6) << 6, t3 = actor[i].t_data[3];
            int32_t const steps = (full > t3) ? (full - t3 - 1) / 8 : 0;
            if (steps <= 0)
                continue;
            dx = steps * ((8 * sintable[(spr->ang + 512) & 2047]) >> 14);
            dy = steps * ((8 * sintable[spr->ang & 2047]) >> 14);
        }

        if (!navSavedWalls)
        {
            navSavedWalls = (vec2_t *)Xmalloc(numwalls * sizeof(vec2_t));
            for (int w = 0; w < numwalls; w++) navSavedWalls[w] = { wall[w].x, wall[w].y };
        }
        if (!before)
            before = (vec2_t *)Xmalloc(numwalls * sizeof(vec2_t));
        for (int w = 0; w < numwalls; w++) before[w] = { wall[w].x, wall[w].y };

        if (slide)
        {
            // Targets first: dragging one corner moves the walls that share it.
            int const startWall = sector[sect].wallptr, numWalls = sector[sect].wallnum;
            for (int w = 0; w < numWalls; w++)
                dragpoint(startWall + w, before[startWall + w].x + dx, before[startWall + w].y + dy, 0);
        }
        else
        {
            int32_t const w1 = actor[i].t_data[1], w2 = actor[i].t_data[2];
            if ((unsigned)w1 >= (unsigned)numwalls || (unsigned)w2 >= (unsigned)numwalls)
                continue;
            int64_t const area = Nav_SectorArea2(sect);
            dragpoint(w1, wall[w1].x + dx, wall[w1].y + dy, 0);
            dragpoint(w2, wall[w2].x + dx, wall[w2].y + dy, 0);
            // A flat one is a wall: it opens the way only if pulling its
            // corners shrinks it (E1L2 81/82 part to open a passage through
            // 155). One that grows closes a way: put it back.
            if (BotNav_IsFlatStretch(sect) && Nav_SectorArea2(sect) >= area)
            {
                for (int w = 0; w < numwalls; w++) wall[w].x = before[w].x, wall[w].y = before[w].y;
                continue;
            }
        }
        Nav_RecordWallDoor(sect, before);
    }

    // Star doors (ST9, and ST26's walls), shut: every point where the
    // opening animation leaves it. Each middle point on the centre moves,
    // with the points before and after it, by the length of the wall after
    // them, along the axis on which its neighbours' midpoint differs from it
    // (sector.cpp). All targets come from the shut positions; on a wall named
    // twice the later one wins, as SetAnimation does. Only the door's own
    // walls move (wall[].x/y, no dragpoint).
    for (int16_t s = 0; s < numsectors; s++)
    {
        if (!BotNav_IsStarDoor(s) || sector[s].wallnum <= 0)
            continue;
        int32_t cx, cy, mid[2];
        Nav_StarDoorMiddle(s, &cx, &cy, mid);
        int32_t const start = sector[s].wallptr, end = start + sector[s].wallnum - 1;
        int32_t       tw[6], tv[6], num = 0;
        bool          ty[6];
        for (int j = 0; j < 2; j++)
        {
            int32_t const m = mid[j];
            if (m < 0 || wall[m].x != cx || wall[m].y != cy)
                continue;
            int32_t const i  = (m - 1 < start) ? end : m - 1;
            int32_t const p2 = wall[m].point2;
            if (((wall[i].x + wall[p2].x) >> 1) - wall[m].x != 0)
            {
                int32_t const d = wall[wall[p2].point2].x - wall[p2].x;
                tw[num] = m, tv[num] = wall[m].x + d, ty[num++] = false;
                tw[num] = i, tv[num] = wall[i].x + d, ty[num++] = false;
                tw[num] = p2, tv[num] = wall[p2].x + d, ty[num++] = false;
            }
            else if (((wall[i].y + wall[p2].y) >> 1) - wall[m].y != 0)
            {
                int32_t const d = wall[wall[p2].point2].y - wall[p2].y;
                tw[num] = m, tv[num] = wall[m].y + d, ty[num++] = true;
                tw[num] = i, tv[num] = wall[i].y + d, ty[num++] = true;
                tw[num] = p2, tv[num] = wall[p2].y + d, ty[num++] = true;
            }
        }
        if (!num)
            continue;

        if (!navSavedWalls)
        {
            navSavedWalls = (vec2_t *)Xmalloc(numwalls * sizeof(vec2_t));
            for (int w = 0; w < numwalls; w++) navSavedWalls[w] = { wall[w].x, wall[w].y };
        }
        if (!before)
            before = (vec2_t *)Xmalloc(numwalls * sizeof(vec2_t));
        for (int w = 0; w < numwalls; w++) before[w] = { wall[w].x, wall[w].y };
        for (int32_t k = 0; k < num; k++)
            if (ty[k])
                wall[tw[k]].y = tv[k];
            else
                wall[tw[k]].x = tv[k];
        Nav_RecordWallDoor(s, before);
    }
    Xfree(before);
}

// ---- Force fields -----------------------------------------------------------
// W_FORCEFIELD walls with a lotag block until a switch with that lotag turns
// them off (G_OperateForceFields toggles them; shooting the switch counts
// too). The build turns them off; links that need one off are given its
// sector as a remote door with that lotag.

static bool Nav_IsFieldWall(int32_t w)
{
    auto const wal = &wall[w];
    return wal->overpicnum >= W_FORCEFIELD && wal->overpicnum <= W_FORCEFIELD + 2 && wal->lotag != 0 && wal->nextwall >= 0
           && (wal->cstat & CSTAT_WALL_BLOCK);
}

static void Nav_IndexForceFields(void)
{
    g_nav.sectField = (int16_t *)Xmalloc(numsectors * sizeof(int16_t));
    for (int32_t i = 0; i < numsectors; i++) g_nav.sectField[i] = -1;
    DO_FREE_AND_NULL(navFields);
    navNumFields = 0;
    navFields    = (NavField_t *)Xmalloc(max((int32_t)numwalls, 1) * sizeof(NavField_t));

    for (int32_t w = 0; w < numwalls; w++)
    {
        // One entry per two-sided field: the lower wall index of the pair.
        if (!Nav_IsFieldWall(w) || (wall[w].nextwall < w && Nav_IsFieldWall(wall[w].nextwall)))
            continue;
        // A field inside a door sector would hide the door's own lock: leave
        // those as they are (blocking).
        int32_t const sect = sectorofwall(w);
        if ((unsigned)sect >= (unsigned)numsectors || Nav_IsDoorSector(sect) || (sector[sect].lotag & 16384))
            continue;
        // A wide field is several wall segments: all of them open during the
        // build (only the first did, so links through the others were never
        // made), and the first stands for the sector.
        if (g_nav.sectField[sect] < 0)
            g_nav.sectField[sect] = (int16_t)w;
        navFields[navNumFields].wall = (int16_t)w;
        navFields[navNumFields].sect = (int16_t)sect;
        navNumFields++;
    }
}

static void Nav_SetFields(bool open)
{
    for (int32_t f = 0; f < navNumFields; f++)
    {
        auto const    fd = &navFields[f];
        int32_t const nw = wall[fd->wall].nextwall;
        if (open)
        {
            fd->cstat = wall[fd->wall].cstat, fd->cstatNext = wall[nw].cstat;
            wall[fd->wall].cstat = wall[nw].cstat = 0;
        }
        else
            wall[fd->wall].cstat = fd->cstat, wall[nw].cstat = fd->cstatNext;
    }
    navFieldsOpen = open;
}

int16_t BotNav_FieldWall(int16_t sect)
{
    return (g_nav.sectField && (unsigned)sect < (unsigned)numsectors) ? g_nav.sectField[sect] : -1;
}

// The heights a sector's explosive effectors (SE13) restore when set off
// (actors.cpp, SE_13_EXPLOSIVE): one with ang 512 restores only the surface
// it was nearer to (owner 1: the ceiling, owner 0: the floor), any other both.
// A sector can have one of each (E2L6 110, E2L7 376, E3L8 49).
static void Nav_BreakOpenHeights(int16_t s, int32_t *ceilz, int32_t *floorz)
{
    *ceilz  = sector[s].ceilingz;
    *floorz = sector[s].floorz;
    for (int32_t i = headspritesect[s]; i >= 0; i = nextspritesect[i])
        if (sprite[i].statnum == STAT_EFFECTOR && sprite[i].lotag == SE_13_EXPLOSIVE)
        {
            if (sprite[i].ang != 512 || sprite[i].owner)
                *ceilz = actor[i].t_data[0];
            if (sprite[i].ang != 512 || !sprite[i].owner)
                *floorz = actor[i].t_data[1];
        }
}

// DOORSHOCK sprites (the arcs at the ends of E2's doors) are solid, and every
// tick their actor stretches them from the door's floor to its ceiling
// (actors.cpp). At map load they still stand where the editor put them (E2L5
// door 99: 68 units under its floor), so the build never met them and bots
// walked into them in open doorways. Place them as the actor will for the
// doors as the build holds them; Nav_RestoreWorld puts them back.
static int16_t navShockSprite[512];
static int32_t navShockZ[512];
static uint8_t navShockRepeat[512][2];
static int32_t navNumShocks;

static void Nav_PlaceDoorShocks(void)
{
    navNumShocks = 0;
    for (int32_t i = 0; i < MAXSPRITES && navNumShocks < ARRAY_SSIZE(navShockSprite); i++)
    {
        auto const s = &sprite[i];
        if (s->statnum == MAXSTATUS || s->picnum != DOORSHOCK || (unsigned)s->sectnum >= (unsigned)numsectors)
            continue;
        navShockSprite[navNumShocks]    = (int16_t)i;
        navShockZ[navNumShocks]         = s->z;
        navShockRepeat[navNumShocks][0] = s->xrepeat, navShockRepeat[navNumShocks][1] = s->yrepeat;
        navNumShocks++;
        auto const sec = &sector[s->sectnum];
        s->yrepeat     = (uint8_t)min((klabs(sec->ceilingz - sec->floorz) >> 9) + 4, 255);
        s->xrepeat     = 16;
        s->z           = sec->floorz;
    }
}

// A turnstile: a sector that turns for ever (SE0 about an SE1 pivot, no
// bridge) with room to stand in and blocking walls on its borders. Its arms
// sweep the sector around it (E3L6's crosses 2 and 19 inside the octagons 4
// and 20, E4L4's five pairs of arms).
static bool Nav_IsTurnstile(int16_t s)
{
    if ((unsigned)s >= (unsigned)numsectors || sector[s].lotag == ST_30_ROTATE_RISE_BRIDGE || sector[s].floorz - sector[s].ceilingz < NAV_EYE_STAND)
        return false;
    bool turns = false;
    for (int32_t i = headspritesect[s]; i >= 0 && !turns; i = nextspritesect[i])
        turns = sprite[i].statnum == STAT_EFFECTOR && sprite[i].lotag == SE_0_ROTATING_SECTOR;
    if (!turns)
        return false;
    for (int32_t w = sector[s].wallptr, we = w + sector[s].wallnum; w < we; w++)
        if (wall[w].nextwall >= 0 && ((wall[w].cstat | wall[wall[w].nextwall].cstat) & CSTAT_WALL_BLOCK))
            return true;
    return false;
}

static void Nav_OpenDoors(void)
{
    Nav_OpenWallDoors();
    Nav_SetFields(true);

    // Sectors saved before (gates turned out) stay in the list:
    // Nav_RestoreWorld puts them all back and empties it.
    for (int s = 0; s < numsectors; s++)
    {
        auto          sec   = &sector[s];
        int32_t const lotag = Nav_SectLotag(s);

        if (BotNav_IsBreakable(s))
        {
            // Blown open: the heights the explosive effectors restore.
            Nav_SaveSector(s);
            Nav_BreakOpenHeights(s, &sec->ceilingz, &sec->floorz);
            continue;
        }

        if (BotNav_IsOneShot(s))
        {
            // Where its movers take it for good.
            Nav_SaveSector(s);
            Nav_CarrySprites(s, g_nav.sectOneShotZ[s * 2] - sec->floorz);
            sec->floorz   = g_nav.sectOneShotZ[s * 2];
            sec->ceilingz = g_nav.sectOneShotZ[s * 2 + 1];
            continue;
        }

        if (BotNav_IsFenceDoor(s))
        {
            // Open = its fence out of the way.
            int32_t curF, curC, togF, togC;
            Nav_MoverStates((int16_t)s, &curF, &curC, &togF, &togC);
            if (curF != g_nav.sectFenceZ[s])
            {
                // To the height found at the marking: the other state can
                // depend on neighbours this loop has moved since.
                Nav_SaveSector(s);
                Nav_CarrySprites(s, g_nav.sectFenceZ[s] - sec->floorz);
                sec->floorz = g_nav.sectFenceZ[s], sec->ceilingz = togC;
            }
            continue;
        }

        // A swing door's panel is a raised block whatever its height says
        // (E1L6's double door south of sector 323).
        if (sec->floorz - sec->ceilingz >= NAV_HEADROOM_STAND + (8 << 8) && lotag != ST_23_SWINGING_DOOR)
            continue;  // Already open.

        if (BotNav_IsSEDoor(s))
        {
            // Open = whichever of its two states has the headroom.
            int32_t curF, curC, togF, togC;
            Nav_MoverStates((int16_t)s, &curF, &curC, &togF, &togC);
            Nav_SaveSector(s);
            if (togF - togC > curF - curC)
            {
                Nav_CarrySprites(s, togF - sec->floorz);
                sec->floorz = togF, sec->ceilingz = togC;
            }
            continue;
        }

        switch (lotag)
        {
            case ST_20_CEILING_DOOR:
            case ST_29_TEETH_DOOR:
                Nav_SaveSector(s);
                sec->ceilingz = Nav_NeighborCeilingAbove(s);
                break;
            case ST_21_FLOOR_DOOR:
                Nav_SaveSector(s);
                sec->floorz = Nav_NeighborFloorBelow(s, sec->ceilingz);
                break;
            case ST_22_SPLITTING_DOOR:
                {
                    Nav_SaveSector(s);
                    int32_t const newFloor = Nav_NeighborFloorBelow(s, sec->floorz);
                    int32_t const newCeil  = Nav_NeighborCeilingAbove(s);
                    sec->floorz            = newFloor;
                    sec->ceilingz          = newCeil;
                    break;
                }
            case ST_9_SLIDING_ST_DOOR:
            case ST_23_SWINGING_DOOR:
            case ST_25_SLIDING_DOOR:
            case ST_26_SPLITTING_ST_DOOR:
                {
                    // These doors move their walls out of the way. Model "open" as
                    // the panel vanishing: take the heights of the lowest-floored
                    // neighbour that is tall enough to walk in.
                    int32_t bestFloor = INT32_MIN, bestCeil = 0;
                    for (int32_t w = sec->wallptr, we = w + sec->wallnum; w < we; w++)
                    {
                        int16_t const ns = wall[w].nextsector;
                        if (ns < 0 || Nav_IsDoorSector(ns))
                            continue;
                        if (sector[ns].floorz - sector[ns].ceilingz >= NAV_HEADROOM_STAND && sector[ns].floorz > bestFloor)
                            bestFloor = sector[ns].floorz, bestCeil = sector[ns].ceilingz;
                    }
                    if (bestFloor != INT32_MIN)
                    {
                        Nav_SaveSector(s);
                        sec->floorz   = bestFloor;
                        sec->ceilingz = bestCeil;
                    }
                    // A swing door made of bars or glass is no block but a
                    // sliver as high as the room with a blocking masked wall
                    // (E1L3's cell doors 319 and 322: the only way out of two
                    // spawn rooms). The wall turns away with the panel.
                    if (lotag == ST_23_SWINGING_DOOR && BotNav_SwingSE(s) >= 0)
                        for (int32_t w = sec->wallptr, we = w + sec->wallnum; w < we; w++)
                        {
                            int32_t const pair[2] = { w, wall[w].nextwall };
                            for (int32_t k = 0; k < 2 && pair[1] >= 0; k++)
                                if ((wall[pair[k]].cstat & CSTAT_WALL_BLOCK) && navNumBars < ARRAY_SSIZE(navBarWall))
                                {
                                    navBarWall[navNumBars] = (int16_t)pair[k], navBarCstat[navNumBars++] = wall[pair[k]].cstat;
                                    wall[pair[k]].cstat &= ~CSTAT_WALL_BLOCK;
                                }
                        }
                    break;
                }
        }
    }

    // Where a turnstile's arms stood at map load they cut the sector around
    // them into parts with no link between them, and the far side of each
    // (1,249 nodes with a spawn point on E3L6) was cut off. A player pushing
    // at an arm is let through as it turns, so the arms are no wall to the
    // graph. The sector around is sampled after this (BotNav_BuildForMap).
    for (int16_t s = 0; s < numsectors; s++)
    {
        if (!Nav_IsTurnstile(s))
            continue;
        for (int32_t w = sector[s].wallptr, we = w + sector[s].wallnum; w < we; w++)
        {
            int32_t const pair[2] = { w, wall[w].nextwall };
            for (int32_t k = 0; k < 2 && pair[1] >= 0; k++)
                if ((wall[pair[k]].cstat & CSTAT_WALL_BLOCK) && navNumBars < ARRAY_SSIZE(navBarWall))
                {
                    navBarWall[navNumBars] = (int16_t)pair[k], navBarCstat[navNumBars++] = wall[pair[k]].cstat;
                    wall[pair[k]].cstat &= ~CSTAT_WALL_BLOCK;
                }
        }
    }

    // Panes of glass: broken by the first shot, so no wall to the graph.
    for (int32_t w = 0; w < numwalls; w++)
        if (BotNav_GlassWall(w) && navNumBars < ARRAY_SSIZE(navBarWall))
        {
            navBarWall[navNumBars] = (int16_t)w, navBarCstat[navNumBars++] = wall[w].cstat;
            wall[w].cstat &= ~CSTAT_WALL_BLOCK;
        }

    Nav_PlaceDoorShocks();
}

static void Nav_HidePlayers(void)
{
    for (int ALL_PLAYERS(i))
    {
        if (g_player[i].ps == NULL || g_player[i].ps->i < 0)
            continue;
        auto spr               = &sprite[g_player[i].ps->i];
        navSavedPlayerCstat[i] = spr->cstat;
        spr->cstat &= ~(CSTAT_SPRITE_BLOCK | CSTAT_SPRITE_BLOCK_HITSCAN);
    }
}

// Can this node be reached from a spawn without flying?
bool BotNav_OnFoot(int32_t node)
{
    return g_nav.nodeFoot && (unsigned)node < (unsigned)g_nav.numNodes && g_nav.nodeFoot[node];
}

// A prop the game's script breaks at a few hits and that never comes back:
// a desk phone, a lamp, a mop, a food tray (GAME.CON's breakobject actors,
// strength WEAK or MEDIUMSTRENGTH). A player stands on a blocking face
// sprite's top anywhere in a square around it, so E4L2's desk phone 675 put
// a row of nodes 6 units over the counter, with walks up to them from the
// floor 30 units below; once someone shot the phone the nodes hung in the
// air and bots slid along the counter for 17 seconds. Tougher actors
// (barrels that explode, the women) stay as they are.
bool BotNav_IsBreakProp(int32_t i)
{
    if ((unsigned)i >= MAXSPRITES)
        return false;
    auto const s = &sprite[i];
    // STAT_STANDABLE too: the game moves barrels, cans and the wooden horse
    // there from STAT_ZOMBIEACTOR when a player first sees them (G_MoveZombieActors
    // in actors.cpp). The build hid E4L7's nuke barrels (strength 10) and
    // then no bot shot them: they pushed at the pads' clip boxes.
    if ((s->statnum != STAT_ACTOR && s->statnum != STAT_ZOMBIEACTOR && s->statnum != STAT_STANDABLE)
        || (s->cstat & (CSTAT_SPRITE_BLOCK | CSTAT_SPRITE_ALIGNMENT_MASK)) != CSTAT_SPRITE_BLOCK || s->picnum == APLAYER || A_CheckEnemySprite(s))
        return false;
    // The cans with something in them are no script actors: the game's own
    // code breaks one at any hit (E3L11 200: two trash cans, 31 units high
    // and 968 across to getzrange, carried 24 nodes with tall jumps from
    // their tops onto the ledge 202; the first stray shot left the nodes in
    // the air, and bots pushed at the wall under the ledge).
    if (s->picnum == CANWITHSOMETHING || s->picnum == CANWITHSOMETHING2 || s->picnum == CANWITHSOMETHING3 || s->picnum == CANWITHSOMETHING4)
        return true;
    int32_t const strength = G_DefaultActorHealthForTile(s->picnum);
    return strength >= 1 && strength <= 10;
}

// Fans block until shot, and bots shoot one in their way (bot_path.cpp):
// build as if they were broken. Breakable props the same.
// Nav_RestoreWorld puts them back.
static void Nav_HideFans(void)
{
    navNumFans = 0;
    for (int32_t i = 0; i < MAXSPRITES && navNumFans < ARRAY_SSIZE(navFanSprite); i++)
    {
        if (sprite[i].statnum == MAXSTATUS)
            continue;
        // A crack goes with the breakable it sets off (E3L1 72 -> 74: the
        // crack stands in the gap the blast opens).
        bool crack = false;
        if (sprite[i].picnum >= CRACK1 && sprite[i].picnum <= CRACK4 && sprite[i].hitag > 0 && (sprite[i].cstat & CSTAT_SPRITE_BLOCK))
            for (int32_t j = headspritestat[STAT_EFFECTOR]; j >= 0 && !crack; j = nextspritestat[j])
                crack = sprite[j].lotag == SE_13_EXPLOSIVE && sprite[j].hitag == sprite[i].hitag;
        // A monster the game settings leave out (monsters off, or one above the
        // skill) is no more than a ghost: A_Spawn takes its size and puts it in
        // STAT_MISC, where the first tick deletes it. Until then it still
        // blocks, with no height: a platform at its feet that a walk "steps"
        // onto (E4L4 371: a drone on a ledge 32 units up; bots pushed at the
        // ledge for good) and a bar across a crouched sweep.
        bool const ghost = sprite[i].statnum == STAT_MISC && sprite[i].xrepeat == 0 && (sprite[i].cstat & (CSTAT_SPRITE_BLOCK | CSTAT_SPRITE_BLOCK_HITSCAN));
        // The other way round: GAME.CON makes these two block the first time
        // their code runs (cstat 257, the speaker 289), which is after the
        // build, or once a player has seen them. Built without it, the graph
        // had nodes inside the meat's clip box (E4L1 370: bots slid along it,
        // replanning).
        if ((sprite[i].picnum == HOTMEAT || sprite[i].picnum == SPEAKER) && (sprite[i].statnum == STAT_ACTOR || sprite[i].statnum == STAT_ZOMBIEACTOR)
            && sprite[i].xrepeat > 0 && !(sprite[i].cstat & CSTAT_SPRITE_BLOCK))
        {
            navFanSprite[navNumFans] = (int16_t)i, navFanCstat[navNumFans++] = sprite[i].cstat;
            sprite[i].cstat |= CSTAT_SPRITE_BLOCK | CSTAT_SPRITE_BLOCK_HITSCAN;
            continue;
        }
        if (ghost || crack || (sprite[i].picnum == FANSPRITE && (sprite[i].cstat & CSTAT_SPRITE_BLOCK)) || BotNav_IsBreakProp(i))
        {
            navFanSprite[navNumFans] = (int16_t)i, navFanCstat[navNumFans++] = sprite[i].cstat;
            sprite[i].cstat &= ~(CSTAT_SPRITE_BLOCK | CSTAT_SPRITE_BLOCK_HITSCAN);
        }
    }
}

static void Nav_RestoreWorld(void)
{
    for (int32_t i = navNumShocks - 1; i >= 0; i--)
    {
        auto const s = &sprite[navShockSprite[i]];
        s->z = navShockZ[i], s->xrepeat = navShockRepeat[i][0], s->yrepeat = navShockRepeat[i][1];
    }
    navNumShocks = 0;

    for (int32_t i = navNumCarried - 1; i >= 0; i--) sprite[navCarried[i].sprite].z = navCarried[i].z;
    DO_FREE_AND_NULL(navCarried);
    navNumCarried = 0;

    for (int32_t i = navNumQuakes - 1; i >= 0; i--)
    {
        // Only the height this pass moved: a one-shot room's is put back below.
        auto const sec   = &sector[navQuakes[i].sect];
        sec->floorheinum = navQuakes[i].heinum;
        if (navQuakes[i].floorz != INT32_MAX)
            sec->floorz = navQuakes[i].floorz;
    }
    DO_FREE_AND_NULL(navQuakes);
    navNumQuakes = 0;

    for (int i = navNumSavedSectors - 1; i >= 0; i--)
    {
        sector[navSavedSectors[i].sect].floorz   = navSavedSectors[i].floorz;
        sector[navSavedSectors[i].sect].ceilingz = navSavedSectors[i].ceilingz;
    }

    DO_FREE_AND_NULL(navSavedSectors);
    navNumSavedSectors = 0;

    if (navSavedWalls)
    {
        for (int w = 0; w < numwalls; w++) wall[w].x = navSavedWalls[w].x, wall[w].y = navSavedWalls[w].y;
        DO_FREE_AND_NULL(navSavedWalls);
    }
    DO_FREE_AND_NULL(navMovedWalls);
    DO_FREE_AND_NULL(navWallDoors);
    navNumMovedWalls = navNumWallDoors = 0;

    if (navFieldsOpen)
        Nav_SetFields(false);
    for (int32_t i = navNumBars - 1; i >= 0; i--) wall[navBarWall[i]].cstat = navBarCstat[i];
    navNumBars = 0;

    for (int ALL_PLAYERS(i))
    {
        if (g_player[i].ps == NULL || g_player[i].ps->i < 0)
            continue;
        sprite[g_player[i].ps->i].cstat = navSavedPlayerCstat[i];
    }
    for (int32_t i = navNumFans - 1; i >= 0; i--) sprite[navFanSprite[i]].cstat = navFanCstat[i];
    navNumFans = 0;
}

// ---- Lifts ------------------------------------------------------------------
// ST16/17 platforms and ST18/19 elevators move between their resting floor and
// a neighbour's floor when used (see G_OperateSectors). We sample both levels
// and link each with the lift held at that level.

bool BotNav_IsLift(int16_t sect)
{
    return g_nav.liftZ[0] && (unsigned)sect < (unsigned)numsectors && g_nav.liftZ[0][sect] != INT32_MIN;
}

bool BotNav_LiftAt(int16_t sect, int32_t level)
{
    if (!BotNav_IsLift(sect))
        return true;
    return klabs(sector[sect].floorz - g_nav.liftZ[level & 1][sect]) < (2 << 8) && GetAnimationGoal(sect, SECTANIM_FLOOR) == -1;
}

static void Nav_ComputeLifts(void)
{
    for (int i = 0; i < 2; i++)
    {
        g_nav.liftZ[i]    = (int32_t *)Xmalloc(numsectors * sizeof(int32_t));
        g_nav.liftCeil[i] = (int32_t *)Xmalloc(numsectors * sizeof(int32_t));
    }
    g_nav.numLifts = 0;

    for (int s = 0; s < numsectors; s++)
    {
        g_nav.liftZ[0][s] = g_nav.liftZ[1][s] = INT32_MIN;

        int32_t const lotag  = Nav_SectLotag(s);
        int32_t const floorZ = sector[s].floorz, ceilZ = sector[s].ceilingz;
        int           n = -1;

        if (lotag == ST_16_PLATFORM_DOWN || lotag == ST_17_PLATFORM_UP)
        {
            n = nextsectorneighborz(s, floorZ, 1, 1);
            if (n < 0)
                n = nextsectorneighborz(s, floorZ, 1, -1);
        }
        else if (lotag == ST_18_ELEVATOR_DOWN || lotag == ST_19_ELEVATOR_UP)
        {
            n = nextsectorneighborz(s, floorZ, 1, -1);
            if (n < 0)
                n = nextsectorneighborz(s, floorZ, 1, 1);
        }

        if (n < 0 || klabs(sector[n].floorz - floorZ) < (16 << 8))
            continue;

        g_nav.liftZ[0][s]    = floorZ;
        g_nav.liftCeil[0][s] = ceilZ;
        g_nav.liftZ[1][s]    = sector[n].floorz;
        g_nav.liftCeil[1][s] = (lotag >= ST_18_ELEVATOR_DOWN) ? sector[n].floorz + (ceilZ - floorZ) : ceilZ;
        g_nav.numLifts++;
    }
}

static void Nav_SetLift(int s, int32_t level)
{
    sector[s].floorz   = g_nav.liftZ[level][s];
    sector[s].ceilingz = g_nav.liftCeil[level][s];
}

static void Nav_SetAllLifts(int32_t level)
{
    for (int s = 0; s < numsectors; s++)
        if (g_nav.liftZ[0][s] != INT32_MIN)
            Nav_SetLift(s, level);
}

// Offline reports test pairs as the build did, with lifts at a level; these
// keep the lifts' real heights (level 0 is where they were at map load, not
// where they are now) and put them back.
static int32_t *Nav_SaveLifts(void)
{
    if (!g_nav.numLifts)
        return NULL;
    int32_t *saved = (int32_t *)Xmalloc(2 * numsectors * sizeof(int32_t));
    for (int s = 0; s < numsectors; s++) saved[2 * s] = sector[s].floorz, saved[2 * s + 1] = sector[s].ceilingz;
    return saved;
}

static void Nav_RestoreLifts(int32_t *saved)
{
    if (!saved)
        return;
    for (int s = 0; s < numsectors; s++)
        if (BotNav_IsLift(s))
            sector[s].floorz = saved[2 * s], sector[s].ceilingz = saved[2 * s + 1];
    Xfree(saved);
}

static int32_t Nav_EyeOffset(int sect, bool crouch)
{
    switch (Nav_SectLotag(sect))
    {
        case ST_1_ABOVE_WATER: return NAV_EYE_WADE;
        case ST_2_UNDERWATER: return NAV_EYE_SWIM;
    }
    return crouch ? NAV_EYE_CROUCH : NAV_EYE_STAND;
}

// ---- Node sampling --------------------------------------------------------

static int32_t navCurSpacing = NAV_GRID;

// Do sectors a and b share a red wall?
static bool Nav_SectorsTouch(int16_t a, int16_t b)
{
    for (int32_t w = sector[a].wallptr, we = w + sector[a].wallnum; w < we; w++)
        if (wall[w].nextsector == b)
            return true;
    return false;
}

// Is sector s, where a test ended next to node b, another copy of b's place?
// Sectors may overlap at the same height (E3L10: several copies of one area,
// 94 over 55, 53 over 72); a sweep in one never reaches the other, though
// the floor heights match. A sector that only lies near b's spot is fine.
// The copy of b's spot can also be in a sector beside s: a test that ends
// within its arrival radius of b, one sector short of the spot (E3L10: the
// corridors round the four arenas lie over each other, and 1,900 jumps from
// an arena onto its corridor "landed" on nodes of the other three; a bot then
// followed a path through an arena it was not in). Not when b's sector is
// within two portals of s: then it is the same place.
static bool Nav_OverlapsNode(int16_t s, NavNode_t const *b)
{
    if (s == b->sect || Nav_SectorsTouch(s, b->sect))
        return false;
    if (inside(b->pos.x, b->pos.y, s) == 1)
        return true;
    bool copy = false;
    for (int32_t w = sector[s].wallptr, we = w + sector[s].wallnum; w < we; w++)
    {
        int16_t const ns = wall[w].nextsector;
        if (ns < 0)
            continue;
        if (Nav_SectorsTouch(ns, b->sect))
            return false;
        if (!copy && inside(b->pos.x, b->pos.y, ns) == 1)
            copy = true;
    }
    return copy;
}

// Solid props (pods, chairs, hydrants, vases, door shocks): blocking face
// sprites, listed once the players and fans are hidden for the build.
static int16_t navPropSprite[MAXSPRITES];
static int32_t navNumProps;
// The fences of fence doors (blocking wall sprites on a floor that moves), listed with them.
static int16_t navFenceSprite[MAXSPRITES];
static int32_t navNumFences;

static void Nav_ListProps(void)
{
    navNumProps = 0;
    for (int32_t i = 0; i < MAXSPRITES; i++)
    {
        auto const s = &sprite[i];
        if (s->statnum == MAXSTATUS || (s->cstat & (CSTAT_SPRITE_BLOCK | CSTAT_SPRITE_ALIGNMENT_MASK)) != CSTAT_SPRITE_BLOCK || s->picnum == APLAYER
            || A_CheckEnemySprite(s))
            continue;
        navPropSprite[navNumProps++] = (int16_t)i;
    }
    navNumFences = 0;
    for (int32_t i = 0; i < MAXSPRITES; i++)
    {
        auto const s = &sprite[i];
        if (s->statnum != MAXSTATUS && (s->cstat & (CSTAT_SPRITE_BLOCK | CSTAT_SPRITE_ALIGNMENT_MASK)) == (CSTAT_SPRITE_BLOCK | CSTAT_SPRITE_ALIGNMENT_WALL)
            && BotNav_IsFenceDoor(s->sectnum))
            navFenceSprite[navNumFences++] = (int16_t)i;
    }
}

// Would a player with the eye at eyeZ at (x, y) stand inside the clip band
// of a fence door's fence while it is in the way? (Its own sector and those
// beside it are sampled with it out of the way; this is for nodes further
// off. Fences that never move are not looked at: see the design doc.)
// clipmove holds a player
// walldist * sin 45 (116) off its face and half that off its back, between
// its ends, and like a prop's box the band stops only crossings: a node in
// it walks out both ways, and a jump that "lands" on it from one side has a
// walk on through the sprite (E2L2 232: a fence on a riser down the middle
// of a strip 128 wide, every node of the strip within the band; bots pushed
// at the fence for a way to the room behind it).
static bool Nav_InsideFence(int32_t x, int32_t y, int32_t eyeZ, int32_t flordist)
{
    for (int32_t k = 0; k < navNumFences; k++)
    {
        auto const s = &sprite[navFenceSprite[k]];
        if (klabs(x - s->x) > 2048 || klabs(y - s->y) > 2048)
            continue;
        // Its two ends, as clipmove's get_wallspr_points makes them.
        int32_t xoff = picanm[s->picnum].xofs + s->xoffset;
        if (s->cstat & CSTAT_SPRITE_XFLIP)
            xoff = -xoff;
        int32_t const dax = sintable[s->ang & 2047] * s->xrepeat, day = sintable[(s->ang + 1536) & 2047] * s->xrepeat;
        int32_t const len = tilesiz[s->picnum].x, mid = (len >> 1) + xoff;
        vec2_t const  p1 = { s->x - mulscale16(dax, mid), s->y - mulscale16(day, mid) };
        vec2_t const  p2 = { p1.x + mulscale16(dax, len), p1.y + mulscale16(day, len) };
        // Along it, and out from its face (the way it looks).
        int32_t const nx = sintable[(s->ang + 512) & 2047], ny = sintable[s->ang & 2047];
        int32_t const out   = mulscale14(x - s->x, nx) + mulscale14(y - s->y, ny);
        int32_t const reach = mulscale14(sintable[768], PLAYER_WALLDIST);
        if (out >= reach || out <= -(reach >> 1) || (out < 0 && (s->cstat & CSTAT_SPRITE_ONE_SIDED)))
            continue;
        if ((int64_t)(p2.x - p1.x) * (x - p1.x) + (int64_t)(p2.y - p1.y) * (y - p1.y) < 0
            || (int64_t)(p1.x - p2.x) * (x - p2.x) + (int64_t)(p1.y - p2.y) * (y - p2.y) < 0)
            continue;
        int32_t       height;
        int32_t const bottom = s->z + spriteheightofs(navFenceSprite[k], &height, 1);
        if (eyeZ > bottom - height - flordist && eyeZ < bottom + (4 << 8))
            return true;
    }
    return false;
}

// Every blocking wall-aligned sprite (bars, a fence, a grate), and the sectors
// within two of one, for Nav_CrossesBars.
static int16_t navRailSprite[MAXSPRITES];
static int32_t navNumRails;
static uint8_t navSectBars[MAXSECTORS];

static void Nav_IndexBars(void)
{
    navNumRails = 0;
    Bmemset(navSectBars, 0, sizeof(navSectBars));
    for (int32_t i = 0; i < MAXSPRITES; i++)
    {
        auto const s = &sprite[i];
        if (s->statnum == MAXSTATUS || (unsigned)s->sectnum >= (unsigned)numsectors
            || (s->cstat & (CSTAT_SPRITE_BLOCK | CSTAT_SPRITE_ALIGNMENT_MASK)) != (CSTAT_SPRITE_BLOCK | CSTAT_SPRITE_ALIGNMENT_WALL))
            continue;
        // Vent grates and panels break at any hit: the graph runs through
        // them and a bot shoots the one in its way (Path_IsFan).
        if (s->picnum == FANSPRITE || s->picnum == GRATE1 || s->picnum == CIRCLEPANNEL || s->picnum == PANNEL1 || s->picnum == PANNEL2 || s->picnum == PANNEL3)
            continue;
        navRailSprite[navNumRails++] = (int16_t)i;
        navSectBars[s->sectnum]      = 3;
    }
    for (int32_t level = 3; level > 1; level--)
        for (int16_t s = 0; s < numsectors; s++)
            if (navSectBars[s] == level)
                for (int32_t w = sector[s].wallptr, we = w + sector[s].wallnum; w < we; w++)
                    if (wall[w].nextsector >= 0 && !navSectBars[wall[w].nextsector])
                        navSectBars[wall[w].nextsector] = (uint8_t)(level - 1);
}

// Does the straight line from a to b cross a blocking wall-aligned sprite
// that stops a player with the eye at eyeA at a and at eyeB at b? No moving
// player gets through one, but a node can lie inside its clip band (116 units
// in front, 58 behind) or on its line, and a sweep or a jump that starts
// there is behind the sprite's clip line to clipmove and goes through (E4L2
// 70: an alcove behind a grate 512 wide, one node at the grate's end on its
// line, one walk link each way; bots pushed at the grate for the item
// behind it). Throwing out the nodes cut real ways along such sprites (sixth
// batch), so the nodes stay and only the links across go. The sprite counts
// 58 units past each end: its side blockers reach 116.
static int32_t Nav_BarsCrossed(NavNode_t const *a, NavNode_t const *b, int32_t eyeA, int32_t eyeB, int32_t flordist)
{
    if (!navSectBars[a->sect] && !navSectBars[b->sect])
        return -1;
    for (int32_t k = 0; k < navNumRails; k++)
    {
        int32_t const i = navRailSprite[k];
        auto const    s = &sprite[i];
        // As it is now: the build hides some and sinks others.
        if (s->statnum == MAXSTATUS || (s->cstat & (CSTAT_SPRITE_BLOCK | CSTAT_SPRITE_ALIGNMENT_MASK)) != (CSTAT_SPRITE_BLOCK | CSTAT_SPRITE_ALIGNMENT_WALL))
            continue;
        if (klabs(a->pos.x - s->x) > 8192 || klabs(a->pos.y - s->y) > 8192)
            continue;
        // Its two ends, as clipmove's get_wallspr_points makes them.
        int32_t xoff = picanm[s->picnum].xofs + s->xoffset;
        if (s->cstat & CSTAT_SPRITE_XFLIP)
            xoff = -xoff;
        int32_t const dax = sintable[s->ang & 2047] * s->xrepeat, day = sintable[(s->ang + 1536) & 2047] * s->xrepeat;
        int32_t const tl = tilesiz[s->picnum].x, mid = (tl >> 1) + xoff;
        vec2_t const  p1 = { s->x - mulscale16(dax, mid), s->y - mulscale16(day, mid) };
        vec2_t const  p2 = { p1.x + mulscale16(dax, tl), p1.y + mulscale16(day, tl) };
        int64_t const dx = p2.x - p1.x, dy = p2.y - p1.y;
        int64_t const len = Nav_Dist2D((int32_t)dx, (int32_t)dy);
        if (len < 1)
            continue;
        // Which side each end is on (clipmove's own test: 0 or more is in
        // front), and where along the sprite the line crosses, times len.
        int64_t const sideA = dx * (a->pos.y - p1.y) - dy * (a->pos.x - p1.x), sideB = dx * (b->pos.y - p1.y) - dy * (b->pos.x - p1.x);
        if ((sideA > 0 && sideB > 0) || (sideA < 0 && sideB < 0))
            continue;
        // From behind, a one-sided one stops nobody; and a player gets onto
        // its line only from behind (from the front it holds them 116 off),
        // so a node on the line is past it (E2L7 366: the lower bunks' side
        // rails, the way off the bunk).
        if ((s->cstat & CSTAT_SPRITE_ONE_SIDED) && sideA <= 0)
            continue;
        int64_t const tA = dx * (a->pos.x - p1.x) + dy * (a->pos.y - p1.y), tB = dx * (b->pos.x - p1.x) + dy * (b->pos.y - p1.y);
        int64_t const absA = sideA < 0 ? -sideA : sideA, absB = sideB < 0 ? -sideB : sideB;
        int64_t const lo = -58 * len, hi = len * len + 58 * len;
        if (absA + absB == 0)
        {
            if (max(tA, tB) < lo || min(tA, tB) > hi)
                continue;  // Both on its line, beyond one end.
        }
        else
        {
            int64_t const at = tA + (tB - tA) * absA / (absA + absB);
            if (at < lo || at > hi)
                continue;
        }
        int32_t       height;
        int32_t const bottom = s->z + spriteheightofs((int16_t)i, &height, 1);
        if (eyeA > bottom - height - flordist && eyeA < bottom + (4 << 8) && eyeB > bottom - height - flordist && eyeB < bottom + (4 << 8))
            return i;
    }
    return -1;
}

static bool Nav_CrossesBars(NavNode_t const *a, NavNode_t const *b, int32_t eyeA, int32_t eyeB, int32_t flordist)
{
    return Nav_BarsCrossed(a, b, eyeA, eyeB, flordist) >= 0;
}

// Would a player with the eye at eyeZ at (x, y) stand inside a prop's clip box?
// clipmove (clip.cpp) keeps players out of the square of half-size clipdist*4
// + walldist around a face sprite whose height band, widened by the step
// height under it, holds the eye, but stops only crossings: from inside, a
// walk out passes, so its copied walk back in (Nav_TryPair) was a link no one
// could take (E2L4: nodes beside pod 714, which bots pushed against).
static bool Nav_InsideProp(int32_t x, int32_t y, int32_t eyeZ, int32_t flordist)
{
    for (int32_t k = 0; k < navNumProps; k++)
    {
        auto const    s    = &sprite[navPropSprite[k]];
        int32_t const half = (s->clipdist << 2) + PLAYER_WALLDIST;
        if (klabs(x - s->x) >= half || klabs(y - s->y) >= half)
            continue;
        int32_t       height;
        int32_t const bottom = s->z + spriteheightofs(navPropSprite[k], &height, 1);
        if (eyeZ > bottom - height - flordist && eyeZ < bottom + PMINHEIGHT)
            return true;
    }
    return false;
}

// standZ: the top of a sprite walkway to stand on (see Nav_SampleSector), or
// INT32_MAX for the sector's own floor.
static void Nav_TryAddNode(int32_t x, int32_t y, int16_t sect, uint16_t flags, int32_t standZ = INT32_MAX)
{
    bool const onSprite = standZ != INT32_MAX;
    vec3_t     pos      = { x, y, (onSprite ? standZ : getflorzofslope(sect, x, y)) - Nav_EyeOffset(sect, false) };
    int16_t    psec     = sect;

    // A crawlspace lower than standing eye height: probe from just under its
    // ceiling, or the ceiling reads as a floor.
    pos.z = max(pos.z, getceilzofslope(sect, x, y) + (4 << 8));

    // Same clearances as the pushmove in P_ProcessInput.
    if (pushmove(&pos, &psec, PLAYER_WALLDIST, (4L << 8), PLAYER_STEP_HEIGHT, CLIPMASK0) < 0 || psec != sect)
        return;

    if (Nav_Dist2D(pos.x - x, pos.y - y) > NAV_PUSH_MAX)
        return;

    int32_t ceilZ, ceilHit, floorZ, floorHit;
    getzrange(&pos, sect, &ceilZ, &ceilHit, &floorZ, &floorHit, 163L, CLIPMASK0);

    // The walkway's height, whatever holds it there: its last stretch can
    // rest on the floor of the room it leads into.
    if (onSprite && klabs(floorZ - standZ) > (1 << 8))
        return;

    // A flat sprite exactly at the probe's height is neither floor nor ceiling
    // to getzrange. E2L7 294: a vent crosses the canyon as a tube of floor
    // sprites with roof sprites 40 units over them, the standing eye's height;
    // its nodes stood upright "through" the roof. Look again from the
    // crouched eye for a flat sprite overhead.
    if (floorZ - NAV_EYE_CROUCH > pos.z)
    {
        int32_t      ceilZ2, ceilHit2, floorZ2, floorHit2;
        vec3_t const low = { pos.x, pos.y, floorZ - NAV_EYE_CROUCH };
        getzrange(&low, sect, &ceilZ2, &ceilHit2, &floorZ2, &floorHit2, 163L, CLIPMASK0);
        if (floorZ2 == floorZ && ceilZ2 > ceilZ && (ceilHit2 & 49152) == 49152 && (sprite[ceilHit2 & (MAXSPRITES - 1)].cstat & CSTAT_SPRITE_ALIGNMENT_FLOOR))
            ceilZ = ceilZ2, ceilHit = ceilHit2;
    }

    int32_t const lotag    = Nav_SectLotag(sect);
    int32_t const headroom = floorZ - ceilZ;

    if (headroom < NAV_HEADROOM_CROUCH)
        return;

    bool const crouch = headroom < NAV_HEADROOM_STAND && lotag != ST_2_UNDERWATER;
    if (Nav_InsideProp(pos.x, pos.y, floorZ - Nav_EyeOffset(sect, crouch), lotag == ST_1_ABOVE_WATER ? (4 << 8) : PLAYER_STEP_HEIGHT))
        return;
    if (Nav_InsideFence(pos.x, pos.y, floorZ - Nav_EyeOffset(sect, crouch), lotag == ST_1_ABOVE_WATER ? (4 << 8) : PLAYER_STEP_HEIGHT))
        return;

    // Dedupe against nodes already placed nearby on the same floor, in this
    // sector or one it opens into. Not across sectors that only overlap
    // (E3L10: 94 lies over 55 at the same height): they are different places,
    // and a bot in one found no start node among the other's nodes.
    bool dupe = false;
    Nav_HashQuery(pos.x, pos.y, NAV_DEDUPE_DIST,
                  [&](int32_t id)
                  {
                      auto const o = &g_nav.nodes[id];
                      if (klabs(o->pos.z - floorZ) < (16 << 8) && (o->sect == sect || Nav_SectorsTouch(sect, o->sect)))
                          dupe = true;
                  });
    if (dupe)
        return;

    auto n       = Nav_AddNode();
    n->pos       = { pos.x, pos.y, floorZ };
    n->ceilz     = ceilZ;
    n->sect      = sect;
    n->flags     = flags;
    n->component = -1;
    n->spacing   = (flags & NNF_PORTAL) ? NAV_GRID : (uint16_t)navCurSpacing;

    if (crouch)
        n->flags |= NNF_CROUCH;
    // On a walkway the feet are clear of the water below.
    if (lotag == ST_1_ABOVE_WATER && !onSprite)
        n->flags |= NNF_WATER;
    if (lotag == ST_2_UNDERWATER)
        n->flags |= NNF_UNDERWATER;
    // The rim of a lava pit too: a node in a hurting sector that stands over
    // its floor, on no sprite, rests on the floor beside it by the edge of
    // the player's box. It does not hurt, but the ledge guard reads lava
    // ahead and brakes for good (E3L10 125's rim, 25 units over the lava, on
    // the way from 86 to 79), and a step further is in the lava. Marked, A*
    // goes there only as a last resort.
    if (Nav_HazardAt(sect, pos.x, pos.y, floorZ) || (!onSprite && (floorHit & 49152) != 49152 && Nav_IsHazardFloor(sect)))
        n->flags |= NNF_HAZARD;
    if (Nav_IsDoorSector(sect))
        n->flags |= NNF_DOOR;
    if (Nav_IsLiftLotag(lotag))
        n->flags |= NNF_LIFT;

    Nav_HashInsert(g_nav.numNodes - 1);
}

static void Nav_SampleSector(int16_t sect)
{
    auto const    sec       = &sector[sect];
    int32_t const startWall = sec->wallptr, endWall = startWall + sec->wallnum;

    g_nav.sectFirstNode[sect] = g_nav.numNodes;

    if (sec->wallnum < 3 || sec->floorz - sec->ceilingz < NAV_HEADROOM_CROUCH || Nav_IsExitSector(sect))
    {
        g_nav.sectNumNodes[sect] = 0;
        return;
    }

    int32_t minX = INT32_MAX, minY = INT32_MAX, maxX = INT32_MIN, maxY = INT32_MIN;
    for (int32_t w = startWall; w < endWall; w++)
    {
        int32_t const wx = wall[w].x, wy = wall[w].y;
        minX = min(minX, wx);
        maxX = max(maxX, wx);
        minY = min(minY, wy);
        maxY = max(maxY, wy);
    }

    // Regular grid, aligned to world coordinates so neighbouring sectors line
    // up. Big open sectors get a coarser grid: they need fewer waypoints and
    // would otherwise dominate build time and memory.
    int32_t const extent  = min(maxX - minX, maxY - minY);
    int32_t const spacing = (extent >= 8192) ? NAV_GRID * 4 : (extent >= 2048) ? NAV_GRID * 2 : NAV_GRID;
    navCurSpacing         = spacing;

    int32_t const gx0 = (minX >= 0) ? (minX / spacing) * spacing : -(((-minX) + spacing - 1) / spacing) * spacing;
    int32_t const gy0 = (minY >= 0) ? (minY / spacing) * spacing : -(((-minY) + spacing - 1) / spacing) * spacing;

    for (int32_t y = gy0; y <= maxY; y += spacing)
        for (int32_t x = gx0; x <= maxX; x += spacing)
            if (inside(x, y, sect) == 1)
                Nav_TryAddNode(x, y, sect, 0);

    navCurSpacing = NAV_GRID;

    // Extra samples just inside every opening, so narrow doorways and
    // corridors that fall between grid points stay connected.
    for (int32_t w = startWall; w < endWall; w++)
    {
        auto const wal = &wall[w];
        if (wal->nextsector < 0)
            continue;

        auto const    wal2 = &wall[wal->point2];
        int32_t const dx = wal2->x - wal->x, dy = wal2->y - wal->y;
        int32_t const len = Nav_Dist2D(dx, dy);
        if (len < 32)
            continue;

        int32_t const count = max(1, len / NAV_GRID);
        // Unit-ish normal, 64 units long.
        int32_t const nx = (-dy * 64) / len, ny = (dx * 64) / len;

        for (int32_t k = 0; k < count; k++)
        {
            int32_t const px = wal->x + (dx * (2 * k + 1)) / (2 * count);
            int32_t const py = wal->y + (dy * (2 * k + 1)) / (2 * count);

            for (int32_t side = -1; side <= 1; side += 2)
            {
                for (int32_t depth = 1; depth <= 3; depth++)
                {
                    int32_t const sx = px + side * nx * depth, sy = py + side * ny * depth;
                    if (inside(sx, sy, sect) == 1)
                    {
                        Nav_TryAddNode(sx, sy, sect, NNF_PORTAL);
                        break;
                    }
                }
            }
        }
    }

    // Thin connector strips (thresholds, door frames) catch neither grid nor
    // doorway samples. Put a node in the middle of the strip behind each
    // opening: players walk straight across them.
    if (g_nav.numNodes == g_nav.sectFirstNode[sect])
    {
        for (int32_t w = startWall; w < endWall; w++)
        {
            auto const wal = &wall[w];
            if (wal->nextsector < 0)
                continue;

            auto const    wal2 = &wall[wal->point2];
            int32_t const dx = wal2->x - wal->x, dy = wal2->y - wal->y;
            int32_t const len = Nav_Dist2D(dx, dy);
            if (len < 32)
                continue;

            int32_t const mx = (wal->x + wal2->x) >> 1, my = (wal->y + wal2->y) >> 1;
            for (int32_t side = -1; side <= 1; side += 2)
            {
                int32_t const nx = (-dy * side * 8) / len, ny = (dx * side * 8) / len;
                int32_t       enter = -1, leave = -1;
                for (int32_t k = 1; k <= 64; k++)
                {
                    bool const in = inside(mx + nx * k, my + ny * k, sect) == 1;
                    if (in && enter < 0)
                        enter = k;
                    else if (!in && enter >= 0)
                    {
                        leave = k;
                        break;
                    }
                }
                if (enter >= 0)
                {
                    int32_t const k = (leave >= 0) ? (enter + leave) / 2 : enter + 4;
                    Nav_TryAddNode(mx + nx * k, my + ny * k, sect, NNF_PORTAL);
                    break;
                }
            }
        }
    }

    // Walkways made of sprites: a player stands on a blocking floor-aligned
    // sprite (getzrange), so a row of them well over the floor is a second
    // floor the sector data does not show (E2L7 402: a grate bridge 112 units
    // over the slime; bots on it found only the nodes below). One-sided ones
    // facing down are the walkway's underside.
    for (int32_t i = headspritesect[sect]; i >= 0; i = nextspritesect[i])
    {
        auto const s = &sprite[i];
        if (s->statnum != STAT_DEFAULT || (s->cstat & (CSTAT_SPRITE_BLOCK | CSTAT_SPRITE_ALIGNMENT_MASK)) != (CSTAT_SPRITE_BLOCK | CSTAT_SPRITE_ALIGNMENT_FLOOR))
            continue;
        if ((s->cstat & (CSTAT_SPRITE_ONE_SIDED | CSTAT_SPRITE_YFLIP)) == (CSTAT_SPRITE_ONE_SIDED | CSTAT_SPRITE_YFLIP))
            continue;
        if (getflorzofslope(sect, s->x, s->y) - s->z < NAV_SPRITE_FLOOR_MIN)
            continue;

        // The sprite's rectangle may be turned: sample its bounding square.
        int32_t const half = (tilesiz[s->picnum].x * s->xrepeat + tilesiz[s->picnum].y * s->yrepeat) >> 3;
        int32_t const x0 = s->x - half, y0 = s->y - half;
        int32_t const gx = (x0 >= 0) ? (x0 / NAV_GRID) * NAV_GRID : -(((-x0) + NAV_GRID - 1) / NAV_GRID) * NAV_GRID;
        int32_t const gy = (y0 >= 0) ? (y0 / NAV_GRID) * NAV_GRID : -(((-y0) + NAV_GRID - 1) / NAV_GRID) * NAV_GRID;
        for (int32_t y = gy; y <= s->y + half; y += NAV_GRID)
            for (int32_t x = gx; x <= s->x + half; x += NAV_GRID)
                if (inside(x, y, sect) == 1)
                    Nav_TryAddNode(x, y, sect, 0, s->z);
    }

    g_nav.sectNumNodes[sect] = g_nav.numNodes - g_nav.sectFirstNode[sect];
}

static void Nav_SampleSectorLevels(int16_t sect)
{
    int32_t const first = g_nav.numNodes;
    Nav_SampleSector(sect);

    if (!BotNav_IsLift(sect))
    {
        // Next to a lift that is away? Its edge acts as a wall right now;
        // try again with lifts at their other height.
        if (g_nav.numNodes == first && g_nav.numLifts)
        {
            bool nearLift = false;
            for (int32_t w = sector[sect].wallptr, we = w + sector[sect].wallnum; w < we && !nearLift; w++) nearLift = BotNav_IsLift(wall[w].nextsector);
            if (nearLift)
            {
                Nav_SetAllLifts(1);
                Nav_SampleSector(sect);
                Nav_SetAllLifts(0);
            }
        }
        return;
    }

    // Same sector again with the lift at its other height.
    int32_t const levelZeroEnd = g_nav.numNodes;
    Nav_SetLift(sect, 1);
    Nav_SampleSector(sect);
    Nav_SetLift(sect, 0);

    for (int32_t i = levelZeroEnd; i < g_nav.numNodes; i++) g_nav.nodes[i].flags |= NNF_LIFTALT;

    g_nav.sectFirstNode[sect] = first;
    g_nav.sectNumNodes[sect]  = g_nav.numNodes - first;
}

// ---- Link tests -----------------------------------------------------------

static int32_t  Nav_NearestInSector(int32_t x, int32_t y, int32_t z, int16_t sect, int32_t maxDist);
static int16_t *navSectRorSE;
// Nav_TryLink also tries level and downward jumps (Nav_JoinComponents only).
static bool navJumpAnyHeight;
// A pair the joining pass picked as stepping stones: the walk between them
// drops to the floor in between and stops at whatever wall is there, which
// says nothing about a jump across.
static bool navJumpStone;
// How far before or past its take-off node such a jump must still land.
#define NAV_STONE_SLACK 24

typedef struct
{
    int32_t maxDrop;
    int32_t doorSect;
    int32_t liftSect;
    int32_t blockHit;  // clipmove result that stopped the sweep (0 if it didn't stop).
    vec3_t  blockPos;
    int16_t blockSect;  // The sector the sweep stood in when it stopped.
    uint8_t hazard;
    int16_t nearDoor;   // A door sector the sweep brushed past without entering.
    int16_t startDoor;  // A door sector within a player's radius of where the sweep began.
    int16_t bandDoor[2];  // Further door sectors whose face the player's box came up to (Nav_BandDoorsAt).
    int8_t  numBand;
    int16_t breakSect;  // A breakable-wall sector (SE13) on the way.
    uint8_t fail;       // Why the sweep failed (NAVFAIL_*), for reports.
} NavMoveInfo_t;

enum
{
    NAVFAIL_NONE = 0,
    NAVFAIL_VOID,      // Left the map or entered an exit sector.
    NAVFAIL_BLOCKED,   // Stopped by a wall or sprite (blockHit).
    NAVFAIL_HEADROOM,  // Not enough room between floor and ceiling.
    NAVFAIL_LAYER,     // Ended on another floor than the target's.
    NAVFAIL_PAD,       // Crossed a teleporter pad, which would send us on.
    NAVFAIL_UNDER,     // Ended in B's sector but under the ledge B stands on.
};

// Sweep a player-sized cylinder from A to B in short steps, letting it follow
// the floor (step-ups, drops) exactly as clipmove allows a walking player.
static int32_t  navVerbose;
static int64_t  navStatMoves, navStatJumps;
static uint64_t navStatMoveTime, navStatJumpTime;

static bool Nav_TestMoveInner(NavNode_t const *a, NavNode_t const *b, bool crouch, NavMoveInfo_t *info);
static int32_t navSwimHigh;  // Swim sweeps hug the ceiling (second try).
// Walk sweeps hold the eye 4 units under a low ceiling, as P_ProcessInput
// does, and need only crouch headroom: upright into a crawl space.
static int32_t navStoop;
static int32_t navLastStoop;  // Nav_TryLink's link came from that sweep.

// Sectors of ground teleporters (SE7 on the floor of a lotag 0 sector with a
// partner): standing in one sends a player on (G_MoveTransports).
static uint8_t navPadSect[MAXSECTORS];
static void    Nav_FindPads(void)
{
    Bmemset(navPadSect, 0, sizeof(navPadSect));
    for (int32_t i = headspritestat[STAT_TRANSPORT]; i >= 0; i = nextspritestat[i])
    {
        int32_t const other = sprite[i].owner;
        int16_t const sect  = sprite[i].sectnum;
        if (other == i || (unsigned)other >= MAXSPRITES || sprite[other].statnum == MAXSTATUS || (unsigned)sect >= (unsigned)numsectors)
            continue;
        if (actor[i].t_data[4] && Nav_SectLotag(sect) == ST_0_NO_EFFECT)  // On the floor (the engine's flag).
            navPadSect[sect] = 1;
    }
}

// Index of a door sector's saved (shut) heights, or -1.
static int32_t Nav_SavedIndex(int16_t sect)
{
    for (int32_t i = 0; i < navNumSavedSectors; i++)
        if (navSavedSectors[i].sect == sect)
            return i;
    return -1;
}

static bool Nav_TestMove(NavNode_t const *a, NavNode_t const *b, bool crouch, NavMoveInfo_t *info)
{
    uint64_t const t0 = timerGetPerformanceCounter();
    bool           r  = Nav_TestMoveInner(a, b, crouch, info);
    if (!r && !crouch && (a->flags & NNF_UNDERWATER) && (b->flags & NNF_UNDERWATER))
    {
        // Keep the high depth set for the door re-tests below, so they sweep
        // the same way as the pass that succeeded.
        navSwimHigh = 1;
        r           = Nav_TestMoveInner(a, b, crouch, info);
        if (!r)
            navSwimHigh = 0;
    }

    // The sweep brushed an open door's edge without crossing it. A player's
    // radius overlaps the door sector there, so a shut door may still block
    // the way: test again with it shut and, if that fails, the link needs
    // the door after all.
    // The same for the doors whose band the sweep's box reached into
    // (Nav_BandDoorsAt), in turn until one of them blocks.
    int16_t const brushed[3] = { info->nearDoor, info->numBand > 0 ? info->bandDoor[0] : (int16_t)-1, info->numBand > 1 ? info->bandDoor[1] : (int16_t)-1 };
    for (int32_t k = 0; r && k < 3; k++)
    {
        int16_t const nd = brushed[k];
        if (nd < 0 || nd == info->doorSect || Nav_DoorRank(nd, a) <= Nav_DoorRank(info->doorSect, a))
            continue;
        // Shut state: as saved when the build opened the door or, for doors
        // that start open (and may be closed by a switch later), modelled as
        // ceiling down on the floor. Wall-moving doors have no height state.
        int32_t const si     = Nav_SavedIndex(nd);
        int32_t const dlotag = Nav_SectLotag(nd);
        bool const    height
        = dlotag == ST_20_CEILING_DOOR || dlotag == ST_21_FLOOR_DOOR || dlotag == ST_22_SPLITTING_DOOR || dlotag == ST_29_TEETH_DOOR || BotNav_IsSEDoor(nd);
        if (si >= 0 || height)
        {
            auto const    sec = &sector[nd];
            int32_t const of = sec->floorz, oc = sec->ceilingz;
            if (si >= 0)
                sec->floorz = navSavedSectors[si].floorz, sec->ceilingz = navSavedSectors[si].ceilingz;
            else
                sec->ceilingz = sec->floorz;
            NavMoveInfo_t shutInfo;
            bool const    shutOk = Nav_TestMoveInner(a, b, crouch, &shutInfo);
            sec->floorz = of, sec->ceilingz = oc;
            if (!shutOk)
            {
                info->doorSect = nd;
                break;
            }
        }
    }

    // Wall-moving doors: the doorway they clear can lie in another sector,
    // so the sweep never enters the door sector. Near one, test again with it
    // shut; if that fails, the link needs the door.
    if (r && Nav_DoorRank(info->doorSect, a) < 3 && info->breakSect < 0 && navNumWallDoors)
    {
        int32_t const pad = 256;
        int32_t const x0 = min(a->pos.x, b->pos.x) - pad, x1 = max(a->pos.x, b->pos.x) + pad;
        int32_t const y0 = min(a->pos.y, b->pos.y) - pad, y1 = max(a->pos.y, b->pos.y) + pad;
        // Shut the listed doors, last recorded first: a corner that several
        // doors moved ends where the first of them found it. Test, then undo
        // every change in reverse, so each wall is back where it is now.
        auto shutOk = [&](int32_t const *doors, int32_t numDoors)
        {
            int32_t total = 0;
            for (int32_t k = 0; k < numDoors; k++) total += navWallDoors[doors[k]].num;
            vec2_t  *now   = (vec2_t *)Xmalloc(max(total, 1) * sizeof(vec2_t));
            int16_t *moved = (int16_t *)Xmalloc(max(total, 1) * sizeof(int16_t));
            int32_t  n     = 0;
            for (int32_t k = numDoors - 1; k >= 0; k--)
            {
                auto const door = &navWallDoors[doors[k]];
                for (int32_t m = 0; m < door->num; m++)
                {
                    auto const mw    = &navMovedWalls[door->first + m];
                    moved[n]         = mw->wall;
                    now[n++]         = { wall[mw->wall].x, wall[mw->wall].y };
                    wall[mw->wall].x = mw->shut.x, wall[mw->wall].y = mw->shut.y;
                }
            }
            NavMoveInfo_t shutInfo;
            bool const    ok = Nav_TestMoveInner(a, b, crouch, &shutInfo);
            while (n > 0)
            {
                n--;
                wall[moved[n]].x = now[n].x, wall[moved[n]].y = now[n].y;
            }
            Xfree(now);
            Xfree(moved);
            return ok;
        };

        int32_t nearDoors[8], numNear = 0;
        int32_t const weak = info->doorSect;  // None, or a door of low rank.
        for (int32_t d = 0; d < navNumWallDoors && info->doorSect == weak; d++)
        {
            auto const door = &navWallDoors[d];
            if (door->x1 < x0 || door->x0 > x1 || door->y1 < y0 || door->y0 > y1)
                continue;
            if (numNear < 8)
                nearDoors[numNear++] = d;
            if (Nav_DoorRank(door->sect, a) > Nav_DoorRank(weak, a) && !shutOk(&d, 1))
                info->doorSect = door->sect;
        }
        // Doors that open one passage together (E1L2's stretch walls 81 and
        // 82 pull apart): no one of them blocks it alone, all of them do.
        if (info->doorSect == weak && numNear >= 2 && Nav_DoorRank(navWallDoors[nearDoors[0]].sect, a) > Nav_DoorRank(weak, a) && !shutOk(nearDoors, numNear))
            info->doorSect = navWallDoors[nearDoors[0]].sect;
    }

    // Force fields: near one, test again with it on; if that fails, the link
    // needs it off.
    if (r && Nav_DoorRank(info->doorSect, a) < 3 && info->breakSect < 0 && navFieldsOpen)
    {
        int32_t const pad = 256;
        int32_t const x0 = min(a->pos.x, b->pos.x) - pad, x1 = max(a->pos.x, b->pos.x) + pad;
        int32_t const y0 = min(a->pos.y, b->pos.y) - pad, y1 = max(a->pos.y, b->pos.y) + pad;
        for (int32_t f = 0, weak = info->doorSect; f < navNumFields && info->doorSect == weak; f++)
        {
            auto const    fd = &navFields[f];
            auto const    w1 = &wall[fd->wall], w2 = &wall[w1->point2];
            int32_t const wx0 = min(w1->x, w2->x), wx1 = max(w1->x, w2->x), wy0 = min(w1->y, w2->y), wy1 = max(w1->y, w2->y);
            if (wx1 < x0 || wx0 > x1 || wy1 < y0 || wy0 > y1 || Nav_DoorRank(fd->sect, a) <= Nav_DoorRank(weak, a))
                continue;
            int32_t const nw = w1->nextwall;
            wall[fd->wall].cstat = fd->cstat, wall[nw].cstat = fd->cstatNext;
            NavMoveInfo_t shutInfo;
            bool const    shutOk = Nav_TestMoveInner(a, b, crouch, &shutInfo);
            wall[fd->wall].cstat = wall[nw].cstat = 0;
            if (!shutOk)
                info->doorSect = fd->sect;
        }
    }

    navSwimHigh = 0;
    navStatMoveTime += timerGetPerformanceCounter() - t0;
    navStatMoves++;
    return r;
}

// Does red wall w of sect stop a player at *pos (a step, a low ceiling, a
// gap too small)? The engine's test (clipmove's cliptestsector,
// ENGINE_EDUKE32), at pos instead of the wall's nearest point. Solid walls:
// false.
static bool Nav_StepClipsAt(int16_t sect, int32_t w, vec3_t const *pos, int32_t flordist)
{
    auto const wal = &wall[w];
    if (wal->nextsector < 0 || (wal->cstat & CSTAT_WALL_BLOCK))
        return false;
    auto const sec2 = &sector[wal->nextsector];
    int32_t    cz, fz, cz2, fz2;
    getzsofslope(sect, pos->x, pos->y, &cz, &fz);
    getzsofslope(wal->nextsector, pos->x, pos->y, &cz2, &fz2);
    if (fz2 <= cz2)
        return true;
    int32_t const h2 = klabs(fz2 - cz2);
    return (klabs(fz - cz) > h2 && h2 < PMINHEIGHT + (CLIPCURBHEIGHT << 1))
           || (!(sec2->floorstat & 1) && pos->z >= fz2 - (flordist - 1) && fz2 < fz - CLIPCURBHEIGHT)
           || (!(sec2->ceilingstat & 1) && pos->z <= cz2 + (PMINHEIGHT - 1) && cz2 > cz + CLIPCURBHEIGHT);
}

// Where a player at node A really starts. pushmove keeps players only
// walldist-4 from walls, so nodes can sit just inside the wall distance, and
// clipmove does not hold back a move that starts inside it: a sweep from
// there slips up steps that a player, kept at the full wall distance on the
// way in, cannot climb. Step the start out of the band of each red wall of
// A's sector that stops a player at this height (as the engine's keepaway
// does). Solid walls are left alone: starting inside their band only shifts
// the sweep sideways by a few units, which the sweep tolerates, while moving
// out of a door frame's corner can block a line a player gets along fine.
static void Nav_SweepStart(vec3_t *pos, int16_t sect, int32_t flordist)
{
    vec3_t const orig = *pos;
    // One unit more than the clip distance: a start exactly on a wall's clip
    // line (164 away) is behind it to clipmove, which then ignores the wall,
    // while a moving player is held at 165 (E4L1 60: a crouched "walk" from a
    // node 164 from a 20-unit ledge went up it, and bots pushed at the ledge).
    for (int pass = 0; pass < 2; pass++)  // a corner needs both walls
        for (int32_t w = sector[sect].wallptr, we = w + sector[sect].wallnum; w < we; w++)
        {
            if (!clipinsidebox(pos->xy, w, PLAYER_WALLDIST + 1) || !Nav_StepClipsAt(sect, w, pos, flordist))
                continue;
            int32_t const dx = wall[wall[w].point2].x - wall[w].x, dy = wall[wall[w].point2].y - wall[w].y;
            int32_t const ox = ksgn(-dy), oy = ksgn(dx);
            for (int k = 0; k < 32 && clipinsidebox(pos->xy, w, PLAYER_WALLDIST + 1); k++) pos->x += ox, pos->y += oy;
        }
    if (inside(pos->x, pos->y, sect) != 1)
        *pos = orig;
}

// A door sector whose wall in sect lies within a player's radius of pos
// (not entered), or -1.
static int16_t Nav_NearDoorAt(int16_t sect, vec3_t const *pos, int32_t skip)
{
    for (int32_t w = sector[sect].wallptr, we = w + sector[sect].wallnum; w < we; w++)
    {
        int16_t const ns = wall[w].nextsector;
        if (ns < 0 || ns == skip || !Nav_IsDoorSector(ns))
            continue;
        auto const    w1 = &wall[w], w2 = &wall[w1->point2];
        int64_t const wx = w2->x - w1->x, wy = w2->y - w1->y, px = pos->x - w1->x, py = pos->y - w1->y;
        int64_t const len2 = wx * wx + wy * wy;
        int64_t       t    = len2 ? ((px * wx + py * wy) << 10) / len2 : 0;
        t                  = clamp<int64_t>(t, 0, 1024);
        int64_t const dx = px - ((wx * t) >> 10), dy = py - ((wy * t) >> 10);
        if (dx * dx + dy * dy < (int64_t)(PLAYER_WALLDIST + 16) * (PLAYER_WALLDIST + 16))
            return ns;
    }
    return -1;
}

// Door faces near each sector: the walls with a door sector behind them, of
// the sector itself and of the sectors beside it. A shut door holds a
// player's box (a square of walldist, so 232 units off a face that runs at 45
// degrees) off its face, and that band reaches on through a thin sector
// before the door: E2L8's recess 87 is 90 units deep before the split door
// 88, so nodes of the room 510 before it lie in the band too. Bots stood at
// the band's edge 145 units from a waypoint in the recess.
// Not a one-shot room: until it arrives it is a floor at another height, no
// shut face (E2L8 539: the walks along its edge in 536 and 538 took it for
// their door, and bots that stepped in could not plan across to its
// touchplate).
static bool Nav_HasDoorFace(int16_t sect)
{
    return Nav_IsDoorSector(sect) && !BotNav_IsOneShot(sect);
}

static void Nav_IndexDoorFaces(void)
{
    DO_FREE_AND_NULL(navFaceFirst);
    DO_FREE_AND_NULL(navFaces);
    navFaceFirst = (int32_t *)Xcalloc(numsectors + 1, sizeof(int32_t));
    for (int32_t pass = 0; pass < 2; pass++)
    {
        int32_t n = 0;
        for (int32_t s = 0; s < numsectors; s++)
        {
            if (pass == 0)
                navFaceFirst[s] = n;
            int32_t const w0 = sector[s].wallptr, we = w0 + sector[s].wallnum;
            for (int32_t w = w0; w < we; w++)
            {
                int16_t const ns = wall[w].nextsector;
                if (ns < 0)
                    continue;
                if (Nav_HasDoorFace(ns))
                {
                    if (pass)
                        navFaces[n] = w;
                    n++;
                    continue;
                }
                // The faces in a sector beside this one, once per neighbour.
                bool seen = false;
                for (int32_t v = w0; v < w && !seen; v++) seen = wall[v].nextsector == ns;
                if (seen)
                    continue;
                for (int32_t v = sector[ns].wallptr, ve = v + sector[ns].wallnum; v < ve; v++)
                {
                    int16_t const d = wall[v].nextsector;
                    if (d < 0 || d == s || !Nav_HasDoorFace(d))
                        continue;
                    if (pass)
                        navFaces[n] = v;
                    n++;
                }
            }
        }
        if (pass == 0)
        {
            navFaceFirst[numsectors] = n;
            navFaces                 = (int32_t *)Xcalloc(max(n, 1), sizeof(int32_t));
        }
    }
}

// The doors whose face a player's box at pos comes up to (from the front),
// beyond the sweep's own door and the one Nav_NearDoorAt found: up to two.
static void Nav_BandDoorsAt(int16_t sect, vec3_t const *pos, NavMoveInfo_t *info)
{
    if (!navFaceFirst || info->numBand >= 2)
        return;
    for (int32_t i = navFaceFirst[sect], ie = navFaceFirst[sect + 1]; i < ie && info->numBand < 2; i++)
    {
        int16_t const d = wall[navFaces[i]].nextsector;
        if (d == info->doorSect || d == info->nearDoor || (info->numBand && d == info->bandDoor[0]))
            continue;
        if (clipinsidebox(pos->xy, navFaces[i], PLAYER_WALLDIST + 16) == 1)
            info->bandDoor[info->numBand++] = d;
    }
}

static bool Nav_TestMoveInner(NavNode_t const *a, NavNode_t const *b, bool crouch, NavMoveInfo_t *info)
{
    info->maxDrop  = 0;
    info->doorSect = -1;
    info->liftSect = -1;
    info->hazard   = 0;
    info->blockHit  = 0;
    info->blockSect = -1;
    info->nearDoor  = -1;
    info->startDoor = -1;
    info->numBand   = 0;
    info->breakSect = -1;
    info->fail      = NAVFAIL_NONE;

    bool const swim = (a->flags & NNF_UNDERWATER) && (b->flags & NNF_UNDERWATER);

    vec3_t  pos  = { a->pos.x, a->pos.y, a->pos.z - Nav_EyeOffset(a->sect, crouch) };
    int16_t sect = a->sect;

    if (swim)
    {
        // Swimmers can move vertically freely; sweep at the shallower floor.
        pos.z = min(a->pos.z, b->pos.z) - NAV_EYE_SWIM;
        pos.z = max(pos.z, max(a->ceilz, b->ceilz) + (8 << 8));
        // Retry for low gaps: clipmove only lets us into a sector whose floor
        // is a step (20 units) below our eye, so in a slot 32 units tall we
        // must swim right under its ceiling.
        if (navSwimHigh)
            pos.z = max(a->ceilz, b->ceilz) + PMINHEIGHT + (2 << 8);
    }
    else
    {
        if (navStoop && !crouch)
            pos.z = max(pos.z, a->ceilz + PMINHEIGHT);
        // Never straight through bars. (A jump may clear them: say what
        // was hit, as clipmove would.)
        int32_t const bars = Nav_BarsCrossed(a, b, pos.z, pos.z - a->pos.z + b->pos.z, (Nav_SectLotag(sect) == ST_1_ABOVE_WATER) ? (4L << 8) : PLAYER_STEP_HEIGHT);
        if (bars >= 0)
        {
            info->fail     = NAVFAIL_BLOCKED;
            info->blockHit = 49152 + bars;
            info->blockPos = pos;
            return false;
        }
        Nav_SweepStart(&pos, sect, (Nav_SectLotag(sect) == ST_1_ABOVE_WATER) ? (4L << 8) : PLAYER_STEP_HEIGHT);
    }

    int32_t const dx = b->pos.x - a->pos.x, dy = b->pos.y - a->pos.y;
    int32_t const dist      = Nav_Dist2D(dx, dy);
    int32_t const steps     = max(1, (dist + NAV_SUBSTEP - 1) / NAV_SUBSTEP);
    int32_t       prevFloor = a->pos.z;
    bool          onWalkway = false;  // The last step stood on a floor-aligned sprite.
    // On a sprite bridge (P_DoSpriteBridge: a blocking flat sprite underfoot)
    // the game's clipmove takes a step height of 4, not 20, as in shallow
    // water. With 20 a crouched eye, 18 over the floor, clips on the edge of
    // the next sprite of a walkway made of several (E2L7 294's vent tube was
    // one-way in the graph: only walks that began on both sprites passed).
    bool bridge = false;
    if (!swim && klabs(a->pos.z - getflorzofslope(a->sect, a->pos.x, a->pos.y)) > (1 << 8))
    {
        int32_t cz, ch, fz, fh;
        getzrange(&pos, sect, &cz, &ch, &fz, &fh, 163L, CLIPMASK0);
        bridge = (fh & 49152) == 49152 && (sprite[fh & (MAXSPRITES - 1)].cstat & 33) == 33;
    }

    // A door at the start, for Nav_TryPair: a walk away from a door's face
    // never comes nearer to it, and the sectors it goes on through may not
    // have the door for a neighbour.
    info->startDoor = Nav_NearDoorAt(sect, &pos, -1);
    Nav_BandDoorsAt(sect, &pos, info);

    for (int32_t i = 1; i <= steps; i++)
    {
        int32_t const tx       = a->pos.x + (dx * i) / steps;
        int32_t const ty       = a->pos.y + (dy * i) / steps;
        int32_t const flordist = (Nav_SectLotag(sect) == ST_1_ABOVE_WATER || bridge) ? (4L << 8) : PLAYER_STEP_HEIGHT;

        vec3_t const  stepFrom = pos;
        int16_t const sectFrom = sect;
        int32_t const cmRet    = clipmove(&pos, &sect, (tx - pos.x) << 14, (ty - pos.y) << 14, PLAYER_WALLDIST, PMINHEIGHT, flordist, CLIPMASK0);

        // Thin sectors can be crossed inside one step; check the walls of the
        // sectors we left and entered for door, breakable-wall and exit
        // sectors on the segment (an exit strip ends the round).
        if (sect >= 0 && sectFrom >= 0)
        {
            int16_t const check[2] = { sectFrom, sect };
            for (int c = 0; c < (sect != sectFrom ? 2 : 1); c++)
                for (int32_t w = sector[check[c]].wallptr, we = w + sector[check[c]].wallnum; w < we; w++)
                {
                    int16_t const ns = wall[w].nextsector;
                    if (ns < 0 || ns == sectFrom || ns == sect)
                        continue;
                    bool const exit = Nav_IsExitSector(ns), door = Nav_IsDoorSector(ns) && Nav_DoorRank(ns, a) > Nav_DoorRank(info->doorSect, a),
                               brk = info->breakSect < 0 && BotNav_IsBreakable(ns);
                    if (!exit && !door && !brk)
                        continue;
                    int32_t ix, iy, iz;
                    if (!lintersect(stepFrom.x, stepFrom.y, 0, pos.x, pos.y, 0, wall[w].x, wall[w].y, wall[wall[w].point2].x, wall[wall[w].point2].y, &ix, &iy, &iz))
                        continue;
                    if (exit)
                    {
                        info->fail = NAVFAIL_VOID;
                        return false;
                    }
                    if (door)
                        info->doorSect = ns;
                    if (brk)
                        info->breakSect = ns;
                }
        }

        if (navVerbose)
            OSD_Printf("  step %d/%d target %d,%d -> pos %d,%d,%d sect %d clip %d (from %d,%d,%d sect %d, step height %d)\n", i, steps, tx, ty, pos.x, pos.y, pos.z,
                       sect, cmRet, stepFrom.x, stepFrom.y, stepFrom.z, sectFrom, flordist >> 8);

        if (sect < 0 || Nav_IsExitSector(sect))
        {
            info->fail = NAVFAIL_VOID;
            return false;
        }

        // Onto a pad is taking the teleporter, and off one is A*'s business
        // (only after landing there); across one would send us on.
        if (navPadSect[sect] && sect != a->sect && sect != b->sect && !swim)
        {
            info->fail = NAVFAIL_PAD;
            return false;
        }

        // pushmove leaves nodes a few units inside walldist of walls, so a sweep
        // may slide slightly; allow that, but not real obstruction.
        if (klabs(pos.x - tx) > 16 || klabs(pos.y - ty) > 16)
        {
            info->blockHit  = cmRet;
            info->blockPos  = pos;
            info->blockSect = sect;
            info->fail     = NAVFAIL_BLOCKED;
            return false;
        }

        int32_t ceilZ, ceilHit, floorZ, floorHit;
        getzrange(&pos, sect, &ceilZ, &ceilHit, &floorZ, &floorHit, 163L, CLIPMASK0);

        if (navVerbose)
            OSD_Printf("    zrange ceil %d (hit %d) floor %d (hit %d) headroom %d\n", ceilZ, ceilHit, floorZ, floorHit, (floorZ - ceilZ) >> 8);

        // A hole of no width in a walkway of sprites: from a point exactly on
        // the line between two sectors getzrange can miss a floor sprite that
        // lies across it, and steps between nodes on a grid land on such lines
        // (E2L7: the grate bridge from 402 into 403 at y 16896; the sweep fell
        // through, walked on under the bridge and made a "drop" that a player,
        // who is across the line within a tick, never falls). Look again a few
        // units on and to each side.
        if (onWalkway && !swim && dist > 0 && floorZ > prevFloor + NAV_DROP_MIN)
        {
            int32_t const ox[3] = { (dx * 8) / dist, -(dy * 8) / dist, (dy * 8) / dist };
            int32_t const oy[3] = { (dy * 8) / dist, (dx * 8) / dist, -(dx * 8) / dist };
            for (int k = 0; k < 3; k++)
            {
                vec3_t  at = { pos.x + ox[k], pos.y + oy[k], pos.z };
                int16_t as = sect;
                updatesector(at.x, at.y, &as);
                if (as < 0)
                    continue;
                int32_t cz, ch, fz, fh;
                getzrange(&at, as, &cz, &ch, &fz, &fh, 163L, CLIPMASK0);
                if (klabs(fz - prevFloor) > (1 << 8) || (fh & 49152) != 49152)
                    continue;
                if (navVerbose)
                    OSD_Printf("    seam: floor %d (hit %d) at %d,%d\n", fz, fh, at.x, at.y);
                ceilZ = cz, ceilHit = ch, floorZ = fz, floorHit = fh;
                break;
            }
        }

        if (floorZ - ceilZ < ((crouch || navStoop) ? NAV_HEADROOM_CROUCH : NAV_HEADROOM_STAND) && !swim)
        {
            info->fail     = NAVFAIL_HEADROOM;
            info->blockPos = pos;
            return false;
        }

        if (floorZ > prevFloor)
            info->maxDrop = max(info->maxDrop, floorZ - prevFloor);
        prevFloor = floorZ;
        onWalkway = (floorHit & 49152) == 49152 && (sprite[floorHit & (MAXSPRITES - 1)].cstat & CSTAT_SPRITE_ALIGNMENT_MASK) == CSTAT_SPRITE_ALIGNMENT_FLOOR;
        bridge    = !swim && (floorHit & 49152) == 49152 && (sprite[floorHit & (MAXSPRITES - 1)].cstat & 33) == 33;

        int32_t const lotag = Nav_SectLotag(sect);
        if (Nav_IsDoorSector(sect) && Nav_DoorRank(sect, a) >= Nav_DoorRank(info->doorSect, a))
            info->doorSect = sect;
        if (BotNav_IsBreakable(sect))
            info->breakSect = sect;

        // Door sectors within a player's radius (not entered).
        if (info->nearDoor < 0)
            info->nearDoor = Nav_NearDoorAt(sect, &pos, info->doorSect);
        Nav_BandDoorsAt(sect, &pos, info);
        if (Nav_IsLiftLotag(lotag))
            info->liftSect = sect;
        // Over a hurting floor with only the edge of the box on the rim, too:
        // the ledge guard brakes there, in stops and starts, and a bot that
        // slips is in the slime (E4L8: walks between rim nodes across a
        // corner of the pool 171, 64 units under its rim).
        if (Nav_HazardAt(sect, pos.x, pos.y, floorZ) || (!swim && !onWalkway && (floorHit & 49152) != 49152 && Nav_IsHazardFloor(sect)))
            info->hazard = 1;

        if (!swim)
        {
            pos.z = floorZ - Nav_EyeOffset(sect, crouch);
            if (navStoop && !crouch)
                pos.z = max(pos.z, ceilZ + PMINHEIGHT);
        }
    }

    // Must end on B's floor, not on some other layer or copy of the place.
    // Nor under a ledge B stands on: a node within the clip radius (163) of a
    // higher floor stands at its height, but the walk stops at PLAYER_WALLDIST
    // (164) from the wall, where the floor is the low one (E3L1: nodes beside
    // ramp 309 stand 70 units over the water of 241 that "walked" up to them;
    // E2L7 125: nodes along a stair front stand at the steps' heights, and
    // with 4 units of slack the floor below "walked" to those 24 units up).
    if (!swim && prevFloor - b->pos.z > PLAYER_STEP_HEIGHT)
    {
        info->fail = NAVFAIL_UNDER;
        return false;
    }
    // Nor on a walkway over B: the walk from the room at a sprite bridge's end
    // went out onto the bridge and "reached" the floor nodes under it, 112
    // units down in the same sector (E2L7 402; bots stood on the bridge over
    // their waypoint).
    if (!swim && onWalkway && b->pos.z - prevFloor > NAV_SPRITE_FLOOR_MIN)
    {
        info->fail = NAVFAIL_LAYER;
        return false;
    }
    // The same where the walkway is level with a floor beside it, which
    // getzrange then reports instead of the sprite: is B under a floor sprite
    // at the height the walk ended on? (E4L1 23: a grate level with a vent's
    // floor over a pit 68 units deep; vent walks "reached" the pit's floor
    // and bots stood on the grate over the armor down there.)
    if (!swim && !onWalkway && b->pos.z - prevFloor > NAV_SPRITE_FLOOR_MIN)
    {
        int32_t ceilZ, ceilHit, floorZ, floorHit;
        vec3_t  under = { b->pos.x, b->pos.y, b->pos.z - (8 << 8) };
        getzrange(&under, b->sect, &ceilZ, &ceilHit, &floorZ, &floorHit, 163L, CLIPMASK0);
        if ((ceilHit & 49152) == 49152 && (sprite[ceilHit & (MAXSPRITES - 1)].cstat & CSTAT_SPRITE_ALIGNMENT_MASK) == CSTAT_SPRITE_ALIGNMENT_FLOOR
            && ceilZ >= prevFloor - (8 << 8))
        {
            info->fail = NAVFAIL_LAYER;
            return false;
        }
    }
    // B under a ledge the walk ended on: within the clip radius of the edge
    // the floor is still the ledge's, so the sweep saw no drop, but a step
    // on is a fall to B's height. It counts like any drop on the way (E2L4:
    // the balconies 240 and 284 "walked" to nodes 1,448 units down in the
    // reactor pit; bots spawned up there stood at the edge, held by the ledge
    // guard, for as long as they lived).
    // That takes a way on to step off by. Under an overhang that ends at a
    // wall there is none (E2L7 403: the end of the grate bridge, level with
    // the floor of room 132 beside it, so getzrange names the room and not
    // the grate; under it, 96 units down, the mouth of the crawl space 404.
    // The bridge "dropped" to the nodes at the mouth, and bots stood on the
    // bridge's end against the wall, replanning, for ten seconds at a time).
    // Go on the same way for up to 512 units: the floor must fall away.
    // And B must not lie under the walkway itself: a player falls where its
    // box comes clear of the edge, which is past any spot the walkway covers
    // (E4L9 347: from the top of the platform 600, 128 units up, "drops" to
    // the nodes around the RPG under it; E4L11 399's platform 615). A narrow
    // probe at the walk's end tells the two apart: under the box's rim it
    // finds B's floor, under the walkway the walkway.
    // (Least of all straight down: a node on a platform and the node under
    // it at the same spot were a "drop" of no length, 279 of them on 13 maps.)
    if (!swim && dist == 0 && b->pos.z - prevFloor > NAV_DROP_MIN)
    {
        info->fail = NAVFAIL_LAYER;
        return false;
    }
    if (!swim && dist > 0 && b->pos.z - prevFloor > NAV_DROP_MIN)
    {
        int32_t ncz, nch, nfz, nfh;
        getzrange(&pos, sect, &ncz, &nch, &nfz, &nfh, 4L, CLIPMASK0);
        if (navVerbose)
            OSD_Printf("    under: floor %d (hit %d) at %d,%d\n", nfz, nfh, pos.x, pos.y);
        if (nfz - prevFloor <= NAV_DROP_MIN)
        {
            info->fail = NAVFAIL_LAYER;
            return false;
        }
        bool    off = false;
        vec3_t  on  = pos;
        int16_t os  = sect;
        for (int32_t k = 0; k < 4 && !off; k++)
        {
            clipmove(&on, &os, ((dx * 128) / dist) << 14, ((dy * 128) / dist) << 14, PLAYER_WALLDIST, PMINHEIGHT, PLAYER_STEP_HEIGHT, CLIPMASK0);
            if (os < 0)
                break;
            int32_t cz, ch, fz, fh;
            getzrange(&on, os, &cz, &ch, &fz, &fh, 163L, CLIPMASK0);
            off = fz - prevFloor > NAV_DROP_MIN;
            if (navVerbose)
                OSD_Printf("    on %d: pos %d,%d sect %d floor %d (hit %d)\n", k, on.x, on.y, os, fz, fh);
        }
        if (!off)
        {
            info->fail = NAVFAIL_LAYER;
            return false;
        }
    }
    if (!swim)
        info->maxDrop = max(info->maxDrop, b->pos.z - prevFloor);
    if ((sect == b->sect) || (klabs(prevFloor - b->pos.z) <= (8 << 8) && !Nav_OverlapsNode(sect, b)))
        return true;
    info->fail = NAVFAIL_LAYER;
    return false;
}

// The engine eases the eye toward its height above the floor and stops when
// half the gap, rounded away from zero, is under 256 (P_ProcessInput's
// Zdiff), so the eye rests up to 510 below that height (511 above), often
// below it after a step up. An eye 511 low is not at rest: it rises 256 in the
// next tick, before clipmove, so a replay started there tests an eye 255 low
// (E1L1's hydrant 215, whose clip box a real bot 347 low could not walk onto).
// A step of PLAYER_STEP_HEIGHT needs the eye at its height or above: from a
// settled eye, rises within this of a step block.
#define NAV_EYE_SETTLE ((2 << 8) - 2)

// Prove a jump from A onto B with the physics replica. Returns the number
// of ticks the jump took, or 0 if it fails; *damage (if given): the fall
// damage on landing (a jump down, or through a window to a lower floor).
// *door: a door sector the jump passed through, else -1; *nearDoor: a door
// sector within a player's radius of it on the way, else -1.
static int32_t Nav_TestJumpInner(NavNode_t const *a, NavNode_t const *b, int32_t *damage, int16_t *door, int16_t *nearDoor);
static int32_t Nav_TestJump(NavNode_t const *a, NavNode_t const *b, int32_t *damage = NULL, int16_t *door = NULL, int16_t *nearDoor = NULL)
{
    uint64_t const t0 = timerGetPerformanceCounter();
    int32_t        dmg = 0;
    int16_t        d = -1, nd = -1;
    int32_t        r = Nav_TestJumpInner(a, b, &dmg, &d, &nd);
    // A stepping-stone jump is long, and where its flight meets the far
    // ledge hangs on where it began: a bot takes off within some units of
    // the node, so the jump must also land from a little behind the node and
    // from a little ahead of it (E3L7 30 -> 55, 768 units and 64 up: proven
    // from the node alone, bots fell short of it two times in three).
    if (r > 0 && navJumpStone)
    {
        int32_t const dx = b->pos.x - a->pos.x, dy = b->pos.y - a->pos.y, len = max(Nav_Dist2D(dx, dy), 1);
        for (int32_t const along : { -NAV_STONE_SLACK, NAV_STONE_SLACK })
        {
            NavNode_t from = *a;
            from.pos.x += dx * along / len, from.pos.y += dy * along / len;
            int32_t dmg2;
            int16_t d2, nd2;
            if (inside(from.pos.x, from.pos.y, a->sect) != 1 || klabs(getflorzofslope(a->sect, from.pos.x, from.pos.y) - a->pos.z) > (2 << 8)
                || Nav_TestJumpInner(&from, b, &dmg2, &d2, &nd2) <= 0)
            {
                r = 0;
                break;
            }
            dmg = max(dmg, dmg2);
        }
    }
    navStatJumpTime += timerGetPerformanceCounter() - t0;
    navStatJumps++;
    if (damage)
        *damage = dmg;
    if (door)
        *door = d;
    if (nearDoor)
        *nearDoor = nd;
    return r;
}

// A door sector whose edge is within a player's radius of (x, y) in sect.
static int16_t Nav_DoorWithinReach(int16_t sect, int32_t x, int32_t y)
{
    for (int32_t w = sector[sect].wallptr, we = w + sector[sect].wallnum; w < we; w++)
    {
        int16_t const ns = wall[w].nextsector;
        if (ns < 0 || !Nav_IsDoorSector(ns))
            continue;
        auto const    w1 = &wall[w], w2 = &wall[w1->point2];
        int64_t const wx = w2->x - w1->x, wy = w2->y - w1->y, px = x - w1->x, py = y - w1->y;
        int64_t const len2 = wx * wx + wy * wy;
        int64_t       t    = len2 ? ((px * wx + py * wy) << 10) / len2 : 0;
        t                  = clamp<int64_t>(t, 0, 1024);
        int64_t const dx = px - ((wx * t) >> 10), dy = py - ((wy * t) >> 10);
        if (dx * dx + dy * dy < (int64_t)(PLAYER_WALLDIST + 16) * (PLAYER_WALLDIST + 16))
            return ns;
    }
    return -1;
}

static int32_t Nav_TestJumpInner(NavNode_t const *a, NavNode_t const *b, int32_t *damage, int16_t *door, int16_t *nearDoor)
{
    // Delays 0 and 3: hold jump from that tick on. 100 and 103: the same out
    // of shallow water, with a second jump (the key let go for a tick) each
    // time the player is back on the ground with the key still held. At a
    // bank that runs at an angle a wader's jump is cut short and its box is
    // held 232 units off the wall, so it lands on the bank's lip with its
    // centre still over the water; a second jump from the lip gets clear
    // (E4L7's river 217 onto the bank 216: the one way back from half the
    // map, 7,986 nodes with three spawn points).
    static int32_t const jumpDelays[] = { 0, 3, 100, 103 };
    // The line from A to B, then the same line 16 units to either side
    // (straight away only). Nodes sit on a sampling grid: E2L4's door 369,
    // 28 units up, leaves a player a gap 56 wide between its side walls, and
    // the grid put both nodes 4 units outside it, so the line jumped into
    // the end of a side wall. A bot takes off anywhere near A, and bots got
    // through that door.
    static int32_t const jumpShifts[] = { 0, 16, -16 };
    // Never through bars. Where the line crosses them the eye is somewhere
    // between the top of the jump (about 63 units up) and the lower of the
    // two ends: no jump when bars stop it at every height in between (one
    // fence, or two stacked: E4L2's cage 68, a fence to its roof and another
    // from the roof to the ceiling, and a "jump" onto the roof's edge, which
    // lies on their line).
    if (!((a->flags | b->flags) & NNF_UNDERWATER))
    {
        int32_t const fd = (Nav_SectLotag(a->sect) == ST_1_ABOVE_WATER) ? (4L << 8) : PLAYER_STEP_HEIGHT;
        int32_t const ea = a->pos.z - Nav_EyeOffset(a->sect, false), eb = b->pos.z - Nav_EyeOffset(b->sect, false);
        bool          gap = false;
        for (int32_t eye = ea - (63 << 8), low = max(ea, eb); eye <= low && !gap; eye += (8 << 8)) gap = !Nav_CrossesBars(a, b, eye, eye, fd);
        if (!gap && !Nav_CrossesBars(a, b, max(ea, eb), max(ea, eb), fd))
            gap = true;
        if (!gap)
            return 0;
    }
    // Into a crouch-only space (raised vent): jump, then hold crouch.
    bool const    crouchJump = (b->flags & NNF_CROUCH) != 0;
    int32_t const ldx = b->pos.x - a->pos.x, ldy = b->pos.y - a->pos.y, llen = max(Nav_Dist2D(ldx, ldy), 1);

    for (int32_t const shift : jumpShifts)
        for (int32_t const delayMode : jumpDelays)
        {
            bool const    rehop = delayMode >= 100;
            int32_t const delay = rehop ? delayMode - 100 : delayMode;
            int32_t const sx = -ldy * shift / llen, sy = ldx * shift / llen;
            if (shift != 0 && (delayMode != 0 || inside(a->pos.x + sx, a->pos.y + sy, a->sect) != 1))
                continue;
            // A stepping-stone jump is made from a standing start on the
            // node, as the follower will make it.
            if (navJumpStone && (delayMode != 0 || shift != 0))
                continue;
            // Only up a bank the wader's hop reaches by itself (it rises
            // about 39 units). Higher, the second jump must be a full one
            // from a lip the first happened to land on: the replica found
            // such jumps up E2L9's 64-unit ledge 16 -> 161, and no bot made
            // one.
            if (rehop && (Nav_SectLotag(a->sect) != ST_1_ABOVE_WATER || a->pos.z - b->pos.z > NAV_WADE_HOP_MAX))
                continue;
            BotSimState st;
            Bmemset(&st, 0, sizeof(st));
            // A jump near the limit depends on things no follower controls:
            // moving down a sloping floor as it takes off, the game counts
            // the third tick as falling and the peak is 0.8 units lower, and
            // a step off the node down the slope costs as much again (E3L1
            // 12 -> 270, 84 units: 22 z units to spare in the replica, and
            // bots made it about one time in three). So a tall jump must
            // pass with about 2 units to spare.
            if ((a->pos.z - b->pos.z >= NAV_TALL_JUMP || navJumpStone) && !(a->flags & (NNF_WATER | NNF_UNDERWATER)))
                st.jumpHandicap = NAV_JUMP_HANDICAP;
            // From where a moving player stands, eye settled low as a bot's often
            // is. Pushmove leaves a node up to 4 units inside clipmove's wall
            // distance (164), and clipmove ignores a wall's line for a move that
            // starts on or behind it: the box slips toward the wall, onto a ledge
            // no player clears. E4L3's ledge at sector 47 is 84 units up; from its
            // nodes 160-164 from the wall the jumps passed, from 165 (where a
            // moving player stops, and the bots stood) even a settled eye peaks
            // 0.4 units short, and bots jumped short of it again and again. The
            // engine's pushmove (walls of the sectors around too, sector kept up
            // to date) moves the start to 165 or more from every wall that stops
            // a player at this height (its box test is half open: walldist-4 =
            // 165 leaves 165 on one side, 166 on the other); where it cannot, the
            // node stays the start.
            st.pos  = { a->pos.x + sx, a->pos.y + sy, a->pos.z - Nav_EyeOffset(a->sect, false) + NAV_EYE_SETTLE };
            st.sect = a->sect;
            {
                vec3_t  sp = st.pos;
                int16_t ss = st.sect;
                if (pushmove(&sp, &ss, PLAYER_WALLDIST + 5, PMINHEIGHT, (Nav_SectLotag(a->sect) == ST_1_ABOVE_WATER) ? (4L << 8) : PLAYER_STEP_HEIGHT, CLIPMASK0)
                    >= 0
                    && ss >= 0)
                    st.pos = sp, st.sect = ss;
            }
            st.runspeed  = g_playerFriction;
            st.on_ground = 1;
            *door = *nearDoor = -1;
            if (navVerbose)
                OSD_Printf("  jump start %d,%d,%d sect %d (node %d,%d, shift %d)\n", st.pos.x, st.pos.y, st.pos.z, st.sect, a->pos.x, a->pos.y, shift);

            for (int32_t t = 0, te = rehop ? 64 : 32; t < te; t++)
            {
                BotSimInput   in;
                int32_t const ex = b->pos.x + sx - st.pos.x, ey = b->pos.y + sy - st.pos.y;
                int32_t const ed = Nav_Dist2D(ex, ey);

                in.fvel = (ed > 16) ? (ex * 2880) / ed : 0;
                in.svel = (ed > 16) ? (ey * 2880) / ed : 0;
                in.bits = (t >= delay) ? BIT(SK_JUMP) : 0;
                // The game jumps only on a fresh press: let go for the tick.
                if (rehop && t > delay && st.on_ground && st.jumping_counter == 0 && st.jumping_toggle)
                    in.bits = 0;
                if (crouchJump && t >= delay + 4)
                    in.bits |= BIT(SK_CROUCH);

                int32_t const stepRet = BotSim_Step(&st, &in);
                if (navVerbose)
                    OSD_Printf("  jump delay %d t %d in %d,%d -> pos %d,%d,%d sect %d ground %d jc %d vel %d,%d,%d ret %d\n", delay, t, in.fvel, in.svel, st.pos.x,
                               st.pos.y, st.pos.z, st.sect, st.on_ground, st.jumping_counter, st.vel.x, st.vel.y, st.vel.z, stepRet);
                if (stepRet < 0)
                    break;

                // Never through an exit sector (it ends the round), and never
                // near an SE7 room-over-room warp (the engine moves the player
                // when the eye comes within 6144 of it; the replica does not).
                if (Nav_IsExitSector(st.sect) || (navSectRorSE && navSectRorSE[st.sect] >= 0 && klabs(sprite[navSectRorSE[st.sect]].z - st.pos.z) < 6144))
                    break;

                if (st.fallDamage >= BOTSIM_DEATH_DAMAGE)
                    break;

                // Doors are open during the build: note the ones on the way.
                if (*door < 0 && st.sect != a->sect && st.sect != b->sect && Nav_IsDoorSector(st.sect))
                    *door = st.sect;
                if (*nearDoor < 0)
                    *nearDoor = Nav_DoorWithinReach(st.sect, st.pos.x, st.pos.y);

                // In B's sector but on another layer of it: under or on a sprite
                // walkway (E2L7 294, a tube with a sprite floor and a sprite roof
                // 40 units over it: the "jump" from the floor to the roof ended
                // where it began). Slopes aside, the eye stands where B's would.
                // A take-off in water counts too when B is dry: a rim node of
                // the water's own sector, on a ledge beside it (E3L8 86: an
                // 80-unit "jump" that landed back in the water).
                bool layerOff = false;
                if (st.sect == b->sect && !(b->flags & (NNF_WATER | NNF_UNDERWATER)))
                {
                    int32_t const slope = getflorzofslope(st.sect, st.pos.x, st.pos.y) - getflorzofslope(st.sect, b->pos.x, b->pos.y);
                    int32_t const off   = st.pos.z + NAV_EYE_STAND - b->pos.z - slope;
                    layerOff            = klabs(off) > NAV_SPRITE_FLOOR_MIN;
                    // A jump that lands crouched (a ledge under a low ceiling) has its eye lower.
                    if (layerOff && crouchJump && klabs(off - NAV_EYE_STAND + NAV_EYE_CROUCH) <= NAV_SPRITE_FLOOR_MIN)
                        layerOff = false;
                }

                if (!layerOff && t > delay + 2 && st.on_ground && ed < 96 && st.jumping_counter == 0 && !Nav_OverlapsNode(st.sect, b)
                    && (st.sect == b->sect || klabs(st.pos.z + NAV_EYE_STAND - b->pos.z) < (6 << 8)
                        || (crouchJump && klabs(st.pos.z + NAV_EYE_CROUCH - b->pos.z) < (8 << 8))))
                {
                    *damage = st.fallDamage;
                    return t + 1;
                }
            }
    }

    return 0;
}

// A jump that brushed an open door's edge: does it still work with the door
// shut? Shut as the walk test models it (Nav_TestMove).
static bool Nav_JumpNeedsDoor(NavNode_t const *a, NavNode_t const *b, int16_t door)
{
    int32_t const si     = Nav_SavedIndex(door);
    int32_t const dlotag = Nav_SectLotag(door);
    bool const    height
    = dlotag == ST_20_CEILING_DOOR || dlotag == ST_21_FLOOR_DOOR || dlotag == ST_22_SPLITTING_DOOR || dlotag == ST_29_TEETH_DOOR || BotNav_IsSEDoor(door);
    if (si < 0 && !height)
        return false;
    auto const    sec = &sector[door];
    int32_t const of = sec->floorz, oc = sec->ceilingz;
    if (si >= 0)
        sec->floorz = navSavedSectors[si].floorz, sec->ceilingz = navSavedSectors[si].ceilingz;
    else
        sec->ceilingz = sec->floorz;
    int32_t    dmg;
    int16_t    d, nd;
    bool const ok = Nav_TestJumpInner(a, b, &dmg, &d, &nd) > 0;
    sec->floorz = of, sec->ceilingz = oc;
    return !ok;
}

// The sweep in Nav_TestMove follows getzrange, which near a ledge reports the
// ledge's floor and lets the sweep "climb" it. Real movement only steps up
// PLAYER_STEP_HEIGHT. Walks that rise nearly a step or more are replayed with
// the physics replica, from an eye settled low; returns true if walking (no
// jump) really gets onto B.
static bool Nav_TestWalkSim(NavNode_t const *a, NavNode_t const *b)
{
    BotSimState st;
    Bmemset(&st, 0, sizeof(st));
    st.pos       = { a->pos.x, a->pos.y, a->pos.z - Nav_EyeOffset(a->sect, false) + NAV_EYE_SETTLE };
    st.sect      = a->sect;
    st.runspeed  = g_playerFriction;
    st.on_ground = 1;

    int32_t const maxT = Nav_Dist2D(b->pos.x - a->pos.x, b->pos.y - a->pos.y) / 96 + 24;
    for (int32_t t = 0; t < maxT; t++)
    {
        BotSimInput   in;
        int32_t const ex = b->pos.x - st.pos.x, ey = b->pos.y - st.pos.y;
        int32_t const ed = Nav_Dist2D(ex, ey);

        in.fvel = (ed > 16) ? (ex * 2880) / ed : 0;
        in.svel = (ed > 16) ? (ey * 2880) / ed : 0;
        in.bits = 0;

        if (BotSim_Step(&st, &in) < 0 || Nav_IsExitSector(st.sect))
            return false;
        if (navVerbose)
            OSD_Printf("  walk sim t %d: %d,%d,%d sect %d ground %d\n", t, st.pos.x, st.pos.y, st.pos.z, st.sect, st.on_ground);
        if (st.on_ground && ed < 64 && klabs(st.pos.z + NAV_EYE_STAND - b->pos.z) < (10 << 8))
            return true;
    }
    return false;
}

static int32_t navLiftPass;  // 0: lifts at rest, 1: lifts activated.

static NavLink_t *Nav_EmitLink(int32_t to, int32_t type, int32_t costTicks4, NavMoveInfo_t const *info, int32_t damage)
{
    if (navNumTemp >= navMaxTemp)
    {
        navMaxTemp = max(navMaxTemp * 2, 16384);
        navTemp    = (NavTempLink_t *)Xrealloc(navTemp, navMaxTemp * sizeof(NavTempLink_t));
    }
    auto t = &navTemp[navNumTemp++];
    Bmemset(t, 0, sizeof(NavTempLink_t));
    t->from   = navCurFrom;
    auto l    = &t->link;
    l->sect   = -1;
    l->to     = to;
    l->type   = (uint8_t)type;
    l->cost   = (uint16_t)clamp(costTicks4, 1, 65535);
    l->damage = (int16_t)damage;

    if (damage > 0 || info->hazard)
        l->flags |= NLF_DAMAGE;

    // A breakable we start in is open: we stand in it. A door on the way out
    // of it is what may be shut (E3L2: from blown-open room 117 through
    // locked swing door 118, which took the breakable and was never seen shut).
    int16_t const fromSect = g_nav.nodes[navCurFrom].sect;
    if (info->breakSect >= 0 && !(info->breakSect == fromSect && info->doorSect >= 0 && info->doorSect != fromSect))
    {
        // Blown open, not opened: the door logic does not apply.
        l->flags |= NLF_BREAK;
        l->sect = (int16_t)info->breakSect;
    }
    else if (info->doorSect >= 0)
    {
        l->flags |= NLF_DOOR;
        l->sect = (int16_t)info->doorSect;
        if ((sector[info->doorSect].lotag & 16384) || BotNav_IsRemoteDoor(info->doorSect))
            l->flags |= NLF_LOCKED;
    }
    else if (info->liftSect >= 0)
    {
        l->flags |= NLF_LIFT;
        l->sect = (int16_t)info->liftSect;
        if (navLiftPass)
            l->flags |= NLF_LIFTALT;
        if (sector[info->liftSect].lotag & 16384)
            l->flags |= NLF_LOCKED;
    }

    g_nav.linkTypeCount[type]++;
    return l;
}

// Returns the emitted link (in the temp list) or NULL.
// After a warp (SE7) the player keeps falling from where it comes out down to
// the landing node, with the speed it had (a mid-air warp keeps vel.z and
// the falling counter): preDrop is what it fell before the warp. False if
// the whole fall kills; else its damage and ticks.
static bool Nav_WarpFallOk(int32_t preDrop, int32_t arriveFeetZ, int32_t to, int32_t *damage, int32_t *ticks)
{
    *damage = 0, *ticks = 0;
    int32_t const drop = max(preDrop, 0) + max(g_nav.nodes[to].pos.z - arriveFeetZ, 0);
    if (drop <= NAV_DROP_MIN)
        return true;
    BotNav_FallModel(drop, ticks, damage);
    if (g_nav.nodes[to].flags & NNF_WATER)
        *damage = 0;  // Landing in water never hurts.
    return *damage < BOTSIM_DEATH_DAMAGE;
}

// The room-over-room warp (an SE7 off the floor) that an eye falling from
// eyeTop to eyeBottom in this sector comes to first, or -1. A sector can hold
// two: one that falls from above come out of, near its ceiling, and one
// further down that takes them on (E2L1 169 and 9).
static int32_t Nav_RorCrossed(int16_t sect, int32_t eyeTop, int32_t eyeBottom)
{
    int32_t best = -1;
    for (int32_t i = headspritesect[sect]; i >= 0; i = nextspritesect[i])
    {
        if (sprite[i].statnum != STAT_TRANSPORT || actor[i].t_data[4] || sprite[i].owner == i || (unsigned)sprite[i].owner >= MAXSPRITES)
            continue;
        if (sprite[i].z + 6144 > eyeTop && sprite[i].z - 6144 < eyeBottom
            && (best < 0 || sprite[i].z < sprite[best].z || (sprite[i].z == sprite[best].z && i < best)))
            best = i;
    }
    return best;
}

static NavLink_t *Nav_TryLink(int32_t ai, int32_t bi, NavMoveInfo_t *outInfo)
{
    navCurFrom   = ai;
    navLastStoop = 0;
    auto const a = &g_nav.nodes[ai];
    auto const b = &g_nav.nodes[bi];

    int32_t const dist = Nav_Dist2D(b->pos.x - a->pos.x, b->pos.y - a->pos.y);
    int32_t const rise = a->pos.z - b->pos.z;  // > 0: B is higher.

    // Ledges far above us can only be jetpacked to (M6).
    if (rise > NAV_MAX_JUMP_UP && !(b->flags & NNF_UNDERWATER))
        return NULL;

    NavMoveInfo_t info;
    int32_t const baseCost = (dist * NAV_COST_SCALE) / NAV_RUNSPEED + 1;
    // Damaging floors (lava, slime) are a last resort: roughly 10 seconds of detour.
    int32_t const hazardCost = (b->flags & NNF_HAZARD) ? 300 * NAV_COST_SCALE : 0;
    int32_t const doorCost   = 0;

    bool                walkOk   = Nav_TestMove(a, b, false, &info);
    NavMoveInfo_t const walkInfo = info;  // Why the walk failed, for the jump check below.

    // Rises of nearly a step or more: the sweep can be fooled near ledges, and
    // a settled eye can be too low for a full step (see Nav_TestWalkSim). If
    // walking does not really get up, try a jump.
    bool const tallRise = !((a->flags | b->flags) & (NNF_UNDERWATER | NNF_WATER)) && rise > PLAYER_STEP_HEIGHT - NAV_EYE_SETTLE;
    bool       simFail  = false;
    if (walkOk && tallRise && !Nav_TestWalkSim(a, b))
        walkOk = false, simFail = true;

    // Links into or out of a door sector need the door open, even when the
    // sweep only touched its edge.
    if ((b->flags & NNF_DOOR) && Nav_DoorRank(b->sect, a) > Nav_DoorRank(info.doorSect, a))
        info.doorSect = b->sect;
    if (info.doorSect < 0 && (a->flags & NNF_DOOR))
        info.doorSect = a->sect;
    if (info.breakSect < 0 && BotNav_IsBreakable(b->sect))
        info.breakSect = b->sect;
    if (info.breakSect < 0 && BotNav_IsBreakable(a->sect))
        info.breakSect = a->sect;
    if (BotNav_IsLift(b->sect))
        info.liftSect = b->sect;
    else if (BotNav_IsLift(a->sect))
        info.liftSect = a->sect;

    if (walkOk)
    {
        int32_t type   = ((a->flags & b->flags) & NNF_UNDERWATER) ? NL_SWIM : NL_WALK;
        int32_t cost   = baseCost + hazardCost + doorCost;
        int32_t damage = 0;
        // The SE7 a fall into B's sector passes, if any.
        int32_t const rorSE = (info.maxDrop > NAV_DROP_MIN && navSectRorSE) ? Nav_RorCrossed(b->sect, a->pos.z - NAV_EYE_STAND, b->pos.z - NAV_EYE_STAND) : -1;

        if (type == NL_SWIM)
            cost = cost * 3 / 2;
        else if (rorSE >= 0)
        {
            // Falling into this sector passes an SE7: we get warped mid-fall.
            // (A fall that stays under the effector, or over it, is a drop
            // like any other: E1L5 326, a platform 108 units over the floor
            // of 328, whose effector is 370 units up where falls arrive.)
            int32_t const se = rorSE, eyeTop = a->pos.z - NAV_EYE_STAND;
            int32_t       other = sprite[se].owner;
            int32_t       offX = sprite[other].x - sprite[se].x, offY = sprite[other].y - sprite[se].y;
            // The warp fires when the eye gets within 6144 of the effector.
            int32_t preDrop = (sprite[se].z - 6144) - eyeTop;
            // The fall can go on through the sector it comes out in, into a
            // further warp (E2L1: off the end of the start corridor into the
            // pit 169, out of 9's ceiling, through 9 into the pool 20: one
            // fall through three sectors that ends in water).
            for (int32_t hop = 0; hop < 4; hop++)
            {
                int16_t const arriveSect = sprite[other].sectnum;
                int32_t const arriveEye  = sprite[other].z + 6144;
                // Only a warp wholly below where the fall comes out: the
                // player has to fall into it. (Warps that come out side by
                // side at nearly one height are not each other's way on:
                // E3L10 31, three of them 1 unit apart.)
                int32_t const nextSE = Nav_RorCrossed(arriveSect, arriveEye + 12288, sector[arriveSect].floorz - NAV_EYE_STAND);
                if (nextSE < 0)
                    break;
                preDrop += (sprite[nextSE].z - 6144) - arriveEye;
                other = sprite[nextSE].owner;
                offX += sprite[other].x - sprite[nextSE].x, offY += sprite[other].y - sprite[nextSE].y;
            }

            // (A teleport link's sector is the warp's, so it cannot name a
            // door as well. Through a force field into a warp is no link:
            // E2L1's shaft from its sides, 291 and 167/168. Other doors and
            // breakables on the way are dropped from the link, as before.)
            if (info.doorSect < 0 || BotNav_FieldWall(info.doorSect) < 0)
            {
                int32_t const to = Nav_NearestInSector(b->pos.x + offX, b->pos.y + offY, sprite[other].z + 6144, sprite[other].sectnum, 512);
                int32_t       warpDamage, warpTicks;
                if (to >= 0 && !(g_nav.nodes[to].flags & NNF_DEADLY) && Nav_WarpFallOk(preDrop, sprite[other].z + 6144 + NAV_EYE_STAND, to, &warpDamage, &warpTicks))
                {
                    *outInfo = info;
                    auto l   = Nav_EmitLink(to, NL_TELEPORT, baseCost + (3 + warpTicks + warpDamage * 3) * NAV_COST_SCALE, &info, warpDamage);
                    l->sect  = b->sect;
                    l->flags &= ~(NLF_DOOR | NLF_LIFT | NLF_LIFTALT | NLF_LOCKED | NLF_BREAK);
                    return l;
                }
            }
            return NULL;
        }
        else if (info.maxDrop > NAV_DROP_MIN)
        {
            int32_t fallTicks;
            BotNav_FallModel(info.maxDrop, &fallTicks, &damage);

            // Landing in water never hurts.
            if (b->flags & NNF_WATER)
                damage = 0;

            if (damage >= BOTSIM_DEATH_DAMAGE)
                return NULL;

            type = NL_DROP;
            cost += fallTicks * NAV_COST_SCALE + damage * NAV_COST_SCALE * 3;
        }

        if (info.doorSect >= 0)
            cost += 15 * NAV_COST_SCALE;

        *outInfo = info;
        return Nav_EmitLink(bi, type, cost, &info, damage);
    }

    if (!simFail && !((a->flags | b->flags) & (NNF_UNDERWATER | NNF_WATER)) && Nav_TestMove(a, b, true, &info))
    {
        if ((b->flags & NNF_DOOR) && Nav_DoorRank(b->sect, a) > Nav_DoorRank(info.doorSect, a))
            info.doorSect = b->sect;
        if (info.doorSect < 0 && (a->flags & NNF_DOOR))
            info.doorSect = a->sect;
        if (info.breakSect < 0 && BotNav_IsBreakable(b->sect))
            info.breakSect = b->sect;
        if (info.breakSect < 0 && BotNav_IsBreakable(a->sect))
            info.breakSect = a->sect;
        // A crouched walk can end in a fall like any other (E2L7 294: out of
        // the end of a sprite tube, 2,188 units down a shaft; the link was
        // made with no fall in its price and bots queued up for it).
        int32_t damage = 0, fallTicks = 0;
        if (info.maxDrop > NAV_DROP_MIN)
        {
            BotNav_FallModel(info.maxDrop, &fallTicks, &damage);
            if (b->flags & NNF_WATER)
                damage = 0;
            if (damage >= BOTSIM_DEATH_DAMAGE)
                return NULL;
        }
        *outInfo = info;
        return Nav_EmitLink(bi, NL_CROUCH, baseCost * 2 + hazardCost + ((info.doorSect >= 0) ? 15 * NAV_COST_SCALE : 0) + (fallTicks + damage * 3) * NAV_COST_SCALE,
                            &info, damage);
    }

    // Upright into a crawl space. P_ProcessInput holds the eye 4 units under
    // a low ceiling, so a player who does not crouch steps up into one, while
    // a crouched eye (18 above the floor) clips on any step over a unit: the
    // walk sweep wanted standing headroom and the crouch sweep failed on the
    // step (E2L4's secret room, E4L3 211 -> 207, raised floor lips).
    if (!simFail && walkInfo.fail == NAVFAIL_HEADROOM && rise <= PLAYER_STEP_HEIGHT && !((a->flags | b->flags) & (NNF_UNDERWATER | NNF_WATER)))
    {
        NavMoveInfo_t sinfo;
        navStoop      = 1;
        bool const ok = Nav_TestMove(a, b, false, &sinfo);
        navStoop      = 0;
        // A lip of nearly a full step needs the replay like any tall rise:
        // a settled eye is too low for it (E4L3 211's floor up to crate 207,
        // exactly 20 units: bots pushed at the crate 164 units out).
        if (ok && sinfo.maxDrop <= NAV_DROP_MIN && (!tallRise || Nav_TestWalkSim(a, b)))
        {
            if ((b->flags & NNF_DOOR) && Nav_DoorRank(b->sect, a) > Nav_DoorRank(sinfo.doorSect, a))
                sinfo.doorSect = b->sect;
            if (sinfo.doorSect < 0 && (a->flags & NNF_DOOR))
                sinfo.doorSect = a->sect;
            if (sinfo.breakSect < 0 && BotNav_IsBreakable(b->sect))
                sinfo.breakSect = b->sect;
            if (sinfo.breakSect < 0 && BotNav_IsBreakable(a->sect))
                sinfo.breakSect = a->sect;
            if (BotNav_IsLift(b->sect))
                sinfo.liftSect = b->sect;
            else if (BotNav_IsLift(a->sect))
                sinfo.liftSect = a->sect;
            *outInfo     = sinfo;
            navLastStoop = 1;
            return Nav_EmitLink(bi, NL_WALK, baseCost + hazardCost + ((sinfo.doorSect >= 0) ? 15 * NAV_COST_SCALE : 0), &sinfo, 0);
        }
    }

    // A jump can only help if what stopped us is a step (a passable red wall
    // whose floor is within jump reach), a sprite to hop onto or over, or (in
    // the joining pass) a low opening: a window or vent, which in the air the
    // eye only needs to clear the top of.
    bool jumpable = simFail || navJumpStone || walkInfo.fail == NAVFAIL_UNDER || (navJumpAnyHeight && walkInfo.fail == NAVFAIL_HEADROOM);
    {
        int32_t const hit = walkInfo.blockHit;
        if ((hit & 49152) == 49152)
            jumpable = true;
        else if ((hit & 49152) == 32768)
        {
            auto const w = &wall[hit & (MAXWALLS - 1)];
            if (w->nextsector >= 0 && !(w->cstat & CSTAT_WALL_BLOCK))
            {
                int32_t const ledge = getflorzofslope(w->nextsector, walkInfo.blockPos.x, walkInfo.blockPos.y);
                jumpable            = (a->pos.z - ledge) <= NAV_MAX_JUMP_UP;
            }
            // In a corner clipmove may name the solid wall beside the ledge
            // (E2L4 32 -> 367: the only way into 609 nodes hung on which of
            // two walls it named): any ledge wall the stop is up against.
            for (int32_t k  = (walkInfo.blockSect >= 0 && !jumpable) ? sector[walkInfo.blockSect].wallptr : 0,
                         ke = (walkInfo.blockSect >= 0 && !jumpable) ? k + sector[walkInfo.blockSect].wallnum : 0;
                 k < ke && !jumpable;
                 k++)
            {
                if (wall[k].nextsector < 0 || (wall[k].cstat & CSTAT_WALL_BLOCK) || !clipinsidebox(walkInfo.blockPos.xy, k, PLAYER_WALLDIST + 4))
                    continue;
                int32_t const ledge = getflorzofslope(wall[k].nextsector, walkInfo.blockPos.x, walkInfo.blockPos.y);
                jumpable            = ledge < walkInfo.blockPos.z + NAV_EYE_STAND - (1 << 8) && (a->pos.z - ledge) <= NAV_MAX_JUMP_UP;
            }
        }
    }

    // Up a ledge. In the joining pass (navJumpAnyHeight) also level and
    // down: over a sill, through a window, across a gap (it may land lower:
    // its fall damage counts). Those are less sure in play (a bot pushed off
    // the take-off line, a floor that moves), so they are only made where
    // they join parts of the graph that are cut off from each other. Never
    // out of water (there the player swims) and never down into deep water
    // (the replica does not model diving in).
    int32_t const stepUp = (a->flags & NNF_WATER) ? (4 << 8) : PLAYER_STEP_HEIGHT - (4 << 8);
    bool const    upward = rise > stepUp;
    if (jumpable && !(a->flags & NNF_UNDERWATER) && (upward || (navJumpAnyHeight && !(b->flags & NNF_UNDERWATER))))
    {
        int32_t       damage;
        int16_t       jumpDoor, jumpNear;
        int32_t const ticks = Nav_TestJump(a, b, &damage, &jumpDoor, &jumpNear);
        if (b->flags & NNF_WATER)
            damage = 0;  // Landing in water never hurts.
        if (ticks > 0)
        {
            // Jumps were proven with doors open: a jump into, out of, through
            // or past a door needs it open like a walk does (E2L5: the jump
            // into teleporter room 190 goes through ceiling door 191).
            info.maxDrop  = 0;
            int32_t const cand[4] = { (b->flags & NNF_DOOR) ? b->sect : -1, (a->flags & NNF_DOOR) ? a->sect : -1, jumpDoor, walkInfo.doorSect };
            info.doorSect         = Nav_PickDoor(cand, 4, a);
            if (jumpNear >= 0 && jumpNear != info.doorSect && Nav_DoorRank(jumpNear, a) > Nav_DoorRank(info.doorSect, a) && Nav_JumpNeedsDoor(a, b, jumpNear))
                info.doorSect = jumpNear;
            info.breakSect = BotNav_IsBreakable(b->sect) ? b->sect : BotNav_IsBreakable(a->sect) ? a->sect : walkInfo.breakSect;
            // Force fields, as for a walk: near one, jump again with it on;
            // if that fails, the link needs it off (E2L1: the jump out of
            // the pool 20 went through the field on walls 154/155, and a bot
            // in the pool pushed at the field).
            if (navFieldsOpen && Nav_DoorRank(info.doorSect, a) < 3 && info.breakSect < 0)
            {
                int32_t const pad = 256;
                int32_t const x0 = min(a->pos.x, b->pos.x) - pad, x1 = max(a->pos.x, b->pos.x) + pad;
                int32_t const y0 = min(a->pos.y, b->pos.y) - pad, y1 = max(a->pos.y, b->pos.y) + pad;
                for (int32_t f = 0, weak = info.doorSect; f < navNumFields && info.doorSect == weak; f++)
                {
                    auto const    fd = &navFields[f];
                    auto const    w1 = &wall[fd->wall], w2 = &wall[w1->point2];
                    int32_t const wx0 = min(w1->x, w2->x), wx1 = max(w1->x, w2->x), wy0 = min(w1->y, w2->y), wy1 = max(w1->y, w2->y);
                    if (wx1 < x0 || wx0 > x1 || wy1 < y0 || wy0 > y1 || Nav_DoorRank(fd->sect, a) <= Nav_DoorRank(weak, a))
                        continue;
                    int32_t const nw     = w1->nextwall;
                    wall[fd->wall].cstat = fd->cstat, wall[nw].cstat = fd->cstatNext;
                    int32_t    shutDamage;
                    int16_t    shutDoor, shutNear;
                    bool const shutOk    = Nav_TestJump(a, b, &shutDamage, &shutDoor, &shutNear) > 0;
                    wall[fd->wall].cstat = wall[nw].cstat = 0;
                    if (!shutOk)
                        info.doorSect = fd->sect;
                }
            }
            info.liftSect = -1;
            info.hazard   = 0;
            *outInfo        = info;
            NavLink_t *link = Nav_EmitLink(bi, NL_JUMP, (ticks + 4 + damage * 3) * NAV_COST_SCALE + hazardCost, &info, damage);
            if (link && navJumpStone)
                link->flags |= NLF_STANDJUMP;
            return link;
        }
    }

    return NULL;
}

// Test both directions between two nodes. A flat walk is symmetric, so the
// reverse link is copied instead of re-tested. A crouch link is not: a node
// pushed inside a step's clip distance in a vent can be left but not entered.
static void Nav_TryPair(int32_t ai, int32_t bi)
{
    auto const a = &g_nav.nodes[ai];
    auto const b = &g_nav.nodes[bi];

    NavMoveInfo_t info;
    NavLink_t    *ab = Nav_TryLink(ai, bi, &info);

    // Not an upright link into a crawl space: out of one is a different test.
    // Nor a walk out of a crawl space: walking in can fail where walking out
    // passed, and a crouch is what gets in (E4L3 157, 28 units high, from 158:
    // the walk out was copied back in, and bots walked upright into its mouth
    // until the stuck check gave up).
    if (ab && !navLastStoop && (ab->type == NL_WALK || ab->type == NL_SWIM) && info.maxDrop < (16 << 8) && klabs(a->pos.z - b->pos.z) < (16 << 8)
        && ((a->flags ^ b->flags) & (NNF_WATER | NNF_UNDERWATER | NNF_CROUCH)) == 0
        // Not a walk that brushed a door it does not need: away from a shut
        // door's face is free, toward it clipmove stops a player's box at
        // the door (164 units off, 232 off a diagonal one), so the way back
        // can need the door (E2L8: the recess 87 before the locked door 88
        // is 90 units deep, its nodes were sampled with the door open, and
        // the walks out of it were copied back in; bots stood at the edge of
        // the door's clip band, 170 units from their waypoint).
        // (Only a walk with no door at all: one that has a door keeps the
        // choice among doors in a row that the copy makes below, E3L2 40-42.)
        && !(info.doorSect < 0 && (info.nearDoor >= 0 || info.startDoor >= 0 || info.numBand > 0))
        // Not back through a one-sided sprite the walk passed from behind.
        && !Nav_CrossesBars(b, a, b->pos.z - Nav_EyeOffset(b->sect, false), a->pos.z - Nav_EyeOffset(a->sect, false), PLAYER_STEP_HEIGHT))
    {
        NavLink_t const copy = *ab;
        // Doors rank by where a link starts (Nav_DoorRank), so the way back
        // can need another door than the way there when the door is one of
        // the ends: test the walk back for its doors.
        NavMoveInfo_t back = info;
        if (info.doorSect >= 0 && (info.doorSect == a->sect || info.doorSect == b->sect))
        {
            NavMoveInfo_t test;
            int32_t const cand[3] = { (a->flags & NNF_DOOR) ? a->sect : -1, Nav_TestMove(b, a, false, &test) ? test.doorSect : -1, info.doorSect };
            back.doorSect         = Nav_PickDoor(cand, 3, b);
        }
        navCurFrom = bi;
        Nav_EmitLink(ai, copy.type, copy.cost, &back, copy.damage);
        return;
    }

    Nav_TryLink(bi, ai, &info);
}

// ---- Link generation ------------------------------------------------------

// Nearest node in a sector (or its neighbours) to a point, ignoring
// connectivity. Used while the graph is still being built.
static int32_t Nav_NearestInSector(int32_t x, int32_t y, int32_t z, int16_t sect, int32_t maxDist)
{
    if ((unsigned)sect >= (unsigned)numsectors)
        return -1;

    int32_t best = -1, bestScore = INT32_MAX;

    auto consider = [&](int16_t s, int32_t penalty)
    {
        for (int32_t i = g_nav.sectFirstNode[s], ie = i + g_nav.sectNumNodes[s]; i < ie; i++)
        {
            auto const    n     = &g_nav.nodes[i];
            int32_t const d     = Nav_Dist2D(n->pos.x - x, n->pos.y - y);
            int32_t const score = d + (klabs(n->pos.z - z) >> 5) + penalty;
            if (d <= maxDist && score < bestScore)
            {
                bestScore = score;
                best      = i;
            }
        }
    };

    consider(sect, 0);
    if (best < 0)
        for (int32_t w = sector[sect].wallptr, we = w + sector[sect].wallnum; w < we; w++)
            if (wall[w].nextsector >= 0)
                consider(wall[w].nextsector, 64);

    return best;
}

// SE7 transporters (see G_MoveTransports in actors.cpp):
//  - teleporter pad: SE7 on the floor of a lotag 0 sector; standing in the sector warps you.
//  - water: SE7 on the floor of an ST1 (crouch to dive) or ST2 (jump to surface) sector.
//  - fake room-over-room: SE7 above the floor; your eye passing within 24<<8 of
//    its height shifts you by the partner offset.
// navSectRorSE: per sector, an above-floor SE7 transporter sprite, or -1.

static void Nav_IndexRorTransports(void)
{
    navSectRorSE = (int16_t *)Xmalloc(numsectors * sizeof(int16_t));
    for (int32_t i = 0; i < numsectors; i++) navSectRorSE[i] = -1;

    for (int32_t i = headspritestat[STAT_TRANSPORT]; i >= 0; i = nextspritestat[i])
    {
        int32_t const other = sprite[i].owner;
        int16_t const sect  = sprite[i].sectnum;
        if (other == i || (unsigned)other >= MAXSPRITES || (unsigned)sect >= (unsigned)numsectors)
            continue;
        if (!actor[i].t_data[4] && navSectRorSE[sect] < 0)
            navSectRorSE[sect] = (int16_t)i;
    }
}

static void Nav_BuildTransportLinks(void)
{
    if (bot_debug)
    {
        int32_t cnt = 0;
        for (int32_t i = headspritestat[STAT_TRANSPORT]; i >= 0; i = nextspritestat[i]) cnt++;
        int32_t se7 = 0;
        for (int32_t i = 0; i < MAXSPRITES; i++)
            if (sprite[i].statnum != MAXSTATUS && sprite[i].picnum == SECTOREFFECTOR && sprite[i].lotag == SE_7_TELEPORT)
                se7++;
        OSD_Printf("nav: %d transport sprites, %d SE7 effectors\n", cnt, se7);
    }

    NavMoveInfo_t info;
    Bmemset(&info, 0, sizeof(info));
    info.doorSect = info.liftSect = info.breakSect = -1;

    for (int32_t i = headspritestat[STAT_TRANSPORT]; i >= 0; i = nextspritestat[i])
    {
        int32_t const other = sprite[i].owner;
        if (other == i || (unsigned)other >= MAXSPRITES || sprite[other].statnum == MAXSTATUS)
            continue;

        int16_t const srcSect = sprite[i].sectnum;
        int16_t const dstSect = sprite[other].sectnum;
        if ((unsigned)srcSect >= (unsigned)numsectors || (unsigned)dstSect >= (unsigned)numsectors)
            continue;

        int32_t const lotag = Nav_SectLotag(srcSect);
        // The engine's own flag, set when the sprite spawned (T5): during
        // the build an SE door's floor can stand elsewhere (E4L9's teleporter
        // booths 678-681 rise 8 units as they open).
        bool const    onFloorZ = actor[i].t_data[4] != 0;
        int32_t const offX = sprite[other].x - sprite[i].x, offY = sprite[other].y - sprite[i].y;

        if (bot_debug)
            OSD_Printf("nav: SE7 %d -> %d, sect %d (lotag %d, %d nodes, floor %d) -> sect %d, onfloor %d, z %d\n", i, other, srcSect, lotag,
                       g_nav.sectNumNodes[srcSect], (int)sector[srcSect].floorz, dstSect, onFloorZ, (int)sprite[i].z);

        for (int32_t ai = g_nav.sectFirstNode[srcSect], ae = ai + g_nav.sectNumNodes[srcSect]; ai < ae; ai++)
        {
            auto    a  = &g_nav.nodes[ai];
            int32_t to = -1, type = NL_TELEPORT, flags = 0;

            if (onFloorZ && lotag == ST_0_NO_EFFECT)
            {
                a->flags |= NNF_TELEPORTER;
                to = Nav_NearestInSector(sprite[other].x, sprite[other].y, sprite[other].z, dstSect, 1024);
            }
            else if (onFloorZ && lotag == ST_1_ABOVE_WATER)
            {
                type = NL_DIVE, flags = NLF_PRESSCROUCH;
                to = Nav_NearestInSector(a->pos.x + offX, a->pos.y + offY, sector[dstSect].ceilingz, dstSect, 512);
            }
            else if (onFloorZ && lotag == ST_2_UNDERWATER)
            {
                // P_ProcessInput holds a swimmer PMINHEIGHT under the lowest
                // ceiling within its clip radius (unless that is this
                // sector's own ceiling), and P_Emerge needs it within 1080
                // of this sector's ceiling. Next to a wall under a lower
                // ceiling it can never surface (E4L4 sector 376): no link
                // from there. getzrange counts a neighbour's ceiling only
                // from below it, so probe from the swimmer's height at the
                // node, where it starts to rise. The radius has room for a
                // bot a little off the node.
                // Nor from above its floor: a tunnel that opens into the side
                // of a deeper pool is out of sight from the pool's bottom and
                // holds the swimmer on its way up (E3L7 143: the pool's floor
                // slopes down from the mouth of tunnel 147, whose ceiling is
                // 32 units under the pool's; bots rose beside the mouth and
                // hung there with the jump key down). So probe all the way up.
                int32_t const trueCeil = getceilzofslope(srcSect, a->pos.x, a->pos.y);
                vec3_t        probe    = { a->pos.x, a->pos.y, max(a->pos.z - NAV_EYE_SWIM, trueCeil + (8 << 8)) };
                bool          held     = false;
                for (; !held; probe.z -= (8 << 8))
                {
                    int32_t cz, ch, fz, fh;
                    probe.z = max(probe.z, trueCeil + (8 << 8));
                    getzrange(&probe, srcSect, &cz, &ch, &fz, &fh, 163L + 32, CLIPMASK0);
                    held = cz != trueCeil && cz + PMINHEIGHT >= trueCeil + 1080;
                    if (probe.z <= trueCeil + (8 << 8))
                        break;
                }
                if (held)
                    continue;
                type = NL_SURFACE, flags = NLF_PRESSJUMP;
                to = Nav_NearestInSector(a->pos.x + offX, a->pos.y + offY, sector[dstSect].floorz, dstSect, 512);
            }
            else if (!onFloorZ)
            {
                int32_t const eye = a->pos.z - NAV_EYE_STAND;
                int32_t const seZ = sprite[i].z;

                if (klabs(seZ - eye) < 6144)
                    flags = 0;  // Triggers just by being here (falling through).
                else if (seZ < eye && seZ > eye - (63 << 8) - 6144 && !(a->flags & NNF_CROUCH))
                    flags = NLF_PRESSJUMP;
                else
                    continue;  // Jetpack only (M6).

                to = Nav_NearestInSector(a->pos.x + offX, a->pos.y + offY, sprite[other].z + 6144, dstSect, 512);
            }

            if (to < 0 || to == ai || Nav_IsExitSector(g_nav.nodes[to].sect))
                continue;

            // Where the warp puts our feet, and the fall from there to the node.
            int32_t warpDamage = 0, warpTicks = 0;
            if (type == NL_TELEPORT)
            {
                int32_t const feet = (onFloorZ && lotag == ST_0_NO_EFFECT) ? sprite[other].z : sprite[other].z + 6144 + NAV_EYE_STAND;
                if (!Nav_WarpFallOk(0, feet, to, &warpDamage, &warpTicks))
                {
                    // A warp that fires just by standing here and drops us to
                    // our death: the spot itself is deadly, not only the link.
                    if ((onFloorZ && lotag == ST_0_NO_EFFECT) || flags == 0)
                        a->flags |= NNF_DEADLY;
                    continue;
                }
            }

            navCurFrom = ai;
            auto l     = Nav_EmitLink(to, type, (3 + warpTicks + warpDamage * 3) * NAV_COST_SCALE, &info, warpDamage);
            l->flags |= flags;
            l->sect = srcSect;
        }
    }

    // Nothing may lead onto a deadly warp spot.
    int32_t keep = 0, dropped = 0;
    for (int32_t t = 0; t < navNumTemp; t++)
    {
        if (g_nav.nodes[navTemp[t].link.to].flags & NNF_DEADLY)
        {
            g_nav.linkTypeCount[navTemp[t].link.type]--;
            dropped++;
            continue;
        }
        navTemp[keep++] = navTemp[t];
    }
    navNumTemp = keep;
    if (dropped)
        LOG_F(INFO, "BotNav: %d links onto deadly warp spots removed", dropped);
}

// The eye height a jetpack flight from a to b is made at: 16 units over where
// the eye stands at b, or as high as a's ceiling lets the jetpack rise (the
// game holds a flying eye 18 units under the ceiling).
int32_t BotNav_FlyEye(NavNode_t const *a, NavNode_t const *b)
{
    return max(b->pos.z - NAV_EYE_STAND - (16 << 8), a->ceilz + (19 << 8));
}

// Jetpack links: from a node up to a ledge too high to jump to. Proven by
// checking that the take-off point has headroom up to the flight height and
// that a straight sweep at that height reaches the ledge.
static void Nav_BuildJetpackLinks(void)
{
    NavMoveInfo_t info;
    Bmemset(&info, 0, sizeof(info));
    info.doorSect = info.liftSect = info.breakSect = -1;

    int32_t const radius = 448;
    int32_t       made   = 0;

    for (int32_t ai = 0; ai < g_nav.numNodes; ai++)
    {
        auto const a = &g_nav.nodes[ai];
        if (a->flags & (NNF_UNDERWATER | NNF_WATER | NNF_CROUCH | NNF_LIFT | NNF_TELEPORTER))
            continue;

        int32_t cands[4], candD[4], numCands = 0;

        Nav_HashQuery(a->pos.x, a->pos.y, radius,
                      [&](int32_t bi)
                      {
                          auto const    b    = &g_nav.nodes[bi];
                          int32_t const rise = a->pos.z - b->pos.z;
                          if (rise <= NAV_MAX_JUMP_UP || rise > (1024 << 8) || (b->flags & (NNF_UNDERWATER | NNF_LIFT | NNF_HAZARD)))
                              return;
                          // The ledge must be under open sky from where we take off:
                          // the eye, held 18 units under the ceiling, gets over the
                          // ledge by clipmove's step (20 units) with room to spare.
                          // (The flight height was tested with updatesectorz, which
                          // under a ceiling too low for it found the room above:
                          // E3L10 75 -> 85, a bot hovering under the ceiling for 24 s.)
                          if (a->ceilz + (19 << 8) > b->pos.z - (30 << 8))
                              return;
                          int32_t const d = Nav_Dist2D(b->pos.x - a->pos.x, b->pos.y - a->pos.y);
                          // Keep the 4 closest candidates (deterministic: ties by index).
                          if (numCands < 4)
                              cands[numCands] = bi, candD[numCands++] = d;
                          else
                          {
                              int worst = 0;
                              for (int k = 1; k < 4; k++)
                                  if (candD[k] > candD[worst] || (candD[k] == candD[worst] && cands[k] > cands[worst]))
                                      worst = k;
                              if (d < candD[worst] || (d == candD[worst] && bi < cands[worst]))
                                  cands[worst] = bi, candD[worst] = d;
                          }
                      });

        for (int k = 0; k < numCands; k++)
        {
            auto const    b      = &g_nav.nodes[cands[k]];
            int32_t const flyEye = BotNav_FlyEye(a, b);

            // Vertical: room to climb at the take-off point.
            vec3_t  pos  = { a->pos.x, a->pos.y, flyEye };
            int16_t sect = a->sect;
            int32_t cz, ch, fz, fh;
            getzrange(&pos, sect, &cz, &ch, &fz, &fh, 163L, CLIPMASK0);
            if (cz > flyEye - (18 << 8))
                continue;

            // Horizontal: clear flight at that height.
            clipmove(&pos, &sect, (b->pos.x - pos.x) << 14, (b->pos.y - pos.y) << 14, PLAYER_WALLDIST, PMINHEIGHT, PLAYER_STEP_HEIGHT, CLIPMASK0);
            if (sect < 0 || klabs(pos.x - b->pos.x) > 16 || klabs(pos.y - b->pos.y) > 16)
                continue;
            if (sect != b->sect && (klabs(getflorzofslope(sect, pos.x, pos.y) - b->pos.z) > (8 << 8) || Nav_OverlapsNode(sect, b)))
                continue;

            int32_t const rise = a->pos.z - b->pos.z;
            int32_t const fuel = 11 + rise / 2304 + candD[k] / NAV_RUNSPEED + 15;

            // A ledge that is a door's own sector (E3L5 148, a ceiling door up
            // a wall that a touchplate opens): the flight needs it open.
            info.doorSect = (b->flags & NNF_DOOR) ? b->sect : (a->flags & NNF_DOOR) ? a->sect : -1;

            navCurFrom = ai;
            auto l     = Nav_EmitLink(cands[k], NL_JETPACK, fuel * NAV_COST_SCALE + 20 * NAV_COST_SCALE, &info, 0);
            l->damage  = (int16_t)fuel;
            made++;
        }
    }

    if (bot_debug)
        OSD_Printf("nav: %d jetpack links\n", made);
}

// Neighbouring sectors whose nodes ended up just too far apart to link (a
// narrow gap between grids, a short doorway without portal samples, a
// node-less strip or step between two rooms): offer more node pairs, tested
// in both directions. The sweeps still decide. Pairs already linked either
// way are skipped. Candidates: the three closest pairs within 640 units, and
// for points spread along each opening between the two (every 512 units),
// the nodes on either side nearest to it (a long strip's closest pairs all
// sit in a corner where the end wall blocks the way).
// level 0: lifts at rest (lift nodes at their resting height only);
// level 1: lifts activated (only pairs touching a lift, at its other height).
static void Nav_BridgeGaps(int32_t level)
{
    auto nodeLevel = [](int32_t i) -> int32_t
    {
        auto const n = &g_nav.nodes[i];
        if (!BotNav_IsLift(n->sect))
            return -1;
        return (n->flags & NNF_LIFTALT) ? 1 : 0;
    };
    auto nodeOk = [&](int32_t i) { int32_t const l = nodeLevel(i); return l < 0 || l == level; };

    // Sector pairs that already have a link (in either direction) at this level.
    uint64_t *keys = (uint64_t *)Xmalloc(max(navNumTemp, 1) * sizeof(uint64_t));
    int32_t   nk   = 0;
    for (int32_t t = 0; t < navNumTemp; t++)
    {
        int32_t const a = g_nav.nodes[navTemp[t].from].sect, b = g_nav.nodes[navTemp[t].link.to].sect;
        if (a == b)
            continue;
        int32_t const lv = (nodeLevel(navTemp[t].from) == 1 || nodeLevel(navTemp[t].link.to) == 1) ? 1 : 0;
        keys[nk++] = ((((uint64_t)min(a, b) << 16) | (uint64_t)max(a, b)) << 1) | (uint64_t)lv;
    }
    std::sort(keys, keys + nk);
    nk = (int32_t)(std::unique(keys, keys + nk) - keys);

    auto nearestTo = [&](int32_t sect, int32_t x, int32_t y, int32_t maxDist) -> int32_t
    {
        int32_t best = -1, bestD = maxDist + 1;
        for (int32_t i = g_nav.sectFirstNode[sect], ie = i + g_nav.sectNumNodes[sect]; i < ie; i++)
        {
            if (!nodeOk(i))
                continue;
            int32_t const d = Nav_Dist2D(g_nav.nodes[i].pos.x - x, g_nav.nodes[i].pos.y - y);
            if (d < bestD)
                bestD = d, best = i;
        }
        return best;
    };

    int32_t bridged = 0;
    auto bridge = [&](int32_t s, int32_t t)
    {
        int32_t const na = g_nav.sectNumNodes[s], nb = g_nav.sectNumNodes[t];
        if (!na || !nb)
            return;
        if (level == 1 && !BotNav_IsLift(s) && !BotNav_IsLift(t))
            return;
        uint64_t const key = ((((uint64_t)min(s, t) << 16) | (uint64_t)max(s, t)) << 1) | (uint64_t)level;
        if (std::binary_search(keys, keys + nk, key))
            return;

        int32_t pairA[16], pairB[16], np = 0;
        auto addPair = [&](int32_t i, int32_t j)
        {
            if (i < 0 || j < 0 || np >= 16)
                return;
            for (int32_t k = 0; k < np; k++)
                if (pairA[k] == i && pairB[k] == j)
                    return;
            pairA[np] = i, pairB[np] = j, np++;
        };

        // The three closest pairs within reach.
        if ((int64_t)na * nb <= 200000)
        {
            int32_t bestA[3] = { -1, -1, -1 }, bestB[3] = { -1, -1, -1 }, bestD[3] = { INT32_MAX, INT32_MAX, INT32_MAX };
            for (int32_t i = g_nav.sectFirstNode[s], ie = i + na; i < ie; i++)
            {
                if (!nodeOk(i))
                    continue;
                for (int32_t j = g_nav.sectFirstNode[t], je = j + nb; j < je; j++)
                {
                    if (!nodeOk(j))
                        continue;
                    int32_t const d = Nav_Dist2D(g_nav.nodes[i].pos.x - g_nav.nodes[j].pos.x, g_nav.nodes[i].pos.y - g_nav.nodes[j].pos.y);
                    if (d > 640 || d >= bestD[2])
                        continue;
                    int32_t k = 2;
                    while (k > 0 && d < bestD[k - 1])
                        bestD[k] = bestD[k - 1], bestA[k] = bestA[k - 1], bestB[k] = bestB[k - 1], k--;
                    bestD[k] = d, bestA[k] = i, bestB[k] = j;
                }
            }
            for (int32_t k = 0; k < 3; k++) addPair(bestA[k], bestB[k]);
        }

        // Points along the openings of s towards t (directly, or into a
        // node-less sector next to t).
        for (int32_t w = sector[s].wallptr, we = w + sector[s].wallnum; w < we && np < 16; w++)
        {
            int32_t const ns = wall[w].nextsector;
            if (ns < 0)
                continue;
            bool opening = (ns == t);
            if (!opening && !g_nav.sectNumNodes[ns])
                for (int32_t v = sector[ns].wallptr, ve = v + sector[ns].wallnum; v < ve && !opening; v++)
                {
                    int32_t const vs = wall[v].nextsector;
                    opening          = (vs == t);
                    // Or through a second node-less strip (a door frame split in two).
                    if (!opening && vs >= 0 && vs != s && !g_nav.sectNumNodes[vs])
                        for (int32_t u = sector[vs].wallptr, ue = u + sector[vs].wallnum; u < ue && !opening; u++) opening = (wall[u].nextsector == t);
                }
            if (!opening)
                continue;
            auto const    w1 = &wall[w], w2 = &wall[w1->point2];
            int32_t const len = Nav_Dist2D(w2->x - w1->x, w2->y - w1->y);
            int32_t const cnt = clamp(len / 512, 1, 4);
            for (int32_t k = 0; k < cnt && np < 16; k++)
            {
                // Evenly spread, ends excluded: (k + 1/2) / cnt of the way.
                int32_t const px = w1->x + (int32_t)((int64_t)(w2->x - w1->x) * (2 * k + 1) / (2 * cnt));
                int32_t const py = w1->y + (int32_t)((int64_t)(w2->y - w1->y) * (2 * k + 1) / (2 * cnt));
                int32_t const i  = nearestTo(s, px, py, 512);
                int32_t const j  = nearestTo(t, px, py, 768);
                if (i >= 0 && j >= 0
                    && Nav_Dist2D(g_nav.nodes[i].pos.x - g_nav.nodes[j].pos.x, g_nav.nodes[i].pos.y - g_nav.nodes[j].pos.y) <= 1024)
                    addPair(i, j);
            }
        }

        // Both directions are tested: Nav_TryPair's copy of a flat link for the
        // way back does not hold for these pairs (a node pushed inside a step's
        // clip distance can be left but not entered).
        int32_t const before = navNumTemp;
        for (int32_t k = 0; k < np; k++)
        {
            NavMoveInfo_t info;
            Nav_TryLink(pairA[k], pairB[k], &info);
            Nav_TryLink(pairB[k], pairA[k], &info);
            bridged++;
        }
        if (navNumTemp > before)
            LOG_F(INFO, "BotNav: bridged sectors %d-%d (lift level %d) with %d links", s, t, level, navNumTemp - before);
    };

    // Each sector with nodes against its neighbours with nodes, directly or
    // through one or two node-less sectors (a narrow strip, a door frame). Candidate
    // pairs are collected, sorted and deduplicated first so each is tried once.
    int32_t   nc = 0, maxc = 1024;
    uint32_t *cand = (uint32_t *)Xmalloc(maxc * sizeof(uint32_t));
    auto addCand = [&](int32_t s, int32_t t)
    {
        if (nc >= maxc)
            maxc *= 2, cand = (uint32_t *)Xrealloc(cand, maxc * sizeof(uint32_t));
        cand[nc++] = ((uint32_t)s << 16) | (uint32_t)t;
    };
    for (int32_t s = 0; s < numsectors; s++)
    {
        if (!g_nav.sectNumNodes[s])
            continue;
        for (int32_t w = sector[s].wallptr, we = w + sector[s].wallnum; w < we; w++)
        {
            int32_t const m = wall[w].nextsector;
            if (m < 0)
                continue;
            if (g_nav.sectNumNodes[m])
            {
                if (m > s)
                    addCand(s, m);
                // A swing door's panel stands inside the room it shuts off:
                // what lies past the doorway is the room's neighbour, not the
                // panel's. Swung open, the way through is over where the panel
                // stood (E1L4 280: the one link through the doorway ended
                // beside the open panel).
                if (Nav_SectLotag(s) == ST_23_SWINGING_DOOR)
                    for (int32_t v = sector[m].wallptr, ve = v + sector[m].wallnum; v < ve; v++)
                    {
                        int32_t const t = wall[v].nextsector;
                        if (t < 0 || t == s)
                            continue;
                        if (g_nav.sectNumNodes[t])
                            addCand(min(s, t), max(s, t));
                        else
                            for (int32_t u = sector[t].wallptr, ue = u + sector[t].wallnum; u < ue; u++)
                            {
                                int32_t const t2 = wall[u].nextsector;
                                if (t2 >= 0 && t2 != s && t2 != m && g_nav.sectNumNodes[t2])
                                    addCand(min(s, t2), max(s, t2));
                            }
                    }
                continue;
            }
            for (int32_t v = sector[m].wallptr, ve = v + sector[m].wallnum; v < ve; v++)
            {
                int32_t const t = wall[v].nextsector;
                if (t > s && g_nav.sectNumNodes[t])
                    addCand(s, t);
                else if (t >= 0 && t != s && !g_nav.sectNumNodes[t])
                    for (int32_t u = sector[t].wallptr, ue = u + sector[t].wallnum; u < ue; u++)
                    {
                        int32_t const t2 = wall[u].nextsector;
                        if (t2 > s && g_nav.sectNumNodes[t2])
                            addCand(s, t2);
                    }
            }
        }
    }
    std::sort(cand, cand + nc);
    nc = (int32_t)(std::unique(cand, cand + nc) - cand);
    for (int32_t c = 0; c < nc; c++) bridge(cand[c] >> 16, cand[c] & 0xffff);
    Xfree(cand);
    Xfree(keys);
    if (bridged)
        LOG_F(INFO, "BotNav: %d node pairs tried across unlinked neighbouring sectors (lift level %d)", bridged, level);
}

// Strongly connected parts of the links made so far (navTemp), on foot (no
// jetpack flights). comp[] gets a part number per node; returns the count.
static int32_t Nav_TempComponents(int32_t *comp)
{
    int32_t const n = g_nav.numNodes;
    int32_t      *fstart = (int32_t *)Xcalloc(n + 1, sizeof(int32_t)), *rstart = (int32_t *)Xcalloc(n + 1, sizeof(int32_t));
    int32_t      *fto = (int32_t *)Xmalloc(max(navNumTemp, 1) * sizeof(int32_t)), *rfrom = (int32_t *)Xmalloc(max(navNumTemp, 1) * sizeof(int32_t));
    for (int32_t t = 0; t < navNumTemp; t++)
        if (navTemp[t].link.type != NL_JETPACK)
            fstart[navTemp[t].from + 1]++, rstart[navTemp[t].link.to + 1]++;
    for (int32_t i = 0; i < n; i++) fstart[i + 1] += fstart[i], rstart[i + 1] += rstart[i];
    int32_t *ff = (int32_t *)Xmalloc((n + 1) * sizeof(int32_t)), *rf = (int32_t *)Xmalloc((n + 1) * sizeof(int32_t));
    Bmemcpy(ff, fstart, (n + 1) * sizeof(int32_t));
    Bmemcpy(rf, rstart, (n + 1) * sizeof(int32_t));
    for (int32_t t = 0; t < navNumTemp; t++)
        if (navTemp[t].link.type != NL_JETPACK)
            fto[ff[navTemp[t].from]++] = navTemp[t].link.to, rfrom[rf[navTemp[t].link.to]++] = navTemp[t].from;
    Xfree(ff), Xfree(rf);

    int32_t *order = (int32_t *)Xmalloc(max(n, 1) * sizeof(int32_t)), *stack = (int32_t *)Xmalloc(max(n, 1) * sizeof(int32_t));
    int32_t *edge     = (int32_t *)Xmalloc(max(n, 1) * sizeof(int32_t));
    uint8_t *visited  = (uint8_t *)Xcalloc(max(n, 1), 1);
    int32_t  numOrder = 0;
    for (int32_t root = 0; root < n; root++)
    {
        if (visited[root])
            continue;
        int32_t sp = 0;
        stack[sp++] = root, visited[root] = 1, edge[root] = fstart[root];
        while (sp > 0)
        {
            int32_t const cur = stack[sp - 1];
            if (edge[cur] < fstart[cur + 1])
            {
                int32_t const to = fto[edge[cur]++];
                if (!visited[to])
                    visited[to] = 1, edge[to] = fstart[to], stack[sp++] = to;
            }
            else
                order[numOrder++] = cur, sp--;
        }
    }
    for (int32_t i = 0; i < n; i++) comp[i] = -1;
    int32_t numComps = 0;
    for (int32_t k = numOrder - 1; k >= 0; k--)
    {
        int32_t const root = order[k];
        if (comp[root] >= 0)
            continue;
        int32_t sp = 0;
        stack[sp++] = root, comp[root] = numComps;
        while (sp > 0)
        {
            int32_t const cur = stack[--sp];
            for (int32_t e = rstart[cur]; e < rstart[cur + 1]; e++)
                if (comp[rfrom[e]] < 0)
                    comp[rfrom[e]] = numComps, stack[sp++] = rfrom[e];
        }
        numComps++;
    }
    Xfree(order), Xfree(stack), Xfree(edge), Xfree(visited), Xfree(fstart), Xfree(rstart), Xfree(fto), Xfree(rfrom);
    return numComps;
}

// Join graph parts the earlier passes left apart: after all links are made,
// for every border between two different parts (neighbouring sectors, or
// sectors on either side of a node-less one), test the closest node pair in
// both directions with the normal link test, up to 8 pairs per pair of parts,
// closest first. Twice, as new links merge parts. Lifts at rest only.
static void Nav_JoinComponents(void)
{
    int32_t const n = g_nav.numNodes;
    if (n <= 0)
        return;
    int32_t *comp  = (int32_t *)Xmalloc(n * sizeof(int32_t));
    int32_t  tried = 0, made = 0;
    // Node pairs tested in round 1: round 2 runs in the same world, so a
    // pair that came up again would give the same links again (a warp link
    // goes to another node than the pair's, so the link check misses it).
    uint64_t *done    = NULL;
    int32_t   numDone = 0;
    struct Cand
    {
        uint64_t key;  // Pair of parts.
        int32_t  d, i, j;
    };
    for (int32_t round = 0; round < 2; round++)
    {
        Nav_TempComponents(comp);
        // Links that exist already (a one-way drop leaves its two ends in
        // different parts): never emit them twice.
        uint64_t *have = (uint64_t *)Xmalloc(max(navNumTemp, 1) * sizeof(uint64_t));
        for (int32_t t = 0; t < navNumTemp; t++) have[t] = ((uint64_t)(uint32_t)navTemp[t].from << 32) | (uint32_t)navTemp[t].link.to;
        std::sort(have, have + navNumTemp);
        int32_t const numHave = navNumTemp;
        auto const    exists  = [have, numHave](int32_t from, int32_t to) {
            return std::binary_search(have, have + numHave, ((uint64_t)(uint32_t)from << 32) | (uint32_t)to);
        };
        int32_t numCand = 0, maxCand = 4096;
        Cand   *cand    = (Cand *)Xmalloc(maxCand * sizeof(Cand));
        for (int32_t s = 0; s < numsectors; s++)
        {
            if (!g_nav.sectNumNodes[s])
                continue;
            for (int32_t w = sector[s].wallptr, we = w + sector[s].wallnum; w < we; w++)
            {
                int32_t const m = wall[w].nextsector;
                if (m < 0)
                    continue;
                int32_t targets[48], nt = 0, stones = 0;
                if (g_nav.sectNumNodes[m])
                    targets[nt++] = m;
                // Also across a sector with hardly a node in it: a ledge too
                // narrow to stand on but at its tip (E2L1's start corridor
                // 18/19 ends at a warp pit, 169, behind the slivers 166 and
                // 170 with one node each, 500 units along the pit's rim; the
                // way out is to step off the corridor's end).
                if (g_nav.sectNumNodes[m] <= 2)
                    for (int32_t v = sector[m].wallptr, ve = v + sector[m].wallnum; v < ve && nt < 16; v++)
                        if (wall[v].nextsector >= 0 && wall[v].nextsector != s && g_nav.sectNumNodes[wall[v].nextsector])
                            targets[nt++] = wall[v].nextsector;
                // And from a stepping stone across the floor it stands in to
                // another raised floor around that one (E1L5's pit 227: the
                // platform 34 in it is 64 units high, the ledge 38 on its rim
                // 96, and a running jump from the one lands on the other 800
                // units away; nothing else leads out of the pit, where a bot
                // spent most of every match). These get their own count per
                // pair of parts, after the neighbours'.
                stones = nt;
                if (sector[s].floorz < sector[m].floorz - PLAYER_STEP_HEIGHT)
                    for (int32_t v = sector[m].wallptr, ve = v + sector[m].wallnum; v < ve && nt < 48; v++)
                    {
                        int32_t const u = wall[v].nextsector;
                        if (u < 0 || u == s || !g_nav.sectNumNodes[u] || sector[u].floorz >= sector[m].floorz - PLAYER_STEP_HEIGHT)
                            continue;
                        // Not a sector this one borders or reaches across a
                        // sliver: that pair is a candidate already, and the
                        // same two nodes would be linked twice.
                        bool have = false;
                        for (int32_t q = 0; q < stones && !have; q++) have = targets[q] == u;
                        for (int32_t q = sector[s].wallptr, qe = q + sector[s].wallnum; q < qe && !have; q++) have = wall[q].nextsector == u;
                        if (!have)
                            targets[nt++] = u;
                    }
                for (int32_t k = 0; k < nt; k++)
                {
                    int32_t const t = targets[k];
                    if (t <= s)
                        continue;  // Each sector pair once (both directions are tested).
                    int32_t bi = -1, bj = -1, bd = 1025;
                    for (int32_t i = g_nav.sectFirstNode[s], ie = i + g_nav.sectNumNodes[s]; i < ie; i++)
                    {
                        // Deadly warp spots take no links (Nav_BuildTransportLinks).
                        if (g_nav.nodes[i].flags & (NNF_LIFTALT | NNF_DEADLY))
                            continue;
                        for (int32_t j = g_nav.sectFirstNode[t], je = j + g_nav.sectNumNodes[t]; j < je; j++)
                        {
                            if (comp[j] == comp[i] || (g_nav.nodes[j].flags & (NNF_LIFTALT | NNF_DEADLY)))
                                continue;
                            int32_t const d = Nav_Dist2D(g_nav.nodes[i].pos.x - g_nav.nodes[j].pos.x, g_nav.nodes[i].pos.y - g_nav.nodes[j].pos.y);
                            if (d < bd)
                                bd = d, bi = i, bj = j;
                        }
                    }
                    if (bi < 0)
                        continue;
                    if (numCand >= maxCand)
                        maxCand *= 2, cand = (Cand *)Xrealloc(cand, maxCand * sizeof(Cand));
                    uint64_t const a = (uint64_t)min(comp[bi], comp[bj]), b = (uint64_t)max(comp[bi], comp[bj]);
                    cand[numCand++] = { (a << 32) | b | (k >= stones ? (uint64_t)1 << 63 : 0), bd, bi, bj };
                }
            }
        }
        // Per pair of parts, the 8 closest (full key order: deterministic).
        std::sort(cand, cand + numCand, [](Cand const &x, Cand const &y) {
            return x.key != y.key ? x.key < y.key : x.d != y.d ? x.d < y.d : x.i != y.i ? x.i < y.i : x.j < y.j;
        });
        // The same node pair can come from several walls: keep it once.
        int32_t uniq = 0;
        for (int32_t c = 0; c < numCand; c++)
        {
            bool dup = false;
            for (int32_t q = uniq - 1; q >= 0 && cand[q].key == cand[c].key && !dup; q--) dup = (cand[q].i == cand[c].i && cand[q].j == cand[c].j);
            if (!dup)
                cand[uniq++] = cand[c];
        }
        numCand = uniq;
        if (round == 0)
            done = (uint64_t *)Xmalloc(max(numCand, 1) * sizeof(uint64_t));
        int32_t const before = navNumTemp;
        for (int32_t c = 0, run = 0; c < numCand; c++)
        {
            run = (c > 0 && cand[c].key == cand[c - 1].key) ? run + 1 : 0;
            if (run >= 8)
                continue;
            uint64_t const pairKey = ((uint64_t)(uint32_t)cand[c].i << 32) | (uint32_t)cand[c].j;
            if (round > 0 && std::binary_search(done, done + numDone, pairKey))
                continue;
            NavMoveInfo_t info;
            navJumpAnyHeight = true;
            navJumpStone     = (cand[c].key >> 63) != 0;
            if (!exists(cand[c].i, cand[c].j))
                Nav_TryLink(cand[c].i, cand[c].j, &info);
            if (!exists(cand[c].j, cand[c].i))
                Nav_TryLink(cand[c].j, cand[c].i, &info);
            navJumpAnyHeight = navJumpStone = false;
            tried++;
            if (round == 0)
                done[numDone++] = pairKey;
        }
        if (round == 0)
            std::sort(done, done + numDone);
        made += navNumTemp - before;
        Xfree(cand);
        Xfree(have);
        if (navNumTemp == before)
            break;
    }
    Xfree(comp);
    DO_FREE_AND_NULL(done);
    LOG_F(INFO, "BotNav: joining parts: %d border pairs tried, %d links made", tried, made);
}

static void Nav_BuildLinks(void)
{
    int32_t const rPortal2 = NAV_PORTAL_LINK_RADIUS * NAV_PORTAL_LINK_RADIUS;
    int32_t       neighbours[512];

    int32_t maxSpacing = NAV_GRID;
    for (int32_t i = 0; i < g_nav.numNodes; i++) maxSpacing = max<int32_t>(maxSpacing, g_nav.nodes[i].spacing);
    int32_t const queryRadius = max(NAV_PORTAL_LINK_RADIUS, (maxSpacing * 8) / 5);

    navNumTemp = 0;

    auto liftLevel = [](NavNode_t const *n) -> int32_t
    {
        if (!BotNav_IsLift(n->sect))
            return -1;
        return (n->flags & NNF_LIFTALT) ? 1 : 0;
    };

    for (navLiftPass = 0; navLiftPass < 2; navLiftPass++)
    {
        if (navLiftPass == 1)
        {
            if (g_nav.numLifts == 0)
                break;
            Nav_SetAllLifts(1);
        }

        for (int32_t ai = 0; ai < g_nav.numNodes; ai++)
        {
            auto const a     = &g_nav.nodes[ai];
            int32_t    count = 0;

            int32_t const la = liftLevel(a);
            if (la >= 0 && la != navLiftPass)
                continue;

            Nav_HashQuery(a->pos.x, a->pos.y, queryRadius,
                          [&](int32_t bi)
                          {
                              if (bi <= ai || count >= (int32_t)ARRAY_SIZE(neighbours))
                                  return;
                              auto const    b  = &g_nav.nodes[bi];
                              int32_t const lb = liftLevel(b);
                              // Pass 0 links everything with lifts at rest; pass 1 only adds
                              // links touching a lift at its activated height.
                              if ((lb >= 0 && lb != navLiftPass) || (navLiftPass == 1 && la < 1 && lb < 1))
                                  return;
                              int32_t const dx = b->pos.x - a->pos.x, dy = b->pos.y - a->pos.y;
                              // Grid neighbours (including diagonals) at the coarser spacing of the two.
                              int32_t const r   = (max(a->spacing, b->spacing) * 8) / 5;
                              int32_t const lim = max(r * r, ((a->flags | b->flags) & NNF_PORTAL) ? rPortal2 : 0);
                              if (dx * dx + dy * dy <= lim)
                                  neighbours[count++] = bi;
                          });

            for (int32_t k = 0; k < count; k++) Nav_TryPair(ai, neighbours[k]);
        }
    }

    if (g_nav.numLifts)
        Nav_SetAllLifts(0);
    navLiftPass = 0;

    Nav_BridgeGaps(0);
    if (g_nav.numLifts)
    {
        Nav_SetAllLifts(1);
        navLiftPass = 1;
        Nav_BridgeGaps(1);
        Nav_SetAllLifts(0);
        navLiftPass = 0;
    }

    // Ride links: each activated-height node pairs with the resting node below/above it.
    for (int32_t xi = 0; xi < g_nav.numNodes; xi++)
    {
        auto const x = &g_nav.nodes[xi];
        if (!(x->flags & NNF_LIFTALT))
            continue;

        int32_t best = -1, bestD = 97;
        for (int32_t yi = g_nav.sectFirstNode[x->sect], ye = yi + g_nav.sectNumNodes[x->sect]; yi < ye; yi++)
        {
            auto const y = &g_nav.nodes[yi];
            if (y->flags & NNF_LIFTALT)
                continue;
            int32_t const d = Nav_Dist2D(y->pos.x - x->pos.x, y->pos.y - x->pos.y);
            if (d < bestD)
                bestD = d, best = yi;
        }
        if (best < 0)
            continue;

        // Lifts move extra * TICSPERFRAME a tick (G_DoSectorAnimations). The
        // cost is one ride plus, on average, half a ride waiting for the lift
        // to come back for us, plus stepping on and pressing Use.
        int32_t const s     = x->sect;
        int32_t const speed = max<int32_t>(sector[s].extra, 64) * TICSPERFRAME;
        int32_t const move  = klabs(g_nav.liftZ[1][s] - g_nav.liftZ[0][s]) / speed;
        int32_t const cost  = ((move * 3) / 2 + 20) * NAV_COST_SCALE;

        NavMoveInfo_t info;
        Bmemset(&info, 0, sizeof(info));
        info.doorSect  = -1;
        info.breakSect = -1;
        info.liftSect  = s;

        navCurFrom = best;
        Nav_EmitLink(xi, NL_RIDE, cost, &info, 0);  // Ride up/down: lift starts at rest.
        navLiftPass = 1;
        navCurFrom  = xi;
        Nav_EmitLink(best, NL_RIDE, cost, &info, 0);  // Ride back: lift starts activated.
        navLiftPass = 0;
    }

    Nav_BuildTransportLinks();
    Nav_BuildJetpackLinks();
    Nav_JoinComponents();

    // Group by source node (stable counting sort keeps the order deterministic).
    g_nav.numLinks = g_nav.maxLinks = navNumTemp;
    g_nav.links                     = (NavLink_t *)Xmalloc(max(navNumTemp, 1) * sizeof(NavLink_t));

    for (int32_t i = 0; i < g_nav.numNodes; i++) g_nav.nodes[i].numLinks = 0;
    for (int32_t t = 0; t < navNumTemp; t++) g_nav.nodes[navTemp[t].from].numLinks++;

    int32_t offset = 0;
    for (int32_t i = 0; i < g_nav.numNodes; i++)
    {
        g_nav.nodes[i].firstLink = offset;
        offset += g_nav.nodes[i].numLinks;
        g_nav.nodes[i].numLinks = 0;
    }
    for (int32_t t = 0; t < navNumTemp; t++)
    {
        auto n                                    = &g_nav.nodes[navTemp[t].from];
        g_nav.links[n->firstLink + n->numLinks++] = navTemp[t].link;
    }

    DO_FREE_AND_NULL(navTemp);
    navNumTemp = navMaxTemp = 0;
}

// ---- Reachability ---------------------------------------------------------

// Strongly connected components (Kosaraju, iterative). The "main" component
// is the one containing the most player spawn points: anything outside it
// cannot be reached and left again on foot.
static void Nav_ComputeComponents(void)
{
    int32_t const n = g_nav.numNodes;
    if (n == 0)
        return;

    // Reverse adjacency (CSR).
    int32_t *revStart = (int32_t *)Xcalloc(n + 1, sizeof(int32_t));
    int32_t *revList  = (int32_t *)Xmalloc(max(g_nav.numLinks, 1) * sizeof(int32_t));
    int32_t *fill     = (int32_t *)Xmalloc(n * sizeof(int32_t));

    for (int32_t l = 0; l < g_nav.numLinks; l++) revStart[g_nav.links[l].to + 1]++;
    for (int32_t i = 0; i < n; i++) revStart[i + 1] += revStart[i];
    Bmemcpy(fill, revStart, n * sizeof(int32_t));
    for (int32_t i = 0; i < n; i++)
    {
        auto const node = &g_nav.nodes[i];
        for (int32_t l = node->firstLink, le = l + node->numLinks; l < le; l++) revList[fill[g_nav.links[l].to]++] = i;
    }

    // Pass 1: iterative DFS post-order on the forward graph.
    int32_t *order    = (int32_t *)Xmalloc(n * sizeof(int32_t));
    int32_t *stack    = (int32_t *)Xmalloc(n * sizeof(int32_t));
    int32_t *edgeIdx  = (int32_t *)Xmalloc(n * sizeof(int32_t));
    uint8_t *visited  = (uint8_t *)Xcalloc(n, 1);
    int32_t  numOrder = 0;

    for (int32_t root = 0; root < n; root++)
    {
        if (visited[root])
            continue;

        int32_t sp    = 0;
        stack[sp++]   = root;
        visited[root] = 1;
        edgeIdx[root] = 0;

        while (sp > 0)
        {
            int32_t const cur  = stack[sp - 1];
            auto const    node = &g_nav.nodes[cur];

            if (edgeIdx[cur] < node->numLinks)
            {
                int32_t const to = g_nav.links[node->firstLink + edgeIdx[cur]++].to;
                if (!visited[to])
                {
                    visited[to] = 1;
                    edgeIdx[to] = 0;
                    stack[sp++] = to;
                }
            }
            else
            {
                order[numOrder++] = cur;
                sp--;
            }
        }
    }

    // Pass 2: flood the reverse graph in reverse post-order.
    int32_t numComps = 0;
    for (int32_t i = 0; i < n; i++) g_nav.nodes[i].component = -1;

    for (int32_t k = n - 1; k >= 0; k--)
    {
        int32_t const root = order[k];
        if (g_nav.nodes[root].component >= 0)
            continue;

        int32_t sp                  = 0;
        stack[sp++]                 = root;
        g_nav.nodes[root].component = numComps;

        while (sp > 0)
        {
            int32_t const cur = stack[--sp];
            for (int32_t e = revStart[cur]; e < revStart[cur + 1]; e++)
            {
                int32_t const from = revList[e];
                if (g_nav.nodes[from].component < 0)
                {
                    g_nav.nodes[from].component = numComps;
                    stack[sp++]                 = from;
                }
            }
        }
        numComps++;
    }

    for (int32_t i = 0; i < n; i++)
        if (g_nav.nodes[i].numLinks == 0 && revStart[i + 1] == revStart[i])
            g_nav.nodes[i].flags |= NNF_ORPHAN;

    // Pick the component with the most spawn points (ties: the bigger one).
    int32_t *compSize   = (int32_t *)Xcalloc(numComps, sizeof(int32_t));
    int32_t *compSpawns = (int32_t *)Xcalloc(numComps, sizeof(int32_t));

    for (int32_t i = 0; i < n; i++) compSize[g_nav.nodes[i].component]++;

    g_nav.built = 1;  // NearestNode needs this.
    for (int32_t i = 0; i < g_numPlayerSprites; i++)
    {
        vec3_t        pos  = g_playerSpawnPoints[i].pos;
        int32_t const node = BotNav_NearestNode(&pos, g_playerSpawnPoints[i].sectnum, 512);
        if (node >= 0)
            compSpawns[g_nav.nodes[node].component]++;
    }

    int32_t best = 0;
    for (int32_t c = 1; c < numComps; c++)
        if (compSpawns[c] > compSpawns[best] || (compSpawns[c] == compSpawns[best] && compSize[c] > compSize[best]))
            best = c;

    g_nav.mainComponent     = best;
    g_nav.mainComponentSize = compSize[best];

    Xfree(compSpawns);
    Xfree(compSize);
    Xfree(visited);
    Xfree(edgeIdx);
    Xfree(stack);
    Xfree(order);
    Xfree(fill);
    Xfree(revList);
    Xfree(revStart);
}

int32_t BotNav_NearestNode(vec3_t const *pos, int16_t sect, int32_t maxDist)
{
    return BotNav_NearestNodeEx(pos, sect, maxDist, false);
}

int32_t BotNav_NearestNodeEx(vec3_t const *pos, int16_t sect, int32_t maxDist, bool standing, uint16_t excludeFlags)
{
    int32_t best = -1;
    return BotNav_NearestNodesEx(pos, sect, maxDist, standing, excludeFlags, &best, 1) ? best : -1;
}

// The node from which a player gets an item lying at pos, or -1. Items are
// taken within RETRIEVEDISTANCE (844, USER.CON) in A_FindPlayer's measure,
// |dx| + |dy| + |eye z - item z + 28 units| / 16, so one more than about 55
// units over a standing player's floor is out of reach (E4L6: RPG ammo on a
// shelf 132 units over sector 39, which bots stood under for minutes). The
// approach walks onto the item's spot, so only the height counts here, with
// some room left for the last few steps. (A node at the item's height ranks
// before one far below it, so the nearest node is the one to test.)
#define NAV_RETRIEVE_DIST 844

int32_t BotNav_ItemNode(vec3_t const *pos, int16_t sect)
{
    int32_t const node = BotNav_NearestNode(pos, sect, 384);
    if (node < 0)
        return -1;
    auto const n = &g_nav.nodes[node];
    if ((n->flags & NNF_UNDERWATER) || (klabs(n->pos.z - NAV_EYE_STAND - pos->z + (28 << 8)) >> 4) < NAV_RETRIEVE_DIST - 128)
        return node;
    return -1;
}

// Where an item lies in the graph's world: the build stands SE31/SE32 rooms at
// their final heights (one-shot rooms) or open (two-state doors), and an SE31
// carries the sprites in its sector with its floor (HandleSE31). E2L3 71,
// E1L5 112 and 114, E2L10 7 and 10: ammo on floors that move 48 to 570 units
// when a masterswitch or touchplate fires. For the reach count and the dump
// only; at run time a bot sees the item where it is.
static vec3_t Nav_ItemArrivedPos(spritetype const *spr)
{
    vec3_t        pos = spr->xyz;
    int16_t const s   = spr->sectnum;
    auto const    sec = &sector[s];
    if (BotNav_IsOneShot(s))
        pos.z += g_nav.sectOneShotZ[s * 2] - sec->floorz;
    else if (BotNav_IsSEDoor(s) && sec->floorz - sec->ceilingz < NAV_HEADROOM_STAND + (8 << 8))
    {
        // Shut: built open, as Nav_OpenDoors opens it.
        int32_t curF, curC, togF, togC;
        if (Nav_MoverStates(s, &curF, &curC, &togF, &togC) && togF - togC > curF - curC)
            pos.z += togF - sec->floorz;
    }
    return pos;
}

int32_t BotNav_NearestNodesEx(vec3_t const *pos, int16_t sect, int32_t maxDist, bool standing, uint16_t excludeFlags, int32_t *out, int32_t k)
{
    if (!g_nav.built || (unsigned)sect >= (unsigned)numsectors || k <= 0)
        return 0;

    int32_t score[16], count = 0;
    k = min(k, 16);

    auto consider = [&](int16_t s)
    {
        for (int32_t i = g_nav.sectFirstNode[s], ie = i + g_nav.sectNumNodes[s]; i < ie; i++)
        {
            auto const n = &g_nav.nodes[i];
            if ((n->flags & NNF_ORPHAN) || (n->flags & excludeFlags))
                continue;

            int32_t const d = Nav_Dist2D(n->pos.x - pos->x, n->pos.y - pos->y);
            if (d > maxDist)
                continue;
            if (g_nav.numFrames && g_nav.sectFrame[s] < 0 && BotNav_TrainBlocks(-1, i))
                continue;  // In the clip band of a train that stands there.

            int32_t sc;
            if (standing)
            {
                // pos is the feet of someone standing there: nodes more than
                // a step above or a short drop below are bad places to start.
                int32_t const up = pos->z - n->pos.z, down = n->pos.z - pos->z;
                sc = d + (klabs(up) >> 4) + ((s != sect) ? 64 : 0);
                if (up > (24 << 8) || down > (48 << 8))
                    sc += 4096;
            }
            else
            {
                // pos may be an eye position: anything from the floor up to 64<<8 above it is "on" it.
                int32_t const dz = (pos->z > n->pos.z) ? (pos->z - n->pos.z) : max(0, (n->pos.z - pos->z) - (64 << 8));
                sc               = d + (dz >> 4) + ((s != sect) ? 64 : 0);
            }

            // Insert into the sorted top-k (ties keep the lower index first).
            int32_t j = count;
            while (j > 0 && sc < score[j - 1])
                j--;
            if (j >= k)
                continue;
            bool dup = false;
            for (int32_t m = 0; m < count && !dup; m++) dup = (out[m] == i);
            if (dup)
                continue;
            for (int32_t m = min(count, k - 1); m > j; m--) out[m] = out[m - 1], score[m] = score[m - 1];
            out[j] = i, score[j] = sc;
            count  = min(count + 1, k);
        }
    };

    // A neighbouring breakable wall that is still sealed has no room inside:
    // its nodes are below or behind the wall, never where anyone stands
    // (E3L6 sector 80, a pit sealed under the track).
    consider(sect);
    for (int32_t w = sector[sect].wallptr, we = w + sector[sect].wallnum; w < we; w++)
        if (wall[w].nextsector >= 0 && !BotNav_BreakShut(wall[w].nextsector))
            consider(wall[w].nextsector);

    return count;
}

static void Nav_ComputeReachStats(void)
{
    g_nav.numSpawns = g_nav.numSpawnsReachable = 0;
    g_nav.numItems = g_nav.numItemsReachable = 0;

    // Forward reachability from every spawn point: in deathmatch you respawn,
    // so an item behind a one-way drop still counts as reachable.
    uint8_t *reach = (uint8_t *)Xcalloc(max(g_nav.numNodes, 1), 1);
    int32_t *queue = (int32_t *)Xmalloc(max(g_nav.numNodes, 1) * sizeof(int32_t));
    int32_t  head = 0, tail = 0;

    for (int32_t i = 0; i < g_numPlayerSprites; i++)
    {
        vec3_t        pos  = g_playerSpawnPoints[i].pos;
        int32_t const node = BotNav_NearestNode(&pos, g_playerSpawnPoints[i].sectnum, 512);
        if (node >= 0 && !reach[node])
            reach[node] = 1, queue[tail++] = node;
    }
    while (head < tail)
    {
        auto const n = &g_nav.nodes[queue[head++]];
        for (int32_t l = n->firstLink, le = l + n->numLinks; l < le; l++)
        {
            auto const link = &g_nav.links[l];
            // Reachable on foot: jetpack flights are reported separately.
            bool const passable = link->type != NL_JETPACK && (!(link->flags & NLF_LOCKED) || BotNav_UnlockSwitch(link->sect) >= 0);
            if (passable && !reach[link->to])
                reach[link->to] = 1, queue[tail++] = link->to;
        }
    }

    for (int32_t i = 0; i < g_numPlayerSprites; i++)
    {
        auto const    sp   = &g_playerSpawnPoints[i];
        vec3_t        pos  = sp->pos;
        int32_t const node = BotNav_NearestNode(&pos, sp->sectnum, 512);
        g_nav.numSpawns++;
        if (node >= 0)
        {
            g_nav.nodes[node].flags |= NNF_SPAWN;
            if (g_nav.nodes[node].component == g_nav.mainComponent)
                g_nav.numSpawnsReachable++;
        }
    }

    for (int32_t s = 0; s < MAXSPRITES; s++)
    {
        auto const spr = &sprite[s];
        if (spr->statnum == MAXSTATUS || (spr->statnum != STAT_ACTOR && spr->statnum != STAT_ZOMBIEACTOR))
            continue;
        if (!BotNav_IsPickup(spr->picnum) || spr->sectnum < 0)
            continue;

        g_nav.numItems++;
        vec3_t        pos  = Nav_ItemArrivedPos(spr);
        int32_t const node = BotNav_ItemNode(&pos, spr->sectnum);
        if (node >= 0 && reach[node])
            g_nav.numItemsReachable++;
        else if (bot_debug)
            OSD_Printf("nav: unreachable item %d (pic %d) at %d,%d,%d sect %d\n", s, (int)spr->picnum, (int)spr->x, (int)spr->y, (int)spr->z, (int)spr->sectnum);
    }

    Xfree(queue);
    Xfree(reach);
}

// ---- Puzzles: switches, locks, keys ------------------------------------------
// A locked sector (lotag & 16384) holds an ACTIVATORLOCKED sprite with lotag L;
// any switch with lotag L toggles the lock (G_OperateActivators). Access
// switches additionally need a keycard (ud.got_access, shared by everyone).

// The closest switch with this lotag to (x, y), in index order on ties. With
// allowKey, access switches count too: the follower fetches the card first,
// and in dukematch everyone has every card from the start. A dial that fires
// the lotag at one of its positions only if no plain switch has it: a dial
// fires three other lotags on the way round.
static int32_t Nav_ClosestSwitch(int32_t lotag, int32_t x, int32_t y, bool allowKey)
{
    int32_t best = -1, bestD = INT32_MAX;
    for (int32_t dial = 0; dial < 2 && best < 0; dial++)
        for (int32_t i = 0; i < g_nav.numSwitches; i++)
        {
            auto const sw = &g_nav.switches[i];
            if (sw->dial != dial || !BotNav_SwitchFires(sw, lotag) || (sw->keyBit && !allowKey))
                continue;
            int32_t const d = Nav_Dist2D(sw->pos.x - x, sw->pos.y - y);
            if (d < bestD)
                bestD = d, best = i;
        }
    return best;
}

static bool Nav_IsSwitchPic(int picnum)
{
    for (int k = 0; k < 2; k++)
    {
        switch (tileGetMapping(picnum - k))
        {
            case DIPSWITCH__:
            case DIPSWITCH2__:
            case DIPSWITCH3__:
            case TECHSWITCH__:
            case ALIENSWITCH__:
            case ACCESSSWITCH__:
            case ACCESSSWITCH2__:
            case SLOTDOOR__:
            case LIGHTSWITCH__:
            case LIGHTSWITCH2__:
            case SPACELIGHTSWITCH__:
            case SPACEDOORSWITCH__:
            case FRANKENSTINESWITCH__:
            case POWERSWITCH1__:
            case POWERSWITCH2__:
            case LOCKSWITCH1__:
            case HANDSWITCH__:
            case PULLSWITCH__: return true;
        }
    }
    int const mapped = tileGetMapping(picnum);
    return mapped >= MULTISWITCH__ && mapped <= MULTISWITCH__ + 3;
}

static uint8_t Nav_KeyBitForPal(int pal)
{
    switch (pal)
    {
        case 0: return 1;
        case 21: return 2;
        case 23: return 4;
    }
    return 0;
}

// Can Use find sprite switch spriteNum from the floor at fz? 0: no (over a
// standing eye, or under the floor), 1: standing, 2: only crouching. As
// Path_SwitchUseReach.
static int32_t Nav_SpriteUseReach(int32_t spriteNum, int32_t fz)
{
    int32_t       height = 0;
    int32_t const bottom = sprite[spriteNum].z + spriteheightofs(spriteNum, &height, 1);
    int32_t const top    = bottom - height;
    // A crouched player's lowest probe runs 2 units over the floor: a top
    // less than a unit over that is in the floor (E4L1's dip switch 155 for the
    // force fields 228 and 230 ends level with the pad it is buried in, and a
    // probe that touched its top edge from one node made it "pressable").
    if (bottom < fz - NAV_EYE_STAND || top > fz - (3 << 8))
        return 0;
    return top <= fz - NAV_EYE_STAND + (16 << 8) ? 1 : 2;
}

// Dip and hand switches also flip when a bullet hits them (P_PostFireHitscan:
// CheckShootSwitchTile), a sprite one only if bullets hit it at all: a
// blocking sprite, which A_Spawn gives CSTAT_SPRITE_BLOCK_HITSCAN. Wall
// switches are left to Use (the bot aims only at sprites).
static bool Nav_ShootableSwitch(NavSwitch_t const *sw)
{
    if (sw->spriteNum < 0)
        return false;
    auto const    spr  = &sprite[sw->spriteNum];
    int32_t const t    = spr->picnum;
    bool const    tile = t == DIPSWITCH || t == DIPSWITCH + 1 || t == DIPSWITCH2 || t == DIPSWITCH2 + 1 || t == DIPSWITCH3 || t == DIPSWITCH3 + 1 || t == HANDSWITCH
                      || t == HANDSWITCH + 1;
    return tile && (spr->cstat & CSTAT_SPRITE_BLOCK_HITSCAN);
}

// Use from (x, y), the eye at eyeZ, facing ang: P_CheckSectors' probes (the
// eye, then 8 and 16 units lower) stop at the first height that finds
// anything. Is that the switch? A tagged sprite on the way takes the press:
// E2L2's activator 522 stands in the slot in front of dip switch 290.
static bool Nav_UseFinds(NavSwitch_t const *sw, int32_t x, int32_t y, int32_t eyeZ, int16_t sect, int16_t ang)
{
    for (int32_t dz = 0; dz <= (16 << 8); dz += (8 << 8))
    {
        int16_t ts = -1, tw = -1, tsp = -1;
        int32_t td = 0;
        neartag(x, y, eyeZ + dz, sect, ang, &ts, &tw, &tsp, &td, 1280, 1, NULL);
        if (ts >= 0 || tw >= 0 || tsp >= 0)
        {
            if (tsp >= 0 || tw >= 0 || sector[sect].lotag != ST_2_UNDERWATER)
                return sw->spriteNum >= 0 ? tsp == sw->spriteNum : (tw == sw->wallNum && tsp < 0);
            break;
        }
    }
    // Under water, with no sprite or wall found, Use takes the sprite a level
    // hitscan from the player meets within 1280 (P_CheckSectors,
    // A_CheckHitSprite: a unit over the eye). Every underwater sector is
    // tagged, so neartag stops at the first sector edge: this is how a
    // switch in a niche under water is pressed at all (E1L4's hatch switches).
    if (sw->spriteNum >= 0 && sector[sect].lotag == ST_2_UNDERWATER)
    {
        vec3_t const from = { x, y, eyeZ - (1 << 8) };
        hitdata_t    hit  = {};
        hitscan(&from, sect, sintable[(ang + 512) & 2047], sintable[ang & 2047], 0, &hit, CLIPMASK1);
        return hit.sprite == sw->spriteNum && Nav_Dist2D(hit.x - x, hit.y - y) <= 1280;
    }
    return false;
}

// As Nav_UseFinds, from node n and from points 32 units around it: a bot
// presses from wherever within reach of the node it stopped, and from a few
// rooms away a small step turns the probe onto a sprite beside the switch.
static bool Nav_UseFindsAround(NavSwitch_t const *sw, NavNode_t const *n, int32_t eyeHeight)
{
    static int8_t const off[5][2] = { { 0, 0 }, { 32, 0 }, { -32, 0 }, { 0, 32 }, { 0, -32 } };
    for (auto const &o : off)
    {
        int32_t const x = n->pos.x + o[0], y = n->pos.y + o[1];
        int16_t       sect = n->sect;
        updatesector(x, y, &sect);
        if (sect < 0)
            continue;
        if (!Nav_UseFinds(sw, x, y, getflorzofslope(sect, x, y) - eyeHeight, sect, getangle(sw->pos.x - x, sw->pos.y - y)))
            return false;
    }
    return true;
}

// Would a bullet from (x, y, eyeZ) at the middle of sprite switch sw hit it?
static bool Nav_ShotHits(NavSwitch_t const *sw, int32_t x, int32_t y, int32_t eyeZ, int16_t sect)
{
    auto const    spr = &sprite[sw->spriteNum];
    int32_t const tz  = spr->z - ((tilesiz[spr->picnum].y * spr->yrepeat) << 1);
    int32_t const dx = spr->x - x, dy = spr->y - y;
    int32_t const d    = max(Nav_Dist2D(dx, dy), 1);
    vec3_t const  from = { x, y, eyeZ };
    hitdata_t     hit  = {};
    // No steeper than a player can look (horiz 100 +- 199, 2000 a step; a
    // margin off that).
    int64_t const vz = (int64_t)(tz - eyeZ) * 16384 / d;
    if (vz < -NAV_SHOT_MAX_VZ || vz > NAV_SHOT_MAX_VZ)
        return false;
    hitscan(&from, sect, dx * 16384 / d, dy * 16384 / d, (int32_t)vz, &hit, CLIPMASK1);
    return hit.sprite == sw->spriteNum;
}

// A switch in a slot with no node in its sector or the next (E2L2 sprite
// 290, at the back of a 12-unit slot three sectors deep, 32 units over the
// room's floor; E2L11's dipswitches 34, 39, 44 and 62). Use's probe is a
// level line that runs on through open sector edges (neartag), so stand in a
// room nearby from which one of Use's three probe heights meets the switch
// in sight. The closest such node, upright if one will do. The probe must
// find the switch and nothing in front of it; where it cannot, a switch that
// a bullet flips may be shot from there instead (*shoot).
static int32_t Nav_SwitchStandFar(NavSwitch_t const *sw, int16_t sect, bool *shoot)
{
    int16_t list[64];
    uint8_t depth[64];
    int32_t num = 1;
    list[0] = sect, depth[0] = 0;
    for (int32_t h = 0; h < num; h++)
    {
        if (depth[h] >= 4)
            continue;
        for (int32_t w = sector[list[h]].wallptr, we = w + sector[list[h]].wallnum; w < we && num < 64; w++)
        {
            int16_t const ns   = wall[w].nextsector;
            bool          seen = (ns < 0);
            for (int32_t m = 0; m < num && !seen; m++) seen = (list[m] == ns);
            if (!seen)
                list[num] = ns, depth[num] = depth[h] + 1, num++;
        }
    }

    // What the probe aims at: a wall switch from just in front of it, at the
    // probe's height (neartag meets a wall at any height); a sprite at the
    // first probe height inside it.
    vec2_t target = { sw->pos.x, sw->pos.y };
    if (sw->wallNum >= 0)
    {
        auto const    w = &wall[sw->wallNum], w2 = &wall[w->point2];
        int32_t const dx = w2->x - w->x, dy = w2->y - w->y;
        int32_t const len = max(Nav_Dist2D(dx, dy), 1);
        target            = { sw->pos.x + (-dy * 8) / len, sw->pos.y + (dx * 8) / len };
    }

    int32_t best = -1, bestScore = INT32_MAX;
    for (int32_t h = 0; h < num; h++)
        for (int32_t i = g_nav.sectFirstNode[list[h]], ie = i + g_nav.sectNumNodes[list[h]]; i < ie; i++)
        {
            auto const n = &g_nav.nodes[i];
            if (n->flags & (NNF_ORPHAN | NNF_DOOR | NNF_LIFT | NNF_TELEPORTER | NNF_HAZARD | NNF_DEADLY | NNF_UNDERWATER))
                continue;
            int32_t const d = Nav_Dist2D(sw->pos.x - n->pos.x, sw->pos.y - n->pos.y);
            if (d < 32 || d > 1024 || d >= bestScore)
                continue;

            int32_t probeZ = n->pos.z - NAV_EYE_STAND, eyeZ = probeZ, score = d;
            bool    probe = true;  // One of Use's probe heights meets the switch.
            if (sw->spriteNum >= 0)
            {
                int32_t const reach  = Nav_SpriteUseReach(sw->spriteNum, n->pos.z);
                int32_t       height = 0;
                int32_t const bottom = sprite[sw->spriteNum].z + spriteheightofs(sw->spriteNum, &height, 1), top = bottom - height;
                if (!reach)
                    probe = false;
                else if (reach == 2)
                    probeZ = min(max(top, n->pos.z - NAV_EYE_CROUCH), bottom), eyeZ = n->pos.z - NAV_EYE_CROUCH, score += 256;
                else
                {
                    int32_t k = 0;
                    while (k < 3 && (probeZ + ((8 * k) << 8) < top || probeZ + ((8 * k) << 8) > bottom)) k++;
                    if (k == 3)
                        probe = false;
                    else
                        probeZ += (8 * k) << 8;
                }
            }
            else
            {
                int32_t cz, fz;
                getzsofslope(sectorofwall(sw->wallNum), target.x, target.y, &cz, &fz);
                probeZ = min(max(probeZ, cz + (4 << 8)), fz - (4 << 8));
            }
            if (score >= bestScore)
                continue;
            bool const use = probe && cansee(n->pos.x, n->pos.y, probeZ, n->sect, target.x, target.y, probeZ, sw->wallNum >= 0 ? sectorofwall(sw->wallNum) : sect)
                             && Nav_UseFindsAround(sw, n, n->pos.z - eyeZ);
            bool const shot = !use && Nav_ShootableSwitch(sw) && Nav_ShotHits(sw, n->pos.x, n->pos.y, n->pos.z - NAV_EYE_STAND, n->sect);
            if (!use && !shot)
                continue;
            if (shot)
            {
                score += 512;  // Rather a node that Use works from.
                if (score >= bestScore)
                    continue;
            }
            best = i, bestScore = score, *shoot = shot;
        }
    return best;
}

// Per node, while the switches are indexed: some link ends on it. A node in
// a wall's clip band can have links out and none in, and a bot never gets to
// stand on it: no place to press a switch from (E2L1's teleporter booths 72
// and 73: the switch that opens the booth's door had the one such node as its
// stand node, and a bot that teleported in stayed shut in).
static uint8_t *navLinkedTo;

// The lotag of the activator that moves sect's floor between two heights
// (an SE31 with an ACTIVATOR), other than OWN; 0: none.
static int32_t Nav_RiserLotag(int16_t sect, int32_t own)
{
    bool    floor = false;
    int32_t lotag = 0;
    for (int32_t i = headspritesect[sect]; i >= 0; i = nextspritesect[i])
    {
        floor |= sprite[i].statnum == STAT_EFFECTOR && sprite[i].lotag == SE_31_FLOOR_RISE_FALL;
        if (sprite[i].picnum == ACTIVATOR && sprite[i].lotag != 0 && sprite[i].lotag != own && !lotag)
            lotag = sprite[i].lotag;
    }
    int32_t curF, curC, togF, togC;
    return (floor && lotag && Nav_MoverStates(sect, &curF, &curC, &togF, &togC) && togF != curF) ? lotag : 0;
}

// Every sector whose SE31/SE32 movers an activator with LOTAG runs, put in
// its other state (on) with what stands on its floor (HandleSE31 carries
// every sprite at rest but effectors and shots), or back as it was.
typedef struct
{
    int16_t sect;
    int32_t floorz, ceilingz;
} NavToggled_t;
static NavToggled_t navToggled[32];
static int32_t      navNumToggled;

static void Nav_CarryAll(int16_t sect, int32_t dz)
{
    for (int32_t i = headspritesect[sect]; i >= 0; i = nextspritesect[i])
        if (sprite[i].zvel == 0 && sprite[i].statnum != STAT_EFFECTOR && sprite[i].statnum != STAT_PROJECTILE && sprite[i].statnum != STAT_PLAYER)
            sprite[i].z += dz;
}

static void Nav_ToggleMovers(int32_t lotag, bool on)
{
    if (!on)
    {
        while (navNumToggled > 0)
        {
            auto const t = &navToggled[--navNumToggled];
            Nav_CarryAll(t->sect, t->floorz - sector[t->sect].floorz);
            sector[t->sect].floorz = t->floorz, sector[t->sect].ceilingz = t->ceilingz;
        }
        return;
    }
    navNumToggled = 0;
    for (int16_t s = 0; s < numsectors && navNumToggled < (int32_t)ARRAY_SIZE(navToggled); s++)
    {
        bool run = false;
        for (int32_t i = headspritesect[s]; i >= 0; i = nextspritesect[i]) run |= sprite[i].picnum == ACTIVATOR && sprite[i].lotag == lotag;
        int32_t curF, curC, togF, togC;
        if (!run || !Nav_MoverStates(s, &curF, &curC, &togF, &togC))
            continue;
        navToggled[navNumToggled++] = { s, sector[s].floorz, sector[s].ceilingz };
        Nav_CarryAll(s, togF - curF);
        sector[s].floorz = togF, sector[s].ceilingz = togC;
    }
}

static void Nav_AddSwitch(int16_t wallNum, int16_t spriteNum)
{
    NavSwitch_t sw;
    Bmemset(&sw, 0, sizeof(sw));
    sw.wallNum   = wallNum;
    sw.spriteNum = spriteNum;
    sw.standNode = -1;
    sw.riser     = -1;

    int     picnum, pal;
    int16_t sect;
    vec2_t  standXY;

    if (wallNum >= 0)
    {
        auto const w = &wall[wallNum], w2 = &wall[w->point2];
        sw.lotag = w->lotag;
        picnum = w->picnum, pal = w->pal;
        sw.pos = { (w->x + w2->x) >> 1, (w->y + w2->y) >> 1, 0 };
        sect   = sectorofwall(wallNum);

        // Stand ~128 units in front of the wall, on its sector's side.
        int32_t const dx = w2->x - w->x, dy = w2->y - w->y;
        int32_t const len = max(Nav_Dist2D(dx, dy), 1);
        standXY           = { sw.pos.x + (-dy * 128) / len, sw.pos.y + (dx * 128) / len };
        if (inside(standXY.x, standXY.y, sect) != 1)
            standXY = { sw.pos.x + (dy * 128) / len, sw.pos.y + (-dx * 128) / len };
        sw.pos.z = getflorzofslope(sect, standXY.x, standXY.y);
    }
    else
    {
        auto const spr = &sprite[spriteNum];
        sw.lotag       = spr->lotag;
        picnum = spr->picnum, pal = spr->pal;
        sw.pos  = spr->xyz;
        sect    = spr->sectnum;
        standXY = { spr->x, spr->y };
    }

    if ((unsigned)sect >= (unsigned)numsectors)
        return;

    switch (tileGetMapping(picnum))
    {
        case ACCESSSWITCH__:
        case ACCESSSWITCH2__: sw.keyBit = Nav_KeyBitForPal(pal); break;
        case TOUCHPLATE__: sw.touch = 1; break;
    }
    int const mapped = tileGetMapping(picnum);
    sw.dial          = mapped >= MULTISWITCH__ && mapped <= MULTISWITCH__ + 3;

    // A switch on a riser (pass 1): with no place to press it from as the
    // map stands, look again with the floor it stands on at its other height
    // and everything else its activator runs moved too (E2L1: four tech
    // switches at the bottom of a slot in a control room's wall, on a floor
    // that a light switch elsewhere raises 64 units as it opens the panel in
    // front of them).
    vec3_t  standPos = { 0, 0, 0 };
    int32_t noReach  = -1;  // The nearest node, when Use reaches the switch from none of the nodes near it.
    int32_t noReach0 = -1, riserLotag = 0;
    for (int pass = 0; pass < 2; pass++)
    {
        if (pass == 1)
        {
            riserLotag = (spriteNum >= 0 && !sw.touch) ? Nav_RiserLotag(sect, sw.lotag) : 0;
            if (!riserLotag)
                break;
            Nav_ToggleMovers(riserLotag, true);
            noReach0 = noReach, noReach = -1;
            sw.pos   = sprite[spriteNum].xyz;
            sw.shoot = sw.swim = 0;
        }
        // Never stand inside a door: it may be the very door this switch opens.
        standPos     = { standXY.x, standXY.y, getflorzofslope(sect, standXY.x, standXY.y) };
        sw.standNode = BotNav_NearestNodeEx(&standPos, sect, 384, false, sw.touch ? 0 : NNF_DOOR);
        if (wallNum >= 0 && sw.standNode >= 0 && navLinkedTo && !navLinkedTo[sw.standNode])
        {
            int32_t       near16[16];
            int32_t const count = BotNav_NearestNodesEx(&standPos, sect, 384, false, NNF_DOOR, near16, 16);
            for (int32_t i = 0; i < count; i++)
                if (navLinkedTo[near16[i]])
                {
                    sw.standNode = near16[i];
                    break;
                }
        }
        if (spriteNum >= 0 && !sw.touch)
        {
            // A sprite switch: Use finds it only within its height
            // (Path_SwitchUseReach), so stand on a floor from which it does,
            // upright if one will do. Its sector's floor may be raised for now
            // (E4L11's switch 514, in a crater a pipebomb blows open: the
            // nearest node by height was on the crater's rim, 52 units over it).
            int32_t       near16[16];
            int32_t const count = BotNav_NearestNodesEx(&standPos, sect, 384, false, NNF_DOOR, near16, 16);
            int32_t       best = -1, bestReach = 0;
            // First among the nodes a bot can get to; then any.
            for (int pass = 0; pass < 2 && best < 0; pass++)
                for (int32_t i = 0; i < count && bestReach != 1; i++)
                {
                    if (pass == 0 && navLinkedTo && !navLinkedTo[near16[i]])
                        continue;
                    int32_t const reach = Nav_SpriteUseReach(spriteNum, g_nav.nodes[near16[i]].pos.z);
                    if (reach && (!bestReach || reach < bestReach))
                        best = near16[i], bestReach = reach;
                }
            // None: look further off, as for a switch in a niche (E3L2's dip
            // switches 187, 188 and 293 are on the face of a platform 24 units
            // high, and the 16 nodes nearest them stand on top of it).
            // Under water a swimmer goes to the switch's height: the nearest
            // of them from which a level Use at that height finds it (E1L4's
            // hatch switches 936 and 937, 40 and 72 units up the submarine's
            // wall; a shot from the floor would need a pitch no player has).
            if (best < 0)
            {
                int32_t       height = 0;
                int32_t const bottom = sprite[spriteNum].z + spriteheightofs(spriteNum, &height, 1), midZ = bottom - (height >> 1);
                for (int32_t i = 0; i < count && best < 0; i++)
                {
                    auto const nn = &g_nav.nodes[near16[i]];
                    if ((nn->flags & NNF_UNDERWATER) && midZ >= nn->ceilz + (8 << 8) && midZ <= nn->pos.z - (4 << 8)
                        && Nav_UseFinds(&sw, nn->pos.x, nn->pos.y, midZ, nn->sect, getangle(sw.pos.x - nn->pos.x, sw.pos.y - nn->pos.y)))
                        best = near16[i], sw.swim = 1;
                }
            }
            if (best >= 0)
                sw.standNode = best;
            else if (count > 0)
                noReach = sw.standNode, sw.standNode = -1;
        }
        if (sw.standNode < 0 && !sw.touch)
        {
            // Switch in a niche too small to stand in: Use reaches 1280 units,
            // so any node in sight a bit further away will do, if Use's probe
            // finds the switch from there and nothing in front of it.
            // A switch that a bullet flips is shot from there: bullets pass the
            // hidden tagged sprites (activators) that can stand in Use's way.
            int32_t const n = BotNav_NearestNodeEx(&standPos, sect, 768, false, NNF_DOOR);
            if (n >= 0)
            {
                auto const nn = &g_nav.nodes[n];
                if (Nav_ShootableSwitch(&sw) && Nav_ShotHits(&sw, nn->pos.x, nn->pos.y, nn->pos.z - NAV_EYE_STAND, nn->sect))
                    sw.standNode = n, sw.shoot = 1;
                else if (cansee(nn->pos.x, nn->pos.y, nn->pos.z - NAV_EYE_STAND, nn->sect, sw.pos.x, sw.pos.y, sw.pos.z - (4 << 8), sect)
                         && Nav_UseFindsAround(&sw, nn, NAV_EYE_STAND))
                    sw.standNode = n;
            }
        }
        if (sw.standNode < 0 && !sw.touch)
        {
            bool shoot   = false;
            sw.standNode = Nav_SwitchStandFar(&sw, sect, &shoot);
            sw.shoot     = shoot;
            if (shoot && bot_debug)
                OSD_Printf("nav: switch sprite %d (lotag %d) in sect %d: Use cannot reach it, shoot it from node %d\n", spriteNum, sw.lotag, sect, sw.standNode);
        }
        if (sw.standNode >= 0)
            break;
    }
    if (riserLotag)
    {
        if (sw.standNode >= 0)
            sw.riser = sect, sw.riserLotag = (int16_t)riserLotag, sw.riserZ = sector[sect].floorz;
        Nav_ToggleMovers(riserLotag, false);
        if (sw.standNode < 0)
            sw.pos = sprite[spriteNum].xyz, noReach = noReach0;
        else if (bot_debug)
            OSD_Printf("nav: switch sprite %d (lotag %d) in sect %d is on a riser that lotag %d moves: pressed from node %d once its floor is at %d\n", spriteNum,
                       sw.lotag, sect, riserLotag, sw.standNode, sw.riserZ);
    }
    // Still none: the nearest node after all (a switch buried for now under a
    // raised floor, E4L11's 514, comes into reach when the floor is blown open).
    if (sw.standNode < 0 && noReach >= 0)
        sw.standNode = noReach, sw.shoot = 0;
    if (sw.standNode < 0)
    {
        if (bot_debug)
            OSD_Printf("nav: switch %s %d (lotag %d) in sect %d at %d %d %d: no node to stand on\n", wallNum >= 0 ? "wall" : "sprite",
                       wallNum >= 0 ? wallNum : spriteNum, sw.lotag, sect, standPos.x, standPos.y, standPos.z);
        return;
    }

    auto const n = &g_nav.nodes[sw.standNode];
    sw.faceAngle = getangle(sw.pos.x - n->pos.x, sw.pos.y - n->pos.y);
    // A node near a wall can rest on the floor of the sector beside it, or on
    // a sprite, well over its own sector's floor (E4L7's access switch 131 for
    // door 60: its node in the yard 116 stands on the sill of the door's
    // corridor, 68 units up, and the switch is at that height). The follower
    // asks whether Use reaches a switch from the floor as it is now
    // (Path_SwitchLive): give it the difference, when the map at rest (as it
    // is here) holds a player at the node's height.
    {
        int32_t const sectFloor = getflorzofslope(n->sect, n->pos.x, n->pos.y);
        if (!(n->flags & NNF_UNDERWATER) && klabs(n->pos.z - sectFloor) > (4 << 8))
        {
            vec3_t  eye = { n->pos.x, n->pos.y, n->pos.z - ((n->flags & NNF_CROUCH) ? NAV_EYE_CROUCH : NAV_EYE_STAND) };
            int32_t cz, ch, fz, fh;
            getzrange(&eye, n->sect, &cz, &ch, &fz, &fh, 163L, CLIPMASK0);
            if (klabs(fz - n->pos.z) <= (4 << 8))
                sw.standOver = n->pos.z - sectFloor;
            if (bot_debug)
                OSD_Printf("nav: switch %d (lotag %d): stand node %d is %d units over its sector %d's floor%s\n", g_nav.numSwitches, sw.lotag, sw.standNode,
                           (sectFloor - n->pos.z) >> 8, n->sect, sw.standOver ? "" : " (a floor the build moved)");
        }
    }
    if (bot_debug >= 2)
        OSD_Printf("nav: switch %d: %s %d (lotag %d) in sect %d, stand node %d in sect %d, %d away%s\n", g_nav.numSwitches, wallNum >= 0 ? "wall" : "sprite",
                   wallNum >= 0 ? wallNum : spriteNum, sw.lotag, sect, sw.standNode, n->sect, Nav_Dist2D(sw.pos.x - n->pos.x, sw.pos.y - n->pos.y),
                   sw.shoot ? ", shoot it" : "");

    g_nav.switches                      = (NavSwitch_t *)Xrealloc(g_nav.switches, (g_nav.numSwitches + 1) * sizeof(NavSwitch_t));
    g_nav.switches[g_nav.numSwitches++] = sw;
}

// A dip, tech or alien switch picture (the switch or the one after it): its
// first picture, else -1. Only these three count toward a combination.
static int Nav_ComboBasePic(int picnum)
{
    for (int k = 0; k < 2; k++)
    {
        if (picnum - k < 0)
            continue;
        switch (tileGetMapping(picnum - k))
        {
            case DIPSWITCH__:
            case TECHSWITCH__:
            case ALIENSWITCH__: return picnum - k;
        }
    }
    return -1;
}

static void Nav_AddComboMember(int16_t wallNum, int16_t spriteNum, int basePic)
{
    NavComboMember_t m;
    m.wallNum   = wallNum;
    m.spriteNum = spriteNum;
    m.basePic   = (int16_t)basePic;
    m.navSwitch = -1;
    for (int32_t i = 0; i < g_nav.numSwitches && m.navSwitch < 0; i++)
        if (wallNum >= 0 ? g_nav.switches[i].wallNum == wallNum : g_nav.switches[i].spriteNum == spriteNum)
            m.navSwitch = (int16_t)i;
    g_nav.comboMembers                          = (NavComboMember_t *)Xrealloc(g_nav.comboMembers, (g_nav.numComboMembers + 1) * sizeof(NavComboMember_t));
    g_nav.comboMembers[g_nav.numComboMembers++] = m;
}

// Switch combinations: the dip, tech and alien switches with a lotag that two
// or more of them share, the ones activateswitch counts (walls, then sprites
// in the default status list), in index order. 27 groups on 13 Atomic maps
// (tools/bottest/dipswitch.py); E4L3's lock 150 opens at four dip switches
// with lotag 334, two of which must be flipped first.
static void Nav_IndexCombos(void)
{
    DO_FREE_AND_NULL(g_nav.comboMembers);
    g_nav.numComboMembers = 0;
    for (int32_t i = 0; i < g_nav.numSwitches; i++)
        g_nav.switches[i].comboCount = 0, g_nav.switches[i].comboFirst = -1;

    for (int32_t i = 0; i < g_nav.numSwitches; i++)
    {
        auto const sw  = &g_nav.switches[i];
        int const  pic = sw->spriteNum >= 0 ? sprite[sw->spriteNum].picnum : wall[sw->wallNum].picnum;
        if (sw->comboFirst >= 0 || Nav_ComboBasePic(pic) < 0)
            continue;

        int32_t const first = g_nav.numComboMembers;
        int16_t const lotag = sw->lotag;
        for (int16_t w = 0; w < numwalls; w++)
            if (wall[w].lotag == lotag && Nav_ComboBasePic(wall[w].picnum) >= 0)
                Nav_AddComboMember(w, -1, Nav_ComboBasePic(wall[w].picnum));
        for (int16_t sp = 0; sp < MAXSPRITES; sp++)
            if (sprite[sp].statnum == STAT_DEFAULT && sprite[sp].lotag == lotag && Nav_ComboBasePic(sprite[sp].picnum) >= 0)
                Nav_AddComboMember(-1, sp, Nav_ComboBasePic(sprite[sp].picnum));

        int32_t const count = g_nav.numComboMembers - first;
        if (count < 2 || count > 255)
        {
            g_nav.numComboMembers = first;  // One alone always fires.
            continue;
        }
        int32_t standing = 0;
        for (int32_t k = first; k < g_nav.numComboMembers; k++) standing += g_nav.comboMembers[k].navSwitch >= 0;
        for (int32_t j = i; j < g_nav.numSwitches; j++)
        {
            auto const o    = &g_nav.switches[j];
            int const  opic = o->spriteNum >= 0 ? sprite[o->spriteNum].picnum : wall[o->wallNum].picnum;
            if (o->lotag == lotag && Nav_ComboBasePic(opic) >= 0)
                o->comboFirst = (int16_t)first, o->comboCount = (uint8_t)count;
        }
        if (bot_debug)
            OSD_Printf("nav: combination lotag %d: %d switches, %d with a node to stand on\n", lotag, count, standing);
    }
}

static void Nav_IndexPuzzles(void)
{
    g_nav.numSwitches = 0;

    // Exit switches (lotag 65535) end the level: never a puzzle step.
    // A door-tile wall with a lotag is a switch too (P_CheckSectors): E2L2's
    // doors 73-77 open from the door faces either side of them.
    // A one-shot room is a room, not a door slab: a switch in it is pressed
    // from its own floor once it has arrived (E1L4's submarine, whose three
    // hatch switches are under water that rises once). Its nodes are no door
    // nodes while the stand nodes are picked.
    for (int32_t n = 0; n < g_nav.numNodes; n++)
        if (BotNav_IsOneShot(g_nav.nodes[n].sect))
            g_nav.nodes[n].flags &= ~NNF_DOOR;

    navLinkedTo = (uint8_t *)Xcalloc(max(g_nav.numNodes, 1), 1);
    for (int32_t l = 0; l < g_nav.numLinks; l++) navLinkedTo[g_nav.links[l].to] = 1;

    for (int16_t w = 0; w < numwalls; w++)
        if (wall[w].lotag != 0 && (uint16_t)wall[w].lotag != 65535
            && (Nav_IsSwitchPic(wall[w].picnum) || Nav_IsSwitchPic(wall[w].overpicnum) || (wall[w].lotag > 0 && CheckDoorTile(wall[w].picnum))))
            Nav_AddSwitch(w, -1);

    for (int16_t s = 0; s < MAXSPRITES; s++)
        if (sprite[s].statnum != MAXSTATUS && sprite[s].lotag != 0 && (uint16_t)sprite[s].lotag != 65535
            && (Nav_IsSwitchPic(sprite[s].picnum) || sprite[s].picnum == TOUCHPLATE))
            Nav_AddSwitch(-1, s);
    DO_FREE_AND_NULL(navLinkedTo);

    for (int32_t n = 0; n < g_nav.numNodes; n++)
        if (BotNav_IsOneShot(g_nav.nodes[n].sect))
            g_nav.nodes[n].flags |= NNF_DOOR;

    Nav_IndexCombos();

    g_nav.sectUnlockSwitch = (int16_t *)Xmalloc(numsectors * sizeof(int16_t));
    for (int s = 0; s < numsectors; s++) g_nav.sectUnlockSwitch[s] = -1;
    g_nav.sectLockLotag = (int16_t *)Xcalloc(numsectors, sizeof(int16_t));

    for (int32_t a = headspritestat[STAT_ACTIVATOR]; a >= 0; a = nextspritestat[a])
    {
        // ACTIVATORLOCKED toggles the lock; a plain ACTIVATOR operates the
        // sector directly (activators ignore the lock that blocks Use).
        if ((sprite[a].picnum != ACTIVATORLOCKED && sprite[a].picnum != ACTIVATOR) || (unsigned)sprite[a].sectnum >= (unsigned)numsectors)
            continue;
        if (!(sector[sprite[a].sectnum].lotag & 16384))
            continue;

        int16_t const sect = sprite[a].sectnum;
        int32_t       best = -1, bestD = INT32_MAX;

        // Closest switch with the same lotag. Not, for a plain activator, a
        // wall into a locked sector: Use's probe meets the locked sector
        // beyond the wall too, and P_CheckSectors does nothing then (E3L6's
        // doors 120-125: their door-tile walls, lotag 3445, work once a
        // switch with the lock's lotag 6166 has freed them).
        for (int32_t i = 0; i < g_nav.numSwitches; i++)
        {
            int16_t const wn = g_nav.switches[i].wallNum;
            if (g_nav.switches[i].lotag != sprite[a].lotag
                || (sprite[a].picnum == ACTIVATOR && wn >= 0 && wall[wn].nextsector >= 0 && (sector[wall[wn].nextsector].lotag & 16384)))
                continue;
            int32_t const d = Nav_Dist2D(g_nav.switches[i].pos.x - sprite[a].x, g_nav.switches[i].pos.y - sprite[a].y);
            if (d < bestD)
                bestD = d, best = i;
        }

        if (best >= 0 && g_nav.sectUnlockSwitch[sect] < 0)
            g_nav.sectUnlockSwitch[sect] = (int16_t)best, g_nav.sectLockLotag[sect] = sprite[a].lotag;
    }

    // Remote doors: any switch or touchplate with the activator's lotag
    // operates them. Record the closest one (the path follower picks the
    // cheapest to reach when it needs one).
    for (int16_t sect = 0; sect < numsectors; sect++)
    {
        if (!BotNav_IsRemoteDoor(sect))
            continue;

        // A door can hold several activators: use the first whose lotag has a
        // switch we can press, one that needs no card if there is one (E2L5's
        // door 121 has only access switches). Activators with hitag 2 only
        // close the door. An activator with a plain switch before one only a
        // dial fires: E3L2's vault doors 40-42 each have a dip switch of
        // their own, and a dial that toggles two or three of them at a time.
        int32_t best = -1;
        for (int32_t pass = 0; pass < 4 && best < 0; pass++)
            for (int32_t a = headspritesect[sect]; a >= 0 && best < 0; a = nextspritesect[a])
            {
                if ((sprite[a].picnum != ACTIVATOR && sprite[a].picnum != MASTERSWITCH) || (sprite[a].picnum == ACTIVATOR && sprite[a].hitag == 2))
                    continue;
                best = Nav_ClosestSwitch(sprite[a].lotag, sprite[a].x, sprite[a].y, (pass & 1) != 0);
                if (best >= 0 && pass < 2 && g_nav.switches[best].dial)
                    best = -1;
                if (best >= 0)
                    g_nav.sectRemoteLotag[sect] = sprite[a].lotag;
            }
        g_nav.sectUnlockSwitch[sect] = (int16_t)best;
    }

    // Turning bridges (ST30) turn back when their activator fires again:
    // any switch or touchplate with its lotag brings one back to rest.
    for (int16_t sect = 0; sect < numsectors; sect++)
    {
        if (BotNav_BridgeSE(sect) < 0)
            continue;
        int32_t best = -1;
        for (int32_t pass = 0; pass < 2 && best < 0; pass++)
            for (int32_t a = headspritesect[sect]; a >= 0 && best < 0; a = nextspritesect[a])
            {
                if (sprite[a].picnum != ACTIVATOR || sprite[a].hitag != 0)
                    continue;
                best = Nav_ClosestSwitch(sprite[a].lotag, sprite[a].x, sprite[a].y, pass == 1);
                if (best >= 0)
                    g_nav.sectRemoteLotag[sect] = sprite[a].lotag;
            }
        g_nav.sectUnlockSwitch[sect] = (int16_t)best;
    }

    // Force fields: the closest switch with the field's lotag (measured from
    // the segment that stands for the sector).
    for (int32_t f = 0; f < navNumFields; f++)
    {
        if (g_nav.sectField[navFields[f].sect] != navFields[f].wall)
            continue;
        auto const    w1 = &wall[navFields[f].wall], w2 = &wall[w1->point2];
        int32_t const mx = (w1->x + w2->x) >> 1, my = (w1->y + w2->y) >> 1;
        int32_t       best = Nav_ClosestSwitch(w1->lotag, mx, my, false);
        if (best < 0)
            best = Nav_ClosestSwitch(w1->lotag, mx, my, true);
        g_nav.sectUnlockSwitch[navFields[f].sect] = (int16_t)best;
    }
}

static bool Nav_BreakHasTrigger(int16_t sect);

// A locked link is only worth planning through from where a switch that
// opens it can be reached on foot without going through locked links (the
// detour rule in bot_path.cpp). A subway door whose switches are all on one
// side opens only from that side. For each switch that opens a locked sector,
// flood backwards from its stand node; links with no such switch reachable
// from their start are marked far.
static void Nav_IndexLockReach(void)
{
    int32_t const n = g_nav.numNodes, numLinks = g_nav.numLinks;
    g_nav.linkLockFar = (uint8_t *)Xcalloc((numLinks >> 3) + 1, 1);
    if (n <= 0 || g_nav.numSwitches <= 0)
        return;

    // Which switches open some locked link's sector (the candidates the
    // follower may pick: the recorded one, plus any remote-door switch with
    // the door's lotag).
    auto opens = [](int32_t i, int16_t sect) {
        if (BotNav_UnlockSwitch(sect) == i)
            return true;
        auto const sw = &g_nav.switches[i];
        if (sw->standNode < 0)
            return false;
        // Every switch with the lotag of a remote door's activator, or of a
        // locked door's, on either side (E4L7 door 60, E1L2 door 80: an access
        // switch inside and one outside). Access switches too (Nav_ClosestSwitch).
        if (int32_t const lotag = BotNav_RemoteLotag(sect))
            return BotNav_SwitchFires(sw, lotag);
        int32_t const lock = BotNav_LockLotag(sect);
        return lock && BotNav_SwitchFires(sw, lock);
    };
    uint8_t *used = (uint8_t *)Xcalloc(g_nav.numSwitches, 1);
    bool     any  = false;
    for (int32_t l = 0; l < numLinks; l++)
    {
        auto const link = &g_nav.links[l];
        if (!(link->flags & NLF_LOCKED) || BotNav_UnlockSwitch(link->sect) < 0)
            continue;
        for (int32_t i = 0; i < g_nav.numSwitches; i++)
            if (!used[i] && g_nav.switches[i].standNode >= 0 && opens(i, link->sect))
                used[i] = 1, any = true;
    }
    if (!any)
    {
        Xfree(used);
        return;
    }

    // Reverse links (CSR) over what a detour may use: no flights, no locks
    // that are shut at the start, and no sealed breakable walls with nothing to
    // set them off. A bot on a switch detour blasts one on the way if it holds
    // the weapon for it (Path_LinkUsable): E4L11's switch 514 is buried in a
    // crater that a pipebomb opens; E3L6's door 66 has its switch outside, and
    // from inside the only other way to it is through the sealed wall of
    // sector 81.
    //
    // In rounds: a shut lock that the last round found a switch for, reached
    // from the link's start, may be passed in the next, and so may the links
    // out of a lock's own sector. A bot whose switch is behind another lock
    // opens that one first (Path_InnerLock): E2L2's door 99 opens at switch 290
    // in room 241, whose mover doors 83-87 are locked shut until access switch
    // 2013 frees them and their door-face switches 123 open them.
    uint8_t *shutNow = (uint8_t *)Xcalloc(numsectors, 1);
    for (int32_t s = 0; s < numsectors; s++) shutNow[s] = BotPath_SectorLockedShut(s);
    int32_t *start  = (int32_t *)Xcalloc(n + 1, sizeof(int32_t));
    int32_t *from   = (int32_t *)Xmalloc(max(numLinks, 1) * sizeof(int32_t));
    int32_t *via    = (int32_t *)Xmalloc(max(numLinks, 1) * sizeof(int32_t));  // The link from[k] takes.
    int32_t *fill   = (int32_t *)Xmalloc((n + 1) * sizeof(int32_t));
    uint8_t *reach  = (uint8_t *)Xmalloc(n);
    uint8_t *okLink = (uint8_t *)Xcalloc((numLinks >> 3) + 1, 1);
    uint8_t *okPrev = (uint8_t *)Xcalloc((numLinks >> 3) + 1, 1);
    int32_t *queue  = (int32_t *)Xmalloc(n * sizeof(int32_t));
    auto     ok     = [shutNow, okPrev](int32_t a, int32_t li)
    {
        auto const l = &g_nav.links[li];
        if (l->type == NL_JETPACK || ((l->flags & NLF_BREAK) && BotNav_BreakShut(l->sect) && !Nav_BreakHasTrigger(l->sect)))
            return false;
        if (!(l->flags & NLF_LOCKED) || (unsigned)l->sect >= (unsigned)numsectors || !shutNow[l->sect])
            return true;
        // From one one-shot room into another that the same trigger moves:
        // a bot standing in the first is there after both arrived (E1L4's
        // submarine is all such rooms, its touchplate in one of them).
        int16_t const as = g_nav.nodes[a].sect;
        if (BotNav_IsOneShot(as) && BotNav_IsOneShot(l->sect) && BotNav_RemoteLotag(as) == BotNav_RemoteLotag(l->sect))
            return true;
        // (A force field's sector is the room on one side of it, not a door
        // to stand in: E2L1's pool 20, shut in by fields whose switches are
        // all outside.)
        return (as == l->sect && BotNav_FieldWall(l->sect) < 0) || (okPrev[li >> 3] & (1 << (li & 7)));
    };

    for (int32_t round = 0; round < 4; round++)
    {
        Bmemset(start, 0, (n + 1) * sizeof(int32_t));
        for (int32_t i = 0; i < n; i++)
        {
            auto const nd = &g_nav.nodes[i];
            for (int32_t l = nd->firstLink, le = l + nd->numLinks; l < le; l++)
                if (ok(i, l))
                    start[g_nav.links[l].to + 1]++;
        }
        for (int32_t i = 0; i < n; i++) start[i + 1] += start[i];
        Bmemcpy(fill, start, (n + 1) * sizeof(int32_t));
        for (int32_t i = 0; i < n; i++)
        {
            auto const nd = &g_nav.nodes[i];
            for (int32_t l = nd->firstLink, le = l + nd->numLinks; l < le; l++)
                if (ok(i, l))
                {
                    int32_t const k = fill[g_nav.links[l].to]++;
                    from[k] = i, via[k] = l;
                }
        }

        // Per switch: the nodes that can walk to it. Links that no candidate
        // switch reaches end up far.
        Bmemset(okLink, 0, (numLinks >> 3) + 1);
        for (int32_t i = 0; i < g_nav.numSwitches; i++)
        {
            if (!used[i])
                continue;
            Bmemset(reach, 0, n);
            int32_t head = 0, tail = 0;
            reach[g_nav.switches[i].standNode] = 1, queue[tail++] = g_nav.switches[i].standNode;
            while (head < tail)
            {
                int32_t const v = queue[head++];
                for (int32_t k = start[v]; k < start[v + 1]; k++)
                {
                    int32_t const u = from[k];
                    if (reach[u])
                        continue;
                    // Not through a shut lock this switch opens, unless from
                    // inside it: E2L6's switch 3 stands behind door 312 (a
                    // touchplate elsewhere opens it too), and the round after
                    // the touchplate's took the door as passable on the way to
                    // switch 3 itself.
                    auto const l = &g_nav.links[via[k]];
                    if ((l->flags & NLF_LOCKED) && (unsigned)l->sect < (unsigned)numsectors && shutNow[l->sect]
                        && (g_nav.nodes[u].sect != l->sect || BotNav_FieldWall(l->sect) >= 0) && opens(i, l->sect))
                        continue;
                    reach[u] = 1, queue[tail++] = u;
                }
            }
            for (int32_t a = 0; a < n; a++)
            {
                if (!reach[a])
                    continue;
                auto const nd = &g_nav.nodes[a];
                for (int32_t l = nd->firstLink, le = l + nd->numLinks; l < le; l++)
                    if ((g_nav.links[l].flags & NLF_LOCKED) && opens(i, g_nav.links[l].sect))
                        okLink[l >> 3] |= 1 << (l & 7);
            }
        }
        if (!Bmemcmp(okLink, okPrev, (numLinks >> 3) + 1))
            break;
        Bmemcpy(okPrev, okLink, (numLinks >> 3) + 1);
    }
    Xfree(okPrev);
    Xfree(fill);
    Xfree(via);
    Xfree(shutNow);

    // Links that start inside the locked sector itself are only taken once
    // through its way in, so they never count as far.
    int32_t numFar = 0, locked = 0;
    for (int32_t a = 0; a < n; a++)
    {
        auto const nd = &g_nav.nodes[a];
        for (int32_t l = nd->firstLink, le = l + nd->numLinks; l < le; l++)
        {
            auto const link = &g_nav.links[l];
            if (!(link->flags & NLF_LOCKED) || BotNav_UnlockSwitch(link->sect) < 0 || (nd->sect == link->sect && BotNav_FieldWall(link->sect) < 0))
                continue;
            locked++;
            if (!(okLink[l >> 3] & (1 << (l & 7))))
                g_nav.linkLockFar[l >> 3] |= 1 << (l & 7), numFar++;
        }
    }
    LOG_F(INFO, "BotNav: %d of %d locked links have no reachable switch from their start", numFar, locked);

    Xfree(queue);
    Xfree(okLink);
    Xfree(reach);
    Xfree(from);
    Xfree(start);
    Xfree(used);
}

// More doors for door links. A link keeps one door (Nav_DoorRank), but doors
// can stand in a row: E3L2's vault doors 40, 41 and 42 are 64 wide and 64
// apart, so the nodes in door 40 are inside a player's width of door 41's
// face, and links from one side of the row to the other pass all three. For
// a door link that crosses a face of another door that only a switch opens,
// or ends within reach of one, that door is one of its (up to two) further
// doors: shut, the link is locked too.
static void Nav_MarkSecondDoors(void)
{
    struct Face
    {
        int16_t sect;
        int32_t x1, y1, x2, y2, z;
    };
    int32_t const reach    = PLAYER_WALLDIST - 24;
    int32_t       numFaces = 0, capFaces = 0;
    Face         *faces = NULL;
    for (int16_t d = 0; d < numsectors; d++)
    {
        int32_t const lotag = Nav_SectLotag(d);
        if ((lotag != ST_20_CEILING_DOOR && lotag != ST_21_FLOOR_DOOR && lotag != ST_22_SPLITTING_DOOR) || !((sector[d].lotag & 16384) || g_nav.sectRemote[d]))
            continue;
        for (int32_t w = sector[d].wallptr, we = w + sector[d].wallnum; w < we; w++)
        {
            int16_t const ns = wall[w].nextsector;
            if (ns < 0)
                continue;
            if (numFaces == capFaces)
                capFaces = capFaces ? capFaces * 2 : 64, faces = (Face *)Xrealloc(faces, capFaces * sizeof(Face));
            auto const w1 = &wall[w], w2 = &wall[w1->point2];
            faces[numFaces++] = { d, w1->x, w1->y, w2->x, w2->y, sector[ns].floorz };
        }
    }
    if (!numFaces)
        return;

    // Which side of the line from (ax, ay) to (bx, by) a point is on.
    auto side = [](int64_t ax, int64_t ay, int64_t bx, int64_t by, int64_t px, int64_t py)
    {
        int64_t const c = (bx - ax) * (py - ay) - (by - ay) * (px - ax);
        return (c > 0) - (c < 0);
    };

    int32_t marked  = 0;
    g_nav.linkDoor2 = (int16_t *)Xmalloc(max(g_nav.numLinks, 1) * 2 * sizeof(int16_t));
    for (int32_t l = 0; l < g_nav.numLinks * 2; l++) g_nav.linkDoor2[l] = -1;
    for (int32_t i = 0; i < g_nav.numNodes; i++)
        for (int32_t l = g_nav.nodes[i].firstLink, le = l + g_nav.nodes[i].numLinks; l < le; l++)
        {
            auto const link = &g_nav.links[l];
            if (!(link->flags & NLF_DOOR))
                continue;
            auto const a = &g_nav.nodes[i], b = &g_nav.nodes[link->to];
            for (int32_t f = 0; f < numFaces && g_nav.linkDoor2[l * 2 + 1] < 0; f++)
            {
                auto const fc = &faces[f];
                if (fc->sect == link->sect || fc->sect == a->sect || fc->sect == g_nav.linkDoor2[l * 2]
                    || (klabs(a->pos.z - fc->z) > (48 << 8) && klabs(b->pos.z - fc->z) > (48 << 8)))
                    continue;
                if (max(a->pos.x, b->pos.x) < min(fc->x1, fc->x2) - reach || min(a->pos.x, b->pos.x) > max(fc->x1, fc->x2) + reach
                    || max(a->pos.y, b->pos.y) < min(fc->y1, fc->y2) - reach || min(a->pos.y, b->pos.y) > max(fc->y1, fc->y2) + reach)
                    continue;
                // Crosses the face?
                bool hit = side(a->pos.x, a->pos.y, b->pos.x, b->pos.y, fc->x1, fc->y1) * side(a->pos.x, a->pos.y, b->pos.x, b->pos.y, fc->x2, fc->y2) < 0
                           && side(fc->x1, fc->y1, fc->x2, fc->y2, a->pos.x, a->pos.y) * side(fc->x1, fc->y1, fc->x2, fc->y2, b->pos.x, b->pos.y) < 0;
                if (!hit && b->sect != fc->sect)
                {
                    // Ends within reach of it?
                    int64_t const wx = fc->x2 - fc->x1, wy = fc->y2 - fc->y1, len2 = wx * wx + wy * wy;
                    int64_t const px = b->pos.x - fc->x1, py = b->pos.y - fc->y1;
                    int64_t const t  = clamp<int64_t>(len2 ? ((px * wx + py * wy) << 10) / len2 : 0, 0, 1024);
                    int64_t const dx = px - ((wx * t) >> 10), dy = py - ((wy * t) >> 10);
                    hit = dx * dx + dy * dy < (int64_t)reach * reach;
                }
                if (hit)
                    g_nav.linkDoor2[l * 2 + (g_nav.linkDoor2[l * 2] >= 0)] = fc->sect, marked++;
            }
        }
    Xfree(faces);
    if (marked)
        LOG_F(INFO, "BotNav: %d further switch-operated doors on door links", marked);
    else
        DO_FREE_AND_NULL(g_nav.linkDoor2);
}

// Before links are built: which door sectors ignore Use.
static void Nav_MarkRemoteDoors(void)
{
    g_nav.sectRemote      = (uint8_t *)Xcalloc(numsectors, sizeof(uint8_t));
    g_nav.sectRemoteLotag = (int16_t *)Xcalloc(numsectors, sizeof(int16_t));

    for (int16_t sect = 0; sect < numsectors; sect++)
    {
        // Flat stretch walls are doors too: they pull back to open a way.
        bool const door = Nav_IsDoorSector(sect) || (BotNav_IsFlatStretch(sect) && BotNav_StretchSE(sect) >= 0);
        if (!door || (sector[sect].lotag & 16384))
            continue;
        // Use never operates an SE31/SE32 mover: those are remote even
        // without an activator (then nothing we know of opens them).
        if (BotNav_IsSEDoor(sect))
            g_nav.sectRemote[sect] = 1;
        for (int32_t i = headspritesect[sect]; i >= 0; i = nextspritesect[i])
            if (sprite[i].picnum == ACTIVATOR || sprite[i].picnum == MASTERSWITCH)
            {
                g_nav.sectRemote[sect]      = 1;
                g_nav.sectRemoteLotag[sect] = sprite[i].lotag;
                break;
            }
    }

    for (int32_t f = 0; f < navNumFields; f++)
    {
        g_nav.sectRemote[navFields[f].sect] = 1;
        if (g_nav.sectField[navFields[f].sect] == navFields[f].wall)  // The segment that stands for the sector.
            g_nav.sectRemoteLotag[navFields[f].sect] = wall[navFields[f].wall].lotag;
    }
}

// ---- Moving sectors (frames) ----------------------------------------------
// ms() (actors.cpp) places the walls of a moving sector at
//   effector xy + rotate(origin offset, effector t_data[2]).
// Any point of the sector therefore moves the same way: we record the
// effector's state at build time and transform node positions with it.

int32_t BotNav_FrameHashKey(int32_t x, int32_t y)
{
    return (int32_t)(((uint32_t)(x >> 8) * 73856093u ^ (uint32_t)(y >> 8) * 19349663u) & (NAV_FRAME_HASH - 1));
}

int32_t BotNav_NodeFrame(int32_t node)
{
    if (!g_nav.sectFrame || (unsigned)node >= (unsigned)g_nav.numNodes)
        return -1;
    return g_nav.sectFrame[g_nav.nodes[node].sect];
}

vec3_t BotNav_NodeBuildPos(int32_t node)
{
    int32_t const f = BotNav_NodeFrame(node);
    if (f < 0)
        return g_nav.nodes[node].pos;
    return g_nav.frames[f].p0[node - g_nav.frames[f].firstNode];
}

static void Nav_FrameBounds(NavFrame_t *f)
{
    f->bx0 = f->by0 = INT32_MAX;
    f->bx1 = f->by1 = INT32_MIN;
    for (int32_t e = 0; e < f->numInner; e++)
    {
        auto const p = &g_nav.nodes[f->inner[e]].pos;
        f->bx0 = min(f->bx0, p->x), f->bx1 = max(f->bx1, p->x);
        f->by0 = min(f->by0, p->y), f->by1 = max(f->by1, p->y);
    }
}

static void Nav_FrameHash(int32_t *head, int32_t *next, int32_t const *list, int32_t count)
{
    for (int32_t i = 0; i < NAV_FRAME_HASH; i++) head[i] = -1;
    // Insert in reverse so each bucket lists entries in index order.
    for (int32_t e = count - 1; e >= 0; e--)
    {
        auto const    n   = &g_nav.nodes[list[e]];
        int32_t const key = BotNav_FrameHashKey(n->pos.x, n->pos.y);
        next[e]           = head[key];
        head[key]         = e;
    }
}

static void Nav_IndexFrames(void)
{
    g_nav.sectFrame  = (int16_t *)Xmalloc(numsectors * sizeof(int16_t));
    g_nav.nodeBorder    = (int16_t *)Xmalloc(max(g_nav.numNodes, 1) * sizeof(int16_t));
    g_nav.nodeOuterMask = (uint32_t *)Xcalloc(max(g_nav.numNodes, 1), sizeof(uint32_t));
    for (int s = 0; s < numsectors; s++) g_nav.sectFrame[s] = -1;
    for (int32_t i = 0; i < g_nav.numNodes; i++) g_nav.nodeBorder[i] = -1;

    for (int32_t i = 0; i < MAXSPRITES; i++)
    {
        if (sprite[i].statnum != STAT_EFFECTOR)
            continue;
        int32_t const lotag = sprite[i].lotag;
        int16_t const sect  = sprite[i].sectnum;
        if ((lotag != SE_0_ROTATING_SECTOR && lotag != SE_6_SUBWAY && lotag != SE_14_SUBWAY_CAR && lotag != SE_30_TWO_WAY_TRAIN)
            || (unsigned)sect >= (unsigned)numsectors || g_nav.sectFrame[sect] >= 0 || g_nav.sectNumNodes[sect] == 0)
            continue;
        int32_t const oi = actor[i].t_data[1];
        if ((unsigned)oi >= ARRAY_SIZE(g_origins) || g_nav.numFrames >= 32)
            continue;

        g_nav.frames = (NavFrame_t *)Xrealloc(g_nav.frames, (g_nav.numFrames + 1) * sizeof(NavFrame_t));
        auto f       = &g_nav.frames[g_nav.numFrames];
        Bmemset(f, 0, sizeof(NavFrame_t));
        f->sprite = (int16_t)i;
        f->sect   = sect;
        f->t3     = actor[i].t_data[2];
        f->floorz = sector[sect].floorz;

        // Effective centre: first wall = centre + rotate(origin, t3).
        vec2_t r;
        rotatevec(g_origins[oi], f->t3 & 2047, &r);
        f->sx = wall[sector[sect].wallptr].x - r.x;
        f->sy = wall[sector[sect].wallptr].y - r.y;

        f->firstNode = g_nav.sectFirstNode[sect];
        f->numNodes  = g_nav.sectNumNodes[sect];
        f->p0        = (vec3_t *)Xmalloc(f->numNodes * sizeof(vec3_t));
        for (int32_t k = 0; k < f->numNodes; k++) f->p0[k] = g_nav.nodes[f->firstNode + k].pos;

        f->lastT3 = f->t3;
        f->lastSx = sprite[i].x, f->lastSy = sprite[i].y;
        f->cx = sprite[i].x, f->cy = sprite[i].y;
        g_nav.sectFrame[sect] = (int16_t)g_nav.numFrames++;
    }

    if (!g_nav.numFrames)
        return;

    // Boundary nodes: ends of links that cross from a frame to anything else.
    uint8_t *mark = (uint8_t *)Xcalloc(g_nav.numNodes, 1);
    for (int32_t fi = 0; fi < g_nav.numFrames; fi++)
    {
        auto f = &g_nav.frames[fi];
        Bmemset(mark, 0, g_nav.numNodes);
        for (int32_t a = 0; a < g_nav.numNodes; a++)
        {
            auto const n = &g_nav.nodes[a];
            for (int32_t li = n->firstLink, le = li + n->numLinks; li < le; li++)
            {
                int32_t const b      = g_nav.links[li].to;
                bool const    aIn    = (g_nav.sectFrame[n->sect] == fi);
                bool const    bIn    = (g_nav.sectFrame[g_nav.nodes[b].sect] == fi);
                if (aIn == bIn || g_nav.links[li].type == NL_TELEPORT || g_nav.links[li].type == NL_JETPACK)
                    continue;
                mark[a] |= aIn ? 1 : 2;
                mark[b] |= bIn ? 1 : 2;
            }
        }
        // Trains stop at more places than where they were at build time:
        // any of their nodes may step out, onto any fixed node next to a
        // sector boundary (portal sample).
        if (sprite[f->sprite].lotag != SE_0_ROTATING_SECTOR)
            for (int32_t k = 0; k < g_nav.numNodes; k++)
            {
                int32_t const kf = g_nav.sectFrame[g_nav.nodes[k].sect];
                if (kf == fi)
                    mark[k] |= 1;
                else if (kf < 0 && (g_nav.nodes[k].flags & NNF_PORTAL) && !(g_nav.nodes[k].flags & (NNF_ORPHAN | NNF_UNDERWATER)))
                    mark[k] |= 2;
            }

        for (int32_t k = 0; k < g_nav.numNodes; k++)
        {
            if (mark[k] & 1)
            {
                f->inner                = (int32_t *)Xrealloc(f->inner, (f->numInner + 1) * sizeof(int32_t));
                f->inner[f->numInner++] = k;
            }
            if (mark[k] & 2)
            {
                f->outer                = (int32_t *)Xrealloc(f->outer, (f->numOuter + 1) * sizeof(int32_t));
                f->outer[f->numOuter++] = k;
            }
            if (mark[k] && g_nav.nodeBorder[k] < 0)
                g_nav.nodeBorder[k] = (int16_t)fi;
            if ((mark[k] & 2) && fi < 32)
                g_nav.nodeOuterMask[k] |= 1u << fi;
        }
        f->innerNext = (int32_t *)Xmalloc(max(f->numInner, 1) * sizeof(int32_t));
        f->outerNext = (int32_t *)Xmalloc(max(f->numOuter, 1) * sizeof(int32_t));
        Nav_FrameHash(f->innerHead, f->innerNext, f->inner, f->numInner);
        Nav_FrameHash(f->outerHead, f->outerNext, f->outer, f->numOuter);
        Nav_FrameBounds(f);
    }
    Xfree(mark);

    g_nav.framesTick = -1;
    LOG_F(INFO, "BotNav: %d moving sectors", g_nav.numFrames);
}

// A train's nodes step out onto any fixed node beside them wherever it
// stops, but a car has sides: E2L2's shuttle 157 is open only at its front
// end, between two pillars, and its long sides are blocking window walls.
// Paired through those, bots stood in the car at the far station and pushed
// at a pillar for the platform beside it (27 dumb seconds in two matches).
// No pair across a wall of the car that a player cannot pass. Not for
// turning sectors: their pairs come from links the build tested.
bool BotNav_FrameWallBetween(int32_t fi, int32_t x1, int32_t y1, int32_t x2, int32_t y2)
{
    auto const f = &g_nav.frames[fi];
    if (sprite[f->sprite].lotag == SE_0_ROTATING_SECTOR)
        return false;
    auto const sec = &sector[f->sect];
    for (int32_t w = sec->wallptr, e = w + sec->wallnum; w < e; w++)
    {
        if (wall[w].nextsector >= 0 && !(wall[w].cstat & 1))
            continue;
        int64_t const ax = wall[w].x, ay = wall[w].y, bx = wall[wall[w].point2].x, by = wall[wall[w].point2].y;
        int64_t const d1 = (bx - ax) * (y1 - ay) - (by - ay) * (x1 - ax);
        int64_t const d2 = (bx - ax) * (y2 - ay) - (by - ay) * (x2 - ax);
        int64_t const d3 = ((int64_t)x2 - x1) * (ay - y1) - ((int64_t)y2 - y1) * (ax - x1);
        int64_t const d4 = ((int64_t)x2 - x1) * (by - y1) - ((int64_t)y2 - y1) * (bx - x1);
        if (((d1 > 0 && d2 < 0) || (d1 < 0 && d2 > 0)) && ((d3 >= 0 && d4 <= 0) || (d3 <= 0 && d4 >= 0)))
            return true;
    }
    return false;
}

// Where a train stands, the fixed nodes of its track are inside the car:
// good places to stand (the car's floor is there now), but the car's walls
// are between them. Whether a fixed node `to` is out of use because of a
// train (inside the clip distance of a wall of the car that a player cannot
// pass), or the way to it from the fixed node `from` (-1: none) crosses
// such a wall. E2L2's shuttle rides once and then stands at the far station
// for good: bots in it started from the track's nodes under it and pushed
// at its pillars and window walls.
bool BotNav_TrainBlocks(int32_t from, int32_t to)
{
    auto const b = &g_nav.nodes[to];
    for (int32_t fi = 0; fi < g_nav.numFrames; fi++)
    {
        auto const f = &g_nav.frames[fi];
        if (sprite[f->sprite].lotag == SE_0_ROTATING_SECTOR || !f->numInner)
            continue;
        int32_t const margin = 640;
        if (b->pos.x < f->bx0 - margin || b->pos.x > f->bx1 + margin || b->pos.y < f->by0 - margin || b->pos.y > f->by1 + margin)
            continue;
        auto const sec = &sector[f->sect];
        if (b->pos.z <= sec->ceilingz || b->pos.z > sec->floorz + (64 << 8))
            continue;  // Over the car's roof, or on another level under the track.
        if (from >= 0 && BotNav_FrameWallBetween(fi, g_nav.nodes[from].pos.x, g_nav.nodes[from].pos.y, b->pos.x, b->pos.y))
            return true;
        for (int32_t w = sec->wallptr, e = w + sec->wallnum; w < e; w++)
        {
            if (wall[w].nextsector >= 0 && !(wall[w].cstat & 1))
                continue;
            int64_t const ax = wall[w].x, ay = wall[w].y, vx = wall[wall[w].point2].x - ax, vy = wall[wall[w].point2].y - ay;
            int64_t const wx = b->pos.x - ax, wy = b->pos.y - ay;
            int64_t const c1 = vx * wx + vy * wy, c2 = vx * vx + vy * vy;
            int64_t const r2 = (int64_t)PLAYER_WALLDIST * PLAYER_WALLDIST;
            bool          close;
            if (c1 <= 0)
                close = wx * wx + wy * wy < r2;
            else if (c1 >= c2)
                close = (wx - vx) * (wx - vx) + (wy - vy) * (wy - vy) < r2;
            else
            {
                int64_t const cr = vx * wy - vy * wx;
                close            = cr * cr < r2 * c2;
            }
            if (close)
                return true;
        }
    }
    return false;
}

bool BotNav_FrameMoving(int32_t f)
{
    return (unsigned)f < (unsigned)g_nav.numFrames && (g_nav.frames[f].omega || g_nav.frames[f].vx || g_nav.frames[f].vy);
}

#define NAV_FRAME_PREDICT_MAX 450  // Ticks: don't trust the motion further than this.

vec2_t BotNav_FramePredict(int32_t fi, vec2_t p, int32_t ticks)
{
    auto const f = &g_nav.frames[fi];
    ticks        = min(ticks, NAV_FRAME_PREDICT_MAX);
    vec2_t r;
    rotatepoint({ f->cx, f->cy }, p, (f->omega * ticks) & 2047, &r);
    return { r.x + f->vx * ticks, r.y + f->vy * ticks };
}

vec2_t BotNav_FrameUnpredict(int32_t fi, vec2_t q, int32_t ticks)
{
    auto const f = &g_nav.frames[fi];
    ticks        = min(ticks, NAV_FRAME_PREDICT_MAX);
    vec2_t r;
    rotatepoint({ f->cx, f->cy }, { q.x - f->vx * ticks, q.y - f->vy * ticks }, (-f->omega * ticks) & 2047, &r);
    return r;
}

void BotNav_UpdateFrames(void)
{
    if (!g_nav.built || !g_nav.numFrames || g_nav.framesTick == gameTick)
        return;
    g_nav.framesTick = gameTick;

    for (int32_t fi = 0; fi < g_nav.numFrames; fi++)
    {
        auto f = &g_nav.frames[fi];
        if (sprite[f->sprite].statnum != STAT_EFFECTOR || sprite[f->sprite].sectnum != f->sect)
        {
            f->omega = f->vx = f->vy = 0;  // Effector gone (killed SE0): the sector stays put.
            continue;
        }

        int32_t const sx = sprite[f->sprite].x, sy = sprite[f->sprite].y;
        int32_t const t3 = actor[f->sprite].t_data[2];
        int32_t const dt = (t3 - f->t3) & 2047;
        int32_t const dz = sector[f->sect].floorz - f->floorz;

        // Motion over the last tick. Rotating sectors (SE0) turn everything,
        // the effector included, around the pivot; trains just translate.
        f->omega = ((t3 - f->lastT3 + 1024) & 2047) - 1024;
        if (sprite[f->sprite].lotag == SE_0_ROTATING_SECTOR && (unsigned)sprite[f->sprite].owner < MAXSPRITES)
        {
            f->cx = sprite[sprite[f->sprite].owner].x, f->cy = sprite[sprite[f->sprite].owner].y;
            f->vx = f->vy = 0;
        }
        else
        {
            f->cx = sx, f->cy = sy;
            f->vx = sx - f->lastSx, f->vy = sy - f->lastSy;
            if (klabs(f->vx) > 1024 || klabs(f->vy) > 1024)
                f->vx = f->vy = 0;  // Warped, not moving.
        }
        f->lastT3 = t3, f->lastSx = sx, f->lastSy = sy;

        for (int32_t k = 0; k < f->numNodes; k++)
        {
            vec2_t r;
            rotatevec({ f->p0[k].x - f->sx, f->p0[k].y - f->sy }, dt, &r);
            auto n   = &g_nav.nodes[f->firstNode + k];
            n->pos.x = sx + r.x;
            n->pos.y = sy + r.y;
            n->pos.z = f->p0[k].z + dz;
        }
        Nav_FrameHash(f->innerHead, f->innerNext, f->inner, f->numInner);
        Nav_FrameBounds(f);

        if (bot_debug >= 2 && (gameTick % 150) == 0)
        {
            int32_t outside = 0;
            for (int32_t k = 0; k < f->numNodes; k++)
                outside += (inside(g_nav.nodes[f->firstNode + k].pos.x, g_nav.nodes[f->firstNode + k].pos.y, f->sect) != 1);
            OSD_Printf("FRAME %d sect %d spr %d lotag %d dt %d move %d %d outside %d/%d inner %d outer %d\n", fi, f->sect, f->sprite, (int)sprite[f->sprite].lotag, dt,
                       sx - f->sx, sy - f->sy, outside, f->numNodes, f->numInner, f->numOuter);
        }
    }
}

// ---- Breakable walls (SE13) ------------------------------------------------
// A crack (CRACK1-4) hit by an explosion, or a C-9 charge (SEENINE/OOZFILTER)
// hit by anything, lights every C-9 with the same hitag; they detonate and set
// off every SE13 with that hitag, which restores its sector's real floor and
// ceiling (actors.cpp, the CRACK / SEENINE code and SE_13_EXPLOSIVE).

static void Nav_MarkBreakables(void)
{
    g_nav.sectBreakTag   = (int16_t *)Xcalloc(numsectors, sizeof(int16_t));
    g_nav.sectBreakOpen  = (int32_t *)Xcalloc(numsectors, sizeof(int32_t));
    g_nav.sectBreakFloor = (int32_t *)Xcalloc(numsectors, sizeof(int32_t));
    for (int32_t i = headspritestat[STAT_EFFECTOR]; i >= 0; i = nextspritestat[i])
        if (sprite[i].lotag == SE_13_EXPLOSIVE && sprite[i].hitag > 0 && (unsigned)sprite[i].sectnum < (unsigned)numsectors
            && actor[i].t_data[2] == 0)
        {
            int16_t const s = sprite[i].sectnum;
            int32_t       ceilz, floorz;
            Nav_BreakOpenHeights(s, &ceilz, &floorz);
            g_nav.sectBreakTag[s]   = sprite[i].hitag + 1;
            g_nav.sectBreakOpen[s]  = floorz - ceilz;
            g_nav.sectBreakFloor[s] = floorz;
        }
}

static void Nav_IndexBreakTriggers(void)
{
    g_nav.numBreakTriggers = 0;
    for (int32_t i = 0; i < MAXSPRITES; i++)
    {
        auto const spr = &sprite[i];
        if (spr->statnum == MAXSTATUS || spr->hitag <= 0)
            continue;
        bool const charge = spr->picnum == SEENINE || spr->picnum == OOZFILTER;
        bool const crack  = spr->picnum >= CRACK1 && spr->picnum <= CRACK4;
        if (!charge && !crack)
            continue;

        bool used = false;
        for (int s = 0; s < numsectors && !used; s++) used = (g_nav.sectBreakTag[s] == spr->hitag + 1);
        if (!used)
            continue;

        g_nav.breakTriggers = (NavBreakTrigger_t *)Xrealloc(g_nav.breakTriggers, (g_nav.numBreakTriggers + 1) * sizeof(NavBreakTrigger_t));
        g_nav.breakTriggers[g_nav.numBreakTriggers++] = { (int16_t)i, spr->hitag, (uint8_t)crack };
    }
}

// Something a bot might set off to open breakable sect: a crack, or a
// charge it can see and hit (small charges spawn hidden: only a crack sets
// them off).
static bool Nav_BreakHasTrigger(int16_t sect)
{
    int32_t const hitag = BotNav_BreakHitag(sect);
    for (int32_t i = 0; i < g_nav.numBreakTriggers; i++)
    {
        auto const t   = &g_nav.breakTriggers[i];
        auto const spr = &sprite[t->sprite];
        if (t->hitag == hitag && (t->explosive || (spr->xrepeat > 0 && !(spr->cstat & 32768) && (spr->cstat & CSTAT_SPRITE_BLOCK_HITSCAN))))
            return true;
    }
    return false;
}

bool BotNav_IsBreakable(int16_t sect)
{
    return g_nav.sectBreakTag && (unsigned)sect < (unsigned)numsectors && g_nav.sectBreakTag[sect];
}

int32_t BotNav_BreakHitag(int16_t sect)
{
    return BotNav_IsBreakable(sect) ? g_nav.sectBreakTag[sect] - 1 : 0;
}

bool BotNav_BreakShut(int16_t sect)
{
    if (!BotNav_IsBreakable(sect))
        return false;
    // Shut while much lower than its blown-open height (which can itself be
    // a crawlspace under standing height), or while its floor is more than a
    // step off the blown-open floor the graph was built on: a raised floor of
    // rubble, where the nodes are at the wrong height (E1L3 176: 24 units,
    // E2L6 205: 88 units).
    bool const sealed = sector[sect].floorz - sector[sect].ceilingz < min(44 << 8, g_nav.sectBreakOpen[sect] / 2);
    bool const raised = klabs(sector[sect].floorz - g_nav.sectBreakFloor[sect]) > PLAYER_STEP_HEIGHT;
    if (!sealed && !raised)
        return false;
    // Already set off (opening): not shut any more.
    for (int32_t i = headspritesect[sect]; i >= 0; i = nextspritesect[i])
        if (sprite[i].statnum == STAT_EFFECTOR && sprite[i].lotag == SE_13_EXPLOSIVE && actor[i].t_data[2] > 0)
            return false;
    return true;
}

bool BotNav_IsSecretArea(int16_t sect)
{
    return g_nav.sectSecretArea && (unsigned)sect < (unsigned)numsectors && g_nav.sectSecretArea[sect];
}

// Trap nodes: places from which no path on foot (no flights, no locks without
// a known switch) leads back to a spawn point in the main component, such as
// a pit, a one-way drop into a closed room, or a lift stuck in its shaft. A* never enters a trap from outside. Rotating
// sectors are joined to the fixed nodes they meet as they turn; trains count as connected.
static void Nav_ComputeTraps(void)
{
    int32_t const n = g_nav.numNodes;
    g_nav.nodeTrap  = (uint8_t *)Xmalloc(max(n, 1));
    if (n <= 0)
        return;

    // Walkable edges (CSR both ways): stored links on foot (no flights, no
    // locks we know no switch for), plus, for rotating sectors (SE0), every
    // pairing of their boundary nodes with the fixed nodes they meet as they
    // turn (the links A* makes up at run time join exactly these).
    // A "locked" moving sector (an ST31 train car with a MASTERSWITCH) is no
    // door: it never shuts, and A* walks on and off it (E2L2 sector 157).
    auto walkable = [](NavLink_t const *l) {
        return l->type != NL_JETPACK
               && !((l->flags & NLF_LOCKED) && BotNav_UnlockSwitch(l->sect) < 0
                    && !(g_nav.sectFrame && (unsigned)l->sect < (unsigned)numsectors && g_nav.sectFrame[l->sect] >= 0));
    };
    // A pair counts only if the run-time links could join it: heights within
    // 20 units (as BotNav_ForEachFramePartnerIn checks), and distances from
    // the pivot within the link reach of each other (turning keeps them).
    auto pivotOf = [](NavFrame_t const *f, int32_t *px, int32_t *py) {
        int32_t const o = sprite[f->sprite].owner;
        if ((unsigned)o < MAXSPRITES && sprite[o].statnum == STAT_EFFECTOR && sprite[o].lotag == SE_1_PIVOT)
            *px = sprite[o].x, *py = sprite[o].y;
        else
            *px = f->cx, *py = f->cy;
    };
    auto framePair = [&](NavFrame_t const *f, int32_t i, int32_t o) {
        auto const a = &g_nav.nodes[i], b = &g_nav.nodes[o];
        if (klabs(a->pos.z - b->pos.z) > (20 << 8))
            return false;
        int32_t px, py;
        pivotOf(f, &px, &py);
        int32_t const ra = Nav_Dist2D(a->pos.x - px, a->pos.y - py), rb = Nav_Dist2D(b->pos.x - px, b->pos.y - py);
        return klabs(ra - rb) <= 224;  // BOTPATH_FRAME_LINK
    };
    // SE30 trains shuttle between two locators in their track sector
    // (A_FindLocator in actors.cpp: lotag 0 and 1, in the sector in t_data[0])
    // and stop next to them. A train translates without turning, so at a stop
    // each of its nodes sits at its position now plus (locator - effector).
    // There it pairs with the fixed nodes the run-time links would join it to.
    auto trainStops = [&](auto fn) {
        for (int32_t fi = 0; fi < g_nav.numFrames; fi++)
        {
            auto const f  = &g_nav.frames[fi];
            auto const se = &sprite[f->sprite];
            if (se->lotag != SE_30_TWO_WAY_TRAIN)
                continue;
            int32_t const track = actor[f->sprite].t_data[0];
            for (int32_t stop = 0; stop < 2; stop++)
            {
                int32_t loc = -1;
                for (int32_t j = headspritestat[STAT_LOCATOR]; j >= 0 && loc < 0; j = nextspritestat[j])
                    if (sprite[j].sectnum == track && sprite[j].lotag == stop)
                        loc = j;
                if (loc < 0)
                    continue;
                int32_t const offX = sprite[loc].x - se->x, offY = sprite[loc].y - se->y;
                for (int32_t a = 0; a < f->numInner; a++)
                {
                    int32_t const i = f->inner[a];
                    auto const    ni = &g_nav.nodes[i];
                    if (g_nav.sectFrame[ni->sect] != fi)
                        continue;
                    int32_t const qx = ni->pos.x + offX, qy = ni->pos.y + offY;
                    for (int32_t cy = -1; cy <= 1; cy++)
                        for (int32_t cx = -1; cx <= 1; cx++)
                            for (int32_t e = f->outerHead[BotNav_FrameHashKey(qx + cx * 256, qy + cy * 256)]; e >= 0; e = f->outerNext[e])
                            {
                                int32_t const o = f->outer[e];
                                auto const    m = &g_nav.nodes[o];
                                if (g_nav.sectFrame[m->sect] >= 0 || klabs(m->pos.z - ni->pos.z) > (20 << 8))
                                    continue;
                                int32_t const dx = m->pos.x - qx, dy = m->pos.y - qy;
                                if (klabs(dx) <= 224 && klabs(dy) <= 224 && Nav_Dist2D(dx, dy) <= 224  // BOTPATH_FRAME_LINK
                                    && !BotNav_FrameWallBetween(fi, ni->pos.x, ni->pos.y, m->pos.x - offX, m->pos.y - offY))
                                    fn(i, o);
                            }
                }
            }
        }
    };

    int32_t numExtra = 0;
    for (int32_t fi = 0; fi < g_nav.numFrames; fi++)
    {
        auto const f = &g_nav.frames[fi];
        if (sprite[f->sprite].lotag != SE_0_ROTATING_SECTOR)
            continue;
        for (int32_t a = 0; a < f->numInner; a++)
            if (g_nav.sectFrame[g_nav.nodes[f->inner[a]].sect] == fi)
                for (int32_t b = 0; b < f->numOuter; b++)
                    if (g_nav.sectFrame[g_nav.nodes[f->outer[b]].sect] != fi && framePair(f, f->inner[a], f->outer[b]))
                        numExtra += 2;
    }
    trainStops([&](int32_t, int32_t) { numExtra += 2; });
    int32_t const maxEdges = g_nav.numLinks + numExtra;
    int32_t      *eFrom = (int32_t *)Xmalloc(max(maxEdges, 1) * sizeof(int32_t));
    int32_t      *eTo   = (int32_t *)Xmalloc(max(maxEdges, 1) * sizeof(int32_t));
    // Per edge: 1 + the sector of a lock that opens only from its other
    // side (linkLockFar), else 0.
    int16_t *eLock = (int16_t *)Xcalloc(max(maxEdges, 1), sizeof(int16_t));
    int32_t  ne    = 0;
    for (int32_t i = 0; i < n; i++)
    {
        auto const nd = &g_nav.nodes[i];
        for (int32_t l = nd->firstLink, le = l + nd->numLinks; l < le; l++)
            if (walkable(&g_nav.links[l]))
            {
                if ((g_nav.links[l].flags & NLF_LOCKED) && g_nav.linkLockFar && (g_nav.linkLockFar[l >> 3] & (1 << (l & 7))))
                    eLock[ne] = g_nav.links[l].sect + 1;
                eFrom[ne] = i, eTo[ne] = g_nav.links[l].to, ne++;
            }
    }
    for (int32_t fi = 0; fi < g_nav.numFrames; fi++)
    {
        auto const f = &g_nav.frames[fi];
        if (sprite[f->sprite].lotag != SE_0_ROTATING_SECTOR)
            continue;
        for (int32_t a = 0; a < f->numInner; a++)
        {
            int32_t const i = f->inner[a];
            if (g_nav.sectFrame[g_nav.nodes[i].sect] != fi)
                continue;
            for (int32_t b = 0; b < f->numOuter; b++)
            {
                int32_t const o = f->outer[b];
                if (g_nav.sectFrame[g_nav.nodes[o].sect] == fi || !framePair(f, i, o))
                    continue;
                eFrom[ne] = i, eTo[ne] = o, ne++;
                eFrom[ne] = o, eTo[ne] = i, ne++;
            }
        }
    }
    trainStops([&](int32_t i, int32_t o) {
        eFrom[ne] = i, eTo[ne] = o, ne++;
        eFrom[ne] = o, eTo[ne] = i, ne++;
    });
    int32_t *fstart = (int32_t *)Xcalloc(n + 1, sizeof(int32_t)), *fto = (int32_t *)Xmalloc(max(ne, 1) * sizeof(int32_t));
    int32_t *start  = (int32_t *)Xcalloc(n + 1, sizeof(int32_t)), *from = (int32_t *)Xmalloc(max(ne, 1) * sizeof(int32_t));
    for (int32_t e = 0; e < ne; e++) fstart[eFrom[e] + 1]++, start[eTo[e] + 1]++;
    for (int32_t i = 0; i < n; i++) fstart[i + 1] += fstart[i], start[i + 1] += start[i];
    int32_t *ffill = (int32_t *)Xmalloc((n + 1) * sizeof(int32_t)), *fill = (int32_t *)Xmalloc((n + 1) * sizeof(int32_t));
    Bmemcpy(ffill, fstart, (n + 1) * sizeof(int32_t));
    Bmemcpy(fill, start, (n + 1) * sizeof(int32_t));
    int16_t *fromLock = (int16_t *)Xmalloc(max(ne, 1) * sizeof(int16_t));
    for (int32_t e = 0; e < ne; e++) fto[ffill[eFrom[e]]++] = eTo[e], fromLock[fill[eTo[e]]] = eLock[e], from[fill[eTo[e]]++] = eFrom[e];
    Xfree(eFrom), Xfree(eTo), Xfree(eLock), Xfree(ffill), Xfree(fill);

    uint8_t *reach = g_nav.nodeTrap;  // Filled with "reaches main", inverted below.
    Bmemset(reach, 0, n);
    int32_t *queue = (int32_t *)Xmalloc(n * sizeof(int32_t));
    int32_t  head = 0, tail = 0;
    // Seeds: the spawn points in the main component (a pit whose only way out
    // is a jetpack flight is in the main component, but cannot walk back to
    // a spawn), and the nodes of trains, which may stop next to any doorway.
    // An SE30 train outside the main component is no seed: its locator stops
    // are edges (above), so a region whose trains go nowhere better is a trap
    // (E2L4: two trains at the bottom of a plasma pit kept a region with
    // three spawns and no way out from counting as one). With no spawn
    // there, the whole main component.
    for (int32_t i = 0; i < g_numPlayerSprites; i++)
    {
        vec3_t        pos  = g_playerSpawnPoints[i].pos;
        int32_t const node = BotNav_NearestNode(&pos, g_playerSpawnPoints[i].sectnum, 512);
        if (node >= 0 && !reach[node] && g_nav.nodes[node].component == g_nav.mainComponent)
            reach[node] = 1, queue[tail++] = node;
    }
    bool const    noSpawn       = (tail == 0);
    int32_t const numSpawnSeeds = tail;
    for (int32_t i = 0; i < n; i++)
    {
        int32_t const fi    = BotNav_NodeFrame(i);
        bool const    train = fi >= 0 && sprite[g_nav.frames[fi].sprite].lotag != SE_0_ROTATING_SECTOR
                           && (sprite[g_nav.frames[fi].sprite].lotag != SE_30_TWO_WAY_TRAIN || g_nav.nodes[i].component == g_nav.mainComponent);
        if (((noSpawn && g_nav.nodes[i].component == g_nav.mainComponent) || train) && !reach[i])
            reach[i] = 1, queue[tail++] = i;
    }
    int32_t const numSeeds = tail;
    while (head < tail)
    {
        int32_t const v = queue[head++];
        for (int32_t k = start[v]; k < start[v + 1]; k++)
            if (!reach[from[k]])
                reach[from[k]] = 1, queue[tail++] = from[k];
    }

    // Shut in: nodes that are no trap, but whose every way back passes a
    // lock that opens only from its other side (E2L1: a spawn drops players
    // into a pool behind force fields, and the fields' switches are out in
    // the base). Each gets one such lock: the same flood without those links,
    // then back from each link that crosses out of what it left over. That
    // flood starts from one spawn only, the one most of the map can get back
    // to: a spawn room behind doors that open only from outside is shut in
    // too, for all it holds a spawn (E2L6's room 324).
    g_nav.nodeShutBy   = (int16_t *)Xmalloc(n * sizeof(int16_t));
    g_nav.nodeShutGate = (int32_t *)Xmalloc(n * sizeof(int32_t));
    {
        uint8_t *open   = (uint8_t *)Xcalloc(n, 1);
        int32_t *queue2 = (int32_t *)Xmalloc(n * sizeof(int32_t));
        int32_t  h2 = 0, t2 = 0, shutIn = 0;
        for (int32_t i = 0; i < n; i++) g_nav.nodeShutBy[i] = -1, g_nav.nodeShutGate[i] = -1;
        // only < 0: from every seed (a map with no spawn in its main part).
        auto flood = [&](int32_t only)
        {
            Bmemset(open, 0, n);
            h2 = t2 = 0;
            for (int32_t k = 0; k < numSeeds; k++)
                if (only < 0 || k == only || k >= numSpawnSeeds)
                    open[queue[k]] = 1, queue2[t2++] = queue[k];
            while (h2 < t2)
            {
                int32_t const v = queue2[h2++];
                for (int32_t k = start[v]; k < start[v + 1]; k++)
                    if (!fromLock[k] && !open[from[k]])
                        open[from[k]] = 1, queue2[t2++] = from[k];
            }
            return t2;
        };
        int32_t core = -1, coreCount = -1;
        for (int32_t k = 0; k < numSpawnSeeds; k++)
        {
            int32_t const count = flood(k);
            if (count > coreCount)
                coreCount = count, core = k;
        }
        flood(core);
        h2 = t2 = 0;
        for (int32_t v = 0; v < n; v++)
        {
            if (!open[v])
                continue;
            for (int32_t k = start[v]; k < start[v + 1]; k++)
            {
                int32_t const u = from[k];
                if (fromLock[k] && reach[u] && !open[u] && g_nav.nodeShutBy[u] < 0)
                    g_nav.nodeShutBy[u] = fromLock[k] - 1, g_nav.nodeShutGate[u] = u, queue2[t2++] = u, shutIn++;
            }
        }
        while (h2 < t2)
        {
            int32_t const v = queue2[h2++];
            for (int32_t k = start[v]; k < start[v + 1]; k++)
            {
                int32_t const u = from[k];
                if (!fromLock[k] && reach[u] && !open[u] && g_nav.nodeShutBy[u] < 0)
                    g_nav.nodeShutBy[u] = g_nav.nodeShutBy[v], g_nav.nodeShutGate[u] = g_nav.nodeShutGate[v], queue2[t2++] = u, shutIn++;
            }
        }
        Xfree(open), Xfree(queue2);
        if (shutIn)
            LOG_F(INFO, "BotNav: %d nodes are shut in behind locks that open only from outside", shutIn);
        if (shutIn && bot_debug)
            for (int16_t s = 0; s < numsectors; s++)
            {
                int32_t count = 0, gate = -1;
                for (int32_t i = 0; i < n; i++)
                    if (g_nav.nodeShutBy[i] == s)
                        count++, gate = g_nav.nodeShutGate[i];
                if (count)
                    OSD_Printf("nav: %d nodes shut in behind sect %d (lotag %d), a gate node %d in sect %d\n", count, s, (int)sector[s].lotag, gate,
                               gate >= 0 ? g_nav.nodes[gate].sect : -1);
            }
    }
    Xfree(fromLock);
    int32_t traps = 0;
    for (int32_t i = 0; i < n; i++) reach[i] = !reach[i], traps += reach[i];

    // Trap regions: the strongly connected parts of the trap nodes over the
    // walkable edges (every spot of a region can be walked to from every
    // other), so a trapped bot patrols only where it can get to.
    g_nav.trapRegion = (int32_t *)Xmalloc(n * sizeof(int32_t));
    for (int32_t i = 0; i < n; i++) g_nav.trapRegion[i] = -1;
    int32_t  regions  = 0;
    int32_t *order    = (int32_t *)Xmalloc(n * sizeof(int32_t));
    int32_t *edgeIdx  = (int32_t *)Xmalloc(n * sizeof(int32_t));
    uint8_t *visited  = (uint8_t *)Xcalloc(n, 1);
    int32_t  numOrder = 0;
    // Pass 1: post-order of an iterative DFS over trap nodes (queue as stack).
    for (int32_t root = 0; root < n; root++)
    {
        if (!reach[root] || visited[root])
            continue;
        int32_t sp    = 0;
        queue[sp++]   = root;
        visited[root] = 1;
        edgeIdx[root] = fstart[root];
        while (sp > 0)
        {
            int32_t const cur = queue[sp - 1];
            if (edgeIdx[cur] < fstart[cur + 1])
            {
                int32_t const to = fto[edgeIdx[cur]++];
                if (reach[to] && !visited[to])
                    visited[to] = 1, edgeIdx[to] = fstart[to], queue[sp++] = to;
            }
            else
                order[numOrder++] = cur, sp--;
        }
    }
    // Pass 2: flood the reversed edges in reverse post-order.
    for (int32_t k = numOrder - 1; k >= 0; k--)
    {
        int32_t const root = order[k];
        if (g_nav.trapRegion[root] >= 0)
            continue;
        int32_t sp             = 0;
        queue[sp++]            = root;
        g_nav.trapRegion[root] = regions;
        while (sp > 0)
        {
            int32_t const cur = queue[--sp];
            for (int32_t e = start[cur]; e < start[cur + 1]; e++)
                if (reach[from[e]] && g_nav.trapRegion[from[e]] < 0)
                    g_nav.trapRegion[from[e]] = regions, queue[sp++] = from[e];
        }
        regions++;
    }
    Xfree(order), Xfree(edgeIdx), Xfree(visited);

    // Per region: its size, and the fuel of the cheapest way out by jetpack
    // (INT32_MAX: none, e.g. a roofed pit). A flight straight out of the
    // traps; then routes through other trap regions (a hop to an inner ledge,
    // a drop into a lower pit): a route costs its dearest flight, as A*
    // checks fuel per flight.
    g_nav.numTrapRegions = regions;
    g_nav.trapRegionSize = (int32_t *)Xcalloc(max(regions, 1), sizeof(int32_t));
    g_nav.trapExitFuel   = (int32_t *)Xmalloc(max(regions, 1) * sizeof(int32_t));
    for (int32_t r = 0; r < regions; r++) g_nav.trapExitFuel[r] = INT32_MAX;
    for (int32_t i = 0; i < n; i++)
    {
        int32_t const r = g_nav.trapRegion[i];
        if (r < 0)
            continue;
        g_nav.trapRegionSize[r]++;
        auto const nd = &g_nav.nodes[i];
        for (int32_t l = nd->firstLink, le = l + nd->numLinks; l < le; l++)
            if (g_nav.links[l].type == NL_JETPACK && g_nav.trapRegion[g_nav.links[l].to] < 0)
                g_nav.trapExitFuel[r] = min<int32_t>(g_nav.trapExitFuel[r], g_nav.links[l].damage);
    }
    for (int32_t pass = 0; pass < regions; pass++)
    {
        bool changed = false;
        for (int32_t i = 0; i < n; i++)
        {
            int32_t const r = g_nav.trapRegion[i];
            if (r < 0)
                continue;
            auto relax = [&](int32_t to, int32_t hop) {
                int32_t const q = g_nav.trapRegion[to];
                if (q < 0 || q == r || g_nav.trapExitFuel[q] == INT32_MAX)
                    return;
                int32_t const via = max(hop, g_nav.trapExitFuel[q]);
                if (via < g_nav.trapExitFuel[r])
                    g_nav.trapExitFuel[r] = via, changed = true;
            };
            auto const nd = &g_nav.nodes[i];
            for (int32_t l = nd->firstLink, le = l + nd->numLinks; l < le; l++)  // Flights.
                if (g_nav.links[l].type == NL_JETPACK)
                    relax(g_nav.links[l].to, g_nav.links[l].damage);
            for (int32_t e = fstart[i]; e < fstart[i + 1]; e++)  // On foot.
                relax(fto[e], 0);
        }
        if (!changed)
            break;
    }
    Xfree(queue), Xfree(fstart), Xfree(fto), Xfree(start), Xfree(from);
    LOG_F(INFO, "BotNav: %d trap nodes in %d regions (no way back to the main component on foot)", traps, regions);
}

// The sector of a lock that shuts this node in and opens only from its other
// side, else -1 (the lock may be open now).
int16_t BotNav_ShutBy(int32_t node)
{
    return (g_nav.nodeShutBy && (unsigned)node < (unsigned)g_nav.numNodes) ? g_nav.nodeShutBy[node] : -1;
}

// The node just inside that lock: where someone from outside comes in.
int32_t BotNav_ShutGate(int32_t node)
{
    return (g_nav.nodeShutGate && (unsigned)node < (unsigned)g_nav.numNodes) ? g_nav.nodeShutGate[node] : -1;
}

bool BotNav_IsTrap(int32_t node)
{
    return g_nav.nodeTrap && (unsigned)node < (unsigned)g_nav.numNodes && g_nav.nodeTrap[node];
}

// Floors that an activator moves between two heights with room to stand at
// both (twostate.py: 44 groups on 20 maps) are no doors: the graph is built
// with them where the map has them, and once a switch has moved one, its
// nodes were at the old height. E1L4's dock (the water in 333, 45, 1 and
// 334, raised 136 units by the dip switches in 116 and 303): bots waded over
// their nodes and reached none of them, 44 dumb seconds in a match. The
// nodes that stand on such a floor follow it (BotNav_UpdateFloats). The
// links stay as built: what the other state opens is not known (the dock's
// ledges, 4 and 8 units over the raised water), what it shuts is found the
// hard way.
static void Nav_IndexFloats(void)
{
    g_nav.numFloats = 0;
    for (int32_t s = 0; s < numsectors && g_nav.numFloats < NAV_MAX_FLOATS; s++)
    {
        int32_t curF, curC, togF, togC;
        // A sector that turns or travels has its nodes moved by its frame.
        if (!g_nav.sectNumNodes[s] || (g_nav.sectFrame && g_nav.sectFrame[s] >= 0) || BotNav_IsSEDoor(s) || BotNav_IsOneShot(s) || BotNav_IsLift(s)
            || Nav_IsDoorSector(s) || !Nav_MoverStates((int16_t)s, &curF, &curC, &togF, &togC) || togF == curF)
            continue;
        // Only what a switch can move back: a floor a MASTERSWITCH moves once
        // comes level with other floors for good, and the links that go with
        // that are not in the graph (E3L9's pit 7 with a spawn in it rises 508
        // units into the arena's floor: a bot on it starts from the arena's
        // nodes around it only while the pit's own are far below).
        bool activated = false;
        for (int32_t i = headspritesect[s]; i >= 0 && !activated; i = nextspritesect[i])
            activated = sprite[i].picnum == ACTIVATOR || sprite[i].picnum == ACTIVATORLOCKED;
        if (!activated)
            continue;
        int32_t count = 0;
        for (int32_t i = g_nav.sectFirstNode[s], e = i + g_nav.sectNumNodes[s]; i < e; i++)
        {
            auto const n = &g_nav.nodes[i];
            if (!(n->flags & NNF_LIFT) && klabs(n->pos.z - getflorzofslope((int16_t)s, n->pos.x, n->pos.y)) <= (2 << 8))
                n->flags |= NNF_FLOAT, count++;
        }
        if (!count)
            continue;
        g_nav.floatSect[g_nav.numFloats] = (int16_t)s;
        g_nav.floatZ[g_nav.numFloats++]  = sector[s].floorz;
        if (bot_debug)
            OSD_Printf("nav: sect %d has a floor at %d or %d: %d nodes follow it\n", s, curF, togF, count);
    }
}

// Once per tick, before any bot thinks: the nodes on a two-state floor stand
// where the floor is (Nav_IndexFloats). Sector heights are the same on every
// peer, so the graph stays the same on every peer.
void BotNav_UpdateFloats(void)
{
    if (!g_nav.built)
        return;
    for (int32_t k = 0; k < g_nav.numFloats; k++)
    {
        int16_t const s = g_nav.floatSect[k];
        int32_t const d = sector[s].floorz - g_nav.floatZ[k];
        if (!d)
            continue;
        for (int32_t i = g_nav.sectFirstNode[s], e = i + g_nav.sectNumNodes[s]; i < e; i++)
            if (g_nav.nodes[i].flags & NNF_FLOAT)
                g_nav.nodes[i].pos.z += d;
        g_nav.floatZ[k] = sector[s].floorz;
    }
}

// Secret areas and a reachable target node for each (after components).
static void Nav_IndexSecrets(void)
{
    g_nav.sectSecretArea = (uint8_t *)Xcalloc(numsectors, 1);
    g_nav.secretNodes    = (int32_t *)Xmalloc(numsectors * sizeof(int32_t));
    g_nav.secretNeedsJet = (uint8_t *)Xcalloc(numsectors, 1);
    g_nav.numSecretNodes = 0;

    // Nodes reachable from a spawn without flying.
    uint8_t *foot  = (uint8_t *)Xcalloc(max(g_nav.numNodes, 1), 1);
    int32_t *queue = (int32_t *)Xmalloc(max(g_nav.numNodes, 1) * sizeof(int32_t));
    int32_t  head = 0, tail = 0;
    for (int32_t i = 0; i < g_numPlayerSprites; i++)
    {
        vec3_t        pos  = g_playerSpawnPoints[i].pos;
        int32_t const node = BotNav_NearestNode(&pos, g_playerSpawnPoints[i].sectnum, 512);
        if (node >= 0 && !foot[node])
            foot[node] = 1, queue[tail++] = node;
    }
    while (head < tail)
    {
        auto const nd = &g_nav.nodes[queue[head++]];
        for (int32_t l = nd->firstLink, le = l + nd->numLinks; l < le; l++)
        {
            auto const link = &g_nav.links[l];
            // No flights, and no locks we know no switch for (as the reach stats).
            if (link->type == NL_JETPACK || foot[link->to] || ((link->flags & NLF_LOCKED) && BotNav_UnlockSwitch(link->sect) < 0))
                continue;
            foot[link->to] = 1, queue[tail++] = link->to;
        }
    }
    Xfree(queue);

    for (int16_t s = 0; s < numsectors; s++)
    {
        if ((uint16_t)sector[s].lotag != 32767)
            continue;
        g_nav.sectSecretArea[s] = 1;
        for (int32_t w = sector[s].wallptr, we = w + sector[s].wallnum; w < we; w++)
            if (wall[w].nextsector >= 0)
                g_nav.sectSecretArea[wall[w].nextsector] = 1;

        // Target: a main-component node in the secret sector, else in a
        // neighbour; in each, one reachable on foot if there is one (a ledge
        // secret stays a flying target, not the floor beside it).
        int32_t best = -1;
        for (int32_t pass = 0; pass < 2 && best < 0; pass++)
            for (int32_t onFoot = 1; onFoot >= 0 && best < 0; onFoot--)
                for (int32_t w = sector[s].wallptr, we = w + sector[s].wallnum; w < we && best < 0; w++)
                {
                    int16_t const ns = pass ? wall[w].nextsector : s;
                    if (ns < 0)
                        continue;
                    for (int32_t i = g_nav.sectFirstNode[ns], ie = i + g_nav.sectNumNodes[ns]; i < ie; i++)
                        if (g_nav.nodes[i].component == g_nav.mainComponent && !(g_nav.nodes[i].flags & NNF_ORPHAN) && !BotNav_IsTrap(i) && (!onFoot || foot[i]))
                        {
                            best = i;
                            break;
                        }
                    if (!pass)
                        break;  // The secret sector itself is checked once.
                }
        if (best >= 0)
        {
            g_nav.secretNeedsJet[g_nav.numSecretNodes] = !foot[best];
            g_nav.secretNodes[g_nav.numSecretNodes++]  = best;
        }
    }
    // Kept: where a bot without fuel can go (BotNav_OnFoot).
    Xfree(g_nav.nodeFoot);
    g_nav.nodeFoot = foot;

    int32_t jet = 0;
    for (int32_t k = 0; k < g_nav.numSecretNodes; k++) jet += g_nav.secretNeedsJet[k];
    LOG_F(INFO, "BotNav: %d secret targets, %d only by flying", g_nav.numSecretNodes, jet);
}

// A fence on a floor that moves: bars or a pane (a blocking wall sprite)
// standing on an SE31 floor go down or up with it (HandleSE31 carries what
// stands in its sector). With its sprites moved by dz, is a fence across the
// height band of a player standing on a neighbour's floor (clipmove's
// test)? E2L2 232: a strip 128 wide down
// the middle of a passage, a fence 76 units high on it, which a switch sinks
// into the floor; the strip is narrower than a player, who walks over it.
static bool Nav_FenceBlocks(int16_t s, int32_t dz)
{
    // Only the neighbours a player walks on: not the slot a strip sinks into
    // (E1L5 189, 32 units wide and 64 deep, beside strip 187).
    int32_t curF, curC, togF, togC;
    Nav_MoverStates(s, &curF, &curC, &togF, &togC);
    int32_t const low = max(curF, togF), high = min(curF, togF);
    for (int32_t w = sector[s].wallptr, we = w + sector[s].wallnum; w < we; w++)
    {
        int16_t const ns = wall[w].nextsector;
        if (ns < 0 || (low - high > PLAYER_STEP_HEIGHT && sector[ns].floorz >= low))
            continue;
        int32_t const eye = sector[ns].floorz - NAV_EYE_STAND;
        for (int32_t i = headspritesect[s]; i >= 0; i = nextspritesect[i])
        {
            auto const spr = &sprite[i];
            if ((spr->cstat & (CSTAT_SPRITE_BLOCK | CSTAT_SPRITE_ALIGNMENT_MASK)) != (CSTAT_SPRITE_BLOCK | CSTAT_SPRITE_ALIGNMENT_WALL) || spr->zvel != 0)
                continue;
            int32_t       height;
            int32_t const bottom = spr->z + dz + spriteheightofs(i, &height, 1);
            if (eye > bottom - height - PLAYER_STEP_HEIGHT && eye < bottom + (4 << 8))
                return true;
        }
    }
    return false;
}

// Is the sector's floor at floorZ more than a step over a neighbour's?
static bool Nav_FloorBlocks(int16_t s, int32_t floorZ)
{
    for (int32_t w = sector[s].wallptr, we = w + sector[s].wallnum; w < we; w++)
        if (wall[w].nextsector >= 0 && floorZ < sector[wall[w].nextsector].floorz - PLAYER_STEP_HEIGHT)
            return true;
    return false;
}

// Before sampling: SE31/SE32 movers whose sector is shut in one of its two
// states. A floor mover and a ceiling mover often open one sector together
// (E2L2's doors 73-77 meet at mid-height and part both ways).
static void Nav_MarkSEDoors(void)
{
    g_nav.sectSEDoor = (uint8_t *)Xcalloc(numsectors, sizeof(uint8_t));
    g_nav.sectFenceZ = (int32_t *)Xcalloc(numsectors, sizeof(int32_t));
    for (int16_t s = 0; s < numsectors; s++)
    {
        int32_t curF, curC, togF, togC;
        if (!Nav_MoverStates(s, &curF, &curC, &togF, &togC))
            continue;
        int32_t const shut = min(curF - curC, togF - togC), open = max(curF - curC, togF - togC);
        if (shut < NAV_HEADROOM_STAND && open >= NAV_HEADROOM_STAND + (8 << 8))
            g_nav.sectSEDoor[s] = 1;
        else if (shut >= NAV_HEADROOM_STAND)
        {
            // A fence door: in the way in one state only. Its switch can
            // send it back, so it needs an activator.
            bool activator = false;
            for (int32_t i = headspritesect[s]; i >= 0; i = nextspritesect[i]) activator |= sprite[i].picnum == ACTIVATOR;
            // In the way in one state, and nothing in the way in the other.
            bool const curBlocks = Nav_FenceBlocks(s, 0), togBlocks = Nav_FenceBlocks(s, togF - curF);
            if (activator && curBlocks != togBlocks && !Nav_FloorBlocks(s, curBlocks ? togF : curF))
            {
                g_nav.sectSEDoor[s] = 2;
                g_nav.sectFenceZ[s] = curBlocks ? togF : curF;
                if (bot_debug)
                    OSD_Printf("nav: fence door sect %d: floor %d now, out of the way at %d\n", s, curF, g_nav.sectFenceZ[s]);
            }
        }
    }
}

// Whether anything a player can set off fires this lotag: a switch (or door
// tile) or a touchplate.
static bool Nav_LotagHasTrigger(int32_t lotag)
{
    if (lotag == 0 || (uint16_t)lotag == 65535)
        return false;
    for (int16_t w = 0; w < numwalls; w++)
        if (wall[w].lotag == lotag && (Nav_IsSwitchPic(wall[w].picnum) || Nav_IsSwitchPic(wall[w].overpicnum) || (lotag > 0 && CheckDoorTile(wall[w].picnum))))
            return true;
    for (int32_t i = 0; i < MAXSPRITES; i++)
        if (sprite[i].statnum != MAXSTATUS && sprite[i].lotag == lotag && (Nav_IsSwitchPic(sprite[i].picnum) || sprite[i].picnum == TOUCHPLATE))
            return true;
    return false;
}

// Before sampling: floors that give way for good. A touchplate holds its
// sector's floor at its own height and lets it sink to the map's height when
// pressed; one that fires once (hitag 1) leaves it there. An SE2 earthquake
// holds its sector's floor flat until a MASTERSWITCH in the sector starts it,
// then tilts it toward the map's slope, 16 a tick for 95 ticks, and deletes
// itself. E2L8's corridor 538/539 is both: a level floor that becomes a ramp
// down into the caves 540/541 once a player steps on it. The graph is built
// with such floors where they end up. No lock: the plate's own sector is
// walked into to set it off, and it sinks under the player.
static void Nav_SettleQuakes(void)
{
    if (navNumQuakes)
        return;
    for (int16_t s = 0; s < numsectors; s++)
    {
        auto const sec    = &sector[s];
        int32_t    fz     = sec->floorz;
        int32_t    hei    = sec->floorheinum;
        bool       master = false;
        // A room with movers of its own is a door or a one-shot room: its
        // heights are theirs (E3L5 35, E3L6 143: SE31, plate and switch in one).
        bool const door = Nav_IsDoorSector(s);
        for (int32_t i = headspritesect[s]; i >= 0; i = nextspritesect[i]) master |= sprite[i].picnum == MASTERSWITCH && Nav_LotagHasTrigger(sprite[i].lotag);
        for (int32_t i = headspritesect[s]; i >= 0; i = nextspritesect[i])
        {
            auto const spr = &sprite[i];
            if (spr->picnum == TOUCHPLATE && spr->statnum == STAT_STANDABLE && spr->hitag == 1 && sec->lotag != ST_1_ABOVE_WATER && sec->lotag != ST_2_UNDERWATER
                && actor[i].t_data[2] > fz && !door)
                fz = actor[i].t_data[2];
            else if (master && spr->picnum == SECTOREFFECTOR && spr->statnum == STAT_EFFECTOR && spr->lotag == SE_2_EARTHQUAKE && (sec->floorstat & 2))
            {
                int32_t const goal = actor[i].t_data[5];
                for (int32_t k = 0; k < 95 && hei != goal; k++) hei = (klabs(hei - goal) < 8) ? goal : hei + (ksgn(goal - hei) << 4);
            }
        }
        if (fz == sec->floorz && hei == sec->floorheinum)
            continue;
        navQuakes                      = (NavQuake_t *)Xrealloc(navQuakes, (navNumQuakes + 1) * sizeof(NavQuake_t));
        navQuakes[navNumQuakes].sect   = s;
        navQuakes[navNumQuakes].heinum = sec->floorheinum;
        navQuakes[navNumQuakes].floorz = (fz != sec->floorz) ? sec->floorz : INT32_MAX;
        navNumQuakes++;
        if (bot_debug)
            OSD_Printf("nav: sect %d gives way: floor %d -> %d, slope %d -> %d\n", s, (int)sec->floorz, fz, (int)(int16_t)sec->floorheinum, hei);
        Nav_CarrySprites(s, fz - sec->floorz);
        sec->floorz      = fz;
        sec->floorheinum = (int16_t)hei;
    }
}

// Before sampling: rooms an SE31/SE32 moves once, for good. A MASTERSWITCH
// starts its sector's movers and deletes itself (actors.cpp), so the room
// stays where they take it: E2L2's room 138 drops 128 units when a player
// steps on a touchplate in 165, 191 or 245, and then joins them. The graph is
// built with the room there; its links are remote-door links (the touchplate
// or switch opens them) that stay shut until it arrives. Rooms the movers shut
// are SE doors instead, and an ACTIVATOR can run the movers again and again.
static void Nav_MarkOneShot(void)
{
    g_nav.sectOneShot  = (uint8_t *)Xcalloc(numsectors, sizeof(uint8_t));
    g_nav.sectOneShotZ = (int32_t *)Xcalloc(numsectors * 2, sizeof(int32_t));
    for (int16_t s = 0; s < numsectors; s++)
    {
        // Water that rises once is a one-shot room whatever its heights
        // before: E1L4's submarine floods when a player first stands in it
        // (touchplate 122), the surface rooms' floors rise to 30 units under
        // their ceilings and the water under them goes from 112 units deep
        // (16 in the strips 57-59 under the hatch) to the rooms' full height.
        bool const water = sector[s].lotag == ST_1_ABOVE_WATER || sector[s].lotag == ST_2_UNDERWATER;
        if (water ? false : (sector[s].lotag != 0 || BotNav_IsSEDoor(s)))
            continue;
        int32_t curF, curC, fz, cz;
        if (!Nav_MoverStates(s, &curF, &curC, &fz, &cz) || (fz == curF && cz == curC))
            continue;
        if (water && fz - cz < NAV_HEADROOM_CROUCH)
            continue;
        // The first run takes every mover to its other height.
        int32_t master    = -1;
        bool    activated = false;
        for (int32_t i = headspritesect[s]; i >= 0; i = nextspritesect[i])
            if (sprite[i].picnum == ACTIVATOR || sprite[i].picnum == ACTIVATORLOCKED)
                activated = true;
            else if (sprite[i].picnum == MASTERSWITCH)
                master = i;
        if (master < 0 || activated || !Nav_LotagHasTrigger(sprite[master].lotag))
            continue;
        g_nav.sectSEDoor[s]           = 0;
        g_nav.sectOneShot[s]          = 1;
        g_nav.sectOneShotZ[s * 2]     = fz;
        g_nav.sectOneShotZ[s * 2 + 1] = cz;
    }
}

bool BotNav_IsRemoteDoor(int16_t sect)
{
    return g_nav.sectRemote && (unsigned)sect < (unsigned)numsectors && g_nav.sectRemote[sect];
}

int32_t BotNav_RemoteLotag(int16_t sect)
{
    return g_nav.sectRemoteLotag && (BotNav_IsRemoteDoor(sect) || BotNav_BridgeSE(sect) >= 0) ? g_nav.sectRemoteLotag[sect] : 0;
}

int32_t BotNav_LockLotag(int16_t sect)
{
    return (g_nav.sectLockLotag && (unsigned)sect < (unsigned)numsectors) ? g_nav.sectLockLotag[sect] : 0;
}

static void Nav_DebugPuzzles(void)
{
    for (int s = 0; s < numsectors; s++)
    {
        bool const remote = BotNav_IsRemoteDoor(s);
        if (!remote && (!(sector[s].lotag & 16384) || (uint16_t)sector[s].lotag >= 32767))
            continue;
        OSD_Printf("%s sect %d lotag %d hitag %d unlock %d:", remote ? "remote" : "locked", s, (int)sector[s].lotag, (int)sector[s].hitag, g_nav.sectUnlockSwitch[s]);
        for (int32_t i = headspritesect[s]; i >= 0; i = nextspritesect[i])
            OSD_Printf(" [spr %d pic %d stat %d lo %d hi %d]", i, (int)sprite[i].picnum, (int)sprite[i].statnum, (int)sprite[i].lotag, (int)sprite[i].hitag);
        OSD_Printf("\n");
    }
    for (int32_t i = 0; i < g_nav.numSwitches; i++)
        OSD_Printf("switch %d lotag %d wall %d sprite %d key %d touch %d stand %d\n", i, g_nav.switches[i].lotag, g_nav.switches[i].wallNum, g_nav.switches[i].spriteNum,
                   g_nav.switches[i].keyBit, g_nav.switches[i].touch, g_nav.switches[i].standNode);
}

bool BotNav_LockedLinkOk(int32_t link)
{
    auto const l = &g_nav.links[link];
    if (!(l->flags & NLF_LOCKED))
        return true;
    if (BotNav_UnlockSwitch(l->sect) < 0)
        return false;
    return !g_nav.linkLockFar || !(g_nav.linkLockFar[link >> 3] & (1 << (link & 7)));
}

int32_t BotNav_UnlockSwitch(int16_t sect)
{
    if (!g_nav.sectUnlockSwitch || (unsigned)sect >= (unsigned)numsectors)
        return -1;
    return g_nav.sectUnlockSwitch[sect];
}

int32_t BotNav_KeyCardSprite(uint8_t keyBit)
{
    for (int32_t i = headspritestat[STAT_ACTOR]; i >= 0; i = nextspritestat[i])
        if (sprite[i].picnum == ACCESSCARD && Nav_KeyBitForPal(sprite[i].pal) == keyBit && !(sprite[i].cstat & 32768))
            return i;
    for (int32_t i = headspritestat[STAT_ZOMBIEACTOR]; i >= 0; i = nextspritestat[i])
        if (sprite[i].picnum == ACCESSCARD && Nav_KeyBitForPal(sprite[i].pal) == keyBit && !(sprite[i].cstat & 32768))
            return i;
    return -1;
}

// ---- Build entry point ----------------------------------------------------

static void    Nav_Dump(char const *fileName);
static char    navPendingDump[BMAX_PATH];
static char    navPendingSplit[BMAX_PATH];
static int32_t navWhyLevel = 0;  // Lift level of the query being run.
// Queries made before the map is built (autoexec.cfg), run in order after it.
static int32_t navWhyQueue[16][4], navWhyQueued;  // a, b, lift level, node mode

static void Nav_SetAllLifts(int32_t level);

// The group an ST30 bridge turns with: its activator's lotag, else its
// SE0's hitag.
static int32_t Nav_BridgeKey(int16_t s)
{
    for (int32_t i = headspritesect[s]; i >= 0; i = nextspritesect[i])
        if (sprite[i].picnum == ACTIVATOR)
            return (uint16_t)sprite[i].lotag;
    return 0x10000 + (uint16_t)sprite[BotNav_BridgeSE(s)].hitag;
}

// A bridge whose walls the build can put where they go (its SE keeps their
// offsets in g_origins).
static bool Nav_BridgeTurnable(int16_t s)
{
    int16_t const se = BotNav_BridgeSE(s);
    return se >= 0 && actor[se].t_data[1] >= 0 && actor[se].t_data[1] + sector[s].wallnum <= ARRAY_SSIZE(g_origins);
}

// The angle of a bridge's walls about its SE at rest, or turned out: 64
// steps of q * l (ms(): q = sector extra / 32, l = +1 or -1 by the SE's
// clipdist, which spawn set from its pal).
static int32_t Nav_BridgeAngle(int16_t s, bool out)
{
    int16_t const se = BotNav_BridgeSE(s);
    int32_t const q  = (sector[s].extra >> 3) >> 2;
    return (actor[se].t_data[2] + (out ? 64 * q * (sprite[se].clipdist ? 1 : -1) : 0)) & 2047;
}

// Put a bridge's walls at angle ANG about its SE (dragpoint moves the walls
// of the sector around it that share their points, as the game's turn does).
static void Nav_PlaceBridge(int16_t s, int32_t ang)
{
    int16_t const se = BotNav_BridgeSE(s);
    for (int32_t w = 0; w < sector[s].wallnum; w++)
    {
        vec2_t r;
        rotatevec(g_origins[actor[se].t_data[1] + w], ang, &r);
        dragpoint(sector[s].wallptr + w, sprite[se].x + r.x, sprite[se].y + r.y, 0);
    }
}

// Gates (BotNav_IsGate): ST30 bridges with no room under them at rest (the
// floor on the ceiling) in a group of only such. At rest they stand in the
// way; turned out they open it (E2L5 159/160, the gate of the island 186;
// E2L2 101/102). The graph is built with them turned out, and the links
// they block at rest are tagged in linkSwing (Nav_MarkBridgeSweeps).
static void Nav_FindGates(void)
{
    g_nav.sectGate = (uint8_t *)Xcalloc(max((int)numsectors, 1), 1);
    int32_t gates  = 0;
    for (int16_t s = 0; s < numsectors; s++)
    {
        if (BotNav_BridgeSE(s) < 0)
            continue;
        int32_t const key  = Nav_BridgeKey(s);
        bool          gate = true;
        for (int16_t t = 0; t < numsectors && gate; t++)
            if (BotNav_BridgeSE(t) >= 0 && Nav_BridgeKey(t) == key)
                gate = Nav_BridgeTurnable(t) && actor[BotNav_BridgeSE(t)].t_data[3] - sector[t].ceilingz < (8 << 8);
        g_nav.sectGate[s] = gate;
        gates += gate;
    }
    if (gates)
        LOG_F(INFO, "BotNav: %d gates (bridges with no room under them at rest), built turned out", gates);
}

// Turn the gates out, as the graph is built (Nav_RestoreWorld puts them back).
static void Nav_TurnGatesOut(void)
{
    for (int16_t s = 0; s < numsectors; s++)
    {
        if (!BotNav_IsGate(s))
            continue;
        if (!navSavedWalls)
        {
            navSavedWalls = (vec2_t *)Xmalloc(numwalls * sizeof(vec2_t));
            for (int w = 0; w < numwalls; w++) navSavedWalls[w] = { wall[w].x, wall[w].y };
        }
        Nav_SaveSector(s);
        Nav_PlaceBridge(s, Nav_BridgeAngle(s, true));
        sector[s].floorz = sprite[BotNav_BridgeSE(s)].z;
    }
}

// Sweep one node pair from a to b, verbosely, and try a jump (offline only:
// opens doors and lifts for a moment, then restores them).
static void Nav_WhyPair(int32_t ai, int32_t bi)
{
    if ((unsigned)ai >= (unsigned)g_nav.numNodes || (unsigned)bi >= (unsigned)g_nav.numNodes)
        return;
    auto const a = &g_nav.nodes[ai], b = &g_nav.nodes[bi];
    Nav_HidePlayers();
    Nav_HideFans();
    Nav_TurnGatesOut();
    Nav_SettleQuakes();
    Nav_OpenDoors();
    int32_t *savedLifts = Nav_SaveLifts();
    if (savedLifts)
        Nav_SetAllLifts(navWhyLevel ? 1 : 0);
    NavMoveInfo_t info;
    navVerbose = 1;
    bool const stand = Nav_TestMove(a, b, false, &info);
    OSD_Printf(" stand: %d (door %d, near door %d, drop %d)\n", stand, info.doorSect, info.nearDoor, info.maxDrop >> 8);
    OSD_Printf(" crouch: %d\n", Nav_TestMove(a, b, true, &info));
    OSD_Printf(" jump: %d ticks\n", Nav_TestJump(a, b));
    OSD_Printf(" walk sim: %d\n", Nav_TestWalkSim(a, b));
    navVerbose = 0;
    Nav_RestoreLifts(savedLifts);
    Nav_RestoreWorld();
}

static void Nav_Why(int32_t sa, int32_t sb)
{
    if ((unsigned)sa >= (unsigned)numsectors || (unsigned)sb >= (unsigned)numsectors)
        return;

    // Closest pair of nodes across the two sectors (at the requested lift level).
    int32_t bestA = -1, bestB = -1, bestD = INT32_MAX;
    for (int32_t i = g_nav.sectFirstNode[sa], ie = i + g_nav.sectNumNodes[sa]; i < ie; i++)
        for (int32_t j = g_nav.sectFirstNode[sb], je = j + g_nav.sectNumNodes[sb]; j < je; j++)
        {
            if (BotNav_IsLift(sa) && !!(g_nav.nodes[i].flags & NNF_LIFTALT) != !!navWhyLevel)
                continue;
            if (BotNav_IsLift(sb) && !!(g_nav.nodes[j].flags & NNF_LIFTALT) != !!navWhyLevel)
                continue;
            int32_t const d = Nav_Dist2D(g_nav.nodes[i].pos.x - g_nav.nodes[j].pos.x, g_nav.nodes[i].pos.y - g_nav.nodes[j].pos.y);
            if (d < bestD)
                bestD = d, bestA = i, bestB = j;
        }

    OSD_Printf("bot_nav_why: sector %d has %d nodes, sector %d has %d nodes\n", sa, g_nav.sectNumNodes[sa], sb, g_nav.sectNumNodes[sb]);
    if (bestA < 0)
        return;

    auto const a = &g_nav.nodes[bestA], b = &g_nav.nodes[bestB];
    OSD_Printf("  closest pair %d (%d,%d,%d) -> %d (%d,%d,%d), dist %d\n", bestA, a->pos.x, a->pos.y, a->pos.z, bestB, b->pos.x, b->pos.y, b->pos.z, bestD);

    Nav_WhyPair(bestA, bestB);
}

// Why can a bot not get from node ai to node bi? A short reason from the
// link sweeps (stand, crouch) and the jump test. The caller opens the world
// (Nav_HidePlayers, Nav_OpenDoors) and restores it. withJump: also try a
// jump and give its ticks.
static void Nav_PairReason(int32_t ai, int32_t bi, char *out, int32_t outSize, bool withJump)
{
    auto const    a    = &g_nav.nodes[ai], b = &g_nav.nodes[bi];
    int32_t const rise = (a->pos.z - b->pos.z) >> 8;

    // An existing link first.
    for (int32_t l = a->firstLink, le = l + a->numLinks; l < le; l++)
        if (g_nav.links[l].to == bi)
        {
            Bsnprintf(out, outSize, "linked rise:%d", rise);
            return;
        }

    // Then the real link test, as a dry run (offline only: after the build
    // the temporary link list is empty and is freed again): if it makes a
    // link, the build only never tried this pair.
    {
        static char const *const names[] = { "walk", "crouch", "drop", "jump", "swim", "dive", "surface", "teleport", "ride", "jetpack" };
        int32_t const            before  = navNumTemp;
        NavMoveInfo_t            dry;
        navCurFrom       = ai;
        navJumpAnyHeight = true;  // As the joining pass tests pairs across parts.
        Nav_TryLink(ai, bi, &dry);
        navJumpAnyHeight = false;
        if (navNumTemp > before)
        {
            int32_t const type = navTemp[navNumTemp - 1].link.type;
            for (int32_t t = before; t < navNumTemp; t++) g_nav.linkTypeCount[navTemp[t].link.type]--;
            navNumTemp = before;
            if (before == 0)
            {
                DO_FREE_AND_NULL(navTemp);
                navMaxTemp = 0;
            }
            Bsnprintf(out, outSize, "link-ok:%s rise:%d", (unsigned)type < ARRAY_SIZE(names) ? names[type] : "?", rise);
            return;
        }
        if (before == 0)
        {
            DO_FREE_AND_NULL(navTemp);
            navMaxTemp = 0;
        }
    }

    NavMoveInfo_t info, cinfo, sinfo;
    bool const    stand  = Nav_TestMoveInner(a, b, false, &info);
    bool const    crouch = Nav_TestMoveInner(a, b, true, &cinfo);
    navStoop             = 1;
    bool const stoop     = Nav_TestMoveInner(a, b, false, &sinfo);
    navStoop             = 0;
    int32_t const jump   = withJump ? Nav_TestJump(a, b) : 0;

    if (stand || crouch || stoop)
    {
        // As Nav_TryLink judges it: a walk, a survivable drop, or a lethal one.
        NavMoveInfo_t const *ok = stand ? &info : crouch ? &cinfo : &sinfo;
        if (ok->maxDrop > NAV_DROP_MIN)
        {
            int32_t ticks, damage;
            BotNav_FallModel(ok->maxDrop, &ticks, &damage);
            if (b->flags & NNF_WATER)
                damage = 0;
            Bsnprintf(out, outSize, "%s:%d rise:%d dmg:%d jump:%d", damage >= BOTSIM_DEATH_DAMAGE ? "lethal-drop" : "drop-ok", ok->maxDrop >> 8, rise, damage, jump);
        }
        else
            Bsnprintf(out, outSize, "%s%s rise:%d jump:%d", (rise * 256 > NAV_MAX_JUMP_UP) ? "walk-ok-high" : "walk-ok", (!stand && !crouch) ? "-upright" : "", rise, jump);
        return;
    }

    char const *why = "?";
    char        extra[48] = "";
    switch (info.fail)
    {
        case NAVFAIL_VOID: why = "void"; break;
        case NAVFAIL_HEADROOM: why = "headroom"; break;
        case NAVFAIL_LAYER: why = "layer"; break;
        case NAVFAIL_UNDER: why = "under-ledge"; break;
        case NAVFAIL_PAD: why = "teleporter pad"; break;
        case NAVFAIL_BLOCKED:
        {
            int32_t const hit = info.blockHit;
            if ((hit & 49152) == 49152)
            {
                why = "sprite";
                Bsnprintf(extra, sizeof(extra), ":%d", (int)sprite[hit & (MAXSPRITES - 1)].picnum);
            }
            else if ((hit & 49152) == 32768)
            {
                auto const w = &wall[hit & (MAXWALLS - 1)];
                if (w->nextsector < 0)
                    why = "wall";
                else if (w->cstat & CSTAT_WALL_BLOCK)
                {
                    why = "blockwall";
                    Bsnprintf(extra, sizeof(extra), ":%d/%d", (int)w->picnum, (int)w->overpicnum);
                }
                else
                {
                    why = "step";
                    int32_t const ledge = getflorzofslope(w->nextsector, info.blockPos.x, info.blockPos.y);
                    int32_t const ceil  = getceilzofslope(w->nextsector, info.blockPos.x, info.blockPos.y);
                    Bsnprintf(extra, sizeof(extra), ":%d/gap%d", (a->pos.z - ledge) >> 8, (ledge - ceil) >> 8);
                }
            }
            else
                why = "blocked";
            break;
        }
    }
    Bsnprintf(out, outSize, "%s%s rise:%d crouch:%d upright:%d jump:%d", why, extra, rise, cinfo.fail, sinfo.fail, jump);
}

// Offline report (bot_split_report): for every graph component outside the
// main one that holds a spawn or 200+ nodes, the closest node pairs across
// its border with other components, each tested both ways with
// Nav_PairReason. Opens doors and hides players for a moment, then
// restores them: offline only.
static void Nav_SplitReport(char const *fileName)
{
    FILE *f = Bfopen(fileName, "w");
    if (!f)
        return;
    int32_t const n = g_nav.numNodes;
    int32_t       numComps = 0;
    for (int32_t i = 0; i < n; i++) numComps = max(numComps, g_nav.nodes[i].component + 1);
    int32_t *size   = (int32_t *)Xcalloc(max(numComps, 1), sizeof(int32_t));
    int32_t *spawns = (int32_t *)Xcalloc(max(numComps, 1), sizeof(int32_t));
    for (int32_t i = 0; i < n; i++)
        if (g_nav.nodes[i].component >= 0)
            size[g_nav.nodes[i].component]++, spawns[g_nav.nodes[i].component] += !!(g_nav.nodes[i].flags & NNF_SPAWN);

    Nav_HidePlayers();
    Nav_HideFans();
    Nav_TurnGatesOut();
    Nav_SettleQuakes();
    Nav_OpenDoors();
    int32_t *savedLifts = Nav_SaveLifts();
    if (savedLifts)
        Nav_SetAllLifts(0);
    Nav_IndexRorTransports();  // As during the build, so dry-run link tests match it.
    for (int32_t c = 0; c < numComps; c++)
    {
        if (c == g_nav.mainComponent || (size[c] < 200 && !spawns[c]))
            continue;
        int32_t traps = 0;
        for (int32_t i = 0; i < n; i++) traps += (g_nav.nodes[i].component == c && BotNav_IsTrap(i));
        fprintf(f, "REGION comp %d nodes %d spawns %d traps %d\n", c, size[c], spawns[c], traps);

        // Closest pairs across the border: per neighbouring sector pair (direct or
        // through one node-less sector), the closest node pair; then the 8 closest.
        int32_t pa[64], pb[64], pd[64], np = 0;
        for (int32_t s = 0; s < numsectors; s++)
        {
            bool mine = false;
            for (int32_t i = g_nav.sectFirstNode[s], ie = i + g_nav.sectNumNodes[s]; i < ie && !mine; i++) mine = (g_nav.nodes[i].component == c);
            if (!mine)
                continue;
            for (int32_t w = sector[s].wallptr, we = w + sector[s].wallnum; w < we; w++)
            {
                int32_t const m = wall[w].nextsector;
                if (m < 0)
                    continue;
                int32_t targets[16], nt = 0;
                if (g_nav.sectNumNodes[m])
                    targets[nt++] = m;
                if (g_nav.sectNumNodes[m] <= 2)  // As the joining pass does.
                    for (int32_t v = sector[m].wallptr, ve = v + sector[m].wallnum; v < ve && nt < 16; v++)
                        if (wall[v].nextsector >= 0 && wall[v].nextsector != s && g_nav.sectNumNodes[wall[v].nextsector])
                            targets[nt++] = wall[v].nextsector;
                for (int32_t k = 0; k < nt; k++)
                {
                    int32_t const t = targets[k];
                    int32_t       bi = -1, bj = -1, bd = INT32_MAX;
                    // Nodes on raised lifts were linked with the lift up: skip them.
                    for (int32_t i = g_nav.sectFirstNode[s], ie = i + g_nav.sectNumNodes[s]; i < ie; i++)
                    {
                        if (g_nav.nodes[i].component != c || (g_nav.nodes[i].flags & NNF_LIFTALT))
                            continue;
                        for (int32_t j = g_nav.sectFirstNode[t], je = j + g_nav.sectNumNodes[t]; j < je; j++)
                        {
                            if (g_nav.nodes[j].component == c || (g_nav.nodes[j].flags & NNF_LIFTALT))
                                continue;
                            int32_t const d = Nav_Dist2D(g_nav.nodes[i].pos.x - g_nav.nodes[j].pos.x, g_nav.nodes[i].pos.y - g_nav.nodes[j].pos.y);
                            if (d < bd)
                                bd = d, bi = i, bj = j;
                        }
                    }
                    if (bi < 0 || bd > 1024)
                        continue;
                    bool dup = false;
                    for (int32_t q = 0; q < np && !dup; q++) dup = (pa[q] == bi && pb[q] == bj);
                    if (dup)
                        continue;
                    if (np < 64)
                        pa[np] = bi, pb[np] = bj, pd[np] = bd, np++;
                    else
                    {
                        int32_t worst = 0;
                        for (int32_t q = 1; q < np; q++) worst = (pd[q] > pd[worst]) ? q : worst;
                        if (bd < pd[worst])
                            pa[worst] = bi, pb[worst] = bj, pd[worst] = bd;
                    }
                }
            }
        }
        // The 8 closest, closest first (selection by index order on ties).
        for (int32_t k = 0; k < 8 && np > 0; k++)
        {
            int32_t best = 0;
            for (int32_t q = 1; q < np; q++) best = (pd[q] < pd[best]) ? q : best;
            int32_t const i = pa[best], j = pb[best];
            char          outR[96], inR[96];
            Nav_PairReason(i, j, outR, sizeof(outR), true);
            Nav_PairReason(j, i, inR, sizeof(inR), true);
            auto const ni = &g_nav.nodes[i], nj = &g_nav.nodes[j];
            fprintf(f, "PAIR comp %d sect %d -> comp %d%s sect %d dist %d nodes %d %d | out: %s | in: %s\n", c, ni->sect, nj->component,
                    nj->component == g_nav.mainComponent ? " (main)" : "", nj->sect, pd[best], i, j, outR, inR);
            pa[best] = pa[np - 1], pb[best] = pb[np - 1], pd[best] = pd[np - 1], np--;
        }
    }
    DO_FREE_AND_NULL(navSectRorSE);
    Nav_RestoreLifts(savedLifts);
    Nav_RestoreWorld();
    Xfree(size), Xfree(spawns);
    Bfclose(f);
    OSD_Printf("bot_split_report: wrote %s\n", fileName);
}

// Why are sectors sa and sb not linked? A short reason for reports, from
// sweeping between their closest nodes with doors open (offline use only:
// it opens doors and lifts temporarily, then restores them).
void BotNav_WhyReason(int32_t sa, int32_t sb, char *out, int32_t outSize)
{
    out[0] = 0;
    if (!g_nav.built || (unsigned)sa >= (unsigned)numsectors || (unsigned)sb >= (unsigned)numsectors)
        return;
    if (!g_nav.sectNumNodes[sa] || !g_nav.sectNumNodes[sb])
    {
        Bsnprintf(out, outSize, "no-nodes-%s", g_nav.sectNumNodes[sa] ? "far" : "near");
        return;
    }

    int32_t bestA = -1, bestB = -1, bestD = INT32_MAX;
    for (int32_t i = g_nav.sectFirstNode[sa], ie = i + g_nav.sectNumNodes[sa]; i < ie; i++)
        for (int32_t j = g_nav.sectFirstNode[sb], je = j + g_nav.sectNumNodes[sb]; j < je; j++)
        {
            if ((g_nav.nodes[i].flags | g_nav.nodes[j].flags) & NNF_LIFTALT)
                continue;  // Tested with lifts at rest.
            int32_t const d = Nav_Dist2D(g_nav.nodes[i].pos.x - g_nav.nodes[j].pos.x, g_nav.nodes[i].pos.y - g_nav.nodes[j].pos.y);
            if (d < bestD)
                bestD = d, bestA = i, bestB = j;
        }
    if (bestA < 0)
    {
        Bsnprintf(out, outSize, "lift-nodes-only");
        return;
    }
    auto const    a    = &g_nav.nodes[bestA], b = &g_nav.nodes[bestB];
    int32_t const rise = (a->pos.z - b->pos.z) >> 8;

    if (bestD > NAV_PORTAL_LINK_RADIUS)
    {
        Bsnprintf(out, outSize, "far:%d rise:%d", bestD, rise);
        return;
    }

    Nav_HidePlayers();
    Nav_HideFans();
    Nav_TurnGatesOut();
    Nav_SettleQuakes();
    Nav_OpenDoors();
    int32_t *savedLifts = Nav_SaveLifts();
    if (savedLifts)
        Nav_SetAllLifts(0);
    Nav_IndexRorTransports();  // As during the build, so the dry-run link test matches it.
    Nav_PairReason(bestA, bestB, out, outSize, false);
    Nav_RestoreLifts(savedLifts);
    DO_FREE_AND_NULL(navSectRorSE);
    Nav_RestoreWorld();
}

// ---- Swing doors' open panels ---------------------------------------------
// The graph is built with each swing door's panel gone (Nav_OpenDoors), so
// links run across the floor the panel turns onto when it opens: a quarter
// turn about its SE11, +512 for ang <= 1024 and -512 otherwise (SE11 spawn
// sets T4 to -2 / 2 and the first Use negates it; ms() puts each wall at the
// sprite plus its spawn offset turned by T3). Mark those links with the
// panel's sector: they are blocked while it is open or turning.

static int32_t Nav_Orient(vec2_t a, vec2_t b, vec2_t c)
{
    int64_t const v = (int64_t)(b.x - a.x) * (c.y - a.y) - (int64_t)(b.y - a.y) * (c.x - a.x);
    return (v > 0) - (v < 0);
}

static int32_t Nav_SegPointDist(vec2_t p, vec2_t a, vec2_t b)
{
    int64_t const dx = b.x - a.x, dy = b.y - a.y, len2 = dx * dx + dy * dy;
    int64_t const t = len2 ? clamp<int64_t>(((int64_t)(p.x - a.x) * dx + (int64_t)(p.y - a.y) * dy) * 1024 / len2, 0, 1024) : 0;
    return Nav_Dist2D(p.x - (a.x + (int32_t)(dx * t / 1024)), p.y - (a.y + (int32_t)(dy * t / 1024)));
}

// Distance between segments ab and cd (0 where they cross).
static int32_t Nav_SegSegDist(vec2_t a, vec2_t b, vec2_t c, vec2_t d)
{
    if (Nav_Orient(a, b, c) * Nav_Orient(a, b, d) < 0 && Nav_Orient(c, d, a) * Nav_Orient(c, d, b) < 0)
        return 0;
    return min(min(Nav_SegPointDist(a, c, d), Nav_SegPointDist(b, c, d)), min(Nav_SegPointDist(c, a, b), Nav_SegPointDist(d, a, b)));
}

// Even-odd test over a sector's edges (pts[k] to pts[next[k]], every loop),
// so a point in an inner loop is outside.
static bool Nav_InPolygon(vec2_t p, vec2_t const *pts, uint8_t const *next, int32_t n)
{
    bool in = false;
    for (int32_t j = 0; j < n; j++)
    {
        vec2_t const a = pts[j], b = pts[next[j]];
        if ((b.y > p.y) != (a.y > p.y))
        {
            // Crossing x of edge a-b at height p.y, compared without division.
            int64_t const lhs = (int64_t)(p.x - a.x) * (b.y - a.y), rhs = (int64_t)(b.x - a.x) * (p.y - a.y);
            if ((b.y > a.y) ? lhs < rhs : lhs > rhs)
                in = !in;
        }
    }
    return in;
}

#define NAV_SWING_MARGIN   160  // A player's clip radius (164), less a little: no standing closer to the panel.
#define NAV_SWING_GRAZE    96   // Passing closer than this, a walk runs into the panel instead of sliding by.
#define NAV_SWING_MAXWALLS 32

// Whether segment a-b enters the square of half-width h around p.
// (Liang-Barsky; t kept as fractions with positive denominators.)
static bool Nav_SegInBox(vec2_t p, int32_t h, vec2_t a, vec2_t b)
{
    int64_t       t0n = 0, t0d = 1, t1n = 1, t1d = 1;
    int64_t const dx = b.x - a.x, dy = b.y - a.y;
    int64_t const pk[4] = { -dx, dx, -dy, dy };
    int64_t const qk[4] = { (int64_t)a.x - (p.x - h), (int64_t)(p.x + h) - a.x, (int64_t)a.y - (p.y - h), (int64_t)(p.y + h) - a.y };
    for (int32_t k = 0; k < 4; k++)
    {
        if (pk[k] == 0)
        {
            if (qk[k] <= 0)
                return false;  // Parallel to this side and outside it.
            continue;
        }
        int64_t const n = pk[k] < 0 ? -qk[k] : qk[k], d = pk[k] < 0 ? -pk[k] : pk[k];
        if (pk[k] < 0)
        {
            if (n * t0d > t0n * d)
                t0n = n, t0d = d;  // Enters later.
        }
        else if (n * t1d < t1n * d)
            t1n = n, t1d = d;  // Leaves sooner.
    }
    return t0n * t1d < t1n * t0d;
}

// Whether a player at p is held off by the open panel: clipmove keeps a
// player's box (a square of walldist, not a circle) off a wall, so a panel
// that stands open at 45 degrees takes 232 units beside it, not 164
// (E1L4 280: a node 182 from its face, which no one reached).
static bool Nav_PanelNear(vec2_t p, vec2_t const *pts, uint8_t const *next, int32_t n, int32_t h)
{
    if (Nav_InPolygon(p, pts, next, n))
        return true;
    for (int32_t k = 0; k < n; k++)
        if (Nav_SegInBox(p, h, pts[k], pts[next[k]]))
            return true;
    return false;
}

static void Nav_MarkSwingSweeps(void)
{
    int32_t doors = 0, marked = 0;
    for (int32_t i = headspritestat[STAT_EFFECTOR]; i >= 0; i = nextspritestat[i])
    {
        if (sprite[i].lotag != SE_11_SWINGING_DOOR)
            continue;
        int16_t const ps  = sprite[i].sectnum;
        int32_t const nw  = sector[ps].wallnum;
        int32_t const org = actor[i].t_data[1];
        if (nw < 3 || nw > NAV_SWING_MAXWALLS || org < 0 || org + nw > ARRAY_SSIZE(g_origins))
            continue;
        // Only panels that turn: Use turns a swing door's own SE11 and its
        // partners, so some ST23 sector must hold one with this hitag.
        bool turns = false;
        for (int32_t j = headspritestat[STAT_EFFECTOR]; j >= 0 && !turns; j = nextspritestat[j])
            turns = BotNav_SwingPartner(j, (int16_t)i) && Nav_SectLotag(sprite[j].sectnum) == ST_23_SWINGING_DOOR;
        if (!turns)
            continue;

        // The open panel's walls (every loop of its sector).
        int16_t const openAng = (sprite[i].ang > 1024) ? -512 : 512;
        vec2_t        pts[NAV_SWING_MAXWALLS];
        uint8_t       next[NAV_SWING_MAXWALLS];  // Edge k runs from pts[k] to pts[next[k]] (wall point2).
        vec2_t        lo = { INT32_MAX, INT32_MAX }, hi = { INT32_MIN, INT32_MIN };
        for (int32_t k = 0; k < nw; k++)
        {
            vec2_t r;
            rotatevec(g_origins[org + k], openAng, &r);
            pts[k]  = { sprite[i].x + r.x, sprite[i].y + r.y };
            next[k] = (uint8_t)clamp(wall[sector[ps].wallptr + k].point2 - sector[ps].wallptr, 0, nw - 1);
            lo.x = min(lo.x, pts[k].x), lo.y = min(lo.y, pts[k].y), hi.x = max(hi.x, pts[k].x), hi.y = max(hi.y, pts[k].y);
        }
        lo.x -= NAV_SWING_MARGIN, lo.y -= NAV_SWING_MARGIN, hi.x += NAV_SWING_MARGIN, hi.y += NAV_SWING_MARGIN;

        if (!g_nav.linkSwing)
        {
            g_nav.linkSwing = (int16_t *)Xmalloc(max(g_nav.numLinks, 1) * sizeof(int16_t));
            for (int32_t l = 0; l < g_nav.numLinks; l++) g_nav.linkSwing[l] = -1;
        }
        doors++;

        for (int32_t a = 0; a < g_nav.numNodes; a++)
        {
            auto const na = &g_nav.nodes[a];
            for (int32_t l = na->firstLink, le = l + na->numLinks; l < le; l++)
            {
                auto const   nb = &g_nav.nodes[g_nav.links[l].to];
                vec2_t const pa = { na->pos.x, na->pos.y }, pb = { nb->pos.x, nb->pos.y };
                if (g_nav.linkSwing[l] >= 0 || max(pa.x, pb.x) < lo.x || min(pa.x, pb.x) > hi.x || max(pa.y, pb.y) < lo.y || min(pa.y, pb.y) > hi.y)
                    continue;
                // Blocked: it ends where no one can stand beside the open
                // panel, crosses it, or (from clear of it) runs into it. A
                // link that starts beside the panel and leads away is not:
                // a bot standing there when the door opened must get out.
                bool       hit       = Nav_PanelNear(pb, pts, next, nw, NAV_SWING_MARGIN);
                bool const fromClear = !Nav_PanelNear(pa, pts, next, nw, NAV_SWING_MARGIN);
                for (int32_t k = 0; k < nw && !hit; k++)
                {
                    int32_t const dist = Nav_SegSegDist(pa, pb, pts[k], pts[next[k]]);
                    hit                = dist == 0 || (fromClear && dist < NAV_SWING_GRAZE);
                }
                if (hit)
                    g_nav.linkSwing[l] = ps, marked++;
            }
        }

        // No node may be shut in by these marks: a bot beside the panel when
        // it opened plans from the node it stands at, and with every link out
        // of it marked it stood there for the rest of its life (E1L3 306,
        // 385 failed plans). Such a node keeps its links that lead away from
        // the panel without crossing it; failing those, all that don't cross.
        auto panelDist = [&](vec2_t q) -> int32_t
        {
            int32_t d = INT32_MAX;
            for (int32_t k = 0; k < nw; k++) d = min(d, Nav_SegPointDist(q, pts[k], pts[next[k]]));
            return d;
        };
        for (int32_t a = 0; a < g_nav.numNodes; a++)
        {
            auto const   na = &g_nav.nodes[a];
            vec2_t const pa = { na->pos.x, na->pos.y };
            if (!na->numLinks || pa.x < lo.x || pa.x > hi.x || pa.y < lo.y || pa.y > hi.y)
                continue;
            bool shut = true;
            for (int32_t l = na->firstLink, le = l + na->numLinks; l < le && shut; l++) shut = g_nav.linkSwing[l] >= 0;
            if (!shut)
                continue;
            int32_t const da    = panelDist(pa);
            bool          freed = false;
            for (int32_t pass = 0; pass < 2 && !freed; pass++)
                for (int32_t l = na->firstLink, le = l + na->numLinks; l < le; l++)
                {
                    if (g_nav.linkSwing[l] != ps)
                        continue;
                    auto const   nb      = &g_nav.nodes[g_nav.links[l].to];
                    vec2_t const pb      = { nb->pos.x, nb->pos.y };
                    bool         crosses = Nav_InPolygon(pb, pts, next, nw);
                    for (int32_t k = 0; k < nw && !crosses; k++) crosses = Nav_SegSegDist(pa, pb, pts[k], pts[next[k]]) == 0;
                    if (crosses || (pass == 0 && panelDist(pb) <= da))
                        continue;
                    g_nav.linkSwing[l] = -1, marked--, freed = true;
                }
        }
    }
    if (doors)
        LOG_F(INFO, "BotNav: %d swing-door panels, %d links across where they open", doors, marked);
}

// ST30 bridges (BotNav_BridgeSE) stand at rest while the graph is built,
// gates turned out (Nav_FindGates). Each group that moves together (one
// activator lotag, else one SE0 hitag) is put in its other state: a bridge
// where the game leaves it when it fires (turned out, floor at the SE's z),
// a gate back at rest (floor at T4). Then what that blocks is tagged in
// linkSwing:
// - links with an end on a bridge, whose nodes have moved away;
// - walk and crouch links near it that pass as built and fail moved;
// - other links near it (or any that failed as built here, a lift at its
//   other level) that cross where it stands moved.
// Runs before Nav_RestoreWorld, with the world as the links were tested.
static void Nav_MarkBridgeSweeps(void)
{
    int16_t *bridges = NULL;
    int32_t *keys = NULL, numBridges = 0;
    for (int16_t s = 0; s < numsectors; s++)
    {
        if (!Nav_BridgeTurnable(s))
            continue;
        int32_t const key   = Nav_BridgeKey(s);
        bridges             = (int16_t *)Xrealloc(bridges, (numBridges + 1) * sizeof(int16_t));
        keys                = (int32_t *)Xrealloc(keys, (numBridges + 1) * sizeof(int32_t));
        bridges[numBridges] = s;
        keys[numBridges++]  = key;
    }
    if (!numBridges)
        return;

    if (!g_nav.linkSwing)
    {
        g_nav.linkSwing = (int16_t *)Xmalloc(max(g_nav.numLinks, 1) * sizeof(int16_t));
        for (int32_t l = 0; l < g_nav.numLinks; l++) g_nav.linkSwing[l] = -1;
    }

    vec2_t  *saved     = (vec2_t *)Xmalloc(max((int)numwalls, 1) * sizeof(vec2_t));
    uint8_t *inGroup   = (uint8_t *)Xcalloc(max((int)numsectors, 1), 1);
    uint8_t *done      = (uint8_t *)Xcalloc(numBridges, 1);
    int32_t *floorRest = (int32_t *)Xmalloc(numBridges * sizeof(int32_t));
    int32_t *cand = NULL, *candFrom = NULL;
    uint8_t *restOk = NULL;
    int32_t  groups = 0, marked = 0;

    for (int32_t g = 0; g < numBridges; g++)
    {
        if (done[g])
            continue;
        groups++;
        int16_t const first = bridges[g];
        for (int32_t k = g; k < numBridges; k++)
            if (keys[k] == keys[g])
                done[k] = 1, inGroup[bridges[k]] = 1;

        // Its box, as built and moved. A gate is built out and moves back.
        bool const gate = BotNav_IsGate(first);
        int32_t    x0 = INT32_MAX, y0 = INT32_MAX, x1 = INT32_MIN, y1 = INT32_MIN;
        auto       grow = [&](int32_t x, int32_t y)
        {
            x0 = min(x0, x), y0 = min(y0, y), x1 = max(x1, x), y1 = max(y1, y);
        };
        for (int32_t k = g; k < numBridges; k++)
        {
            if (keys[k] != keys[g])
                continue;
            int16_t const s = bridges[k], se = BotNav_BridgeSE(s);
            int32_t const ang = Nav_BridgeAngle(s, !gate);
            for (int32_t w = 0; w < sector[s].wallnum; w++)
            {
                vec2_t r;
                rotatevec(g_origins[actor[se].t_data[1] + w], ang, &r);
                grow(wall[sector[s].wallptr + w].x, wall[sector[s].wallptr + w].y);
                grow(sprite[se].x + r.x, sprite[se].y + r.y);
            }
        }
        x0 -= 256, y0 -= 256, x1 += 256, y1 += 256;

        // Links near it, and whether walk and crouch links pass at rest.
        int32_t numCand = 0;
        for (int32_t a = 0; a < g_nav.numNodes; a++)
        {
            auto const na = &g_nav.nodes[a];
            for (int32_t l = na->firstLink, le = l + na->numLinks; l < le; l++)
            {
                auto const nb = &g_nav.nodes[g_nav.links[l].to];
                if (g_nav.linkSwing[l] >= 0 || max(na->pos.x, nb->pos.x) < x0 || min(na->pos.x, nb->pos.x) > x1 || max(na->pos.y, nb->pos.y) < y0
                    || min(na->pos.y, nb->pos.y) > y1)
                    continue;
                cand              = (int32_t *)Xrealloc(cand, (numCand + 1) * sizeof(int32_t));
                candFrom          = (int32_t *)Xrealloc(candFrom, (numCand + 1) * sizeof(int32_t));
                restOk            = (uint8_t *)Xrealloc(restOk, numCand + 1);
                cand[numCand]     = l;
                candFrom[numCand] = a;
                uint8_t const t   = g_nav.links[l].type;
                NavMoveInfo_t info;
                restOk[numCand++] = (t == NL_WALK || t == NL_CROUCH) && !inGroup[na->sect] && !inGroup[nb->sect] && Nav_TestMoveInner(na, nb, t == NL_CROUCH, &info);
            }
        }

        // Move it, in sector order (a group turns about one spot by one
        // angle, so shared corners agree).
        for (int w = 0; w < numwalls; w++) saved[w] = { wall[w].x, wall[w].y };
        for (int32_t k = g; k < numBridges; k++)
        {
            if (keys[k] != keys[g])
                continue;
            int16_t const s = bridges[k], se = BotNav_BridgeSE(s);
            Nav_PlaceBridge(s, Nav_BridgeAngle(s, !gate));
            floorRest[k]     = sector[s].floorz;
            sector[s].floorz = gate ? actor[se].t_data[3] : sprite[se].z;
        }

        for (int32_t c = 0; c < numCand; c++)
        {
            int32_t const l  = cand[c];
            auto const    lk = &g_nav.links[l];
            auto const    nb = &g_nav.nodes[lk->to];
            auto const    na = &g_nav.nodes[candFrom[c]];

            int16_t tag = -1;
            if (inGroup[na->sect])
                tag = na->sect;
            else if (inGroup[nb->sect])
                tag = nb->sect;
            else if (restOk[c])
            {
                NavMoveInfo_t info;
                if (!Nav_TestMoveInner(na, nb, lk->type == NL_CROUCH, &info))
                    tag = first;
            }
            else
            {
                vec2_t const pa = { na->pos.x, na->pos.y }, pb = { nb->pos.x, nb->pos.y };
                for (int32_t k = g; k < numBridges && tag < 0; k++)
                {
                    if (keys[k] != keys[g])
                        continue;
                    int16_t const s = bridges[k];
                    if (inside(pa.x, pa.y, s) == 1 || inside(pb.x, pb.y, s) == 1)
                        tag = s;
                    for (int32_t w = sector[s].wallptr, we = w + sector[s].wallnum; w < we && tag < 0; w++)
                    {
                        vec2_t const w1 = { wall[w].x, wall[w].y }, w2 = { wall[wall[w].point2].x, wall[wall[w].point2].y };
                        if (Nav_SegSegDist(pa, pb, w1, w2) == 0)
                            tag = s;
                    }
                }
            }
            if (tag >= 0)
                g_nav.linkSwing[l] = tag, marked++;
        }

        // Back as built.
        for (int w = 0; w < numwalls; w++) wall[w].x = saved[w].x, wall[w].y = saved[w].y;
        for (int32_t k = g; k < numBridges; k++)
            if (keys[k] == keys[g])
                sector[bridges[k]].floorz = floorRest[k], inGroup[bridges[k]] = 0;
    }

    Xfree(saved);
    Xfree(inGroup);
    Xfree(done);
    Xfree(floorRest);
    Xfree(cand);
    Xfree(candFrom);
    Xfree(restOk);
    Xfree(bridges);
    Xfree(keys);
    LOG_F(INFO, "BotNav: %d turning bridges in %d groups, %d links blocked while they are out", numBridges, groups, marked);
}

// The build changes the world for a moment (doors opened, gates turned,
// players and fans made non-blocking) and must leave it exactly as it found
// it, or the game changes (and a probe would differ from a peer's build).
// A copy of the sectors, walls and sprites taken first is compared after
// Nav_RestoreWorld: observation only, it logs what was not put back.
static void Nav_CheckWorldRestored(sectortype const *sectors, walltype const *walls, spritetype const *sprites)
{
    int32_t bad    = 0;
    auto    report = [&](char const *what, int32_t i)
    {
        if (bad++ < 8)
            LOG_F(ERROR, "BotNav: the build left %s %d changed", what, i);
    };
    for (int32_t i = 0; i < numsectors; i++)
        if (Bmemcmp(&sector[i], &sectors[i], sizeof(sectortype)))
            report("sector", i);
    for (int32_t i = 0; i < numwalls; i++)
        if (Bmemcmp(&wall[i], &walls[i], sizeof(walltype)))
            report("wall", i);
    for (int32_t i = 0; i < MAXSPRITES; i++)
        if (Bmemcmp(&sprite[i], &sprites[i], sizeof(spritetype)))
            report("sprite", i);
    if (bad)
        LOG_F(ERROR, "BotNav: %d sectors, walls and sprites not restored after the build", bad);
}

void BotNav_BuildForMap(void)
{
    BotNav_Free();

    bool anyBots = false;
    for (int ALL_PLAYERS(i)) anyBots |= (g_player[i].isBot != 0);

    if (!anyBots || numsectors <= 0)
        return;

    uint64_t const t0 = timerGetPerformanceCounter();

    auto worldSectors = (sectortype *)Xmalloc(numsectors * sizeof(sectortype));
    auto worldWalls   = (walltype *)Xmalloc(max((int)numwalls, 1) * sizeof(walltype));
    auto worldSprites = (spritetype *)Xmalloc(MAXSPRITES * sizeof(spritetype));
    Bmemcpy(worldSectors, sector, numsectors * sizeof(sectortype));
    Bmemcpy(worldWalls, wall, numwalls * sizeof(walltype));
    Bmemcpy(worldSprites, sprite, MAXSPRITES * sizeof(spritetype));

    g_nav.sectFirstNode = (int32_t *)Xcalloc(numsectors, sizeof(int32_t));
    g_nav.sectNumNodes  = (int32_t *)Xcalloc(numsectors, sizeof(int32_t));
    navHashHead         = (int32_t *)Xmalloc(NAV_HASH_SIZE * sizeof(int32_t));
    for (int32_t i = 0; i < NAV_HASH_SIZE; i++) navHashHead[i] = -1;

    Nav_MarkSEDoors();  // Before the lifts: a platform strip with a fence is no lift.
    Nav_ComputeLifts();
    Nav_MarkOneShot();
    Nav_IndexForceFields();
    Nav_MarkBreakables();
    Nav_FindPads();
    Nav_FindGates();
    Nav_HidePlayers();
    Nav_HideFans();
    Nav_TurnGatesOut();
    Nav_SettleQuakes();
    Nav_ListProps();

    // Ordinary sectors are sampled with doors as they really are (shut), so
    // nodes keep a player's distance from closed doors. Door sectors are
    // then sampled open, and links are tested with doors open.
    // A sector beside a flat stretch wall gets room where the wall pulls back
    // (E1L2 155 between 81 and 82): it is sampled open too.
    uint8_t *late = (uint8_t *)Xcalloc(max((int)numsectors, 1), 1);
    for (int16_t s = 0; s < numsectors; s++)
    {
        late[s] = Nav_IsDoorSector(s) || BotNav_IsBreakable(s);
        for (int32_t w = sector[s].wallptr, we = w + sector[s].wallnum; w < we && !late[s]; w++)
            late[s] = wall[w].nextsector >= 0
                      && ((BotNav_IsFlatStretch(wall[w].nextsector) && BotNav_StretchSE(wall[w].nextsector) >= 0) || Nav_IsTurnstile(wall[w].nextsector)
                          || BotNav_IsFenceDoor(wall[w].nextsector));
        // A turnstile's own arms take no nodes: they would turn with it.
        if (Nav_IsTurnstile(s))
            late[s] = 2;
    }

    for (int16_t s = 0; s < numsectors; s++)
        if (!late[s])
            Nav_SampleSectorLevels(s);

    Nav_IndexGlass();
    Nav_IndexBars();
    Nav_OpenDoors();
    Nav_IndexDoorFaces();

    for (int16_t s = 0; s < numsectors; s++)
        if (late[s] == 1)
            Nav_SampleSectorLevels(s);
    Xfree(late);

    Nav_IndexRorTransports();
    Nav_MarkRemoteDoors();
    Nav_BuildLinks();
    DO_FREE_AND_NULL(navSectRorSE);
    Nav_MarkBridgeSweeps();

    Nav_RestoreWorld();
    Nav_CheckWorldRestored(worldSectors, worldWalls, worldSprites);
    Xfree(worldSectors);
    Xfree(worldWalls);
    Xfree(worldSprites);

    DO_FREE_AND_NULL(navHashHead);
    DO_FREE_AND_NULL(navHashNext);
    navHashNextCap = 0;

    Nav_ComputeComponents();
    Nav_IndexFrames();
    Nav_IndexPuzzles();
    Nav_MarkSecondDoors();
    Nav_IndexBreakTriggers();  // Before the lock reach: breakables with a trigger may be blasted on a detour.
    Nav_IndexLockReach();
    Nav_ComputeTraps();  // After the puzzles: locks without a known switch are no way out.
    Nav_IndexFloats();
    Nav_IndexSecrets();
    {
        int32_t bsect = 0, blinks = 0;
        for (int s = 0; s < numsectors; s++) bsect += BotNav_IsBreakable(s);
        for (int32_t l = 0; l < g_nav.numLinks; l++) blinks += !!(g_nav.links[l].flags & NLF_BREAK);
        LOG_F(INFO, "BotNav: %d breakable-wall sectors, %d triggers, %d links through them", bsect, g_nav.numBreakTriggers, blinks);
        if (bot_debug)
            for (int s = 0; s < numsectors; s++)
                if (BotNav_IsBreakable(s))
                {
                    int32_t charges = 0, cracks = 0;
                    for (int32_t i = 0; i < g_nav.numBreakTriggers; i++)
                        if (g_nav.breakTriggers[i].hitag == BotNav_BreakHitag(s))
                            (g_nav.breakTriggers[i].explosive ? cracks : charges)++;
                    OSD_Printf("BREAKABLE sect %d hitag %d shut %d nodes %d charges %d cracks %d\n", s, BotNav_BreakHitag(s), BotNav_BreakShut(s),
                               g_nav.sectNumNodes[s], charges, cracks);
                }
    }
    if (bot_debug >= 2)
        Nav_DebugPuzzles();
    Nav_MarkSwingSweeps();
    Nav_ComputeReachStats();

    uint64_t const freq = max<uint64_t>(timerGetPerformanceFrequency(), 1);
    g_nav.buildMs       = (int32_t)((timerGetPerformanceCounter() - t0) * 1000 / freq);
    {
        static uint32_t buildCount;
        g_nav.generation = ++buildCount;
    }

    LOG_F(INFO, "BotNav: %" PRId64 " move tests (%d ms), %" PRId64 " jump tests (%d ms)", navStatMoves, (int)(navStatMoveTime * 1000 / freq), navStatJumps,
          (int)(navStatJumpTime * 1000 / freq));
    navStatMoves = navStatJumps = 0;
    navStatMoveTime = navStatJumpTime = 0;
    {
        int32_t locked = 0, solvable = 0;
        for (int s = 0; s < numsectors; s++)
        {
            int32_t const base = Nav_SectLotag(s);
            if ((sector[s].lotag & 16384) && (uint16_t)sector[s].lotag < 32767 && (Nav_IsDoorLotag(base) || Nav_IsLiftLotag(base)))
                locked++, solvable += (g_nav.sectUnlockSwitch[s] >= 0);
        }
        LOG_F(INFO, "BotNav: %d switches, %d locked sectors (%d with a known switch), %d lifts", g_nav.numSwitches, locked, solvable, g_nav.numLifts);
    }
    LOG_F(INFO, "BotNav: %d nodes, %d links, %d/%d items and %d/%d spawns reachable, built in %d ms", g_nav.numNodes, g_nav.numLinks, g_nav.numItemsReachable,
          g_nav.numItems, g_nav.numSpawnsReachable, g_nav.numSpawns, g_nav.buildMs);

    // Queued from autoexec.cfg, which runs before any netgame is set up:
    // check again that this is offline (Nav_Why edits sectors for a moment).
    for (int32_t q = 0; q < navWhyQueued && numplayers < 2; q++)
    {
        navWhyLevel = navWhyQueue[q][2];
        if (navWhyQueue[q][3])
            Nav_WhyPair(navWhyQueue[q][0], navWhyQueue[q][1]);
        else
            Nav_Why(navWhyQueue[q][0], navWhyQueue[q][1]);
    }
    navWhyQueued = 0;

    if (navPendingSplit[0] && numplayers < 2)
        Nav_SplitReport(navPendingSplit);
    navPendingSplit[0] = 0;
    if (navPendingDump[0])
    {
        Nav_Dump(navPendingDump);
        navPendingDump[0] = 0;
    }
}

bool BotNav_CanWalkTo(vec3_t const *eyePos, int16_t sect, int32_t to, int32_t *maxDrop, bool *blockedByPlayer, int32_t feetZ, bool *crouched, int16_t *doorSect,
                      bool *hazard)
{
    if (hazard)
        *hazard = false;
    *maxDrop = 0;
    if (crouched)
        *crouched = false;
    if (doorSect)
        *doorSect = -1;
    if (blockedByPlayer)
        *blockedByPlayer = false;
    if (!g_nav.built || (unsigned)sect >= (unsigned)numsectors || (unsigned)to >= (unsigned)g_nav.numNodes)
        return false;

    NavNode_t a;
    Bmemset(&a, 0, sizeof(a));
    // Start from where the player really stands (a crate top, a ledge edge)
    // when the caller knows it; else on the sector floor.
    a.pos   = { eyePos->x, eyePos->y, (feetZ != INT32_MIN) ? feetZ : getflorzofslope(sect, eyePos->x, eyePos->y) };
    a.ceilz = getceilzofslope(sect, eyePos->x, eyePos->y);
    a.sect  = sect;

    int32_t const lotag = Nav_SectLotag(sect);
    if (lotag == ST_1_ABOVE_WATER)
        a.flags |= NNF_WATER;
    else if (lotag == ST_2_UNDERWATER)
        a.flags |= NNF_UNDERWATER;

    NavMoveInfo_t info;
    bool          ok = Nav_TestMoveInner(&a, &g_nav.nodes[to], false, &info);
    // In a crawl space, crouched (E2L11 65: a spawn in a cubby whose nodes
    // a standing walk never reached, so the start node fell back to a dead one).
    if (!ok && info.fail == NAVFAIL_HEADROOM)
    {
        ok = Nav_TestMoveInner(&a, &g_nav.nodes[to], true, &info);
        if (crouched)
            *crouched = ok;
    }
    *maxDrop         = info.maxDrop;
    if (blockedByPlayer)
    {
        int32_t const hit = info.blockHit;
        *blockedByPlayer  = !ok && (hit & 49152) == 49152 && sprite[hit & (MAXSPRITES - 1)].picnum == APLAYER;
    }
    if (doorSect)
        *doorSect = (int16_t)info.doorSect;
    if (hazard)
        *hazard = info.hazard != 0;
    return ok;
}

// A random node of a trap region (a bot that cannot get back to the main
// area patrols the part it is in), avoiding hazards, teleporters and doors.
int32_t BotNav_RandomTrapNode(int32_t *seed, int32_t region)
{
    if (!g_nav.built || !g_nav.trapRegion || region < 0 || region >= g_nav.numTrapRegions)
        return -1;
    int32_t const size = g_nav.trapRegionSize[region];
    if (size <= 0)
        return -1;
    uint16_t const avoid = NNF_HAZARD | NNF_TELEPORTER | NNF_DOOR | NNF_ORPHAN | NNF_DEADLY;
    for (int tries = 0; tries < 4; tries++)
    {
        int32_t k = (int32_t)((uint32_t)seed_krand(seed) % (uint32_t)size);
        for (int32_t i = 0; i < g_nav.numNodes; i++)
            if (g_nav.trapRegion[i] == region && k-- == 0)
            {
                if (!(g_nav.nodes[i].flags & avoid))
                    return i;
                break;
            }
    }
    return -1;
}

int32_t BotNav_TrapRegion(int32_t node)
{
    return (g_nav.trapRegion && (unsigned)node < (unsigned)g_nav.numNodes) ? g_nav.trapRegion[node] : -1;
}

int32_t BotNav_TrapExitFuel(int32_t region)
{
    return (g_nav.trapExitFuel && (unsigned)region < (unsigned)g_nav.numTrapRegions) ? g_nav.trapExitFuel[region] : INT32_MAX;
}

int32_t BotNav_RandomNode(int32_t *seed)
{
    if (!g_nav.built || g_nav.mainComponentSize <= 0)
        return -1;

    // Pick the k-th node of the main component, skipping a few tries' worth
    // of places nobody should idle in (hazards, lifts, teleporters, water).
    uint16_t const avoid = NNF_HAZARD | NNF_LIFT | NNF_TELEPORTER | NNF_UNDERWATER | NNF_CROUCH | NNF_DOOR | NNF_ORPHAN;
    for (int tries = 0; tries < 4; tries++)
    {
        int32_t k = (int32_t)((uint32_t)seed_krand(seed) % (uint32_t)g_nav.mainComponentSize);
        for (int32_t i = 0; i < g_nav.numNodes; i++)
            if (g_nav.nodes[i].component == g_nav.mainComponent && k-- == 0)
            {
                // Not inside trains: they are only reachable while docked.
                int32_t const f     = BotNav_NodeFrame(i);
                bool const    train = f >= 0 && sprite[g_nav.frames[f].sprite].lotag != SE_0_ROTATING_SECTOR;
                if (!(g_nav.nodes[i].flags & avoid) && !train && !BotNav_IsTrap(i))
                    return i;
                break;
            }
    }
    return -1;
}

// ---- Reporting / debug ----------------------------------------------------

static char const *navLinkTypeNames[NL_NUMTYPES] = { "walk", "crouch", "drop", "jump", "swim", "dive", "surface", "teleport", "ride", "jetpack" };

void BotNav_PrintStats(void)
{
    if (!g_nav.built)
    {
        OSD_Printf("BotNav: no graph\n");
        return;
    }

    OSD_Printf("BotNav: %d nodes, %d links, main component %d nodes, build %d ms\n", g_nav.numNodes, g_nav.numLinks, g_nav.mainComponentSize, g_nav.buildMs);
    for (int i = 0; i < NL_NUMTYPES; i++)
        if (g_nav.linkTypeCount[i])
            OSD_Printf("  %-8s %d\n", navLinkTypeNames[i], g_nav.linkTypeCount[i]);
    OSD_Printf("  items reachable %d/%d, spawns %d/%d\n", g_nav.numItemsReachable, g_nav.numItems, g_nav.numSpawnsReachable, g_nav.numSpawns);
}

void BotNav_WriteReportJSON(FILE *f)
{
    fprintf(f,
            "  \"nav\": {\"nodes\": %d, \"links\": %d, \"buildMs\": %d, \"mainComponent\": %d, \"items\": %d, \"itemsReachable\": %d, "
            "\"itemReachPct\": %.1f, \"spawns\": %d, \"spawnsReachable\": %d, \"linkTypes\": {",
            g_nav.numNodes, g_nav.numLinks, g_nav.buildMs, g_nav.mainComponentSize, g_nav.numItems, g_nav.numItemsReachable,
            g_nav.numItems ? 100.0 * g_nav.numItemsReachable / g_nav.numItems : 100.0, g_nav.numSpawns, g_nav.numSpawnsReachable);
    for (int i = 0; i < NL_NUMTYPES; i++) fprintf(f, "%s\"%s\": %d", i ? ", " : "", navLinkTypeNames[i], g_nav.linkTypeCount[i]);
    fprintf(f, "}},\n");
}

void BotNav_WriteBotJSON(FILE *f, int playerNum)
{
    UNREFERENCED_PARAMETER(f);
    UNREFERENCED_PARAMETER(playerNum);
}

void BotNav_DrawOverhead(int32_t cposx, int32_t cposy, int32_t xvect, int32_t yvect, int32_t xvect2, int32_t yvect2)
{
    if (!bot_nav_show || !g_nav.built)
        return;

    static uint8_t const linkColor[NL_NUMTYPES] = { 192, 160, 208, 248, 145, 145, 145, 120, 120, 96 };

    auto project = [&](int32_t wx, int32_t wy, int32_t *sx, int32_t *sy)
    {
        int32_t const ox = wx - cposx, oy = wy - cposy;
        *sx = dmulscale16(ox, xvect, -oy, yvect) + (xdim << 11);
        *sy = dmulscale16(oy, xvect2, ox, yvect2) + (ydim << 11);
    };

    for (int32_t i = 0; i < g_nav.numNodes; i++)
    {
        auto const n = &g_nav.nodes[i];
        int32_t    x1, y1;
        project(n->pos.x, n->pos.y, &x1, &y1);

        if (bot_nav_show >= 2)
        {
            for (int32_t l = n->firstLink, le = l + n->numLinks; l < le; l++)
            {
                auto const link = &g_nav.links[l];
                if (link->to < i && link->type == NL_WALK)
                    continue;  // Draw each two-way walk once.
                int32_t x2, y2;
                project(g_nav.nodes[link->to].pos.x, g_nav.nodes[link->to].pos.y, &x2, &y2);
                renderDrawLine(x1, y1, x2, y2, linkColor[link->type]);
            }
        }

        uint8_t const col = (n->flags & NNF_ORPHAN) ? 139 : (n->component == g_nav.mainComponent) ? 31 : 234;
        renderDrawLine(x1 - (2 << 12), y1, x1 + (2 << 12), y1, col);
        renderDrawLine(x1, y1 - (2 << 12), x1, y1 + (2 << 12), col);
    }
}

static void Nav_Dump(char const *fileName)
{
    FILE *f = Bfopen(fileName, "w");
    if (!f)
        return;

    for (int32_t i = 0; i < numsectors; i++)
        fprintf(f, "S %d %d %d %d %d %d %d\n", i, (int)sector[i].lotag, (int)sector[i].hitag, (int)sector[i].floorz, (int)sector[i].ceilingz,
                (int)sector[i].floorpicnum, (int)sector[i].extra);
    for (int32_t sct = 0; sct < numsectors; sct++)
        for (int32_t w = sector[sct].wallptr, we = w + sector[sct].wallnum; w < we; w++)
            fprintf(f, "W %d %d %d %d %d %d %d %d\n", (int)wall[w].x, (int)wall[w].y, (int)wall[wall[w].point2].x, (int)wall[wall[w].point2].y,
                    wall[w].nextsector >= 0 ? 1 : 0, sct, (int)wall[w].nextsector, (int)wall[w].cstat);
    for (int32_t i = 0; i < g_nav.numNodes; i++)
    {
        auto const n = &g_nav.nodes[i];
        // ... trap region (-1: none) and moving sector (-1: none) last.
        fprintf(f, "N %d %d %d %d %d %d %d %d %d %d\n", i, n->pos.x, n->pos.y, n->pos.z, n->sect, n->flags, n->component == g_nav.mainComponent ? 0 : 1, n->component,
                BotNav_TrapRegion(i), BotNav_NodeFrame(i));
    }
    for (int32_t i = 0; i < g_nav.numNodes; i++)
    {
        auto const n = &g_nav.nodes[i];
        for (int32_t l = n->firstLink, le = l + n->numLinks; l < le; l++)
            // ... swing panel or bridge (-1: none), then the door, lift or breakable sector (-1: none).
            fprintf(f, "L %d %d %d %d %d %d %d\n", i, g_nav.links[l].to, g_nav.links[l].type, g_nav.links[l].flags, g_nav.links[l].cost, BotNav_LinkSwing(l),
                    (int)g_nav.links[l].sect);
    }
    // Moving sectors: index, effector sprite, sector, effector lotag.
    for (int32_t i = 0; i < g_nav.numFrames; i++)
        fprintf(f, "F %d %d %d %d\n", i, g_nav.frames[i].sprite, g_nav.frames[i].sect, (int)sprite[g_nav.frames[i].sprite].lotag);
    for (int32_t i = 0; i < g_numPlayerSprites; i++)
        fprintf(f, "P %d %d %d %d\n", g_playerSpawnPoints[i].pos.x, g_playerSpawnPoints[i].pos.y, g_playerSpawnPoints[i].pos.z, g_playerSpawnPoints[i].sectnum);
    for (int32_t s = 0; s < MAXSPRITES; s++)
    {
        auto const spr = &sprite[s];
        if (spr->statnum == MAXSTATUS || (spr->statnum != STAT_ACTOR && spr->statnum != STAT_ZOMBIEACTOR) || !BotNav_IsPickup(spr->picnum))
            continue;
        vec3_t pos = Nav_ItemArrivedPos(spr);
        fprintf(f, "I %d %d %d %d %d\n", (int)spr->x, (int)spr->y, (int)spr->z, (int)spr->sectnum, BotNav_ItemNode(&pos, spr->sectnum));
    }
    for (int ALL_PLAYERS(i)) fprintf(f, "B %d %d %d %d\n", i, g_player[i].ps->pos.x, g_player[i].ps->pos.y, g_player[i].isBot);

    Bfclose(f);
    OSD_Printf("bot_nav_dump: wrote %s\n", fileName);
}

static int osdcmd_bot_nav_dump(osdcmdptr_t parm)
{
    char const *fileName = (parm->numparms >= 1) ? parm->parms[0] : "navdump.txt";

    if (!g_nav.built)
        Bstrncpyz(navPendingDump, fileName, sizeof(navPendingDump));  // Dump once the next graph is built.
    else
        Nav_Dump(fileName);

    return OSDCMD_OK;
}

static int osdcmd_bot_split_report(osdcmdptr_t parm)
{
    if (numplayers > 1)
    {
        OSD_Printf("bot_split_report: offline only\n");
        return OSDCMD_OK;
    }
    char const *fileName = (parm->numparms >= 1) ? parm->parms[0] : "splitreport.txt";
    if (!g_nav.built)
        Bstrncpyz(navPendingSplit, fileName, sizeof(navPendingSplit));  // Once the next graph is built.
    else
        Nav_SplitReport(fileName);
    return OSDCMD_OK;
}

static int osdcmd_bot_nav_why(osdcmdptr_t parm)
{
    // Debug probe: it temporarily edits sectors, so keep it out of netgames.
    if (numplayers > 1)
    {
        OSD_Printf("bot_nav_why: offline only\n");
        return OSDCMD_OK;
    }

    if (parm->numparms < 2)
        return OSDCMD_SHOWHELP;
    // "n123 n456": a node pair instead of two sectors.
    bool const    nodes = (parm->parms[0][0] == 'n' && parm->parms[1][0] == 'n');
    int32_t const a = Batol(parm->parms[0] + nodes), b = Batol(parm->parms[1] + nodes), level = (parm->numparms >= 3) ? Batol(parm->parms[2]) : 0;
    if (g_nav.built)
    {
        navWhyLevel = level;
        if (nodes)
            Nav_WhyPair(a, b);
        else
            Nav_Why(a, b);
    }
    else if (navWhyQueued < (int32_t)ARRAY_SIZE(navWhyQueue))
    {
        navWhyQueue[navWhyQueued][0] = a, navWhyQueue[navWhyQueued][1] = b, navWhyQueue[navWhyQueued][2] = level, navWhyQueue[navWhyQueued][3] = nodes;
        navWhyQueued++;
    }
    else
        OSD_Printf("bot_nav_why: queue full (%d), dropped\n", (int)ARRAY_SIZE(navWhyQueue));
    return OSDCMD_OK;
}

void BotNav_RegisterCommands(void)
{
    OSD_RegisterFunction("bot_nav_why", "bot_nav_why <sectA> <sectB> [liftLevel] | n<nodeA> n<nodeB>: explain why two sectors (their closest nodes) or two nodes are not linked", osdcmd_bot_nav_why);
    OSD_RegisterFunction("bot_split_report", "bot_split_report [file]: (offline) why each graph region outside the main one is cut off: border pairs tested both ways", osdcmd_bot_split_report);
    OSD_RegisterFunction("bot_nav_dump", "bot_nav_dump [file]: write the nav graph, walls, spawns and items to a text file", osdcmd_bot_nav_dump);

    static osdcvardata_t cvar_nav_show
    = { "bot_nav_show", "bot_nav_show: draw the bot nav graph on the 2D map (1 = nodes, 2 = nodes + links)", (void *)&bot_nav_show, CVAR_INT, 0, 2 };
    OSD_RegisterCvar(&cvar_nav_show, osdcmd_cvar_set);
}
