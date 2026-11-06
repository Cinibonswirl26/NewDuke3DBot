#define OLDNET_CPP_

#include "duke3d.h"
#include "oldnet.h"
#include "net_shared.h"
#include "net_predict.h"


int lastpackettime = 0;
int mymaxlag, otherminlag, bufferjitter = 1;

int sendTick;
int gameTick;

void Net_GetPackets(void)
{
#if 1
    if ((totalclock > quittimer) && (g_gameQuit == 1))
    {
        OSD_Printf("Timeout: Didn't get quit packet in time, exiting.\n");
        G_GameExit(" ");
        return;
    }
#endif

    ChatPipe_Poll();

    if (numplayers < 2 || g_netMode == NET_OFFLINE)
        return;

    Net_ParsePackets();
}

void faketimerhandler(void) { };

void Net_ParsePackets_Old(void)
{
#if 0
    while ((packbufleng = mmulti_getpacket(&other, (unsigned char*)packbuf)) > 0)
    {
#if 0
        LOG_F(INFO, "RECEIVED PACKET: type: %d : len %d", packbuf[0], packbufleng);
#endif
        // If we're a client, reject any packets that don't come from the server.
        if ((myconnectindex != connecthead) && other != connecthead)
            continue;

        if (packbuf[0] >= PACKET_END) // Don't accept anything that isn't in our range of defined packets.
            continue;

        lastpackettime = (int32_t)totalclock;

        switch (packbuf[0])
        {
            // ****** Re-transmittable packets ******
            default:
            {
                switch (packbuf[0])
                {
                    case PACKET_TYPE_LOAD_GAME:
                    {
                        multiflag = 2;
                        multiwhat = 0;
                        multiwho = packbuf[2]; //other: need to send in m/s mode because of possible re-transmit
                        multipos = packbuf[1];
                        G_LoadPlayer(multipos);
                        multiflag = 0;
                        break;
                    }
                }

                //Slaves in M/S mode only send to master
                //Master re-transmits message to all others
                if (myconnectindex == connecthead)
                    for (ALL_CLIENTS(i))
                        if (i != other)
                            mmulti_sendpacket(i, (unsigned char*)packbuf, packbufleng);
                break;
            }
        }
    }
#endif
}

void Net_ClearFIFO(void)
{
    netInput = {}; // Clear all networked input.

    Bmemset(&g_tickData, 0, sizeof(g_tickData));

    Bmemset(&syncError, 0, sizeof(syncError));
    Bmemset(&g_szfirstSyncMsg, 0, sizeof(g_szfirstSyncMsg));
    g_foundSyncError = false;

    bufferjitter = 1;
    mymaxlag = otherminlag = 0;
    gameTick = sendTick = predictTick = 0;

    Net_InitializePrediction();
    Net_ResetLocalSettings();  // Queued settings were meant for ticks that no longer exist.

    for (int32_t i = 0; i < MAXPLAYERS; i++)
    {
        g_player[i].inputTick = 0;
        g_player[i].minLag = 0;
        g_player[i].lastSyncTick = -1;
        g_player[i].lastSpawnTick = 0;
    }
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
