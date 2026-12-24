/*
 * save_strings.c - texts in a save, and the names of what special effects show (#3133, #3135).
 *
 * An edict holds its model and an effect's attachment point as numbers of configstrings. A load makes those strings anew
 * with the map, in another order than play had. Units and items get their models back from their type
 * (RebindEntityModels in g_save.c). An effect has no type to ask: a loaded aura ring could show another model, and now
 * that a point the unit's model lacks shows nothing, a curse could vanish.
 */
#include "session/save_strings.h"

bool WriteString(FILE *f, cstring_t text) {
    size_t const size = text ? strlen(text) + 1 : 0;
    uint32_t const len = (uint32_t)size;
    if (size > MAX_SAVE_STRING) return false;
    return fwrite(&len, sizeof(len), 1, f) == 1 && (!len || fwrite(text, 1, len, f) == len);
}

bool ReadString(FILE *f, string_t *text) {
    uint32_t len;
    string_t value = NULL;
    if (fread(&len, sizeof(len), 1, f) != 1 || len > MAX_SAVE_STRING) return false;
    if (len) {
        value = malloc(len);
        if (!value || fread(value, 1, len, f) != len || value[len - 1]) { free(value); return false; }
    }
    free(*text); *text = value;
    return true;
}

/* What G_NameConfigstring put at number packed. */
static cstring_t name_text(uint16_t packed, PATHSTR out) {
    uint32_t const at = packed - 1u;
    cstring_t const pool = packed && packed <= CS_MAX_NAMES ? gi.GetConfigstring(CS_GENERAL + at / ENT_NAMES_PER_CS) : NULL;
    out[0] = '\0';
    if (!pool || strlen(pool) <= at % ENT_NAMES_PER_CS * ENT_NAME_SLOT_SIZE) return out;
    strlcpy(out, pool + at % ENT_NAMES_PER_CS * ENT_NAME_SLOT_SIZE, MAX_PATHLEN);
    out[strcspn(out, (char const[]){ ENT_NAME_SEPARATOR, 0 })] = '\0';
    return out;
}

bool G_WriteEffectMedia(FILE *f) {
    FILTER_EDICTS(effect, effect->inuse && G_UnitHasFlag(effect, UNIT_FLAG_SPECIAL_EFFECT)) {
        PATHSTR point;
        cstring_t const model = effect->s.model ? gi.GetConfigstring(CS_MODELS + effect->s.model) : NULL;
        if (!WriteString(f, model) || !WriteString(f, name_text(effect->s.name, point))) return false;
    }
    return true;
}

bool G_ReadEffectMedia(FILE *f) {
    FILTER_EDICTS(effect, effect->inuse && G_UnitHasFlag(effect, UNIT_FLAG_SPECIAL_EFFECT)) {
        string_t model = NULL, point = NULL;
        bool const read = ReadString(f, &model) && ReadString(f, &point);
        if (read && model) effect->s.model = G_RegisterModel(model);
        if (read && point) effect->s.name = G_NameConfigstring(point);
        free(model), free(point);
        if (!read) return false;
    }
    return true;
}
