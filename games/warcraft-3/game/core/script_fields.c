/* script_fields.c -- the BlzSet...Field natives: what a script changes on one unit, one item, or one ability of either.
 * See docs/games/warcraft-3/object-fields.md. */
#include "script_fields.h"
#include "skills/s_skills.h"
#include "jass/jass.h"
#include "script/jass_ability_presentation.h"

/* One field as it was set, for the getters and the saves. */
typedef struct {
    uint32_t owner, born; /* the entity's number, and when it was made: numbers are used again */
    uint32_t code, field, level; /* code 0: a field of the entity's own rows */
    scriptValue_t value; /* its text is interned */
} fieldChange_t;

/* One level of one unit's or item's ability. */
typedef struct { uint32_t owner, born, code, level; abilityLevel_t row; } levelRow_t;
/* A row of an entity's own in place of the table's, whose size its place in edict_t.data tells. */
typedef struct { uint32_t owner, born; size_t place; void *row; } ownRow_t;

static struct {
    fieldChange_t *changes; uint32_t num_changes, max_changes;
    levelRow_t **levels; uint32_t num_levels, max_levels;
    ownRow_t *rows; uint32_t num_rows, max_rows;
    edict_t const *reader;
    bool asking; /* whether the reader has the ability: that must not ask here again */
} fields;
bool g_ability_fields_changed;

static bool live(uint32_t owner, uint32_t born) {
    return owner < (uint32_t)globals.num_edicts && g_edicts[owner].inuse && g_edicts[owner].spawn_time == born;
}

/* Room for one more, after those of entities that are gone. Each array's element starts with owner and born, or is a
 * pointer to one that does. */
static void *grow(void *list, uint32_t count, uint32_t *max, size_t size) {
    if (count < *max) return list;
    uint32_t const wanted = *max ? *max * 2 : 32;
    void *const more = realloc(list, wanted * size);
    if (more) *max = wanted;
    return more;
}

static void sweep(void) {
    uint32_t n = 0;
    FOR_LOOP(i, fields.num_changes)
        if (live(fields.changes[i].owner, fields.changes[i].born)) fields.changes[n++] = fields.changes[i];
    fields.num_changes = n, n = 0;
    FOR_LOOP(i, fields.num_levels) {
        if (live(fields.levels[i]->owner, fields.levels[i]->born)) fields.levels[n++] = fields.levels[i];
        else free(fields.levels[i]);
    }
    fields.num_levels = n, n = 0;
    FOR_LOOP(i, fields.num_rows) {
        if (live(fields.rows[i].owner, fields.rows[i].born)) fields.rows[n++] = fields.rows[i];
        else free(fields.rows[i].row);
    }
    fields.num_rows = n;
}

void G_ClearScriptFields(void) {
    FOR_LOOP(i, fields.num_levels) free(fields.levels[i]);
    FOR_LOOP(i, fields.num_rows) free(fields.rows[i].row);
    free(fields.changes), free(fields.levels), free(fields.rows);
    memset(&fields, 0, sizeof(fields));
    g_ability_fields_changed = false;
}

jassAbility_t G_JassAbility(edict_t const *owner, uint32_t code) {
    return MAKE(jassAbility_t, .code = code, .owner = owner ? (uint32_t)(owner - g_edicts) : 0,
                .born = owner ? owner->spawn_time : 0);
}

edict_t *G_JassAbilityOwner(jassAbility_t const *ability) {
    return ability && ability->owner && live(ability->owner, ability->born) ? g_edicts + ability->owner : NULL;
}

edict_t const *G_ReadAbilitiesAs(edict_t const *reader) {
    edict_t const *const was = fields.reader;
    fields.reader = reader;
    return was;
}

/* Everything that reads an ability's data passes here once a script has changed any. The one it reads for is known
 * while its orders, casts and thinks run. Beyond them (a tooltip, a victim's passive ability) the only one that has it
 * changed is taken, unless the reader has the ability himself. */
abilityLevel_t const *G_ChangedAbilityLevel(uint32_t code, uint32_t level) {
    abilityLevel_t const *others = NULL;
    uint32_t other = 0;
    bool several = false;
    level = MAX(1, level);
    if (fields.asking) return NULL;
    FOR_LOOP(i, fields.num_levels) {
        levelRow_t const *const r = fields.levels[i];
        if (r->code != code || !live(r->owner, r->born)) continue;
        edict_t const *const owner = g_edicts + r->owner;
        item_t const *const item = owner->targtype == TARG_ITEM ? G_ItemState(owner) : NULL;
        bool const mine = fields.reader && (owner == fields.reader || (item && item->carrier == fields.reader));
        if (r->level == level && mine) return &r->row;
        if (other && other != r->owner) several = true;
        other = r->owner;
        if (r->level == level) others = &r->row;
    }
    if (!others || several) return NULL;
    fields.asking = true;
    bool const has = fields.reader && fields.reader->unit_state && G_UnitAbilityLevel((edict_t *)fields.reader, code);
    fields.asking = false;
    return has ? NULL : others;
}

static fieldChange_t *find_change(uint32_t owner, uint32_t born, uint32_t code, uint32_t field, uint32_t level) {
    FOR_LOOP(i, fields.num_changes) {
        fieldChange_t *const c = fields.changes + i;
        if (c->owner == owner && c->born == born && c->code == code && c->field == field && c->level == level) return c;
    }
    return NULL;
}

static void keep_change(edict_t const *ent, uint32_t code, uint32_t field, uint32_t level, scriptValue_t const *value) {
    uint32_t const owner = (uint32_t)(ent - g_edicts);
    fieldChange_t *c = find_change(owner, ent->spawn_time, code, field, level);
    if (!c) {
        if (fields.num_changes == fields.max_changes) sweep();
        fieldChange_t *const list = grow(fields.changes, fields.num_changes, &fields.max_changes, sizeof(*c));
        if (!list) return;
        fields.changes = list, c = list + fields.num_changes++;
        *c = MAKE(fieldChange_t, .owner = owner, .born = ent->spawn_time, .code = code, .field = field, .level = level);
    }
    c->value = *value;
    if (value->kind == FIELD_STRING) c->value.text = G_InternAnimationName(value->text ? value->text : "");
}

static abilityLevel_t *own_level(edict_t const *ent, uint32_t code, uint32_t level) {
    uint32_t const owner = (uint32_t)(ent - g_edicts);
    FOR_LOOP(i, fields.num_levels) {
        levelRow_t *const r = fields.levels[i];
        if (r->owner == owner && r->born == ent->spawn_time && r->code == code && r->level == level) return &r->row;
    }
    levelRow_t **const list = grow(fields.levels, fields.num_levels, &fields.max_levels, sizeof(*list));
    if (!list) return NULL;
    fields.levels = list;
    levelRow_t *const made = malloc(sizeof(*made));
    if (!made) return NULL;
    *made = MAKE(levelRow_t, .owner = owner, .born = ent->spawn_time, .code = code, .level = level,
                 .row = *G_AuthoredAbilityLevel(code, level));
    list[fields.num_levels++] = made;
    return &made->row;
}

/* Texts and pictures are looked up by the ability alone, as the BlzSetAbility... natives of 1.29 have it: those of a
 * changed one are everybody's. */
static bool set_look(uint32_t code, uint32_t field, uint32_t level, scriptValue_t const *value) {
    static struct { char id[5]; abilityTextField_t text; } const texts[] = {
        { "atp1", ABILITY_TIP }, { "aub1", ABILITY_EXTENDED_TIP }, { "aut1", ABILITY_ACTIVE_TIP },
        { "auu1", ABILITY_ACTIVE_EXTENDED_TIP }, { "aret", ABILITY_RESEARCH_TIP },
        { "arut", ABILITY_RESEARCH_EXTENDED_TIP }, { "aart", ABILITY_ICON }, { "auar", ABILITY_ACTIVE_ICON },
    };
    static struct { char id[5]; abilityPositionField_t place; } const places[] = {
        { "abpx", ABILITY_POS_X }, { "abpy", ABILITY_POS_Y },
        { "aubx", ABILITY_ACTIVE_POS_X }, { "auby", ABILITY_ACTIVE_POS_Y },
    };
    FOR_LOOP(i, sizeof(texts) / sizeof(*texts)) {
        if (memcmp(texts[i].id, &field, 4) || value->kind != FIELD_STRING) continue;
        bool const icon = texts[i].text == ABILITY_ICON || texts[i].text == ABILITY_ACTIVE_ICON;
        G_SetAbilityTextOverride(code, icon ? 0 : (int32_t)level, texts[i].text, value->text);
        return true;
    }
    FOR_LOOP(i, sizeof(places) / sizeof(*places)) {
        if (memcmp(places[i].id, &field, 4) || value->kind != FIELD_INTEGER) continue;
        G_SetAbilityPositionOverride(code, places[i].place, value->integer);
        return true;
    }
    return false;
}

/* What a unit gains from the ability without using it, off before a change and on again after it. */
static void apply_passive(edict_t *ent, uint32_t code, bool on) {
    if (ent->targtype == TARG_ITEM) {
        G_ApplyCarriedItem(ent, on);
        return;
    }
    if (!ent->unit_state) return;
    abilityitem_t const item = S_AbilityItem(code);
    abilityCall_t const call = MAKE(abilityCall_t, .item = &item);
    if (item.ability) S_AbilityMessage(ent, on ? A_ENABLE : A_DISABLE, &call);
}

/* One without a button works from A_ENABLE on; turning one with a button off would end what it is doing. */
static bool has_passive(edict_t const *ent, uint32_t code) {
    if (ent->targtype == TARG_ITEM) return true;
    ability_t const *const ability = S_AbilityItem(code).ability;
    if (ability && !(ability->flags & (AB_COMMAND | AB_SPELL | AB_AUTOCAST))) return true;
    FOR_LOOP(i, ent->unit_state ? ent->unit_state->passive_count : 0)
        if (ent->unit_state->passive[i].code == code) return true;
    return false;
}

static bool change_level(edict_t *ent, uint32_t code, uint32_t field, uint32_t level, scriptValue_t const *value) {
    abilityLevel_t probe = *G_AuthoredAbilityLevel(code, level);
    if (!G_WriteAbilityRow(&probe, field, value)) return false;
    abilityLevel_t *const row = own_level(ent, code, level);
    if (!row) return false;
    scriptValue_t kept = *value;
    if (value->kind == FIELD_STRING) kept.text = G_InternAnimationName(value->text ? value->text : "");
    g_ability_fields_changed = true;
    return G_WriteAbilityRow(row, field, &kept);
}

bool G_SetAbilityField(jassAbility_t const *ability, uint32_t field, uint32_t level, scriptValue_t const *value) {
    edict_t *const ent = G_JassAbilityOwner(ability);
    if (!ent || level > 100) return false;
    uint32_t const code = ability->code;
    abilityLevel_t probe = *G_AuthoredAbilityLevel(code, MAX(1, level));
    bool const data = level && G_WriteAbilityRow(&probe, field, value);
    if (!data && !set_look(code, field, level, value) && !G_AbilityFieldKnown(field)) return false;
    keep_change(ent, code, field, level, value);
    if (data) {
        bool const passive = has_passive(ent, code);
        if (passive) apply_passive(ent, code, false);
        change_level(ent, code, field, level, value);
        if (passive) apply_passive(ent, code, true);
        /* These two have a place of their own on a unit, which the other natives write. */
        if (field == MAKEFOURCC('a','c','d','n') && ent->unit_state) S_SpellSetUnitCooldown(ent, code, level, value->real);
        if (field == MAKEFOURCC('a','m','c','s') && ent->unit_state) S_SpellSetUnitCost(ent, code, level, value->integer);
        if (ent->unit_state) S_AuraProviderOwnershipChanged(ent);
    }
    if (ent->unit_state) G_InvalidateUnitCommands(ent), G_InvalidateUnitInfoPanel(ent);
    return true;
}

bool G_GetAbilityField(jassAbility_t const *ability, uint32_t field, uint32_t level, scriptValue_t *out) {
    edict_t const *const ent = G_JassAbilityOwner(ability);
    fieldChange_t const *const c = ent ? find_change(ability->owner, ability->born, ability->code, field, level) : NULL;
    if (c && c->value.kind == out->kind) return *out = c->value, true;
    if (level && G_ReadAbilityRow(G_AuthoredAbilityLevel(ability->code, level), field, out)) return true;
    return G_ReadAbilityText(ability->code, field, level, out);
}

/* Words of the tables that scripts have numbers for (common.j). `bits`: a field may name several. */
typedef struct { char id[5]; bool bits; struct { cstring_t word; int32_t number; } words[14]; } fieldWords_t;
#define TARGET_WORDS { { "none", 1 }, { "ground", 2 }, { "air", 4 }, { "structure", 8 }, { "ward", 16 }, \
    { "item", 32 }, { "tree", 64 }, { "wall", 128 }, { "debris", 256 }, { "decoration", 512 }, { "bridge", 1024 } }
static fieldWords_t const field_words[] = {
    { "uarm", false, { { "Flesh", 1 }, { "Metal", 2 }, { "Wood", 3 }, { "Ethereal", 4 }, { "Stone", 5 } } },
    { "iarm", false, { { "Flesh", 1 }, { "Metal", 2 }, { "Wood", 3 }, { "Ethereal", 4 }, { "Stone", 5 } } },
    { "uhrt", false, { { "none", 1 }, { "always", 2 }, { "blight", 3 }, { "day", 4 }, { "night", 5 } } },
    { "upra", false, { { "STR", 1 }, { "INT", 2 }, { "AGI", 3 } } },
    { "umvt", false, { { "foot", 1 }, { "fly", 2 }, { "horse", 4 }, { "hover", 8 }, { "float", 16 }, { "amph", 32 },
                       { "unbuild", 64 } } },
    { "utyp", true, { { "giant", 1 }, { "undead", 2 }, { "summoned", 4 }, { "mechanical", 8 }, { "peon", 16 },
                      { "sapper", 32 }, { "townhall", 64 }, { "ancient", 128 }, { "neutral", 256 }, { "ward", 512 },
                      { "standon", 1024 }, { "tauren", 2048 } } },
    { "utar", true, TARGET_WORDS },
    { "ua1g", true, TARGET_WORDS }, { "ua2g", true, TARGET_WORDS }, { "ua1p", true, TARGET_WORDS },
    { "ua2p", true, TARGET_WORDS },
    { "upar", true, { { "unwalkable", 2 }, { "unflyable", 4 }, { "unbuildable", 8 }, { "unharvest", 16 },
                      { "blighted", 32 }, { "unfloat", 64 }, { "unamph", 128 }, { "unitemplacable", 256 } } },
};

static fieldWords_t const *words_of(uint32_t field) {
    FOR_LOOP(i, sizeof(field_words) / sizeof(*field_words))
        if (!memcmp(field_words[i].id, &field, 4)) return field_words + i;
    return NULL;
}

static int32_t number_of(fieldWords_t const *known, cstring_t text) {
    int32_t number = 0;
    if (!text) return 0;
    PARSE_LIST(text, word, parse_segment) {
        for (uint32_t i = 0; i < 14 && known->words[i].word; i++)
            if (!strcasecmp(known->words[i].word, word)) number |= known->words[i].number;
    }
    return number;
}

static cstring_t text_of(fieldWords_t const *known, int32_t number) {
    char text[160] = "";
    for (uint32_t i = 0; i < 14 && known->words[i].word; i++) {
        if (known->bits ? !(number & known->words[i].number) : number != known->words[i].number) continue;
        if (*text) strlcat(text, ",", sizeof(text));
        strlcat(text, known->words[i].word, sizeof(text));
    }
    return G_InternAnimationName(text);
}

bool G_GetRowField(edict_t *ent, uint32_t field, scriptValue_t *out) {
    unitMeta_t const *meta;
    uint8_t const *const at = ent ? G_RowField(ent, field, &meta) : NULL;
    fieldWords_t const *const known = words_of(field);
    if (!at) return false;
    cstring_t const text = meta->type == BZ_FIELD_CSTR ? *(cstring_t const *)at : NULL;
    if (out->kind == FIELD_STRING) return out->text = text ? text : "", meta->type == BZ_FIELD_CSTR;
    float real = 0.0f;
    if (meta->type == BZ_FIELD_FLOAT) real = *(float const *)at;
    else if (meta->type == BZ_FIELD_BOOL) real = *(bool const *)at;
    else if (meta->type != BZ_FIELD_CSTR) real = (float)*(int32_t const *)at;
    else if (known) real = (float)number_of(known, text);
    else if (text && field == MAKEFOURCC('i','c','i','d') && strlen(text) == 4) {
        out->integer = (int32_t)jass_rawcode_swap(FS_SLKKey(text));
        return true;
    } else if (text) real = (float)atof(text);
    out->real = isfinite(real) ? real : 0.0f;
    out->integer = out->kind == FIELD_BOOLEAN ? real != 0.0f : (int32_t)out->real;
    return true;
}

/* The entity's own copy of the row at that place of edict_t.data. */
static void *own_row(edict_t *ent, size_t place) {
    void const **const slot = (void const **)((uint8_t *)ent + place);
    size_t const size = G_RowSize(place);
    FOR_LOOP(i, fields.num_rows) if (fields.rows[i].row == *slot) return fields.rows[i].row;
    ownRow_t *const list = size && *slot ? grow(fields.rows, fields.num_rows, &fields.max_rows, sizeof(*list)) : NULL;
    if (!list) return NULL;
    fields.rows = list;
    void *const row = malloc(size);
    if (!row) return NULL;
    memcpy(row, *slot, size);
    list[fields.num_rows++] = MAKE(ownRow_t, .owner = (uint32_t)(ent - g_edicts), .born = ent->spawn_time, .place = place,
                                   .row = row);
    *slot = row;
    return row;
}

static bool write_row(edict_t *ent, uint32_t field, scriptValue_t const *value) {
    unitMeta_t const *meta;
    fieldWords_t const *const known = words_of(field);
    if (!G_RowField(ent, field, &meta)) return false;
    if (value->kind == FIELD_STRING && meta->type != BZ_FIELD_CSTR) return false;
    uint8_t *const row = own_row(ent, meta->row_offset);
    if (!row) return false;
    uint8_t *const at = row + meta->field_offset;
    float const real = value->kind == FIELD_REAL ? value->real : (float)value->integer;
    switch (meta->type) {
        case BZ_FIELD_FLOAT: *(float *)at = real; break;
        case BZ_FIELD_BOOL: *(bool *)at = real != 0.0f; break;
        case BZ_FIELD_U32: *(int32_t *)at = (int32_t)real; break;
        case BZ_FIELD_FOURCC: *(uint32_t *)at = jass_rawcode_swap((uint32_t)value->integer); break;
        case BZ_FIELD_CSTR:
            if (value->kind == FIELD_STRING) *(cstring_t *)at = G_InternAnimationName(value->text ? value->text : "");
            else if (known) *(cstring_t *)at = text_of(known, value->integer);
            else if (field == MAKEFOURCC('i','c','i','d'))
                *(cstring_t *)at = G_InternAnimationName(GetClassName(jass_rawcode_swap((uint32_t)value->integer)));
            else return false; /* a name no number stands for */
            break;
        default: return false;
    }
    return true;
}

/* What the entity took from its row when it was made. */
static void show_row(edict_t *ent, uint32_t field) {
    if (ent->targtype == TARG_ITEM) {
        ItemData_t const *const row = ent->data.ItemData;
        if (field == MAKEFOURCC('i','f','i','l')) ent->s.model = G_RegisterModel(G_ItemLook(ent)->file);
        if (field == MAKEFOURCC('i','s','c','a') && row->scale > 0) ent->s.scale = row->scale;
        return;
    }
    if (!ent->unit_state) return;
    if (field == MAKEFOURCC('u','a','1','m'))
        ent->unit_state->attack1.projectile.model = G_RegisterModel(ent->data.UnitProfile->attack[0].art);
    if (field == MAKEFOURCC('u','a','2','m'))
        ent->unit_state->attack2.projectile.model = G_RegisterModel(ent->data.UnitProfile->attack[1].art);
    if (field == MAKEFOURCC('u','s','h','u')) M_SetShadow(ent, G_UnitIsBuilding(ent->class_id));
    if (field == MAKEFOURCC('u','a','1','g') || field == MAKEFOURCC('u','a','2','g') ||
        field == MAKEFOURCC('u','a','1','p') || field == MAKEFOURCC('u','a','2','p')) {
        UnitWeapons_t *const row = own_row(ent, offsetof(edict_t, data.UnitWeapons));
        if (!row) return;
        G_ReadWeaponTargets(row, 1);
        ent->unit_state->attack1.targetsAllowed = (uint32_t)row->attack1.targetsAllowed;
        ent->unit_state->attack2.targetsAllowed = (uint32_t)row->attack2.targetsAllowed;
    }
}

bool G_SetRowField(edict_t *ent, uint32_t field, scriptValue_t const *value) {
    if (!ent || !ent->inuse || !write_row(ent, field, value)) return false;
    show_row(ent, field);
    keep_change(ent, 0, field, 0, value);
    if (ent->unit_state) G_InvalidateUnitInfoPanel(ent);
    return true;
}

/* Saves: the changes alone. The rows are made from them again. */
bool G_SaveScriptFields(FILE *f) {
    sweep();
    if (fwrite(&fields.num_changes, sizeof(uint32_t), 1, f) != 1) return false;
    FOR_LOOP(i, fields.num_changes) {
        fieldChange_t const *const c = fields.changes + i;
        uint32_t const kind = c->value.kind, size = c->value.text ? (uint32_t)strlen(c->value.text) : 0;
        uint32_t const head[] = { c->owner, c->born, c->code, c->field, c->level, kind, (uint32_t)c->value.integer, size };
        if (fwrite(head, sizeof(head), 1, f) != 1 || fwrite(&c->value.real, sizeof(float), 1, f) != 1) return false;
        if (size && fwrite(c->value.text, 1, size, f) != size) return false;
    }
    return true;
}

bool G_LoadScriptFields(FILE *f) {
    uint32_t count, head[8];
    G_ClearScriptFields();
    if (fread(&count, sizeof(count), 1, f) != 1 || count > 1u << 20) return false;
    FOR_LOOP(i, count) {
        char text[4096];
        scriptValue_t value = { 0 };
        if (fread(head, sizeof(head), 1, f) != 1 || fread(&value.real, sizeof(float), 1, f) != 1) return false;
        if (head[5] > FIELD_STRING || head[7] >= sizeof(text) || fread(text, 1, head[7], f) != head[7]) return false;
        text[head[7]] = '\0';
        value.kind = (scriptFieldKind_t)head[5], value.integer = (int32_t)head[6];
        if (value.kind == FIELD_STRING) value.text = text;
        if (!live(head[0], head[1])) continue;
        edict_t *const ent = g_edicts + head[0];
        keep_change(ent, head[2], head[3], head[4], &value);
        /* What a passive ability gives is in the save with its unit. */
        if (!head[2]) write_row(ent, head[3], &value), show_row(ent, head[3]);
        else if (!head[4] || !change_level(ent, head[2], head[3], head[4], &value)) set_look(head[2], head[3], head[4], &value);
    }
    return true;
}
