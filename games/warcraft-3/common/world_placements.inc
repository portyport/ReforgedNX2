/* War3map.doo, war3mapUnits.doo and their terrain. Included by world_w3.c after world_info.inc. */
#define CM_PLACEMENT_ROC_VERSION 7
#define CM_PLACEMENT_TFT_VERSION 8
#define CM_DOO_MAGIC MAKEFOURCC('W', '3', 'd', 'o')
#define CM_DROPPABLE_ITEM_DISK_SIZE 8
#define CM_INVENTORY_ITEM_DISK_SIZE 8
#define CM_MODIFIED_ABILITY_DISK_SIZE 12
#define CM_PLACEMENT_LIGHTS_VERSION 12 // Reforged 2.0.4: a tint after the skin, two angles and point lights at the end
#define CM_PLACEMENT_LAST_VERSION 13   // Reforged 3.0: a doodad has one more number before those angles
#define CM_PLACEMENT_LIGHT_DISK_SIZE 36 // type, flags, BGRA colour, intensity, attenuation, the shadow's three numbers

/* Header of war3map.doo / war3mapUnits.doo; `skins` says whether each placement stores a skin rawcode. */
typedef struct {
    uint32_t version;
    uint32_t subversion;
    uint32_t count;
    bool tft;
    bool skins;
} cmPlacementHeader_t;

#define CM_SKIN_GAME_VERSION 132 // w3i game version major*100+minor; 1.32 (Reforged) added placement skin rawcodes

static bool CM_ReadPlacementHeader(handle_t file, cstring_t filename, cmPlacementHeader_t *header) {
    uint32_t magic;

    if (!file || !header) {
        return false;
    }
    memset(header, 0, sizeof(*header));
    if (!SFileReadFile(file, &magic, sizeof(magic), NULL, NULL) ||
        !SFileReadFile(file, &header->version, sizeof(header->version), NULL, NULL) ||
        !SFileReadFile(file, &header->subversion, sizeof(header->subversion), NULL, NULL) ||
        !SFileReadFile(file, &header->count, sizeof(header->count), NULL, NULL)) {
        fprintf(stderr, "CM_ReadPlacementHeader: short %s header\n", filename);
        return false;
    }
    if (magic != CM_DOO_MAGIC) {
        fprintf(stderr, "CM_ReadPlacementHeader: invalid %s magic 0x%08x\n", filename, (unsigned)magic);
        return false;
    }
    if (header->version != CM_PLACEMENT_ROC_VERSION &&
        header->version != CM_PLACEMENT_TFT_VERSION &&
        (header->version < CM_PLACEMENT_LIGHTS_VERSION || header->version > CM_PLACEMENT_LAST_VERSION)) {
        fprintf(stderr,
                "CM_ReadPlacementHeader: unsupported %s version %u subversion %u\n",
                filename,
                (unsigned)header->version,
                (unsigned)header->subversion);
        return false;
    }
    header->tft = header->version >= CM_PLACEMENT_TFT_VERSION;
    /* Reforged 1.32 added a skin rawcode after each placement's scale but kept version 8 and the subversions 9 and 11, so
     * only the w3i game version (format 28+, read before placements) tells the layouts apart. Reading 1.32+ files as
     * TFT shifted every field by four bytes: the first drop-table count read as 0xffffffff and nothing spawned. */
    header->skins = header->version >= CM_PLACEMENT_LIGHTS_VERSION || (world.info.fileFormat >= 28 &&
                    world.info.gameVersionMajor * 100 + world.info.gameVersionMinor >= CM_SKIN_GAME_VERSION);
    return true;
}

static bool CM_ReadCount(handle_t file, uint32_t elem_size, uint32_t *count, cstring_t context) {
    uint32_t max_count;

    if (!file || !count || elem_size == 0) {
        return false;
    }
    *count = 0;
    if (!CM_ReadExact(file, count, sizeof(*count))) {
        fprintf(stderr, "CM_ReadCount: short count for %s\n", context);
        return false;
    }
    max_count = SFileBytesRemaining(file) / elem_size;
    if (*count > max_count) {
        fprintf(stderr,
                "CM_ReadCount: invalid %s count %u max=%u remaining=%u elem=%u\n",
                context,
                (unsigned)*count,
                (unsigned)max_count,
                (unsigned)SFileBytesRemaining(file),
                (unsigned)elem_size);
        return false;
    }
    return true;
}

static void CM_FreeDroppedItemSets(uint32_t num_sets, droppableItemSet_t *sets) {
    if (!sets) {
        return;
    }
    FOR_LOOP(i, num_sets) {
        SAFE_DELETE(sets[i].droppableItems, MemFree);
    }
    MemFree(sets);
}

void CM_FreeDoodadPlacementData(doodad_t *doodad) {
    if (!doodad) {
        return;
    }
    CM_FreeDroppedItemSets(doodad->num_droppedItemSets, doodad->droppableItemSets);
    SAFE_DELETE(doodad->inventoryItems, MemFree);
    SAFE_DELETE(doodad->modifiedAbilities, MemFree);
    SAFE_DELETE(doodad->diffAvailUnits, MemFree);
}

/* The end of a placement from version 12 on: how it leans, about x and y, and the point lights fixed to it. Every
 * placement of the 466 maps of 3.0.1 reads to the last byte so. A light repeats one of the model's own (number, colour,
 * strength, falloff) and differs from it only in Silverpine Sprint, which the renderer reads itself (r_war3map_doo.c). */
static bool CM_ReadPlacementEnd(handle_t file, doodad_t *placement, cstring_t context) {
    uint32_t count;
    if (!CM_ReadExact(file, &placement->roll, sizeof(float)) || !CM_ReadExact(file, &placement->pitch, sizeof(float)) ||
        !CM_ReadCount(file, CM_PLACEMENT_LIGHT_DISK_SIZE, &count, context)) return false;
    return CM_SkipBytes(file, count * CM_PLACEMENT_LIGHT_DISK_SIZE);
}

static bool CM_ReadDroppableItems(handle_t file, uint32_t *num, droppableItem_t **data, cstring_t context) {
    uint32_t count;

    if (!num || !data) {
        return false;
    }
    *num = 0;
    *data = NULL;
    if (!CM_ReadCount(file, CM_DROPPABLE_ITEM_DISK_SIZE, &count, context)) {
        return false;
    }
    *num = count;
    if (count > 0) {
        *data = MemAlloc(count * sizeof(**data));
    }
    FOR_LOOP(i, count) {
        uint32_t chance;

        SFileReadFile(file, &(*data)[i].itemID, sizeof(uint32_t), NULL, NULL);
        SFileReadFile(file, &chance, sizeof(chance), NULL, NULL);
        (*data)[i].chanceToDrop = (int)chance;
    }
    return true;
}

static bool CM_ReadDroppedItemSets(handle_t file, uint32_t *num_sets, droppableItemSet_t **sets, cstring_t context) {
    uint32_t count;

    if (!num_sets || !sets) {
        return false;
    }
    *num_sets = 0;
    *sets = NULL;
    if (!CM_ReadCount(file, sizeof(uint32_t), &count, context)) {
        return false;
    }
    *num_sets = count;
    if (count > 0) {
        *sets = MemAlloc(count * sizeof(**sets));
    }
    FOR_LOOP(i, count) {
        droppableItemSet_t *set = &(*sets)[i];
        char item_context[128];
        uint32_t num_items;

        snprintf(item_context, sizeof(item_context), "%s item set %u", context, (unsigned)i);
        if (!CM_ReadDroppableItems(file, &num_items, &set->droppableItems, item_context)) {
            CM_FreeDroppedItemSets(count, *sets);
            *sets = NULL;
            *num_sets = 0;
            return false;
        }
        set->num_droppableItems = (int)num_items;
    }
    return true;
}

/* Doodads have no owner on disk; give them Neutral Passive in the map's own numbering, like unit placements. */
static uint32_t CM_NeutralPassiveSlot(void) {
    return MapInfo_NeutralSlot(&world.info) + PLAYER_NEUTRAL_PASSIVE - PLAYER_NEUTRAL_AGGRESSIVE;
}

static void CM_ReadSpecialDoodads(handle_t file) {
    /* The tail of war3map.doo stores cliff/special doodads separately from
     * regular placements. Their X/Y are W3E vertex coordinates, not world
     * coordinates, and their model orientation/scale come from Doodads.slk. */
    if (world.map && world.map->vertices) {
        uint32_t special_version, special_count;
        if (SFileReadFile(file, &special_version, sizeof(special_version), NULL, NULL) &&
            SFileReadFile(file, &special_count, sizeof(special_count), NULL, NULL) &&
            special_version == 0 && special_count <= SFileBytesRemaining(file) / 16) {
            FOR_LOOP(index, special_count) {
                uint32_t z, x, y;
                doodad_t *doodad = MemAlloc(sizeof(*doodad));
                memset(doodad, 0, sizeof(*doodad));
                doodad->player = CM_NeutralPassiveSlot();
                doodad->hitPoints = (uint32_t)-1;
                doodad->manaPoints = (uint32_t)-1;
                doodad->droppedItemSetPtr = (uint32_t)-1;
                doodad->goldAmount = 12500;
                doodad->targetAcquisition = -1.0f;
                doodad->scale = (vec3_t){ 1.0f, 1.0f, 1.0f };
                doodad->flags = 2;
                doodad->treeLife = 100;
                doodad->specialDoodad = true;
                if (!SFileReadFile(file, &doodad->doodID, sizeof(doodad->doodID), NULL, NULL) ||
                    !SFileReadFile(file, &z, sizeof(z), NULL, NULL) ||
                    !SFileReadFile(file, &x, sizeof(x), NULL, NULL) ||
                    !SFileReadFile(file, &y, sizeof(y), NULL, NULL)) {
                    MemFree(doodad);
                    break;
                }
                doodad->position.x = world.map->center.x + x * TILE_SIZE;
                doodad->position.y = world.map->center.y + y * TILE_SIZE;
                /* The second special-record integer is reserved metadata, not
                 * an elevation. Terrain doodad models are positioned at Z=0. */
                (void)z;
                doodad->position.z = 0.0f;
                if (x >= world.map->width || y >= world.map->height) {
                    MemFree(doodad);
                    continue;
                }
                ADD_TO_LIST(doodad, world.doodads);
            }
        }
    }
}

void CM_ReadDoodads(handle_t archive) {
    handle_t file;
    cmPlacementHeader_t header;

    if (!SFileOpenFileEx(archive, "war3map.doo", SFILE_OPEN_FROM_MPQ, &file)) {
        fprintf(stderr, "CM_ReadDoodads: missing war3map.doo\n");
        return;
    }
    if (!CM_ReadPlacementHeader(file, "war3map.doo", &header)) {
        SFileCloseFile(file);
        return;
    }

    FOR_LOOP(index, header.count) {
        uint32_t count;
        doodad_t *doodad = MemAlloc(sizeof(doodad_t));
        char context[128];

        snprintf(context, sizeof(context), "war3map.doo doodad %u", (unsigned)index);
        doodad->specialDoodad = false;
        doodad->player = CM_NeutralPassiveSlot();
        doodad->hitPoints = (uint32_t)-1;
        doodad->manaPoints = (uint32_t)-1;
        doodad->droppedItemSetPtr = (uint32_t)-1;
        doodad->goldAmount = 12500;
        doodad->targetAcquisition = -1.0f;
        if (!SFileReadFile(file, &doodad->doodID, sizeof(uint32_t), NULL, NULL)) {
            MemFree(doodad);
            break;
        }
        SFileReadFile(file, &doodad->variation, sizeof(uint32_t), NULL, NULL);
        SFileReadFile(file, &doodad->position, sizeof(vec3_t), NULL, NULL);
        SFileReadFile(file, &doodad->angle, sizeof(float), NULL, NULL);
        SFileReadFile(file, &doodad->scale, sizeof(vec3_t), NULL, NULL);
        if (header.skins) SFileReadFile(file, &doodad->skin, sizeof(doodad->skin), NULL, NULL);
        if (header.version >= CM_PLACEMENT_LIGHTS_VERSION) SFileReadFile(file, &doodad->color, sizeof(doodad->color), NULL, NULL);
        SFileReadFile(file, &doodad->flags, sizeof(uint8_t), NULL, NULL);
        SFileReadFile(file, &doodad->treeLife, sizeof(uint8_t), NULL, NULL);
        if (header.tft) {
            SFileReadFile(file, &doodad->droppedItemSetPtr, sizeof(uint32_t), NULL, NULL);
            if (!CM_ReadDroppedItemSets(file, &count, &doodad->droppableItemSets, context)) {
                CM_FreeDoodadPlacementData(doodad);
                MemFree(doodad);
                break;
            }
            doodad->num_droppedItemSets = count;
        }
        SFileReadFile(file, &doodad->unitID, sizeof(uint32_t), NULL, NULL);
        uint32_t number; /* rises through the file; what it numbers is unknown */
        if ((header.version >= CM_PLACEMENT_LAST_VERSION && !CM_ReadExact(file, &number, sizeof(number))) ||
            (header.version >= CM_PLACEMENT_LIGHTS_VERSION && !CM_ReadPlacementEnd(file, doodad, context))) {
            CM_FreeDoodadPlacementData(doodad);
            MemFree(doodad);
            break;
        }

        ADD_TO_LIST(doodad, world.doodads);
    }

    CM_ReadSpecialDoodads(file);
    SFileCloseFile(file);
}

static bool CM_ReadInventoryItems(handle_t file, uint32_t *num, inventoryItem_t **data, cstring_t context) {
    uint32_t count;

    if (!num || !data) {
        return false;
    }
    *num = 0;
    *data = NULL;
    if (!CM_ReadCount(file, CM_INVENTORY_ITEM_DISK_SIZE, &count, context)) {
        return false;
    }
    *num = count;
    if (count > 0) {
        *data = MemAlloc(count * sizeof(**data));
    }
    FOR_LOOP(i, count) {
        SFileReadFile(file, &(*data)[i].slot, sizeof(uint32_t), NULL, NULL);
        SFileReadFile(file, &(*data)[i].itemID, sizeof(uint32_t), NULL, NULL);
    }
    return true;
}

static bool CM_ReadModifiedAbilities(handle_t file, uint32_t *num, modifiedAbility_t **data, cstring_t context) {
    uint32_t count;

    if (!num || !data) {
        return false;
    }
    *num = 0;
    *data = NULL;
    if (!CM_ReadCount(file, CM_MODIFIED_ABILITY_DISK_SIZE, &count, context)) {
        return false;
    }
    *num = count;
    if (count > 0) {
        *data = MemAlloc(count * sizeof(**data));
    }
    FOR_LOOP(i, count) {
        SFileReadFile(file, &(*data)[i].abilityID, sizeof(uint32_t), NULL, NULL);
        SFileReadFile(file, &(*data)[i].active, sizeof(uint32_t), NULL, NULL);
        SFileReadFile(file, &(*data)[i].level, sizeof(uint32_t), NULL, NULL);
    }
    return true;
}

static bool CM_ReadUnit(handle_t file, struct Doodad *unit, cmPlacementHeader_t const *header, uint32_t index) {
    char context[128];
    char array_context[256];

    snprintf(context, sizeof(context), "war3mapUnits.doo unit %u", (unsigned)index);

    SFileReadFile(file, &unit->doodID, sizeof(uint32_t), NULL, NULL);
    SFileReadFile(file, &unit->variation, sizeof(uint32_t), NULL, NULL);
    SFileReadFile(file, &unit->position, sizeof(vec3_t), NULL, NULL);
    SFileReadFile(file, &unit->angle, sizeof(float), NULL, NULL);
    SFileReadFile(file, &unit->scale, sizeof(vec3_t), NULL, NULL);
    if (header->skins) SFileReadFile(file, &unit->skin, sizeof(unit->skin), NULL, NULL);
    if (header->version >= CM_PLACEMENT_LIGHTS_VERSION) {
        uint32_t tint;
        if (!CM_ReadExact(file, &tint, sizeof(tint))) return false;
    }
    SFileReadFile(file, &unit->flags, sizeof(uint8_t), NULL, NULL);
    SFileReadFile(file, &unit->player, sizeof(uint32_t), NULL, NULL);
    SFileReadFile(file, &unit->unknown1, sizeof(uint8_t), NULL, NULL);
    SFileReadFile(file, &unit->unknown2, sizeof(uint8_t), NULL, NULL);
    SFileReadFile(file, &unit->hitPoints, sizeof(uint32_t), NULL, NULL); // (-1 = use default)
    SFileReadFile(file, &unit->manaPoints, sizeof(uint32_t), NULL, NULL); // (-1 = use default, 0 = unit doesn't have mana)
    if (header->subversion >= 11) {
        SFileReadFile(file, &unit->droppedItemSetPtr, sizeof(uint32_t), NULL, NULL);
    } else {
        unit->droppedItemSetPtr = (uint32_t)-1;
    }
    if (!CM_ReadDroppedItemSets(file, &unit->num_droppedItemSets, &unit->droppableItemSets, context)) {
        return false;
    }

    SFileReadFile(file, &unit->goldAmount, sizeof(uint32_t), NULL, NULL); // (default = 12500)
    SFileReadFile(file, &unit->targetAcquisition, sizeof(float), NULL, NULL); // (-1 = normal, -2 = camp)

    // war3mapUnits.doo stores only the file-format hero fields here.  The
    // runtime doodadHero_t has extra state, so do not read sizeof(hero).
    SFileReadFile(file, &unit->hero.level, sizeof(uint32_t), NULL, NULL);
    if (header->subversion >= 11) {
        SFileReadFile(file, &unit->hero.str, sizeof(uint32_t), NULL, NULL);
        SFileReadFile(file, &unit->hero.agi, sizeof(uint32_t), NULL, NULL);
        SFileReadFile(file, &unit->hero.intel, sizeof(uint32_t), NULL, NULL);
    }
    unit->hero.xp = 0;
    unit->hero.suspend_xp = false;

    snprintf(array_context, sizeof(array_context), "%s inventory", context);
    if (!CM_ReadInventoryItems(file, &unit->num_inventoryItems, &unit->inventoryItems, array_context)) {
        return false;
    }
    snprintf(array_context, sizeof(array_context), "%s abilities", context);
    if (!CM_ReadModifiedAbilities(file, &unit->num_modifiedAbilities, &unit->modifiedAbilities, array_context)) {
        return false;
    }

    SFileReadFile(file, &unit->randomUnitFlag, sizeof(uint32_t), NULL, NULL); // "r" (for uDNR units and iDNR items)

    /* Only flags 0 to 2 carry data; -1 and any other value carry none, the map-file codec's rule (UNIT_RANDOM in
     * games/warcraft-3/common/w3_mapfiles.c). Retail (4)Roundabout.w3x gives its start locations and gold mines 641
     * from its third unit on: rejecting that flag stopped the loop and placed only 2 of its 144 units. The value
     * stays in randomUnitFlag. */
    switch ((int32_t)unit->randomUnitFlag) {
        case 0:
            SFileReadFile(file, &unit->levelOfRandomItem, sizeof(uint32_t), NULL, NULL);
            break;
        case 1:
            SFileReadFile(file, &unit->randomUnitGroupNumber, sizeof(uint32_t), NULL, NULL);
            SFileReadFile(file, &unit->randomUnitPositionNumber, sizeof(uint32_t), NULL, NULL);
            break;
        case 2:
            snprintf(array_context, sizeof(array_context), "%s random unit choices", context);
            if (!CM_ReadDroppableItems(file, &unit->num_diffAvailUnits, &unit->diffAvailUnits, array_context)) {
                return false;
            }
            break;
    }
    SFileReadFile(file, &unit->color, sizeof(uint32_t), NULL, NULL);
    SFileReadFile(file, &unit->waygate, sizeof(uint32_t), NULL, NULL);
    if (!CM_ReadExact(file, &unit->unitID, sizeof(unit->unitID))) return false;
    return header->version < CM_PLACEMENT_LIGHTS_VERSION || CM_ReadPlacementEnd(file, unit, context);
}

void CM_ReadUnitDoodads(handle_t archive) {
    handle_t file;
    cmPlacementHeader_t header;

    if (!SFileOpenFileEx(archive, "war3mapUnits.doo", SFILE_OPEN_FROM_MPQ, &file)) {
        fprintf(stderr, "CM_ReadUnitDoodads: missing war3mapUnits.doo\n");
        return;
    }
    if (!CM_ReadPlacementHeader(file, "war3mapUnits.doo", &header)) {
        SFileCloseFile(file);
        return;
    }

    FOR_LOOP(index, header.count) {
        doodad_t *doodad = MemAlloc(sizeof(doodad_t));
        if (!CM_ReadUnit(file, doodad, &header, index)) {
            CM_FreeDoodadPlacementData(doodad);
            MemFree(doodad);
            break;
        }
        ADD_TO_LIST(doodad, world.doodads);
    }

    SFileCloseFile(file);
}

/* Reports only: CM_LoadMapFormat raises the error once the half-read map is cleared, since the error unwinds the frame
 * (Com_Error on the client, gi.error in the game module) and the map's archive must not stay the first place every
 * file is looked up. */
static void CM_ReadHeightmap(handle_t archive) {
    handle_t file;
    if (!SFileOpenFileEx(archive, "war3map.w3e", SFILE_OPEN_FROM_MPQ, &file)) {
        fprintf(stderr, "CM_ReadHeightmap: missing war3map.w3e\n");
        return;
    }
    world.map = MemAlloc(sizeof(war3map_t));
    if (!W3E_ReadHeader(file, world.map, MemAlloc)) {
        SFileCloseFile(file);
        fprintf(stderr, "CM_ReadHeightmap: invalid W3E header\n");
        return;
    }
    bool const valid_vertices = W3E_ReadVertexBlock(file, world.map, MemAlloc, MemFree);
    SFileCloseFile(file);
    if (!valid_vertices)
        fprintf(stderr, "CM_ReadHeightmap: invalid or truncated W3E vertex block\n");
}
