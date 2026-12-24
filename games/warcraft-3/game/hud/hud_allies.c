/* hud_allies.c — Server-authored Warcraft III Alliance dialog. */
#include "hud_local.h"
#include "hud_window_state.h"
#include "../generated/alliance_dialog.h"
#include "../generated/alliance_slot.h"

#define ALLIES_MAX_TARGETS PLAYER_NEUTRAL_AGGRESSIVE
#define ALLIES_RACE_PREF_RANDOM 32 // common.j's RACE_PREF_RANDOM bit; jass.race_pref keeps it after a race is drawn

typedef struct {
    bool active;
    uint16_t alliances[MAX_PLAYERS];
    int32_t trade_gold[MAX_PLAYERS];
    int32_t trade_lumber[MAX_PLAYERS];
    bool allied_victory;
} alliesDraft_t;

/* Reforged 2.0's race icon beside each name (#567), from the Battle.net chat icon set: the score screen's race
 * portraits come from it framed, and only this set has a Random sibling. Indexed by playerRace_t; none is Random. */
static cstring_t const allies_race_icons[] = {
    "UI\\Widgets\\BattleNet\\chaticons\\tier2-random.blp",
    "UI\\Widgets\\BattleNet\\chaticons\\tier2-human.blp",
    "UI\\Widgets\\BattleNet\\chaticons\\tier2-orc.blp",
    "UI\\Widgets\\BattleNet\\chaticons\\tier2-undead.blp",
    "UI\\Widgets\\BattleNet\\chaticons\\tier2-nightelf.blp",
};

static AllianceSlot_t alliance_slots[ALLIES_MAX_TARGETS];
static frameDef_t *alliance_races[ALLIES_MAX_TARGETS]; /* each row's race icon, spawned beside its slot's frames */
static alliesDraft_t allies_drafts[MAX_PLAYERS];
static bool alliance_loaded;

static bool AlliesEnsureLoaded(void);

void UI_LoadHudAllies(void) {
    alliance_loaded = false;
    AlliesEnsureLoaded();
}

static bool AlliesDebugEnabled(void) {
    return atoi(gi.CvarString("ui_window_debug", "0")) != 0;
}

static cstring_t AlliesImageName(uint32_t image) {
    cstring_t value;
    if (image >= MAX_IMAGES) return UI_ImageKey(image);
    if (!image || !gi.GetConfigstring) return image ? "<unavailable>" : "<none>";
    value = gi.GetConfigstring(CS_IMAGES + image);
    return value && *value ? value : "<empty>";
}

static void AlliesDebugFdfBackdrop(cstring_t stage, cstring_t label, frameDef_t const *frame) {
    if (!AlliesDebugEnabled()) return;
    if (!frame) {
        fprintf(stderr, "WC3_ALLIES_UI server stage=%s backdrop=%s MISSING\n", stage, label);
        return;
    }
    fprintf(stderr,
            "WC3_ALLIES_UI server stage=%s backdrop=%s name=\"%s\" type=%u hidden=%u "
            "parent=\"%s\" size=(%.4f,%.4f) color=(%u,%u,%u,%u) alphaMode=%u "
            "bg=%u path=\"%s\" edge=%u path=\"%s\" cornerFlags=%u corner=%.4f "
            "bgSize=%.4f insets=(%.4f,%.4f,%.4f,%.4f) tile=%u blend=%u mirrored=%u decorate=%u\n",
            stage, label, frame->Name, (unsigned)frame->Type, (unsigned)frame->hidden,
            frame->Parent ? frame->Parent->Name : "<none>", frame->Width, frame->Height,
            (unsigned)frame->Color.r, (unsigned)frame->Color.g,
            (unsigned)frame->Color.b, (unsigned)frame->Color.a, (unsigned)frame->AlphaMode,
            (unsigned)frame->Backdrop.Background, AlliesImageName(frame->Backdrop.Background),
            (unsigned)frame->Backdrop.EdgeFile, AlliesImageName(frame->Backdrop.EdgeFile),
            (unsigned)frame->Backdrop.CornerFlags, frame->Backdrop.CornerSize,
            frame->Backdrop.BackgroundSize, frame->Backdrop.BackgroundInsets[0],
            frame->Backdrop.BackgroundInsets[1], frame->Backdrop.BackgroundInsets[2],
            frame->Backdrop.BackgroundInsets[3], (unsigned)frame->Backdrop.TileBackground,
            (unsigned)frame->Backdrop.BlendAll, (unsigned)frame->Backdrop.Mirrored,
            (unsigned)frame->DecorateFileNames);
}

static void AlliesDebugWireBackdrop(frameDef_t const *frame) {
    uint8_t typedata[256] = { 0 };
    UINAME textbuf = { 0 };
    uiFrame_t wire;
    uiBackdrop_t const *bd;

    if (!AlliesDebugEnabled() || !frame) return;
    if (!UI_BuildFrameForWrite(frame, &wire, typedata, sizeof(typedata), textbuf, sizeof(textbuf))) {
        fprintf(stderr, "WC3_ALLIES_UI server stage=wire backdrop=AllianceBackdrop BUILD_FAILED\n");
        return;
    }
    if (wire.buffer.size < sizeof(uiBackdrop_t) || !wire.buffer.data) {
        fprintf(stderr,
                "WC3_ALLIES_UI server stage=wire backdrop=AllianceBackdrop INVALID_BUFFER size=%u\n",
                (unsigned)wire.buffer.size);
        return;
    }
    bd = wire.buffer.data;
    fprintf(stderr,
            "WC3_ALLIES_UI server stage=wire backdrop=AllianceBackdrop type=%u size=(%.4f,%.4f) "
            "color=(%u,%u,%u,%u) bg=%u path=\"%s\" edge=%u path=\"%s\" "
            "cornerFlags=%d corner=%.4f bgSize=%.4f insets=(%.4f,%.4f,%.4f,%.4f) "
            "tile=%u opaque=%u mirrored=%u\n",
            (unsigned)wire.flags.type, wire.size.width, wire.size.height,
            (unsigned)wire.color.r, (unsigned)wire.color.g,
            (unsigned)wire.color.b, (unsigned)wire.color.a,
            (unsigned)bd->Background, AlliesImageName(bd->Background),
            (unsigned)bd->EdgeFile, AlliesImageName(bd->EdgeFile),
            (int)bd->CornerFlags, bd->CornerSize, bd->BackgroundSize,
            bd->BackgroundInsets[0], bd->BackgroundInsets[1],
            bd->BackgroundInsets[2], bd->BackgroundInsets[3],
            (unsigned)bd->TileBackground, (unsigned)bd->Opaque, (unsigned)bd->Mirrored);
}

static bool AlliesTargetAvailable(uint32_t viewer, uint32_t target) {
    if (target >= PLAYER_NEUTRAL_AGGRESSIVE || target == viewer) return false;
    if (level.mapinfo) return level.mapinfo->players[target].used;
    gameClient_t *client = G_GetPlayerClientByNumber(target);
    return client && client->ps.number == target && client->ps.name && *client->ps.name;
}

static gameClient_t *AlliesTargetClient(uint32_t target) {
    gameClient_t *client = G_GetPlayerClientByNumber(target);
    return client && client->ps.number == target ? client : NULL;
}

/* Whether the map flags lock Ally, Share Vision and Allied Victory: Lock Teams (MAP_LOCK_ALLIANCE_CHANGES) or a map
 * that hides alliance changes. */
static bool AlliesLocked(void) {
    return level.setup.map_flags & (WC3_MAP_LOCK_ALLIANCE_CHANGES | WC3_MAP_ALLIANCE_CHANGES_HIDDEN);
}

/* Share Units stays open under Lock Teams toward a player this one allies: 1.29.2's dialog greys Ally, Share Vision
 * and Allied Victory there but still lets a teammate share units (measured, docs/games/warcraft-3/lobby-options.md).
 * The dialog used to refuse every change under the lock. */
static bool AlliesCanShareUnits(uint32_t player, uint32_t target) {
    if (level.setup.map_flags & WC3_MAP_ALLIANCE_CHANGES_HIDDEN) return false;
    return !AlliesLocked() || (level.alliances[player][target] & (1u << ALLIANCE_PASSIVE));
}

static void AlliesSetSlotPosition(AllianceSlot_t *slot, uint32_t row) {
    frameDef_t *root = slot ? slot->AllianceSlot : NULL;
    if (!root || !hud.allies.PlayersHeader) return;
    memset(&root->Points, 0, sizeof(root->Points));
    root->AnyPointsSet = true;
    UI_SetPoint(root, FRAMEPOINT_TOPLEFT, hud.allies.PlayersHeader, FRAMEPOINT_BOTTOMLEFT,
                -0.015f, -0.004f - row * root->Height);
}

/* AllianceDialog.fdf leaves AllianceBackdrop with zero explicit Width/Height.
 * The local FDF renderer can resolve its authored parent-relative layout, but
 * the generic server-authored window path received no usable span and therefore
 * reconstructed a 0x0 rectangle. Pin both corners to the dialog explicitly so
 * the wire layout resolves the backdrop to the full AllianceDialog bounds. */
static void AlliesPinBackdropToDialog(void) {
    frameDef_t *backdrop = hud.allies.AllianceBackdrop;
    frameDef_t *dialog = hud.allies.AllianceDialog;

    if (!backdrop || !dialog || backdrop->Type != FT_BACKDROP) return;
    memset(&backdrop->Points, 0, sizeof(backdrop->Points));
    backdrop->AnyPointsSet = true;
    UI_SetPoint(backdrop, FRAMEPOINT_TOPLEFT, dialog, FRAMEPOINT_TOPLEFT, 0.0f, 0.0f);
    UI_SetPoint(backdrop, FRAMEPOINT_BOTTOMRIGHT, dialog, FRAMEPOINT_BOTTOMRIGHT, 0.0f, 0.0f);
    UI_SetHidden(backdrop, false);
    if (AlliesDebugEnabled()) {
        fprintf(stderr,
                "WC3_ALLIES_UI server stage=pin_backdrop parent=\"%s\" "
                "top_left=%u bottom_right=%u size=(%.4f,%.4f)\n",
                dialog->Name,
                (unsigned)(backdrop->Points.x[FPP_MIN].used && backdrop->Points.y[FPP_MAX].used),
                (unsigned)(backdrop->Points.x[FPP_MAX].used && backdrop->Points.y[FPP_MIN].used),
                backdrop->Width, backdrop->Height);
    }
}

static bool AlliesEnsureLoaded(void) {
    AllianceSlot_t slot_template;

    if (alliance_loaded) return hud.allies.AllianceDialog != NULL;
    alliance_loaded = true;
    if (!AllianceDialog_Load(&hud.allies) || !AllianceSlot_Load(&slot_template)) {
        if (AlliesDebugEnabled())
            fprintf(stderr, "WC3_ALLIES_UI server stage=load AllianceDialog/AllianceSlot failed\n");
        return false;
    }
    if (AlliesDebugEnabled()) {
        fprintf(stderr,
                "WC3_ALLIES_UI server stage=load dialog=\"%s\" type=%u hidden=%u size=(%.4f,%.4f) "
                "backdrop_ptr=%p slot_template=\"%s\"\n",
                hud.allies.AllianceDialog ? hud.allies.AllianceDialog->Name : "<missing>",
                hud.allies.AllianceDialog ? (unsigned)hud.allies.AllianceDialog->Type : 0u,
                hud.allies.AllianceDialog ? (unsigned)hud.allies.AllianceDialog->hidden : 0u,
                hud.allies.AllianceDialog ? hud.allies.AllianceDialog->Width : 0.0f,
                hud.allies.AllianceDialog ? hud.allies.AllianceDialog->Height : 0.0f,
                (void *)hud.allies.AllianceBackdrop,
                slot_template.AllianceSlot ? slot_template.AllianceSlot->Name : "<missing>");
    }

    UI_CenterFrame(hud.allies.AllianceDialog);
    AlliesPinBackdropToDialog();
    /* TODO: the stock AllianceSlot stride fits eleven other players above Allied
     * Victory, but a 1.29 map has up to 23; their rows need the retail
     * AllianceDialogScrollBar over a frame-rows list (as hud_quests.c scrolls
     * its quests), which this dialog does not build yet. Until it does, the
     * bar stays hidden: its unbound control tree would only draw orphan
     * arrow and thumb controls. */
    {
        frameDef_t *scrollbar = UI_FindFrameNear(hud.allies.AllianceDialog, "AllianceDialogScrollBar");
        if (scrollbar) UI_SetHidden(scrollbar, true);
    }
    UI_SetOnClick(hud.allies.AllianceAcceptButton,
                  UI_WINDOW_CLOSE_COMMAND_PREFIX "allies_accept");
    UI_SetOnClick(hud.allies.AllianceCancelButton,
                  UI_WINDOW_CLOSE_COMMAND_PREFIX "allies_cancel");
    /* TODO: F11 over the open dialog is not measured (it needs a second human player in 1.29.2); Help calls it a toggle
     * like the other three, so it closes the dialog, and as Escape does it accepts nothing. */
    UI_SetWindowKey(hud.allies.AllianceDialog, HUD_KEY_F11, UI_WINDOW_CLOSE_COMMAND_PREFIX "allies_cancel");

    FOR_LOOP(i, ALLIES_MAX_TARGETS) {
        frameDef_t *root = UI_CloneFrameTree(slot_template.AllianceSlot, hud.allies.AllianceDialog);
        if (!root || !AllianceSlot_Bind(&alliance_slots[i], root) || !(alliance_races[i] = UI_Spawn(FT_TEXTURE, root)))
            return false;
        /* AllianceSlot.fdf has no race frame: an icon as tall as the colour square with its border closes the name
         * column, before Ally. A chat icon's portrait is the opaque 36x36 texels at (0,14) of its 64x64 texture; the
         * rest is transparent. */
        UI_SetSize(alliance_races[i], 0.020f, 0.020f);
        UI_SetPoint(alliance_races[i], FRAMEPOINT_RIGHT, alliance_slots[i].AllyCheckBox, FRAMEPOINT_LEFT, -0.008f, 0.0f);
        alliance_races[i]->Texture.TexCoord = (box2_t){ { 0.0f, 0.21875f }, { 0.5625f, 0.78125f } };
        /* The client paints a plain texture before every backdrop, so the icon sat under AllianceBackdrop's
         * translucent fill at a third of its brightness and read as a disabled control (#1347): paint it over. */
        alliance_races[i]->ui_flags |= UIFLAG_TEXTURE_OVERLAY;
        AlliesSetSlotPosition(&alliance_slots[i], i);
        UI_SetHidden(root, true);
    }
    return true;
}

static alliesDraft_t *AlliesDraft(edict_t *ent) {
    uint32_t player;
    if (!ent || !ent->client) return NULL;
    player = ent->client->ps.number;
    return player < MAX_PLAYERS ? &allies_drafts[player] : NULL;
}

static void AlliesBeginDraft(edict_t *ent) {
    alliesDraft_t *draft = AlliesDraft(ent);
    uint32_t player;
    if (!draft) return;
    player = ent->client->ps.number;
    memset(draft, 0, sizeof(*draft));
    draft->active = true;
    memcpy(draft->alliances, level.alliances[player], sizeof(draft->alliances));
    draft->allied_victory = ent->client->ps.stats[PLAYERSTATE_ALLIED_VICTORY] != 0;
}

/* The stock Units checkbox represents whether unit control is granted at all.
 * A map script can also grant advanced control independently, so a user turning
 * Units off must revoke both control bits in the staged alliance matrix. */
/* Fix (#2931): the Ally box switches the five flags of an ally together, as the one ally action 1.29.2 writes to a
 * replay does (0x50, bits 0-4). It set ALLIANCE_PASSIVE alone, and a player only passive to is neutral to spells. */
#define ALLIES_ALLY_FLAGS ((1u << (ALLIANCE_SHARED_SPELLS + 1)) - 1) // alliance bits 0-4: passive, help request and
                                                                     // response, shared experience, shared spells

static uint16_t AlliesToggleDraftAlliance(uint16_t mask, PLAYERALLIANCE type) {
    uint16_t const passive = (uint16_t)(1u << ALLIANCE_PASSIVE);
    uint16_t const vision = (uint16_t)(1u << ALLIANCE_SHARED_VISION);
    uint16_t const basic = (uint16_t)(1u << ALLIANCE_SHARED_CONTROL);
    uint16_t const advanced = (uint16_t)(1u << ALLIANCE_SHARED_ADVANCED_CONTROL);

    if (type == ALLIANCE_SHARED_CONTROL) {
        if (mask & (basic | advanced)) return mask & (uint16_t)~(basic | advanced);
        return mask | basic | passive | vision;
    }
    if (type == ALLIANCE_PASSIVE)
        mask = mask & passive ? mask & (uint16_t)~ALLIES_ALLY_FLAGS : mask | (uint16_t)ALLIES_ALLY_FLAGS;
    else
        mask ^= (uint16_t)(1u << type);
    if ((type == ALLIANCE_PASSIVE || type == ALLIANCE_SHARED_VISION) &&
        !(mask & (uint16_t)(1u << type)))
        mask &= (uint16_t)~(basic | advanced);
    return mask;
}

static void AlliesSetCheckBox(frameDef_t *frame, bool checked, bool enabled, cstring_t command) {
    if (!frame) return;
    frame->CheckBox.Checked = checked;
    if (enabled && command) UI_SetOnClick(frame, "%s", command);
    else UI_SetOnClick(frame, "");
}

static int32_t AlliesTradeStep(bool large) {
    int32_t const small_inc = (int32_t)game.constants.tradingIncSmall;
    int32_t const large_inc = (int32_t)game.constants.tradingIncLarge;
    if (small_inc <= 0) return 0;
    return large && large_inc > 0 ? large_inc : small_inc;
}

static bool AlliesCanTradeWith(uint32_t player, uint32_t target, alliesDraft_t const *draft) {
    if (AlliesTradeStep(false) <= 0 || !draft || player >= MAX_PLAYERS || target >= PLAYER_NEUTRAL_AGGRESSIVE)
        return false;
    return (draft->alliances[target] & (1u << ALLIANCE_PASSIVE)) != 0 &&
           (level.alliances[target][player] & (1u << ALLIANCE_PASSIVE)) != 0;
}

static int32_t AlliesStagedTotal(int32_t const amounts[MAX_PLAYERS]) {
    int32_t total = 0;
    FOR_LOOP(i, PLAYER_NEUTRAL_AGGRESSIVE) total += MAX(0, amounts[i]);
    return total;
}

static void AlliesSetTradeControl(frameDef_t *backdrop, frameDef_t *text, int32_t staged,
                                  bool can_trade, uint32_t target, cstring_t resource) {
    char command[64];
    UI_SetHidden(backdrop, !can_trade);
    if (text) UI_SetText(text, staged > 0 ? "%d" : "", (int)staged);
    if (can_trade) {
        snprintf(command, sizeof(command), "allies_trade %u %s", (unsigned)target, resource);
        UI_SetOnClick(backdrop, "%s", command);
    } else {
        UI_SetOnClick(backdrop, "");
    }
}

/* The race a row shows. A player who picked Random shows Random to everyone it is not allied with, for the whole
 * game: the drawn race is what scouting finds out, and keeping it off the wire is what keeps it secret (#567). A race
 * past the four (none drawn, a map's custom race slot) shows no icon. */
static cstring_t AlliesRaceIcon(uint32_t viewer, gameClient_t const *target) {
    bool const ally = level.alliances[target->ps.number][viewer] & (1u << ALLIANCE_PASSIVE);
    uint32_t const race = target->ps.race;
    if (!ally && target->jass.race_pref & ALLIES_RACE_PREF_RANDOM) return allies_race_icons[kPlayerRaceNone];
    return race > kPlayerRaceNone && race <= kPlayerRaceNightElf ? allies_race_icons[race] : NULL;
}

static void AlliesPopulateSlot(AllianceSlot_t *slot, uint32_t viewer, uint32_t target,
                               alliesDraft_t const *draft, bool controls_visible,
                               bool controls_enabled) {
    gameClient_t *target_client = AlliesTargetClient(target);
    uint32_t const mask = draft->alliances[target];
    bool const can_trade = AlliesCanTradeWith(viewer, target, draft);
    char color_art[MAX_PATHLEN];
    char command[64];
    cstring_t name = target_client && target_client->jass.name[0]
        ? target_client->jass.name
        : target_client && target_client->ps.name ? target_client->ps.name : "";
    uint32_t color = target_client ? target_client->ps.color : target;
    frameDef_t *race = alliance_races[slot - alliance_slots];
    cstring_t icon = target_client ? AlliesRaceIcon(viewer, target_client) : NULL;

    UI_SetHidden(slot->AllianceSlot, false);
    UI_SetText(slot->PlayerNameLabel, "%s", name);
    UI_SetHidden(race, !icon);
    if (icon) UI_SetTexture(race, icon, false);
    snprintf(color_art, sizeof(color_art), "ReplaceableTextures\\TeamColor\\TeamColor%02u.blp",
             (unsigned)color);
    slot->ColorBackdrop->Backdrop.Background = UI_LoadTexture(color_art, false);
    slot->ColorBackdrop->Backdrop.BlendAll = true;

    UI_SetHidden(slot->AllyCheckBox, !controls_visible);
    UI_SetHidden(slot->VisionCheckBox, !controls_visible);
    UI_SetHidden(slot->UnitsCheckBox, !controls_visible);

    snprintf(command, sizeof(command), "allies_toggle %u %u", (unsigned)target,
             (unsigned)ALLIANCE_PASSIVE);
    AlliesSetCheckBox(slot->AllyCheckBox, (mask & (1u << ALLIANCE_PASSIVE)) != 0,
                      controls_enabled, command);
    snprintf(command, sizeof(command), "allies_toggle %u %u", (unsigned)target,
             (unsigned)ALLIANCE_SHARED_VISION);
    AlliesSetCheckBox(slot->VisionCheckBox, (mask & (1u << ALLIANCE_SHARED_VISION)) != 0,
                      controls_enabled, command);
    snprintf(command, sizeof(command), "allies_toggle %u %u", (unsigned)target,
             (unsigned)ALLIANCE_SHARED_CONTROL);
    AlliesSetCheckBox(slot->UnitsCheckBox, (mask & ((1u << ALLIANCE_SHARED_CONTROL) |
                                                      (1u << ALLIANCE_SHARED_ADVANCED_CONTROL))) != 0,
                      controls_visible && AlliesCanShareUnits(viewer, target), command);

    AlliesSetTradeControl(slot->GoldBackdrop, slot->GoldText, draft->trade_gold[target],
                          can_trade, target, "gold");
    AlliesSetTradeControl(slot->LumberBackdrop, slot->LumberText, draft->trade_lumber[target],
                          can_trade, target, "lumber");
}

static void AlliesWriteDraft(edict_t *ent) {
    alliesDraft_t *draft = AlliesDraft(ent);
    uint32_t const player = ent->client->ps.number;
    bool const hidden = (level.setup.map_flags & WC3_MAP_ALLIANCE_CHANGES_HIDDEN) != 0;
    bool const locked = (level.setup.map_flags & WC3_MAP_LOCK_ALLIANCE_CHANGES) != 0;
    bool const trading_enabled = AlliesTradeStep(false) > 0;
    uint32_t row = 0;

    if (!draft || !draft->active || !AlliesEnsureLoaded()) return;

    UI_SetHidden(hud.allies.AllyHeader, hidden);
    UI_SetHidden(hud.allies.VisionHeader, hidden);
    UI_SetHidden(hud.allies.UnitsHeader, hidden);
    UI_SetHidden(hud.allies.ResourceTradingTitle, !trading_enabled);
    UI_SetHidden(hud.allies.GoldHeader, !trading_enabled);
    UI_SetHidden(hud.allies.LumberHeader, !trading_enabled);
    UI_SetHidden(hud.allies.AlliedVictoryCheckBox, hidden);
    UI_SetHidden(hud.allies.AlliedVictoryLabel, hidden);
    AlliesSetCheckBox(hud.allies.AlliedVictoryCheckBox, draft->allied_victory,
                      !hidden && !locked, "allies_toggle_victory");

    FOR_LOOP(i, ALLIES_MAX_TARGETS) UI_SetHidden(alliance_slots[i].AllianceSlot, true);
    FOR_LOOP(target, PLAYER_NEUTRAL_AGGRESSIVE) {
        if (!AlliesTargetAvailable(player, target) || row >= ALLIES_MAX_TARGETS) continue;
        AlliesSetSlotPosition(&alliance_slots[row], row);
        AlliesPopulateSlot(&alliance_slots[row], player, target, draft, !hidden, !hidden && !locked);
        row++;
    }

    UI_SetCurrentClient(ent->client);
    if (AlliesDebugEnabled()) {
        fprintf(stderr,
                "WC3_ALLIES_UI server stage=write player=%u rows=%u map_flags=%08x dialog_hidden=%u backdrop_hidden=%u\n",
                (unsigned)player, (unsigned)row, (unsigned)level.setup.map_flags,
                hud.allies.AllianceDialog ? (unsigned)hud.allies.AllianceDialog->hidden : 0u,
                hud.allies.AllianceBackdrop ? (unsigned)hud.allies.AllianceBackdrop->hidden : 0u);
        AlliesDebugFdfBackdrop("write", "AllianceBackdrop", hud.allies.AllianceBackdrop);
        AlliesDebugWireBackdrop(hud.allies.AllianceBackdrop);
    }
    UI_WriteWindow(ent, hud.allies.AllianceDialog, &MAKE(uiWindowDef_t,
        .id = BZ_WC3_WINDOW_ALLIES,
        .class_id = BZ_WC3_WINDOW_ALLIES,
        .flags = UI_WINDOW_MOVABLE | UI_WINDOW_MODAL | UI_WINDOW_UNIQUE | UI_WINDOW_NO_PAUSE));
    UI_SetCurrentClient(NULL);
}

/* Fix (#1873): the dialog opens only where the top bar's Allies button is live (hud_console.c): 1.29.2's F11 does
 * nothing in a single-player game, whose button is greyed, and opened the dialog here all the same. */
void UI_ShowAllies(edict_t *ent) {
    if (!ent || !ent->client || !ent->client->connected) return;
    if (G_IsSinglePlayer() || ent->client->ps.stats[PLAYERSTATE_OBSERVER]) return;
    AlliesBeginDraft(ent);
    UI_SetCurrentClient(ent->client);
    if (!AlliesEnsureLoaded()) { UI_SetCurrentClient(NULL); return; }
    UI_SetCurrentClient(NULL);
    AlliesWriteDraft(ent);
}

void UI_AlliesToggle(edict_t *ent, uint32_t target, PLAYERALLIANCE type) {
    alliesDraft_t *draft = AlliesDraft(ent);
    uint32_t const player = ent && ent->client ? ent->client->ps.number : MAX_PLAYERS;

    if (!draft || !draft->active || player >= MAX_PLAYERS || !AlliesTargetAvailable(player, target)) return;
    if (type != ALLIANCE_PASSIVE && type != ALLIANCE_SHARED_VISION && type != ALLIANCE_SHARED_CONTROL) return;
    if (type == ALLIANCE_SHARED_CONTROL ? !AlliesCanShareUnits(player, target) : AlliesLocked()) return;

    draft->alliances[target] = AlliesToggleDraftAlliance(draft->alliances[target], type);
    if (!(draft->alliances[target] & (1u << ALLIANCE_PASSIVE))) {
        draft->trade_gold[target] = 0;
        draft->trade_lumber[target] = 0;
    }
    AlliesWriteDraft(ent);
}

void UI_AlliesTrade(edict_t *ent, uint32_t target, bool is_lumber, bool large) {
    alliesDraft_t *draft = AlliesDraft(ent);
    uint32_t const player = ent && ent->client ? ent->client->ps.number : MAX_PLAYERS;
    int32_t const step = AlliesTradeStep(large);
    int32_t *amounts;
    int32_t balance, available, add;

    if (!draft || !draft->active || step <= 0 || player >= MAX_PLAYERS ||
        !AlliesTargetAvailable(player, target) || !AlliesCanTradeWith(player, target, draft)) return;
    amounts = is_lumber ? draft->trade_lumber : draft->trade_gold;
    balance = (int32_t)ent->client->ps.stats[is_lumber ? PLAYERSTATE_RESOURCE_LUMBER : PLAYERSTATE_RESOURCE_GOLD];
    available = MAX(0, balance - AlliesStagedTotal(amounts));
    add = MIN(step, available);
    if (add <= 0) return;
    amounts[target] += add;
    AlliesWriteDraft(ent);
}

static void AlliesCommitTradeResource(edict_t *sender_ent, gameClient_t *target_client,
                                      uint32_t resource_state, int32_t staged) {
    int32_t const balance = (int32_t)sender_ent->client->ps.stats[resource_state];
    int32_t const transfer = MIN(staged, MAX(0, balance));
    if (transfer <= 0) return;
    G_AddResource(&sender_ent->client->ps, resource_state, -transfer);
    G_AddResource(&target_client->ps, resource_state, transfer);
    G_MarkMultiboardPlayerDirty(sender_ent->client->ps.number);
    G_MarkMultiboardPlayerDirty(target_client->ps.number);
    G_RefreshResourceBar(sender_ent);
    G_RefreshResourceBar(G_GetPlayerEntityByNumber(target_client->ps.number));
}

void UI_AlliesToggleVictory(edict_t *ent) {
    alliesDraft_t *draft = AlliesDraft(ent);
    if (!draft || !draft->active || AlliesLocked()) return;
    draft->allied_victory = !draft->allied_victory;
    AlliesWriteDraft(ent);
}

void UI_AlliesAccept(edict_t *ent) {
    alliesDraft_t *draft = AlliesDraft(ent);
    uint32_t const player = ent && ent->client ? ent->client->ps.number : MAX_PLAYERS;

    if (!draft || !draft->active || player >= MAX_PLAYERS) return;
    FOR_LOOP(target, PLAYER_NEUTRAL_AGGRESSIVE) {
        gameClient_t *target_client;
        if (!AlliesTargetAvailable(player, target)) continue;
        target_client = AlliesTargetClient(target);
        if (!target_client) continue;
        PLAYERALLIANCE const types[] = {
            ALLIANCE_PASSIVE, ALLIANCE_HELP_REQUEST, ALLIANCE_HELP_RESPONSE, ALLIANCE_SHARED_XP,
            ALLIANCE_SHARED_SPELLS, ALLIANCE_SHARED_VISION, ALLIANCE_SHARED_CONTROL, ALLIANCE_SHARED_ADVANCED_CONTROL,
        };
        FOR_LOOP(i, sizeof(types) / sizeof(types[0])) {
            PLAYERALLIANCE const type = types[i];
            bool const value = (draft->alliances[target] & (1u << type)) != 0;
            bool const units = type == ALLIANCE_SHARED_CONTROL || type == ALLIANCE_SHARED_ADVANCED_CONTROL;
            if (units ? !AlliesCanShareUnits(player, target) : AlliesLocked()) continue; /* only Share Units */
            if (!!G_GetPlayerAlliance(&ent->client->ps, &target_client->ps, type) != value)
                G_SetPlayerAlliance(&ent->client->ps, &target_client->ps, type, value);
        }
    }
    if (!AlliesLocked()) ent->client->ps.stats[PLAYERSTATE_ALLIED_VICTORY] = draft->allied_victory ? 1 : 0;
    if (AlliesTradeStep(false) > 0) {
        FOR_LOOP(target, PLAYER_NEUTRAL_AGGRESSIVE) {
            gameClient_t *target_client;
            if (draft->trade_gold[target] <= 0 && draft->trade_lumber[target] <= 0) continue;
            if (!AlliesTargetAvailable(player, target)) continue;
            target_client = AlliesTargetClient(target);
            if (!target_client) continue;
            if (!G_GetPlayerAlliance(&ent->client->ps, &target_client->ps, ALLIANCE_PASSIVE) ||
                !G_GetPlayerAlliance(&target_client->ps, &ent->client->ps, ALLIANCE_PASSIVE)) continue;
            AlliesCommitTradeResource(ent, target_client, PLAYERSTATE_RESOURCE_GOLD, draft->trade_gold[target]);
            AlliesCommitTradeResource(ent, target_client, PLAYERSTATE_RESOURCE_LUMBER, draft->trade_lumber[target]);
        }
    }
    draft->active = false;
}

void UI_AlliesCancel(edict_t *ent) {
    alliesDraft_t *draft = AlliesDraft(ent);
    if (draft) draft->active = false;
}

#ifdef BZ_TESTS
#include "shared/test.h"

TEST(wc3_allies, units_checkbox_revokes_basic_and_advanced_control) {
    uint16_t const passive = (uint16_t)(1u << ALLIANCE_PASSIVE);
    uint16_t const vision = (uint16_t)(1u << ALLIANCE_SHARED_VISION);
    uint16_t const basic = (uint16_t)(1u << ALLIANCE_SHARED_CONTROL);
    uint16_t const advanced = (uint16_t)(1u << ALLIANCE_SHARED_ADVANCED_CONTROL);
    uint16_t mask = passive | vision | basic | advanced;

    mask = AlliesToggleDraftAlliance(mask, ALLIANCE_SHARED_CONTROL);
    T_EQ(mask, passive | vision);
    mask = AlliesToggleDraftAlliance(mask, ALLIANCE_SHARED_CONTROL);
    T_EQ(mask, passive | vision | basic);
    mask = AlliesToggleDraftAlliance(passive | vision | advanced, ALLIANCE_SHARED_CONTROL);
    T_EQ(mask, passive | vision);
    mask = AlliesToggleDraftAlliance(passive | vision | basic, ALLIANCE_SHARED_CONTROL);
    T_EQ(mask, passive | vision);
}

TEST(wc3_allies, removing_alliance_or_vision_revokes_both_control_levels) {
    uint16_t const passive = (uint16_t)(1u << ALLIANCE_PASSIVE);
    uint16_t const vision = (uint16_t)(1u << ALLIANCE_SHARED_VISION);
    uint16_t const basic = (uint16_t)(1u << ALLIANCE_SHARED_CONTROL);
    uint16_t const advanced = (uint16_t)(1u << ALLIANCE_SHARED_ADVANCED_CONTROL);
    uint16_t const both = passive | vision | basic | advanced;

    T_EQ(AlliesToggleDraftAlliance(both, ALLIANCE_PASSIVE), vision);
    T_EQ(AlliesToggleDraftAlliance(both, ALLIANCE_SHARED_VISION), passive);
    T_EQ(AlliesToggleDraftAlliance(passive | vision, ALLIANCE_PASSIVE), vision);
    T_EQ(AlliesToggleDraftAlliance(passive | vision, ALLIANCE_SHARED_VISION), passive);
}

/* Ticking Ally makes a friend for spells too, which ALLIANCE_PASSIVE alone does not (#2931); unticking takes it all. */
TEST(wc3_allies, the_ally_box_switches_every_ally_flag) {
    uint16_t const vision = (uint16_t)(1u << ALLIANCE_SHARED_VISION);

    T_EQ(AlliesToggleDraftAlliance(vision, ALLIANCE_PASSIVE), vision | 0x1F);
    T_EQ(AlliesToggleDraftAlliance(vision | 0x1F, ALLIANCE_PASSIVE), vision);
}
#endif
