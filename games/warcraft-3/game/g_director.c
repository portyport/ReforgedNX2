/* The wall display uses the observer's ordinary single camera. Pick shots on the
 * simulation clock so pauses, replays and a slow display keep the same cuts. */
#include "g_tournament.h"

#define TV_HOLD (4000 / FRAMETIME) // ticks; keep each new shot legible before cutting to a fight
#define TV_TOUR (8000 / FRAMETIME) // ticks; visit each active player for eight seconds in quiet periods
#define TV_RECENT (3000 / FRAMETIME) // ticks; stop cutting back to a battle that has already ended

/* Keep the last exchange for each defender. A burst at one base should
 * outweigh a lone hit elsewhere. A long-range hit frames the defender. */
void G_TournamentHit(edict_t const *target, edict_t const *attacker, float damage) {
    if (!tournament.directors || !attacker || damage <= 0.0f || target->s.player >= MAX_PLAYERS ||
        attacker->s.player >= MAX_PLAYERS || G_PlayerTreatsPlayerAsAlly(target->s.player, attacker->s.player)) return;
    /* A tower firing on runners belongs to its builder's lane, including
     * when the map assigns the whole wave to a computer or neutral slot. */
    bool outgoing = G_UnitIsStructure(attacker) || target->s.player >= PLAYER_NEUTRAL_AGGRESSIVE;
    uint32_t owner = outgoing ? attacker->s.player : target->s.player;
    if (owner >= PLAYER_NEUTRAL_AGGRESSIVE) return;
    tournamentPlayer_t *row = &tournament.players[owner];
    vec2_t point = target->s.origin2;
    if (Vector2_distance(&point, &attacker->s.origin2) < 1200)
        point = Vector2_lerp(&point, &attacker->s.origin2, 0.5f);
    if (level.framenum - row->hit_frame > TV_RECENT || Vector2_distance(&point, &row->fight) > 800)
        row->weight = 0;
    row->weight = MIN(10000u, row->weight + MIN(damage, 500) + (G_UnitIsHero(target) ? 250 : 0) +
                      (G_UnitIsStructure(target) ? 100 : 0) + (damage >= target->health.value ? 150 : 0));
    row->hit_frame = level.framenum;
    row->rival = (outgoing ? target->s.player : attacker->s.player) + 1;
    row->defense = G_UnitIsStructure(target) || G_UnitIsStructure(attacker);
    row->fight = point;
}

/* Prefer the hero on the move, then a hall, then any live unit. Search once per
 * cut and skip empty seats without changing the order of the round-robin tour. */
static void tv_tour(tournamentView_t *view) {
    edict_t *best[MAX_PLAYERS] = {0};
    uint32_t ranks[MAX_PLAYERS] = {0};
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *unit = g_edicts + i;
        uint32_t owner = unit->s.player;
        if (!unit->inuse || owner >= PLAYER_NEUTRAL_AGGRESSIVE || !(unit->svflags & SVF_MONSTER) ||
            !unit->data.UnitBalance || M_IsDead(unit) || (unit->s.renderfx & RF_HIDDEN) ||
            (unit->aiflags & AI_ILLUSION) || G_UnitHasFlag(unit, UNIT_FLAG_TRAINING)) continue;
        uint32_t rank = G_UnitIsHero(unit) ? 3 : G_UnitHasClassification(unit, WC3_UNIT_TYPE_TOWNHALL) ? 2 : 1;
        if (rank <= ranks[owner]) continue;
        ranks[owner] = rank;
        best[owner] = unit;
    }
    view->focus = view->rival = view->subject = 0;
    view->defense = false;
    FOR_LOOP(i, PLAYER_NEUTRAL_AGGRESSIVE) {
        uint32_t owner = (view->next_player + i) % PLAYER_NEUTRAL_AGGRESSIVE;
        edict_t *unit = best[owner];
        if (!unit || !G_TournamentPlayer(G_GetPlayerClientByNumber(owner))) continue;
        view->focus = view->next_player = owner + 1;
        view->subject = unit - g_edicts;
        view->spawn_time = unit->spawn_time;
        view->point = unit->s.origin2;
        return;
    }
}

static bool tv_runner(edict_t const *unit) {
    return unit->inuse && (unit->svflags & SVF_MONSTER) && G_UnitIsMoving(unit) &&
           !(unit->s.renderfx & RF_HIDDEN) && !M_IsDead(unit) && !G_UnitIsStructure(unit);
}

/* Find a moving group near a defense before the first hit. Query the area
 * grid only at cuts. A clump near multiple towers counts once, at its busiest
 * tower. Prefer a different lane after an uninterrupted eight-second shot. */
static bool tv_wave(tournamentView_t *view, uint32_t skip) {
    uint32_t largest = 0, oldest = UINT32_MAX;
    FOR_LOOP(i, globals.num_edicts) {
        edict_t const *tower = g_edicts + i;
        if (!tower->inuse || !G_UnitIsStructure(tower) || M_IsDead(tower) ||
            tower->s.player >= PLAYER_NEUTRAL_AGGRESSIVE || tower->s.player + 1u == skip ||
            (tower->s.renderfx & RF_HIDDEN)) continue;
        vec2_t p = tower->s.origin2;
        box2_t box = {{p.x - 950, p.y - 950}, {p.x + 950, p.y + 950}};
        edict_t *runners[128];
        uint32_t total = gi.BoxEdicts(&box, runners, 128, tv_runner), count = 0, rival = 0;
        vec2_t center = {0};
        FOR_LOOP(j, total) {
            edict_t const *runner = runners[j];
            if (runner->s.player >= MAX_PLAYERS || G_PlayerTreatsPlayerAsAlly(tower->s.player, runner->s.player))
                continue;
            rival = runner->s.player + 1;
            count++;
            center = Vector2_lerp(&center, &runner->s.origin2, 1.0f / count);
        }
        uint32_t shown = view->last_shown[tower->s.player];
        if (count < 2 || shown > oldest || (shown == oldest && count <= largest)) continue;
        oldest = shown;
        largest = count;
        view->point = Vector2_lerp(&p, &center, 0.6f);
        view->focus = tower->s.player + 1;
        view->rival = rival;
        view->defense = true;
        view->subject = 0;
    }
    return largest != 0;
}

/* Only switch battles after the hold. A sustained exchange gets a longer
 * shot, then the next active lane takes priority even if it is quieter. */
static void tv_choose_shot(tournamentView_t *view, uint32_t age) {
    uint32_t best = 0, weight = 0, oldest = UINT32_MAX;
    uint32_t skip = age >= TV_TOUR ? view->focus : 0;
    FOR_LOOP(i, PLAYER_NEUTRAL_AGGRESSIVE) {
        tournamentPlayer_t const *row = &tournament.players[i];
        if (!row->rival || level.framenum - row->hit_frame > TV_RECENT) continue;
        /* Finish a live shot. On a scheduled cut favor the least recently
         * shown active lane, breaking ties by intensity. Otherwise the two
         * strongest defenses can monopolize every cut in an eight-way wave. */
        if (!skip && view->rival && view->focus == i + 1) return;
        uint32_t shown = skip ? view->last_shown[i] : 0;
        uint32_t priority = i + 1 == skip ? 1 : row->weight + 1;
        if (shown > oldest || (shown == oldest && priority <= weight)) continue;
        oldest = shown;
        weight = priority;
        best = i;
    }
    if (age < TV_TOUR && view->focus && !weight) return;
    if (weight == 1 && tv_wave(view, skip)) {
        view->shot_frame = level.framenum;
        return;
    }
    if (weight) {
        tournamentPlayer_t const *row = &tournament.players[best];
        view->focus = best + 1;
        view->rival = row->rival;
        view->point = row->fight;
        view->defense = row->defense;
        view->subject = 0;
    } else if (!tv_wave(view, 0)) tv_tour(view);
    view->shot_frame = level.framenum;
}

bool G_TournamentShot(gameClient_t *client, vec2_t *point) {
    if (!client->connected || !client->ps.stats[PLAYERSTATE_OBSERVER] ||
        client->ps.client_ui_state != CLIENT_UI_GAME || client->no_control) return false;
    tournamentView_t *view = &tournament.views[client->ps.number];
    if (view->panel != TV_CINEMA) return false;
    uint32_t age = level.framenum - view->shot_frame;
    if ((!view->focus && (!view->shot_frame || age >= 1000 / FRAMETIME)) ||
        age >= TV_TOUR || (age >= TV_HOLD && !(age % (1000 / FRAMETIME)))) {
        uint32_t previous = view->focus, rival = view->rival;
        tv_choose_shot(view, age);
        if (view->focus && view->shot_frame == level.framenum)
            view->last_shown[view->focus - 1] = level.framenum;
        if (view->focus != previous || view->rival != rival) G_InvalidateUnitShortcuts(client);
    }
    if (!view->focus) return false;
    if (view->rival) {
        tournamentPlayer_t const *row = &tournament.players[view->focus - 1];
        if (row->rival == view->rival && Vector2_distance(&view->point, &row->fight) < 800)
            view->point = Vector2_lerp(&view->point, &row->fight, 0.18f);
    } else if (view->subject < globals.num_edicts) {
        edict_t const *unit = g_edicts + view->subject;
        if (unit->inuse && unit->spawn_time == view->spawn_time && unit->s.player + 1u == view->focus &&
            !(unit->s.renderfx & RF_HIDDEN) && !M_IsDead(unit))
            view->point = Vector2_lerp(&view->point, &unit->s.origin2, 0.3f);
    }
    client->ps.uiflags |= TV_HIDE_HUD;
    *point = G_ClampCameraPosition(client, &view->point);
    return true;
}
