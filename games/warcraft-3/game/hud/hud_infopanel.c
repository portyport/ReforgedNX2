/*
 * hud_infopanel.c — Info panel, multiselect, and per-frame update stubs.
 *
 * Builds the single-unit info panel (name, level, damage, armor, hero
 * attributes, XP bar, HP/mana), the multi-select grid, and the
 * build-queue overlay.  Also contains the stubbed entry points that
 * console_ui.c now handles client-side.
 */

#include "hud_local.h"
#include "script_console.h"
#include "hud_window_state.h"
#include "hud_portrait.h"
#include "hud_unit_art.h"
#include "hud_hold.h"
#include "hud_widget.h"
#include "player/widget_selection.h"
#include "upkeep_notice.h"
#include "hud_utils.h"
#include "hud/command_card_refresh.h"
#include "hud/hud_subgroup_commands.h"
#include "replay_console.h"
#include "../skills/s_skills.h"
#include "../skills/s_attack_bonus.h"
#include "../units/stock.h"
#include "audio/spoken_face.h"

#define DAMAGE_TOOLTIP_TIP_SIZE 256 // bytes; fits one localized label with color codes and NUL for tooltip formatting
#define DAMAGE_TOOLTIP_BODY_SIZE 1536 // bytes; fits the expanded damage/armor paragraphs and markup before serialization

/* Places of the selected unit's status icons, from the panel's top left at 0.488. The rows sit where they were drawn
 * from the panel's old 0.480 top. */
#define STATUS_RIGHT 0.100f // the right column's x
#define STATUS_ROW1_LEFT -0.03200f
#define STATUS_ROW1_RIGHT -0.03125f
#define STATUS_ROW2 -0.06250f

/* One damage block of the selected-unit panel: the wrapper that places it, the FDF tree it sends and the frames it
 * fills. WriteSelectedUnitStatusFrames fills the first with the first attack shown and the second with the next. */
typedef struct {
    frameDef_t *wrap, *root, *backdrop, *value, *level;
} infoPanelAttackBlock_t;
/* Warsmash anchors its 0.180 x 0.120 simple info panel at the bottom-centre
 * of the 0.800 x 0.600 UI. Cargo icons are TOPLEFT-relative to that panel at
 * y = -0.75 * frontQueueIconWidth. Convert that bottom-origin geometry to
 * Open Work Work's top-left proxy-frame coordinates instead of positioning the
 * slots in world-screen space above the status panel. */
static int timed_status_debug_level(void) {
    cstring_t value;

    value = gi.CvarString("wc3_timed_status_debug", "0");
    return value ? atoi(value) : 0;
}

static void timed_status_debug_dump(edict_t *ent, gameClient_t *viewer, cstring_t stage) {
    int const debug = timed_status_debug_level();
    uint32_t const now = G_Time();
    char unit_code[5] = { 0 };

    if (debug < 1 || !ent) return;
    memcpy(unit_code, &ent->class_id, 4);
    fprintf(stderr,
            "WC3_TIMED_STATUS server stage=%s unit=%u type=%s owner=%u viewer=%d now=%u\n",
            stage ? stage : "?", (unsigned)ent->s.number, unit_code,
            (unsigned)ent->s.player, viewer ? (int)viewer->ps.number : -1,
            (unsigned)now);
    FOR_LOOP(i, ent->unit_state ? MAX_UNIT_STATUSES : 0) {
        heroabilitystatus_t const *status = ent->unit_state->statuses + i;
        char code[5] = { 0 };
        int32_t remaining;

        if (!status->level) continue;
        memcpy(code, &status->code, 4);
        remaining = status->timestamp > now ? (int32_t)(status->timestamp - now) : 0;
        fprintf(stderr,
                "WC3_TIMED_STATUS server status slot=%u code=%s level=%u timestamp=%u duration_ms=%u remaining_ms=%ld eligible=%u fraction=%.4f\n",
                (unsigned)i, code, (unsigned)status->level,
                (unsigned)status->timestamp, (unsigned)status->duration_ms,
                (long)remaining, (unsigned)unit_statusshowstimedbar(status->code),
                unit_statusremainingfraction(status));
    }
}

static bool InfoPanelStringsResolved(void) {
    static cstring_t const required[] = {
        "COLON_DAMAGE",
        "COLON_ARMOR",
        "COLON_FOOD",
        "COLON_GOLD",
        "COLON_STRENGTH",
        "COLON_AGILITY",
        "COLON_INTELLECT",
        "COLON_STATUS",
    };

    FOR_LOOP(i, sizeof(required) / sizeof(required[0])) {
        cstring_t const value = UI_GetString(required[i]);
        if (!value || !strcmp(value, required[i])) return false;
    }
    return true;
}

static void InitStatusWrapper(frameDef_t *frame, float x, float y, float width, float height) {
    UI_InitFrame(frame, FT_SIMPLEFRAME);
    UI_SetSize(frame, width, height);
    UI_SetPoint(frame, FRAMEPOINT_TOPLEFT, hud.simple.SimpleInfoPanelUnitDetail,
                FRAMEPOINT_TOPLEFT, x, y);
}

void UI_LoadHudInfoPanel(void) {
    bool global_strings_loaded;
    bool infopanel_strings_loaded;

    if (hud.bottom.Type) return;

    /* FrameDef.toc registers both localized StringLists before any info-panel
     * frame definitions. Classic data splits the labels across them (for
     * example COLON_ARMOR is in GlobalStrings while COLON_DAMAGE and the Hero
     * attributes are in InfoPanelStrings), so load both before parsing frames
     * or unresolved IDs become baked into the cached templates. */
    global_strings_loaded = UI_EnsureFDF("UI\\FrameDef\\GlobalStrings.fdf");
    infopanel_strings_loaded = UI_EnsureFDF("UI\\FrameDef\\InfoPanelStrings.fdf");
    if (!global_strings_loaded) {
        fprintf(stderr, "UI_LoadHudInfoPanel: missing UI\\FrameDef\\GlobalStrings.fdf; cannot resolve info-panel string IDs\n");
    }
    if (!infopanel_strings_loaded && !InfoPanelStringsResolved()) {
        fprintf(stderr, "UI_LoadHudInfoPanel: missing UI\\FrameDef\\InfoPanelStrings.fdf and required info-panel strings are unresolved\n");
    }

    InfoPanelUnitDetail_Load(&hud.unit);
    InfoPanelBuildingDetail_Load(&hud.building);
    if (!global_strings_loaded || !InfoPanelStringsResolved() || !SimpleInfoPanel_Load(&hud.simple)) {
        fprintf(stderr, "UI_LoadHudInfoPanel: missing UI\\FrameDef\\UI\\SimpleInfoPanel.fdf status templates\n");
    } else {
        /* The retail SimpleInfoPanel FDF owns every icon/label/value offset.
         * The game only supplies the dynamic wrappers that WC3 repositions
         * according to attack count and Hero state. */
        hud.attack2_icon = UI_CloneFrameTree(hud.simple.SimpleInfoPanelIconDamage, NULL);
        if (hud.attack2_icon) {
            hud.attack2_icon_backdrop = UI_FindChildFrame(hud.attack2_icon, "InfoPanelIconBackdrop");
            hud.attack2_icon_level = UI_FindChildFrame(hud.attack2_icon, "InfoPanelIconLevel");
            hud.attack2_icon_label = UI_FindChildFrame(hud.attack2_icon, "InfoPanelIconLabel");
            hud.attack2_icon_value = UI_FindChildFrame(hud.attack2_icon, "InfoPanelIconValue");
        }
        if (!hud.attack2_icon || !hud.attack2_icon_backdrop || !hud.attack2_icon_level ||
            !hud.attack2_icon_label || !hud.attack2_icon_value) {
            fprintf(stderr, "UI_LoadHudInfoPanel: failed to clone SimpleInfoPanelIconDamage context 1\n");
            hud.simple.SimpleInfoPanelUnitDetail = NULL;
        }
    }

    /* The panel frame is native: 0.180 x 0.112 on the console's bottom edge, as Warsmash places it. Its top is where
     * the FDF's `Anchor TOP,0,0` names start; a 1.29.2 frame draws the name's cap top at 0.4875 and the first status
     * icon at 0.5183 (0.488 + 0.030125). It was 0.120 high, which drew every name, class line and Hero XP bar 0.008
     * above retail. UI_SetPoint Y uses the FDF convention (negative = downward from TOPLEFT): pass -(0.488). */
    UI_InitFrame(&hud.bottom, FT_SIMPLEFRAME);
    UI_SetSize(&hud.bottom, 0.180f, 0.112f);
    UI_SetPoint(&hud.bottom, FRAMEPOINT_TOPLEFT, NULL, FRAMEPOINT_TOPLEFT, 0.310f, -(UI_BASE_HEIGHT - 0.112f));

    if (hud.simple.SimpleInfoPanelUnitDetail) {
        InitStatusWrapper(&hud.attack1, 0.000f, STATUS_ROW1_LEFT, 0.100f, 0.030125f);
        InitStatusWrapper(&hud.attack2, STATUS_RIGHT, STATUS_ROW1_RIGHT, 0.100f, 0.030125f);
        InitStatusWrapper(&hud.hero,    STATUS_RIGHT, -0.02900f, 0.100f, 0.062500f);
        /* WriteSelectedUnitStatusFrames moves these four for every unit. */
        InitStatusWrapper(&hud.armor,   0.000f, STATUS_ROW2, 0.100f, 0.030125f);
        InitStatusWrapper(&hud.rank,    STATUS_RIGHT, STATUS_ROW1_RIGHT, 0.100f, 0.030125f);
        InitStatusWrapper(&hud.food,    STATUS_RIGHT, STATUS_ROW1_RIGHT, 0.100f, 0.030125f);
        InitStatusWrapper(&hud.gold,    0.000f, STATUS_ROW1_LEFT, 0.100f, 0.030125f);

        /* Bind the runtime-controlled status bars to the retail FDF geometry.
         * The FDF owns their anchors; Warsmash supplies only width, textures,
         * colour and the live progress value. */
        UI_SetSize(hud.simple.SimpleHeroLevelBar, 0.180f, hud.simple.SimpleHeroLevelBar->Height);
        UI_SetTexture(hud.simple.SimpleHeroLevelBar, "SimpleXpBarConsole", false);
        UI_SetTexture2(hud.simple.SimpleHeroLevelBar, "SimpleXpBarBorder", false);
        hud.simple.SimpleHeroLevelBar->Color = MAKE(color32_t, 138, 0, 131, 255);
        UI_SetSize(hud.simple.SimpleProgressIndicator, 0.180f, hud.simple.SimpleProgressIndicator->Height);
        UI_SetTexture(hud.simple.SimpleProgressIndicator, "SimpleProgressBarConsole", false);
        UI_SetTexture2(hud.simple.SimpleProgressIndicator, "SimpleProgressBarBorder", false);
        hud.simple.SimpleProgressIndicator->Color = MAKE(color32_t, 65, 130, 210, 255);
        UI_SetHidden(hud.simple.SimpleProgressIndicator, true);
        UI_SetSize(hud.simple.SimpleBuildTimeIndicator, 0.10538f, 0.0103f);
        UI_SetTexture(hud.simple.SimpleBuildTimeIndicator,
                      "SimpleBuildTimeIndicator", false);
        UI_SetTexture2(hud.simple.SimpleBuildTimeIndicator,
                       "SimpleBuildTimeIndicatorBorder", false);
        UI_SetSize(hud.simple.SimpleBuildQueueBackdrop, 0.180f, 0.090f);

        /* Warsmash's status strip is runtime-owned rather than defined by the
         * retail SimpleInfoPanel FDF.  Keep its geometry relative to the retail
         * unit-detail frame: label at BOTTOMLEFT + (0.03, 0.003), then 0.015
         * icons chained left-to-right with a 0.001 gap. */
        UI_InitFrame(&hud.buff_label, FT_STRING);
        snprintf(hud.buff_label.Name, sizeof(hud.buff_label.Name), "SmashBuffStatusBar");
        UI_SetSize(&hud.buff_label, 0.035f, 0.010f);
        UI_SetPoint(&hud.buff_label, FRAMEPOINT_BOTTOMLEFT, hud.simple.SimpleInfoPanelUnitDetail,
                    FRAMEPOINT_BOTTOMLEFT, 0.030f, 0.003f);
        hud.buff_label.Font.Size = 0.010f;
        hud.buff_label.Font.Index = GI_FontIndex(&gi, Theme_String("MasterFont", "Fonts\\FRIZQT__.TTF"), HUD_FONT_SIZE);
        hud.buff_label.Font.Justification.Horizontal = FONT_JUSTIFYLEFT;
        hud.buff_label.Font.Justification.Vertical = FONT_JUSTIFYMIDDLE;
        UI_SetText(&hud.buff_label, "%s", UI_GetString("COLON_STATUS"));

        FOR_LOOP(i, MAX_UNIT_STATUSES) {
            UI_InitFrame(&hud.buff_icon[i], FT_SIMPLEFRAME);
            snprintf(hud.buff_icon[i].Name, sizeof(hud.buff_icon[i].Name),
                     "SmashBuffStatusBarIcon%u", i);
            UI_SetSize(&hud.buff_icon[i], 0.015f, 0.015f);
            UI_SetPoint(&hud.buff_icon[i], FRAMEPOINT_LEFT,
                        i ? &hud.buff_icon[i - 1] : &hud.buff_label,
                        FRAMEPOINT_RIGHT, 0.001f, 0.0f);

            UI_InitFrame(&hud.buff_tex[i], FT_TEXTURE);
            snprintf(hud.buff_tex[i].Name, sizeof(hud.buff_tex[i].Name),
                     "SmashBuffStatusBarIcon%uTexture", i);
            UI_SetParent(&hud.buff_tex[i], &hud.buff_icon[i]);
            UI_SetAllPoints(&hud.buff_tex[i]);
        }
    }
}

static void HideLegacyUnitStats(void) {
    frameDef_t *const frames_to_hide[] = {
        hud.unit.DefenseLabel, hud.unit.DefenseValue,
        hud.unit.AttackLabel1, hud.unit.AttackValue1,
        hud.unit.AttackLabel2, hud.unit.AttackValue2,
        hud.unit.SpeedTitle, hud.unit.SpeedValue,
        hud.unit.RangeTitle1, hud.unit.RangeValue1,
        hud.unit.RangeTitle2, hud.unit.RangeValue2,
        hud.unit.IconBackdrop1, hud.unit.IconValue1,
        hud.unit.IconBackdrop2, hud.unit.IconValue2,
        hud.unit.IconBackdrop3, hud.unit.IconValue3,
        hud.unit.IconBackdrop4, hud.unit.IconValue4,
    };
    FOR_LOOP(i, sizeof(frames_to_hide) / sizeof(frames_to_hide[0]))
        UI_SetHidden(frames_to_hide[i], true);
}

/* An attack's damage as the panel shows it: base + dice to base + dice x sides, never below 0. */
static void AttackDamageRange(unitAttack_t const *atk, int32_t range[2]) {
    range[0] = MAX(0, (int32_t)(atk->damageBase + atk->numberOfDice));
    range[1] = MAX(0, (int32_t)(atk->damageBase + atk->numberOfDice * atk->sidesPerDie));
}

/* All a hit adds to that range: the equipment's damage, a timed item's, and what auras and statuses add. */
static int32_t AttackDamageBonus(edict_t *ent, unitAttack_t const *atk) {
    return (int32_t)(atk->temporaryDamageBonus + S_AttackBonus(ent, S_AttackAverage(atk)) +
                     unit_status_modifier_total(ent, WC3_STATUS_MOD_ATTACK_DAMAGE_FLAT));
}

/* Fix (#3125): the bonus is one green or red number, for every aura and status (input-damage-bonus.j). Roar's stood
 * there in place of the equipment's, Inner Fire's as a percentage, and no aura or curse showed any. */
static void FormatAttackDamage(char *buffer, size_t buffer_size, edict_t *ent, unitAttack_t const *atk) {
    int32_t const bonus = AttackDamageBonus(ent, atk);
    int32_t range[2];
    AttackDamageRange(atk, range);
    if (!bonus) snprintf(buffer, buffer_size, "%ld - %ld", (long)range[0], (long)range[1]);
    else snprintf(buffer, buffer_size, "%ld - %ld |cff%s%+ld|r", (long)range[0], (long)range[1],
                  bonus > 0 ? "00ff00" : "ff0000", (long)bonus);
}

static void AppendInfoPanelBonus(char *body, size_t body_size, cstring_t label, float bonus) {
    size_t const used = body ? strlen(body) : 0;
    int const value = (int)bonus;
    if (!body || !label || !body_size || used >= body_size || !value) return;
    snprintf(body + used, body_size - used, "\n%s: %s%d|r", label,
             value > 0 ? "|cff00ff00+" : "|cffff0000", value);
}

#ifdef BZ_TESTS
void UI_TestFormatAttackDamage(char *buffer, size_t buffer_size, edict_t *ent, unitAttack_t const *atk) {
    FormatAttackDamage(buffer, buffer_size, ent, atk);
}
#endif

static void FormatArmorValue(char *buffer, size_t buffer_size, edict_t const *ent) {
    float const temporary_bonus = ent->unit_state ? ent->unit_state->temporary_armor_bonus : 0.0f;
    float const total = G_UnitArmorValue(ent);
    float const base_raw = (ent->unit_state ? ent->unit_state->armor_value : 0.0f) - temporary_bonus;
    float const bonus = total - base_raw;
    long const base = lroundf(base_raw);

    if (bonus == 0.0f) {
        snprintf(buffer, buffer_size, "%ld", base);
        return;
    }

    /* Adding a whole bonus back to the base avoids rounding noise from subtracting fractional armor. */
    bool const whole = base_raw + roundf(bonus) == total;
    cstring_t const color = bonus > 0.0f ? "|cff00ff00" : "|cffff0000";
    double const shown_bonus = round((double)bonus * 10.0) / 10.0;
    snprintf(buffer, buffer_size, "%ld %s%+.*f|r", base, color, whole ? 0 : 1, shown_bonus);
}

/* The attacks (0 = attack 1, 1 = attack 2) the panel shows, in block order: one per attack the unit can use now. It
 * read the type's static weapsOn, so a Flying Machine kept one block after Flying Machine Bombs and a Chimaera showed
 * its siege attack before Corrosive Breath turned it on; S_UnitWeaponsOn is the mask combat reads. Retail's hidden
 * attack 2 (UI_HasSecondAttack) stays hidden; War Club's Attack 2 is the unit's weapon while it holds. */
static uint32_t InfoPanelAttacks(edict_t const *ent, uint32_t slots[2]) {
    uint32_t const on = S_UnitWeaponsOn(ent);
    uint32_t count = 0;
    if ((on & 1u) && ent->unit_state->attack1.numberOfDice > 0) slots[count++] = 0;
    if (ent->unit_state->attack2.numberOfDice > 0 &&
        (S_WarClubActive(ent) ? on & 2u : UI_HasSecondAttack(ent->data.UnitWeapons, on)))
        slots[count++] = 1;
    return count;
}

static void WriteLegacyUnitStats(edict_t *ent, uint32_t const slots[2], uint32_t count, bool is_hero,
                                 uint32_t level) {
    frameDef_t *const blocks[2][4] = {
        { hud.unit.AttackLabel1, hud.unit.AttackValue1, hud.unit.RangeTitle1, hud.unit.RangeValue1 },
        { hud.unit.AttackLabel2, hud.unit.AttackValue2, hud.unit.RangeTitle2, hud.unit.RangeValue2 },
    };
    char buffer[128];

    FOR_LOOP(i, 2) {
        unitAttack_t const *atk = i < count && slots[i] ? &ent->unit_state->attack2 : &ent->unit_state->attack1;
        UI_SetText(blocks[i][0], "Damage:");
        FormatAttackDamage(buffer, sizeof(buffer), ent, atk);
        UI_SetText(blocks[i][1], "%s", buffer);
        UI_SetText(blocks[i][2], "Range:");
        UI_SetText(blocks[i][3], "%d", (int)(atk->range + 0.5f));
        /* The first block always showed, as "0 - 0" for a unit with no attack; the second hid without attack 2. */
        FOR_LOOP(f, 4) UI_SetHidden(blocks[i][f], i >= count);
    }
    UI_SetText(hud.unit.DefenseLabel, "Armor:");
    if (S_UnitInvulnerable(ent)) UI_SetText(hud.unit.DefenseValue, "%s", UI_GetString("INVULNERABLE"));
    else {
        FormatArmorValue(buffer, sizeof(buffer), ent);
        UI_SetText(hud.unit.DefenseValue, "%s", buffer);
    }
    UI_SetText(hud.unit.SpeedTitle, "Speed:");
    UI_SetText(hud.unit.SpeedValue, "%d", (int)(ent->unitinfo.MoveSpeed + 0.5f));

    if (is_hero) {
        cstring_t const prim = ent->data.UnitBalance->primaryAttribute;
        struct { cstring_t code; uint32_t val; } attrs[3] = {
            { "STR", ent->unit_state->hero.str }, { "AGI", ent->unit_state->hero.agi }, { "INT", ent->unit_state->hero.intel },
        };
        frameDef_t *icon_values[3] = {
            hud.unit.IconValue1, hud.unit.IconValue2, hud.unit.IconValue3,
        };

        /* The frames are NULL when InfoPanelUnitDetail.fdf did not load: UI_SetText skips them. */
        FOR_LOOP(a, 3) {
            bool const isprim = prim && !strcmp(prim, attrs[a].code);
            UI_SetText(icon_values[a], "%lu", (unsigned long)attrs[a].val);
            if (icon_values[a]) icon_values[a]->Font.Color = isprim ? MAKE(color32_t, 120, 230, 120, 255) : COLOR32_WHITE;
        }

        uint32_t const need = G_HeroXPForLevel(level + 1);
        uint32_t const have = G_HeroXPForLevel(level);
        if (need > have) {
            snprintf(buffer, sizeof(buffer), "XP: %lu / %lu",
                     (unsigned long)(ent->unit_state->hero.xp - (ent->unit_state->hero.xp < have ? ent->unit_state->hero.xp : have)),
                     (unsigned long)(need - have));
            UI_SetText(hud.unit.IconValue4, "%s", buffer);
            if (hud.unit.IconValue4) hud.unit.IconValue4->Font.Color = MAKE(color32_t, 200, 200, 200, 255);
        }
    }
}

/* Probe as the renderer loads: a .tga name finds its .blp (Pokemon Defense names BTNpower-punch.tga and imports the
 * .blp). Reading only the exact name dropped those icons, which 1.29.2 shows. */
static bool InfoPanelTextureExists(cstring_t path) {
    return path && *path && UI_TextureAssetExists(UI_ResolveTextureAlias(path));
}

static int InfoPanelIconTypeIndex(cstring_t prefix, cstring_t type, cstring_t *normalized) {
    static cstring_t const damage_types[] = {
        "Unknown", "Normal", "Pierce", "Siege", "Spells", "Chaos", "Magic", "Hero",
    };
    static cstring_t const armor_types[] = {
        "Small", "Medium", "Large", "Fort", "Normal", "Hero", "Divine", "None",
    };
    cstring_t const *types;
    cstring_t fallback;

    if (!strcasecmp(prefix, "Armor")) {
        types = armor_types;
        fallback = armor_types[0];
        if (type && !strcasecmp(type, "heavy")) type = "Large";
    } else {
        types = damage_types;
        fallback = damage_types[0];
        if (type && !strcasecmp(type, "seige")) type = "Siege";
    }
    if (type && *type) {
        FOR_LOOP(i, 8) {
            if (!strcasecmp(type, types[i])) {
                if (normalized) *normalized = types[i];
                return (int)i;
            }
        }
    }
    if (normalized) *normalized = fallback;
    return 0;
}

static cstring_t InfoPanelThemeIcon(cstring_t prefix, cstring_t type, bool has_upgrade) {
    char key[96];

    UI_InfoPanelIconSkinKey(prefix, type, has_upgrade, key, sizeof(key));
    return Theme_String(key, NULL);
}

static cstring_t ResolveTypedInfoPanelIcon(cstring_t prefix, cstring_t type, bool has_upgrade) {
    cstring_t normalized;
    cstring_t texture, fallback;
    int const family = !strcasecmp(prefix, "Armor") ? 1 : 0;
    int const type_index = InfoPanelIconTypeIndex(prefix, type, &normalized);
    int const upgrade_index = has_upgrade ? 1 : 0;
    infoPanelIconCache_t *cache = &hud.icon_cache[family][type_index][upgrade_index];

    if (cache->resolved) return cache->texture[0] ? cache->texture : NULL;
    cache->resolved = true;

    texture = InfoPanelThemeIcon(prefix, normalized, has_upgrade);
    if (texture && *texture && InfoPanelTextureExists(texture)) {
        UI_CopyString(cache->texture, sizeof(cache->texture), texture);
        return cache->texture;
    }

    if (!has_upgrade) {
        /* InfoPanelIconBackdrops in Warsmash tries the Neutral texture first,
         * then retries the same attack/defense type from the normal family if
         * the Neutral asset fails to load (not merely when its skin key is
         * absent). This is especially important for stock HeroNeutral entries
         * whose path may be unavailable in a particular archive set. */
        fallback = InfoPanelThemeIcon(prefix, normalized, true);
        if (fallback && *fallback && InfoPanelTextureExists(fallback)) {
            fprintf(stderr, "WC3 info panel: %s %s Neutral icon '%s' unavailable; using '%s'\n",
                    prefix, normalized, texture && *texture ? texture : "<missing skin field>", fallback);
            UI_CopyString(cache->texture, sizeof(cache->texture), fallback);
            return cache->texture;
        }
    }

    fprintf(stderr, "WC3 info panel: missing %s %s%s icon '%s'\n", prefix, normalized,
            has_upgrade ? "" : " Neutral", texture && *texture ? texture : "<missing skin field>");
    cache->texture[0] = '\0';
    return NULL;
}

#ifdef BZ_TESTS
void UI_TestResetInfoPanelIconCache(void) { memset(hud.icon_cache, 0, sizeof(hud.icon_cache)); }
cstring_t UI_TestResolveTypedInfoPanelIcon(cstring_t prefix, cstring_t type, bool has_upgrade) {
    return ResolveTypedInfoPanelIcon(prefix, type, has_upgrade);
}
#endif

/* The armor icon showed the unit type's defType, so a Burrow kept the Heavy icon after Reinforced Defenses (rart) while
 * its tooltip, which reads the unit, already said Fortified. Both read the unit's own defense type now. */
static cstring_t InfoPanelArmorType(edict_t const *ent) { return defense_type[MIN(ent->unit_state->defense_type, 7u)]; }

#define INFO_PANEL_ARMOR_HERO 5 // defense_type index of "hero"
#define INFO_PANEL_ARMOR_DIVINE 6 // defense_type index of "divine"

/* Whether the armor icon takes InfoPanelIconArmor<Type> rather than <Type>Neutral. 1.29.2, with a map skin replacing
 * either key or both (tools/parity/probes/armor-icon.j): a unit without an armor upgrade shows the upgradeable key for
 * Hero and Divine (Element TD's Builder) and the Neutral icon for every other type. None counted as the first two
 * here, so a Priest got the art with the empty level box (#2919). */
static bool InfoPanelArmorUpgradeArt(edict_t const *ent, uint32_t upgrade) {
    uint32_t const type = ent->unit_state->defense_type;
    return upgrade || type == INFO_PANEL_ARMOR_HERO || type == INFO_PANEL_ARMOR_DIVINE;
}

#ifdef BZ_TESTS
cstring_t UI_TestInfoPanelArmorType(edict_t const *ent) { return InfoPanelArmorType(ent); }
#endif

static void SetTypedInfoPanelIcon(frameDef_t *frame, cstring_t prefix, cstring_t type, bool has_upgrade) {
    cstring_t texture;

    if (!frame || !prefix) return;
    texture = ResolveTypedInfoPanelIcon(prefix, type, has_upgrade);
    if (!texture) {
        /* Warsmash's backdrop table stores NULL when neither candidate loads.
         * Clear the frame instead of retaining artwork from the last unit. */
        frame->Texture.Image = 0;
        return;
    }
    UI_SetTexture(frame, texture, false);
}

static void SetHeroPrimaryAttributeIcon(cstring_t primary) {
    cstring_t key = "InfoPanelIconHeroIconSTR";
    cstring_t texture;

    if (!hud.simple.InfoPanelIconHeroIcon) return;
    if (primary && !strcmp(primary, "AGI")) key = "InfoPanelIconHeroIconAGI";
    else if (primary && !strcmp(primary, "INT")) key = "InfoPanelIconHeroIconINT";
    texture = Theme_String(key, NULL);
    if (!texture || !*texture) {
        fprintf(stderr, "SetHeroPrimaryAttributeIcon: missing war3skins key %s\n", key);
        return;
    }
    UI_SetTexture(hud.simple.InfoPanelIconHeroIcon, texture, false);
}

static cstring_t InfoPanelString(cstring_t key, cstring_t fallback);

static float InfoPanelHeroAttributeValue(cstring_t key, float fallback) {
    cstring_t value = Stb_IniCacheFind(&game.config.misc, "Misc", key);
    return value && *value ? (float)atof(value) : fallback;
}

static void AppendHeroAttributeLine(char *body, size_t body_size, cstring_t line) {
    size_t const used = strlen(body);
    if (!line || !*line || used >= body_size) return;
    snprintf(body + used, body_size - used, "%s - %s", used ? "\n" : "", line);
}

/* An attribute's effect is detail: with Enhanced Tooltips off 1.29.2 lists the attributes alone. */
static void AppendHeroBonusLine(char *body, size_t body_size, cstring_t line) {
    size_t const used = strlen(body);
    if (!line || !*line || used >= body_size) return;
    snprintf(body + used, body_size - used, "%c%s%s%c", UI_TOOLTIP_DETAIL_BEGIN, used ? "\n" : "", line,
             UI_TOOLTIP_DETAIL_END);
}

/* One tooltip detail marker at the end of `body`. */
static void InfoPanelAppendMark(char *body, size_t body_size, char mark) {
    size_t const used = strlen(body);
    if (used + 1 < body_size) body[used] = mark, body[used + 1] = '\0';
}

static void FormatHeroAttributesTooltip(char *tip, size_t tip_size, char *body,
                                        size_t body_size, cstring_t primary) {
    static cstring_t const labels[3] = { "COLON_STRENGTH", "COLON_AGILITY", "COLON_INTELLECT" };
    static cstring_t const fallbacks[3] = { "Strength:", "Agility:", "Intelligence:" };
    float const hp_per_strength = InfoPanelHeroAttributeValue("StrHitPointBonus", 25.0f);
    float const armor_per_agility = game.constants.combatConstantsLoaded
        ? game.constants.agiDefenseBonus : InfoPanelHeroAttributeValue("AgiDefenseBonus", 0.3f);
    float const damage_per_primary = game.constants.combatConstantsLoaded
        ? game.constants.strAttackBonus : InfoPanelHeroAttributeValue("StrAttackBonus", 1.0f);
    float const mana_per_intelligence = InfoPanelHeroAttributeValue("IntManaBonus", 15.0f);
    size_t used;

    if (!tip || !tip_size || !body || !body_size) return;
    snprintf(tip, tip_size, "%s", InfoPanelString("COLON_HERO_ATTRIBUTES", "Hero Attributes:"));
    body[0] = '\0';
    FOR_LOOP(i, 3) {
        cstring_t const attribute = i == 0 ? "STR" : i == 1 ? "AGI" : "INT";
        bool const is_primary = primary && !strcmp(primary, attribute);
        used = strlen(body);
        if (used < body_size)
            snprintf(body + used, body_size - used, "%s%s", used ? "\n" : "",
                     InfoPanelString(labels[i], fallbacks[i]));
        if (is_primary) {
            char line[256];
            AppendHeroAttributeLine(body, body_size,
                InfoPanelString("PRIMARY_ATTRIBUTE", "Primary Attribute"));
            snprintf(line, sizeof(line), InfoPanelString("BONUS_DAMAGE",
                     " - Each point increases damage by %d"), (int)(damage_per_primary + 0.5f));
            AppendHeroBonusLine(body, body_size, line);
        }
        if (i == 0) {
            char line[256];
            snprintf(line, sizeof(line), InfoPanelString("BONUS_HITPOINTS",
                     " - Each point increases hit points by %d"), (int)(hp_per_strength + 0.5f));
            AppendHeroBonusLine(body, body_size, line);
            AppendHeroBonusLine(body, body_size,
                InfoPanelString("BONUS_HPREGEN", " - Each point increases hit point regeneration"));
        } else if (i == 1) {
            char line[256];
            uint32_t const agility_per_armor = armor_per_agility > 0.0f
                ? MAX(1u, (uint32_t)(1.0f / armor_per_agility)) : 0;
            snprintf(line, sizeof(line), InfoPanelString("BONUS_DEFENSE_FIXED",
                     " - Every %d points increase armor by 1"), (int)agility_per_armor);
            AppendHeroBonusLine(body, body_size, line);
            AppendHeroBonusLine(body, body_size,
                InfoPanelString("BONUS_ATTACK_SPEED", " - Each point increases attack speed"));
        } else {
            char line[256];
            snprintf(line, sizeof(line), InfoPanelString("BONUS_MANA",
                     " - Each point increases mana by %d"), (int)(mana_per_intelligence + 0.5f));
            AppendHeroBonusLine(body, body_size, line);
            AppendHeroBonusLine(body, body_size,
                InfoPanelString("BONUS_MANAREGEN", " - Each point increases mana regeneration"));
        }
    }
}

static void SetHeroAttributesTooltip(frameDef_t *icon, cstring_t primary) {
    static char tip[128];
    static char body[1536];

    if (!icon) return;
    FormatHeroAttributesTooltip(tip, sizeof(tip), body, sizeof(body), primary);
    icon->Tip = tip;
    icon->Ubertip = body;
}

static void RefreshSimpleInfoPanelStrings(void) {
    if (!hud.simple.SimpleInfoPanelUnitDetail) return;
    UI_SetText(hud.simple.InfoPanelIconLabel, "%s", UI_GetString("COLON_DAMAGE"));
    if (hud.attack2_icon_label) UI_SetText(hud.attack2_icon_label, "%s", UI_GetString("COLON_DAMAGE"));
    UI_SetText(hud.simple.InfoPanelIconLabel_2, "%s", UI_GetString("COLON_ARMOR"));
    /* Fix (#1878): SimpleInfoPanel.fdf's food label text, COLON_FOOD ("Essen:" in the German 1.29.2); this wrote
     * COLON_FOOD_PROVIDED ("Essen prod.:"). */
    UI_SetText(hud.simple.InfoPanelIconLabel_4, "%s", UI_GetString("COLON_FOOD"));
    UI_SetText(hud.simple.InfoPanelIconLabel_5, "%s", UI_GetString("COLON_GOLD"));
    UI_SetText(hud.simple.InfoPanelIconHeroStrengthLabel, "%s", UI_GetString("COLON_STRENGTH"));
    UI_SetText(hud.simple.InfoPanelIconHeroAgilityLabel, "%s", UI_GetString("COLON_AGILITY"));
    UI_SetText(hud.simple.InfoPanelIconHeroIntellectLabel, "%s", UI_GetString("COLON_INTELLECT"));
    UI_SetText(&hud.buff_label, "%s", UI_GetString("COLON_STATUS"));
}

static uint32_t UnitWeaponUpgrade(edict_t *ent) {
    static cstring_t const classes[] = { "melee", "ranged", "artillery" };

    if (!ent || !ent->data.UnitBalance) return 0;
    FOR_LOOP(i, sizeof(classes) / sizeof(classes[0])) {
        uint32_t const upgrade = G_GetUnitUpgradeForClass(ent, classes[i]);
        if (upgrade) return upgrade;
    }
    return 0;
}

static uint32_t UnitArmorUpgrade(edict_t *ent) {
    if (!ent || !ent->data.UnitBalance) return 0;
    return G_GetUnitUpgradeForClass(ent, "armor");
}

#ifdef BZ_TESTS
bool UI_TestInfoPanelArmorUpgradeArt(edict_t *ent) { return InfoPanelArmorUpgradeArt(ent, UnitArmorUpgrade(ent)); }
#endif

static cstring_t InfoPanelString(cstring_t key, cstring_t fallback) {
    cstring_t value = key ? UI_GetString(key) : NULL;
    return value && *value && strcmp(value, key) ? value : fallback;
}

static bool InfoPanelCsvToken(cstring_t list, uint32_t index, char *out, size_t out_size) {
    uint32_t current = 0;
    bool quoted = false;
    size_t written = 0;
    cstring_t p = list;

    if (!out || !out_size) return false;
    out[0] = '\0';
    if (!list) return false;
    while (true) {
        char const ch = *p;
        if (!ch || (ch == ',' && !quoted)) {
            if (current == index) {
                while (written && (out[written - 1] == ' ' || out[written - 1] == '\t')) written--;
                out[written] = '\0';
                return written > 0;
            }
            current++;
            written = 0;
            if (!ch) return false;
            p++;
            while (*p == ' ' || *p == '\t') p++;
            continue;
        }
        if (ch == '"') quoted = !quoted;
        else if (current == index && written + 1 < out_size) out[written++] = ch;
        p++;
    }
}

static void InfoPanelDecodeNewlines(char *text) {
    char *read = text;
    char *write = text;
    if (!text) return;
    while (*read) {
        if (read[0] == '|' && read[1] == 'n') {
            *write++ = '\n';
            read += 2;
        } else *write++ = *read++;
    }
    *write = '\0';
}

static void FormatCasterRankTooltip(char *tip, size_t tip_size, char *body,
                                    size_t body_size, cstring_t rank_names,
                                    cstring_t rank_spells, cstring_t upgrade_names,
                                    uint32_t rank) {
    char rank_name[128] = "Initiate";
    char upgrade_name[256] = "";
    char spells[768] = "";
    char upgrade[384] = "";
    cstring_t upgrade_format;

    if (!tip || !tip_size || !body || !body_size) return;
    InfoPanelCsvToken(rank_names, rank, rank_name, sizeof(rank_name));
    InfoPanelCsvToken(upgrade_names, rank, upgrade_name, sizeof(upgrade_name));
    InfoPanelCsvToken(rank_spells, rank, spells, sizeof(spells));
    InfoPanelDecodeNewlines(spells);
    if (*upgrade_name) {
        upgrade_format = InfoPanelString("UPGRADE_TOOLTIP", "%s - Level %d");
        snprintf(upgrade, sizeof(upgrade), upgrade_format, G_LevelString(upgrade_name), (int)rank);
    }
    snprintf(tip, tip_size, "%s", InfoPanelString("COLON_RANK", "Rank:"));
    snprintf(body, body_size, "%s %s\n%s %s",
             InfoPanelString("COLON_NAME", "Name:"), G_LevelString(rank_name),
             InfoPanelString("COLON_UPGRADE", "Upgrade:"), upgrade);
    if (*spells) {
        size_t const used = strlen(body);
        if (used < body_size)
            snprintf(body + used, body_size - used, "\n\n%s\n%s",
                     InfoPanelString("COLON_SPELLS", "Spells:"), spells);
    }
}

static void SetCasterRankTooltip(frameDef_t *icon, UnitProfile_t const *profile,
                                 cstring_t upgrade_names, uint32_t rank) {
    static char tip[128];
    static char body[1536];

    if (!icon || !profile) return;
    FormatCasterRankTooltip(tip, sizeof(tip), body, sizeof(body),
                            profile->casterUpgradeName, profile->casterUpgradeTip,
                            upgrade_names, rank);
    icon->Tip = tip;
    icon->Ubertip = body;
}

/* The damage and armor tooltips' Upgrade line names the upgrade by the first of its per-level Names at every level, as
 * InfoPanelStrings.fdf's only example of UPGRADE_TOOLTIP shows ("Iron Weapons - Level 2"). It printed the whole list:
 * "Iron Plating,Steel Plating,Mithril Plating - Level 0". */
static cstring_t InfoPanelUpgradeName(uint32_t id) { return id ? G_StringForLevel(G_ObjectName(id), 1) : NULL; }

static float InfoPanelThreshold(cstring_t key, float fallback) {
    cstring_t value = Stb_IniCacheFind(&game.config.misc, "InfoPanel", key);
    return value && *value ? (float)atof(value) : fallback;
}

static cstring_t InfoPanelAttackSpeed(float cooldown) {
    float const very_slow = InfoPanelThreshold("AttackVerySlow", 3.0f);
    float const slow = InfoPanelThreshold("AttackSlow", 2.0f);
    float const average = InfoPanelThreshold("AttackAverage", 1.5f);
    float const fast = InfoPanelThreshold("AttackFast", 1.0f);

    if (cooldown > very_slow) return InfoPanelString("MOVESPEEDVERYSLOW", "Very Slow");
    if (cooldown > slow) return InfoPanelString("MOVESPEEDSLOW", "Slow");
    if (cooldown >= average) return InfoPanelString("MOVESPEEDAVERAGE", "Average");
    if (cooldown >= fast) return InfoPanelString("MOVESPEEDFAST", "Fast");
    return InfoPanelString("MOVESPEEDVERYFAST", "Very Fast");
}

static cstring_t InfoPanelMoveSpeed(float speed) {
    float const very_slow = InfoPanelThreshold("SpeedVerySlow", 175.0f);
    float const slow = InfoPanelThreshold("SpeedSlow", 220.0f);
    float const average = InfoPanelThreshold("SpeedAverage", 280.0f);
    float const fast = InfoPanelThreshold("SpeedFast", 350.0f);

    if (speed < very_slow) return InfoPanelString("MOVESPEEDVERYSLOW", "Very Slow");
    if (speed < slow) return InfoPanelString("MOVESPEEDSLOW", "Slow");
    if (speed < average) return InfoPanelString("MOVESPEEDAVERAGE", "Average");
    if (speed < fast) return InfoPanelString("MOVESPEEDFAST", "Fast");
    return InfoPanelString("MOVESPEEDVERYFAST", "Very Fast");
}

static void InfoPanelArmorTypeStrings(uint32_t type, cstring_t *type_key,
                                      cstring_t *type_fallback, cstring_t *tip_key,
                                      cstring_t *tip_fallback) {
    switch (type) {
    case 0: *type_key = "ARMOR_SMALL"; *type_fallback = "Type: Light";
            *tip_key = "ARMORTIP_SMALL"; *tip_fallback = "Light armor takes extra damage from Piercing and Magic attacks."; break;
    case 1: *type_key = "ARMOR_MEDIUM"; *type_fallback = "Type: Medium";
            *tip_key = "ARMORTIP_MEDIUM"; *tip_fallback = "Medium armor takes extra damage from Normal attacks, and reduces damage from Piercing, Magic, and Siege attacks."; break;
    case 2: *type_key = "ARMOR_LARGE"; *type_fallback = "Type: Heavy";
            *tip_key = "ARMORTIP_LARGE"; *tip_fallback = "Heavy armor takes extra damage from Magic attacks."; break;
    case 3: *type_key = "ARMOR_FORT"; *type_fallback = "Type: Fortified";
            *tip_key = "ARMORTIP_FORT"; *tip_fallback = "Fortified armor greatly reduces Piercing, Magic, Normal and Hero attacks, but takes extra damage from Siege attacks."; break;
    case 4: *type_key = "ARMOR_NORMAL"; *type_fallback = "Type: Normal";
            *tip_key = "ARMORTIP_NORMAL"; *tip_fallback = "Normal armor takes standard damage from all attack types."; break;
    case 5: *type_key = "ARMOR_HERO"; *type_fallback = "Type: Hero";
            *tip_key = "ARMORTIP_HERO"; *tip_fallback = "Heroes take reduced damage from Piercing, Magic, Siege attacks, and Spells."; break;
    case 6: *type_key = "ARMOR_DIVINE"; *type_fallback = "Type: Divine";
            *tip_key = "ARMORTIP_DIVINE"; *tip_fallback = "Divine beings only take damage from Chaos attacks."; break;
    case 7: *type_key = "ARMOR_NONE"; *type_fallback = "Type: Unarmored";
            *tip_key = "ARMORTIP_NONE"; *tip_fallback = "Unarmored takes extra damage from Piercing, and Siege attacks."; break;
    default: *type_key = "ARMOR_UNKNOWN"; *type_fallback = "Type: Unknown";
             *tip_key = "ARMORTIP_UNKNOWN"; *tip_fallback = "Unknown armor applies an unknown reduction to all attacks."; break;
    }
}

static void InfoPanelDamageTypeStrings(attackType_t type, cstring_t *label_key,
                                       cstring_t *label_fallback, cstring_t *tip_key,
                                       cstring_t *tip_fallback);

/* The gameplay damage matrix (including war3mapMisc overrides) is authoritative.
 * Only use the localized stock explanation if every relevant multiplier still
 * matches stock; otherwise give the actual percentages rather than misleading
 * players with a canned description. */
static bool InfoPanelArmorMatchupsAreDefault(uint32_t defense) {
    for (uint32_t attack = ATK_NORMAL; attack <= ATK_HERO; ++attack)
        if (!G_AttackTypeDamageMultiplierIsDefault(attack, defense)) return false;
    return true;
}

static bool InfoPanelDamageMatchupsAreDefault(attackType_t attack) {
    for (uint32_t defense = 0; defense < 8; ++defense)
        if (!G_AttackTypeDamageMultiplierIsDefault(attack, defense)) return false;
    return true;
}

static void InfoPanelAppendMatchup(char *body, size_t body_size, cstring_t label, float multiplier) {
    size_t const used = strlen(body);
    if (used < body_size)
        snprintf(body + used, body_size - used, "\n%s  %.0f%%", label, multiplier * 100.0f);
}

static void InfoPanelAppendArmorMatchups(char *body, size_t body_size, uint32_t defense) {
    size_t const used = strlen(body);
    if (used < body_size)
        snprintf(body + used, body_size - used, "\n\n%s",
                 InfoPanelString("ARMOR_MATCHUPS", "Incoming attack multipliers:"));
    for (uint32_t attack = ATK_NORMAL; attack <= ATK_HERO; ++attack) {
        cstring_t key, fallback, tip_key, tip_fallback;
        InfoPanelDamageTypeStrings((attackType_t)attack, &key, &fallback, &tip_key, &tip_fallback);
        InfoPanelAppendMatchup(body, body_size, InfoPanelString(key, fallback),
                               G_AttackTypeDamageMultiplier(attack, defense));
    }
}

static void InfoPanelAppendDamageMatchups(char *body, size_t body_size, attackType_t attack) {
    size_t const used = strlen(body);
    if (used < body_size)
        snprintf(body + used, body_size - used, "\n\n%s",
                 InfoPanelString("DAMAGE_MATCHUPS", "Damage multipliers vs armor:"));
    for (uint32_t defense = 0; defense < 8; ++defense) {
        cstring_t key, fallback, tip_key, tip_fallback;
        InfoPanelArmorTypeStrings(defense, &key, &fallback, &tip_key, &tip_fallback);
        InfoPanelAppendMatchup(body, body_size, InfoPanelString(key, fallback),
                               G_AttackTypeDamageMultiplier(attack, defense));
    }
}

/* The tooltip's damage reduction in percent: the factor hits use (S_ArmorDamageFactor), so -30 armor reads as -20 does. */
static int32_t InfoPanelDamageReduction(float armor) {
    float const reduction = 1.0f - S_ArmorDamageFactor(armor);
    return (int32_t)(reduction * 100.0f + (reduction >= 0.0f ? 0.5f : -0.5f));
}

static void FormatArmorTooltip(char *tip, size_t tip_size, char *body, size_t body_size,
                               uint32_t type, float armor, float move_speed,
                               cstring_t upgrade_name, uint32_t upgrade_level) {
    cstring_t type_key, type_fallback, armor_tip_key, armor_tip_fallback;
    cstring_t armor_label = InfoPanelString("COLON_ARMOR", "Armor:");
    cstring_t reduction_label = InfoPanelString("COLON_DAMAGE_REDUCTION", "Damage Reduction:");
    cstring_t speed_label = InfoPanelString("COLON_MOVE_SPEED", "Move Speed:");
    size_t used;

    if (!tip || !tip_size || !body || !body_size) return;
    snprintf(tip, tip_size, "%s %d", armor_label, (int)roundf(armor));
    InfoPanelArmorTypeStrings(type, &type_key, &type_fallback, &armor_tip_key, &armor_tip_fallback);
    snprintf(body, body_size, "%s\n%s %d%%\n%s %s",
             InfoPanelString(type_key, type_fallback), reduction_label,
             InfoPanelDamageReduction(armor), speed_label, InfoPanelMoveSpeed(move_speed));
    used = strlen(body);
    if (upgrade_name && *upgrade_name && used < body_size) {
        cstring_t format = InfoPanelString("UPGRADE_TOOLTIP", "%s - Level %d");
        char upgrade[256];
        snprintf(upgrade, sizeof(upgrade), format, upgrade_name, (int)upgrade_level);
        snprintf(body + used, body_size - used, "\n%s %s",
                 InfoPanelString("COLON_UPGRADE", "Upgrade:"), upgrade);
        used = strlen(body);
    }
    /* A changed table replaces the stock text with the multipliers, unless the map wrote its own text for this type
     * (war3mapSkin.txt [FrameDef]): 1.29.2 shows that text, and Pokemon Defense's describes its renamed types. */
    /* The armor type's description is detail: with Enhanced Tooltips off 1.29.2 shows the stat lines only. */
    InfoPanelAppendMark(body, body_size, UI_TOOLTIP_DETAIL_BEGIN);
    used = strlen(body);
    if (!InfoPanelArmorMatchupsAreDefault(type) && !G_MapSkinText("FrameDef", armor_tip_key))
        InfoPanelAppendArmorMatchups(body, body_size, type);
    else if (armor_tip_fallback && *armor_tip_fallback && used < body_size)
        snprintf(body + used, body_size - used, "\n\n%s",
                 InfoPanelString(armor_tip_key, armor_tip_fallback));
    InfoPanelAppendMark(body, body_size, UI_TOOLTIP_DETAIL_END);
}

static void SetArmorTooltip(frameDef_t *icon, edict_t *ent, uint32_t armor_type,
                            float armor, float move_speed, uint32_t upgrade) {
    static char tip[256];
    static char body[1536];
    char armor_value[64];
    gameClient_t *owner = ent ? G_GetPlayerClientByNumber(ent->s.player) : NULL;
    uint32_t const upgrade_level = upgrade && owner && owner->ps.number == ent->s.player
        ? G_GetPlayerTechResearchedLevel(owner, upgrade) : 0;
    cstring_t const upgrade_name = InfoPanelUpgradeName(upgrade);

    if (!icon) return;
    if (!ent || !ent->unit_state) {
        icon->Tip = icon->Ubertip = NULL;
        return;
    }
    FormatArmorTooltip(tip, sizeof(tip), body, sizeof(body), armor_type, armor,
                       move_speed, upgrade_name, upgrade_level);
    AppendInfoPanelBonus(body, sizeof(body), "Bonus Armor",
        ent->unit_state->temporary_armor_bonus +
        unit_status_modifier_total(ent, WC3_STATUS_MOD_ARMOR_FLAT));
    FormatArmorValue(armor_value, sizeof(armor_value), ent);
    snprintf(tip, sizeof(tip), "%s %s", InfoPanelString("COLON_ARMOR", "Armor:"), armor_value);
    icon->Tip = tip;
    icon->Ubertip = body;
}

static void InfoPanelDamageTypeStrings(attackType_t type, cstring_t *label_key,
                                       cstring_t *label_fallback, cstring_t *tip_key,
                                       cstring_t *tip_fallback) {
    switch (type) {
    case ATK_NORMAL:
        *label_key = "DAMAGE_NORMAL"; *label_fallback = "Type: Normal";
        *tip_key = "DAMAGETIP_NORMAL";
        *tip_fallback = "Normal attacks do extra damage against Medium armor, and reduced damage to Fortified armor.";
        break;
    case ATK_PIERCE:
        *label_key = "DAMAGE_PIERCE"; *label_fallback = "Type: Piercing";
        *tip_key = "DAMAGETIP_PIERCE";
        *tip_fallback = "Piercing attacks do extra damage to Unarmored units and Light armor, and reduced damage to Fortified, Medium armor and Heroes.";
        break;
    case ATK_SIEGE:
        *label_key = "DAMAGE_SIEGE"; *label_fallback = "Type: Siege";
        *tip_key = "DAMAGETIP_SIEGE";
        *tip_fallback = "Siege attacks do extra damage to Fortified armor and Unarmored units, and reduced damage to Medium armor and Heroes.";
        break;
    case ATK_MAGIC:
        *label_key = "DAMAGE_MAGIC"; *label_fallback = "Type: Magic";
        *tip_key = "DAMAGETIP_MAGIC";
        *tip_fallback = "Magic attacks do extra damage against Heavy armor and Light armor, and reduced damage to Medium armor, Fortified armor and Heroes.";
        break;
    case ATK_CHAOS:
        *label_key = "DAMAGE_CHAOS"; *label_fallback = "Type: Chaos";
        *tip_key = "DAMAGETIP_CHAOS";
        *tip_fallback = "Chaos attacks do full damage to all armor types.";
        break;
    case ATK_HERO:
        *label_key = "DAMAGE_HERO"; *label_fallback = "Type: Hero";
        *tip_key = "DAMAGETIP_HERO";
        *tip_fallback = "Hero attacks do reduced damage to Fortified armor.";
        break;
    case ATK_SPELLS:
        *label_key = NULL; *label_fallback = "Type: Spells";
        *tip_key = NULL; *tip_fallback = NULL;
        break;
    default:
        *label_key = "DAMAGE_UNKNOWN"; *label_fallback = "Type: Unknown";
        *tip_key = "DAMAGETIP_UNKNOWN";
        *tip_fallback = "Unknown damage does reduced damage against unknown armor types.";
        break;
    }
}

static void FormatDamageTooltip(char *tip, size_t tip_size, char *body, size_t body_size,
                                attackType_t type, int32_t min_damage, int32_t max_damage,
                                float range, float cooldown, cstring_t upgrade_name,
                                uint32_t upgrade_level) {
    cstring_t type_key, type_fallback, damage_tip_key, damage_tip_fallback;
    cstring_t damage_label = InfoPanelString("COLON_DAMAGE", "Damage:");
    cstring_t range_label = InfoPanelString("COLON_RANGE", "Range:");
    cstring_t speed_label = InfoPanelString("COLON_SPEED", "Speed:");
    size_t used;

    if (!tip || !tip_size || !body || !body_size) return;
    snprintf(tip, tip_size, "%s %ld - %ld", damage_label, (long)min_damage, (long)max_damage);
    body[0] = '\0';
    InfoPanelDamageTypeStrings(type, &type_key, &type_fallback, &damage_tip_key, &damage_tip_fallback);
    snprintf(body, body_size, "%s\n%s %d\n%s %s", InfoPanelString(type_key, type_fallback),
             range_label, (int)(range + 0.5f), speed_label, InfoPanelAttackSpeed(cooldown));
    used = strlen(body);
    if (upgrade_name && *upgrade_name && used < body_size) {
        cstring_t format = InfoPanelString("UPGRADE_TOOLTIP", "%s - Level %d");
        char upgrade[256];
        snprintf(upgrade, sizeof(upgrade), format, upgrade_name, (int)upgrade_level);
        snprintf(body + used, body_size - used, "\n%s %s",
                 InfoPanelString("COLON_UPGRADE", "Upgrade:"), upgrade);
        used = strlen(body);
    }
    /* The attack type's description is detail, as the armor type's. */
    InfoPanelAppendMark(body, body_size, UI_TOOLTIP_DETAIL_BEGIN);
    used = strlen(body);
    if (!InfoPanelDamageMatchupsAreDefault(type) && !G_MapSkinText("FrameDef", damage_tip_key))
        InfoPanelAppendDamageMatchups(body, body_size, type);
    else if (damage_tip_fallback && *damage_tip_fallback && used < body_size)
        snprintf(body + used, body_size - used, "\n\n%s",
                 InfoPanelString(damage_tip_key, damage_tip_fallback));
    InfoPanelAppendMark(body, body_size, UI_TOOLTIP_DETAIL_END);
}

static void SetDamageTooltip(frameDef_t *icon, edict_t *ent, unitAttack_t const *atk, uint32_t upgrade) {
    static char tips[2][DAMAGE_TOOLTIP_TIP_SIZE];
    static char bodies[2][DAMAGE_TOOLTIP_BODY_SIZE];
    static uint32_t slot;
    char damage_value[128];
    int32_t range[2];
    uint32_t const current = slot++ & 1u;
    gameClient_t *owner = ent ? G_GetPlayerClientByNumber(ent->s.player) : NULL;
    uint32_t const upgrade_level = upgrade && owner && owner->ps.number == ent->s.player
        ? G_GetPlayerTechResearchedLevel(owner, upgrade) : 0;
    cstring_t const upgrade_name = InfoPanelUpgradeName(upgrade);

    if (!icon) return;
    if (!ent || !ent->unit_state) {
        icon->Tip = icon->Ubertip = NULL;
        return;
    }
    AttackDamageRange(atk, range);
    FormatDamageTooltip(tips[current], sizeof(tips[current]), bodies[current], sizeof(bodies[current]),
                        atk->type, range[0], range[1], atk->range, atk->cooldown,
                        upgrade_name, upgrade_level);
    AppendInfoPanelBonus(bodies[current], sizeof(bodies[current]), "Bonus Damage", AttackDamageBonus(ent, atk));
    FormatAttackDamage(damage_value, sizeof(damage_value), ent, atk);
    snprintf(tips[current], sizeof(tips[current]), "%s %s",
             InfoPanelString("COLON_DAMAGE", "Damage:"), damage_value);
    icon->Tip = tips[current];
    icon->Ubertip = bodies[current];
}

#ifdef BZ_TESTS
void UI_TestFormatDamageTooltip(char *tip, size_t tip_size, char *body, size_t body_size,
                                attackType_t type, int32_t min_damage, int32_t max_damage,
                                float range, float cooldown, cstring_t upgrade_name,
                                uint32_t upgrade_level) {
    FormatDamageTooltip(tip, tip_size, body, body_size, type, min_damage, max_damage,
                        range, cooldown, upgrade_name, upgrade_level);
}

void UI_TestSetDamageTooltip(frameDef_t *icon, edict_t *ent, unitAttack_t const *atk, uint32_t upgrade) {
    SetDamageTooltip(icon, ent, atk, upgrade);
}

void UI_TestFormatArmorValue(char *buffer, size_t buffer_size, edict_t const *ent) {
    FormatArmorValue(buffer, buffer_size, ent);
}

void UI_TestFormatArmorTooltip(char *tip, size_t tip_size, char *body, size_t body_size,
                               uint32_t type, float armor, float move_speed,
                               cstring_t upgrade_name, uint32_t upgrade_level) {
    FormatArmorTooltip(tip, tip_size, body, body_size, type, armor, move_speed,
                       upgrade_name, upgrade_level);
}

void UI_TestSetArmorTooltip(frameDef_t *icon, edict_t *ent, uint32_t type,
                            float armor, float move_speed, uint32_t upgrade) {
    SetArmorTooltip(icon, ent, type, armor, move_speed, upgrade);
}

void UI_TestSetHeroAttributesTooltip(frameDef_t *icon, cstring_t primary) {
    SetHeroAttributesTooltip(icon, primary);
}

void UI_TestSetCasterRankTooltip(frameDef_t *icon, cstring_t rank_names,
                                 cstring_t rank_spells, cstring_t upgrade_names,
                                 uint32_t rank) {
    UnitProfile_t profile = { 0 };
    profile.casterUpgradeName = rank_names;
    profile.casterUpgradeTip = rank_spells;
    SetCasterRankTooltip(icon, &profile, upgrade_names, rank);
}
#endif

static void SetUpgradeLevel(frameDef_t *frame, uint32_t upgrade, edict_t *ent) {
    gameClient_t *owner;

    if (!frame) return;
    if (!upgrade || !ent || !(owner = G_GetPlayerClientByNumber(ent->s.player))) {
        UI_SetText(frame, "%s", "");
        UI_SetHidden(frame, true);
        return;
    }
    UI_SetHidden(frame, false);
    UI_SetText(frame, "%ld", (long)G_GetPlayerTechResearchedLevel(owner, upgrade));
}

/* Puts a status icon's wrapper in the left column's row 0 or 1. */
static void PlaceStatusLeft(frameDef_t *wrap, uint32_t row) {
    UI_SetPoint(wrap, FRAMEPOINT_TOPLEFT, hud.simple.SimpleInfoPanelUnitDetail, FRAMEPOINT_TOPLEFT,
                0.0f, row ? STATUS_ROW2 : STATUS_ROW1_LEFT);
}

/* Puts a status icon's wrapper in the right column: in its row (0 or 1), or in the other one when used, the mask of
 * taken rows, has it already. False when both are taken: the icon is left out instead of drawn over another. */
static bool PlaceStatusRight(frameDef_t *wrap, uint32_t row, uint32_t *used) {
    if (*used & (1u << row)) row = !row;
    if (*used & (1u << row)) return false;
    *used |= 1u << row;
    UI_SetPoint(wrap, FRAMEPOINT_TOPLEFT, hud.simple.SimpleInfoPanelUnitDetail, FRAMEPOINT_TOPLEFT,
                STATUS_RIGHT, row ? STATUS_ROW2 : STATUS_ROW1_RIGHT);
    return true;
}

static void WriteCasterRankStatusFrame(edict_t *ent, uint32_t row, uint32_t *used) {
    UnitProfile_t const *profile;
    gameClient_t *owner;
    uint32_t upgrade;
    uint32_t rank;
    char upgrade_code[5] = { 0 };
    cstring_t upgrade_names;
    char rank_name[128] = "Initiate";

    if (!ent || !ent->data.UnitProfile || !hud.simple.SimpleInfoPanelIconRank) return;
    profile = ent->data.UnitProfile;
    if (!profile->casterUpgradeName || !*profile->casterUpgradeName) return;
    upgrade = G_GetUnitUpgradeForClass(ent, "caster");
    if (!upgrade || !PlaceStatusRight(&hud.rank, row, used)) return;

    owner = G_GetPlayerClientByNumber(ent->s.player);
    rank = owner ? (uint32_t)G_GetPlayerTechResearchedLevel(owner, upgrade) : 0;
    memcpy(upgrade_code, &upgrade, 4);
    upgrade_names = FindConfigValue(upgrade_code, "Name");
    if (!upgrade_names || !*upgrade_names) upgrade_names = G_ObjectName(upgrade);
    InfoPanelCsvToken(profile->casterUpgradeName, rank, rank_name, sizeof(rank_name));

    if (profile->casterUpgradeArt && *profile->casterUpgradeArt)
        UI_SetTexture(hud.simple.InfoPanelIconBackdrop_3, profile->casterUpgradeArt, false);
    UI_SetText(hud.simple.InfoPanelIconLabel_3, "%s", UI_GetString("COLON_RANK"));
    UI_SetText(hud.simple.InfoPanelIconValue_3, "%s", G_LevelString(rank_name));
    SetUpgradeLevel(hud.simple.InfoPanelIconLevel_3, upgrade, ent);
    SetCasterRankTooltip(hud.simple.InfoPanelIconBackdrop_3, profile, upgrade_names, rank);
    UI_WriteFrame(&hud.rank);
    UI_WriteFrameWithChildren(hud.simple.SimpleInfoPanelIconRank, &hud.rank);
}

static cstring_t StatusBuffField(uint32_t code, cstring_t field) {
    char name[5] = { 0 };
    AbilityBuffData_t const *buff;
    cstring_t value;

    memcpy(name, &code, 4);
    value = FindConfigValue(name, field);
    if (value && *value) return value;

    buff = G_AbilityBuffData(code);
    if (!buff || !buff->id) return NULL;
    if (!strcmp(field, "Buffart")) return buff->buffArt;
    if (!strcmp(field, "Bufftip")) return buff->buffTip;
    if (!strcmp(field, "Buffubertip")) return buff->buffUberTip;
    return NULL;
}

static cstring_t TimedStatusLabel(heroabilitystatus_t const *status) {
    uint32_t buff_code;
    cstring_t tip;

    if (!status || !unit_statusshowstimedbar(status->code)) return NULL;
    buff_code = G_UnitStatusBuffCode(status);
    if (!buff_code) return NULL;
    tip = StatusBuffField(buff_code, "Bufftip");
    if (!tip || !*tip) return "";
    return UI_GetString(tip);
}

/* Hex's duration is visible on the affected unit's selected status panel,
 * including when the selected target belongs to an opponent or neutral. */
static bool TimedStatusVisibleToViewer(edict_t const *unit, gameClient_t const *viewer,
                                       heroabilitystatus_t const *status) {
    return unit && viewer && status &&
        (unit->s.player == viewer->ps.number || status->code == MAKEFOURCC('B','O','h','x'));
}

static cstring_t StatusBuffArt(uint32_t code) {
    cstring_t art;

    /* Warsmash routes timed-life-bar buffs through SimpleProgressIndicator
     * instead of the ordinary status icon strip. Cooldowns are stored
     * separately and never enter this status presentation path. */
    if (unit_statusshowstimedbar(code)) return NULL;
    art = G_AbilityBuffArt(code);
    if (!art || !*art) return NULL;
    return art;
}

static void WriteVirtualBuffStatusFrame(uint32_t buff_code, uint32_t shown[MAX_UNIT_STATUSES], uint32_t *slot) {
    bool duplicate = false;
    cstring_t art;
    cstring_t tip;
    cstring_t ubertip;
    frameDef_t *icon;

    if (!buff_code || !slot || *slot >= MAX_UNIT_STATUSES) return;
    FOR_LOOP(i, *slot) if (shown[i] == buff_code) { duplicate = true; break; }
    if (duplicate || !(art = StatusBuffArt(buff_code))) return;

    icon = &hud.buff_icon[*slot];
    UI_SetTexture(&hud.buff_tex[*slot], art, false);
    tip = StatusBuffField(buff_code, "Bufftip");
    ubertip = StatusBuffField(buff_code, "Buffubertip");
    icon->Tip = tip && *tip ? UI_GetString(tip) : NULL;
    icon->Ubertip = ubertip && *ubertip ? UI_GetString(ubertip) : NULL;
    UI_WriteFrame(icon);
    UI_WriteFrame(&hud.buff_tex[*slot]);
    shown[*slot] = buff_code;
    (*slot)++;
}

static void WriteBuffStatusFrames(edict_t *ent) {
    uint32_t slot = 0;
    uint32_t shown[MAX_UNIT_STATUSES] = { 0 }, auras[MAX_UNIT_STATUSES];

    if (!ent || !hud.simple.SimpleInfoPanelUnitDetail) return;
    /* Fix (#1879): 1.29.2 draws no "Status:" under a Town Hall or a Goblin Merchant, only under units and Heroes. The
     * label is still written, empty, since the buff icons anchor on it (the wire carries no hidden flag); a buffed
     * structure is not measured. */
    UI_SetText(&hud.buff_label, "%s", G_UnitIsStructure(ent) ? "" : UI_GetString("COLON_STATUS"));
    UI_WriteFrame(&hud.buff_label);

    FOR_LOOP(i, ent->unit_state ? MAX_UNIT_STATUSES : 0) {
        heroabilitystatus_t const *status = ent->unit_state->statuses + i;
        cstring_t art;
        cstring_t tip;
        cstring_t ubertip;
        frameDef_t *icon;
        uint32_t const buff_code = G_UnitStatusBuffCode(status);

        if (!status->level || slot >= MAX_UNIT_STATUSES || !buff_code) continue;
        /* Auras may be represented by both their ability rawcode (AHad) and
         * their buff rawcode (BHad) in abilstatus[].  Resolve first, then emit
         * each visible buff once. */
        {
            bool duplicate = false;
            FOR_LOOP(j, slot) {
                if (shown[j] == buff_code) {
                    duplicate = true;
                    break;
                }
            }
            if (duplicate) continue;
        }
        art = StatusBuffArt(buff_code);
        if (!art) {
            if (!unit_statusshowstimedbar(buff_code)) {
                char rawcode[5] = { 0 };
                memcpy(rawcode, &buff_code, 4);
                fprintf(stderr, "WriteBuffStatusFrames: missing Buffart for status %s\n", rawcode);
            }
            continue;
        }

        icon = &hud.buff_icon[slot];
        UI_SetTexture(&hud.buff_tex[slot], art, false);
        tip = StatusBuffField(buff_code, "Bufftip");
        ubertip = StatusBuffField(buff_code, "Buffubertip");
        icon->Tip = tip && *tip ? UI_GetString(tip) : NULL;
        icon->Ubertip = ubertip && *ubertip ? UI_GetString(ubertip) : NULL;
        UI_WriteFrame(icon);
        UI_WriteFrame(&hud.buff_tex[slot]);
        shown[slot] = buff_code;
        slot++;
    }

    /* Passive auras do not own gameplay status slots. Their recipient
     * presentation is reconciled by the shared aura cadence; render authored
     * BuffIDs virtually without fabricating abilstatus[]. */
    FOR_LOOP(i, S_AuraBuffIcons(ent, auras, MAX_UNIT_STATUSES)) WriteVirtualBuffStatusFrame(auras[i], shown, &slot);
}

static void HeroAttributeText(frameDef_t *frame, uint32_t total, int32_t bonus) {
    if (bonus > 0 && (int32_t)total >= bonus)
        UI_SetText(frame, "%lu |cff00ff00+ %ld|r", (unsigned long)(total - (uint32_t)bonus), (long)bonus);
    else
        UI_SetText(frame, "%lu", (unsigned long)total);
}

/* The gold of the unit's panel, 0 for none. 1.29.2 shows a Haunted or Entangled Gold Mine's own there too, to everyone
 * (input-mine-gold.j). */
static uint32_t panel_gold(edict_t *ent) { return G_UnitIsHero(ent) ? 0 : ent->resources; }

/* A resource holder's gold. 1.29.2 always draws it top left. It shows gold and damage over each other there when the
 * unit also attacks; here the gold then takes a free place on the right, so both can be read. */
static void WriteGoldStatusFrame(uint32_t gold, bool attacks, uint32_t *used) {
    if (!attacks) PlaceStatusLeft(&hud.gold, 0);
    else if (!PlaceStatusRight(&hud.gold, 0, used)) return;
    UI_SetTexture(hud.simple.InfoPanelIconBackdrop_5, "InfoPanelIconGold", false);
    UI_SetText(hud.simple.InfoPanelIconLevel_5, "%s", "");
    UI_SetHidden(hud.simple.InfoPanelIconLevel_5, true);
    UI_SetText(hud.simple.InfoPanelIconValue_5, "%u", (unsigned)gold);
    UI_WriteFrame(&hud.gold);
    UI_WriteFrameWithChildren(hud.simple.SimpleInfoPanelIconGold, &hud.gold);
}

static void WriteFoodStatusFrame(edict_t const *ent, uint32_t row, uint32_t *used) {
    if (!PlaceStatusRight(&hud.food, row, used)) return;
    UI_SetTexture(hud.simple.InfoPanelIconBackdrop_4, "InfoPanelIconFood", false);
    UI_SetText(hud.simple.InfoPanelIconLevel_4, "%s", "");
    UI_SetHidden(hud.simple.InfoPanelIconLevel_4, true);
    UI_SetText(hud.simple.InfoPanelIconValue_4, "%ld", (long)ent->data.UnitBalance->foodMade);
    UI_WriteFrame(&hud.food);
    UI_WriteFrameWithChildren(hud.simple.SimpleInfoPanelIconFood, &hud.food);
}

/* The selected unit's status icons, in the places 1.29.2 gives them (tools/parity/probes/info-panel-slot.j and
 * info-panel-gold.j): one damage block per attack InfoPanelAttacks lists (slots), in its order, so a unit whose only
 * attack is attack 2 (a Chimaera before Corrosive Breath, War Club) shows it in the first block; gold top left; armor
 * below them, or top left without either; a building's food and a caster's rank beside a single attack, else beside
 * the armor. A Hero's attributes fill the right column, so a Hero shows one attack and no food or gold. */
static void WriteSelectedUnitStatusFrames(edict_t *ent, UnitWeapons_t const *weapons,
                                          uint32_t const slots[2], uint32_t count, bool is_hero) {
    char value[64];
    uint32_t const weapon_upgrade = UnitWeaponUpgrade(ent);
    uint32_t const armor_upgrade = UnitArmorUpgrade(ent);
    uint32_t const gold = panel_gold(ent);
    uint32_t const shown = is_hero ? MIN(count, 1u) : count;
    uint32_t const armor_row = shown || gold ? 1 : 0, beside_row = shown == 1 ? 0 : armor_row;
    uint32_t used = is_hero ? 3u : shown > 1 ? 1u : 0u; // rows of the right column that are taken
    infoPanelAttackBlock_t const blocks[2] = {
        { &hud.attack1, hud.simple.SimpleInfoPanelIconDamage, hud.simple.InfoPanelIconBackdrop,
          hud.simple.InfoPanelIconValue, hud.simple.InfoPanelIconLevel },
        { &hud.attack2, hud.attack2_icon, hud.attack2_icon_backdrop, hud.attack2_icon_value, hud.attack2_icon_level },
    };

    if (!hud.simple.SimpleInfoPanelUnitDetail) return;
    RefreshSimpleInfoPanelStrings();

    PlaceStatusLeft(&hud.armor, armor_row);
    hud.simple.InfoPanelIconBackdrop->Tip = hud.simple.InfoPanelIconBackdrop->Ubertip = NULL;
    if (hud.attack2_icon_backdrop)
        hud.attack2_icon_backdrop->Tip = hud.attack2_icon_backdrop->Ubertip = NULL;

    FOR_LOOP(i, shown) {
        unitAttack_t const *atk = slots[i] ? &ent->unit_state->attack2 : &ent->unit_state->attack1;
        cstring_t const type = slots[i] ? weapons->attack2.attackType : weapons->attack1.attackType;
        SetTypedInfoPanelIcon(blocks[i].backdrop, "Damage", type, weapon_upgrade != 0);
        SetDamageTooltip(blocks[i].backdrop, ent, atk, weapon_upgrade);
        FormatAttackDamage(value, sizeof(value), ent, atk);
        UI_SetText(blocks[i].value, "%s", value);
        SetUpgradeLevel(blocks[i].level, weapon_upgrade, ent);
        UI_WriteFrame(blocks[i].wrap);
        UI_WriteFrameWithChildren(blocks[i].root, blocks[i].wrap);
    }

    SetTypedInfoPanelIcon(hud.simple.InfoPanelIconBackdrop_2, "Armor", InfoPanelArmorType(ent), InfoPanelArmorUpgradeArt(ent, armor_upgrade));
    /* The Move Speed word is the speed the unit moves at; it read unitinfo.MoveSpeed, the base, so a Slowed Footman
     * walking at 150 still read "Average" and Boots of Speed never changed it. */
    SetArmorTooltip(hud.simple.InfoPanelIconBackdrop_2, ent,
                    ent->unit_state->defense_type, G_UnitArmorValue(ent),
                    S_UnitMoveSpeed(ent), armor_upgrade);
    /* Fix (#1880): InfoPanelStrings.fdf's INVULNERABLE, red in its own colour codes ("Unbesiegbar" in German
     * 1.29.2); an English "Invulnerable" was written here in every language. */
    if (S_UnitInvulnerable(ent)) UI_SetText(hud.simple.InfoPanelIconValue_2, "%s", UI_GetString("INVULNERABLE"));
    else {
        FormatArmorValue(value, sizeof(value), ent);
        UI_SetText(hud.simple.InfoPanelIconValue_2, "%s", value);
    }
    SetUpgradeLevel(hud.simple.InfoPanelIconLevel_2, armor_upgrade, ent);
    UI_WriteFrame(&hud.armor);
    UI_WriteFrameWithChildren(hud.simple.SimpleInfoPanelIconArmor, &hud.armor);
    WriteCasterRankStatusFrame(ent, beside_row, &used);
    if (ent->data.UnitBalance->foodMade > 0 && G_UnitIsStructure(ent)) WriteFoodStatusFrame(ent, beside_row, &used);
    if (gold) WriteGoldStatusFrame(gold, shown > 0, &used);

    if (is_hero) {
        SetHeroPrimaryAttributeIcon(ent->data.UnitBalance->primaryAttribute);
        SetHeroAttributesTooltip(hud.simple.InfoPanelIconHeroIcon,
                                 ent->data.UnitBalance->primaryAttribute);
        HeroAttributeText(hud.simple.InfoPanelIconHeroStrengthValue, ent->unit_state->hero.str, ent->unit_state->hero.bonus_str);
        HeroAttributeText(hud.simple.InfoPanelIconHeroAgilityValue, ent->unit_state->hero.agi, ent->unit_state->hero.bonus_agi);
        HeroAttributeText(hud.simple.InfoPanelIconHeroIntellectValue, ent->unit_state->hero.intel, ent->unit_state->hero.bonus_intel);
        UI_WriteFrame(&hud.hero);
        UI_WriteFrameWithChildren(hud.simple.SimpleInfoPanelIconHero, &hud.hero);
    }

    WriteBuffStatusFrames(ent);
}

/* The bar fills over the current level's span even though its tooltip displays totals. */
static float HeroLevelProgress(uint32_t xp, uint32_t have, uint32_t need) {
    if (need <= have) return 1.0f;
    if (xp <= have) return 0.0f;
    return MIN(1.0f, (float)(xp - have) / (float)(need - have));
}

static void WriteHeroLevelBar(frameDef_t *bar, edict_t *ent) {
    char tooltip[64];
    uint32_t const cap = G_MaxHeroLevel();
    uint32_t const level = MIN(cap, MAX(1u, ent->unit_state->hero.level));
    uint32_t const have = G_HeroXPForLevel(level);
    uint32_t const need = level < cap ? G_HeroXPForLevel(level + 1) : have;
    uint32_t const xp = level < cap ? ent->unit_state->hero.xp : have;
    cstring_t const old_tip = bar->Tip;
    cstring_t const old_ubertip = bar->Ubertip;

    snprintf(tooltip, sizeof(tooltip), "%c%u / %u", UI_TOOLTIP_NEAR_SOURCE, xp, need);
    bar->Tip = tooltip;
    bar->Ubertip = NULL;
    UI_WriteFrameValue(bar, HeroLevelProgress(xp, have, need));
    bar->Tip = old_tip;
    bar->Ubertip = old_ubertip;
}

#ifdef BZ_TESTS
void UI_TestWriteHeroLevelBar(frameDef_t *bar, edict_t *ent) {
    WriteHeroLevelBar(bar, ent);
}
#endif

static void WriteSimpleUnitHeader(edict_t *ent, cstring_t display_name, bool is_hero, gameClient_t *viewer) {
    char class_text[128];
    frameDef_t *unit_action_label;
    heroabilitystatus_t const *timed_status = NULL;
    cstring_t timed_label = NULL;
    cstring_t unit_name;
    cstring_t class_format;
    bool old_hero_hidden;

    if (!hud.simple.SimpleInfoPanelUnitDetail) return;
    /* SimpleInfoPanel.fdf supplies a building-action placeholder on this
     * shared unit tree. Ordinary units do not use it; clear it before the
     * tree is serialized so the retail placeholder cannot leak into the HUD. */
    unit_action_label = UI_FindChildFrame(hud.simple.SimpleInfoPanelUnitDetail,
                                          "SimpleBuildingActionLabel");
    if (unit_action_label) {
        UI_SetText(unit_action_label, "%s", "");
        UI_SetHidden(unit_action_label, true);
    }
    UI_SetText(hud.simple.SimpleNameValue, "%s", display_name ? display_name : "");
    unit_name = G_UnitDisplayName(ent);

    /* UI_SendInfoPanel guarantees single-selection. Most timed statuses remain
     * owner-only; Hex is visible on the affected unit's selected panel too. */
    if (viewer) {
        timed_status = unit_findtimedbarstatus(ent);
        if (!TimedStatusVisibleToViewer(ent, viewer, timed_status)) timed_status = NULL;
        timed_label = TimedStatusLabel(timed_status);
    }

    if (timed_status_debug_level() >= 1) {
        char code[5] = { 0 };
        timed_status_debug_dump(ent, viewer, "write_header");
        if (timed_status) memcpy(code, &timed_status->code, 4);
        fprintf(stderr,
                "WC3_TIMED_STATUS server header unit=%u owned=%u selected_status=%s label=\"%s\" frame=%s type=%u hidden=%u parent=%s size=(%.4f,%.4f) texture=%u border=%u\n",
                (unsigned)ent->s.number,
                (unsigned)(viewer && ent->s.player == viewer->ps.number),
                timed_status ? code : "<none>", timed_label ? timed_label : "<null>",
                hud.simple.SimpleProgressIndicator->Name,
                (unsigned)hud.simple.SimpleProgressIndicator->Type,
                (unsigned)hud.simple.SimpleProgressIndicator->hidden,
                hud.simple.SimpleProgressIndicator->Parent ? hud.simple.SimpleProgressIndicator->Parent->Name : "<none>",
                hud.simple.SimpleProgressIndicator->Width,
                hud.simple.SimpleProgressIndicator->Height,
                (unsigned)hud.simple.SimpleProgressIndicator->Texture.Image,
                (unsigned)hud.simple.SimpleProgressIndicator->Texture.Image2);
    }

    if (timed_status) {
        UI_SetText(hud.simple.SimpleClassValue, "%s", timed_label ? timed_label : "");
        UI_SetHidden(hud.simple.SimpleClassValue, false);
        hud.simple.SimpleProgressIndicator->Stat = UI_STAT_SELECTION_TIMED_STATUS;
        UI_SetHidden(hud.simple.SimpleProgressIndicator, false);
    } else {
        if (is_hero) {
            class_format = UI_GetString("INFOPANEL_LEVEL_CLASS");
            snprintf(class_text, sizeof(class_text), class_format,
                     (unsigned)MAX(1u, ent->unit_state->hero.level), unit_name);
            UI_SetText(hud.simple.SimpleClassValue, "%s", class_text);
            UI_SetHidden(hud.simple.SimpleClassValue, false);
        } else {
            HUD_UnitClassLine(ent, class_text, sizeof(class_text));
            UI_SetText(hud.simple.SimpleClassValue, "%s", class_text);
            UI_SetHidden(hud.simple.SimpleClassValue, !*class_text);
        }
        hud.simple.SimpleProgressIndicator->Stat = 0;
        UI_SetHidden(hud.simple.SimpleProgressIndicator, true);
    }

    if (timed_status_debug_level() >= 1) {
        fprintf(stderr,
                "WC3_TIMED_STATUS server frame_ready unit=%u status=%u hidden=%u stat=%u label_hidden=%u\n",
                (unsigned)ent->s.number, (unsigned)(timed_status != NULL),
                (unsigned)hud.simple.SimpleProgressIndicator->hidden,
                (unsigned)hud.simple.SimpleProgressIndicator->Stat,
                (unsigned)hud.simple.SimpleClassValue->hidden);
    }

    old_hero_hidden = hud.simple.SimpleHeroLevelBar->hidden;
    UI_SetHidden(hud.simple.SimpleHeroLevelBar, true);
    UI_WriteFrame(&hud.bottom);
    UI_WriteFrameWithChildren(hud.simple.SimpleInfoPanelUnitDetail, &hud.bottom);
    UI_SetHidden(hud.simple.SimpleHeroLevelBar, old_hero_hidden);

    if (is_hero) {
        UI_SetHidden(hud.simple.SimpleHeroLevelBar, false);
        WriteHeroLevelBar(hud.simple.SimpleHeroLevelBar, ent);
    } else {
        UI_SetHidden(hud.simple.SimpleHeroLevelBar, true);
    }
}

uint32_t UI_WriteBuildingQueueShell(edict_t *ent, cstring_t action_key, bool show_queue_slots) {
    cstring_t name;

    if (!ent) return 0;
    if (!hud.simple.SimpleInfoPanelUnitDetail) return 0;

    name = G_UnitDisplayName(ent);
    UI_SetText(hud.simple.SimpleBuildingNameValue, "%s", name);
    UI_SetText(hud.simple.SimpleBuildingDescriptionValue, "%s", "");
    UI_SetHidden(hud.simple.SimpleBuildingDescriptionValue, true);
    UI_SetText(hud.simple.SimpleBuildingActionLabel, "%s", UI_GetString(action_key ? action_key : "TRAINING"));
    UI_SetHidden(hud.simple.SimpleBuildTimeIndicator, false);
    UI_SetHidden(hud.simple.SimpleBuildQueueBackdrop, !show_queue_slots);

    UI_WriteFrame(&hud.bottom);
    UI_WriteFrameWithChildren(hud.simple.SimpleInfoPanelBuildingDetail, &hud.bottom);
    return UI_GetWrittenFrameNumber(hud.simple.SimpleBuildTimeIndicator);
}

void UI_WriteSingleInfo(edict_t *ent, gameClient_t *viewer) {
    UnitBalance_t const *balance = ent->data.UnitBalance;
    UnitWeapons_t const *weapons = ent->data.UnitWeapons;
    cstring_t name = G_HeroDisplayName(ent), unit_name = G_UnitDisplayName(ent);
    bool const is_hero = G_UnitIsHero(ent); // a custom Hero may have no attribute points at all (#2870)
    uint32_t level = is_hero && ent->unit_state->hero.level > 0 ? ent->unit_state->hero.level
                                                 : MAX(1, balance->level);
    uint32_t slots[2], count = InfoPanelAttacks(ent, slots);

    if (hud.simple.SimpleInfoPanelUnitDetail) {
        /* SimpleNameValue owns the Warcraft title font/anchors. Heroes use the XP bar in
         * the slot of an ordinary unit's level and class (hud_class_line.c). */
        HideLegacyUnitStats();
        if (HUD_HoldShown(ent, viewer)) {
            HUD_WriteHold(ent, is_hero ? name : unit_name);
            return;
        }
        WriteSimpleUnitHeader(ent, is_hero ? name : unit_name, is_hero, viewer);
    } else {
        char buffer[128];
        UI_SetText(hud.unit.NameValue, "%s", name);
        snprintf(buffer, sizeof(buffer), "Level %lu %s", (unsigned long)level, unit_name ? unit_name : "");
        UI_SetText(hud.unit.ClassValue, "%s", buffer);
        WriteLegacyUnitStats(ent, slots, count, is_hero, level);
        UI_WriteFrame(&hud.bottom);
        UI_WriteFrameWithChildren(hud.unit.InfoPanelUnitDetail, &hud.bottom);
    }

    WriteSelectedUnitStatusFrames(ent, weapons, slots, count, is_hero);
}

#define WC3_MULTISELECT_CLASSIC_CAPACITY 12 // units; the original 6x2 icon grid, larger selections need the 8x3 compact grid

void UI_WriteMultiselect(edict_t * *ents, uint32_t count, gameClient_t *viewer) {
    edict_t *focused = viewer ? G_GetMainSelectedUnit(viewer) : NULL;
    cstring_t highlight = Theme_String("SelectedSubgroupHighlight", NULL);

    if (count > G_SelectionLimit()) count = G_SelectionLimit();
    uint32_t size = sizeof(uiMultiselect_t) + sizeof(uiMultiselectItem_t) * count;
    uint8_t *buffer = gi.MemAlloc(size);
    uiMultiselect_t *multi = (uiMultiselect_t *)buffer;
    uiFrame_t frame;

    memset(buffer, 0, size);
    multi->hp_bar = GI_ImageIndex(&gi, "SimpleHpBarConsole");
    multi->mana_bar = GI_ImageIndex(&gi, "SimpleManaBarConsole");
    multi->focus_highlight = highlight && *highlight ? GI_ImageIndex(&gi, highlight) : 0;
    /* The 8x3 Reforged-style layout fits inside the existing info panel.
     * Keep original spacing at the classic capacity to preserve the classic HUD. */
    bool const compact = count > WC3_MULTISELECT_CLASSIC_CAPACITY;
    multi->offset = compact ? MAKE(vec2_t, 0.022f, 0.038f) : MAKE(vec2_t, 0.03125f, 0.050f);
    multi->numcolumns = compact ? 8 : 6;
    multi->numitems = count;
    FOR_LOOP(i, count) {
        multi->items[i].entity = ents[i]->s.number;
        multi->items[i].image = GI_ImageIndex(&gi, G_UnitArtPath(ents[i], ents[i]->class_id));
        /* Warsmash highlights the whole selected subgroup: units group by
         * unit type, even though clicking one icon chooses a concrete focus. */
        if (focused && ents[i]->class_id == focused->class_id)
            multi->items[i].flags |= UI_MULTISELECT_ITEM_FOCUSED;
    }

    memset(&frame, 0, sizeof(frame));
    frame.flags.type = FT_MULTISELECT;
    frame.color = COLOR32_WHITE;
    if (compact) {
        UI_SetFrameRect(&frame, 0.314f, 0.500f, 0.019f, 0.019f);
    } else {
        cstring_t border = Theme_PlayerString(viewer, "GroupButtonBorder", NULL);
        /* The stock skin names the file without its CommandButton directory. */
        if (border && !strcasecmp(border, "UI\\Widgets\\Console\\Human\\human-multipleselection-border.blp"))
            border = "UI\\Widgets\\Console\\Human\\CommandButton\\human-multipleselection-border.blp";
        if (border && *border) {
            frame.tex.index = GI_ImageIndex(&gi, border);
            frame.tex.index2 = GI_ImageIndex(&gi, "UI\\Feedback\\HPBarConsoleSmall\\human-statbar-edge.blp");
        }
        frame.value = 0.00546875f; /* framed bar height */
        UI_SetFrameRect(&frame, 0.309375f, 0.5015625f, 0.0296875f, 0.028125f);
    }
    UI_WriteProxyFrame(&frame, buffer, size);
    gi.MemFree(buffer);
}

static bool UI_UsesBuildingQueuePanel(gameClient_t *viewer, edict_t *unit) {
    if (!viewer || !unit || !G_UnitIsBuilding(unit->class_id))
        return false;
    if (!G_UnitCanControl(viewer, unit))
        return false;
    return G_GetConstruction(unit) || G_BuildingUpgradeActive(unit) || unit->build != NULL;
}

#ifdef BZ_TESTS
bool UI_TestUsesBuildingQueuePanel(gameClient_t *viewer, edict_t *unit) {
    return UI_UsesBuildingQueuePanel(viewer, unit);
}
#endif

/* A group panel's cache key in infopanel.xp, which only a single unit's panel needs: the types its icons show, in order.
 * Fix (#3323): the panel was sent again for another count alone, so two statues turned Destroyers kept the statue's
 * icon until the next selection; 1.29.2 shows the Destroyer's (input-destroyer-rise.j). */
static int32_t group_types_key(edict_t * *selected, uint32_t count) {
    uint32_t key = 0;
    FOR_LOOP(i, count) key = key * 31 + selected[i]->class_id;
    return (int32_t)key;
}

/* The same of a single unit: a Hero's experience, else the gold its panel shows. Fix (#3306): the gold was written once,
 * when the unit was selected; in 1.29.2 it counts down with the mine. */
static int32_t single_panel_key(edict_t *unit) {
    return (int32_t)(G_UnitIsHero(unit) && unit->unit_state ? unit->unit_state->hero.xp : panel_gold(unit));
}

void UI_SeedInfoPanelCache(edict_t *ent, edict_t * *selected, uint32_t count) {
    if (!ent->client) return;
    if (count == 1 && !UI_UsesBuildingQueuePanel(ent->client, selected[0])) {
        ent->client->infopanel.entity = selected[0]->s.number;
        HUD_HoldChanged(ent->client, selected[0]);
        ent->client->infopanel.count = 0;
        ent->client->infopanel.xp = single_panel_key(selected[0]);
    } else {
        ent->client->infopanel.entity = 0;
        /* HP/mana no longer drive the live portrait bars. Reuse hp as the
         * non-single selection-count cache so async removals (death/fog/hide)
         * can invalidate a still-multiselect info panel. -1 distinguishes
         * the building queue from an empty selection. */
        ent->client->infopanel.count = count == 1 ? -1 : (int32_t)count;
        ent->client->infopanel.xp = count == 1 ? 0 : group_types_key(selected, count);
    }
}

void UI_SendInfoPanel(edict_t *ent, edict_t * *selected, uint32_t count) {
    gameClient_t *previous_ui_client = ui_current_client;
    UI_SetCurrentClient(ent ? ent->client : NULL);
    UI_WriteStart(LAYER_INFOPANEL);
    if (count == 1) {
        bool const queue_panel = UI_UsesBuildingQueuePanel(ent->client, selected[0]);
        if (queue_panel) {
            UI_WriteBuildQueue(selected[0], ent->client);
        } else {
            UI_WriteSingleInfo(selected[0], ent->client);
        }
        /* Tooltip-bearing status icons and cargo buttons live in the info-panel
         * layer.  The client draws FT_TOOLTIPTEXT only from the layer that owns
         * the hovered source, so keep one shared presenter in this layer rather
         * than special-casing individual info-panel modes. */
        UI_WriteTooltipFrame();
    } else if (count > 1) {
        UI_WriteMultiselect(selected, count, ent->client);
    } else {
        edict_t const *widget = G_SelectedWidget(ent->client);
        if (widget) HUD_WriteWidgetInfo(widget);
    }
    UI_WriteEnd(ent);
    UI_SetCurrentClient(previous_ui_client);
    UI_SeedInfoPanelCache(ent, selected, count);
}

static uint32_t SelectedUnits(gameClient_t *client, edict_t * *out, uint32_t max_out) {
    return G_GetOrderedSelectedUnits(client, out, max_out);
}

void Get_Commands_f(edict_t *ent) {
    edict_t *selected = ent && ent->client ? G_GetMainSelectedUnit(ent->client) : NULL;
    gameClient_t *previous_ui_client;
    gameCommandButton_t buttons[12];
    gameCommandButton_t unit_buttons[12];
    uint8_t count;

    if (!ent || !ent->client || G_ClientMenuUISuppressed(ent)) return;
    G_UpdateShopPatronEffect(ent->client);
    G_UpdateRallyIndicator(ent->client);
    ent->client->commands_dirty = false;
    /* A command-card rebuild replaces server-owned build targeting. Clear the
     * cursor through the build subsystem before the generic menu reset loses
     * the callback that identifies the active placement mode. */
    G_ClearBuildPlacementMode(ent);
    /* The command bar can also be rebuilt while item-owned building
     * targeting is active (selection change, Escape, interrupted order). */
    S_AbilityTargetModeExit(ent);
    memset(&ent->client->menu, 0, sizeof(ent->client->menu));
    S_SpellBookClearClient(ent);
    /* PauseUnit leaves the portrait and inventory selected but clears the command grid (#2401). */
    if (!selected || G_UnitHasFlag(selected, UNIT_FLAG_SCRIPT_PAUSED) ||
        (!G_UnitCanControl(ent->client, selected) && !G_ShopShowsMerchandise(ent->client, selected))) {
        UI_TrackCommandAvailability(ent->client, NULL, NULL, 0);
        UI_ClearLayer(ent, LAYER_COMMANDBAR);
        return;
    }

    /* Command tooltip formatting is player-sensitive for research because the
     * next upgrade level determines gold/lumber cost. Keep the same current-
     * client contract used by UI_WRITE_LAYER while this manually-authored
     * command-bar layer is serialized. */
    previous_ui_client = ui_current_client;
    UI_SetCurrentClient(ent->client);
    UI_WriteStart(LAYER_COMMANDBAR);
    if (G_ShopShowsMerchandise(ent->client, selected)) {
        uint8_t const shop_count = G_GetShopButtons(&(shopItemButtonsParams_t){
            .client = ent->client, .shop = selected, .buttons = buttons, .max_buttons = 12 });
        uint8_t const unit_count = G_GetCommandButtons(selected, unit_buttons,
                                                        (uint8_t)(12 - shop_count));
        count = shop_count;
        FOR_LOOP(i, unit_count) {
            buttons[count] = unit_buttons[i];
            count++;
        }
    } else {
        count = G_GetSelectedCommandButtons(ent->client, selected, buttons, 12);
    }
    /* Resource-consuming buttons must agree with the authoritative advanced-
     * sharing check. Ordinary orders and hero skill points remain usable with
     * basic control; production, research, upgrades, revival and the Build
     * submenu (ui_builds is gated the same way) do not. */
    if (!G_UnitCanSpendResources(ent->client, selected)) {
        UnitProfile_t const *profile = G_UnitProfile(selected->class_id);
        FOR_LOOP(i, count) {
            bool production = buttons[i].building_upgrade != 0 ||
                              !strncmp(buttons[i].command, "revive:", 7) ||
                              !strcmp(buttons[i].command, STR_CmdCancelBuild) ||
                              !strcmp(buttons[i].command, STR_CmdBuild) ||
                              (!strcmp(buttons[i].command, STR_CmdCancel) &&
                               selected->build && G_HeroIsReviving(selected->build));
            if (profile && strlen(buttons[i].command) == 4) {
                cstring_t const lists[] = {profile->trains, profile->researches,
                                          profile->upgrade};
                FOR_LOOP(j, 3) {
                    if (!lists[j]) continue;
                    PARSE_LIST(lists[j], item, parse_segment) {
                        if (strlen(item) == 4 && !memcmp(item, buttons[i].command, 4)) {
                            production = true;
                            break;
                        }
                    }
                    if (production) break;
                }
            }
            if (production) buttons[i].disabled = 1;
        }
    }
    FOR_LOOP(i, count) {
        UI_WriteCommandButtonFrame(&buttons[i]);
    }
    UI_TrackCommandAvailability(ent->client, selected, buttons, count);
    if (count) UI_WriteTooltipFrame();
    UI_WriteEnd(ent);
    UI_SetCurrentClient(previous_ui_client);
}

static void WritePortraitFrame(edict_t *viewer, edict_t *ent) {
    uiFrame_t frame;
    char command[64];
    char anim[WC3_ANIMATION_PROPERTIES_SIZE + 24];
    cstring_t base;
    color32_t tint;

    if (!ent || !ent->s.model) return;
    memset(&frame, 0, sizeof(frame));
    frame.flags.type = FT_PORTRAIT;
    /* Alpha 0 hides the portrait while keeping the frame clickable for +portraitcamera. */
    tint = HUD_PortraitTint(viewer, ent);
    frame.color = tint;
    frame.tex.index = tint.a ? ent->s.model : 0;
    frame.stat = G_GetUnitTeamColor(ent);
    base = G_UnitResponseTalking(ent) ? "Portrait Talk" : "Portrait";
    if (ent->animation_props && *ent->animation_props) {
        snprintf(anim, sizeof(anim), "%s %s", base, ent->animation_props);
        for (char *p = anim; *p; p++) if (*p == ',') *p = ' ';
        base = anim;
    }
    frame.text = G_SpokenAnimation(base, G_UnitResponseTalking(ent));
    snprintf(command, sizeof(command), "+portraitcamera %u", (unsigned)ent->s.number);
    frame.onclick = command;
    UI_SetFrameRect(&frame, WC3_HUD_PORTRAIT_X, WC3_HUD_PORTRAIT_Y,
                    WC3_HUD_PORTRAIT_WIDTH, WC3_HUD_PORTRAIT_HEIGHT);
    UI_WriteProxyFrame(&frame, NULL, 0);
}

static color32_t PortraitHealthColor(edict_t *ent) {
    float ratio;
    float red;
    float green;

    if (!ent || ent->health.max_value <= 0.0f) return MAKE(color32_t, 255, 0, 0, 255);
    ratio = MAX(0.0f, MIN(1.0f, ent->health.value / ent->health.max_value));
    red = MIN(1.0f, 2.0f - ratio * 2.0f);
    green = MIN(1.0f, ratio * 2.0f);
    return MAKE(color32_t,
                (uint8_t)(red * 255.0f + 0.5f),
                (uint8_t)(green * 255.0f + 0.5f),
                0, 255);
}

static void WritePortraitText(cstring_t text, color32_t color, float bottom, uint32_t stat) {
    uiFrame_t frame;
    uiLabel_t label;

    memset(&frame, 0, sizeof(frame));
    memset(&label, 0, sizeof(label));
    frame.flags.type = FT_STRING;
    frame.text = text && *text ? text : " ";
    frame.color = color;
    frame.stat = stat;
    frame.textLength = 20; /* Warsmash UnitPortraitTextTemplate */
    /* The portrait's text bar, 98 px of 1024 in 1.29.2 as here: a text wider than it is not drawn (#732). It was
     * 0.0835, wide enough for "150000 / 150000", which 1.29.2 drops. */
    frame.size.width = 0.0765625f;
    frame.size.height = 0.01640625f;
    /* Larger than the other HUD text, as 1.29.2's: at HUD_FONT_SIZE "20000 / 20000" fit the bar (#1035). */
    label.font = GI_FontIndex(&gi, Theme_String("MasterFont", "Fonts\\FRIZQT__.TTF"), HUD_PORTRAIT_FONT_SIZE);
    label.textalignx = FONT_JUSTIFYCENTER;
    label.textaligny = FONT_JUSTIFYBOTTOM;
    /* 1.29.2 draws no "100000 / 100000" or "20000 / 20000" under the portrait: a text wider than its bar is dropped,
     * not cut (#732, tools/parity/probes/portrait-hp.j). */
    label.flags = UILABEL_HIDE_OVERFLOW;
    /* The string has natural text width. Anchor its midpoint to the portrait
     * midpoint and its bottom edge to the Warsmash UnitPortrait offsets. */
    UI_SetFramePoint(&frame.points.x[FPP_MID], FPP_MIN, 0, 0.25275f, false);
    UI_SetFramePoint(&frame.points.y[FPP_MAX], FPP_MIN, 0, bottom, true);
    UI_WriteProxyFrame(&frame, &label, sizeof(label));
}

static void WritePortraitStats(edict_t *ent) {
    char health[32];
    char mana[32];
    int32_t hp;
    int32_t max_hp;
    int32_t mp;
    int32_t max_mp;

    if (!ent) return;
    /* Retail rounds current life up, even on a Farm with no regeneration. Mana still truncates (#2405). */
    hp = (int32_t)ceilf(MAX(0.0f, ent->health.value));
    max_hp = (int32_t)MAX(0.0f, ent->health.max_value);
    mp = (int32_t)MAX(0.0f, ent->mana.value);
    max_mp = (int32_t)MAX(0.0f, ent->mana.max_value);

    snprintf(health, sizeof(health), "%ld / %ld", (long)hp, (long)max_hp);
    if (max_mp > 0)
        snprintf(mana, sizeof(mana), "%ld / %ld", (long)mp, (long)max_mp);
    else
        mana[0] = '\0';

    /* Warsmash's UnitPortrait places the stat strings in the 0.029-high strip
     * below the model: HP at BOTTOM + 0.014 and mana at BOTTOM - 0.0005.
     * Open Work Work keeps the portrait runtime-authored because SmashUI is not a
     * retail MPQ FDF, but uses the same final WC3-space geometry. */
    /* Move both baselines up by roughly two pixels while preserving their gap. */
    /* 1.29.2 shows an invulnerable unit's hit points (a Footman with Avul or SetUnitInvulnerable, Element TD's
     * Builder); they were hidden for every invulnerable unit. An invulnerable building shows none (a Gold Mine, a
     * Farm with Avul or SetUnitInvulnerable, the Circle of Power, a shop, the Fountain of Health), and a Farm without
     * shows its own (#732, tools/parity/probes/portrait-hp.j), also when it or a Footman holds gold (Agld), which
     * hid them too (info-panel-gold.j). */
    if (!(G_UnitIsStructure(ent) && S_UnitInvulnerable(ent)))
        WritePortraitText(health, PortraitHealthColor(ent), 0.584f, UI_STAT_SELECTION_HEALTH_TEXT);
    WritePortraitText(mana, COLOR32_WHITE, 0.5985f, UI_STAT_SELECTION_MANA_TEXT);
}

void UI_WriteSelectedPortraitLayer(edict_t *ent) {
    edict_t *focused;

    if (!ent || !ent->client) return;
    focused = HUD_PortraitUnit(ent->client);

    UI_WriteStart(LAYER_PORTRAIT);
    UI_WriteModernPortraitBacking(ent->client);
    if (focused) {
        WritePortraitFrame(ent, focused);
        WritePortraitStats(focused);
    } else {
        edict_t const *widget = G_SelectedWidget(ent->client);
        if (widget) HUD_WriteWidgetPortrait(widget);
    }
    UI_WriteEnd(ent);
}

/* WC3's classic inventory cover has no usable ROC FDF definition, so construct
 * the native frame directly. Its art is the recipient's race skin (the caller makes it ui_current_client), as the
 * console tiles are: the bare war3skins key was sent before and reached the client unresolved, which drew the
 * Default section's Human cover for a Night Elf, Orc or Undead player too. */
static void WriteInventoryCover(edict_t *player) {
    static FRAMEDEF frame;
    cstring_t art = UI_ThemeImagePath("ConsoleInventoryCoverTexture");
    if (!UI_ConsoleShows(player->client, CONSOLE_PART_INVENTORY_COVER)) return;

    UI_InitFrame(&frame, FT_TEXTURE);
    /* The 256x512 cover BLP is painted over ConsoleTexture02/03 texel for texel, so it is drawn at the
     * console's 0.0005 per texel (ConsoleUI.fdf: 0.256 per 512-texel tile, 0.176 for V 0.3125..1). Rows
     * 0..194 are clear, so V starts at row 195 and the 317 rows left are 0.1585 tall. The height was 0.175,
     * which stretched them 10% and lifted the cover's wall 0.0145 above the console wall beside it (lion
     * 0.013, emblem 0.010); a 1.29.2 capture measures the cover at 1.20 px per texel across and down. */
    frame.Texture.TexCoord.min.y = 0.380859375f;
    UI_SetSize(&frame, 0.128f, 0.256f * (1.0f - frame.Texture.TexCoord.min.y));
    /* Native WC3 anchor is BOTTOMRIGHT at (0.600, 0.000) in bottom-left coordinates.
     * Relative to Open Work Work's top-left scene origin that is x=0.600, y=0.600. */
    UI_SetPoint(&frame, FRAMEPOINT_BOTTOMRIGHT, NULL, FRAMEPOINT_TOPLEFT, 0.600f, -0.600f);
    frame.AlphaMode = BLEND_MODE_ALPHAKEY;
    frame.Texture.Image = GI_ImageIndex(&gi, art);
    UI_WriteFrame(&frame);
}

/* The slots a unit has no capacity for show the race's slot filler over their bays, as in 1.29.2. A custom map's
 * larger inventory (#2141) covers the console's six painted bays with that filler and draws an empty socket, the
 * transport slot's frame, under each of its slots. */
static void WriteInventorySlots(uint32_t capacity) {
    cstring_t const filler = "ConsoleInventoryNoCapacity", socket = Theme_String("CargoBackdrop", NULL);
    invSlotRect_t const first = HUD_InventorySlotRect(0, CLASSIC_INVENTORY);
    invSlotRect_t const last = HUD_InventorySlotRect(CLASSIC_INVENTORY - 1, CLASSIC_INVENTORY);

    if (capacity <= CLASSIC_INVENTORY) {
        for (uint32_t slot = capacity; slot < CLASSIC_INVENTORY; slot++) {
            invSlotRect_t const r = HUD_InventorySlotRect(slot, capacity);
            UI_WriteTextureFrame(r.x, r.y, r.size, r.size, filler);
        }
        return;
    }
    UI_WriteTextureFrame(first.x, first.y, last.x + last.size - first.x, last.y + last.size - first.y, filler);
    if (!socket || !*socket) {
        fprintf(stderr, "WriteInventory: missing CargoBackdrop texture for the inventory's sockets\n");
        return;
    }
    FOR_LOOP(slot, capacity) {
        invSlotRect_t const r = HUD_InventorySlotRect(slot, capacity);
        UI_WriteTextureFrame(r.x, r.y, r.size, r.size, socket);
    }
}

static void WriteInventoryTitle(void) {
    uiFrame_t frame = { 0 };
    uiLabel_t label = { 0 };

    frame.flags.type = FT_STRING;
    frame.text = UI_GetString("INVENTORY");
    frame.color = MAKE(color32_t, 252, 222, 18, 255);
    label.font = GI_FontIndex(&gi, "Fonts\\FRIZQT__.TTF", 11);
    label.textalignx = FONT_JUSTIFYCENTER;
    label.textaligny = FONT_JUSTIFYMIDDLE;
    UI_SetFrameRect(&frame, 0.516f, 0.4684375f, 0.071f, 0.01125f);
    UI_WriteProxyFrame(&frame, &label, sizeof(label));
}

/* Pawnable items show the sale quote before the localized instruction and item description. */
static void FormatInventoryTooltip(gameInventoryItem_t const *icon, edict_t const *item, string_t out, uint32_t size) {
    char brief[1024];
    cstring_t tip = icon->tooltip;
    if (item && G_ItemIsPawnable(item)) {
        static char const hint_key[] = "ITEM_PAWN_TOOLTIP";
        shopPawnValue_t const pawn = G_ShopPawnValue(item);
        uint32_t const gold_icon = GI_ImageIndex(&gi, "ToolTipGoldIcon");
        cstring_t const hint = UI_GetString(hint_key);
        bool const has_hint = strcmp(hint, hint_key) && *hint;
        /* Retail keeps the price and instruction in the short form too. */
        snprintf(brief, sizeof(brief), "%s|n<Icon,%u> |cffffcc00%u|r%s%s",
                 tip, gold_icon, pawn.gold, has_hint ? "|n" : "", has_hint ? hint : "");
        tip = brief;
    }
    UI_FormatTooltip("", tip, icon->ubertip, 0, out, size);
}

/* Items the viewer cannot use, a selected shop's customer's or another player's, show the DIS icon and take no click, as
 * in 1.29.2 (#2941, owner decision 2026-12-19: no using or selling from an open shop, though nothing would break).
 * They were the enabled icon at half brightness. A shop's customer's items also say nothing but their name. */
static void WriteInventory(edict_t *player, edict_t *ent, bool shop_mode, bool can_control) {
    bool const disabled = shop_mode || !can_control || UI_HudBlocked(player->client); /* or a window is open (#2957) */
    gameInventoryItem_t items[MAX_INVENTORY];
    uint32_t capacity = G_InventoryCapacity(ent);
    uint8_t count;

    if (!capacity) { WriteInventoryCover(player); return; }
    WriteInventoryTitle();
    WriteInventorySlots(capacity);

    count = G_GetInventory(ent, items, MAX_INVENTORY);
    FOR_LOOP(i, count) {
        invSlotRect_t const r = HUD_InventorySlotRect(items[i].slot, capacity);
        uiFrame_t frame;
        uiCommandButton_t state = {0};
        char onclick[128];
        char onrightclick[128];
        char tooltip[1024];
        memset(&frame, 0, sizeof(frame));
        frame.flags.type = FT_COMMANDBUTTON;
        frame.color = COLOR32_WHITE;
        if (disabled) UI_SetDisabledIcon(&frame, items[i].art);
        else frame.tex.index = GI_ImageIndex(&gi, items[i].art);
        frame.value = items[i].cooldown;
        state.radialStartTime = items[i].cooldown_start_time;
        state.radialEndTime = items[i].cooldown_end_time;
        if (state.radialEndTime != state.radialStartTime) frame.flagsvalue |= UIFLAG_RADIAL_SHADE;
        if (disabled) frame.flagsvalue |= UIFRAME_DISABLED;
        /* 1.29.2 omits the price and sell instruction when inspecting another player's items. */
        edict_t const *sale_item = can_control ? G_InventoryItem(ent, items[i].slot) : NULL;
        if (shop_mode) UI_FormatTooltip("", items[i].tooltip, NULL, 0, tooltip, sizeof(tooltip));
        else FormatInventoryTooltip(&items[i], sale_item, tooltip, sizeof(tooltip));
        frame.tooltip = tooltip;
        if (!disabled) {
            snprintf(onclick, sizeof(onclick), "inventory %u", (unsigned)items[i].slot);
            snprintf(onrightclick, sizeof(onrightclick), "itemdrag %u", (unsigned)items[i].slot);
            frame.onclick = onclick;
        }
        /* Command-button text is the existing secondary/right-click command
         * channel (also used by autocast). Inventory items use it to begin the
         * Warsmash-style hold-item cursor interaction. */
        frame.text = disabled ? NULL : onrightclick;
        UI_SetFrameRect(&frame, r.x, r.y, r.size, r.size);
        UI_WriteProxyFrame(&frame, &state, sizeof(state));
        if (items[i].charges) UI_WriteCountBox(frame.number, items[i].charges);
    }
    bool const pack = !shop_mode && UI_WritePack(ent, disabled);
    if (count || pack) UI_WriteTooltipFrame();
}

static void UI_SendInventoryLayer(edict_t *ent, edict_t * *selected, uint32_t count) {
    edict_t *focused = count > 0 && ent && ent->client ? G_GetMainSelectedUnit(ent->client) : NULL;
    bool shop_mode = focused && (G_CanUseItemShop(ent->client, focused) ||
                                 G_CanUseUnitShop(ent->client, focused));
    bool can_control = focused && G_UnitCanControl(ent->client, focused);

    (void)selected;
    /* Neutral shops borrow the selected patron's inventory presentation while
     * the building itself remains the world selection, matching Warcraft's
     * shop flow without granting command authority over the neutral unit. */
    if (focused && G_CanUseItemShop(ent->client, focused)) {
        focused = G_FindShopPatron(ent->client, focused);
        can_control = focused && G_UnitCanControl(ent->client, focused);
    }
    gameClient_t *previous_ui_client = ui_current_client;
    UI_SetCurrentClient(ent ? ent->client : NULL);
    UI_WriteStart(LAYER_INVENTORY);
    /* A visible hero's items can be inspected without control. The cover used to hide them too.
     * Reuse the shop's read-only slots so neither use nor drag commands reach the viewer. */
    bool const inspect = !can_control && G_UnitIsHero(focused) && G_UnitCanBeSelected(ent->client, focused);
    if (focused && (can_control || shop_mode || inspect)) {
        WriteInventory(ent, focused, shop_mode, can_control);
    } else {
        /* 1.29.2 covers the inventory, lion emblem and all, when nothing is selected too; an empty layer here left
         * the console's bare item slots showing at the start of every game. */
        WriteInventoryCover(ent);
    }
    UI_WriteEnd(ent);
    UI_SetCurrentClient(previous_ui_client);
}

void G_RefreshInventoryLayer(edict_t *ent) {
    edict_t *selected[MAX_SELECTED_ENTITIES];
    uint32_t count;

    if (!ent || !ent->client) return;
    count = SelectedUnits(ent->client, selected, MAX_SELECTED_ENTITIES);
    UI_SendInventoryLayer(ent, selected, count);
}

void Get_Portrait_f(edict_t *ent) {
    edict_t *selected[MAX_SELECTED_ENTITIES];
    uint32_t count;

    if (!ent || !ent->client) return;
    count = SelectedUnits(ent->client, selected, MAX_SELECTED_ENTITIES);

    /* A normal-game transmission temporarily owns LAYER_PORTRAIT. Selection
     * still updates the info/inventory panels, but the talking head remains
     * authoritative until the transmission ends. */
    UI_WriteDialoguePresentation(ent);

    UI_SendInfoPanel(ent, selected, count);
    UI_SendInventoryLayer(ent, selected, count);
}

void G_InvalidateUnitInfoPanel(edict_t *unit) {
    if (!unit) return;
    FOR_LOOP(i, game.max_clients) {
        gameClient_t *client = game.clients + i;
        if (client->connected && G_IsEntitySelected(client, unit)) {
            /* -1 means the queue layer was already serialized. Preserve the
             * existing cache representation, but make that queue panel dirty
             * so an upgrade/construction state change is sent next frame. */
            if (client->infopanel.count == -1) {
                client->infopanel.count = 0;
            } else if (client->infopanel.entity == unit->s.number) {
                /* UINT32_MAX is outside the entity-number range. Reuse the
                 * entity cache key to invalidate only a currently displayed
                 * single-unit panel without changing the save layout. */
                client->infopanel.entity = UINT32_MAX;
            }
        }
    }
}

/* The portrait layer is authored separately from the info panel and is not
 * rebuilt by G_UpdateClientInfoPanels(). In-place type changes therefore have
 * to dirty the selected-unit presentation explicitly so G_RunClients() emits
 * the new model on the next server frame. Keep this deferred rather than
 * writing svc_layout from inside gameplay state mutation. */
void G_InvalidateUnitPortrait(edict_t *unit) {
    if (!unit) return;
    FOR_LOOP(i, game.max_clients) {
        gameClient_t *client = game.clients + i;
        if (client->connected && G_IsEntitySelected(client, unit))
            client->presentation_dirty = true;
    }
}

/* Whole hit points or mana for the portrait text, truncated as Warsmash's FastNumberFormat does. stats[] is 32-bit
 * since protocol 33; this clamped to 65535, so Battle Tanks' 100000-hit-point shops read "65535 / 65535". The
 * double keeps the cast defined at the uint32_t ceiling. */
static uint32_t SelectedPortraitStat(float value) {
    return (uint32_t)MIN((double)MAX(0.0f, value), (double)UINT32_MAX);
}

static uint16_t SelectedTimedStatusStat(gameClient_t *client, edict_t *selected) {
    heroabilitystatus_t const *status;
    float fraction;

    if (!client || !selected) return 0;
    status = unit_findtimedbarstatus(selected);
    if (!TimedStatusVisibleToViewer(selected, client, status)) return 0;
    fraction = unit_statusremainingfraction(status);
    return (uint16_t)MIN((uint32_t)(fraction * (float)USHRT_MAX + 0.5f), (uint32_t)USHRT_MAX);
}

#ifdef BZ_TESTS
uint16_t UI_TestSelectedTimedStatusStat(gameClient_t *client, edict_t *selected) {
    return SelectedTimedStatusStat(client, selected);
}
#endif

static void UpdateSelectedLiveStats(gameClient_t *client, edict_t *selected) {
    uint16_t old_timed;
    uint16_t new_timed;
    int debug;

    if (!client) return;
    old_timed = client->ps.stats[UI_PLAYERSTAT_SELECTION_TIMED_STATUS];
    debug = timed_status_debug_level();
    if (!selected) {
        client->ps.stats[UI_PLAYERSTAT_SELECTION_HEALTH] = 0;
        client->ps.stats[UI_PLAYERSTAT_SELECTION_MAX_HEALTH] = 0;
        client->ps.stats[UI_PLAYERSTAT_SELECTION_MANA] = 0;
        client->ps.stats[UI_PLAYERSTAT_SELECTION_MAX_MANA] = 0;
        client->ps.stats[UI_PLAYERSTAT_SELECTION_TIMED_STATUS] = 0;
        if (debug >= 2 && old_timed) {
            fprintf(stderr,
                    "WC3_TIMED_STATUS server publish player=%u unit=<none> old=%u new=0\n",
                    (unsigned)client->ps.number, (unsigned)old_timed);
        }
        return;
    }
    /* The live binding replaces the initial portrait text, so both need the same life rounding. */
    client->ps.stats[UI_PLAYERSTAT_SELECTION_HEALTH] = SelectedPortraitStat(ceilf(selected->health.value));
    client->ps.stats[UI_PLAYERSTAT_SELECTION_MAX_HEALTH] = SelectedPortraitStat(selected->health.max_value);
    client->ps.stats[UI_PLAYERSTAT_SELECTION_MANA] = SelectedPortraitStat(selected->mana.value);
    client->ps.stats[UI_PLAYERSTAT_SELECTION_MAX_MANA] = SelectedPortraitStat(selected->mana.max_value);
    new_timed = SelectedTimedStatusStat(client, selected);
    client->ps.stats[UI_PLAYERSTAT_SELECTION_TIMED_STATUS] = new_timed;
    if (debug >= 2 && old_timed != new_timed) {
        uint32_t const old_bucket = ((uint32_t)old_timed * 10u) / USHRT_MAX;
        uint32_t const new_bucket = ((uint32_t)new_timed * 10u) / USHRT_MAX;
        if (debug >= 3 || old_timed == 0 || new_timed == 0 || old_bucket != new_bucket) {
            fprintf(stderr,
                    "WC3_TIMED_STATUS server publish player=%u unit=%u old=%u new=%u fraction=%.4f\n",
                    (unsigned)client->ps.number, (unsigned)selected->s.number,
                    (unsigned)old_timed, (unsigned)new_timed,
                    new_timed / (float)USHRT_MAX);
        }
    }
}

/* Keep selected-unit HP/mana and the normalized timed-status fraction in
 * playerState so live bars/text update through ordinary snapshots instead of
 * forcing a whole FDF layer resend every server frame. Re-send LAYER_INFOPANEL
 * only when its static presentation (selection, timer eligibility/label, XP) changes. */
void G_RefreshInfoPanel(edict_t *ent) {
    edict_t *selected[MAX_SELECTED_ENTITIES];
    uint32_t count;
    bool queue_panel;

    if (!ent || !ent->client) return;
    count = SelectedUnits(ent->client, selected, MAX_SELECTED_ENTITIES);
    UpdateSelectedLiveStats(ent->client, count ? G_GetMainSelectedUnit(ent->client) : NULL);
    if (count != 1) {
        if (ent->client->infopanel.entity == 0 &&
            ent->client->infopanel.count == (int32_t)count &&
            ent->client->infopanel.xp == group_types_key(selected, count)) {
            return;
        }
        UI_SendInfoPanel(ent, selected, count);
        return;
    }

    queue_panel = UI_UsesBuildingQueuePanel(ent->client, selected[0]);
    if (queue_panel) {
        /* A selected building can enter construction or an in-place upgrade
         * without a new selection event. The queue-panel cache is 0/-1 only
         * after its layer has actually been serialized; any other cache state
         * needs the transition payload before the live queue timer can update. */
        /* The client-side queue timer advances from its serialized timestamps.
         * Rebuild them while Unsummon owns the building so a paused training
         * queue remains visually paused instead of continuing on the client. */
        if (G_BuildingIsUnsummoning(selected[0]) ||
            ent->client->infopanel.entity != 0 || ent->client->infopanel.count != -1) {
            UI_SendInfoPanel(ent, selected, count);
        }
        return;
    }
    /* HP/mana/timed-status progress are live player-state bindings, so changing
     * their values must not force LAYER_INFOPANEL/FDF reserialization every frame. */
    if (selected[0]->s.number == ent->client->infopanel.entity &&
        single_panel_key(selected[0]) == ent->client->infopanel.xp &&
        !HUD_HoldChanged(ent->client, selected[0])) {
        return;
    }
    UI_SendInfoPanel(ent, selected, count);
}

/* Once per server frame, keep every connected player's info panel in sync.
 * Client edicts live in the reserved [0, max_clients) range and are not normal
 * in-use world entities, so do not gate this on edict->inuse. */
void G_UpdateClientInfoPanels(void) {
    FOR_LOOP(i, game.max_clients) FOR_CLIENT_VIEWS(game.clients + i) { /* each machine's panel shows its selection */
        gameClient_t *client = game.clients + i;
        edict_t *ent;

        if (!client->connected) continue;
        ent = G_GetPlayerEntityByNumber(client->ps.number);
        if (ent && ent->client == client) G_RefreshInfoPanel(ent);
    }
}

/* Re-send LAYER_CONSOLE only when resource display/tooltip state changed. */
void G_RefreshResourceBar(edict_t *ent) {
    static player_t const nobody; /* an observer's bar with no player's unit selected reads 0/0/0 */
    player_t const *ps;
    gameClient_t *view;
    int32_t gold, lumber, food_u, food_c, gold_rate, lumber_rate;
    uint8_t viewnum;

    if (!ent || !ent->client) return;
    /* The bar shows the viewed player's economy: the player's own, or an observer's selected unit's owner's. */
    view        = G_ResourceBarClient(ent->client);
    ps          = view ? &view->ps : &nobody;
    viewnum     = view ? (uint8_t)view->ps.number : MAX_PLAYERS;
    gold        = (int32_t)ps->stats[PLAYERSTATE_RESOURCE_GOLD];
    lumber      = (int32_t)ps->stats[PLAYERSTATE_RESOURCE_LUMBER];
    food_u      = (int32_t)ps->stats[PLAYERSTATE_RESOURCE_FOOD_USED];
    food_c      = G_GetEffectiveFoodCap(view);
    gold_rate   = (int32_t)ps->stats[PLAYERSTATE_GOLD_UPKEEP_RATE];
    lumber_rate = (int32_t)ps->stats[PLAYERSTATE_LUMBER_UPKEEP_RATE];

    if (ent->client->quest_until <= level.time) ent->client->quest_until = 0;
    if (ent->client->ps.number < MAX_CLIENTS && hud.res_view[ent->client->ps.number] != viewnum)
        ent->client->resourcebar.gold = -1, hud.res_view[ent->client->ps.number] = viewnum;
    if (ent->client->quest_until == ent->client->resourcebar.quest_until &&
        gold        == ent->client->resourcebar.gold        &&
        lumber      == ent->client->resourcebar.lumber      &&
        food_u      == ent->client->resourcebar.food_used   &&
        food_c      == ent->client->resourcebar.food_cap    &&
        gold_rate   == ent->client->resourcebar.gold_rate   &&
        lumber_rate == ent->client->resourcebar.lumber_rate)
        return;

    /* Allied Team Resources reads this player's economy; refresh eligible
     * viewers on real changes, not on every frame. Even owners without a
     * viewer feed the panels of allies holding advanced control. */
    G_MarkMultiboardPlayerDirty(ent->client->ps.number);

    uint32_t const player = ent->client->ps.number;
    if (ent->client->connected || (player < MAX_PLAYERS && level.fow.players[player].recorded))
        UI_WritePlayerConsole(ent, food_u, food_c);

    ent->client->resourcebar.quest_until = ent->client->quest_until;
    ent->client->resourcebar.gold        = gold;
    ent->client->resourcebar.lumber      = lumber;
    ent->client->resourcebar.food_used   = food_u;
    ent->client->resourcebar.food_cap    = food_c;
    ent->client->resourcebar.gold_rate   = gold_rate;
    ent->client->resourcebar.lumber_rate = lumber_rate;
}

/* Reserved player edicts are connected clients, not inuse world units. */
/* Every player slot, not only connected clients: the compare pass is what
 * notices a computer ally's spending for Team Resources. */
void G_UpdateClientResourceBars(void) {
    /* The Quests button greys with an empty quest log, which no resource value tracks: when the log gains its
     * first quest or loses its last, force every console out again the way a load does (gold -1). Kept here, not
     * in gameClient_t, so the save layout stays as it is; after a load the first pass simply re-authors. */
    static bool quests_shown;
    bool const quests = UI_QuestsAvailable();
    FOR_LOOP(i, game.max_clients) {
        if (quests != quests_shown) game.clients[i].resourcebar.gold = -1;
        edict_t *ent = G_GetPlayerEntityByNumber(game.clients[i].ps.number);
        UI_UpdateUpkeepNotice(ent);
        G_RefreshResourceBar(ent);
    }
    quests_shown = quests;
}
