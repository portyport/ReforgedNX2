/* Base, skin and campaign object tables. Included by world_w3.c after the archive and string readers. */
static bool CM_ReadObjectModification(handle_t file, unitModification_t *mod, bool extended) {
    uint32_t size;
    uint32_t terminator;
    bool string_value = false;

    if (!CM_ReadExact(file, &mod->modID, 4) ||
        !CM_ReadExact(file, &mod->type, 4)) return false;
    /* Ability and extended doodad records include level and data-pointer words. */
    if (extended && (!CM_ReadExact(file, &mod->level, 4) ||
                     !CM_ReadExact(file, &mod->dataPointer, 4))) return false;
    switch (mod->type) {
        case mod_int:
        case mod_real:
        case mod_unreal:
            size = 4;
            break;
        case mod_bool:
        case mod_char:
            size = 1;
            break;
        case mod_string:
        case mod_unitList:
        case mod_itemList:
        case mod_regenType:
        case mod_attackType:
        case mod_weaponType:
        case mod_targetType:
        case mod_moveType:
        case mod_defenseType:
        case mod_pathingTexture:
        case mod_upgradeList:
        case mod_stringList:
        case mod_abilityList:
        case mod_heroAbilityList:
        case mod_missileArt:
        case mod_attributeType:
        case mod_attackBits:
            size = SFileReadStringLength(file);
            string_value = true;
            break;
        default:
            return false;
    }
    if (size > SFileBytesRemaining(file)) return false;
    mod->data = MemAlloc(size);
    return CM_ReadExact(file, mod->data, size) &&
           (!string_value || ((char *)mod->data)[size - 1] == '\0') &&
           CM_ReadExact(file, &terminator, 4);
}

/* Read one modification set's records onto the object. Version 3 object data (Reforged 1.33+) stores an object's
 * modifications as a set count, then per set a flag word and its own count; versions 1-2 have one implicit set. */
static bool CM_ReadObjectModificationSet(handle_t file, unitData_t *object, bool extended) {
    uint32_t count;
    if (!CM_ReadExact(file, &count, 4) || count > SFileBytesRemaining(file) / (extended ? 21 : 13) ||
        object->numbeOfModifications + count > UINT16_MAX) return false;
    if (count == 0) return true;
    unitModification_t *mods = MemAlloc((object->numbeOfModifications + count) * sizeof(*mods));
    if (object->modifications)
        memcpy(mods, object->modifications, object->numbeOfModifications * sizeof(*mods));
    SAFE_DELETE(object->modifications, MemFree);
    object->modifications = mods;
    FOR_LOOP(j, count) {
        if (!CM_ReadObjectModification(file, &mods[object->numbeOfModifications++], extended)) return false;
    }
    return true;
}

static bool CM_ReadObjectOverrides(handle_t file, uint32_t version, bool extended,
                                   uint32_t *num_objects, unitData_t **objects) {
    uint32_t count;
    if (!CM_ReadExact(file, &count, 4) || count > SFileBytesRemaining(file) / 12 ||
        (uint64_t)count * sizeof(**objects) > LONG_MAX) return false;
    if (count == 0) return true;

    *objects = MemAlloc(count * sizeof(**objects));
    FOR_LOOP(i, count) {
        unitData_t *object = &(*objects)[i];
        uint32_t sets = 1, flag = 0;
        if (!CM_ReadExact(file, &object->originalUnitID, 4) || !CM_ReadExact(file, &object->newUnitID, 4) ||
            (version >= 3 && (!CM_ReadExact(file, &sets, 4) || sets > SFileBytesRemaining(file) / 8))) return false;
        (*num_objects)++;
        FOR_LOOP(set, sets) {
            if (version >= 3 && !CM_ReadExact(file, &flag, 4)) return false;
            /* TODO: every set seen so far has flag 0; what other flags select is unknown, so their records are
             * applied with the rest and reported instead of being dropped. */
            if (flag) fprintf(stderr, "CM_ReadObjectData: %.4s set %u has flag 0x%x; applying its modifications\n",
                              (char const *)(object->newUnitID ? &object->newUnitID : &object->originalUnitID),
                              (unsigned)set, (unsigned)flag);
            if (!CM_ReadObjectModificationSet(file, object, extended)) return false;
        }
    }
    return true;
}

static void CM_ClearObjectOverrides(uint32_t *num_objects, unitData_t **objects) {
    FOR_LOOP(i, *num_objects) {
        unitData_t *object = &(*objects)[i];
        FOR_LOOP(j, object->numbeOfModifications)
            MemFree(object->modifications[j].data);
        MemFree(object->modifications);
    }
    MemFree(*objects);
    *num_objects = 0;
    *objects = NULL;
}

typedef enum {
    CM_OBJECT_SIMPLE,
    CM_OBJECT_EXTENDED,
    CM_OBJECT_DOODAD
} cmObjectLayout_t;

static void CM_ReadObjectData(handle_t archive, cstring_t filename, cmObjectLayout_t layout,
                              uint32_t *num_original, unitData_t **original,
                              uint32_t *num_custom, unitData_t **custom) {
    uint32_t version;
    handle_t file;

    *num_original = *num_custom = 0;
    *original = *custom = NULL;
    if (!SFileOpenFileEx(archive, filename, SFILE_OPEN_FROM_MPQ, &file)) return;

    if (!CM_ReadExact(file, &version, 4) || version < 1 || version > 3) {
        fprintf(stderr, "CM_ReadObjectData: invalid or unsupported %s version\n", filename);
        SFileCloseFile(file);
        return;
    }
    bool extended = layout == CM_OBJECT_EXTENDED || (layout == CM_OBJECT_DOODAD && version >= 2);
    if (!CM_ReadObjectOverrides(file, version, extended, num_original, original) ||
        !CM_ReadObjectOverrides(file, version, extended, num_custom, custom)) {
        fprintf(stderr, "CM_ReadObjectData: malformed %s object overrides\n", filename);
        CM_ClearObjectOverrides(num_original, original);
        CM_ClearObjectOverrides(num_custom, custom);
    }
    SFileCloseFile(file);
}

static void CM_AppendObjectModifications(unitData_t *dst, unitData_t *src) {
    uint32_t total;
    unitModification_t *merged;
    if (!src->numbeOfModifications) return;
    total = dst->numbeOfModifications + src->numbeOfModifications;
    merged = MemAlloc(total * sizeof(*merged));
    if (dst->numbeOfModifications)
        memcpy(merged, dst->modifications, dst->numbeOfModifications * sizeof(*merged));
    memcpy(merged + dst->numbeOfModifications, src->modifications, src->numbeOfModifications * sizeof(*merged));
    MemFree(dst->modifications);
    MemFree(src->modifications);
    dst->modifications = merged;
    dst->numbeOfModifications = total;
    src->modifications = NULL;
    src->numbeOfModifications = 0;
}

static void CM_MergeObjectOverrides(uint32_t *num_dst, unitData_t **dst,
                                    uint32_t num_src, unitData_t *src) {
    uint32_t extra = 0;
    if (!num_src || !src) return;
    FOR_LOOP(i, num_src) {
        unitData_t *found = NULL;
        FOR_LOOP(j, *num_dst) {
            if ((*dst)[j].originalUnitID == src[i].originalUnitID &&
                (*dst)[j].newUnitID == src[i].newUnitID) {
                found = &(*dst)[j];
                break;
            }
        }
        if (found) {
            CM_AppendObjectModifications(found, &src[i]);
            src[i].originalUnitID = src[i].newUnitID = 0;
        } else {
            extra++;
        }
    }
    if (extra) {
        uint32_t const base = *num_dst;
        unitData_t *grown = MemAlloc((base + extra) * sizeof(*grown));
        uint32_t out = base;
        if (base) memcpy(grown, *dst, base * sizeof(*grown));
        FOR_LOOP(i, num_src) {
            if (!src[i].originalUnitID && !src[i].newUnitID && !src[i].numbeOfModifications) continue;
            grown[out++] = src[i];
        }
        MemFree(*dst);
        *dst = grown;
        *num_dst = out;
    }
    MemFree(src);
}

/* A campaign's object data names its texts as TRIGSTR_ of war3campaign.wts, numbered from 0 as the map's own are, so
 * they are resolved here, before the map's records join them and only war3map.wts is left to look them up in. */
static void CM_ResolveCampaignStrings(handle_t container, uint32_t num_objects, unitData_t *objects) {
    string_t text = num_objects ? FS_ReadArchiveFileIntoString(container, "war3campaign.wts") : NULL;
    mapInfo_t strings = { 0 };
    if (!text) return;
    PF_TextRemoveBom(text);
    CM_ParseStrings(text, &strings);
    FOR_LOOP(i, num_objects) FOR_LOOP(j, objects[i].numbeOfModifications) {
        unitModification_t *mod = &objects[i].modifications[j];
        uint32_t id;
        char trailing;
        if (mod->type != mod_string || sscanf(mod->data, "TRIGSTR_%u%c", &id, &trailing) != 1) continue;
        FOR_EACH_LIST(mapTrigStr_t, entry, strings.strings) {
            if (entry->id != id) continue;
            MemFree(mod->data);
            mod->data = MemAlloc(strlen(entry->text) + 1);
            strcpy(mod->data, entry->text);
            break;
        }
    }
    CM_FreeMapInfo(&strings);
    MemFree(text);
}

/* Layers of one kind of object data, each merged onto the one below: a custom campaign's (war3campaign.w3u from the
 * archive the map is stored in, FS_SetMapContainer), the map's own, then its skin file (1.32+). */
static void CM_ReadObjectDataWithSkin(handle_t archive, cstring_t filename, cstring_t skin_filename,
                                      cmObjectLayout_t layout,
                                      uint32_t *num_original, unitData_t **original,
                                      uint32_t *num_custom, unitData_t **custom) {
    handle_t const container = FS_GetMapContainer(cm_loaded_map);
    char campaign[MAX_PATHLEN];
    uint32_t map_orig_count = 0, map_custom_count = 0, skin_orig_count = 0, skin_custom_count = 0;
    unitData_t *map_orig = NULL, *map_custom = NULL, *skin_orig = NULL, *skin_custom = NULL;
    *num_original = *num_custom = 0, *original = *custom = NULL;
    if (container && !strncmp(filename, "war3map", 7)) {
        snprintf(campaign, sizeof(campaign), "war3campaign%s", filename + 7);
        CM_ReadObjectData(container, campaign, layout, num_original, original, num_custom, custom);
        CM_ResolveCampaignStrings(container, *num_original, *original);
        CM_ResolveCampaignStrings(container, *num_custom, *custom);
    }
    CM_ReadObjectData(archive, filename, layout, &map_orig_count, &map_orig, &map_custom_count, &map_custom);
    CM_MergeObjectOverrides(num_original, original, map_orig_count, map_orig);
    CM_MergeObjectOverrides(num_custom, custom, map_custom_count, map_custom);
    CM_ReadObjectData(archive, skin_filename, layout, &skin_orig_count, &skin_orig, &skin_custom_count, &skin_custom);
    CM_MergeObjectOverrides(num_original, original, skin_orig_count, skin_orig);
    CM_MergeObjectOverrides(num_custom, custom, skin_custom_count, skin_custom);
}

void CM_ReadUnits(handle_t archive) {
    CM_ReadObjectDataWithSkin(archive, "war3map.w3u", "war3mapSkin.w3u", CM_OBJECT_SIMPLE,
                              &world.info.num_originalUnits, &world.info.originalUnits,
                              &world.info.num_userCreatedUnits, &world.info.userCreatedUnits);
}

void CM_ReadItems(handle_t archive) {
    CM_ReadObjectDataWithSkin(archive, "war3map.w3t", "war3mapSkin.w3t", CM_OBJECT_SIMPLE,
                              &world.info.num_originalItems, &world.info.originalItems,
                              &world.info.num_userCreatedItems, &world.info.userCreatedItems);
}

void CM_ReadAbilities(handle_t archive) {
    CM_ReadObjectDataWithSkin(archive, "war3map.w3a", "war3mapSkin.w3a", CM_OBJECT_EXTENDED,
                              &world.info.num_originalAbilities, &world.info.originalAbilities,
                              &world.info.num_userCreatedAbilities, &world.info.userCreatedAbilities);
}

void CM_ReadBuffs(handle_t archive) {
    CM_ReadObjectDataWithSkin(archive, "war3map.w3h", "war3mapSkin.w3h", CM_OBJECT_SIMPLE,
                              &world.info.num_originalBuffs, &world.info.originalBuffs,
                              &world.info.num_userCreatedBuffs, &world.info.userCreatedBuffs);
}

/* war3map.w3q carries level and data-pointer words in every version, as war3map.w3a does. */
void CM_ReadUpgrades(handle_t archive) {
    CM_ReadObjectDataWithSkin(archive, "war3map.w3q", "war3mapSkin.w3q", CM_OBJECT_EXTENDED,
                              &world.info.num_originalUpgrades, &world.info.originalUpgrades,
                              &world.info.num_userCreatedUpgrades, &world.info.userCreatedUpgrades);
}

void CM_ReadDestructables(handle_t archive) {
    CM_ReadObjectDataWithSkin(archive, "war3map.w3b", "war3mapSkin.w3b", CM_OBJECT_SIMPLE,
                              &world.info.num_originalDestructables, &world.info.originalDestructables,
                              &world.info.num_userCreatedDestructables, &world.info.userCreatedDestructables);
}

/* W3D version 1 uses the simple layout. Version 2 and later add level and data-pointer words. */
void CM_ReadDoodadOverrides(handle_t archive) {
    CM_ReadObjectDataWithSkin(archive, "war3map.w3d", "war3mapSkin.w3d", CM_OBJECT_DOODAD,
                              &world.info.num_originalDoodads, &world.info.originalDoodads,
                              &world.info.num_userCreatedDoodads, &world.info.userCreatedDoodads);
}
