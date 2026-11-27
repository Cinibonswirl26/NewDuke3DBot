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
#define NAV_EYE_STAND          (40 << 8)  // PLAYER_ZOFF_NORMAL
#define NAV_EYE_CROUCH         (18 << 8)  // Crouch equilibrium (40 - 2 * 11).
#define NAV_EYE_WADE           (17 << 8)  // ST1 water equilibrium.
#define NAV_EYE_SWIM           (16 << 8)
#define NAV_RUNSPEED           194  // Units per tick at full run (measured with bot_physics, Atomic CON friction 0xCFD0).
#define NAV_COST_SCALE         4    // Link cost units per game tick.

enum NavNodeFlags
{
    NNF_CROUCH     = 1 << 0,  // Only fits when crouching.
    NNF_WATER      = 1 << 1,  // ST1 (wading / above-water) sector.
    NNF_UNDERWATER = 1 << 2,  // ST2 sector.
    NNF_HAZARD     = 1 << 3,  // Damaging floor (slime, plasma, hurtrail).
    NNF_PORTAL     = 1 << 4,  // Extra sample placed next to a red wall.
    NNF_DOOR       = 1 << 5,  // Inside a door sector.
    NNF_LIFT       = 1 << 6,  // Inside an elevator / platform sector.
    NNF_SPAWN      = 1 << 7,  // Nearest node to a player spawn point.
    NNF_TELEPORTER = 1 << 8,  // Standing here triggers an SE7 teleporter pad.
    NNF_LIFTALT    = 1 << 9,  // On a lift, at its other (activated) height.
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
};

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
    int16_t faceAngle;  // Angle to face from the stand node.
    int16_t lotag;
    int16_t wallNum, spriteNum;
    uint8_t keyBit;  // Access switch: ud.got_access bit needed (1 blue, 2 red, 4 yellow), else 0.
    uint8_t touch;   // TOUCHPLATE: fires when we stand in its sector, no Use.
} NavSwitch_t;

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
    int16_t     *sectUnlockSwitch;  // Per sector: switch that toggles its lock, or -1.
    uint8_t     *sectRemote;        // Per sector: door that ignores Use (has an ACTIVATOR / MASTERSWITCH).
    int16_t     *sectRemoteLotag;   // ...and the lotag of the switches / touchplates that operate it.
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
int32_t BotNav_NearestNode(vec3_t const *pos, int16_t sect, int32_t maxDist);
// Same, for a player standing at pos (feet): nodes above step height are a last resort.
int32_t BotNav_NearestNodeEx(vec3_t const *pos, int16_t sect, int32_t maxDist, bool standing, uint16_t excludeFlags = 0);

// Fall model shared with the path planner: ticks spent falling and the
// expected damage (BOTSIM_DEATH_DAMAGE if lethal) for a drop of dropZ units.
void BotNav_FallModel(int32_t dropZ, int32_t *ticks, int32_t *damage);

bool BotNav_IsPickup(int picnum);

// Puzzles: switch that unlocks a locked sector (-1 if none known), and the
// access card sprite for a key bit (-1 if none on the map).
int32_t BotNav_UnlockSwitch(int16_t sect);

// Remote doors: door sectors that Use cannot open (P_CheckSectors ignores
// sectors holding an ACTIVATOR or MASTERSWITCH); a switch or touchplate with
// BotNav_RemoteLotag() operates them.
bool    BotNav_IsRemoteDoor(int16_t sect);
int32_t BotNav_RemoteLotag(int16_t sect);
int32_t BotNav_KeyCardSprite(uint8_t keyBit);

// Lifts: is sector `sect` a lift, and is it resting at level 0 / 1?
bool BotNav_IsLift(int16_t sect);
bool BotNav_LiftAt(int16_t sect, int32_t level);

// Can a standing player at eyePos (in sect) walk straight to node `to`?
// *maxDrop receives the largest drop on the way.
bool BotNav_CanWalkTo(vec3_t const *eyePos, int16_t sect, int32_t to, int32_t *maxDrop);

// Random node in the main component (for roaming), using the caller's seed.
int32_t BotNav_RandomNode(int32_t *seed);

#endif
