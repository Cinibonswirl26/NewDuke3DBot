//-------------------------------------------------------------------------
/*
Copyright (C) 2026 - NewDuke3DBot contributors

This file is part of NetDuke32.

NetDuke32 is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License version 2
as published by the Free Software Foundation.
*/
//-------------------------------------------------------------------------

// Bot navigation graph.
//
// Built once per map load, deterministically, on every peer: only map data
// is read, iteration order is fixed, and all math is integer. Nodes are
// floor sample points (about 128 units apart, plus extra samples inside
// doorways); links are typed moves between nearby nodes, each proven with
// the engine's own clipmove / getzrange (walks) or with BotSim (jumps).

#ifndef BOT_NAV_H
#define BOT_NAV_H

#include "compat.h"
#include "build.h"
#include <stdio.h>

#define NAV_GRID               128
#define NAV_LINK_RADIUS        200
#define NAV_PORTAL_LINK_RADIUS 288        // Doorway samples may link across thin sectors.
#define NAV_MAX_FLOATS         128
#define NAV_EYE_STAND          (40 << 8)  // PLAYER_ZOFF_NORMAL
// A jump up at least this high is near the most a player can do (84 units):
// the build proves it with something to spare (NAV_JUMP_HANDICAP) and the
// follower makes it only from the take-off node, the eye at rest.
#define NAV_TALL_JUMP          (72 << 8)
#define NAV_EYE_CROUCH         (18 << 8)  // Crouch equilibrium (40 - 2 * 11).
#define NAV_EYE_WADE           (17 << 8)  // ST1 water equilibrium.
#define NAV_EYE_SWIM           (16 << 8)
#define NAV_RUNSPEED           194  // Units per tick at full run (measured with bot_physics, Atomic CON friction 0xCFD0).
#define NAV_COST_SCALE         4    // Link cost units per game tick.

enum NavNodeFlags
{
    NNF_CROUCH     = 1 << 0,   // Only fits when crouching.
    NNF_WATER      = 1 << 1,   // ST1 (wading / above-water) sector.
    NNF_UNDERWATER = 1 << 2,   // ST2 sector.
    NNF_HAZARD     = 1 << 3,   // Damaging floor (slime, plasma, hurtrail).
    NNF_PORTAL     = 1 << 4,   // Extra sample placed next to a red wall.
    NNF_DOOR       = 1 << 5,   // Inside a door sector.
    NNF_LIFT       = 1 << 6,   // Inside an elevator / platform sector.
    NNF_SPAWN      = 1 << 7,   // Nearest node to a player spawn point.
    NNF_TELEPORTER = 1 << 8,   // Standing here triggers an SE7 teleporter pad.
    NNF_LIFTALT    = 1 << 9,   // On a lift, at its other (activated) height.
    NNF_DEADLY     = 1 << 10,  // Standing here fires a warp whose fall kills: nothing links here.
    NNF_FLOAT      = 1 << 11,  // On a floor an activator moves between two heights: its z follows the floor (BotNav_UpdateFloats).
    NNF_ORPHAN     = 1 << 15,  // No links at all: never a start or goal.
};

enum NavLinkType
{
    NL_WALK = 0,
    NL_CROUCH,
    NL_DROP,  // Walk off a ledge.
    NL_JUMP,  // Jump up onto a ledge (proven with BotSim).
    NL_SWIM,
    NL_DIVE,      // ST1 -> ST2 through an SE7 water warp (crouch).
    NL_SURFACE,   // ST2 -> ST1 through an SE7 water warp (jump).
    NL_TELEPORT,  // SE7 teleporter.
    NL_RIDE,      // Elevator / platform.
    NL_JETPACK,
    NL_NUMTYPES
};

enum NavLinkFlags
{
    NLF_DOOR        = 1 << 0,  // Crosses door sector link.sect; must be open (press Use).
    NLF_LOCKED      = 1 << 1,  // Door needs a key or switch.
    NLF_DAMAGE      = 1 << 2,  // Costs health (fall damage / hazard floor).
    NLF_LIFT        = 1 << 3,  // Crosses lift sector link.sect; must be at our height.
    NLF_PRESSJUMP   = 1 << 4,  // Hold jump to trigger (surface, jump-up transport).
    NLF_PRESSCROUCH = 1 << 5,  // Hold crouch to trigger (dive).
    NLF_LIFTALT     = 1 << 6,  // With NLF_LIFT: lift must be at its other height.
    NLF_BREAK       = 1 << 7,  // Through breakable wall sector link.sect (SE13): blow it open first.
    // On a jump link (the other bits mean nothing there): a long jump across
    // a lower floor, proven only from a standing start on the take-off node.
    NLF_STANDJUMP = NLF_PRESSJUMP,
};

// What sets off a group of breakable walls (SE13 with the same hitag).
typedef struct
{
    int16_t sprite;     // C-9 charge (SEENINE/OOZFILTER: any damage) or crack (CRACK1-4: explosives).
    int16_t hitag;
    uint8_t explosive;  // Needs an explosive hit (crack).
} NavBreakTrigger_t;

// Jetpack links store the fuel they need (jetpack ticks) in NavLink_t::damage.
#define NAV_JETPACK_RESERVE 120  // Never plan a flight that leaves less fuel than this.

typedef struct
{
    vec3_t   pos;  // x, y, floor z.
    int32_t  ceilz;
    int32_t  firstLink;
    int16_t  sect;
    uint16_t flags;
    uint16_t numLinks;
    int32_t  component;  // Strongly connected component id (static links).
    uint16_t spacing;    // Sampling grid spacing used in this node's sector.
} NavNode_t;

typedef struct
{
    int32_t  to;
    uint16_t cost;  // NAV_COST_SCALE units per tick of travel time.
    uint8_t  type;
    uint8_t  flags;
    int16_t  sect;    // Door / lift sector for NLF_DOOR / NLF_LIFT, else -1.
    int16_t  damage;  // Expected health loss.
} NavLink_t;

// A switch that unlocks something (wall or sprite with a lotag).
typedef struct
{
    vec3_t  pos;        // Wall midpoint / sprite position.
    int32_t standNode;  // Node to stand on while pressing it.
    // How far that node rests over (negative) its sector's floor with the map at rest: on a ledge beside it or on
    // a sprite. 0 when it stands on the floor, or where the build moved the floor.
    int32_t standOver;
    int16_t faceAngle;  // Angle to face from the stand node.
    int16_t lotag;
    int16_t wallNum, spriteNum;
    uint8_t keyBit;  // Access switch: ud.got_access bit needed (1 blue, 2 red, 4 yellow), else 0.
    uint8_t touch;   // TOUCHPLATE: fires when we stand in its sector, no Use.
    uint8_t shoot;   // Use cannot reach it from standNode: shoot it from there (a dip or hand switch).
    uint8_t comboCount;  // A switch of a combination: the group's size, its members from g_nav.comboMembers[comboFirst]; else 0.
    int16_t comboFirst;
    uint8_t dial;  // A four-position switch (MULTISWITCH): a press fires lotag + its position (0-3), then moves on one.
    uint8_t swim;  // Under water, over or under a floor-bound eye: swim to its height at standNode, then Use.
    // A switch on a floor that another switch moves (an SE31 with an activator): it can be pressed only with that
    // sector's floor at riserZ, where riserLotag takes it. riser: the sector, else -1.
    int16_t riser, riserLotag;
    int32_t riserZ;
} NavSwitch_t;

// Can a press of this switch fire LOTAG (a dial: at one of its positions)?
static inline bool BotNav_SwitchFires(NavSwitch_t const *sw, int32_t lotag)
{
    return sw->dial ? (lotag >= sw->lotag && lotag <= sw->lotag + 3) : sw->lotag == lotag;
}

// A switch of a combination: dip, tech and alien switches that share a lotag.
// A press toggles one, and fires the lotag only when every other one shows
// the picture its hitag asks for (0 the first, 1 the next; sector.cpp,
// activateswitch). The pressed one's own picture does not count.
typedef struct
{
    int16_t wallNum, spriteNum;
    int16_t basePic;    // DIPSWITCH, TECHSWITCH or ALIENSWITCH.
    int16_t navSwitch;  // Its index in g_nav.switches, -1 if it has none (no node to stand on).
} NavComboMember_t;

// A sector moved by a sector effector (SE0 rotating, SE6/SE14 subway, SE30
// train). Its nodes are kept at their current place each tick.
#define NAV_FRAME_HASH 2048
typedef struct
{
    int16_t  sprite, sect;
    int32_t  sx, sy, t3, floorz;  // Effector state at build time (sx, sy: effective centre).
    int32_t  firstNode, numNodes;
    vec3_t  *p0;                  // Build-time positions of the frame's nodes.
    int32_t *inner, numInner;     // Frame nodes linked to outside nodes...
    int32_t *outer, numOuter;     // ...and those outside nodes.
    int32_t  innerHead[NAV_FRAME_HASH], outerHead[NAV_FRAME_HASH];
    int32_t *innerNext, *outerNext;

    // Motion over the last tick: points turn by omega around (cx, cy), then
    // shift by (vx, vy). Used to predict where things will be.
    int32_t cx, cy, omega, vx, vy;
    int32_t lastT3, lastSx, lastSy;
    int32_t bx0, by0, bx1, by1;  // Bounding box of the inner nodes now.
} NavFrame_t;

typedef struct
{
    NavNode_t   *nodes;
    NavLink_t   *links;
    int32_t      numNodes, numLinks;
    int32_t      maxNodes, maxLinks;
    int32_t     *sectFirstNode;  // Nodes are stored grouped by sector.
    int32_t     *sectNumNodes;
    int32_t      linkTypeCount[NL_NUMTYPES];
    int32_t      buildMs;
    int32_t      numItems, numItemsReachable;
    int32_t      numSpawns, numSpawnsReachable;
    int32_t      mainComponent, mainComponentSize;
    int32_t     *liftZ[2];  // Per sector: lift floor at rest / activated, INT32_MIN if not a lift.
    int32_t     *liftCeil[2];
    int32_t      numLifts;
    NavSwitch_t *switches;
    int32_t      numSwitches;
    int16_t            floatSect[NAV_MAX_FLOATS];  // Sectors whose floor an activator moves, with standing room at both heights...
    int32_t            floatZ[NAV_MAX_FLOATS];     // ...and the floor height their NNF_FLOAT nodes stand at now.
    int32_t            numFloats;
    NavComboMember_t *comboMembers;  // Switch combinations, grouped by lotag (NavSwitch_t comboFirst).
    int32_t           numComboMembers;
    int16_t     *sectUnlockSwitch;  // Per sector: switch that toggles its lock, or -1.
    uint8_t     *sectRemote;        // Per sector: door that ignores Use (has an ACTIVATOR / MASTERSWITCH).
    int16_t     *sectRemoteLotag;   // ...and the lotag of the switches / touchplates that operate it.
    int16_t           *sectLockLotag;     // Per locked sector: the lotag of its ACTIVATOR(LOCKED); every switch with it works (0: none).
    int16_t     *sectField;         // Per sector: its force-field wall (a remote door with the wall's lotag), or -1.
    uint8_t           *sectSEDoor;        // Per sector: SE31/SE32 floor/ceiling mover that is shut in one of its two states (2: a fence door).
    int32_t           *sectFenceZ;        // Per sector, for a fence door: the floor height at which its fence is out of the way.
    uint8_t           *sectGate;          // Per sector: an ST30 bridge with no headroom at rest, in a group of such (built turned out).
    uint8_t           *sectOneShot;       // Per sector: room its SE31/SE32 movers take elsewhere once, for good (a MASTERSWITCH starts them).
    int32_t           *sectOneShotZ;      // ...its floor and ceiling once they have (2 per sector; the graph is built there).
    uint8_t     *sectSecretArea;    // Per sector: a secret sector (lotag 32767 at map load) or next to one.
    int16_t     *sectBreakTag;      // Per sector: hitag + 1 of its breakable-wall effector (SE13), or 0.
    int32_t     *sectBreakOpen;     // Per breakable sector: floor-ceiling gap once blown open.
    int32_t     *sectBreakFloor;    // Per breakable sector: floor height once blown open (the graph is built there).
    NavBreakTrigger_t *breakTriggers;
    int32_t      numBreakTriggers;
    int32_t     *secretNodes;       // A target node for each secret on the main component.
    uint8_t     *secretNeedsJet;    // Per secret target: only reachable by flying (jetpack links).
    uint8_t     *nodeFoot;          // Per node: reachable from a spawn without flying.
    uint8_t     *nodeTrap;          // Per node: cannot get back to the main component without flying.
    int16_t           *nodeShutBy;        // Per node: the sector of a lock that shuts it in and opens only from its other side, else -1.
    int32_t           *nodeShutGate;      // ...and the node just inside that lock.
    uint8_t     *linkLockFar;       // Bitmap per link: locked, and no switch that opens it is reachable from its start.
    int16_t           *linkSwing;         // Per link: the swing-door panel or ST30 bridge sector that stands across it when moved (-1: none); NULL without either.
    int16_t           *linkDoor2;         // Per door link, two each: further switch-operated doors that must be open too (the link crosses their face or ends within a player's width of it; -1: none); NULL without any.
    int32_t     *trapRegion;        // Per trap node: its region (strongly connected over walkable links), else -1.
    int32_t     *trapRegionSize;    // Per trap region: its node count...
    int32_t     *trapExitFuel;      // ...and the fuel of its cheapest jetpack flight out (INT32_MAX: none).
    int32_t      numTrapRegions;
    int32_t      numSecretNodes;
    NavFrame_t  *frames;
    int32_t      numFrames;
    int16_t     *sectFrame;   // Per sector: frame index or -1.
    int16_t     *nodeBorder;  // Per node: frame whose boundary it is on, or -1.
    uint32_t    *nodeOuterMask;  // Per fixed node: bit f set if it is an outer node of frame f (f < 32).
    int32_t      framesTick;  // gameTick of the last BotNav_UpdateFrames.
    uint8_t      built;
    uint32_t     generation;  // Changes with every build (per-map state keyed on it).
} NavGraph_t;

extern NavGraph_t g_nav;
extern int32_t    bot_nav_show;

void BotNav_RegisterCommands(void);
void BotNav_BuildForMap(void);
void BotNav_Free(void);
void BotNav_PrintStats(void);
void BotNav_WriteReportJSON(FILE *f);
void BotNav_WriteBotJSON(FILE *f, int playerNum);
void BotNav_DrawOverhead(int32_t cposx, int32_t cposy, int32_t xvect, int32_t yvect, int32_t xvect2, int32_t yvect2);

// Nearest node to a point (floor or eye height) in or around a sector.
// Returns -1 if nothing is within maxDist.
bool BotNav_IsBreakProp(int32_t spriteNum);  // A weak scripted prop: built as broken, shot when in the way.
bool BotNav_OnFoot(int32_t node);  // Reachable from a spawn without flying.
int32_t BotNav_NearestNode(vec3_t const *pos, int16_t sect, int32_t maxDist);
// Same, for a player standing at pos (feet): nodes above step height are a last resort.
int32_t BotNav_NearestNodeEx(vec3_t const *pos, int16_t sect, int32_t maxDist, bool standing, uint16_t excludeFlags = 0);
// The k best (up to 16) in order; returns how many were found.
int32_t BotNav_NearestNodesEx(vec3_t const *pos, int16_t sect, int32_t maxDist, bool standing, uint16_t excludeFlags, int32_t *out, int32_t k);
// The node from which a player standing (or swimming) gets an item at pos, or -1.
int32_t BotNav_ItemNode(vec3_t const *pos, int16_t sect);

// Fall model shared with the path planner: ticks spent falling and the
// expected damage (BOTSIM_DEATH_DAMAGE if lethal) for a drop of dropZ units.
int32_t BotNav_FlyEye(NavNode_t const *a, NavNode_t const *b);  // Eye height of a jetpack flight a -> b.
void BotNav_FallModel(int32_t dropZ, int32_t *ticks, int32_t *damage);

bool BotNav_IsPickup(int picnum);

// Secret areas, from the map at load time (the game clears the tag once
// someone has been in): the secret sector and the sectors next to it.
bool BotNav_IsSecretArea(int16_t sect);

// Breakable walls (SE13): sectors that open when a C-9 charge or crack with
// the same hitag is set off. Shut = still sealed and not yet triggered.
bool    BotNav_IsBreakable(int16_t sect);
int32_t BotNav_BreakHitag(int16_t sect);
bool    BotNav_BreakShut(int16_t sect);

// Short reason why two sectors' nodes are not linked (offline reports only:
// temporarily opens doors and restores them).
void BotNav_WhyReason(int32_t sa, int32_t sb, char *out, int32_t outSize);

// Puzzles: switch that unlocks a locked sector (-1 if none known), and the
// access card sprite for a key bit (-1 if none on the map).
int32_t BotNav_UnlockSwitch(int16_t sect);
int16_t BotNav_FieldWall(int16_t sect);
bool    BotNav_LockedLinkOk(int32_t link);  // Locked link: a switch for it is known and reachable from its start.

// Remote doors: door sectors that Use cannot open (P_CheckSectors ignores
// sectors holding an ACTIVATOR or MASTERSWITCH); a switch or touchplate with
// BotNav_RemoteLotag() operates them.
bool    BotNav_IsRemoteDoor(int16_t sect);

// SE doors: sectors whose SE31 (floor) / SE32 (ceiling) mover closes them in
// one of its two states. Always operated remotely (activators).
bool BotNav_IsSEDoor(int16_t sect);

// Moving sectors. UpdateFrames moves their nodes to where the sectors are now
// (once per game tick). NodeBuildPos is a node's position at build time.
void   BotNav_UpdateFrames(void);
vec3_t BotNav_NodeBuildPos(int32_t node);
int32_t BotNav_NodeFrame(int32_t node);
// Calls fn(other, dist) for every node across a frame boundary from `node`
// that will be within maxDist (2D) and a step in height `ahead` ticks from
// now, assuming the frame keeps moving as it did in the last tick.
template <typename F>
void BotNav_ForEachFramePartner(int32_t node, int32_t maxDist, int32_t ahead, F fn);
// Where a point of frame f will be after `ticks` (inverse with ticks < 0 is
// not exact for translation; use BotNav_FrameUnpredict).
vec2_t BotNav_FramePredict(int32_t f, vec2_t p, int32_t ticks);
vec2_t BotNav_FrameUnpredict(int32_t f, vec2_t q, int32_t ticks);
bool   BotNav_FrameMoving(int32_t f);
bool BotNav_SEDoorMoving(int16_t sect);
bool   BotNav_IsFenceDoor(int16_t sect);
bool   BotNav_FenceShut(int16_t sect);
bool   BotNav_GlassWall(int32_t w);
bool   BotNav_GlassNear(int16_t sect);
bool   BotNav_RiserUp(NavSwitch_t const *sw);
bool   BotNav_MoversMoving(int16_t sect);
// One-shot rooms: whether a sector is one, whether it has reached its final
// heights, and whether it is on its way there (movers running, or its
// MASTERSWITCH counting down).
bool BotNav_IsOneShot(int16_t sect);
bool BotNav_SteepFloor(int16_t sect);
void BotNav_UpdateFloats(void);
bool BotNav_OneShotDone(int16_t sect);
bool BotNav_OneShotMoving(int16_t sect);
// Swing doors (ST23): the door's SE11 sprite (-1: not a swing door), whether
// SE11 sprite i turns with it, and whether the door is turning or held still.
int16_t BotNav_SwingSE(int16_t sect);
bool    BotNav_SwingPartner(int32_t i, int16_t se);
bool    BotNav_SwingMoving(int16_t sect);
// Turning bridges (ST30): the sector's SE0 (-1: none), and whether the
// bridge is where it was at map load (turned back and down).
int16_t BotNav_BridgeSE(int16_t sect);
bool    BotNav_BridgeAtRest(int16_t sect);
// A gate: a bridge with no room under it at rest, which blocks the way
// there and opens it when turned out. The graph is built with gates out;
// open means turned out or on its way out (SE extra 1).
bool BotNav_IsGate(int16_t sect);
bool BotNav_GateOpen(int16_t sect);
// Is panel sector sect open or turning (or bridge sect out of its place),
// and which panel or bridge (if any) stands across link `link` when moved
// (-1: none)?
bool    BotNav_SwingInWay(int16_t sect);
int16_t BotNav_LinkSwing(int32_t link);
int16_t BotNav_LinkDoor2(int32_t link, int32_t which);
// Sliding doors (ST25): the door's SE15 sprite (-1: none, so not a door),
// and whether it is sliding either way.
int16_t BotNav_SlideSE(int16_t sect);
bool    BotNav_SlideMoving(int16_t sect);
// Star doors (ST9, ST26): shut while a middle point sits on the centre of
// the sector's points; moving while any of their walls is animating.
bool BotNav_IsStarDoor(int16_t sect);
bool BotNav_StarDoorShut(int16_t sect);
bool BotNav_StarDoorMoving(int16_t sect);
// Flat ST27 sectors (walls) whose SE20 pulls them back to open a passage
// beside them: out (open) once the SE20 has run all the way and stopped.
bool    BotNav_IsFlatStretch(int16_t sect);
int16_t BotNav_StretchSE(int16_t sect);
bool    BotNav_StretchOut(int16_t sect);
bool    BotNav_StretchMoving(int16_t sect);
int32_t BotNav_RemoteLotag(int16_t sect);
// A locked door's activator lotag: every switch with it toggles the lock,
// access switches too (0: not a locked door).
int32_t BotNav_LockLotag(int16_t sect);
int32_t BotNav_KeyCardSprite(uint8_t keyBit);

// Lifts: is sector `sect` a lift, and is it resting at level 0 / 1?
bool BotNav_IsLift(int16_t sect);
bool BotNav_LiftAt(int16_t sect, int32_t level);

// Can a standing player at eyePos (in sect) walk straight to node `to`?
// *maxDrop receives the largest drop on the way.
// blockedByPlayer (optional): the walk failed only because a player stands in the way.
// feetZ (optional): the floor the player stands on, if known.
// crouched: set when only a crouched walk gets there.
// doorSect: a door sector the walk enters or passes, else -1.
// hazard: the walk crosses a hurting floor, or its rim with only the box on it.
bool BotNav_CanWalkTo(vec3_t const *eyePos, int16_t sect, int32_t to, int32_t *maxDrop, bool *blockedByPlayer = NULL, int32_t feetZ = INT32_MIN,
                      bool *crouched = NULL, int16_t *doorSect = NULL, bool *hazard = NULL);

// Random node in the main component (for roaming), using the caller's seed.
int32_t BotNav_RandomNode(int32_t *seed);
int32_t BotNav_RandomTrapNode(int32_t *seed, int32_t region);  // A node of trap region `region`.
int32_t BotNav_TrapRegion(int32_t node);                          // A trap node's region, else -1.
int32_t BotNav_TrapExitFuel(int32_t region);                      // Cheapest flight out of it (INT32_MAX: none).
bool    BotNav_IsTrap(int32_t node);
int16_t BotNav_ShutBy(int32_t node);
int32_t BotNav_ShutGate(int32_t node);

int32_t BotNav_FrameHashKey(int32_t x, int32_t y);

template <typename F>
void BotNav_ForEachFramePartnerIn(int32_t fi, int32_t node, int32_t maxDist, int32_t ahead, F fn);

template <typename F>
void BotNav_ForEachFramePartner(int32_t node, int32_t maxDist, int32_t ahead, F fn)
{
    if (!g_nav.nodeBorder || g_nav.nodeBorder[node] < 0)
        return;
    int32_t const own = BotNav_NodeFrame(node);
    if (own >= 0)
    {
        BotNav_ForEachFramePartnerIn(own, node, maxDist, ahead, fn);
        return;
    }
    // A fixed node can border several moving sectors (portal samples border
    // every train): try each frame it is an outer node of.
    uint32_t const mask = g_nav.nodeOuterMask[node];
    for (int32_t fi = 0; fi < g_nav.numFrames && (mask >> fi); fi++)
        if (mask & (1u << fi))
            BotNav_ForEachFramePartnerIn(fi, node, maxDist, ahead, fn);
}

// Whether a wall of train fi's sector that a player cannot pass (solid, or
// blocking) lies between two points.
bool BotNav_FrameWallBetween(int32_t fi, int32_t x1, int32_t y1, int32_t x2, int32_t y2);
// Whether fixed node `to` is in the clip band of a wall of a train standing
// there, or the way to it from fixed node `from` (-1: none) crosses one.
bool BotNav_TrainBlocks(int32_t from, int32_t to);

template <typename F>
void BotNav_ForEachFramePartnerIn(int32_t fi, int32_t node, int32_t maxDist, int32_t ahead, F fn)
{
    auto const     f      = &g_nav.frames[fi];
    auto const     n      = &g_nav.nodes[node];
    bool const     inside = (BotNav_NodeFrame(node) == fi);
    if (!inside && BotNav_NodeFrame(node) >= 0)
        return;
    int32_t const *head   = inside ? f->outerHead : f->innerHead;
    int32_t const *next   = inside ? f->outerNext : f->innerNext;
    int32_t const *list   = inside ? f->outer : f->inner;

    // Compare in "now" coordinates of the hashed side: a frame node moves to
    // FramePredict(ahead); a fixed node meets the frame point that will be there.
    // Trains: only step on or off while they stand still (docked). Turning
    // sectors move predictably: meet them where they will be.
    bool const translating = (f->vx | f->vy) != 0;
    if (translating)
        return;
    vec2_t q = { n->pos.x, n->pos.y };
    if (ahead > 0 && BotNav_FrameMoving(fi))
        q = inside ? BotNav_FramePredict(fi, q, ahead) : BotNav_FrameUnpredict(fi, q, ahead);
    if (!inside && (q.x < f->bx0 - maxDist || q.x > f->bx1 + maxDist || q.y < f->by0 - maxDist || q.y > f->by1 + maxDist))
        return;  // Nowhere near the moving sector.

    for (int32_t cy = -1; cy <= 1; cy++)
        for (int32_t cx = -1; cx <= 1; cx++)
        {
            int32_t const key = BotNav_FrameHashKey(q.x + cx * 256, q.y + cy * 256);
            for (int32_t e = head[key]; e >= 0; e = next[e])
            {
                auto const    m  = &g_nav.nodes[list[e]];
                int32_t const dx = m->pos.x - q.x, dy = m->pos.y - q.y;
                if (klabs(dx) > maxDist || klabs(dy) > maxDist || klabs(m->pos.z - n->pos.z) > (20 << 8))
                    continue;
                int32_t const d = ksqrt((uint32_t)(dx * dx + dy * dy));
                if (d <= maxDist && !BotNav_FrameWallBetween(fi, n->pos.x, n->pos.y, m->pos.x, m->pos.y) && !BotNav_TrainBlocks(-1, inside ? list[e] : node))
                    fn(list[e], d);
            }
        }
}

#endif
