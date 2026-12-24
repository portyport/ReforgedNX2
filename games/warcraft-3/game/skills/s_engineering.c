#include "s_skills.h"

/* Generalized Engineering Upgrade (ANeg) resolution (issue #2805, docs/games/warcraft-3/goblin-tinker.md).
 *
 * Retail 1.29.2 applies any owned ANeg ability (learned Hero skill, unit-ability ANeg in abilList or
 * UnitAddAbility, or an ANeg inside an owned Spell Book Aspb — even when the Spell Book or ANeg is
 * disabled via SetPlayerAbilityAvailable) by stepping each active ANeg through levels 1..rank and
 * replacing matching `old,new` rawcode pairs in DataC..DataF (slots 2..5). Multiple active ANeg
 * instances chain in ownership order and stack DataA (move speed) and DataB (damage) additively.
 *
 * Because all resolution is derived live from unit_state->ranks[], UnitAbilities::abilList, and
 * unit_state->overrides, no extra per-edict fields or save/wire changes are required; learned ranks
 * and cooldowns stay anchored to the base slot so swaps, level changes, removals, and save/load
 * preserve them automatically. */

#define ENG_UPGRADE_CODE MAKEFOURCC('A','N','e','g') // rawcode; Engineering Upgrade base class
#define ENG_SPELLBOOK_CODE MAKEFOURCC('A','s','p','b') // rawcode; Spell Book container base class
#define ENG_MAX_INSTANCES 32u // cap; active ANeg instances collected from one unit
#define ENG_MAX_BOOK_DEPTH 4u // cap; nested Spell Book expansion guard against cyclic data
#define ENG_LIST_CACHE_SIZE 64u // power-of-two direct-mapped cache for UnitAbilities::abilList scans
#define ENG_DEMOLISH_CODE MAKEFOURCC('A','N','d','e') // rawcode; Nrob synthesized Demolish passive
#define ENG_ROBO_UNIT MAKEFOURCC('N','r','o','b') // rawcode; Robo-Goblin unit form

typedef struct {
    uint32_t code;
    uint32_t level;
} engInstance_t;

typedef struct {
    UnitAbilities_t const *ptr;
    cstring_t abil_list;
    uint32_t generation;
    bool has_eng_or_book;
} engListCache_t;

static engListCache_t eng_list_cache[ENG_LIST_CACHE_SIZE];

/* Pure re-entrant comma-separated FOURCC reader: callers frequently invoke
 * S_EngineeringResolve inside an outer PARSE_LIST(..., parse_segment) loop. */
static bool eng_next_fourcc(cstring_t *cursor, uint32_t *out) {
    cstring_t p = *cursor;
    while (p && *p) {
        cstring_t start, end;
        while (*p == ',' || isspace((unsigned char)*p)) p++;
        if (!*p) break;
        start = p;
        while (*p && *p != ',') p++;
        end = p;
        while (end > start && isspace((unsigned char)end[-1])) end--;
        if (*p == ',') p++;
        if (end - start == 4) {
            uint32_t id = 0;
            memcpy(&id, start, 4);
            *cursor = p;
            *out = id;
            return true;
        }
    }
    *cursor = p;
    return false;
}

bool S_EngineeringIsContainerOrUpgrade(uint32_t code) {
    uint32_t const base = code ? G_AbilityCode(code) : 0;
    return base == ENG_UPGRADE_CODE || base == ENG_SPELLBOOK_CODE;
}

static bool eng_parse_pair(cstring_t text, uint32_t *old_out, uint32_t *new_out) {
    cstring_t p, comma, a_end, b_start, b_end;
    uint32_t old_id = 0, new_id = 0;

    if (!text) return false;
    p = text;
    while (*p && isspace((unsigned char)*p)) p++;
    if (!*p || (*p == '-' && !p[1]) || (*p == '_' && !p[1])) return false;
    comma = strchr(p, ',');
    if (!comma) return false;
    a_end = comma;
    while (a_end > p && isspace((unsigned char)a_end[-1])) a_end--;
    if (a_end - p != 4) return false;
    b_start = comma + 1;
    while (*b_start && isspace((unsigned char)*b_start)) b_start++;
    b_end = b_start;
    while (*b_end && *b_end != ',' && !isspace((unsigned char)*b_end)) b_end++;
    if (b_end - b_start != 4) return false;
    memcpy(&old_id, p, 4);
    memcpy(&new_id, b_start, 4);
    if (!old_id || !new_id || old_id == new_id) return false;
    if (old_out) *old_out = old_id;
    if (new_out) *new_out = new_id;
    return true;
}

static bool eng_row_has_pairs(uint32_t eng_code, uint32_t level) {
    for (uint32_t lvl = 1; lvl <= level; lvl++) {
        abilityLevel_t const *row = G_AbilityLevel(eng_code, lvl);
        for (uint32_t slot = 2; slot <= 5; slot++)
            if (eng_parse_pair(row->data[slot].text, NULL, NULL)) return true;
    }
    return false;
}

static uint32_t eng_runtime_rank(edict_t const *unit, uint32_t code) {
    FOR_LOOP(i, unit && unit->unit_state ? MAX_HERO_ABILITIES : 0) {
        heroability_t const *ha = unit->unit_state->ranks + i;
        if (ha->level && ha->code == code) return ha->level;
    }
    return 0;
}

static bool eng_in_added(edict_t const *unit, uint32_t code) {
    FOR_LOOP(i, unit && unit->unit_state ? ARRAY_COUNT(unit->unit_state->overrides.added) : 0)
        if (unit->unit_state->overrides.added[i] == code) return true;
    return false;
}

static bool eng_abil_list_has_relevant(UnitAbilities_t const *a) {
    if (!a || !a->abilList || !*a->abilList) return false;
    uint32_t const gen = G_AbilityDataGeneration();
    uint32_t const idx = (uint32_t)(((uintptr_t)a >> 4) ^ ((uintptr_t)a >> 12)) & (ENG_LIST_CACHE_SIZE - 1u);
    engListCache_t *slot = eng_list_cache + idx;
    if (slot->ptr == a && slot->abil_list == a->abilList && slot->generation == gen)
        return slot->has_eng_or_book;
    bool found = false;
    cstring_t cur = a->abilList;
    uint32_t code = 0;
    while (eng_next_fourcc(&cur, &code)) {
        if (S_EngineeringIsContainerOrUpgrade(code)) { found = true; break; }
    }
    *slot = MAKE(engListCache_t, .ptr = a, .abil_list = a->abilList, .generation = gen, .has_eng_or_book = found);
    return found;
}

static void eng_add_instance(edict_t const *unit, uint32_t code, uint32_t level, uint32_t depth,
                             engInstance_t *out, uint32_t *count, bool *contained_hit, uint32_t query_contained) {
    uint32_t base;
    if (!code || !level) return;
    base = G_AbilityCode(code);
    if (base == ENG_UPGRADE_CODE) {
        if (depth > 0 && contained_hit && code == query_contained) *contained_hit = true;
        FOR_LOOP(i, *count) {
            if (out[i].code == code) {
                if (level > out[i].level) out[i].level = level;
                return;
            }
        }
        if (*count < ENG_MAX_INSTANCES) out[(*count)++] = MAKE(engInstance_t, .code = code, .level = level);
        return;
    }
    if (base == ENG_SPELLBOOK_CODE && depth < ENG_MAX_BOOK_DEPTH) {
        cstring_t const list = G_AbilityLevel(code, level)->data[0].text; /* spb1 / DataA */
        if (!list || !*list) return;
        cstring_t cur = list;
        uint32_t child = 0;
        while (eng_next_fourcc(&cur, &child)) {
            uint32_t child_level;
            if (!S_EngineeringIsContainerOrUpgrade(child)) continue;
            child_level = eng_runtime_rank(unit, child);
            eng_add_instance(unit, child, child_level ? child_level : 1u, depth + 1u,
                             out, count, contained_hit, query_contained);
        }
    }
}

/* Collect active ANeg instances in ownership order:
 * 1. Learned Hero / ranked slots not owned via overrides.added[]
 * 2. Authored abilList unit abilities (non-hero ANeg with authored pairs, or Spell Books)
 * 3. Runtime overrides.added[] in exact UnitAddAbility addition order (honoring SetUnitAbilityLevel ranks). */
static uint32_t eng_collect_instances(edict_t const *unit, engInstance_t out[ENG_MAX_INSTANCES],
                                      bool *contained_hit, uint32_t query_contained) {
    uint32_t count = 0;
    if (contained_hit) *contained_hit = false;
    if (!unit) return 0;

    FOR_LOOP(i, unit->unit_state ? MAX_HERO_ABILITIES : 0) {
        heroability_t const *ha = unit->unit_state->ranks + i;
        if (!ha->level || !ha->code || !S_EngineeringIsContainerOrUpgrade(ha->code)) continue;
        if (eng_in_added(unit, ha->code)) continue;
        eng_add_instance(unit, ha->code, ha->level, 0, out, &count, contained_hit, query_contained);
    }
    if (unit->data.UnitAbilities && eng_abil_list_has_relevant(unit->data.UnitAbilities)) {
        cstring_t cur = unit->data.UnitAbilities->abilList;
        uint32_t code = 0;
        while (eng_next_fourcc(&cur, &code)) {
            uint32_t base, rank;
            if (!S_EngineeringIsContainerOrUpgrade(code) || G_ActorSkillRemoved(unit, code)) continue;
            base = G_AbilityCode(code);
            rank = eng_runtime_rank(unit, code);
            if (base == ENG_UPGRADE_CODE) {
                /* Unlearned hero ANeg (and synthetic test SLK ANeg lacking DataC..F) in abilList do not activate. */
                if (G_AbilityData(code)->hero || (code == ENG_UPGRADE_CODE && !eng_row_has_pairs(code, 1)))
                    continue;
            }
            eng_add_instance(unit, code, rank ? rank : 1u, 0, out, &count, contained_hit, query_contained);
        }
    }
    FOR_LOOP(i, unit->unit_state ? ARRAY_COUNT(unit->unit_state->overrides.added) : 0) {
        uint32_t const code = unit->unit_state->overrides.added[i];
        uint32_t rank;
        if (!code || !S_EngineeringIsContainerOrUpgrade(code)) continue;
        rank = eng_runtime_rank(unit, code);
        eng_add_instance(unit, code, rank ? rank : 1u, 0, out, &count, contained_hit, query_contained);
    }
    return count;
}

static uint32_t eng_apply_instances(engInstance_t const *insts, uint32_t count, uint32_t code) {
    FOR_LOOP(i, count) {
        for (uint32_t lvl = 1; lvl <= insts[i].level; lvl++) {
            abilityLevel_t const *row = G_AbilityLevel(insts[i].code, lvl);
            for (uint32_t slot = 2; slot <= 5; slot++) {
                uint32_t old_id = 0, new_id = 0;
                if (eng_parse_pair(row->data[slot].text, &old_id, &new_id) &&
                    code == old_id && G_AbilityData(new_id)->id == new_id) {
                    code = new_id;
                    break;
                }
            }
        }
    }
    return code;
}

uint32_t S_EngineeringResolve(edict_t const *unit, uint32_t code) {
    engInstance_t insts[ENG_MAX_INSTANCES];
    uint32_t count;
    if (!unit || !code) return code;
    count = eng_collect_instances(unit, insts, NULL, 0);
    return count ? eng_apply_instances(insts, count, code) : code;
}

bool S_EngineeringHasAuthoredPairs(edict_t const *unit) {
    engInstance_t insts[ENG_MAX_INSTANCES];
    uint32_t const count = eng_collect_instances(unit, insts, NULL, 0);
    FOR_LOOP(i, count) if (eng_row_has_pairs(insts[i].code, insts[i].level)) return true;
    return false;
}

bool S_EngineeringOwnsContained(edict_t const *unit, uint32_t code) {
    engInstance_t insts[ENG_MAX_INSTANCES];
    bool hit = false;
    if (!unit || !code || !S_EngineeringIsContainerOrUpgrade(code)) return false;
    eng_collect_instances(unit, insts, &hit, code);
    return hit;
}

uint32_t S_EngineeringCandidateBase(edict_t const *unit, uint32_t effective_code) {
    engInstance_t insts[ENG_MAX_INSTANCES];
    uint32_t count;
    cstring_t list;
    if (!unit || !effective_code || !G_UnitIsHero(unit) || !unit->data.UnitAbilities) return 0;
    list = unit->data.UnitAbilities->heroAbilList;
    if (!list || !*list) return 0;
    count = eng_collect_instances(unit, insts, NULL, 0);
    { cstring_t cur = list;
      uint32_t base = 0;
      while (eng_next_fourcc(&cur, &base)) {
          if ((count ? eng_apply_instances(insts, count, base) : base) == effective_code)
              return base;
      }
    }
    return 0;
}

uint32_t S_EngineeringOwnedBase(edict_t const *unit, uint32_t effective_code) {
    engInstance_t insts[ENG_MAX_INSTANCES];
    uint32_t count;
    if (!unit || !effective_code) return 0;
    count = eng_collect_instances(unit, insts, NULL, 0);
    FOR_LOOP(i, unit->unit_state ? MAX_HERO_ABILITIES : 0) {
        heroability_t const *ha = unit->unit_state->ranks + i;
        if (!ha->level || !ha->code) continue;
        if ((count ? eng_apply_instances(insts, count, ha->code) : ha->code) == effective_code)
            return ha->code;
    }
    FOR_LOOP(i, unit->unit_state ? ARRAY_COUNT(unit->unit_state->overrides.added) : 0) {
        uint32_t const code = unit->unit_state->overrides.added[i];
        if (!code) continue;
        if ((count ? eng_apply_instances(insts, count, code) : code) == effective_code)
            return code;
    }
    if (unit->data.UnitAbilities && unit->data.UnitAbilities->abilList) {
        cstring_t cur = unit->data.UnitAbilities->abilList;
        uint32_t code = 0;
        while (eng_next_fourcc(&cur, &code)) {
            if (G_ActorSkillRemoved(unit, code)) continue;
            if ((count ? eng_apply_instances(insts, count, code) : code) == effective_code)
                return code;
        }
    }
    if (unit->class_id == ENG_ROBO_UNIT && !G_ActorSkillRemoved(unit, ENG_DEMOLISH_CODE)) {
        if ((count ? eng_apply_instances(insts, count, ENG_DEMOLISH_CODE) : ENG_DEMOLISH_CODE) == effective_code)
            return ENG_DEMOLISH_CODE;
    }
    return 0;
}

static bool eng_unit_has_book(edict_t const *unit) {
    if (!unit) return false;
    FOR_LOOP(i, unit->unit_state ? MAX_HERO_ABILITIES : 0) {
        heroability_t const *ha = unit->unit_state->ranks + i;
        if (ha->level && ha->code && G_AbilityCode(ha->code) == ENG_SPELLBOOK_CODE) return true;
    }
    FOR_LOOP(i, unit->unit_state ? ARRAY_COUNT(unit->unit_state->overrides.added) : 0) {
        uint32_t const code = unit->unit_state->overrides.added[i];
        if (code && G_AbilityCode(code) == ENG_SPELLBOOK_CODE) return true;
    }
    if (unit->data.UnitAbilities && eng_abil_list_has_relevant(unit->data.UnitAbilities)) {
        cstring_t cur = unit->data.UnitAbilities->abilList;
        uint32_t code = 0;
        while (eng_next_fourcc(&cur, &code))
            if (!G_ActorSkillRemoved(unit, code) && G_AbilityCode(code) == ENG_SPELLBOOK_CODE) return true;
    }
    return false;
}

uint32_t S_EngineeringAbilityLevel(edict_t const *unit, uint32_t abilcode, bool *handled) {
    engInstance_t insts[ENG_MAX_INSTANCES];
    bool contained_hit = false, has_pairs = false;
    uint32_t count;

    if (handled) *handled = false;
    if (!unit || !abilcode) return 0;
    count = eng_collect_instances(unit, insts, &contained_hit, abilcode);
    FOR_LOOP(i, count) if (eng_row_has_pairs(insts[i].code, insts[i].level)) { has_pairs = true; break; }
    if (!has_pairs && !contained_hit && !eng_unit_has_book(unit)) return 0;

    if (handled) *handled = true;
    FOR_LOOP(i, unit->unit_state ? MAX_HERO_ABILITIES : 0) {
        heroability_t const *ha = unit->unit_state->ranks + i;
        if (!ha->level || !ha->code) continue;
        if (eng_apply_instances(insts, count, ha->code) == abilcode) return ha->level;
    }
    FOR_LOOP(i, unit->unit_state ? ARRAY_COUNT(unit->unit_state->overrides.added) : 0) {
        uint32_t const code = unit->unit_state->overrides.added[i];
        if (!code) continue;
        if (eng_apply_instances(insts, count, code) == abilcode) {
            uint32_t const rank = eng_runtime_rank(unit, code);
            return rank ? rank : 1u;
        }
    }
    if (unit->data.UnitAbilities && unit->data.UnitAbilities->abilList) {
        cstring_t cur = unit->data.UnitAbilities->abilList;
        uint32_t code = 0;
        while (eng_next_fourcc(&cur, &code)) {
            if (G_ActorSkillRemoved(unit, code)) continue;
            if (eng_apply_instances(insts, count, code) == abilcode) {
                uint32_t const rank = eng_runtime_rank(unit, code);
                return rank ? rank : 1u;
            }
        }
    }
    if (unit->class_id == ENG_ROBO_UNIT && !G_ActorSkillRemoved(unit, ENG_DEMOLISH_CODE) &&
        eng_apply_instances(insts, count, ENG_DEMOLISH_CODE) == abilcode)
        return 1u;
    if (contained_hit) {
        uint32_t const rank = eng_runtime_rank(unit, abilcode);
        return rank ? rank : 1u;
    }
    { uint32_t const sb_level = S_SpellBookAbilityLevel(unit, abilcode);
      if (sb_level) return sb_level;
    }
    /* Preserve synthesized engine abilities (Attack, Bear Roar, Crypt Fiend Burrow, Spirit Walker Ethereal)
     * when not actively replaced. */
    if (abilcode == BZ_AATK || abilcode == MAKEFOURCC('A','r','o','a') ||
        abilcode == MAKEFOURCC('A','b','u','r') || abilcode == MAKEFOURCC('A','e','t','f')) {
        if (handled) *handled = false;
        return 0;
    }
    /* Canonical base-code fallback for internal queries (e.g. AHad against custom aura A00D),
     * excluding any Hero candidate or ability explicitly upgraded away. */
    if (!G_HeroHasCandidateSkill(unit, abilcode) && !S_EngineeringCandidateBase(unit, abilcode)) {
        uint32_t const base_code = G_AbilityCode(abilcode);
        FOR_LOOP(i, unit->unit_state ? MAX_HERO_ABILITIES : 0) {
            heroability_t const *ha = unit->unit_state->ranks + i;
            if (!ha->level || !ha->code || ha->code == abilcode) continue;
            uint32_t const eff = eng_apply_instances(insts, count, ha->code);
            if (G_AbilityCode(eff) == base_code && (abilcode == base_code || eff == base_code))
                return ha->level;
        }
    }
    return 0;
}

uint32_t S_EngineeringCollectUnitAbilities(edict_t const *unit, uint32_t *codes, uint32_t capacity) {
    engInstance_t insts[ENG_MAX_INSTANCES];
    uint32_t count = 0, eng_count;
    if (!unit || !codes || !capacity) return 0;
    eng_count = eng_collect_instances(unit, insts, NULL, 0);
    if (unit->data.UnitAbilities && unit->data.UnitAbilities->abilList) {
        cstring_t cur = unit->data.UnitAbilities->abilList;
        uint32_t code = 0;
        while (eng_next_fourcc(&cur, &code) && count < capacity)
            codes[count++] = eng_count ? eng_apply_instances(insts, eng_count, code) : code;
    }
    FOR_LOOP(i, unit->unit_state ? ARRAY_COUNT(unit->unit_state->overrides.added) : 0) {
        uint32_t const code = unit->unit_state->overrides.added[i];
        if (code && count < capacity)
            codes[count++] = eng_count ? eng_apply_instances(insts, eng_count, code) : code;
    }
    FOR_LOOP(i, unit->unit_state ? MAX_HERO_ABILITIES : 0) {
        heroability_t const *ha = unit->unit_state->ranks + i;
        if (ha->level && ha->code && count < capacity)
            codes[count++] = eng_count ? eng_apply_instances(insts, eng_count, ha->code) : ha->code;
    }
    return count;
}

float S_EngineeringMoveBonus(edict_t const *unit) {
    engInstance_t insts[ENG_MAX_INSTANCES];
    uint32_t const count = eng_collect_instances(unit, insts, NULL, 0);
    float total = 0.0f;
    FOR_LOOP(i, count) total += MAX(0.0f, S_SpellData(insts[i].code, insts[i].level, 1));
    return total;
}

float S_EngineeringDamageBonus(edict_t const *unit) {
    engInstance_t insts[ENG_MAX_INSTANCES];
    uint32_t const count = eng_collect_instances(unit, insts, NULL, 0);
    float total = 0.0f;
    FOR_LOOP(i, count) total += S_SpellData(insts[i].code, insts[i].level, 2);
    return total;
}

void S_EngineeringOnChanged(edict_t *unit) {
    if (!unit || !unit->unit_state) return;
    if (G_UnitIsHero(unit)) {
        if (unit->class_id == ENG_ROBO_UNIT)
            G_HeroApplyLevel(unit, unit->unit_state->hero.level);
        else
            G_RecomputeHeroStats(unit);
    }
    S_AuraProviderOwnershipChanged(unit);
    G_ResetHeroPassiveCaches();
    G_InvalidateUnitInfoPanel(unit);
    G_InvalidateUnitShortcutsForUnit(unit);
    G_InvalidateUnitCommands(unit);
}
