/*
 * s_heal_buff.c - the buff that Heal (Bhea) and Healing Spray (BNhs) leave on a unit (#3180).
 *
 * Their rows give it no time (Dur 0). In 1.29.2 (tools/parity/probes/heal-once.j, spray-buff.j) Heal's stays two seconds
 * after a heal and a further one starts it anew; the creeps' Heal (Anhe) leaves none, though its row names Bhea. Healing
 * Spray's stays from the first wave to the last. A script counts either as a positive buff of neither kind that no
 * automatic dispel reaches. Neither spell left one here, so a map's trigger that looks for it found nothing.
 */
#include "s_heal_buff.h"

static uint32_t heal_buff_code(healBuff_t const *heal) {
    cstring_t const buff = S_SpellBuffId(heal->code, heal->rank);
    return buff && strlen(buff) >= 4 ? FS_SLKKey(buff) : 0;
}

void S_LeaveHealBuff(edict_t *target, healBuff_t const *heal) {
    if (!heal_buff_code(heal) || !target->unit_state || !S_SpellIsAliveTarget(target)) return;
    unit_applystatus(target, &MAKE(status_application_t, .buff = S_SpellBuffId(heal->code, heal->rank), .level = 1,
        .duration = heal->secs, .source_ability = heal->code, .source = heal->caster, .rank = heal->rank,
        .buff_flags = WC3_STATUS_BUFF_POSITIVE | WC3_STATUS_BUFF_UNDISPELLABLE));
}

/* `heal`'s buff leaves `target`, if `heal`'s caster laid it. */
void S_TakeHealBuff(edict_t *target, healBuff_t const *heal) {
    heroabilitystatus_t *status = target->unit_state ? unit_findstatus(target, heal_buff_code(heal)) : NULL;
    if (status && status->source == heal->caster) unit_removestatus(target, status, STATUS_REMOVE_SCRIPT);
}
