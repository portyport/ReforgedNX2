/*
 * s_garek.c — the hero spells of Garek, alive and undead: Sweeping Strike and Relentless Cleave (AHsw), Unyielding
 * Guard and Undying Defiance (AHbd), Battering Ram (AUbr), Grim Conviction and Avatar of Light (AUvg).
 *
 * One code serves the two spells and the talents' versions of both; a version differs only in which columns of its row
 * have a number, so every column is read for every row. The columns' meaning is the World Editor's name for them and
 * the tooltips; what neither says is an assumption, listed in docs/games/warcraft-3/forsaken-heroes.md.
 */
#include "s_forsaken.h"
#include "s_item_ratings.h"
#include "s_skills.h"

#define ID_CLEAVE MAKEFOURCC('A','H','s','w') // rawcode; the base of Sweeping Strike and Relentless Cleave
#define CLEAVE_DAMAGE 1 // Data column; DataA, damage to each unit
#define CLEAVE_ANGLE 2 // Data column; DataB, degrees of the whole cone
#define CLEAVE_DELAY 3 // Data column; DataC, seconds from the cast to the hit
#define CLEAVE_STRENGTH 4 // Data column; DataD, whole percent of the Hero's Strength added to the damage
#define CLEAVE_HEAL 5 // Data column; DataE, hit points to the caster for each unit hit
#define CLEAVE_TARGETS 6 // Data column; DataF, the most units hit
#define CLEAVE_BLEED_TICK_MS 1000u // ms; DataI is a share "per second"
#define CLEAVE_CANDIDATES 256u // units; more than stand in any cone

/* What a cleave leaves on a unit. Each has a column of its own for the amount and for how long on a unit and a Hero;
 * the armor's times are Dur and HeroDur. */
typedef struct { uint32_t amount, seconds, hero_seconds; } cleaveEffect_t;
enum { CLEAVE_ARMOR, CLEAVE_SPEED, CLEAVE_BLEED, CLEAVE_EFFECTS };
static cleaveEffect_t const cleave_effects[CLEAVE_EFFECTS] = {
    { 7, 0, 0 },   /* DataG, points of armor */
    { 8, 11, 12 }, /* DataH, whole percent of the attack rate; DataK, DataL */
    { 9, 13, 14 }, /* DataI, whole percent of the most life, each second; DataM, DataN */
};

/* A new buff on `target`: what the hero spells' buffs have in common. */
heroabilitystatus_t *S_HeroBuff(edict_t *target, heroBuff_t const *buff) {
    status_application_t const app = {
        .buff = buff->buff, .level = buff->level, .duration = S_RatedDebuffTime(target, buff->buff, buff->seconds),
        .source_ability = buff->code, .rank = buff->rank, .source = buff->source,
        .buff_flags = buff->side | WC3_STATUS_BUFF_MAGICAL,
        .stack_policy = buff->per_source ? WC3_STATUS_STACK_INDEPENDENT : WC3_STATUS_STACK_DEFAULT };
    heroabilitystatus_t *status = unit_applystatus(target, &app);
    uint32_t count = 0;
    if (!status) return NULL;
    FOR_LOOP(i, WC3_STATUS_MAX_MODIFIERS) {
        wc3_status_modifier_t const mod = { .type = buff->mods[i].type, .policy = WC3_STATUS_MOD_ADD,
                                            .value = buff->mods[i].value };
        if (mod.value != 0.0f) unit_status_setmodifier(status, count++, &mod);
    }
    S_AttackRateChanged(target);
    return status;
}

/* ---- Relentless Cleave ---------------------------------------------------- */

/* The buff of one effect. A row's BuffID names all three in their order (AUs2) or only those it has (AUsw's Bder,
 * AHs1's Bslo). */
static cstring_t cleave_buff(uint32_t code, uint32_t rank, uint32_t effect) {
    static cstring_t const stock[CLEAVE_EFFECTS] = { "Bder", "Bslo", "BHsw" };
    cstring_t const list = S_SpellBuffId(code, rank);
    uint32_t place = effect;
    if (!S_SpellBuffToken(list, CLEAVE_EFFECTS - 1)) {
        place = 0;
        FOR_LOOP(i, effect) place += S_SpellData(code, rank, cleave_effects[i].amount) > 0.0f;
    }
    cstring_t const buff = S_SpellBuffToken(list, place);
    return buff ? buff : stock[effect];
}

static void cleave_leave(edict_t *caster, edict_t *target, uint32_t code, uint32_t rank) {
    bool const hero = S_UnitIsResistant(target);
    FOR_LOOP(i, CLEAVE_EFFECTS) {
        cleaveEffect_t const *effect = cleave_effects + i;
        float const amount = S_SpellData(code, rank, effect->amount);
        float const seconds = !effect->seconds ? S_SpellDuration(code, rank, hero)
                                               : S_SpellData(code, rank, hero ? effect->hero_seconds : effect->seconds);
        if (amount <= 0.0f || seconds <= 0.0f) continue;
        heroBuff_t buff = { .code = code, .rank = rank, .buff = cleave_buff(code, rank, i), .level = rank,
                            .seconds = seconds, .source = caster, .side = WC3_STATUS_BUFF_NEGATIVE };
        if (i == CLEAVE_ARMOR) buff.mods[0].type = WC3_STATUS_MOD_ARMOR_FLAT, buff.mods[0].value = -amount;
        if (i == CLEAVE_SPEED) buff.mods[0].type = WC3_STATUS_MOD_ATTACK_SPEED_PERCENT, buff.mods[0].value = -amount * 0.01f;
        heroabilitystatus_t *status = S_HeroBuff(target, &buff);
        /* The first tick comes at once, so that ten seconds take the share ten times. */
        if (status && i == CLEAVE_BLEED) status->next_tick = G_Time() + FRAMETIME;
    }
}

typedef struct { edict_t *unit; uint32_t serial; float distance; } cleaveHit_t;

static int cleave_nearer(void const *a, void const *b) {
    cleaveHit_t const *left = a, *right = b;
    if (left->distance != right->distance) return left->distance < right->distance ? -1 : 1;
    return (left->unit > right->unit) - (left->unit < right->unit);
}

/* The units of the cone from the caster along `facing`, the nearest first. */
static uint32_t cleave_units(edict_t *caster, uint32_t code, uint32_t rank, float facing, cleaveHit_t *hits) {
    float const area = S_SpellNumber(code, ABILITY_NUMBER_AREA, rank);
    float const edge = cosf(MIN(180.0f, S_SpellData(code, rank, CLEAVE_ANGLE) * 0.5f) * (float)M_PI / 180.0f);
    vec2_t const *from = &caster->s.origin2;
    uint32_t count = 0;
    FILTER_EDICTS(target, target != caster && S_SpellAllowsAreaTargetLevel(code, rank, caster, target) &&
                  S_SpellInArea(target, from, area)) {
        vec2_t const way = Vector2_sub(&target->s.origin2, from);
        float const distance = Vector2_len(&way);
        /* A unit the caster stands in is in front of it whatever its centre says. */
        if (distance > target->collision && way.x * cosf(facing) + way.y * sinf(facing) < distance * edge - 0.01f) continue;
        if (count < CLEAVE_CANDIDATES) hits[count++] = MAKE(cleaveHit_t, target, target->serial, distance);
    }
    qsort(hits, count, sizeof(*hits), cleave_nearer);
    return count;
}

static void cleave_strike(edict_t *caster, uint32_t code, uint32_t rank, float facing) {
    cleaveHit_t hits[CLEAVE_CANDIDATES];
    uint32_t const most = (uint32_t)MAX(0.0f, S_SpellData(code, rank, CLEAVE_TARGETS)), serial = caster->serial;
    float const strength = G_UnitIsHero(caster) ? (float)caster->unit_state->hero.str : 0.0f;
    float const damage = S_SpellData(code, rank, CLEAVE_DAMAGE) + strength * S_SpellData(code, rank, CLEAVE_STRENGTH) * 0.01f;
    uint32_t const count = cleave_units(caster, code, rank, facing, hits);
    uint32_t struck = 0;
    FOR_LOOP(i, most ? MIN(most, count) : count) {
        edict_t *target = hits[i].unit;
        if (!target->inuse || target->serial != hits[i].serial || M_IsDead(target)) continue;
        G_SpawnAbilityEffectTarget(code, WC3_EFFECT_TARGET, 0, target, NULL, true);
        struck++;
        S_SpellDamage(target, caster, damage);
        if (!caster->inuse || caster->serial != serial || M_IsDead(caster)) return;
        if (target->inuse && target->serial == hits[i].serial && !M_IsDead(target)) cleave_leave(caster, target, code, rank);
    }
    if (struck) S_SpellHealFrom(caster, caster, S_SpellData(code, rank, CLEAVE_HEAL) * (float)struck);
}

void cleave_think(edict_t *strike) {
    edict_t *caster = S_SpellChannelOwner(strike);
    uint32_t const code = strike->class_id, rank = strike->resources;
    float const facing = strike->facing;
    if (caster && !M_IsDead(caster) && (int32_t)(G_Time() - strike->freetime) < 0) return;
    G_FreeEdict(strike);
    if (caster && S_SpellIsAliveTarget(caster)) cleave_strike(caster, code, rank, facing);
}

static void cleave_execute(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    uint32_t const rank = S_SpellLevel(caster, spell->code);
    float const delay = S_SpellData(spell->code, rank, CLEAVE_DELAY);
    vec2_t const way = Vector2_sub(&st.point, &caster->s.origin2);
    float const facing = Vector2_len(&way) > 0.001f ? atan2f(way.y, way.x) : caster->facing;
    edict_t *strike;
    G_SpawnAbilityEffectTarget(spell->code, WC3_EFFECT_CASTER, 0, caster, NULL, true);
    if (delay <= 0.0f || !(strike = S_SpellIdentityThinker(caster, spell->code, NULL))) {
        cleave_strike(caster, spell->code, rank, facing);
        return;
    }
    strike->svflags |= SVF_NOCLIENT;
    strike->resources = rank;
    strike->facing = facing;
    strike->freetime = G_Time() + (uint32_t)(delay * 1000.0f);
    strike->think = cleave_think;
}

static void cleave_bleed(edict_t *target, heroabilitystatus_t *slot) {
    edict_t *caster = S_SpellStatusSource(slot);
    float const share = S_SpellData(slot->source_ability, slot->rank, cleave_effects[CLEAVE_BLEED].amount) * 0.01f;
    while (unit_status_take_due_tick(slot, CLEAVE_BLEED_TICK_MS, G_Time())) {
        S_SpellTickDamage(target, caster, target->health.max_value * share, TICK_PLAIN);
        if (M_IsDead(target)) break;
    }
}

/* Name=Relentless Cleave
 * Ubertip="Strikes the target area, dealing <AUsw,DataA1> damage to enemy units, reducing their armor by ..." */
BZ_ABILITY_PROC(CAbilityHeroCleave) {
    if (msg == A_STATUS_TICK && call && call->status.slot) {
        if (call->status.slot->next_tick) cleave_bleed(ent, call->status.slot);
        return true;
    }
    if (msg != A_EXECUTE || !call || !call->item || !call->target) return CAbilitySimpleSpell(ent, msg, call);
    cleave_execute(ent, *call->target, call->item);
    return true;
}

/* ---- Undying Defiance ----------------------------------------------------- */

#define GUARD_REDUCTION 1 // Data column; DataA, whole percent off the damage taken
#define GUARD_SLOW 2 // Data column; DataB, whole percent off the movement speed
#define GUARD_RATE 3 // Data column; DataC, whole percent of attack rate gained when hurt
#define GUARD_RATE_SECONDS 4 // Data column; DataD, seconds that gain lasts
#define GUARD_REFLECT 6 // Data column; DataF, whole percent of a melee hit returned
#define GUARD_ABILITY_SPEED 8 // Data column; DataH, whole percent of ability speed gained with the attack rate

/* BuffID names the stance and then the gain. */
static cstring_t guard_buff(uint32_t code, uint32_t rank, uint32_t place) {
    cstring_t const buff = S_SpellBuffToken(S_SpellBuffId(code, rank), place);
    return buff ? buff : place ? "BUbo" : "BUbt";
}

static heroabilitystatus_t *guard_stance(edict_t *unit, uint32_t code, uint32_t rank) {
    uint32_t buff;
    memcpy(&buff, guard_buff(code, rank, 0), sizeof(buff));
    heroabilitystatus_t *stance = unit_findstatus(unit, buff);
    return stance && (!stance->timestamp || stance->timestamp > G_Time()) ? stance : NULL;
}

BZ_SIMPLE_SPELL_PROC(AbilityHeroGuardCast) {
    uint32_t const code = spell->code, rank = S_SpellLevel(caster, code);
    (void)st;
    heroabilitystatus_t *stance = S_HeroBuff(caster, &MAKE(heroBuff_t, .code = code, .rank = rank, .level = rank,
        .buff = guard_buff(code, rank, 0), .seconds = S_SpellHeroDuration(code, rank, caster), .source = caster,
        .side = WC3_STATUS_BUFF_POSITIVE, .mods = {
            { WC3_STATUS_MOD_DAMAGE_TAKEN_PERCENT, -0.01f * S_SpellData(code, rank, GUARD_REDUCTION) },
            { WC3_STATUS_MOD_MOVE_SPEED_PERCENT, -0.01f * S_SpellData(code, rank, GUARD_SLOW) },
            { RATING_REFLECT, 0.01f * S_SpellData(code, rank, GUARD_REFLECT) } }));
    if (stance) stance->data = code; /* the damage event asks for it */
    G_SpawnAbilityEffectTarget(code, WC3_EFFECT_SPECIAL, 0, caster, NULL, true);
}

/* Any damage taken in the stance starts the gain, or starts it over. */
static void guard_hurt(edict_t *unit, heroabilitystatus_t const *stance) {
    uint32_t const code = stance->source_ability, rank = stance->rank;
    if (stance != guard_stance(unit, code, rank)) return;
    S_HeroBuff(unit, &MAKE(heroBuff_t, .code = code, .rank = rank, .level = rank, .buff = guard_buff(code, rank, 1),
        .seconds = S_SpellData(code, rank, GUARD_RATE_SECONDS), .source = unit, .side = WC3_STATUS_BUFF_POSITIVE, .mods = {
            { WC3_STATUS_MOD_ATTACK_SPEED_PERCENT, 0.01f * S_SpellData(code, rank, GUARD_RATE) },
            { RATING_COOLDOWN, 0.01f * S_SpellData(code, rank, GUARD_ABILITY_SPEED) } }));
}

/* AHb2: an attack on the unit in its stance brings its cleave back sooner. */
void S_GuardAttacked(heroHit_t const *hit) {
    if (!guard_stance(hit->unit, hit->entry->code, hit->level)) return;
    abilityAliasRef_t const cleave = S_ResolveAbilityAlias(hit->unit, ID_CLEAVE);
    if (cleave.alias) S_SpellHastenCooldown(hit->unit, cleave.alias, (uint32_t)(hit->entry->mod.value * 1000.0f));
}

/* Name=Undying Defiance */
BZ_ABILITY_PROC(CAbilityHeroGuard) {
    if (msg != A_DAMAGED) return CAbilityHeroGuardCast(ent, msg, call);
    if (call && call->status.slot) guard_hurt(ent, call->status.slot);
    return false;
}

/* ---- Battering Ram -------------------------------------------------------- */

#define RAM_SPEED 1 // Data column; DataA, distance a second
#define RAM_DAMAGE 2 // Data column; DataB, damage to each unit run down
#define RAM_CRITICAL 3 // Data column; DataC, whole percent of critical strike for each
#define RAM_CLEANSES 6 // Data column; DataF, whether the dash begins by shaking off what holds the caster back
#define RAM_BONUS 7 // Data column; DataG, attack damage gained for each
#define RAM_BONUS_SECONDS 8 // Data column; DataH, seconds the gain lasts
#define RAM_HALVINGS 4u // steps; how finely the last stride before a wall is cut

static float ram_way_off(vec2_t const *point, vec2_t const *from, vec2_t const *to) {
    vec2_t const way = Vector2_sub(to, from), off = Vector2_sub(point, from);
    float const length = way.x * way.x + way.y * way.y;
    float const along = length > 0.0f ? MAX(0.0f, MIN(1.0f, (off.x * way.x + off.y * way.y) / length)) : 0.0f;
    vec2_t const nearest = Vector2_mad(from, along, &way);
    return Vector2_distance(point, &nearest);
}

/* The gain grows with every unit run down, also by a second dash while it lasts. */
static void ram_gain(edict_t *caster, uint32_t code, uint32_t rank, uint32_t struck) {
    cstring_t const buff = S_SpellBuffId(code, rank);
    char const *name = buff && strlen(buff) >= 4 ? buff : "BUbr";
    uint32_t id;
    memcpy(&id, name, sizeof(id));
    float const count = (float)(struck + G_UnitStatusLevel(caster, id));
    S_HeroBuff(caster, &MAKE(heroBuff_t, .code = code, .rank = rank, .buff = name, .level = (uint32_t)count,
        .seconds = S_SpellData(code, rank, RAM_BONUS_SECONDS), .source = caster, .side = WC3_STATUS_BUFF_POSITIVE, .mods = {
            { WC3_STATUS_MOD_ATTACK_DAMAGE_FLAT, count * S_SpellData(code, rank, RAM_BONUS) },
            { RATING_CRIT_CHANCE, count * S_SpellData(code, rank, RAM_CRITICAL) } }));
}

/* Runs down every enemy within Area of the stride that this dash has not met yet. False when the caster is no more. */
static bool ram_strikes(edict_t *dash, edict_t *caster, vec2_t const *from, vec2_t const *to) {
    uint32_t const code = dash->class_id, rank = dash->resources, serial = caster->serial;
    float const area = S_SpellNumber(code, ABILITY_NUMBER_AREA, rank);
    uint32_t struck = 0;
    FILTER_EDICTS(target, target != caster && S_SpellAllowsAreaTargetLevel(code, rank, caster, target) &&
                  ram_way_off(&target->s.origin2, from, to) <= area + target->collision &&
                  !S_BounceVisited(dash, target)) {
        uint32_t const target_serial = target->serial;
        if (!S_BounceMarkVisited(dash, target)) continue; /* no room to remember it: not struck at every stride */
        struck++;
        S_SpellDamage(target, caster, S_SpellData(code, rank, RAM_DAMAGE));
        if (!caster->inuse || caster->serial != serial || M_IsDead(caster)) return false;
        float const stun = S_SpellResistantDuration(code, rank, target);
        if (stun > 0.0f && target->inuse && target->serial == target_serial && S_SpellIsAliveTarget(target) &&
            !S_UnitSpellImmune(target)) S_SpellApplyStun(target, stun);
    }
    if (struck) ram_gain(caster, code, rank, struck);
    return true;
}

/* One frame of the dash. It goes by itself: an order given meanwhile is carried out from where it ends. */
void ram_think(edict_t *dash) {
    edict_t *caster = S_SpellChannelOwner(dash);
    if (!caster || !S_SpellIsAliveTarget(caster) || unit_hasstatusstate(caster, WC3_STATUS_STATE_STUNNED) ||
        S_UnitIsCycloned(caster) || (int32_t)(G_Time() - dash->freetime) > 0) {
        S_BounceFinish(dash);
        return;
    }
    vec2_t const from = caster->s.origin2;
    vec2_t const way = Vector2_sub(&dash->s.origin2, &from);
    float const left = Vector2_len(&way), stride = dash->velocity * (float)FRAMETIME / 1000.0f;
    bool ends = left <= stride;
    vec2_t to = ends ? dash->s.origin2 : Vector2_mad(&from, stride / left, &way);
    uint8_t const flags = M_UnitStaticPathingFlags(caster);
    FOR_LOOP(i, RAM_HALVINGS) {
        if (CM_LineIsPathableForRadiusFlags(&from, &to, caster->collision, flags)) break;
        ends = true; /* a wall: up to it, no further */
        to = i + 1 < RAM_HALVINGS ? MAKE(vec2_t, (from.x + to.x) * 0.5f, (from.y + to.y) * 0.5f) : from;
    }
    if (Vector2_distance(&from, &to) > 0.001f) S_SpellCommitRelocation(caster, &to);
    if (!ram_strikes(dash, caster, &from, &to) || ends) S_BounceFinish(dash);
}

/* Name=Battering Ram
 * Ubertip="Dashes towards a target point, dealing <AUbr,DataB1> damage to enemy units hit along the way, ..." */
BZ_SIMPLE_SPELL_PROC(AbilityBatteringRam) {
    uint32_t const code = spell->code, rank = S_SpellLevel(caster, code);
    float const speed = S_SpellData(code, rank, RAM_SPEED);
    S_ChargeSpend(caster, code);
    if (S_SpellData(code, rank, RAM_CLEANSES) != 0.0f) S_DispelUnitSide(caster, WC3_STATUS_BUFF_NEGATIVE);
    edict_t *dash = speed > 0.0f ? S_SpellIdentityThinker(caster, code, NULL) : NULL;
    if (!dash) return;
    G_SpawnAbilityEffectTarget(code, WC3_EFFECT_CASTER, 0, caster, NULL, true);
    dash->svflags |= SVF_NOCLIENT;
    dash->resources = rank;
    dash->velocity = speed;
    dash->s.origin2 = st.point;
    dash->freetime = G_Time() + FRAMETIME +
                     (uint32_t)(Vector2_distance(&caster->s.origin2, &st.point) / speed * 1000.0f);
    dash->think = ram_think;
}

/* ---- Grim Conviction ------------------------------------------------------ */

#define CONVICTION_COST 1 // Data column; DataA, whole percent of the life the caster has
#define CONVICTION_STRENGTH 2 // Data column; DataB, points
#define CONVICTION_RESOLVE 3 // Data column; DataC, whole percent
#define CONVICTION_LIFE_STEAL 4 // Data column; DataD, whole percent
#define CONVICTION_VAMP 5 // Data column; DataE, whole percent
#define CONVICTION_DOUBLES 6 // Data column; DataF, whole percent of life below which the cast gives twice as much
#define CONVICTION_DAMAGE 7 // Data column; DataG, to the enemies in Area
#define CONVICTION_SPELL_CRIT 8 // Data column; DataH, whole percent
#define CONVICTION_SPELL_CRIT_DAMAGE 9 // Data column; DataI, whole percent

/* As an item's Strength (s_item_stats.c), so that the card shows it as a bonus and a level gained keeps it. */
static void conviction_strengthen(edict_t *unit, int32_t points) {
    if (!points || !G_UnitIsHero(unit)) return;
    doodadHero_t *hero = &unit->unit_state->hero;
    hero->bonus_str += points;
    hero->str = (uint32_t)MAX(0, (int32_t)hero->str + points);
    G_RecomputeHeroStats(unit);
}

static void conviction_hurt(edict_t *caster, uint32_t code, uint32_t rank) {
    float const damage = S_SpellData(code, rank, CONVICTION_DAMAGE);
    float const area = S_SpellNumber(code, ABILITY_NUMBER_AREA, rank);
    uint32_t const serial = caster->serial;
    if (damage <= 0.0f) return;
    FILTER_EDICTS(target, target != caster && S_SpellAllowsAreaTargetLevel(code, rank, caster, target) &&
                  S_SpellInArea(target, &caster->s.origin2, area)) {
        S_SpellDamage(target, caster, damage);
        if (!caster->inuse || caster->serial != serial || M_IsDead(caster)) return;
    }
}

static void conviction_execute(edict_t *caster, abilityitem_t const *spell) {
    uint32_t const code = spell->code, rank = S_SpellLevel(caster, code);
    float const life = caster->health.value;
    bool const low = life < caster->health.max_value * 0.01f * S_SpellData(code, rank, CONVICTION_DOUBLES);
    float const twice = low ? 2.0f : 1.0f, share = 0.01f * twice;
    cstring_t const buff = S_SpellBuffId(code, rank);
    G_SpawnAbilityEffectTarget(code, WC3_EFFECT_CASTER, 0, caster, NULL, true);
    G_SetHealth(caster, MAX(1.0f, life * (1.0f - 0.01f * S_SpellData(code, rank, CONVICTION_COST))));
    heroabilitystatus_t *status = S_HeroBuff(caster, &MAKE(heroBuff_t, .code = code, .rank = rank, .level = rank,
        .buff = buff && strlen(buff) >= 4 ? buff : "BUvg", .seconds = S_SpellHeroDuration(code, rank, caster),
        .source = caster, .side = WC3_STATUS_BUFF_POSITIVE, .mods = {
            { RATING_RESOLVE, share * S_SpellData(code, rank, CONVICTION_RESOLVE) },
            { RATING_LIFE_STEAL, share * S_SpellData(code, rank, CONVICTION_LIFE_STEAL) },
            { RATING_SPELL_VAMP, share * S_SpellData(code, rank, CONVICTION_VAMP) },
            { RATING_SPELL_CRIT_CHANCE, twice * S_SpellData(code, rank, CONVICTION_SPELL_CRIT) },
            { RATING_SPELL_CRIT_DAMAGE, twice * S_SpellData(code, rank, CONVICTION_SPELL_CRIT_DAMAGE) } }));
    if (status) { /* the points it gave, to take back the same number whatever the row says by then */
        status->data = (uint32_t)(twice * S_SpellData(code, rank, CONVICTION_STRENGTH));
        conviction_strengthen(caster, (int32_t)status->data);
    }
    conviction_hurt(caster, code, rank);
}

/* Name=Grim Conviction
 * Ubertip="Garek draws upon his inner strength, sacrificing <AUvg,DataA1>% of his current hit points to gain ..." */
BZ_ABILITY_PROC(CAbilityGrimConviction) {
    if (msg == A_STATUS_REMOVE && call && call->status.slot) {
        conviction_strengthen(ent, -(int32_t)call->status.slot->data);
        call->status.slot->data = 0;
        return true;
    }
    if (msg != A_EXECUTE || !call || !call->item) return CAbilitySimpleSpell(ent, msg, call);
    conviction_execute(ent, call->item);
    return true;
}
