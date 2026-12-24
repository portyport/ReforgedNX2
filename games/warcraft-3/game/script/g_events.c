#include <float.h>
#include "g_local.h"
#include "jass/jass.h"
#include "pawn_item_events.h"
#include "event_filters.h"
#include "region_walk.h"
#include "unit_state_death.h"
#include "wait_clock.h"
#include "player/player_state.h"
#include "core/g_event_order.h"
#include "skills/s_skills.h"
#include "skills/s_channel_end.h"
#include "units/leave_orders.h"
#include "units/moving_building.h"
#include "units/script_order.h"

/* GetSaveBasicFilename is a short-lived context provided by the host save/load
 * operation, not a physical filesystem path or a script-selectable scope. */
static char save_basic_filename[MAX_PATHLEN];
static bool save_event_dispatching;
static bool events_now; /* inside G_RunEventsNow, from a native: region-enter events wait for the frame's pass */

/* A queued event reaches one of its triggers: its condition and then its actions run before the next trigger's turn,
 * on the frame's pass as from G_RunEventsNow. 1.29.2 did so: an action that disabled a later trigger kept that
 * trigger's condition from running (#1315, probe event-pass-order.j). The pass used to evaluate every condition first
 * and run the actions afterwards from jass_runevents. */
static bool event_call(trigger_t *trigger, gameEvent_t const *evt) {
    return jass_calltriggerevent_now(level.vm, trigger, evt);
}

cstring_t G_GetSaveBasicFilename(void) { return save_basic_filename; }

static bool G_DispatchSaveLoadEvent(EVENTTYPE type, cstring_t name) {
    cstring_t base, slash, backslash, extension;
    size_t length;
    if (!level.vm || !name || !*name || save_event_dispatching) return false;
    slash = strrchr(name, '/');
    backslash = strrchr(name, '\\');
    base = name;
    if (slash && slash >= base) base = slash + 1;
    if (backslash && backslash >= base) base = backslash + 1;
    length = strlen(base);
    extension = strrchr(base, '.');
    if (extension && (!strcasecmp(extension, ".sav") || !strcasecmp(extension, ".w3z")))
        length = (size_t)(extension - base);
    if (!length || length >= sizeof(save_basic_filename)) return false;

    memcpy(save_basic_filename, base, length);
    save_basic_filename[length] = '\0';
    save_event_dispatching = true;
    if (!G_PublishEvent(NULL, type)) {
        save_basic_filename[0] = '\0';
        save_event_dispatching = false;
        return false;
    }
    /* Flush both the event queue and queued JASS actions while the name is
     * valid. Actions that sleep resume later without this transient context. */
    G_RunEvents();
    jass_runevents(level.vm);
    bool ok = !jass_rterror_pending(level.vm);
    save_basic_filename[0] = '\0';
    save_event_dispatching = false;
    return ok;
}

/* A single-player save's confirmation. 1.29.2 showed none after a multiplayer save, whose box was all it showed
 * (G_MultiplayerSave), so a LAN game's save no longer tells every player "Game saved."; it goes to their machines. */
static void G_NotifySaveCommitted(cstring_t name) {
    if (!G_IsSinglePlayer()) {
        G_MultiplayerSaveWritten(name);
        return;
    }
    FOR_LOOP(i, game.max_clients) {
        edict_t *clent = G_GetPlayerEntityByNumber(i);
        if (clent && clent->client && clent->client->connected)
            G_ShowCommandNotificationText(clent, "Game saved.");
    }
}

static void G_NotifyRestored(cstring_t name) {
    if (!G_DispatchSaveLoadEvent(EVENT_GAME_LOADED, name))
        fprintf(stderr, "WC3: restored game-loaded event handlers could not complete\n");
}

static void G_NotifyScriptRestored(cstring_t name) {
    /* Rexxar zone snapshots omit travelling Heroes before saving. Run the
     * map's reload trigger after restoration so it imports those Heroes from
     * the transition cache. MAP_RELOADED selects that trigger while keeping
     * the user-load handler (which replaces the live zone-save directory)
     * disabled. Restore the saved flag after synchronous trigger dispatch. */
    uint32_t const reloaded_flag = 8192u * 64u;
    bool const was_reloaded = (level.setup.map_flags & reloaded_flag) != 0;
    SET_FLAG(level.setup.map_flags, reloaded_flag, true);
    G_NotifyRestored(name);
    SET_FLAG(level.setup.map_flags, reloaded_flag, was_reloaded);
}

bool G_Checkpoint(gameCheckpointPhase_t phase, cstring_t name) {
    switch (phase) {
        case GAME_CHECKPOINT_BEFORE_SAVE:
            return G_DispatchSaveLoadEvent(EVENT_GAME_SAVE, name);
        case GAME_CHECKPOINT_SAVE_COMMITTED:
            G_NotifySaveCommitted(name);
            return true;
        case GAME_CHECKPOINT_USER_RESTORED:
            G_NotifyRestored(name);
            return true;
        case GAME_CHECKPOINT_SCRIPT_RESTORED:
            G_NotifyScriptRestored(name);
            return true;
    }
    return false;
}

/* One authoritative terminal-result transition shared by JASS RemovePlayer
 * and developer cheats.  Keep campaign/result presentation downstream of the
 * normal EVENT_PLAYER_VICTORY / EVENT_PLAYER_DEFEAT pipeline. */
bool G_RemovePlayerWithResult(uint32_t player_num, uint32_t game_result) {
    gameClient_t *client;
    edict_t *pent;

    if (player_num >= game.max_clients || game_result > 3) {
        BZ_WC3_SCORE_LOG("RemovePlayer ignored reason=invalid_args player=%u result=%u",
            (unsigned)player_num, (unsigned)game_result);
        return false;
    }

    client = G_GetPlayerClientByNumber(player_num);
    BZ_WC3_SCORE_LOG("RemovePlayer resolved player=%u client_index=%ld connected=%u removed=%u ui=%u",
        (unsigned)player_num,
        client ? (long)(client - game.clients) : -1L,
        client ? (unsigned)client->connected : 0u,
        client ? (unsigned)client->jass.removed : 0u,
        client ? (unsigned)client->ps.client_ui_state : 0u);

    if (!client) {
        BZ_WC3_SCORE_LOG("RemovePlayer ignored player=%u reason=no_client", (unsigned)player_num);
        return false;
    }
    if (client->jass.removed) {
        BZ_WC3_SCORE_LOG("RemovePlayer ignored player=%u reason=already_removed stored_result=%u",
            (unsigned)player_num, (unsigned)client->ps.stats[PLAYERSTATE_GAME_RESULT]);
        return false;
    }

    client->ps.stats[PLAYERSTATE_GAME_RESULT] = (uint16_t)game_result;
    /* Lifecycle: the player's game ended. A credits map's CustomVictoryBJ(p, false, false) returns to the menu in
     * the same frame, so a scripted run learns the result from this line, not from a later look (#576). */
    fprintf(stderr, "WC3: player %u removed: %s\n", (unsigned)player_num,
            (cstring_t[]){ "victory", "defeat", "tie", "neutral" }[game_result]);
    client->jass.removed = true;
    G_ObserveOnDefeat(client, game_result); /* Observers on Defeat: the defeated watches from now on */
    client->jass.pending_game_result = 0;
    client->jass.pending_game_result_event = level.events.read;
    G_BotRequestStop(player_num);

    pent = G_GetPlayerEntityByNumber(player_num);
    BZ_WC3_SCORE_LOG("RemovePlayer state player=%u result=%u pent=%p ent=%ld inuse=%u owner=%u",
        (unsigned)player_num, (unsigned)game_result, (void *)pent,
        pent ? (long)pent->s.number : -1L,
        pent ? (unsigned)pent->inuse : 0u,
        pent ? (unsigned)pent->s.player : 0u);
    if (!pent) {
        BZ_WC3_SCORE_LOG("RemovePlayer player=%u result=%u has no player edict; no result event/UI queued",
            (unsigned)player_num, (unsigned)game_result);
        return true;
    }

    if (game_result == 0) {
        G_PublishEvent(pent, EVENT_PLAYER_VICTORY);
        client->jass.pending_game_result = 1;
        client->jass.pending_game_result_event = level.events.write;
        BZ_WC3_SCORE_LOG("RemovePlayer queued VICTORY player=%u wait_event=%u events=%u/%u",
            (unsigned)player_num, (unsigned)client->jass.pending_game_result_event,
            (unsigned)level.events.read, (unsigned)level.events.write);
    } else if (game_result == 1) {
        G_PublishEvent(pent, EVENT_PLAYER_DEFEAT);
        client->jass.pending_game_result = 2;
        client->jass.pending_game_result_event = level.events.write;
        BZ_WC3_SCORE_LOG("RemovePlayer queued DEFEAT player=%u wait_event=%u events=%u/%u",
            (unsigned)player_num, (unsigned)client->jass.pending_game_result_event,
            (unsigned)level.events.read, (unsigned)level.events.write);
    } else if (game_result == 3) {
        /* PLAYER_GAME_RESULT_NEUTRAL, which MeleeRemoveObservers gives each observer when a melee game ends: 1.29.2
         * shows it "Game over." with OK and no event (measured, issue #556). Kept as result + 1 like the others. */
        client->jass.pending_game_result = 4;
        client->jass.pending_game_result_event = level.events.write;
    } else {
        BZ_WC3_SCORE_LOG("RemovePlayer player=%u result=%u records removal only; no victory/defeat UI",
            (unsigned)player_num, (unsigned)game_result);
    }
    return true;
}

/* Runs the triggers of the queued event `ordinal`. Fix (#937): a trigger registered after the event was queued ran for
 * it once the queue was drained. 1.29.2 runs a trigger when its event happens, so one registered later never hears of
 * it: a trigger registered in main after a Footman's "stop", and one registered in a timer right after another
 * "stop", ran for neither (trigger-events.md#a-trigger-registered-late). */
static void G_ExecuteEvent(gameEvent_t *evt, uint32_t ordinal) {
    edict_t *subject = evt->edict;
    bool misha_summon_event = false;
    bool result_event = evt->type == EVENT_PLAYER_VICTORY || evt->type == EVENT_PLAYER_DEFEAT;
    /* KillUnit followed by RemoveUnit still owes death notifications while the corpse exists, and a removed carrier's
     * drops come as it is taken (G_RemoveInventoryNow). */
    bool const outlives = G_IsDeathEvent(evt->type) || evt->type == EVENT_UNIT_DROP_ITEM ||
        evt->type == EVENT_PLAYER_UNIT_DROP_ITEM || G_LeaveOrderEvent(evt->type, evt->value);
    if (evt->edict_spawn_tracked &&
        (!subject || !subject->inuse || subject->spawn_time != evt->edict_spawn_time ||
         (!outlives && G_IsDeferredFree(subject))))
        return;
    if (evt->source_spawn_tracked &&
        (!evt->source || !evt->source->inuse || evt->source->spawn_time != evt->source_spawn_time || G_IsDeferredFree(evt->source))) {
        evt->source = NULL;
        evt->source_spawn_time = 0;
        evt->source_spawn_tracked = false;
    }
    misha_summon_event = WC3_MISHA_DEBUG_ENABLED() &&
        (evt->type == EVENT_PLAYER_UNIT_SUMMON || evt->type == EVENT_UNIT_SUMMON) &&
        evt->source && evt->source->class_id == MAKEFOURCC('O','r','e','x');

    if (misha_summon_event)
        fprintf(stderr, "WC3_MISHA dispatch-summon event=%u caster=%u summoned=%u id=%.4s owner=%u ability=%.4s\n",
                (unsigned)evt->type, (unsigned)evt->source->s.number,
                subject ? (unsigned)subject->s.number : 0u,
                subject ? (cstring_t)&subject->class_id : "----",
                subject ? (unsigned)subject->s.player : 0u,
                subject && subject->summon_ability ? (cstring_t)&subject->summon_ability : "----");

    if (result_event) {
        BZ_WC3_SCORE_LOG("execute event type=%s subject_ent=%ld owner=%u",
            evt->type == EVENT_PLAYER_VICTORY ? "VICTORY" : "DEFEAT",
            subject ? (long)subject->s.number : -1L,
            subject ? (unsigned)subject->s.player : 0u);
    }

    for (uint32_t event_index = 0; event_index < G_EventRegistryHighWater(); ++event_index) {
        event_t *e = &level.events.handlers[event_index];
        /* An answered registration (responseTo) is of the event's own type as well. Asked first, since the subject's
         * check looks through the units RemoveUnit took, and each of those now raises an event. */
        if (!e->inuse || e->type != evt->type || (int32_t)(ordinal - e->since) < 0) continue;
        if (!G_EventSubjectIsCurrent(e)) continue;
        switch (e->type) {
            case EVENT_DIALOG_CLICK:
            case EVENT_DIALOG_BUTTON_CLICK:
                if (evt->responseTo == e && evt->dialog_id == e->dialog_id &&
                    (!e->button_id || evt->button_id == e->button_id))
                    event_call(e->trigger, evt);
                break;
            case EVENT_GAME_SAVE:
            case EVENT_GAME_LOADED:
                /* Game events are global, with no unit/player subject. */
                if (!evt->responseTo) event_call(e->trigger, evt);
                break;
            case EVENT_GAME_VICTORY:
                break;
            case EVENT_GAME_END_LEVEL:
                break;
            case EVENT_GAME_VARIABLE_LIMIT:
            case EVENT_COMMAND_BUTTON_CLICK:
            case EVENT_FRAME:
            case EVENT_PLAYER_KEY_DOWN:
            case EVENT_PLAYER_KEY_UP:
                if (evt->responseTo == e) event_call(e->trigger, evt);
                break;
            case EVENT_PLAYER_STATE_LIMIT:
            case EVENT_GAME_STATE_LIMIT:
                if (evt->responseTo == e) {
                    event_call(e->trigger, evt);
                }
                break;
            case EVENT_GAME_TIMER_EXPIRED:
                break;
            case EVENT_GAME_ENTER_REGION:
                if (evt->responseTo == e) {
                    event_call(e->trigger, evt);
                }
                break;
            case EVENT_GAME_LEAVE_REGION:
                if (evt->responseTo == e) {
                    event_call(e->trigger, evt);
                }
                break;
            case EVENT_UNIT_IN_RANGE:
                if (evt->responseTo == e && G_EventFilterPasses(e, evt)) event_call(e->trigger, evt);
                break;
            case EVENT_GAME_TRACKABLE_HIT:
                break;
            case EVENT_GAME_TRACKABLE_TRACK:
                break;
            case EVENT_GAME_SHOW_SKILL:
                break;
            case EVENT_GAME_BUILD_SUBMENU:
                break;
            default:
                /* Two subject conventions share this path:
                 *  - widget/unit events (e.g. EVENT_UNIT_DEATH): the handler's
                 *    subject is a specific unit, matched directly.
                 *  - player-unit events (EVENT_PLAYER_UNIT_*): registered via
                 *    TriggerRegisterPlayerUnitEvent with subject = the player's
                 *    edict; they fire for ANY of that player's units, so match
                 *    the dying/triggering unit's owner against the handler's
                 *    player, or the event's own player when it has one (a
                 *    selection: gameEvent_t.player).  Either way the
                 *    triggering unit is passed as the context unit so
                 *    GetTriggerUnit()/GetDyingUnit() resolve to it (e.g.
                 *    Naga_Victory_Check counts the dying naga). */
                {
                    bool direct = subject && e->subject == subject;
                    bool owner_match = subject &&
                        e->subject == G_GetPlayerEntityByNumber(evt->player ? evt->player - 1 : subject->s.player);
                    int32_t quest_trigger_ordinal = e->trigger
                        ? (int32_t)(e->trigger - level.triggers) : -1L;
                    if (misha_summon_event) {
                        fprintf(stderr, "WC3_MISHA summon-handler event=%u trigger=%ld handler_subject=%ld direct=%u owner_match=%u enabled=%u\n",
                                (unsigned)evt->type, (long)quest_trigger_ordinal,
                                e->subject ? (long)e->subject->s.number : -1L,
                                (unsigned)direct, (unsigned)owner_match,
                                (unsigned)(e->trigger && !e->trigger->disabled));
                    }
                    bool quest_peon_stage = gi.CvarString &&
                        WC3_TUTORIAL_DEBUG_ENABLED() &&
                        quest_trigger_ordinal >= 95 && quest_trigger_ordinal <= 106;
                    bool subgroup_stage = gi.CvarString &&
                        WC3_TUTORIAL_DEBUG_ENABLED() &&
                        quest_trigger_ordinal >= 208 && quest_trigger_ordinal <= 213;
                    bool quest_build_event = gi.CvarString &&
                        WC3_TUTORIAL_DEBUG_ENABLED() &&
                        (evt->type == EVENT_PLAYER_UNIT_CONSTRUCT_START ||
                         evt->type == EVENT_PLAYER_UNIT_CONSTRUCT_FINISH ||
                         evt->type == EVENT_UNIT_CONSTRUCT_FINISH);
                    if (quest_build_event) {
                        fprintf(stderr,
                                "WC3_QUEST_BUILD dispatch event=%u trigger=%ld building=%ld id=%.4s owner=%u handler_subject=%ld direct=%d owner_match=%d match=%d disabled=%d\n",
                                (unsigned)evt->type, (long)quest_trigger_ordinal,
                                subject ? (long)(subject - globals.edicts) : -1L,
                                subject ? (cstring_t)&subject->class_id : "----",
                                subject ? (unsigned)subject->s.player : 0u,
                                e->subject ? (long)(e->subject - globals.edicts) : -1L,
                                direct, owner_match, direct || owner_match,
                                e->trigger ? (int)e->trigger->disabled : -1);
                    }
                    if (subgroup_stage) {
                        fprintf(stderr,
                                "WC3_SUBGROUP dispatch event=%u trigger=%ld subject=%ld id=%.4s owner=%u source=%ld source_id=%.4s handler_subject=%ld direct=%d owner_match=%d match=%d disabled=%d\n",
                                (unsigned)evt->type, (long)quest_trigger_ordinal,
                                subject ? (long)(subject - globals.edicts) : -1L,
                                subject ? (cstring_t)&subject->class_id : "----",
                                subject ? (unsigned)subject->s.player : 0u,
                                evt->source ? (long)(evt->source - globals.edicts) : -1L,
                                evt->source ? (cstring_t)&evt->source->class_id : "----",
                                e->subject ? (long)(e->subject - globals.edicts) : -1L,
                                direct, owner_match, direct || owner_match,
                                e->trigger ? (int)e->trigger->disabled : -1);
                    }
                    if (quest_peon_stage) {
                        fprintf(stderr,
                                "WC3_QUEST_PEON dispatch event=%u trigger=%ld unit=%ld id=%.4s owner=%u source=%ld source_id=%.4s handler_subject=%ld direct=%d owner_match=%d match=%d disabled=%d\n",
                                (unsigned)evt->type, (long)quest_trigger_ordinal,
                                subject ? (long)(subject - globals.edicts) : -1L,
                                subject ? (cstring_t)&subject->class_id : "----",
                                subject ? (unsigned)subject->s.player : 0u,
                                evt->source ? (long)(evt->source - globals.edicts) : -1L,
                                evt->source ? (cstring_t)&evt->source->class_id : "----",
                                e->subject ? (long)(e->subject - globals.edicts) : -1L,
                                direct, owner_match, direct || owner_match,
                                e->trigger ? (int)e->trigger->disabled : -1);
                    }
                    /* Fix (#3072): player-unit filters were dropped, so a trigger ran for every unit of the player. */
                    if ((direct || owner_match) && G_EventFilterPasses(e, evt)) {
                        bool queued = event_call(e->trigger, evt);
                        if (misha_summon_event)
                            fprintf(stderr, "WC3_MISHA summon-handler-result event=%u trigger=%ld queued=%u enabled=%u\n",
                                    (unsigned)evt->type, (long)quest_trigger_ordinal,
                                    (unsigned)queued,
                                    (unsigned)(e->trigger && !e->trigger->disabled));
                        if (quest_build_event) {
                            fprintf(stderr,
                                    "WC3_QUEST_BUILD dispatch-result event=%u trigger=%ld queued=%d disabled=%d\n",
                                    (unsigned)evt->type, (long)quest_trigger_ordinal, queued,
                                    e->trigger ? (int)e->trigger->disabled : -1);
                        }
                        if (subgroup_stage) {
                            fprintf(stderr,
                                    "WC3_SUBGROUP dispatch-result event=%u trigger=%ld queued=%d disabled=%d\n",
                                    (unsigned)evt->type, (long)quest_trigger_ordinal, queued,
                                    e->trigger ? (int)e->trigger->disabled : -1);
                        }
                        if (quest_peon_stage) {
                            fprintf(stderr,
                                    "WC3_QUEST_PEON dispatch-result event=%u trigger=%ld queued=%d disabled=%d\n",
                                    (unsigned)evt->type, (long)quest_trigger_ordinal,
                                    queued, e->trigger ? (int)e->trigger->disabled : -1);
                        }
                    }
                }
                break;
        }
    }
}

/* Explicit JASS position changes happen before G_RunEntities samples old_origin.
 * Evaluate the crossing here, then make the teleported position the next baseline. */
void G_UnitPositionChanged(edict_t *ent, vec2_t const *old_position) {
    if (!ent || !ent->inuse || !old_position ||
        !memcmp(old_position, &ent->s.origin2, sizeof(*old_position))) return;
    /* Scripted reposition of a structure (including a pathing-texture morph)
     * changes static collision immediately. Ordinary moving units remain
     * dynamic obstacles and must not invalidate shared flow fields. */
    if (G_UnitIsStructure(ent)) G_CarryFootprint(ent);
    if (!(ent->s.renderfx & RF_HIDDEN) &&
        ((ent->s.flags & EF_BUILDING) ||
         (!(ent->svflags & SVF_MONSTER) && (ent->pathtex || ent->collision > 0.0f))))
        CM_BakeStaticObstacles();
    G_UnitCrossed(ent, old_position);
    if (ent->inuse) ent->reposition_pending = true;
}

/* Scripts set X and Y separately and may land on a doodad. Retail units walk out of that; here they
 * could not path at all, so once the script is done move them to the nearest legal point.
 * Fix (#1828): only ground the script left blocked settles. A unit put onto other units stays there, as 1.29.2's
 * raw SetUnitX/Y leave it (pathfinding.md); the free-spot search here also counted units and spread
 * move-u-pocket.j's wall of paused Footmen 32 apart onto a 64-unit grid. */
static void G_SettleRepositionedUnit(edict_t *ent) {
    vec2_t position;
    ent->reposition_pending = false;
    if (!(ent->svflags & SVF_MONSTER) || (ent->svflags & SVF_DEADMONSTER) ||
        G_UnitHasFlag(ent, UNIT_FLAG_NO_PATHING) || !G_UnitIsWorldActive(ent) ||
        /* Raw X/Y may leave the footprint overlapping a tree if the centre cell is open (#2532). */
        CM_PointIsPathableForRadiusFlags(&ent->s.origin2, 0, M_UnitStaticPathingFlags(ent))) return;
    if (!G_FindUnitUnstuckPosition(ent, &ent->s.origin2, &position) ||
        !memcmp(&position, &ent->s.origin2, sizeof(position))) return;
    ent->s.origin2 = position;
    ent->s.origin.x = position.x;
    ent->s.origin.y = position.y;
    M_CheckGround(ent);
    gi.LinkEntity(ent);
}

void G_RunEntities(void) {
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *ent = globals.edicts+i;
        if (!ent->inuse) continue; /* freed edicts are memset and never re-sent; skip the per-frame clear */
        if (ent->reposition_pending) G_SettleRepositionedUnit(ent);
        ent->old_origin = ent->s.origin2;
        if (ent->sound && ent->sound->pending) {
            G_PlaySound(NULL, ent, CHAN_VOICE | CHAN_OWNER | CHAN_RELIABLE, ent->sound->pending,
                     G_SoundIndexVolume(ent->sound->pending), 0.0f, 0.0f);
            ent->sound->pending = 0;
        }
        if (ent->sound && ent->sound->owner_pending) {
            G_PlaySound(NULL, ent, CHAN_VOICE | CHAN_OWNER | CHAN_RELIABLE, ent->sound->owner_pending,
                     G_SoundIndexVolume(ent->sound->owner_pending), 0.0f, 0.0f);
            ent->sound->owner_pending = 0;
        }
        if (ent->sound && ent->sound->world_pending) {
            G_PlaySound(NULL, ent, CHAN_VOICE, ent->sound->world_pending,
                     G_SoundIndexVolume(ent->sound->world_pending), 1.0f, 0.0f);
            ent->sound->world_pending = 0;
            ent->sound->world_pending_event = EV_NONE;
        }
    }
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *ent = globals.edicts+i;
        if (!ent->inuse) continue;
        G_RunEntity(ent);
    }
    static edict_t *walkers[MAX_ENTITIES];
    uint32_t walked = 0;
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *ent = globals.edicts+i;
        if (!ent->inuse) continue;
        /* A new unit nobody told of (a Hippogryph Rider, a Rune of Rebirth's) enters in the frame it was made. A
         * trainee is made when it is queued here, and waits for ShowTrainedUnit. */
        if (!G_UnitHasFlag(ent, UNIT_FLAG_TRAINING)) G_UnitEnteredWorld(ent);
        if (!(ent->svflags & SVF_MONSTER) || !G_UnitIsWorldActive(ent)) continue;
        if (memcmp(&ent->old_origin, &ent->s.origin2, sizeof(vec2_t))) walkers[walked++] = ent;
    }
    G_TouchWalkers(walkers, walked);
    G_LookForUnitsInRange();
    G_RunRescues();
}

/* A late-frame death must reach its actions before deferred removal clears the dying unit. */
bool G_HasPendingDeathEvent(edict_t const *ent) {
    for (uint32_t i = level.events.read; i < level.events.write; i++) {
        gameEvent_t const *evt = G_QueuedEvent(i);
        if (G_IsDeathEvent(evt->type) && evt->edict == ent &&
            (!evt->edict_spawn_tracked || evt->edict_spawn_time == ent->spawn_time)) return true;
    }
    return false;
}

static bool events_running;
/* Region events a G_RunEventsNow pass held back, queued again when it ends: 1.29.2 ran a CreateUnit unit's enter
 * condition and actions after the script (#1275) while the same unit's order triggers ran inside CreateUnit (#1256). A
 * leave waits too: ReviveHero outside the region the Hero fell in ran it after the script (enter-while-away.j). So does
 * a unit in range: it ran on the next look, also for a Hero ReviveHero put there (enter-in-range.j). */
static gameEvent_t *events_held;
static uint32_t events_held_count, events_held_max;

static bool event_is_touch(EVENTTYPE type) {
    return type == EVENT_GAME_ENTER_REGION || type == EVENT_GAME_LEAVE_REGION || type == EVENT_UNIT_IN_RANGE;
}

static bool events_hold(gameEvent_t const *evt) {
    if (events_held_count == events_held_max) {
        uint32_t const max = events_held_max ? events_held_max * 2 : 16;
        gameEvent_t *grown = realloc(events_held, max * sizeof(*grown));
        if (!grown) {
            fprintf(stderr, "G_RunEventsNow: out of memory holding a region event; its trigger runs now\n");
            return false;
        }
        events_held = grown, events_held_max = max;
    }
    events_held[events_held_count++] = *evt;
    return true;
}

/* The order whose own event runs, where it was over before the event could: "stop" and 851974 of a unit taking up a
 * guard, each ended as it is given (G_PublishGuardOrders). Owner: events_execute; read by GetUnitCurrentOrder. */
typedef struct { edict_t const *unit; uint32_t id; } endedOrder_t;
static endedOrder_t events_ended_order;

uint32_t G_EndedOrderInItsEvent(edict_t const *unit) {
    return unit && events_ended_order.unit == unit ? events_ended_order.id : 0;
}

/* Fix (#3334): 1.29.2 runs an order's triggers inside the order, so GetUnitCurrentOrder reads a guard's "stop" and
 * 851974 there and 0 once CreateUnit is back (destroyer-form-orders.j, case "poor"); ours read 0 in both events. An
 * order a trigger gives the unit in there runs its own events first and takes the outer one's place. The on order of an
 * autocast that a unit is made with, or whose research comes, reads 0 there too (crow-landing-autocast.j, #3358). */
static void events_execute(gameEvent_t *evt, uint32_t n) {
    bool const issued = evt->type == EVENT_PLAYER_UNIT_ISSUED_ORDER || evt->type == EVENT_UNIT_ISSUED_ORDER;
    bool const guard = evt->value == ORDER_ID_NAMELESS || evt->value == (int32_t)G_OrderId("stop");
    endedOrder_t const outer = events_ended_order;
    if (issued) events_ended_order = MAKE(endedOrder_t, evt->edict, guard && !G_GetCurrentOrderId(evt->edict) ? evt->value : 0);
    G_ExecuteEvent(evt, n);
    if (issued) events_ended_order = outer.unit == evt->edict ? MAKE(endedOrder_t, NULL) : outer;
}

/* Dispatch every queued event in order. Each is taken off the queue before its triggers see it, so G_RunEventsNow
 * from inside one of them goes on with the next and never dispatches it twice. */
static void events_drain(uint32_t end) {
    for (levelEvents_t *e = &level.events; e->read < e->write && e->read < end;) {
        uint32_t const n = e->read++;
        /* A copy: a trigger condition that publishes can grow the queue and move every slot. The slot gets the
         * executed event back (a removed source cleared), as when the dispatcher worked on it in place. */
        gameEvent_t evt = *G_QueuedEvent(n);
        if (events_now && event_is_touch(evt.type) && events_hold(&evt)) continue;
        if (G_RegionEventsLast(&evt)) continue;
        events_execute(&evt, n);
        *G_QueuedEvent(n) = evt;
        /* The unit-scoped event is published last of an order's two (G_PublishIssuedImmediateOrder). */
        if (evt.type == EVENT_UNIT_ISSUED_ORDER && evt.edict && evt.edict->inuse &&
            (!evt.edict_spawn_tracked || evt.edict_spawn_time == evt.edict->spawn_time)) {
            G_IssuedOrderEventRan(evt.edict, (uint32_t)evt.value);
            if (evt.value == ORDER_ID_NAMELESS) S_AttackCompletionRan(evt.edict);
        }
    }
}

/* A dialog answer can also drain just the queue through that input, ahead of the first wakes. */
void G_RunEventsThrough(uint32_t end) {
    if (events_running) return; /* a handler's damage stays queued for this same pass */
    events_running = true;
    events_drain(end);
    events_running = false;
}

void G_RunEvents(void) { G_RunEventsThrough(UINT32_MAX); }

/* A cut channel needs live order state. Only dispatch its current scope, leaving the FIFO intact. */
void G_RunChannelEndScope(gameEvent_t *event) {
    G_ExecuteEvent(event, level.events.write);
}

/* A pawn's callbacks run before the item leaves the inventory. Dispatch only this sale's events, one at a time,
 * so a nested sale can finish inside its caller's action without running the remaining outer callbacks early. */
void G_RunPawnItemEventsNow(edict_t *carrier, edict_t *item, edict_t *shop) {
    static EVENTTYPE const types[] = {
        EVENT_PLAYER_UNIT_PAWN_ITEM, EVENT_UNIT_PAWN_ITEM, EVENT_PLAYER_UNIT_DROP_ITEM, EVENT_UNIT_DROP_ITEM
    };
    if (!level.vm) return;
    uint32_t const item_serial = item->serial;
    gameEvent_t evt = {
        .edict = carrier, .edict_spawn_time = carrier->spawn_time, .edict_spawn_tracked = true,
        .source = item, .source_spawn_time = item->spawn_time, .source_spawn_tracked = true,
        .sold_unit = shop, .sold_unit_spawn_time = shop->spawn_time,
    };
    FOR_LOOP(i, sizeof(types) / sizeof(*types)) {
        if (!item->inuse || item->serial != item_serial || G_IsDeferredFree(item)) break;
        evt.type = types[i];
        G_ExecuteEvent(&evt, level.events.write);
    }
}

#define MAX_EVENTS_NOW_DEPTH 16 // nested G_RunEventsNow calls; a spell an EFFECT trigger casts runs its own, and a
                                // map that casts again from each would recurse until the C stack ran out

/* Run the queued events' triggers now, their actions too, from inside a cast: a spell's SPELL_EFFECT triggers run
 * before its mana is spent and its effect lands (spell-cast-phases.md#trigger-events). Earlier queued events go
 * first, so an instant spell's CHANNEL and CAST still come before its EFFECT. */
void G_RunEventsNow(void) {
    static uint32_t depth;
    bool const was = events_now;

    if (!level.vm) return; /* no script, no trigger: the queue keeps its events for the frame's pass */
    if (depth >= MAX_EVENTS_NOW_DEPTH) {
        fprintf(stderr, "G_RunEventsNow: %u nested casts from triggers; the rest run on the frame's pass\n", depth);
        return;
    }
    depth++, events_now = true;
    events_drain(UINT32_MAX);
    events_now = was, depth--;
    FOR_LOOP(i, events_held_count) {
        gameEvent_t *queued = G_PublishEvent(NULL, EVENT_GAME_ENTER_REGION);
        if (queued) *queued = events_held[i];
    }
    events_held_count = 0;
}

#define MAX_DAMAGE_EVENT_DEPTH 16
static jassDamageEvent_t g_damage_stack[MAX_DAMAGE_EVENT_DEPTH];
static uint32_t g_damage_depth;

jassDamageEvent_t *G_CurrentDamageEvent(void) {
    return g_damage_depth ? &g_damage_stack[g_damage_depth - 1] : NULL;
}

static void damage_event_call(event_t const *registration, jassDamageEvent_t const *frame) {
    gameEvent_t const event = {
        .type = registration->type,
        .edict = frame->target,
        .source = frame->source && frame->source->inuse ? frame->source : NULL,
        .value = (int32_t)frame->damage,
        .amount = frame->damage,
        .is_attack = frame->is_attack,
    };
    if (G_EventFilterPasses(registration, &event)) event_call(registration->trigger, &event);
}

/* A callback can retire a subscription or add one while it runs. The current hit only reaches its captured
 * subscriptions. The generation check protects a reused slot, including during a nested hit. */
static void damage_event_target_handlers(jassDamageEvent_t *frame) {
    struct { uint32_t slot, generation; } local[16], *refs = local;
    uint32_t const high_water = G_EventRegistryHighWater();
    uint32_t count = 0;
    FOR_LOOP(i, high_water) {
        event_t *evt = &level.events.handlers[i];
        if (!evt->inuse || evt->type != EVENT_UNIT_DAMAGED || evt->subject != frame->target ||
            !G_EventSubjectIsCurrent(evt)) continue;
        if (count == sizeof(local) / sizeof(*local) && refs == local) {
            refs = gi.MemAlloc(high_water * sizeof(*refs));
            memcpy(refs, local, sizeof(local));
        }
        refs[count].slot = i;
        refs[count++].generation = evt->handle_generation;
    }
    FOR_LOOP(i, count) {
        event_t *evt = &level.events.handlers[refs[i].slot];
        if (!evt->inuse || evt->handle_generation != refs[i].generation || !G_EventSubjectIsCurrent(evt)) continue;
        damage_event_call(evt, frame);
        if (!frame->target->inuse || M_IsDead(frame->target)) break;
    }
    if (refs != local) gi.MemFree(refs);
}

/* Target-unit damage callbacks run after the player phase and before HP is reduced. Each can change the pending hit
 * through BlzSetEventDamage. Explicit zero notifications use the submitted amount, so editing a positive hit to zero
 * in the player phase still suppresses the target phase. */
float G_DispatchDamageEvent(jassDamageEvent_t *ev, bool pre_mitigation, bool deflected) {
    EVENTTYPE const player_ev = pre_mitigation ? EVENT_PLAYER_UNIT_DAMAGING : EVENT_PLAYER_UNIT_DAMAGED;
    edict_t *target = ev ? ev->target : NULL;
    edict_t *owner_ent;
    jassDamageEvent_t *frame;
    if (!ev || !level.vm || !target || !target->inuse || g_damage_depth >= MAX_DAMAGE_EVENT_DEPTH)
        return ev ? ev->damage : 0.0f;
    owner_ent = G_GetPlayerEntityByNumber(target->s.player);
    frame = &g_damage_stack[g_damage_depth++];
    *frame = *ev;
    for (uint32_t i = 0; i < G_EventRegistryHighWater(); ++i) {
        event_t *e = &level.events.handlers[i];
        bool match;
        if (!e->inuse || !G_EventSubjectIsCurrent(e)) continue;
        if (e->type == player_ev) match = (e->subject == owner_ent);
        else if (pre_mitigation && e->type == EVENT_UNIT_DAMAGING) match = (e->subject == target);
        else continue;
        if (!match) continue;
        damage_event_call(e, frame);
        if (!target->inuse || M_IsDead(target)) break;
    }
    if (!pre_mitigation && !deflected && (frame->damage > 0.0f || ev->damage <= 0.0f) &&
        target->inuse && !M_IsDead(target))
        damage_event_target_handlers(frame);
    *ev = *frame;
    g_damage_depth--;
    return ev->damage;
}

typedef struct {
    char prefix[256];
    char data[1024];
} jassSyncEvent_t;

#define MAX_SYNC_EVENT_DEPTH 8
static jassSyncEvent_t g_sync_stack[MAX_SYNC_EVENT_DEPTH];
static uint32_t g_sync_depth;

cstring_t G_CurrentSyncPrefix(void) {
    return g_sync_depth ? g_sync_stack[g_sync_depth - 1].prefix : "";
}

cstring_t G_CurrentSyncData(void) {
    return g_sync_depth ? g_sync_stack[g_sync_depth - 1].data : "";
}

/* Reforged BlzSendSyncData delivers a player's local string into the shared
 * game state so every machine observes identical mutations inside matching
 * EVENT_PLAYER_SYNC_DATA triggers. Run triggers with currentplayer cleared so
 * writes update shared globals rather than a single player's local lane. */
void G_PlayerSyncData(uint32_t player, cstring_t prefix, cstring_t data, bool from_server) {
    extern player_t *currentplayer;
    player_t *saved_player;
    jassSyncEvent_t *frame;

    if (!level.vm || !prefix || !*prefix || player >= MAX_PLAYERS || g_sync_depth >= MAX_SYNC_EVENT_DEPTH) return;
    frame = &g_sync_stack[g_sync_depth++];
    strlcpy(frame->prefix, prefix, sizeof(frame->prefix));
    strlcpy(frame->data, data ? data : "", sizeof(frame->data));
    saved_player = currentplayer;
    currentplayer = NULL;
    for (uint32_t i = 0; i < G_EventRegistryHighWater(); ++i) {
        event_t *evt = &level.events.handlers[i];
        if (!evt->inuse || evt->type != EVENT_PLAYER_SYNC_DATA || !evt->trigger) continue;
        if (!evt->subject || !evt->subject->client || evt->subject->client->ps.number != player) continue;
        if (!evt->variable || strcmp(evt->variable, frame->prefix)) continue;
        if (evt->state && !from_server) continue;
        jass_calltriggerevent_now(level.vm, evt->trigger,
            &(gameEvent_t){ .type = EVENT_PLAYER_SYNC_DATA, .player = player + 1 });
    }
    currentplayer = saved_player;
    g_sync_depth--;
}

/* Warcraft's stock CustomVictoryDialogBJ/CustomDefeatDialogBJ pauses a
 * single-player game after RemovePlayer().  If RemovePlayer ran from a JASS
 * action queued by this frame's first event pass, its result event was
 * published too late for that pass and the server scheduler will stop before
 * the next frame.  Drain only result events that are actively blocking a
 * pending result handoff; repeat for chained player removals, bounded by the
 * number of player slots. */
void G_DrainPausedResultEvents(void) {
    uint32_t passes = 0;

    if (!level.script_paused || !level.vm) return;

    while (passes++ < MAX_PLAYERS) {
        bool waiting = false;

        FOR_LOOP(i, game.max_clients) {
            gameClient_t *client = game.clients + i;
            if (client->jass.pending_game_result &&
                level.events.read < client->jass.pending_game_result_event) {
                waiting = true;
                break;
            }
        }
        if (!waiting) return;

        BZ_WC3_SCORE_LOG("frame drain paused result events pass=%u events=%u/%u",
            (unsigned)passes, (unsigned)level.events.read, (unsigned)level.events.write);
        G_RunEvents();
        jass_runevents(level.vm);
    }

    BZ_WC3_SCORE_LOG("frame drain paused result events stopped after %u passes events=%u/%u",
        (unsigned)MAX_PLAYERS, (unsigned)level.events.read, (unsigned)level.events.write);
}
