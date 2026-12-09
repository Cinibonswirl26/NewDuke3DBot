//-------------------------------------------------------------------------
/*
Copyright (C) 2026 - NewDuke3DBot contributors

This file is part of NetDuke32.

NetDuke32 is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License version 2
as published by the Free Software Foundation.
*/
//-------------------------------------------------------------------------

// Browser build glue: see web.h. Everything here is local to this browser:
// touch input enters the local player's input the way a joystick's would,
// and the status only reads game state for the page to show.

#ifdef __EMSCRIPTEN__

#include <emscripten.h>

#include "duke3d.h"
#include "osd.h"
#include "dnames.h"
#include "dukebot.h"
#include "bot_path.h"
#include "bot_debug.h"
#include "web.h"

static int32_t  touchFwd, touchStrafe;  // Stick, -127..127 (forward, right).
static int32_t  touchTurn, touchLook;   // Mouse units added since the last read.
static uint32_t touchHeld, touchPulse;  // Buttons held, and taps not yet read.

// Button numbers the page uses, in order.
static int32_t const touchFuncs[] = { gamefunc_Fire,     gamefunc_Jump,   gamefunc_Crouch,    gamefunc_Open,
                                      gamefunc_Next_Weapon, gamefunc_Previous_Weapon, gamefunc_Quick_Kick,
                                      gamefunc_MedKit,   gamefunc_Inventory, gamefunc_Jetpack, gamefunc_Center_View };

static char    cmdQueue[16][128];
static int32_t cmdHead, cmdTail;

static char statusBuf[2048];

extern "C" {

EMSCRIPTEN_KEEPALIVE void web_touch(int fwd, int strafe, int turn, int look, int held)
{
    touchFwd    = clamp(fwd, -127, 127);
    touchStrafe = clamp(strafe, -127, 127);
    touchTurn += turn;
    touchLook += look;
    touchHeld = (uint32_t)held;
}

EMSCRIPTEN_KEEPALIVE void web_press(int button)
{
    if ((unsigned)button < ARRAY_SIZE(touchFuncs))
        touchPulse |= 1u << button;
}

EMSCRIPTEN_KEEPALIVE void web_command(char const *cmd)
{
    int32_t const next = (cmdHead + 1) % ARRAY_SIZE(cmdQueue);
    if (next == cmdTail || !cmd)
        return;
    Bstrncpyz(cmdQueue[cmdHead], cmd, sizeof(cmdQueue[0]));
    cmdHead = next;
}

}  // extern "C"

void Web_AddInput(ControlInfo *info)
{
    info->mousex += touchTurn;
    info->mousey += touchLook;
    touchTurn = touchLook = 0;

    // Full stick = running speed (P_GetInput: fvel -= dz >> 6, svel -= dx).
    info->dz -= touchFwd * (NORMALKEYMOVE * 2) * 64 / 127;
    info->dx += touchStrafe * (NORMALKEYMOVE * 2) / 127;

    uint32_t const b = touchHeld | touchPulse;
    touchPulse       = 0;
    for (int32_t i = 0; i < (int32_t)ARRAY_SIZE(touchFuncs); i++)
        if (b & (1u << i))
            CONTROL_ButtonState |= (uint64_t)1 << touchFuncs[i];
}

void Web_Frame(void)
{
    while (cmdTail != cmdHead)
    {
        char cmd[128];
        Bstrncpyz(cmd, cmdQueue[cmdTail], sizeof(cmd));
        cmdTail = (cmdTail + 1) % ARRAY_SIZE(cmdQueue);
        OSD_Dispatch(cmd);
    }
}

static char const *Web_ItemName(int32_t spriteNum)
{
    if ((unsigned)spriteNum >= MAXSPRITES)
        return "an item";
    switch (tileGetMapping(sprite[spriteNum].picnum))
    {
        case FIRSTGUNSPRITE__: return "the pistol";
        case CHAINGUNSPRITE__: return "the chaingun";
        case RPGSPRITE__: return "the RPG";
        case FREEZESPRITE__: return "the freezer";
        case SHRINKERSPRITE__: return "the shrinker";
        case HEAVYHBOMB__: return "pipebombs";
        case TRIPBOMBSPRITE__: return "tripbombs";
        case SHOTGUNSPRITE__: return "the shotgun";
        case DEVISTATORSPRITE__: return "the devastator";
        case AMMO__:
        case BATTERYAMMO__:
        case SHOTGUNAMMO__:
        case RPGAMMO__:
        case HBOMBAMMO__:
        case CRYSTALAMMO__:
        case GROWAMMO__:
        case FREEZEAMMO__:
        case DEVISTATORAMMO__:
        case AMMOLOTS__: return "ammo";
        case COLA__:
        case SIXPAK__:
        case FIRSTAID__: return "health";
        case ATOMICHEALTH__: return "atomic health";
        case SHIELD__: return "armor";
        case STEROIDS__: return "steroids";
        case HOLODUKE__: return "the holoduke";
        case JETPACK__: return "the jetpack";
        case HEATSENSOR__: return "night vision";
        case BOOTS__: return "boots";
        case AIRTANK__: return "scuba gear";
        case ACCESSCARD__: return "a keycard";
    }
    return "an item";
}

// A player's name for JSON: no quotes, backslashes or control characters.
static void Web_CleanName(char *dst, int32_t size, char const *src)
{
    int32_t o = 0;
    for (; *src && o < size - 1; src++)
        dst[o++] = (*src == '"' || *src == '\\' || (unsigned char)*src < 32) ? ' ' : *src;
    dst[o] = 0;
}

static void Web_Doing(int32_t p, char *buf, int32_t size)
{
    auto const ps = g_player[p].ps;
    if (sprite[ps->i].extra <= 0)
    {
        Bstrncpyz(buf, "dead", size);
        return;
    }
    if (!g_player[p].isBot)
    {
        Bstrncpyz(buf, "you", size);
        return;
    }

    auto const    bot = &botAI[p];
    auto const    bp  = &botPaths[p];
    int32_t const e   = bot->goalPlayer;
    char          name[32];
    if (e != p && (unsigned)e < (unsigned)ud.multimode && g_player[e].ps)
    {
        Web_CleanName(name, sizeof(name), g_player[e].user_name);
        Bsnprintf(buf, size, "%s %s", gameTick - bot->lastSeenTick[e] < REALGAMETICSPERSEC ? "fighting" : "hunting", name);
    }
    else if (bp->blastSect >= 0)
        Bsnprintf(buf, size, "blasting open a wall (sector %d)", bp->blastSect);
    else if (bp->detourSwitch >= 0)
        Bstrncpyz(buf, "going to press a switch", size);
    else if (bot->goalSprite >= 0)
        Bsnprintf(buf, size, "going for %s", Web_ItemName(bot->goalSprite));
    else
        Bstrncpyz(buf, "roaming", size);

    if (bp->valid && bp->len > bp->cur)
    {
        int32_t const o = Bstrlen(buf);
        Bsnprintf(buf + o, size - o, ", %d waypoint%s to go", bp->len - bp->cur, bp->len - bp->cur == 1 ? "" : "s");
    }
}

extern "C" EMSCRIPTEN_KEEPALIVE char const *web_status(void)
{
    if (!(ud.gm & MODE_GAME) || !g_player[screenpeek].ps)
        return "{}";

    char    doing[128], name[32];
    int32_t o = Bsnprintf(statusBuf, sizeof(statusBuf), "{\"view\":%d,\"me\":%d,\"watch\":%d,\"map\":%d,\"tick\":%d,\"built\":%d,\"players\":[", screenpeek,
                          myconnectindex, bot_watch, ud.overhead_on, gameTick, g_nav.built);
    for (int32_t i = 0; i < ud.multimode && o < (int32_t)sizeof(statusBuf) - 160; i++)
    {
        auto const ps = g_player[i].ps;
        if (!ps)
            continue;
        Web_CleanName(name, sizeof(name), g_player[i].user_name);
        o += Bsnprintf(statusBuf + o, sizeof(statusBuf) - o, "%s{\"n\":%d,\"name\":\"%s\",\"frags\":%d,\"hp\":%d,\"bot\":%d}", o && statusBuf[o - 1] == '}' ? "," : "", i,
                       name, ps->frag - ps->fraggedself, sprite[ps->i].extra, g_player[i].isBot);
    }
    Web_Doing(screenpeek, doing, sizeof(doing));
    Bsnprintf(statusBuf + o, sizeof(statusBuf) - o, "],\"doing\":\"%s\"}", doing);
    return statusBuf;
}

#endif  // __EMSCRIPTEN__
