#ifndef api_abilityfield_h
#define api_abilityfield_h

#include "g_local.h"
#include "api_unitfield.h"
#include "core/script_fields.h"
#include "jass/jass.h"

/* Reforged (1.31+) ability handles, and the field natives of abilities, items and units that read or change the object
 * tables' rows for one of them (core/script_fields.c). See docs/games/warcraft-3/object-fields.md. */

static uint32_t JassPushAbility(jass_t *j, edict_t const *owner, uint32_t code) {
    if (!code) return jass_pushnullhandle(j, "ability");
    jassAbility_t *const handle = jass_newhandle(j, sizeof(*handle), "ability");
    *handle = G_JassAbility(owner, code);
    return 1;
}

uint32_t BlzGetUnitAbility(jass_t *j) {
    edict_t *unit = jass_checkhandle(j, 1, "unit");
    uint32_t const code = (uint32_t)jass_checkinteger(j, 2);
    return JassPushAbility(j, unit, unit && G_UnitAbilityLevel(unit, code) ? code : 0);
}

/* One more in the row of a unit's abilities; answers whether it is the index-th. */
typedef struct { edict_t *unit; int32_t index; uint32_t seen[64], count, found; } abilitySearch_t;
static bool JassNextAbility(abilitySearch_t *s, uint32_t code) {
    if (!code || !G_UnitAbilityLevel(s->unit, code)) return false;
    FOR_LOOP(i, s->count) if (s->seen[i] == code) return false;
    if ((int32_t)s->count == s->index) return s->found = code, true;
    if (s->count < sizeof(s->seen) / sizeof(*s->seen)) s->seen[s->count++] = code;
    return false;
}

/* The index-th one a unit has: its type's own, those a script gave it, then a Hero's learnt ones. */
static uint32_t JassUnitAbilityAt(edict_t *unit, int32_t index) {
    abilitySearch_t search = { .unit = unit, .index = index };
    unitState_t const *const state = unit ? unit->unit_state : NULL;
    if (!state || index < 0) return 0;
    if (unit->data.UnitAbilities && unit->data.UnitAbilities->abilList) {
        PARSE_LIST(unit->data.UnitAbilities->abilList, name, parse_segment) {
            if (strlen(name) == 4 && JassNextAbility(&search, FS_SLKKey(name))) return search.found;
        }
    }
    FOR_LOOP(i, sizeof(state->overrides.added) / sizeof(*state->overrides.added))
        if (JassNextAbility(&search, state->overrides.added[i])) return search.found;
    FOR_LOOP(i, MAX_HERO_ABILITIES)
        if (state->ranks[i].level && JassNextAbility(&search, state->ranks[i].code)) return search.found;
    return 0;
}
uint32_t BlzGetUnitAbilityByIndex(jass_t *j) {
    edict_t *unit = jass_checkhandle(j, 1, "unit");
    return JassPushAbility(j, unit, JassUnitAbilityAt(unit, jass_checkinteger(j, 2)));
}

/* The item's ability of that code, or the index-th one when code is 0. */
static uint32_t JassItemAbility(edict_t const *item, uint32_t code, int32_t index) {
    cstring_t const abilities = item && G_IsItem(item) ? G_ItemAbilityList(item) : NULL;
    int32_t at = 0;
    if (!abilities) return 0;
    PARSE_LIST(abilities, name, parse_segment) {
        if (strlen(name) == 4 && (code ? FS_SLKKey(name) == code : at++ == index)) return FS_SLKKey(name);
    }
    return 0;
}
uint32_t BlzGetItemAbility(jass_t *j) {
    edict_t *item = jass_checkhandle(j, 1, "item");
    uint32_t const code = (uint32_t)jass_checkinteger(j, 2);
    return JassPushAbility(j, item, code ? JassItemAbility(item, code, 0) : 0);
}
uint32_t BlzGetItemAbilityByIndex(jass_t *j) {
    edict_t *item = jass_checkhandle(j, 1, "item");
    return JassPushAbility(j, item, JassItemAbility(item, 0, jass_checkinteger(j, 2)));
}

/* An item's list of abilities is a field of its row like any other. What its carrier had from it goes and comes back. */
static bool JassSetItemAbilities(edict_t *item, cstring_t list) {
    scriptValue_t const value = { .kind = FIELD_STRING, .text = list };
    G_ApplyCarriedItem(item, false);
    bool const done = G_SetRowField(item, MAKEFOURCC('i','a','b','i'), &value);
    G_ApplyCarriedItem(item, true);
    return done;
}
uint32_t BlzItemAddAbility(jass_t *j) {
    edict_t *item = jass_checkhandle(j, 1, "item");
    uint32_t const code = (uint32_t)jass_checkinteger(j, 2);
    char list[1024];
    if (!item || !G_IsItem(item) || !code || G_AbilityData(code)->id != code || JassItemAbility(item, code, 0))
        return jass_pushboolean(j, false);
    cstring_t const old = G_ItemAbilityList(item);
    snprintf(list, sizeof(list), "%s%s%s", old ? old : "", old ? "," : "", GetClassName(code));
    return jass_pushboolean(j, JassSetItemAbilities(item, list));
}
uint32_t BlzItemRemoveAbility(jass_t *j) {
    edict_t *item = jass_checkhandle(j, 1, "item");
    uint32_t const code = (uint32_t)jass_checkinteger(j, 2);
    char list[1024] = "";
    if (!code || !JassItemAbility(item, code, 0)) return jass_pushboolean(j, false);
    PARSE_LIST(G_ItemAbilityList(item), name, parse_segment) {
        if (strlen(name) == 4 && FS_SLKKey(name) == code) continue;
        if (*list) strlcat(list, ",", sizeof(list));
        strlcat(list, name, sizeof(list));
    }
    /* "_" is how the tables write an empty list; an empty text would ask the type's own again. */
    return jass_pushboolean(j, JassSetItemAbilities(item, *list ? list : "_"));
}

/* Levels count from 0 in these natives. `whole`: a field of the ability, not of its levels. */
static bool JassAbilityField(jass_t *j, cstring_t native, cstring_t type, bool whole, scriptValue_t *value, bool set) {
    jassAbility_t const *ability = jass_checkhandle(j, 1, "ability");
    uint32_t const *field = jass_checkhandle(j, 2, type);
    int32_t const level = whole ? 0 : MAX(0, jass_checkinteger(j, 3)) + 1;
    if (!ability || !field) return false;
    if (set ? G_SetAbilityField(ability, *field, level, value) : G_GetAbilityField(ability, *field, level, value))
        return true;
    return (!set || G_JassAbilityOwner(ability)) && JassUnitFieldUnsupported(native, *field);
}
#define ABILITY_FIELD(NAME, TYPE, WHOLE, KIND, MEMBER, EMPTY, PUSH, CHECK) \
uint32_t BlzGetAbility##NAME(jass_t *j) { \
    scriptValue_t value = { .kind = KIND, .MEMBER = EMPTY }; \
    JassAbilityField(j, "BlzGetAbility" #NAME, TYPE, WHOLE, &value, false); \
    return PUSH(j, value.MEMBER); \
} \
uint32_t BlzSetAbility##NAME(jass_t *j) { \
    scriptValue_t value = { .kind = KIND, .MEMBER = CHECK(j, (WHOLE) ? 3 : 4) }; \
    return jass_pushboolean(j, JassAbilityField(j, "BlzSetAbility" #NAME, TYPE, WHOLE, &value, true)); \
}
ABILITY_FIELD(IntegerField, "abilityintegerfield", true, FIELD_INTEGER, integer, 0, jass_pushinteger, jass_checkinteger)
ABILITY_FIELD(RealField, "abilityrealfield", true, FIELD_REAL, real, 0, jass_pushnumber, jass_checknumber)
ABILITY_FIELD(BooleanField, "abilitybooleanfield", true, FIELD_BOOLEAN, integer, 0, jass_pushboolean, jass_checkboolean)
ABILITY_FIELD(StringField, "abilitystringfield", true, FIELD_STRING, text, "", jass_pushstring, jass_checkstring)
ABILITY_FIELD(IntegerLevelField, "abilityintegerlevelfield", false, FIELD_INTEGER, integer, 0, jass_pushinteger, jass_checkinteger)
ABILITY_FIELD(RealLevelField, "abilityreallevelfield", false, FIELD_REAL, real, 0, jass_pushnumber, jass_checknumber)
ABILITY_FIELD(BooleanLevelField, "abilitybooleanlevelfield", false, FIELD_BOOLEAN, integer, 0, jass_pushboolean, jass_checkboolean)
ABILITY_FIELD(StringLevelField, "abilitystringlevelfield", false, FIELD_STRING, text, "", jass_pushstring, jass_checkstring)
#undef ABILITY_FIELD

/* What an item keeps beside its row. */
static bool JassItemIntegerField(edict_t *item, uint32_t field, int32_t *value, bool set) {
    bool const alpha = field == MAKEFOURCC('i','c','a','l');
    if (field == MAKEFOURCC('i','u','s','e')) {
        if (set) G_SetItemCharges(item, (uint32_t)MAX(0, *value));
        else *value = (int32_t)G_ItemCharges(item);
        return true;
    }
    if (field == MAKEFOURCC('i','h','p','c') || field == MAKEFOURCC('i','h','t','p')) {
        float *const life = field == MAKEFOURCC('i','h','p','c') ? &item->health.value : &item->health.max_value;
        if (!set) return *value = (int32_t)*life, true;
        *life = (float)MAX(1, *value);
        item->health.value = MIN(item->health.value, item->health.max_value);
        return true;
    }
    if (!alpha && field != MAKEFOURCC('i','c','l','r') && field != MAKEFOURCC('i','c','l','g') &&
        field != MAKEFOURCC('i','c','l','b')) return false;
    if (set) JassSetUnitTint(item, alpha ? 3 : field == MAKEFOURCC('i','c','l','r') ? 0
                                         : field == MAKEFOURCC('i','c','l','g') ? 1 : 2, *value);
    if (alpha && !set) *value = G_UnitHasFlag(item, UNIT_FLAG_VERTEX_COLOR_SET) ? item->vertex_color.a : 255;
    return alpha; /* the row has the others */
}
/* SetItemDroppable, SetItemPawnable and SetItemDropOnDeath hold a value of their own that goes before the row's. */
static bool JassItemBooleanField(edict_t *item, uint32_t field, int32_t *value, bool set) {
    item_t *const rec = G_ItemState(item);
    bool *has = NULL, *is = NULL;
    if (!rec) return false;
    if (field == MAKEFOURCC('i','d','r','o')) has = &rec->droppable_set, is = &rec->droppable;
    if (field == MAKEFOURCC('i','p','a','w')) has = &rec->pawnable_set, is = &rec->pawnable;
    if (field == MAKEFOURCC('i','d','r','p')) has = &rec->drop_on_death_set, is = &rec->drop_on_death;
    if (!has || (!set && !*has)) return false;
    if (set) *has = true, *is = *value != 0;
    else *value = *is;
    return true;
}
static bool JassItemField(edict_t *item, uint32_t field, scriptValue_t *value, bool set) {
    if (value->kind == FIELD_INTEGER && JassItemIntegerField(item, field, &value->integer, set)) return true;
    if (value->kind == FIELD_BOOLEAN && JassItemBooleanField(item, field, &value->integer, set)) return true;
    return set ? G_SetRowField(item, field, value) : G_GetRowField(item, field, value);
}

/* What a unit keeps beside its rows and api_unitfield.h does not cover. */
static bool JassUnitField(edict_t *unit, uint32_t field, scriptValue_t *value, bool set) {
    unitState_t *const state = unit->unit_state;
    if (value->kind == FIELD_INTEGER && JassUnitIntegerField(unit, field, &value->integer, set)) return true;
    if (value->kind == FIELD_REAL && JassUnitRealField(unit, field, &value->real, set)) return true;
    if (value->kind == FIELD_BOOLEAN && (field == MAKEFOURCC('u','r','a','i') || field == MAKEFOURCC('u','d','e','c'))) {
        /* Two halves of the Death Type. */
        int32_t const bit = field == MAKEFOURCC('u','r','a','i') ? UNIT_DEATH_TYPE_RAISE : UNIT_DEATH_TYPE_DECAY;
        scriptValue_t type = { .kind = FIELD_INTEGER };
        if (!G_GetRowField(unit, MAKEFOURCC('u','d','e','a'), &type)) return false;
        if (!set) return value->integer = (type.integer & bit) != 0, true;
        type.integer = value->integer ? type.integer | bit : type.integer & ~bit;
        return G_SetRowField(unit, MAKEFOURCC('u','d','e','a'), &type);
    }
    bool const name = field == MAKEFOURCC('u','n','a','m'), proper = field == MAKEFOURCC('u','p','r','o');
    if (value->kind == FIELD_STRING && (name || proper)) {
        cstring_t *const own = name ? &state->name : &state->proper_name;
        if (set) {
            if ((name || G_UnitIsHero(unit)) && *value->text) G_RenameUnit(unit, own, value->text);
            return true;
        }
        if (*own && **own) return value->text = *own, true;
    }
    return set ? G_SetRowField(unit, field, value) : G_GetRowField(unit, field, value);
}

/* The field of attack 2 where the constants name attack 1's. */
static uint32_t JassWeaponField(uint32_t field, int32_t index) {
    char id[4];
    memcpy(id, &field, 4);
    if (index == 1) {
        if (id[3] == '1') id[3] = '2';
        else if (id[2] == '1') id[2] = '2';
    }
    return FS_SLKKey(((char[5]){ id[0], id[1], id[2], id[3], 0 }));
}
static bool JassWeaponRowField(edict_t *unit, uint32_t field, int32_t index, scriptValue_t *value, bool set) {
    if (value->kind == FIELD_INTEGER && JassUnitWeaponIntegerField(unit, field, index, &value->integer, set)) return true;
    if (value->kind == FIELD_REAL && JassUnitWeaponRealField(unit, field, index, &value->real, set)) return true;
    if (index < 0 || index > 1) return false;
    if (field == MAKEFOURCC('u','a','e','n')) {
        scriptValue_t on = { .kind = FIELD_INTEGER };
        if (!G_GetRowField(unit, field, &on)) return false;
        if (!set) return value->integer = (on.integer >> index) & 1, true;
        on.integer = value->integer ? on.integer | 1 << index : on.integer & ~(1 << index);
        return G_SetRowField(unit, field, &on);
    }
    field = JassWeaponField(field, index);
    return set ? G_SetRowField(unit, field, value) : G_GetRowField(unit, field, value);
}

#define OBJECT_FIELD(OBJECT, NAME, TYPE, CHECKED, KIND, MEMBER, EMPTY, PUSH, CHECK, FIELD, LAST, ...) \
uint32_t BlzGet##OBJECT##NAME(jass_t *j) { \
    edict_t *const ent = CHECKED; \
    uint32_t const *field = jass_checkhandle(j, 2, TYPE); \
    scriptValue_t value = { .kind = KIND, .MEMBER = EMPTY }; \
    if (ent && field && !FIELD(ent, *field, __VA_ARGS__ &value, false)) \
        JassUnitFieldUnsupported("BlzGet" #OBJECT #NAME, *field); \
    return PUSH(j, value.MEMBER); \
} \
uint32_t BlzSet##OBJECT##NAME(jass_t *j) { \
    edict_t *const ent = CHECKED; \
    uint32_t const *field = jass_checkhandle(j, 2, TYPE); \
    scriptValue_t value = { .kind = KIND, .MEMBER = CHECK(j, LAST) }; \
    return jass_pushboolean(j, ent && field && (FIELD(ent, *field, __VA_ARGS__ &value, true) || \
                                                JassUnitFieldUnsupported("BlzSet" #OBJECT #NAME, *field))); \
}
static edict_t *JassCheckItem(jass_t *j, int arg) {
    edict_t *item = jass_checkhandle(j, arg, "item");
    return item && G_IsItem(item) ? item : NULL;
}
#define ITEM_FIELD(NAME, TYPE, KIND, MEMBER, EMPTY, PUSH, CHECK) \
    OBJECT_FIELD(Item, NAME, TYPE, JassCheckItem(j, 1), KIND, MEMBER, EMPTY, PUSH, CHECK, JassItemField, 3,)
ITEM_FIELD(IntegerField, "itemintegerfield", FIELD_INTEGER, integer, 0, jass_pushinteger, jass_checkinteger)
ITEM_FIELD(RealField, "itemrealfield", FIELD_REAL, real, 0, jass_pushnumber, jass_checknumber)
ITEM_FIELD(BooleanField, "itembooleanfield", FIELD_BOOLEAN, integer, 0, jass_pushboolean, jass_checkboolean)
ITEM_FIELD(StringField, "itemstringfield", FIELD_STRING, text, "", jass_pushstring, jass_checkstring)
#undef ITEM_FIELD
OBJECT_FIELD(Unit, BooleanField, "unitbooleanfield", JassCheckUnit(j, 1), FIELD_BOOLEAN, integer, 0, jass_pushboolean,
             jass_checkboolean, JassUnitField, 3,)
OBJECT_FIELD(Unit, IntegerField, "unitintegerfield", JassCheckUnit(j, 1), FIELD_INTEGER, integer, 0, jass_pushinteger,
             jass_checkinteger, JassUnitField, 3,)
OBJECT_FIELD(Unit, RealField, "unitrealfield", JassCheckUnit(j, 1), FIELD_REAL, real, 0, jass_pushnumber,
             jass_checknumber, JassUnitField, 3,)
OBJECT_FIELD(Unit, StringField, "unitstringfield", JassCheckUnit(j, 1), FIELD_STRING, text, "", jass_pushstring,
             jass_checkstring, JassUnitField, 3,)
#define WEAPON_INDEX jass_checkinteger(j, 3),
OBJECT_FIELD(Unit, WeaponIntegerField, "unitweaponintegerfield", JassCheckUnit(j, 1), FIELD_INTEGER, integer, 0,
             jass_pushinteger, jass_checkinteger, JassWeaponRowField, 4, WEAPON_INDEX)
OBJECT_FIELD(Unit, WeaponRealField, "unitweaponrealfield", JassCheckUnit(j, 1), FIELD_REAL, real, 0,
             jass_pushnumber, jass_checknumber, JassWeaponRowField, 4, WEAPON_INDEX)
OBJECT_FIELD(Unit, WeaponBooleanField, "unitweaponbooleanfield", JassCheckUnit(j, 1), FIELD_BOOLEAN, integer, 0,
             jass_pushboolean, jass_checkboolean, JassWeaponRowField, 4, WEAPON_INDEX)
OBJECT_FIELD(Unit, WeaponStringField, "unitweaponstringfield", JassCheckUnit(j, 1), FIELD_STRING, text, "",
             jass_pushstring, jass_checkstring, JassWeaponRowField, 4, WEAPON_INDEX)
#undef WEAPON_INDEX
#undef OBJECT_FIELD

#endif
