/*
 * s_anya.c — the hero spells of Anya: Withering Fire (AUwf), Deathseeker Arrows (AUdb, which Mordo's Club shares) and
 * Soul Lantern (AUla), and the mark her banshees leave (Amda). Banshee's Wail (AUwc) is a Locust Swarm of banshees and
 * runs in s_locust_swarm.c.
 *
 * As for Garek's spells (s_garek.c), the talents' versions differ in which columns have a number. What the data does
 * not say is in docs/games/warcraft-3/forsaken-heroes.md.
 */
#include "s_forsaken.h"
#include "s_item_ratings.h"
#include "s_skills.h"

/* ---- Deathseeker Arrows --------------------------------------------------- */

#define SEEKER_DAMAGE 1 // Data column; DataA, what the last attack of a row adds
#define SEEKER_ATTACKS 3 // Data column; DataC, attacks in a row
#define SEEKER_RATE 4 // Data column; DataD, fraction of attack rate for each attack
#define SEEKER_RATE_STACKS 5 // Data column; DataE, the most attacks that count for it

/* DataA as spell damage that no spell deals, as Bash's bonus is: a spell-immune unit takes none, and the ratings for
 * abilities do not count. AUd3's Area takes in the enemies around the target. */
static void seeker_burst(edict_t *unit, edict_t *target, uint32_t code, uint32_t level) {
    float const damage = S_SpellData(code, level, SEEKER_DAMAGE), area = S_SpellNumber(code, ABILITY_NUMBER_AREA, level);
    vec2_t const at = target->s.origin2;
    uint32_t const serial = unit->serial;
    if (target->inuse && !M_IsDead(target)) S_SpellReturnDamage(target, unit, damage);
    if (area <= 0.0f) return;
    FILTER_EDICTS(other, other != target && unit->inuse && unit->serial == serial &&
                  S_SpellAllowsAreaTargetLevel(code, level, unit, other) && S_SpellInArea(other, &at, area))
        S_SpellReturnDamage(other, unit, damage);
}

/* One attack more on `target` in the row, or one arrow. The count is the level of a buff on it, one from each unit. */
static void seeker_stack(edict_t *unit, edict_t *target, uint32_t code, uint32_t level) {
    uint32_t const attacks = (uint32_t)MAX(1.0f, S_SpellData(code, level, SEEKER_ATTACKS));
    cstring_t const list = S_SpellBuffId(code, level), buff = list && strlen(list) >= 4 ? list : "BUdb";
    uint32_t id;
    memcpy(&id, buff, sizeof(id));
    heroabilitystatus_t *row = unit_findstatussource(target, id, unit);
    uint32_t const count = (row ? row->level : 0) + 1;
    if (count >= attacks) {
        if (row) unit_removestatus(target, row, STATUS_REMOVE_SCRIPT);
        seeker_burst(unit, target, code, level);
    } else if (!M_IsDead(target)) {
        S_HeroBuff(target, &MAKE(heroBuff_t, .code = code, .rank = level, .buff = buff, .level = count,
            .seconds = S_SpellHeroDuration(code, level, target), .source = unit, .side = WC3_STATUS_BUFF_NEGATIVE,
            .per_source = true));
    }
}

/* AUd2: the attack rate grows with each attack and starts over on another target. The buff names the target as its
 * source, which is how it knows. */
static void seeker_rate(edict_t *unit, edict_t *target, uint32_t code, uint32_t level) {
    float const rate = S_SpellData(code, level, SEEKER_RATE);
    if (rate <= 0.0f) return;
    heroabilitystatus_t const *old = unit_findstatus(unit, MAKEFOURCC('B','U','d','a'));
    bool const same = old && old->source == target && old->source_spawn_time == target->spawn_time &&
                      (!old->timestamp || old->timestamp > G_Time());
    uint32_t const count = MIN((same ? old->level : 0) + 1, (uint32_t)MAX(1.0f, S_SpellData(code, level, SEEKER_RATE_STACKS)));
    S_HeroBuff(unit, &MAKE(heroBuff_t, .code = code, .rank = level, .buff = "BUda", .level = count,
        .seconds = S_SpellHeroDuration(code, level, unit), .source = target, .side = WC3_STATUS_BUFF_POSITIVE,
        .mods = { { WC3_STATUS_MOD_ATTACK_SPEED_PERCENT, rate * (float)count } }));
}

void S_DeathseekerAttack(heroHit_t const *hit) {
    uint32_t const code = hit->entry->code, serial = hit->unit->serial;
    seeker_rate(hit->unit, hit->other, code, hit->level);
    if (hit->unit->inuse && hit->unit->serial == serial) seeker_stack(hit->unit, hit->other, code, hit->level);
}

/* An arrow of Withering Fire counts for the Hero's own Deathseeker Arrows, not for a club it carries. */
static void seeker_arrow(edict_t *unit, edict_t *target) {
    abilityAliasRef_t const own = S_ResolveAbilityAlias(unit, MAKEFOURCC('A','U','d','b'));
    if (own.level) seeker_stack(unit, target, own.alias, own.level);
}

/* ---- Withering Fire ------------------------------------------------------- */

#define FIRE_DAMAGE 3 // Data column; DataC, damage to each enemy in Area
#define FIRE_ARMOR 4 // Data column; DataD, points of armor they lose for Dur
#define FIRE_SPEED 1000.0f // distance a second; an archer without a missile of her own to take the speed from

static void fire_lands(edict_t *caster, uint32_t code, uint32_t rank, vec2_t const *at) {
    float const area = S_SpellNumber(code, ABILITY_NUMBER_AREA, rank), armor = S_SpellData(code, rank, FIRE_ARMOR);
    cstring_t const list = S_SpellBuffId(code, rank);
    uint32_t const serial = caster->serial;
    FILTER_EDICTS(target, S_SpellAllowsAreaTargetLevel(code, rank, caster, target) && S_SpellInArea(target, at, area)) {
        uint32_t const target_serial = target->serial;
        S_SpellDamage(target, caster, S_SpellData(code, rank, FIRE_DAMAGE));
        if (!caster->inuse || caster->serial != serial) return;
        if (!target->inuse || target->serial != target_serial || M_IsDead(target)) continue;
        float const seconds = S_SpellResistantDuration(code, rank, target);
        if (armor > 0.0f && seconds > 0.0f)
            S_HeroBuff(target, &MAKE(heroBuff_t, .code = code, .rank = rank, .level = rank,
                .buff = list && strlen(list) >= 4 ? list : "BUwf", .seconds = seconds, .source = caster,
                .side = WC3_STATUS_BUFF_NEGATIVE, .mods = { { WC3_STATUS_MOD_ARMOR_FLAT, -armor } }));
        seeker_arrow(caster, target);
        if (!caster->inuse || caster->serial != serial) return;
    }
}

static void fire_arrives(edict_t *arrow) {
    edict_t *caster = S_SpellProjectileOwner(arrow);
    vec2_t const at = G_GetChannel(arrow)->origin;
    uint32_t const code = arrow->class_id, rank = arrow->resources;
    G_FreeEdict(arrow);
    if (caster) fire_lands(caster, code, rank, &at);
}

static umove_t withering_fire_move = { "stand", NULL, fire_arrives };

/* The arrow flies to the point, not to a unit: who has left it by then is not hit. */
static bool fire_shoots(edict_t *caster, uint32_t code, uint32_t rank, vec2_t const *at) {
    unitAttack_t const *bow = &caster->unit_state->attack1;
    cstring_t const art = G_AbilityEffectArt(code, WC3_EFFECT_MISSILE, 0), speed = S_SpellString(code, "Missilespeed", 0);
    vec2_t const way = Vector2_sub(at, &caster->s.origin2);
    mat4_t matrix;
    edict_t *arrow = G_Spawn();
    if (!arrow) return false;
    M_GetEntityMatrix(&caster->s, &matrix);
    arrow->class_id = code;
    arrow->resources = rank;
    arrow->owner = caster;
    arrow->s.player = caster->s.player;
    arrow->s.origin = Matrix4_multiply_vector3(&matrix, &bow->origin);
    arrow->s.origin2 = MAKE(vec2_t, arrow->s.origin.x, arrow->s.origin.y);
    arrow->facing = Vector2_len(&way) > 0.001f ? atan2f(way.y, way.x) : caster->facing;
    arrow->s.model = art ? G_RegisterModel(art) : 0;
    arrow->s.scale = G_UnitProjectileScale(caster);
    G_InheritUnitTeamColor(arrow, caster);
    channel_t *flight = G_AddChannel(arrow);
    flight->owner_spawn_time = caster->spawn_time;
    flight->origin = *at;
    float const own = speed ? (float)atof(speed) : bow->projectile.speed;
    arrow->velocity = (own > 0.0f ? own : FIRE_SPEED) / 1000.0f;
    arrow->movetype = MOVETYPE_FLYMISSILE;
    arrow->aiflags |= AI_PROJECTILE_FIXED_TARGET;
    arrow->currentmove = &withering_fire_move;
    G_StartProjectilePresentation(arrow);
    return true;
}

/* Name=Withering Fire
 * Ubertip="Fires a magical arrow at a target area, dealing <AUwf,DataC1> damage. Applies a stack of Deathseeker ..." */
BZ_SIMPLE_SPELL_PROC(AbilityWitheringFire) {
    uint32_t const rank = S_SpellLevel(caster, spell->code);
    S_ChargeSpend(caster, spell->code);
    if (!fire_shoots(caster, spell->code, rank, &st.point)) fire_lands(caster, spell->code, rank, &st.point);
}

/* ---- Soul Lantern --------------------------------------------------------- */

#define LANTERN_MANA 1 // Data column; DataA, mana a second with a friend
#define LANTERN_HEAL 2 // Data column; DataB, hit points a second
#define LANTERN_RESIST 3 // Data column; DataC, whole percent of magic resistance
#define LANTERN_AMP 4 // Data column; DataD, whole percent of ability amplification
#define LANTERN_CRIT 5 // Data column; DataE, whole percent of spell critical chance
#define LANTERN_SPEED 6 // Data column; DataF, whole percent of movement speed
#define LANTERN_ENEMY_MANA 7 // Data column; DataG, mana a second with an enemy
#define LANTERN_ENEMY_DAMAGE 8 // Data column; DataH, damage a second
#define LANTERN_TICK_MS 1000u // ms; the columns are "per second"

static edict_t *lantern_of(edict_t *caster, uint32_t code) {
    uint32_t const base = S_EngineeringOwnedBase(caster, code), slot = base ? base : code;
    FILTER_EDICTS(tether, tether->think == lantern_think && S_SpellChannelOwner(tether) == caster) {
        uint32_t const own = S_EngineeringOwnedBase(caster, tether->class_id);
        if (tether->class_id == code || own == slot) return tether;
    }
    return NULL;
}

/* The buff on the other end, which has the lantern's art and what it gives. */
static cstring_t lantern_buff(bool enemy) { return enemy ? "BUle" : "BUla"; }

static void lantern_ends(edict_t *tether) {
    edict_t *caster = tether->owner, *target = S_SpellChannelTarget(tether);
    FOR_LOOP(i, target ? 2 : 0) {
        heroabilitystatus_t *buff = unit_findstatussource(target, FS_SLKKey(lantern_buff(i != 0)), caster);
        if (buff) unit_removestatus(target, buff, STATUS_REMOVE_SCRIPT);
    }
    if (S_SpellChannelOwner(tether)) G_InvalidateUnitCommands(caster);
    S_SpellEndBeam(tether);
    G_FreeEdict(tether);
}

bool S_SoulLanternEnd(edict_t *caster, uint32_t code) {
    edict_t *tether = lantern_of(caster, code);
    if (!tether) return false;
    lantern_ends(tether);
    return true;
}

/* It holds until the caster puts it out or has no mana for the next second, an end dies, they are further apart than
 * Area, or the other one changes sides. */
static bool lantern_holds(edict_t *tether, edict_t *caster, edict_t *target) {
    if (!caster || !target || !S_SpellIsAliveTarget(caster) || !S_SpellIsAliveTarget(target)) return false;
    if (!G_UnitAbilityLevel(caster, tether->class_id)) return false;
    if (S_SpellIsEnemy(caster, target) != (tether->damage != 0)) return false;
    return tether->collision <= 0.0f || Vector2_distance(&caster->s.origin2, &target->s.origin2) <= tether->collision;
}

void lantern_think(edict_t *tether) {
    edict_t *caster = S_SpellChannelOwner(tether), *target = S_SpellChannelTarget(tether);
    uint32_t const code = tether->class_id, rank = tether->resources;
    bool const enemy = tether->damage != 0;
    if (!lantern_holds(tether, caster, target)) {
        lantern_ends(tether);
        return;
    }
    tether->s.origin = caster->s.origin; /* where its sound is */
    if ((int32_t)(G_Time() - tether->freetime) < 0) return;
    float const mana = S_SpellData(code, rank, enemy ? LANTERN_ENEMY_MANA : LANTERN_MANA);
    if (caster->mana.value < mana) {
        lantern_ends(tether);
        return;
    }
    tether->freetime += LANTERN_TICK_MS;
    caster->mana.value -= mana;
    if (!enemy) S_SpellHeal(target, S_SpellData(code, rank, LANTERN_HEAL));
    else S_SpellTickDamage(target, caster, S_SpellData(code, rank, LANTERN_ENEMY_DAMAGE), TICK_ANSWERED);
}

static void lantern_light(edict_t *caster, edict_t *target, uint32_t code) {
    uint32_t const rank = S_SpellLevel(caster, code);
    bool const enemy = S_SpellIsEnemy(caster, target);
    S_SoulLanternEnd(caster, code); /* one lantern, one tether */
    if (!enemy) S_DispelUnitSide(target, WC3_STATUS_BUFF_NEGATIVE);
    edict_t *tether = S_SpellIdentityThinker(caster, code, target);
    if (!tether) return;
    tether->resources = rank;
    tether->damage = enemy;
    tether->collision = S_SpellNumber(code, ABILITY_NUMBER_AREA, rank);
    tether->freetime = G_Time() + LANTERN_TICK_MS;
    tether->think = lantern_think;
    tether->s.origin = caster->s.origin;
    tether->s.sound = (uint16_t)G_AbilityEffectSoundIndex(code, true);
    if (target != caster) {
        gLightning_t const *beam = G_SpawnAbilityLightning(&(abilityLightningParams_t){
            .ability_id = code, .source = caster, .target = target, .duration_ms = 0 /* the tether ends it */ });
        if (beam) tether->variation = beam->state.handle;
    }
    heroBuff_t buff = { .code = code, .rank = rank, .level = rank, .buff = lantern_buff(enemy), .source = caster,
                        .side = enemy ? WC3_STATUS_BUFF_NEGATIVE : WC3_STATUS_BUFF_POSITIVE, .per_source = true };
    if (!enemy) {
        buff.mods[0].type = RATING_SPELL_RESIST, buff.mods[0].value = 0.01f * S_SpellData(code, rank, LANTERN_RESIST);
        buff.mods[1].type = RATING_SPELL_AMP, buff.mods[1].value = 0.01f * S_SpellData(code, rank, LANTERN_AMP);
        buff.mods[2].type = RATING_SPELL_CRIT_CHANCE, buff.mods[2].value = S_SpellData(code, rank, LANTERN_CRIT);
        buff.mods[3].type = WC3_STATUS_MOD_MOVE_SPEED_PERCENT;
        buff.mods[3].value = 0.01f * S_SpellData(code, rank, LANTERN_SPEED);
    }
    S_HeroBuff(target, &buff);
    G_InvalidateUnitCommands(caster);
}

/* Name=Soul Lantern
 * Ubertip="Create a tether between Anya and a friendly unit. Dispels negative debuffs on the target. ..." */
BZ_ABILITY_PROC(CAbilitySoulLantern) {
    if (msg == A_TOGGLE_ON) return ent && call && call->item && lantern_of(ent, call->item->code);
    if (msg != A_EXECUTE || !call || !call->item || !call->target || !call->target->entity)
        return CAbilitySimpleSpell(ent, msg, call);
    lantern_light(ent, call->target->entity, call->item->code);
    return true;
}

/* ---- the banshees --------------------------------------------------------- */

/* Amda's row names no buff; Bmda is the one made for it. */
void S_MagicMarkAttack(heroHit_t const *hit) {
    if (M_IsDead(hit->other)) return;
    S_HeroBuff(hit->other, &MAKE(heroBuff_t, .code = hit->entry->code, .rank = hit->level, .level = hit->level,
        .buff = "Bmda", .seconds = S_SpellHeroDuration(hit->entry->code, hit->level, hit->other), .source = hit->unit,
        .side = WC3_STATUS_BUFF_NEGATIVE, .mods = { { RATING_SPELL_RESIST, -hit->entry->mod.value } }));
}
