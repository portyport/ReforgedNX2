/* World archive reads and war3map.w3i. Included by world_w3.c for both client and game. */
static bool CM_ReadExact(handle_t file, void *out, uint32_t size) {
    uint32_t actual = 0;
    return SFileReadFile(file, out, size, &actual, NULL) && actual == size;
}

static uint32_t SFileBytesRemaining(handle_t file) {
    uint32_t position = SFileSetFilePointer(file, 0, 0, FILE_CURRENT);
    uint32_t size = SFileGetFileSize(file, NULL);

    if (position >= size) {
        return 0;
    }
    return size - position;
}

static bool CM_SkipBytes(handle_t file, uint32_t count) {
    uint8_t buf[64];
    while (count > 0) {
        uint32_t chunk = MIN(count, (uint32_t)sizeof(buf));
        if (!CM_ReadExact(file, buf, chunk)) return false;
        count -= chunk;
    }
    return true;
}

static bool CM_ReadBoundedCount(handle_t file, uint32_t elem_size, uint32_t *count, cstring_t what) {
    uint32_t remaining;
    *count = 0;
    if (!CM_ReadExact(file, count, sizeof(*count))) return false;
    remaining = SFileBytesRemaining(file);
    if (elem_size && *count > remaining / elem_size) {
        fprintf(stderr, "CM_ReadInfoInto: invalid %s count %u (remaining=%u elem=%u)\n",
                what, (unsigned)*count, (unsigned)remaining, (unsigned)elem_size);
        *count = 0;
        return false;
    }
    return true;
}

/* The lobby and a full world load share the header, players and teams. */
static bool CM_ReadSetupInfo(handle_t file, mapInfo_t *info) {
    SFileReadFile(file, &info->fileFormat, 4, NULL, NULL);
    SFileReadFile(file, &info->numberOfSaves, sizeof(uint32_t), NULL, NULL);
    SFileReadFile(file, &info->editorVersion, sizeof(uint32_t), NULL, NULL);
    if (info->fileFormat >= 28) {
        SFileReadFile(file, &info->gameVersionMajor, sizeof(uint32_t), NULL, NULL);
        SFileReadFile(file, &info->gameVersionMinor, sizeof(uint32_t), NULL, NULL);
        SFileReadFile(file, &info->gameVersionPatch, sizeof(uint32_t), NULL, NULL);
        SFileReadFile(file, &info->gameVersionBuild, sizeof(uint32_t), NULL, NULL);
    }
    SFileReadString(file, &info->mapName);
    SFileReadString(file, &info->mapAuthor);
    SFileReadString(file, &info->mapDescription);
    SFileReadString(file, &info->playersRecommended);
    SFileReadFile(file, &info->cameraBounds, sizeof(mapCameraBounds_t), NULL, NULL);
    SFileReadFile(file, &info->playableArea, sizeof(size2_t), NULL, NULL);
    SFileReadFile(file, &info->flags, sizeof(uint32_t), NULL, NULL);
    SFileReadFile(file, &info->mainGroundType, sizeof(char), NULL, NULL);
    SFileReadFile(file, &info->campaignBackgroundNumber, sizeof(uint32_t), NULL, NULL);
    if (info->fileFormat >= 39 && !CM_SkipBytes(file, 4)) return false;
    if (info->fileFormat >= 25) {
        SFileReadString(file, &info->loadingScreenModel);
    }
    SFileReadString(file, &info->loadingScreenText);
    SFileReadString(file, &info->loadingScreenTitle);
    SFileReadString(file, &info->loadingScreenSubtitle);
    if (info->fileFormat >= 25) {
        SFileReadFile(file, &info->gameDataSet, sizeof(uint32_t), NULL, NULL);
    } else {
        SFileReadFile(file, &info->loadingScreenNumber, sizeof(uint32_t), NULL, NULL);
    }
    if (info->fileFormat >= 25) {
        SFileReadString(file, &info->prologueScreenModel);
    }
    SFileReadString(file, &info->prologueScreenText);
    SFileReadString(file, &info->prologueScreenTitle);
    SFileReadString(file, &info->prologueScreenSubtitle);
    if (info->fileFormat >= 25) {
        SFileReadFile(file, &info->fogStyle, sizeof(uint32_t), NULL, NULL);
        SFileReadFile(file, &info->fogStartZ, sizeof(float), NULL, NULL);
        SFileReadFile(file, &info->fogEndZ, sizeof(float), NULL, NULL);
        SFileReadFile(file, &info->fogDensity, sizeof(float), NULL, NULL);
        SFileReadFile(file, &info->fogColor, sizeof(color32_t), NULL, NULL);
        SFileReadFile(file, &info->weatherID, sizeof(uint32_t), NULL, NULL);
        if (info->fileFormat >= 39 && !CM_SkipBytes(file, 24)) return false;
        SFileReadString(file, &info->soundEnvironment);
        SFileReadFile(file, &info->lightEnvironmentTileset, sizeof(uint8_t), NULL, NULL);
        SFileReadFile(file, &info->waterColor, sizeof(color32_t), NULL, NULL);
    }
    if (info->fileFormat >= 28) {
        SFileReadFile(file, &info->scriptType, sizeof(uint32_t), NULL, NULL);
    }
    if (info->fileFormat >= 31) {
        SFileReadFile(file, &info->supportedModes, sizeof(uint32_t), NULL, NULL);
        SFileReadFile(file, &info->gameDataVersion, sizeof(uint32_t), NULL, NULL);
    }
    if (info->fileFormat >= 32) {
        SFileReadFile(file, &info->defaultZoomOverride, sizeof(uint32_t), NULL, NULL);
        SFileReadFile(file, &info->maximumZoomOverride, sizeof(uint32_t), NULL, NULL);
    }
    if (info->fileFormat >= 33) {
        SFileReadFile(file, &info->minimumZoomOverride, sizeof(uint32_t), NULL, NULL);
    }
    if (info->fileFormat >= 39 && !CM_SkipBytes(file, 40)) return false;

    uint32_t num_players = 0;
    uint32_t const min_player = info->fileFormat >= 31 ? 41 : 33;
    if (!CM_ReadBoundedCount(file, min_player, &num_players, "players")) return false;
    FOR_LOOP(i, num_players) {
        uint32_t playerNumber = 0;
        mapPlayer_t scratch = { 0 };
        mapPlayer_t *player;

        if (!CM_ReadExact(file, &playerNumber, sizeof(uint32_t))) return false;
        player = MapInfo_W3IPlayer(info, playerNumber, &scratch);
        player->used = true;
        SFileReadFile(file, &player->playerType, sizeof(playerType_t), NULL, NULL);
        SFileReadFile(file, &player->playerRace, sizeof(playerRace_t), NULL, NULL);
        SFileReadFile(file, &player->flags, sizeof(uint32_t), NULL, NULL);
        if (info->fileFormat >= 39 && (player->flags & MAP_PLAYER_EXTRA_WORD) && !CM_SkipBytes(file, 4)) return false;
        SFileReadString(file, &player->playerName);
        SFileReadFile(file, &player->startingPosition, sizeof(vec2_t), NULL, NULL);
        SFileReadFile(file, &player->allyLowPrioritiesFlags, sizeof(uint32_t), NULL, NULL);
        SFileReadFile(file, &player->allyHighPrioritiesFlags, sizeof(uint32_t), NULL, NULL);
        if (info->fileFormat >= 31) {
            SFileReadFile(file, &player->enemyLowPrioritiesFlags, sizeof(uint32_t), NULL, NULL);
            SFileReadFile(file, &player->enemyHighPrioritiesFlags, sizeof(uint32_t), NULL, NULL);
        }
        SAFE_DELETE(scratch.playerName, MemFree);
    }

    if (!CM_ReadBoundedCount(file, 9, &info->num_teams, "teams")) return false;
    if (info->num_teams > 0) info->teams = MemAlloc(sizeof(mapTeam_t) * info->num_teams);
    FOR_LOOP(i, info->num_teams) {
        mapTeam_t *force = &info->teams[i];
        SFileReadFile(file, &force->flags, sizeof(uint32_t), NULL, NULL);
        SFileReadFile(file, &force->playerMasks, sizeof(uint32_t), NULL, NULL);
        SFileReadString(file, &force->name);
    }
    return true;
}

/* Older editors may end the file between optional tables. */
static bool CM_ReadInfoTables(handle_t file, mapInfo_t *info) {
    if (SFileBytesRemaining(file) <= 1) return true;
    if (!CM_ReadBoundedCount(file, 16, &info->num_upgradeAvailabilities, "upgrades")) return false;
    if (info->num_upgradeAvailabilities > 0)
        info->upgradeAvailabilities = MemAlloc(sizeof(mapUpgradeAvailability_t) * info->num_upgradeAvailabilities);
    FOR_LOOP(i, info->num_upgradeAvailabilities) {
        mapUpgradeAvailability_t *upgrade = &info->upgradeAvailabilities[i];
        SFileReadFile(file, &upgrade->playerFlags, sizeof(uint32_t), NULL, NULL);
        SFileReadFile(file, &upgrade->upgradeID, sizeof(uint32_t), NULL, NULL);
        SFileReadFile(file, &upgrade->levelOfTheUpgrade, sizeof(uint32_t), NULL, NULL);
        SFileReadFile(file, &upgrade->availability, sizeof(upgradeAvailability_t), NULL, NULL);
    }

    if (SFileBytesRemaining(file) <= 1) return true;
    if (!CM_ReadBoundedCount(file, 8, &info->num_techAvailabilities, "techs")) return false;
    if (info->num_techAvailabilities > 0)
        info->techAvailabilities = MemAlloc(sizeof(mapTechAvailability_t) * info->num_techAvailabilities);
    FOR_LOOP(i, info->num_techAvailabilities) {
        mapTechAvailability_t *tech = &info->techAvailabilities[i];
        SFileReadFile(file, &tech->playerFlags, sizeof(uint32_t), NULL, NULL);
        SFileReadFile(file, &tech->techID, sizeof(uint32_t), NULL, NULL);
    }

    if (SFileBytesRemaining(file) <= 1) return true;
    if (!CM_ReadBoundedCount(file, 13, &info->num_randomUnits, "randomUnits")) return false;
    if (info->num_randomUnits > 0)
        info->randomUnits = MemAlloc(sizeof(mapRandomUnitTable_t) * info->num_randomUnits);
    FOR_LOOP(i, info->num_randomUnits) {
        mapRandomUnitTable_t *table = &info->randomUnits[i];
        SFileReadFile(file, &table->tableNumber, sizeof(uint32_t), NULL, NULL);
        SFileReadString(file, &table->tableName);
        if (!CM_ReadBoundedCount(file, 4, &table->num_positions, "randomUnitPositions")) return false;
        if (table->num_positions > 0) {
            table->positionTypes = MemAlloc(sizeof(mapRandomGroupPositionType_t) * table->num_positions);
            SFileReadFile(file,
                          table->positionTypes,
                          sizeof(mapRandomGroupPositionType_t) * table->num_positions,
                          NULL,
                          NULL);
        }
        if (!CM_ReadBoundedCount(file, 4 + table->num_positions * 4, &table->num_units, "randomUnitsEntries"))
            return false;
        if (table->num_units > 0) {
            table->units = MemAlloc(sizeof(mapRandomUnit_t) * table->num_units);
        }
        FOR_LOOP(j, table->num_units) {
            mapRandomUnit_t *unit = &table->units[j];
            SFileReadFile(file, &unit->chance, sizeof(uint32_t), NULL, NULL);
            if (table->num_positions > 0) {
                unit->itemIDs = MemAlloc(sizeof(uint32_t) * table->num_positions);
                SFileReadFile(file, unit->itemIDs, sizeof(uint32_t) * table->num_positions, NULL, NULL);
            }
        }
    }

    if (info->fileFormat >= 25 && SFileBytesRemaining(file) > 1) {
        if (!CM_ReadBoundedCount(file, 9, &info->num_randomItems, "randomItems")) return false;
        if (info->num_randomItems > 0)
            info->randomItems = MemAlloc(sizeof(mapRandomItemTable_t) * info->num_randomItems);
        FOR_LOOP(i, info->num_randomItems) {
            mapRandomItemTable_t *table = &info->randomItems[i];
            SFileReadFile(file, &table->tableNumber, sizeof(uint32_t), NULL, NULL);
            SFileReadString(file, &table->tableName);
            if (!CM_ReadBoundedCount(file, 4, &table->num_sets, "randomItemSets")) return false;
            if (table->num_sets > 0) {
                table->sets = MemAlloc(sizeof(mapRandomItemSet_t) * table->num_sets);
            }
            FOR_LOOP(j, table->num_sets) {
                mapRandomItemSet_t *set = &table->sets[j];
                if (!CM_ReadBoundedCount(file, 8, &set->num_items, "randomItemEntries")) return false;
                if (set->num_items > 0) {
                    set->items = MemAlloc(sizeof(mapRandomItem_t) * set->num_items);
                    SFileReadFile(file, set->items, sizeof(mapRandomItem_t) * set->num_items, NULL, NULL);
                }
            }
        }
    }
    return true;
}

bool CM_ReadInfoInto(handle_t archive, mapInfo_t *info, bool setup_only) {
    handle_t file;
    if (!archive || !info || !SFileOpenFileEx(archive, "war3map.w3i", SFILE_OPEN_FROM_MPQ, &file))
        return false;
    bool valid = CM_ReadSetupInfo(file, info) && (setup_only || CM_ReadInfoTables(file, info));
    SFileCloseFile(file);
    return valid;
}

void CM_ReadInfo(handle_t archive) {
    CM_ReadInfoInto(archive, &world.info, false);
}

void CM_FreeMapInfo(mapInfo_t *mapInfo) {
    mapTrigStr_t *string = mapInfo ? mapInfo->strings : NULL;

    if (!mapInfo) {
        return;
    }
    FOR_LOOP(i, MAX_PLAYERS) {
        SAFE_DELETE(mapInfo->players[i].playerName, MemFree);
    }
    FOR_LOOP(i, mapInfo->num_teams) {
        SAFE_DELETE(mapInfo->teams[i].name, MemFree);
    }
    FOR_LOOP(i, mapInfo->num_randomUnits) {
        FOR_LOOP(j, mapInfo->randomUnits[i].num_units) {
            SAFE_DELETE(mapInfo->randomUnits[i].units[j].itemIDs, MemFree);
        }
        SAFE_DELETE(mapInfo->randomUnits[i].units, MemFree);
        SAFE_DELETE(mapInfo->randomUnits[i].positionTypes, MemFree);
        SAFE_DELETE(mapInfo->randomUnits[i].tableName, MemFree);
    }
    FOR_LOOP(i, mapInfo->num_randomItems) {
        FOR_LOOP(j, mapInfo->randomItems[i].num_sets) {
            SAFE_DELETE(mapInfo->randomItems[i].sets[j].items, MemFree);
        }
        SAFE_DELETE(mapInfo->randomItems[i].sets, MemFree);
        SAFE_DELETE(mapInfo->randomItems[i].tableName, MemFree);
    }
    SAFE_DELETE(mapInfo->mapName, MemFree);
    SAFE_DELETE(mapInfo->mapAuthor, MemFree);
    SAFE_DELETE(mapInfo->mapDescription, MemFree);
    SAFE_DELETE(mapInfo->playersRecommended, MemFree);
    SAFE_DELETE(mapInfo->loadingScreenModel, MemFree);
    SAFE_DELETE(mapInfo->loadingScreenText, MemFree);
    SAFE_DELETE(mapInfo->loadingScreenTitle, MemFree);
    SAFE_DELETE(mapInfo->loadingScreenSubtitle, MemFree);
    SAFE_DELETE(mapInfo->prologueScreenModel, MemFree);
    SAFE_DELETE(mapInfo->prologueScreenText, MemFree);
    SAFE_DELETE(mapInfo->prologueScreenTitle, MemFree);
    SAFE_DELETE(mapInfo->prologueScreenSubtitle, MemFree);
    SAFE_DELETE(mapInfo->soundEnvironment, MemFree);
    SAFE_DELETE(mapInfo->teams, MemFree);
    SAFE_DELETE(mapInfo->upgradeAvailabilities, MemFree);
    SAFE_DELETE(mapInfo->techAvailabilities, MemFree);
    SAFE_DELETE(mapInfo->randomUnits, MemFree);
    SAFE_DELETE(mapInfo->randomItems, MemFree);
    while (string) {
        mapTrigStr_t *next = string->next;
        MemFree(string);
        string = next;
    }
    SAFE_DELETE(mapInfo->mapscript, MemFree);
}
