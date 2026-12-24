#include "s_skills.h"

/* Channel used to skip its art entirely. Retail restarts the one-shots at DataD intervals
 * without repeating the spell effect event. Reuse the caster's generation-checked target. */
static void channel_art(edict_t *caster, uint32_t code) {
    channel_t const *cast = G_GetChannel(caster);
    edict_t *target = cast->target;
    G_SpawnAbilityEffectTarget(code, WC3_EFFECT_CASTER, 0, caster, NULL, true);
    if (cast->has_point)
        G_SpawnAbilityEffectAtPoint(code, WC3_EFFECT_EFFECT, 0, &cast->point, true);
    else if (target && target->inuse && target->spawn_time == cast->target_spawn_time)
        G_SpawnAbilityEffectTarget(code, WC3_EFFECT_TARGET, 0, target, NULL, true);
}

/* Derive elapsed time from the saved follow-through deadline. A fractional interval (stock 0.98 s)
 * lands on the first tick across each boundary without accumulating a rounding error. */
void S_ChannelThink(edict_t *ent) {
    if (!S_SpellChannelActive(ent)) {
        S_SpellEndChannel(ent);
        return;
    }
    uint32_t const code = ent->class_id, level = S_SpellLevel(ent->owner, code);
    uint32_t const interval = (uint32_t)(MAX(0.0f, S_SpellData(code, level, 4)) * 1000.0f);
    uint32_t const duration = (uint32_t)(MAX(0.0f, S_SpellData(code, level, 1)) * 1000.0f);
    uint32_t const elapsed = G_Time() + duration - ent->spawn_time;
    /* A burst due exactly at ENDCAST still plays. A cut channel never gets that last burst. */
    if (interval && elapsed >= FRAMETIME && MIN(elapsed, duration) / interval > (elapsed - FRAMETIME) / interval)
        channel_art(ent->owner, code);
    if (G_Time() >= ent->spawn_time) S_SpellEndChannel(ent);
}

/* Name=Channel
 * The generic base maps build custom spells on: DataB is the target type
 * (S_SpellTargetTypeForCode), DataA the follow-through time the caster keeps
 * channeling, DataC bit 1 makes the button visible, DataF the Base Order ID
 * the spell answers. The effect itself comes from the map's SPELL_* triggers,
 * which the shared cast pipeline fires. */
static void channel_execute(edict_t *caster, abilityitem_t const *spell) {
    uint32_t const level = S_SpellLevel(caster, spell->code);
    float const follow_through = S_SpellData(spell->code, level, 1);
    edict_t *thinker;

    /* Zero follow-through still ends the channel on the next think. */
    thinker = S_SpellChannelThinker(caster, spell->code);
    if (!thinker) return;
    thinker->spawn_time = G_Time() + (uint32_t)(MAX(0.0f, follow_through) * 1000.0f);
    thinker->think = S_ChannelThink;
    channel_art(caster, spell->code);
}

/* Channel answers the order its Base Order ID names at the caster's level of it ("berserk" for a map's custom spell,
 * ANcl's own "channel"), compared by order id (S_UnitAbilityForOrder), so a name outside the order table answers
 * nothing. The order table knows no such order: a custom Channel was refused every order string before. */
static cstring_t channel_order(edict_t *caster, uint32_t code) {
    cstring_t const base = G_AbilityLevel(code, S_SpellLevel(caster, code))->data[5].text; /* DataF */
    return base && *base ? base : NULL;
}

BZ_ABILITY_PROC(CAbilityChannel) {
    abilityitem_t const *spell = call ? call->item : NULL;
    switch (msg) {
    case A_EXECUTE: channel_execute(ent, spell); return true;
    case A_BASE_ORDER: return spell ? (intptr_t)channel_order(ent, spell->code) : 0;
    default: return CAbilitySimpleSpell(ent, msg, call);
    }
}
