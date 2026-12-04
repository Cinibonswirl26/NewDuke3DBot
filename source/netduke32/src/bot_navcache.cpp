//-------------------------------------------------------------------------
/*
Copyright (C) 2026 - NewDuke3DBot contributors

This file is part of NetDuke32.

NetDuke32 is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License version 2
as published by the Free Software Foundation.
*/
//-------------------------------------------------------------------------

#include "duke3d.h"
#include "osd.h"
#include "common.h"
#include "xxhash_config.h"
#include "miniz.h"
#include "bot_nav.h"
#include "bot_navcache.h"

#include <vector>

#ifdef _WIN32
# include "windows_inc.h"
#endif

int32_t bot_nav_cache = 1;

// Bump when the file layout or the meaning of a stored field changes. Code
// changes that alter the graph are caught by the hash of the game binary.
#define NAV_CACHE_VERSION 2
#define NAV_CACHE_MAGIC   0x56414e42u  // "BNAV"
#define NAV_CACHE_DIR     "botnav"

typedef struct
{
    uint32_t magic, version;
    uint64_t key;
    int32_t  numSectors, numNodes, numLinks;
    int32_t  sizeNode, sizeLink;
    int32_t  linkTypeCount[NL_NUMTYPES];
    uint64_t rawSize, packedSize;  // Payload before and after deflate.
    uint64_t payloadHash;          // Of the raw payload.
} NavCacheHeader_t;

static void Cache_Put(std::vector<uint8_t> &buf, void const *p, size_t n)
{
    auto const b = (uint8_t const *)p;
    buf.insert(buf.end(), b, b + n);
}

template <typename T>
static void Cache_PutV(std::vector<uint8_t> &buf, T v)
{
    Cache_Put(buf, &v, sizeof(v));
}

// Hash of the running game binary. Any rebuild that changes the code (graph
// building included) changes it; the revision string and build time do not,
// as rev.cpp is only compiled when it changes. 0 if the file can't be read:
// then nothing is cached.
static uint64_t Cache_ExeHash(void)
{
    static uint64_t hash;
    static bool     done;
    if (done)
        return hash;
    done = true;

    char path[BMAX_PATH] = { 0 };
#if defined _WIN32
    if (GetModuleFileNameA(NULL, path, sizeof(path)) == 0 || GetLastError() == ERROR_INSUFFICIENT_BUFFER)
        path[0] = 0;
#elif defined __linux
    Bstrcpy(path, "/proc/self/exe");
#endif
    if (!path[0])
        return 0;

    FILE *f = Bfopen(path, "rb");
    if (!f)
        return 0;

    std::vector<uint8_t> data;
    uint8_t              chunk[1 << 16];
    size_t               n;
    while ((n = fread(chunk, 1, sizeof(chunk), f)) > 0) data.insert(data.end(), chunk, chunk + n);
    Bfclose(f);

    hash = data.empty() ? 0 : max<uint64_t>(XXH3_64bits(data.data(), data.size()), 1);
    return hash;
}

uint64_t BotNavCache_Key(void)
{
    uint64_t const exe = Cache_ExeHash();
    if (!exe)
        return 0;  // No cache without knowing the binary.

    std::vector<uint8_t> buf;
    buf.reserve(1 << 20);

    Cache_PutV(buf, (int32_t)NAV_CACHE_VERSION);
    Cache_PutV(buf, (int32_t)sizeof(NavNode_t));
    Cache_PutV(buf, (int32_t)sizeof(NavLink_t));
    Cache_PutV(buf, exe);

    // Physics constants BotSim reads (CON can change them).
    Cache_PutV(buf, (int32_t)g_spriteGravity);
    Cache_PutV(buf, (int32_t)g_playerFriction);

    // Map geometry. Sectors and walls have no padding (40 and 32 bytes).
    EDUKE32_STATIC_ASSERT(sizeof(sectortype) == 40);
    EDUKE32_STATIC_ASSERT(sizeof(walltype) == 32);
    Cache_PutV(buf, (int32_t)numsectors);
    Cache_PutV(buf, (int32_t)numwalls);
    Cache_Put(buf, (void const *)&sector[0], numsectors * sizeof(sectortype));
    Cache_Put(buf, (void const *)&wall[0], numwalls * sizeof(walltype));

    // Player sprites are left out: the build makes them non-blocking, so
    // they don't change the graph, and leaving them out lets a match with a
    // different number of players use the same file.
    std::vector<uint8_t> isPlayer(MAXSPRITES, 0);
    for (int ALL_PLAYERS(p))
        if (g_player[p].ps && (unsigned)g_player[p].ps->i < MAXSPRITES)
            isPlayer[g_player[p].ps->i] = 1;

    // Sprites field by field (no padding), with their actor state.
    for (int32_t i = 0; i < MAXSPRITES; i++)
    {
        auto const s = &sprite[i];
        if (s->statnum == MAXSTATUS || isPlayer[i])
            continue;
        Cache_PutV(buf, i);
        Cache_PutV(buf, (int32_t)s->x);
        Cache_PutV(buf, (int32_t)s->y);
        Cache_PutV(buf, (int32_t)s->z);
        Cache_PutV(buf, (uint16_t)s->cstat);
        Cache_PutV(buf, (int16_t)s->picnum);
        Cache_PutV(buf, (uint8_t)s->pal);
        Cache_PutV(buf, (uint8_t)s->clipdist);
        Cache_PutV(buf, (uint8_t)s->xrepeat);
        Cache_PutV(buf, (uint8_t)s->yrepeat);
        Cache_PutV(buf, (int8_t)s->xoffset);
        Cache_PutV(buf, (int8_t)s->yoffset);
        Cache_PutV(buf, (int16_t)s->sectnum);
        Cache_PutV(buf, (int16_t)s->statnum);
        Cache_PutV(buf, (int16_t)s->ang);
        Cache_PutV(buf, (int16_t)s->owner);
        Cache_PutV(buf, (int16_t)s->xvel);
        Cache_PutV(buf, (int16_t)s->yvel);
        Cache_PutV(buf, (int16_t)s->zvel);
        Cache_PutV(buf, (int16_t)s->lotag);
        Cache_PutV(buf, (int16_t)s->hitag);
        Cache_PutV(buf, (int16_t)s->extra);
        if (s->statnum == STAT_EFFECTOR)
            Cache_Put(buf, actor[i].t_data, sizeof(actor[i].t_data));
    }

    // The order of the status and sector lists: the build walks them, and
    // the order of the links it makes sets A*'s tie-breaks.
    for (int32_t st = 0; st < MAXSTATUS; st++)
    {
        Cache_PutV(buf, (int32_t)-st - 1);
        for (int32_t i = headspritestat[st]; i >= 0; i = nextspritestat[i])
            if (!isPlayer[i])
                Cache_PutV(buf, (int16_t)i);
    }
    for (int32_t sect = 0; sect < numsectors; sect++)
    {
        Cache_PutV(buf, (int32_t)-sect - 1);
        for (int32_t i = headspritesect[sect]; i >= 0; i = nextspritesect[i])
            if (!isPlayer[i])
                Cache_PutV(buf, (int16_t)i);
    }

    // Tile sizes and offsets: clipping against wall and floor sprites.
    Cache_Put(buf, tilesiz, sizeof(tilesiz));
    Cache_Put(buf, picanm, sizeof(picanm));

    return max<uint64_t>(XXH3_64bits(buf.data(), buf.size()), 1);
}

static void Cache_Path(char *out, size_t outSize)
{
    // Map file name without its folder and extension; anything odd becomes '_'.
    // User maps set currentboardfilename; episode maps come from the level table.
    char const *full = currentboardfilename;
    if (!full[0])
    {
        int const mii = ud.volume_number * MAXLEVELS + ud.level_number;
        if ((unsigned)mii < (unsigned)(MAXVOLUMES * MAXLEVELS) && g_mapInfo[mii].filename)
            full = g_mapInfo[mii].filename;
    }

    char const *name = full;
    for (char const *p = full; *p; p++)
        if (*p == '/' || *p == '\\')
            name = p + 1;

    char clean[64];
    int  n = 0;
    for (char const *p = name; *p && *p != '.' && n < (int)sizeof(clean) - 1; p++)
        clean[n++] = isalnum((unsigned char)*p) ? Btoupper(*p) : '_';
    clean[n] = 0;
    if (n == 0)
        Bstrcpy(clean, "MAP");

    Bsnprintf(out, outSize, NAV_CACHE_DIR "/%s.nav", clean);
}

// The payload: nodes, links, then the per-sector first node and node count.
static size_t Cache_PayloadSize(int32_t numNodes, int32_t numLinks)
{
    return (size_t)numNodes * sizeof(NavNode_t) + (size_t)numLinks * sizeof(NavLink_t) + 2 * (size_t)numsectors * sizeof(int32_t);
}

bool BotNavCache_Load(uint64_t key)
{
    if (!bot_nav_cache || !key)
        return false;

    char path[BMAX_PATH];
    Cache_Path(path, sizeof(path));

    FILE *f = Bfopen(path, "rb");
    if (!f)
        return false;

    NavCacheHeader_t h;
    bool ok = fread(&h, sizeof(h), 1, f) == 1 && h.magic == NAV_CACHE_MAGIC && h.version == NAV_CACHE_VERSION && h.key == key && h.numSectors == numsectors
              && h.sizeNode == (int32_t)sizeof(NavNode_t) && h.sizeLink == (int32_t)sizeof(NavLink_t) && h.numNodes >= 0 && h.numNodes < (1 << 22) && h.numLinks >= 0 && h.numLinks < (1 << 26)
              && h.rawSize == Cache_PayloadSize(h.numNodes, h.numLinks) && h.packedSize > 0 && h.packedSize <= mz_compressBound(h.rawSize);

    if (!ok)
    {
        Bfclose(f);
        return false;  // Another map version or game build: a plain miss.
    }

    auto    packed = (uint8_t *)Xmalloc(h.packedSize);
    auto    raw    = (uint8_t *)Xmalloc(max<size_t>(h.rawSize, 1));
    mz_ulong rawLen = h.rawSize;
    ok = fread(packed, 1, h.packedSize, f) == h.packedSize && mz_uncompress(raw, &rawLen, packed, h.packedSize) == MZ_OK && rawLen == h.rawSize
         && XXH3_64bits(raw, h.rawSize) == h.payloadHash;
    Bfclose(f);
    Xfree(packed);

    if (!ok)
    {
        Xfree(raw);
        LOG_F(WARNING, "BotNav: cache file %s is damaged; building afresh", path);
        return false;
    }

    size_t const nodeBytes = (size_t)h.numNodes * sizeof(NavNode_t), linkBytes = (size_t)h.numLinks * sizeof(NavLink_t);
    size_t const sectBytes = (size_t)numsectors * sizeof(int32_t);

    g_nav.nodes = (NavNode_t *)Xmalloc(max<size_t>(nodeBytes, sizeof(NavNode_t)));
    g_nav.links = (NavLink_t *)Xmalloc(max<size_t>(linkBytes, sizeof(NavLink_t)));
    Bmemcpy(g_nav.nodes, raw, nodeBytes);
    Bmemcpy(g_nav.links, raw + nodeBytes, linkBytes);
    Bmemcpy(g_nav.sectFirstNode, raw + nodeBytes + linkBytes, sectBytes);
    Bmemcpy(g_nav.sectNumNodes, raw + nodeBytes + linkBytes + sectBytes, sectBytes);
    Xfree(raw);

    g_nav.numNodes = g_nav.maxNodes = h.numNodes;
    g_nav.numLinks = g_nav.maxLinks = h.numLinks;
    Bmemcpy(g_nav.linkTypeCount, h.linkTypeCount, sizeof(h.linkTypeCount));

    LOG_F(INFO, "BotNav: loaded %d nodes and %d links from %s", g_nav.numNodes, g_nav.numLinks, path);
    return true;
}

void BotNavCache_Save(uint64_t key)
{
    if (!bot_nav_cache || !key)
        return;

    size_t const nodeBytes = (size_t)g_nav.numNodes * sizeof(NavNode_t), linkBytes = (size_t)g_nav.numLinks * sizeof(NavLink_t);
    size_t const sectBytes = (size_t)numsectors * sizeof(int32_t);
    size_t const rawSize   = Cache_PayloadSize(g_nav.numNodes, g_nav.numLinks);

    auto raw = (uint8_t *)Xmalloc(max<size_t>(rawSize, 1));
    Bmemcpy(raw, g_nav.nodes, nodeBytes);
    Bmemcpy(raw + nodeBytes, g_nav.links, linkBytes);
    Bmemcpy(raw + nodeBytes + linkBytes, g_nav.sectFirstNode, sectBytes);
    Bmemcpy(raw + nodeBytes + linkBytes + sectBytes, g_nav.sectNumNodes, sectBytes);

    NavCacheHeader_t h;
    Bmemset(&h, 0, sizeof(h));
    h.magic       = NAV_CACHE_MAGIC;
    h.version     = NAV_CACHE_VERSION;
    h.key         = key;
    h.numSectors  = numsectors;
    h.numNodes    = g_nav.numNodes;
    h.numLinks    = g_nav.numLinks;
    h.sizeNode    = sizeof(NavNode_t);
    h.sizeLink    = sizeof(NavLink_t);
    h.rawSize     = rawSize;
    h.payloadHash = XXH3_64bits(raw, rawSize);
    Bmemcpy(h.linkTypeCount, g_nav.linkTypeCount, sizeof(h.linkTypeCount));

    // Fast deflate: about 5x smaller (a 15 MB graph packs to 3 MB).
    mz_ulong packedLen = mz_compressBound(rawSize);
    auto     packed    = (uint8_t *)Xmalloc(packedLen);
    bool     ok        = mz_compress2(packed, &packedLen, raw, rawSize, 1) == MZ_OK;
    Xfree(raw);
    h.packedSize = packedLen;

    char path[BMAX_PATH], tmp[BMAX_PATH];
    Cache_Path(path, sizeof(path));
    Bsnprintf(tmp, sizeof(tmp), "%s.tmp", path);

    Bmkdir(NAV_CACHE_DIR, S_IRWXU);
    FILE *f = ok ? Bfopen(tmp, "wb") : NULL;
    if (f)
    {
        ok = fwrite(&h, sizeof(h), 1, f) == 1 && fwrite(packed, 1, packedLen, f) == packedLen;
        ok = (Bfclose(f) == 0) && ok;
    }
    else
        ok = false;
    Xfree(packed);

    // Written to a temporary file, then renamed: a crash never leaves half a file.
    remove(path);
    if (!ok || rename(tmp, path) != 0)
    {
        remove(tmp);
        LOG_F(WARNING, "BotNav: can't write the nav cache %s", path);
        return;
    }

    LOG_F(INFO, "BotNav: saved the graph to %s (%d KB)", path, (int)(packedLen >> 10));
}

void BotNavCache_RegisterCommands(void)
{
    static osdcvardata_t cvar_nav_cache = { "bot_nav_cache",
                                            "bot_nav_cache: keep each map's bot nav graph in botnav/ and reuse it while the map and game are unchanged (0 = always build)",
                                            (void *)&bot_nav_cache, CVAR_BOOL, 0, 1 };
    OSD_RegisterCvar(&cvar_nav_cache, osdcmd_cvar_set);
}
