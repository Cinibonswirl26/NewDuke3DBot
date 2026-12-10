//-------------------------------------------------------------------------
/*
Copyright (C) 2026 - NewDuke3DBot contributors

This file is part of NetDuke32.

NetDuke32 is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License version 2
as published by the Free Software Foundation.
*/
//-------------------------------------------------------------------------

// Bot debugging and automated test harness.
//
// Nothing here may influence game state: it only observes. It is safe to
// use in netgames, but output is local to the machine running it.
//
// Console commands:
//   bot_navtest <ticks> [file]   run <ticks> game ticks, write a JSON report, quit
//   bot_simtest <0|1>            compare BotSim one-step predictions with the engine
//   bot_trace <player> [file]    write a per-tick CSV trace of a player (-1 = off)
//   bot_stats                    print current bot metrics to the console

#ifndef BOT_DEBUG_H
#define BOT_DEBUG_H

#include "compat.h"

extern int32_t bot_debug;
extern int32_t bot_turbo;
extern int32_t bot_testGoalSect;  // bot_goto (offline tests only).
extern int32_t bot_seed;          // Offline tests only: shifts the bots' random seeds.
extern int32_t bot_ab;            // Offline tests only: 1 = odd-numbered bots use the baseline combat code, 2 = all do.
extern int32_t bot_watch;         // Offline only: the local player is a bot too (watch mode).

void BotDebug_RegisterCommands(void);
void BotDebug_MapLoaded(void);
void BotDebug_PrePlayerInput(int playerNum);
void BotDebug_PostPlayerInput(int playerNum);
void BotDebug_EndTick(void);
void BotDebug_FrameDrawn(void);  // bot_clip: a drawn frame, before it is shown.
void BotDebug_AddThinkTime(int playerNum, uint64_t perfTicks);
void BotDebug_PlayerHit(int victim, int attackerSprite, int picnum, int damage);
// The goal a bot heads for this tick, for the FLIP line (back to a goal it just left; observation only).
void BotDebug_NoteGoal(int playerNum, int32_t goalId, int ctx);
// A splash weapon's fire decision, for the DEATH line of a self-kill (observation only).
void BotDebug_NoteShot(int playerNum, int weapon, int impact, int aimDist, int targetDist, int hitKind, int closing);
bool BotDebug_Watching(void);  // Watch mode: the view may follow any player.

#endif
