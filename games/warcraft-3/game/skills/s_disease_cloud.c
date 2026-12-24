#include "s_disease_cloud.h"
#include "s_timed_aura.h"

#define ID_DISEASE_CLOUD MAKEFOURCC('A','a','p','l')
#define DISEASE_TICK_MS 1000 // milliseconds; DataB is damage per second; infection pulse interval

/* The edict number of each unit's cloud model, so a carrier does not search the edicts for it every frame. A number and
 * no pointer: the next game of the process has other edicts. Not saved: cloud_sync_art finds a loaded game's model. */
static uint32_t cloud_fx[MAX_ENTITIES];

/* Whether the ability itself works for its unit: allowed to the player and researched where the row asks for it
 * (checkDep and the profile's Requires). Fix (#3024): only Aap1's literal Rupc was asked, so a Plague Ward (Aap2)
 * infected without the research and a map's copy of either ignored its own. */
static bool cloud_owned(edict_t const *unit, uint32_t alias) {
    return G_IsUnitAbilityAvailable(unit, alias) && G_UnitAbilityResearchAvailable(unit, alias);
}

/* Fix (#3024): a paused, banished or sleeping carrier went on infecting. 1.29.2 stops its cloud, and Devotion Aura's
 * source goes on in the same states (tools/parity/probes/disease-cloud-carrier.j), so this is the cloud's own rule.
 * Stun and Sleep, the spell, leave the cloud alone. */
static bool cloud_stopped(edict_t const *unit) {
    return M_IsDead(unit) || G_UnitHasFlag(unit, UNIT_FLAG_PAUSED) || G_GetConstruction(unit) ||
           unit_hasstatusstate(unit, WC3_STATUS_STATE_ETHEREAL) || S_UnitPolymorphed(unit) ||
           S_UnitIsCycloned(unit) || G_UnitIsSleeping(unit);
}

/* Out of the world or hidden by ShowUnit, not merely invisible: an invisible carrier keeps the model its owner sees. */
static bool cloud_hidden(edict_t const *unit) {
    return (unit->svflags & (SVF_STATIC_SCENERY | SVF_OWNER_ONLY | SVF_NOCLIENT)) || !G_UnitIsWorldActive(unit) ||
           G_UnitHasFlag(unit, UNIT_FLAG_SCRIPT_HIDDEN | UNIT_FLAG_TRAINING) || S_GoldMineWorkerIsInside(unit) ||
           S_CargoTransportForUnit(unit);
}

static bool cloud_is_effect(edict_t const *fx, edict_t const *unit) {
    return fx->inuse && fx->owner == unit && fx->goalentity == unit && fx->damage == unit->spawn_time &&
           fx->summon_ability && G_AbilityCode(fx->summon_ability) == ID_DISEASE_CLOUD;
}

/* Fix (#3024): the carrier's model is the ability's Targetart, whichever ability of the family it is. Only Aap1's was
 * made, so a Murloc Plaguebearer and a Plague Treant (Aap3) stood without their green cloud. An illusion wears it too.
 * It goes at once: 1.29.2 shows no trace of it half a second after the death or the pause. */
static void cloud_sync_art(edict_t *unit, uint32_t alias) {
    uint32_t *slot = cloud_fx + unit->s.number;
    edict_t *fx = cloud_is_effect(g_edicts + *slot, unit) ? g_edicts + *slot : NULL;
    if (alias && (!cloud_owned(unit, alias) || cloud_stopped(unit) || cloud_hidden(unit))) alias = 0;
    if (fx && fx->summon_ability == alias) return;
    if (fx) G_FreeEdict(fx);
    *slot = 0;
    if (!alias || !G_AbilityEffectArt(alias, WC3_EFFECT_TARGET, 0)) return;
    FILTER_EDICTS(old, (old->unit_flags & UNIT_FLAG_SPECIAL_EFFECT) && cloud_is_effect(old, unit)) {
        *slot = old->s.number;
        return;
    }
    if (!(fx = G_SpawnAbilityEffectTarget(alias, WC3_EFFECT_TARGET, 0, unit, NULL, false))) return;
    fx->owner = unit;
    fx->summon_ability = alias;
    *slot = fx->s.number;
}

/* The Plague Ward (UnitID) of a Meat Wagon's shot, for the ability's Dur and beside a unit in its way, or of a
 * carrier's death, for DataC and on its very spot; a DataC below zero, as in the ward's own Aap2, means none. Its
 * timed life is the buff Bplg, not BTLF, for every ability. */
edict_t *S_PlagueWardAt(edict_t *source, abilityAliasRef_t ability, vec2_t const *at) {
    uint32_t const id = S_SpellUnitId(ability.alias, ability.level);
    bool const died = G_AbilityCode(ability.alias) == ID_DISEASE_CLOUD;
    float const seconds = died ? S_SpellData(ability.alias, ability.level, 3) :
                                 S_SpellDuration(ability.alias, ability.level, false);
    if (!id || seconds <= 0.0f) return NULL;
    edict_t *ward = died ? S_SummonAbilityOnSpot(source, ability.alias, id, at) :
                           S_SummonAbilityQuietAt(source, ability.alias, id, at, 0.0f);
    if (!ward) return NULL;
    /* Without its ability: CAbilityDiseaseCloud would take the status for an infection and end it for want of a source. */
    heroabilitystatus_t *life = S_SpellApplyTimedStatus(ward, "Bplg", ability.level, seconds);
    if (life) life->buff_flags |= WC3_STATUS_BUFF_TIMED_LIFE;
    return ward;
}

/* Fix (#3024): the carrier's UnitID and DataC were not read, so no death left the ward that goes on infecting for ten
 * seconds. A paused, banished, hexed, sleeping or exploding carrier leaves one, an illusion or a hidden one does not. */
static void cloud_carrier_died(edict_t *unit, uint32_t alias) {
    abilityAliasRef_t const ability = S_ResolveAbilityAlias(unit, ID_DISEASE_CLOUD);
    cloud_sync_art(unit, 0);
    if (!ability.alias || ability.alias != alias || !cloud_owned(unit, alias) || cloud_hidden(unit) ||
        G_GetConstruction(unit) || (unit->aiflags & AI_ILLUSION)) return;
    G_PublishSummonEvents(unit, S_PlagueWardAt(unit, ability, &unit->s.origin2));
}

/* The map edict list is much larger than an individual cloud. Reject distant
 * entries before spell targeting (immunity/status/ability lookups). Keep the
 * existing exact sqrtf distance as the final range test: a square-only test
 * would incorrectly infect units near its corners. This index-free check
 * also follows moving sources/targets on every pulse. */
static bool disease_cloud_in_range(vec2_t const *center, vec2_t const *point, float radius) {
    float const dx = point->x - center->x;
    float const dy = point->y - center->y;
    if (!(dx >= -radius && dx <= radius && dy >= -radius && dy <= radius)) return false;
    return Vector2_distance(center, point) <= radius;
}

#ifdef BZ_TESTS
static uint32_t disease_cloud_target_validations;
void S_TestResetDiseaseCloudTargetValidations(void) { disease_cloud_target_validations = 0; }
uint32_t S_TestDiseaseCloudTargetValidations(void) { return disease_cloud_target_validations; }
#endif

static bool disease_cloud_allows_target(uint32_t ability, edict_t *source, edict_t *target) {
#ifdef BZ_TESTS
    disease_cloud_target_validations++;
#endif
    return S_SpellAllowsTarget(ability, source, target);
}

/* A recipient carries the infection after leaving the aura; rank and pulse deadline survive save/load. */
static void disease_tick(edict_t *target, heroabilitystatus_t *slot) {
    edict_t *source = S_SpellStatusSource(slot);
    if (!source) {
        unit_expirestatus(target, slot);
        return;
    }
    while (unit_status_take_due_tick(slot, DISEASE_TICK_MS, G_Time())) {
        uint32_t code = slot->data, rank = slot->rank;
        /* T_Damage updates statuses too: advance before damage to prevent recursive ticks. */
        /* Deadline already advanced by the shared scheduler helper. */
        S_SpellTickDamage(target, source, S_SpellData(code, rank, 2), TICK_PLAIN);
        if (M_IsDead(target)) break;
    }
}

/* DataA is lifetime, DataB is DPS. Re-entry refreshes duration without adding an extra damage pulse. Fix (#3024): a
 * row with neither (Aap4) did nothing here; 1.29.2 infects with it too, without damage and for good. */
BZ_ABILITY_PROC(CAbilityDiseaseCloud) {
    abilityAliasRef_t ability;
    abilityLevel_t const *row;
    cstring_t buff;
    if (msg == A_DEATH) { cloud_carrier_died(ent, call && call->item ? call->item->code : 0); return true; }
    if (msg == A_STATUS_TICK && call && call->status.slot) { disease_tick(ent, call->status.slot); return true; }
    if (msg == A_STATUS_DEATH && call && call->status.slot) { unit_expirestatus(ent, call->status.slot); return true; }
    if (msg != A_UPDATE || !ent) return CAbilityPassive(ent, msg, call);
    ability = S_ResolveAbilityAlias(ent, ID_DISEASE_CLOUD);
    if (ability.alias || cloud_fx[ent->s.number]) cloud_sync_art(ent, ability.alias);
    if (!ability.alias || cloud_stopped(ent) || !cloud_owned(ent, ability.alias) || !S_AuraSourceActive(ent))
        return true;
    row = G_AbilityLevel(ability.alias, ability.level);
    if (row->area <= 0.0f) return true;
    /* ROC omits BuffID; the authored TFT infection token is Bapl (Bplg is cloud art). */
    buff = row->buffID && strlen(row->buffID) >= 4 ? row->buffID : "Bapl";
    FILTER_EDICTS(target, target != ent && S_SpellIsAliveTarget(target) &&
                  disease_cloud_in_range(&ent->s.origin2, &target->s.origin2, row->area) &&
                  disease_cloud_allows_target(ability.alias, ent, target)) {
        /* Each infector owns its own infection: another source's Bapl must
         * neither suppress this application nor have its pulse phase reset. */
        heroabilitystatus_t *slot = unit_findstatussource(target, FS_SLKKey(buff), ent);
        if (slot && slot->stack_policy == WC3_STATUS_STACK_INDEPENDENT &&
            slot->source_ability == ability.alias) {
            /* Same-source exposure refreshes lifetime, not the tick deadline.
             * Never replace this slot, which would dispatch inverse callbacks. */
            uint32_t duration_ms = (uint32_t)(row->data[0].number * 1000.0f);
            slot->timestamp = duration_ms ? G_Time() + duration_ms : 0;
            slot->duration_ms = duration_ms;
            unit_status_invalidate_update_mask(target);
        } else {
            status_application_t app = {
                .buff = buff, .level = ability.level, .duration = row->data[0].number,
                .source_ability = ability.alias, .data = ability.alias,
                .source = ent, .rank = ability.level,
                .stack_policy = WC3_STATUS_STACK_INDEPENDENT,
                .buff_flags = FS_SLKKey(buff) == MAKEFOURCC('B','a','p','l') ?
                    WC3_STATUS_BUFF_NEGATIVE | WC3_STATUS_BUFF_PHYSICAL : 0
            };
            slot = unit_applystatus(target, &app);
            if (!slot) continue; /* Full: do not evict another infection. */
            if (row->data[1].number > 0.0f) slot->next_tick = G_Time() + DISEASE_TICK_MS;
        }
        /* Also normalize a reused pre-classification save record. */
        if (slot->code == MAKEFOURCC('B','a','p','l'))
            slot->buff_flags = (slot->buff_flags & ~(WC3_STATUS_BUFF_MAGICAL | WC3_STATUS_BUFF_TRANSFERABLE)) |
                               WC3_STATUS_BUFF_NEGATIVE | WC3_STATUS_BUFF_PHYSICAL;
        /* Disease Cloud's persistent target model is authored on Bapl. The
         * direct status application above intentionally owns independent
         * infections, so opt each slot into the regular status-art lifecycle
         * here (including same-source refreshes). */
        if (slot->code == MAKEFOURCC('B','a','p','l'))
            unit_status_enabletargetart(target, slot, NULL);
    }
    return true;
}
