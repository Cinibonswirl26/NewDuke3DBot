#define NETTICK_CPP_

#include "duke3d.h"
#include "net_shared.h"
#include "net_tick.h"
#include "net_predict.h"

void faketimerhandler(void) { };

// ---------------------------------------------------------------------------------------------------------------------
// Tick-aligned player settings.
//
// Anything the simulation reads (weaponswitch, auto_aim, weapon order, team) must change on the same tick on every peer.
// Instead of sending these as standalone packets, a settings change is queued here, attached to our next input tick,
// and travels with that input through the server to every client. The simulation applies it when it consumes that tick.
// ---------------------------------------------------------------------------------------------------------------------
static bool    s_settingsQueued = false;  // A change is waiting to be attached to the next input tick.
static bool    s_wchoiceKnown   = false;  // s_wchoice holds the latest weapon order we asked for.
static uint8_t s_wchoice[MAX_WEAPONS];

void Net_ResetLocalSettings(void)
{
    s_settingsQueued = false;
    s_wchoiceKnown   = false;
}

// Queue our current menu/config options (auto-aim, weapon switch, color, team). Values are sampled when the change is attached.
// newWchoice is a new, fully padded weapon order, or NULL to leave the weapon order as it is.
void Net_QueuePlayerSettings(const int32_t *newWchoice)
{
    if (newWchoice != NULL)
    {
        for (int i = 0; i < MAX_WEAPONS; i++) s_wchoice[i] = (uint8_t)newWchoice[i];

        s_wchoiceKnown = true;
    }

    s_settingsQueued = true;
}

// If a settings change is queued, attach it to this tick's data for our own player and flag the input with EXTBIT_SETTINGS.
// Must be called after the tick's input has been written, since that overwrites extbits.
void Net_AttachQueuedSettingsToTick(tickData_t *tick, int playerNum)
{
    if (!s_settingsQueued)
        return;

    s_settingsQueued = false;

    // Until the first weapon order change, the applied order is the latest one.
    if (!s_wchoiceKnown)
    {
        for (int i = 0; i < MAX_WEAPONS; i++) s_wchoice[i] = (uint8_t)g_player[playerNum].wchoice[i];
        s_wchoiceKnown = true;
    }

    playerSettings_t &s = tick->settings[playerNum];
    s.autoAim           = ud.config.AutoAim;
    s.weaponSwitch      = ud.weaponswitch;
    s.color             = playerColor_getValidPal(ud.color);
    s.team              = ud.team;
    for (int i = 0; i < MAX_WEAPONS; i++) s.wchoice[i] = s_wchoice[i];

    tick->playerInput[playerNum].extbits |= EXTBIT_SETTINGS;
}

// Called from the simulation (G_MoveLoop) on the tick the settings were attached to. Must be fully deterministic.
void Net_ApplyPlayerSettings(int playerNum, const playerSettings_t &s)
{
    auto &p = g_player[playerNum];

    p.ps->auto_aim     = s.autoAim;
    p.ps->weaponswitch = s.weaponSwitch;
    p.ps->palookup = p.pcolor = playerColor_getValidPal(s.color);

    for (int i = 0; i < MAX_WEAPONS; i++) p.wchoice[i] = s.wchoice[i];

    p.pteam = s.team;
    if (s.team != p.ps->team && s.team < MAXPLAYERS)
    {
        p.ps->team = s.team;
        if (Gametypes[ud.coop].flags & GAMETYPE_TDM)
        {
            actor[p.ps->i].htpicnum = APLAYERTOP;
            P_QuickKill(p.ps);
        }
    }
}

void Net_AddSettingsToPacket(int *j, const playerSettings_t &s)
{
    packbuf[(*j)++] = s.autoAim;
    packbuf[(*j)++] = s.weaponSwitch;
    packbuf[(*j)++] = s.color;
    packbuf[(*j)++] = s.team;
    for (int i = 0; i < MAX_WEAPONS; i++) packbuf[(*j)++] = s.wchoice[i];
}

void Net_GetSettingsFromPacket(uint8_t *pPacket, int *j, playerSettings_t &s)
{
    s.autoAim      = pPacket[(*j)++];
    s.weaponSwitch = pPacket[(*j)++];
    s.color        = pPacket[(*j)++];
    s.team         = pPacket[(*j)++];
    for (int i = 0; i < MAX_WEAPONS; i++) s.wchoice[i] = pPacket[(*j)++];
}

void Unlag_SetState(int playerNum, int state)
{
    if(DMFLAGS_TEST(DMFLAG_DISABLEUNLAGGED))
        return;

    if (playerNum < 0 || playerNum > MAXPLAYERS)
        return;

    if (g_player[playerNum].isBot || !g_player[playerNum].connected || numplayers < 2 || oldnet_predicting)
        return;

    if (state)
    {
        for (int32_t ALL_PLAYERS(i))
        {
            if (i == playerNum)
                continue;

            int32_t tick = g_tickData[GAMETICK_LAST].unlagTick[playerNum];

            // Only roll back as far as their last spawn, no further.
            if (tick < g_player[i].lastSpawnTick)
                tick = g_player[i].lastSpawnTick;

            auto pSpr = &sprite[g_player[i].ps->i];

            unlagOldPos[i]  = pSpr->xyz;
            unlagOldSect[i] = pSpr->sectnum;

            pSpr->xyz = g_tickData[tick & (MOVEFIFOSIZ - 1)].unlagPos[i];
            changespritesect(g_player[i].ps->i, g_tickData[tick & (MOVEFIFOSIZ - 1)].unlagSect[i]);
        }
    }
    else
    {
        for (int32_t ALL_PLAYERS(i))
        {
            if (i == playerNum)
                continue;

            auto pSpr = &sprite[g_player[i].ps->i];

            pSpr->xyz = unlagOldPos[i];
            changespritesect(g_player[i].ps->i, unlagOldSect[i]);
        }
    }
}
