/*
 * hud_equipment.c — the window of a hero's backpack: talents, what the hero wears, and the bag
 * (docs/games/warcraft-3/equipment.md).
 *
 * The panels' sizes, the nine places on the body and their empty pictures are those of 3.0's InventoryBar.fdf. That file
 * stacks its panels over the middle of the screen from the bottom right; how the bag's thirty places lie in theirs it
 * does not say. Here the three stand side by side over the console, so that a hero's surroundings stay in sight.
 *
 * It belongs to the inventory's layer and is sent with it. Every place sends the command of an inventory slot, whose
 * number goes on into the body and the bag (g_commands.c), so an item can be dragged from any of the three to another.
 */
#include "hud_local.h"
#include "units/equipment.h"

#define PACK_HEIGHT 0.2408f
#define PACK_BOTTOM (UI_BASE_HEIGHT - 0.176f) // UI units; the top of the console's side walls
#define BAG_WIDTH 0.24f // UI units; the file's 0.3 leaves twice the margin its other panels have
#define DOLL_WIDTH 0.2075f
#define TALENTS_WIDTH 0.14f
#define PLACE_SIZE 0.03125f // EquipmentButtonTemplate
#define BAG_COLUMNS 6
#define BAG_STEP 0.0365f // UI units; six across fill the panel to the margin of 0.012 the places on the body have

static struct { float x, y; } const worn_at[WORN_SLOTS] = { /* from the panel's top left; EquipmentButton_0 to _8 */
    { 0.012f, 0.016f }, { 0.012f, 0.04725f }, { 0.012f, 0.0785f }, { 0.012f, 0.10975f },
    { 0.012f, PACK_HEIGHT - 0.0115f - PLACE_SIZE }, { DOLL_WIDTH - 0.012f - PLACE_SIZE, PACK_HEIGHT - 0.0115f - PLACE_SIZE },
    { DOLL_WIDTH * 0.5f - PLACE_SIZE, PACK_HEIGHT - 0.0115f - PLACE_SIZE }, { DOLL_WIDTH * 0.5f, PACK_HEIGHT - 0.0115f - PLACE_SIZE },
    { 0.012f, PACK_HEIGHT - 0.04275f - PLACE_SIZE },
};
static cstring_t const worn_art[WORN_SLOTS] = {
    "EquipmentHead", "EquipmentChest", "EquipmentGloves", "EquipmentBoots", "EquipmentRing", "EquipmentRingAlt",
    "EquipmentPrimary", "EquipmentOffhand", "EquipmentTrinket",
};
static color32_t const title_color = { 252, 222, 18, 255 };

/* Open for one unit at a time, so another selected unit's inventory comes without it. */
static uint32_t *PackUnit(gameClient_t const *client) { return &hud.pack_unit[client - game.clients]; }

bool UI_PackOpen(gameClient_t const *client, edict_t const *unit) {
    return unit && *PackUnit(client) == unit->s.number && (G_CanWearItems(unit) || G_BagSize(unit));
}

void UI_OpenPack(edict_t *player, edict_t *unit, bool open) {
    *PackUnit(player->client) = open && unit ? unit->s.number : 0;
    if (player->client->connected) G_RefreshInventoryLayer(player);
}

static void PackPanel(float x, float w) {
    uiFrame_t frame = { .flags.type = FT_BACKDROP, .color = COLOR32_WHITE };
    uiBackdrop_t art = {
        .Background = GI_ImageIndex(&gi, Theme_String("EscMenuBackground", "")),
        .EdgeFile = GI_ImageIndex(&gi, Theme_String("EscMenuBorder", "")),
        .CornerFlags = 0x1ff, .CornerSize = 0.02f, .BackgroundSize = 0.256f, .TileBackground = true,
        .BackgroundInsets = { 0.0021f, 0.0021f, 0.0021f, 0.0021f },
    };
    UI_SetFrameRect(&frame, x, PACK_BOTTOM - PACK_HEIGHT, w, PACK_HEIGHT);
    UI_WriteProxyFrame(&frame, &art, sizeof(art));
}

/* One place: what lies in it, or its empty picture, which takes an item that is being dragged. */
static void PackPlace(edict_t *unit, uint32_t slot, float x, float y, cstring_t empty, bool locked) {
    gameInventoryItem_t item = { 0 };
    uiCommandButton_t state = { 0 };
    uiFrame_t frame = { .flags.type = FT_COMMANDBUTTON, .color = COLOR32_WHITE };
    char click[32], drag[32], tooltip[1024];
    bool const filled = G_BuildInventoryItem(unit, G_InventoryItem(unit, slot), (uint8_t)slot, &item);

    if (!filled && empty) UI_WriteTextureFrame(x, y, PLACE_SIZE, PLACE_SIZE, empty);
    if (!filled && locked) return;
    snprintf(click, sizeof(click), "inventory %u", (unsigned)slot);
    if (!locked) frame.onclick = click;
    if (filled) {
        if (locked) UI_SetDisabledIcon(&frame, item.art);
        else frame.tex.index = GI_ImageIndex(&gi, item.art);
        if (locked) frame.flagsvalue |= UIFRAME_DISABLED;
        snprintf(drag, sizeof(drag), "itemdrag %u", (unsigned)slot);
        if (!locked) frame.text = drag;
        UI_FormatTooltip("", item.tooltip, item.ubertip, 0, tooltip, sizeof(tooltip));
        frame.tooltip = tooltip;
    } else frame.tex.index = GI_ImageIndex(&gi, empty);
    UI_SetFrameRect(&frame, x, y, PLACE_SIZE, PLACE_SIZE);
    UI_WriteProxyFrame(&frame, &state, sizeof(state));
    if (item.charges) UI_WriteCountBox(frame.number, item.charges);
}

static void WriteBag(edict_t *unit, float x, bool locked) {
    float const y = PACK_BOTTOM - PACK_HEIGHT;
    cstring_t const socket = Theme_String("CargoBackdrop", NULL);
    PackPanel(x, BAG_WIDTH);
    UI_WriteTextFrameSized(x, y + 0.015f, BAG_WIDTH, 0.014f, UI_GetString("INVENTORY"), title_color, FONT_JUSTIFYCENTER, 11);
    FOR_LOOP(i, G_BagSize(unit))
        PackPlace(unit, FIRST_BAG + i, x + 0.0135f + (float)(i % BAG_COLUMNS) * BAG_STEP,
                  y + 0.04f + (float)(i / BAG_COLUMNS) * BAG_STEP, socket, locked);
}

static void WriteDoll(edict_t *unit, float x, bool locked) {
    float const y = PACK_BOTTOM - PACK_HEIGHT;
    char line[256];
    PackPanel(x, DOLL_WIDTH);
    UI_WriteTextFrameSized(x + 0.045f, y + 0.015f, DOLL_WIDTH - 0.05f, 0.014f, G_HeroDisplayName(unit), COLOR32_WHITE,
                           FONT_JUSTIFYCENTER, 14);
    snprintf(line, sizeof(line), UI_GetString("INFOPANEL_LEVEL_CLASS"), (unsigned)MAX(1u, unit->unit_state->hero.level),
             G_UnitDisplayName(unit));
    UI_WriteTextFrameSized(x + 0.045f, y + 0.032f, DOLL_WIDTH - 0.05f, 0.012f, line, COLOR32_WHITE, FONT_JUSTIFYCENTER, 9);
    FOR_LOOP(i, WORN_SLOTS)
        PackPlace(unit, FIRST_WORN + i, x + worn_at[i].x, y + worn_at[i].y, Theme_String(worn_art[i], NULL), locked);
}

/* A row for each tier. Taken ones are lit, those a point can buy take a click, the rest are dark. */
static void WriteTalents(edict_t *unit, float x, bool locked) {
    uint32_t const tiers = G_TalentTiers(unit);
    float const y = PACK_BOTTOM - PACK_HEIGHT, step = MIN(0.035f, 0.19f / (float)MAX(tiers, 1)), size = MIN(PLACE_SIZE, step - 0.003f);
    inventory_t const *held = unit->inventory;
    char line[64], click[32], tooltip[1024], name[5] = { 0 };
    PackPanel(x, TALENTS_WIDTH);
    UI_WriteTextFrameSized(x, y + 0.015f, TALENTS_WIDTH, 0.014f, UI_GetString("TALENTS"), title_color, FONT_JUSTIFYCENTER, 14);
    snprintf(line, sizeof(line), "%u", held ? held->talent_points : 0u);
    UI_WriteTextFrameSized(x, y + 0.031f, TALENTS_WIDTH, 0.012f, line, COLOR32_WHITE, FONT_JUSTIFYCENTER, 9);
    FOR_LOOP(tier, tiers) FOR_LOOP(choice, TALENT_CHOICES) {
        uint32_t const code = G_TalentCode(unit, tier, choice);
        bool const taken = held && held->talents[tier] == choice + 1, open = !locked && G_TalentOpen(unit, tier);
        uiCommandButton_t state = { 0 };
        uiFrame_t frame = { .flags.type = FT_COMMANDBUTTON, .color = COLOR32_WHITE };
        if (!code) continue;
        memcpy(name, &code, 4);
        cstring_t const art = G_UIArtPath(FindConfigValue(name, STR_ART));
        if (taken || open) frame.tex.index = GI_ImageIndex(&gi, art);
        else {
            UI_SetDisabledIcon(&frame, art);
            frame.flagsvalue |= UIFRAME_DISABLED;
        }
        snprintf(click, sizeof(click), "talent %u %u", (unsigned)tier, (unsigned)choice);
        if (open) frame.onclick = click;
        cstring_t const about = FindConfigValue(name, STR_UBERTIP);
        UI_FormatTooltip("", G_ObjectName(code), about ? G_CleanTooltipString(about, 0) : NULL, 0, tooltip, sizeof(tooltip));
        frame.tooltip = tooltip;
        UI_SetFrameRect(&frame, x + TALENTS_WIDTH * 0.5f + ((float)choice - 1.0f) * 0.037f - size * 0.5f,
                        y + 0.046f + (float)tier * step, size, size);
        UI_WriteProxyFrame(&frame, &state, sizeof(state));
    }
}

/* The panels a unit has something for, from the right edge to the left; says whether it wrote any. */
bool UI_WritePack(edict_t *unit, bool locked) {
    float x = UI_BASE_WIDTH;
    if (!UI_PackOpen(ui_current_client, unit)) return false;
    if (G_BagSize(unit)) WriteBag(unit, x -= BAG_WIDTH, locked);
    if (G_CanWearItems(unit) && unit->unit_state) WriteDoll(unit, x -= DOLL_WIDTH, locked);
    if (G_TalentTiers(unit)) WriteTalents(unit, x -= TALENTS_WIDTH, locked);
    return true;
}
