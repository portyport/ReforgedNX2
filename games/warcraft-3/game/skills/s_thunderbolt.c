#include "s_skills.h"
#include "s_hit_clock.h"

#define ID_FIRE_BOLT MAKEFOURCC('A', 'N', 'f', 'b')

static float thunderbolt_missile_speed;
static float firebolt_missile_speed;

static float ConfigNumber(cstring_t classname, cstring_t field) { cstring_t value = FindConfigValue(classname, field); return value ? atof(value) : 0; }

static void thunderbolt_projectile_hit(edict_t *missile);

static umove_t thunderbolt_projectile_move = { "stand", NULL, thunderbolt_projectile_hit, CAbilityThunderBolt };
static umove_t firebolt_projectile_move = { "stand", NULL, thunderbolt_projectile_hit, CAbilityFireBolt };
static umove_t stormbolt_campaign_projectile_move = { "stand", NULL, thunderbolt_projectile_hit, CAbilityStormBoltCampaign };

bool S_IsTimedBolt(edict_t const *ent) {
    return ent->movetype == MOVETYPE_FLYMISSILE && ent->currentmove == &thunderbolt_projectile_move;
}

static float bolt_missile_speed(uint32_t code) {
    char classname[5] = { 0 };
    float speed;
    S_SpellCodeString(code, classname);
    speed = ConfigNumber(classname, "Missilespeed");
    if (speed <= 0.0f) speed = code == ID_FIRE_BOLT ? firebolt_missile_speed : thunderbolt_missile_speed;
    return speed > 0.0f ? speed : 1000.0f;
}

static void thunderbolt_projectile_hit(edict_t *missile) {
    edict_t *target = S_SpellProjectileTarget(missile);
    edict_t *caster = S_SpellProjectileOwner(missile);
    float const damage = S_SpellData(missile->class_id, missile->resources, 1);

    if (caster && S_SpellIsAliveTarget(target) &&
        !S_TryBlockSpellShield(caster, missile->class_id, target)) {
        if (missile->wait > 0) {
            /* Retail exposes BPSE at the damaging hit, after the initial zero: every bolt with a stun, where only the
             * stock Storm Bolt did here (#3103, a Warlock's Fire Bolt in buff-events.j). */
            if (!S_UnitSpellImmune(target) && !S_UnitInvulnerable(target) && S_SpellTouch(target, caster)) {
                S_DisableSource(S_SpellApplyStun(target, missile->wait), caster, missile->class_id);
                S_SpellDamage(target, caster, damage);
            }
        } else if (S_SpellTouch(target, caster)) {
            S_SpellDamage(target, caster, damage);
        }
    }
    if (target) {
        missile->s.origin = target->s.origin;
        missile->s.origin2 = target->s.origin2;
        missile->s.origin.z += G_UnitImpactZ(target->class_id);
    }
    if (!G_StartProjectileDeathPresentation(missile)) G_FreeEdict(missile);
}

static void thunderbolt_execute(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    edict_t *target = st.entity;
    uint32_t code = spell->code;
    uint32_t level = S_SpellLevel(caster, code);
    float speed = bolt_missile_speed(code);
    float duration = S_SpellResistantDuration(code, level, target);
    umove_t *move = code == ID_FIRE_BOLT ? &firebolt_projectile_move : &thunderbolt_projectile_move;
    edict_t *missile;

    missile = S_SpawnUnitTargetSpellMissile(caster, code, target, speed, move);
    if (!missile) return;
    missile->resources = level; /* the hit reads DataA; edict_t.damage cut its fraction off (#3182) */
    missile->wait = duration;
}

void S_StormBoltCampaignLaunch(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    edict_t *target = st.entity;
    uint32_t level;
    edict_t *missile;
    float duration, speed;
    char classname[5] = { 0 };

    if (!caster || !spell || !target || !S_SpellIsAliveTarget(target)) return;
    level = S_SpellLevel(caster, spell->code);
    duration = S_SpellResistantDuration(spell->code, level, target);
    S_SpellCodeString(spell->code, classname);
    speed = ConfigNumber(classname, "Missilespeed");
    if (speed <= 0.0f) speed = 1000.0f; // units per second; standard bolt fallback when the ability has no authored speed
    missile = S_SpawnUnitTargetSpellMissile(caster, spell->code, target, speed,
                                            &stormbolt_campaign_projectile_move);
    if (!missile) return;
    missile->resources = level;
    missile->wait = duration;
}

/* A Rock Golem can answer a hit with Hurl Boulder. The automatic Attack following that hit
 * would cancel the very throw it triggered (#1125). Only the pending bolt gets this query. */
#define BZ_BOLT_PROC(NAME, SPEED) \
    BZ_ABILITY_PROC(C##NAME) { \
        switch (msg) { \
        case A_NO_RETALIATE: \
            return ent->s.player == PLAYER_NEUTRAL_AGGRESSIVE && ent->class_id == MAKEFOURCC('n','g','s','t') && \
                call->item->code == MAKEFOURCC('A','C','t','b'); \
        case A_INIT: if (call && S_AbilityClass(call)) SPEED = ConfigNumber(S_AbilityClass(call), "Missilespeed"); return true; \
        case A_EXECUTE: \
            if (!call || !call->item || !call->target) return false; \
            thunderbolt_execute(ent, *call->target, call->item); return true; \
        default: return CAbilitySimpleSpell(ent, msg, call); \
        } \
    }

BZ_BOLT_PROC(AbilityThunderBolt, thunderbolt_missile_speed)
BZ_BOLT_PROC(AbilityFireBolt, firebolt_missile_speed)
