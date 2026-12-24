/*
 * g_state_hash.c - the simulation's state after each game frame as one hash, to prove two runs played the same game
 * (docs/games/warcraft-3/server-tick.md#same-game-every-run, #2168).
 *
 * `wc3_state_hash 1` prints one line a frame after G_RunFrame: the hash of every edict in use (number, type, owner,
 * position, facing, model, health, mana, flags), G_Rand's state, the direct launch's JASS stream and the counts.
 * `wc3_state_hash 2` also prints a line for each edict whose hash changed since the frame before, so two runs' logs
 * name the first edict that went apart, not only the frame. `tools/oww.py tick MAP --hash` runs a map twice this way
 * and compares. 0 (the default) costs one cvar read per frame.
 *
 * `wc3_seed N` gives a run the seed it would take from the clock, so a lobby's game can be played again.
 */

#include "../g_local.h"
#include "g_state_hash.h"
#include <time.h>

#define G_FNV_OFFSET 0xcbf29ce484222325ULL // FNV-1a 64-bit offset basis
#define G_FNV_PRIME 0x100000001b3ULL // FNV-1a 64-bit prime

static uint64_t hash_prev[MAX_ENTITIES]; /* each edict's hash at the frame before, for `wc3_state_hash 2` */
static uint32_t hash_frame; /* level.framenum of the last frame hashed; a smaller one starts a new game */

/* Two servers tools/oww_match.py started in the same millisecond played one game twice, and a crash after an hour of
 * play could not be looked at: a lobby game draws its races, start locations and dice from the run's seed. */
uint32_t G_RunSeed(void) {
    cstring_t const seed = gi.CvarString("wc3_seed", "");
    return *seed ? (uint32_t)strtoul(seed, NULL, 10) : (uint32_t)time(NULL) ^ (uint32_t)gi.MonotonicMilliseconds();
}

static uint64_t G_HashWords(uint64_t h, uint32_t const *words, uint32_t count) {
    FOR_LOOP(i, count) FOR_LOOP(b, 4) h = (h ^ ((words[i] >> (b * 8)) & 0xff)) * G_FNV_PRIME;
    return h;
}

static uint32_t G_FloatBits(float f) { uint32_t u; memcpy(&u, &f, sizeof(u)); return u; }

/* What a client or a script can see of one edict. Floats go in by their bits: two runs of one binary that played
 * the same game agree to the last bit, and a rounding difference is a difference worth finding. */
uint64_t G_StateHashEdict(edict_t const *ent) {
    uint32_t const words[] = {
        ent->s.number, ent->class_id, ent->s.player, ent->s.model, G_FloatBits(ent->s.origin.x),
        G_FloatBits(ent->s.origin.y), G_FloatBits(ent->s.origin.z), G_FloatBits(ent->s.angle),
        G_FloatBits(ent->health.value), G_FloatBits(ent->mana.value), ent->s.flags, ent->aiflags, ent->unit_flags,
    };
    return G_HashWords(G_FNV_OFFSET, words, sizeof(words) / sizeof(*words));
}

/* Every edict in use in number order, then both random streams: a draw the frame made changes the hash even when
 * nothing it decided has shown yet. */
uint64_t G_StateHashWorld(void) {
    uint64_t h = G_FNV_OFFSET, rnd = G_RandomState();
    uint32_t const words[] = { (uint32_t)rnd, (uint32_t)(rnd >> 32), level.setup.random_value };
    FOR_LOOP(i, globals.num_edicts) {
        uint64_t const e = g_edicts[i].inuse ? G_StateHashEdict(g_edicts + i) : 0;
        uint32_t const ew[] = { (uint32_t)e, (uint32_t)(e >> 32) };
        if (e) h = G_HashWords(h, ew, 2);
    }
    return G_HashWords(h, words, sizeof(words) / sizeof(*words));
}

/* Called at the end of G_RunFrame; prints nothing unless `wc3_state_hash` is set. */
void G_StateHashFrame(void) {
    cstring_t const value = gi.CvarString("wc3_state_hash", "0");
    int const mode = value ? atoi(value) : 0;
    uint32_t units = 0, edicts = 0;
    if (mode <= 0) return;
    if (level.framenum <= hash_frame) memset(hash_prev, 0, sizeof(hash_prev));
    hash_frame = level.framenum;
    FOR_LOOP(i, globals.num_edicts) {
        edict_t const *ent = g_edicts + i;
        uint64_t const e = ent->inuse ? G_StateHashEdict(ent) : 0;
        edicts += ent->inuse, units += ent->inuse && (ent->s.flags & EF_UNIT);
        if (mode >= 2 && e != hash_prev[i])
            fprintf(stderr, "WC3 state edict: frame=%u n=%u class=%08x player=%u hash=%016llx pos=%.3f,%.3f hp=%.3f\n", level.framenum, (unsigned)i, (unsigned)ent->class_id, (unsigned)ent->s.player, (unsigned long long)e, ent->s.origin.x, ent->s.origin.y, ent->health.value);
        hash_prev[i] = e;
    }
    fprintf(stderr, "WC3 state hash: frame=%u hash=%016llx rand=%016llx direct=%08x units=%u edicts=%u\n", level.framenum, (unsigned long long)G_StateHashWorld(), (unsigned long long)G_RandomState(), (unsigned)level.setup.random_value, units, edicts);
}
