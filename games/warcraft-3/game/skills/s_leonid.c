/*
 * s_leonid.c — two of Leonid's hero spells: Grit (AHgr) and Headsplitter (AHhr), with their talents' versions.
 *
 * As for Garek's spells (s_garek.c), a version differs in which columns have a number; what the data does not say is in
 * docs/games/warcraft-3/forsaken-heroes.md.
 */
#include "s_forsaken.h"
#include "s_item_ratings.h"
#include "s_skills.h"

/* ---- Grit ----------------------------------------------------------------- */

#define GRIT_MOST 2 // Data column; DataB, the most armor
#define GRIT_RESIST 3 // Data column; DataC, whole percent of magic resistance at the most armor
#define GRIT_DAMAGE 4 // Data column; DataD, whole percent of attack damage at the most armor

/* One attack more: the count is the level of BHgr, which starts its time anew and is lost with it. */
void S_GritAttacked(heroHit_t const *hit) {
    uint32_t const code = hit->entry->code;
    float const each = hit->entry->mod.value, most = S_SpellData(code, hit->level, GRIT_MOST);
    uint32_t const count = G_UnitStatusLevel(hit->unit, MAKEFOURCC('B','H','g','r')) + 1;
    bool const full = each * (float)count >= most;
    if (each <= 0.0f) return;
    S_HeroBuff(hit->unit, &MAKE(heroBuff_t, .code = code, .rank = hit->level, .buff = "BHgr",
        .level = full ? (uint32_t)ceilf(most / each) : count, .seconds = S_SpellHeroDuration(code, hit->level, hit->unit),
        .source = hit->unit, .side = WC3_STATUS_BUFF_POSITIVE, .mods = {
            { WC3_STATUS_MOD_ARMOR_FLAT, full ? most : each * (float)count },
            { RATING_SPELL_RESIST, full ? 0.01f * S_SpellData(code, hit->level, GRIT_RESIST) : 0.0f },
            { WC3_STATUS_MOD_ATTACK_DAMAGE_PERCENT, full ? 0.01f * S_SpellData(code, hit->level, GRIT_DAMAGE) : 0.0f } }));
}

/* ---- Headsplitter --------------------------------------------------------- */

#define SPLIT_DAMAGE 1 // Data column; DataA, what the attack adds
#define SPLIT_STUN 2 // Data column; DataB, seconds on a unit
#define SPLIT_HERO_STUN 3 // Data column; DataC, seconds on a Hero
#define SPLIT_SECONDS 4 // Data column; DataD, seconds of DataF on a unit
#define SPLIT_HERO_SECONDS 5 // Data column; DataE, seconds of DataF on a Hero
#define SPLIT_TAKEN 6 // Data column; DataF, whole percent more damage the target takes
#define SPLIT_RESETS 7 // Data column; DataG, whether a kill ends the cooldown

static heroabilitystatus_t *split_ready(edict_t *unit) {
    heroabilitystatus_t *status = unit_findstatus(unit, MAKEFOURCC('B','H','h','r'));
    return status && (!status->timestamp || status->timestamp > G_Time()) ? status : NULL;
}

static void split_stun(edict_t *target, uint32_t code, uint32_t level) {
    float const seconds = S_SpellData(code, level, S_UnitIsResistant(target) ? SPLIT_HERO_STUN : SPLIT_STUN);
    if (seconds > 0.0f) S_SpellApplyStun(target, seconds);
}

/* The empowered attack has landed: the blow's bonus was in its damage (A_ATTACK_DAMAGE_BONUS below). */
void S_HeadsplitterHit(heroHit_t const *hit) {
    edict_t *unit = hit->unit, *target = hit->other;
    heroabilitystatus_t *ready = split_ready(unit);
    if (!ready) return;
    uint32_t const code = ready->source_ability, level = ready->rank;
    float const area = S_SpellNumber(code, ABILITY_NUMBER_AREA, level);
    vec2_t const at = target->s.origin2;
    unit_removestatus(unit, ready, STATUS_REMOVE_SCRIPT);
    if (M_IsDead(target)) {
        if (S_SpellData(code, level, SPLIT_RESETS) != 0.0f) S_SpellEndCooldown(unit, code);
    } else {
        bool const hero = S_UnitIsResistant(target);
        float const seconds = S_SpellData(code, level, hero ? SPLIT_HERO_SECONDS : SPLIT_SECONDS);
        float const taken = S_SpellData(code, level, SPLIT_TAKEN);
        split_stun(target, code, level);
        if (taken > 0.0f && seconds > 0.0f)
            S_HeroBuff(target, &MAKE(heroBuff_t, .code = code, .rank = level, .level = level, .buff = "BHhh",
                .seconds = seconds, .source = unit, .side = WC3_STATUS_BUFF_NEGATIVE,
                .mods = { { WC3_STATUS_MOD_DAMAGE_TAKEN_PERCENT, 0.01f * taken } }));
    }
    if (area > 0.0f)
        FILTER_EDICTS(other, other != target && S_SpellAllowsAreaTargetLevel(code, level, unit, other) &&
                      S_SpellInArea(other, &at, area)) split_stun(other, code, level);
}

/* Name=Headsplitter
 * Ubertip="Empower the next attack, dealing <AHhr,DataA1> bonus damage and stunning the target for ..." */
BZ_ABILITY_PROC(CAbilityHeadsplitter) {
    if (msg == A_ATTACK_DAMAGE_BONUS) {
        heroabilitystatus_t const *ready = call ? call->status.slot : NULL;
        return ready && ready == split_ready(ent) ? (intptr_t)S_SpellData(ready->source_ability, ready->rank, SPLIT_DAMAGE) : 0;
    }
    if (msg != A_EXECUTE || !call || !call->item) return CAbilitySimpleSpell(ent, msg, call);
    uint32_t const code = call->item->code, level = S_SpellLevel(ent, code);
    heroabilitystatus_t *ready = S_HeroBuff(ent, &MAKE(heroBuff_t, .code = code, .rank = level, .level = level,
        .buff = "BHhr", .seconds = S_SpellHeroDuration(code, level, ent), .source = ent, .side = WC3_STATUS_BUFF_POSITIVE));
    if (ready) ready->data = code; /* the attack asks it for its bonus */
    return true;
}
