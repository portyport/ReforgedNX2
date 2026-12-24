#include "script/wait_clock.h"

static bool QuestPeonStageDebugEnabled(void) {
    return WC3_TUTORIAL_DEBUG_ENABLED();
}

static int32_t QuestPeonStageTriggerOrdinal(trigger_t *trigger) {
    return trigger ? (int32_t)(trigger - level.triggers) : -1L;
}

static bool SubgroupDebugTrigger(trigger_t *trigger) {
    int32_t ordinal = QuestPeonStageTriggerOrdinal(trigger);
    return ordinal >= 208 && ordinal <= 213;
}

static bool TutorialFlowDebugTrigger(trigger_t *trigger) {
    int32_t ordinal = QuestPeonStageTriggerOrdinal(trigger);
    return ordinal >= 120 && ordinal <= 165;
}

static void TutorialFlowDebugLogRegistration(trigger_t *trigger, EVENTTYPE type,
                                             edict_t *subject, cstring_t registration) {
    if (!QuestPeonStageDebugEnabled() || !TutorialFlowDebugTrigger(trigger)) return;
    fprintf(stderr,
            "WC3_TUTORIAL_FLOW register trigger=%ld via=%s event=%u subject=%ld disabled=%d\n",
            (long)QuestPeonStageTriggerOrdinal(trigger),
            registration ? registration : "unknown", (unsigned)type,
            subject ? (long)(subject - globals.edicts) : -1L,
            trigger ? (int)trigger->disabled : -1);
}

static void SubgroupDebugLogRegistration(trigger_t *trigger, EVENTTYPE type,
                                         edict_t *subject, cstring_t registration) {
    if (!QuestPeonStageDebugEnabled() || !SubgroupDebugTrigger(trigger)) return;
    fprintf(stderr,
            "WC3_SUBGROUP register trigger=%ld via=%s event=%u subject=%ld disabled=%d\n",
            (long)QuestPeonStageTriggerOrdinal(trigger),
            registration ? registration : "unknown", (unsigned)type,
            subject ? (long)(subject - globals.edicts) : -1L,
            trigger ? (int)trigger->disabled : -1);
}

static bool QuestPeonStageTrigger(trigger_t *trigger) {
    int32_t ordinal = QuestPeonStageTriggerOrdinal(trigger);
    return ordinal >= 95 && ordinal <= 106;
}

static void QuestPeonStageLogRegistration(trigger_t *trigger, EVENTTYPE type,
                                          edict_t *subject, cstring_t registration) {
    SubgroupDebugLogRegistration(trigger, type, subject, registration);
    TutorialFlowDebugLogRegistration(trigger, type, subject, registration);
    if (!QuestPeonStageDebugEnabled() || !QuestPeonStageTrigger(trigger)) return;
    fprintf(stderr,
            "WC3_QUEST_PEON register trigger=%ld via=%s event=%u subject=%ld disabled=%d\n",
            (long)QuestPeonStageTriggerOrdinal(trigger),
            registration ? registration : "unknown", (unsigned)type,
            subject ? (long)(subject - globals.edicts) : -1L,
            trigger ? (int)trigger->disabled : -1);
}

uint32_t CreateTrigger(jass_t *j) {
    uint32_t script_id = G_AllocJassObjectId(j);
    trigger_t *trigger = G_AllocJassTrigger();
    if (!trigger) {
        G_ReturnNewestJassObjectId(&script_id);
        jass_rterror(j, "CreateTrigger: trigger registry is full");
        return 0;
    }
    trigger->script_id = script_id;
    return jass_pushlighthandle(j, trigger, "trigger");
}
uint32_t DestroyTrigger(jass_t *j) {
    trigger_t *whichTrigger = jass_checkhandle(j, 1, "trigger");
    if (!whichTrigger) return 0;

    /* Trigger handles live for the map lifetime, so destruction retires every
     * registration and disables automatic dispatch without freeing the trigger
     * object underneath a currently executing condition or action. */
    whichTrigger->disabled = true;
    if (!whichTrigger->destroyed) {
        whichTrigger->destroyed = true;
        whichTrigger->destroyed_at = level.time;
        G_EndJassTriggerNumbers(whichTrigger);
    }
    FOR_LOOP(i, MAX_EVENTS) {
        event_t *event = &level.events.handlers[i];
        if (event->inuse && event->trigger == whichTrigger) G_RetireEvent(event);
    }
    return 0;
}
uint32_t ResetTrigger(jass_t *j) {
    trigger_t *whichTrigger = jass_checkhandle(j, 1, "trigger");
    if (whichTrigger && !whichTrigger->destroyed)
        whichTrigger->eval_count = whichTrigger->exec_count = 0;
    return 0;
}
uint32_t EnableTrigger(jass_t *j) {
    trigger_t *whichTrigger = jass_checkhandle(j, 1, "trigger");
    if (!whichTrigger) return 0;
    if (QuestPeonStageDebugEnabled() && QuestPeonStageTrigger(whichTrigger)) {
        jassContext_t const *ctx = jass_getcontext(j);
        cstring_t caller = ctx ? jass_functionname(ctx->func) : NULL;
        fprintf(stderr,
                "WC3_QUEST_PEON state trigger=%ld op=enable caller=\"%s\" was_disabled=%d\n",
                (long)QuestPeonStageTriggerOrdinal(whichTrigger),
                caller ? caller : "(native/root)", (int)whichTrigger->disabled);
    }
    if (QuestPeonStageDebugEnabled() && SubgroupDebugTrigger(whichTrigger)) {
        jassContext_t const *ctx = jass_getcontext(j);
        cstring_t caller = ctx ? jass_functionname(ctx->func) : NULL;
        fprintf(stderr,
                "WC3_SUBGROUP state trigger=%ld op=enable caller=\"%s\" was_disabled=%d\n",
                (long)QuestPeonStageTriggerOrdinal(whichTrigger),
                caller ? caller : "(native/root)", (int)whichTrigger->disabled);
    }
    if (QuestPeonStageDebugEnabled() && TutorialFlowDebugTrigger(whichTrigger)) {
        fprintf(stderr,
                "WC3_TUTORIAL_FLOW state trigger=%ld op=enable caller=\"%s\" was_disabled=%d\n",
                (long)QuestPeonStageTriggerOrdinal(whichTrigger),
                jass_currentfunctionname(j) ? jass_currentfunctionname(j) : "(native/root)",
                (int)whichTrigger->disabled);
    }
    whichTrigger->disabled = false;
    return 0;
}
uint32_t DisableTrigger(jass_t *j) {
    trigger_t *whichTrigger = jass_checkhandle(j, 1, "trigger");
    if (!whichTrigger) return 0;
    if (QuestPeonStageDebugEnabled() && QuestPeonStageTrigger(whichTrigger)) {
        jassContext_t const *ctx = jass_getcontext(j);
        cstring_t caller = ctx ? jass_functionname(ctx->func) : NULL;
        fprintf(stderr,
                "WC3_QUEST_PEON state trigger=%ld op=disable caller=\"%s\" was_disabled=%d\n",
                (long)QuestPeonStageTriggerOrdinal(whichTrigger),
                caller ? caller : "(native/root)", (int)whichTrigger->disabled);
    }
    if (QuestPeonStageDebugEnabled() && SubgroupDebugTrigger(whichTrigger)) {
        jassContext_t const *ctx = jass_getcontext(j);
        cstring_t caller = ctx ? jass_functionname(ctx->func) : NULL;
        fprintf(stderr,
                "WC3_SUBGROUP state trigger=%ld op=disable caller=\"%s\" was_disabled=%d\n",
                (long)QuestPeonStageTriggerOrdinal(whichTrigger),
                caller ? caller : "(native/root)", (int)whichTrigger->disabled);
    }
    if (QuestPeonStageDebugEnabled() && TutorialFlowDebugTrigger(whichTrigger)) {
        fprintf(stderr,
                "WC3_TUTORIAL_FLOW state trigger=%ld op=disable caller=\"%s\" was_disabled=%d\n",
                (long)QuestPeonStageTriggerOrdinal(whichTrigger),
                jass_currentfunctionname(j) ? jass_currentfunctionname(j) : "(native/root)",
                (int)whichTrigger->disabled);
    }
    whichTrigger->disabled = true;
    return 0;
}
uint32_t IsTriggerEnabled(jass_t *j) {
    trigger_t *whichTrigger = jass_checkhandle(j, 1, "trigger");
    if (!whichTrigger) return jass_pushboolean(j, 0);
    bool enabled = !whichTrigger->disabled;
    if (QuestPeonStageDebugEnabled() && TutorialFlowDebugTrigger(whichTrigger)) {
        char chain[256];
        jass_formatcallchain(j, chain, sizeof(chain));
        fprintf(stderr,
                "WC3_TUTORIAL_FLOW query trigger=%ld native=IsTriggerEnabled caller=\"%s\" disabled=%d result=%d chain=\"%s\"\n",
                (long)QuestPeonStageTriggerOrdinal(whichTrigger),
                jass_currentfunctionname(j) ? jass_currentfunctionname(j) : "(native/root)",
                (int)whichTrigger->disabled, (int)enabled, chain);
    }
    return jass_pushboolean(j, enabled);
}
uint32_t TriggerWaitOnSleeps(jass_t *j) {
    /* TODO: Store the per-trigger wait-on-sleeps flag once coroutine suspension exposes that state. */
    trigger_t *whichTrigger = jass_checkhandle(j, 1, "trigger");
    bool flag = jass_checkboolean(j, 2);
    if (QuestPeonStageDebugEnabled() && TutorialFlowDebugTrigger(whichTrigger)) {
        fprintf(stderr,
                "WC3_TUTORIAL_FLOW wait-on-sleeps trigger=%ld flag=%d caller=\"%s\" implementation=stub\n",
                (long)QuestPeonStageTriggerOrdinal(whichTrigger), (int)flag,
                jass_currentfunctionname(j) ? jass_currentfunctionname(j) : "(native/root)");
    }
    return 0;
}
uint32_t IsTriggerWaitOnSleeps(jass_t *j) {
    /* TODO: Return the stored per-trigger wait-on-sleeps flag once coroutine suspension exposes that state. */
    trigger_t *whichTrigger = jass_checkhandle(j, 1, "trigger");
    if (QuestPeonStageDebugEnabled() && TutorialFlowDebugTrigger(whichTrigger)) {
        fprintf(stderr,
                "WC3_TUTORIAL_FLOW is-wait-on-sleeps trigger=%ld caller=\"%s\" result=0 implementation=stub\n",
                (long)QuestPeonStageTriggerOrdinal(whichTrigger),
                jass_currentfunctionname(j) ? jass_currentfunctionname(j) : "(native/root)");
    }
    return jass_pushboolean(j, 0);
}
uint32_t GetTriggeringTrigger(jass_t *j) {
    jassContext_t const *ctx = jass_getcontext(j);
    if (ctx && QuestPeonStageDebugEnabled() && TutorialFlowDebugTrigger(ctx->trigger)) {
        char chain[256];
        jass_formatcallchain(j, chain, sizeof(chain));
        fprintf(stderr,
                "WC3_TUTORIAL_FLOW context trigger=%ld native=GetTriggeringTrigger caller=\"%s\" chain=\"%s\"\n",
                (long)QuestPeonStageTriggerOrdinal(ctx->trigger),
                jass_currentfunctionname(j) ? jass_currentfunctionname(j) : "(native/root)", chain);
    }
    return jass_pushlighthandle(j, ctx ? ctx->trigger : NULL, "trigger");
}
uint32_t GetTriggerEventId(jass_t *j) {
    int32_t *handle = jass_newhandle(j, sizeof(*handle), "eventid");
    *handle = jass_getcontext(j)->eventType;
    return 1;
}
uint32_t GetTriggerEvalCount(jass_t *j) {
    trigger_t const *whichTrigger = jass_checkhandle(j, 1, "trigger");
    return jass_pushinteger(j, whichTrigger && !whichTrigger->destroyed ? (int32_t)whichTrigger->eval_count : 0);
}
uint32_t GetTriggerExecCount(jass_t *j) {
    trigger_t const *whichTrigger = jass_checkhandle(j, 1, "trigger");
    return jass_pushinteger(j, whichTrigger && !whichTrigger->destroyed ? (int32_t)whichTrigger->exec_count : 0);
}
/* DestroyTrigger gives an event's number back with the trigger's, whatever became of its unit, region or item before.
 * 1.29.2 never gives back the one of an event about a timer, a dialog or a button that the script made, so those three
 * natives push theirs without this (#2897, handle-reuse-events.j). */
static uint32_t push_event(jass_t *j, event_t *event) {
    G_JoinJassEvent(event->trigger, event);
    return jass_pushlighthandle(j, G_EventHandle(event), "event");
}
/* Registrations own their subject/filter/limit data. Dispatch installs event
 * response context before conditions and actions, then restores it for nested
 * triggers; state-limit events fire on the qualifying transition. */
uint32_t TriggerRegisterVariableEvent(jass_t *j) {
    trigger_t *whichTrigger = jass_checkhandle(j, 1, "trigger");
    cstring_t varName = jass_checkstring(j, 2);
    string_t variable;
    uint32_t *opcode = jass_checkhandle(j, 3, "limitop");
    float limitval = jass_checknumber(j, 4);
    event_t *evt;
    if (!whichTrigger || !varName || !opcode) return jass_pushnullhandle(j, "event");
    evt = G_MakeEvent(EVENT_GAME_VARIABLE_LIMIT);
    if (!evt) return jass_pushnullhandle(j, "event");
    variable = gi.MemAlloc(strlen(varName) + 1); strcpy(variable, varName);
    evt->trigger = whichTrigger; evt->variable = variable; evt->limitop = *opcode; evt->limitval = limitval;
    QuestPeonStageLogRegistration(whichTrigger, EVENT_GAME_VARIABLE_LIMIT, NULL, "variable");
    return push_event(j, evt);
}
uint32_t TriggerRegisterTimerEvent(jass_t *j) {
    trigger_t *whichTrigger = jass_checkhandle(j, 1, "trigger");
    float timeout = jass_checknumber(j, 2);
    bool periodic = jass_checkboolean(j, 3);
    gtimer_t *timer;
    event_t *evt;
    if (!whichTrigger || !(timer = G_AllocJassTimer())) return jass_pushnullhandle(j, "event");
    G_TimerStart(timer, G_TimerTicks(timeout), periodic, NULL);
    if (!(evt = G_MakeEvent(EVENT_GAME_TIMER_EXPIRED))) return jass_pushnullhandle(j, "event");
    evt->trigger = whichTrigger; evt->timer = timer;
    QuestPeonStageLogRegistration(whichTrigger, EVENT_GAME_TIMER_EXPIRED, NULL, "timer");
    return push_event(j, evt);
}
uint32_t TriggerRegisterTimerExpireEvent(jass_t *j) {
    trigger_t *whichTrigger = jass_checkhandle(j, 1, "trigger");
    gtimer_t *timer = jass_checkhandle(j, 2, "timer");
    event_t *evt;
    if (!whichTrigger || !timer) return jass_pushnullhandle(j, "event");
    if (!(evt = G_MakeEvent(EVENT_GAME_TIMER_EXPIRED))) return jass_pushnullhandle(j, "event");
    evt->trigger = whichTrigger; evt->timer = timer;
    QuestPeonStageLogRegistration(whichTrigger, EVENT_GAME_TIMER_EXPIRED, NULL, "timer-expire");
    return jass_pushlighthandle(j, evt, "event");
}
uint32_t TriggerRegisterGameStateEvent(jass_t *j) {
    trigger_t *whichTrigger = jass_checkhandle(j, 1, "trigger");
    uint32_t *whichState = jass_checkhandle(j, 2, "gamestate");
    uint32_t *opcode = jass_checkhandle(j, 3, "limitop");
    float limitval = jass_checknumber(j, 4);
    event_t *evt = G_MakeEvent(EVENT_GAME_STATE_LIMIT);
    if (!evt) return jass_pushnullhandle(j, "event");
    evt->trigger = whichTrigger;
    evt->state = whichState ? *whichState : 0;
    evt->limitop = opcode ? *opcode : 0;
    evt->limitval = limitval;
    QuestPeonStageLogRegistration(whichTrigger, EVENT_GAME_STATE_LIMIT, NULL, "game-state");
    return push_event(j, evt);
}
uint32_t TriggerRegisterDialogEvent(jass_t *j) {
    trigger_t *trigger = jass_checkhandle(j, 1, "trigger");
    jassDialog_t *dialog = G_JassDialog(jass_checkhandle(j, 2, "dialog"));
    event_t *event;
    if (!trigger || !dialog || !(event = G_MakeEvent(EVENT_DIALOG_CLICK)))
        return jass_pushnullhandle(j, "event");
    event->trigger = trigger;
    event->dialog_id = dialog->id;
    return jass_pushlighthandle(j, event, "event");
}
uint32_t TriggerRegisterDialogButtonEvent(jass_t *j) {
    trigger_t *trigger = jass_checkhandle(j, 1, "trigger");
    jassDialogButton_t *button = G_JassDialogButton(jass_checkhandle(j, 2, "button"));
    event_t *event;
    if (!trigger || !button || !(event = G_MakeEvent(EVENT_DIALOG_BUTTON_CLICK)))
        return jass_pushnullhandle(j, "event");
    event->trigger = trigger;
    event->dialog_id = button->dialog_id;
    event->button_id = button->id;
    return jass_pushlighthandle(j, event, "event");
}
/* TODO: these events never fire here. 1.29.2 still gives each registration an event handle and its number; ours gave
 * null, so every handle made after one was off (#2897). */
static uint32_t api_register_unsupported(jass_t *j) {
    trigger_t *trigger = jass_checkhandle(j, 1, "trigger");
    event_t *event = trigger ? G_MakeEvent(EVENT_UNSUPPORTED) : NULL;
    if (!event) return jass_pushnullhandle(j, "event");
    event->trigger = trigger;
    return push_event(j, event);
}
uint32_t TriggerRegisterGameEvent(jass_t *j) {
    trigger_t *trigger = jass_checkhandle(j, 1, "trigger");
    uint32_t *game_event = jass_checkhandle(j, 2, "gameevent");
    event_t *registration;
    if (!trigger || !game_event) return jass_pushnullhandle(j, "event");
    if (*game_event != EVENT_GAME_SAVE && *game_event != EVENT_GAME_LOADED) return api_register_unsupported(j);
    registration = G_MakeEvent((EVENTTYPE)*game_event);
    if (!registration) return jass_pushnullhandle(j, "event");
    registration->trigger = trigger;
    return push_event(j, registration);
}

/* The engine has no tournament finish events. Use the ordinary melee results. */
uint32_t GetTournamentFinishSoonTimeRemaining(jass_t *j) {
    return jass_pushnumber(j, 0.0f);
}
uint32_t GetTournamentFinishNowRule(jass_t *j) {
    return jass_pushinteger(j, 0);
}
uint32_t GetTournamentFinishNowPlayer(jass_t *j) {
    return jass_pushnullhandle(j, "player");
}

uint32_t TriggerRegisterEnterRegion(jass_t *j) {
    trigger_t *whichTrigger = jass_checkhandle(j, 1, "trigger");
    handle_t region = jass_checkhandle(j, 2, "region");
    region_t *whichRegion = G_RegionFromHandle(region);
    jassFunc_t const *filter = jass_checkhandle(j, 3, "boolexpr");
    if (!whichTrigger || !whichRegion || !whichRegion->inuse) return jass_pushnullhandle(j, "event");
    event_t *evt = G_MakeEvent(EVENT_GAME_ENTER_REGION);
    if (!evt) return jass_pushnullhandle(j, "event");
    evt->trigger = whichTrigger;
    evt->filter = filter;
    evt->region = region;
    QuestPeonStageLogRegistration(whichTrigger, EVENT_GAME_ENTER_REGION, NULL, "enter-region");
    return push_event(j, evt);
}
uint32_t GetTriggeringRegion(jass_t *j) {
    jassContext_t const *context = jass_getcontext(j);
    handle_t region = context ? context->region : NULL;
    return region ? jass_pushlighthandle(j, region, "region") : jass_pushnullhandle(j, "region");
}
uint32_t TriggerRegisterLeaveRegion(jass_t *j) {
    trigger_t *whichTrigger = jass_checkhandle(j, 1, "trigger");
    handle_t region = jass_checkhandle(j, 2, "region");
    region_t *whichRegion = G_RegionFromHandle(region);
    jassFunc_t const *filter = jass_checkhandle(j, 3, "boolexpr");
    if (!whichTrigger || !whichRegion || !whichRegion->inuse) return jass_pushnullhandle(j, "event");
    event_t *evt = G_MakeEvent(EVENT_GAME_LEAVE_REGION);
    if (!evt) return jass_pushnullhandle(j, "event");
    evt->trigger = whichTrigger;
    evt->filter = filter;
    evt->region = region;
    QuestPeonStageLogRegistration(whichTrigger, EVENT_GAME_LEAVE_REGION, NULL, "leave-region");
    return push_event(j, evt);
}
uint32_t TriggerRegisterTrackableHitEvent(jass_t *j) {
    if (!jass_checkhandle(j, 2, "trackable")) return jass_pushnullhandle(j, "event");
    return api_register_unsupported(j);
}
uint32_t TriggerRegisterTrackableTrackEvent(jass_t *j) {
    if (!jass_checkhandle(j, 2, "trackable")) return jass_pushnullhandle(j, "event");
    return api_register_unsupported(j);
}
uint32_t TriggerRegisterPlayerEvent(jass_t *j) {
    trigger_t *whichTrigger = jass_checkhandle(j, 1, "trigger");
    player_t *whichPlayer = jass_checkhandle(j, 2, "player");
    EVENTTYPE *whichPlayerEvent = jass_checkhandle(j, 3, "playerevent");
    if (!whichTrigger || !whichPlayer || !whichPlayerEvent) return jass_pushnullhandle(j, "event");
    event_t *evt = G_MakeEvent(*whichPlayerEvent);
    if (!evt) return jass_pushnullhandle(j, "event");
    G_SetPlayerEventSubject(evt, PLAYER_ENT(whichPlayer));
    evt->trigger = whichTrigger;
    if (G_IsScriptMouseEvent(*whichPlayerEvent)) G_ScriptMouseListen(PLAYER_NUM(whichPlayer));
    QuestPeonStageLogRegistration(whichTrigger, *whichPlayerEvent, evt->subject, "player");
    return push_event(j, evt);
}
uint32_t GetTriggerPlayer(jass_t *j) {
    return jass_pushlighthandle(j, jass_getcontext(j)->playerState, "player");
}
uint32_t TriggerRegisterPlayerUnitEvent(jass_t *j) {
    trigger_t *whichTrigger = jass_checkhandle(j, 1, "trigger");
    player_t *whichPlayer = jass_checkhandle(j, 2, "player");
    EVENTTYPE *whichPlayerUnitEvent = jass_checkhandle(j, 3, "playerunitevent");
    jassFunc_t const *filter = jass_checkhandle(j, 4, "boolexpr");
    if (!whichTrigger || !whichPlayer || !whichPlayerUnitEvent) return jass_pushnullhandle(j, "event");
    event_t *evt = G_MakeEvent(*whichPlayerUnitEvent);
    if (!evt) return jass_pushnullhandle(j, "event");
    G_SetPlayerEventSubject(evt, PLAYER_ENT(whichPlayer));
    evt->trigger = whichTrigger;
    evt->filter = filter;
    QuestPeonStageLogRegistration(whichTrigger, *whichPlayerUnitEvent, evt->subject, "player-unit");
    if (WC3_TUTORIAL_DEBUG_ENABLED() &&
        (*whichPlayerUnitEvent == EVENT_PLAYER_UNIT_CONSTRUCT_START ||
         *whichPlayerUnitEvent == EVENT_PLAYER_UNIT_CONSTRUCT_FINISH)) {
        fprintf(stderr,
                "WC3_QUEST_BUILD register via=player-unit event=%u trigger=%ld player=%d subject=%ld disabled=%d\n",
                (unsigned)*whichPlayerUnitEvent,
                whichTrigger ? (long)(whichTrigger - level.triggers) : -1L,
                whichPlayer ? (int)PLAYER_NUM(whichPlayer) : -1,
                evt->subject ? (long)(evt->subject - globals.edicts) : -1L,
                whichTrigger ? (int)whichTrigger->disabled : -1);
    }
    return push_event(j, evt);
}
uint32_t TriggerRegisterPlayerAllianceChange(jass_t *j) {
    trigger_t *whichTrigger = jass_checkhandle(j, 1, "trigger");
    player_t *whichPlayer = jass_checkhandle(j, 2, "player");
    PLAYERALLIANCE *whichAlliance = jass_checkhandle(j, 3, "alliancetype");
    event_t *evt;
    if (!whichTrigger || !whichPlayer || !whichAlliance) return jass_pushnullhandle(j, "event");
    if (!(evt = G_MakeEvent(EVENT_PLAYER_ALLIANCE_CHANGED))) return jass_pushnullhandle(j, "event");
    G_SetPlayerEventSubject(evt, PLAYER_ENT(whichPlayer));
    evt->trigger = whichTrigger;
    evt->state = *whichAlliance;
    return push_event(j, evt);
}
/* "Player's Property becomes Operator Value" (TriggerStrings.txt): the trigger runs when the state enters the limit.
 * Tower defenses start each level on the creep player's food used becoming 0. The state at registration is the
 * baseline, so a limit already met does not fire until the state leaves it and comes back. */
uint32_t TriggerRegisterPlayerStateEvent(jass_t *j) {
    trigger_t *whichTrigger = jass_checkhandle(j, 1, "trigger");
    player_t *whichPlayer = jass_checkhandle(j, 2, "player");
    PLAYERSTATE *whichState = jass_checkhandle(j, 3, "playerstate");
    uint32_t *opcode = jass_checkhandle(j, 4, "limitop");
    float limitval = jass_checknumber(j, 5);
    event_t *evt;
    if (!whichTrigger || !whichPlayer || !whichState || !opcode) return jass_pushnullhandle(j, "event");
    if (*whichState >= MAX_STATS || *opcode > WC3_LIMITOP_NOT_EQUAL) {
        fprintf(stderr, "WC3 TriggerRegisterPlayerStateEvent: unsupported state %u or limit operator %u\n",
                (unsigned)*whichState, (unsigned)*opcode);
        return jass_pushnullhandle(j, "event");
    }
    if (!(evt = G_MakeEvent(EVENT_PLAYER_STATE_LIMIT))) return jass_pushnullhandle(j, "event");
    G_SetPlayerEventSubject(evt, PLAYER_ENT(whichPlayer));
    evt->trigger = whichTrigger; evt->state = *whichState; evt->limitop = *opcode; evt->limitval = limitval;
    evt->limit_seen = G_PlayerStateValue(PLAYER_NUM(whichPlayer), *whichState);
    QuestPeonStageLogRegistration(whichTrigger, EVENT_PLAYER_STATE_LIMIT, evt->subject, "player-state");
    return push_event(j, evt);
}
uint32_t TriggerRegisterPlayerChatEvent(jass_t *j) {
    trigger_t *whichTrigger = jass_checkhandle(j, 1, "trigger");
    player_t *whichPlayer = jass_checkhandle(j, 2, "player");
    cstring_t chatMessageToDetect = jass_checkstring(j, 3);
    bool exactMatchOnly = jass_checkboolean(j, 4);
    event_t *evt;
    if (!whichTrigger || !whichPlayer) return jass_pushnullhandle(j, "event");
    if (!(evt = G_MakeEvent(EVENT_PLAYER_CHAT))) return jass_pushnullhandle(j, "event");
    G_SetPlayerEventSubject(evt, PLAYER_ENT(whichPlayer));
    evt->trigger = whichTrigger;
    evt->state = exactMatchOnly;
    {
        /* G_RetireEvent releases `variable` through gi.MemFree. */
        size_t const size = strlen(chatMessageToDetect ? chatMessageToDetect : "") + 1;
        string_t pattern = gi.MemAlloc(size);
        memcpy(pattern, chatMessageToDetect ? chatMessageToDetect : "", size);
        evt->variable = pattern;
    }
    return push_event(j, evt);
}
/* Fires whichTrigger when whichWidget, a unit, a destructable or an item, dies. 1.29.2 has an event of its own for it
 * that names the widget alone (widget-death-events.md). It was EVENT_UNIT_DEATH here, so a tree's or an item's trigger
 * read a dying unit and a killer, and a unit's ran after the unit's other death triggers. */
uint32_t TriggerRegisterDeathEvent(jass_t *j) {
    trigger_t *whichTrigger = jass_checkhandle(j, 1, "trigger");
    edict_t *whichWidget = jass_checkhandle(j, 2, "widget");
    if (!whichTrigger || !whichWidget) return jass_pushnullhandle(j, "event");
    event_t *evt = G_MakeEvent(EVENT_WIDGET_DEATH);
    if (!evt) return jass_pushnullhandle(j, "event");
    G_SetEventSubject(evt, whichWidget);
    evt->trigger = whichTrigger;
    QuestPeonStageLogRegistration(whichTrigger, EVENT_WIDGET_DEATH, evt->subject, "death");
    return push_event(j, evt);
}
uint32_t TriggerRegisterUnitStateEvent(jass_t *j) {
    trigger_t *whichTrigger = jass_checkhandle(j, 1, "trigger");
    edict_t *whichUnit = jass_checkhandle(j, 2, "unit");
    uint32_t *whichState = jass_checkhandle(j, 3, "unitstate");
    uint32_t *opcode = jass_checkhandle(j, 4, "limitop");
    float limitval = jass_checknumber(j, 5);
    if (!whichTrigger || !whichUnit || !whichState || !opcode)
        return jass_pushnullhandle(j, "event");
    if (*whichState != UNIT_STATE_LIFE) {
        fprintf(stderr, "WC3 TriggerRegisterUnitStateEvent: unsupported state %u\n", (unsigned)*whichState);
        return jass_pushnullhandle(j, "event");
    }
    if (*opcode > WC3_LIMITOP_NOT_EQUAL) {
        fprintf(stderr, "WC3 TriggerRegisterUnitStateEvent: unsupported limit operator %u\n", (unsigned)*opcode);
        return jass_pushnullhandle(j, "event");
    }
    event_t *evt = G_MakeEvent(EVENT_GAME_STATE_LIMIT);
    if (!evt) return jass_pushnullhandle(j, "event");
    evt->trigger = whichTrigger;
    G_SetEventSubject(evt, whichUnit);
    evt->state = *whichState;
    evt->limitop = *opcode;
    evt->limitval = limitval;
    QuestPeonStageLogRegistration(whichTrigger, EVENT_GAME_STATE_LIMIT, whichUnit, "unit-state");
    return push_event(j, evt);
}
uint32_t TriggerRegisterUnitEvent(jass_t *j) {
    trigger_t *whichTrigger = jass_checkhandle(j, 1, "trigger");
    edict_t *whichUnit = jass_checkhandle(j, 2, "unit");
    EVENTTYPE *whichEvent = jass_checkhandle(j, 3, "unitevent");
    if (!whichTrigger || !whichUnit || !whichEvent) {
        return jass_pushnullhandle(j, "event");
    }
    event_t *evt = G_MakeEvent(*whichEvent);
    if (!evt) return jass_pushnullhandle(j, "event");
    G_SetEventSubject(evt, whichUnit);
    evt->trigger = whichTrigger;
    QuestPeonStageLogRegistration(whichTrigger, *whichEvent, evt->subject, "unit");
    if (WC3_TUTORIAL_DEBUG_ENABLED() &&
        *whichEvent == EVENT_UNIT_CONSTRUCT_FINISH) {
        fprintf(stderr,
                "WC3_QUEST_BUILD register via=unit event=%u trigger=%ld unit=%ld id=%.4s disabled=%d\n",
                (unsigned)*whichEvent,
                whichTrigger ? (long)(whichTrigger - level.triggers) : -1L,
                whichUnit ? (long)(whichUnit - globals.edicts) : -1L,
                whichUnit ? (cstring_t)&whichUnit->class_id : "----",
                whichTrigger ? (int)whichTrigger->disabled : -1);
    }
    return push_event(j, evt);
}
uint32_t TriggerRegisterFilterUnitEvent(jass_t *j) {
    trigger_t *whichTrigger = jass_checkhandle(j, 1, "trigger");
    edict_t *whichUnit = jass_checkhandle(j, 2, "unit");
    EVENTTYPE *whichEvent = jass_checkhandle(j, 3, "unitevent");
    jassFunc_t const *filter = jass_checkhandle(j, 4, "boolexpr");
    if (!whichTrigger || !whichUnit || !whichEvent) return jass_pushnullhandle(j, "event");
    if (!G_FilterUnitEventRuns(*whichEvent)) return api_register_unsupported(j);
    event_t *evt = G_MakeEvent(*whichEvent);
    if (!evt) return jass_pushnullhandle(j, "event");
    G_SetEventSubject(evt, whichUnit);
    evt->trigger = whichTrigger;
    evt->filter = filter;
    return push_event(j, evt);
}
uint32_t TriggerRegisterUnitInRange(jass_t *j) {
    trigger_t *whichTrigger = jass_checkhandle(j, 1, "trigger");
    edict_t *whichUnit = jass_checkhandle(j, 2, "unit");
    float range = jass_checknumber(j, 3);
    jassFunc_t const *filter = jass_checkhandle(j, 4, "boolexpr");
    if (!whichTrigger || !whichUnit) return jass_pushnullhandle(j, "event");
    event_t *evt = G_MakeEvent(EVENT_UNIT_IN_RANGE);
    if (!evt) return jass_pushnullhandle(j, "event");
    G_SetEventSubject(evt, whichUnit);
    evt->trigger = whichTrigger;
    evt->range = range;
    evt->filter = filter;
    QuestPeonStageLogRegistration(whichTrigger, EVENT_UNIT_IN_RANGE, evt->subject, "unit-in-range");
    return push_event(j, evt);
}
uint32_t TriggerAddCondition(jass_t *j) {
    trigger_t *whichTrigger = jass_checkhandle(j, 1, "trigger");
    if (!whichTrigger) return jass_pushnullhandle(j, "triggercondition");
    gTriggerCondition_t *condition = gi.MemAlloc(sizeof(gTriggerCondition_t));
    condition->expr = jass_checkhandle(j, 2, "boolexpr");
    condition->next = NULL;
    condition->script_id = G_AllocJassObjectId(j);
    /* Evaluation follows the list in registration order. */
    PUSH_BACK(gTriggerCondition_t, condition, whichTrigger->conditions);
    if (QuestPeonStageDebugEnabled() && QuestPeonStageTrigger(whichTrigger)) {
        cstring_t func = condition->expr ? jass_functionname(condition->expr) : NULL;
        fprintf(stderr,
                "WC3_QUEST_PEON definition trigger=%ld add=condition func=\"%s\" disabled=%d\n",
                (long)QuestPeonStageTriggerOrdinal(whichTrigger),
                func ? func : "(anonymous)", (int)whichTrigger->disabled);
    }
    if (QuestPeonStageDebugEnabled() && SubgroupDebugTrigger(whichTrigger)) {
        cstring_t func = condition->expr ? jass_functionname(condition->expr) : NULL;
        fprintf(stderr,
                "WC3_SUBGROUP definition trigger=%ld add=condition func=\"%s\" disabled=%d\n",
                (long)QuestPeonStageTriggerOrdinal(whichTrigger),
                func ? func : "(anonymous)", (int)whichTrigger->disabled);
    }
    if (QuestPeonStageDebugEnabled() && TutorialFlowDebugTrigger(whichTrigger)) {
        cstring_t func = condition->expr ? jass_functionname(condition->expr) : NULL;
        fprintf(stderr,
                "WC3_TUTORIAL_FLOW definition trigger=%ld add=condition func=\"%s\" disabled=%d\n",
                (long)QuestPeonStageTriggerOrdinal(whichTrigger),
                func ? func : "(anonymous)", (int)whichTrigger->disabled);
    }
    return jass_pushlighthandle(j, condition, "triggercondition");
}
static void condition_free(gTriggerCondition_t *condition) {
    G_EndJassNumber(condition->script_id);
    gi.MemFree(condition);
}
uint32_t TriggerRemoveCondition(jass_t *j) {
    trigger_t *whichTrigger = jass_checkhandle(j, 1, "trigger");
    gTriggerCondition_t *whichCondition = jass_checkhandle(j, 2, "triggercondition");
    if (!whichTrigger || !whichCondition) return 0;
    REMOVE_FROM_LIST(gTriggerCondition_t, whichCondition, whichTrigger->conditions, condition_free);
    return 0;
}
uint32_t TriggerClearConditions(jass_t *j) {
    trigger_t *whichTrigger = jass_checkhandle(j, 1, "trigger");
    if (!whichTrigger) return 0;
    /* DELETE_LIST frees the nodes without resetting the owning pointer. */
    gTriggerCondition_t *conditions = whichTrigger->conditions;
    whichTrigger->conditions = NULL;
    DELETE_LIST(gTriggerCondition_t, conditions, condition_free);
    return 0;
}
uint32_t TriggerAddAction(jass_t *j) {
    trigger_t *whichTrigger = jass_checkhandle(j, 1, "trigger");
    if (!whichTrigger) return jass_pushnullhandle(j, "triggeraction");
    gTriggerAction_t *action = gi.MemAlloc(sizeof(gTriggerAction_t));
    action->func = jass_checkcode(j, 2);
    action->next = NULL;
    action->script_id = G_AllocJassObjectId(j);
    /* Dispatch starts each action in the order it was added. */
    PUSH_BACK(gTriggerAction_t, action, whichTrigger->actions);
    if (QuestPeonStageDebugEnabled() && QuestPeonStageTrigger(whichTrigger)) {
        cstring_t func = action->func ? jass_functionname(action->func) : NULL;
        fprintf(stderr,
                "WC3_QUEST_PEON definition trigger=%ld add=action func=\"%s\" disabled=%d\n",
                (long)QuestPeonStageTriggerOrdinal(whichTrigger),
                func ? func : "(anonymous)", (int)whichTrigger->disabled);
    }
    if (QuestPeonStageDebugEnabled() && SubgroupDebugTrigger(whichTrigger)) {
        cstring_t func = action->func ? jass_functionname(action->func) : NULL;
        fprintf(stderr,
                "WC3_SUBGROUP definition trigger=%ld add=action func=\"%s\" disabled=%d\n",
                (long)QuestPeonStageTriggerOrdinal(whichTrigger),
                func ? func : "(anonymous)", (int)whichTrigger->disabled);
    }
    if (QuestPeonStageDebugEnabled() && TutorialFlowDebugTrigger(whichTrigger)) {
        cstring_t func = action->func ? jass_functionname(action->func) : NULL;
        fprintf(stderr,
                "WC3_TUTORIAL_FLOW definition trigger=%ld add=action func=\"%s\" disabled=%d\n",
                (long)QuestPeonStageTriggerOrdinal(whichTrigger),
                func ? func : "(anonymous)", (int)whichTrigger->disabled);
    }
    return jass_pushlighthandle(j, action, "triggeraction");
}
static void action_free(gTriggerAction_t *action) {
    G_EndJassNumber(action->script_id);
    gi.MemFree(action);
}
uint32_t TriggerRemoveAction(jass_t *j) {
    trigger_t *whichTrigger = jass_checkhandle(j, 1, "trigger");
    gTriggerAction_t *whichAction = jass_checkhandle(j, 2, "triggeraction");
    if (!whichTrigger || !whichAction) return 0;
    REMOVE_FROM_LIST(gTriggerAction_t, whichAction, whichTrigger->actions, action_free);
    return 0;
}
uint32_t TriggerClearActions(jass_t *j) {
    trigger_t *whichTrigger = jass_checkhandle(j, 1, "trigger");
    if (whichTrigger) G_LoseTriggerActions(whichTrigger);
    return 0;
}
uint32_t TriggerSleepAction(jass_t *j) {
    float const timeout = jass_checknumber(j, 1);
    jassContext_t const *ctx = jass_getcontext(j);
    bool const skip = G_SkipCutscene();
    uint32_t const now = gi.GetTime();
    uint32_t const timer_at = !skip && level.timer_at <= now ? level.timer_at : 0;
    uint32_t const start = timer_at ? timer_at : now;
    /* Use the timer's precision before comparing deadlines. The JASS literal 0.1 can parse as
     * 100.0000076 ms, putting a wait on the wrong side of an exact turn. */
    float const clamped = timeout > 0.0f ? MIN(timeout, (float)UINT32_MAX) : 0.0f;
    double msec = (double)G_TimerTicks(clamped) / TIMER_TICKS_PER_MS;
    bool const resumed = jass_resuming(j);
    /* A timer can start a wait between turns. A resumed wait crosses its deadline, except for the
     * pending dispatch that also accepts a dialog pause. Non-resumed waits from frame events
     * (timer_at == 0) previously fell through to integer truncation and woke a turn early on
     * sub-millisecond or speed-scaled requests; always ceil them while keeping zero waits yielding. */
    if (skip) msec = MIN(msec, 1.0);
    else {
        uint32_t const active = jass_waitstep(j);
        uint32_t const step = active ? active : G_ScriptStep();
        msec *= (double)step / FRAMETIME;
        if (resumed && (!level.pause.dialog || msec > step)) msec = floor(msec) + 1.0;
        else msec = MAX(ceil(msec), timer_at && timer_at == now ? 1.0 : 0.0);
    }
    uint32_t const delay = (uint32_t)MIN(msec, (double)(UINT32_MAX - start));
    if (QuestPeonStageDebugEnabled() && ctx && TutorialFlowDebugTrigger(ctx->trigger)) {
        char chain[256];
        jass_formatcallchain(j, chain, sizeof(chain));
        fprintf(stderr,
                "WC3_TUTORIAL_FLOW sleep trigger=%ld native=TriggerSleepAction msec=%lu chain=\"%s\"\n",
                (long)QuestPeonStageTriggerOrdinal(ctx->trigger),
                (unsigned long)delay, chain);
    }
    jass_sleepuntil(j, start + delay, resumed || !timer_at || timer_at == now);
    return 0;
}
uint32_t TriggerWaitForSound(jass_t *j) {
    gsound_t *s = jass_checkhandle(j, 1, "sound");
    float offset = jass_checknumber(j, 2);
    jassContext_t const *ctx = jass_getcontext(j);
    uint32_t duration = G_JassSoundRemainingDuration(s);
    double wait_msec_f = (double)duration - (double)offset * 1000.0;
    bool const skip_cutscene = G_SkipCutscene();
    uint32_t wait_msec = skip_cutscene ? 1 : 0;
    if (!skip_cutscene && wait_msec_f > 0.0)
        wait_msec = wait_msec_f >= UINT32_MAX ? UINT32_MAX : (uint32_t)wait_msec_f;
    if (QuestPeonStageDebugEnabled() && ctx && TutorialFlowDebugTrigger(ctx->trigger)) {
        char chain[256];
        jass_formatcallchain(j, chain, sizeof(chain));
        fprintf(stderr,
                "WC3_TUTORIAL_FLOW sleep trigger=%ld native=TriggerWaitForSound sound_msec=%lu remaining_msec=%lu offset=%.3f wait_msec=%lu chain=\"%s\"\n",
                (long)QuestPeonStageTriggerOrdinal(ctx->trigger),
                (unsigned long)(s ? s->duration : 0), (unsigned long)duration, offset, (unsigned long)wait_msec, chain);
    }
    jass_sleep(j, wait_msec);
    return 0;
}
uint32_t TriggerEvaluate(jass_t *j) {
    trigger_t *whichTrigger = jass_checkhandle(j, 1, "trigger");
    jassContext_t const *context = jass_getcontext(j);
    bool result = jass_evaluatetrigger(j, whichTrigger, context ? context->unit : NULL);
    if (QuestPeonStageDebugEnabled() && QuestPeonStageTrigger(whichTrigger)) {
        jassContext_t const *ctx = jass_getcontext(j);
        cstring_t caller = ctx ? jass_functionname(ctx->func) : NULL;
        fprintf(stderr,
                "WC3_QUEST_PEON direct trigger=%ld op=evaluate caller=\"%s\" disabled=%d result=%d\n",
                (long)QuestPeonStageTriggerOrdinal(whichTrigger),
                caller ? caller : "(native/root)", (int)whichTrigger->disabled, result);
    }
    if (QuestPeonStageDebugEnabled() && SubgroupDebugTrigger(whichTrigger)) {
        jassContext_t const *ctx = jass_getcontext(j);
        cstring_t caller = ctx ? jass_functionname(ctx->func) : NULL;
        fprintf(stderr,
                "WC3_SUBGROUP direct trigger=%ld op=evaluate caller=\"%s\" disabled=%d result=%d\n",
                (long)QuestPeonStageTriggerOrdinal(whichTrigger),
                caller ? caller : "(native/root)", (int)whichTrigger->disabled, result);
    }
    if (QuestPeonStageDebugEnabled() && TutorialFlowDebugTrigger(whichTrigger)) {
        fprintf(stderr,
                "WC3_TUTORIAL_FLOW direct trigger=%ld op=evaluate caller=\"%s\" disabled=%d result=%d\n",
                (long)QuestPeonStageTriggerOrdinal(whichTrigger),
                jass_currentfunctionname(j) ? jass_currentfunctionname(j) : "(native/root)",
                (int)whichTrigger->disabled, result);
    }
    return jass_pushboolean(j, result);
}
uint32_t TriggerExecute(jass_t *j) {
    trigger_t *whichTrigger = jass_checkhandle(j, 1, "trigger");
    jassContext_t const *context = jass_getcontext(j);
    if (QuestPeonStageDebugEnabled() && QuestPeonStageTrigger(whichTrigger)) {
        jassContext_t const *ctx = jass_getcontext(j);
        cstring_t caller = ctx ? jass_functionname(ctx->func) : NULL;
        fprintf(stderr,
                "WC3_QUEST_PEON direct trigger=%ld op=execute caller=\"%s\" disabled=%d\n",
                (long)QuestPeonStageTriggerOrdinal(whichTrigger),
                caller ? caller : "(native/root)", (int)whichTrigger->disabled);
    }
    if (QuestPeonStageDebugEnabled() && SubgroupDebugTrigger(whichTrigger)) {
        jassContext_t const *ctx = jass_getcontext(j);
        cstring_t caller = ctx ? jass_functionname(ctx->func) : NULL;
        fprintf(stderr,
                "WC3_SUBGROUP direct trigger=%ld op=execute caller=\"%s\" disabled=%d\n",
                (long)QuestPeonStageTriggerOrdinal(whichTrigger),
                caller ? caller : "(native/root)", (int)whichTrigger->disabled);
    }
    if (QuestPeonStageDebugEnabled() && TutorialFlowDebugTrigger(whichTrigger)) {
        fprintf(stderr,
                "WC3_TUTORIAL_FLOW direct trigger=%ld op=execute caller=\"%s\" disabled=%d\n",
                (long)QuestPeonStageTriggerOrdinal(whichTrigger),
                jass_currentfunctionname(j) ? jass_currentfunctionname(j) : "(native/root)",
                (int)whichTrigger->disabled);
    }
    jass_executetrigger(j, whichTrigger, context ? context->unit : NULL);
    return 0;
}
uint32_t TriggerExecuteWait(jass_t *j) {
    trigger_t *whichTrigger = jass_checkhandle(j, 1, "trigger");
    jassContext_t const *context = jass_getcontext(j);
    if (QuestPeonStageDebugEnabled() && TutorialFlowDebugTrigger(whichTrigger)) {
        fprintf(stderr,
                "WC3_TUTORIAL_FLOW direct trigger=%ld op=execute-wait caller=\"%s\"\n",
                (long)QuestPeonStageTriggerOrdinal(whichTrigger),
                jass_currentfunctionname(j) ? jass_currentfunctionname(j) : "(native/root)");
    }
    jass_executetriggerwait(j, whichTrigger, context ? context->unit : NULL);
    return 0;
}
/* Null in the death of a tree or an item, which it used to answer as a unit. */
uint32_t GetTriggerUnit(jass_t *j) {
    edict_t *unit = jass_triggerunit(jass_getcontext(j));
    return jass_pushlighthandle(j, G_IsItem(unit) || G_IsDestructable(unit) ? NULL : unit, "unit");
}
uint32_t GetTriggerWidget(jass_t *j) {
    /* The widget whose event fired this trigger.  Units/destructables/items are
     * all edicts, and the dispatcher passes the subject edict in as the context
     * unit (jass_executetrigger), so a death-registered trigger sees the dying
     * destructable here — e.g. SaveDyingWidget -> WidgetDropItem loot drops. */
    return JassPushWidget(j, jass_getcontext(j)->unit);
}

uint32_t GetTriggerDestructable(jass_t *j) {
    edict_t *widget = jass_getcontext(j)->unit;
    return jass_pushlighthandle(j, G_IsDestructable(widget) ? widget : NULL, "destructable");
}
uint32_t BlzTriggerRegisterPlayerSyncEvent(jass_t *j) {
    trigger_t *whichTrigger = jass_checkhandle(j, 1, "trigger");
    player_t *whichPlayer = jass_checkhandle(j, 2, "player");
    cstring_t prefix = jass_checkstring(j, 3);
    bool fromServer = jass_checkboolean(j, 4);
    event_t *evt;
    if (!whichTrigger || !whichPlayer || !prefix || !*prefix) return jass_pushnullhandle(j, "event");
    if (!(evt = G_MakeEvent(EVENT_PLAYER_SYNC_DATA))) return jass_pushnullhandle(j, "event");
    G_SetPlayerEventSubject(evt, PLAYER_ENT(whichPlayer));
    evt->trigger = whichTrigger;
    evt->state = fromServer ? 1u : 0u;
    {
        size_t const size = strlen(prefix) + 1;
        string_t copy = gi.MemAlloc(size);
        memcpy(copy, prefix, size);
        evt->variable = copy;
    }
    return push_event(j, evt);
}
uint32_t BlzSendSyncData(jass_t *j) {
    cstring_t prefix;
    cstring_t data;
    uint32_t player;
    API_EACH_PLAYER(BlzSendSyncData);
    prefix = jass_checkstring(j, 1);
    data = jass_checkstring(j, 2);
    if (!currentplayer || !prefix || !*prefix) return jass_pushboolean(j, false);
    player = PLAYER_NUM(currentplayer);
    if (!G_PlayerInMap(player)) return jass_pushboolean(j, false);
    G_PlayerSyncData(player, prefix, data, false);
    return jass_pushboolean(j, true);
}
uint32_t BlzGetTriggerSyncPrefix(jass_t *j) { return jass_pushstring(j, G_CurrentSyncPrefix()); }
uint32_t BlzGetTriggerSyncData(jass_t *j) { return jass_pushstring(j, G_CurrentSyncData()); }
