#ifndef script_fields_h
#define script_fields_h

#include "g_local.h"

/* What a script set with the BlzSet...Field natives on one unit, one item, or one ability of either: the rows of the
 * object tables are everybody's, so each has rows of its own from its first change on. */

/* A JASS `ability`: its code, and whose it is. */
typedef struct { uint32_t code, owner, born; } jassAbility_t;

typedef enum { FIELD_INTEGER, FIELD_REAL, FIELD_BOOLEAN, FIELD_STRING } scriptFieldKind_t;
typedef struct {
    scriptFieldKind_t kind;
    int32_t integer; /* and a boolean; an object's id as scripts write it */
    float real;
    cstring_t text;
} scriptValue_t;

jassAbility_t G_JassAbility(edict_t const *owner, uint32_t code);
edict_t *G_JassAbilityOwner(jassAbility_t const *ability); /* NULL when it is gone */

/* `out->kind` says what is asked for. Levels count from 1; 0 is a field of the ability as a whole. */
bool G_GetAbilityField(jassAbility_t const *ability, uint32_t field, uint32_t level, scriptValue_t *out);
bool G_SetAbilityField(jassAbility_t const *ability, uint32_t field, uint32_t level, scriptValue_t const *value);
/* A field of the unit's or the item's own rows (UnitsMetaData). */
bool G_GetRowField(edict_t *ent, uint32_t field, scriptValue_t *out);
bool G_SetRowField(edict_t *ent, uint32_t field, scriptValue_t const *value);

/* Whose abilities the game reads from here on; answers who it was. A unit's reach to the items it carries. */
edict_t const *G_ReadAbilitiesAs(edict_t const *reader);
/* The row a change made, or NULL for the table's. Only G_AbilityLevel asks, which everything reads through. */
abilityLevel_t const *G_ChangedAbilityLevel(uint32_t code, uint32_t level);

void G_ClearScriptFields(void);
bool G_SaveScriptFields(FILE *f);
bool G_LoadScriptFields(FILE *f); /* after the entities have their rows again */

/* g_metadata.c */
extern bool g_ability_fields_changed;
abilityLevel_t const *G_AuthoredAbilityLevel(uint32_t id, uint32_t level);
bool G_ReadAbilityRow(abilityLevel_t const *row, uint32_t field, scriptValue_t *out); /* false for what no level row has */
bool G_WriteAbilityRow(abilityLevel_t *row, uint32_t field, scriptValue_t const *value);
/* A field of the ability's profile (names, texts, pictures, button places) or of AbilityData's whole row. */
bool G_ReadAbilityText(uint32_t code, uint32_t field, uint32_t level, scriptValue_t *out);
bool G_AbilityFieldKnown(uint32_t field);
uint8_t *G_RowField(edict_t *ent, uint32_t field, unitMeta_t const **meta); /* where the entity's row has it, or NULL */
size_t G_RowSize(size_t row_offset);
void G_ReadWeaponTargets(UnitWeapons_t *rows, uint32_t count); /* the masks of rows whose lists of targets are new */

#endif
