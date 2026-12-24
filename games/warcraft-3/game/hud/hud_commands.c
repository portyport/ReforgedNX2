/*
 * hud_commands.c — Command buttons, build queue, inventory.
 *
 * Builds FT_COMMANDBUTTON / FT_BUILDQUEUE frames from the server-side
 * unit command set and training queue, then serializes them for the
 * LAYER_COMMANDBAR and LAYER_INFOPANEL layers.
 */

#include "hud_local.h"
#include "hud_window_state.h"
#include "hud/button_effect.h"
#include "hud/command_card_refresh.h"
#include "hud/script_console.h"
#include "common/ui_command_grid.h"
#include "player/ally_plans.h"
#include "../skills/s_skills.h"

#define UI_DISABLED_ICON_SHADE 96 // 0-255 colour multiply; about the brightness of retail DISBTN art; tints an enabled icon standing in for missing DIS art
#define UI_LOW_MANA_RED_GREEN 64 // 0-255 colour multiply; retail quarters the icon's red and green and keeps blue

/* What UI_FormatTooltipLevel writes a tooltip from: the command's type (its prices), its texts, the level and producer
 * that price a research or a building upgrade, and `unpriced` for a button listing unmet requirements. */
typedef struct {
    cstring_t code, tip, ubertip;
    float manacost;
    int32_t level;
    edict_t const *producer;
    bool building_upgrade, unpriced;
} tooltipFormat_t;

uint32_t UI_ClassIdFromCode(cstring_t code) {
    uint32_t class_id = 0;

    if (IS_FOURCC(code)) {
        memcpy(&class_id, code, sizeof(class_id));
    }
    return class_id;
}

static void UI_FormatTooltipLevel(tooltipFormat_t const *f, string_t out, uint32_t out_size) {
    cstring_t const code = f->code, tip = f->tip;
    cstring_t ubertip = f->ubertip;
    float const manacost = f->manacost;
    int32_t const level = f->level;
    edict_t const *producer = f->producer;
    bool const building_upgrade = f->building_upgrade;
    uint32_t class_id = UI_ClassIdFromCode(code);
    UnitBalance_t const *balance = class_id ? G_UnitBalance(class_id) : NULL;
    ItemData_t const *item = class_id ? G_ItemData(class_id) : NULL;
    UpgradeData_t const *upgrade = class_id ? G_UpgradeData(class_id) : NULL;
    uint32_t gold_cost = balance ? (uint32_t)MAX(0, balance->goldCost) : 0;
    uint32_t lumber_cost = balance ? (uint32_t)MAX(0, balance->lumberCost) : 0;
    uint32_t food_cost = balance ? (uint32_t)MAX(0, balance->foodUsed) : 0;

    /* The card shows what the purchase charges: while a hero token pays for this hero, only its food. */
    if (ui_current_client && G_HeroTokenPays(&ui_current_client->ps, class_id)) gold_cost = lumber_cost = 0;

    /* Morph abilities are priced by the positive difference between their
     * authored source and destination unit rows. Resolve that from AbilityData
     * so the tooltip follows map overrides and custom morph forms. */
    if (class_id && (!balance || balance->id != class_id)) {
        AbilityData_t const *morph = G_AbilityData(class_id);
        uint32_t const source_id = morph ? morph->level[0].data[0].id : 0;
        uint32_t const target_id = morph ? morph->level[0].unitID : 0;
        UnitBalance_t const *source = source_id ? G_UnitBalance(source_id) : NULL;
        UnitBalance_t const *target = target_id ? G_UnitBalance(target_id) : NULL;
        if (morph && source && source->id == source_id && target && target->id == target_id) {
            gold_cost = (uint32_t)MAX(0, target->goldCost - source->goldCost);
            lumber_cost = (uint32_t)MAX(0, target->lumberCost - source->lumberCost);
            food_cost = (uint32_t)MAX(0, target->foodUsed - source->foodUsed);
        } else if (G_AbilityCode(class_id) == MAKEFOURCC('A','A','n','s')) {
            /* Charge Gold and Lumber (AAns) shows DataA gold and DataB lumber costs in retail 1.29.2 (#2787). */
            uint32_t const abil_level = producer ? S_SpellLevel(producer, class_id) : 1u;
            gold_cost = (uint32_t)MAX(0, (int32_t)S_SpellData(class_id, abil_level, 1));
            lumber_cost = (uint32_t)MAX(0, (int32_t)S_SpellData(class_id, abil_level, 2));
            food_cost = 0;
        }
    }

    /* Item command buttons use ItemData.slk costs rather than UnitBalance.
     * This is primarily consumed by neutral shops but also keeps generic item
     * command presentation data-driven for custom maps. */
    if (item && item->id == class_id) {
        gold_cost = (uint32_t)MAX(0, item->goldcost);
        lumber_cost = (uint32_t)MAX(0, item->lumbercost);
        food_cost = 0;
    }

    if (building_upgrade && producer && class_id) {
        int32_t gold = 0, lumber = 0, food = 0;
        G_GetBuildingUpgradeCosts(&(buildingUpgradeCostParams_t){
            .building = producer, .unit_id = class_id, .gold = &gold, .lumber = &lumber, .food = &food });
        gold_cost = (uint32_t)MAX(0, gold);
        lumber_cost = (uint32_t)MAX(0, lumber);
        food_cost = (uint32_t)MAX(0, food);
    } else if (upgrade && upgrade->id == class_id && ui_current_client) {
        int32_t const level_value = level > 0 ? level : G_GetPlayerTechResearchedLevel(ui_current_client, class_id) + 1;
        gold_cost = (uint32_t)G_UpgradeGoldCost(class_id, level_value);
        lumber_cost = (uint32_t)G_UpgradeLumberCost(class_id, level_value);
        food_cost = 0;
    }
    /* A revival is priced by the Hero its button names and by its building's factors (an Altar's or a Tavern's), not
     * by a unit type, so its tooltip showed no price at all. */
    if (G_HeroReturnCommandCost(code, &gold_cost, &lumber_cost)) food_cost = 0;
    uint32_t mana_cost = (uint32_t)(manacost + 0.5f);
    /* 1.29.2 drew no gold, lumber, food or mana line under a Knight's or a Dispel Magic's "Requires:" (issue #779). */
    if (f->unpriced) gold_cost = lumber_cost = food_cost = mana_cost = 0;
    uint32_t gold_icon = 0;
    uint32_t lumber_icon = 0;
    uint32_t mana_icon = 0;
    uint32_t supply_icon = 0;

    if (!out || out_size == 0) {
        return;
    }
    out[0] = '\0';
    snprintf(out, out_size, "%s", tip && *tip ? tip : " ");
    if (gold_cost || lumber_cost || mana_cost || food_cost) {
        gold_icon = GI_ImageIndex(&gi, "ToolTipGoldIcon");
        lumber_icon = GI_ImageIndex(&gi, "ToolTipLumberIcon");
        mana_icon = GI_ImageIndex(&gi, "ToolTipManaIcon");
        supply_icon = GI_ImageIndex(&gi, "ToolTipSupplyIcon");
        snprintf(out + strlen(out), out_size - strlen(out), "|n");
        if (gold_cost) {
            snprintf(out + strlen(out), out_size - strlen(out), "<Icon,%u> %u   ",
                     (unsigned)gold_icon, (unsigned)gold_cost);
        }
        if (lumber_cost) {
            snprintf(out + strlen(out), out_size - strlen(out), "<Icon,%u> %u   ",
                     (unsigned)lumber_icon, (unsigned)lumber_cost);
        }
        if (mana_cost) {
            snprintf(out + strlen(out), out_size - strlen(out), "<Icon,%u> %u   ",
                     (unsigned)mana_icon, (unsigned)mana_cost);
        }
        if (food_cost) {
            snprintf(out + strlen(out), out_size - strlen(out), "<Icon,%u> %u   ",
                     (unsigned)supply_icon, (unsigned)food_cost);
        }
    }
    /* This explicit opt-in changes the stock research balance while classic
     * MPQs still provide the old tooltip text. Preserve normal authored text
     * for all other upgrades and for the default classic mode. */
    if (class_id == MAKEFOURCC('R','o','s','p') && upgrade && upgrade->id == class_id &&
        G_SpikedBarricadesModernEnabled()) {
        ubertip = level >= 2
            ? "Returns 5 damage plus 50% of the attacker's attack damage to melee attackers of Orc buildings."
            : "Returns 5 damage plus 20% of the attacker's attack damage to melee attackers of Orc buildings.";
    }
    /* The description is the detail: with Enhanced Tooltips off 1.29.2 shows the name and the cost line only. An
     * ubertip with a requirement marks its own (UI_AppendTooltipRequirement), because the requirement shows too. */
    if (ubertip && *ubertip && strchr(ubertip, UI_TOOLTIP_DETAIL_BEGIN))
        snprintf(out + strlen(out), out_size - strlen(out), "|n%s", ubertip);
    else if (ubertip && *ubertip)
        snprintf(out + strlen(out), out_size - strlen(out), "%c|n%s%c", UI_TOOLTIP_DETAIL_BEGIN, ubertip,
                 UI_TOOLTIP_DETAIL_END);
}

/* A requirement line ("Requires: Blacksmith", the reason a button is disabled) shows with Enhanced Tooltips off too, as
 * in 1.29.2, so it stays outside the detail the formatter would make of the whole ubertip: the description becomes
 * detail here, and the requirement goes `first` (before it, as 1.29.2 lists a missing research) or after it. */
void UI_AppendTooltipRequirement(gameCommandButton_t *button, cstring_t line, bool first) {
    char desc[sizeof(button->ubertip)];
    string_t const out = button->ubertip;
    uint32_t const size = sizeof(button->ubertip);
    int n;

    strlcpy(desc, out, sizeof(desc));
    if (strchr(desc, UI_TOOLTIP_DETAIL_BEGIN))
        n = first ? snprintf(out, size, "%s|n%s", line, desc) : snprintf(out, size, "%s|n%s", desc, line);
    else if (first)
        n = snprintf(out, size, "%s%c%s%s%c", line, UI_TOOLTIP_DETAIL_BEGIN, *desc ? "|n" : "", desc,
                     UI_TOOLTIP_DETAIL_END);
    else
        n = snprintf(out, size, "%c%s%s%c%s", UI_TOOLTIP_DETAIL_BEGIN, desc, *desc ? "|n" : "", UI_TOOLTIP_DETAIL_END,
                     line);
    if (n < 0 || (uint32_t)n >= size) /* the ubertip has room for the data's longest; say so when it had not */
        fprintf(stderr, "UI_AppendTooltipRequirement: %s's tooltip is cut short\n", button->command);
}

void UI_FormatTooltip(cstring_t code, cstring_t tip, cstring_t ubertip, float manacost, string_t out, uint32_t out_size) {
    tooltipFormat_t const f = { .code = code, .tip = tip, .ubertip = ubertip, .manacost = manacost };
    UI_FormatTooltipLevel(&f, out, out_size);
}

void UI_FormatCommandTooltip(gameCommandButton_t const *button, string_t out, uint32_t out_size) {
    tooltipFormat_t const f = {
        .code = button->command, .tip = button->tooltip, .ubertip = button->ubertip, .manacost = button->manacost,
        .level = button->research ? (int32_t)button->level : 0,
        .producer = ui_current_client ? G_GetMainSelectedUnit(ui_current_client) : NULL,
        .building_upgrade = button->building_upgrade != 0, .unpriced = button->unmet != 0 };
    UI_FormatTooltipLevel(&f, out, out_size);
}

/* The hint is part of the detail and follows the ability's description after a blank line. */
void UI_AppendAutocastHint(gameCommandButton_t *button, cstring_t hint) {
    if (!hint || !*hint) return;
    size_t const used = strlen(button->ubertip);
    size_t const room = sizeof(button->ubertip) - used;
    int const n = snprintf(button->ubertip + used, room, "%s%s", used ? "|n|n" : "", hint);
    if (n < 0 || (size_t)n >= room) {
        button->ubertip[used] = '\0';
        fprintf(stderr, "UI_AppendAutocastHint: %s's hint does not fit its tooltip\n", button->command);
    }
}

/* Retail 1.29.2 draws every count on an icon alike (#2941): stock left in a shop, an item's charges, the Hero's unspent
 * skill points and a learn button's level sit in the skin's gold box, 20.4 pixels at 1024x768, flush with the button's
 * bottom-right corner, the digit centred and grey at 0. Charges and levels were bare digits, the box was 17 pixels. */
void UI_WriteCountBox(uint32_t parent, uint32_t count) {
    uiFrame_t frame = { .flags.type = FT_TEXT, .parent = parent, .color = COLOR32_WHITE };
    uiLabel_t label = { .textalignx = FONT_JUSTIFYCENTER, .textaligny = FONT_JUSTIFYMIDDLE };
    cstring_t const art = Theme_PlayerString(ui_current_client, "CommandButtonNumberOverlay", NULL);
    char text[16];

    if (!parent) return;
    if (!count) frame.color = MAKE(color32_t, 128, 128, 128, 255);
    frame.size.width = frame.size.height = 0.016f; /* the art's gold lines, 22 x 20 of its 32 texels, are 14 x 13 pixels */
    UI_SetFramePoint(&frame.points.x[FPP_MAX], FPP_MAX, UI_PARENT, 0, false);
    UI_SetFramePoint(&frame.points.y[FPP_MAX], FPP_MAX, UI_PARENT, 0, true);
    if (art && *art) {
        uiFrame_t box = frame;
        box.flags.type = FT_TEXTURE;
        box.flags.alphaMode = BLEND_MODE_BLEND;
        box.flagsvalue |= UIFLAG_TEXTURE_OVERLAY;
        box.tex.index = GI_ImageIndex(&gi, art);
        UI_WriteProxyFrame(&box, NULL, 0);
    }
    frame.flagsvalue |= UIFLAG_TEXT_OVERLAY;
    snprintf(text, sizeof(text), "%u", (unsigned)count);
    frame.text = text;
    label.font = GI_FontIndex(&gi, "Fonts\\FRIZQT__.TTF", HUD_FONT_SIZE);
    UI_WriteProxyFrame(&frame, &label, sizeof(label));
}

/* The autocast sparkle and a script's highlight have no FDF frame; anchor the skin's model to the command button. */
static void UI_WriteButtonSprite(cstring_t skin, uint32_t parent) {
    cstring_t model;
    uiFrame_t frame = { .flags.type = FT_SPRITE, .color = COLOR32_WHITE, .text = "Stand" };
    if (!parent) return;
    model = Theme_PlayerString(ui_current_client, skin, NULL);
    if (!model || !*model) {
        fprintf(stderr, "WC3: missing %s skin model\n", skin);
        return;
    }
    frame.tex.index = GI_ModelIndex(&gi, model);
    if (!frame.tex.index) {
        fprintf(stderr, "WC3: unable to register command button sprite %s\n", model);
        return;
    }
    frame.flagsvalue |= UIFLAG_SPRITE_OVERLAY;
    UI_SetFramePoint(&frame.points.x[FPP_MIN], FPP_MIN, UI_PARENT, 0, false);
    UI_SetFramePoint(&frame.points.y[FPP_MIN], FPP_MAX, UI_PARENT, 0, true);
    UI_WriteProxyFrameToParent(&frame, NULL, 0, parent);
}

/* Logs each missing DIS art once rather than at every 150 ms rebuild of the card; a later path beyond the ring
 * repeats its line. */
static void UI_WarnMissingDisabledArt(cstring_t path) {
    static PATHSTR warned[16]; // the last missing paths logged; a card holds 12 buttons
    static uint32_t next;
    FOR_LOOP(i, sizeof(warned) / sizeof(warned[0])) if (!strcmp(warned[i], path)) return;
    fprintf(stderr, "UI_SetDisabledIcon: no %s; dimming the enabled icon\n", path);
    snprintf(warned[next++ % (sizeof(warned) / sizeof(warned[0]))], sizeof(PATHSTR), "%s", path);
}

/* Disabled icons use the skin's authored DIS artwork, not a tint of the enabled icon. When the map ships none (an
 * icon that is a model texture, Battle Tanks' Vulture.blp), the disabled button named a missing file and drew the
 * missing-texture checkerboard; 1.29.2 draws its own missing texture there. The enabled icon is darkened instead, as
 * 1.32 does for every icon. */
void UI_SetDisabledIcon(uiFrame_t *frame, cstring_t art) {
    cstring_t const prefix = Theme_PlayerString(ui_current_client, "CommandButtonDisabledArtPath", NULL);
    cstring_t const base = strrchr(art, '\\');
    PATHSTR path;

    if (!prefix || !*prefix) {
        fprintf(stderr, "UI_SetDisabledIcon: missing CommandButtonDisabledArtPath for %s\n", art);
        return;
    }
    if (snprintf(path, sizeof(path), "%sDIS%s", prefix, base ? base + 1 : art) >= sizeof(path)) {
        fprintf(stderr, "UI_SetDisabledIcon: disabled art path too long: %sDIS%s\n", prefix, base ? base + 1 : art);
        return;
    }
    if (Game_FileExists(path)) {
        frame->tex.index = GI_ImageIndex(&gi, path);
        return;
    }
    UI_WarnMissingDisabledArt(path);
    frame->tex.index = GI_ImageIndex(&gi, art);
    frame->color = MAKE(color32_t, UI_DISABLED_ICON_SHADE, UI_DISABLED_ICON_SHADE, UI_DISABLED_ICON_SHADE, 255);
}

static void UI_SetCommandButtonImage(uiFrame_t *frame, gameCommandButton_t const *button) {
    /* A sold-out ware takes clicks and is dimmed by its restock shade alone (#2941): 1.29.2 draws the enabled icon at 0.4
     * under it, and the DIS icon under it at 0.35 left ours nearly black. TODO: a ware at stock 0 that never restocks
     * has no shade; its look in 1.29.2 is not measured, so it keeps the DIS icon. */
    bool const sold_out = button->stock_count && !button->number;
    bool const restocking = button->cooldown_end_time != button->cooldown_start_time;
    bool const dimmed = button->indicator ? button->indicator_dimmed : button->disabled || (sold_out && !restocking);

    frame->tex.index = 0;
    if (!button->art[0]) {
        /* Measured in 1.29.2: a learn button with omitted Researchart renders as a green missing-icon square
         * rather than probing a nameless DIS path or drawing white (#2774). */
        frame->color = MAKE(color32_t, 0, dimmed ? UI_DISABLED_ICON_SHADE : 255, 0, 255);
        return;
    }
    if (dimmed) {
        UI_SetDisabledIcon(frame, button->art);
        return;
    }
    frame->tex.index = GI_ImageIndex(&gi, button->art);
    if (!button->indicator && button->mana_dimmed)
        frame->color = MAKE(color32_t, UI_LOW_MANA_RED_GREEN, UI_LOW_MANA_RED_GREEN, 255, 255);
}

static bool ui_gamepad_build_menu;
void UI_SetGamepadBuildMenu(bool active) { ui_gamepad_build_menu = active; }

static void UI_SetCommandButtonPosition(uiFrame_t *frame, float x, float y, float w, float h) {
    if (UI_IsModernHud()) {
        frame->parent = UI_EnsureWideRoot();
        frame->size.width = w;
        frame->size.height = h;
        UI_SetFramePoint(&frame->points.x[FPP_MAX], FPP_MAX, UI_PARENT, (x + w) - UI_BASE_WIDTH, false);
        UI_SetFramePoint(&frame->points.y[FPP_MIN], FPP_MIN, UI_PARENT, y, true);
    } else {
        UI_SetFrameRect(frame, x, y, w, h);
    }
}

void UI_WriteCommandButtonFrame(gameCommandButton_t const *button) {
    uiFrame_t frame;
    uiCommandButton_t state;
    char onclick[320];
    char tooltip[1024];

    if (!button) return;
    if (UI_ScriptConsole(ui_current_client)->commands & (1u << (button->y * 4 + button->x))) return; /* its frame is hidden */
    /* Under an open window 1.29.2 shows the whole card disabled, its numbers and autocast border kept (#2957). Ours
     * stayed lit, as if the buttons still took a click. */
    gameCommandButton_t blocked;
    if (UI_HudBlocked(ui_current_client)) {
        blocked = *button;
        blocked.disabled = blocked.indicator_dimmed = true;
        button = &blocked;
    }
    vec2_t const pos = UI_CommandPosition(button->x, button->y);
    memset(&frame, 0, sizeof(frame));
    memset(&state, 0, sizeof(state));
    /* Passive/research indicators are non-interactive images, not buttons.
     * Preserve disabled-art shading for locked research without the button bevel. */
    frame.flags.type = button->indicator ? FT_TEXTURE : FT_COMMANDBUTTON;
    if (ui_gamepad_build_menu) frame.flagsvalue |= UIFLAG_GAMEPAD_RADIAL_ORDERED;
    frame.color = COLOR32_WHITE;
    UI_SetCommandButtonImage(&frame, button);
    if (button->indicator) {
        UI_FormatCommandTooltip(button, tooltip, sizeof(tooltip));
        frame.tooltip = tooltip;
        UI_SetCommandButtonPosition(&frame, pos.x, pos.y, 0.039f, 0.039f);
        UI_WriteProxyFrame(&frame, NULL, 0);
        return;
    }
    frame.stat = button->active;
    frame.value = button->cooldown;
    state.radialStartTime = button->cooldown_start_time;
    state.radialEndTime = button->cooldown_end_time;
    if (state.radialEndTime != state.radialStartTime) frame.flagsvalue |= UIFLAG_RADIAL_SHADE;
    frame.hotkey = button->disabled ? 0 : (uint8_t)button->hotkey;
    if (button->alternate_active) frame.flagsvalue |= UIFLAG_ALTERNATE_ACTIVE;
    if (button->engaged) frame.flagsvalue |= UIFLAG_ABILITY_ENGAGED;
    /* #3316: the green frame is the skin's picture, as in 1.29.2, and the client adds it while the button is lit. A
     * button with an ability of its own (active) lights by the unit's running move, so it names the picture always. */
    cstring_t const lit = button->engaged || button->active != UINT8_MAX
        ? Theme_String("CommandButtonActiveHighlight", NULL) : NULL;
    if (lit) frame.tex.index2 = GI_ImageIndex(&gi, lit);
    if (button->queueable) frame.flagsvalue |= UIFLAG_ORDER_QUEUEABLE;
    UI_FormatCommandTooltip(button, tooltip, sizeof(tooltip));
    frame.tooltip = tooltip;
    snprintf(onclick, sizeof(onclick), "%s %s",
             button->building_upgrade ? "upgrade" : (button->research ? "research" : "button"),
             button->command);
    frame.onclick = button->disabled ? NULL : onclick;
    frame.text = button->disabled || !button->alternate[0] ? NULL : button->alternate;
    UI_SetCommandButtonPosition(&frame, pos.x, pos.y, 0.039f, 0.039f);
    UI_WriteProxyFrame(&frame, &state, sizeof(state));
    if (button->alternate_active) UI_WriteButtonSprite("CommandButtonAutocast", frame.number);
    if (G_ButtonHasEffect(ui_current_client, button)) UI_WriteButtonSprite("CommandButtonEffect", frame.number);
    if (button->number || button->stock_count) UI_WriteCountBox(frame.number, button->number);
}

void UI_WriteCommandButton(cstring_t code, bool research, uint32_t level) {
    gameCommandButton_t buttons[1];
    edict_t *ent = G_GetMainSelectedUnit(ui_current_client);

    if (!ent || !code || !*code) {
        return;
    }
    if (!G_BuildCommandButton(ent, code, research, level, buttons)) {
        return;
    }

    UI_WriteCommandButtonFrame(buttons);
}

void UI_WriteBuildQueue(edict_t *ent, gameClient_t *viewer) {
    gameQueueItem_t queue[MAX_BUILD_QUEUE];
    uint8_t count = G_GetBuildQueue(ent, queue, MAX_BUILD_QUEUE);
    uint32_t size;
    uint32_t buildtimer_number;
    uint8_t *buffer;
    uiBuildQueue_t *buildqueue;
    uiFrame_t firstitem;
    uiFrame_t buildtimer;
    uiFrame_t list;
    bool const constructing = ent && ent->currentmove && ent->currentmove->think == ai_birth;
    bool const upgrading = G_BuildingUpgradeActive(ent);
    bool const unsummoning = G_BuildingIsUnsummoning(ent);
    bool const hide_queue_slots = constructing || upgrading;
    uint8_t const visible_count = hide_queue_slots ? 1 : count;
    float const active_x = 0.320546875f;
    float const active_y = 0.526875000f;
    float const active_size = 0.026718750f;
    float const waiting_x = 0.319140625f;
    float const waiting_y = 0.562734375f;
    float const waiting_size = 0.020390625f;
    float const waiting_step = 0.028125000f;

    if (!count) {
        return;
    }

    /* The building name, action label, queue backdrop, and progress-bar
     * geometry come from retail SimpleInfoPanel.fdf.  The runtime queue owns
     * only icon contents, timings, click targets, and the positions of the
     * repeated queue icons that Warcraft creates in code. */
    buildtimer_number = UI_WriteBuildingQueueShell(
        ent, constructing ? "CONSTRUCTING" : upgrading ? "UPGRADING" :
             (ent && ent->build && G_UnitIsResearching(ent->build) ? "RESEARCHING" : "TRAINING"),
        !hide_queue_slots);
    if (!buildtimer_number) {
        fprintf(stderr, "UI_WriteBuildQueue: SimpleInfoPanel building shell unavailable; using runtime progress fallback\n");
        memset(&buildtimer, 0, sizeof(buildtimer));
        buildtimer.flags.type = FT_SIMPLESTATUSBAR;
        buildtimer.color = COLOR32_WHITE;
        buildtimer.tex.index = GI_ImageIndex(&gi, "SimpleBuildTimeIndicator");
        buildtimer.tex.index2 = GI_ImageIndex(&gi, "SimpleBuildTimeIndicatorBorder");
        UI_SetFrameRect(&buildtimer, 0.371250f, 0.518125f, 0.105380f, 0.010300f);
        UI_WriteProxyFrame(&buildtimer, NULL, 0);
        buildtimer_number = buildtimer.number;
    }

    memset(&firstitem, 0, sizeof(firstitem));
    firstitem.flags.type = FT_TEXTURE;
    firstitem.color = COLOR32_WHITE;
    firstitem.tex.index = GI_ImageIndex(&gi, queue[0].art);
    UI_SetFrameRect(&firstitem, active_x, active_y, active_size, active_size);
    UI_WriteProxyFrame(&firstitem, NULL, 0);

    /* FT_BUILDQUEUE also owns the client-side progress update for the active
     * item. Keep emitting it while construction/upgrades hide only the
     * authored queue backdrop and repeated waiting slots. */
    size = sizeof(uiBuildQueue_t) + sizeof(uiBuildQueueItem_t) * visible_count;
    buffer = gi.MemAlloc(size);
    memset(buffer, 0, size);
    buildqueue = (uiBuildQueue_t *)buffer;
    buildqueue->firstitem = (uint16_t)firstitem.number;
    buildqueue->buildtimer = (uint16_t)buildtimer_number;
    buildqueue->itemoffset = waiting_step;
    buildqueue->numitems = visible_count;
    FOR_LOOP(i, visible_count) {
        buildqueue->items[i].image = (uint16_t)GI_ImageIndex(&gi, queue[i].art);
        buildqueue->items[i].flags = queue[i].flags;
        buildqueue->items[i].starttime = queue[i].starttime;
        buildqueue->items[i].endtime = queue[i].endtime;
        buildqueue->items[i].progress = queue[i].progress;
    }

    memset(&list, 0, sizeof(list));
    list.flags.type = FT_BUILDQUEUE;
    list.color = COLOR32_WHITE;
    UI_SetFrameRect(&list, waiting_x, waiting_y, waiting_size, waiting_size);
    UI_WriteProxyFrame(&list, buffer, size);
    gi.MemFree(buffer);

    /* Match the repeated icon geometry for cancellation hit targets as well as
     * drawing.  Slot 0 is the larger active item beside the progress bar; the
     * remaining slots are the smaller row along the panel bottom.  Cancelling
     * refunds the owner, so CancelTrain/CancelBuild are denied server-side
     * without advanced sharing; offer no hit targets the viewer cannot use. */
    if (!unsummoning && G_UnitCanSpendResources(viewer, ent) &&
        (constructing || upgrading || (ent->build && G_UnitHasFlag(ent->build, UNIT_FLAG_TRAINING)))) {
        uint32_t const cancel_count = (constructing || upgrading) ? 1 : count;
        FOR_LOOP(i, cancel_count) {
            uiFrame_t cancel;
            char onclick[64];
            float x, y, w, h;

            memset(&cancel, 0, sizeof(cancel));
            cancel.flags.type = FT_SIMPLEFRAME;
            cancel.flagsvalue |= UIFLAG_GAMEPAD_QUEUE_ITEM;
            if (constructing || upgrading)
                snprintf(onclick, sizeof(onclick), "button %s", STR_CmdCancelBuild);
            else
                snprintf(onclick, sizeof(onclick), "canceltrain %u", (unsigned)i);
            cancel.onclick = onclick;
            if (i == 0) {
                x = active_x; y = active_y; w = active_size; h = active_size;
            } else {
                x = waiting_x + (float)(i - 1) * waiting_step;
                y = waiting_y; w = waiting_size; h = waiting_size;
            }
            UI_SetFrameRect(&cancel, x, y, w, h);
            UI_WriteProxyFrame(&cancel, NULL, 0);
        }
    }
}

void UI_AddCommandButtonExtended(cstring_t code, bool research, uint32_t level) {
    UI_WriteCommandButton(code, research, level);
}

void UI_AddCommandButton(cstring_t code) {
    UI_AddCommandButtonExtended(code, false, 0);
}

/* Every order that waits for its target opens with this card, and sets its callbacks after it. A key that is faster than
 * the card, or an item, opens one over another: what that one left under the cursor stayed there, and a click the new
 * one has no use for still went to it. */
void UI_AddCancelButton(edict_t *ent) {
    if (!ent || G_ClientMenuUISuppressed(ent)) return;
    S_AbilityTargetModeExit(ent);
    G_PlanArmed(ent); /* allies are shown what waits for its target (player/g_ally_plans.c) */
    UI_SetCurrentClient(ent->client);
    UI_WriteStart(LAYER_COMMANDBAR);
    UI_AddCommandButton(STR_CmdCancel);
    UI_WriteEnd(ent);
    UI_SetCurrentClient(NULL);
}
