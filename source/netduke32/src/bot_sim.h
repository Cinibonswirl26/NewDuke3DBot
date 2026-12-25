//-------------------------------------------------------------------------
/*
Copyright (C) 2026 - NewDuke3DBot contributors

This file is part of NetDuke32.

NetDuke32 is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License version 2
as published by the Free Software Foundation.
*/
//-------------------------------------------------------------------------

// BotSim: a side-effect-free replica of the player movement physics in
// P_ProcessInput (player.cpp). Used by the navigation code to prove that
// jumps, drops and jetpack flights actually work, and to predict where a
// bot will land. It never plays sounds, fires CON events, spawns sprites or
// writes to any synchronized game state, so it is safe to call from bot
// code that runs on every peer.
//
// Everything is integer math. Keep it that way: bot code runs inside the
// lockstep game tick on all peers.

#ifndef BOT_SIM_H
#define BOT_SIM_H

#include "compat.h"
#include "build.h"

typedef struct
{
    vec3_t  pos;  // Same convention as DukePlayer_t::pos (eye position).
    vec3_t  vel;  // vel.x/vel.y in clipmove units (<<14), vel.z per tick.
    int32_t runspeed;
    int32_t fallDamage;  // Predicted fall damage accumulated (1000 = death).
    int16_t sect;
    int16_t jumping_counter;
    int16_t jetpack_fuel;
    int16_t hard_landing;
    uint8_t jumping_toggle;
    uint8_t on_ground;
    uint8_t falling_counter;
    uint8_t jetpack_on;
    uint8_t shrunk;
    uint8_t steroids;  // Steroids active (doubles speed when not using jetpack).
    uint8_t spritebridge;
    uint8_t lastLotag;  // Effective sector lotag used in the last step.
    // Taken off the upward speed once, on the tick a jump leaves the ground
    // for good: a jump tested with it has that much to spare 6 times over at
    // its peak (Nav_TestJumpInner). 0 for a true replica.
    uint8_t jumpHandicap;
} BotSimState;

typedef struct
{
    int32_t  fvel, svel;  // World-space velocity request, like input_t.
    uint32_t bits;        // SK_JUMP / SK_CROUCH / SK_JETPACK bits are honoured.
} BotSimInput;

#define BOTSIM_DEATH_DAMAGE 1000

// Snapshot a real player into a sim state.
void BotSim_FromPlayer(int playerNum, BotSimState *st);

// Advance one game tick. Returns the clipmove result (0 = free move,
// 32768|wall = hit wall, 49152|sprite = hit sprite), or -1 if the state
// left the map (no sector).
int32_t BotSim_Step(BotSimState *st, BotSimInput const *in);

// Toggle the jetpack the way the inventory key does (used by plans that
// switch the jetpack on/off). Returns false if there is no fuel.
bool BotSim_ToggleJetpack(BotSimState *st);

#endif
