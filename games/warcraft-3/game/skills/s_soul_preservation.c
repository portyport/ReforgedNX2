#include "s_skills.h"

/* Mal'Ganis preserves a living UnitID target. The former Resurrection handler searched for corpses,
 * so the target never received BNsl or its one-shot. In 1.29.2 the Zombie dies when the buff expires. */
BZ_ABILITY_PROC(CAbilitySoulPreservation) {
    if (msg == A_STATUS_REMOVE && call->status.reason == STATUS_REMOVE_EXPIRE && !M_IsDead(ent)) {
        G_SetHealth(ent, 0);
        if (ent->die) ent->die(ent, NULL);
        return true;
    }
    if (msg == A_VALIDATE || msg == A_EXECUTE) {
        edict_t *target = call->target ? call->target->entity : NULL;
        uint32_t code = call->item->code, rank = S_SpellLevel(ent, code);
        cstring_t buff = S_SpellBuffId(code, rank);
        if (!S_SpellIsAliveTarget(target) || target->class_id != S_SpellUnitId(code, rank) || !buff) return false;
        if (msg == A_VALIDATE) {
            status_application_t app = { .buff = buff, .level = rank };
            wc3_status_apply_check_t check = unit_status_checkapplication(target, &app);
            return check == WC3_STATUS_APPLY_FREE_SLOT || check == WC3_STATUS_APPLY_REUSE;
        }
        float duration = S_SpellDuration(code, rank, false);
        heroabilitystatus_t *slot = S_SpellApplyTimedTargetStatus(target, code, rank, buff, duration);
        if (!slot) return false;
        G_PlayAbilityEffectSound(slot->code, &target->s.origin2);
        return true;
    }
    return CAbilitySimpleSpell(ent, msg, call);
}
