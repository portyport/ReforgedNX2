#include "s_skills.h"
#include "s_ai_cast.h"

#include <float.h>

/* The spells a computer player's units and Neutral Hostile's creeps use on their own.
 *
 * 1.29.2's AI scripts teach hero skills (the skill arrays of Scripts\human.ai and the other races) and build the
 * casters, but neither they nor common.ai contain one cast or item-use call, and creeps have no script at all. In
 * retail an enemy Mountain King still throws Storm Bolt and a Granite Golem hurls its boulder: the engine decides.
 * This file is that decision. Autocast (s_skills.c) stays what the unit's one autocast slot does; everything here
 * is for the spells without one.
 *
 * A spell is classified by its data and its registry row. Bear Form also checks the code, as its shared
 * procedure does. Each class is one row of ai_cast_classes. docs/games/warcraft-3/ai-spell-casting.md has
 * the rules and what is left out. */

/* One class of spell the policy knows how to use, owned by this file and tried in table order by S_TryUnitAICast
 * for every spell the caster could pay for now. `cast` decides whether the spell is of the class, picks a target
 * and casts through the ordinary cast path; true when a cast was made. */
typedef struct {
    bool (*cast)(edict_t *caster, abilityitem_t const *item, uint32_t level);
} aiCastClass_t;

#define AI_CAST_AREA_UNITS 2 // units; 1.29.2 cast Flame Strike on 2 and not on 1 (#584); BZ_COMPAT_GUESS for the classes not measured; enemies an area spell must reach
#define AI_CAST_STOMP_UNITS 3 // units; 1.29.2's creep Tauren Chieftain never stomped 1 or 2 Footmen in 40 s and stomped 3, 4 and 5 at once (#674)
#define AI_CAST_IMMOLATION_UNITS 3 // units; 1.29.2's creep Demon Hunter lit Immolation beside 3 and 6 Footmen, never beside 1 or 2 (#581); enemies inside its Area
#define AI_CAST_SPRAY_LIFE 0.6f // fraction of max life; 1.29.2's creep Alchemist sprayed a Footman of its camp stepped to 59% within 1 s, and never one held at 60% for 3 s, alone or one of four (#581); a friend under it gets Healing Spray
#define AI_IDLE_BEAT 3000 // ms; 1.29.2's idle Holy Light came 3.008 s after its creep Paladin was made and on 3 s multiples after (#946); the idle turn's beat
#define AI_STONE_BEAT 1000 // ms; a Gargoyle first ordered Stone Form one second after creation (#581)
#define AI_CORPSE_BEAT 2000 // ms; idle Cannibalize and Ancestral Spirit with a ready corpse (#581)
#define AI_EAT_LIFE 0.5f // fraction of maximum life; idle and hit at 170/340 and 587.5/1175, never one HP higher
#define AI_EAT_FIGHT 0.25f // fraction of maximum life; fighting a paused enemy at 85/340 and 293.75/1175
#define AI_IMMOLATION_HIT 5000 // ms; 1.29.2 issued unimmolation exactly five seconds after the last damage (#581)
#define AI_DEFENSIVE_LIFE 100 // HP before the hit; Sea Witches and Spirit Walkers reacted at 100 and not 101
#define AI_WALKER_BEAT 2000 // ms; with or without a corpse or an enemy, ethereal Walkers turned solid at two seconds
#define AI_STONE_WOUND 100 // missing HP; idle Gargoyles transformed at 310/410 and 900/1000
#define AI_STONE_LIFE 150 // remaining HP; in combat both maximum lives gave the same cutoff
#define AI_BEAR_RADIUS 300.0f // units before collision: 332 at size 32, 316 at size 16 (#581)
#define AI_CAST_LINE_INSET 1.0f // world units; keeps a line spell's cast point inside Rng against float rounding
#define AI_CAST_HEAL_MISSING 0.25f // fraction of max life; BZ_COMPAT_GUESS: 1.29.2's rule differs per spell (#584: Holy Light and Healing Wave below); a friend must have lost this much before a heal is spent on it
#define AI_CAST_SAVE_LIFE (1.0f / 3.0f) // fraction of max life; 1.29.2's creep Blademaster cast Wind Walk at 33.1-33.2%, never at 33.5% or 34% (#678); at or under it a caster raises its self-preservation spell

/* Where the hostile area of a behaviour class lies. Owned by the area class of this file: it decides the point
 * of the cast and which units a cast would reach. */
typedef enum {
    AI_AREA_CASTER, /* around the caster, radius Area: a no-target spell (War Stomp, Thunder Clap) */
    AI_AREA_POINT,  /* around the cast point, radius Area (Flame Strike, Silence) */
    AI_AREA_LINE,   /* from the caster through the cast point, half-width Area (Shockwave, Carrion Swarm) */
} aiAreaShape_t;

/* One behaviour class whose effect is an area that harms enemies, read by ai_cast_enemy_area. `units`, when set, is
 * how many enemies the area must reach, measured for the class; AI_CAST_AREA_UNITS otherwise. AbilityData cannot
 * say this: War Stomp's target list is `ground`, Blizzard's is empty like Far Sight's, and Flame Strike names
 * `friend` and `self` because it burns them too. The registered procedure can, and every alias of a class, a
 * map's own included, is cast with it. `own` marks an effect that burns the caster's side as well, which then
 * counts against the cast (ai_area_worth). Channelled classes (Blizzard, Starfall) hold while enemies stay in
 * their area: see S_AICastUsable and S_AIChannelSpent. */
typedef struct {
    abilityProc_t proc;
    aiAreaShape_t shape;
    bool own;
    uint32_t units;
} aiAreaClass_t;

/* The area one cast would reach: `from` is the caster for a line and the centre otherwise; `dir` and `len`
 * describe a line only; `own` as the class's. */
typedef struct {
    aiAreaShape_t shape;
    vec2_t from, dir;
    float len, radius;
    bool own;
    uint32_t units;
} aiArea_t;

/* One behaviour class of unit-target spell whose row names no side although its effect is hostile, read by
 * ai_cast_enemy_unit. 1.29.2's Purge, Finger of Death, Banish and Drain Life name only kinds of unit
 * (`air,ground,ward,vuln,invu,tree`, `air,ground,organic`), the shape of Anti-magic Shell's row. The procedure says
 * what the spell does: Finger of Death and Drain damage, Banish leaves its negative buff, Purge strips positive buffs
 * from enemies and slows them. `worth`, when set, is a further rule for the target. */
typedef struct {
    abilityProc_t proc;
    bool (*worth)(edict_t *caster, uint32_t code, edict_t *target);
} aiHostileClass_t;

/* One behaviour class of supporting spell, read by ai_cast_support: the registered procedure, the target shape its
 * rule casts with and the rule, which picks a target (a friend in need, the caster, nothing) and casts. */
typedef struct {
    abilityProc_t proc;
    spellTargetType_t type;
    bool (*cast)(edict_t *caster, abilityitem_t const *item, uint32_t level);
} aiSupportClass_t;

/* An item class (AbilityData's `code`) whose one use gives mana at once, and the Data field of the item's own row
 * holding it (1 = DataA), read by ai_cast_pay when a heal's mana is short. */
typedef struct {
    uint32_t code;
    uint8_t mana;
} aiManaItem_t;

/* 1.29.2's computer Paladin used each of these with its order already Holy Light and lit its friend 0.54-0.6 s later
 * (#580, tools/parity/probes/ai-hero-restoration.j); it kept Clarity (AIrg, mana over time). */
static aiManaItem_t const ai_mana_items[] = {
    { MAKEFOURCC('A','I','m','a'), 1 }, /* Potions of Mana and Greater Mana, Mana Stone */
    { MAKEFOURCC('A','I','m','r'), 1 }, /* Scroll of Mana */
    { MAKEFOURCC('A','I','r','a'), 2 }, /* Scroll of Restoration */
    { MAKEFOURCC('A','I','r','e'), 2 }, /* Potion of Restoration */
};

static aiAreaClass_t const ai_area_classes[] = {
    { CAbilityStomp, AI_AREA_CASTER, false, AI_CAST_STOMP_UNITS },
    { CAbilityWarStompCampaign, AI_AREA_CASTER, false, AI_CAST_STOMP_UNITS },
    { CAbilityThunderClap, AI_AREA_CASTER },
    { CAbilityFanOfKnives, AI_AREA_CASTER },
    { CAbilityHowlOfTerror, AI_AREA_CASTER },
    { CAbilityTaunt, AI_AREA_CASTER },
    { CAbilityLocustSwarm, AI_AREA_CASTER },
    { CAbilityWhirlwind, AI_AREA_CASTER },
    { CAbilityFlameStrike, AI_AREA_POINT, true },
    { CAbilityFlameStrikeNeutral, AI_AREA_POINT, true },
    { CAbilitySilence, AI_AREA_POINT },
    { CAbilityClusterRockets, AI_AREA_POINT },
    { CAbilityCloudOfFog, AI_AREA_POINT },
    { CAbilityInferno, AI_AREA_POINT },
    { CAbilityDreadLordInferno, AI_AREA_POINT },
    { CAbilityStampede, AI_AREA_POINT },
    { CAbilityShockwave, AI_AREA_LINE },
    { CAbilityShockwaveCairne, AI_AREA_LINE },
    { CAbilityShockwaveCampaign, AI_AREA_LINE },
    { CAbilityCarrionSwarm, AI_AREA_LINE },
    { CAbilityBreathOfFire, AI_AREA_LINE },
    { CAbilityBreathOfFireCampaign, AI_AREA_LINE },
    { CAbilityImpale, AI_AREA_LINE },
    { CAbilityStarfall, AI_AREA_CASTER },
    { CAbilityBlizzard, AI_AREA_POINT, true },
    { CAbilityRainOfFire, AI_AREA_POINT, true },
    { CAbilityDeathAndDecay, AI_AREA_POINT, true },
    { CAbilityEarthquake, AI_AREA_POINT },
    { CAbilityMonsoon, AI_AREA_POINT },
    { CAbilityVolcano, AI_AREA_POINT, true },
};

/* Purge is cast on an enemy only when it would strip something from it, the sense Dispel Magic's rule asks
 * (S_DispelSense); its slow comes with it. */
static aiHostileClass_t const ai_hostile_classes[] = {
    { CAbilityPurge, S_DispelSense },
    { CAbilityFingerOfDeath, NULL },
    { CAbilityBanish, NULL },
    { CAbilityDrain, NULL },
    { CAbilityDrainNeutral, NULL },
    { CAbilityDoom, NULL },
};

/* Would the cast only repeat what the target already suffers? True when the target carries one of the buffs the
 * spell's row names in BuffID (a stun on a stunned unit, Hex on a hexed one). G_UnitStatusBuffCode gives each
 * status its retail buff, so the engine's own stun status counts as the rows' BPSE. */
bool S_AICastWasted(abilityitem_t const *item, uint32_t level, edict_t *target) {
    cstring_t const buffs = S_SpellBuffId(item->code, level);
    cstring_t buff;
    for (uint32_t i = 0; (buff = S_SpellBuffToken(buffs, i)); i++) {
        /* Blizzard's second token marks a wave hit. The next wave still hurts
         * that unit, so its presence must not end the computer's channel. */
        if (i == 1 && item->ability->proc == CAbilityBlizzard) continue;
        uint32_t id;
        memcpy(&id, buff, sizeof(id));
        FOR_LOOP(k, target->unit_state ? MAX_UNIT_STATUSES : 0)
            if (G_UnitStatusBuffCode(target->unit_state->statuses + k) == id) return true;
    }
    return false;
}

/* Everything the order itself checks for this target (an enemy when `enemy`, else a friend or the caster itself;
 * cast range, the row's target list with magic immunity and visibility, the ability's own validation) plus the
 * waste rule. */
static bool ai_cast_target_valid(edict_t *caster, abilityitem_t const *item, uint32_t level, edict_t *target,
                                 bool enemy) {
    spellTarget_t st = MAKE(spellTarget_t, .type = SPELL_TARGET_UNIT, .entity = target);
    abilityCall_t call = MAKE(abilityCall_t, .item = item, .target = &st);
    return S_SpellIsAliveTarget(target) &&
        (enemy ? S_SpellIsEnemy(caster, target) : S_SharesSpells(caster, target)) &&
        S_SpellTargetInRange(caster, target, S_SpellRange(item->code, level)) &&
        S_SpellAllowsTarget(item->code, caster, target) && S_AbilityMessage(caster, A_VALIDATE, &call) &&
        !S_AICastWasted(item, level, target);
}

/* Does a target list name a side? Holy Light's and Death Coil's (`notself`) name none: they are for both. */
static bool ai_targs_name_side(uint32_t mask) {
    return (mask & (BZ_TARG_BIT(TARG_FRIEND) | BZ_TARG_BIT(TARG_SELF) | BZ_TARG_BIT(TARG_PLAYERUNITS) |
                    BZ_TARG_BIT(TARG_ALLIES) | BZ_TARG_BIT(TARG_ENEMIES) | BZ_TARG_BIT(TARG_NEUTRAL))) != 0;
}

/* The hostile class of a side-less unit spell, or NULL. */
static aiHostileClass_t const *ai_hostile_class(abilityProc_t proc) {
    FOR_LOOP(i, sizeof(ai_hostile_classes) / sizeof(*ai_hostile_classes))
        if (ai_hostile_classes[i].proc == proc) return ai_hostile_classes + i;
    return NULL;
}

/* An enemy the spell can be cast on now, and for a hostile class one its rule finds worth it. */
static bool ai_cast_enemy_valid(edict_t *caster, abilityitem_t const *item, uint32_t level, edict_t *target,
                                aiHostileClass_t const *hostile) {
    return ai_cast_target_valid(caster, item, level, target, true) &&
        S_CreepSpellWants(caster, item->ability->proc, target) &&
        (!hostile || !hostile->worth || hostile->worth(caster, item->code, target));
}

/* Spells that target one enemy unit: the registry row takes a unit target and the row's target list names
 * `enemy` and no friendly relation (Storm Bolt, Hex, Ensnare, Mana Burn, Devour, the channelled Aerial Shackles), or
 * names no side and its procedure is a row of ai_hostile_classes (Purge, Finger of Death, Banish, Drain Life).
 *
 * BZ_COMPAT_GUESS: which unit retail picks, and when, is not known; no data or script states it. The rule here is
 * the simplest that fits what is seen in play: the unit the caster is attacking, or, when the spell cannot be
 * used on that one, the nearest enemy it can be used on inside the spell's cast range. The caster does not walk
 * to a target. */
static bool ai_cast_enemy_unit(edict_t *caster, abilityitem_t const *item, uint32_t level) {
    cstring_t const targs = G_AbilityLevel(item->code, level)->targs;
    aiHostileClass_t const *hostile = ai_hostile_class(item->ability->proc);
    edict_t *best = S_UnitAttackTarget(caster);
    float best_dist = FLT_MAX;

    if (S_SpellTargetTypeForCode(item->ability, item->code) != SPELL_TARGET_UNIT || !targs) return false;
    {
        uint32_t const mask = S_SpellTargetMask(targs);
        if (!(hostile && !ai_targs_name_side(mask)) && (!(mask & BZ_TARG_BIT(TARG_ENEMIES)) ||
            (mask & (BZ_TARG_BIT(TARG_FRIEND) | BZ_TARG_BIT(TARG_SELF) | BZ_TARG_BIT(TARG_PLAYERUNITS) |
                     BZ_TARG_BIT(TARG_ALLIES))))) return false;
    }
    /* Fix (#2267): a creep keeps Sleep, its bolts, Purge, Charm and Drain Life for the moments s_ai_opener.c names. It
     * cast them here too, in the turns in which 1.29.2's only ever struck. */
    if (S_CreepSpellWaits(caster, item->ability->proc)) return false;
    if (!ai_cast_enemy_valid(caster, item, level, best, hostile)) {
        best = NULL;
        FILTER_EDICTS(target, ai_cast_enemy_valid(caster, item, level, target, hostile)) {
            float const dist = Vector2_distance(&target->s.origin2, &caster->s.origin2);
            if (dist < best_dist) best = target, best_dist = dist;
        }
    }
    return best && S_CastUnitTargetSpell(caster, item->code, best);
}

/* Does `unit` stand inside `area`? A line reaches from the caster `len` along `dir` and `radius` to each side. */
static bool ai_area_covers(aiArea_t const *area, edict_t const *unit) {
    vec2_t const off = Vector2_sub(&unit->s.origin2, &area->from);
    float const along = Vector2_dot(&off, &area->dir);
    if (area->shape != AI_AREA_LINE) return Vector2_len(&off) <= area->radius;
    return along >= 0.0f && along <= area->len && fabsf(off.x * area->dir.y - off.y * area->dir.x) <= area->radius;
}

/* A unit an area spell is cast for: a live enemy the row's target list lets the effect reach (land or air,
 * structure, magic immunity), that the caster's player can see and that does not carry the spell's buff yet. The
 * last rule is also what keeps an effect that is still running from being cast again on the same units. */
static bool ai_area_target(edict_t *caster, abilityitem_t const *item, uint32_t level, edict_t *target) {
    return target != caster && S_SpellIsAliveTarget(target) && S_SpellIsEnemy(caster, target) &&
        S_SpellAllowsAreaTarget(item->code, caster, target) && !S_UnitIsInvisibleToPlayer(target, caster->s.player) &&
        !S_AICastWasted(item, level, target);
}

/* The area class of a registered procedure, or NULL. */
static aiAreaClass_t const *ai_area_class(abilityProc_t proc) {
    FOR_LOOP(i, sizeof(ai_area_classes) / sizeof(*ai_area_classes))
        if (ai_area_classes[i].proc == proc) return ai_area_classes + i;
    return NULL;
}

/* A unit of the caster's side, the caster too, that an effect burning its own side would reach. */
static bool ai_area_own(edict_t *caster, abilityitem_t const *item, edict_t *unit) {
    return S_SpellIsAliveTarget(unit) && (unit == caster || S_SharesSpells(caster, unit)) &&
        S_SpellAllowsAreaTarget(item->code, caster, unit);
}

/* How many units retail wants inside an area before it casts differs per spell, and no data or script states it:
 * War Stomp 3, Flame Strike 2 (area->units, measured, #674). BZ_COMPAT_GUESS: the classes not measured take
 * AI_CAST_AREA_UNITS, and one hero is enough, which is what a creep's War Stomp on a lone hero shows in play.
 * Fix: the caster's own side was not counted, and a Blood Mage burned his Footmen with the enemy's. An effect that burns its own side (area->own) is cast only on more enemies than own units, the caster
 * included: 1.29.2's creep Blood Mage cast Flame Strike on 6 enemies beside 2 of its camp and on 3 beside 2, and
 * not in 35 s on 2 enemies fighting 6 of its camp. */
static bool ai_area_worth(edict_t *caster, abilityitem_t const *item, uint32_t level, aiArea_t const *area) {
    uint32_t count = 0, own = 0;
    bool hero = false;
    FILTER_EDICTS(unit, ai_area_covers(area, unit)) {
        if (ai_area_target(caster, item, level, unit)) count++, hero |= G_UnitIsHero(unit);
        else if (area->own && ai_area_own(caster, item, unit)) own++;
    }
    return (hero || count >= area->units) && own < count;
}

/* Area spells that harm enemies: the registered procedure is a row of ai_area_classes and the registry row's
 * target type fits the row's shape (no target for an area around the caster, a point otherwise).
 *
 * A spell around the caster is cast where the caster stands. A point spell is cast for the unit the caster is
 * attacking, when the spell can reach that unit and it stands inside the cast range: a round area on the unit's
 * position, a line through it to the end of the cast range, as the wave travels on behind its target. Either is
 * cast only when the area is worth it (ai_area_worth). The caster does not walk to a better point. */
static bool ai_cast_enemy_area(edict_t *caster, abilityitem_t const *item, uint32_t level) {
    aiAreaClass_t const *row = ai_area_class(item->ability->proc);
    edict_t *goal = S_UnitAttackTarget(caster);
    float const range = S_SpellRange(item->code, level);
    aiArea_t area = { .from = caster->s.origin2, .radius = S_SpellNumber(item->code, ABILITY_NUMBER_AREA, level) };
    vec2_t point;

    {
        spellTargetType_t const ttype = S_SpellTargetTypeForCode(item->ability, item->code);
        bool const valid_target = row && (row->shape == AI_AREA_CASTER
            ? ttype == SPELL_TARGET_NONE
            : (ttype == SPELL_TARGET_POINT || ttype == SPELL_TARGET_UNIT_OR_POINT));
        if (!valid_target) return false;
    }
    area.shape = row->shape;
    area.own = row->own;
    area.units = row->units ? row->units : AI_CAST_AREA_UNITS;
    if (row->shape == AI_AREA_CASTER)
        return ai_area_worth(caster, item, level, &area) && S_CastNoTargetSpell(caster, item->code);
    if (!ai_area_target(caster, item, level, goal)) return false;
    area.dir = Vector2_sub(&goal->s.origin2, &caster->s.origin2);
    area.len = Vector2_len(&area.dir);
    if ((range > 0.0f && area.len > range) || (row->shape == AI_AREA_LINE && area.len <= AI_CAST_LINE_INSET))
        return false;
    point = area.from = goal->s.origin2;
    if (row->shape == AI_AREA_LINE) {
        area.from = caster->s.origin2;
        area.dir = Vector2_scale(&area.dir, 1.0f / area.len);
        area.len = MAX(area.len, range);
        point = Vector2_mad(&area.from, area.len - AI_CAST_LINE_INSET, &area.dir);
    }
    return ai_area_worth(caster, item, level, &area) && S_CastPointTargetSpell(caster, item->code, &point);
}

static float ai_life(edict_t const *unit) { return unit->health.max_value > 0.0f ? unit->health.value / unit->health.max_value : 1.0f; }

/* Has `target` lost enough life for the heal `item` to be spent on it? One rule per heal class, as 1.29.2 differs per
 * spell (#584). */
typedef bool (*aiHealNeed_t)(edict_t const *target, abilityitem_t const *item, uint32_t level);

/* BZ_COMPAT_GUESS: AI_CAST_HEAL_MISSING of its life, for the heals not settled (Death Coil, Rejuvenation). */
static bool ai_heal_share(edict_t const *target, abilityitem_t const *item, uint32_t level) {
    (void)item; (void)level;
    return ai_life(target) <= 1.0f - AI_CAST_HEAL_MISSING;
}

/* Holy Light: the whole heal, DataA (#675). 1.29.2's creep Paladin, 600 a light, lit no Footman of its camp stepped
 * down to 29% (298 missing at most) nor a 2000-life one at 80% (400 missing), and lit that one at once at 60%. */
static bool ai_heal_whole(edict_t const *target, abilityitem_t const *item, uint32_t level) {
    return target->health.max_value - target->health.value >= S_SpellData(item->code, level, 1);
}

/* Healing Wave: any wound (#676). 1.29.2's creep Shadow Hunter waved at once on a Footman of its camp at 95% and on
 * itself at 94% and 95%; a smaller wound was not tried. */
static bool ai_heal_any(edict_t const *target, abilityitem_t const *item, uint32_t level) {
    (void)item; (void)level;
    return target->health.value < target->health.max_value;
}

/* Is `a` before `b` in a heal's order when no hit says otherwise: created first (the edict serial), the caster after
 * every other? */
static bool ai_heal_first(edict_t const *caster, edict_t const *a, edict_t const *b) {
    return (a == caster) != (b == caster) ? b == caster : a->serial < b->serial;
}

/* Uses the first carried item of ai_mana_items whose one use gives the mana `item` lacks: true when it was used and
 * the spell can be paid. Fix (#580): a heal short of its mana was never cast and these items stayed in the pack;
 * 1.29.2's computer Paladin at 5 mana read a Scroll of Restoration (or drank a mana potion) for a Holy Light on its
 * Knight under attack, and with 70 mana, more than the cost, lit it and kept the scroll. */
static bool ai_cast_pay(edict_t *caster, abilityitem_t const *item, uint32_t level) {
    float const lack = S_SpellUnitCost(caster, item->code, level) - caster->mana.value;
    spellTarget_t const none = { .type = SPELL_TARGET_NONE };
    FOR_LOOP(slot, FIRST_BAG) {
        edict_t *it = G_InventoryItem(caster, slot);
        uint32_t const code = it ? G_ItemUseCode(it) : 0;
        FOR_LOOP(i, code ? sizeof(ai_mana_items) / sizeof(*ai_mana_items) : 0)
            if (ai_mana_items[i].code == G_AbilityCode(code) && S_SpellData(code, 1, ai_mana_items[i].mana) >= lack)
                return G_OrderUseItem(caster, it, &none) && S_SpellCanPay(caster, item->code, level);
    }
    return false;
}

/* Heals, 1.29.2's pick (#804, tools/parity/probes/ai-heal-pick*.j): the friend in range an enemy hit last while in a
 * fight, the caster among them, when `need` says it is worth the heal and the spell can take it; otherwise the friend
 * created first that is, the caster after every other. Fix: the friend with the least life took it; 1.29.2's
 * Paladin lit a friend at 50% before one at 30%, and its Shadow Hunter waved on itself at 99% when hit last. A row
 * that names no side is for enemies too, and the ability's own validation says which (Holy Light hurts the undead,
 * Death Coil all others): with no friend to heal, the unit the caster is attacking takes it when that validation
 * lets it. */
static bool ai_cast_heal_if(edict_t *caster, abilityitem_t const *item, uint32_t level, aiHealNeed_t need) {
    edict_t *hurt = NULL, *best = NULL, *goal = S_UnitAttackTarget(caster);
    float const range = S_SpellRange(item->code, level);
    FILTER_EDICTS(unit, unit->hurt_time && unit_affectingcombat(unit) && (unit == caster || S_SharesSpells(caster, unit)) && S_SpellTargetInRange(caster, unit, range))
        if (!hurt || unit->hurt_time > hurt->hurt_time) hurt = unit;
    if (hurt && need(hurt, item, level) && ai_cast_target_valid(caster, item, level, hurt, false))
        best = hurt;
    /* Fix (#1548): a computer player's caster heals a friend nobody hit only at its full mana. 1.29.2's computer
     * Paladin lit such a Knight at 155 of 155 and never at 70 to 145 of 155 or 125 to 200 of 310; a creep Paladin lit it
     * at 70 of 255 (ai-hero-restoration.j #1548 runs, ai-heal-unhit-creep.j). Its Death Knight coiled no such Ghoul
     * even at full mana (run 3); its Shadow Hunter, hit, waved on itself, so Healing Wave did not come to this. */
    else if (caster->s.player == PLAYER_NEUTRAL_AGGRESSIVE ||
             (caster->mana.value >= caster->mana.max_value && item->ability->proc != CAbilityDeathCoil))
        FILTER_EDICTS(target, need(target, item, level) && ai_cast_target_valid(caster, item, level, target, false))
            if (!best || ai_heal_first(caster, target, best)) best = target;
    if (!best && !ai_targs_name_side(S_SpellTargetMask(G_AbilityLevel(item->code, level)->targs)) &&
        ai_cast_target_valid(caster, item, level, goal, true)) best = goal;
    /* #580: short of the mana, the heal goes only on the friend an enemy hit, paid with an item (ai_cast_pay) */
    return best && (S_SpellCanPay(caster, item->code, level) || (best == hurt && ai_cast_pay(caster, item, level))) &&
        S_CastUnitTargetSpell(caster, item->code, best);
}

static bool ai_cast_heal(edict_t *caster, abilityitem_t const *item, uint32_t level) {
    return ai_cast_heal_if(caster, item, level, ai_heal_share);
}

static bool ai_cast_holy_light(edict_t *caster, abilityitem_t const *item, uint32_t level) {
    return ai_cast_heal_if(caster, item, level, ai_heal_whole);
}

static bool ai_cast_healing_wave(edict_t *caster, abilityitem_t const *item, uint32_t level) {
    return ai_cast_heal_if(caster, item, level, ai_heal_any);
}

/* Buffs on a friend (Anti-magic Shell): the nearest of the caster and the friends that are fighting, that does not
 * carry the buff yet. */
static bool ai_cast_buff(edict_t *caster, abilityitem_t const *item, uint32_t level) {
    edict_t *best = NULL;
    float best_dist = FLT_MAX;
    FILTER_EDICTS(target, (target == caster || S_UnitAttackTarget(target)) &&
                  ai_cast_target_valid(caster, item, level, target, false)) {
        float const dist = Vector2_distance(&target->s.origin2, &caster->s.origin2);
        if (dist < best_dist) best = target, best_dist = dist;
    }
    return best && S_CastUnitTargetSpell(caster, item->code, best);
}

/* Buffs on a friend fighting beside the caster, never the caster itself (Spirit Link, Unholy Frenzy): the nearest such
 * friend that does not carry the buff yet. 1.29.2's creep Spirit Walker and Necromancer cast them that way again and
 * again in a fight, on Footmen, heroes and summons around them, and not once on themselves. BZ_COMPAT_GUESS: which
 * friend retail picks is not known. */
static bool ai_cast_ally_buff(edict_t *caster, abilityitem_t const *item, uint32_t level) {
    edict_t *best = NULL;
    float best_dist = FLT_MAX;
    FILTER_EDICTS(target, target != caster && S_UnitAttackTarget(target) &&
                  ai_cast_target_valid(caster, item, level, target, false)) {
        float const dist = Vector2_distance(&target->s.origin2, &caster->s.origin2);
        if (dist < best_dist) best = target, best_dist = dist;
    }
    return best && S_CastUnitTargetSpell(caster, item->code, best);
}

/* Buffs the caster casts around or on itself (Berserk, Roar, Avatar, Divine Shield): while it does not carry the buff
 * yet. A row
 * without a BuffID (Avatar's) is held back by the ability's own validation while it lasts. */
static bool ai_cast_self(edict_t *caster, abilityitem_t const *item, uint32_t level) {
    return !S_AICastWasted(item, level, caster) && S_CastNoTargetSpell(caster, item->code);
}

/* Self-preservation (Wind Walk): the same, only at or under AI_CAST_SAVE_LIFE of the caster's life. Divine Shield is
 * not one: 1.29.2's creep Paladin raised it at full life, 1.2 to 1.3 s into a fight with six Footmen and with one
 * (#677), so it is cast as the self buffs are. */
static bool ai_cast_save(edict_t *caster, abilityitem_t const *item, uint32_t level) {
    return ai_life(caster) <= AI_CAST_SAVE_LIFE && ai_cast_self(caster, item, level);
}

/* The acquisition turns are staggered. One turn falls in this window after each multiple of the spell's period. */
static bool ai_cast_beat(edict_t const *unit, uint32_t period) {
    uint32_t const t = level.time - MAX(unit->spawn_time, unit->unit_state->unpaused);
    return t >= period && t % period < AI_ACQUIRE_INTERVAL;
}

/* #1109. Both Walker forms carry Acpf. Only the ethereal one turns solid on its own, and the inverse
 * spell's cooldown remains on Acpf until the Walker can turn solid again. */
static bool ai_cast_walker(edict_t *unit, abilityitem_t const *item, uint32_t level) {
    return unit->class_id == MAKEFOURCC('o','s','p','m') && ai_cast_beat(unit, AI_WALKER_BEAT) &&
        S_CastNoTargetSpell(unit, item->code);
}

/* #581. Gargoyles never took Stone Form. The two thresholds are absolute HP, even with a changed maximum. */
static bool ai_cast_stone(edict_t *unit, abilityitem_t const *item, uint32_t level) {
    if (!ai_cast_beat(unit, AI_STONE_BEAT)) return false;
    if (unit->class_id == S_SpellUnitId(item->code, level)) {
        bool cast;
        if (unit->health.value < unit->health.max_value) return false;
        S_SpellIssues(NULL); /* The explicit inverse order publishes itself. */
        cast = unit_issueimmediateorder(unit, "unstoneform");
        S_SpellIssues(unit);
        return cast;
    }
    if (unit->class_id != S_SpellDataId(item->code, level, 1)) return false;
    if (S_UnitAttackTarget(unit) ? unit->health.value > AI_STONE_LIFE :
        unit->health.max_value - unit->health.value < AI_STONE_WOUND) return false;
    /* A heal to full let a statue turn back after three seconds: Stone Form leaves no cooldown on entering. */
    return S_CastNoTargetSpell(unit, item->code);
}

/* Bear Form shares a procedure with unrelated transformations. As each Druid takes its bearform order it stops
 * counting toward the next Druid's decision, leaving a caster in a close group. The order, not the type: a Druid
 * keeps its type through the morph's 1.45 s (#1670). */
static bool ai_cast_bear(edict_t *unit, abilityitem_t const *item, uint32_t level) {
    if (G_AbilityCode(item->code) != MAKEFOURCC('A','b','r','f') || unit->class_id != S_SpellDataId(item->code, level, 1))
        return false;
    FILTER_EDICTS(mate, mate != unit && mate->class_id == unit->class_id && mate->s.player == unit->s.player &&
                  S_SpellIsAliveTarget(mate) && G_GetCurrentOrderId(mate) != G_OrderId("bearform") &&
                  Vector2_distance(&unit->s.origin2, &mate->s.origin2) <= AI_BEAR_RADIUS + unit->collision)
        return S_CastNoTargetSpell(unit, item->code);
    return false;
}

/* #581. Both spells were skipped. Retail issued an immediate order then the same order targeting the corpse.
 * The Walker stopped after the first order if the corpse did not fit. Cannibalize's command owns the approach. */
static bool ai_use_corpse(edict_t *unit, abilityitem_t const *item, bool eat) {
    edict_t *corpse = eat ? S_CannibalizeCorpse(unit, item) : S_AncestralSpiritTarget(unit, item, true);
    cstring_t order = S_AbilityOrder(unit, item->code);
    spellTarget_t aim = { .type = SPELL_TARGET_NONE };
    abilityCall_t const call = { .item = item };
    bool cast;
    if (!corpse) return false;
    S_SpellPublishOrder(unit, item->code, order, &aim);
    if (!eat && !S_AncestralSpiritFits(unit, corpse)) {
        if (S_UnitAttackTarget(unit)) unit_stand(unit);
        return false;
    }
    aim = MAKE(spellTarget_t, .type = SPELL_TARGET_UNIT, .entity = corpse);
    S_SpellPublishOrder(unit, item->code, order, &aim);
    S_SpellIssues(NULL); /* Both orders have already been published. */
    cast = eat ? S_AbilityMessage(unit, A_COMMAND, &call) != 0 : S_CastUnitTargetSpell(unit, item->code, corpse);
    S_SpellIssues(unit);
    return cast;
}

static bool ai_cast_corpse(edict_t *unit, abilityitem_t const *item, uint32_t level) {
    if (ai_life(unit) > (S_UnitAttackTarget(unit) ? AI_EAT_FIGHT : AI_EAT_LIFE)) return false;
    return ai_cast_beat(unit, AI_CORPSE_BEAT) && ai_use_corpse(unit, item, true);
}

/* Corpse spells (Resurrection, Animate Dead): when they can raise as many corpses as one cast raises (DataA). 1.29.2's
 * creep Paladin and Death Knight cast them 2 s in beside six corpses, in a fight and out of one, and never beside one
 * to five in 20 s (#581). */
static bool ai_cast_raise(edict_t *caster, abilityitem_t const *item, uint32_t level) {
    return S_CorpseSpellTargets(caster, item) >= (uint32_t)S_SpellData(item->code, level, 1) &&
        S_CastNoTargetSpell(caster, item->code);
}

/* Is `unit` alive and made by the caster's `code`? A summon carries the ability that made it (summon_ability), a
 * Phoenix is the row's UnitID with the caster as owner, and an illusion carries the buff of the ability. */
static bool ai_summon_of(edict_t *caster, uint32_t code, uint32_t level, edict_t *unit) {
    if (unit->owner != caster || !S_SpellIsAliveTarget(unit)) return false;
    if (unit->summon_ability == code || unit->class_id == S_SpellUnitId(code, level)) return true;
    FOR_LOOP(i, (unit->aiflags & AI_ILLUSION) && unit->unit_state ? MAX_UNIT_STATUSES : 0)
        if (unit->unit_state->statuses[i].level && unit->unit_state->statuses[i].source_ability == code) return true;
    return false;
}

/* Is one of the caster's summons or wards from `code` alive? */
static bool ai_summon_out(edict_t *caster, uint32_t code, uint32_t level) {
    FILTER_EDICTS(unit, ai_summon_of(caster, code, level, unit)) return true;
    return false;
}

/* Summons: in a fight, when none of the caster's summons from this ability is out. Most of them replace the last
 * cast's summons, so a second cast would only buy them new timed life. */
static bool ai_cast_summon(edict_t *caster, abilityitem_t const *item, uint32_t level) {
    return !ai_summon_out(caster, item->code, level) && S_CastNoTargetSpell(caster, item->code);
}

/* A unit of the caster's side, the caster too, that has lost AI_CAST_HEAL_MISSING of its life. */
static bool ai_wounded_friend(edict_t *caster, edict_t *unit) {
    return S_SpellIsAliveTarget(unit) && (unit == caster || S_SharesSpells(caster, unit)) &&
        !G_UnitIsStructure(unit) && ai_life(unit) <= 1.0f - AI_CAST_HEAL_MISSING;
}

/* Wards that heal (Healing Ward): placed on the wounded friend in cast range that has the least life left, while
 * none of the caster's wards from this ability lives. The row has no cooldown in 1.29.2, so only the live ward
 * holds a second one back. BZ_COMPAT_GUESS: retail's point is not known; the ward's aura reaches the units around
 * the one that needs it most. */
static bool ai_cast_heal_ward(edict_t *caster, abilityitem_t const *item, uint32_t level) {
    edict_t *best = NULL;
    float const range = S_SpellRange(item->code, level);
    if (ai_summon_out(caster, item->code, level)) return false;
    FILTER_EDICTS(unit, ai_wounded_friend(caster, unit) &&
                  Vector2_distance(&unit->s.origin2, &caster->s.origin2) <= range)
        if (!best || ai_life(unit) < ai_life(best)) best = unit;
    return best && S_CastPointTargetSpell(caster, item->code, &best->s.origin2);
}

/* Wards and traps against enemies (Serpent Ward, Stasis Trap): on the unit the caster is attacking, when it stands
 * inside cast range (the cast's own check), while none of the caster's wards from this ability lives. Stasis Trap
 * has no cooldown and a 150 s ward, so the live ward is what spaces the casts. BZ_COMPAT_GUESS: retail's point and
 * count are not known. */
static bool ai_cast_enemy_ward(edict_t *caster, abilityitem_t const *item, uint32_t level) {
    edict_t *goal = S_UnitAttackTarget(caster);
    return goal && !ai_summon_out(caster, item->code, level) &&
        S_CastPointTargetSpell(caster, item->code, &goal->s.origin2);
}

/* Channelled heals around the caster (Tranquility): when AI_CAST_AREA_UNITS units of its side inside Area, the
 * caster included, have lost AI_CAST_HEAL_MISSING of their life. BZ_COMPAT_GUESS: the count is the area class's. */
static bool ai_cast_heal_area(edict_t *caster, abilityitem_t const *item, uint32_t level) {
    float const area = S_SpellNumber(item->code, ABILITY_NUMBER_AREA, level);
    uint32_t count = 0;
    FILTER_EDICTS(unit, ai_wounded_friend(caster, unit) && S_SpellAllowsAreaTarget(item->code, caster, unit) &&
                  Vector2_distance(&unit->s.origin2, &caster->s.origin2) <= area) count++;
    return count >= AI_CAST_AREA_UNITS && S_CastNoTargetSpell(caster, item->code);
}

/* Healing Spray: on the friend in cast range, the caster too, that the spray can reach (`targs`) and that has less
 * than AI_CAST_SPRAY_LIFE of its life, the one with the least left. BZ_COMPAT_GUESS: retail's point among several
 * is not known (#804); the spray's Area reaches the units around it. */
static bool ai_cast_heal_spray(edict_t *caster, abilityitem_t const *item, uint32_t level) {
    edict_t *best = NULL;
    float const range = S_SpellRange(item->code, level);
    FILTER_EDICTS(unit, S_SpellIsAliveTarget(unit) && (unit == caster || S_SharesSpells(caster, unit)) &&
                  ai_life(unit) < AI_CAST_SPRAY_LIFE && S_SpellAllowsAreaTarget(item->code, caster, unit) &&
                  Vector2_distance(&unit->s.origin2, &caster->s.origin2) <= range)
        if (!best || ai_life(unit) < ai_life(best)) best = unit;
    return best && S_CastPointTargetSpell(caster, item->code, &best->s.origin2);
}

/* Dispels on an area (Dispel Magic, Disenchant, Devour Magic): on the nearest unit in cast range the area could
 * reach that carries what Abolish Magic's autocast would take off it (a positive buff on an enemy, a negative one on
 * a friend) or is an enemy summon it hurts. BZ_COMPAT_GUESS: the area also strips the buffs of the caster's own
 * units beside that unit; retail's weighing is not known. */
static bool ai_cast_dispel(edict_t *caster, abilityitem_t const *item, uint32_t level) {
    edict_t *best = NULL;
    float best_dist = FLT_MAX, range = S_SpellRange(item->code, level);
    FILTER_EDICTS(target, S_SpellIsAliveTarget(target) && S_SpellAllowsAreaTarget(item->code, caster, target) &&
                  !S_UnitIsInvisibleToPlayer(target, caster->s.player) && S_DispelSense(caster, item->code, target)) {
        float const dist = Vector2_distance(&target->s.origin2, &caster->s.origin2);
        if (dist <= range && dist < best_dist) best = target, best_dist = dist; /* a point's reach is to its centre */
    }
    return best && S_CastPointTargetSpell(caster, item->code, &best->s.origin2);
}

/* The behaviour classes of supporting spells, read by ai_cast_support. AbilityData cannot name these either: Holy
 * Light's target list is `notself` like Death Coil's, Water Elemental's and Berserk's are `_` like Far Sight's,
 * Dispel Magic's names no side, and `friend` is Invisibility's as much as Rejuvenation's. `type` is the target shape
 * the rule casts with; an alias of another shape is not cast. Left out, with the reasons, in the doc. */
static aiSupportClass_t const ai_support_classes[] = {
    { CAbilityHolyBolt, SPELL_TARGET_UNIT, ai_cast_holy_light },
    { CAbilityDeathCoil, SPELL_TARGET_UNIT, ai_cast_heal },
    { CAbilityHealingWave, SPELL_TARGET_UNIT, ai_cast_healing_wave },
    { CAbilityRejuvination, SPELL_TARGET_UNIT, ai_cast_heal },
    { CAbilityAntiMagicShell, SPELL_TARGET_UNIT, ai_cast_buff },
    { CAbilitySpiritLink, SPELL_TARGET_UNIT, ai_cast_ally_buff },
    { CAbilityUnholyFrenzy, SPELL_TARGET_UNIT, ai_cast_ally_buff },
    { CAbilityFrenzy, SPELL_TARGET_NONE, ai_cast_self },
    { CAbilityRoar, SPELL_TARGET_NONE, ai_cast_self },
    { CAbilityBattleRoar, SPELL_TARGET_NONE, ai_cast_self },
    { CAbilityAvatar, SPELL_TARGET_NONE, ai_cast_self },
    { CAbilityDivineShield, SPELL_TARGET_NONE, ai_cast_self },
    { CAbilityWindWalk, SPELL_TARGET_NONE, ai_cast_save },
    { CAbilityMetamorphosis, SPELL_TARGET_NONE, ai_cast_bear },
    { CAbilityStoneForm, SPELL_TARGET_NONE, ai_cast_stone },
    { CAbilitySpiritWalkerForm, SPELL_TARGET_NONE, ai_cast_walker },
    { CAbilityWaterElemental, SPELL_TARGET_NONE, ai_cast_summon },
    { CAbilitySpiritWolf, SPELL_TARGET_NONE, ai_cast_summon },
    { CAbilitySpiritBeast, SPELL_TARGET_NONE, ai_cast_summon },
    { CAbilitySummonGrizzly, SPELL_TARGET_NONE, ai_cast_summon },
    { CAbilitySummonQuillbeast, SPELL_TARGET_NONE, ai_cast_summon },
    { CAbilitySummonWarEagle, SPELL_TARGET_NONE, ai_cast_summon },
    { CAbilitySummonPhoenix, SPELL_TARGET_NONE, ai_cast_summon },
    { CAbilitySpiritOfVengeance, SPELL_TARGET_NONE, ai_cast_summon },
    { CAbilityMirrorImage, SPELL_TARGET_NONE, ai_cast_summon },
    { CAbilityDispelMagic, SPELL_TARGET_POINT, ai_cast_dispel },
    { CAbilityDispelMagic, SPELL_TARGET_UNIT_OR_POINT, ai_cast_dispel }, /* Adis, Advm */
    { CAbilityHealingWard, SPELL_TARGET_POINT, ai_cast_heal_ward },
    { CAbilitySerpentWard, SPELL_TARGET_POINT, ai_cast_enemy_ward },
    { CAbilityStasisTrap, SPELL_TARGET_POINT, ai_cast_enemy_ward },
    { CAbilityTranquility, SPELL_TARGET_NONE, ai_cast_heal_area },
    { CAbilityHealingSpray, SPELL_TARGET_POINT, ai_cast_heal_spray },
    { CAbilityResurrection, SPELL_TARGET_NONE, ai_cast_raise },
    { CAbilityAnimateDead, SPELL_TARGET_NONE, ai_cast_raise },
    { CAbilityCannibalize, SPELL_TARGET_NONE, ai_cast_corpse },
};

/* Spells that support the caster's side: heals, buffs, summons, dispels and self-preservation. The registered
 * procedure and the registry row's target type are a row of ai_support_classes. */
static bool ai_cast_support(edict_t *caster, abilityitem_t const *item, uint32_t level) {
    FOR_LOOP(i, sizeof(ai_support_classes) / sizeof(*ai_support_classes))
        if (ai_support_classes[i].proc == item->ability->proc &&
            ai_support_classes[i].type == S_SpellTargetTypeForCode(item->ability, item->code))
            return ai_support_classes[i].cast(caster, item, level);
    return false;
}

/* Add a class as a row. */
static aiCastClass_t const ai_cast_classes[] = {
    { ai_cast_enemy_unit },
    { ai_cast_enemy_area },
    { ai_cast_support },
};

/* Can `unit` use `code` by itself now? A spell on the shared cast processor that it owns at a level, has the
 * research for and can pay, and that is neither the autocast scheduler's (AB_AUTOCAST: its switch is the
 * player's or the unit's default) nor a toggle. A channel puts its caster to stand (spell_begin_channel); while it
 * lasts the unit neither acquires (G_ShouldAcquireThisFrame), strikes back nor answers a call for help
 * (order_attack_internal), nor is it re-tasked by its computer's army (G_BotAttackMove) or its creep camp's leash
 * (G_CreepGuardTick), and it fights again from its stand once the channel ends. ai_cast_owned is all of it but the
 * activation (alive, able to act, not silenced, cooldown, mana). */
static bool ai_cast_owned(edict_t *unit, abilityitem_t const *item, uint32_t level) {
    return level && item->ability && (item->ability->flags & AB_SPELL) && item->ability->proc &&
        !(item->ability->flags & (AB_AUTOCAST | AB_TOGGLE | AB_PASSIVE)) && G_UnitAbilityResearchAvailable(unit, item->code);
}

bool S_AICastUsable(edict_t *unit, abilityitem_t const *item, uint32_t level) {
    return ai_cast_owned(unit, item, level) && S_SpellCanActivate(unit, item->code, level, false);
}

/* Is the spell a heal of ai_cast_heal_if that the unit owns as S_AICastUsable says, ready and not silenced, and only
 * short of its mana? It is still tried in a fight, where the heal pays with an item (ai_cast_pay, #580). A stunned,
 * hexed or cycloned unit has no attack target, so no fight turn.
 * Fix (#2984): ask ai_cast_owned first. An ability without a registry row (the Archer's Elune's Grace, Aegr) is in
 * no class, and reading the row's procedure crashed the game at the Archer's first fight turn. */
static bool ai_cast_short(edict_t *unit, abilityitem_t const *item, uint32_t level) {
    bool heal = false;
    if (!ai_cast_owned(unit, item, level)) return false;
    FOR_LOOP(i, sizeof(ai_support_classes) / sizeof(*ai_support_classes))
        heal |= ai_support_classes[i].proc == item->ability->proc && (ai_support_classes[i].cast == ai_cast_heal ||
            ai_support_classes[i].cast == ai_cast_holy_light || ai_support_classes[i].cast == ai_cast_healing_wave);
    return heal && !S_SpellCanPay(unit, item->code, level) && S_SpellCooldownReady(unit, item->code) &&
        !S_UnitIsSilenced(unit);
}

/* Are AI_CAST_IMMOLATION_UNITS enemies inside the toggle's Area around `unit`, by the area classes' rule for whom an
 * effect reaches (ai_area_target)? 1.29.2's creep Demon Hunter lit Immolation as three or six Footmen reached him and
 * never beside one or two in 15-20 s (#581). */
static bool ai_toggle_crowd(edict_t *unit, abilityitem_t const *item, uint32_t level) {
    float const area = S_SpellNumber(item->code, ABILITY_NUMBER_AREA, level);
    uint32_t count = 0;
    FILTER_EDICTS(foe, ai_area_target(unit, item, level, foe) &&
                  Vector2_distance(&foe->s.origin2, &unit->s.origin2) <= area)
        count++;
    return count >= AI_CAST_IMMOLATION_UNITS;
}

/* The one toggle a unit switches on by itself in a fight. Mana Shield reacts to damage in S_TryUnitAIHitCast, Defend and
 * Magic Defense to a hit before it hurts (s_ai_stance.c).
 * #581. Immolation used to burn until the mana ran out. In 1.29.2 even three paused enemies did not light it
 * until one hurt the caster. Five seconds without another hit put it out even with all three still beside him.
 * Use the toggle's orders so the usual events and requirements apply. */
static bool ai_cast_toggle(edict_t *unit, abilityitem_t const *item, uint32_t rank, bool idle) {
    abilityCall_t const call = { .item = item };
    if (!rank || item->ability->proc != CAbilityImmolation) return false;
    bool const lit = S_AbilityMessage(unit, A_TOGGLE_ON, &call);
    if (!unit->hurt_time || level.time - unit->hurt_time >= AI_IMMOLATION_HIT)
        return unit->hurt_time && lit && G_IssueImmediateOrderById(unit, G_OrderId(S_ToggleOrder(item->code, false)));
    return !idle && !lit && ai_toggle_crowd(unit, item, rank) &&
        G_IssueImmediateOrderById(unit, G_OrderId(S_ToggleOrder(item->code, true)));
}

/* Does the ability heal, use corpses or change form while idle?
 * The only spells an idle unit casts (S_TryUnitAIIdleCast): 1.29.2's creep Alchemist
 * sprayed, its Paladin lit a wounded camp mate and its Paladin and Death Knight raised with no enemy near (#581).
 * Fix (#904): Healing Wave (left out of the list) and Rejuvenation wait for a fight; 1.29.2's creep Shadow Hunter and
 * Furbolg Shaman left a camp mate at half its life for 12 s, where the engine healed it at once.
 * Fix (#946): Holy Light waits for its full mana. 1.29.2's creep Paladin lit a camp mate at 40% to 70% at full mana,
 * nothing at nine tenths of it or less, and again only once its mana was set full; the engine lit the mate again after
 * each cooldown. Its Alchemist sprayed twice 11.7 s apart, so the spray needs no full mana.
 * Both rules were the creeps' only; a computer player's units, the only others that get this turn, keep them too
 * (#904). 1.29.2's Human computer's Shadow Hunter and Furbolg Shaman left its Footman at 40% for 14 s, the Shadow
 * Hunter after a fight too, and its Paladin lit the Footman at full mana and not at half. */
static bool ai_cast_idle(edict_t const *unit, ability_t const *ability) {
    if (ability && ability->proc == CAbilityRejuvination) return false;
    if (ability && ability->proc == CAbilityHolyBolt &&
        (unit->mana.value < unit->mana.max_value || !ai_cast_beat(unit, AI_IDLE_BEAT)))
        return false;
    FOR_LOOP(i, ability ? sizeof(ai_support_classes) / sizeof(*ai_support_classes) : 0) {
        bool (*cast)(edict_t *, abilityitem_t const *, uint32_t) = ai_support_classes[i].cast;
        if (ai_support_classes[i].proc == ability->proc)
            return cast == ai_cast_heal || cast == ai_cast_holy_light || cast == ai_cast_heal_ward ||
                cast == ai_cast_heal_area || cast == ai_cast_heal_spray || cast == ai_cast_raise ||
                cast == ai_cast_stone || cast == ai_cast_corpse || cast == ai_cast_walker;
    }
    return false;
}

/* One spell's turn: every class in a fight, the support classes ai_cast_idle names only for an `idle` unit. */
static bool ai_cast_code(edict_t *unit, uint32_t code, bool idle) {
    abilityitem_t const item = S_AbilityItem(code);
    uint32_t const level = G_UnitAbilityLevel(unit, code);
    if (item.ability && (item.ability->flags & AB_TOGGLE)) return ai_cast_toggle(unit, &item, level, idle);
    if (idle && !ai_cast_idle(unit, item.ability)) return false;
    if (!S_AICastUsable(unit, &item, level)) return !idle && ai_cast_short(unit, &item, level) && ai_cast_support(unit, &item, level);
    if (idle) return ai_cast_support(unit, &item, level);
    FOR_LOOP(i, sizeof(ai_cast_classes) / sizeof(*ai_cast_classes))
        if (ai_cast_classes[i].cast(unit, &item, level)) return true;
    return false;
}

/* A hit gives Cannibalize the same threshold as an idle turn, even during a fight. */
static bool ai_cast_hit(edict_t *unit, uint32_t code, float life) {
    abilityitem_t const item = S_AbilityItem(code);
    if (!item.ability) return false;
    if (item.ability->proc == CAbilityCannibalize)
        return life <= unit->health.max_value * AI_EAT_LIFE && S_AICastUsable(unit, &item, G_UnitAbilityLevel(unit, code)) &&
            ai_use_corpse(unit, &item, true);
    if (item.ability->proc == CAbilityManaShield && life <= AI_DEFENSIVE_LIFE && unit->mana.value > 0) {
        abilityCall_t const call = { .item = &item };
        uint32_t const rank = G_UnitAbilityLevel(unit, code);
        return rank && !S_AbilityMessage(unit, A_TOGGLE_ON, &call) && G_UnitAbilityResearchAvailable(unit, code) &&
            S_SpellCanActivate(unit, code, rank, false) && unit_issueimmediateorder(unit, "manashieldon");
    }
    return false;
}

/* The unit's spells in the order it carries them: the unit type's list, abilities added at run time, then a
 * hero's learned skills. A positive hit_life selects damage reactions instead of the ordinary cast turn. */
static bool ai_cast_any(edict_t *unit, bool idle, float hit_life) {
    uint32_t codes[MAX_ABILITIES * 2 + MAX_HERO_ABILITIES];
    uint32_t const count = S_EngineeringCollectUnitAbilities(unit, codes, sizeof(codes) / sizeof(*codes));
    bool cast = false;

    S_SpellIssues(unit); /* its casts issue their orders first, as 1.29.2's do (#872) */
    FOR_LOOP(i, count)
        if ((cast = hit_life > 0 ? ai_cast_hit(unit, codes[i], hit_life) : ai_cast_code(unit, codes[i], idle))) break;
    S_SpellIssues(NULL);
    return cast;
}

/* Is `unit` one no player micro-manages: a unit of a computer player whose AI script runs, or of Neutral Hostile?
 * A human player's units never are, and neither are a computer slot's without a running script (a campaign's
 * scripted army, a custom map's triggered units). An illusion casts nothing: it is a copy that only attacks. */
bool S_AICastUnit(edict_t const *unit) {
    return unit && unit->unit_state && unit->s.player < MAX_PLAYERS && !(unit->aiflags & AI_ILLUSION) &&
        (unit->s.player == PLAYER_NEUTRAL_AGGRESSIVE || level.bots[unit->s.player].vm);
}

/* #581. The Walker tries every two seconds, even in an attack windup. Acquisition turns can miss
 * the whole window, so take this turn in the ability update, before the attack advances. */
void S_AIAncestralSpirit(edict_t *unit) {
    if (!S_AICastUnit(unit) || !unit->currentmove) return;
    uint32_t const age = level.time - MAX(unit->spawn_time, unit->unit_state->unpaused);
    if (age < AI_CORPSE_BEAT || age % AI_CORPSE_BEAT >= FRAMETIME ||
        (unit->currentmove->think != ai_stand && !S_UnitAttackTarget(unit)) ||
        M_IsDead(unit) || G_UnitHasFlag(unit, UNIT_FLAG_PAUSED) || G_UnitIsSleeping(unit) ||
        unit_hasstatusstate(unit, WC3_STATUS_STATE_STUNNED) || S_SpellIsChanneling(unit)) return;
    abilityAliasRef_t const ref = S_ResolveAbilityAlias(unit, MAKEFOURCC('A','a','s','t'));
    if (!ref.level) return;
    abilityitem_t const item = S_AbilityItem(ref.alias);
    if (!S_AICastUsable(unit, &item, ref.level)) return;
    S_SpellIssues(unit);
    ai_use_corpse(unit, &item, false);
    S_SpellIssues(NULL);
}

/* #581, #1109. Mana Shield and Ethereal Form react to life before the blow, so crossing 100
 * on this hit is too late. Leave the hit itself and its mitigation to the normal damage path. */
void S_TryUnitAIHitCast(edict_t *unit, edict_t *attacker, float life_before_hit) {
    if (!S_AICastUnit(unit) || !attacker || !S_SpellIsEnemy(unit, attacker) || S_SpellIsChanneling(unit)) return;
    /* A hit has had its spell from the call for help already. A buff's tick calls nobody, but its victim answers it. */
    S_TryCreepOpener(unit, attacker);
    /* A Footman dealing scripted magic damage still provoked the change. A Sorceress dealing
     * the same damage never did. The attacker matters, even when the hit is not a weapon strike. */
    if (life_before_hit <= AI_DEFENSIVE_LIFE && unit->class_id == MAKEFOURCC('o','s','p','w') &&
        attacker->unit_state && S_UnitAttackSlotEnabled(attacker, 0) &&
        attacker->unit_state->attack1.type != ATK_MAGIC && G_UnitAbilityLevel(unit, MAKEFOURCC('A','e','t','f')) &&
        unit_issueimmediateorder(unit, "uncorporealform")) return;
    if (life_before_hit <= AI_DEFENSIVE_LIFE || life_before_hit <= unit->health.max_value * AI_EAT_LIFE)
        ai_cast_any(unit, false, life_before_hit);
}

/* The idle turn of such a unit: the rules in ai_cast_idle only, so after a fight its healers top
 * the army or the creep camp up with the same choice of target and the same "wounded enough" rule as in the fight. Called from ai_stand
 * at its acquisition cadence when there is no enemy to engage, so only a unit that stands idle gets it: one under an
 * order, on a script's move, on Hold Position, asleep or walking back to its camp does not. Fix: healing ran only
 * in a fight, and a computer's Paladin stood beside wounded allies once it was over. True when a cast was made. */
bool S_TryUnitAIIdleCast(edict_t *unit) { return S_AICastUnit(unit) && ai_cast_any(unit, true, 0); }

/* The cast turn of a fighting unit that no player micro-manages (S_AICastUnit). Called from
 * G_TryUnitCombatAutocast, so at the autocast cadence, between two swings or shots of an attack. True when a cast
 * was made; the caller ends its tick. The cast interrupts the attack, and the caster takes it up again with its target
 * after the backswing (S_SpellInterrupt); a creep's guard combat goes on with it. A move the spell gives the caster
 * (Devour walking up to its victim) is the spell's own. This used to put the attack back by hand over the cast poses
 * of a few spells, as no cast had a cast point or backswing (issue #587). */
bool S_TryUnitAICast(edict_t *unit) {
    bool cast;

    if (!S_AICastUnit(unit) || !S_UnitAttackTarget(unit)) return false;
    S_SpellInterrupt(unit);
    cast = ai_cast_any(unit, false, 0);
    S_SpellInterrupt(NULL);
    return cast;
}

/* Has the channel of such a unit lost its purpose: an area channel of the enemy area class (Blizzard, Rain of Fire,
 * Starfall) with no enemy that counts (ai_area_target) left in its area, around its point or around the caster?
 * spell_run_frame (s_spell.c) then ends it. Fix: the caster channelled over nobody until the spell ran out. 1.29.2's
 * creep Archmage ended its ten-wave Blizzard (rank 3) 5.4 s after its first wave, 3.4 s after the Footmen under it
 * ran; BZ_COMPAT_GUESS: how often retail checks is not known, this checks every frame. A human player's channel is
 * the player's to end. */
bool S_AIChannelSpent(edict_t *unit) {
    channel_t const *cast = G_GetChannel(unit);
    abilityitem_t const item = cast && cast->code ? S_AbilityItem(cast->code) : MAKE(abilityitem_t, 0);
    aiAreaClass_t const *row = item.ability ? ai_area_class(item.ability->proc) : NULL;
    uint32_t const level = row ? G_UnitAbilityLevel(unit, cast->code) : 0;
    aiArea_t const area = { .shape = AI_AREA_POINT, .from = row && cast->has_point ? cast->point : unit->s.origin2,
        .radius = row ? S_SpellNumber(cast->code, ABILITY_NUMBER_AREA, level) : 0.0f };
    if (!row || row->shape == AI_AREA_LINE || !S_AICastUnit(unit) || !(area.radius > 0.0f)) return false;
    FILTER_EDICTS(target, ai_area_covers(&area, target) && ai_area_target(unit, &item, level, target)) return false;
    return true;
}
