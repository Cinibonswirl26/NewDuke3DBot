//-------------------------------------------------------------------------
/*
Copyright (C) 2026 - NewDuke3DBot contributors

This file is part of NetDuke32.

NetDuke32 is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License version 2
as published by the Free Software Foundation.
*/
//-------------------------------------------------------------------------

// A* path planning over the nav graph and path following. See bot_path.h.
//
// DETERMINISM: runs inside the lockstep game tick on every peer. Only synced
// state is read, the heap breaks ties by node index, and budgets count node
// expansions (never time).

#include "duke3d.h"
#include "osd.h"
#include "bot_path.h"
#include "bot_nav.h"

BotPath_t botPaths[MAXPLAYERS];
int32_t   bot_path_show;

#define BOTPATH_BAD_PENALTY  (60 * NAV_COST_SCALE)
#define BOTPATH_BAD_TICKS    (10 * REALGAMETICSPERSEC)
#define BOTPATH_STUCK_TICKS  (REALGAMETICSPERSEC + REALGAMETICSPERSEC / 2)
#define BOTPATH_REPLAN_TICKS (3 * REALGAMETICSPERSEC)
#define BOTPATH_MAXINPUT     2880
#define BOTPATH_LIFTWAIT_TICKS (10 * REALGAMETICSPERSEC)  // Longest lift wait or ride before it counts as stuck.
#define BOTPATH_SWINGWAIT_TICKS (4 * REALGAMETICSPERSEC)   // Longest wait for a swing door to stop turning.
#define USE_BACKSTOP_DIST    (1280 + 512)  // Use reach plus more than a tick of movement.
#define USE_MOVE_MARGIN         512           // More than a tick of movement.

// A move that does nothing: no weapon wish, nothing to aim at.
static inline void Path_ClearMove(BotMove_t *out)
{
    Bmemset(out, 0, sizeof(BotMove_t));
    out->aimSprite  = -1;
    out->aimWall    = -1;
    out->wantWeapon = -1;
}

static inline int32_t Path_Dist2D(int32_t dx, int32_t dy)
{
    // 64-bit square: in 32 bits it overflows beyond about 46,000 units.
    uint64_t const d2 = (uint64_t)((int64_t)dx * dx + (int64_t)dy * dy);
    return ksqrt((uint32_t)min<uint64_t>(d2, UINT32_MAX));
}

// neartag finds a sprite only at a probe height (P_CheckSectors: eye level,
// 8 and 16 units lower) that its picture spans (try_facespr_intersect). One
// well above or below, on another floor, can't be pressed this tick.
static bool Path_SpriteAtUseHeight(int32_t i, int32_t eyeZ)
{
    int32_t       siz;
    int32_t const bottom = sprite[i].z + spriteheightofsptr((uspriteptr_t)&sprite[i], &siz, 1);
    int32_t const margin = 64 << 8;  // More than a tick of jumping or falling.
    return bottom >= eyeZ - margin && bottom - siz <= eyeZ + (16 << 8) + margin;
}

// Could a Use probe along angle, from up to a tick of movement away, reach
// sprite i? neartag tests every sprite like a face sprite: its centre must
// lie ahead of the probe, within tile width * xrepeat / sqrt(128) of the ray
// (try_facespr_intersect). The margin covers more than a tick of movement.
static bool Path_SpriteAhead(int32_t i, DukePlayer_t const *p, int32_t angle)
{
    int32_t const dx = sprite[i].x - p->pos.x, dy = sprite[i].y - p->pos.y;
    int32_t const c = sintable[(angle + 512) & 2047], s = sintable[angle & 2047];
    int32_t const ahead = (dx * c + dy * s) >> 14;  // |dx|, |dy| < USE_BACKSTOP_DIST: no overflow.
    int32_t const side  = klabs(dx * s - dy * c) >> 14;
    int32_t const width = tilesiz[sprite[i].picnum].x * sprite[i].xrepeat / 11 + 1;
    return ahead > -USE_MOVE_MARGIN && side <= width + USE_MOVE_MARGIN;
}

// Use presses whatever neartag finds first. Never press it when that is an
// exit switch or the nuke button: in deathmatch it would end the round.
static bool Path_SafeToUse(DukePlayer_t const *p, int32_t angle)
{
    // Anything that ends the level within reach: don't touch Use at all.
    for (int32_t i = headspritesect[p->cursectnum]; i >= 0; i = nextspritesect[i])
        if (tileGetMapping(sprite[i].picnum) >= NUKEBUTTON__ && tileGetMapping(sprite[i].picnum) <= NUKEBUTTON__ + 3)
            return false;

    // Same probes as P_CheckSectors: eye height, then 8 and 16 units lower.
    for (int32_t dz = 0; dz <= (16 << 8); dz += (8 << 8))
    {
        int16_t tagSect, tagWall, tagSprite;
        int32_t tagDist;
        neartag(p->pos.x, p->pos.y, p->pos.z + dz, p->cursectnum, angle, &tagSect, &tagWall, &tagSprite, &tagDist, 1280L, 1, NULL);

        if (tagWall >= 0 && (uint16_t)wall[tagWall].lotag == 65535)
            return false;
        if (tagSprite >= 0
            && ((uint16_t)sprite[tagSprite].lotag == 65535
                || (tileGetMapping(sprite[tagSprite].picnum) >= NUKEBUTTON__ && tileGetMapping(sprite[tagSprite].picnum) <= NUKEBUTTON__ + 3)))
            return false;
        if (tagSect >= 0 || tagWall >= 0 || tagSprite >= 0)
            break;  // The engine stops at the first height that finds something.
    }

    // Backstop: anything that ends the level within reach, in any sector. The
    // engine's own probe (P_CheckSectors) runs after this tick's move, from
    // sprite[p->i].sectnum, so the probe above can miss what it will find:
    // E4L8 seed 1 ended at tick 794 that way. Nuke buttons are STAT_MISC, so
    // scan every stat list; the radius covers the 1280 Use reach plus a tick
    // of movement. Sprites on another floor are out of the probes' reach
    // (E2L5's nuke buttons stand above two doors and a door switch), and so
    // are sprites off to the side or behind: E4L8's nuke button behind the
    // window of sector 323 kept bots from the switch that lets them out.
    int32_t const reach = USE_BACKSTOP_DIST;
    for (int32_t stat = 0; stat < MAXSTATUS; stat++)
        for (int32_t i = headspritestat[stat]; i >= 0; i = nextspritestat[i])
        {
            bool const nuke = tileGetMapping(sprite[i].picnum) >= NUKEBUTTON__ && tileGetMapping(sprite[i].picnum) <= NUKEBUTTON__ + 3;
            if ((nuke || (uint16_t)sprite[i].lotag == 65535) && klabs(sprite[i].x - p->pos.x) < reach && klabs(sprite[i].y - p->pos.y) < reach
                && Path_SpriteAtUseHeight(i, p->pos.z) && Path_SpriteAhead(i, p, angle))
                return false;
        }
    for (int32_t w = 0; w < numwalls; w++)
        if ((uint16_t)wall[w].lotag == 65535 && klabs(wall[w].x - p->pos.x) < reach && klabs(wall[w].y - p->pos.y) < reach)
            return false;

    return true;
}

void BotPath_Reset(int playerNum)
{
    auto          bp    = &botPaths[playerNum];
    int32_t const plans = bp->plans, failed = bp->plansFailed, stuck = bp->stuckEvents, ok = bp->goalsReached, bad = bp->goalsFailed, repaths = bp->repaths,
                  avoids = bp->avoidEvents;
    BotPathStats_t const stats = bp->stats;
    Bmemset(bp, 0, sizeof(BotPath_t));
    bp->goalNode     = -1;
    bp->detourSwitch = -1;
    bp->detourUntil  = INT32_MIN / 2;  // No pause before the first detour (gameTick starts at 0).
    bp->startNode    = -1;
    bp->blastSect    = -1;
    // Keep statistics across respawns.
    bp->plans = plans, bp->plansFailed = failed, bp->stuckEvents = stuck, bp->goalsReached = ok, bp->goalsFailed = bad, bp->repaths = repaths;
    bp->avoidEvents = avoids;
    bp->stats = stats;
}

// Doors a bot pressed Use on lately (gameTick + 1; 0: none). Every bot's
// input for a tick is made before any of it runs, so two bots at one door
// both saw it shut and both pressed: the second press reversed the first.
// The first bot to think claims the door; bots think in player index order
// on every peer, so the claim is the same everywhere.
#define BOTPATH_DOORCLAIM_TICKS 8
static int32_t doorUseClaim[MAXSECTORS];
static int16_t doorClaimedNow = -1;  // Claimed by the bot thinking now (-1: none), released if its Use is vetoed.

static bool Path_ClaimDoorUse(int16_t sect)
{
    if ((unsigned)sect >= (unsigned)numsectors)
        return true;
    if (doorUseClaim[sect] && (uint32_t)(gameTick + 1 - doorUseClaim[sect]) < BOTPATH_DOORCLAIM_TICKS)
        return false;
    doorUseClaim[sect] = gameTick + 1;
    doorClaimedNow     = sect;
    return true;
}

// The same for switches a detour presses or shoots, by the sector of their
// stand node: two presses of a toggling switch in one tick undo each other,
// and the two bots would then keep pressing in step (a lock switch locks its
// door back; a combination's switch flips back).
static int32_t switchUseClaim[MAXSECTORS];
static uint8_t switchUseClaimBy[MAXSECTORS];  // The claim's player: a bot's own claim does not stop it.

static bool Path_ClaimSwitchUse(int playerNum, NavSwitch_t const *sw)
{
    int16_t const sect = (unsigned)sw->standNode < (unsigned)g_nav.numNodes ? g_nav.nodes[sw->standNode].sect : -1;
    if ((unsigned)sect >= (unsigned)numsectors)
        return true;
    if (switchUseClaim[sect] && switchUseClaimBy[sect] != playerNum && (uint32_t)(gameTick + 1 - switchUseClaim[sect]) < BOTPATH_DOORCLAIM_TICKS)
        return false;
    switchUseClaim[sect]   = gameTick + 1;
    switchUseClaimBy[sect] = (uint8_t)playerNum;
    return true;
}

void BotPath_ResetAll(void)
{
    Bmemset(botPaths, 0, sizeof(botPaths));
    Bmemset(doorUseClaim, 0, sizeof(doorUseClaim));
    Bmemset(switchUseClaim, 0, sizeof(switchUseClaim));
    Bmemset(switchUseClaimBy, 0, sizeof(switchUseClaimBy));
    for (int i = 0; i < MAXPLAYERS; i++)
        botPaths[i].goalNode = -1, botPaths[i].detourSwitch = -1, botPaths[i].startNode = -1, botPaths[i].blastSect = -1, botPaths[i].detourUntil = INT32_MIN / 2;
}

// ---- A* -------------------------------------------------------------------

typedef struct
{
    int32_t f, node;
} HeapItem_t;

static uint32_t    costFieldClosed;
static bool        costFieldComplete;  // ...and it ran out of nodes, not of budget.
static bool        astarBudgetHit;  // The last AStar_Search stopped at its budget, not for want of links.
static int32_t    *astarG;
static int32_t    *astarParent;      // Parent node.
static int32_t    *astarParentLink;  // Link index used to reach the node.
static uint32_t   *astarStamp;       // gen*2 = open/seen, gen*2+1 = closed.
static int32_t     astarCap;
static uint32_t    astarGen;
static HeapItem_t *heap;
static int32_t     heapLen, heapCap;

static void AStar_Reserve(void)
{
    if (g_nav.numNodes <= astarCap)
        return;

    astarCap        = g_nav.numNodes;
    astarG          = (int32_t *)Xrealloc(astarG, astarCap * sizeof(int32_t));
    astarParent     = (int32_t *)Xrealloc(astarParent, astarCap * sizeof(int32_t));
    astarParentLink = (int32_t *)Xrealloc(astarParentLink, astarCap * sizeof(int32_t));
    astarStamp      = (uint32_t *)Xrealloc(astarStamp, astarCap * sizeof(uint32_t));
    Bmemset(astarStamp, 0, astarCap * sizeof(uint32_t));
    astarGen = 0;
}

static inline bool Heap_Less(HeapItem_t const &a, HeapItem_t const &b)
{
    return (a.f < b.f) || (a.f == b.f && a.node < b.node);
}

static void Heap_Push(int32_t f, int32_t node)
{
    if (heapLen >= heapCap)
    {
        heapCap = max(heapCap * 2, 4096);
        heap    = (HeapItem_t *)Xrealloc(heap, heapCap * sizeof(HeapItem_t));
    }
    int32_t i = heapLen++;
    heap[i]   = { f, node };
    while (i > 0)
    {
        int32_t const parent = (i - 1) >> 1;
        if (!Heap_Less(heap[i], heap[parent]))
            break;
        swap(&heap[i], &heap[parent]);
        i = parent;
    }
}

static HeapItem_t Heap_Pop(void)
{
    HeapItem_t const top = heap[0];
    heap[0]              = heap[--heapLen];
    int32_t i            = 0;
    for (;;)
    {
        int32_t const l = 2 * i + 1, r = l + 1;
        int32_t       m = i;
        if (l < heapLen && Heap_Less(heap[l], heap[m]))
            m = l;
        if (r < heapLen && Heap_Less(heap[r], heap[m]))
            m = r;
        if (m == i)
            break;
        swap(&heap[i], &heap[m]);
        i = m;
    }
    return top;
}

static inline int32_t AStar_Heuristic(int32_t node, vec3_t const *goal)
{
    auto const n = &g_nav.nodes[node];
    return (Path_Dist2D(n->pos.x - goal->x, n->pos.y - goal->y) * NAV_COST_SCALE) / NAV_RUNSPEED;
}

#define BOTPATH_LOCKED_PENALTY (20 * REALGAMETICSPERSEC * NAV_COST_SCALE)

// A swing door: an ST23 sector with its SE11 (the panel the bot opens).
static inline bool Path_IsSwingDoor(int16_t sect)
{
    return (unsigned)sect < (unsigned)numsectors && (sector[sect].lotag & 0x3fff) == ST_23_SWINGING_DOOR && BotNav_SwingSE(sect) >= 0;
}

// Use reverses a door that is moving (G_OperateSectors toggles lotag bit
// 0x8000, which is set while the door is opening or open). Pressing it again
// while the door opens would shut it in our face: only press when it is not
// already on its way open.
// Is a door that opens by changing its heights too low to pass? Open means
// standing height, or as far as the door goes when that is lower: a ceiling
// door opens to the nearest neighbouring ceiling above its floor, which in a
// crawl space is under standing height (E4L11 53 opens to 32 units). Counted
// shut when open, it drew Use after Use, each one turning it back.
static bool Path_HeightDoorLow(int16_t sect)
{
    // A fence door keeps its headroom: shut means its fence is in the way.
    if (BotNav_IsFenceDoor(sect))
        return BotNav_FenceShut(sect);
    int32_t need = 44 << 8;
    if ((sector[sect].lotag & 0x3fff) == ST_20_CEILING_DOOR)
    {
        int const n = nextsectorneighborz(sect, sector[sect].floorz, -1, -1);
        if (n >= 0)
            need = min(need, sector[sect].floorz - sector[n].ceilingz);
    }
    return (sector[sect].floorz - sector[sect].ceilingz) < need;
}

static bool Path_DoorOpening(int16_t sect)
{
    if ((unsigned)sect >= (unsigned)numsectors)
        return false;
    if (BotNav_IsSEDoor(sect))
        return BotNav_SEDoorMoving(sect);  // Operating it again would stop it.
    if (BotNav_IsOneShot(sect))
        return BotNav_OneShotMoving(sect);
    if (Path_IsSwingDoor(sect))
        return BotNav_SwingMoving(sect);  // Turning either way: Use does nothing until it stops.
    if (BotNav_SlideSE(sect) >= 0)
        return (sector[sect].lotag & 0x8000) && BotNav_SlideMoving(sect);
    if (BotNav_StarDoorMoving(sect))
        return true;  // Use now would turn the panels back.
    if (BotNav_IsFlatStretch(sect) && BotNav_StretchSE(sect) >= 0)
        return (sector[sect].lotag & 0x8000) && BotNav_StretchMoving(sect);
    bool const moving = GetAnimationGoal(sect, SECTANIM_CEILING) != -1 || GetAnimationGoal(sect, SECTANIM_FLOOR) != -1;
    return (sector[sect].lotag & 0x8000) && moving;
}

// Locked and shut, or a remote door that is shut: needs a switch. A locked
// door that something else opened is passable.
static inline bool Path_SectorLockedShut(int16_t sect)
{
    if ((unsigned)sect >= (unsigned)numsectors)
        return false;
    // A turning bridge out of its place (or on its way out): its switch
    // turns it back (SE extra 3). A gate neither out nor on its way out:
    // its switch turns it out (extra 1).
    int16_t const bridge = BotNav_BridgeSE(sect);
    if (bridge >= 0)
        return BotNav_IsGate(sect) ? !BotNav_GateOpen(sect) : (!BotNav_BridgeAtRest(sect) && sprite[bridge].extra != 3);
    int16_t const field = BotNav_FieldWall(sect);
    if (field >= 0)
        return (wall[field].cstat & CSTAT_WALL_BLOCK) != 0;
    // A room its movers take elsewhere once, for good: shut until it gets
    // where the graph was built (on its way there it is opening).
    if (BotNav_IsOneShot(sect))
        return !BotNav_OneShotDone(sect) && !BotNav_OneShotMoving(sect);
    bool const    locked     = (sector[sect].lotag & 16384) != 0;
    int32_t const lotag      = sector[sect].lotag & 0x3fff;
    bool const    heightDoor = (lotag == ST_20_CEILING_DOOR || lotag == ST_21_FLOOR_DOOR || lotag == ST_22_SPLITTING_DOOR || lotag == ST_29_TEETH_DOOR)
                          || BotNav_IsSEDoor(sect);
    bool const shut = Path_HeightDoorLow(sect);

    // Star doors keep their heights: shut while their panels meet (an ST26
    // also splits its heights).
    if (BotNav_IsStarDoor(sect))
    {
        if (!locked && !BotNav_IsRemoteDoor(sect))
            return false;
        return BotNav_StarDoorShut(sect) || (lotag == ST_26_SPLITTING_ST_DOOR && shut && !Path_DoorOpening(sect));
    }

    // Swing and sliding doors keep their heights: open is bit 0x8000.
    bool const stateDoor = Path_IsSwingDoor(sect) || BotNav_SlideSE(sect) >= 0;
    if (locked)
        return stateDoor ? !(sector[sect].lotag & 0x8000) : (!heightDoor || shut);
    if (!BotNav_IsRemoteDoor(sect))
        return false;
    // Remote door: shut and not already on its way open.
    return heightDoor ? (shut && !Path_DoorOpening(sect)) : !(sector[sect].lotag & 0x8000);
}

bool BotPath_SectorLockedShut(int16_t sect)
{
    return Path_SectorLockedShut(sect);
}

static inline bool Path_StillLocked(NavLink_t const *l)
{
    return (l->flags & NLF_LOCKED) && Path_SectorLockedShut(l->sect);
}

// The first of the link's further doors (BotNav_LinkDoor2) that is shut and needs a switch, else -1.
static inline int16_t Path_Door2Shut(int32_t link)
{
    for (int32_t k = 0; k < 2; k++)
    {
        int16_t const d = BotNav_LinkDoor2(link, k);
        if (d < 0)
            break;
        if (Path_SectorLockedShut(d))
            return d;
    }
    return -1;
}

// A touchplate with a hitag counts down its uses; at none it never fires
// again (t_data[5]).
static inline bool Path_SwitchSpent(NavSwitch_t const *sw)
{
    return sw->touch && (unsigned)sw->spriteNum < MAXSPRITES && actor[sw->spriteNum].t_data[5] == 1;
}

// A sprite switch is a face to neartag (try_facespr_intersect): a Use probe
// finds it only at a height within the sprite. P_CheckSectors probes at the
// eye and 8 and 16 units under it, and the eye rests about 40 units over the
// floor standing, 18 crouching. Wall switches are found in 2D at any height.
static inline void Path_SpriteSpanZ(int32_t spriteNum, int32_t *top, int32_t *bottom)
{
    int32_t height = 0;
    *bottom        = sprite[spriteNum].z + spriteheightofs(spriteNum, &height, 1);
    *top           = *bottom - height;
}

// Can Use find switch sw from the floor at fz? 0: no, 1: standing, 2: only
// crouching (E4L6 sprite 27, 4 to 12 units over the floor).
static int32_t Path_SwitchUseReach(NavSwitch_t const *sw, int32_t fz)
{
    if (sw->spriteNum < 0 || sw->touch)
        return 1;
    if (sprite[sw->spriteNum].statnum == MAXSTATUS)
        return 0;  // Gone.
    if (sw->swim)
        return 1;  // A swimmer goes to its height.
    int32_t top, bottom;
    Path_SpriteSpanZ(sw->spriteNum, &top, &bottom);
    // Over a standing eye, or under the floor (E4L11 sprite 514, buried
    // under a crater's raised floor until its C-9 charges go off).
    if (bottom < fz - NAV_EYE_STAND || top > fz - (3 << 8))
        return 0;
    return top <= fz - NAV_EYE_STAND + (16 << 8) ? 1 : 2;
}

// Can a bot press sw now? Not a spent touchplate, and Use reaches it from
// its stand node's floor as it is now. A stand node on a sealed breakable
// wall stands on its blown-open floor: the detour to the switch blows the wall
// open on the way, if the bot can (E4L11's switch 514, buried in a crater
// that a pipebomb opens).
static bool Path_SwitchLive(NavSwitch_t const *sw);

// The switch that moves the riser SW stands on to where SW can be pressed: the
// first plain one a bot can press that fires its activator. -1: none.
static int32_t Path_RiserSwitch(NavSwitch_t const *sw)
{
    for (int32_t i = 0; i < g_nav.numSwitches; i++)
    {
        auto const r = &g_nav.switches[i];
        if (r->riser < 0 && !r->touch && !r->comboCount && !r->dial && BotNav_SwitchFires(r, sw->riserLotag) && (!r->keyBit || (ud.got_access & r->keyBit))
            && Path_SwitchLive(r))
            return i;
    }
    return -1;
}

static bool Path_SwitchLive(NavSwitch_t const *sw)
{
    if (sw->standNode < 0 || Path_SwitchSpent(sw))
        return false;
    // On a riser that is not where the build pressed it from: live if the
    // riser is on its way, or its own switch is (the detour presses that
    // first).
    if (sw->riser >= 0 && !BotNav_RiserUp(sw))
        return (sw->spriteNum < 0 || sprite[sw->spriteNum].statnum != MAXSTATUS) && (BotNav_MoversMoving(sw->riser) || Path_RiserSwitch(sw) >= 0);
    // One to shoot from its stand node: live at any height the build found
    // a shot from.
    if (sw->shoot)
        return sw->spriteNum < 0 || sprite[sw->spriteNum].statnum != MAXSTATUS;
    auto const    n  = &g_nav.nodes[sw->standNode];
    int32_t const fz = BotNav_BreakShut(n->sect) ? g_nav.sectBreakFloor[n->sect] : getflorzofslope(n->sect, n->pos.x, n->pos.y) + sw->standOver;
    return Path_SwitchUseReach(sw, fz) != 0;
}

// A switch of a combination (NavComboMember_t): 1 if it shows the picture its
// hitag asks for, 0 if not, -1 if it never can (a hitag other than 0 or 1).
// A picture that is neither of its two does not count in the game: in place.
static int Path_ComboMemberOk(NavComboMember_t const *m)
{
    int const pic   = m->spriteNum >= 0 ? sprite[m->spriteNum].picnum : wall[m->wallNum].picnum;
    int const hitag = m->spriteNum >= 0 ? sprite[m->spriteNum].hitag : wall[m->wallNum].hitag;
    if (pic != m->basePic && pic != m->basePic + 1)
        return 1;
    if (hitag != 0 && hitag != 1)
        return -1;
    return (pic - m->basePic) == hitag;
}

// May a press of sw (a switch of a combination) work toward firing its
// lotag? A press fires it only when every other switch of the group is in
// place, and puts the pressed one out of place. So, while any is out of
// place, only one out of place (the last of them fires it; one that can never
// be in place goes last); with none out of place, any. Never while one out of
// place has no node to stand on or Use cannot reach it. Not a combination:
// yes.
static bool Path_ComboPressOk(NavSwitch_t const *sw)
{
    if (!sw->comboCount || sw->comboFirst < 0)
        return true;
    int32_t const self  = (int32_t)(sw - g_nav.switches);
    int32_t       wrong = 0, never = 0;
    bool          selfWrong = false, selfNever = false;
    for (int32_t k = 0; k < sw->comboCount; k++)
    {
        auto const m  = &g_nav.comboMembers[sw->comboFirst + k];
        int const  ok = Path_ComboMemberOk(m);
        if (ok == 1)
            continue;
        wrong++;
        never += (ok < 0);
        if (m->navSwitch == self)
            selfWrong = true, selfNever = (ok < 0);
        else if (m->navSwitch < 0 || !Path_SwitchLive(&g_nav.switches[m->navSwitch]))
            return false;
    }
    if (never > 1)
        return false;
    if (wrong == 0)
        return true;
    return selfWrong && (!selfNever || wrong == 1);
}

// May a detour for sect use switch sw? A remote door's switches or
// touchplates with its lotag, or a locked door's switches with its activator's
// lotag; access switches with the card (in dukematch everyone has every card
// from the start). Spent touchplates and switches out of Use's reach never.
// The lotag a switch for remote door SECT needs now: a remote door that an
// ACTIVATORLOCKED holds locked ignores its own activators (they move sectors
// with lotag under 3 only: G_OperateActivators) until the lock's switch frees
// it, and that switch locks it again if pressed twice (E2L2's mover doors
// 83-87: access switch 2013, then the door-face switches 123). 0: not a remote
// door.
static int32_t Path_RemoteLotagNow(int16_t sect)
{
    int32_t const lotag = BotNav_RemoteLotag(sect), lock = BotNav_LockLotag(sect);
    return (lotag && lock && (sector[sect].lotag & 16384)) ? lock : lotag;
}

static bool Path_SwitchOpens(NavSwitch_t const *sw, int16_t sect)
{
    if (!Path_SwitchLive(sw) || (sw->keyBit && !(ud.got_access & sw->keyBit)) || !Path_ComboPressOk(sw))
        return false;
    int32_t const lotag = Path_RemoteLotagNow(sect);
    int32_t const lock  = lotag ? 0 : BotNav_LockLotag(sect);
    if (!(lotag && BotNav_SwitchFires(sw, lotag)) && !(lock && BotNav_SwitchFires(sw, lock)))
        return false;
    // A dial only for a door that no plain switch opens (Nav_ClosestSwitch).
    int32_t const known = BotNav_UnlockSwitch(sect);
    return !sw->dial || (known >= 0 && g_nav.switches[known].dial);
}

// Is there a switch that opens sect, other than a spent touchplate or one
// Use cannot reach? (E1L4's water sector 540 rises once, at a touchplate with
// hitag 1.)
static bool Path_HasLiveSwitch(int16_t sect)
{
    int32_t const known = BotNav_UnlockSwitch(sect);
    if (known >= 0 && Path_SwitchLive(&g_nav.switches[known]) && Path_ComboPressOk(&g_nav.switches[known]))
        return true;
    if (!BotNav_RemoteLotag(sect) && !BotNav_LockLotag(sect))
        return false;
    for (int32_t i = 0; i < g_nav.numSwitches; i++)
        if (Path_SwitchOpens(&g_nav.switches[i], sect))
            return true;
    return false;
}

// A turning bridge out of its place (a gate in its place) that a switch we
// can press turns.
static bool Path_BridgeSwitchable(int16_t sect)
{
    return BotNav_BridgeSE(sect) >= 0 && Path_SectorLockedShut(sect) && Path_HasLiveSwitch(sect);
}

static int32_t astarStart     = -1;  // Node the search starts from (where the bot stands).
static int16_t astarStartSect = -1;  // The sector the bot stands in (cursectnum).
static bool    astarStartBoxed;      // Every link out of the start node crosses an open swing panel (Path_NodeBoxedIn).

// Every link out of this node crosses where an open swing door's panel
// stands: a bot there is shut in for as long as the door stays open, and
// nobody shuts it. The marks are wide (a panel's clip band, any angle of the
// swing), so the bot tries the links all the same. (E4L1's armor closet 23
// behind door 24: the one link out starts and ends 15 to 20 units inside the
// open panel's band, a player slides out along the panel, and bots that had
// jumped in stood there until they died.) Not for bridges: a link across a
// turned-out bridge is a fall.
static bool Path_NodeBoxedIn(int32_t node)
{
    if (!g_nav.linkSwing || (unsigned)node >= (unsigned)g_nav.numNodes)
        return false;
    auto const n = &g_nav.nodes[node];
    for (int32_t i = 0; i < n->numLinks; i++)
    {
        int16_t const panel = g_nav.linkSwing[n->firstLink + i];
        if (panel < 0 || BotNav_BridgeSE(panel) >= 0 || !BotNav_SwingInWay(panel))
            return false;
    }
    return n->numLinks > 0;
}

// Extra planning cost for a link that needs a switch first. Remote doors'
// switches are usually right next to them.
static inline int32_t Path_LockedPenalty(NavLink_t const *l, int32_t from)
{
    if ((l->flags & NLF_BREAK) && BotNav_BreakShut(l->sect))
        return BOTPATH_LOCKED_PENALTY / 2;  // Detour to shoot it open.
    int16_t const swing = BotNav_LinkSwing((int32_t)(l - g_nav.links));
    if (swing >= 0 && BotNav_BridgeSE(swing) >= 0 && BotNav_SwingInWay(swing))
        return BOTPATH_LOCKED_PENALTY / 4;  // A bridge to turn back (a gate to turn out) at its switch first.
    if (!Path_StillLocked(l) || (from == astarStart && l->sect == astarStartSect))
    {
        // Open, or the bot stands inside it (Path_LinkUsable). Its second door may be shut.
        int16_t const d2 = Path_Door2Shut((int32_t)(l - g_nav.links));
        return (d2 >= 0 && !(from == astarStart && d2 == astarStartSect)) ? BOTPATH_LOCKED_PENALTY / 4 : 0;
    }
    return BotNav_IsRemoteDoor(l->sect) ? BOTPATH_LOCKED_PENALTY / 4 : BOTPATH_LOCKED_PENALTY;
}

static int32_t astarFuel;  // Jetpack fuel of the bot we are planning for.

// This bot gave up on the lock of sect lately: that sector, or another that
// the same switches unlock (the two panels of a double door, E2L6 215/216;
// giving up on one panel at a time sent a shut-in bot from one to the other).
static bool Path_GaveUpOn(BotPath_t const *bp, int32_t sect)
{
    if ((unsigned)sect >= (unsigned)numsectors)
        return false;
    int32_t const remote = BotNav_RemoteLotag((int16_t)sect);
    for (int32_t i = 0; i < ARRAY_SSIZE(bp->giveUpSect); i++)
    {
        int16_t const g = bp->giveUpSect[i];
        if (gameTick >= bp->giveUpUntil[i] || (unsigned)g >= (unsigned)numsectors)
            continue;
        if (g == sect || (g_nav.sectLockLotag && g_nav.sectLockLotag[sect] != 0 && g_nav.sectLockLotag[sect] == g_nav.sectLockLotag[g]))
            return true;
        // Or that the same switch opens from afar (E3L3's underwater doors
        // 188 and 191 into one room, the switch inside it).
        if (remote != 0 && remote == BotNav_RemoteLotag(g))
            return true;
    }
    return false;
}

// Plan around lock SECT for TICKS. Several at a time: with one, a bot
// between two locks it could open neither of forgot the first when it gave
// up on the second, and no detour for ten seconds after a failed one was
// what kept that from going round every tick. In those ten seconds it stood
// pushing at whatever shut lock its path met next (E2L2's fence 232: a
// detour for door 101 found no way, and the bot walked up to the bars).
// True: every slot was taken and a lock still given up on was forgotten for
// this one, so the caller keeps the ten seconds.
static bool Path_GiveUpOn(BotPath_t *bp, int16_t sect, int32_t ticks)
{
    int32_t slot = 0;
    for (int32_t i = 0; i < ARRAY_SSIZE(bp->giveUpSect); i++)
    {
        if (bp->giveUpSect[i] == sect && gameTick < bp->giveUpUntil[i])
        {
            slot = i;
            break;
        }
        // Else the one that runs out first (one that has run out, if any).
        if (bp->giveUpUntil[i] < bp->giveUpUntil[slot])
            slot = i;
    }
    bool const evicted    = bp->giveUpSect[slot] != sect && gameTick < bp->giveUpUntil[slot];
    bp->giveUpUntil[slot] = max(bp->giveUpSect[slot] == sect ? bp->giveUpUntil[slot] : 0, gameTick + ticks);
    bp->giveUpSect[slot]  = sect;
    return evicted;
}

static BotPath_t const *astarBot;           // Bot we are planning for (NULL: no per-bot state).
static bool             astarShrunk;        // That bot is shrunk: no way up (Path_LinkUsable).
static bool             astarIgnoreBlocks;  // Fallback search: shared failure blocks don't apply.
static uint32_t         astarRouteSeed;     // The planning bot's route bias (0: none; Path_RouteBias).
static bool             astarHeld;          // The bot is held on a teleporter pad (transporter_hold).
static int16_t          astarAvoidSect = -1;  // A trip to the switches of this lock may not pass it (Path_InnerLock).

static inline bool Path_LinkBlocked(NavLink_t const *l, int32_t from);

// ---- Breakable walls --------------------------------------------------------

static inline bool Path_IsCharge(int picnum)
{
    return picnum == SEENINE || picnum == OOZFILTER;
}

// A gun that hits a C-9 charge (anything hitscan), or -1. The one in hand
// if it will do (no weapon switch).
static int32_t Path_HitscanWeapon(DukePlayer_t const *p)
{
    int32_t const cur = p->curr_weapon;
    if ((cur == PISTOL_WEAPON || cur == SHOTGUN_WEAPON || cur == CHAINGUN_WEAPON) && p->ammo_amount[cur] > 0)
        return cur;
    static int32_t const order[] = { CHAINGUN_WEAPON, SHOTGUN_WEAPON, PISTOL_WEAPON };
    for (int32_t w : order)
        if (p->gotweapon[w] && p->ammo_amount[w] > 0)
            return w;
    return -1;
}

// What we can set off to open breakable sector `sect`: the trigger sprite
// (charges first, any gun; then cracks, needing a blast: a rocket, or a
// pipebomb dropped beside it), or -1. *weapon gets the weapon to use.
// Calls fn(sprite, weapon) for every trigger of breakable sect this bot can
// set off now, charges first, in index order; stops when fn returns true.
template <typename F> static void Path_ForEachBreakTrigger(int playerNum, int16_t sect, F fn)
{
    auto const    p     = g_player[playerNum].ps;
    int32_t const hitag = BotNav_BreakHitag(sect);
    for (int32_t pass = 0; pass < 2; pass++)
        for (int32_t i = 0; i < g_nav.numBreakTriggers; i++)
        {
            auto const t = &g_nav.breakTriggers[i];
            if (t->hitag != hitag || t->explosive != pass)
                continue;
            auto const spr = &sprite[t->sprite];
            if (spr->statnum == MAXSTATUS || spr->hitag != hitag)
                continue;
            int32_t w = -1;
            if (!pass)
            {
                // Only charges you can see and hit: small ones spawn hidden and
                // are only set off through a crack.
                if (!Path_IsCharge(spr->picnum) || spr->xrepeat <= 0 || (spr->cstat & 32768) || !(spr->cstat & CSTAT_SPRITE_BLOCK_HITSCAN))
                    continue;
                w = Path_HitscanWeapon(p);
            }
            else
            {
                if (spr->picnum < CRACK1 || spr->picnum > CRACK4)
                    continue;
                if (p->gotweapon[RPG_WEAPON] && p->ammo_amount[RPG_WEAPON] > 0)
                    w = RPG_WEAPON;
                else if (p->gotweapon[DEVISTATOR_WEAPON] && p->ammo_amount[DEVISTATOR_WEAPON] > 0)
                    w = DEVISTATOR_WEAPON;
                else if (p->gotweapon[HANDBOMB_WEAPON] && p->ammo_amount[HANDBOMB_WEAPON] > 0)
                    w = HANDBOMB_WEAPON;  // E4L11's crater: pipebombs lie by the spawn cut off behind it.
            }
            if (w < 0)
                continue;
            if (fn((int32_t)t->sprite, w))
                return;
        }
}

static int32_t Path_BreakTrigger(int playerNum, int16_t sect, int32_t *weapon)
{
    int32_t found = -1;
    Path_ForEachBreakTrigger(playerNum, sect,
                             [&](int32_t spr, int32_t w)
                             {
                                 found = spr;
                                 if (weapon)
                                     *weapon = w;
                                 return true;
                             });
    return found;
}

static inline int32_t Path_SpriteCentreZ(int32_t i)
{
    auto const spr = &sprite[i];
    return spr->z - ((tilesiz[spr->picnum].y * spr->yrepeat) << 1);
}

// The node of sect nearest to (x, y), or -1.
static int32_t Path_NearestNodeIn(int16_t sect, int32_t x, int32_t y)
{
    int32_t best = -1, bestDist = INT32_MAX;
    for (int32_t i = g_nav.sectFirstNode[sect], e = i + g_nav.sectNumNodes[sect]; i < e; i++)
    {
        int32_t const d = Path_Dist2D(g_nav.nodes[i].pos.x - x, g_nav.nodes[i].pos.y - y);
        if (d < bestDist)
            best = i, bestDist = d;
    }
    return best;
}

// ---- Fans -------------------------------------------------------------------
// A fan blocks until it is shot; broken, it no longer blocks (checkhitsprite
// in sector.cpp). E1L1's roof vent is the only way off the roof. The graph is
// built as if fans were broken, so a bot that runs into one shoots it. Vent
// grates and panels break the same way at any hit (E1L1's vent has a panel
// over its warp), so they count as fans here.
static bool Path_IsFan(int32_t i)
{
    if ((unsigned)i >= MAXSPRITES || sprite[i].statnum == MAXSTATUS || !(sprite[i].cstat & CSTAT_SPRITE_BLOCK))
        return false;
    int32_t const pic = sprite[i].picnum;
    // Weak props too (a mop, a desk lamp): the graph is built without them.
    return pic == FANSPRITE || pic == GRATE1 || pic == CIRCLEPANNEL || pic == PANNEL1 || pic == PANNEL2 || pic == PANNEL3 || BotNav_IsBreakProp(i);
}

// The fan that a player-sized move from here towards target runs into, or -1.
static int32_t Path_BlockingFan(int playerNum, vec3_t const *target)
{
    auto const    p  = g_player[playerNum].ps;
    int32_t const dx = target->x - p->pos.x, dy = target->y - p->pos.y;
    int32_t const d = Path_Dist2D(dx, dy);
    if (d < 16 || p->cursectnum < 0)
        return -1;
    int32_t const len  = min(d, 256);
    vec3_t        pos  = p->pos;
    int16_t       sect = p->cursectnum;
    int32_t const r    = clipmove(&pos, &sect, (dx * len / d) << 14, (dy * len / d) << 14, PLAYER_WALLDIST, PMINHEIGHT, PLAYER_STEP_HEIGHT, CLIPMASK0);
    if ((r & 49152) != 49152)
        return -1;
    int32_t const i = r & (MAXSPRITES - 1);
    // A grate lying flat at our feet is the floor, not in the way: with this
    // step height a crouched eye (18 units up) is inside a floor sprite's
    // band, where the game on a sprite bridge clips with 4 (E2L7 294: a bot
    // crawling through the vent tube shot out its floor grate 218, could not
    // cross the hole and ran to and fro in the tube for 100 seconds).
    if ((sprite[i].cstat & CSTAT_SPRITE_ALIGNMENT_MASK) == CSTAT_SPRITE_ALIGNMENT_FLOOR && sprite[i].z >= (int32_t)actor[p->i].floorz - (4 << 8))
        return -1;
    return Path_IsFan(i) ? i : -1;
}

// The point of a pane to shoot at: the nearest to (x, y) on its wall, kept 48
// units off its ends (its middle on a narrow one). The middle of a wide pane
// can be out of a boot's reach (E4L3 has one 3,776 wide).
static vec2_t Path_GlassPoint(int32_t w, int32_t x, int32_t y)
{
    auto const    w1 = &wall[w], w2 = &wall[wall[w].point2];
    int32_t const dx = w2->x - w1->x, dy = w2->y - w1->y;
    int32_t const len = Path_Dist2D(dx, dy);
    if (len < 128)
        return { (w1->x + w2->x) / 2, (w1->y + w2->y) / 2 };
    int64_t const along = ((int64_t)(x - w1->x) * dx + (int64_t)(y - w1->y) * dy) / len;  // Units from w1.
    int32_t const at    = (int32_t)min<int64_t>(max<int64_t>(along, 48), len - 48);
    return { w1->x + (int32_t)((int64_t)dx * at / len), w1->y + (int32_t)((int64_t)dy * at / len) };
}

// No longer at the pane we were shooting.
static bool Path_GlassLeft(int playerNum, int32_t w)
{
    auto const p = g_player[playerNum].ps;
    if (p->cursectnum < 0 || !BotNav_GlassNear(p->cursectnum))
        return true;
    vec2_t const g = Path_GlassPoint(w, p->pos.x, p->pos.y);
    return Path_Dist2D(g.x - p->pos.x, g.y - p->pos.y) > 512;
}

// The pane of glass (BotNav_GlassWall) that a player-sized move from here
// towards target runs into, with the target on its far side, or -1. Looked
// for only near a pane (BotNav_GlassNear).
static int32_t Path_GlassAhead(int playerNum, vec3_t const *target)
{
    auto const p = g_player[playerNum].ps;
    if (p->cursectnum < 0 || !BotNav_GlassNear(p->cursectnum))
        return -1;
    int32_t const dx = target->x - p->pos.x, dy = target->y - p->pos.y;
    int32_t const d = Path_Dist2D(dx, dy);
    if (d < 16)
        return -1;
    int32_t const len  = min(d, 256);
    vec3_t        pos  = p->pos;
    int16_t       sect = p->cursectnum;
    int32_t const r    = clipmove(&pos, &sect, (dx * len / d) << 14, (dy * len / d) << 14, PLAYER_WALLDIST, PMINHEIGHT, PLAYER_STEP_HEIGHT, CLIPMASK0);
    if ((r & 49152) != 32768)
        return -1;
    int32_t const w = r & (MAXWALLS - 1);
    if (!BotNav_GlassWall(w))
        return -1;
    auto const    w1 = &wall[w], w2 = &wall[wall[w].point2];
    int64_t const ex = w2->x - w1->x, ey = w2->y - w1->y;
    int64_t const sideBot = ex * (p->pos.y - w1->y) - ey * (p->pos.x - w1->x), sideTarget = ex * (target->y - w1->y) - ey * (target->x - w1->x);
    return ((sideBot < 0) != (sideTarget < 0)) ? w : -1;
}

// How far over the bot's feet the floor is behind the wall that a
// player-sized move from here towards target runs into (z units), or the
// top of the upright sprite it runs into, or 0.
static int32_t Path_FeetZ(DukePlayer_t const *p);
static int32_t Path_LedgeAhead(int playerNum, vec3_t const *target)
{
    auto const    p  = g_player[playerNum].ps;
    int32_t const dx = target->x - p->pos.x, dy = target->y - p->pos.y;
    int32_t const d = Path_Dist2D(dx, dy);
    if (d < 16 || p->cursectnum < 0)
        return 0;
    int32_t const len  = min(d, 256);
    vec3_t        pos  = p->pos;
    int16_t       sect = p->cursectnum;
    int32_t const r    = clipmove(&pos, &sect, (dx * len / d) << 14, (dy * len / d) << 14, PLAYER_WALLDIST, PMINHEIGHT, PLAYER_STEP_HEIGHT, CLIPMASK0);
    if ((r & 49152) == 49152)
    {
        // A blocking sprite with its top that far up: E1L1's hydrant 215
        // stands 19 units high in the street, the sweep stepped onto it and
        // bots ran into its clip box (the worst stuck spot of its map).
        auto const s = &sprite[r & (MAXSPRITES - 1)];
        if ((s->cstat & (CSTAT_SPRITE_ALIGNMENT_WALL | CSTAT_SPRITE_ALIGNMENT_FLOOR)) || s->statnum == STAT_PLAYER)
            return 0;
        int32_t const h = (tilesiz[s->picnum].y * s->yrepeat) << 2;
        return Path_FeetZ(p) - (s->z - ((s->cstat & CSTAT_SPRITE_YCENTER) ? (h >> 1) : h));
    }
    if ((r & 49152) != 32768)
        return 0;
    int16_t const ns = wall[r & (MAXWALLS - 1)].nextsector;
    return (ns >= 0) ? Path_FeetZ(p) - getflorzofslope(ns, pos.x, pos.y) : 0;
}

// The fan we stand on while the way goes on below it, or -1: a fan lying
// flat over a pit is a floor too (E4L11 206: the teleporter at the bottom of
// the pit; bots stood on the fan above it, jumping). The horizontal probe in
// Path_BlockingFan never meets it, and a bot that keeps jumping never stalls.
static int32_t Path_FanUnderfoot(int playerNum, vec3_t const *target)
{
    auto const p = g_player[playerNum].ps;
    if (!p->spritebridge || (unsigned)p->sbs >= MAXSPRITES || !p->on_ground || target->z < actor[p->i].floorz + (24 << 8))
        return -1;
    int32_t const i = p->sbs;
    return Path_IsFan(i) ? i : -1;
}

// The fan lying flat over our head that leaves no room to jump, or -1. The
// game starts a jump only with over 56 units between floor and ceiling, and
// the graph is built without fans, so a jump can be planned from under one
// (E3L1 118: a fan sticking out of the ledge the jump goes up to, exactly 56
// units over the take-off; bots stood under it with the key down).
static int32_t Path_FanOverhead(int playerNum)
{
    auto const p = g_player[playerNum].ps;
    if (!p->on_ground || p->cursectnum < 0)
        return -1;
    int32_t cz, ch, fz, fh;
    getzrange(&p->pos, p->cursectnum, &cz, &ch, &fz, &fh, PLAYER_WALLDIST - 1, CLIPMASK0);
    if (fz - cz > (56 << 8) || (ch & 49152) != 49152)
        return -1;
    int32_t const i = ch & (MAXSPRITES - 1);
    return Path_IsFan(i) ? i : -1;
}

// A hitscan gun (no splash this close), or the boot.
static int16_t Path_FanWeapon(int playerNum)
{
    auto const p = g_player[playerNum].ps;
    for (int16_t const w : { PISTOL_WEAPON, SHOTGUN_WEAPON, CHAINGUN_WEAPON })
        if (p->gotweapon[w] && p->ammo_amount[w] > 0)
            return w;
    return KNEE_WEAPON;
}

// How far to stay from what we shoot. A charge hurts about 40 at worst, so
// a bit over 1000 away is fine and close enough to hit it with a pistol; a
// rocket into a crack: outside most of the rocket's blast. A pipebomb is
// thrown to roll up to it (Path_PipebombThrowOk).
static int32_t Path_BlastMinDist(int32_t triggerSprite, int32_t weapon)
{
    if (weapon == HANDBOMB_WEAPON)
        return 1024;
    return Path_IsCharge(sprite[triggerSprite].picnum) ? 1024 : max(g_rpgBlastRadius * 3 / 4, 768);
}

// Farthest to shoot from (bullets spread; rockets fly true), or to throw a
// pipebomb from.
static int32_t Path_BlastMaxDist(int32_t triggerSprite, int32_t weapon)
{
    if (weapon == HANDBOMB_WEAPON)
        return 1536;
    return Path_IsCharge(sprite[triggerSprite].picnum) ? 2048 : 4096;
}

// Where feet at node n are now: nodes on a sealed breakable stand on its
// blown-open floor, under the raised floor that is there now (by a few units
// only on E4L11's sector 211, which bots climb while it is sealed).
static inline int32_t Path_NodeFloorNow(NavNode_t const *n)
{
    return min(n->pos.z, getflorzofslope(n->sect, n->pos.x, n->pos.y));
}

// Could a pipebomb thrown from node n at crack c set it off? Thrown
// standing with a short press (P_TossPipebomb), a bomb starts 256 ahead,
// rolls about 1,000 more on level ground and stops short of a wall, or bounces
// off it. A wall within 512 ahead (a hitscan 40 units over the feet,
// A_GetHitscanRange) would send it backwards. Its blast reaches the crack
// only if the bomb sees it (A_RadiusDamage: 12 units over the bomb, 8 over
// the crack's base): try where it should stop, a bit short of the crack.
// From 1,024 or more away, the bomb is past the reach (788) at which anyone,
// its owner too, picks up a bomb at rest.
static bool Path_PipebombThrowOk(NavNode_t const *n, int32_t crack)
{
    auto const    c  = &sprite[crack];
    int32_t const dx = c->x - n->pos.x, dy = c->y - n->pos.y;
    int32_t const d   = max(Path_Dist2D(dx, dy), 1);
    vec3_t const  eye = { n->pos.x, n->pos.y, Path_NodeFloorNow(n) - (40 << 8) };
    hitdata_t     hit = {};
    hitscan(&eye, n->sect, dx * 16384 / d, dy * 16384 / d, 0, &hit, CLIPMASK1);
    if (hit.sect >= 0 && Path_Dist2D(hit.x - eye.x, hit.y - eye.y) < 512 + 32)
        return false;
    int32_t const land = min(d - 192, 1280);
    int32_t const bx = n->pos.x + dx * land / d, by = n->pos.y + dy * land / d;
    int16_t       bs = n->sect;
    updatesector(bx, by, &bs);
    if (bs < 0)
        return false;
    return cansee(c->x, c->y, c->z - (8 << 8), c->sectnum, bx, by, getflorzofslope(bs, bx, by) - (12 << 8), bs);
}

// A node to shoot from: sees the trigger, at least minDist from it, and the
// cheapest for the bot to get to, by the cost field the caller computed (one
// bounded search per detour, which is rare).
static int32_t Path_BlastSpot(int32_t triggerSprite, int32_t weapon, int32_t minDist, int32_t *outCost)
{
    auto const    trg     = &sprite[triggerSprite];
    vec3_t const  aim     = { trg->x, trg->y, Path_SpriteCentreZ(triggerSprite) };
    int32_t const maxDist = Path_BlastMaxDist(triggerSprite, weapon);

    int32_t best = -1, bestCost = INT32_MAX;
    for (int32_t i = 0; i < g_nav.numNodes; i++)
    {
        auto const n = &g_nav.nodes[i];
        if (n->flags & (NNF_ORPHAN | NNF_UNDERWATER | NNF_HAZARD))
            continue;
        if (klabs(n->pos.x - aim.x) > maxDist || klabs(n->pos.y - aim.y) > maxDist)
            continue;
        int32_t const d = Path_Dist2D(n->pos.x - aim.x, n->pos.y - aim.y);
        if (d < minDist || d > maxDist)
            continue;
        int32_t const cost = BotPath_CostToNode(i);
        if (cost < 0 || cost >= bestCost)
            continue;
        if (!cansee(n->pos.x, n->pos.y, n->pos.z - NAV_EYE_STAND, n->sect, aim.x, aim.y, aim.z, trg->sectnum))
            continue;
        if (weapon == HANDBOMB_WEAPON && !Path_PipebombThrowOk(n, triggerSprite))
            continue;
        best = i, bestCost = cost;
    }
    if (outCost)
        *outCost = bestCost;
    return best;
}

// bot_debug only: a blast detour found nowhere to shoot from. Logs every
// trigger of the breakable: whether it counts, and how many nodes in range the
// bot can reach, and of those how many see it.
static void Path_DebugBlastNone(int playerNum, int16_t sect)
{
    int32_t const hitag = BotNav_BreakHitag(sect);
    OSD_Printf("BLASTNONE p%d sector %d hitag %d:", playerNum, sect, hitag);
    for (int32_t i = 0; i < g_nav.numBreakTriggers; i++)
    {
        auto const t = &g_nav.breakTriggers[i];
        if (t->hitag != hitag)
            continue;
        auto const    spr = &sprite[t->sprite];
        int32_t const md = Path_BlastMinDist(t->sprite, -1), xd = Path_BlastMaxDist(t->sprite, -1);
        int32_t       inRange = 0, reach = 0, see = 0;
        vec3_t const  aim = { spr->x, spr->y, Path_SpriteCentreZ(t->sprite) };
        for (int32_t n = 0; n < g_nav.numNodes; n++)
        {
            auto const    nd = &g_nav.nodes[n];
            int32_t const d  = Path_Dist2D(nd->pos.x - aim.x, nd->pos.y - aim.y);
            if (d < 512 || d > xd)
                continue;
            inRange++;
            if (BotPath_CostToNode(n) < 0)
                continue;
            reach++;
            if (cansee(nd->pos.x, nd->pos.y, nd->pos.z - NAV_EYE_STAND, nd->sect, aim.x, aim.y, aim.z, spr->sectnum))
                see++;
        }
        OSD_Printf(" [spr %d pic %d sect %d stat %d xr %d cstat %d expl %d min %d: nodes %d reach %d see %d]", (int)t->sprite, (int)spr->picnum, (int)spr->sectnum,
                   (int)spr->statnum, (int)spr->xrepeat, (int)spr->cstat, t->explosive, md, inRange, reach, see);
    }
    OSD_Printf("\n");
}


// Feelers: a ray from the bot at knee height (28 units above its feet, so
// steps do not count), along `ang`, against what blocks movement (walls and
// blocking sprites, players included). Returns the free distance, capped.
int32_t BotPath_FeelerDist(int playerNum, int32_t ang, int32_t maxDist)
{
    auto const p = g_player[playerNum].ps;
    if ((unsigned)p->cursectnum >= (unsigned)numsectors)
        return maxDist;
    auto const    spr = &sprite[p->i];  // From our own sprite's spot: the ray skips it.
    int32_t const vx = sintable[(ang + 512) & 2047], vy = sintable[ang & 2047];
    vec3_t        src  = { spr->x, spr->y, Path_FeetZ(p) - (28 << 8) };
    int16_t       sect = p->cursectnum;
    int32_t       gone = 0;
    // Up to 6 legs: a doorway onto a floor we can step up to (stairs) is no
    // obstacle, so the ray carries on from there at knee height again.
    for (int leg = 0; leg < 6; leg++)
    {
        hitdata_t hit;
        hitscan(&src, sect, vx, vy, 0, &hit, CLIPMASK0);
        if (hit.wall < 0 && hit.sprite < 0)
            return maxDist;  // Nothing hit (or out of the map): treat as far.
        int32_t const d = gone + Path_Dist2D(clamp(hit.x - src.x, -maxDist, maxDist), clamp(hit.y - src.y, -maxDist, maxDist));
        if (d >= maxDist)
            return maxDist;
        int16_t const next = (hit.wall >= 0 && hit.sprite < 0 && (unsigned)hit.sect < (unsigned)numsectors) ? wall[hit.wall].nextsector : -1;
        if (next < 0 || (wall[hit.wall].cstat & CSTAT_WALL_BLOCK))
            return d;  // A solid wall, or a blocking one in a doorway (fence, glass, force field).
        int32_t const f0 = getflorzofslope(hit.sect, hit.x, hit.y), f1 = getflorzofslope(next, hit.x, hit.y), c1 = getceilzofslope(next, hit.x, hit.y);
        if (f0 - f1 > PLAYER_STEP_HEIGHT || f1 - c1 < (40 << 8))
            return d;  // A real step or a low opening.
        gone = d;
        src  = { hit.x + (vx >> 12), hit.y + (vy >> 12), f1 - (28 << 8) };  // 4 units on.
        sect = next;
        updatesector(src.x, src.y, &sect);
        if (sect < 0)
            return d;
    }
    return gone;
}

static bool Path_DangerAt(DukePlayer_t const *p, int32_t x, int32_t y, int32_t myFloor, bool boots, bool levelOk = false);

// Is the ground along `ang` (128 and 256 units out) walkable from here: no
// drop or rise beyond a step from our floor, no hurting floor, not outside
// the map? (Walls are the side feeler's job.)
static bool Path_SideFloorOk(DukePlayer_t const *p, int32_t ang, int32_t myFloor)
{
    bool const boots = p->inv_amount[GET_BOOTS] > 0;
    for (int32_t const r : { 128, 256 })
    {
        int32_t const x = p->pos.x + ((sintable[(ang + 512) & 2047] * r) >> 14), y = p->pos.y + ((sintable[ang & 2047] * r) >> 14);
        int16_t       s = p->cursectnum;
        updatesector(x, y, &s);
        if (s < 0)
            return false;
        int32_t const fz = getflorzofslope(s, x, y);
        if (fz - myFloor > (24 << 8) || myFloor - fz > PLAYER_STEP_HEIGHT || Path_DangerAt(p, x, y, myFloor, boots))
            return false;
    }
    return true;
}

// From outside a trap into one (see Nav_ComputeTraps).
static inline bool Path_IntoTrap(int32_t from, int32_t to)
{
    return g_nav.nodeTrap && g_nav.nodeTrap[to] && !g_nav.nodeTrap[from];
}

// The same across a moving sector's edge, but never for trains: the trap
// pass cannot see where they stop, so a station only a train reaches looks
// like a trap.
static inline bool Path_IntoTrapByFrame(int32_t from, int32_t to)
{
    for (int32_t const node : { from, to })
    {
        int32_t const fi = BotNav_NodeFrame(node);
        if (fi >= 0 && sprite[g_nav.frames[fi].sprite].lotag != SE_0_ROTATING_SECTOR)
            return false;
    }
    return Path_IntoTrap(from, to);
}

// Breakable walls this bot gave up on lately. More than one: a room sealed
// by two walls that one charge opens, with nowhere to shoot it from, made a
// bot give up on one, plan through the other, give up on that and forget the
// first, every tick (E2L8's secret room 726).
static bool Path_BlastGaveUp(BotPath_t const *bp, int16_t sect)
{
    for (int32_t i = 0; i < BOTPATH_BLASTGIVEUPS; i++)
        if (bp->blastGiveUpSect[i] == sect && gameTick < bp->blastGiveUpUntil[i])
            return true;
    return false;
}

static void Path_BlastGiveUp(BotPath_t *bp, int16_t sect)
{
    int32_t slot = 0;
    for (int32_t i = 0; i < BOTPATH_BLASTGIVEUPS; i++)
    {
        if (bp->blastGiveUpSect[i] == sect)
        {
            slot = i;
            break;
        }
        if (bp->blastGiveUpUntil[i] < bp->blastGiveUpUntil[slot])
            slot = i;
    }
    bp->blastGiveUpSect[slot]  = sect;
    bp->blastGiveUpUntil[slot] = gameTick + 60 * REALGAMETICSPERSEC;
}

static bool Path_LinkUsable(NavLink_t const *l, int32_t from)
{
    if (Path_LinkBlocked(l, from))
        return false;

    // Never walk into a place with no way back (a bot already inside one
    // may move around in it).
    if (Path_IntoTrap(from, l->to))
        return false;

    // Shrunk, a player goes up nothing: the game sinks its eye 32 units a
    // tick against the pull back to standing height, so it rides 24 units
    // under the floor's height, clipmove takes any floor over a unit higher
    // for a wall, and a jump rises about 8 units (E3L2 131, E4L4 229: bots
    // jumped at a ledge on the spot until they grew back). A sloped floor is
    // no step.
    if (astarShrunk && from >= 0 && (l->type == NL_WALK || l->type == NL_CROUCH || l->type == NL_JUMP))
    {
        auto const a = &g_nav.nodes[from], b = &g_nav.nodes[l->to];
        bool const slope = ((sector[a->sect].floorstat | sector[b->sect].floorstat) & 2) != 0;
        if (b->pos.z < a->pos.z - (2 << 8) && (!slope || l->type == NL_JUMP))
            return false;
    }

    // Breakable wall still sealed: usable if this bot can set it off (and is
    // not already blowing one open, nor gave up on this one lately). On a
    // switch detour too: E4L11's switch 514 is buried in a crater.
    if ((l->flags & NLF_BREAK) && BotNav_BreakShut(l->sect))
    {
        if (!astarBot || astarBot->blastSect >= 0 || Path_BlastGaveUp(astarBot, l->sect))
            return false;
        return Path_BreakTrigger((int)(astarBot - botPaths), l->sect, NULL) >= 0;
    }

    if (l->type == NL_JETPACK)
        return astarFuel >= l->damage + NAV_JETPACK_RESERVE;

    // A link keeps one door. One that ends in a room its movers have yet to
    // bring (a one-shot room) and carries another door, a breakable wall on
    // its way, is as shut as the links that carry the room: E3L6's platform
    // 68 stands 128 units over the track until a touchplate lowers it, and
    // 36 jumps onto it past the C-9 wall 81 were open (bots jumped at it for
    // 27 seconds of a match).
    {
        int16_t const ts = g_nav.nodes[l->to].sect;
        if (ts != l->sect && BotNav_IsOneShot(ts) && Path_SectorLockedShut(ts) && !(from == astarStart && ts == astarStartSect))
            return false;
    }

    // An open (or turning) swing-door panel or a turned-out bridge stands
    // across it. A bridge that its switch turns back is like a locked door:
    // not on the way to a switch, nor where this bot gave up on it.
    if (g_nav.linkSwing)
    {
        // A bot standing in the panel's own sector (on a turned-out bridge,
        // inside an open door) walks off from where it is, also when the
        // node it starts from is in the sector beside it (E1L3 306: a bot in
        // the doorway with its nearest node in 378 failed 717 plans).
        int16_t const panel = g_nav.linkSwing[l - g_nav.links];
        if (panel >= 0 && BotNav_SwingInWay(panel) && !(from == astarStart && (g_nav.nodes[from].sect == panel || astarStartSect == panel || astarStartBoxed))
            && (!Path_BridgeSwitchable(panel) || (astarBot && (astarBot->detourSwitch >= 0 || Path_GaveUpOn(astarBot, panel)))))
            return false;
    }

    // The same for a second door the link ends within reach of.
    int16_t const d2 = Path_Door2Shut((int32_t)(l - g_nav.links));
    if (d2 >= 0 && !(from == astarStart && d2 == astarStartSect)
        && (d2 == astarAvoidSect || (astarBot && (astarBot->detourSwitch >= 0 || astarBot->blastSect >= 0 || Path_GaveUpOn(astarBot, d2)))
            || !Path_HasLiveSwitch(d2)))
        return false;

    // Locked doors/lifts are usable if we know which switch unlocks them, but
    // not on the way to that switch (no detours inside detours: the card for
    // a door must not be fetched through that door), not on the way to shoot
    // a breakable wall's trigger (that trip starts no switch detour: E3L2,
    // bots stood pushing at the card doors 87/88 on their way to blast 172),
    // and not where this bot recently gave up on the switch.
    if (Path_StillLocked(l))
    {
        // A bot standing inside the lock's own sector (a stretch door that
        // shut around it, E4L9 235) walks off from where it is.
        if (from == astarStart && l->sect == astarStartSect)
            return true;
        if (l->sect == astarAvoidSect)
            return false;
        if (astarBot && (astarBot->detourSwitch >= 0 || astarBot->blastSect >= 0 || Path_GaveUpOn(astarBot, l->sect)))
            return false;
        if (!Path_HasLiveSwitch(l->sect))
            return false;  // Only spent touchplates opened it: it stays shut.
        return BotNav_LockedLinkOk((int32_t)(l - g_nav.links));
    }
    return true;
}

// ---- Shared link failure memory -------------------------------------------
// Links where bots got stuck get more expensive for every bot; getting
// through makes them cheaper again. All inputs are synchronized game state,
// so every peer keeps the same counts.

// A link that keeps failing (BOTPATH_FAIL_BLOCK times without anyone getting
// through) is taken out of planning for every bot for a while, longer each
// time it fails again.

#define BOTPATH_FAIL_PENALTY (4 * REALGAMETICSPERSEC * NAV_COST_SCALE)
#define BOTPATH_FAIL_MAX     12
#define BOTPATH_FAIL_BLOCK   3
#define BOTPATH_BLOCK_TICKS  (60 * REALGAMETICSPERSEC)

static uint8_t *linkFail;
static int32_t *linkBlockedUntil;
static int32_t  linkFailCap;
static uint32_t linkFailGen;

static void Path_LinkFailReserve(void)
{
    if (linkFailGen == g_nav.generation && linkFail)
        return;
    linkFailGen = g_nav.generation;
    if (g_nav.numLinks > linkFailCap)
    {
        linkFailCap      = g_nav.numLinks;
        linkFail         = (uint8_t *)Xrealloc(linkFail, linkFailCap);
        linkBlockedUntil = (int32_t *)Xrealloc(linkBlockedUntil, linkFailCap * sizeof(int32_t));
    }
    if (linkFail)
    {
        Bmemset(linkFail, 0, linkFailCap);
        Bmemset(linkBlockedUntil, 0, linkFailCap * sizeof(int32_t));
    }
}

// Failures between two different sectors are also counted per sector pair:
// a bad spot (a lift with gates, a ledge the replica overrates) usually has
// several links into it from slightly different places.
#define BOTPATH_TRANS_SIZE 512  // Power of two.

typedef struct
{
    int32_t key;  // (from sector << 16) | to sector, or -1.
    int32_t fails, blockedUntil, lastTick;
} PathTransFail_t;

static PathTransFail_t transFail[BOTPATH_TRANS_SIZE];
static uint32_t        transFailGen;

static void Path_TransReserve(void)
{
    if (transFailGen == g_nav.generation)
        return;
    transFailGen = g_nav.generation;
    for (auto &t : transFail) t.key = -1, t.fails = t.blockedUntil = t.lastTick = 0;
}

// Entry for a sector pair; with create, claims an empty slot (or the
// stalest one if the table is full). Linear probing in a fixed order.
static PathTransFail_t *Path_TransFind(int16_t a, int16_t b, bool create)
{
    if (transFailGen != g_nav.generation)
    {
        if (!create)
            return NULL;
        Path_TransReserve();
    }
    int32_t const key = ((int32_t)a << 16) | (uint16_t)b;
    uint32_t const h  = ((uint32_t)a * 2654435761u ^ (uint32_t)b * 40503u) & (BOTPATH_TRANS_SIZE - 1);
    PathTransFail_t *stalest = NULL;
    for (int32_t i = 0; i < BOTPATH_TRANS_SIZE; i++)
    {
        auto t = &transFail[(h + i) & (BOTPATH_TRANS_SIZE - 1)];
        if (t->key == key)
            return t;
        if (t->key == -1)
        {
            if (!create)
                return NULL;
            t->key = key, t->fails = t->blockedUntil = 0;
            return t;
        }
        if (!stalest || t->lastTick < stalest->lastTick)
            stalest = t;
    }
    if (!create)
        return NULL;
    stalest->key = key, stalest->fails = stalest->blockedUntil = 0;
    return stalest;
}

static inline bool Path_LinkBlocked(NavLink_t const *l, int32_t from)
{
    if (astarIgnoreBlocks)
        return false;
    if (linkFailGen == g_nav.generation && linkBlockedUntil && linkBlockedUntil[l - g_nav.links] > gameTick)
        return true;
    if (transFailGen != g_nav.generation)
        return false;
    int16_t const a = g_nav.nodes[from].sect, b = g_nav.nodes[l->to].sect;
    if (a == b)
        return false;
    auto const t = Path_TransFind(a, b, false);
    return t && t->blockedUntil > gameTick;
}

static int32_t Path_FindLink(int32_t from, int32_t to)
{
    if ((unsigned)from >= (unsigned)g_nav.numNodes)
        return -1;
    auto const n = &g_nav.nodes[from];
    for (int32_t li = n->firstLink, le = li + n->numLinks; li < le; li++)
        if (g_nav.links[li].to == to)
            return li;
    return -1;
}

static void Path_LinkFailed(int32_t from, int32_t to)
{
    Path_LinkFailReserve();
    int32_t const li = Path_FindLink(from, to);
    if (li < 0)
        return;
    if (linkFail[li] < BOTPATH_FAIL_MAX)
        linkFail[li]++;
    if (linkFail[li] >= BOTPATH_FAIL_BLOCK)
        linkBlockedUntil[li] = gameTick + min(BOTPATH_BLOCK_TICKS * (linkFail[li] - BOTPATH_FAIL_BLOCK + 1), 5 * BOTPATH_BLOCK_TICKS);

    int16_t const a = g_nav.nodes[from].sect, b = g_nav.nodes[to].sect;
    if (a != b)
    {
        auto t = Path_TransFind(a, b, true);
        t->fails++;
        t->lastTick = gameTick;
        if (t->fails >= BOTPATH_FAIL_BLOCK)
            t->blockedUntil = gameTick + min(BOTPATH_BLOCK_TICKS * (t->fails - BOTPATH_FAIL_BLOCK + 1), 5 * BOTPATH_BLOCK_TICKS);
    }
}

static void Path_LinkSucceeded(int32_t from, int32_t to)
{
    if (linkFailGen != g_nav.generation || !linkFail)
        return;
    int32_t const li = Path_FindLink(from, to);
    if (li < 0)
        return;
    if (linkFail[li] > 0)
        linkFail[li]--;
    linkBlockedUntil[li] = 0;

    int16_t const a = g_nav.nodes[from].sect, b = g_nav.nodes[to].sect;
    if (a != b)
        if (auto t = Path_TransFind(a, b, false))
        {
            t->fails        = max(t->fails - 1, 0);
            t->blockedUntil = 0;
            t->lastTick     = gameTick;
        }
}

// A stored link between a moving sector and anything else only holds while
// the two ends are where they were at build time relative to each other.
static inline bool Path_FrameLinkOk(int32_t from, int32_t to)
{
    if (!g_nav.numFrames)
        return true;
    int32_t const fa = BotNav_NodeFrame(from), fb = BotNav_NodeFrame(to);
    if (fa == fb)
        return fa >= 0 || !BotNav_TrainBlocks(from, to);  // Fixed nodes under a train that stands there: its walls count.
    vec3_t const  a0 = BotNav_NodeBuildPos(from), b0 = BotNav_NodeBuildPos(to);
    auto const    a = &g_nav.nodes[from].pos, b = &g_nav.nodes[to].pos;
    int32_t const d0 = Path_Dist2D(b0.x - a0.x, b0.y - a0.y);
    int32_t const d  = Path_Dist2D(b->x - a->x, b->y - a->y);
    return klabs(d - d0) <= 48 && klabs((b->z - a->z) - (b0.z - a0.z)) <= (8 << 8);
}

#define BOTPATH_FRAME_LINK 224  // Reach of links made up across a moving boundary.

static inline int32_t Path_FailPenalty(int32_t li)
{
    return (linkFailGen == g_nav.generation && linkFail) ? linkFail[li] * BOTPATH_FAIL_PENALTY : 0;
}

// Route diversity: each bot, for each life, prices every sector up to
// BOTPATH_ROUTE_BIAS percent dearer, drawn from its own seed. Where two
// routes cost about the same, bots then spread over both instead of all
// taking the one shortest path. Costs only go up, so the heuristic still
// holds. Only a bot's own trips: detour, switch and item pricing see the
// plain costs.
#define BOTPATH_ROUTE_BIAS 30

static inline int32_t Path_RouteBias(int32_t linkCost, int16_t sect)
{
    if (!astarRouteSeed || (unsigned)sect >= (unsigned)numsectors)
        return 0;
    uint32_t h = ((uint32_t)sect * 2654435761u) ^ astarRouteSeed;
    h ^= h >> 15;
    h *= 2246822519u;
    h ^= h >> 13;
    return (int32_t)((int64_t)linkCost * (int32_t)(h % (BOTPATH_ROUTE_BIAS + 1)) / 100);
}

void BotPath_NewLife(int playerNum, uint32_t routeSeed)
{
    botPaths[playerNum].routeSeed = routeSeed | 1;
    // Whatever we were shooting out of our way is not in it now.
    botPaths[playerNum].fanUntil = 0, botPaths[playerNum].glassWall1 = 0;
}

static int32_t Path_BadPenalty(BotPath_t const *bp, int32_t from, int32_t to)
{
    for (int i = 0; i < BOTPATH_MAXBAD; i++)
        if (bp->badFrom[i] == from && bp->badTo[i] == to && bp->badUntil[i] > gameTick)
            return BOTPATH_BAD_PENALTY;
    return 0;
}

// A ground teleporter sends a player on in the tick it stands on the pad
// (G_MoveTransports), unless transporter_hold holds it: set on landing on a
// two-way pad, it lasts until the player steps off. So how a search came to
// stand on a pad node decides its way out. Follows the search's parents back
// over the pad.
enum
{
    PAD_WALKED_ON,     // From off the pad: only its teleport.
    PAD_LANDED,        // By teleport, held: only walking off.
    PAD_FROM_START,    // The bot stands on it: walking off, or the teleport unless held.
};

static int32_t Path_PadState(int32_t cur, int32_t start)
{
    for (int32_t n = cur, k = 0; k < 64; k++)
    {
        if (n == start)
            return PAD_FROM_START;
        int32_t const pl = astarParentLink[n];
        if (pl < 0)
            return PAD_WALKED_ON;
        if (g_nav.links[pl].type == NL_TELEPORT)
            return PAD_LANDED;
        n = astarParent[n];
        if (n < 0 || !(g_nav.nodes[n].flags & NNF_TELEPORTER))
            return PAD_WALKED_ON;
    }
    return PAD_WALKED_ON;
}

// Links out of pad node cur that the pad rule forbids.
static inline bool Path_PadBlocks(int32_t padState, NavLink_t const *link)
{
    bool const tele = (link->type == NL_TELEPORT);
    return (padState == PAD_WALKED_ON) ? !tele : (padState == PAD_LANDED || astarHeld) && tele;
}

// Runs A* from start to goalNode. Returns the node the path ends at (goalNode
// on success, the closest reached node if the budget ran out), or -1.
static int32_t AStar_Search(BotPath_t const *bp, int32_t start, int32_t goalNode, int32_t maxExpand, int32_t *outCost)
{
    AStar_Reserve();
    {
        // Which player is this for? (bp points into botPaths.)
        int32_t const pn = bp ? (int32_t)(bp - botPaths) : -1;
        astarFuel        = (pn >= 0 && g_player[pn].ps) ? g_player[pn].ps->inv_amount[GET_JETPACK] : 0;
        astarHeld        = (pn >= 0 && g_player[pn].ps) ? g_player[pn].ps->transporter_hold != 0 : false;
        astarBot         = bp;
        astarShrunk      = pn >= 0 && g_player[pn].ps && g_player[pn].ps->i >= 0 && sprite[g_player[pn].ps->i].yrepeat < 32;
        astarStart       = start;
        astarStartSect   = (pn >= 0 && g_player[pn].ps) ? g_player[pn].ps->cursectnum : -1;
        astarStartBoxed  = Path_NodeBoxedIn(start);
    }

    if (++astarGen >= 0x7fffffff)
    {
        Bmemset(astarStamp, 0, astarCap * sizeof(uint32_t));
        astarGen = 1;
    }

    uint32_t const openStamp = astarGen * 2, closedStamp = astarGen * 2 + 1;
    vec3_t const   goalPos = g_nav.nodes[goalNode].pos;
    costFieldClosed        = 0;
    astarBudgetHit         = false;

    heapLen                = 0;
    astarG[start]          = 0;
    astarParent[start]     = -1;
    astarParentLink[start] = -1;
    astarStamp[start]      = openStamp;
    Heap_Push(AStar_Heuristic(start, &goalPos), start);

    int32_t best = start, bestH = AStar_Heuristic(start, &goalPos);
    int32_t expanded = 0;

    while (heapLen > 0)
    {
        HeapItem_t const item = Heap_Pop();
        int32_t const    cur  = item.node;

        if (astarStamp[cur] == closedStamp)
            continue;
        astarStamp[cur] = closedStamp;

        if (cur == goalNode)
        {
            *outCost = astarG[cur];
            return cur;
        }

        int32_t const h = item.f - astarG[cur];
        if (h < bestH)
            bestH = h, best = cur;

        if (++expanded >= maxExpand)
        {
            astarBudgetHit = true;
            break;
        }

        auto relax = [&](int32_t to, int32_t g, int32_t li)
        {
            if (astarStamp[to] != openStamp || g < astarG[to])
            {
                astarStamp[to]      = openStamp;
                astarG[to]          = g;
                astarParent[to]     = cur;
                astarParentLink[to] = li;
                Heap_Push(g + AStar_Heuristic(to, &goalPos), to);
            }
        };

        auto const node    = &g_nav.nodes[cur];
        int32_t const padState = (node->flags & NNF_TELEPORTER) ? Path_PadState(cur, start) : -1;
        for (int32_t li = node->firstLink, le = li + node->numLinks; li < le; li++)
        {
            auto const    link = &g_nav.links[li];
            int32_t const to   = link->to;

            if (astarStamp[to] == closedStamp || (padState >= 0 && Path_PadBlocks(padState, link)) || !Path_LinkUsable(link, cur) || !Path_FrameLinkOk(cur, to))
                continue;

            relax(to, astarG[cur] + link->cost + Path_RouteBias(link->cost, g_nav.nodes[to].sect) + (bp ? Path_BadPenalty(bp, cur, to) : 0) + Path_LockedPenalty(link, cur) + Path_FailPenalty(li), li);
        }

        // Across a moving sector's edge: whatever is next to us right now.
        if (padState != PAD_WALKED_ON)
            BotNav_ForEachFramePartner(
            cur, BOTPATH_FRAME_LINK, astarG[cur] / NAV_COST_SCALE,
            [&](int32_t to, int32_t d)
            {
                if (astarStamp[to] != closedStamp && !Path_IntoTrapByFrame(cur, to))
                    relax(to, astarG[cur] + (d * NAV_COST_SCALE) / NAV_RUNSPEED + 2 * NAV_COST_SCALE + (bp ? Path_BadPenalty(bp, cur, to) : 0), -1);
            });
    }

    *outCost = astarG[best];
    return (best == start) ? -1 : best;
}

// Where the bot's feet are. On the ground this is the floor P_ProcessInput
// stands it on (getzrange: sprite tops, ledge edges within its radius), which
// is right whether it is standing, crouching or wading; eye + 40 is not.
static int32_t Path_FeetZ(DukePlayer_t const *p)
{
    // In the air, a standing eye's height under the eye, but never under the
    // floor: a player respawns at the spawn point's height, and where a lift
    // has left since (E2L3 398, an elevator that goes up once, with a spawn
    // at the bottom of its shaft) that is 1,220 units under the car it then
    // stands on. Its first plan started from a node down the shaft and it
    // waited ten seconds for the lift it stood on.
    if (!p->on_ground)
        return (p->cursectnum >= 0) ? min(p->pos.z + NAV_EYE_STAND, getflorzofslope(p->cursectnum, p->pos.x, p->pos.y)) : p->pos.z + NAV_EYE_STAND;
    // P_ProcessInput sets that floor, so on the tick after a respawn or a
    // teleport it is still the floor of the place left behind: a start node
    // on another level, and the first plan made from it (E4L8: a spawn by the
    // slime pool 171; killed in a deep place, a bot's first plan started from
    // a pool node 64 units under it and it walked in). On the ground the eye
    // is never more than its standing height over the floor.
    int32_t const fz = actor[p->i].floorz, standZ = p->pos.z + NAV_EYE_STAND;
    if (klabs(fz - standZ) > NAV_EYE_STAND + (8 << 8) && p->cursectnum >= 0)
        return min(standZ, getflorzofslope(p->cursectnum, p->pos.x, p->pos.y));
    return fz;
}

// Is the bot at node n's height? Either the floor it stands on or the sector
// floor under it may match the node (a node sampled at a ledge edge has the
// ledge's height). Underwater, any depth near the node will do.
static bool Path_AtNodeHeight(DukePlayer_t const *p, NavNode_t const *n, int32_t tolerance)
{
    if (n->flags & NNF_UNDERWATER)
        return klabs(p->pos.z - (n->pos.z - NAV_EYE_SWIM)) < (48 << 8);
    if (klabs(n->pos.z - Path_FeetZ(p)) < tolerance)
        return true;
    // The sector floor under us too: on a ledge's edge the box rests on the
    // ledge with the centre past it, and on something the graph has no floor
    // on (a prop's top, a fence's, another player's head: E4L2 125) the way
    // on is the floor's. But not on a walkway of sprites, one with nodes on
    // it: from a platform high over the room a bot "reached" the floor nodes
    // far below and ran about overhead (E4L11 399's platform 615, 628 units
    // up: jumps onto a ledge of the room tried from the platform), and past
    // a platform's edge with the box still on it, it turned back for a node
    // under the platform and never fell (E4L9 347). The sprite is asked of
    // getzrange, not p->spritebridge, which is not set on every tick a
    // player stands on a sprite's edge.
    if (!p->on_ground || p->cursectnum < 0 || klabs(n->pos.z - p->truefz) >= tolerance)
        return false;
    int32_t const feetZ = Path_FeetZ(p);
    if (klabs(feetZ - p->truefz) < (48 << 8))
        return true;
    vec3_t  pos = p->pos;
    int32_t cz, ch, fz, fh;
    getzrange(&pos, p->cursectnum, &cz, &ch, &fz, &fh, PLAYER_WALLDIST - 1, CLIPMASK0);
    if ((fh & 49152) != 49152)
        return true;
    int16_t const on[2] = { p->cursectnum, sprite[fh & (MAXSPRITES - 1)].sectnum };
    for (int32_t k = 0; k < 2; k++)
    {
        if ((unsigned)on[k] >= (unsigned)numsectors || (k == 1 && on[1] == on[0]))
            continue;
        for (int32_t i = g_nav.sectFirstNode[on[k]], e = i + g_nav.sectNumNodes[on[k]]; i < e; i++)
        {
            auto const m = &g_nav.nodes[i];
            if (klabs(m->pos.z - feetZ) < (24 << 8) && klabs(m->pos.x - p->pos.x) < 320 && klabs(m->pos.y - p->pos.y) < 320)
                return false;
        }
    }
    return true;
}

// Can a search leave node `node` now? A node in a wall's clip band may have
// links out only one way (E2L7 node 0: only through locked door 1), and a
// bot whose search starts there fails every plan while that way is shut.
static bool Path_NodeHasWayOut(int playerNum, int32_t node)
{
    auto const p = g_player[playerNum].ps;
    astarFuel    = p->inv_amount[GET_JETPACK];
    astarHeld    = p->transporter_hold != 0;
    astarBot     = &botPaths[playerNum];
    astarShrunk     = sprite[p->i].yrepeat < 32;
    astarStart   = node;
    astarStartSect = p->cursectnum;
    astarStartBoxed = Path_NodeBoxedIn(node);
    auto const n = &g_nav.nodes[node];
    for (int32_t l = n->firstLink, le = l + n->numLinks; l < le; l++)
        if (Path_LinkUsable(&g_nav.links[l], node))
            return true;
    return false;
}

// The node a search starts from: of the nearest few, the first the bot can
// really walk to from where it stands (the nearest one may be behind a fence,
// up a ledge or across a gap) and leave again. Cached for a moment: it costs
// a few sweeps.
static int32_t Path_BotNode(int playerNum)
{
    auto const p  = g_player[playerNum].ps;
    auto       bp = &botPaths[playerNum];
    if (p->cursectnum < 0)
        return -1;

    if (bp->startNode >= 0 && bp->startSect == p->cursectnum && gameTick - bp->startTick < REALGAMETICSPERSEC
        && Path_Dist2D(p->pos.x - bp->startPos.x, p->pos.y - bp->startPos.y) < 48 && klabs(p->pos.z - bp->startPos.z) < (8 << 8))
        return bp->startNode;

    vec3_t pos = p->pos;
    pos.z      = Path_FeetZ(p);

    int32_t       cand[6];
    int32_t       count = BotNav_NearestNodesEx(&pos, p->cursectnum, 1024, p->on_ground != 0, 0, cand, 6);
    // Where a train stood when the graph was built, its track has no nodes
    // (E3L6 sector 184, about 1000 across): look further.
    if (count == 0)
        count = BotNav_NearestNodesEx(&pos, p->cursectnum, 4096, p->on_ground != 0, 0, cand, 6);
    // A pocket too narrow for nodes, two sectors deep (E4L11 89, between the
    // pillars by 120 and 347: a bot that strafed in during a fight failed
    // every plan for five seconds): look from each neighbour in turn and
    // take the list whose first node is nearest.
    if (count == 0)
    {
        int32_t bestDist = INT32_MAX;
        for (int32_t w = sector[p->cursectnum].wallptr, we = w + sector[p->cursectnum].wallnum; w < we; w++)
        {
            int16_t const ns = wall[w].nextsector;
            int32_t       c2[6];
            if (ns < 0)
                continue;
            int32_t const n2 = BotNav_NearestNodesEx(&pos, ns, 1024, p->on_ground != 0, 0, c2, 6);
            if (n2 <= 0)
                continue;
            auto const    nn = &g_nav.nodes[c2[0]];
            int32_t const d  = Path_Dist2D(nn->pos.x - pos.x, nn->pos.y - pos.y);
            if (d < bestDist)
            {
                bestDist = d, count = n2;
                Bmemcpy(cand, c2, sizeof(cand));
            }
        }
    }
    int32_t best = (count > 0) ? cand[0] : -1;

    // A swimmer part-way up deep water is nearest in height to whatever lies
    // beside the water at that depth: E1L4's flooded submarine has sealed
    // tanks (54-56, a trap region with no way in) 100 units over the floor of
    // room 61, and a bot that replanned while fighting in mid-water took a
    // tank node for its start and pushed at the tank's wall for 13 seconds.
    // Water joins every depth of its own sector: take that sector's nearest
    // node that is no trap instead.
    // The same for a node of a room beside us that its movers have yet to
    // take where the graph was built (a one-shot room): the node floats where
    // the floor will be, and every link out of it is shut (E3L3's platform 91
    // by the water 151, which rises 96 units once: bots that respawned over
    // the water failed their first plans from a node of the platform).
    bool const swimTrap = best >= 0 && sector[p->cursectnum].lotag == ST_2_UNDERWATER && g_nav.nodeTrap && g_nav.nodeTrap[best];
    bool const unbuilt  = best >= 0 && BotNav_IsOneShot(g_nav.nodes[best].sect) && Path_SectorLockedShut(g_nav.nodes[best].sect);
    if ((swimTrap || unbuilt) && g_nav.nodes[best].sect != p->cursectnum)
    {
        int32_t own = -1, ownDist = INT32_MAX;
        for (int32_t i = g_nav.sectFirstNode[p->cursectnum], ie = i + g_nav.sectNumNodes[p->cursectnum]; i < ie; i++)
        {
            auto const n = &g_nav.nodes[i];
            if ((n->flags & NNF_ORPHAN) || (g_nav.nodeTrap && g_nav.nodeTrap[i]))
                continue;
            int32_t const d = Path_Dist2D(n->pos.x - pos.x, n->pos.y - pos.y);
            if (d < ownDist)
                ownDist = d, own = i;
        }
        if (own >= 0 && ownDist <= 2048)
            best = own;
    }

    if (p->on_ground && sector[p->cursectnum].lotag != ST_2_UNDERWATER)
    {
        int32_t walkable = -1, leavable = -1;
        for (int32_t i = 0; i < count && leavable < 0; i++)
        {
            int32_t maxDrop;
            if (BotNav_CanWalkTo(&p->pos, p->cursectnum, cand[i], &maxDrop, NULL, Path_FeetZ(p)) && maxDrop < (48 << 8))
            {
                if (walkable < 0)
                    walkable = cand[i];
                if (Path_NodeHasWayOut(playerNum, cand[i]))
                    leavable = cand[i];
            }
        }
        // None has a way out now: the nearest we can walk to.
        if (leavable >= 0)
            best = leavable;
        else if (walkable >= 0)
            best = walkable;
    }

    bp->startNode = best;
    bp->startSect = p->cursectnum;
    bp->startTick = gameTick;
    bp->startPos  = p->pos;
    return best;
}

static void Path_TripDone(BotPath_t *bp)
{
    if (!bp->tripActive)
        return;
    bp->tripActive = 0;
    if (!bp->tripComplete || bp->tripPlanned <= 0)
        return;
    int32_t const actual = gameTick - bp->tripStart;
    bp->stats.trips++;
    bp->stats.tripPlannedSum += bp->tripPlanned;
    bp->stats.tripActualSum += actual;
    if (actual > 2 * bp->tripPlanned + REALGAMETICSPERSEC)
        bp->stats.tripsSlow++;
}

// bot_debug only: after a failed search within one component, which links
// cut the part it reached off from the rest, and why (the same tests as
// Path_LinkUsable, in the same order). Reads the closed set the search left
// behind; changes nothing.
static void Path_DebugPlanCut(int playerNum, int32_t start)
{
    struct
    {
        char const *why;
        int16_t     a, b, sect;
        int32_t     n;
    } cuts[16];
    int32_t        numCuts = 0, reached = 0, other = 0;
    uint32_t const closedStamp = astarGen * 2 + 1;
    bool const     ignore      = astarIgnoreBlocks;
    astarIgnoreBlocks          = true;

    for (int32_t i = 0; i < g_nav.numNodes; i++)
    {
        if (astarStamp[i] != closedStamp)
            continue;
        reached++;
        auto const    node     = &g_nav.nodes[i];
        int32_t const padState = (node->flags & NNF_TELEPORTER) ? Path_PadState(i, start) : -1;
        for (int32_t li = node->firstLink, le = li + node->numLinks; li < le; li++)
        {
            auto const l = &g_nav.links[li];
            if (astarStamp[l->to] == closedStamp)
                continue;
            char const   *why   = NULL;
            int16_t       sect  = l->sect;
            int16_t const panel = g_nav.linkSwing ? g_nav.linkSwing[li] : -1;
            if (padState >= 0 && Path_PadBlocks(padState, l))
                why = "pad";
            else if (Path_IntoTrap(i, l->to))
                why = "trap";
            else if ((l->flags & NLF_BREAK) && BotNav_BreakShut(l->sect))
            {
                if (!astarBot || astarBot->blastSect >= 0)
                    why = "break-busy";
                else if (Path_BlastGaveUp(astarBot, l->sect))
                    why = "break-gaveup";
                else if (Path_BreakTrigger((int)(astarBot - botPaths), l->sect, NULL) < 0)
                    why = "break-notrigger";
            }
            else if (l->type == NL_JETPACK && astarFuel < l->damage + NAV_JETPACK_RESERVE)
                why = "fuel";
            else if (g_nav.nodes[l->to].sect != l->sect && BotNav_IsOneShot(g_nav.nodes[l->to].sect) && Path_SectorLockedShut(g_nav.nodes[l->to].sect))
                why = "oneshot", sect = g_nav.nodes[l->to].sect;
            else if (panel >= 0 && BotNav_SwingInWay(panel) && !Path_LinkUsable(l, i))
                why = BotNav_BridgeSE(panel) >= 0 ? (Path_BridgeSwitchable(panel) ? "bridge-detour" : "bridge") : "swing", sect = panel;
            else if (Path_StillLocked(l))
            {
                if (astarBot && astarBot->detourSwitch >= 0)
                    why = "locked-detour";
                else if (astarBot && astarBot->blastSect >= 0)
                    why = "locked-blast";
                else if (astarBot && Path_GaveUpOn(astarBot, l->sect))
                    why = "locked-gaveup";
                else if (!Path_HasLiveSwitch(l->sect))
                    why = "locked-spent";
                else if (!BotNav_LockedLinkOk(li))
                    why = "locked-far";
            }
            else if (Path_Door2Shut(li) >= 0)
                why = "door2", sect = Path_Door2Shut(li);
            else if (!Path_FrameLinkOk(i, l->to))
                why = "frame";
            if (!why)
            {
                other++;
                continue;
            }
            int16_t const a = node->sect, b = g_nav.nodes[l->to].sect;
            int32_t       k = 0;
            while (k < numCuts && !(cuts[k].why == why && cuts[k].a == a && cuts[k].b == b && cuts[k].sect == sect)) k++;
            if (k == numCuts)
            {
                if (numCuts == ARRAY_SSIZE(cuts))
                    continue;
                cuts[numCuts++] = { why, a, b, sect, 0 };
            }
            cuts[k].n++;
        }
    }
    astarIgnoreBlocks = ignore;

    char    buf[512];
    int32_t len = Bsnprintf(buf, sizeof(buf), "PLANCUT p%d reached %d nodes, %d kinds of cut link (%d other):", playerNum, reached, numCuts, other);
    for (int32_t shown = 0; shown < 6 && numCuts > 0 && len < (int32_t)sizeof(buf) - 64; shown++)
    {
        int32_t best = 0;
        for (int32_t k = 1; k < numCuts; k++)
            if (cuts[k].n > cuts[best].n)
                best = k;
        len += Bsnprintf(buf + len, sizeof(buf) - len, " %s %d->%d (sect %d) x%d;", cuts[best].why, cuts[best].a, cuts[best].b, cuts[best].sect, cuts[best].n);
        cuts[best] = cuts[--numCuts];
    }
    OSD_Printf("%s\n", buf);
}

bool BotPath_Plan(int playerNum, vec3_t const *goal, int16_t goalSect)
{
    auto bp = &botPaths[playerNum];

    // Replanning on the way to the same goal (periodic replans, a moving
    // goal, an off-path repath) must not restart the stuck timer, or a bot
    // that keeps replanning in front of a wall is never seen as stuck.
    bool const sameTrip = bp->valid || bp->repathPending;
    bp->repathPending   = 0;

    bp->valid    = 0;
    bp->goalPos  = *goal;
    bp->goalSect = goalSect;
    bp->planTick   = gameTick;
    bp->planShrunk = sprite[g_player[playerNum].ps->i].yrepeat < 32;
    bp->plans++;
    bp->noWay = bp->unreached = 0;

    int32_t const start    = Path_BotNode(playerNum);
    int32_t const goalNode = BotNav_NearestNode(goal, goalSect, 1024);
    bp->goalNode           = goalNode;

    if (start < 0 || goalNode < 0)
    {
        bp->plansFailed++;
        return false;
    }

    int32_t cost = 0;
    astarRouteSeed = bp->routeSeed;
    int32_t end    = (start == goalNode) ? goalNode : AStar_Search(bp, start, goalNode, BOTPATH_MAXEXPAND, &cost);

    // Failure blocks are a preference, not a wall. If they are all that
    // stands between two nodes of the same walkable component (every way
    // out of an underwater pool blocked after failed surfacings, E4L7), plan
    // through them rather than stand still and fail every plan for minutes.
    if (end < 0 && start != goalNode && g_nav.nodes[start].component == g_nav.nodes[goalNode].component)
    {
        astarIgnoreBlocks = true;
        end               = AStar_Search(bp, start, goalNode, BOTPATH_MAXEXPAND, &cost);
        astarIgnoreBlocks = false;
    }
    astarRouteSeed = 0;

    if (end < 0)
    {
        bp->plansFailed++;
        bp->noWay = 1;
        if (bot_debug)
            OSD_Printf("PLANFAIL p%d start %d (sect %d frame %d comp %d) goal %d (sect %d frame %d comp %d)\n", playerNum, start, g_nav.nodes[start].sect,
                       BotNav_NodeFrame(start), g_nav.nodes[start].component, goalNode, g_nav.nodes[goalNode].sect, BotNav_NodeFrame(goalNode),
                       g_nav.nodes[goalNode].component);
        if (bot_debug)
            Path_DebugPlanCut(playerNum, start);
        return false;
    }

    // Reconstruct (goal -> start), then reverse.
    int32_t       count = 0;
    BotWaypoint_t tmp[BOTPATH_MAXLEN];

    if (start == goalNode)
    {
        tmp[count++] = { start, NL_WALK, 0, -1 };
    }
    else
    {
        for (int32_t n = end; n >= 0 && count < BOTPATH_MAXLEN; n = astarParent[n])
        {
            int32_t const li = astarParentLink[n];
            if (li >= 0)
                tmp[count++] = { n, g_nav.links[li].type, g_nav.links[li].flags, g_nav.links[li].sect };
            else
                tmp[count++] = { n, NL_WALK, 0, -1 };
            if (n == start)
                break;
        }
    }

    // Paths longer than the buffer keep their first part; we replan on the way.
    bp->len = count;
    for (int32_t i = 0; i < count; i++) bp->wp[i] = tmp[count - 1 - i];

    bp->cur          = (count > 1) ? 1 : 0;
    bp->finalCredited = 0;
    bp->valid        = 1;
    bp->avoidUntil   = 0;  // A new plan: feelers look again.
    bp->onFrame      = 0;
    for (int32_t i = 0; i < count && g_nav.numFrames; i++)
    {
        // Only turning sectors: their predictions go stale. Trains are only
        // boarded or left while docked.
        int32_t const f = BotNav_NodeFrame(bp->wp[i].node);
        if (BotNav_FrameMoving(f) && sprite[g_nav.frames[f].sprite].lotag == SE_0_ROTATING_SECTOR)
        {
            bp->onFrame = 1;  // Predictions go stale: replan often.
            break;
        }
    }
    bp->partial      = (end != goalNode);
    bp->unreached    = bp->partial && !astarBudgetHit;
    bp->progressDist = INT32_MAX;

    // Trip statistics (observation only): a new goal starts a new trip.
    // Goals are identified by the caller (item, roam spot, player); chasing
    // a player is not a trip.
    if (bp->goalId >= BOTPATH_GOAL_PLAYER)
    {
        if (bp->tripActive)
            bp->stats.tripsAbandoned++;
        bp->tripActive = 0;
    }
    else if (!bp->tripActive || bp->goalId != bp->tripGoalId)
    {
        if (bp->tripActive)
            bp->stats.tripsAbandoned++;
        bp->tripActive   = 1;
        bp->tripGoalId   = bp->goalId;
        bp->tripGoal     = *goal;
        bp->tripStart    = gameTick;
        bp->tripPlanned  = cost / NAV_COST_SCALE;
        bp->tripComplete = !bp->partial;
    }
    if (sameTrip)
        bp->progressSoft = 1;  // Next distance is only a baseline.
    else
        bp->progressTick = gameTick, bp->progressSoft = 0, bp->repathStreak = 0, bp->repathBestDist = INT32_MAX;
    return true;
}

int32_t BotPath_EstimateCost(int playerNum, vec3_t const *goal, int16_t goalSect, int32_t maxExpand)
{
    if (!g_nav.built)
        return -1;

    int32_t const start    = Path_BotNode(playerNum);
    int32_t const goalNode = BotNav_NearestNode(goal, goalSect, 1024);
    if (start < 0 || goalNode < 0)
        return -1;
    if (start == goalNode)
        return 0;

    int32_t       cost;
    int32_t const end = AStar_Search(&botPaths[playerNum], start, goalNode, maxExpand, &cost);
    return (end == goalNode) ? cost : -1;
}

bool BotPath_CostField(int playerNum, int32_t maxExpand)
{
    costFieldClosed   = 0;
    costFieldComplete = false;
    if (!g_nav.built)
        return false;

    int32_t const start = Path_BotNode(playerNum);
    if (start < 0)
        return false;

    AStar_Reserve();
    astarFuel = g_player[playerNum].ps->inv_amount[GET_JETPACK];
    astarHeld  = g_player[playerNum].ps->transporter_hold != 0;
    astarBot   = &botPaths[playerNum];
    astarShrunk     = sprite[g_player[playerNum].ps->i].yrepeat < 32;
    astarStart = start;
    astarStartSect = g_player[playerNum].ps->cursectnum;
    astarStartBoxed = Path_NodeBoxedIn(start);
    if (++astarGen >= 0x7fffffff)
    {
        Bmemset(astarStamp, 0, astarCap * sizeof(uint32_t));
        astarGen = 1;
    }

    uint32_t const openStamp = astarGen * 2, closedStamp = astarGen * 2 + 1;
    auto const     bp = &botPaths[playerNum];

    heapLen                = 0;
    astarG[start]          = 0;
    astarParent[start]     = -1;  // Parents for Path_PadState.
    astarParentLink[start] = -1;
    astarStamp[start]      = openStamp;
    Heap_Push(0, start);

    int32_t expanded = 0;
    while (heapLen > 0 && expanded < maxExpand)
    {
        HeapItem_t const item = Heap_Pop();
        int32_t const    cur  = item.node;
        if (astarStamp[cur] == closedStamp)
            continue;
        astarStamp[cur] = closedStamp;
        expanded++;

        auto relax = [&](int32_t to, int32_t g, int32_t li)
        {
            if (astarStamp[to] != openStamp || g < astarG[to])
            {
                astarStamp[to]      = openStamp;
                astarG[to]          = g;
                astarParent[to]     = cur;
                astarParentLink[to] = li;
                Heap_Push(g, to);
            }
        };

        auto const node    = &g_nav.nodes[cur];
        int32_t const padState = (node->flags & NNF_TELEPORTER) ? Path_PadState(cur, start) : -1;
        for (int32_t li = node->firstLink, le = li + node->numLinks; li < le; li++)
        {
            auto const    link = &g_nav.links[li];
            int32_t const to   = link->to;
            if (astarStamp[to] == closedStamp || (padState >= 0 && Path_PadBlocks(padState, link)) || !Path_LinkUsable(link, cur) || !Path_FrameLinkOk(cur, to))
                continue;
            relax(to, astarG[cur] + link->cost + Path_BadPenalty(bp, cur, to) + Path_LockedPenalty(link, cur) + Path_FailPenalty(li), li);
        }

        if (padState != PAD_WALKED_ON)
            BotNav_ForEachFramePartner(cur, BOTPATH_FRAME_LINK, astarG[cur] / NAV_COST_SCALE,
                                       [&](int32_t to, int32_t d)
                                       {
                                           if (astarStamp[to] != closedStamp && !Path_IntoTrapByFrame(cur, to))
                                               relax(to, astarG[cur] + (d * NAV_COST_SCALE) / NAV_RUNSPEED + 2 * NAV_COST_SCALE + Path_BadPenalty(bp, cur, to), -1);
                                       });
    }

    costFieldClosed   = closedStamp;
    costFieldComplete = heapLen == 0;
    return true;
}

bool BotPath_CostFieldComplete(void)
{
    return costFieldClosed && costFieldComplete;
}

int32_t BotPath_CostToNode(int32_t node)
{
    if (!costFieldClosed || (unsigned)node >= (unsigned)astarCap || astarStamp[node] != costFieldClosed)
        return -1;
    return astarG[node];
}

// ---- Following ------------------------------------------------------------

static bool Path_IsPlainWalk(BotWaypoint_t const *wp)
{
    return (wp->linkType == NL_WALK || wp->linkType == NL_SWIM) && (wp->linkFlags & (NLF_DOOR | NLF_LIFT)) == 0;
}

// A jump, a drop or a crawl with no door or lift on it: a bot at a run can
// be past its end without having been within reach of it on any tick.
static bool Path_IsPassable(BotWaypoint_t const *wp)
{
    return Path_IsPlainWalk(wp)
           || ((wp->linkType == NL_CROUCH || wp->linkType == NL_DROP || wp->linkType == NL_JUMP) && (wp->linkFlags & (NLF_DOOR | NLF_LIFT)) == 0);
}

static bool Path_DoorClosed(int16_t sect);

// A walk through a door that stands open, the bot not inside the door's
// sector: behind the bot when the walk to a waypoint beyond crosses no door
// and the walk back to the node before it crosses this one. Only doors the
// walk test sees as a sector on the way: not sliding panels, flat stretch
// walls or force fields, and no swing door while it turns.
static bool Path_IsOpenDoorWalk(DukePlayer_t const *p, BotWaypoint_t const *wp)
{
    if ((wp->linkType != NL_WALK && wp->linkType != NL_SWIM && wp->linkType != NL_CROUCH) || (wp->linkFlags & (NLF_DOOR | NLF_LIFT)) != NLF_DOOR)
        return false;
    int16_t const ds = wp->linkSect;
    if ((unsigned)ds >= (unsigned)numsectors || ds == p->cursectnum || Path_DoorClosed(ds) || Path_SectorLockedShut(ds))
        return false;
    return BotNav_SlideSE(ds) < 0 && !BotNav_IsFlatStretch(ds) && BotNav_FieldWall(ds) < 0 && !BotNav_SwingMoving(ds);
}

// Skip ahead to the farthest waypoint we can walk to in a straight line.
// Returns true if the current waypoint changed.
// Past jumps, drops and crawls too, when they are behind us: from the ground,
// with a standing walk and no drop on it to a waypoint beyond them. A run
// covers 170 units a tick and such a node counts as reached only within 48,
// so a bot went through a crawl window 181 units deep (E3L5 60/61, between an
// upper and a lower room) with the landing in it still its waypoint, turned
// round on the far side and pushed at the ledge under it.
// Past an open door likewise: through E4L8's door 278 (out of teleporter
// booth 277) a bot was 51 units from the door's node on its one tick inside,
// turned round in the room beyond to reach it, ran on into the booth and was
// teleported away; it went to and fro four times in eight seconds.
static bool Path_SkipAhead(int playerNum, BotPath_t *bp)
{
    auto const    p    = g_player[playerNum].ps;
    int32_t const last = min(bp->cur + 8, bp->len - 1);

    for (int32_t j = last; j > bp->cur; j--)
    {
        bool    plain = true, pass = true;
        int32_t door = -1;  // The first open-door walk of the chain.
        for (int32_t k = bp->cur; k <= j && pass; k++)
        {
            bool const open = Path_IsOpenDoorWalk(p, &bp->wp[k]);
            plain           = plain && Path_IsPlainWalk(&bp->wp[k]);
            pass            = open || Path_IsPassable(&bp->wp[k]);
            if (open && door < 0)
                door = k;
        }
        // A door is behind us only with a node before it to look back at.
        if (door == 0)
            continue;
        // The walk test alone will not do for those: at the foot of a ledge
        // getzrange's box reports the ledge's floor, and a bot 32 units under
        // a crawl node "walked" to it (E2L5 202). Standing at its height too:
        // at most a step over it, and less than a step under (a rise of 18
        // to 20 units is a jump link where the settled eye cannot walk it,
        // and this walk test does not replay that), with no jump under way.
        int32_t const up = Path_FeetZ(p) - g_nav.nodes[bp->wp[j].node].pos.z;
        if (!pass || (!plain && (!p->on_ground || p->jumping_counter != 0 || bp->jumpHold > 0 || up > (16 << 8) || up < -PLAYER_STEP_HEIGHT)))
            continue;

        int32_t maxDrop;
        // Not across a hurting floor or the rim of one: the links around it
        // were planned, the straight line was not, and the ledge guard brakes
        // on it (E4L8: a skip across a corner of slime pool 171, the bot
        // standing at its edge).
        bool    crouched, hurts;
        int16_t walkDoor;
        if (BotNav_CanWalkTo(&p->pos, p->cursectnum, bp->wp[j].node, &maxDrop, NULL, p->on_ground ? Path_FeetZ(p) : INT32_MIN, &crouched, &walkDoor, &hurts)
            && !hurts && maxDrop < PLAYER_STEP_HEIGHT && (plain || !crouched) && (door < 0 || walkDoor < 0))
        {
            if (door > 0)
            {
                // Past the door: it lies between the bot and the node the
                // door's link starts from.
                int32_t backDrop;
                int16_t backDoor;
                if (!BotNav_CanWalkTo(&p->pos, p->cursectnum, bp->wp[door - 1].node, &backDrop, NULL, Path_FeetZ(p), NULL, &backDoor)
                    || backDoor != bp->wp[door].linkSect)
                    continue;
                // Through a lock a detour opened: got through.
                for (int32_t k = bp->cur; k <= j; k++)
                    if ((bp->wp[k].linkFlags & NLF_LOCKED) && bp->wp[k].linkSect == bp->detourRepeatSect)
                        bp->detourRepeats = 0;
            }
            if (bot_debug && !plain)
                OSD_Printf("SKIPPAST p%d wp %d (node %d type %d) -> %d (node %d type %d) of %d at %d %d sect %d feet %d\n", playerNum, bp->cur, bp->wp[bp->cur].node,
                           bp->wp[bp->cur].linkType, j, bp->wp[j].node, bp->wp[j].linkType, bp->len, p->pos.x, p->pos.y, p->cursectnum, Path_FeetZ(p));
            bp->cur        = j;
            bp->avoidUntil = 0;  // Feelers look again on the new leg.
            return true;
        }
    }
    return false;
}

static void Path_MarkBad(BotPath_t *bp, int32_t from, int32_t to)
{
    int slot = 0;
    for (int i = 1; i < BOTPATH_MAXBAD; i++)
        if (bp->badUntil[i] < bp->badUntil[slot])
            slot = i;
    bp->badFrom[slot]  = from;
    bp->badTo[slot]    = to;
    bp->badUntil[slot] = gameTick + BOTPATH_BAD_TICKS;
}

static bool Path_DoorClosed(int16_t sect)
{
    if ((unsigned)sect >= (unsigned)numsectors)
        return false;
    // A swing door's panel keeps its heights: it is shut until Use turns it
    // (bit 0x8000 set), and pressing Use on an open one shuts it again.
    if (Path_IsSwingDoor(sect))
        return !(sector[sect].lotag & 0x8000);
    // A sliding door's panel is in the way until it has slid all the way.
    if (BotNav_SlideSE(sect) >= 0)
        return !(sector[sect].lotag & 0x8000) || BotNav_SlideMoving(sect);
    // A star door's panels meet in the middle while it is shut.
    if (BotNav_StarDoorShut(sect) || BotNav_StarDoorMoving(sect))
        return true;
    // A flat stretch wall is in the way until it has pulled all the way back.
    if (BotNav_IsFlatStretch(sect) && BotNav_StretchSE(sect) >= 0)
        return !BotNav_StretchOut(sect);
    return Path_HeightDoorLow(sect);
}

// Swing doors: while a panel turns, a player within clipdist << 1 (128) of
// any of its walls (a box test) holds it still, and it stays held while they
// stay (SE11 in actors.cpp). A bot that waits by the door it opened keeps it
// shut. Inside the reach of a turning panel, keep clear: out of its way, back
// from the hinge (out past the end of the panel, which then turns past us),
// or another way if a wall or a drop is behind us; or hold still nearby.
// Returns whether it changed the move.
#define BOTPATH_SWINGCLEAR (128 + 48)
static bool Path_KeepClearOfSwing(int playerNum, int16_t doorSect, int32_t *fvel, int32_t *svel)
{
    int16_t const se = BotNav_SwingSE(doorSect);
    if (se < 0)
        return false;
    auto const    p     = g_player[playerNum].ps;
    int32_t const floor = Path_FeetZ(p);
    bool          hold  = false;

    for (int32_t i = headspritestat[STAT_EFFECTOR]; i >= 0; i = nextspritestat[i])
    {
        if (!BotNav_SwingPartner(i, se) || !(actor[i].t_data[4] || actor[i].t_data[5] > 0))
            continue;
        auto const pivot = &sprite[i];
        auto const sec   = &sector[pivot->sectnum];
        int32_t    reach = 0, nearWall = -1, nearDist = INT32_MAX;
        for (int32_t w = sec->wallptr, we = w + sec->wallnum; w < we; w++)
        {
            reach = max(reach, Path_Dist2D(wall[w].x - pivot->x, wall[w].y - pivot->y));
            if (clipinsidebox(p->pos.xy, w, BOTPATH_SWINGCLEAR) == 1)
            {
                // Nearest point of the wall, to step away from.
                auto const    w1 = &wall[wall[w].point2];
                int64_t const wx = w1->x - wall[w].x, wy = w1->y - wall[w].y, len2 = wx * wx + wy * wy;
                int64_t const t  = len2 ? clamp<int64_t>(((p->pos.x - wall[w].x) * wx + (p->pos.y - wall[w].y) * wy) * 1024 / len2, 0, 1024) : 0;
                int32_t const nx = wall[w].x + (int32_t)(wx * t / 1024), ny = wall[w].y + (int32_t)(wy * t / 1024);
                int32_t const d = Path_Dist2D(p->pos.x - nx, p->pos.y - ny);
                if (d < nearDist)
                    nearDist = d, nearWall = getangle(p->pos.x - nx, p->pos.y - ny);
            }
        }
        int32_t const dx = p->pos.x - pivot->x, dy = p->pos.y - pivot->y;
        if (nearWall >= 0)
        {
            int32_t const away = (dx || dy) ? getangle(dx, dy) : nearWall;
            for (int32_t const a : { away, nearWall, (away + 512) & 2047, (away - 512) & 2047 })
            {
                if (BotPath_FeelerDist(playerNum, a, 256) < 192 || !Path_SideFloorOk(p, a, floor))
                    continue;
                *fvel = (sintable[(a + 512) & 2047] * BOTPATH_MAXINPUT) >> 14;
                *svel = (sintable[a] * BOTPATH_MAXINPUT) >> 14;
                return true;
            }
            *fvel = (sintable[(away + 512) & 2047] * BOTPATH_MAXINPUT) >> 14;  // Boxed in: back off anyway.
            *svel = (sintable[away] * BOTPATH_MAXINPUT) >> 14;
            return true;
        }
        hold |= Path_Dist2D(dx, dy) < reach + BOTPATH_SWINGCLEAR + 64;
    }
    if (hold)
        *fvel = *svel = 0;
    return hold;
}

static void BotPath_MoveToInner(int playerNum, vec3_t const *goal, int16_t goalSect, BotMove_t *out);

// Puzzle layer on top of path following: when the next link is a door or lift
// that is still locked, go press the switch that unlocks it (fetching the
// keycard first for access switches), then carry on.
static void BotPath_MoveToChecked(int playerNum, vec3_t const *goal, int16_t goalSect, BotMove_t *out);

void BotPath_SetGoalId(int playerNum, int32_t goalId)
{
    botPaths[playerNum].goalId = goalId;
}

void BotPath_MoveTo(int playerNum, vec3_t const *goal, int16_t goalSect, BotMove_t *out)
{
    {
        auto const bp = &botPaths[playerNum];
        auto const p  = g_player[playerNum].ps;

        // Not following the path for a while (fighting): time spent away is
        // not a lack of progress, so restart the stuck timer.
        if (gameTick - bp->lastCallTick > 4)
        {
            bp->progressTick = gameTick;
            bp->progressDist = INT32_MAX;
        }

        // Debug bookkeeping for STUCK lines only.
        if (gameTick - bp->lastCallTick > 1)
            bp->lastGap = gameTick - bp->lastCallTick, bp->lastGapTick = gameTick;
        bp->lastCallTick = gameTick;
        if ((gameTick & 7) == 0)
            bp->posRing[(gameTick >> 3) & 7] = { p->pos.x, p->pos.y };
    }

    doorClaimedNow = -1;
    BotPath_MoveToChecked(playerNum, goal, goalSect, out);

    if (out->bits & BIT(SK_OPEN))
    {
        auto const    p     = g_player[playerNum].ps;
        int32_t const angle = (out->faceAngle >= 0) ? out->faceAngle : fix16_to_int(p->q16ang);
        botPaths[playerNum].dbgUses++;
        if (!Path_SafeToUse(p, angle) || !Path_SafeToUse(p, fix16_to_int(p->q16ang)))
        {
            out->bits &= ~BIT(SK_OPEN);
            botPaths[playerNum].dbgUseVetoes++;
            // No press, so no claim: let the next bot use the door.
            if (doorClaimedNow >= 0)
                doorUseClaim[doorClaimedNow] = 0;
        }
    }
    doorClaimedNow = -1;
}

// Give up on the switch detour: plan around its locked sector for a while
// and go back to the real goal.
static void Path_DetourGiveUp(int playerNum, char const *why)
{
    auto const bp   = &botPaths[playerNum];
    auto const p    = g_player[playerNum].ps;
    // Another lock's detour may start after a second: this lock stays given up.
    bp->detourUntil = Path_GiveUpOn(bp, bp->detourSect, 60 * REALGAMETICSPERSEC) ? gameTick : gameTick - 9 * REALGAMETICSPERSEC;
    if (bot_debug)
        OSD_Printf("DETOUR-GIVEUP p%d pos %d %d %d sect %d switch %d (stand node %d) for locked sect %d (%s)\n", playerNum, p->pos.x, p->pos.y, p->pos.z,
                   p->cursectnum, bp->detourSwitch, g_nav.switches[bp->detourSwitch].standNode, bp->detourSect, why);
    bp->detourSwitch = -1;
    bp->valid        = 0;
}

// The cost of a detour to switch SW, searched as the detour will plan: no
// locked link that is still shut. A switch behind another locked door is no
// use (E4L8: switch 41 for sector 138 stands behind mover doors 53 and 54, and
// bots retried that detour for its full 30 seconds). -1: no way there;
// INT32_MAX: not known (the search hit its budget).
static int32_t Path_DetourCost(int playerNum, int32_t sw)
{
    auto const    bp    = &botPaths[playerNum];
    int32_t const start = Path_BotNode(playerNum), goal = g_nav.switches[sw].standNode;
    if (start < 0)
        return INT32_MAX;
    if (start == goal)
        return 0;
    int32_t const keep = bp->detourSwitch;
    int32_t       cost = 0;
    bp->detourSwitch   = sw;
    int32_t const end  = AStar_Search(bp, start, goal, 4000, &cost);
    bp->detourSwitch   = keep;
    if (end == goal)
        return cost;
    return astarBudgetHit ? INT32_MAX : -1;
}

// The switch to press for locked / remote sector SECT. Any switch with the
// activator's lotag works (Path_SwitchOpens): take the cheapest to reach
// (switches in index order, so ties break the same on every peer). -1: none;
// -2: every switch that opens it is out of reach while other locks stay shut.
static int32_t Path_PickUnlockSwitch(int playerNum, int16_t sect)
{
    int32_t fallback = BotNav_UnlockSwitch(sect);
    if (fallback >= 0 && (!Path_SwitchLive(&g_nav.switches[fallback]) || !Path_ComboPressOk(&g_nav.switches[fallback])))
        fallback = -1;
    // A remote door with a lock: the build's switch may be the other one.
    if (fallback >= 0 && BotNav_RemoteLotag(sect) && BotNav_LockLotag(sect) && !BotNav_SwitchFires(&g_nav.switches[fallback], Path_RemoteLotagNow(sect)))
        fallback = -1;

    int32_t candidates = 0, only = -1;
    if (BotNav_RemoteLotag(sect) || BotNav_LockLotag(sect))
        for (int32_t i = 0; i < g_nav.numSwitches; i++)
            if (Path_SwitchOpens(&g_nav.switches[i], sect))
                candidates++, only = i;
    if (candidates < 2)
    {
        int32_t const sw = (fallback >= 0 || candidates == 0) ? fallback : only;
        return (sw >= 0 && Path_DetourCost(playerNum, sw) < 0) ? -2 : sw;
    }

    // Bounded: at most 3 short searches (think-time budget), to the 3 nearest
    // in a straight line. In index order the first 3 can all be on the far side
    // of the shut door (E2L2's doors 73-77 have 5 door-face switches each side).
    auto const p        = g_player[playerNum].ps;
    int32_t    near3[3] = { -1, -1, -1 }, near3D[3] = { INT32_MAX, INT32_MAX, INT32_MAX };
    for (int32_t i = 0; i < g_nav.numSwitches; i++)
    {
        auto const sw = &g_nav.switches[i];
        if (!Path_SwitchOpens(sw, sect))
            continue;
        auto const    n = &g_nav.nodes[sw->standNode];
        int32_t const d = Path_Dist2D(n->pos.x - p->pos.x, n->pos.y - p->pos.y);
        for (int32_t k = 0; k < 3; k++)
            if (d < near3D[k])
            {
                for (int32_t m = 2; m > k; m--) near3[m] = near3[m - 1], near3D[m] = near3D[m - 1];
                near3[k] = i, near3D[k] = d;
                break;
            }
    }

    // The cheapest the search could price; else the nearest it could not
    // finish; else the build's choice if it was not among them and is in
    // reach. None: -2.
    int32_t best = -1, bestCost = INT32_MAX, unknown = -1;
    bool    fallbackTried = false;
    for (int32_t k = 0; k < 3 && near3[k] >= 0; k++)
    {
        int32_t const cost = Path_DetourCost(playerNum, near3[k]);
        fallbackTried |= near3[k] == fallback;
        if (cost == INT32_MAX)
        {
            if (unknown < 0)
                unknown = near3[k];
        }
        else if (cost >= 0 && cost < bestCost)
            bestCost = cost, best = near3[k];
    }
    if (best >= 0)
        return best;
    if (unknown >= 0)
        return unknown;
    if (fallback >= 0 && !fallbackTried && Path_DetourCost(playerNum, fallback) >= 0)
        return fallback;
    return -2;
}

// A detour found no way to SECT's switch, or every switch for SECT is behind
// other shut locks (Path_PickUnlockSwitch -2). Plan to its switches as ordinary
// trips (through locks whose switches can be reached, but not through SECT
// itself), the 3 nearest in a straight line in turn, and take the first that
// is reached. Returns the first shut lock on the way, for a detour to open it
// first: E2L2's door 99 opens at switch 290 in room 241, whose mover doors
// 83-87 an access switch must free and their door-face switches then open. One
// lock at a time: once it is open the bot goes back to its goal, meets SECT
// again and looks again. With no shut lock on the way, *direct is that switch:
// the cost check could not price it within its node budget, but it is in reach
// (E2L6's door 312: switch 3 stands behind the door, and a touchplate in
// sector 112 opens it too). -1: none.
static int16_t Path_InnerLock(int playerNum, int16_t sect, int32_t *direct)
{
    auto const    p    = g_player[playerNum].ps;
    auto const    bp   = &botPaths[playerNum];
    int32_t const pos  = Path_BotNode(playerNum);
    int32_t near3[3] = { -1, -1, -1 }, near3D[3] = { INT32_MAX, INT32_MAX, INT32_MAX };
    *direct = -1;
    if (pos < 0)
        return -1;
    for (int32_t i = 0; i < g_nav.numSwitches; i++)
    {
        auto const sw = &g_nav.switches[i];
        if (!Path_SwitchOpens(sw, sect))
            continue;
        auto const    n = &g_nav.nodes[sw->standNode];
        int32_t const d = Path_Dist2D(n->pos.x - p->pos.x, n->pos.y - p->pos.y);
        for (int32_t k = 0; k < 3; k++)
            if (d < near3D[k])
            {
                for (int32_t m = 2; m > k; m--) near3[m] = near3[m - 1], near3D[m] = near3D[m - 1];
                near3[k] = i, near3D[k] = d;
                break;
            }
    }
    if (near3[0] < 0 && BotNav_UnlockSwitch(sect) >= 0 && Path_SwitchLive(&g_nav.switches[BotNav_UnlockSwitch(sect)]))
        near3[0] = BotNav_UnlockSwitch(sect);

    for (int32_t k = 0; k < 3 && near3[k] >= 0; k++)
    {
        int32_t const want = near3[k], goal = g_nav.switches[want].standNode, keep = bp->detourSwitch;
        int32_t       cost = 0;
        bp->detourSwitch   = -1;  // Plan as a trip, not a detour: shut locks with a reachable switch allowed.
        astarAvoidSect     = sect;
        int32_t const end  = AStar_Search(bp, pos, goal, BOTPATH_MAXEXPAND, &cost);
        astarAvoidSect     = -1;
        bp->detourSwitch   = keep;
        if (end != goal)
        {
            if (bot_debug)
                OSD_Printf("bot %d: no trip to switch %d for locked sector %d either (budget %d)\n", playerNum, want, sect, (int)astarBudgetHit);
            continue;
        }
        int16_t inner = -1;
        for (int32_t v = goal; v != pos && astarParentLink[v] >= 0; v = astarParent[v])
        {
            auto const l = &g_nav.links[astarParentLink[v]];
            if (l->sect != sect && Path_StillLocked(l))
                inner = l->sect;  // Walking back from the switch: the last one kept is the first on the way.
        }
        if (inner < 0)
            *direct = want;
        return inner;
    }
    return -1;
}

// Start a switch detour for locked sector SECT that Path_InnerLock finds: to
// the first shut lock on the way to SECT's switches, if a switch for it is in
// reach and is not one of SECT's own (doors that share a lotag, E2L2 99 and
// 100); or to a switch of SECT's that the trip reached with no shut lock on
// the way, unless it is the one the detour just failed to reach. False: none.
static bool Path_DetourToInnerLock(int playerNum, int16_t sect)
{
    auto const    bp    = &botPaths[playerNum];
    int32_t       direct;
    int16_t const inner = Path_InnerLock(playerNum, sect, &direct);
    if (direct >= 0)
    {
        if (direct == bp->detourSwitch)
            return false;
        bp->detourSwitch = direct;
        bp->detourSect   = sect;
        bp->detourUntil  = gameTick + 30 * REALGAMETICSPERSEC;
        bp->valid        = 0;
        bp->detourRescue = 1;
        bp->detourRiser  = 0;
        if (bot_debug)
            OSD_Printf("bot %d: sector %d is locked, going to switch %d (lotag %d) found by a full search\n", playerNum, sect, direct, g_nav.switches[direct].lotag);
        return true;
    }
    int32_t const innerSw = (inner >= 0 && Path_HasLiveSwitch(inner)) ? Path_PickUnlockSwitch(playerNum, inner) : -1;
    if (innerSw < 0 || Path_SwitchOpens(&g_nav.switches[innerSw], sect))
        return false;
    bp->detourSwitch = innerSw;
    bp->detourSect   = inner;
    bp->detourUntil  = gameTick + 30 * REALGAMETICSPERSEC;
    bp->valid        = 0;
    bp->detourRescue = 1;
    bp->detourRiser  = 0;
    if (bot_debug)
        OSD_Printf("bot %d: sector %d is locked, its switches are behind locked sector %d: going to switch %d (lotag %d) first\n", playerNum, sect, inner, innerSw,
                   g_nav.switches[innerSw].lotag);
    return true;
}

// ---- Pipebombs ------------------------------------------------------------

// Is bomb b's blast out of reach from feet position (x, y, z) in sect? It
// hurts within its radius what it sees (A_RadiusDamage: 8 units over the
// feet to 12 over the bomb); a margin for the radius, which counts height. A
// place to wait in (margin) must be out of its sight from the eye too: a bot
// standing a little off it, or higher, might see it.
static bool Path_PipebombCannotReach(spritetype const *b, int32_t x, int32_t y, int32_t z, int16_t sect, bool margin = false)
{
    int32_t const r = g_pipebombBlastRadius + 256;
    if (klabs(x - b->x) >= r || klabs(y - b->y) >= r || Path_Dist2D(x - b->x, y - b->y) >= r)
        return true;
    if (cansee(x, y, z - (8 << 8), sect, b->x, b->y, b->z - (12 << 8), b->sectnum))
        return false;
    return !margin || !cansee(x, y, z - NAV_EYE_STAND, sect, b->x, b->y, b->z - (12 << 8), b->sectnum);
}

// Out of the blast of every pipebomb of ours?
// What the blast of a bomb by a crack sets off, as far as it hurts: the
// cracks of that breakable go off with a pipebomb's blast (and set off each
// other), and so do its charges that can be seen; hidden ones only open it.
// A bot killed by the crack it blew was E4L11's first try.
static bool Path_BlastTriggersCannotReach(int16_t blastSect, int32_t x, int32_t y, int32_t z, int16_t sect, bool margin)
{
    int32_t const hitag = BotNav_BreakHitag(blastSect);
    for (int32_t i = 0; i < g_nav.numBreakTriggers; i++)
    {
        auto const t   = &g_nav.breakTriggers[i];
        auto const spr = &sprite[t->sprite];
        // The hitag check: a gone trigger's slot may hold another sprite now.
        if (t->hitag == hitag && spr->statnum != MAXSTATUS && spr->hitag == hitag && (t->explosive || spr->xrepeat > 0)
            && !Path_PipebombCannotReach(spr, x, y, z, sect, margin))
            return false;
    }
    return true;
}

static bool Path_PipebombsSafe(int playerNum)
{
    auto const p  = g_player[playerNum].ps;
    auto const me = &sprite[p->i];
    for (int32_t i = headspritestat[STAT_ACTOR]; i >= 0; i = nextspritestat[i])
        if (sprite[i].picnum == HEAVYHBOMB && sprite[i].owner == p->i && !Path_PipebombCannotReach(&sprite[i], me->x, me->y, me->z, me->sectnum))
            return false;
    return Path_BlastTriggersCannotReach(botPaths[playerNum].blastSect, me->x, me->y, me->z, me->sectnum, false);
}

// Is node n out of bomb b's blast, with room to spare: so are the nodes a
// step away? A bot stopping at the edge of a rise, its centre over the drop,
// sees what the node at the edge does not (E4L11's sealed crater).
static bool Path_PipebombSafeAt(spritetype const *b, int16_t blastSect, int32_t node)
{
    auto const    n  = &g_nav.nodes[node];
    int32_t const fz = Path_NodeFloorNow(n);
    if (!Path_PipebombCannotReach(b, n->pos.x, n->pos.y, fz, n->sect, true) || !Path_BlastTriggersCannotReach(blastSect, n->pos.x, n->pos.y, fz, n->sect, true))
        return false;
    for (int32_t li = n->firstLink, le = li + n->numLinks; li < le; li++)
    {
        auto const    m   = &g_nav.nodes[g_nav.links[li].to];
        int32_t const mfz = Path_NodeFloorNow(m);
        if (Path_Dist2D(m->pos.x - n->pos.x, m->pos.y - n->pos.y) <= 192
            && (!Path_PipebombCannotReach(b, m->pos.x, m->pos.y, mfz, m->sect)
                || !Path_BlastTriggersCannotReach(blastSect, m->pos.x, m->pos.y, mfz, m->sect, false)))
            return false;
    }
    return true;
}

// The node out of bomb's blast that is cheapest to get to, or -1.
static int32_t Path_PipebombSafeNode(int playerNum, int32_t bomb, int32_t *outCost)
{
    if (!BotPath_CostField(playerNum, BOTPATH_MAXEXPAND / 2))
        return -1;
    auto const b    = &sprite[bomb];
    int32_t    best = -1, bestCost = INT32_MAX;
    for (int32_t i = 0; i < g_nav.numNodes; i++)
    {
        auto const n = &g_nav.nodes[i];
        if (n->flags & (NNF_ORPHAN | NNF_UNDERWATER | NNF_HAZARD))
            continue;
        int32_t const cost = BotPath_CostToNode(i);
        if (cost < 0 || cost >= bestCost || !Path_PipebombSafeAt(b, botPaths[playerNum].blastSect, i))
            continue;
        best = i, bestCost = cost;
    }
    *outCost = bestCost;
    return best;
}

// Blowing a crack open with a pipebomb: throw one at it (a short press of
// fire: held, the throw goes farther), get out of its blast at once, and set
// it off with the detonator, which the game hands us after the throw. Returns
// false to give up: no bombs left, nowhere safe, or the detonator put away in
// a fight with bombs still in hand (the pipebomb key then gives a bomb, not
// the detonator: P_CheckDetonatorSpecialCase).
static bool Path_PipebombBlast(int playerNum, BotMove_t *out)
{
    auto const    bp      = &botPaths[playerNum];
    auto const    p       = g_player[playerNum].ps;
    auto const    trg     = &sprite[bp->blastSprite];
    vec3_t const  aim     = { trg->x, trg->y, Path_SpriteCentreZ(bp->blastSprite) };
    int32_t const kb      = p->kickback_pic;
    bool const    holding = p->curr_weapon == HANDBOMB_WEAPON;
    int32_t const tossAt  = aplWeaponHoldDelay[HANDBOMB_WEAPON][playerNum];

    // Ours still out? (Gone: it went off, or someone picked it up.)
    if (bp->blastBomb >= 0)
    {
        auto const b = &sprite[bp->blastBomb];
        if (b->statnum != STAT_ACTOR || b->picnum != HEAVYHBOMB || b->owner != p->i)
            bp->blastBomb = -1, bp->blastSafeNode = -1;
    }
    // Just thrown: the newest bomb of ours (sprites go in at the head of
    // their list).
    if (bp->blastBomb < 0 && holding && kb >= tossAt)
        for (int32_t i = headspritestat[STAT_ACTOR]; i >= 0 && bp->blastBomb < 0; i = nextspritestat[i])
            if (sprite[i].picnum == HEAVYHBOMB && sprite[i].owner == p->i)
                bp->blastBomb = (int16_t)i;

    if (bp->blastBomb < 0)
    {
        auto const    stand   = &g_nav.nodes[bp->blastNode];
        int32_t const d       = Path_Dist2D(stand->pos.x - p->pos.x, stand->pos.y - p->pos.y);
        bool const    winding = holding && kb > 0 && kb < tossAt;
        if (!winding && p->ammo_amount[HANDBOMB_WEAPON] <= 0)
            return false;
        if (winding || d < 64)
        {
            // At the spot: face the crack, look level (looking down makes
            // a shorter, lower throw) and press once; hold still until the
            // bomb leaves the hand.
            Path_ClearMove(out);
            out->faceAngle   = getangle(aim.x - p->pos.x, aim.y - p->pos.y);
            out->wantWeapon  = HANDBOMB_WEAPON;
            out->aimSprite   = bp->blastSprite;
            out->aimZ        = p->pos.z;
            out->fire        = holding && kb == 0;
            bp->progressTick = gameTick;
            return true;
        }
        BotPath_MoveToInner(playerNum, &stand->pos, stand->sect, out);
        out->wantWeapon = HANDBOMB_WEAPON;
        out->aimSprite  = -1;
        return true;
    }

    // Thrown: keep the weapon we have (the game swaps in the detonator when
    // the throw is over); with no bombs left in hand, the pipebomb key gives
    // the detonator back.
    bool const timed  = Gv_GetVarByLabel("PIPEBOMB_CONTROL", PIPEBOMB_REMOTE, -1, playerNum) & PIPEBOMB_TIMER;
    bool const remote = p->curr_weapon == HANDREMOTE_WEAPON;
    if (!timed && !remote && !(holding && kb > 0) && p->ammo_amount[HANDBOMB_WEAPON] > 0)
        return false;
    int16_t const want = timed ? -1 : remote ? HANDREMOTE_WEAPON : HANDBOMB_WEAPON;

    if (bp->blastSafeNode < 0)
    {
        int32_t cost      = 0;
        bp->blastSafeNode = Path_PipebombSafeNode(playerNum, bp->blastBomb, &cost);
        if (bot_debug)
            OSD_Printf("BLAST p%d sector %d: pipebomb %d at %d %d (crack %d at %d %d), waiting at node %d (cost %d)\n", playerNum, bp->blastSect, bp->blastBomb,
                       sprite[bp->blastBomb].x, sprite[bp->blastBomb].y, bp->blastSprite, trg->x, trg->y, bp->blastSafeNode, cost);
        if (bp->blastSafeNode < 0)
            return false;
    }

    // At the place chosen (not just out of sight for a moment, falling off
    // a ledge on the way): set it off. Chosen while the bomb was still
    // rolling: if it stopped in sight of the place, choose again, a few times.
    auto const safe  = &g_nav.nodes[bp->blastSafeNode];
    bool const there = Path_Dist2D(safe->pos.x - p->pos.x, safe->pos.y - p->pos.y) < 64 && p->on_ground;
    if (there && Path_PipebombsSafe(playerNum))
    {
        if (bot_debug && !timed && (gameTick & 7) == 0)
            OSD_Printf("BLAST p%d sector %d: setting off pipebomb %d from %d %d %d sect %d, weapon %d\n", playerNum, bp->blastSect, bp->blastBomb, p->pos.x,
                       p->pos.y, p->pos.z, p->cursectnum, p->curr_weapon);
        Path_ClearMove(out);
        out->faceAngle   = -1;  // Keep facing as we are.
        out->wantWeapon  = want;
        out->detonate    = !timed;
        bp->progressTick = gameTick;
        return true;
    }
    if (there && sprite[bp->blastBomb].xvel == 0)
    {
        if (++bp->blastRepicks > 3)
            return false;
        bp->blastSafeNode = -1;
    }
    BotPath_MoveToInner(playerNum, &safe->pos, safe->sect, out);
    out->wantWeapon = want;
    out->aimSprite  = -1;
    return true;
}

// Next link goes through a sealed breakable wall: set out to blow it open.
// Also on a switch detour (E4L11's switch 514, buried in a crater).
static void Path_StartBlast(int playerNum)
{
    auto const bp = &botPaths[playerNum];
    if (!bp->valid || bp->cur >= bp->len || bp->blastSect >= 0)
        return;
    auto const wp = &bp->wp[bp->cur];
    if (!(wp->linkFlags & NLF_BREAK) || !BotNav_BreakShut(wp->linkSect))
        return;
    // Next link goes through a sealed breakable wall: shoot it open,
    // at whichever of its triggers is cheapest to get a shot at. The
    // first in index order may be out of reach: E1L3's wall 233 has
    // nine charges, three of them in the rooms behind it where bots
    // spawn. Search as the detour will plan: no sealed breakable walls
    // on the way.
    int32_t weapon = -1, trigger = -1, minDist = 0, cost = 0, spot = -1;
    bp->blastSect = wp->linkSect;
    if (Path_BreakTrigger(playerNum, wp->linkSect, NULL) >= 0 && BotPath_CostField(playerNum, BOTPATH_MAXEXPAND / 2))
    {
        // A safe distance first; then closer, taking some blast damage.
        for (int32_t close = 0; close < 2 && spot < 0; close++)
        {
            int32_t bestCost = INT32_MAX;
            Path_ForEachBreakTrigger(playerNum, wp->linkSect,
                                     [&](int32_t t, int32_t w)
                                     {
                                         int32_t const md = Path_BlastMinDist(t, w);
                                         int32_t       c  = 0;
                                         int32_t const s  = Path_BlastSpot(t, w, (close && w != HANDBOMB_WEAPON) ? 512 : md, &c);
                                         if (s >= 0 && c < bestCost)
                                             bestCost = c, spot = s, trigger = t, weapon = w, minDist = md, cost = c;
                                         return false;
                                     });
        }
    }
    bp->blastSect = -1;

    if (spot >= 0)
    {
        bp->blastSect    = wp->linkSect;
        bp->blastSprite  = (int16_t)trigger;
        bp->blastWeapon  = (int16_t)weapon;
        bp->blastNode    = spot;
        bp->blastMinDist = (Path_Dist2D(g_nav.nodes[spot].pos.x - sprite[trigger].x, g_nav.nodes[spot].pos.y - sprite[trigger].y) >= minDist) ? minDist : 512;
        // Time to get there (twice the plan, fights on the way) and
        // shoot; a pipebomb also has to be waited out from afar.
        bp->blastUntil       = gameTick + 2 * cost / NAV_COST_SCALE + (weapon == HANDBOMB_WEAPON ? 30 : 15) * REALGAMETICSPERSEC;
        bp->blastSafeNode    = -1;
        bp->blastBomb        = -1;
        bp->blastRepicks     = 0;
        bp->blastSettleUntil = -1;
        // On a switch detour (a switch buried in a crater): the detour
        // waits for the blast.
        if (bp->detourSwitch >= 0)
            bp->detourUntil = max(bp->detourUntil, bp->blastUntil + 15 * REALGAMETICSPERSEC);
        bp->valid = 0;
        if (bot_debug)
            OSD_Printf("BLAST p%d sector %d: shooting sprite %d (pic %d) with weapon %d from node %d\n", playerNum, wp->linkSect, trigger, sprite[trigger].picnum,
                       weapon, spot);
    }
    else
    {
        if (bot_debug)
            Path_DebugBlastNone(playerNum, wp->linkSect);
        Path_BlastGiveUp(bp, wp->linkSect);  // Nowhere to shoot from.
        bp->valid = 0;
    }
}

static void BotPath_MoveToChecked(int playerNum, vec3_t const *goal, int16_t goalSect, BotMove_t *out)
{
    auto       bp = &botPaths[playerNum];
    auto const p  = g_player[playerNum].ps;

    // Blowing open a breakable wall: get to a safe spot that sees the charge
    // (or crack), aim, shoot, then carry on once the wall goes.
    if (bp->blastSect >= 0 && g_nav.built)
    {
        auto const trg     = &sprite[bp->blastSprite];
        bool const lit     = trg->statnum != MAXSTATUS && trg->shade == -32;  // A charge counting down.
        bool const present = trg->statnum != MAXSTATUS;

        bool end    = !BotNav_BreakShut(bp->blastSect) || gameTick > bp->blastUntil || (!present && !lit);
        bool gaveUp = gameTick > bp->blastUntil || !present;

        // The charge or crack went off: its blast sets off the others it
        // reaches over the next few ticks. Stay out of their way a moment
        // (E4L11: a bot walking on to the switch was killed by the next crack).
        if (!present && gameTick <= bp->blastUntil)
        {
            if (bp->blastSettleUntil < 0)
                bp->blastSettleUntil = gameTick + REALGAMETICSPERSEC;
            if (gameTick < bp->blastSettleUntil)
            {
                Path_ClearMove(out);
                out->faceAngle   = -1;
                bp->progressTick = gameTick;
                return;
            }
        }
        if (!end && bp->blastWeapon == HANDBOMB_WEAPON)
        {
            if (Path_PipebombBlast(playerNum, out))
                return;
            end = gaveUp = true;
        }

        if (end)
        {
            if (gaveUp)
            {
                Path_BlastGiveUp(bp, bp->blastSect);  // Didn't work: leave it alone for a while.
            }
            if (bot_debug)
                OSD_Printf("BLAST p%d sector %d %s (timeout %d present %d lit %d, %d ticks left, at %d %d -> node %d at %d %d)\n", playerNum, bp->blastSect,
                           BotNav_BreakShut(bp->blastSect) ? "gave up" : "open", gameTick > bp->blastUntil, present, lit, bp->blastUntil - gameTick, p->pos.x,
                           p->pos.y, bp->blastNode, g_nav.nodes[bp->blastNode].pos.x, g_nav.nodes[bp->blastNode].pos.y);
            bp->blastSect = -1;
            bp->valid     = 0;
        }
        else
        {
            vec3_t const  aim   = { trg->x, trg->y, Path_SpriteCentreZ(bp->blastSprite) };
            int32_t const range = Path_Dist2D(aim.x - p->pos.x, aim.y - p->pos.y);
            auto const    stand = &g_nav.nodes[bp->blastNode];
            int32_t const d     = Path_Dist2D(stand->pos.x - p->pos.x, stand->pos.y - p->pos.y);

            // At the spot, or anywhere in range that sees it: shoot.
            if (d < 64
                || (range >= bp->blastMinDist && range <= Path_BlastMaxDist(bp->blastSprite, bp->blastWeapon)
                    && cansee(p->pos.x, p->pos.y, p->pos.z, p->cursectnum, aim.x, aim.y, aim.z, trg->sectnum)))
            {
                Path_ClearMove(out);
                out->faceAngle  = getangle(aim.x - p->pos.x, aim.y - p->pos.y);
                out->fire       = !lit;  // Lit: wait for it.
                out->aimSprite  = bp->blastSprite;
                out->aimZ       = aim.z;
                out->wantWeapon = bp->blastWeapon;
                bp->progressTick = gameTick;
                return;
            }

            BotPath_MoveToInner(playerNum, &stand->pos, stand->sect, out);
            out->wantWeapon = bp->blastWeapon;
            out->aimSprite  = -1;
            return;
        }
    }

    if (bp->detourSwitch >= 0 && g_nav.built && bp->detourSwitch < g_nav.numSwitches)
    {
        NavSwitch_t const *sw = &g_nav.switches[bp->detourSwitch];

        // The lock's switch of a remote door has done its part once the lock
        // is off (the door is still shut: its own switches open it). Pressed
        // again it would lock the door back.
        int16_t const ds = bp->detourSect;
        bool const    lockFreed
        = (unsigned)ds < (unsigned)numsectors && BotNav_RemoteLotag(ds) && BotNav_LockLotag(ds) && sw->lotag == BotNav_LockLotag(ds) && !(sector[ds].lotag & 16384);

        if (!Path_SectorLockedShut(bp->detourSect) || lockFreed || gameTick > bp->detourUntil)
        {
            if (gameTick > bp->detourUntil)
            {
                bp->goalsFailed++;
                Path_DetourGiveUp(playerNum, "time");
            }
            else
            {
                // Opened. If it shuts again before we get there (an auto-closing
                // door, someone toggling the switch back), go back to the switch
                // after a short pause, not after the 10 s give-up wait; opened
                // three times without getting through and we give up on it.
                if (bp->detourRepeatSect != bp->detourSect)
                    bp->detourRepeatSect = bp->detourSect, bp->detourRepeats = 0;
                bp->detourRepeats++;
                bp->detourUntil = gameTick - 8 * REALGAMETICSPERSEC;
                if (bot_debug)
                    OSD_Printf("DETOUR-OPEN p%d switch %d (%s) for sect %d: %s, repeat %d\n", playerNum, bp->detourSwitch, sw->shoot ? "shoot" : "use",
                               bp->detourSect, lockFreed ? "lock off" : "not shut", bp->detourRepeats);
            }
            bp->detourSwitch = -1;  // Unlocked (or gave up): back to the real goal.
            bp->valid        = 0;
        }
        else
        {
            // A combination: once this switch is in place (pressed, by us or
            // by someone else) and another is not, a second press would undo
            // it. On to the next one out of place, with time for the walk
            // (E4L3's lock 150: dip switches 231-234, lotag 334).
            if (sw->comboCount && !Path_ComboPressOk(sw))
            {
                int32_t const next = Path_PickUnlockSwitch(playerNum, bp->detourSect);
                if (next < 0 || next == bp->detourSwitch)
                {
                    Path_DetourGiveUp(playerNum, "combination");
                    BotPath_MoveToInner(playerNum, goal, goalSect, out);
                    return;
                }
                if (bot_debug)
                    OSD_Printf("COMBO p%d switch %d (lotag %d) is in place for sect %d: next switch %d\n", playerNum, bp->detourSwitch, sw->lotag,
                               bp->detourSect, next);
                bp->detourSwitch = next;
                bp->detourUntil  = max(bp->detourUntil, gameTick + 30 * REALGAMETICSPERSEC);
                bp->useCooldown  = 0;
                bp->valid        = 0;
                sw               = &g_nav.switches[next];
            }

            // Access switch without the card: get the card first.
            if (sw->keyBit && !(ud.got_access & sw->keyBit))
            {
                int32_t const card = BotNav_KeyCardSprite(sw->keyBit);
                if (card < 0)
                {
                    bp->detourSwitch = -1;
                    bp->detourUntil  = 0;
                    BotPath_MoveToInner(playerNum, goal, goalSect, out);
                    return;
                }
                BotPath_MoveToInner(playerNum, &sprite[card].xyz, sprite[card].sectnum, out);
                if ((out->failed && bp->noWay) || (bp->valid && bp->unreached))
                    Path_DetourGiveUp(playerNum, "no way to the card");
                return;
            }

            // A switch on a riser that is not in place (E2L1's tech switches
            // for the force fields, in a slot that light switch 17 opens):
            // press the riser's own switch first, then stand by this one
            // while the floor moves.
            if (sw->riser >= 0 && !BotNav_RiserUp(sw))
            {
                if (!bp->detourRiser)
                {
                    bp->detourRiser = 1;
                    bp->detourUntil = max(bp->detourUntil, gameTick + 45 * REALGAMETICSPERSEC);
                }
                if (BotNav_MoversMoving(sw->riser))
                {
                    auto const    wait = &g_nav.nodes[sw->standNode];
                    int32_t const wd   = Path_Dist2D(wait->pos.x - p->pos.x, wait->pos.y - p->pos.y);
                    if (wd < 96)
                    {
                        Path_ClearMove(out);
                        bp->progressTick   = gameTick;
                        bp->switchWaitLast = gameTick;
                    }
                    else
                        BotPath_MoveToInner(playerNum, &wait->pos, wait->sect, out);
                    return;
                }
                int32_t const pre = Path_RiserSwitch(sw);
                if (pre < 0)
                {
                    Path_DetourGiveUp(playerNum, "riser");
                    BotPath_MoveToInner(playerNum, goal, goalSect, out);
                    return;
                }
                if (bot_debug && (gameTick & 63) == 0)
                    OSD_Printf("RISER p%d switch %d (lotag %d) for sect %d is on riser %d: to switch %d (lotag %d) first\n", playerNum, bp->detourSwitch, sw->lotag,
                               bp->detourSect, sw->riser, pre, sw->riserLotag);
                sw = &g_nav.switches[pre];
            }
            else if (bp->detourRiser)
            {
                // In place: time for the walk back and the presses.
                bp->detourRiser = 0;
                bp->detourUntil = max(bp->detourUntil, gameTick + 30 * REALGAMETICSPERSEC);
            }

            auto const    stand = &g_nav.nodes[sw->standNode];
            int32_t const d     = Path_Dist2D(stand->pos.x - p->pos.x, stand->pos.y - p->pos.y);

            if (sw->touch && d < 256)
            {
                // Touchplate: step into its sector and stay on the floor there.
                int16_t const tsect = sprite[sw->spriteNum].sectnum;
                Path_ClearMove(out);
                out->faceAngle = -1;
                if (p->cursectnum != tsect)
                {
                    int32_t const td = max(Path_Dist2D(sw->pos.x - p->pos.x, sw->pos.y - p->pos.y), 1);
                    out->fvel        = ((sw->pos.x - p->pos.x) * BOTPATH_MAXINPUT) / td;
                    out->svel        = ((sw->pos.y - p->pos.y) * BOTPATH_MAXINPUT) / td;
                }
                bp->progressTick   = gameTick;
                bp->switchWaitLast = gameTick;
                return;
            }

            if (d < 96 && sw->shoot)
            {
                // Use cannot reach this one from anywhere (Nav_SwitchStandFar):
                // a bullet flips it. One shot a second until the door moves; an
                // enemy in sight comes first (dukebot aims and fires for the
                // path only with nobody in sight).
                int16_t const w = Path_FanWeapon(playerNum);
                Path_ClearMove(out);
                out->faceAngle  = getangle(sw->pos.x - p->pos.x, sw->pos.y - p->pos.y);
                out->aimSprite  = sw->spriteNum;
                out->aimZ       = Path_SpriteCentreZ(sw->spriteNum);
                out->wantWeapon = (w != KNEE_WEAPON) ? w : -1;
                out->fire       = (w != KNEE_WEAPON && bp->useCooldown <= 0 && Path_ClaimSwitchUse(playerNum, sw));
                if (p->curr_weapon == w && p->kickback_pic > 0)
                    bp->useCooldown = REALGAMETICSPERSEC;  // Fired: give the door a second to move.
                else if (bp->useCooldown > 0)
                    bp->useCooldown--;
                bp->progressTick   = gameTick;
                bp->switchWaitLast = gameTick;
                if (bot_debug && (gameTick & 15) == 0)
                    OSD_Printf("SHOOTSW p%d spr %d pic %d for locked sect %d: from %d %d %d sect %d (node %d, %d away), weapon %d/%d fire %d\n", playerNum,
                               sw->spriteNum, (int)sprite[sw->spriteNum].picnum, bp->detourSect, p->pos.x, p->pos.y, p->pos.z, p->cursectnum, sw->standNode, d,
                               p->curr_weapon, w, out->fire);
                return;
            }

            // Held up short of the stand node: it can lie in a wall's clip band
            // (pushmove leaves a node 160 to 164 off a wall) with the way in
            // along the band, across its end (E4L2's switch 7 for the force
            // field 254: a bot pushed at the band's corner 101 units from the
            // node for 27 s). Press from there.
            // Only in the stand node's own sector (no door in between to
            // shut again), and never for a switch that is shot.
            if (gameTick - bp->standStallSeen > 1 || klabs(p->pos.x - bp->standStallPos.x) > 16 || klabs(p->pos.y - bp->standStallPos.y) > 16)
                bp->standStallPos = p->pos.xy, bp->standStallTick = gameTick;
            bp->standStallSeen = gameTick;
            bool const heldUp  = d < 256 && p->on_ground && !sw->shoot && !sw->touch && p->cursectnum == stand->sect && gameTick - bp->standStallTick > 15;

            if (d < 96 || heldUp)
            {
                // At the switch: face it (even in a fight) and press Use
                // (fresh presses only). A switch low on the wall is under a
                // standing eye's probes: crouch, and press once the lowest
                // probe is down to it.
                // Aim from where the bot stands, not from its stand node: a
                // switch in a slot several sectors away (Nav_SwitchStandFar)
                // is a narrow target, and Use's probe must pass within its
                // half width of a sprite's middle.
                Path_ClearMove(out);
                bp->switchWaitLast   = gameTick;
                int32_t const swDist = Path_Dist2D(sw->pos.x - p->pos.x, sw->pos.y - p->pos.y);
                out->faceAngle       = (swDist >= 32) ? getangle(sw->pos.x - p->pos.x, sw->pos.y - p->pos.y) : sw->faceAngle;
                out->faceUse         = 1;
                int32_t pressAngle   = 96;
                if (sw->spriteNum >= 0 && !sw->touch && swDist >= 256)
                {
                    // try_facespr_intersect: within siz / sqrt(128) of the
                    // middle, siz = tile width * xrepeat. Half of that, as an
                    // angle (326 angle units to a radian).
                    int32_t const siz = tilesiz[sprite[sw->spriteNum].picnum].x * sprite[sw->spriteNum].xrepeat;
                    pressAngle        = clamp((siz * 326 / 11 / 2) / swDist, 4, 96);
                }
                else if (sw->wallNum >= 0 && swDist >= 256)
                {
                    // A wall: anywhere along it, so within half its length.
                    auto const    w = &wall[sw->wallNum], w2 = &wall[w->point2];
                    int32_t const half = Path_Dist2D(w2->x - w->x, w2->y - w->y) >> 1;
                    pressAngle         = clamp((half * 326 / 2) / swDist, 4, 96);
                }
                // From the floor the bot stands on, a sprite's top included:
                // E3L6's stand node for dip switch 172 is on a can 37 units
                // over the floor, and judged from the sector's floor the switch
                // was in reach standing, so the bot pressed upright over it.
                bool eyeLow = true;
                if (sw->spriteNum >= 0 && !sw->touch && Path_SwitchUseReach(sw, actor[p->i].floorz) == 2)
                {
                    int32_t top, bottom;
                    Path_SpriteSpanZ(sw->spriteNum, &top, &bottom);
                    out->bits |= BIT(SK_CROUCH);
                    eyeLow = p->pos.z + (16 << 8) >= top;
                }
                if (sw->swim && sw->spriteNum >= 0)
                {
                    // Swim to the switch's height: under water Use takes
                    // the sprite a level hitscan from a unit over the eye
                    // meets (A_CheckHitSprite).
                    int32_t top, bottom;
                    Path_SpriteSpanZ(sw->spriteNum, &top, &bottom);
                    int32_t const mid = (top + bottom) >> 1;
                    if (p->pos.z > mid + (2 << 8))
                        out->bits |= BIT(SK_JUMP);
                    else if (p->pos.z < mid - (2 << 8))
                        out->bits |= BIT(SK_CROUCH);
                    eyeLow = p->pos.z > top + (3 << 8) && p->pos.z < bottom - (1 << 8);
                }
                int32_t const delta = G_GetAngleDelta(fix16_to_int(p->q16ang), out->faceAngle);
                if (klabs(delta) < pressAngle && bp->useCooldown <= 0 && eyeLow && Path_ClaimSwitchUse(playerNum, sw))
                {
                    out->bits |= BIT(SK_OPEN);
                    bp->useCooldown = 20;
                    if (bot_debug >= 2)
                    {
                        // What Use will find from here (P_CheckSectors' probes).
                        char    buf[512];  // Worst case about 320; the clamps keep a cut line safe.
                        int32_t len = Bsnprintf(
                        buf, sizeof(buf), "USEPROBE p%d pos %d %d %d sect %d ang %d -> switch %d (wall %d sprite %d, lotag %d) for %d:", playerNum, p->pos.x,
                        p->pos.y, p->pos.z, p->cursectnum, fix16_to_int(p->q16ang), bp->detourSwitch, sw->wallNum, sw->spriteNum, sw->lotag, bp->detourSect);
                        for (int32_t k = 0; k < 3; k++)
                        {
                            int16_t ns, nw, nsp;
                            int32_t nd;
                            neartag(p->pos.x, p->pos.y, p->pos.z + ((8 * k) << 8), sprite[p->i].sectnum, fix16_to_int(p->q16ang), &ns, &nw, &nsp, &nd, 1280, 1,
                                    NULL);
                            len = min<int32_t>(len, sizeof(buf) - 1);
                            len += Bsnprintf(buf + len, sizeof(buf) - len, " [sect %d wall %d sprite %d]", ns, nw, nsp);
                        }
                        len = min<int32_t>(len, sizeof(buf) - 1);
                        int16_t const ds = bp->detourSect;
                        len += Bsnprintf(buf + len, sizeof(buf) - len, " pic %d motion %d door f %d c %d", sw->spriteNum >= 0 ? sprite[sw->spriteNum].picnum : -1,
                                         check_activator_motion(sw->lotag), (int)sector[ds].floorz, (int)sector[ds].ceilingz);
                        OSD_Printf("%s\n", buf);
                    }
                }
                if (bp->useCooldown > 0)
                    bp->useCooldown--;
                bp->progressTick = gameTick;
                return;
            }

            BotPath_MoveToInner(playerNum, &stand->pos, stand->sect, out);
            Path_StartBlast(playerNum);
            // The cost check took a switch it could not rule out within its
            // node budget, and the full search finds no way there (E4L1: switch
            // 33 for sector 115 stands behind locked sectors 93 and 97). Open
            // the first lock on the way if a switch for it is in reach (E2L2:
            // switch 290 for doors 99 and 100 is in room 241, behind mover
            // doors 83-87); else give up now, not after failing every plan for
            // the detour's 30 seconds. A search that reached all it could and
            // stopped short of the switch is no way either: it plans to the
            // closest node, and the bot would wait there (E2L6: by door 312,
            // the other side of which switch 3 stands). A detour that was
            // itself such a rescue gives up: no chains of them.
            if (((out->failed && bp->noWay) || (bp->valid && bp->unreached)) && (bp->detourRescue || !Path_DetourToInnerLock(playerNum, bp->detourSect)))
                Path_DetourGiveUp(playerNum, "no way");
            return;
        }
    }

    BotPath_MoveToInner(playerNum, goal, goalSect, out);

    // Next link locked? Start a switch detour.
    if (bp->valid && bp->cur < bp->len && bp->detourSwitch < 0)
    {
        auto const wp       = &bp->wp[bp->cur];
        int16_t    lockSect = -1;
        // Not the one it stands in: it walks off from where it is (as A* plans).
        if ((wp->linkFlags & NLF_LOCKED) && Path_SectorLockedShut(wp->linkSect) && wp->linkSect != p->cursectnum)
            lockSect = wp->linkSect;
        else if (bp->cur >= 1)
        {
            // A turned-out bridge (or a gate at rest) stands across it: turn
            // it at its switch first.
            int32_t const link   = Path_FindLink(bp->wp[bp->cur - 1].node, wp->node);
            int16_t const bridge = BotNav_LinkSwing(link), door2 = Path_Door2Shut(link);
            if (bridge >= 0 && Path_BridgeSwitchable(bridge))
                lockSect = bridge;
            // The door after the one it goes through stands too close to pass.
            else if (door2 >= 0 && door2 != p->cursectnum)
                lockSect = door2;
        }
        if (lockSect >= 0)
        {
            if (bp->detourRepeatSect == lockSect && bp->detourRepeats >= 3)
            {
                Path_GiveUpOn(bp, lockSect, 60 * REALGAMETICSPERSEC);
                bp->detourRepeats = 0;
            }
            bool const gaveUp = Path_GaveUpOn(bp, lockSect);
            if (gaveUp)
                bp->valid = 0;  // Plan around it (A* skips it while it is shut).
            int32_t const sw = (!gaveUp && bp->detourUntil < gameTick - 10 * REALGAMETICSPERSEC) ? Path_PickUnlockSwitch(playerNum, lockSect) : -1;
            if (!Path_HasLiveSwitch(lockSect))
                bp->valid = 0;  // Nothing opens it any more: plan around it.
            else if (sw == -2)
            {
                // Its switches are all behind other shut locks: open the first
                // of those on the way, if a switch for it is in reach; else
                // plan around it for a while instead of setting out on a
                // detour that fails.
                if (!Path_DetourToInnerLock(playerNum, lockSect))
                {
                    if (Path_GiveUpOn(bp, lockSect, 15 * REALGAMETICSPERSEC))
                        bp->detourUntil = max(bp->detourUntil, gameTick);
                    bp->valid = 0;
                    if (bot_debug)
                        OSD_Printf("bot %d: sector %d is locked and no switch for it can be reached\n", playerNum, lockSect);
                }
            }
            else if (sw >= 0)
            {
                bp->detourSwitch = sw;
                bp->detourSect   = lockSect;
                bp->detourUntil  = gameTick + 30 * REALGAMETICSPERSEC;
                bp->valid        = 0;
                bp->detourRescue = 0;
                bp->detourRiser  = 0;
                if (bot_debug)
                    OSD_Printf("bot %d: sector %d is locked, going to switch %d (lotag %d, key %d)\n", playerNum, lockSect, sw, g_nav.switches[sw].lotag,
                               g_nav.switches[sw].keyBit);
            }
        }
        else
            Path_StartBlast(playerNum);
    }
}

// For the debug log: a lock this bot is planning around, or -1.
int BotPath_DebugGaveUp(int playerNum)
{
    auto const bp = &botPaths[playerNum];
    for (int32_t i = 0; i < ARRAY_SSIZE(bp->giveUpSect); i++)
        if (gameTick < bp->giveUpUntil[i])
            return bp->giveUpSect[i];
    return -1;
}

// Is some bot on a detour to open lock SECT?
bool BotPath_LockBeingOpened(int16_t sect)
{
    for (int32_t ALL_PLAYERS(other))
        if (botPaths[other].detourSwitch >= 0 && botPaths[other].detourSect == sect)
            return true;
    return false;
}

// Set out for a switch of lock SECT from wherever the bot is, not from the
// lock's doorstep (the brain's call: someone is shut in behind it). One bot
// at a time. False: someone is on it, no switch is in reach, or this bot gave
// up on it a moment ago.
bool BotPath_OpenLock(int playerNum, int16_t sect)
{
    auto const bp = &botPaths[playerNum];
    if (!g_nav.built || bp->detourSwitch >= 0 || bp->blastSect >= 0 || Path_GaveUpOn(bp, sect) || !Path_SectorLockedShut(sect) || !Path_HasLiveSwitch(sect))
        return false;
    if (BotPath_LockBeingOpened(sect))
        return false;
    int32_t const sw = Path_PickUnlockSwitch(playerNum, sect);
    if (sw == -2)
        return Path_DetourToInnerLock(playerNum, sect);
    if (sw < 0)
        return false;
    bp->detourSwitch = sw;
    bp->detourSect   = sect;
    bp->detourUntil  = gameTick + 60 * REALGAMETICSPERSEC;
    bp->valid        = 0;
    bp->detourRescue = 0;
    bp->detourRiser  = 0;
    if (bot_debug)
        OSD_Printf("bot %d: off to open sector %d at switch %d (lotag %d)\n", playerNum, sect, sw, g_nav.switches[sw].lotag);
    return true;
}

static void BotPath_MoveToInner(int playerNum, vec3_t const *goal, int16_t goalSect, BotMove_t *out)
{
    auto       bp = &botPaths[playerNum];
    auto const p  = g_player[playerNum].ps;

    Path_ClearMove(out);
    out->faceAngle = -1;

    if (!g_nav.built || p->cursectnum < 0)
    {
        out->failed = 1;
        return;
    }

    // Reached the goal itself?
    int32_t const goalDist = Path_Dist2D(goal->x - p->pos.x, goal->y - p->pos.y);
    // (The sector floor's height counts only for a player standing about on
    // it: truefz is the sector's floor also under a walkway of sprites, and
    // on_ground stays set under water. A bot 900 units over a gun in E2L4's
    // reactor pit, or swimming 200 over one on a pool's floor, had "arrived".)
    int32_t const feetZ   = Path_FeetZ(p);
    bool const    onFloor = p->on_ground && sector[p->cursectnum].lotag != ST_2_UNDERWATER && klabs(feetZ - p->truefz) < (40 << 8);
    if (goalDist < 64 && (klabs(goal->z - feetZ) < (32 << 8) || (onFloor && klabs(goal->z - p->truefz) < (32 << 8))))
    {
        out->arrived = 1;
        if (bp->valid)
            bp->goalsReached++, Path_TripDone(bp);
        bp->valid = 0;
        return;
    }

    // Someone opened a swing door since we planned, and its panel now stands
    // across one of our next links: plan around it.
    if (g_nav.linkSwing && bp->valid)
        for (int32_t k = max(bp->cur, 1); k < min(bp->cur + 2, bp->len); k++)
        {
            int16_t const panel = BotNav_LinkSwing(Path_FindLink(bp->wp[k - 1].node, bp->wp[k].node));
            // Not when leaving the panel's own sector from inside it (A* lets
            // a bot standing there walk off, Path_LinkUsable).
            // As A* lets it (Path_LinkUsable): the first link, from a
            // node in the panel's sector or by a bot standing in it. (With
            // "and" here, a bot in the inner sector of a two-sector door
            // whose start node was in the outer one got a plan and lost it
            // every tick, with no stuck event: E3L7 62/63, 250 seconds.)
            bool const leaving = k == 1 && (p->cursectnum == panel || g_nav.nodes[bp->wp[0].node].sect == panel || Path_NodeBoxedIn(bp->wp[0].node));
            if (panel >= 0 && BotNav_SwingInWay(panel) && !Path_BridgeSwitchable(panel) && !leaving)
            {
                bp->valid = 0;
                break;
            }
        }

    // Shrunk, or grown back, since we planned: the plan is for the other size.
    bool const shrunk = sprite[p->i].yrepeat < 32;
    if (bp->valid && bp->planShrunk != (uint8_t)shrunk)
        bp->valid = 0;

    // Replan when there is no path, the goal moved, or the path is stale.
    int32_t const goalMoved = Path_Dist2D(goal->x - bp->goalPos.x, goal->y - bp->goalPos.y);
    bool const    needPlan  = !bp->valid || bp->cur >= bp->len || (goalMoved > 512 && gameTick - bp->planTick > 8) || (goalMoved > 64 && gameTick - bp->planTick > BOTPATH_REPLAN_TICKS)
                          || (bp->partial && gameTick - bp->planTick > BOTPATH_REPLAN_TICKS)
                          || (bp->onFrame && gameTick - bp->planTick > REALGAMETICSPERSEC);

    if (needPlan)
    {
        // Don't hammer A* every tick for a goal we just failed to reach.
        int32_t const goalNode = BotNav_NearestNode(goal, goalSect, 1024);
        if (goalNode < 0 || (goalNode == bp->failGoalNode && gameTick < bp->failUntil))
        {
            out->failed = 1;
            return;
        }

        if (!BotPath_Plan(playerNum, goal, goalSect))
        {
            bp->failGoalNode = goalNode;
            bp->failUntil    = gameTick + 2 * REALGAMETICSPERSEC;
            bp->goalsFailed++;
            out->failed = 1;
            return;
        }
    }

    // Final waypoint: steer at the goal itself.
    vec3_t               target;
    BotWaypoint_t const *wp = &bp->wp[bp->cur];
    {
        auto const n = &g_nav.nodes[wp->node];
        target       = n->pos;
    }

    int32_t       dist   = Path_Dist2D(target.x - p->pos.x, target.y - p->pos.y);
    int32_t const floorZ = Path_FeetZ(p);

    // A ground teleporter fires the moment we step on its pad, short of the
    // pad's node and often short of the waypoint before it too. Landed by the
    // far end of the next teleport link in the path: we took it. Otherwise
    // the bot steered back at the waypoints before the pad from wherever it
    // landed (E4L10: across the landing room into a closet).
    bool advanced = false;
    for (int32_t k = bp->cur + 1; k < bp->len && k <= bp->cur + 4; k++)
    {
        if (bp->wp[k].linkType != NL_TELEPORT)
            continue;
        auto const    ln       = &g_nav.nodes[bp->wp[k].node];
        int32_t const landDist = Path_Dist2D(ln->pos.x - p->pos.x, ln->pos.y - p->pos.y);
        if (p->cursectnum == ln->sect && landDist < 1024 && landDist < dist)
        {
            if (bp->cur > 0)
                Path_LinkSucceeded(bp->wp[bp->cur - 1].node, bp->wp[bp->cur].node);
            bp->cur  = k;
            advanced = true;
            wp       = &bp->wp[bp->cur];
            target   = ln->pos;
            dist     = landDist;
        }
        break;
    }

    // Under water the height to an underwater waypoint counts as distance
    // too: after a dive a bot sinks 200 to 480 units to the pool's floor node
    // at 6 units a tick, on the spot (E1L4 74 and 525: the stuck check fired
    // half way down, and its hop took the bot up again).
    bool const underwater = p->cursectnum >= 0 && sector[p->cursectnum].lotag == ST_2_UNDERWATER;
    auto const swimGap    = [&](void) -> int32_t
    {
        auto const n = &g_nav.nodes[bp->wp[bp->cur].node];
        return (underwater && (n->flags & NNF_UNDERWATER)) ? klabs(p->pos.z - (n->pos.z - (24 << 8))) >> 8 : 0;
    };

    // A drop off a floor of sprites (a platform, a grate bridge) is taken by
    // falling: the box rests on the sprite's edge until it is clear of it,
    // and the sector floor under the centre says nothing up there. Near the
    // drop's node with a floor still under us well over it, the place to
    // walk to is 256 units on past the node the way the link goes, and that
    // until nearly down: a node at the platform's foot is within the box's
    // reach of its edge, and a faller that steers back at it is caught by
    // the edge again (E4L9 343: off platform 347's east edge and back onto
    // it, time after time). Off a ledge of sectors the centre over the lower
    // floor counts as there (Path_AtNodeHeight) and nothing changes.
    auto const dropPast = [&](int32_t k, vec2_t *at) -> bool
    {
        if (k <= 0 || bp->wp[k].linkType != NL_DROP)
            return false;
        auto const    fn  = &g_nav.nodes[bp->wp[k - 1].node];
        auto const    tn  = &g_nav.nodes[bp->wp[k].node];
        int32_t const len = Path_Dist2D(tn->pos.x - fn->pos.x, tn->pos.y - fn->pos.y);
        if ((tn->flags & NNF_UNDERWATER) || tn->pos.z - floorZ <= (24 << 8) || len <= 0)
            return false;
        if (getflorzofslope(fn->sect, fn->pos.x, fn->pos.y) - fn->pos.z <= (4 << 8))
            return false;
        at->x = tn->pos.x + ((tn->pos.x - fn->pos.x) * 256) / len;
        at->y = tn->pos.y + ((tn->pos.y - fn->pos.y) * 256) / len;
        return true;
    };

    // Advance through waypoints we have reached.
    for (;;)
    {
        bool const    precise = (bp->cur + 1 < bp->len) && !Path_IsPlainWalk(&bp->wp[bp->cur + 1]);
        int32_t const radius  = precise ? 48 : 112;
        auto const    n       = &g_nav.nodes[bp->wp[bp->cur].node];
        // Over an underwater node with a swim next: on from this height, as
        // a player swims down on the way instead of sinking first.
        bool const swimOn = underwater && p->cursectnum == n->sect && (n->flags & NNF_UNDERWATER) && bp->cur + 1 < bp->len && bp->wp[bp->cur + 1].linkType == NL_SWIM
                            && p->pos.z < n->pos.z;

        // Up a jump, only on the ledge: a node on a ledge under 28 units is
        // "at our height" from the floor below it too, and a bot that came
        // within reach under it went on to the next waypoint without the
        // jump, pushing at the ledge (E4L1 152 -> 118, 20 units).
        int32_t heightTol = 28 << 8;
        if (bp->cur > 0 && bp->wp[bp->cur].linkType == NL_JUMP)
        {
            int32_t const rise = g_nav.nodes[bp->wp[bp->cur - 1].node].pos.z - n->pos.z;
            if (rise > (8 << 8))
                heightTol = min(heightTol, rise - (4 << 8));
        }

        // A drop we walked on past (dropPast) with a floor still under us
        // at the far end: there is no falling here, so on with the plan.
        vec2_t     past;
        bool const walkedOn = p->on_ground && dropPast(bp->cur, &past) && Path_Dist2D(past.x - p->pos.x, past.y - p->pos.y) < 48;
        if (!walkedOn && !(dist < radius && (swimOn || Path_AtNodeHeight(p, n, heightTol))))
            break;

        // A flight is over with ground under us at the ledge's height: level
        // with the ledge and near it is still over the pit (E4L5 123: the bot
        // shut the jetpack off there, fell, and flew up again, time after time).
        if (bp->wp[bp->cur].linkType == NL_JETPACK && !(n->flags & NNF_UNDERWATER) && klabs((int32_t)actor[p->i].floorz - n->pos.z) > (16 << 8))
            break;

        if (bp->cur + 1 >= bp->len)
        {
            // Last node reached; head straight for the goal point.
            if (bp->cur > 0 && !bp->finalCredited)
            {
                Path_LinkSucceeded(bp->wp[bp->cur - 1].node, bp->wp[bp->cur].node);
                bp->finalCredited = 1;
            }
            break;
        }

        if (bot_debug && bp->wp[bp->cur].linkType == NL_JETPACK)
            OSD_Printf("JETPACK p%d landed at node %d\n", playerNum, bp->wp[bp->cur].node);

        // The link that got us here worked (the one ahead has not been tried
        // yet: crediting it would cancel its failure count on every attempt).
        if (bp->cur > 0)
        {
            Path_LinkSucceeded(bp->wp[bp->cur - 1].node, bp->wp[bp->cur].node);
            if ((bp->wp[bp->cur].linkFlags & NLF_LOCKED) && bp->wp[bp->cur].linkSect == bp->detourRepeatSect)
                bp->detourRepeats = 0;
        }
        bp->cur++;
        advanced = true;
        wp       = &bp->wp[bp->cur];
        target   = g_nav.nodes[wp->node].pos;
        dist     = Path_Dist2D(target.x - p->pos.x, target.y - p->pos.y);
    }

    // On a jump, drop or crawl, look every other tick: the far side of one is
    // a few ticks' run away.
    if (advanced || (gameTick & 7) == (playerNum & 7)
        || (p->on_ground && ((gameTick ^ playerNum) & 1) == 0 && !Path_IsPlainWalk(&bp->wp[bp->cur])
            && (Path_IsPassable(&bp->wp[bp->cur]) || (dist < 512 && Path_IsOpenDoorWalk(p, &bp->wp[bp->cur])))))
    {
        // A skip moves the waypoint (usually further away): the best distance
        // so far was measured to the old one, so the next distance is only a
        // baseline. The stall timer keeps running, so a skip onto a leg the
        // bot can't follow is still caught. Without this, a bot running at
        // full speed down a long straight path tripped STUCK (about a quarter
        // of all STUCK events) and charged links it never tried.
        if (Path_SkipAhead(playerNum, bp) && !advanced)
        {
            bp->progressDist = INT32_MAX;
            bp->progressSoft = 1;
        }
        wp     = &bp->wp[bp->cur];
        target = g_nav.nodes[wp->node].pos;
        dist   = Path_Dist2D(target.x - p->pos.x, target.y - p->pos.y);
    }

    if (advanced)
    {
        bp->progressDist = dist + swimGap();
        bp->progressTick = gameTick;
        bp->progressSoft = 0;
    }

    bool const lastWaypoint = (bp->cur + 1 >= bp->len);
    if (lastWaypoint && !bp->partial)
    {
        target = *goal;
        dist   = goalDist;
    }

    // Warp links (dive, surface, teleport): until the warp fires, the place
    // to be is the link's start node, in the warp sector. The far-side node
    // can be thousands of units away: steering at it took a bot in the pool
    // sector next to the warp sector up against the wrong ceiling (E4L7),
    // where it never surfaced. Rising or sinking towards the warp line counts
    // as progress: surfacing from a pool floor takes longer than the stuck
    // timer allows.
    int32_t steerNode = wp->node, warpGap = swimGap();
    // The last stretch to a thing that lies deeper than the node beside it (a
    // gun on the floor of a pool whose nodes swim higher): sinking to it is
    // progress too. Without this a bot 2D-near counted as "as close as we can
    // get" after half a second and left, 100 to 900 units over the thing
    // (E2L9's devastator 94, E4L7's air tank 8, E2L4's pit).
    if (underwater && lastWaypoint && !bp->partial && (unsigned)goalSect < (unsigned)numsectors && sector[goalSect].lotag == ST_2_UNDERWATER)
    {
        warpGap = klabs(p->pos.z - (goal->z - (24 << 8))) >> 8;
        if (advanced)
            bp->progressDist = dist + warpGap;
    }
    if (bp->cur > 0 && (wp->linkType == NL_DIVE || wp->linkType == NL_SURFACE || wp->linkType == NL_TELEPORT))
    {
        int32_t const from     = bp->wp[bp->cur - 1].node;
        auto const    fn       = &g_nav.nodes[from];
        auto const    tn       = &g_nav.nodes[wp->node];
        int32_t const fromDist = Path_Dist2D(fn->pos.x - p->pos.x, fn->pos.y - p->pos.y);
        // A warp to fall into from a node outside its sector: the far
        // node's spot is no place to steer for on this side. It can lie
        // within the box's reach of the rim, where the rim's floor holds a
        // player up (E3L11's pit 62: 160 units in from two of its walls;
        // bots stood "on" the pit around that spot until the stuck check).
        bool const fallIn = wp->linkType == NL_TELEPORT && (unsigned)wp->linkSect < (unsigned)numsectors && fn->sect != wp->linkSect
                            && (p->cursectnum == wp->linkSect || p->cursectnum == fn->sect);
        bool const nearerFrom = fromDist < Path_Dist2D(tn->pos.x - p->pos.x, tn->pos.y - p->pos.y);
        if (p->cursectnum != tn->sect && (nearerFrom || (fallIn && Path_NearestNodeIn(wp->linkSect, fn->pos.x, fn->pos.y) >= 0)))
        {
            steerNode = from;
            target    = fn->pos;
            dist      = fromDist;
            warpGap   = 0;
            // A warp that fires as we fall into its sector (E1L1's roof vent):
            // the start node is at the edge, so from there walk on into it.
            // The same when we are in the warp sector well above the start
            // node: held up at the rim by the floor beside it, or by a fan
            // (E4L11 206: a shaft ringed by a ledge, its floor nodes under
            // the warp and a fan over it).
            bool const heldUp = fn->sect == wp->linkSect && p->cursectnum == wp->linkSect && Path_FeetZ(p) < fn->pos.z - (16 << 8);
            // Once on the way into the warp, stay on it: a bot that left the
            // start node slowly (out of a fight) is past 128 units from it
            // long before it is nearer the far node, was sent back to the
            // node, then on again, and twitched at the pit's rim for seconds
            // (E3L11's pit 62 in the yard 167, 925 units from node to warp).
            bool const onWay = bp->warpCur == bp->cur && bp->warpTick == bp->planTick && fromDist < 640;
            if (wp->linkType == NL_TELEPORT && (unsigned)wp->linkSect < (unsigned)numsectors
                && ((fn->sect != wp->linkSect && (fromDist < 128 || p->cursectnum == wp->linkSect || onWay || !nearerFrom)) || heldUp))
            {
                int32_t const in = Path_NearestNodeIn(wp->linkSect, fn->pos.x, fn->pos.y);
                if (in >= 0)
                {
                    bp->warpCur = bp->cur, bp->warpTick = bp->planTick;
                    steerNode = in;
                    target    = g_nav.nodes[in].pos;
                    // Head for the warp itself: the node nearest the edge can
                    // be within reach of the edge's floor, which holds a
                    // player up at the lip (E1L1 269: bots stood there,
                    // starting to fall and caught again, for minutes).
                    for (int32_t i = headspritesect[wp->linkSect]; i >= 0; i = nextspritesect[i])
                        if (sprite[i].picnum == SECTOREFFECTOR && sprite[i].lotag == SE_7_TELEPORT)
                        {
                            target.x = sprite[i].x, target.y = sprite[i].y;
                            break;
                        }
                    dist = Path_Dist2D(target.x - p->pos.x, target.y - p->pos.y);
                }
            }
            if ((unsigned)wp->linkSect < (unsigned)numsectors)
            {
                if (wp->linkType == NL_SURFACE)
                    warpGap = max(p->pos.z - sector[wp->linkSect].ceilingz, 0) >> 8;
                else if (wp->linkType == NL_DIVE)
                    warpGap = max(sector[wp->linkSect].floorz - floorZ, 0) >> 8;
            }
        }
    }

    // A drop is taken by falling: see dropPast.
    {
        vec2_t past;
        if (dist < 384 && steerNode == wp->node && dropPast(bp->cur, &past))
        {
            target.x = past.x;
            target.y = past.y;
            dist     = Path_Dist2D(target.x - p->pos.x, target.y - p->pos.y);
        }
    }

    out->waypointDist = dist;

    // Progress / stuck detection.
    if (dist + warpGap + 16 < bp->progressDist)
    {
        if (!bp->progressSoft)
            bp->progressTick = gameTick;
        bp->progressSoft = 0;
        bp->progressDist = dist + warpGap;
    }
    else if (lastWaypoint && gameTick - bp->progressTick > REALGAMETICSPERSEC / 2
             && (Path_Dist2D(g_nav.nodes[wp->node].pos.x - p->pos.x, g_nav.nodes[wp->node].pos.y - p->pos.y) < 96
                 || (!bp->partial && goalDist < PLAYER_WALLDIST + 32)))
    {
        // At the closest node but the goal point itself is out of reach
        // (item on a crate, behind a fence...): as close as we can get. An
        // item lying nearer a wall than a player can stand (E2L5's shotgun,
        // 128 from one) stops us up to a wall distance short of it, which can
        // be well away from its node.
        out->arrived = 1;
        bp->goalsReached++, Path_TripDone(bp);
        bp->valid = 0;
        return;
    }
    else if (gameTick - bp->progressTick > 12 && gameTick - bp->progressTick <= BOTPATH_STUCK_TICKS && gameTick - bp->repathTick > 15 && p->on_ground
             && Path_IsPlainWalk(wp) && !lastWaypoint && sector[p->cursectnum].lotag != ST_2_UNDERWATER)
    {
        // Stalled for a moment: if we can't walk straight to the waypoint
        // from here (knocked off the path, slid past a corner), replan now
        // from a node we can reach instead of pushing for 1.5 s.
        bp->repathTick = gameTick;
        int32_t maxDrop;
        bool    byPlayer = false;
        if (!BotNav_CanWalkTo(&p->pos, p->cursectnum, wp->node, &maxDrop, &byPlayer, Path_FeetZ(p)) && !byPlayer)
        {
            // This bot avoids that link for a while; the shared failure
            // memory only learns from real stuck events...
            if (bp->cur > 0)
                Path_MarkBad(bp, bp->wp[bp->cur - 1].node, bp->wp[bp->cur].node);
            bp->repaths++;

            // ...or from repaths that keep failing without getting any
            // closer to the goal (circling a wall the graph thinks is open).
            int32_t const goalDist = Path_Dist2D(bp->goalPos.x - p->pos.x, bp->goalPos.y - p->pos.y);
            if (goalDist + 256 < bp->repathBestDist)
                bp->repathBestDist = goalDist, bp->repathStreak = 0;
            else if (++bp->repathStreak >= 3)
            {
                bp->stuckEvents++;
                if (bp->cur > 0)
                    Path_LinkFailed(bp->wp[bp->cur - 1].node, bp->wp[bp->cur].node);
                bp->repathStreak   = 0;
                bp->repathBestDist = goalDist;
                if (bot_debug)
                    OSD_Printf("STUCK-LOOP p%d pos %d %d %d sect %d -> node %d sect %d\n", playerNum, p->pos.x, p->pos.y, p->pos.z, p->cursectnum, wp->node,
                               g_nav.nodes[wp->node].sect);
            }
            bp->valid         = 0;
            bp->repathPending = 1;
            bp->startNode     = -1;
            if (bot_debug)
                OSD_Printf("REPATH p%d pos %d %d %d sect %d -> wp %d/%d node %d sect %d\n", playerNum, p->pos.x, p->pos.y, p->pos.z, p->cursectnum, bp->cur,
                           bp->len, wp->node, g_nav.nodes[wp->node].sect);
        }
    }
    else if (gameTick - bp->progressTick > BOTPATH_STUCK_TICKS)
    {
        bp->stuckEvents++;
        if (bot_debug)
        {
            auto const n = &g_nav.nodes[wp->node];
            OSD_Printf("STUCK p%d pos %d %d %d sect %d -> wp %d/%d node %d (%d %d %d sect %d) type %d flags %d lsect %d dist %d\n", playerNum, p->pos.x, p->pos.y,
                       p->pos.z, p->cursectnum, bp->cur, bp->len, wp->node, n->pos.x, n->pos.y, n->pos.z, n->sect, wp->linkType, wp->linkFlags, wp->linkSect, dist);
            {
                vec2_t const  old   = bp->posRing[((gameTick >> 3) + 3) & 7];  // About 40 ticks ago.
                int32_t const moved = Path_Dist2D(p->pos.x - old.x, p->pos.y - old.y);
                int32_t       nearDist = INT32_MAX, nearP = -1;
                for (int32_t ALL_PLAYERS(j))
                    if (j != playerNum && g_player[j].ps->i >= 0 && sprite[g_player[j].ps->i].extra > 0)
                    {
                        int32_t const d = Path_Dist2D(g_player[j].ps->pos.x - p->pos.x, g_player[j].ps->pos.y - p->pos.y);
                        if (d < nearDist)
                            nearDist = d, nearP = j;
                    }
                auto const s = &sector[max<int16_t>(p->cursectnum, 0)];
                OSD_Printf("STUCKX p%d moved %d gap %d gapago %d near %d(p%d) ctx %d pin %d %d vel %d %d gnd %d slo %d shi %d dz %d lastwp %d partial %d plannedago %d\n",
                           playerNum, moved, bp->lastGap, gameTick - bp->lastGapTick, nearDist, nearP, bp->dbgPrevCtx | bp->dbgCtx, bp->dbgPrevFvel, bp->dbgPrevSvel,
                           p->vel.x >> 8, p->vel.y >> 8, p->on_ground, s->lotag, s->hitag, (n->pos.z - floorZ) >> 8, lastWaypoint, bp->partial,
                           gameTick - bp->planTick);
                OSD_Printf("STUCKN p%d nsect %d floorz %d ceilz %d nodez %d\n", playerNum, n->sect, sector[n->sect].floorz, sector[n->sect].ceilingz, n->pos.z);
                if (wp->linkType == NL_JUMP)
                {
                    // A jump: where it was proven from, and the room to jump
                    // in here (the game wants over 56 units floor to ceiling).
                    auto const from = &g_nav.nodes[bp->wp[max(bp->cur - 1, 0)].node];
                    int32_t    cz, ch, fz, fh;
                    getzrange(&p->pos, p->cursectnum, &cz, &ch, &fz, &fh, PLAYER_WALLDIST - 1, CLIPMASK0);
                    OSD_Printf("STUCKJ p%d from %d dist %d dz %d todz %d room %d jc %d hold %d tocrouch %d\n", playerNum, bp->wp[max(bp->cur - 1, 0)].node,
                               Path_Dist2D(from->pos.x - p->pos.x, from->pos.y - p->pos.y), (from->pos.z - floorZ) >> 8, (n->pos.z - from->pos.z) >> 8,
                               (fz - cz) >> 8, p->jumping_counter, bp->jumpHold, (n->flags & NNF_CROUCH) != 0);
                }
                {
                    // Would a player-sized move get there? Replay one clipmove.
                    vec3_t  cpos  = p->pos;
                    int16_t csect = p->cursectnum;
                    int32_t const r = clipmove(&cpos, &csect, (n->pos.x - p->pos.x) << 14, (n->pos.y - p->pos.y) << 14, 164, 4 << 8, 20 << 8, CLIPMASK0);
                    int32_t const hw = ((r & 49152) == 32768) ? (r & (MAXWALLS - 1)) : -1;
                    int16_t const hn = (hw >= 0) ? wall[hw].nextsector : -1;
                    OSD_Printf("STUCKC p%d clip %d -> %d %d sect %d (%s %d) next %d door %d sedoor %d remote %d clear %d\n", playerNum, r, cpos.x, cpos.y, csect,
                               (r & 49152) == 49152 ? "sprite" : (r & 49152) == 32768 ? "wall" : "none", r & (MAXWALLS - 1), hn,
                               hn >= 0 ? (sector[hn].lotag & 0x3fff) : -1, BotNav_IsSEDoor(hn), BotNav_IsRemoteDoor(hn),
                               hn >= 0 ? (sector[hn].floorz - sector[hn].ceilingz) >> 8 : -1);
                }
                // What is in the way: hitscan towards the waypoint at knee and chest height.
                for (int32_t h = 0; h < 2; h++)
                {
                    int32_t const ang = getangle(n->pos.x - p->pos.x, n->pos.y - p->pos.y);
                    vec3_t const  src = { p->pos.x, p->pos.y, p->pos.z + NAV_EYE_STAND - (h ? (36 << 8) : (16 << 8)) };
                    hitdata_t     hit;
                    hitscan(&src, p->cursectnum, sintable[(ang + 512) & 2047], sintable[ang & 2047], 0, &hit, CLIPMASK1);
                    int32_t const hd = Path_Dist2D(hit.x - p->pos.x, hit.y - p->pos.y);
                    if (hit.sprite >= 0)
                        OSD_Printf("STUCKH p%d h%d dist %d sprite %d pic %d cstat %d sect %d\n", playerNum, h, hd, hit.sprite, sprite[hit.sprite].picnum,
                                   sprite[hit.sprite].cstat, sprite[hit.sprite].sectnum);
                    else if (hit.wall >= 0)
                        OSD_Printf("STUCKH p%d h%d dist %d wall %d cstat %d next %d hsect %d\n", playerNum, h, hd, hit.wall, wall[hit.wall].cstat, wall[hit.wall].nextsector,
                                   hit.sect);
                    else
                        OSD_Printf("STUCKH p%d h%d dist %d none hsect %d\n", playerNum, h, hd, hit.sect);
                }
                if ((unsigned)wp->linkSect < (unsigned)numsectors)
                {
                    auto const ls = &sector[wp->linkSect];
                    OSD_Printf("STUCKL p%d lsect %d lo %d hi %d gap %d anim %d %d uses %d vetoes %d ang %d face %d\n", playerNum, wp->linkSect, ls->lotag, ls->hitag,
                               (ls->floorz - ls->ceilingz) >> 8, GetAnimationGoal(wp->linkSect, SECTANIM_CEILING) != -1,
                               GetAnimationGoal(wp->linkSect, SECTANIM_FLOOR) != -1, bp->dbgUses, bp->dbgUseVetoes, fix16_to_int(p->q16ang), out->faceAngle);
                    if ((ls->lotag & 0x3fff) == ST_23_SWINGING_DOOR)
                    {
                        // Where the panel stands now (it stops mid-swing while a player is at it).
                        OSD_Printf("STUCKS p%d swing %d moving %d walls", playerNum, wp->linkSect, BotNav_SwingMoving(wp->linkSect));
                        for (int32_t w = ls->wallptr; w < ls->wallptr + ls->wallnum; w++) OSD_Printf(" %d,%d", wall[w].x, wall[w].y);
                        OSD_Printf("\n");
                    }
                }
                bp->dbgUses = bp->dbgUseVetoes = 0;
            }
            if (bot_debug >= 2)
                for (int32_t k = max(bp->cur - 3, 0); k < min(bp->cur + 2, bp->len); k++)
                {
                    auto const wn = &g_nav.nodes[bp->wp[k].node];
                    OSD_Printf("   wp %d node %d (%d %d %d sect %d nflags %d) type %d flags %d lsect %d\n", k, bp->wp[k].node, wn->pos.x, wn->pos.y, wn->pos.z,
                               wn->sect, wn->flags, bp->wp[k].linkType, bp->wp[k].linkFlags, bp->wp[k].linkSect);
                }
        }
        if (bp->cur > 0)
        {
            Path_MarkBad(bp, bp->wp[bp->cur - 1].node, bp->wp[bp->cur].node);
            Path_LinkFailed(bp->wp[bp->cur - 1].node, bp->wp[bp->cur].node);
        }
        bp->valid        = 0;
        bp->jumpHold     = 8;  // Hop: frees us from small snags.
        bp->progressTick = gameTick;
        bp->progressDist = INT32_MAX;
        if (++bp->stuckJumps > 6)
        {
            bp->goalsFailed++;
            bp->stuckJumps = 0;
            out->failed    = 1;
        }
    }

    if (advanced)
        bp->stuckJumps = 0;

    // Steering: full speed towards the target, world space.
    if (dist > 0)
    {
        // Slowing down for the take-off node of a stepping-stone jump: it is
        // made from a standing start, and the node is on the edge of a drop
        // (E1L5's platform 34: bots ran onto the node, slid on off the
        // platform's end into the pit and pushed at the rim under the ledge).
        bool const    standNext = bp->cur + 1 < bp->len && bp->wp[bp->cur + 1].linkType == NL_JUMP && (bp->wp[bp->cur + 1].linkFlags & NLF_STANDJUMP);
        int32_t const speed     = (lastWaypoint && dist < 128) ? (BOTPATH_MAXINPUT * max(dist, 32)) / 128
                                  : (standNext && dist < 512)  ? max((BOTPATH_MAXINPUT * dist) / 512, BOTPATH_MAXINPUT / 8)
                                                               : BOTPATH_MAXINPUT;
        out->fvel               = ((target.x - p->pos.x) * speed) / dist;
        out->svel           = ((target.y - p->pos.y) * speed) / dist;
        out->faceAngle      = getangle(target.x - p->pos.x, target.y - p->pos.y);

        // Standing on a moving sector, heading somewhere it does not carry
        // along: our input is relative to the floor, so take its motion out
        // (no running on the spot against a turntable).
        int32_t const myFrame = (p->on_ground && g_nav.sectFrame) ? g_nav.sectFrame[p->cursectnum] : -1;
        if (myFrame >= 0 && BotNav_FrameMoving(myFrame) && BotNav_NodeFrame(wp->node) != myFrame)
        {
            vec2_t const  next = BotNav_FramePredict(myFrame, { p->pos.x, p->pos.y }, 1);
            int32_t const k    = BOTPATH_MAXINPUT / NAV_RUNSPEED;  // Input units per unit/tick of speed.
            int32_t       fv   = out->fvel - (next.x - p->pos.x) * k;
            int32_t       sv   = out->svel - (next.y - p->pos.y) * k;
            int32_t const mag  = Path_Dist2D(fv, sv);
            if (mag > BOTPATH_MAXINPUT)
                fv = (fv * BOTPATH_MAXINPUT) / mag, sv = (sv * BOTPATH_MAXINPUT) / mag;
            out->fvel = fv, out->svel = sv;
        }
    }

    // Feelers: on a plain walk over solid ground, a wall corner, pillar or
    // player straight ahead (closer than the waypoint) is passed on the
    // clearer side, kept for 8 ticks so the bot does not wobble.
    if (advanced || !bp->valid)
        bp->avoidUntil = 0;  // A new waypoint or plan: look again.
    if (dist > (lastWaypoint ? 128 : 96) && p->on_ground && wp->linkType == NL_WALK && !(wp->linkFlags & (NLF_DOOR | NLF_LIFT | NLF_BREAK))
        && !(g_nav.sectFrame && g_nav.sectFrame[p->cursectnum] >= 0) && sector[p->cursectnum].lotag != ST_1_ABOVE_WATER
        && sector[p->cursectnum].lotag != ST_2_UNDERWATER && !shrunk)  // (A shrunk eye rides under the floor's height: every sector edge reads as a wall.)
    {
        int32_t const fa    = out->faceAngle;
        int32_t const ahead = min(dist, 512);
        int32_t       side  = (gameTick < bp->avoidUntil) ? bp->avoidSide : 0;
        if (!side)
        {
            // Look ahead about 1.5 ticks at running speed (194 units a tick).
            int32_t const c = BotPath_FeelerDist(playerNum, fa, ahead);
            if (c < min(ahead - 32, 320))
            {
                int32_t l = BotPath_FeelerDist(playerNum, (fa - 171) & 2047, 512), r = BotPath_FeelerDist(playerNum, (fa + 171) & 2047, 512);
                // A side over a drop or a hurting floor is no way round.
                if (l > c && !Path_SideFloorOk(p, (fa - 256) & 2047, floorZ))
                    l = 0;
                if (r > c && !Path_SideFloorOk(p, (fa + 256) & 2047, floorZ))
                    r = 0;
                if (max(l, r) >= 128 && max(l, r) > c)
                {
                    side            = (l > r) ? -1 : 1;
                    bp->avoidSide   = side;
                    bp->avoidUntil  = gameTick + 8;
                    bp->avoidEvents++;
                    if (bot_debug)
                        OSD_Printf("AVOID p%d pos %d %d sect %d ahead %d left %d right %d -> %s (wp %d/%d node %d dist %d)\n", playerNum, p->pos.x, p->pos.y,
                                   p->cursectnum, c, l, r, side < 0 ? "left" : "right", bp->cur, bp->len, wp->node, dist);
                }
            }
        }
        if (side)
        {
            int32_t const a = (fa + side * 256) & 2047;  // 45 degrees off the line to the waypoint.
            out->fvel       = (sintable[(a + 512) & 2047] * BOTPATH_MAXINPUT) >> 14;
            out->svel       = (sintable[a] * BOTPATH_MAXINPUT) >> 14;
        }
    }
    else
        bp->avoidUntil = 0;

    // Link-specific actions for the link that arrives at the current waypoint.
    switch (wp->linkType)
    {
        case NL_WALK:
            // Wading: the eye sits about 17 units over the floor, and the
            // pushmove before every move takes any ledge more than a curb
            // over the water's floor as a wall (it wants a full step of
            // room). A player hops out of a pool; a walk only pushes at its
            // rim (E4L4 188, E1L5 161, E1L3 459).
            if (p->on_ground && sector[p->cursectnum].lotag == ST_1_ABOVE_WATER && p->jumping_counter == 0 && bp->jumpHold <= 0 && dist > 0)
            {
                int32_t const reach = min(dist, 256);
                vec2_t const  ahead = { p->pos.x + ((target.x - p->pos.x) * reach) / dist, p->pos.y + ((target.y - p->pos.y) * reach) / dist };
                int16_t       as    = p->cursectnum;
                updatesector(ahead.x, ahead.y, &as);
                if (as >= 0 && as != p->cursectnum && getflorzofslope(p->cursectnum, p->pos.x, p->pos.y) - getflorzofslope(as, ahead.x, ahead.y) > CLIPCURBHEIGHT)
                    bp->jumpHold = 6;
            }
            // Stalled at a ledge the walk was to take in its stride: jump, as
            // a player does. A full step (20 units) is climbed only by an eye
            // exactly at its standing height, and the engine lets an eye rest
            // up to 2 units low: the replica made such a walk by a tick's
            // luck at the ledge's clip line, and bots stood pushing at it
            // (E2L3 503 -> 288, the armour's ledge: the worst stuck spot of
            // its map). And a bot can be where its path is not: E3L7's
            // swinging pen 62/63 has a rim 64 units high, and one that fell
            // in while it stood open pushed at the rim until the match ended.
            else if (p->on_ground && p->jumping_counter == 0 && bp->jumpHold <= 0 && gameTick - bp->progressTick > 8 && !shrunk)
            {
                int32_t const rise = Path_LedgeAhead(playerNum, &target);
                if (rise > (16 << 8) && rise <= NAV_TALL_JUMP)
                    bp->jumpHold = 10;
            }
            break;
        case NL_JUMP:
            {
                auto const    from     = &g_nav.nodes[bp->wp[max(bp->cur - 1, 0)].node];
                int32_t const fromDist = Path_Dist2D(from->pos.x - p->pos.x, from->pos.y - p->pos.y);
                // Jump from the proven take-off point, or, for a jump up a
                // ledge, when stalled below it after arriving some other way
                // (pushed, skipped). A jump across a gap or down through a
                // window is only safe from the take-off point: go back to it,
                // if we are still at its height and not already at the landing
                // (below it, in the gap, going back only presses us into a
                // wall: let the stuck check replan from where we are).
                // "Up a ledge" is decided as the builder decided it
                // (Nav_TryLink), from the two nodes, not from where we stand.
                auto const    to      = &g_nav.nodes[wp->node];
                int32_t const stepUp  = (from->flags & NNF_WATER) ? (4 << 8) : PLAYER_STEP_HEIGHT - (4 << 8);
                bool const    upward  = from->pos.z - to->pos.z > stepUp;
                bool const    stalled = upward && gameTick - bp->progressTick > 8 && dist < 384;
                // Stalled under something too low to jump under (the game
                // wants over 56 units between floor and ceiling; E3L1 118, a
                // grate sticking out of the ledge over the bot's head): the
                // key does nothing here, so back to the take-off point too.
                bool lowRoof = false;
                if (stalled && fromDist >= 128 && p->on_ground && p->jumping_counter == 0)
                {
                    int32_t cz, ch, fz, fh;
                    getzrange(&p->pos, p->cursectnum, &cz, &ch, &fz, &fh, PLAYER_WALLDIST - 1, CLIPMASK0);
                    lowRoof = fz - cz <= (56 << 8);
                }
                // A jump near the highest a player can make (84 units) is
                // proven only as the build made it: from the take-off node,
                // the eye at rest. A few steps down a sloping floor are too
                // low, and so is the eye for some ticks after landing (E3L1
                // 12 -> 270, 84 units up from a ramp: bots jumped where they
                // stalled at the wall, a unit under the node's floor, and
                // again the moment they came down). Back to the node, slowing
                // to stop on it, and wait there for the eye.
                // The same for a long jump, from one raised floor across a
                // lower one to another (E1L5: off the platform in pit 227 onto
                // the ledge 38 on its rim, 800 units; the joining pass's
                // stepping stones): it lands only with the run the build gave
                // it, in a straight line from a standing start.
                bool const dry  = !(from->flags & (NNF_WATER | NNF_UNDERWATER));
                bool const wide = dry && (wp->linkFlags & NLF_STANDJUMP);
                // A jump up from dry ground whose flight starts out over
                // shallow water: the game ends a jump after four ticks while
                // the player is over water with the eye under 56 units over
                // its floor, and from the water's edge the eye gets there
                // by a hair or not at all (E2L9: from 39 and 15 onto the
                // ledge 161, 60 units up, across a corner of the pool 16;
                // bots jumped at the ledge from the edge and from the water
                // for ever). From a standing start 300 units back the eye is
                // well up when the water comes: take off there.
                bool const wading = p->cursectnum >= 0 && sector[p->cursectnum].lotag == ST_1_ABOVE_WATER;
                bool       shore  = false;
                int32_t    offX = from->pos.x, offY = from->pos.y;
                if (upward && dry && !wide && from->pos.z - to->pos.z >= (24 << 8) && from->pos.z - to->pos.z < NAV_TALL_JUMP)
                {
                    int32_t const jd = max(Path_Dist2D(to->pos.x - from->pos.x, to->pos.y - from->pos.y), 1);
                    int16_t       ws = from->sect;
                    int32_t const wx = from->pos.x + ((to->pos.x - from->pos.x) * 96) / jd, wy = from->pos.y + ((to->pos.y - from->pos.y) * 96) / jd;
                    updatesector(wx, wy, &ws);
                    // Only water whose floor is about level with the take-off
                    // (16 units: an eye that far up at once is out of the
                    // cut's reach), and not from a walkway over a pool
                    // (E3L1 241: bots walked back along the ramp for a run-up).
                    shore = jd > 96 && ws >= 0 && sector[ws].lotag == ST_1_ABOVE_WATER && sector[from->sect].lotag != ST_1_ABOVE_WATER
                            && getflorzofslope(ws, wx, wy) - from->pos.z < (16 << 8);
                    for (int32_t back = 300; shore && back >= 200; back -= 100)
                    {
                        int32_t const cx = from->pos.x - ((to->pos.x - from->pos.x) * back) / jd, cy = from->pos.y - ((to->pos.y - from->pos.y) * back) / jd;
                        int16_t       cs = from->sect;
                        updatesector(cx, cy, &cs);
                        if (cs < 0 || sector[cs].lotag == ST_1_ABOVE_WATER || klabs(getflorzofslope(cs, cx, cy) - from->pos.z) > (8 << 8)
                            || !cansee(cx, cy, from->pos.z - (28 << 8), cs, from->pos.x, from->pos.y, from->pos.z - (28 << 8), from->sect))
                            continue;
                        offX = cx, offY = cy;
                        break;
                    }
                }
                int32_t const offDist = Path_Dist2D(offX - p->pos.x, offY - p->pos.y);
                // Up from a steep floor (E1L5's ramp 282, 7 in 8, jumps of 69
                // to 75 units onto the rim 256): every 16 units down the
                // slope make the jump a unit higher, and a take-off at a run
                // downhill is no jump at all (the game takes its falling
                // branch; the key, still held, jumps again from where the
                // bot lands, far down the ramp). From the node, standing.
                bool const steep = upward && dry && !wide && !shore && from->pos.z - to->pos.z >= (48 << 8) && BotNav_SteepFloor(from->sect);
                bool const tall  = wide || shore || steep || (upward && dry && from->pos.z - to->pos.z >= NAV_TALL_JUMP);
                if (tall)
                {
                    if (p->on_ground && p->jumping_counter == 0 && bp->jumpHold <= 0)
                    {
                        // Wading: out of the water first, to the take-off.
                        if (wading && shore)
                        {
                            int32_t ax = offX, ay = offY;
                            if (offX == from->pos.x && offY == from->pos.y)
                            {
                                // No run-up spot: 40 units from the node inside
                                // its sector, away from the landing or to a side.
                                int32_t const jd = max(Path_Dist2D(to->pos.x - from->pos.x, to->pos.y - from->pos.y), 1);
                                int32_t const ux = ((to->pos.x - from->pos.x) * 40) / jd, uy = ((to->pos.y - from->pos.y) * 40) / jd;
                                int32_t const cand[3][2] = { { -ux, -uy }, { -uy, ux }, { uy, -ux } };
                                for (int32_t c = 0; c < 3; c++)
                                    if (inside(from->pos.x + cand[c][0], from->pos.y + cand[c][1], from->sect) == 1)
                                    {
                                        ax = from->pos.x + cand[c][0], ay = from->pos.y + cand[c][1];
                                        break;
                                    }
                            }
                            int32_t const ad = max(Path_Dist2D(ax - p->pos.x, ay - p->pos.y), 1);
                            out->fvel        = ((ax - p->pos.x) * BOTPATH_MAXINPUT) / ad;
                            out->svel        = ((ay - p->pos.y) * BOTPATH_MAXINPUT) / ad;
                        }
                        else if (offDist < (wide ? 20 : steep ? 24 : 48))
                        {
                            if (p->pos.z <= Path_FeetZ(p) - NAV_EYE_STAND + (2 << 8)
                                && (!(wide || steep) || (klabs(p->vel.x) < (4 << 14) && klabs(p->vel.y) < (4 << 14))))
                            {
                                bp->jumpHold = 10;
                                if (bot_debug && wide)
                                    OSD_Printf("LONGJUMP p%d node %d -> %d from %d units off, speed %d %d\n", playerNum, bp->wp[max(bp->cur - 1, 0)].node, wp->node,
                                               fromDist, p->vel.x >> 14, p->vel.y >> 14);
                            }
                            else
                                out->fvel = out->svel = 0;
                        }
                        else if ((Path_AtNodeHeight(p, from, 16 << 8) || (steep && p->cursectnum == from->sect)) && (!wide || fromDist < dist))
                        {
                            int32_t const speed = clamp((BOTPATH_MAXINPUT * offDist) / 512, BOTPATH_MAXINPUT / (wide ? 32 : 8), BOTPATH_MAXINPUT);
                            out->fvel           = ((offX - p->pos.x) * speed) / offDist;
                            out->svel           = ((offY - p->pos.y) * speed) / offDist;
                        }
                        // Down in the gap after a long jump that fell short
                        // (or a slide off the take-off): the way on is from
                        // here, not at the foot of the far ledge.
                        else if (wide && !Path_AtNodeHeight(p, to, 16 << 8) && gameTick - bp->planTick > REALGAMETICSPERSEC)
                            bp->valid = 0;
                    }
                }
                // From a node with no room to jump (a crouch node: on the lip
                // of a counter under a low opening, E4L4's ticket booths
                // 166/168), the "jump" the build proved was the key held all
                // the way while the player walked across: no going back to
                // the take-off, the key does nothing there either (bots walked
                // to and fro at the counter).
                else if (dry && (from->flags & NNF_CROUCH))
                {
                    if (p->on_ground && p->jumping_counter == 0 && bp->jumpHold <= 0)
                        bp->jumpHold = 10;
                }
                else if (p->on_ground && (fromDist < 128 || (stalled && !lowRoof)) && p->jumping_counter == 0 && bp->jumpHold <= 0)
                    bp->jumpHold = 10;
                else if (p->on_ground && (!upward || lowRoof) && fromDist >= 128 && bp->jumpHold <= 0 && dist >= 96 && Path_AtNodeHeight(p, from, 16 << 8))
                {
                    out->fvel = ((from->pos.x - p->pos.x) * BOTPATH_MAXINPUT) / fromDist;
                    out->svel = ((from->pos.y - p->pos.y) * BOTPATH_MAXINPUT) / fromDist;
                }
                // Jumping into a vent: tuck in 4 ticks after take-off, as the
                // link was proven (Nav_TestJump); jumping_counter grows by 180
                // per tick. Crouching sooner kills the jump. Where the jump
                // never leaves the ground (the low ceiling ahead is already
                // over the eye), duck on the same tick all the same: off a
                // sprite floor the crawl space's mouth counts as a step up, a
                // crouched eye is under clipmove's floor distance and a
                // standing one over its ceiling, so only an eye on its way
                // down gets in (E2L7 294 -> 345; bots stood there jumping).
                if ((g_nav.nodes[wp->node].flags & NNF_CROUCH)
                    && (p->on_ground ? (bp->jumpHold > 0 && bp->jumpHold <= 6) : (p->jumping_counter > 4 * 180 || p->jumping_counter == 0)))
                    out->bits |= BIT(SK_CROUCH);
                break;
            }
        case NL_CROUCH:
            {
                // A crouching eye (18 units up) is under clipmove's floor
                // distance (20): it cannot cross into a sector whose floor is
                // even 2 units higher. Below the crawl space's floor (at its
                // mouth, held up by its edge after jumping in: E4L3 187 ->
                // vent 326), stand: the eye rises to just under the ceiling
                // and clears the edge.
                int16_t const ns = g_nav.nodes[wp->node].sect;
                if (ns == p->cursectnum || getflorzofslope(p->cursectnum, p->pos.x, p->pos.y) <= getflorzofslope(ns, p->pos.x, p->pos.y) + (1 << 8))
                    out->bits |= BIT(SK_CROUCH);
                break;
            }
        case NL_DIVE:
            if (p->cursectnum == wp->linkSect || bp->cur > 0)
                out->bits |= BIT(SK_CROUCH);
            break;
        case NL_SURFACE:
            // Swim up only inside the warp sector: elsewhere it pins us to
            // the ceiling of a sector that never surfaces us.
            if (p->cursectnum == wp->linkSect)
                out->bits |= BIT(SK_JUMP);
            break;
        case NL_JETPACK:
            {
                // Take off from the source node, climb above the ledge, fly over, land.
                auto const    from     = &g_nav.nodes[bp->wp[max(bp->cur - 1, 0)].node];
                int32_t const flyEye   = BotNav_FlyEye(from, &g_nav.nodes[wp->node]);
                int32_t const fromDist = Path_Dist2D(from->pos.x - p->pos.x, from->pos.y - p->pos.y);

                if (!p->jetpack_on)
                {
                    if (p->inv_amount[GET_JETPACK] <= 0)
                    {
                        bp->valid = 0;  // Out of fuel: replan on foot.
                        break;
                    }
                    if (fromDist < 128)
                    {
                        out->fvel = out->svel = 0;
                        if (bp->useCooldown <= 0)
                        {
                            out->bits |= BIT(SK_JETPACK);
                            bp->useCooldown = 10;
                            if (bot_debug)
                                OSD_Printf("JETPACK p%d takeoff at node %d -> node %d (fuel %d)\n", playerNum, bp->wp[max(bp->cur - 1, 0)].node, wp->node,
                                           p->inv_amount[GET_JETPACK]);
                        }
                    }
                    else if (fromDist > 0)
                    {
                        out->fvel = ((from->pos.x - p->pos.x) * BOTPATH_MAXINPUT) / fromDist;
                        out->svel = ((from->pos.y - p->pos.y) * BOTPATH_MAXINPUT) / fromDist;
                    }
                }
                else if (p->pos.z > flyEye + (8 << 8))
                {
                    // Climb over the take-off point.
                    out->bits |= BIT(SK_JUMP);
                    if (fromDist > 48)
                    {
                        out->fvel = ((from->pos.x - p->pos.x) * BOTPATH_MAXINPUT) / fromDist;
                        out->svel = ((from->pos.y - p->pos.y) * BOTPATH_MAXINPUT) / fromDist;
                    }
                    else
                        out->fvel = out->svel = 0;
                }
                else if (dist < 64)
                    out->bits |= BIT(SK_CROUCH);  // Over the ledge: let down.

                // Flying is progress, while it gets somewhere: held under a
                // door that shut on the way up, a bot hovered until it was shot.
                if (Path_Dist2D(p->pos.x - bp->flyPos.x, p->pos.y - bp->flyPos.y) > 32 || klabs(p->pos.z - bp->flyPos.z) > (8 << 8))
                {
                    bp->flyPos       = p->pos;
                    bp->progressTick = gameTick;
                }
                break;
            }
        case NL_TELEPORT:
            // Falling to the warp, not a hop that lands where it started.
            if (p->cursectnum == wp->linkSect && !p->on_ground && actor[p->i].floorz - Path_FeetZ(p) > (64 << 8))
                bp->progressTick = gameTick;
            // Jump up to the warp only from the start node's floor: held up
            // over it (a ledge's rim, a fan), jumping lands us where we were,
            // and the time in the air passed for falling to the warp. (Not
            // Path_AtNodeHeight: at a rim the sector floor under us matches.)
            if ((wp->linkFlags & NLF_PRESSJUMP) && p->cursectnum == wp->linkSect && p->on_ground
                && Path_FeetZ(p) >= g_nav.nodes[bp->wp[max(bp->cur - 1, 0)].node].pos.z - (16 << 8))
                bp->jumpHold = 10;
            if ((wp->linkFlags & NLF_PRESSCROUCH) && p->cursectnum == wp->linkSect)
                out->bits |= BIT(SK_CROUCH);
            break;
    }

    // Doors: press Use when the door in our way is shut. Use only triggers on
    // a fresh key press, so we never hold it on consecutive ticks.
    if ((wp->linkFlags & NLF_DOOR) && Path_DoorClosed(wp->linkSect) && dist < 768 && BotNav_FieldWall(wp->linkSect) < 0)
    {
        if (Path_DoorOpening(wp->linkSect))
        {
            if (!Path_IsSwingDoor(wp->linkSect))
                bp->progressTick = gameTick;  // Waiting for it to open is not being stuck (swing doors: below).
        }
        else if (Path_IsSwingDoor(wp->linkSect) && p->cursectnum == wp->linkSect && g_nav.nodes[wp->node].sect != wp->linkSect
                 && sector[wp->linkSect].floorz < g_nav.nodes[wp->node].pos.z - (8 << 8))
        {
            // We stand on the shut panel itself: a swing "door" can be a slab
            // of floor a step high that lies over the way until it is turned
            // off it (E1L3 306, 16 units up in front of the crawl space 379:
            // from on top a crouched eye is over the mouth's ceiling). Use
            // works a swing door only from outside its sector (P_CheckSectors
            // takes the player's own sector only for lifts), and the panel
            // does not turn with a player at its walls. Step off, away from
            // where the link leads, facing it; the press comes once outside.
            // (Only on a panel higher than where the link ends: in a pen that
            // is a swing door, E3L7 62/63, the way out is over its rim.)
            auto const    tn  = &g_nav.nodes[wp->node];
            int32_t const off = max(Path_Dist2D(p->pos.x - tn->pos.x, p->pos.y - tn->pos.y), 1);
            out->fvel         = ((p->pos.x - tn->pos.x) * BOTPATH_MAXINPUT) / off;
            out->svel         = ((p->pos.y - tn->pos.y) * BOTPATH_MAXINPUT) / off;
            out->bits &= ~(BIT(SK_CROUCH) | BIT(SK_JUMP));
            out->faceAngle  = getangle(tn->pos.x - p->pos.x, tn->pos.y - p->pos.y);
            out->faceUse    = 1;
            bp->useCooldown = 0;
            bp->jumpHold    = 0;
        }
        else if (bp->useCooldown <= 0 && !BotNav_IsRemoteDoor(wp->linkSect) && !(sector[wp->linkSect].lotag & 16384))
        {
            // (Use does nothing to a locked or remote door: the switch detour
            // takes care of those.)
            // Use probes straight ahead: face the door first, even in a fight
            // (combat faces the enemy otherwise, and the press goes nowhere).
            int32_t const doorAng = getangle(target.x - p->pos.x, target.y - p->pos.y);
            out->faceAngle        = doorAng;
            out->faceUse          = 1;
            if (klabs(G_GetAngleDelta(fix16_to_int(p->q16ang), doorAng)) < 256 && Path_ClaimDoorUse(wp->linkSect))
            {
                out->bits |= BIT(SK_OPEN);
                bp->useCooldown = 8;
            }
        }
    }
    else if ((wp->linkFlags & NLF_DOOR) && dist < 512 && gameTick - bp->progressTick > 10 && bp->useCooldown <= 0 && BotNav_FieldWall(wp->linkSect) < 0
             && !Path_IsSwingDoor(wp->linkSect) && (!(sector[wp->linkSect].lotag & 0x8000) || gameTick - bp->progressTick > 2 * REALGAMETICSPERSEC)
             && Path_ClaimDoorUse(wp->linkSect))
    {
        // Sliding doors do not change height (swing doors have their own
        // open state, above): try Use when stalled, but not while one is
        // already opening (bit 0x8000), which would reverse it. Never at a
        // force field: Use there hits its switch, which turns the field back on.
        out->bits |= BIT(SK_OPEN);
        bp->useCooldown = 15;
    }

    // A swing door on our way that is turning (either way): keep out of its
    // way until it stops. Waiting is not being stuck, for a while: a door held
    // by a player who stays in its way becomes a stuck event.
    if ((wp->linkFlags & NLF_DOOR) && dist < 1536 && BotNav_SwingMoving(wp->linkSect) && Path_KeepClearOfSwing(playerNum, wp->linkSect, &out->fvel, &out->svel))
    {
        if (gameTick - bp->swingWaitLast > 1)
            bp->swingWaitStart = gameTick;
        bp->swingWaitLast = gameTick;
        if (gameTick - bp->swingWaitStart < BOTPATH_SWINGWAIT_TICKS)
            bp->progressTick = gameTick;
    }

    // Lifts: call them, wait for them, ride them. Waiting is not being stuck,
    // for a while: a lift that never comes (held by another player, or not
    // callable from here) becomes a stuck event, which charges the link,
    // instead of holding the bot there for the rest of the match.
    auto liftWait = [&](int16_t ls) {
        if (gameTick - bp->liftWaitLast > 1)
            bp->liftWaitStart = gameTick;
        bp->liftWaitLast = gameTick;
        if (gameTick - bp->liftWaitStart < BOTPATH_LIFTWAIT_TICKS)
            bp->progressTick = gameTick;
        else if (gameTick - bp->liftWaitStart == BOTPATH_LIFTWAIT_TICKS && bot_debug)
            OSD_Printf("LIFTWAIT p%d sect %d timed out at node %d\n", playerNum, ls, wp->node);
    };
    if ((wp->linkFlags & NLF_LIFT) && BotNav_IsLift(wp->linkSect))
    {
        int16_t const ls     = wp->linkSect;
        int32_t const level  = (wp->linkFlags & NLF_LIFTALT) ? 1 : 0;
        bool const    onLift = (p->cursectnum == ls);
        bool const    moving = GetAnimationGoal(ls, SECTANIM_FLOOR) != -1;

        if (wp->linkType == NL_RIDE)
        {
            // Standing on the lift at `level`: send it to the other level, then wait.
            if (dist < 48)
                out->fvel = out->svel = 0;
            if (onLift && !moving && BotNav_LiftAt(ls, level) && bp->useCooldown <= 0)
            {
                out->bits |= BIT(SK_OPEN);
                bp->useCooldown = 30;
            }
            liftWait(ls);
        }
        else if (!BotNav_LiftAt(ls, level))
        {
            // The lift must be at `level` before we step on or off it.
            if (!onLift && dist < 384)
                out->fvel = out->svel = 0;
            else if (onLift)
                out->fvel = out->svel = 0;

            if (!moving && bp->useCooldown <= 0 && dist < 1024)
            {
                out->bits |= BIT(SK_OPEN);
                bp->useCooldown = 45;
            }
            liftWait(ls);
        }
    }

    // Stalled with something usable right in front of us (any door type,
    // including ones the graph does not know about): face it and press Use.
    if (bp->useCooldown <= 0 && gameTick - bp->progressTick > REALGAMETICSPERSEC / 3 && out->faceAngle >= 0)
    {
        int16_t tagSect, tagWall, tagSprite;
        int32_t tagDist;
        neartag(p->pos.x, p->pos.y, p->pos.z, p->cursectnum, out->faceAngle, &tagSect, &tagWall, &tagSprite, &tagDist, 1280L, 1, NULL);

        bool usable = false;
        if (tagSect >= 0)
        {
            int32_t const lotag = sector[tagSect].lotag & 0x3fff;
            usable              = (lotag >= ST_9_SLIDING_ST_DOOR && lotag <= ST_31_TWO_WAY_TRAIN) && !(sector[tagSect].lotag & 16384) && !Path_DoorOpening(tagSect)
                     && (!(sector[tagSect].lotag & 0x8000) || gameTick - bp->progressTick > 2 * REALGAMETICSPERSEC)
                     && (!BotNav_IsStarDoor(tagSect) || BotNav_StarDoorShut(tagSect))  // An open one would shut.
                     && Path_ClaimDoorUse(tagSect);
        }

        if (usable)
        {
            out->bits |= BIT(SK_OPEN);
            bp->useCooldown = 12;
        }
    }

    // Stalled against a fan: stop and shoot it until it breaks. If a few
    // seconds don't do it, leave fans alone for a while (the stuck logic then
    // takes over).
    if (bp->fanUntil)
    {
        if (bp->glassWall1 ? !BotNav_GlassWall(bp->glassWall1 - 1) : !Path_IsFan(bp->fanSprite))
            bp->fanUntil = 0;  // Broken.
        // A pane we are no longer at (a teleport, a shove).
        else if (bp->glassWall1 && Path_GlassLeft(playerNum, bp->glassWall1 - 1))
            bp->fanUntil = 0;
        // One that has gone from our way (a barrel a conveyor carries off
        // while we stand and aim): walk on.
        else if (!bp->glassWall1 && Path_Dist2D(sprite[bp->fanSprite].x - p->pos.x, sprite[bp->fanSprite].y - p->pos.y) > bp->fanDist + 256)
            bp->fanUntil = 0;
        else if (gameTick >= bp->fanUntil)
            bp->fanUntil = 0, bp->fanRestUntil = gameTick + 10 * REALGAMETICSPERSEC;
    }
    if (!bp->fanUntil && gameTick >= bp->fanRestUntil)
    {
        int32_t fan = Path_FanUnderfoot(playerNum, &target);
        // Stalled, or hardly moving: a prop that moves ahead of us never
        // stalls us (E1L4's conveyor 99-113-282 carries a nuke barrel up its
        // shaft at 8 units a tick; bots ran into its back all the way up).
        bool const slow = p->on_ground && Path_Dist2D(p->pos.x - p->opos.x, p->pos.y - p->opos.y) < 24;
        if (fan < 0 && (slow || gameTick - bp->progressTick > REALGAMETICSPERSEC / 4))
            fan = Path_BlockingFan(playerNum, &target);
        if (fan < 0 && wp->linkType == NL_JUMP && gameTick - bp->progressTick > REALGAMETICSPERSEC / 4)
            fan = Path_FanOverhead(playerNum);
        // A pane of glass between us and the waypoint: at once, stalled or
        // not (a jump at a window sill never stalls).
        int32_t const glass = fan < 0 ? Path_GlassAhead(playerNum, &target) : -1;
        bp->glassWall1      = 0;
        if (fan >= 0)
        {
            bp->fanSprite = (int16_t)fan;
            bp->fanUntil  = gameTick + 4 * REALGAMETICSPERSEC;
            bp->fanDist   = Path_Dist2D(sprite[fan].x - p->pos.x, sprite[fan].y - p->pos.y);
            if (bot_debug)
                OSD_Printf("FAN p%d pos %d %d sect %d shoots fan %d at %d %d\n", playerNum, p->pos.x, p->pos.y, p->cursectnum, fan, sprite[fan].x, sprite[fan].y);
        }
        else if (glass >= 0)
        {
            bp->glassWall1 = (int16_t)(glass + 1);
            bp->fanUntil   = gameTick + 4 * REALGAMETICSPERSEC;
            if (bot_debug)
                OSD_Printf("GLASS p%d pos %d %d sect %d shoots the pane on wall %d (to sect %d)\n", playerNum, p->pos.x, p->pos.y, p->cursectnum, glass,
                           (int)wall[glass].nextsector);
        }
    }
    if (bp->fanUntil && bp->glassWall1)
    {
        // Stand and shoot the pane at its nearest point, at the middle of the
        // opening's height: a hit under the far sector's floor breaks nothing.
        int32_t const w  = bp->glassWall1 - 1;
        vec2_t const  g  = Path_GlassPoint(w, p->pos.x, p->pos.y);
        int16_t const sa = sectorofwall(w), sb = wall[w].nextsector;
        int32_t const top    = max(getceilzofslope(sa, g.x, g.y), getceilzofslope(sb, g.x, g.y)),
                      bottom = min(getflorzofslope(sa, g.x, g.y), getflorzofslope(sb, g.x, g.y));
        out->fvel = out->svel = 0;
        out->faceAngle        = getangle(g.x - p->pos.x, g.y - p->pos.y);
        out->faceUse          = 0;
        out->fire             = 1;
        out->aimSprite        = -1;
        out->aimWall          = (int16_t)w;
        out->aimX = g.x, out->aimY = g.y;
        out->aimZ        = (top + bottom) / 2;
        out->wantWeapon  = Path_FanWeapon(playerNum);
        bp->progressTick = gameTick;  // Standing here on purpose.
    }
    else if (bp->fanUntil)
    {
        auto const fan = &sprite[bp->fanSprite];
        out->fvel = out->svel = 0;
        out->faceAngle        = getangle(fan->x - p->pos.x, fan->y - p->pos.y);
        out->faceUse          = 0;  // Facing the fan to shoot it, not a door: don't hold fire.
        out->fire             = 1;
        out->aimSprite        = bp->fanSprite;
        out->aimZ             = Path_SpriteCentreZ(bp->fanSprite);
        out->wantWeapon       = Path_FanWeapon(playerNum);
        if ((fan->cstat & 48) == 32)
        {
            // A flat fan: aim at its plane, but no steeper than a player can
            // look down (HORIZ_MIN; the aim code fires only once lined up), and
            // crouch over one under our feet, so the shot meets it closer.
            // One overhead: no steeper than a player can look up either;
            // the shot meets its plane a little past its middle.
            int32_t const range = max(Path_Dist2D(fan->x - p->pos.x, fan->y - p->pos.y), 1);
            if ((int32_t)fan->z > p->pos.z)
            {
                out->aimZ = min((int32_t)fan->z, p->pos.z + (180 * range) / 8);
                out->bits |= BIT(SK_CROUCH);
            }
            else
                out->aimZ = max((int32_t)fan->z, p->pos.z - (180 * range) / 8);
        }
        bp->progressTick      = gameTick;  // Busy, not stuck.
    }

    if (bp->useCooldown > 0)
        bp->useCooldown--;

    if (bp->jumpHold > 0)
    {
        // The game starts a jump only on a fresh press: jumping_toggle is
        // set at take-off and cleared by a tick without the key. A jump that
        // ended with the key still down (cut short in a pool, or the key
        // held from a swim up to the surface) leaves it set, and a hold that
        // is renewed the tick it runs out then presses for ever without a
        // jump (E1L3 459: 45 seconds at a pool's rim). Let go for a tick.
        if (p->on_ground && p->jumping_counter == 0 && p->jumping_toggle && !p->jetpack_on && sector[p->cursectnum].lotag != ST_2_UNDERWATER)
            ;
        else
        {
            out->bits |= BIT(SK_JUMP);
            bp->jumpHold--;
        }
    }

    // Underwater, swim towards the waypoint's height.
    if (sector[p->cursectnum].lotag == ST_2_UNDERWATER)
    {
        int32_t wantZ = target.z - (24 << 8), band = 16 << 8;
        // A low slot (graph swims those right under the ceiling): hold just
        // under it, or clipmove keeps us out.
        if (steerNode >= 0 && (steerNode != wp->node || !(lastWaypoint && !bp->partial)))
        {
            auto const n = &g_nav.nodes[steerNode];
            if (n->pos.z - n->ceilz < (48 << 8))
                wantZ = n->ceilz + PMINHEIGHT + (2 << 8), band = 2 << 8;
        }
        // Swimming, clipmove keeps the eye PLAYER_STEP_HEIGHT above the floor
        // of any sector it moves into, and a swimmer rests 15 units off the
        // bottom: one resting there cannot cross even into a sector with a
        // level floor. Keep 24 units over the target's floor (E3L3 176 -> 66,
        // a tunnel 20 units up; E1L4; E2L9; E3L11).
        if (p->pos.z > min(wantZ + band, target.z - PLAYER_STEP_HEIGHT - (4 << 8)))
            out->bits |= BIT(SK_JUMP);
        else if (p->pos.z < wantZ - band)
            out->bits |= BIT(SK_CROUCH);
    }
}

// Is the floor at (x, y) a deadly drop or a damaging floor, compared with ours?
// levelOk: a hurting floor at our own height is no danger (a planned walk
// across one); a pool under a rim still is.
static bool Path_DangerAt(DukePlayer_t const *p, int32_t x, int32_t y, int32_t myFloor, bool boots, bool levelOk)
{
    int16_t sect = p->cursectnum;
    updatesector(x, y, &sect);
    if (sect < 0)
        return false;  // Wall: clipmove will handle it.

    // Narrow probe so a sprite bridge we are about to step off is not "seen".
    vec3_t  probe = { x, y, p->pos.z };
    int32_t ceilZ, ceilHit, floorZ, floorHit;
    getzrange(&probe, sect, &ceilZ, &ceilHit, &floorZ, &floorHit, 32L, CLIPMASK0);

    int32_t dropTicks, damage;
    BotNav_FallModel(floorZ - myFloor, &dropTicks, &damage);

    if ((floorZ - myFloor > (64 << 8)) && damage >= 25 && sector[sect].lotag != ST_1_ABOVE_WATER)
        return true;

    // A hurting floor, unless a sprite walkway is the floor there: slime hurts
    // only within 16 units of the sector's own floor (E2L7 402's grate bridge,
    // 112 units over the slime; bots crept onto it from 135 in stops and
    // starts, braked by the guard's momentum check). Only a sprite counts: at
    // a pool's rim getzrange reports the rim's floor, and a bot let off the
    // brake there creeps in (E4L8's slime pool 171, 64 units under its rim).
    bool const walkway = (floorHit & 49152) == 49152 && (sprite[floorHit & (MAXSPRITES - 1)].cstat & 48) == CSTAT_SPRITE_ALIGNMENT_FLOOR
                         && getflorzofslope(sect, x, y) - floorZ > (16 << 8);
    if (!boots && !walkway && !(levelOk && floorZ - myFloor <= PLAYER_STEP_HEIGHT) && sector[sect].floorpicnum != sector[p->cursectnum].floorpicnum)
        switch (tileGetMapping(sector[sect].floorpicnum))
        {
            case FLOORPLASMA__:
            case FLOORSLIME__:
            case HURTRAIL__: return true;
        }

    return false;
}

bool BotPath_UsingJetpack(int playerNum)
{
    auto const bp = &botPaths[playerNum];
    return bp->valid && bp->cur < bp->len && bp->wp[bp->cur].linkType == NL_JETPACK;
}

bool BotPath_LedgeGuard(int playerNum, int32_t *fvel, int32_t *svel, bool momentumOnly)
{
    auto const p = g_player[playerNum].ps;
    if (p->cursectnum < 0 || p->jetpack_on)
        return false;

    // Following a planned drop / jump / teleport: the plan knows best. A
    // jump was proven from its take-off node: only near it, or in the air on
    // our own jump (not knocked off a ledge). Jumps also go across gaps and
    // down through windows, so a bot pushed aside keeps the guard.
    auto const bp = &botPaths[playerNum];
    if (bp->valid && bp->cur < bp->len)
    {
        int32_t const t = bp->wp[bp->cur].linkType;
        if (t == NL_DROP || t == NL_TELEPORT || t == NL_DIVE)
            return false;
        // A crouched walk out of a crawl space that ends in a fall with
        // damage is a drop too (E4L11: out of window 405 over 399, a bot
        // stood crouched in the window, braked, until its stuck check fired).
        if (t == NL_CROUCH && (bp->wp[bp->cur].linkFlags & NLF_DAMAGE) && g_nav.nodes[bp->wp[bp->cur].node].pos.z - Path_FeetZ(p) > (64 << 8))
            return false;
        if (t == NL_JUMP)
        {
            auto const from = &g_nav.nodes[bp->wp[max(bp->cur - 1, 0)].node];
            if ((!p->on_ground && p->jumping_counter > 0) || Path_Dist2D(from->pos.x - p->pos.x, from->pos.y - p->pos.y) < 128)
                return false;
        }
    }

    // A planned walk across a hurting floor: A* took it at its damage cost
    // (the only way to E4L8's door 138 is over the electrified rail 317), so
    // a hurting floor at the bot's own height does not brake it. Before, the
    // momentum check stopped the bot at the floor's edge every time. A pool
    // under a rim still brakes: walks along a rim are marked damage too, and
    // without the brake bots slid into E4L8's slime pool 171, a trap.
    bool const planHurt = momentumOnly && bp->valid && bp->cur < bp->len && (bp->wp[bp->cur].linkFlags & NLF_DAMAGE)
                          && (bp->wp[bp->cur].linkType == NL_WALK || bp->wp[bp->cur].linkType == NL_CROUCH);
    bool const boots = p->inv_amount[GET_BOOTS] > 0;

    // Standing floor including sprite bridges (getzrange in P_ProcessInput);
    // in the air, measure from where our feet are.
    int32_t const myFloor = p->on_ground ? (int32_t)actor[p->i].floorz : p->pos.z + NAV_EYE_STAND;

    bool onRim = false;
    if (!p->on_ground)
    {
        // Airborne over a deadly drop (combat hop, knock-back): air control is
        // total in Duke, so steer back to the last safe ground. Only ground
        // that is near: after a fall through a warp the last safe ground is
        // where the fall began (E4L11: out of 399's sky over the platform, a
        // bot whose plan changed on the way down steered "back" toward the
        // door 14,000 units west, off the platform, and fell 1,300 units).
        int32_t const dx = bp->safePos.x - p->pos.x, dy = bp->safePos.y - p->pos.y;
        if (klabs(dx) < 1024 && klabs(dy) < 1024 && Path_DangerAt(p, p->pos.x, p->pos.y, myFloor, boots, planHurt)
            && gameTick - bp->safeTick < 3 * REALGAMETICSPERSEC)
        {
            int32_t const d = max(Path_Dist2D(dx, dy), 1);
            *fvel           = (dx * BOTPATH_MAXINPUT) / d;
            *svel           = (dy * BOTPATH_MAXINPUT) / d;
            return true;
        }
    }
    else if (!Path_DangerAt(p, p->pos.x, p->pos.y, myFloor, boots, planHurt))
    {
        bp->safePos  = p->pos;
        bp->safeTick = gameTick;
    }
    else
        onRim = true;

    // On a rim (the box on the ledge, the centre over the drop: slid there on
    // the brake) every way off starts over the drop, the way back onto the
    // ledge too. Braking each of them reversed the input every tick and the
    // bot twitched on the spot (E2L4's ledge 238 over the reactor pit, 17 s).
    // There a move back toward the last safe ground is never braked (the
    // brake's reversed input would push outward); any other move is judged
    // as usual, or by where it ends, past the box's reach, when no safe
    // ground is known nearby (waded far into slime, spawned on a rim).
    int32_t const sdx = bp->safePos.x - p->pos.x, sdy = bp->safePos.y - p->pos.y;
    bool const    safeNear   = onRim && klabs(sdx) < 512 && klabs(sdy) < 512 && klabs(bp->safePos.z - p->pos.z) < (48 << 8);
    auto const    firstProbe = [&](int32_t dx, int32_t dy) -> int32_t
    {
        if (!onRim)
            return 96;
        if (!safeNear)
            return 288;
        return (dx * sdx + dy * sdy > 0) ? 0 : 96;
    };

    // Ground the plan vouches for: the last stretch to the waypoint of a
    // planned walk at our own height. The build stood a player on that node
    // with the game's own box (163 units), which rests on a floor sprite up
    // to that far past its edge; the probe here is 32 wide and sees the drop,
    // so a probe on the line to the node and within the box's reach of it is
    // no danger. (Further back the straight line is not the plan's.) On
    // E4L11's platform 615, 628 units up, the take-off nodes for the jump
    // into window 405 stand 96 units past the sprite's edge: bots were
    // braked 170 units short of them and hopped on the spot.
    int32_t wdx = 0, wdy = 0, wlen = 0;
    if (bp->valid && bp->cur < bp->len && (bp->wp[bp->cur].linkType == NL_WALK || bp->wp[bp->cur].linkType == NL_CROUCH))
    {
        auto const n = &g_nav.nodes[bp->wp[bp->cur].node];
        if (klabs(n->pos.z - myFloor) < (24 << 8))
            wdx = n->pos.x - p->pos.x, wdy = n->pos.y - p->pos.y, wlen = Path_Dist2D(wdx, wdy);
    }
    // A planned walk along a rim: we stand on one and the waypoint is a rim
    // node too (both centres over the drop to the probe, both boxes on the
    // ledge). Every probe along that walk sees the drop, and the brake then
    // reversed the input on every tick, each way (E4L11's sky platform in
    // 399: a bot that came down on its west rim stood 270 units from the
    // corner node it takes off from for window 405, twitching, for 30 s).
    // The way toward the node is the plan's; past the node only while we
    // could still stop by it (stop3: three times the speed).
    bool const rimWalk = onRim && wlen > 0 && wlen <= 4096 && Path_DangerAt(p, p->pos.x + wdx, p->pos.y + wdy, myFloor, boots, planHurt);
    auto const planned = [&](int32_t ox, int32_t oy, int32_t stop3) -> bool
    {
        if (wlen <= 0 || wlen > 4096)
            return false;
        int32_t const along = (ox * wdx + oy * wdy) / wlen, across = klabs(ox * wdy - oy * wdx) / wlen;
        if (rimWalk && along > 0 && across * 2 < along)
            return along <= wlen || stop3 <= wlen + 32;
        return along >= 0 && along <= wlen && wlen - along < PLAYER_WALLDIST && across < 64;
    };

    // 1. Momentum: Duke slides a long way. If danger lies within our stopping
    //    distance along the current velocity, brake hard.
    int32_t const vx = p->vel.x >> 14, vy = p->vel.y >> 14;
    int32_t const speed = Path_Dist2D(vx, vy);
    int32_t const firstV = firstProbe(vx, vy);
    if (speed > 8 && firstV > 0)
    {
        int32_t const stopDist = max(min(speed * 3 + 96, 640), firstV);
        for (int32_t ahead = firstV; ahead <= stopDist; ahead += 96)
            if (!planned((vx * ahead) / speed, (vy * ahead) / speed, speed * 3)
                && Path_DangerAt(p, p->pos.x + (vx * ahead) / speed, p->pos.y + (vy * ahead) / speed, myFloor, boots, planHurt))
            {
                *fvel = -(vx * BOTPATH_MAXINPUT) / speed;
                *svel = -(vy * BOTPATH_MAXINPUT) / speed;
                return true;
            }
    }

    // 2. Requested direction: don't start moving towards danger.
    int32_t const len = Path_Dist2D(*fvel, *svel);
    int32_t const firstR = firstProbe(*fvel, *svel);
    if (len > 0 && !momentumOnly && firstR > 0)
        for (int32_t ahead = firstR; ahead <= 288; ahead += 96)
            if (!planned((*fvel * ahead) / len, (*svel * ahead) / len, INT32_MAX)
                && Path_DangerAt(p, p->pos.x + (*fvel * ahead) / len, p->pos.y + (*svel * ahead) / len, myFloor, boots, planHurt))
            {
                *fvel = *svel = 0;
                return true;
            }

    return false;
}

// ---- Reporting / debug ----------------------------------------------------

void BotPath_WriteJSON(FILE *f, int playerNum)
{
    auto const bp = &botPaths[playerNum];
    fprintf(f, ", \"plans\": %d, \"plansFailed\": %d, \"stuckEvents\": %d, \"goalsReached\": %d, \"goalsFailed\": %d, \"repaths\": %d", bp->plans, bp->plansFailed,
            bp->stuckEvents, bp->goalsReached, bp->goalsFailed, bp->repaths);
    fprintf(f, ", \"trips\": %d, \"tripsAbandoned\": %d, \"tripsSlow\": %d, \"tripPlanned\": %" PRId64 ", \"tripActual\": %" PRId64, bp->stats.trips,
            bp->stats.tripsAbandoned, bp->stats.tripsSlow, bp->stats.tripPlannedSum, bp->stats.tripActualSum);
    fprintf(f, ", \"avoids\": %d", bp->avoidEvents);
}

void BotPath_DrawOverhead(int32_t cposx, int32_t cposy, int32_t xvect, int32_t yvect, int32_t xvect2, int32_t yvect2)
{
    if (!bot_path_show || !g_nav.built)
        return;

    auto project = [&](int32_t wx, int32_t wy, int32_t *sx, int32_t *sy)
    {
        int32_t const ox = wx - cposx, oy = wy - cposy;
        *sx = dmulscale16(ox, xvect, -oy, yvect) + (xdim << 11);
        *sy = dmulscale16(oy, xvect2, ox, yvect2) + (ydim << 11);
    };

    for (int ALL_PLAYERS(i))
    {
        auto const bp = &botPaths[i];
        if (!g_player[i].isBot || !bp->valid)
            continue;

        int32_t    x1, y1, x2, y2;
        auto const p = g_player[i].ps;
        project(p->pos.x, p->pos.y, &x1, &y1);

        for (int32_t k = bp->cur; k < bp->len; k++)
        {
            auto const n = &g_nav.nodes[bp->wp[k].node];
            project(n->pos.x, n->pos.y, &x2, &y2);
            renderDrawLine(x1, y1, x2, y2, (k == bp->cur) ? 208 : 192);
            x1 = x2, y1 = y2;
        }
    }
}

void BotPath_RegisterCommands(void)
{
    static osdcvardata_t cvar_path_show = { "bot_path_show", "bot_path_show: draw bot paths on the 2D map", (void *)&bot_path_show, CVAR_INT, 0, 1 };
    OSD_RegisterCvar(&cvar_path_show, osdcmd_cvar_set);
}
