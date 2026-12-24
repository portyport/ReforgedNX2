/*
 * g_ability_map.c - a map's own ability texts (war3map.w3a, docs/editor/abilities.md): the profile fields World
 * Editor's Object Editor writes for an ability (its name, icons, tips, hotkeys, button positions, art, attachment
 * points, orders), which FindConfigValue returns before the profile files'. The numbers are g_metadata.c's
 * (G_SetMapAbilityOverrides). A field the map leaves alone is the base's: a custom ability's base ability's (the map's,
 * when it changes the base too), a changed standard ability's own from the profile files. Before this a custom ability
 * had no text at all, so its command button had no icon and the card left it out (Footmen Frenzy's Summon Skeletons).
 */
#include "g_local.h"

#define ABILITY_BASE_DEPTH 8 // custom abilities read through to their bases; World Editor bases a custom ability on a
                             // standard one, so 2 is the most a map makes; a deeper chain loops (a broken map, logged)
#define G(a, b, c, d) MAKEFOURCC(a, b, c, d)

/* How a profile key is held in the map's record: one modification, the "x,y" of two (Buttonpos is abpx and abpy),
 * or one value a level, which the key holds as a comma list (Tip="...","...",...). */
typedef enum {
    ABILITY_TEXT_ONE,
    ABILITY_TEXT_POS,
    ABILITY_TEXT_LEVELS,
} abilityTextKind_t;

/* A profile key the game asks an ability's texts by and the modification(s) that hold it. */
typedef struct {
    cstring_t key;
    uint32_t mod[2];
    abilityTextKind_t kind;
} abilityText_t;

/* AbilityMetaData.slk's Profile rows (1.29.2): its field, its ID, index 0 and 1 for a position's two, repeat for one a
 * level. Written out because RoC's archives have no AbilityMetaData.slk and RoC maps have a w3a too. A key matches
 * without case, as the profile files' do (the game asks ResearchArt, the files say Researchart). */
static abilityText_t const ability_texts[] = {
    { "Name", { G('a','n','a','m') }, ABILITY_TEXT_ONE },
    { "EditorSuffix", { G('a','n','s','f') }, ABILITY_TEXT_ONE },
    { "Buttonpos", { G('a','b','p','x'), G('a','b','p','y') }, ABILITY_TEXT_POS },
    { "UnButtonpos", { G('a','u','b','x'), G('a','u','b','y') }, ABILITY_TEXT_POS },
    { "Researchbuttonpos", { G('a','r','p','x'), G('a','r','p','y') }, ABILITY_TEXT_POS },
    { "Art", { G('a','a','r','t') }, ABILITY_TEXT_ONE },
    { "Unart", { G('a','u','a','r') }, ABILITY_TEXT_ONE },
    { "ResearchArt", { G('a','r','a','r') }, ABILITY_TEXT_ONE },
    { "CasterArt", { G('a','c','a','t') }, ABILITY_TEXT_ONE },
    { "TargetArt", { G('a','t','a','t') }, ABILITY_TEXT_ONE },
    { "SpecialArt", { G('a','s','a','t') }, ABILITY_TEXT_ONE },
    { "EffectArt", { G('a','e','a','t') }, ABILITY_TEXT_ONE },
    { "Areaeffectart", { G('a','a','e','a') }, ABILITY_TEXT_ONE },
    { "LightningEffect", { G('a','l','i','g') }, ABILITY_TEXT_ONE },
    { "Missileart", { G('a','m','a','t') }, ABILITY_TEXT_ONE },
    { "Missilespeed", { G('a','m','s','p') }, ABILITY_TEXT_ONE },
    { "Missilearc", { G('a','m','a','c') }, ABILITY_TEXT_ONE },
    { "MissileHoming", { G('a','m','h','o') }, ABILITY_TEXT_ONE },
    { "Targetattachcount", { G('a','t','a','c') }, ABILITY_TEXT_ONE },
    { "Targetattach", { G('a','t','a','0') }, ABILITY_TEXT_ONE },
    { "Targetattach1", { G('a','t','a','1') }, ABILITY_TEXT_ONE },
    { "Targetattach2", { G('a','t','a','2') }, ABILITY_TEXT_ONE },
    { "Targetattach3", { G('a','t','a','3') }, ABILITY_TEXT_ONE },
    { "Targetattach4", { G('a','t','a','4') }, ABILITY_TEXT_ONE },
    { "Targetattach5", { G('a','t','a','5') }, ABILITY_TEXT_ONE },
    { "Casterattachcount", { G('a','c','a','c') }, ABILITY_TEXT_ONE },
    { "Casterattach", { G('a','c','a','p') }, ABILITY_TEXT_ONE },
    { "Casterattach1", { G('a','c','a','1') }, ABILITY_TEXT_ONE },
    { "Specialattach", { G('a','s','p','t') }, ABILITY_TEXT_ONE },
    { "Animnames", { G('a','a','n','i') }, ABILITY_TEXT_ONE },
    { "Tip", { G('a','t','p','1') }, ABILITY_TEXT_LEVELS },
    { "Untip", { G('a','u','t','1') }, ABILITY_TEXT_LEVELS },
    { "Ubertip", { G('a','u','b','1') }, ABILITY_TEXT_LEVELS },
    { "Unubertip", { G('a','u','u','1') }, ABILITY_TEXT_LEVELS },
    { "Researchtip", { G('a','r','e','t') }, ABILITY_TEXT_ONE },
    { "Researchubertip", { G('a','r','u','t') }, ABILITY_TEXT_ONE },
    { "Researchhotkey", { G('a','r','h','k') }, ABILITY_TEXT_ONE },
    { "Hotkey", { G('a','h','k','y') }, ABILITY_TEXT_ONE },
    { "Unhotkey", { G('a','u','h','k') }, ABILITY_TEXT_ONE },
    { "Requires", { G('a','r','e','q') }, ABILITY_TEXT_ONE },
    { "Requiresamount", { G('a','r','q','a') }, ABILITY_TEXT_ONE },
    { "Order", { G('a','o','r','d') }, ABILITY_TEXT_ONE },
    { "Unorder", { G('a','o','r','u') }, ABILITY_TEXT_ONE },
    { "Orderon", { G('a','o','r','o') }, ABILITY_TEXT_ONE },
    { "Orderoff", { G('a','o','r','f') }, ABILITY_TEXT_ONE },
    { "Effectsound", { G('a','e','f','s') }, ABILITY_TEXT_ONE },
    { "Effectsoundlooped", { G('a','e','f','l') }, ABILITY_TEXT_ONE },
};

/* One ability of the map: its id, its base (its own id for a standard ability the map changes), the map's record, and
 * the texts composed from it (a number, a position, a list) the first time they are asked, kept until the map goes.
 * Sorted by id: FindConfigValue asks for every object's texts. */
typedef struct {
    uint32_t id, base;
    bool custom;
    unitData_t const *record;
    char *texts[sizeof(ability_texts) / sizeof(*ability_texts)];
} mapAbilityText_t;

static mapAbilityText_t *map_ability_texts;
static uint32_t map_ability_text_count;
static uint32_t map_ability_asking; /* the standard ability whose own profile text is being read: the map's is not */
static uint32_t map_ability_depth;  /* bases being read through, against a map whose bases loop */

static int CompareMapAbilityText(void const *a, void const *b) {
    uint32_t const x = ((mapAbilityText_t const *)a)->id, y = ((mapAbilityText_t const *)b)->id;
    return x < y ? -1 : x > y;
}

static mapAbilityText_t *FindMapAbilityText(uint32_t id) {
    mapAbilityText_t const key = { .id = id };
    return bsearch(&key, map_ability_texts, map_ability_text_count, sizeof(key), CompareMapAbilityText);
}

/* The map's abilities with texts to answer, from its object data; NULL lets them go. G_SetMapAbilityOverrides calls
 * it first, so the Order it asks of a map's ability while it finds the ability's mechanics is the map's. */
void G_SetMapAbilityTexts(mapInfo_t const *info) {
    FOR_LOOP(i, map_ability_text_count) FOR_LOOP(t, sizeof(ability_texts) / sizeof(*ability_texts))
        free(map_ability_texts[i].texts[t]);
    free(map_ability_texts), map_ability_texts = NULL, map_ability_text_count = 0;
    uint32_t const n = info ? info->num_originalAbilities + info->num_userCreatedAbilities : 0;
    if (!n) return;
    if (!(map_ability_texts = calloc(n, sizeof(*map_ability_texts)))) {
        fprintf(stderr, "G_SetMapAbilityTexts: could not allocate %u map abilities\n", (unsigned)n);
        return;
    }
    FOR_LOOP(i, n) {
        bool const custom = i >= info->num_originalAbilities;
        unitData_t const *r = custom ? &info->userCreatedAbilities[i - info->num_originalAbilities] : &info->originalAbilities[i];
        map_ability_texts[i] = MAKE(mapAbilityText_t, .id = custom ? r->newUnitID : r->originalUnitID,
                                    .base = r->originalUnitID, .custom = custom, .record = r);
    }
    map_ability_text_count = n;
    qsort(map_ability_texts, n, sizeof(*map_ability_texts), CompareMapAbilityText);
}

/* The base's value of a profile key: a custom ability's base's, a changed standard ability's own from the profile
 * files. find is FindConfigValue for a key read as it is, G_DataConfigValue for one composed with the map's edits:
 * the composition is kept for every player, so the player's own CustomKeys.txt must not be in it. */
static cstring_t AbilityBaseText(mapAbilityText_t const *a, cstring_t key, cstring_t (*find)(cstring_t, cstring_t)) {
    char code[5] = { 0 };
    uint32_t const was = map_ability_asking;
    cstring_t value;
    if (map_ability_depth >= ABILITY_BASE_DEPTH) {
        fprintf(stderr, "G_MapAbilityText: %.4s's bases loop; %s is left unset\n", (char const *)&a->id, key);
        return NULL;
    }
    memcpy(code, &a->base, 4);
    /* Custom abilities inherit from a custom-to-custom parent if any, else the stock base (skipping
     * originalAbilities edits on the base, matching retail 1.29.2, #2825). */
    mapAbilityText_t const *parent = FindMapAbilityText(a->base);
    if (a->base == a->id || !parent || !parent->custom) map_ability_asking = a->base;
    map_ability_depth++, value = find(code, key), map_ability_depth--;
    map_ability_asking = was;
    return value;
}

/* A text the map sets, composed into the ability's texts[t] unless it is the map's own string; NULL when it sets
 * none. A string is resolved through war3map.wts, as the profile files never hold a TRIGSTR. */
static cstring_t AbilityTextValue(mapAbilityText_t *a, uint32_t t) {
    abilityText_t const *text = &ability_texts[t];
    mapText_t compose = { .record = a->record, .id = a->id, .mod = { text->mod[0], text->mod[1] }, .key = text->key };
    unitModification_t const *mod;
    char number[32];
    if (a->texts[t]) return a->texts[t];
    mod = G_MapObjectMod(a->record, text->mod[0], -1);
    if (text->kind == ABILITY_TEXT_POS) {
        if (!mod && !G_MapObjectMod(a->record, text->mod[1], -1)) return NULL;
        compose.base = AbilityBaseText(a, text->key, G_DataConfigValue);
        G_MapPosText(&compose, number, sizeof(number));
    } else if (text->kind == ABILITY_TEXT_LEVELS) {
        if (!mod) return NULL;
        compose.levels = (uint32_t)MAX(1, G_AbilityData(a->id)->levels), compose.base = AbilityBaseText(a, text->key, G_DataConfigValue);
        return G_MapLevelList(&compose, &a->texts[t]);
    } else if (!mod) return NULL;
    else if (UnitModificationString(mod)) return G_LevelString((cstring_t)mod->data);
    else if (mod->type == mod_int) snprintf(number, sizeof(number), "%d", (int)*(int32_t const *)mod->data);
    else if (mod->type == mod_real || mod->type == mod_unreal)
        snprintf(number, sizeof(number), "%g", (double)*(float const *)mod->data);
    else if (mod->type == mod_bool) snprintf(number, sizeof(number), "%d", (int)*(uint8_t const *)mod->data);
    else snprintf(number, sizeof(number), "%c", *(char const *)mod->data); /* mod_char, one byte */
    if (!(a->texts[t] = strdup(number)))
        fprintf(stderr, "G_MapAbilityText: out of memory for %.4s's %s\n", (char const *)&a->id, text->key);
    return a->texts[t];
}

/* A profile text of one of the map's abilities, as FindConfigValue is asked for it; NULL for any other object, and
 * for a standard ability's field the map leaves alone (the profile files have it). Any key of a custom ability the map
 * leaves alone, one World Editor does not show included, is its base's, as World Editor copies the base. */
cstring_t G_MapAbilityText(cstring_t category, cstring_t field) {
    uint32_t id;
    mapAbilityText_t *a;
    cstring_t value = NULL;
    if (!map_ability_text_count || !category || !field || strlen(category) != sizeof(id)) return NULL;
    memcpy(&id, category, sizeof(id));
    if (id == map_ability_asking || !(a = FindMapAbilityText(id))) return NULL;
    FOR_LOOP(t, sizeof(ability_texts) / sizeof(*ability_texts))
        if (!strcasecmp(field, ability_texts[t].key)) { value = AbilityTextValue(a, t); break; }
    return value || a->base == id ? value : AbilityBaseText(a, field, FindConfigValue);
}
