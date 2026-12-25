//-------------------------------------------------------------------------
/*
Copyright (C) 2026 - NewDuke3DBot contributors

This file is part of NetDuke32.

NetDuke32 is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License version 2
as published by the Free Software Foundation.
*/
//-------------------------------------------------------------------------

// See bot_sim.h. Mirrors the movement subset of P_ProcessInput, in the same
// order, so a single step matches the engine as closely as possible:
//   getzrange -> updatesector/pushmove -> vertical physics (water / jetpack /
//   ground+jump+fall) -> horizontal accel + friction -> clipmove -> pushmove.
// Not modelled: CON events, sounds, footprints, weapon/kick halts, damage
// application (fall damage is only *predicted*), SE7 warping, TROR water.

#include "duke3d.h"
#include "bot_sim.h"

void BotSim_FromPlayer(int playerNum, BotSimState *st)
{
    auto const p   = g_player[playerNum].ps;
    auto const spr = &sprite[p->i];

    Bmemset(st, 0, sizeof(BotSimState));

    st->pos             = p->pos;
    st->vel             = p->vel;
    st->sect            = p->cursectnum;
    st->runspeed        = p->runspeed;
    st->jumping_counter = p->jumping_counter;
    st->jumping_toggle  = p->jumping_toggle;
    st->on_ground       = p->on_ground;
    st->falling_counter = p->falling_counter;
    st->jetpack_on      = p->jetpack_on;
    st->jetpack_fuel    = p->inv_amount[GET_JETPACK];
    st->hard_landing    = p->hard_landing;
    st->shrunk          = (spr->yrepeat < 32);
    st->steroids        = (p->inv_amount[GET_STEROIDS] > 0 && p->inv_amount[GET_STEROIDS] < 400);
    st->spritebridge    = p->spritebridge;
}

bool BotSim_ToggleJetpack(BotSimState *st)
{
    if (st->jetpack_fuel <= 0)
        return false;

    st->jetpack_on = !st->jetpack_on;

    if (!st->jetpack_on)
    {
        st->hard_landing = 0;
        st->vel.z        = 0;
    }

    return true;
}

static void BotSim_PredictLanding(BotSimState *st, int32_t lotag)
{
    if (lotag == ST_1_ABOVE_WATER)
        return;

    if (st->falling_counter > 62)
        st->fallDamage = BOTSIM_DEATH_DAMAGE;
    else if (st->falling_counter > 9)
        st->fallDamage += st->falling_counter - 1;  // Engine: falling_counter - (krand() & 3); assume a typical roll.
}

int32_t BotSim_Step(BotSimState *st, BotSimInput const *in)
{
    if ((unsigned)st->sect >= (unsigned)numsectors)
        return -1;

    uint32_t const bits   = in->bits;
    bool const     jump   = TEST_SYNC_KEY(bits, SK_JUMP);
    bool const     crouch = TEST_SYNC_KEY(bits, SK_CROUCH);
    int32_t const  shrunk = st->shrunk;

    int32_t lotag = sector[st->sect].lotag;

    st->spritebridge = 0;

    int32_t ceilZ, highZhit, floorZ, lowZhit;
    getzrange(&st->pos, st->sect, &ceilZ, &highZhit, &floorZ, &lowZhit, 163L, CLIPMASK0);

    int32_t trueCeilZ, trueFloorZ;
    yax_getzsofslope(st->sect, st->pos.x, st->pos.y, &trueCeilZ, &trueFloorZ);

    int32_t const trueFloorDist = klabs(st->pos.z - trueFloorZ);

    if ((lowZhit & 49152) == 16384 && lotag == ST_1_ABOVE_WATER && trueFloorDist > PHEIGHT + (16 << 8))
        lotag = 0;

    if (highZhit >= 0 && (highZhit & 49152) == 49152)
    {
        int const hs = highZhit & (MAXSPRITES - 1);
        if (sprite[hs].statnum == STAT_ACTOR && sprite[hs].extra >= 0)
            ceilZ = trueCeilZ;
    }

    if (lowZhit >= 0 && (lowZhit & 49152) == 49152)
    {
        int const ls = lowZhit & (MAXSPRITES - 1);
        if ((sprite[ls].cstat & 33) == 33)
        {
            st->spritebridge = 1;
            if (sector[sprite[ls].sectnum].lotag != ST_2_UNDERWATER)
                lotag = 0;
        }
    }

    st->lastLotag = (uint8_t)lotag;

    updatesector(st->pos.x, st->pos.y, &st->sect);
    pushmove(&st->pos, &st->sect, PLAYER_WALLDIST, (4L << 8), PLAYER_STEP_HEIGHT, CLIPMASK0);

    if (st->sect < 0)
        return -1;

    int32_t floorZOffset = PLAYER_ZOFF_NORMAL;

    // ---- Vertical physics ------------------------------------------------
    if (lotag == ST_2_UNDERWATER)
    {
        st->jumping_counter = 0;

        if (jump)
        {
            if (st->vel.z > 0)
                st->vel.z = 0;
            st->vel.z = max(st->vel.z - 348, -(256 * 6));
        }
        else if (crouch)
        {
            if (st->vel.z < 0)
                st->vel.z = 0;
            st->vel.z = min(st->vel.z + 348, (256 * 6));
        }
        else
        {
            if (st->vel.z < 0)
                st->vel.z = min(0, st->vel.z + 256);
            if (st->vel.z > 0)
                st->vel.z = max(0, st->vel.z - 256);
        }

        if (st->vel.z > 2048)
            st->vel.z >>= 1;

        st->pos.z += st->vel.z;

        if (st->pos.z > (floorZ - (15 << 8)))
            st->pos.z += ((floorZ - (15 << 8)) - st->pos.z) >> 1;

        if (st->pos.z < ceilZ)
        {
            st->pos.z = ceilZ;
            st->vel.z = 0;
        }

        if (ceilZ != trueCeilZ && st->pos.z < ceilZ + PMINHEIGHT)
        {
            st->pos.z = ceilZ + PMINHEIGHT;
            st->vel.z = 0;
        }
    }
    else if (st->jetpack_on)
    {
        st->on_ground       = 0;
        st->jumping_counter = 0;
        st->hard_landing    = 0;
        st->falling_counter = 0;

        if (st->jetpack_on < 11)
        {
            st->jetpack_on++;
            st->pos.z -= (st->jetpack_on << 7);
        }

        int32_t const zAdjust = shrunk ? 512 : 2048;

        if (jump)
            st->pos.z -= zAdjust;
        if (crouch)
            st->pos.z += zAdjust;

        int32_t const zDiff = (shrunk == 0 && (lotag == ST_0_NO_EFFECT || lotag == ST_2_UNDERWATER)) ? 32 : 16;

        if (st->pos.z > (floorZ - (zDiff << 8)))
            st->pos.z += ((floorZ - (zDiff << 8)) - st->pos.z) >> 1;

        if (st->pos.z < (ceilZ + (18 << 8)))
            st->pos.z = ceilZ + (18 << 8);
    }
    else
    {
        if (lotag == ST_1_ABOVE_WATER)
            floorZOffset = shrunk ? PLAYER_ZOFF_SHRUNK : PLAYER_ZOFF_WATER;

        if (st->pos.z < (floorZ - floorZOffset))  // falling
        {
            if (!jump && !crouch && st->on_ground && (sector[st->sect].floorstat & FLOOR_STAT_SLOPE) && st->pos.z >= (floorZ - floorZOffset - ZOFFSET2))
            {
                st->pos.z = floorZ - floorZOffset;
            }
            else
            {
                st->on_ground = 0;
                st->vel.z += (g_spriteGravity + 80);

                if (st->vel.z >= ACTOR_MAXFALLINGZVEL)
                    st->vel.z = ACTOR_MAXFALLINGZVEL;

                if (st->vel.z > 2400 && st->falling_counter < 255)
                    st->falling_counter++;

                if ((st->pos.z + st->vel.z) >= (floorZ - floorZOffset))
                    BotSim_PredictLanding(st, lotag);
            }
        }
        else
        {
            st->falling_counter = 0;

            if (lotag != ST_1_ABOVE_WATER && lotag != ST_2_UNDERWATER && st->on_ground == 0 && st->vel.z > (ACTOR_MAXFALLINGZVEL >> 1))
                st->hard_landing = st->vel.z >> 10;

            st->on_ground = 1;

            if (floorZOffset == PLAYER_ZOFF_NORMAL)
            {
                int32_t zDiff = ((floorZ - floorZOffset) - st->pos.z) >> 1;

                if (klabs(zDiff) < 256)
                    zDiff = 0;

                st->pos.z += zDiff;
                st->vel.z = max(st->vel.z - 768, 0);
            }
            else if (st->jumping_counter == 0)
            {
                st->pos.z += ((floorZ - (floorZOffset >> 1)) - st->pos.z) >> 1;

                if (st->pos.z > floorZ - PLAYER_MINWATERZDIST)
                {
                    st->pos.z = floorZ - PLAYER_MINWATERZDIST;
                    st->vel.z >>= 1;
                }
            }

            if (crouch)
                st->pos.z += PLAYER_CROUCH_INC;

            if (!jump && st->jumping_toggle == 1)
                st->jumping_toggle = 0;
            else if (jump && st->jumping_toggle == 0)
            {
                if (st->jumping_counter == 0 && (floorZ - ceilZ) > (56 << 8))
                {
                    st->jumping_counter = 1;
                    st->jumping_toggle  = 1;
                }
            }

            if (st->jumping_counter && !jump)
                st->jumping_toggle = 0;
        }

        if (st->jumping_counter)
        {
            if (!jump && st->jumping_toggle == 1)
                st->jumping_toggle = 0;

            if (st->jumping_counter < (1024 + 256))
            {
                if (lotag == ST_1_ABOVE_WATER && st->jumping_counter > 768)
                {
                    st->jumping_counter = 0;
                    st->vel.z           = -512;
                }
                else
                {
                    st->vel.z -= (sintable[(2048 - 128 + st->jumping_counter) & 2047]) / 12;
                    if (st->jumping_counter == 361)
                        st->vel.z += st->jumpHandicap;
                    st->jumping_counter += 180;
                    st->on_ground = 0;
                }
            }
            else
            {
                st->jumping_counter = 0;
                st->vel.z           = 0;
            }
        }

        st->pos.z += st->vel.z;

        if (st->pos.z < (ceilZ + (4 << 8)))
        {
            st->jumping_counter = 0;
            if (st->vel.z < 0)
                st->vel.x = st->vel.y = 0;
            st->vel.z = 128;
            st->pos.z = ceilZ + (4 << 8);
        }
    }

    // ---- Horizontal physics ----------------------------------------------
    int32_t doubvel = TICSPERFRAME;

    if (st->hard_landing)
    {
        doubvel   = 0;
        st->vel.x = 0;
        st->vel.y = 0;
    }

    if (st->vel.x || st->vel.y || in->fvel || in->svel)
    {
        if (st->jetpack_on == 0 && st->steroids)
            doubvel <<= 1;

        st->vel.x += ((in->fvel * doubvel) << 6);
        st->vel.y += ((in->svel * doubvel) << 6);

        int32_t friction = st->runspeed;

        if (st->on_ground && crouch)
            friction = st->runspeed - 0x2000;
        else if (lotag == ST_2_UNDERWATER)
            friction = st->runspeed - 0x1400;

        st->vel.x = mulscale(st->vel.x, friction, 16);
        st->vel.y = mulscale(st->vel.y, friction, 16);

        if (klabs(st->vel.x) < 2048 && klabs(st->vel.y) < 2048)
            st->vel.x = st->vel.y = 0;

        if (shrunk)
        {
            int32_t const shrunkFriction = st->runspeed - (st->runspeed >> 1) + (st->runspeed >> 2);
            st->vel.x                    = mulscale16(st->vel.x, shrunkFriction);
            st->vel.y                    = mulscale16(st->vel.y, shrunkFriction);
        }
    }

    int32_t const moveResult = clipmove(&st->pos, &st->sect, st->vel.x, st->vel.y, PLAYER_WALLDIST, PMINHEIGHT,
                                        (lotag == ST_1_ABOVE_WATER || st->spritebridge == 1) ? (4L << 8) : PLAYER_STEP_HEIGHT, CLIPMASK0);

    if (st->sect < 0)
        return -1;

    if (st->jetpack_on == 0 && lotag != ST_2_UNDERWATER && lotag != ST_1_ABOVE_WATER && shrunk)
        st->pos.z += 32 << 8;

    if (st->jetpack_on)
    {
        if (--st->jetpack_fuel <= 0)
        {
            st->jetpack_fuel = 0;
            st->jetpack_on   = 0;
        }
    }

    pushmove(&st->pos, &st->sect, PLAYER_WALLDIST, (4L << 8), (4L << 8), CLIPMASK0);

    if (st->hard_landing > 0)
        st->hard_landing--;

    return moveResult;
}
