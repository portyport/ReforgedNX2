/*
 * hud_unit.c — Server-side unit HUD data helpers.
 */

#include "hud_local.h"
#include "skills/s_forsaken.h"
#include "hud_unit_art.h"
#include "hud_utils.h"
#include "hud/hud_hotkey.h"
#include "hud/command_card_refresh.h"
#include "units/ability_off.h"
#include "hud/card_order.h"
#include "hud/card_lit.h"
#include "script/jass_item_text.h"
#include "../skills/s_skills.h"
#include "../skills/s_cargo_query.h"
#include "../world/g_day_night.h"
#include "script/jass_ability_presentation.h"
#include "units/equipment.h"

typedef struct {
    edict_t *ent;
    uint32_t code;
    uint32_t level;
    gameCommandButton_t *button;
} commandCooldownParams_t;

/* Focused diagnostics for the worker repair command card.  This is opt-in
 * because command buttons are rebuilt frequently while a unit is selected. */
static bool G_RepairCommandDebugEnabled(void) {
    return gi.CvarString && atoi(gi.CvarString("wc3_repair_command_debug", "0")) != 0;
}

static bool G_IsRepairCommandDebugUnit(edict_t const *ent) {
    cstring_t id;
    if (!ent) return false;
    id = GetClassName(ent->class_id);
    return id && (!strcmp(id, "hpea") || !strcmp(id, "opeo") ||
                  !strcmp(id, "ewsp") || !strcmp(id, "uaco"));
}

static bool G_IsRepairDiagnosticRawcode(cstring_t rawcode);

static void G_RepairCommandTrace(edict_t const *ent, cstring_t rawcode, cstring_t stage,
                                 ability_t const *ability, bool eligible, bool emitted) {
    if (!G_RepairCommandDebugEnabled() || !G_IsRepairCommandDebugUnit(ent)) return;
    fprintf(stderr,
            "WC3_REPAIR_BUTTON unit=%ld id=%.4s rawcode=%.4s stage=%s handler=%s flags=0x%x eligible=%d emitted=%d\n",
            (long)(ent - g_edicts), GetClassName(ent->class_id), rawcode ? rawcode : "----",
            stage ? stage : "?", ability && ability->classname ? ability->classname : "<unresolved>",
            ability ? ability->flags : 0, eligible ? 1 : 0, emitted ? 1 : 0);
}

static void G_RepairAbilityDataTrace(edict_t const *ent, cstring_t rawcode) {
    AbilityData_t const *data;
    if (!G_RepairCommandDebugEnabled() || !G_IsRepairCommandDebugUnit(ent) || !G_IsRepairDiagnosticRawcode(rawcode)) return;
    data = G_AbilityDataName(rawcode);
    fprintf(stderr,
            "WC3_REPAIR_BUTTON unit=%ld id=%.4s rawcode=%.4s ability_data=id=%.4s code=%.4s uberAlias=%.4s resolved=%s\n",
            (long)(ent - g_edicts), GetClassName(ent->class_id), rawcode,
            data && data->id ? GetClassName(data->id) : "----",
            data && data->code ? GetClassName(data->code) : "----",
            data && data->uberAlias ? GetClassName(data->uberAlias) : "----",
            FindAbilityForCommand(rawcode) && FindAbilityForCommand(rawcode)->classname ?
                FindAbilityForCommand(rawcode)->classname : "<unresolved>");
}

static bool G_IsRepairDiagnosticRawcode(cstring_t rawcode) {
    return rawcode && strlen(rawcode) == 4 &&
           (!strcmp(rawcode, "Ahrp") || !strcmp(rawcode, "Arep") ||
            !strcmp(rawcode, "Aren") || !strcmp(rawcode, "Auns"));
}

static void G_SetCommandCooldown(commandCooldownParams_t const *params) {
    abilityCooldownWindow_t window;
    if (!params || !params->button) return;
    params->button->cooldown = S_SpellCooldownFraction(params->ent, params->code, params->level);
    if (!S_SpellCooldownWindow(params->ent, params->code, &window)) {
        params->button->cooldown_start_time = 0;
        params->button->cooldown_end_time = 0;
    } else {
        params->button->cooldown_start_time = window.start_time;
        params->button->cooldown_end_time = window.end_time;
    }
}

static cstring_t G_ResearchField(cstring_t field, bool research) {
    static char buffer[64];

    if (!research) {
        return field;
    }
    snprintf(buffer, sizeof(buffer), "Research%s", field);
    return buffer;
}

cstring_t GetBuildCommand(unitRace_t race) {
    switch (race) {
        case RACE_HUMAN: return STR_CmdBuildHuman;
        case RACE_ORC: return STR_CmdBuildOrc;
        case RACE_UNDEAD: return STR_CmdBuildUndead;
        case RACE_NIGHTELF: return STR_CmdBuildNightElf;
        default: return STR_CmdBuild;
    }
}

static cstring_t G_CommandArtCode(edict_t *ent, cstring_t code) {
    if (!strcmp(code, STR_CmdBuild)) {
        return GetBuildCommand(WC3_RaceFromString(ent->data.UnitData->race));
    }
    /* Ability rawcode is AChv, but retail AbilityFunc data uses [AChV].
     * INI section lookup is case-sensitive, so use the authored spelling for
     * presentation fields such as Art and Buttonpos. */
    if (!strcmp(code, "AChv")) return "AChV";
    return code;
}

static cstring_t G_RallyCommandArt(edict_t const *ent) {
    unitRace_t race = ent && ent->data.UnitData ?
        WC3_RaceFromString(ent->data.UnitData->race) : RACE_UNKNOWN;

    /* Pocket Factory units are authored as creeps, but are owned by the
     * player's race. Use that race for their command-card Rally icon. */
    if (race != RACE_HUMAN && race != RACE_ORC && race != RACE_NIGHTELF && race != RACE_UNDEAD) {
        gameClient_t const *owner = ent ? G_GetPlayerClientByNumber(ent->s.player) : NULL;
        if (owner) {
            switch (owner->ps.race) {
                case kPlayerRaceHuman: race = RACE_HUMAN; break;
                case kPlayerRaceOrc: race = RACE_ORC; break;
                case kPlayerRaceNightElf: race = RACE_NIGHTELF; break;
                case kPlayerRaceUndead: race = RACE_UNDEAD; break;
                default: break;
            }
        }
    }

    switch (race) {
        case RACE_ORC: return "ReplaceableTextures\\CommandButtons\\BTNOrcRallyPoint.blp";
        case RACE_NIGHTELF: return "ReplaceableTextures\\CommandButtons\\BTNRallyPointNightElf.blp";
        case RACE_UNDEAD: return "ReplaceableTextures\\CommandButtons\\BTNRallyPointUndead.blp";
        default: return "ReplaceableTextures\\CommandButtons\\BTNRallyPoint.blp";
    }
}

static cstring_t G_RemoveQuotes(cstring_t text) {
    static char buffers[4][1024];
    static uint32_t cursor;
    string_t out = buffers[cursor++ & 3];
    size_t len;

    out[0] = '\0';
    if (!text) {
        return out;
    }
    len = strlen(text);
    if (len >= 2 && text[0] == '"' && text[len - 1] == '"') {
        len = MIN(len - 2, sizeof(buffers[0]) - 1);
        memcpy(out, text + 1, len);
        out[len] = '\0';
    } else {
        strlcpy(out, text, sizeof(buffers[0]));
    }
    return out;
}

static cstring_t G_AbilityString(cstring_t classname, cstring_t field) {
    cstring_t value = G_AbilityDataText(classname, field);
    if (!value) value = G_ItemUpgradeDataText(classname, field);
    return value ? value : G_UnitDataText(classname, field);
}

static cstring_t G_ProcessTooltipString(cstring_t input) {
    static char buffers[4][1024];
    static uint32_t cursor;
    string_t out = buffers[cursor++ & 3];

    out[0] = '\0';
    if (!input) {
        return out;
    }
    for (cstring_t p = input; *p && strlen(out) < sizeof(buffers[0]) - 1; p++) {
        if (*p == '<') {
            char classname[16];
            char field[16];
            char format[16] = "";
            cstring_t replacement;
            int matched = sscanf(p, "<%15[^,],%15[^,>],%15[^>]>", classname, field, format);

            if (matched == 2 && (replacement = G_AbilityString(classname, field))) {
                strncat(out, replacement, sizeof(buffers[0]) - strlen(out) - 1);
                p += strlen(classname) + strlen(field) + 2;
                continue;
            }
            if (matched == 3 && !strcmp(format, "%") &&
                (replacement = G_AbilityString(classname, field))) {
                char *end;
                double const value = strtod(replacement, &end);
                if (end != replacement && !*end) {
                    char percent[32];
                    snprintf(percent, sizeof(percent), "%.0f", value * 100.0);
                    strncat(out, percent, sizeof(buffers[0]) - strlen(out) - 1);
                    p += strlen(classname) + strlen(field) + strlen(format) + 3;
                    continue;
                }
            }
        }
        strncat(out, p, 1);
    }
    return out;
}

cstring_t G_StringForLevel(cstring_t text, uint32_t level) {
    if (!text || level == 0) {
        return text;
    }
    PARSE_LIST(text, perlevel, parse_segment) {
        if (level > 1) {
            level--;
        } else {
            return perlevel;
        }
    }
    return text;
}

static cstring_t G_FormatTooltipLevel(cstring_t input, uint32_t level) {
    static char buffers[4][1024];
    static uint32_t cursor;
    string_t out = buffers[cursor++ & 3];
    string_t const out_end = out + sizeof(buffers[0]) - 1;

    if (!input) {
        out[0] = '\0';
        return out;
    }
    while (*input && out < out_end) {
        if (level && input[0] == '%' && input[1] == 'd') {
            char number[16];
            size_t count;

            snprintf(number, sizeof(number), "%u", (unsigned)level);
            count = MIN(strlen(number), (size_t)(out_end - out));
            memcpy(out, number, count);
            out += count;
            input += 2;
            continue;
        }
        *out++ = *input++;
    }
    *out = '\0';
    return buffers[(cursor - 1) & 3];
}

/* A map's object data holds its texts as TRIGSTR_n into war3map.wts; they used to reach the button raw (Footman
 * Frenzy's tavern showed "TRIGSTR_2691"). The level's entry is picked first, so a comma in the resolved text is not
 * read as a level separator. */
cstring_t G_CleanTooltipString(cstring_t text, uint32_t level) {
    return G_RemoveQuotes(G_FormatTooltipLevel(
        G_ProcessTooltipString(G_LevelString(G_StringForLevel(text, level))), level));
}

/* How many per-level entries a profile list holds; a text without a separator holds one. */
uint32_t G_StringLevelCount(cstring_t text) {
    uint32_t count = 0;
    if (!text) return 0;
    PARSE_LIST(text, perlevel, parse_segment) (void)perlevel, count++;
    return count;
}

/* The text a script's BlzGetAbility*Tooltip(abilCode, level) reads in 1.29.2: the level's entry with its
 * <code,field> tags filled in, a Researchtip's %d kept, no quotes (tools/parity/probes/blz-ability-levels.j). */
cstring_t G_ScriptTooltipString(cstring_t text, uint32_t level) {
    return G_RemoveQuotes(G_ProcessTooltipString(G_LevelString(G_StringForLevel(text, level))));
}

static cstring_t G_RallyArtForPlayerRace(playerRace_t race) {
    switch (race) {
        case kPlayerRaceOrc: return "ReplaceableTextures\\CommandButtons\\BTNOrcRallyPoint.blp";
        case kPlayerRaceNightElf: return "ReplaceableTextures\\CommandButtons\\BTNRallyPointNightElf.blp";
        case kPlayerRaceUndead: return "ReplaceableTextures\\CommandButtons\\BTNRallyPointUndead.blp";
        default: return "ReplaceableTextures\\CommandButtons\\BTNRallyPoint.blp";
    }
}

cstring_t G_UIArtPath(cstring_t art) {
    if (!art || !*art) return art;
    art = G_LevelString(art);
    if (!art || !*art) return art;
    /* CommonAbilityFunc authors Rally art as one comma-separated path for
     * all races. A few secondary HUD surfaces consume Art without building
     * a command button, so normalize that authored list here as well. */
    if (strchr(art, ',') && strstr(art, "BTNRallyPoint")) {
        playerRace_t const race = ui_current_client ? ui_current_client->ps.race : kPlayerRaceNone;
        art = G_RallyArtForPlayerRace(race);
    }
    return Theme_String(art, art);
}

/* Queue, cargo, multiselect, shortcut and revival icons used to fall back straight to FindConfigValue(code, "Art"),
 * which misses custom war3map.w3u units and ignores map uico overrides on stock units (#2770). */
cstring_t G_UnitArtPath(edict_t const *unit, uint32_t class_id) {
    UnitProfile_t const *profile = unit && unit->data.UnitProfile ? unit->data.UnitProfile : NULL;
    cstring_t art = profile && profile->art && *profile->art ? profile->art : NULL;
    if (!art) {
        profile = G_UnitProfile(class_id);
        if (profile && profile->id == class_id && profile->art && *profile->art) art = profile->art;
    }
    if (!art) art = FindConfigValue(GetClassName(class_id), STR_ART);
    return G_UIArtPath(art);
}

cstring_t G_CommandButtonValue(cstring_t normal, cstring_t alternate, bool toggle_on) {
    /* Un* fields are optional in retail ability data. Keep the normal authored
     * value while showing the active glow when no alternate value is supplied. */
    return toggle_on && alternate && *alternate ? alternate : normal;
}

bool G_CommandButtonToggleOn(edict_t *ent, abilityitem_t const *item, bool research, int toggle_state) {
    abilityCall_t call;
    if (research || !ent || !item || !item->ability) return false;
    if (toggle_state >= 0) return toggle_state != 0;
    call = MAKE(abilityCall_t, .item = item);
    return S_AbilityMessage(ent, A_TOGGLE_ON, &call);
}

static bool G_BuildCommandButtonState(edict_t *ent, cstring_t code, bool research, uint32_t level, int toggle_state, gameCommandButton_t *button) {
    char command_code[256];
    char art_level[256];
    char base_name[5] = { 0 };
    cstring_t base_code;
    cstring_t art_code;
    cstring_t art;
    cstring_t art_path;
    cstring_t buttonpos;
    cstring_t tip;
    cstring_t ubertip;
    cstring_t hotkey;
    ability_t const *ability;
    UnitProfile_t const *unit = NULL;
    abilityitem_t item;
    uint32_t ability_code = 0;
    uint32_t text_level = level;
    bool toggle_on = false;
    bool upgrade_research = false;
    uint32_t x = UINT_MAX;
    uint32_t y = UINT_MAX;

    if (!ent || !code || !*code || !button) {
        return false;
    }

    /* parse_segment() returns a shared static buffer. Command-card callers
     * commonly pass that buffer here, while tooltip level selection also uses
     * parse_segment(). Own the command string before any nested parsing so
     * ResearchTip/ResearchUbertip processing cannot overwrite the rawcode. */
    UI_CopyString(command_code, sizeof(command_code), code);
    code = command_code;

    memset(button, 0, sizeof(*button));
    ability = FindAbilityForCommand(code);
    if (strlen(code) == 4) {
        ability_code = G_AbilityCodeName(code);
        memcpy(base_name, &ability_code, sizeof(ability_code));
        base_code = base_name;
        upgrade_research = research && G_UpgradeData(ability_code)->id == ability_code;
    } else {
        base_code = code;
    }
    art_code = G_CommandArtCode(ent, code); /* a custom item's unset Art comes from its base item (FindConfigValue) */
    /* A unit's button (build, train, sell) shows its profile: the stock unit text with the map's edits (uico, utip,
     * utub, uhot, ubpx, ubpy). A custom unit has no section of its own in the stock text, so reading Art from there
     * dropped every custom tower and trainee from the card, and a map's new icon for a stock unit never showed. */
    if (!ability && !research && strlen(code) == 4 && G_UnitProfile(ability_code)->id == ability_code)
        unit = G_UnitProfile(ability_code);
    uint32_t const raw_code = strlen(code) == 4 ? FS_SLKKey(code) : 0;
    item = MAKE(abilityitem_t, .code = raw_code ? raw_code : ability_code, .ability = ability);
    toggle_on = G_CommandButtonToggleOn(ent, &item, research, toggle_state);
#if BZ_COMPAT_WORKAROUNDS
    /* RoC's Human repair command is Ahrp, with Arep as its AbilityData code
     * alias. Its presentation is authored under Arep in CommonAbilityFunc.txt,
     * while the requested command remains Ahrp. An authored Ahrp presentation
     * takes precedence when present. */
    if ((!FindConfigValue(art_code, G_ResearchField(STR_ART, research && !upgrade_research)) ||
         !*FindConfigValue(art_code, G_ResearchField(STR_ART, research && !upgrade_research))) &&
        !strcmp(code, "Ahrp") && !strcmp(base_code, "Arep")) {
        art_code = base_code;
    }
#endif
    /* Include abilities present in AbilityData even when their base is unregistered in abilitylist[]
     * so JASS research tooltip overrides still reach custom hero skills (#2774). */
    uint32_t const presentation_code = !unit && !upgrade_research && raw_code &&
        (ability || G_AbilityData(raw_code)->id == raw_code) ? raw_code : 0;
    cstring_t const art_override = presentation_code && !research ? G_AbilityTextOverride(presentation_code, 0, ABILITY_ICON) : NULL;
    cstring_t const active_art = presentation_code && toggle_on ? G_AbilityTextOverride(presentation_code, 0, ABILITY_ACTIVE_ICON) : NULL;
    art = G_CommandButtonValue(
        art_override ? art_override : FindConfigValue(art_code, G_ResearchField(STR_ART, research && !upgrade_research)),
        active_art ? active_art : toggle_on ? FindConfigValue(art_code, STR_UNART) : NULL, toggle_on);
    /* CommonAbilityFunc authors Rally art as a comma-separated race list. Resolve
     * it to one icon for every command-card path before handing it to the client. */
    if (!strcmp(code, STR_CmdRally)) art = G_RallyCommandArt(ent);
    buttonpos = G_CommandButtonValue(
        FindConfigValue(art_code, G_ResearchField(STR_BUTTONPOS, research && !upgrade_research)),
        toggle_on ? FindConfigValue(art_code, STR_UNBUTTONPOS) : NULL, toggle_on);
    /* Keep the retail Healing Wave position if a compatibility data set omits
     * its command presentation row. */
    if ((!buttonpos || !*buttonpos) && !research && !strcmp(code, "AChv")) {
        buttonpos = "0,2";
    }
    tip = G_CommandButtonValue(
        FindConfigValue(art_code, G_ResearchField(STR_TIP, research && !upgrade_research)),
        toggle_on ? FindConfigValue(art_code, STR_UNTIP) : NULL, toggle_on);
    if ((!tip || !*tip) && strcmp(code, art_code)) {
        tip = FindConfigValue(code, G_ResearchField(STR_TIP, research && !upgrade_research));
    }
    /* Some stock abilities, including Destroyer Form (Aave), author a Name
     * but omit Tip and Ubertip. Keep their command buttons discoverable by
     * using that authored display name as the tooltip heading. */
    if (!tip || !*tip) tip = FindConfigValue(code, "Name");
    /* Feedback is a passive Spell Breaker ability and some data sets omit
     * its command-card presentation row. Keep the indicator visible with the
     * stock passive icon when no authored art is available. */
    if ((!art || !*art) && !research && !strcmp(code, "Afbk")) {
        art = "ReplaceableTextures\\CommandButtons\\BTNFeedback.blp";
        if (!tip || !*tip) tip = "Feedback";
    }
    if ((!art || !*art) && !research &&
        (!strcmp(code, "ACct") || !strcmp(code, "AOcr"))) {
        art = "ReplaceableTextures\\CommandButtons\\BTNCriticalStrike.blp";
        if (!tip || !*tip) tip = "Critical Strike";
    }
    if ((!art || !*art) && !research && !strcmp(code, "Aliq")) {
        art = "ReplaceableTextures\\CommandButtons\\BTNLiquidFire.blp";
        if (!tip || !*tip) tip = "Liquid Fire";
    }
    if ((!art || !*art) && !research && !strcmp(code, "AChv")) {
        art = "ReplaceableTextures\\CommandButtons\\BTNHealingWave.blp";
    }
    ubertip = G_CommandButtonValue(
        FindConfigValue(art_code, G_ResearchField(STR_UBERTIP, research && !upgrade_research)),
        toggle_on ? FindConfigValue(art_code, STR_UNUBERTIP) : NULL, toggle_on);
    if ((!ubertip || !*ubertip) && strcmp(code, art_code)) {
        ubertip = FindConfigValue(code, G_ResearchField(STR_UBERTIP, research && !upgrade_research));
    }
    if ((!tip || !*tip) && !research && !strcmp(code, "AChv")) tip = "Healing Wave";
    hotkey = G_CommandButtonValue(
        FindConfigValue(art_code, G_ResearchField(STR_HOTKEY, research && !upgrade_research)),
        toggle_on ? FindConfigValue(art_code, STR_UNHOTKEY) : NULL, toggle_on);
    if (unit) {
        /* The player's CustomKeys.txt between the data and the map's edits, a coordinate at a time (g_custom_keys.c) */
        cstring_t const ck_x = G_CustomKeyUnitText(ability_code, STR_BUTTONPOS, MAKEFOURCC('u','b','p','x'));
        cstring_t const ck_y = G_CustomKeyUnitText(ability_code, STR_BUTTONPOS, MAKEFOURCC('u','b','p','y'));
        cstring_t const ck_tip = G_CustomKeyUnitText(ability_code, STR_TIP, MAKEFOURCC('u','t','i','p'));
        cstring_t const ck_hotkey = G_CustomKeyUnitText(ability_code, STR_HOTKEY, MAKEFOURCC('u','h','o','t'));
        art = unit->art && *unit->art ? unit->art : art;
        tip = ck_tip ? ck_tip : unit->tip && *unit->tip ? unit->tip : tip;
        ubertip = unit->uberTip && *unit->uberTip ? unit->uberTip : ubertip;
        /* An explicit empty uhot="" override clears the stock hotkey in 1.29.2 (#2761); only fall back when unset (NULL). */
        hotkey = ck_hotkey ? ck_hotkey : unit->hotkey ? unit->hotkey : hotkey;
        buttonpos = NULL, x = unit->buttonPos[0], y = unit->buttonPos[1];
        if (ck_x) sscanf(ck_x, "%u", &x);
        if (ck_y) sscanf(ck_y, "%*u,%u", &y);
    }
    UI_CopyString(art_level, sizeof(art_level), research ? G_StringForLevel(art, level) : art);
    art_path = G_UIArtPath(art_level);

    if (buttonpos && *buttonpos) {
        sscanf(buttonpos, "%u,%u", &x, &y);
    }
    if (presentation_code && !research) {
        int32_t const rx = G_AbilityPositionOverride(presentation_code, toggle_on ? ABILITY_ACTIVE_POS_X : ABILITY_POS_X);
        int32_t const ry = G_AbilityPositionOverride(presentation_code, toggle_on ? ABILITY_ACTIVE_POS_Y : ABILITY_POS_Y);
        /* A single-axis JASS override on an ability omitting Buttonpos defaults the other axis to 0 rather than 255. */
        if (rx >= 0) { x = (uint32_t)rx; if (y == UINT_MAX) y = 0; }
        if (ry >= 0) { y = (uint32_t)ry; if (x == UINT_MAX) x = 0; }
    }

    UI_CopyString(button->art, sizeof(button->art), art_path);
    /* Tip and Ubertip are per-level lists. Live commands are built with level
     * 0, which would print the whole list, so hero skills show their learned
     * rank, or the first entry until one is learned. */
    /* Use the concrete rawcode so custom w3a mana costs and hero ranks do not fall back to the base ability (#2787). */
    uint32_t const query_code = raw_code ? raw_code : ability_code;
    if (!research && !text_level && query_code && G_UnitIsHero(ent)) {
        text_level = MAX(1u, G_UnitAbilityLevel(ent, query_code));
    }
    cstring_t tip_override = NULL, ubertip_override = NULL;
    if (presentation_code) {
        int32_t const rank = (int32_t)(level ? level : MAX(1u, G_UnitAbilityLevel(ent, presentation_code)));
        abilityTextField_t const short_field = research ? ABILITY_RESEARCH_TIP : toggle_on ? ABILITY_ACTIVE_TIP : ABILITY_TIP;
        abilityTextField_t const long_field = research ? ABILITY_RESEARCH_EXTENDED_TIP :
            toggle_on ? ABILITY_ACTIVE_EXTENDED_TIP : ABILITY_EXTENDED_TIP;
        tip_override = G_AbilityTextOverride(presentation_code, rank, short_field);
        ubertip_override = G_AbilityTextOverride(presentation_code, rank, long_field);
    }
    UI_CopyString(button->tooltip, sizeof(button->tooltip),
                  tip_override ? tip_override : G_CleanTooltipString(tip, text_level));
    UI_CopyString(button->ubertip, sizeof(button->ubertip),
                  ubertip_override ? ubertip_override : G_CleanTooltipString(ubertip, text_level));
    UI_CopyString(button->command, sizeof(button->command), code);
    if (!research && ability && (ability->flags & AB_AUTOCAST)) {
        strlcpy(button->alternate, "autocast ", sizeof(button->alternate));
        strlcat(button->alternate, code, sizeof(button->alternate));
        gameClient_t *client = ui_current_client ? ui_current_client : G_GetPlayerClientByNumber(ent->s.player);
        uint32_t const autocast_code = FS_SLKKey(code);
        bool active = G_UnitAutocastIsOn(ent, autocast_code);

        if (client && G_GetMainSelectedUnit(client) == ent) {
            active = G_SelectedSubgroupAutocastAllOn(client, ent, autocast_code);
        }
        button->alternate_active = active ? 1 : 0;
        /* Auto-cast profiles use their alternate text for the right-click hint below the ordinary description. */
        cstring_t const field = active ? STR_UNUBERTIP : STR_UNTIP;
        cstring_t hint = FindConfigValue(art_code, field);
        if ((!hint || !*hint) && strcmp(art_code, base_code)) hint = FindConfigValue(base_code, field);
        UI_AppendAutocastHint(button, G_CleanTooltipString(hint, text_level));
    }
    button->hotkey = G_ResolveCommandHotkey(hotkey, text_level, G_CommandIsCancel(code));
    button->x = x == UINT_MAX ? 255 : (uint8_t)MIN(x, 3);
    button->y = y == UINT_MAX ? 255 : (uint8_t)MIN(y, 2);
    button->research = research ? 1 : 0;
    button->level = level;
    /* Fix (#3313): a taken form counted as a switch that is on, so a bear's or crow's way back never turned blue. Fix
     * (#3323): so did an arrow whose autocast is on, though its click is a shot; 1.29.2's Destroyer without mana has its
     * orb blue (input-destroyer-rise.j). */
    button->toggled = !research && toggle_on && !S_SpellIsUnitForm(query_code) &&
        !(ability && (ability->flags & AB_AUTOCAST));
    button->queueable = !research && ability && (ability->flags & AB_QUEUEABLE);
    G_LightCommandButton(ent, query_code, ability, button);
    if (query_code) {
        button->manacost = S_SpellUnitCost(ent, query_code, text_level);
        /* Low mana affects the icon. The input still reaches the spell's refusal path. */
        button->mana_dimmed = !research && !button->toggled && button->manacost > 0 && ent->mana.value < button->manacost;
        /* The charges a spell has left, written as a shop writes its stock; none left dims the button like a sold-out ware. */
        uint32_t most = 0;
        uint32_t const charges = research ? 0 : S_AbilityCharges(ent, query_code, &most);
        if (most) button->number = charges, button->stock_count = 1;
    }
    if (!button->art[0]) {
        /* Measured in 1.29.2: a hero skill learn button without Researchart does not fall back to Art,
         * yet remains visible and learnable with the green missing-icon square (#2774). */
        if (research && !upgrade_research && raw_code && G_AbilityData(raw_code)->id == raw_code)
            return true;
        fprintf(stderr,
                "G_BuildCommandButton: skipping missing art unit=%.4s code=%s art_code=%s raw_art=%s\n",
                (char *)&ent->class_id,
                base_code,
                art_code ? art_code : "",
                art ? art : "");
        return false;
    }
    return true;
}

bool G_BuildCommandButton(edict_t *ent, cstring_t code, bool research, uint32_t level, gameCommandButton_t *button) {
    return G_BuildCommandButtonState(ent, code, research, level, -1, button);
}

void G_AddCommandButton(edict_t *ent, gameCommandButton_t *buttons, uint8_t max_buttons, uint8_t *count, cstring_t code, bool research, uint32_t level) {
    if (!buttons || !count || *count >= max_buttons) {
        return;
    }
    /* A button that names no cell keeps 255: G_ResolveCommandButtonCollisions places it after the authored ones. */
    if (G_BuildCommandButton(ent, code, research, level, &buttons[*count])) (*count)++;
}

/* The card cell a button's Buttonpos names, as a bit of a COMMAND_CARD_CELLS mask; 0 when it is off the card (unset). */
uint32_t G_CommandButtonCellBit(gameCommandButton_t const *button) {
    return button->x < COMMAND_CARD_COLUMNS && button->y < COMMAND_CARD_ROWS ?
        1u << (button->y * COMMAND_CARD_COLUMNS + button->x) : 0;
}

/* Buttons that share a cell laid out as 1.29.2 does (CommandCard_Place, command_card.h). Stock producers reuse a
 * Buttonpos across trained units, a map's towers keep their base tower's (Wintermaul's Fire Minion), Legion TD's Race
 * Picker puts ten races at 0,0, the Storm and Earth elementals reuse one across abilities, and CustomKeys.txt can move
 * any button onto another's cell; data with no Buttonpos (the test fixtures' commands) names none. taken marks cells
 * already used (the build menu's Cancel). Returns the buttons left, packed at the front in card order. */
uint8_t G_ResolveCommandButtonCollisions(gameCommandButton_t *buttons, uint8_t count, uint32_t taken) {
    int8_t from[UINT8_MAX + 1], cells[UINT8_MAX + 1];
    uint8_t kept = 0;
    FOR_LOOP(i, count)
        from[i] = G_CommandButtonCellBit(&buttons[i]) ? (int8_t)(buttons[i].y * COMMAND_CARD_COLUMNS + buttons[i].x) : -1;
    CommandCard_Place(from, cells, count, taken);
    FOR_LOOP(i, count) {
        int32_t const cell = cells[i];
        if (cell < 0) continue;
        buttons[kept] = buttons[i], buttons[kept].x = (uint8_t)(cell % COMMAND_CARD_COLUMNS);
        buttons[kept++].y = (uint8_t)(cell / COMMAND_CARD_COLUMNS);
    }
    return kept;
}

static bool G_IsImplementedAbility(cstring_t code) {
    ability_t const *ability = FindAbilityForCommand(code);
    return S_AbilityHasCommand(ability);
}

static bool G_AncientAbilityVisible(edict_t const *unit, ability_t const *ability) {
    return S_AncientAbilityAvailable(unit, ability);
}

/* Retail 1.29.2 (#2786): CmdBuild stays visible whenever ubui has a valid target and build was not removed via
 * UnitRemoveAbility, even when SetPlayerTechMaxAllowed caps every target to 0 (the submenu then opens empty). */
bool G_UnitHasBuildMenu(edict_t const *unit) {
    gameClient_t *client = unit ? G_GetPlayerClientByNumber(unit->s.player) : NULL;
    return client && client->ps.number == unit->s.player &&
           !G_ActorSkillRemoved(unit, BZ_NEUTRAL_BUILD) && S_UnitHasAuthoredBuilds(unit);
}

static bool G_HasCommandRawcode(gameCommandButton_t const *buttons, uint8_t count, uint32_t code) {
    FOR_LOOP(i, count) {
        uint32_t button_code = 0;
        if (strlen(buttons[i].command) < 4) continue;
        memcpy(&button_code, buttons[i].command, sizeof(button_code));
        if (button_code == code) return true;
    }
    return false;
}

/* The "Requires:" list under a button's name, in place of its cost line, with Enhanced Tooltips on and off: 1.29.2
 * lists a Knight's three buildings and a Priest's Dispel Magic's training so, with no gold or mana line (issue #779).
 * `lines` holds "|n - <name>" for each requirement; the heading opens the yellow they share. */
void G_ListRequirements(gameCommandButton_t *button, cstring_t lines) {
    char text[sizeof(button->ubertip)];

    UI_EnsureFDF("UI\\FrameDef\\GlobalStrings.fdf");
    snprintf(text, sizeof(text), "%s%s|r", UI_GetString("REQUIRESTOOLTIP"), lines);
    button->unmet = 1;
    UI_AppendTooltipRequirement(button, text, true);
}

void G_AddResearchRequirementTooltip(gameCommandButton_t *button, uint32_t research,
                                     int32_t required_level) {
    char code[5] = {0};
    char line[256];
    cstring_t name;

    if (!button || !research) return;
    memcpy(code, &research, 4);
    name = FindConfigValue(code, "Name");
    if (!name || !*name) name = FindConfigValue(code, STR_TIP);
    if (!name || !*name) name = code;
    name = G_CleanTooltipString(G_StringForLevel(name, (uint32_t)MAX(1, required_level)), 0);
    snprintf(line, sizeof(line), "|n - %s", name);
    G_ListRequirements(button, line);
}

static void G_AddPillageIndicator(edict_t *ent, gameCommandButton_t *buttons,
                                  uint8_t max_buttons, uint8_t *count) {
    static uint32_t const ability = MAKEFOURCC('A', 's', 'a', 'l');
    static uint32_t const research = MAKEFOURCC('R', 'o', 'p', 'g');
    gameClient_t *owner;
    uint8_t index;

    /* Check exact unit skill ownership rather than G_UnitAbilityLevel so hero
     * ranks aliasing Asal are emitted once by the hero-ranks loop. */
    if (!ent || !buttons || !count || *count >= max_buttons ||
        !G_ActorHasSkill(ent, "Asal") || G_HasCommandRawcode(buttons, *count, ability)) return;
    owner = G_GetPlayerClientByNumber(ent->s.player);
    if (!owner || G_GetPlayerTechResearchedLevel(owner, research) <= 0) return;

    index = *count;
    G_AddCommandButton(ent, buttons, max_buttons, count, "Asal", false, 0);
    if (*count > index) { buttons[index].disabled = 1; buttons[index].indicator = 1; }
}

static void G_AddDiseaseCloudIndicator(edict_t *ent, gameCommandButton_t *buttons,
                                       uint8_t max_buttons, uint8_t *count) {
    static uint32_t const research = MAKEFOURCC('R', 'u', 'p', 'c');
    static uint32_t const disease_cloud = MAKEFOURCC('A', 'a', 'p', 'l');
    static uint32_t const abomination_disease_cloud = MAKEFOURCC('A', 'a', 'p', '1');
    static uint32_t const meat_wagon_disease_cloud = MAKEFOURCC('A', 'p', 't', 's');
    gameClient_t *owner;
    uint32_t ability;
    char code[5] = {0};
    uint8_t index;

    if (!ent || !buttons || !count || *count >= max_buttons) return;
    ability = G_ActorHasSkill(ent, "Apts") ? meat_wagon_disease_cloud :
              G_ActorHasSkill(ent, "Aap1") ? abomination_disease_cloud :
              G_ActorHasSkill(ent, "Aapl") ? disease_cloud : 0;
    if (!ability ||
        G_HasCommandRawcode(buttons, *count, ability) ||
        G_HasCommandRawcode(buttons, *count, disease_cloud) ||
        G_HasCommandRawcode(buttons, *count, abomination_disease_cloud)) return;
    owner = G_GetPlayerClientByNumber(ent->s.player);
    if (!owner || owner->ps.number != ent->s.player ||
        G_GetPlayerTechMaxAllowed(owner, research) == 0) return;

    memcpy(code, &ability, 4);
    index = *count;
    G_AddCommandButton(ent, buttons, max_buttons, count, code, false, 0);
    if (*count > index) {
        buttons[index].disabled = 1;
        buttons[index].indicator = 1;
        buttons[index].indicator_dimmed = G_GetPlayerTechResearchedLevel(owner, research) <= 0;
        if (buttons[index].indicator_dimmed)
            G_AddResearchRequirementTooltip(&buttons[index], research, 1);
    }
}

static void G_AddExhumeCorpsesIndicator(edict_t *ent, gameCommandButton_t *buttons,
                                       uint8_t max_buttons, uint8_t *count) {
    static uint32_t const ability = MAKEFOURCC('A', 'e', 'x', 'h');
    char code[5] = {0};
    uint8_t index;

    if (!ent || !buttons || !count || *count >= max_buttons ||
        !G_ActorHasSkill(ent, "Aexh") ||
        !G_UnitAbilityResearchVisible(ent, ability) ||
        G_HasCommandRawcode(buttons, *count, ability)) return;
    memcpy(code, &ability, 4);
    index = *count;
    G_AddCommandButton(ent, buttons, max_buttons, count, code, false, 0);
    if (*count > index) {
        buttons[index].disabled = 1;
        buttons[index].indicator = 1;
        buttons[index].indicator_dimmed = !G_UnitAbilityResearchAvailable(ent, ability);
        if (buttons[index].indicator_dimmed)
            G_AddResearchRequirementTooltip(&buttons[index], MAKEFOURCC('R','u','e','x'), 1);
    }
}

static void G_AddFreezingBreathIndicator(edict_t *ent, gameCommandButton_t *buttons,
                                         uint8_t max_buttons, uint8_t *count) {
    static uint32_t const ability = MAKEFOURCC('A', 'f', 'r', 'z');
    static uint32_t const research = MAKEFOURCC('R', 'u', 'f', 'b');
    gameClient_t *owner;
    uint8_t index;

    if (!ent || !buttons || !count || *count >= max_buttons ||
        !G_ActorHasSkill(ent, "Afrz") || G_HasCommandRawcode(buttons, *count, ability)) return;
    if (!gi.CvarString || !atoi(gi.CvarString("fs_expansion", "0"))) return;
    owner = G_GetPlayerClientByNumber(ent->s.player);
    if (!owner || owner->ps.number != ent->s.player ||
        G_GetPlayerTechMaxAllowed(owner, research) == 0) return;

    index = *count;
    G_AddCommandButton(ent, buttons, max_buttons, count, "Afrz", false, 0);
    if (*count > index) {
        buttons[index].disabled = G_GetPlayerTechResearchedLevel(owner, research) <= 0;
        buttons[index].indicator = 1;
        buttons[index].indicator_dimmed = buttons[index].disabled;
        if (buttons[index].indicator_dimmed)
            G_AddResearchRequirementTooltip(&buttons[index], research, 1);
    }
}

static void G_AddBurningOilIndicator(edict_t *ent, gameCommandButton_t *buttons,
                                    uint8_t max_buttons, uint8_t *count) {
    static uint32_t const ability = MAKEFOURCC('A','b','o','f');
    static uint32_t const research = MAKEFOURCC('R','o','b','f');
    uint8_t index;

    if (!ent || ent->class_id != MAKEFOURCC('o','c','a','t') || !buttons || !count ||
        *count >= max_buttons || !G_ActorHasSkill(ent, "Abof") ||
        !G_UnitAbilityResearchVisible(ent, ability) || G_HasCommandRawcode(buttons, *count, ability)) return;
    index = *count;
    G_AddCommandButton(ent, buttons, max_buttons, count, "Abof", false, 0);
    if (*count <= index) return;
    buttons[index].disabled = !G_UnitAbilityResearchAvailable(ent, ability);
    buttons[index].indicator = 1;
    buttons[index].indicator_dimmed = buttons[index].disabled;
    if (buttons[index].indicator_dimmed)
        G_AddResearchRequirementTooltip(&buttons[index], research, 1);
}

/* Adtg aliases Atru but has no authored button art in all datasets; show the
 * Atru True Sight icon for Owl Scouts and other general detectors. */
static uint32_t G_PassiveIndicatorButtonCode(uint32_t rawcode) {
    return rawcode == MAKEFOURCC('A','d','t','g') ? MAKEFOURCC('A','t','r','u') : rawcode;
}

static bool G_UnitOwnsExactPassive(edict_t const *ent, uint32_t code) {
    char id[5] = { 0 };
    if (!ent || !code) return false;
    if (S_EngineeringOwnedBase(ent, code)) return true;
    if (ent->class_id == MAKEFOURCC('N','r','o','b') && code == MAKEFOURCC('A','N','d','e'))
        return !G_ActorSkillRemoved(ent, code);
    memcpy(id, &code, 4);
    return G_ActorHasSkill(ent, id);
}

/* Passive families that render as non-interactive indicators when owned in a
 * unit's abilList or UnitAddAbility overrides. Matches both stock aliases and
 * custom w3a passives sharing those base codes, excluding item passives. */
static bool G_IsPassiveEffectAbility(uint32_t rawcode) {
    static uint32_t const families[] = {
        MAKEFOURCC('A','f','b','k'), MAKEFOURCC('A','f','b','t'),
        MAKEFOURCC('A','O','c','r'), MAKEFOURCC('A','C','c','t'),
        MAKEFOURCC('A','w','a','r'), MAKEFOURCC('A','C','p','v'),
        MAKEFOURCC('A','l','i','q'), MAKEFOURCC('A','s','p','o'),
        MAKEFOURCC('A','s','t','h'), MAKEFOURCC('A','g','y','b'),
        MAKEFOURCC('A','f','l','k'), MAKEFOURCC('A','f','s','h'), MAKEFOURCC('A','d','t','s'),
        MAKEFOURCC('A','U','t','s'), MAKEFOURCC('A','N','t','h'), MAKEFOURCC('A','N','t','2'),
        MAKEFOURCC('A','s','s','k'), MAKEFOURCC('A','n','s','k'),
        MAKEFOURCC('A','r','s','k'), MAKEFOURCC('A','C','r','k'), MAKEFOURCC('A','C','s','k'),
        MAKEFOURCC('A','g','y','v'),
        MAKEFOURCC('A','t','r','u'), MAKEFOURCC('A','d','t','g'), MAKEFOURCC('A','N','t','r'),
        MAKEFOURCC('A','m','i','m'), MAKEFOURCC('A','C','m','i'), MAKEFOURCC('A','C','m','2'), MAKEFOURCC('A','C','m','3'),
        MAKEFOURCC('A','N','d','e'), MAKEFOURCC('A','N','d','1'), MAKEFOURCC('A','N','d','2'), MAKEFOURCC('A','N','d','3'),
        /* The bases of ACbh, ACce and ACes and of every stock creep aura: 1.29.2 shows each on a unit that lists it
         * (input-revive-card.j's a11 and a12, #3239). The HUD knew none of them and left the icon off. */
        MAKEFOURCC('A','H','b','h'), MAKEFOURCC('A','N','c','a'), MAKEFOURCC('A','E','e','v'),
        MAKEFOURCC('A','H','a','d'), MAKEFOURCC('A','H','a','b'), MAKEFOURCC('A','E','a','h'),
        MAKEFOURCC('A','E','a','r'), MAKEFOURCC('A','U','a','u'), MAKEFOURCC('A','U','a','v'),
        MAKEFOURCC('A','O','a','e'), MAKEFOURCC('A','O','a','c'), MAKEFOURCC('A','a','k','b'),
    };
    AbilityData_t const *data = G_AbilityData(rawcode);
    uint32_t const base = data && data->code ? data->code : rawcode;

    if (!rawcode || (data && data->item)) return false;
    if (rawcode == MAKEFOURCC('A','e','g','r') ||
        (rawcode != MAKEFOURCC('A','I','d','d') && base == MAKEFOURCC('A','I','d','d'))) return true;
    FOR_LOOP(i, sizeof(families) / sizeof(families[0]))
        if (rawcode == families[i] || base == families[i]) return true;
    return false;
}

static void G_AddPassiveEffectIndicator(edict_t *ent, gameCommandButton_t *buttons,
                                        uint8_t max_buttons, uint8_t *count,
                                        uint32_t owned_ability, uint32_t button_ability) {
    char owned_code[5] = { 0 }, code[5] = { 0 };
    uint32_t research_id = 0;
    int32_t required_level = 0;
    uint8_t index;

    if (!ent || !buttons || !count || *count >= max_buttons ||
        !G_UnitOwnsExactPassive(ent, owned_ability) || !G_UnitAbilityShown(ent, owned_ability) ||
        G_HasCommandRawcode(buttons, *count, button_ability)) return;
    memcpy(owned_code, &owned_ability, 4);
    if (S_AbilityHasCommand(FindAbilityForCommand(owned_code))) return;
    memcpy(code, &button_ability, 4);
    index = *count;
    G_AddCommandButton(ent, buttons, max_buttons, count, code, false, 0);
    if (*count > index) {
        buttons[index].disabled = 1;
        buttons[index].indicator = 1;
        if (G_UnitAbilityResearchRequirement(ent, owned_ability, &research_id, &required_level)) {
            buttons[index].indicator_dimmed = !G_UnitAbilityResearchAvailable(ent, owned_ability);
            if (buttons[index].indicator_dimmed)
                G_AddResearchRequirementTooltip(&buttons[index], research_id, required_level);
        }
    }
}

/* Fix (#2773): previously this looped over hardcoded sibling tables and probed
 * G_UnitAbilityLevel, which matches hero ranks by canonical ability code—so a
 * hero learning AUts (or a custom w3a alias) matched both ANth and ANt2 and
 * showed three icons. Walk only the unit's own abilList/added rawcodes so each
 * passive emits once under its authored rawcode; learned hero ranks stay owned
 * by the hero-ranks loop. */
static void G_AddPassiveEffectIndicators(edict_t *ent, gameCommandButton_t *buttons,
                                         uint8_t max_buttons, uint8_t *count) {
    UnitAbilities_t const *a = ent ? ent->data.UnitAbilities : NULL;
    if (!ent || !buttons || !count) return;
    if (a && a->abilList) {
        PARSE_LIST(a->abilList, abil, parse_segment) {
            uint32_t rawcode = 0;
            if (strlen(abil) != 4 || !G_ActorHasSkill(ent, abil)) continue;
            memcpy(&rawcode, abil, sizeof(rawcode));
            rawcode = S_EngineeringResolve(ent, rawcode);
            if (G_IsPassiveEffectAbility(rawcode))
                G_AddPassiveEffectIndicator(ent, buttons, max_buttons, count,
                    rawcode, G_PassiveIndicatorButtonCode(rawcode));
        }
    }
    FOR_LOOP(i, ent->unit_state ? ARRAY_COUNT(ent->unit_state->overrides.added) : 0) {
        uint32_t const code = S_EngineeringResolve(ent, ent->unit_state->overrides.added[i]);
        if (G_IsPassiveEffectAbility(code))
            G_AddPassiveEffectIndicator(ent, buttons, max_buttons, count,
                code, G_PassiveIndicatorButtonCode(code));
    }
    if (ent->class_id == MAKEFOURCC('N','r','o','b')) {
        uint32_t const demolish = S_EngineeringResolve(ent, MAKEFOURCC('A','N','d','e'));
        G_AddPassiveEffectIndicator(ent, buttons, max_buttons, count, demolish, demolish);
    }
}

/* Destroyer Form has no way back, but the Destroyer's row still names it: only the Obsidian Statue has its button. Fix
 * (#3313): this hid the button of every form that shares Metamorphosis' procedure, so a player's bear had none and
 * never turned back. 1.29.2 keeps each of them on the card in the form (input-form-buttons.j). */
static bool G_OneWayFormTaken(edict_t const *ent, uint32_t rawcode) {
    uint32_t const source = G_AbilityCode(rawcode) == MAKEFOURCC('A','a','v','e') ? S_SpellDataId(rawcode, 1, 1) : 0;
    return source && ent->class_id != source;
}

static void G_AddAbilityCommandButtons(edict_t *ent, gameCommandButton_t *buttons, uint8_t max_buttons,
                                       uint8_t *count, cstring_t code) {
    ability_t const *ability = FindAbilityForCommand(code);
    uint8_t idx;
    uint32_t rawcode;
    bool researched;
    bool research_visible;

    if (G_IsRepairDiagnosticRawcode(code)) {
        G_RepairAbilityDataTrace(ent, code);
        G_RepairCommandTrace(ent, code, "consider", ability, S_AbilityHasCommand(ability), false);
    }
    /* ARal is the Set Rally Point button G_CollectCommandButtons adds; its own button stood beside that one (#3239). */
    if (!strcmp(code, "ARal")) return;
    /* Retail 1.29.2 emits CmdBuild solely from ubui; explicit A?bu (or w3a copies) in uabi never emit a button (#2786). */
    if (!S_AbilityHasCommand(ability) || ability->proc == CAbilityBuild ||
        !G_AncientAbilityVisible(ent, ability) || strlen(code) != 4 || *count >= max_buttons) {
        if (G_IsRepairDiagnosticRawcode(code))
            G_RepairCommandTrace(ent, code, "filtered-command-or-capability", ability,
                                 S_AbilityHasCommand(ability) && G_AncientAbilityVisible(ent, ability), false);
        return;
    }
    /* Bear form uses its own attack and utility set. Roar is the exception:
     * TFT Mark of the Claw can expose it as a research-disabled command. */
    if (ent->class_id == MAKEFOURCC('e','d','c','m') &&
        ((ability->proc == CAbilityRoar && strcmp(code, "Aroa")) ||
         ability->proc == CAbilityRejuvination)) return;
    memcpy(&rawcode, code, sizeof(rawcode));
    /* Stock Militia carries the Peasant's worker abilities in UnitAbilities. */
    if (ent->class_id == MAKEFOURCC('h','m','i','l') &&
        (rawcode == MAKEFOURCC('A','h','a','r') || rawcode == MAKEFOURCC('A','h','r','p'))) return;
    /* Channel's DataC option bit 1 is "Visible"; maps hide dummy-cast channels. */
    if (ability->proc == CAbilityChannel &&
        !((int)S_SpellData(rawcode, S_SpellLevel(ent, rawcode), 3) & CHANNEL_VISIBLE)) return;
    if (G_OneWayFormTaken(ent, rawcode)) return;
    if (!G_UnitAbilityShown(ent, rawcode)) {
        if (G_IsRepairDiagnosticRawcode(code)) G_RepairCommandTrace(ent, code, "filtered-unavailable", ability, false, false);
        return;
    }
    /* Entangle Gold Mine becomes hidden/permanent per unit while the resulting
     * mine exists. Keep the authored command unavailable for that overlay lifetime. */
    if (ability->proc == CAbilityEntangle && S_EntangleCommandHidden(ent, rawcode)) return;
    researched = G_UnitAbilityResearchAvailable(ent, rawcode);
    research_visible = G_UnitAbilityResearchVisible(ent, rawcode);
    if (!research_visible) {
        if (G_IsRepairDiagnosticRawcode(code)) G_RepairCommandTrace(ent, code, "filtered-research-visibility", ability, false, false);
        return;
    }
    if (!S_CargoButtonShown(ent, ability)) return;
    if (G_HasCommandRawcode(buttons, *count, rawcode)) {
        if (G_IsRepairDiagnosticRawcode(code)) G_RepairCommandTrace(ent, code, "filtered-duplicate", ability, true, false);
        return;
    }
    idx = *count;
    G_AddCommandButton(ent, buttons, max_buttons, count, code, false, 0);
    if (G_IsRepairDiagnosticRawcode(code)) {
        G_RepairCommandTrace(ent, code, "added", ability, true, *count > idx);
    }
    if (*count > idx) {
        if (!researched) {
            uint32_t research_id = 0;
            int32_t required_level = 0;
            buttons[idx].disabled = 1;
            if (G_UnitAbilityResearchRequirement(ent, rawcode, &research_id, &required_level))
                G_AddResearchRequirementTooltip(&buttons[idx], research_id, required_level);
        }
        if (UI_CommandUsesNight(rawcode) && !G_IsNight()) buttons[idx].disabled = 1;
        G_SetCommandCooldown(&(commandCooldownParams_t){ .ent = ent, .code = rawcode, .level = 0, .button = &buttons[idx] });
    }
    if (!(ability->flags & AB_SEPARATE_OFF) || *count >= max_buttons) return;
    if (G_BuildCommandButtonState(ent, code, false, 0, 1, &buttons[*count])) {
        size_t used = strlen(buttons[*count].command);
        snprintf(buttons[*count].command + used, sizeof(buttons[*count].command) - used, ":off");
        if (!researched) buttons[*count].disabled = 1;
        (*count)++;
    }
}

/* A build, train, research or upgrade command the player may not give yet. Unmet requirements are listed under its
 * name (G_ListRequirements); any other reason (the Hero limit, a busy building) follows its description. */
void G_DisableCommandButton(gameCommandButton_t *button, gameClient_t *client, cstring_t reason) {
    char line[256];
    requirementNote_t const list = { line, sizeof(line), true };
    uint32_t type_id;

    button->disabled = 1;
    memcpy(&type_id, button->command, sizeof(type_id));
    if (G_UnmetRequirements(client, type_id, (int32_t)button->level, &list)) {
        G_ListRequirements(button, line);
        return;
    }
    if (!reason || !*reason) return;
    snprintf(line, sizeof(line), "|cffffcc00%s|r", reason);
    UI_AppendTooltipRequirement(button, line, false);
}

/* One dead Hero's button on an Altar's card (its Revivetip, "revive:<entity>") or a Tavern's (its Awakentip,
 * "awaken:<entity>"). The caller has checked that its building may bring this Hero back. */
bool G_BuildHeroReturnButton(edict_t const *hero, heroReturn_t kind, uint8_t slot, gameCommandButton_t *button) {
    bool const awaken = kind == HERO_RETURN_AWAKEN;
    char command[32];
    char fallback[128];
    cstring_t code;
    cstring_t art;
    cstring_t tip;
    cstring_t ubertip;

    if (!hero || !button) return false;
    code = GetClassName(hero->class_id);
    art = G_UnitArtPath(hero, hero->class_id);
    tip = hero->data.UnitProfile ? hero->data.UnitProfile->reviveTip : NULL;
    if (awaken) tip = hero->data.UnitProfile ? hero->data.UnitProfile->awakenTip : NULL;
    /* The player's CustomKeys.txt (Revivetip, Awakentip) unless the map edits it (utpr, uawt). */
    cstring_t const ck_tip = awaken ? G_CustomKeyUnitText(hero->class_id, "Awakentip", MAKEFOURCC('u','a','w','t')) :
                                      G_CustomKeyUnitText(hero->class_id, "Revivetip", MAKEFOURCC('u','t','p','r'));
    if (ck_tip) tip = ck_tip;
    ubertip = hero->data.UnitProfile ? hero->data.UnitProfile->uberTip : NULL;
    if (!art || !*art) {
        fprintf(stderr, "G_BuildHeroReturnButton: %s has no Art, no %s button\n", code, awaken ? "awaken" : "revive");
        return false;
    }

    memset(button, 0, sizeof(*button));
    UI_CopyString(button->art, sizeof(button->art), art);
    if (tip && *tip) {
        UI_CopyString(button->tooltip, sizeof(button->tooltip), G_CleanTooltipString(tip, 0));
    } else {
        snprintf(fallback, sizeof(fallback), "Revive %s",
                 hero->data.UnitProfile && hero->data.UnitProfile->name ? hero->data.UnitProfile->name : code);
        UI_CopyString(button->tooltip, sizeof(button->tooltip), fallback);
    }
    UI_CopyString(button->ubertip, sizeof(button->ubertip), G_CleanTooltipString(ubertip, 0));
    snprintf(command, sizeof(command), "%s:%u", awaken ? "awaken" : "revive", (unsigned)hero->s.number);
    UI_CopyString(button->command, sizeof(button->command), command);
    /* Altar Revive and Tavern Awaken answer the Hero's own uhot/CustomKeys hotkey in 1.29.2 (#2761). */
    cstring_t const ck_hotkey = G_CustomKeyUnitText(hero->class_id, STR_HOTKEY, MAKEFOURCC('u','h','o','t'));
    cstring_t const prof_hotkey = hero->data.UnitProfile ? hero->data.UnitProfile->hotkey : NULL;
    cstring_t const raw_hotkey = ck_hotkey ? ck_hotkey : prof_hotkey ? prof_hotkey : FindConfigValue(code, STR_HOTKEY);
    button->hotkey = G_ResolveCommandHotkey(raw_hotkey, 1, false);
    button->x = slot % COMMAND_CARD_COLUMNS;
    button->y = slot / COMMAND_CARD_COLUMNS; /* a slot past the twelfth names no cell and takes one left over */
    button->number = hero->unit_state->hero.level; /* in the number box, as in 1.29.2 */
    button->active = 255;
    return true;
}

/* The plain commands, which every card places first: movement and attack, Build, Hero Abilities and Cancel. */
static void G_AddPlainCommands(cardButtons_t const *card) {
    edict_t *ent = card->ent;
    gameCommandButton_t *buttons = card->buttons;
    uint8_t const max_buttons = card->max_buttons;
    uint8_t *count = card->count;
    cargo_t const *hold = G_GetCargo(ent);
    UnitWeapons_t const *w = ent->data.UnitWeapons;
    bool const is_burrow = S_CargoIsBurrow(ent), burrow_occupied = is_burrow && hold && hold->count > 0;
    bool const undead_hall = ent->class_id == MAKEFOURCC('u','n','p','1') || ent->class_id == MAKEFOURCC('u','n','p','2');
    bool const armed_structure = !undead_hall && G_UnitIsStructure(ent) &&
        ((w->attack1.damageDice && S_UnitAttackSlotEnabled(ent, 0)) ||
         (w->attack2.damageDice && S_UnitAttackSlotEnabled(ent, 1)));

    if (G_CardUnitMoves(ent)) {
        G_AddCommandButton(ent, buttons, max_buttons, count, STR_CmdMove, false, 0);
        G_AddCommandButton(ent, buttons, max_buttons, count, STR_CmdHoldPos, false, 0);
        G_AddCommandButton(ent, buttons, max_buttons, count, STR_CmdPatrol, false, 0);
        G_AddCommandButton(ent, buttons, max_buttons, count, STR_CmdStop, false, 0);
    } else if ((is_burrow && S_CargoAttacksEnabled(ent)) || (armed_structure &&
               (!S_AncientIsRooted(ent) || S_AncientCanShowRootedAttackCommand(ent)))) {
        /* Immobile armed structures (including Guard Towers) still need Stop
         * to cancel their current attack/order. Burrows expose it only while
         * occupied, when their attack slot is enabled. */
        G_AddCommandButton(ent, buttons, max_buttons, count, STR_CmdStop, false, 0);
    }
    if (!undead_hall && !S_UnitPolymorphed(ent) && S_AncientCanShowRootedAttackCommand(ent) &&
        ((w->attack1.damageDice != 0 && S_UnitAttackSlotEnabled(ent, 0)) ||
         (w->attack2.damageDice != 0 && S_UnitAttackSlotEnabled(ent, 1))) && (!is_burrow || burrow_occupied)) {
        G_AddCommandButton(ent, buttons, max_buttons, count, STR_CmdAttack, false, 0);
        if ((S_UnitAttackSlotEnabled(ent, 0) && (ent->unit_state->attack1.weapon == WPN_ARTILLERY || ent->unit_state->attack1.weapon == WPN_ALINE)) ||
            (S_UnitAttackSlotEnabled(ent, 1) && (ent->unit_state->attack2.weapon == WPN_ARTILLERY || ent->unit_state->attack2.weapon == WPN_ALINE)))
            G_AddCommandButton(ent, buttons, max_buttons, count, STR_CmdAttackGround, false, 0);
    }
    /* Some WC3 data paths expose the Burrow hold/battle-stations abilities
     * without listing Astd in UnitAbilities.  Stand Down is nevertheless a
     * state command of an occupied Burrow, so synthesize its stock command
     * button while cargo exists.  G_AddAbilityCommandButtons() deduplicates
     * it if Astd is also present in the authored ability list. */
    if (burrow_occupied) {
        G_AddAbilityCommandButtons(ent, buttons, max_buttons, count, "Astd");
    }
    if (ent->class_id != MAKEFOURCC('h','m','i','l') && G_UnitHasBuildMenu(ent)) {
        G_AddCommandButton(ent, buttons, max_buttons, count, STR_CmdBuild, false, 0);
    }
    if (ent->data.UnitAbilities->heroAbilList) {
        uint8_t const idx = *count;
        G_AddCommandButton(ent, buttons, max_buttons, count, STR_CmdSelectSkill, false, 0);
        if (*count > idx) {
            buttons[idx].number = ent->unit_state->hero.skillpoints;
        }
    }
    /* 1.29.2 shows Cancel while a structure revives, trains or researches (input-hud.j stage 5, #1874); it took the
     * last item back (G_IssueCancelOrder). It used to show only for a revival. */
    if (ent->build && (G_HeroIsReviving(ent->build) || (G_UnitIsStructure(ent) && G_ProductionQueueCount(ent)))) {
        G_AddCommandButton(ent, buttons, max_buttons, count, STR_CmdCancel, false, 0);
    }
}

/* What the unit's ability list, its added abilities and their passive icons show, in the list's order. */
static void G_AddOwnedAbilities(cardButtons_t const *card) {
    edict_t *ent = card->ent;
    gameCommandButton_t *buttons = card->buttons;
    uint8_t const max_buttons = card->max_buttons;
    uint8_t *count = card->count;
    UnitAbilities_t const *a = ent->data.UnitAbilities;

    if (a->abilList) {
        PARSE_LIST(a->abilList, abil, parse_segment) {
            char ability_code[5] = {0};
            if (strlen(abil) != 4) continue;
            memcpy(ability_code, abil, 4);
            if (G_IsRepairDiagnosticRawcode(ability_code)) {
                ability_t const *resolved = FindAbilityForCommand(ability_code);
                G_RepairAbilityDataTrace(ent, ability_code);
                G_RepairCommandTrace(ent, ability_code, "authored-list", resolved,
                                     resolved && S_AbilityHasCommand(resolved), false);
            }
            if (G_ActorHasSkill(ent, ability_code)) {
                uint32_t rawcode = 0;
                memcpy(&rawcode, ability_code, 4);
                rawcode = S_EngineeringResolve(ent, rawcode);
                memcpy(ability_code, &rawcode, 4);
                if (!G_IsImplementedAbility(ability_code)) continue;
                /* Both stock Spirit Walker unit rows contain Acpf. Its
                 * corporeal form instead presents the reciprocal Aetf icon. */
                if (ent->class_id == MAKEFOURCC('o','s','p','w') &&
                    (!strcmp(ability_code, "Acpf") || !strcmp(ability_code, "Aetf")))
                    G_AddAbilityCommandButtons(ent, buttons, max_buttons, count, "Aetf");
                else if (ent->class_id == MAKEFOURCC('o','s','p','m') && !strcmp(ability_code, "Aetf"))
                    G_AddAbilityCommandButtons(ent, buttons, max_buttons, count, "Acpf");
                else
                    G_AddAbilityCommandButtons(ent, buttons, max_buttons, count, ability_code);
            }
        }
    }
    /* The stock Bear Form unit row omits Roar. In TFT it is still a visible
     * disabled command while Mark of the Claw is available but unresearched. */
    if (ent->class_id == MAKEFOURCC('e','d','c','m'))
        G_AddAbilityCommandButtons(ent, buttons, max_buttons, count, "Aroa");
    /* The retail Storm elemental (npn2) has Dispel Magic (Adsm). Some
     * map/object-data combinations omit the creep ability from the resolved
     * UnitAbilities row even though the spawned Storm still uses the stock
     * unit class. Keep its command available from the unit's canonical row;
     * the ability helper handles availability and duplicate buttons. */
    if (ent->class_id == MAKEFOURCC('n','p','n','2'))
        G_AddAbilityCommandButtons(ent, buttons, max_buttons, count, "Adsm");
    G_AddBurningOilIndicator(ent, buttons, max_buttons, count);
    FOR_LOOP(i, (ent->unit_state ? ARRAY_COUNT(ent->unit_state->overrides.added) : 0)) {
        char abil[5] = {0};
        uint32_t const raw = ent->unit_state->overrides.added[i];
        uint32_t code;
        if (!raw) continue;
        memcpy(abil, &raw, 4);
        if (!G_ActorHasSkill(ent, abil)) continue;
        code = S_EngineeringResolve(ent, raw);
        memcpy(abil, &code, 4);
        if (G_IsImplementedAbility(abil))
            G_AddAbilityCommandButtons(ent, buttons, max_buttons, count, abil);
    }
    /* TFT uses AEvi for Illidan's Metamorphosis command and keeps that code
     * on Eevm. Preserve the learned command while the timed BEme morph is
     * active even if the transformed form's ability list lookup misses the
     * aliased rawcode. G_AddAbilityCommandButtons deduplicates it when the
     * authored ability-list path already added it. */
    if (ent->unit_state && unit_findstatus(ent, MAKEFOURCC('B','E','m','e'))) {
        FOR_LOOP(i, MAX_HERO_ABILITIES) {
            heroability_t const *rank = ent->unit_state->ranks + i;
            if (rank->level && G_AbilityCode(rank->code) == MAKEFOURCC('A','E','m','e')) {
                G_AddAbilityCommandButtons(ent, buttons, max_buttons, count, GetClassName(rank->code));
                break;
            }
        }
    }
    /* Crypt Fiend Abur is classified as a passive because it also carries
     * lifecycle state, but TFT presents it as a research-gated command. The
     * transformed unit may omit Abur from its authored list. */
    if ((ent->class_id == MAKEFOURCC('u','c','r','y') ||
         ent->class_id == MAKEFOURCC('u','c','r','m')) &&
        G_UnitAbilityResearchVisible(ent, MAKEFOURCC('A','b','u','r')) &&
        !G_HasCommandRawcode(buttons, *count, MAKEFOURCC('A','b','u','r'))) {
        uint8_t const idx = *count;
        G_AddCommandButton(ent, buttons, max_buttons, count, "Abur", false, 0);
        if (*count > idx && !G_UnitAbilityResearchAvailable(ent, MAKEFOURCC('A','b','u','r'))) {
            uint32_t research_id = 0;
            int32_t required_level = 0;
            buttons[idx].disabled = 1;
            if (G_UnitAbilityResearchRequirement(ent, MAKEFOURCC('A','b','u','r'),
                                                  &research_id, &required_level))
                G_AddResearchRequirementTooltip(&buttons[idx], research_id, required_level);
        }
    }
    G_AddPillageIndicator(ent, buttons, max_buttons, count);
    G_AddDiseaseCloudIndicator(ent, buttons, max_buttons, count);
    G_AddExhumeCorpsesIndicator(ent, buttons, max_buttons, count);
    G_AddFreezingBreathIndicator(ent, buttons, max_buttons, count);
    G_AddPassiveEffectIndicators(ent, buttons, max_buttons, count);
}

static void G_AddLearnedSkills(cardButtons_t const *card) {
    edict_t *ent = card->ent;
    gameCommandButton_t *buttons = card->buttons;
    uint8_t const max_buttons = card->max_buttons;
    uint8_t *count = card->count;
    FOR_LOOP(i, ent->unit_state ? MAX_HERO_ABILITIES : 0) {
        heroability_t const *ha = ent->unit_state->ranks + i;
        uint32_t const code = ha->level > 0 ? S_EngineeringResolve(ent, ha->code) : 0;
        /* Fix (#3238): a level SetUnitAbilityLevel gave an ability of a Spell Book put its button on the card. */
        if (code && G_UnitAbilityShown(ent, code) && !S_SpellBookHoldsRank(ent, ha->code) &&
            G_UnitAbilityResearchVisible(ent, code) &&
            !G_HasCommandRawcode(buttons, *count, code) &&
            !G_HasCommandRawcode(buttons, *count, G_PassiveIndicatorButtonCode(code))) {
            uint8_t const idx = *count;
            G_AddCommandButton(ent, buttons, max_buttons, count, GetClassName(code), false, ha->level);
            if (*count > idx) {
                if (!G_UnitAbilityResearchAvailable(ent, code)) buttons[idx].disabled = 1;
                G_SetCommandCooldown(&(commandCooldownParams_t){ .ent = ent, .code = code, .level = ha->level, .button = &buttons[idx] });
            }
        }
    }
}

/* Everything the unit's card offers, in the order its own type registers it, with no cells resolved: G_BuildCard
 * (card_order.c) sorts the buttons by the game's order and places them. */
uint8_t G_CollectCommandButtons(edict_t *ent, gameCommandButton_t *buttons, uint8_t max_buttons) {
    uint8_t count = 0;
    cardButtons_t const card = { .ent = ent, .buttons = buttons, .max_buttons = max_buttons, .count = &count };

    if (!ent || !ent->class_id || !buttons) {
        return 0;
    }
    memset(buttons, 0, sizeof(*buttons) * max_buttons);

    /* Unsummon owns the building until destruction. Rally metadata remains
     * editable, but actions and cancellation are hidden. */
    if (G_BuildingIsUnsummoning(ent)) {
        if (G_UnitHasRally(ent))
            G_AddCommandButton(ent, buttons, max_buttons, &count, STR_CmdRally, false, 0);
        return count;
    }

    /* Retail 1.29.2 (#2875): upgrading and constructing rally-capable structures expose
     * CmdRally (3,1) alongside CmdCancelBuild (3,2) instead of hiding Rally. */
    if (G_BuildingUpgradeActive(ent) || G_GetConstruction(ent)) {
        if (G_UnitHasRally(ent))
            G_AddCommandButton(ent, buttons, max_buttons, &count, STR_CmdRally, false, 0);
        G_AddCommandButton(ent, buttons, max_buttons, &count, STR_CmdCancelBuild, false, 0);
        return count;
    }
    /* Map-start buildings play their Birth move even though they are already
     * complete and usable. Only suppress the ordinary unit command card for
     * a mobile unit's birth presentation; the construction pointer above owns the
     * actual unfinished-building command state. */
    if (ent->currentmove && ent->currentmove->think == ai_birth && !G_UnitIsStructure(ent)) {
        return 0;
    }
    if (S_AncientIsMorphing(ent) || S_MirrorImageHides(ent)) return 0;

    G_AddPlainCommands(&card);
    G_AddResearchButtons(&card);
    G_AddTrainButtons(&card);
    G_AddReviveButtons(&card);
    G_AddUpgradeButtons(&card);
    G_AddOwnedAbilities(&card);
    G_AddLearnedSkills(&card);
    /* Last, where 1.29.2 has it; a type that lists ARal holds it at that place instead (G_SortCardButtons). */
    if (G_UnitHasRally(ent)) G_AddCommandButton(ent, buttons, max_buttons, &count, STR_CmdRally, false, 0);
    count = G_HideRunningSpells(ent, buttons, count);
    G_DarkenRunningSpells(ent, buttons, count);
    G_DarkenHeldWork(ent, buttons, count);
    if (S_ManaFlareActive(ent)) {
        FOR_LOOP(i, count) {
            /* Keep only the active Mana Flare toggle usable until Bmfl ends. Fix (#3310): the picture of a passive
             * goes dark with the rest, as Spell Immunity's does in 1.29.2; a picture goes by indicator_dimmed. */
            if (strncmp(buttons[i].command, "Amfl", 4) != 0)
                buttons[i].disabled = buttons[i].indicator_dimmed = 1;
        }
    }
    return count;
}

bool G_BuildInventoryItem(edict_t *ent, edict_t *item, uint8_t slot, gameInventoryItem_t *out) {
    item_t *rec = G_ItemState(item);
    char item_name[5] = { 0 };
    cstring_t art;

    if (!ent || !out || !G_HoldsPlace(ent, slot) || !rec ||
        rec->carrier != ent || rec->inventory_slot != slot || rec->in_world) return false;

    memset(out, 0, sizeof(*out));
    memcpy(item_name, &item->class_id, sizeof(item->class_id));
    art = G_ItemTextOverride(item->class_id, ITEM_TEXT_ICON);
    if (!art) art = FindConfigValue(item_name, STR_ART);
    UI_CopyString(out->art, sizeof(out->art), G_UIArtPath(art));
    /* Inventory uses the local profile Name, which also resolves a map's item name override. */
    cstring_t name = G_ItemTextOverride(item->class_id, ITEM_TEXT_NAME);
    if (!name) {
        cstring_t const profile = FindConfigValue(item_name, "Name");
        name = profile && *profile ? G_CleanTooltipString(profile, 0) : G_ObjectName(item->class_id);
    }
    UI_CopyString(out->tooltip, sizeof(out->tooltip), name);
    cstring_t const extended = G_ItemTextOverride(item->class_id, ITEM_TEXT_EXTENDED);
    UI_CopyString(out->ubertip, sizeof(out->ubertip),
                  extended ? extended : G_CleanTooltipString(FindConfigValue(item_name, STR_UBERTIP), 0));
    out->slot = slot;
    out->charges = G_ItemCharges(item);
    {
        cstring_t abilities = G_ItemAbilityList(item);
        if (abilities) {
            PARSE_LIST(abilities, ability_name, parse_segment) {
                uint32_t code;
                abilityCooldownWindow_t window;
                if (strlen(ability_name) != 4) continue;
                memcpy(&code, ability_name, sizeof(code));
                code = G_ItemCooldownCode(item, code);
                if (!code || !S_SpellCooldownWindow(ent, code, &window)) continue;
                out->cooldown_start_time = window.start_time;
                out->cooldown_end_time = window.end_time;
                out->cooldown = S_SpellCooldownFraction(ent, code, 0);
                break;
            }
        }
    }
    if (!out->art[0]) {
        fprintf(stderr, "G_BuildInventoryItem: missing Art item=%.4s slot=%u\n",
                (char *)&item->class_id, (unsigned)slot);
    }
    return true;
}

uint8_t G_GetInventory(edict_t *ent, gameInventoryItem_t *items, uint8_t max_items) {
    uint8_t count = 0;
    uint32_t capacity;

    if (!ent || !items) return 0;
    memset(items, 0, sizeof(*items) * max_items);
    capacity = G_InventoryCapacity(ent);
    FOR_LOOP(slot, capacity) {
        if (count >= max_items) break;
        if (G_BuildInventoryItem(ent, G_InventoryItem(ent, slot), (uint8_t)slot, &items[count])) count++;
    }
    return count;
}

/* Retail 1.29.2 drives the Constructing bar strictly from construction progress/duration for every race
 * (probe-construct.txt: 100% HP or damage does not move the bar; HP regen is off during construction).
 * Non-Human strategies used to report health/max_value, finishing 10% early or resetting to 0 (#2785). */
static float G_ConstructionQueueProgress(edict_t const *build, construction_t const *site,
                                         uint32_t *duration, uint16_t *flags) {
    float const dur = site->duration_ms > 0.0f
        ? site->duration_ms
        : (build->data.UnitBalance ? (float)MAX(0, build->data.UnitBalance->buildTime) * 1000.0f : 0.0f);
    float progress = dur > 0.0f ? MAX(0.0f, MIN(site->progress / dur, 1.0f)) : 1.0f;
    bool paused = G_UnitHasFlag(build, UNIT_FLAG_PAUSED) || S_UnitIsFreezingBreathFrozen(build);
    if (site->type == CONSTRUCTION_HUMAN) {
        bool working = false;
        FOR_LOOP(i, globals.num_edicts)
            if (S_RepairWorkerAdvancingHumanConstruction(&g_edicts[i], build)) { working = true; break; }
        paused = paused || !working;
        *duration = (uint32_t)dur;
    } else {
        float const rate = MAX(1.0f, G_PlayerWorkRate(build->s.player));
        paused = paused || site->paused;
        *duration = dur > 0.0f ? MAX(1u, (uint32_t)(dur / rate)) : 0;
    }
    if (paused) *flags |= UI_BUILDQUEUE_ITEM_PAUSED;
    return progress;
}

uint8_t G_GetBuildQueue(edict_t *ent, gameQueueItem_t *queue, uint8_t max_queue) {
    research_t *study = G_GetResearch(ent);
    uint8_t count = 0;
    uint32_t cursor = G_Time();
    bool food_blocked = false;
    bool const producer_paused = ent && (G_UnitHasFlag(ent, UNIT_FLAG_PAUSED) || S_UnitIsFreezingBreathFrozen(ent));

    if (!ent || !queue || max_queue == 0) return 0;
    memset(queue, 0, sizeof(*queue) * max_queue);

    /* A structure upgrade is not a producer child: the selected building owns
     * its target/timer directly so entity identity survives the morph. Expose
     * that state through the same queue payload used by training/research. */
    if (G_BuildingUpgradeActive(ent)) {
        gameCommandButton_t button;
        uint32_t const duration = (uint32_t)(MAX(0.0f, study->duration) * 1000.0f);
        float const progress = MAX(0.0f, MIN(1.0f, study->duration > 0.0f ? study->progress / study->duration : 1.0f));
        uint32_t const elapsed = (uint32_t)((float)duration * progress);
        UI_CopyString(queue[0].art, sizeof(queue[0].art),
                      G_BuildCommandButton(ent, GetClassName(study->upgrade), false, 0, &button)
                      ? button.art : G_UnitArtPath(NULL, study->upgrade));
        queue[0].starttime = elapsed <= cursor ? cursor - elapsed : cursor;
        queue[0].endtime = queue[0].starttime + duration;
        queue[0].progress = progress;
        if (producer_paused) queue[0].flags |= UI_BUILDQUEUE_ITEM_PAUSED;
        return 1;
    }

    for (edict_t *build = ent->build; build && count < max_queue;
         build = G_HeroIsReviving(build) ? G_GetRevival(build)->queue_next : build->build) {
        uint32_t duration = 0;
        float progress = 0;
        construction_t const *site = G_GetConstruction(build);
        research_t const *build_study = G_GetResearch(build);
        revival_t const *revival = G_GetRevival(build);
        food_t const *ledger = G_GetFood(build);

        if (G_UnitIsResearching(build)) {
            gameCommandButton_t button;
            duration = (uint32_t)(MAX(0.0f, build_study->duration) * 1000.0f);
            if (G_BuildCommandButton(ent, GetClassName(build_study->upgrade), true, (uint32_t)build_study->level, &button))
                UI_CopyString(queue[count].art, sizeof(queue[count].art), button.art);
            if (count == 0 && build_study->duration > 0.0f)
                progress = MAX(0.0f, MIN(build_study->progress / build_study->duration, 1.0f));
            if (count == 0 && producer_paused) queue[count].flags |= UI_BUILDQUEUE_ITEM_PAUSED;
        } else {
            if (site) {
                progress = count == 0 ? G_ConstructionQueueProgress(build, site, &duration, &queue[count].flags) : 0.0f;
                if (count > 0) duration = (uint32_t)(site->duration_ms > 0.0f ? site->duration_ms :
                    (build->data.UnitBalance ? (float)MAX(0, build->data.UnitBalance->buildTime) * 1000.0f : 0.0f));
            } else {
                duration = G_HeroIsReviving(build) ? (uint32_t)(G_HeroReviveTime(build) * 1000.0f) :
                    (build->data.UnitBalance ? (uint32_t)MAX(0, build->data.UnitBalance->buildTime) * 1000 : 0);
                if (count == 0) {
                    int32_t const cost = build->data.UnitBalance ? MAX(0, build->data.UnitBalance->foodUsed) : 0;
                    if (G_HeroIsReviving(build) && duration > 0)
                        progress = MAX(0.0f, MIN(revival->progress / ((float)duration / 1000.0f), 1.0f));
                    else if (build->health.max_value > 0)
                        progress = MAX(0.0f, MIN(build->health.value / build->health.max_value, 1.0f));
                    food_blocked = G_UnitHasFlag(build, UNIT_FLAG_TRAINING) && cost > 0 && (!ledger || ledger->used == 0) && G_FoodLimitsEnabled();
                    if (producer_paused && !food_blocked) queue[count].flags |= UI_BUILDQUEUE_ITEM_PAUSED;
                }
            }
            UI_CopyString(queue[count].art, sizeof(queue[count].art), G_UnitArtPath(build, build->class_id));
        }

        if (food_blocked) {
            /* Zero times are an explicit wire sentinel: the client holds the bar at 0 and still draws waiting slots. */
            queue[count].starttime = 0;
            queue[count].endtime = 0;
        } else if (duration > 0) {
            uint32_t const elapsed = (uint32_t)(duration * progress);
            queue[count].starttime = count == 0 && elapsed <= cursor ? cursor - elapsed : cursor;
            queue[count].endtime = queue[count].starttime + duration;
            cursor = queue[count].endtime;
        } else {
            queue[count].starttime = cursor;
            queue[count].endtime = cursor;
        }
        queue[count].progress = MAX(0.0f, MIN(progress, 1.0f));
        count++;
        if ((G_HeroIsReviving(build) && revival->queue_next == build) ||
            (!G_HeroIsReviving(build) && build->build == build)) break;
    }
    return count;
}
