#include "script/handle_ids.h"
#include "script/effect_handle.h"
#include "script/handle_serial.h"
#include "script/trigger_parts.h"
#include "jass/jass.h"
#include "world/g_destructable.h"

static bool slot_contains(void const *value, void const *base, size_t size, uint32_t count) {
    uintptr_t const addr = (uintptr_t)value, start = (uintptr_t)base;
    return addr >= start && addr - start < size * count && (addr - start) % size == 0;
}

bool G_JassObjectIdValid(uint32_t id) {
    return id >= JASS_OBJECT_ID_FIRST && id <= level.last_jass_object_id && id < REGION_HANDLE_ID_BASE;
}

/* The trees outside the playable area are no script objects and take no number. */
static bool script_object(edict_t const *ent) {
    return ent->inuse && (G_IsDestructable(ent) ? !G_IsBoundaryDestructable(ent) :
                          (ent->s.flags & EF_UNIT) || G_IsItem(ent));
}

/* 1.29.2 makes a map's placements between config and main, in file order. Ours numbered all of them before config, so
 * every later handle was off.
 * The map reader puts each placement in front of the last one, so the file's first is the last one spawned. */
void G_NumberPlacedObjects(void) {
    for (uint32_t i = globals.num_edicts; i-- > 0;) {
        edict_t *ent = &globals.edicts[i];
        if (ent->script_id == JASS_OBJECT_ID_PLACED) ent->script_id = script_object(ent) ? G_AllocJassObjectId(NULL) : 0;
    }
}

static uint32_t *player_slot(handle_t value) {
    uintptr_t const first = (uintptr_t)&game.clients[0].ps;
    uint32_t const count = MIN((uint32_t)game.max_clients, (uint32_t)MAX_CLIENTS);
    if (!slot_contains(value, &game.clients[0].ps, sizeof(*game.clients), count)) return NULL;
    return &level.player_script_ids[((uintptr_t)value - first) / sizeof(*game.clients)];
}

uint32_t G_NewJassOwnedId(jass_t *j, cstring_t type) {
    static cstring_t const owned[] = {
        "location", "rect", "force", "sound", "camerasetup", "gamecache", "itempool", "unitpool", "trackable",
        "defeatcondition"
    };
    if (!type) return 0;
    FOR_LOOP(i, sizeof(owned) / sizeof(*owned))
        if (!strcmp(type, owned[i])) return G_AllocJassObjectId(j);
    return 0;
}

/* Retail numbers tags down from 99 instead of hashing their addresses. Keep this public pool
 * out of the return-bug table, where zero loses the last tag and small keys can alias entities. */
int32_t G_JassTextTagId(texttag_t const *tag) {
    if (!slot_contains(tag, level.texttags, sizeof(*tag), MAX_TEXTTAGS)) return 0;
    return MAX_TEXTTAGS - 1 - (int32_t)(tag - level.texttags);
}

/* The last tag is usable even though its public ID compares equal to null (#1917). */
bool G_JassIsZeroHandle(handle_t value) { return value == &level.texttags[MAX_TEXTTAGS - 1]; }

static gtimer_t const *timer_handle(handle_t value, cstring_t type) {
    return type && !strcmp(type, "timer") &&
        slot_contains(value, level.timers, sizeof(gtimer_t), level.num_timers) ? value : NULL;
}

static trigger_t const *trigger_handle(handle_t value, cstring_t type) {
    return type && !strcmp(type, "trigger") &&
        slot_contains(value, level.triggers, sizeof(trigger_t), level.num_triggers) ? value : NULL;
}

/* Objects that live in an array of the level, with where each says that it is in use and which number it has. */
#define ID_POOL(TYPE, LIST, RECORD, COUNT) \
    { TYPE, LIST, sizeof(RECORD), COUNT, offsetof(RECORD, inuse), offsetof(RECORD, script_id) }
static struct { cstring_t type; void *base; size_t size; uint32_t count; size_t inuse, number; } const id_pools[] = {
    ID_POOL("multiboard", level.multiboards, multiboard_t, MAX_MULTIBOARDS),
    ID_POOL("multiboarditem", level.multiboard_items, multiboardItem_t, MAX_MULTIBOARD_ITEMS),
    ID_POOL("quest", level.quests, quest_t, MAX_QUESTS),
    ID_POOL("timerdialog", level.timer_dialogs, timerdialog_t, MAX_TIMERDIALOGS),
};

/* Where an object of the game keeps its number. NULL for what has none here: a text tag, a lightning bolt, an object of
 * the script machine, or a slot whose object is gone, which some old variable still points at. */
uint32_t *G_JassNumberSlot(handle_t value, cstring_t type) {
    if (!value) return NULL;
    if (G_HandleIsEdict(value, NULL)) return &((edict_t *)value)->script_id;
    if (G_EffectHandleIndex(value, NULL)) return &((scriptEffect_t *)value)->script_id;
    if (G_HashtableIndex(value, NULL)) return &((hashtable_t *)value)->script_id;
    if (!type) return NULL;
    if (!strcmp(type, "player")) return player_slot(value);
    if (timer_handle(value, type)) return &((gtimer_t *)value)->script_id;
    if (trigger_handle(value, type)) return &((trigger_t *)value)->script_id;
    if (!strcmp(type, "group")) return G_JassGroupValid(value) ? &((ggroup_t *)value)->script_id : NULL;
    if (!strcmp(type, "region")) { region_t *r = G_RegionFromHandle(value); return r ? &r->script_id : NULL; }
    if (!strcmp(type, "event")) { event_t *e = G_EventFromHandle(value); return e ? &e->script_id : NULL; }
    if (!strcmp(type, "dialog")) { jassDialog_t *d = G_JassDialog(value); return d ? &d->script_id : NULL; }
    if (!strcmp(type, "button")) { jassDialogButton_t *b = G_JassDialogButton(value); return b ? &b->script_id : NULL; }
    if (!strcmp(type, "leaderboard")) return G_LeaderboardIndex(value) >= 0 ? &((leaderboard_t *)value)->script_id : NULL;
    if (!strcmp(type, "questitem")) return G_QuestItemValid(value) ? &((questItem_t *)value)->script_id : NULL;
    if (!strcmp(type, "fogmodifier")) return G_FogModifierScriptId(value);
    if (!strcmp(type, "triggercondition")) return &((gTriggerCondition_t *)value)->script_id;
    if (!strcmp(type, "triggeraction")) return &((gTriggerAction_t *)value)->script_id;
    if (!strcmp(type, "boolexpr") || !strcmp(type, "conditionfunc") || !strcmp(type, "filterfunc"))
        return jass_functionnumber(value);
    FOR_LOOP(i, sizeof(id_pools) / sizeof(*id_pools)) {
        if (strcmp(type, id_pools[i].type) || !slot_contains(value, id_pools[i].base, id_pools[i].size, id_pools[i].count))
            continue;
        char *const record = value;
        return *(bool *)(record + id_pools[i].inuse) ? (uint32_t *)(record + id_pools[i].number) : NULL;
    }
    return NULL;
}

/* What the script sees without a number gets one then, in one sequence with every other handle, as 1.29.2 numbers a
 * player at its first use: also a unit the engine made, a function at its first Condition() or Filter(), and an object
 * whose number went to another one while it lived (handle_reuse.c). A timer without one is no script object. */
uint32_t G_JassHostObjectId(handle_t value, cstring_t type) {
    uint32_t *const slot = G_JassNumberSlot(value, type);
    if (!slot) return 0;
    if (!*slot && (G_HandleIsEdict(value, NULL) ? script_object(value) : !timer_handle(value, type)))
        *slot = G_AllocJassObjectId(NULL);
    return *slot;
}

/* A loaded game's objects have numbers that were given. */
bool G_SavedObjectIdsValid(void) {
    if (level.last_jass_object_id && !G_JassObjectIdValid(level.last_jass_object_id)) {
        fprintf(stderr, "WC3 LoadGame: invalid JASS object id cursor\n");
        return false;
    }
    FOR_LOOP(i, level.num_timers) if (level.timers[i].script_id &&
        (!level.timers[i].lifetime_serial || !G_JassObjectIdValid(level.timers[i].script_id))) {
        fprintf(stderr, "WC3 LoadGame: invalid JASS timer identity at slot %u\n", (unsigned)i);
        return false;
    }
    FOR_LOOP(i, level.num_triggers) if (level.triggers[i].script_id &&
        (!level.triggers[i].lifetime_serial || !G_JassObjectIdValid(level.triggers[i].script_id))) {
        fprintf(stderr, "WC3 LoadGame: invalid JASS trigger identity at slot %u\n", (unsigned)i);
        return false;
    }
    FOR_LOOP(i, level.num_triggers) if (!G_TriggerPartNumbersValid(level.triggers + i)) {
        fprintf(stderr, "WC3 LoadGame: invalid JASS action or condition identity in trigger %u\n", (unsigned)i);
        return false;
    }
    FOR_LOOP(i, level.num_effects) if (level.effects[i].script_id && !G_JassObjectIdValid(level.effects[i].script_id))
        return false;
    FOR_LOOP(i, MAX_HASHTABLES) if (level.hashtables[i].inuse && level.hashtables[i].script_id &&
        !G_JassObjectIdValid(level.hashtables[i].script_id)) return false;
    FOR_LOOP(i, level.num_regions) if (level.regions[i].inuse && level.regions[i].script_id &&
        !G_JassObjectIdValid(level.regions[i].script_id)) return false;
    FOR_LOOP(i, MAX_EVENTS) if (level.events.handlers[i].inuse && level.events.handlers[i].script_id &&
        !G_JassObjectIdValid(level.events.handlers[i].script_id)) return false;
    FOR_LOOP(i, MAX_JASS_DIALOGS) if (level.dialogs[i].inuse && level.dialogs[i].script_id &&
        !G_JassObjectIdValid(level.dialogs[i].script_id)) return false;
    FOR_LOOP(i, MAX_JASS_DIALOG_BUTTONS) if (level.dialog_buttons[i].inuse && level.dialog_buttons[i].script_id &&
        !G_JassObjectIdValid(level.dialog_buttons[i].script_id)) return false;
    FOR_LOOP(i, MAX_MULTIBOARDS) if (level.multiboards[i].inuse && level.multiboards[i].script_id &&
        !G_JassObjectIdValid(level.multiboards[i].script_id)) return false;
    FOR_LOOP(i, MAX_MULTIBOARD_ITEMS) if (level.multiboard_items[i].inuse && level.multiboard_items[i].script_id &&
        !G_JassObjectIdValid(level.multiboard_items[i].script_id)) return false;
    FOR_LOOP(i, ARRAY_COUNT(level.leaderboards)) if (level.leaderboards[i]->inuse && level.leaderboards[i]->script_id &&
        !G_JassObjectIdValid(level.leaderboards[i]->script_id)) return false;
    FOR_LOOP(i, MAX_TIMERDIALOGS) if (level.timer_dialogs[i].inuse && level.timer_dialogs[i].script_id &&
        !G_JassObjectIdValid(level.timer_dialogs[i].script_id)) return false;
    FOR_LOOP(i, MAX_QUESTS) if (level.quests[i].inuse) {
        if (level.quests[i].script_id && !G_JassObjectIdValid(level.quests[i].script_id)) return false;
        FOR_LOOP(j, MAX_QUESTITEMS) if (level.quests[i].items[j].inuse && level.quests[i].items[j].script_id &&
            !G_JassObjectIdValid(level.quests[i].items[j].script_id)) return false;
    }
    return true;
}

uint32_t G_JassTimerTriggerSerial(handle_t value, cstring_t type) {
    gtimer_t const *timer = timer_handle(value, type);
    trigger_t const *trigger = trigger_handle(value, type);
    if (timer && timer->lifetime_serial) return timer->destroyed ? ~timer->lifetime_serial : timer->lifetime_serial;
    if (trigger && trigger->lifetime_serial)
        return trigger->destroyed ? ~trigger->lifetime_serial : trigger->lifetime_serial;
    return 0;
}

/* Preserve the legacy hash outside the null and public ID bands. The old return-bug table accepts signed keys. */
uint32_t G_JassFallbackId(uint32_t hash) {
    if (!hash || (hash >= HASHTABLE_HANDLE_ID_BASE && hash < REGION_HANDLE_ID_BASE)) return hash | 0x80000000u;
    return hash;
}

int32_t G_JassHandleId(handle_t value) {
    uint32_t id, slot, generation;
    if (!value) return 0;
    if (G_HandleIsEdict(value, &id)) {
        uint32_t const sid = ((edict_t const *)value)->script_id;
        return sid ? (int32_t)sid : (int32_t)id;
    }
    if (G_EffectHandleIndex(value, &id)) {
        uint32_t const sid = ((scriptEffect_t const *)value)->script_id;
        return sid ? (int32_t)sid : (int32_t)(MAX_ENTITIES + id);
    }
    if (G_HashtableIndex(value, &id)) {
        uint32_t const sid = ((hashtable_t const *)value)->script_id;
        if (sid) return (int32_t)sid;
    }
    if ((id = G_JassHostObjectId(value, "player"))) return (int32_t)id;
    if (G_RegionHandleParts(value, &slot, &generation)) {
        region_t const *r = G_RegionFromHandle(value);
        if (r && r->script_id) return (int32_t)r->script_id;
        return (int32_t)(REGION_HANDLE_ID_BASE | (generation << (REGION_TOKEN_SLOT_BITS - 2)) | slot);
    }
    event_t const *ev = G_EventFromHandle(value);
    if (ev && ev->script_id) return (int32_t)ev->script_id;
    if (G_EventHandleParts(value, &slot, &generation))
        return (int32_t)(REGION_EVENT_HANDLE_ID_BASE | (generation << (EVENT_TOKEN_SLOT_BITS - 2)) | slot);
    if (slot_contains(value, level.lightning_effects, sizeof(gLightning_t), MAX_LIGHTNING_EFFECTS))
        return (int32_t)((gLightning_t const *)value)->state.handle;
    if (slot_contains(value, level.weather_effects, sizeof(gweather_t), MAX_WEATHER_EFFECTS))
        return (int32_t)((gweather_t const *)value)->handle_id;
    uintptr_t const ptr = (uintptr_t)value;
#if UINTPTR_MAX > UINT32_MAX
    id = (uint32_t)((ptr >> 3) ^ (ptr >> 32));
#else
    id = (uint32_t)(ptr >> 3);
#endif
    return (int32_t)G_JassFallbackId(HASHTABLE_HANDLE_ID_BASE + 0x1000u + id);
}
