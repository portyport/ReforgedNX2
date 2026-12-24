/* Single-pass cargo ability lookup and capacity query (#2775).
 * G_CustomizeEntity queries S_CargoCapacity for every hoverable unit per snapshot view; matching all cargo base
 * codes in one pass and checking G_AbilityCode before G_ActorHasSkill avoids four full abilList re-parses per unit. */
#include "s_cargo_query.h"

#define BZ_AMTC MAKEFOURCC('A','m','t','c') // Meat Wagon corpse cargo hold base ability code

static uint32_t cargo_match_ability(edict_t *ent, uint32_t const *bases, uint32_t count) {
    uint32_t best = 0, best_prio = count;
    if (!ent) return 0;
    if (ent->data.UnitAbilities && ent->data.UnitAbilities->abilList) {
        PARSE_LIST(ent->data.UnitAbilities->abilList, token, parse_segment) {
            uint32_t code = 0;
            if (strlen(token) != 4) continue;
            memcpy(&code, token, 4);
            uint32_t const base = G_AbilityCode(code);
            FOR_LOOP(p, best_prio) if (base == bases[p]) {
                if (G_ActorHasSkill(ent, token)) { best = code, best_prio = p; if (!p) return best; }
                break;
            }
        }
    }
    FOR_LOOP(i, (ent->unit_state ? ARRAY_COUNT(ent->unit_state->overrides.added) : 0)) {
        uint32_t const code = ent->unit_state->overrides.added[i];
        char alias[5] = {0};
        if (!code) continue;
        uint32_t const base = G_AbilityCode(code);
        FOR_LOOP(p, best_prio) if (base == bases[p]) {
            memcpy(alias, &code, 4);
            if (G_ActorHasSkill(ent, alias)) { best = code, best_prio = p; if (!p) return best; }
            break;
        }
    }
    return best;
}

uint32_t S_CargoActorAbilityAlias(edict_t *ent, uint32_t base_code) {
    return cargo_match_ability(ent, &base_code, 1);
}

uint32_t S_CargoLivingHoldAlias(edict_t *transport) {
    static uint32_t const bases[] = {
        MAKEFOURCC('A','b','u','n'), MAKEFOURCC('A','c','a','r'), MAKEFOURCC('A','e','n','c'),
    };
    return cargo_match_ability(transport, bases, 3);
}

uint32_t S_CargoHoldAlias(edict_t *transport) {
    static uint32_t const bases[] = {
        MAKEFOURCC('A','b','u','n'), MAKEFOURCC('A','c','a','r'), MAKEFOURCC('A','e','n','c'), BZ_AMTC,
    };
    return cargo_match_ability(transport, bases, 4);
}

uint32_t S_CargoCapacity(edict_t *transport) {
    uint32_t const alias = S_CargoHoldAlias(transport);
    if (!alias) return 0;
    float const authored = G_AbilityLevel(alias, 1)->data[0].number;
    return authored > 0.0f ? MIN((uint32_t)authored, (uint32_t)MAX_CARGO) : 0;
}

/* The seats a unit takes: UnitData's cargoSize. Ours gave every unit one seat, so a Zeppelin of eight took two Siege
 * Engines and two Footmen (#3304); in 1.29.2 a Siege Engine takes four (hold-seats.j). A unit whose size is 0 or "-", as
 * a ward's or an uprooted Ancient's, goes into no hold there, and neither does its corpse. */
uint32_t S_CargoSeats(edict_t const *unit) {
    return unit && unit->data.UnitData ? (uint32_t)MAX(0, unit->data.UnitData->cargoSize) : 0;
}

/* The seats of a holder that are taken. The bar above it, its panel and what still fits all count these. */
uint32_t S_CargoSeatsTaken(edict_t const *transport) {
    cargo_t const *hold = transport ? G_GetCargo(transport) : NULL;
    uint32_t seats = 0;
    FOR_LOOP(i, hold ? hold->count : 0) seats += S_CargoSeats(hold->units[i]);
    return seats;
}

/* Does the card show this ability's button now? 1.29.2 leaves out Load and Battle Stations while every seat is taken,
 * and what lets units out while nobody is aboard; a full Meat Wagon keeps Get Corpse. That goes by the ability's code:
 * ours asked for the ship's two rawcodes, so a full Zeppelin kept Load and an empty mine Unload (#3307). */
bool S_CargoButtonShown(edict_t *holder, ability_t const *ability) {
    abilityProc_t const proc = ability->proc;
    cargo_t const *hold = G_GetCargo(holder);
    bool const aboard = hold && hold->count > 0;
    if (proc == CAbilityCargoLoad || proc == CAbilityBattlestations)
        return !aboard || S_CargoSeatsTaken(holder) < S_CargoCapacity(holder);
    if (proc == CAbilityStandDown) return aboard && S_CargoIsBurrow(holder);
    return aboard || (proc != CAbilityCargoDrop && proc != CAbilityCargoDropInstant && proc != CAbilityCorpseDrop);
}

bool S_CargoIsBurrow(edict_t *transport) {
    return S_CargoActorAbilityAlias(transport, MAKEFOURCC('A','b','u','n')) != 0;
}

bool S_CargoIsCorpseHolder(edict_t *transport) {
    return S_CargoActorAbilityAlias(transport, BZ_AMTC) != 0;
}
