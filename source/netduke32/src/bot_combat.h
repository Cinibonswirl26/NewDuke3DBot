//-------------------------------------------------------------------------
/*
Copyright (C) 2026 - NewDuke3DBot contributors

This file is part of NetDuke32.

NetDuke32 is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License version 2
as published by the Free Software Foundation.
*/
//-------------------------------------------------------------------------

// Bot combat: who to fight, which weapon, aiming and firing, and how to move
// in a fight. Runs inside the game tick on every peer, so it is integer-only
// and deterministic, reads only synchronized game state, and draws random
// numbers only from the bot's own seed.

#ifndef BOT_COMBAT_H
#define BOT_COMBAT_H

#include "compat.h"
#include "build.h"
#include "player.h"

// What one tick's thinking has found out, passed between the steps of
// DukeBot_GetInput.
typedef struct
{
    DukePlayer_t *goalp;  // The player we fight (ourselves when nobody).
    spritetype   *gpSpr;
    int32_t       gpDist;
    int32_t       moveFlags, combatFlags;  // BOT_MOVE_*, BOT_COMBAT_*.
    int32_t       faceAngle;               // Where to turn.
    bool          seePlayer;               // goalp is in sight.
    bool          prioritizeItems;         // Low on health or ammo: items before fighting.
    bool          combatMove;              // Combat sets our movement (navigation stands aside).
    bool          blastWeaponSwitch;       // Navigation is switching weapons to blow open a wall.
    bool          dodging;
    int32_t       navWeapon;  // Weapon navigation wants (to blow open a wall), or -1.
    bool          aimSnap;    // Turn straight to faceAngle (aiming), not eased in.
} BotTick_t;

void BotCombat_ResetAll(void);
void BotCombat_Reset(int snum);
void BotCombat_Tick(void);
void BotCombat_Perceive(int snum, BotTick_t *t);
void BotCombat_Fight(int snum, BotTick_t *t, input_t *syn);
void BotCombat_Evade(int snum, BotTick_t *t, input_t *syn);
void BotCombat_Inventory(int snum, BotTick_t *t, input_t *syn);
bool BotCombat_HeldShot(int snum, int32_t *ang, int32_t *horiz);  // A rocket is about to leave: hold this aim.

#endif
