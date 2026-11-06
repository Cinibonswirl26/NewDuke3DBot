#define NETTICK_CPP_

#include "duke3d.h"
#include "net_shared.h"
#include "net_tick.h"
#include "net_predict.h"

int sendTick;
int gameTick;

void faketimerhandler(void) { };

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
