#include "ai/bot_save.h"

/* Loading shares the exact script stack with startup. Only G_BotStart schedules main or builds a town. */
bool G_BotLoadProgram(bot_t *bot, bool restoring) {
    cstring_t files[] = { "Scripts\\common.j", "Scripts\\common.ai", bot->script };
    JASSMODE mode = restoring ? JASS_MODE_AI_RESTORE : JASS_MODE_AI;
    G_InitJassHost();
    bot->vm = jass_newstate();
    FOR_LOOP(i, sizeof(files) / sizeof(*files)) {
        if (jass_dofile_ex(bot->vm, files[i], i ? mode : JASS_MODE_JASS)) continue;
        fprintf(stderr, "WC3 AI: player %u could not load %s\n", PLAYER_NUM(bot->player), files[i]);
        return false;
    }
    return true;
}

typedef struct {
    jassSnapshot_t *stream;
    bool reading;
} botSave_t;

/* One field order for both directions. Never transfer an allocation or a VM pointer. */
#define BOT_FIELD(value) do { \
    if (!io->stream->transfer(io->stream->context, &(value), sizeof(value))) return false; \
} while (0)
#define BOT_ARRAY(list) do { \
    BOT_FIELD(ARRAY_COUNT(list)); \
    if (ARRAY_COUNT(list) > MAX_ENTITIES) return false; \
    if (io->reading && ARRAY_COUNT(list)) list = gi.MemAlloc(ARRAY_COUNT(list) * sizeof(*list)); \
} while (0)

/* Even a dead unit's slot can still be tracked with its old spawn time. */
static bool bot_ref(botSave_t *io, edict_t **ent) {
    int32_t index = io->reading || !*ent ? -1 : (int32_t)(*ent - g_edicts);
    BOT_FIELD(index);
    if (index < -1 || index >= (int32_t)globals.max_edicts) return false;
    if (io->reading) *ent = index < 0 ? NULL : g_edicts + index;
    return true;
}

static bool bot_captain(botSave_t *io, botCaptain_t *cap) {
    BOT_ARRAY(cap->units);
    FOR_LOOP(i, ARRAY_COUNT(cap->units)) if (!bot_ref(io, &cap->units[i]) || !cap->units[i]) return false;
    BOT_FIELD(cap->claimed);
    BOT_FIELD(cap->desired);
    BOT_FIELD(cap->full);
    BOT_FIELD(cap->called);
    BOT_FIELD(cap->home_valid);
    BOT_FIELD(cap->fresh);
    BOT_FIELD(cap->apart);
    BOT_FIELD(cap->home);
    BOT_FIELD(cap->goal);
    BOT_FIELD(cap->home_widget);
    BOT_FIELD(cap->at);
    BOT_FIELD(cap->pace);
    if (!bot_ref(io, &cap->target) || !bot_ref(io, &cap->foe)) return false;
    BOT_FIELD(cap->born);
    BOT_FIELD(cap->foe_born);
    BOT_FIELD(cap->foe_at);
    BOT_FIELD(cap->blow);
    BOT_FIELD(cap->turned);
    BOT_FIELD(cap->state);
    return cap->claimed <= ARRAY_COUNT(cap->units) && (uint32_t)cap->state <= BOT_CAPTAIN_RETREATING;
}

static bool bot_unit(botSave_t *io, botUnit_t *it) {
    if (!bot_ref(io, &it->unit)) return false;
    BOT_FIELD(it->serial);
    return true;
}

static bool bot_enemies(botSave_t *io, botEnemies_t *enemies) {
    BOT_ARRAY(enemies->left);
    FOR_EACH_ARRAY(botUnit_t, it, enemies->left) if (!bot_unit(io, it)) return false;
    BOT_FIELD(enemies->next);
    BOT_FIELD(enemies->search);
    BOT_FIELD(enemies->walk);
    return bot_unit(io, &enemies->base) && bot_unit(io, &enemies->mega) && enemies->next <= ARRAY_COUNT(enemies->left);
}

static bool bot_homing(botSave_t *io, botHoming_t *list, uint32_t count) {
    FOR_LOOP(i, count) {
        botHoming_t *entry = list + i;
        if (!bot_ref(io, &entry->unit) || !bot_ref(io, &entry->foe)) return false;
        BOT_FIELD(entry->spawn_time);
        BOT_FIELD(entry->idle_order);
        BOT_FIELD(entry->state);
        if ((uint32_t)entry->state > BOT_HOMING_DEFEND) return false;
        BOT_FIELD(entry->foe_born);
        BOT_FIELD(entry->foe_at);
        BOT_FIELD(entry->flee_point);
    }
    return true;
}

static bool bot_lists(botSave_t *io, bot_t *bot) {
    BOT_ARRAY(bot->commands);
    FOR_LOOP(i, ARRAY_COUNT(bot->commands)) BOT_FIELD(bot->commands[i]);
    BOT_ARRAY(bot->harvesters);
    FOR_LOOP(i, ARRAY_COUNT(bot->harvesters)) if (!bot_ref(io, &bot->harvesters[i])) return false;
    BOT_ARRAY(bot->guards);
    FOR_EACH_ARRAY(botGuardPost_t, guard, bot->guards) {
        if (!bot_ref(io, &guard->unit)) return false;
        BOT_FIELD(guard->class_id);
        BOT_FIELD(guard->origin);
        BOT_FIELD(guard->replacements_used);
        BOT_FIELD(guard->replacement_pending);
    }
    BOT_ARRAY(bot->towns);
    FOR_EACH_ARRAY(botTown_t, town, bot->towns) {
        if (!bot_ref(io, &town->hall)) return false;
        BOT_FIELD(town->origin);
        BOT_FIELD(town->spawn_time);
        BOT_FIELD(town->nexttree);
        if (town->nexttree >= BOT_TOWN_TREES) return false;
        FOR_LOOP(i, BOT_TOWN_TREES) {
            if (!bot_ref(io, &town->trees[i].tree)) return false;
            BOT_FIELD(town->trees[i].spawn_time);
            BOT_FIELD(town->trees[i].trip);
        }
    }
    BOT_ARRAY(bot->homing);
    if (!bot_homing(io, bot->homing, ARRAY_COUNT(bot->homing))) return false;
    /* Without a running script these are transient assignments, cleared on every map load. */
    if (!bot->vm) return true;
    BOT_ARRAY(bot->removed_guards);
    BOT_ARRAY(bot->gatherers);
    return bot_homing(io, bot->removed_guards, ARRAY_COUNT(bot->removed_guards)) &&
           bot_homing(io, bot->gatherers, ARRAY_COUNT(bot->gatherers));
}

static bool bot_policy(botSave_t *io, bot_t *bot) {
    FOR_LOOP(i, BOT_CAPTAIN_COUNT) if (!bot_captain(io, bot->captains + i)) return false;
    BOT_FIELD(bot->stage);
    BOT_FIELD(bot->stage_valid);
    BOT_FIELD(bot->town_spot);
    BOT_FIELD(bot->town_spot_valid);
    BOT_FIELD(bot->expansion);
    if (!bot_ref(io, &bot->alliance_target) || !bot_enemies(io, &bot->enemies)) return false;
    BOT_FIELD(bot->flags);
    BOT_FIELD(bot->replacement_count);
    BOT_FIELD(bot->hero_id);
    BOT_FIELD(bot->hero_level);
    BOT_FIELD(bot->repair_policy_dirty);
    BOT_FIELD(bot->item_policy_last_scan);
    BOT_FIELD(bot->hero_buy_last_scan);
    BOT_FIELD(bot->flee_policy_last_scan);
    BOT_FIELD(bot->defend_policy_last_scan);
    BOT_FIELD(bot->defend_player_active);
    if (!bot_ref(io, &bot->threat.unit)) return false;
    BOT_FIELD(bot->threat.born);
    BOT_FIELD(bot->threat.beat);
    BOT_FIELD(bot->threat.hold);
    BOT_FIELD(bot->threat.captains);
    BOT_FIELD(bot->threat.melee);
    BOT_FIELD(bot->threat.leads);
    BOT_FIELD(bot->paused);
    BOT_FIELD(bot->stop_requested);
    BOT_FIELD(bot->restart_requested);
    if (bot->restart_requested) {
        BOT_FIELD(bot->pending_mode);
        BOT_FIELD(bot->pending_script);
        if (!memchr(bot->pending_script, 0, sizeof(bot->pending_script))) return false;
    }
    return bot_lists(io, bot);
}

static bool bot_program(botSave_t *io, bot_t *bot, uint32_t slot) {
    uint8_t active = bot->vm != NULL;
    BOT_FIELD(active);
    if (active > 1) return false;
    if (!active) return true;
    BOT_FIELD(bot->mode);
    BOT_FIELD(bot->script);
    if (slot >= game.max_clients || !memchr(bot->script, 0, sizeof(bot->script)) ||
        (bot->mode != BOT_CAMPAIGN && bot->mode != BOT_MELEE)) return false;
    if (io->reading) {
        bot->player = &game.clients[slot].ps;
        if (!G_BotLoadProgram(bot, true) || !jass_readsnapshot(bot->vm, io->stream)) return false;
    } else if (!jass_writesnapshot(bot->vm, io->stream)) return false;
    char callback[MAX_PATHLEN] = { 0 };
    if (bot->hero_levels && strlcpy(callback, jass_functionname(bot->hero_levels), sizeof(callback)) >= sizeof(callback))
        return false;
    BOT_FIELD(callback);
    if (!memchr(callback, 0, sizeof(callback))) return false;
    if (io->reading && callback[0]) {
        bot->hero_levels = jass_functionbyname(bot->vm, callback);
        if (!bot->hero_levels) return false;
    }
    return true;
}

bool G_BotSnapshot(jassSnapshot_t *stream, bool reading) {
    botSave_t io = { stream, reading };
    if (reading) G_BotShutdown();
    /* A player without a VM can still own towns tracked by another player's script. */
    FOR_LOOP(i, MAX_PLAYERS) {
        if (bot_program(&io, level.bots + i, i) && bot_policy(&io, level.bots + i)) continue;
        fprintf(stderr, "WC3 AI: could not %s player %u\n", reading ? "restore" : "save", i);
        return false;
    }
    return true;
}

#undef BOT_FIELD
#undef BOT_ARRAY
