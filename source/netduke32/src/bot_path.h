//-------------------------------------------------------------------------
/*
Copyright (C) 2026 - NewDuke3DBot contributors

This file is part of NetDuke32.

NetDuke32 is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License version 2
as published by the Free Software Foundation.
*/
//-------------------------------------------------------------------------

// Path planning (A* over the nav graph) and path following (turning a path
// into movement input). Runs inside the game tick on every peer, so it is
// integer-only and deterministic: ties are broken by node index, no
// wall-clock budgets, and per-bot randomness comes from the bot's own seed.

#ifndef BOT_PATH_H
#define BOT_PATH_H

#include "compat.h"
#include "build.h"
#include <stdio.h>

#define BOTPATH_MAXLEN    512
#define BOTPATH_MAXBAD    8
#define BOTPATH_BLASTGIVEUPS 4  // One trigger can seal several walls (E2L8 726: two).
#define BOTPATH_MAXEXPAND 40000

typedef struct
{
    int32_t node;
    uint8_t linkType;  // Link used to arrive at this node.
    uint8_t linkFlags;
    int16_t linkSect;
} BotWaypoint_t;

// Trip statistics (observation only, never read by decisions).
typedef struct
{
    int32_t trips, tripsAbandoned, tripsSlow;
    int64_t tripPlannedSum, tripActualSum;  // Ticks, over completed trips planned in full.
} BotPathStats_t;

typedef struct
{
    BotWaypoint_t wp[BOTPATH_MAXLEN];
    int32_t       len;  // Number of waypoints; wp[0] is the start node.
    int32_t       cur;  // Index of the waypoint we are heading to.

    vec3_t  goalPos;
    int16_t goalSect;
    int32_t goalNode;
    uint8_t valid;
    uint8_t partial;  // The path ends near the goal, not at it: the search hit its budget or never reached the goal.
    uint8_t onFrame;  // Path crosses a moving sector.

    int32_t planTick;      // Game tick of the last plan.
    int32_t progressDist;  // Best distance to the current waypoint so far.
    int32_t progressTick;  // Tick at which progressDist last improved.

    int32_t badFrom[BOTPATH_MAXBAD], badTo[BOTPATH_MAXBAD], badUntil[BOTPATH_MAXBAD];

    int32_t failGoalNode;  // Last goal node we could not path to...
    int32_t failUntil;     // ...and when we may try it again.
    uint8_t noWay;         // The last plan searched the graph and found no way (not just no start node).
    uint8_t unreached;     // The last plan searched all it could and never reached the goal (a partial path to the closest node).

    int32_t detourSwitch;  // Switch we are going to press (-1 = none)...
    int16_t detourSect;    // ...to unlock this sector...
    int32_t detourUntil;   // ...giving up at this tick.
    uint8_t detourRiser;   // The detour's switch stands on a riser not in place: on the way to the riser's own switch.
    uint8_t detourRescue;  // The detour was found by Path_InnerLock: if it finds no way either, give up (two doors whose switches are each behind the other, E3L6 7 and 10).
    int16_t detourRepeatSect;  // Locked sector we opened with a switch but have not got through yet...
    int16_t detourRepeats;     // ...how many times in a row.
    uint8_t finalCredited;     // The link into the path's last node has been credited.
    int16_t giveUpSect[4];     // Locked sectors whose switch we failed to use...
    int32_t giveUpUntil[4];    // ...each avoided until this tick.

    int16_t blastSect;     // Breakable wall we are blowing open (-1 = none)...
    int16_t blastSprite;   // ...the charge or crack we shoot at...
    int16_t blastWeapon;   // ...with this weapon (-1: any gun we hold)...
    int32_t blastNode;     // ...from this node...
    int32_t blastMinDist;  // ...at least this far from it...
    int32_t blastUntil;    // ...giving up at this tick.
    int32_t blastSafeNode;                           // A pipebomb thrown at a crack: where we wait out its blast (-1: not chosen yet)...
    int16_t blastBomb;                               // ...and the bomb (-1: not thrown yet).
    uint8_t blastRepicks;                            // Times the place to wait in turned out to be in its sight.
    int32_t blastSettleUntil;                        // The trigger went off: wait for what it sets off until this tick (-1: not yet).
    int16_t blastGiveUpSect[BOTPATH_BLASTGIVEUPS];   // Breakable walls we could not open...
    int32_t blastGiveUpUntil[BOTPATH_BLASTGIVEUPS];  // ...left alone until these ticks.

    int16_t fanSprite;     // Fan in our way that we are shooting...
    int32_t fanUntil;      // ...until this tick (none once it has passed)...
    int32_t fanRestUntil;  // ...then leave fans alone until this tick.
    int32_t fanDist;       // How far off it was when we took aim (one that a conveyor carries off is let go).
    int16_t glassWall1;    // A pane of glass in our way that we are shooting instead of a fan: its wall + 1, else 0.

    int16_t warpCur;   // The waypoint whose fall-in warp we have set out for from its start node...
    int32_t warpTick;  // ...in the plan made at this tick.

    vec3_t  safePos;  // Last position where we stood on safe ground.
    int32_t safeTick;

    int32_t jumpHold;  // Ticks left holding jump.
    vec3_t  flyPos;    // Where a jetpack flight last counted as progress.
    int32_t crouchHold;
    int32_t useCooldown;
    int32_t stuckJumps;
    int32_t avoidSide;   // Feelers: passing an obstacle ahead on this side (-1/+1, 0: none)...
    int32_t avoidUntil;  // ...until this tick.

    // Statistics.
    int32_t plans, plansFailed, stuckEvents, goalsReached, goalsFailed, repaths;
    int32_t avoidEvents;  // Feelers steered around something ahead.
    int32_t repathTick;     // Last off-path check.

    // Current trip (statistics only).
    BotPathStats_t stats;
    vec3_t         tripGoal;
    int32_t        tripStart, tripPlanned;
    uint8_t        tripActive, tripComplete;
    int32_t        goalId, tripGoalId;  // Caller's goal identity (BotPath_SetGoalId).
    uint8_t repathPending;  // The next plan continues the same trip.
    int32_t repathStreak;   // Repaths without getting closer to the goal...
    int32_t repathBestDist; // ...since we were this close.
    uint8_t progressSoft;   // progressDist is unset: next distance is a baseline, not progress.
    int32_t liftWaitStart;  // Tick we began waiting for (or riding) a lift...
    int32_t liftWaitLast;   // ...and the last tick we were still at it.
    int32_t        swingWaitStart, swingWaitLast;  // The same for keeping clear of a turning swing door.
    int32_t        switchWaitLast;                 // The last tick we stood at a detour's switch (the stuck split only).
    vec2_t         standStallPos;                  // On a switch detour: where the bot last stood, and since when
    int32_t        standStallTick;                 // (held up short of the stand node, it presses from there).
    int32_t        standStallSeen;                 // The last tick that looked.
    uint8_t        planShrunk;                     // The bot was shrunk when this path was planned.

    int32_t lastCallTick;  // Last tick MoveTo ran (combat skips it).
    uint32_t routeSeed;    // This life's route bias (BotPath_NewLife; 0: none).

    int32_t startNode, startTick;  // Cached search start (Path_BotNode)...
    int16_t startSect;
    vec3_t  startPos;              // ...and where the bot was.

    // Debug only (bot_debug STUCK lines); never read by decisions.
    int32_t lastGap, lastGapTick;
    vec2_t  posRing[8];
    uint8_t dbgCtx;  // Set by dukebot before MoveTo: see BOTPATH_CTX_*.
    uint8_t dbgPrevCtx;
    int32_t dbgPrevFvel, dbgPrevSvel;
    int32_t dbgUses, dbgUseVetoes;
} BotPath_t;

#define BOTPATH_CTX_COMBAT  1  // Fighting near the item we head for.
#define BOTPATH_CTX_STRAFE  2
#define BOTPATH_CTX_DODGE   4
#define BOTPATH_CTX_SEE     8
#define BOTPATH_CTX_LEDGE   16  // Ledge guard changed our velocity.
#define BOTPATH_CTX_ITEM    32
#define BOTPATH_CTX_ROAM    64

typedef struct
{
    int32_t  fvel, svel;  // World-space velocity request.
    uint32_t bits;        // SK_JUMP / SK_CROUCH / SK_OPEN / SK_JETPACK.
    int32_t  faceAngle;   // Angle the bot would like to look at (-1 = don't care).
    uint8_t  faceUse;     // faceAngle is for a Use press: it beats combat aim.
    int32_t  waypointDist;
    uint8_t  arrived;  // Reached the goal.
    uint8_t  failed;   // No path to the goal.

    // Blowing open a breakable wall: shoot at aimSprite (centre at aimZ).
    uint8_t fire;
    int16_t aimSprite;
    int16_t aimWall;  // With no aimSprite: shoot at this wall (a pane of glass) at aimX, aimY, else -1.
    int32_t aimX, aimY;
    int32_t aimZ;
    int16_t wantWeapon;  // Weapon to switch to (-1: keep).
    uint8_t detonate;    // Out of our pipebombs' blast: set them off (fire, holding the detonator).
} BotMove_t;

extern BotPath_t botPaths[MAXPLAYERS];

// Free distance along angle `ang` from the bot at knee height (over steps), capped at maxDist.
int32_t BotPath_FeelerDist(int playerNum, int32_t ang, int32_t maxDist);
extern int32_t   bot_path_show;

void BotPath_Reset(int playerNum);
void BotPath_NewLife(int playerNum, uint32_t routeSeed);  // A new life: a new route bias from the bot's seed.
void BotPath_ResetAll(void);

// Plan a path for a bot to a world position. Returns false if unreachable.
bool BotPath_Plan(int playerNum, vec3_t const *goal, int16_t goalSect);

// Keep heading to `goal`: replans when needed, follows the path, handles
// jumps / crouches / doors / stuck recovery. Fills `out`.
void BotPath_MoveTo(int playerNum, vec3_t const *goal, int16_t goalSect, BotMove_t *out);

// What the next MoveTo goal is, for trip statistics only: an item sprite
// index, BOTPATH_GOAL_ROAM + node, or BOTPATH_GOAL_PLAYER + player.
#define BOTPATH_GOAL_ROAM   (1 << 20)
#define BOTPATH_GOAL_PLAYER (2 << 20)
void BotPath_SetGoalId(int playerNum, int32_t goalId);

// Travel cost (NAV_COST_SCALE units per tick) from a bot to a point, or -1.
// Uses a bounded search; cheap enough for a handful of calls per think.
int32_t BotPath_EstimateCost(int playerNum, vec3_t const *goal, int16_t goalSect, int32_t maxExpand);

// Dijkstra from the bot's position over at most maxExpand nodes. Afterwards
// BotPath_CostToNode() returns the travel cost to any reached node, or -1.
// Valid until the next search of any kind.
bool    BotPath_CostField(int playerNum, int32_t maxExpand);
int32_t BotPath_CostToNode(int32_t node);
// Did the last cost field reach every node it could (not stopped by its
// budget)? Then a node it did not reach cannot be reached now.
bool BotPath_CostFieldComplete(void);

// Is locked or remote door SECT shut now (a lock a bot must open first)? The
// nav build asks it once at load, for the locks that stand open at the start.
bool BotPath_SectorLockedShut(int16_t sect);
bool BotPath_OpenLock(int playerNum, int16_t sect);
bool BotPath_LockBeingOpened(int16_t sect);
int  BotPath_DebugGaveUp(int playerNum);

// Safety net for any movement not planned by the follower (combat strafing,
// dodging): cancels velocity that would carry the bot off a deadly ledge or
// onto a damaging floor. Returns true if it changed the velocity.
bool BotPath_LedgeGuard(int playerNum, int32_t *fvel, int32_t *svel, bool momentumOnly = false);

// True while the bot is executing a planned jetpack flight.
bool BotPath_UsingJetpack(int playerNum);

void BotPath_WriteJSON(FILE *f, int playerNum);
void BotPath_DrawOverhead(int32_t cposx, int32_t cposy, int32_t xvect, int32_t yvect, int32_t xvect2, int32_t yvect2);
void BotPath_RegisterCommands(void);

#endif
