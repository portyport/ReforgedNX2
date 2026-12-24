/*
 * s_aura_art.c -- what an aura shows: its ability's Targetart on the unit that carries it, its buff's Targetart on every
 * other unit it helps, and the buff scripts and the info panel read (docs/games/warcraft-3/aura-targets-and-overlays.md).
 *
 * Fix (#3108): seven hero auras had an array and a call each, so Command Aura, War Drums, Slow Aura and the Aura of
 * Blight's carrier had none and showed nothing, and an aura from a held item had no ground pattern. One table now
 * names every family of AbilityData, and the carrier's art comes from the same snapshot that gives the bonus.
 */
#include "s_hero_aura.h"
#include "skills/s_timed_aura.h"

enum {
    AURA_ART_ENEMY = 1 << 0,     /* helps nobody: it is on the source's enemies, and its buff is a negative one */
    AURA_ART_BUFF_ONLY = 1 << 1, /* a buff without art shows nothing, never the ability's ground pattern */
};

/* Every family, by auraOwnedSlot_t; the regeneration ones, before AURA_TIMED_FIRST, show a buff only on a unit that needs
 * what they give. roc_buff stands in where RoC's AbilityData has no BuffID column; a map's own BuffID still wins. */
static struct {
    uint32_t base, roc_buff, flags;
} const aura_art[AURA_OWNED_COUNT] = {
    [AURA_OWNED_LIFE_ORC] = { ID_REGEN_LIFE_ORC },
    [AURA_OWNED_LIFE_BLIGHT] = { ID_REGEN_LIFE_BLIGHT },
    [AURA_OWNED_MANA] = { ID_REGEN_MANA },
    [AURA_OWNED_DEVOTION] = { ID_DEVOTION_AURA, MAKEFOURCC('B','H','a','d') },
    [AURA_OWNED_UNHOLY] = { ID_UNHOLY_AURA, MAKEFOURCC('B','U','a','u') },
    [AURA_OWNED_BRILLIANCE] = { ID_BRILLIANCE, MAKEFOURCC('B','H','a','b') },
    [AURA_OWNED_ENDURANCE] = { ID_ENDURANCE_AURA, MAKEFOURCC('B','O','a','e'), AURA_ART_BUFF_ONLY },
    [AURA_OWNED_VAMPIRIC] = { ID_VAMPIRIC_AURA, MAKEFOURCC('B','U','a','v') },
    [AURA_OWNED_TRUESHOT] = { ID_TRUESHOT_AURA, MAKEFOURCC('B','E','a','r') },
    [AURA_OWNED_THORNS] = { ID_THORNS_AURA, MAKEFOURCC('B','E','a','h') },
    [AURA_OWNED_COMMAND] = { ID_COMMAND_AURA, MAKEFOURCC('B','O','a','c'), AURA_ART_BUFF_ONLY },
    [AURA_OWNED_WAR_DRUMS] = { ID_WAR_DRUMS, MAKEFOURCC('B','a','k','b'), AURA_ART_BUFF_ONLY },
    [AURA_OWNED_SLOW] = { ID_SLOW_AURA, MAKEFOURCC('B','a','s','l'), AURA_ART_BUFF_ONLY | AURA_ART_ENEMY },
};

/* One unit's aura art and buffs. The effects are found again from the edicts by every scan (S_AuraArtBind), so a saved
 * game needs none of this. */
typedef struct {
    edict_t *source[AURA_OWNED_COUNT];    /* the carrier's ground pattern: its own ability's Targetart */
    edict_t *recipient[AURA_OWNED_COUNT]; /* the buff's Targetart */
} auraArtRow_t;

static auraArtRow_t aura_art_rows[MAX_ENTITIES];
static bool aura_art_bound[MAX_ENTITIES]; /* the row holds a pointer, so S_AuraArtUnbind has to clear it */
/* Aura of Blight's buff, and the edict lifetime (edict_t.serial) it was written for: a unit in a recycled slot read the
 * freed unit's until its own first update, which scripts now see (#1840). */
static struct {
    uint32_t buff, serial;
} blight_buffs[MAX_ENTITIES];
static uint16_t timed_aura_visual_mask[MAX_ENTITIES]; /* the families of s_timed_aura.c the unit's art shows */

void S_AuraArtForget(void) {
    memset(blight_buffs, 0, sizeof(blight_buffs));
    memset(timed_aura_visual_mask, 0, sizeof(timed_aura_visual_mask));
}

void S_AuraArtReset(void) {
    S_AuraArtForget();
    memset(aura_art_rows, 0, sizeof(aura_art_rows));
    memset(aura_art_bound, 0, sizeof(aura_art_bound));
}

void S_AuraArtUnbind(uint32_t rows) {
    FOR_LOOP(i, rows) {
        if (!aura_art_bound[i]) continue;
        memset(aura_art_rows + i, 0, sizeof(aura_art_rows[i]));
        aura_art_bound[i] = false;
    }
}

#ifdef BZ_TESTS
size_t S_TestAuraArtCopy(void *to) {
    if (to) memcpy(to, aura_art_rows, sizeof(aura_art_rows));
    return sizeof(aura_art_rows);
}
#endif

/* The family an aura effect's summon_ability names, AURA_OWNED_COUNT for none. */
static auraOwnedSlot_t aura_art_slot(uint32_t code) {
    FOR_LOOP(slot, code ? AURA_OWNED_COUNT : 0) if (aura_art[slot].base == code) return (auraOwnedSlot_t)slot;
    return AURA_OWNED_COUNT;
}

bool S_IsAuraArtCode(uint32_t code) { return aura_art_slot(code) != AURA_OWNED_COUNT; }

static bool aura_art_is(edict_t const *effect, edict_t const *unit, uint32_t base) {
    return effect && effect->inuse && effect->owner == unit && effect->goalentity == unit &&
           effect->summon_ability == base;
}

/* Binds one in-use aura effect edict to its owner's row; the first effect in edict order wins. The saved role tells the
 * two apart: the current alias or art can change or disappear, and a custom ground pattern must not become an orphaned
 * glow. A regeneration glow carries no role. */
void S_AuraArtBind(edict_t *effect) {
    auraOwnedSlot_t const slot = aura_art_slot(effect->summon_ability);
    edict_t **bound;
    if (slot == AURA_OWNED_COUNT || !effect->owner || effect->owner->s.number >= MAX_ENTITIES ||
        effect->goalentity != effect->owner) return;
    if (effect->aura_effect_role == AURA_EFFECT_SOURCE)
        bound = &aura_art_rows[effect->owner->s.number].source[slot];
    else if (effect->aura_effect_role == AURA_EFFECT_RECIPIENT || slot < AURA_TIMED_FIRST)
        bound = &aura_art_rows[effect->owner->s.number].recipient[slot];
    else
        return;
    if (*bound) return;
    *bound = effect;
    aura_art_bound[effect->owner->s.number] = true;
}

/* Keeps the one effect `bound` of `unit` at the Targetart of `code`: none for code 0 or an empty field. Effect edicts
 * are not summoned units; summon_ability is the lifecycle tag that survives a save. Returns a new effect, else NULL. */
static edict_t *aura_art_sync(edict_t *unit, edict_t **bound, uint32_t base, uint32_t code) {
    cstring_t const art = code ? G_AbilityEffectArt(code, WC3_EFFECT_TARGET, 0) : NULL;
    uint32_t const model = art && *art ? (uint32_t)G_RegisterModel(art) : 0;
    bool const keep = aura_art_is(*bound, unit, base);
    edict_t *effect;
    if (keep && model && (uint32_t)(*bound)->s.model == model) return NULL;
    if (keep) G_DestroyEffect(*bound);
    *bound = NULL;
    effect = model ? G_SpawnOwnedAbilityEffectTarget(unit, code, WC3_EFFECT_TARGET, 0, unit, NULL) : NULL;
    if (!effect) return NULL;
    effect->summon_ability = base;
    *bound = effect;
    aura_art_bound[unit->s.number] = true;
    return effect;
}

static bool aura_buff_blank(cstring_t buff_id) {
    return !buff_id || !*buff_id || !strcmp(buff_id, "-") || !strcmp(buff_id, "_");
}

/* The buff that a family's help puts on the unit, 0 without. */
static uint32_t aura_help_buff(timedAuraEffect_t const *help, auraOwnedSlot_t slot) {
    uint32_t const base = aura_art[slot].base;
    if (!help) return 0;
    cstring_t buff_id = G_AbilityLevel(help->alias, help->rank)->buffID;
    if (aura_buff_blank(buff_id) && help->alias != base) buff_id = G_AbilityLevel(base, help->rank)->buffID;
    uint32_t const buff = S_AuraBuffCode(buff_id);
#if BZ_COMPAT_WORKAROUNDS
    if (!buff) return aura_art[slot].roc_buff;
#endif
    return buff;
}

static uint32_t aura_buff(edict_t *unit, auraOwnedSlot_t slot) {
    return aura_help_buff(S_TimedAuraEffect(unit, slot), slot);
}

bool S_TimedAuraArtStale(edict_t *unit) { return S_TimedAuraMask(unit) != timed_aura_visual_mask[unit->s.number]; }

/* The glow and the ground pattern of one family. 1.29.2 puts the buff's art on everyone the aura helps but a carrier of
 * the same family, whichever source helps it: that one wears its ability's Targetart alone and still has the buff
 * (input-aura-each-art.j, s3 and s6). Ours drew both on the carrier. */
static void aura_art_show(edict_t *unit, auraOwnedSlot_t slot, auraAbilityRef_t own) {
    auraArtRow_t *row = aura_art_rows + unit->s.number;
    timedAuraEffect_t const *help = own.alias ? NULL : S_TimedAuraEffect(unit, slot);
    uint32_t const base = aura_art[slot].base;
    uint32_t glow = aura_help_buff(help, slot);
    edict_t *effect;
    if (help && !(aura_art[slot].flags & AURA_ART_BUFF_ONLY)) {
        cstring_t const art = glow ? G_AbilityEffectArt(glow, WC3_EFFECT_TARGET, 0) : NULL;
        if (!art || !*art) glow = help->alias;
    }
    effect = aura_art_sync(unit, &row->recipient[slot], base, glow);
    if (effect) effect->aura_effect_role = AURA_EFFECT_RECIPIENT;
    effect = aura_art_sync(unit, &row->source[slot], base, S_AuraUnitActive(unit) ? own.alias : 0);
    if (effect) effect->aura_effect_role = AURA_EFFECT_SOURCE;
}

static void aura_art_update(edict_t *unit) {
    auraAbilityRef_t own[AURA_OWNED_COUNT] = {0};
    uint32_t count, scan;
    auraProvider_t const *carriers = S_AuraProviders(&count, &scan);
    uint16_t const mask = (uint16_t)S_TimedAuraMask(unit);
    edict_t *effect;

    FOR_LOOP(i, count) if (carriers[i].source == unit) memcpy(own, carriers[i].owned, sizeof(own));
    for (uint32_t slot = AURA_TIMED_FIRST; slot < AURA_OWNED_COUNT; slot++) aura_art_show(unit, slot, own[slot]);
    /* Aura of Blight is the one regeneration aura whose ability has a Targetart: the Obsidian Statue's pink cloud. */
    effect = aura_art_sync(unit, &aura_art_rows[unit->s.number].source[AURA_OWNED_LIFE_BLIGHT], ID_REGEN_LIFE_BLIGHT,
                           S_AuraUnitActive(unit) ? own[AURA_OWNED_LIFE_BLIGHT].alias : 0);
    if (effect) effect->aura_effect_role = AURA_EFFECT_SOURCE;
    if (mask != timed_aura_visual_mask[unit->s.number]) G_InvalidateUnitInfoPanel(unit);
    timed_aura_visual_mask[unit->s.number] = mask;
}

void S_UpdateHeroAuraEffects(edict_t *unit) {
    if (unit && unit->inuse && unit->s.number < MAX_ENTITIES) aura_art_update(unit);
}

static void blight_buff_set(edict_t *unit, uint32_t buff) {
    uint32_t const n = unit->s.number;
    if (blight_buffs[n].buff == buff && blight_buffs[n].serial == unit->serial) return;
    blight_buffs[n].buff = buff, blight_buffs[n].serial = unit->serial;
    G_InvalidateUnitInfoPanel(unit);
}

/* One regeneration family's glow, on a unit short of the life or mana it gives. */
static void regen_art_show(edict_t *unit, auraOwnedSlot_t slot) {
    regenerationAuraInfo_t const *info = S_RegenAuraInfo(unit, slot);
    edictStat_t const *stat = slot == AURA_OWNED_MANA ? &unit->mana : &unit->health;
    bool const needs = stat->max_value > 0.0f && stat->value < stat->max_value &&
        (slot == AURA_OWNED_MANA || stat->value > 0.0f);
    uint32_t code = needs ? info->buff : 0;
    cstring_t const art = code ? G_AbilityEffectArt(code, WC3_EFFECT_TARGET, 0) : NULL;
    edict_t *effect;

    if (slot == AURA_OWNED_LIFE_BLIGHT) blight_buff_set(unit, code);
    /* Buff rows may carry only the icon while the alias owns Targetart. Keep the authored buff presentation when
     * present, then fall back to the ability alias so a valid aura cannot become visually silent. Aura of Blight's own
     * Targetart is its carrier's. */
    if (needs && (!art || !*art)) code = slot == AURA_OWNED_LIFE_BLIGHT ? 0 : info->alias;
    effect = aura_art_sync(unit, &aura_art_rows[unit->s.number].recipient[slot], aura_art[slot].base, code);
    if (!effect) return;
    /* Regeneration bypasses the status art path, leaving both fountains silent while restoring units. */
    effect->s.sound = (uint16_t)G_AbilityEffectSoundIndex(code, true);
    if (effect->s.sound) effect->s.flags |= G_AbilityLoopSoundFlags(code);
}

void S_UpdateRegenerationAuraEffects(edict_t *unit) {
    FOR_LOOP(slot, AURA_TIMED_FIRST) regen_art_show(unit, (auraOwnedSlot_t)slot);
}

/* Aura presentation is an ability-owned periodic update; a dead unit drops all of it at once. */
void S_AuraArtUnitDied(edict_t *unit) {
    uint32_t const n = unit->s.number;
    S_ForgetTimedAuras(unit);
    FOR_LOOP(slot, AURA_OWNED_COUNT) {
        edict_t *const effects[] = { aura_art_rows[n].source[slot], aura_art_rows[n].recipient[slot] };
        FOR_LOOP(i, 2)
            if (effects[i] && effects[i]->inuse && effects[i]->owner == unit && effects[i]->goalentity == unit)
                G_DestroyEffect(effects[i]);
    }
    memset(aura_art_rows + n, 0, sizeof(aura_art_rows[n]));
    blight_buffs[n].buff = 0;
    aura_art_bound[n] = false;
}

uint32_t S_BrillianceAuraBuff(edict_t *unit) { return aura_buff(unit, AURA_OWNED_BRILLIANCE); }
uint32_t S_DevotionAuraBuff(edict_t *unit) { return aura_buff(unit, AURA_OWNED_DEVOTION); }
uint32_t S_UnholyAuraBuff(edict_t *unit) { return aura_buff(unit, AURA_OWNED_UNHOLY); }
uint32_t S_EnduranceAuraBuff(edict_t *unit) { return aura_buff(unit, AURA_OWNED_ENDURANCE); }
uint32_t S_VampiricAuraBuff(edict_t *unit) { return aura_buff(unit, AURA_OWNED_VAMPIRIC); }
uint32_t S_ThornsAuraBuff(edict_t *unit) { return aura_buff(unit, AURA_OWNED_THORNS); }
uint32_t S_TrueshotAuraBuff(edict_t *unit) { return aura_buff(unit, AURA_OWNED_TRUESHOT); }
uint32_t S_CommandAuraBuff(edict_t *unit) { return aura_buff(unit, AURA_OWNED_COMMAND); }
uint32_t S_WarDrumsAuraBuff(edict_t *unit) { return aura_buff(unit, AURA_OWNED_WAR_DRUMS); }
uint32_t S_SlowAuraBuff(edict_t *unit) { return aura_buff(unit, AURA_OWNED_SLOW); }
uint32_t S_BlightAuraBuff(edict_t *unit) {
    if (!unit || unit->s.number >= MAX_ENTITIES || blight_buffs[unit->s.number].serial != unit->serial) return 0;
    return blight_buffs[unit->s.number].buff;
}

/* #2044: removing just the icon left the stat bonus live. Ends what each visible family of that side gives. */
void S_RemoveAuraBuffs(edict_t *unit, bool positive) {
    uint32_t slots = 0;
    if (!unit || !unit->inuse || !S_CountAuraBuffs(unit, positive)) return;
    for (uint32_t slot = AURA_TIMED_FIRST; slot < AURA_OWNED_COUNT; slot++)
        if (!(aura_art[slot].flags & AURA_ART_ENEMY) == positive && aura_buff(unit, slot)) slots |= 1u << slot;
    S_RemoveTimedAuras(unit, slots);
    if (positive && S_BlightAuraBuff(unit)) {
        S_RemoveBlightAura(unit);
        regen_art_show(unit, AURA_OWNED_LIFE_BLIGHT);
    }
    aura_art_update(unit);
}
