/*
 * s_item_ratings.c — the stats of Reforged 3.0's equipment and talents: critical strikes, spell amplification, cooldown
 * and mana, life steal, resistance and the rest.
 *
 * An item writes one ability for each stat on its tooltip, and what a unit holds adds up. The meaning of each stat is
 * the game's own tooltip for it (GlobalStrings.fdf's AS04_TOOLTIP and on), the unit of each number the tooltip of an
 * item that shows it. What the game's data does not say is in docs/games/warcraft-3/item-ratings.md, with what was
 * assumed. An item's entries come and go with it (A_ITEM_ADD, A_ITEM_REMOVE); those of a unit's own abilities, a
 * talent or a Hero skill, are made anew whenever its abilities or their levels change, since a new level sends no
 * message.
 */
#include "s_item_ratings.h"
#include "s_skills.h"
#include "units/ability_off.h"
#include "units/effect_draw.h"

#define ID_AMPLIFICATION MAKEFOURCC('A','I','a','p') // rawcode; Item Spell Amplification
#define ID_CRITICAL_RATING MAKEFOURCC('A','I','x','r') // rawcode; Item Critical Strike
#define ID_SPELL_CRITICAL MAKEFOURCC('A','I','s','c') // rawcode; Item Spell Critical Strike
#define ID_COOLDOWN_RATING MAKEFOURCC('A','I','c','r') // rawcode; Item Cooldown Reduction
#define ID_MANA_RATING MAKEFOURCC('A','I','m','e') // rawcode; Item Mana Efficiency
#define ID_LIFE_STEAL_RATING MAKEFOURCC('A','I','v','x') // rawcode; the Mask of Death's that adds up
#define ID_SPELL_VAMP MAKEFOURCC('A','I','s','v') // rawcode; Item Spell Vamp
#define ID_SPELL_RESIST_RATING MAKEFOURCC('A','I','s','s') // rawcode; the Runed Bracers' that adds up
#define ID_RESOLVE_RATING MAKEFOURCC('A','I','l','v') // rawcode; Item Resolve
#define ID_EVASION_RATING MAKEFOURCC('A','H','e','s') // rawcode; the Evasion that adds up
#define ID_SKIN_RATING MAKEFOURCC('A','H','s','s') // rawcode; the Hardened Skin that adds up
#define ID_REFLECT_RATING MAKEFOURCC('A','U','s','s') // rawcode; the Spiked Carapace that adds up
#define ID_ATTACK_PROC MAKEFOURCC('A','o','a','s') // rawcode; On Basic Attack
#define ID_CAST_PROC MAKEFOURCC('A','s','a','s') // rawcode; On Spell Attack
#define ID_HURT_PROC MAKEFOURCC('A','t','d','s') // rawcode; On Hit Spell
#define ID_DEATHSEEKER_RATING MAKEFOURCC('A','U','d','b') // rawcode; Deathseeker Arrows and Mordo's Club
#define ID_CLEAVE_RATING MAKEFOURCC('A','H','s','w') // rawcode; Sweeping Strike and Relentless Cleave
#define ID_FIRE_RATING MAKEFOURCC('A','U','w','f') // rawcode; Withering Fire
#define ID_GUARD_RATING MAKEFOURCC('A','H','b','d') // rawcode; Unyielding Guard and Undying Defiance
#define ID_GRIT_RATING MAKEFOURCC('A','H','g','r') // rawcode; Grit
#define ID_HEADSPLIT_RATING MAKEFOURCC('A','H','h','r') // rawcode; Headsplitter
#define ID_BANSHEE_RATING MAKEFOURCC('A','m','d','a') // rawcode; the banshees' part of Banshee's Wail

#define RATING_OWNER_ITEM WC3_STATUS_MOD_OWNER_AUTHORED // modifier owner; an entry that leaves with its item
#define RATING_OWNER_SELF 2u // modifier owner; an entry of an ability the unit has itself, made anew as those change
#define RATING_CRIT_BASE 150.0f // percent; BaseMeleeCritDamage and BaseSpellCritDamage of 3.0.1, for data without them
#define RATING_TEXT_HEIGHT 0.024f // WC3 UI units; MiscData.txt has no height for these numbers, so the gold text's size
#define RATING_SKIN_CHANCE 1 // Data column; DataA, whole percent of the hits the skin takes its points off
#define RATING_SKIN_LEAST 2 // Data column; DataB, the damage of a hit the skin eats whole
#define RATING_SKIN_RANGED 4 // Data column; DataD, whether it works on ranged hits
#define RATING_SKIN_MELEE 5 // Data column; DataE, whether it works on melee hits

/* One number of one ability's row and the rating it adds to. A row whose `flat` column is set means the other rating:
 * points, seconds or mana, where it is a share otherwise. */
typedef struct {
    uint32_t base;        /* the ability every alias names in its `code` column */
    uint32_t column;      /* Data column of the number */
    uint32_t rating;      /* rating_t, or a channel the armor already reads */
    uint32_t flat_column; /* Data column that says "Flat Bonus", 0 for none */
    uint32_t flat_rating; /* rating_t of such a row */
} ratingField_t;

static ratingField_t const rating_fields[] = {
    { ID_AMPLIFICATION, 1, RATING_SPELL_AMP, 2, RATING_SPELL_AMP_FLAT },
    { ID_CRITICAL_RATING, 1, RATING_CRIT_CHANCE, 0, 0 },
    { ID_CRITICAL_RATING, 2, RATING_CRIT_DAMAGE, 0, 0 },
    { ID_CRITICAL_RATING, 3, RATING_EVASION, 0, 0 },
    { ID_SPELL_CRITICAL, 1, RATING_SPELL_CRIT_CHANCE, 0, 0 },
    { ID_SPELL_CRITICAL, 2, RATING_SPELL_CRIT_DAMAGE, 0, 0 },
    { ID_COOLDOWN_RATING, 1, RATING_COOLDOWN, 2, RATING_COOLDOWN_FLAT },
    { ID_MANA_RATING, 1, RATING_MANA, 2, RATING_MANA_FLAT },
    { ID_LIFE_STEAL_RATING, 1, RATING_LIFE_STEAL, 0, 0 },
    { ID_SPELL_VAMP, 1, RATING_SPELL_VAMP, 2, RATING_SPELL_VAMP_FLAT },
    { ID_SPELL_RESIST_RATING, 2, RATING_SPELL_RESIST, 0, 0 },
    { ID_RESOLVE_RATING, 1, RATING_RESOLVE, 2, RATING_RESOLVE_FLAT },
    { ID_EVASION_RATING, 1, RATING_EVASION, 0, 0 },
    { ID_SKIN_RATING, 3, RATING_HARDENED_SKIN, 0, 0 },
    { ID_REFLECT_RATING, 1, RATING_REFLECT, 0, 0 },
    { ID_REFLECT_RATING, 3, WC3_STATUS_MOD_ARMOR_FLAT, 0, 0 },
    { ID_ATTACK_PROC, 2, RATING_ON_ATTACK, 0, 0 },
    { ID_CAST_PROC, 2, RATING_ON_CAST, 0, 0 },
    { ID_HURT_PROC, 2, RATING_ON_HURT, 0, 0 },
    { ID_DEATHSEEKER_RATING, 1, RATING_DEATHSEEKER, 0, 0 },
    { ID_CLEAVE_RATING, 10, RATING_ATTACK_HASTE, 0, 0 },
    { ID_FIRE_RATING, 5, RATING_ATTACK_HASTE, 0, 0 },
    { ID_GUARD_RATING, 5, RATING_GUARD_HASTE, 0, 0 },
    { ID_GRIT_RATING, 1, RATING_GRIT, 0, 0 },
    { ID_HEADSPLIT_RATING, 1, RATING_HEADSPLIT, 0, 0 },
    { ID_BANSHEE_RATING, 1, RATING_MAGIC_MARK, 0, 0 },
};

/* A number of 0 makes no entry: most rows fill one column, and the list holds what a full set of equipment adds. */
static void rating_entries(edict_t *unit, uint32_t code, uint32_t level, uint32_t owner, bool add) {
    uint32_t const base = G_AbilityCode(code);
    FOR_LOOP(i, sizeof(rating_fields) / sizeof(*rating_fields)) {
        ratingField_t const *field = rating_fields + i;
        if (field->base != base) continue;
        bool const flat = field->flat_column && S_SpellData(code, level, field->flat_column) != 0.0f;
        unitPassiveModifier_t const entry = MAKE(unitPassiveModifier_t, .code = code, .mod = {
            .type = flat ? field->flat_rating : field->rating, .policy = WC3_STATUS_MOD_ADD,
            .value = S_SpellData(code, level, field->column), .owner = owner });
        if (entry.mod.value == 0.0f) continue;
        if (add) unit_addpassivemodifier(unit, &entry);
        else unit_removepassivemodifier(unit, &entry);
    }
}

static bool rating_ability(uint32_t code) {
    uint32_t const base = G_AbilityCode(code);
    FOR_LOOP(i, sizeof(rating_fields) / sizeof(*rating_fields)) if (rating_fields[i].base == base) return true;
    return false;
}

/* Takes back the entries of the unit's own abilities, of `code` alone unless it is 0. */
static void ratings_drop_own(edict_t *unit, uint32_t code) {
    unitState_t *state = unit->unit_state;
    for (uint32_t i = 0; i < state->passive_count;) {
        unitPassiveModifier_t const entry = state->passive[i];
        if (entry.mod.owner != RATING_OWNER_SELF || (code && entry.code != code)) i++;
        else unit_removepassivemodifier(unit, &entry);
    }
}

static void ratings_add_own(edict_t *unit, uint32_t raw) {
    if (!raw || !rating_ability(raw) || G_UnitAbilityIsOff(unit, raw)) return;
    rating_entries(unit, S_EngineeringResolve(unit, raw), MAX(1u, G_UnitAbilityLevel(unit, raw)), RATING_OWNER_SELF, true);
}

/* From S_AuraProviderOwnershipChanged, which every change of a unit's abilities or their levels already calls. */
void S_RatingsOwnershipChanged(edict_t *unit) {
    unitState_t *state = unit ? unit->unit_state : NULL;
    uint32_t contained[32]; /* as many as the Spell Book's other readers take */
    if (!state) return;
    ratings_drop_own(unit, 0);
    if (unit->data.UnitAbilities && unit->data.UnitAbilities->abilList) {
        PARSE_LIST(unit->data.UnitAbilities->abilList, token, parse_segment)
            if (strlen(token) == 4 && G_ActorHasSkill(unit, token)) ratings_add_own(unit, FS_SLKKey(token));
    }
    FOR_LOOP(i, ARRAY_COUNT(state->overrides.added)) ratings_add_own(unit, state->overrides.added[i]);
    /* A level kept for an ability of the two lists above is that ability's, not a second one. */
    FOR_LOOP(i, MAX_HERO_ABILITIES)
        if (state->ranks[i].level && !G_ActorHasSkill(unit, GetClassName(state->ranks[i].code)))
            ratings_add_own(unit, state->ranks[i].code);
    FOR_LOOP(i, S_SpellBookCollectContained(unit, contained, sizeof(contained) / sizeof(*contained)))
        if (!G_ActorHasSkill(unit, GetClassName(contained[i]))) ratings_add_own(unit, contained[i]);
}

/* A_DISABLE may come while the unit still has the ability (a Tome of Retraining takes the level afterwards), so the
 * entries go by their code there. */
BZ_ABILITY_PROC(CAbilityRating) {
    if (!ent || !ent->unit_state || !call || !call->item) return CAbilityPassive(ent, msg, call);
    switch (msg) {
    case A_ITEM_ADD:
    case A_ITEM_REMOVE:
        rating_entries(ent, call->item->code, 1, RATING_OWNER_ITEM, msg == A_ITEM_ADD);
        return true;
    case A_UNIT_INIT:
    case A_ENABLE: S_RatingsOwnershipChanged(ent); return true;
    case A_DISABLE: ratings_drop_own(ent, call->item->code); return true;
    default: return CAbilityPassive(ent, msg, call);
    }
}

/* What a unit without any entry pays for all of this. */
static bool has_ratings(edict_t const *unit) {
    return unit && unit->unit_state &&
           (unit->unit_state->passive_count || unit_status_occupied_mask(unit->unit_state));
}

/* A buff can carry ratings of its own (Grim Conviction): its modifiers of these numbers count while it lasts. */
static float buff_ratings(edict_t const *unit, rating_t rating) {
    float sum = 0.0f;
    for (uint32_t used = unit_status_occupied_mask(unit->unit_state); used; used &= used - 1) {
        heroabilitystatus_t const *status = unit->unit_state->statuses + __builtin_ctz(used);
        if (!status->level || (status->timestamp && status->timestamp <= G_Time())) continue;
        FOR_LOOP(i, MIN(status->modifier_count, WC3_STATUS_MAX_MODIFIERS))
            if (status->modifiers[i].type == (uint32_t)rating) sum += status->modifiers[i].value;
    }
    return sum;
}

/* An ability of the unit's own may wait for a research; an item's does not. */
bool S_RatingCounts(edict_t const *unit, unitPassiveModifier_t const *entry, rating_t rating) {
    return entry->mod.type == (uint32_t)rating && (entry->mod.owner != RATING_OWNER_SELF ||
                                         G_UnitAbilityResearchAvailable((edict_t *)unit, entry->code));
}

uint32_t S_RatingLevel(edict_t const *unit, unitPassiveModifier_t const *entry) {
    return entry->mod.owner == RATING_OWNER_SELF ? MAX(1u, G_UnitAbilityLevel(unit, entry->code)) : 1;
}

float S_Rating(edict_t const *unit, rating_t rating) {
    if (!has_ratings(unit)) return 0.0f;
    float sum = buff_ratings(unit, rating);
    FOR_LOOP(i, unit->unit_state->passive_count) {
        unitPassiveModifier_t const *entry = unit->unit_state->passive + i;
        if (S_RatingCounts(unit, entry, rating)) sum += entry->mod.value;
    }
    return sum;
}

/* AIvx's targs leave buildings out, as the Mask of Death's do: each entry asks its own row. A buff's life steal has no
 * list of its own (Grim Conviction's names whom its cast hurts), so it leaves out what Vampiric Aura does. */
float S_RatedLifeSteal(edict_t const *attacker, edict_t *target) {
    if (!has_ratings(attacker)) return 0.0f;
    bool const bleeds = !G_UnitIsStructure(target) && !G_UnitIsMechanical(target) && target->targtype != TARG_WARD;
    float sum = bleeds ? buff_ratings(attacker, RATING_LIFE_STEAL) : 0.0f;
    FOR_LOOP(i, attacker->unit_state->passive_count) {
        unitPassiveModifier_t const *entry = attacker->unit_state->passive + i;
        if (S_RatingCounts(attacker, entry, RATING_LIFE_STEAL) &&
            S_SpellAllowsTarget(entry->code, (edict_t *)attacker, target)) sum += entry->mod.value;
    }
    return sum;
}

/* The points of every skin that takes this hit come off together. As Hardened Skin's (#2186), the least damage stands
 * in only for a hit that they eat whole, and a paused unit has no skin. */
float S_RatedSkin(edict_t *target, edict_t const *source, float damage) {
    float off = 0.0f, least = 0.0f;
    if (!has_ratings(target) || damage <= 0.0f || G_UnitHasFlag(target, UNIT_FLAG_PAUSED)) return damage;
    bool const armed = source && source->unit_state;
    FOR_LOOP(i, target->unit_state->passive_count) {
        unitPassiveModifier_t const *entry = target->unit_state->passive + i;
        if (!S_RatingCounts(target, entry, RATING_HARDENED_SKIN)) continue;
        uint32_t const code = entry->code;
        uint32_t const level = S_RatingLevel(target, entry);
        bool const melee = !armed || S_AttackProfileIsMelee(S_AttackWeapon(source, target));
        float const chance = S_SpellData(code, level, RATING_SKIN_CHANCE);
        if (S_SpellData(code, level, melee ? RATING_SKIN_MELEE : RATING_SKIN_RANGED) == 0.0f) continue;
        if (chance < 100.0f && (float)(G_Rand() % 100) >= chance) continue;
        off += entry->mod.value;
        least = MAX(least, S_SpellData(code, level, RATING_SKIN_LEAST));
    }
    return off <= 0.0f ? damage : damage > off ? damage - off : least;
}

/* `value` less a share and then less a fixed part, never below 0. */
static float rating_less(edict_t const *unit, float value, rating_t share, rating_t flat) {
    return MAX(0.0f, value * (1.0f - S_Rating(unit, share)) - S_Rating(unit, flat));
}

float S_RatedCooldown(edict_t const *caster, float seconds) {
    if (!has_ratings(caster) || seconds <= 0.0f) return seconds;
    return rating_less(caster, seconds, RATING_COOLDOWN, RATING_COOLDOWN_FLAT);
}

/* A whole number, as every Cost is: the button shows no fraction, and a unit with just the mana shown must not be
 * refused for one. */
float S_RatedManaCost(edict_t const *caster, float mana) {
    if (!has_ratings(caster) || mana <= 0.0f) return mana;
    if (S_Rating(caster, RATING_MANA) == 0.0f && S_Rating(caster, RATING_MANA_FLAT) == 0.0f) return mana;
    return floorf(rating_less(caster, mana, RATING_MANA, RATING_MANA_FLAT) + 0.5f);
}

/* A debuff is a buff of the negative side (g_buff_side.c) or a stun, which has no side there because no dispel takes
 * it. One frame is the least: a spell that lays its buff anew each frame would let go of the unit in between. */
float S_RatedDebuffTime(edict_t const *unit, cstring_t buff, float seconds) {
    float const least = (float)FRAMETIME / 1000.0f;
    uint32_t code;
    if (!has_ratings(unit) || seconds <= least) return seconds;
    memcpy(&code, buff, sizeof(code));
    if (code != MAKEFOURCC('B','s','t','u') && code != MAKEFOURCC('B','P','S','E') &&
        (code == MAKEFOURCC('B','T','L','F') || G_BuffSide(code) != WC3_STATUS_BUFF_NEGATIVE)) return seconds;
    return MAX(least, rating_less(unit, seconds, RATING_RESOLVE, RATING_RESOLVE_FLAT));
}

/* What a critical strike multiplies by before any rating: the Misc key is a whole percent. */
static float crit_base(cstring_t key) {
    cstring_t const value = Stb_IniCacheFind(&game.config.misc, "Misc", key);
    return value ? (float)atof(value) : RATING_CRIT_BASE;
}

/* What an attack's critical strike multiplies by. Critical Strike and the ratings share one roll, on which their chances
 * add up: its own part of the roll keeps its own multiplier, the rest takes BaseMeleeCritDamage, and critical damage is
 * added to either. */
float S_RatedCritical(edict_t const *attacker, bool own, float multiplier) {
    if (!own) multiplier = crit_base("BaseMeleeCritDamage") * 0.01f;
    return MAX(1.0f, multiplier + S_Rating(attacker, RATING_CRIT_DAMAGE) * 0.01f);
}

static float crit_text_number(cstring_t key, cstring_t format, float fallback) {
    cstring_t const value = Stb_IniCacheFind(&game.config.misc, "Misc", key);
    float number = fallback;
    return value && sscanf(value, format, &number) == 1 ? number : fallback;
}

/* The number over a unit whose spell struck critically. MiscData.txt has a color of its own for a spell's and a heal's
 * and one speed, life and fade for all critical strikes. */
static void spell_crit_text(edict_t const *caster, cstring_t name, float amount) {
    char text[24], key[48];
    edict_t *viewers[MAX_CLIENTS];
    snprintf(key, sizeof(key), "%sTextColor", name);
    if (!Stb_IniCacheFind(&game.config.misc, "Misc", key)) return;
    snprintf(text, sizeof(text), "%d!", (int)amount);
    miscText_t const tag = {
        .name = name, .text = text, .origin = G_UnitDrawPlace(caster), .fallback_height = RATING_TEXT_HEIGHT,
        .fallback_lifetime = crit_text_number("CriticalStrikeTextLifetime", "%f", 0.0f),
        .fallback_fade_start = crit_text_number("CriticalStrikeTextFadeStart", "%f", 0.0f),
        .fallback_velocity = { .y = crit_text_number("CriticalStrikeTextVelocity", "%*f,%f", 0.0f) },
    };
    G_MiscFloatingText(&tag, viewers, G_UnitTextViewers(caster, viewers));
}

/* A spell's number with its caster's ratings: the flat part first, as an item's damage goes in before a percentage. */
static float spell_amplified(edict_t const *caster, float amount, bool strikes, cstring_t text) {
    float const chance = strikes ? S_Rating(caster, RATING_SPELL_CRIT_CHANCE) : 0.0f;
    if (strikes) amount += S_Rating(caster, RATING_SPELL_AMP_FLAT);
    amount = MAX(0.0f, amount * (1.0f + S_Rating(caster, RATING_SPELL_AMP)));
    if (chance <= 0.0f || (float)(G_Rand() % 100) >= chance) return amount;
    amount *= MAX(1.0f, (crit_base("BaseSpellCritDamage") + S_Rating(caster, RATING_SPELL_CRIT_DAMAGE)) * 0.01f);
    spell_crit_text(caster, text, amount);
    return amount;
}

/* A tick of a buff's damage over time takes the percentage alone: three more points on every tick would outgrow the
 * spell, and the critical strike is the spell's, not each tick's. */
float S_RatedSpellDamage(edict_t const *caster, float damage, bool tick) {
    return has_ratings(caster) && damage > 0.0f ? spell_amplified(caster, damage, !tick, "CriticalStrikeSpell") : damage;
}

float S_RatedSpellHeal(edict_t const *caster, float amount) {
    return has_ratings(caster) && amount > 0.0f ? spell_amplified(caster, amount, true, "CriticalStrikeHeal") : amount;
}

/* `dealt` is the life the spell really took, as an attack's life steal reads it. */
void S_RatedSpellVamp(edict_t *caster, edict_t const *target, float dealt, bool tick) {
    if (!has_ratings(caster) || dealt <= 0.0f || caster == target || !caster->inuse || M_IsDead(caster)) return;
    float const heal = dealt * S_Rating(caster, RATING_SPELL_VAMP) +
                       (tick ? 0.0f : S_Rating(caster, RATING_SPELL_VAMP_FLAT));
    if (heal > 0.0f) G_AddHealth(caster, heal);
}
