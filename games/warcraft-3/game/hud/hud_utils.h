#ifndef hud_utils_h
#define hud_utils_h

/* Missing authored text is represented by an empty, bounded HUD string. */
static inline void UI_CopyString(string_t out, uint32_t size, cstring_t text) {
    if (out && size) snprintf(out, size, "%s", text ? text : "");
}

/* ROC rows are label,sequence,model; TFT prepends a numeric expansion category (even for ROC campaigns). */
static inline bool UI_ParseLoadingRow(cstring_t row, uint32_t *sequence, string_t model) {
    int offset = 0;
    *sequence = 0; model[0] = 0;
    if (!row) return false;
    sscanf(row, "%*u,%n", &offset);
    /* The old fixed column indices read TFT's sequence as a filename; 255 bounds the PATHSTR output. */
    return sscanf(row + offset, "%*[^,],%u,%255[^,\r\n]", sequence, model) == 2;
}

/* Keep generated FDF frames and later proxy frames in one monotonically increasing wire namespace. */
static inline uint32_t UI_NextProxyFrameNumber(uint32_t next, uint32_t written) { return MAX(next, written + 1); }

/* The info panel's second damage block. Beyond weapsOn's attack-2 bit, dice and showUI2, retail hides an attack 2
 * that is attack 1 reaching one more target class: same attack type, and only trees (the workers', Ghoul's and
 * Shredder's chop) or only structures with attack 1's damage (Mortar Team, Meat Wagon, Demolisher, Cannon Tower).
 * Their rows set showUI2 1, and this showed the Peasant's chop as "Damage: 1 - 1"; a 1.29.2 capture shows one damage
 * block. Warsmash's CUnitData applies the same rule. `enabled` is the unit's weapsOn now (S_UnitWeaponsOn), not the
 * row's: research replaces it, and with attack 1 off there is no block for attack 2 to repeat. */
static inline bool UI_HasSecondAttack(UnitWeapons_t const *weapons, uint32_t enabled) {
    UnitWeapon_t const *one, *two;
    if (!weapons || !(enabled & 0x2)) return false;
    one = &weapons->attack1, two = &weapons->attack2;
    if (two->damageDice <= 0 || !two->showUI) return false;
    if (!(enabled & 0x1)) return true;
    if (strcasecmp(one->attackType ? one->attackType : "", two->attackType ? two->attackType : "")) return true;
    return two->targetsAllowed != WC3_TARGET_FLAG_TREE && (two->targetsAllowed != WC3_TARGET_FLAG_STRUCTURE
        || one->damageBase != two->damageBase || one->damageDice != two->damageDice
        || one->damageSides != two->damageSides);
}

/* Warcraft exposes two parallel status-icon skin families. Units whose type
 * has a matching weapon/armor upgrade use the normal infocard artwork; units
 * without that upgrade class use the corresponding Neutral artwork. The damage
 * keys are not named after the attack types: 1.29.2 showed a map skin's Melee
 * icon for a Normal attack and its Normal icon for a Spells attack (common.j's
 * ATTACK_TYPE_MELEE and ATTACK_TYPE_NORMAL; docs/games/warcraft-3/
 * economy-and-unit-presentation.md). The types' own names were used here, with
 * the Magic icon for Spells, so a map's Melee icon never showed. */
static inline void UI_InfoPanelIconSkinKey(cstring_t prefix, cstring_t type, bool has_upgrade,
                                    string_t out, uint32_t out_size) {
    char code[32];
    size_t length;

    if (!out || !out_size) return;
    out[0] = '\0';
    if (!prefix || !*prefix) return;
    if (!type || !*type)
        type = !strcasecmp(prefix, "Armor") ? "Small" : "Unknown";
    if (!strcasecmp(prefix, "Armor") && !strcasecmp(type, "heavy")) type = "Large";
    if (!strcasecmp(prefix, "Damage")) {
        if (!strcasecmp(type, "seige")) type = "Siege";
        else if (!strcasecmp(type, "normal")) type = "Melee";
        else if (!strcasecmp(type, "spells")) type = "Normal";
    }
    length = MIN(strlen(type), sizeof(code) - 1);
    memcpy(code, type, length);
    code[length] = '\0';
    code[0] = (char)toupper((unsigned char)code[0]);
    snprintf(out, out_size, "InfoPanelIcon%s%s%s", prefix, code, has_upgrade ? "" : "Neutral");
}
static inline void UI_SetPortraitFrameModel(frameDef_t *frame, uint32_t model) {
    frame->Type = FT_PORTRAIT;
    frame->Portrait.model = model;
}

/* Dynamic lists repeat authored row geometry; only the row index is runtime data. */
static inline frameDef_t *UI_CloneStackedRow(frameDef_t const *tmpl, frameDef_t *parent, uint32_t row) {
    frameDef_t *frame = UI_CloneFrameTree(tmpl, parent);
    if (frame) UI_SetPoint(frame, FRAMEPOINT_TOPLEFT, parent, FRAMEPOINT_TOPLEFT, 0.0f, -(float)row * frame->Height);
    return frame;
}

/* Correct stale war3skins attribute paths before they enter the image configstring table. */
static inline cstring_t UI_ResolveTextureAlias(cstring_t path) {
    static struct { cstring_t from, to; } const aliases[] = {
        { "HeroStrengthIcon", "UI\\Widgets\\Console\\Human\\infocard-heroattributes-str.blp" },
        { "HeroAgilityIcon", "UI\\Widgets\\Console\\Human\\infocard-heroattributes-agi.blp" },
        { "HeroIntelligenceIcon", "UI\\Widgets\\Console\\Human\\infocard-heroattributes-int.blp" },
        { "UI\\Widgets\\Console\\Human\\human-attribute-str.blp",
          "UI\\Widgets\\Console\\Human\\infocard-heroattributes-str.blp" },
        { "UI\\Widgets\\Console\\Human\\human-attribute-agi.blp",
          "UI\\Widgets\\Console\\Human\\infocard-heroattributes-agi.blp" },
        { "UI\\Widgets\\Console\\Human\\human-attribute-int.blp",
          "UI\\Widgets\\Console\\Human\\infocard-heroattributes-int.blp" },
    };
    FOR_LOOP(i, sizeof(aliases) / sizeof(aliases[0]))
        if (!strcasecmp(path, aliases[i].from)) return aliases[i].to;
    return path;
}

#endif
