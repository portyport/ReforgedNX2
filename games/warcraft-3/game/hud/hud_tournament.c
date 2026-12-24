/* Native observer controls. The unit shortcut layer belongs to the viewer,
 * separate from a custom map's leaderboard, multiboard and timer dialogs. */
#include "hud_local.h"
#include "hud_unit_art.h"
#include "../g_tournament.h"

/* A cell's bounds in the HUD canvas, with optional action, its key and text styling. */
typedef struct {
    float x, y, w, h;
    cstring_t command;
    uint32_t size;
    bool centered;
    uint8_t key;
} tvCell_t;

static color32_t const tv_gold = {255, 215, 120, 255};
static color32_t const tv_mint = {128, 237, 191, 255};
static color32_t const tv_muted = {190, 207, 220, 255};
static color32_t const tv_red = {255, 112, 112, 255};
static cstring_t const tv_races[] = { "-", "Human", "Orc", "Undead", "Night Elf" };
/* A board's key is its title's first letter (issue #1262): S, H, P, A, T, C, letters no observer key binds. */
static cstring_t const tv_titles[] = { "Close", "Stats", "Heroes", "Production", "Army", "Trends", "Cinema" };
/* The Stats board's upkeep by tier (G_GetPlayerUpkeepTier), a word and a colour, as the resource bar names it. */
static struct { cstring_t word; color32_t const *color; } const tv_upkeep[] = {
    { "None", &tv_mint }, { "Low", &tv_gold }, { "High", &tv_red }
};

/* All numeric cells cut at their column boundary, even with custom map resource caps. */
static void tv_label(tvCell_t cell, cstring_t text, color32_t color) {
    uiFrame_t frame = { .flags.type = FT_STRING, .text = text, .color = color, .onclick = cell.command,
                        .hotkey = cell.key };
    uiLabel_t label = { .textalignx = cell.centered ? FONT_JUSTIFYCENTER : FONT_JUSTIFYLEFT,
                        .textaligny = FONT_JUSTIFYMIDDLE, .flags = UILABEL_CUT_AT_WRAP };
    label.font = GI_FontIndex(&gi, "Fonts\\FRIZQT__.TTF", cell.size ? cell.size : HUD_FONT_SIZE);
    UI_SetFrameRect(&frame, cell.x, cell.y, cell.w, cell.h);
    UI_WriteProxyFrame(&frame, &label, sizeof(label));
}

static void tv_box(tvCell_t cell, uint8_t opacity) {
    uiFrame_t frame = { .flags.type = FT_TEXTURE, .flags.alphaMode = BLEND_MODE_BLEND,
                        .color = {0, 0, 0, opacity} };
    frame.tex.index = GI_ImageIndex(&gi, "Textures\\Black32.blp");
    UI_SetFrameRect(&frame, cell.x, cell.y, cell.w, cell.h);
    UI_WriteProxyFrame(&frame, NULL, 0);
}

static cstring_t tv_name(gameClient_t const *client) {
    if (client->jass.name[0]) return client->jass.name;
    return client->ps.name && *client->ps.name ? client->ps.name : "Player";
}

/* A swatch, never colour alone. The readable name is also the vision selector on the Stats tab. */
static void tv_player(tvCell_t cell, gameClient_t const *client, bool selected) {
    char art[96];
    snprintf(art, sizeof(art), "ReplaceableTextures\\TeamColor\\TeamColor%02u.blp", client->ps.color);
    UI_WriteTextureFrame(cell.x, cell.y + 0.004f, 0.004f, cell.h - 0.008f, art);
    cell.x += 0.009f;
    cell.w -= 0.01f;
    tv_label(cell, tv_name(client), selected ? tv_gold : COLOR32_WHITE);
}

/* A board's key toggles it: the open board's key closes it, any other opens that board. */
static void tv_toggle(tournamentView_t const *view, uint32_t panel, string_t out, uint32_t size) {
    snprintf(out, size, "tournament %s", tournament_tabs[view->panel == panel ? TV_CLOSED : panel]);
}

/* The collapsed bar and Cinema draw no tabs, yet every board's key works there: a frame of no size carries each,
 * which the client's key dispatch finds (SCR_LayoutKeyEvent) and neither a click nor the gamepad can reach. */
static void tv_keys(tournamentView_t const *view) {
    for (uint32_t i = 1; i < TV_COUNT; i++) {
        char command[40];
        tv_toggle(view, i, command, sizeof(command));
        uiFrame_t frame = { .flags.type = FT_SIMPLEFRAME, .onclick = command, .hotkey = tv_titles[i][0] };
        UI_SetFrameRect(&frame, 0, 0, 0, 0);
        UI_WriteProxyFrame(&frame, NULL, 0);
    }
}

static void tv_clock(tvCell_t cell) {
    uint32_t second = G_TournamentSeconds();
    char text[24];
    snprintf(text, sizeof(text), "%02u:%02u", second / 60, second % 60);
    tv_label(cell, text, tv_gold);
}

/* Two banks of four leave the action in the middle clear for a projector.
 * The caption names the subject even when the map has no heroes. */
static void tv_cinema(tournamentView_t const *view, gameClient_t **players, uint32_t count) {
    char text[2 * MAX_PATHLEN + sizeof("   vs   ")];
    uint32_t split = (count + 1) / 2;
    FOR_LOOP(i, count) {
        gameClient_t *client = players[i];
        uint32_t id = client->ps.number + 1;
        bool active = view->focus == id || view->rival == id;
        /* Reserve the upper-right corner for a custom map's wave counter and boards. */
        float x = i < split ? 0.008f : 0.58f, y = 0.588f - (split - i % split) * 0.028f;
        tv_box((tvCell_t){x, y, 0.212f, 0.027f}, active ? 239 : 182);
        tv_player((tvCell_t){x + 0.004f, y, 0.108f, 0.027f, .size = 12}, client, active);
        snprintf(text, sizeof(text), "%d G", client->ps.stats[PLAYERSTATE_RESOURCE_GOLD]);
        tv_label((tvCell_t){x + 0.117f, y, 0.048f, 0.027f, .size = 11}, text, tv_gold);
        int32_t cap = G_GetEffectiveFoodCap(client);
        if (cap) snprintf(text, sizeof(text), "%d/%d", client->ps.stats[PLAYERSTATE_RESOURCE_FOOD_USED], cap);
        else snprintf(text, sizeof(text), "%d L", client->ps.stats[PLAYERSTATE_RESOURCE_LUMBER]);
        tv_label((tvCell_t){x + 0.167f, y, 0.044f, 0.027f}, text, tv_muted);
    }
    tv_box((tvCell_t){0.329f, 0.009f, 0.142f, 0.027f}, 214);
    tv_clock((tvCell_t){0.329f, 0.009f, 0.142f, 0.027f, .size = 15, .centered = true});
    if (view->best_of) {
        snprintf(text, sizeof(text), "%s    BO%u    %u - %u", view->title, view->best_of, view->left, view->right);
        tv_box((tvCell_t){0.225f, 0.037f, 0.35f, 0.025f}, 210);
        tv_label((tvCell_t){0.225f, 0.037f, 0.35f, 0.025f, .size = 12, .centered = true}, text, COLOR32_WHITE);
    }
    tv_box((tvCell_t){0.226f, 0.535f, 0.348f, 0.052f}, 211);
    cstring_t owner = view->focus ? tv_name(G_GetPlayerClientByNumber(view->focus - 1)) : "Waiting for units";
    if (!view->defense && view->rival && view->rival <= PLAYER_NEUTRAL_AGGRESSIVE)
        snprintf(text, sizeof(text), "%s   vs   %s", owner, tv_name(G_GetPlayerClientByNumber(view->rival - 1)));
    else snprintf(text, sizeof(text), "%s", owner);
    tv_label((tvCell_t){0.225f, 0.537f, 0.35f, 0.027f, .size = 16, .centered = true}, text, COLOR32_WHITE);
    tv_label((tvCell_t){0.226f, 0.563f, 0.348f, 0.022f, "tournament stats", 10, true},
             view->defense ? "LIVE   /   Defense" : view->rival ? "LIVE   /   Battle" : "LIVE   /   Player view", tv_gold);
}

static void tv_stats(gameClient_t *client, float y, tournamentView_t const *view) {
    tournamentPlayer_t *row = &tournament.players[client->ps.number];
    uint32_t seconds = G_TournamentSeconds();
    char text[32], command[48];
    snprintf(command, sizeof(command), "tournament vision %u", client->ps.number);
    tv_player((tvCell_t){0.016f, y, 0.115f, 0.023f, command}, client, view->vision == client->ps.number + 1u);
    uint32_t race = client->ps.race;
    tv_label((tvCell_t){0.132f, y, 0.065f, 0.023f}, tv_races[race <= kPlayerRaceNightElf ? race : 0], tv_muted);
    snprintf(text, sizeof(text), "%d", client->ps.stats[PLAYERSTATE_RESOURCE_GOLD]);
    tv_label((tvCell_t){0.2f, y, 0.051f, 0.023f}, text, tv_gold);
    snprintf(text, sizeof(text), "%d", client->ps.stats[PLAYERSTATE_RESOURCE_LUMBER]);
    tv_label((tvCell_t){0.252f, y, 0.051f, 0.023f}, text, tv_mint);
    snprintf(text, sizeof(text), "%d/%d", client->ps.stats[PLAYERSTATE_RESOURCE_FOOD_USED], G_GetEffectiveFoodCap(client));
    tv_label((tvCell_t){0.308f, y, 0.057f, 0.023f}, text, COLOR32_WHITE);
    uint32_t tier = MIN(G_GetPlayerUpkeepTier(client), (uint32_t)(sizeof(tv_upkeep) / sizeof(*tv_upkeep)) - 1);
    tv_label((tvCell_t){0.37f, y, 0.05f, 0.023f}, tv_upkeep[tier].word, *tv_upkeep[tier].color);
    snprintf(text, sizeof(text), "%u", seconds ? (uint32_t)((uint64_t)row->actions * 60 / seconds) : 0);
    tv_label((tvCell_t){0.424f, y, 0.041f, 0.023f}, text, COLOR32_WHITE);
}

static void tv_stats_header(float y) {
    static cstring_t const titles[] = { "Player", "Race", "Gold", "Lumber", "Supply", "Upkeep", "APM" };
    static float const offsets[] = {0.016f, 0.132f, 0.2f, 0.252f, 0.308f, 0.37f, 0.424f};
    FOR_LOOP(i, 7) tv_label((tvCell_t){offsets[i], y, 0.053f, 0.022f}, titles[i], tv_muted);
}

/* Portrait clicks track a hero through the existing camera controller. */
static void tv_hero(edict_t *unit, float y) {
    gameInventoryItem_t items[MAX_INVENTORY];
    char command[48], text[96];
    snprintf(command, sizeof(command), "tournament follow %u", (unsigned)(unit - g_edicts));
    uiFrame_t portrait = { .flags.type = FT_COMMANDBUTTON, .onclick = command, .tooltip = G_HeroDisplayName(unit) };
    cstring_t const art = G_UnitArtPath(unit, unit->class_id);
    if (art && *art) {
        portrait.tex.index = GI_ImageIndex(&gi, art);
        UI_SetFrameRect(&portrait, 0.13f, y, 0.03f, 0.03f);
        UI_WriteProxyFrame(&portrait, NULL, 0);
    }
    snprintf(text, sizeof(text), "Lv %u   %d HP   %d MP", MAX(1u, unit->unit_state->hero.level),
             (int)unit->health.value, (int)unit->mana.value);
    tv_label((tvCell_t){0.165f, y, 0.128f, 0.03f, command}, text, tv_mint);
    uint32_t count = G_GetInventory(unit, items, MAX_INVENTORY);
    FOR_LOOP(i, count) UI_WriteTextureFrame(0.294f + items[i].slot * 0.02f, y + 0.005f, 0.019f, 0.019f, items[i].art);
}

static void tv_production(edict_t *unit, float y) {
    gameQueueItem_t queue[MAX_BUILD_QUEUE];
    uint32_t count = G_GetBuildQueue(unit, queue, MAX_BUILD_QUEUE);
    if (!count) return;
    char text[48];
    float progress = queue[0].progress;
    if (G_BuildingUpgradeActive(unit) && queue[0].endtime > queue[0].starttime)
        progress = (float)(G_Time() - queue[0].starttime) / (queue[0].endtime - queue[0].starttime);
    snprintf(text, sizeof(text), "%s %u%%", G_UnitIsResearching(unit->build) ? "Research" :
             G_BuildingUpgradeActive(unit) ? "Upgrade" : "Build", (unsigned)(100 * progress));
    tv_label((tvCell_t){0.13f, y, 0.089f, 0.03f}, text, tv_mint);
    FOR_LOOP(i, count) UI_WriteTextureFrame(0.222f + i * 0.027f, y + 0.002f, 0.025f, 0.025f, queue[i].art);
}

static void tv_army(gameClient_t *client, float y) {
    tournamentPlayer_t *row = &tournament.players[client->ps.number];
    char text[112];
    snprintf(text, sizeof(text), "%u workers     %u units     %u gold     %u lumber",
             row->workers, row->army, row->gold, row->lumber);
    tv_label((tvCell_t){0.131f, y, 0.28f, 0.024f}, text, tv_muted);
}

/* Five-second bars relative to each player's own peak. Compare gross income and
 * the current army's replacement cost without confusing either with the bank. */
static void tv_chart(uint32_t const *values, float x, float y) {
    uint32_t peak = 1;
    FOR_LOOP(i, TV_SAMPLES) peak = MAX(peak, values[i]);
    FOR_LOOP(i, tournament.samples) {
        uint32_t slot = (tournament.sample + TV_SAMPLES - i) % TV_SAMPLES;
        float h = 0.022f * values[slot] / peak;
        if (h > 0) UI_WriteTextureFrame(x - i * 0.006f, y + 0.026f - h, 0.005f, h, "SimpleHpBarConsole");
    }
}

static void tv_trends(gameClient_t *client, float y) {
    tournamentPlayer_t *row = &tournament.players[client->ps.number];
    uint32_t now = tournament.sample, then = (now + TV_SAMPLES + 1 - tournament.samples) % TV_SAMPLES;
    char text[72];
    snprintf(text, sizeof(text), "%u G    %u L", row->mined[now] - MIN(row->mined[now], row->mined[then]),
             row->cut[now] - MIN(row->cut[now], row->cut[then]));
    tv_label((tvCell_t){0.131f, y, 0.104f, 0.03f}, text, tv_mint);
    tv_chart(row->mined, 0.311f, y);
    tv_chart(row->value, 0.402f, y);
}

static bool tv_detail(edict_t *unit, tournamentPanel_t panel) {
    if (!unit->inuse || !(unit->svflags & SVF_MONSTER) || G_UnitHasFlag(unit, UNIT_FLAG_TRAINING)) return false;
    if (panel == TV_HEROES) return G_UnitIsHero(unit) && !(unit->aiflags & AI_ILLUSION) && !M_IsDead(unit);
    return unit->build || G_BuildingUpgradeActive(unit);
}

/* Sort by type, then compact the sorted rows in place. Each group retains
 * one real unit for its map-specific name and art. */
static int tv_compare_units(void const *a, void const *b) {
    edict_t const *x = *(edict_t *const *)a, *y = *(edict_t *const *)b;
    return (x->class_id > y->class_id) - (x->class_id < y->class_id);
}

static void tv_roster(edict_t *unit, uint32_t count, float y) {
    char text[160];
    cstring_t const art = G_UnitArtPath(unit, unit->class_id);
    if (art && *art) UI_WriteTextureFrame(0.13f, y, 0.029f, 0.029f, art);
    snprintf(text, sizeof(text), "%u x %s", count, G_UnitName(unit->class_id));
    tv_label((tvCell_t){0.167f, y, 0.24f, 0.03f}, text, COLOR32_WHITE);
}

static uint32_t tv_collect(tournamentView_t const *view, edict_t **units, uint32_t *amounts) {
    uint32_t count = 0, groups = 0;
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *unit = g_edicts + i;
        if (view->roster) {
            if (unit->s.player + 1u == view->roster && G_TournamentFighter(unit)) units[count++] = unit;
        } else if (unit->s.player < PLAYER_NEUTRAL_AGGRESSIVE && tv_detail(unit, view->panel) &&
                   G_TournamentPlayer(G_GetPlayerClientByNumber(unit->s.player))) units[count++] = unit;
    }
    if (!view->roster) return count;
    qsort(units, count, sizeof(*units), tv_compare_units);
    FOR_LOOP(i, count) {
        if (!groups || units[groups - 1]->class_id != units[i]->class_id) {
            amounts[groups] = 0;
            units[groups++] = units[i];
        }
        amounts[groups - 1]++;
    }
    return groups;
}

/* Detail rows use a fixed-height page so long queues and custom maps never cover the command bar. */
static void tv_board(tournamentView_t const *view, gameClient_t **players, uint32_t count) {
    bool detail = view->panel == TV_HEROES || view->panel == TV_PRODUCTION || view->roster;
    edict_t **units = detail ? gi.MemAlloc(globals.num_edicts * sizeof(*units)) : NULL;
    uint32_t *amounts = view->roster ? gi.MemAlloc(globals.num_edicts * sizeof(*amounts)) : NULL;
    uint32_t rows = detail ? tv_collect(view, units, amounts) : count;
    uint32_t first = view->page % MAX(1u, (rows + 7) / 8) * 8, shown = MIN(8u, rows - first);
    float step = detail || view->panel == TV_TRENDS ? 0.034f : 0.024f;
    float bottom = 0.126f + MAX(1u, shown) * step;
    tv_box((tvCell_t){0.008f, 0.069f, 0.466f, bottom - 0.042f}, 212);
    tv_clock((tvCell_t){0.014f, 0.069f, 0.047f, 0.027f, .size = 11});
    for (uint32_t i = 1; i < TV_COUNT; i++) {
        char command[40], title[32];
        tv_toggle(view, i, command, sizeof(command));
        snprintf(title, sizeof(title), "|cffffcc00%c|r%s", tv_titles[i][0], tv_titles[i] + 1); /* its key in gold */
        tvCell_t cell = {0.061f + (i - 1) * 0.059f, 0.069f, 0.059f, 0.027f, command, 10, true, tv_titles[i][0]};
        tv_label(cell, title, i == view->panel ? tv_gold : COLOR32_WHITE);
    }
    if (view->panel == TV_STATS) tv_stats_header(0.098f);
    else {
        cstring_t hint = view->panel == TV_HEROES ? "Select a portrait to follow a hero" :
                         view->panel == TV_PRODUCTION ? "Active production and waiting queue" :
                         view->roster ? "Army composition" :
                         view->panel == TV_ARMY ? "Select a player to see army composition" :
                         "Last minute       Gathered                       Gold mined       Army gold";
        tv_label((tvCell_t){0.016f, 0.098f, 0.395f, 0.022f}, hint, tv_muted);
    }
    if (!rows) tv_label((tvCell_t){0.016f, 0.123f, 0.36f, 0.025f}, "No activity", tv_muted);
    FOR_LOOP(i, shown) {
        float y = 0.123f + step * i;
        edict_t *unit = detail ? units[first + i] : NULL;
        gameClient_t *client = unit ? G_GetPlayerClientByNumber(unit->s.player) : players[first + i];
        if (view->panel == TV_STATS) tv_stats(client, y, view);
        else {
            char command[40];
            snprintf(command, sizeof(command), "tournament roster %u", client->ps.number);
            tvCell_t cell = {0.016f, y, 0.11f, step, view->panel == TV_ARMY ? command : NULL};
            tv_player(cell, client, false);
            if (view->panel == TV_HEROES) tv_hero(unit, y);
            if (view->panel == TV_PRODUCTION) tv_production(unit, y);
            if (view->roster) tv_roster(unit, amounts[first + i], y);
            else if (view->panel == TV_ARMY) tv_army(client, y);
            if (view->panel == TV_TRENDS) tv_trends(client, y);
        }
    }
    if (view->panel == TV_STATS)
        tv_label((tvCell_t){0.016f, bottom, 0.241f, 0.024f, "tournament all"},
                 view->vision ? "Show all players' vision" : "Select a name for player vision", tv_mint);
    if (view->panel == TV_HEROES)
        tv_label((tvCell_t){0.016f, bottom, 0.22f, 0.024f, "tournament free"}, "Free camera", tv_mint);
    if (view->roster)
        tv_label((tvCell_t){0.016f, bottom, 0.22f, 0.024f, "tournament army"}, "All armies", tv_mint);
    if (rows > 8) tv_label((tvCell_t){0.258f, bottom, 0.09f, 0.024f, "tournament next"}, "Next page", tv_gold);
    tv_label((tvCell_t){0.417f, bottom, 0.05f, 0.024f, "tournament close"}, "Close", tv_gold);
    if (units) gi.MemFree(units);
    if (amounts) gi.MemFree(amounts);
}

void UI_WriteTournament(edict_t *ent) {
    gameClient_t *players[MAX_PLAYERS];
    uint32_t count = 0;
    if (!ent->client->ps.stats[PLAYERSTATE_OBSERVER]) return;
    tournamentView_t const *view = &tournament.views[ent->client->ps.number];
    FOR_LOOP(i, game.max_clients) {
        if (G_TournamentPlayer(&game.clients[i])) players[count++] = &game.clients[i];
    }
    UI_SetCurrentClient(ent->client);
    UI_WriteStart(LAYER_UNIT_SHORTCUTS);
    if (view->panel == TV_CLOSED) {
        tv_box((tvCell_t){0.008f, 0.069f, 0.146f, 0.025f}, 205);
        tv_label((tvCell_t){0.008f, 0.069f, 0.084f, 0.025f, "tournament stats", 11, true}, "Tournament", tv_gold);
        tv_label((tvCell_t){0.092f, 0.069f, 0.062f, 0.025f, "tournament cinema", 11, true}, "|cffffcc00C|rinema", tv_mint);
        tv_keys(view);
    } else if (view->panel == TV_CINEMA) tv_cinema(view, players, count), tv_keys(view);
    else tv_board(view, players, count);
    UI_WriteEnd(ent);
    UI_SetCurrentClient(NULL);
}
