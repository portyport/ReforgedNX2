/*
 * g_cmd_status.c — the `status`, `roster` and `fog` cheats: the game state a scripted driver acts on, in
 * parseable lines, and the view it needs to act anywhere on the map.
 *
 * tools/wc3_campaign_complete.py plays campaign missions headless through com_cmdfile. To skip a cinematic, answer
 * a script dialog, pass the score screen or notice the end it needs the map, the simulation time, the issuer's
 * player, whether the interface is in cinematic mode and the user has control, the pause, the game result and
 * whether the score screen waits for Continue. Scraping presentation packets for these would tie the driver to the
 * HUD; this reads the authoritative state instead. See docs/games/warcraft-3/campaign-completion.md.
 */
#include "g_local.h"

/* STATUS line, then one DIALOG line per button of each script dialog the issuer sees, ids as `jassdialog` takes
 * them. Cheat-gated: it reveals script state (the result before its dialog, other dialogs' buttons). */
void CMD_Status(edict_t *clent, uint32_t argc, cstring_t argv[]) {
    gameClient_t *client = clent ? clent->client : NULL;
    uint32_t player;
    bool paused;

    (void)argc; (void)argv;
    if (!G_CheatsEnabled()) {
        G_CheatPrintf(clent, "WC3: cheats are disabled; set sv_cheats 1");
        return;
    }
    if (!client) return;
    player = client->ps.number;
    paused = level.script_paused || level.modal_paused || level.pause.by;
    /* observer: the PLAYER_STATE_OBSERVER stat, a lobby observer's or a defeated player's (lan_pair.py --on-defeat) */
    /* camera and selected are the issuing machine's: each machine of a shared seat has its own (g_views.c) */
    char selected[128] = "-";
    size_t used = 0;
    FOR_SELECTED_UNITS(client, ent) {
        if (used + 12 >= sizeof(selected)) break;
        used += (size_t)snprintf(selected + used, sizeof(selected) - used, "%s%u", used ? "," : "", (unsigned)ent->s.number);
    }
    /* observer stays last: t_cmd_status.c and lan_pair.py --on-defeat read the line's end; campaign is the campaign
     * session (a mission from the campaign screen, alone or hosted on LAN, #1320) */
    G_CheatPrintf(clent, "STATUS map=%s t=%.1f player=%u ui=%s control=%u paused=%u result=%d score=%u campaign=%u "
                  "camera=%.0f,%.0f selected=%s observer=%u",
                  level.map_path[0] ? level.map_path : "-", level.time / 1000.0, (unsigned)player,
                  client->ps.client_ui_state == CLIENT_UI_CINEMATIC ? "cinematic" : "game",
                  (unsigned)!client->no_control, (unsigned)paused,
                  client->jass.removed ? (int)client->ps.stats[PLAYERSTATE_GAME_RESULT] : -1,
                  (unsigned)G_ScoreTransitionAwaiting(clent), (unsigned)level.setup.campaign_session,
                  client->camera.state.position.x,
                  client->camera.state.position.y, selected, (unsigned)client->ps.stats[PLAYERSTATE_OBSERVER]);
    if (player >= 32) return; /* visible_players holds client player numbers below 32 */
    FOR_LOOP(i, level.dialog_count) {
        jassDialog_t const *dialog = &level.dialogs[i];
        if (!dialog->inuse || !(dialog->visible_players & (1u << player))) continue;
        FOR_LOOP(b, level.dialog_button_count) {
            jassDialogButton_t const *button = &level.dialog_buttons[b];
            if (button->inuse && button->dialog_id == dialog->id)
                G_CheatPrintf(clent, "DIALOG %u %u %s", (unsigned)dialog->id, (unsigned)button->id, button->text);
        }
    }
}

/* One living unit or destructable as `roster` lists it, seen by player `viewer`; false for anything else. rel is
 * own, friend, neutral or enemy; a hidden or invulnerable unit and a destructable no attack can hit cannot be
 * attacked, so the line says so. A prison gate is a destructable: scripts open prisons when it dies. */
bool G_RosterLine(char *out, size_t size, uint32_t viewer, edict_t const *ent) {
    static cstring_t const rels[] = { "friend", "neutral", "enemy" }; /* selectionRelation_t order */
    bool dest;
    selectionRelation_t rel;

    if (!ent || !ent->inuse || M_IsDead(ent) || G_IsItem(ent)) return false;
    if (!(dest = G_IsDestructable(ent)) && !ent->unit_state) return false;
    rel = G_SelectionRelation(viewer, ent);
    snprintf(out, size, "ROSTER %u %.4s player=%u rel=%s kind=%s x=%.0f y=%.0f hidden=%u inv=%u life=%.0f",
             (unsigned)ent->s.number, (char const *)&ent->class_id, (unsigned)ent->s.player,
             dest ? "neutral" : ent->s.player == viewer ? "own" : rel < 3 ? rels[rel] : "neutral",
             dest ? "destructable" : G_UnitIsHero(ent) ? "hero" : G_UnitIsStructure(ent) ? "structure" : "unit",
             ent->s.origin2.x, ent->s.origin2.y, (unsigned)!!(ent->s.renderfx & RF_HIDDEN),
             (unsigned)(dest ? !G_DestructableIsAttackable(ent) : G_UnitHasFlag(ent, UNIT_FLAG_INVULNERABLE) ||
                        unit_hasstatusstate(ent, WC3_STATUS_STATE_INVULNERABLE)), ent->health.value);
    /* The carried items' rawcodes, slot order (empty slots skipped): what a chapter hands to the next one, such as
     * Rexxar's stash from OrcX01 to OrcX02, is checked through this. */
    FOR_LOOP(slot, dest ? 0 : G_InventoryCapacity(ent)) {
        edict_t const *item = G_InventoryItem(ent, slot);
        size_t const len = strlen(out);
        if (item && item->class_id && len + 7 < size)
            snprintf(out + len, size - len, "%s%.4s", strstr(out, " items=") ? "," : " items=",
                     (char const *)&item->class_id);
    }
    return true;
}

/* `roster [own|friend|neutral|enemy]`: every living unit, or those of one relation; `roster destructable CODE...`:
 * the living destructables of those rawcodes (a map has thousands of trees). Then ROSTER_END <count>. The lines go
 * to stderr only: a campaign map has over a thousand units, too many console packets for the reliable channel; the
 * count also reaches the console. Cheat-gated: it reveals what is under the fog. */
void CMD_Roster(edict_t *clent, uint32_t argc, cstring_t argv[]) {
    cstring_t const only = argc >= 2 ? argv[1] : NULL;
    bool const dest = only && !strcmp(only, "destructable");
    uint32_t count = 0;
    char line[200], tag[24];

    if (!G_CheatsEnabled()) {
        G_CheatPrintf(clent, "WC3: cheats are disabled; set sv_cheats 1");
        return;
    }
    if (!clent || !clent->client) return;
    snprintf(tag, sizeof(tag), dest ? " kind=destructable " : " rel=%s ", only ? only : "");
    FOR_LOOP(i, globals.num_edicts) {
        edict_t const *ent = &globals.edicts[i];
        bool wanted = !dest;
        if (!G_RosterLine(line, sizeof(line), clent->client->ps.number, ent)) continue;
        if ((only && !strstr(line, tag)) || (!dest && strstr(line, " kind=destructable "))) continue;
        for (uint32_t a = 2; dest && a < argc && !wanted; a++)
            wanted = strlen(argv[a]) == 4 && !memcmp(argv[a], &ent->class_id, 4);
        if (!wanted) continue;
        fprintf(stderr, "%s\n", line);
        count++;
    }
    G_CheatPrintf(clent, "ROSTER_END %u", (unsigned)count);
}

/* `fog on|off`: FogEnable and FogMaskEnable for the issuer alone, so a driver can see, select and target units
 * anywhere. These are the script's flags, so a driver repeats it after cinematics; the iseedeadpeople chat cheat
 * (g_chat_cheats.c) keeps units seen through a script's fog in a single-player game. */
void CMD_Fog(edict_t *clent, uint32_t argc, cstring_t argv[]) {
    bool const off = argc == 2 && !strcasecmp(argv[1], "off");

    if (!G_CheatsEnabled()) {
        G_CheatPrintf(clent, "WC3: cheats are disabled; set sv_cheats 1");
        return;
    }
    if (!clent || !clent->client) return;
    if (argc != 2 || (!off && strcasecmp(argv[1], "on"))) {
        G_CheatPrintf(clent, "WC3: usage: fog on|off");
        return;
    }
    SET_FLAG(clent->client->ps.rdflags, RDF_NOFOG, off);
    SET_FLAG(clent->client->ps.rdflags, RDF_NOFOGMASK, off);
    G_CheatPrintf(clent, "WC3: fog %s for player %u", off ? "off" : "on", (unsigned)clent->client->ps.number);
}
