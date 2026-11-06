#define OLDNET_CPP_

#include "duke3d.h"
#include "oldnet.h"
#include "net_shared.h"
#include "net_predict.h"

int netQuitSend  = 0;
int quittimer = 0;
int lastpackettime = 0;
int mymaxlag, otherminlag, bufferjitter = 1;

int sendTick;
int gameTick;

extern char *rtsptr; // game.c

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
    int i, j;
    int other;
    int packbufleng;

    input_t *osyn, *nsyn;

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
            // ****** Base master/slave packets ******
            
            

            // ****** Misc packets ******
            
            
            case PACKET_TYPE_NULL_PACKET:
            {
                break;
            }
           
            // ****** Re-transmittable packets ******
            default:
            {
                switch (packbuf[0])
                {
                    case PACKET_TYPE_RTS:
                    {
                        if (rts_numlumps == 0)
                            continue;

                        if (ud.config.SoundToggle == 0 || ud.lockout == 1 || ud.config.FXDevice < 0 || !(ud.config.VoiceToggle & 4))
                            break;

                        rtsptr = (char*)RTS_GetSound(packbuf[1] - 1);
                        FX_Play3D(rtsptr, RTS_SoundLength(packbuf[1] - 1), FX_ONESHOT, 0, 0, 1, 255, fix16_one, -packbuf[1]);
                        g_RTSPlaying = 7;
                        break;
                    }
                    case PACKET_TYPE_USER_MAP:
                    {
                        Bstrcpy(boardfilename, packbuf + 1);
                        boardfilename[packbufleng - 1] = 0;
                        Bcorrectfilename(boardfilename, 0);
                        if (boardfilename[0] != 0)
                        {
                            if ((i = kopen4loadfrommod(boardfilename, 0)) < 0)
                            {
                                Bmemset(boardfilename, 0, sizeof(boardfilename));
                                Net_SendUserMapName();
                            }
                            else kclose(i);
                        }

                        if (ud.m_level_number == 7 && ud.m_volume_number == 0 && boardfilename[0] == 0)
                            ud.m_level_number = 0;

                        break;
                    }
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

void Net_SendQuit(void)
{
    if (netQuitSend)
    {
        //game.cpp@app_crashhandler() calls Net_SendQuit(). It has been called already when the crash has happen within Net_SendQuit().
        //Abort the second call
        return;
    }
    netQuitSend = 1;
    if (g_gameQuit == 0 && (numplayers > 1))
    {
        if (ud.gm & MODE_GAME)
        {
            g_gameQuit = 1;
            quittimer = (int32_t)totalclock+(CLOCKTICKSPERSECOND*2);
        }
        else
        {
            // Not simulating (bonus screen, loading, etc), so there's no tick to align the quit to. Just leave.
            // G_GameExit -> Net_Disconnect tells the other side:
            //   - Client leaving: the server gets ENET_EVENT_TYPE_DISCONNECT and queues SK_GAMEQUIT for us (Net_QueuePlayerQuit).
            //   - Host leaving: clients get DISCONNECT with DISC_SERVER_QUIT and drop back to single player.
            G_GameExit(" ");
        }
    }
    else if (numplayers < 2)
        G_GameExit(" ");

    if ((totalclock > quittimer) && (g_gameQuit == 1))
        G_GameExit("Timed out.");
}

void Net_EndOfLevel(bool secret)
{
    if (/*(myconnectindex != connecthead) ||*/ oldnet_predicting)
        return;

    ud.gm = MODE_EOL;

    if (secret)
    {
        ud.from_bonus = ud.level_number + 1;

        if (ud.secretlevel > 0 && ud.secretlevel < MAXLEVELS)
            ud.level_number = ud.secretlevel - 1;
    }
    else
    {
        if (ud.from_bonus)
        {
            ud.level_number = ud.from_bonus;
            ud.from_bonus = 0;
        }
        else
        {
            ud.level_number++;

            if (ud.level_number > MAXLEVELS - 1)
                ud.level_number = 0;
        }
    }

#if 0 // [JM] Disabled for Duke64 TC compat. Might break other things, but here's hoping it does not.
    packbuf[0] = PACKET_TYPE_EOL;
    packbuf[1] = ud.level_number;
    packbuf[2] = ud.from_bonus;
    packbuf[3] = ud.secretlevel;

    int i;
    for (ALL_CLIENTS(i))
    {
        if (i != myconnectindex) mmulti_sendpacket(i, (unsigned char*)packbuf, 4);
        if (myconnectindex != connecthead) break; //slaves in M/S mode only send to master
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

void Net_CheckPlayerQuit(int i)
{
    if (TEST_SYNC_KEY(g_player[i].inputBits->bits, SK_GAMEQUIT) == 0)
        return;

    G_CloseDemoWrite();

    // If we're the master, keep executing until all slaves can get the packet.
    if (i == connecthead)
        return;

    if (i == myconnectindex)
        G_GameExit(" ");

    if (screenpeek == i)
    {
        screenpeek = G_GetNextPlayer(i);
        if (screenpeek < 0)
            screenpeek = connecthead;
    }

    // Remove their connection
    g_player[i].connected = 0;

    // This will become irrelevant when enet is implmented, remove this when I do.
    if (i == connecthead)
        connecthead = connectpoint2[connecthead];
    else
    {
        int j;
        for (ALL_CLIENTS(j))
        {
            if (connectpoint2[j] == i)
                connectpoint2[j] = connectpoint2[i];
        }
    }

    numplayers--;
    ud.multimode--;

    if (numplayers < 2)
        S_PlaySound(GENERIC_AMBIENCE17);

    pub = NUMPAGES;
    pus = NUMPAGES;
    G_UpdateScreenArea();

    P_QuickKill(g_player[i].ps);
    A_DeleteSprite(g_player[i].ps->i);

    VLOG_F(LOG_NET, "Player %d Disconnected. (%s)", i, g_player[i].user_name);
    Bsprintf(buf, "%s^00 is history!", g_player[i].user_name);
    G_AddUserQuote(buf);
    Bstrcpy(apStrings[QUOTE_RESERVED2], buf);

    if (vote.starter == i)
    {
        for (ALL_PLAYERS(i))
            g_player[i].gotvote = 0;

        vote = votedata_t();
    }

    g_player[myconnectindex].ps->ftq = QUOTE_RESERVED2, g_player[myconnectindex].ps->fta = 180;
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
