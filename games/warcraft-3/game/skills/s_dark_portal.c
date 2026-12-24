#include "s_skills.h"

/* Inclusive [DataB, DataC]; swap if inverted; zero max yields no exits. */
static uint32_t dark_portal_count(uint32_t code, uint32_t level) {
    uint32_t minc = (uint32_t)MAX(0.0f, S_SpellData(code, level, 2));
    uint32_t maxc = (uint32_t)MAX(0.0f, S_SpellData(code, level, 3));
    if (maxc < minc) { uint32_t tmp = minc; minc = maxc; maxc = tmp; }
    if (!maxc) return 0;
    if (minc == maxc) return minc;
    return minc + (uint32_t)(G_Rand() % (int)(maxc - minc + 1));
}

/* Permanent campaign troop: food/stand/summon events, but no owner/BTLF mark. */
static edict_t *dark_portal_spawn(edict_t *caster, uint32_t unit_id, vec2_t const *loc) {
    edict_t *troop;
    if (!caster || !unit_id || !loc) return NULL;
    /* Fix (#3110): the troops came out round the caster, up to 800 from the portal, and faced south. 1.29.2 puts them
     * on the portal's point and the free spots round it, facing as the caster does (summon-spots.j, portal-*). */
    troop = SP_SpawnAtLocation(unit_id, caster->s.player, loc);
    if (!troop) return NULL;
    (void)S_PlaceSummon(troop, loc);
    troop->s.angle = troop->facing = caster->facing;
    G_ActivateUnitFood(troop);
    if (troop->stand) troop->stand(troop);
    G_PublishSummonEvents(caster, troop);
    return troop;
}

void dark_portal_think(edict_t *ent) {
    uint32_t now = G_Time(), code = ent->class_id;
    if (!ent->owner || !ent->owner->inuse || !ent->resources) { G_FreeEdict(ent); return; }
    if (ent->freetime && now < ent->freetime) return;
    if (!ent->damage) {
        fprintf(stderr, "WC3 Dark Portal: missing DataA unit for %.4s\n", (cstring_t)&code);
        G_FreeEdict(ent); return;
    }
    dark_portal_spawn(ent->owner, ent->damage, &ent->s.origin2);
    if (!--ent->resources) { G_FreeEdict(ent); return; }
    /* Zero Dur cannot schedule the next exit; stop rather than spin every frame. */
    if (ent->velocity <= 0.0f) {
        fprintf(stderr, "WC3 Dark Portal: spawn interval became zero for %.4s\n", (cstring_t)&code);
        G_FreeEdict(ent); return;
    }
    ent->freetime = now + (uint32_t)(ent->velocity * 1000.0f);
}

/* Name=Dark Portal
 * Ubertip: opens a portal so demons step through at the target point.
 * DataA unit, DataB/DataC min/max count, Dur exit interval; not Mass Teleport.
 */
BZ_SIMPLE_SPELL_PROC(AbilityDarkPortal) {
    uint32_t level = S_SpellLevel(caster, spell->code);
    uint32_t unit = S_SpellDataId(spell->code, level, 1);
    uint32_t count = dark_portal_count(spell->code, level);
    edict_t *thinker;
    if (!caster || !count) return;
    if (!unit) {
        fprintf(stderr, "WC3 Dark Portal: missing DataA unit for %.4s\n", (cstring_t)&spell->code);
        return;
    }
    /* G_Spawn is NULL with the edict table full (issue #493); this wrote through it. */
    if (!(thinker = G_Spawn())) {
        fprintf(stderr, "WC3 Dark Portal: no edict for %.4s; no portal opens\n", (cstring_t)&spell->code);
        return;
    }
    thinker->owner = caster; thinker->class_id = spell->code; thinker->s.origin2 = st.point;
    thinker->s.origin.x = st.point.x; thinker->s.origin.y = st.point.y;
    thinker->damage = unit; thinker->resources = count;
    thinker->velocity = MAX(0.0f, S_SpellDuration(spell->code, level, false));
    thinker->wait = (float)level; thinker->think = dark_portal_think;
    dark_portal_think(thinker);
}
