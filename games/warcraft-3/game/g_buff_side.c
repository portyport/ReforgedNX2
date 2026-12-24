#include "g_local.h"

/* A buff's side (WC3_STATUS_BUFF_POSITIVE or _NEGATIVE), which Abolish Magic reads to dispel positive buffs from
 * enemies and negative buffs from allies. AbilityBuffData.slk and its metadata have no side column and the Bufftip
 * texts carry no colour, so the side comes from the abilities that apply the buff: an AbilityData row whose target
 * list names `friend` or `self` and not `enemy` puts a positive buff on its target, one naming `enemy` and neither of
 * the others a negative one. Only the first buff of a row's BuffID takes that side: the others are what the spell
 * puts on someone else (Frost Armor's `BUfa,Bfro`: Bfro is the slow its armor gives attackers). A buff the rows
 * give both sides, or that no row with a side names, has none, and only its producer can give it one. Docs:
 * docs/games/warcraft-3/dispel-magic.md#buff-sides. */

#define BUFF_SIDE_CACHE_SIZE 256u // entries; direct-mapped by buff rawcode, more than the buffs one fight carries
#define BUFF_SIDES (WC3_STATUS_BUFF_POSITIVE | WC3_STATUS_BUFF_NEGATIVE)

/* The buffs whose rows' target lists name `enemy` for the units the effect hits, not for the unit that carries the
 * buff, which the rule cannot see. A buff on the caster or the item's carrier is its own and positive (the comments
 * column of AbilityBuffData.slk or its Buffubertip says whose it is); a buff on a unit or object the spell creates
 * gets no side. Every other 1.29.2 buff the rule gives a side gets the one its rows mean. */
typedef struct { uint32_t buff, side; } buffSideOverride_t;
static buffSideOverride_t const buff_side_overrides[] = {
    { MAKEFOURCC('B','E','i','m'), WC3_STATUS_BUFF_POSITIVE }, /* Immolation: AEim/ACim list whom it burns */
    { MAKEFOURCC('B','N','p','i'), WC3_STATUS_BUFF_POSITIVE }, /* "PermImmolation": ANpi lists whom it burns */
    { MAKEFOURCC('B','p','i','g'), WC3_STATUS_BUFF_POSITIVE }, /* "PandaImmolation": Apig lists whom it burns */
    { MAKEFOURCC('B','I','c','f'), WC3_STATUS_BUFF_POSITIVE }, /* "This unit has a Cloak of Flames": AIcf, likewise */
    { MAKEFOURCC('B','I','p','v'), WC3_STATUS_BUFF_POSITIVE }, /* "used a Vampiric Potion": AIpv lists whom it drains */
    { MAKEFOURCC('B','m','f','l'), WC3_STATUS_BUFF_POSITIVE }, /* Mana Flare: Amfl lists whom it strikes */
    { MAKEFOURCC('B','O','w','k'), WC3_STATUS_BUFF_POSITIVE }, /* Wind Walk: AOwk lists Backstab's target */
    { MAKEFOURCC('B','O','w','w'), WC3_STATUS_BUFF_POSITIVE }, /* Bladestorm: AOww lists whom it cuts */
    { MAKEFOURCC('B','O','s','h'), WC3_STATUS_BUFF_POSITIVE }, /* Shockwave (Caster): ACsh lists whom it hits */
    { MAKEFOURCC('B','U','c','s'), WC3_STATUS_BUFF_POSITIVE }, /* Carrion Swarm (Caster): ACc2/ACc3/ACcv, likewise */
    { MAKEFOURCC('B','m','l','c'), WC3_STATUS_BUFF_POSITIVE }, /* "MagicLeashCaster": Amls lists whom it shackles */
    { MAKEFOURCC('B','d','i','g'), WC3_STATUS_BUFF_POSITIVE }, /* "Digesting", the Kodo's: Adev lists whom it eats */
    { MAKEFOURCC('B','N','s','t'), WC3_STATUS_BUFF_POSITIVE }, /* Stampede, the channeller's: ANst lists whom it hits */
    { MAKEFOURCC('B','H','b','n'), WC3_STATUS_BUFF_NEGATIVE }, /* Banish: measured, an ally's Abolish takes it */
    { MAKEFOURCC('B','U','h','f'), WC3_STATUS_BUFF_POSITIVE }, /* Unholy Frenzy: measured, an enemy's Abolish takes it */
    { MAKEFOURCC('B','u','h','f'), WC3_STATUS_BUFF_POSITIVE }, /* Unholy Frenzy (item AIuf), as BUhf */
    { MAKEFOURCC('B','U','b','r'), WC3_STATUS_BUFF_POSITIVE }, /* Battering Ram's damage: AUbr lists whom it runs down */
    { MAKEFOURCC('B','U','v','g'), WC3_STATUS_BUFF_POSITIVE }, /* Grim Conviction: AUvg lists whom its cast hurts */
    { MAKEFOURCC('B','H','a','l'), WC3_STATUS_BUFF_POSITIVE }, /* Avatar of Light: AHal, likewise */
    { MAKEFOURCC('B','H','s','w'), WC3_STATUS_BUFF_NEGATIVE }, /* the cleave's bleeding: third in AUs2's list */
    { MAKEFOURCC('B','m','d','a'), WC3_STATUS_BUFF_NEGATIVE }, /* a banshee's mark: no row names it */
    { MAKEFOURCC('B','P','S','E'), 0 },                        /* Storm Bolt's stun: measured, Abolish leaves it */
    { MAKEFOURCC('B','N','i','n'), 0 },                        /* "This Infernal is mighty": on the summon */
    { MAKEFOURCC('B','N','l','m'), 0 },                        /* Lava Spawn: on the spawned unit */
    { MAKEFOURCC('B','t','d','g'), 0 },                        /* "TornadoDamageAoe": on the Tornado itself */
};

/* One rawcode's side for one AbilityData generation; side 0 is a resolved "no side". */
typedef struct { uint32_t buff, generation, side; } buffSideEntry_t;
static buffSideEntry_t buff_side_cache[BUFF_SIDE_CACHE_SIZE];

/* The side one target list gives, or 0 when it names both sides or neither. */
static uint32_t buff_side_of_targs(cstring_t targs) {
    bool mine = false, theirs = false;
    if (!targs) return 0;
    PARSE_LIST(targs, token, parse_segment) {
        TARGTYPE const type = G_GetTargetType(token);
        mine |= type == TARG_FRIEND || type == TARG_SELF;
        theirs |= type == TARG_ENEMIES;
    }
    return mine == theirs ? 0 : mine ? WC3_STATUS_BUFF_POSITIVE : WC3_STATUS_BUFF_NEGATIVE;
}

/* Every level of every AbilityData row (as the map left it) whose first buff is this one votes its side. */
static uint32_t buff_side_resolve(uint32_t buff) {
    uint32_t sides = 0;
    FOR_LOOP(i, sizeof(buff_side_overrides) / sizeof(buff_side_overrides[0]))
        if (buff_side_overrides[i].buff == buff) return buff_side_overrides[i].side;
    FOR_LOOP(i, g_AbilityDataCount) {
        AbilityData_t const *row = G_AbilityData(g_AbilityData[i].id);
        FOR_LOOP(l, ABILITY_COLUMNS) {
            uint32_t first = 0;
            cstring_t list = row->level[l].buffID;
            if (!list || strlen(list) < 4 || (list[4] && list[4] != ',')) continue;
            memcpy(&first, list, 4);
            if (first == buff) sides |= buff_side_of_targs(row->level[l].targs);
        }
    }
    return sides == BUFF_SIDES ? 0 : sides;
}

uint32_t G_BuffSide(uint32_t buff) {
    uint32_t const generation = G_AbilityDataGeneration(), hash = buff * 0x9e3779b1u;
    buffSideEntry_t *entry = buff_side_cache + ((hash ^ hash >> 16) & (BUFF_SIDE_CACHE_SIZE - 1));
    if (!buff) return 0;
    if (entry->buff != buff || entry->generation != generation)
        *entry = MAKE(buffSideEntry_t, .buff = buff, .generation = generation, .side = buff_side_resolve(buff));
    return entry->side;
}

/* A status's side: the one its producer set, else its buff's. */
uint32_t unit_status_side(heroabilitystatus_t const *status) {
    uint32_t const side = status ? status->buff_flags & BUFF_SIDES : 0;
    return side ? side : status ? G_BuffSide(status->code) : 0;
}
