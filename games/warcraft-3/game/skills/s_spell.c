#include "s_skills.h"
#include "core/script_fields.h"
#include "s_item_procs.h"
#include "s_item_ratings.h"
#include "s_ai_cast.h"
#include "s_channel_end.h"
#include "s_forsaken.h"
#include "s_form_autocast.h"
#include "s_hit_clock.h"
#include "s_sacrifice.h"
#include "player/ally_plans.h"
#include "units/script_order.h"
#include "hud/command_card_refresh.h"
#ifdef BZ_TESTS
#include "test.h"
#endif

#include <ctype.h>
#include <float.h>
#include <math.h>

#define DEFAULT_SPELL_AREA_CURSOR "ReplaceableTextures\\Selection\\SpellAreaOfEffect.blp"
#define NEUTRAL_BOLT_INTERVAL 1001 // ms from one AI order to the next, inclusive at 1001 (#1174)
#define NEUTRAL_SLEEP_INTERVAL 1000 // ms from any creep's order to the next Sleep, 999 blocked (#1684, #2267)
#define COOLDOWN_RESET_MS 1 // ms a reset spell is still refused: a timer of 0 s fires 0.1 ms on and rounds up (#3346)
typedef struct {
    edict_t *caster;
    uint32_t code, level;
    ability_t const *spell;
    edict_t *target;
    edict_t *source_item;
    uint32_t source_item_spawn_time;
} spellUnitTargetParams_t;

typedef struct {
    edict_t *clent, *caster;
    uint32_t code, level;
    vec2_t const *point;
    float range;
    edict_t *source_item;
} spellPointValidateParams_t;

#define SPELL_CAST_FACING 0.2042f // radians, 11.7 degrees; retail 1.29.2's cast facing (spell-cast-phases.md)

/* A cast thinker's phase (channel_t.phase), from its order to the end of the cast: S_SpellTargetApproachThink walks
 * the caster into range, turns it to its target, waits out its cast point, then holds its backswing, or a morph's
 * order for its Dur whatever the caster does meanwhile (CAST_HOLD, S_SpellMorphMs). A takeoff's hold is CAST_RISE: the
 * unit has its other type since the effect (spell_rise_ms). */
typedef enum { CAST_APPROACH, CAST_TURN, CAST_POINT, CAST_BACKSWING, CAST_HOLD, CAST_RISE } castPhase_t;

/* How a cast's effect went (the spell_execute_* functions): refused (an item whose use failed, which takes no order),
 * cut by its EFFECT triggers (spell_effect_due: the order stands, the cast ends with ENDCAST alone) or taken. */
typedef enum { SPELL_REFUSED, SPELL_CUT, SPELL_TOOK } spellTake_t;

/* An accepted cast the order paths hand to spell_cast_begin and spell_begin_target_approach: who casts what at a
 * unit or tree `target`, at a `point` or at nothing, from which inventory `item`; `clent` only for an item's cursor;
 * `order` or `order_id`, a script's order that spell_cast_begin issues (S_CastOrderedNoTargetSpell,
 * S_IssueSpellOrder), or none; `aim`, the widget that order names when the cast goes off at a point beside it; `joins`
 * the cast another spell of the same order has begun (spell_cast_join); `unnamed`, spellOrder_t's. */
typedef struct {
    edict_t *clent, *caster, *target, *item, *aim;
    vec2_t const *point;
    uint32_t code, item_spawn, order_id;
    cstring_t order;
    bool joins, unnamed;
} spellCast_t;

/* The caster's moves while a cast thinker holds it: turning to its target, then its cast pose through the cast point
 * and the backswing. Neither thinks: the thinker turns the caster and ends the cast. */
static umove_t spell_turn_move = { "stand", ai_idle, NULL, NULL };
static umove_t spell_cast_move = { "spell", ai_idle, NULL, NULL };
/* The unit whose casts interrupt its current order for the length of one call (S_SpellInterrupt). */
static edict_t *spell_interrupter;
static bool spell_interrupt_ordered; /* that unit's attack was an issued order, not one it acquired (#1247) */
/* The unit whose casts issue their spell's order for the length of one call (S_SpellIssues). */
static edict_t *spell_issuer;
/* The thinker whose cast point just ended, while its effect runs (S_SpellTargetApproachThink); NULL while an instant
 * cast's does (spell_cast_now). An EFFECT trigger that cuts this cast stops its effect (spell_effect_due). */
static edict_t *spell_effect_cast;

/* The unit form of a player-unit spell event: common.j lists the five SPELL events (CHANNEL, CAST, EFFECT, FINISH,
 * ENDCAST) in the same order in both families. */
#define SPELL_UNIT_EVENT(type) ((EVENTTYPE)((type) - EVENT_PLAYER_UNIT_SPELL_CHANNEL + EVENT_UNIT_SPELL_CHANNEL))

/* ---- Unified Spell Pipeline ----

 * All hero/unit spells route through a single cmd entry point (spell_cmd) that
 * reads the ability code, validates mana/cooldown, configures targeting, and
 * dispatches an A_EXECUTE message once a valid target is
 * acquired.  channeled spells set G_GetChannel(ent) state; spell_run_frame()
 * enforces movement-cancel for them.
 *
 * Design mirrors:
 *   - WarSmash: CAbilitySpellBase with target-type dispatch
 *   - Quake2: flat flags and callbacks around a shared processor */

/* Build the borrowed typed payload used by the synchronous spell messages. */
static intptr_t spell_message(edict_t *ent, abilityMsg_t msg, abilityitem_t const *item, spellTarget_t const *target) {
    abilityCall_t call = MAKE(abilityCall_t, .item = item, .target = target);
    return S_AbilityMessage(ent, msg, &call);
}

BZ_ABILITY_PROC(CAbilityNoop) {
    (void)ent; (void)msg; (void)call;
    return false;
}

BZ_ABILITY_PROC(CAbilityPassive) {
    return CAbilityNoop(ent, msg, call);
}

/* CAbilitySimpleSpell owns the shared command path and accepts validation
 * unless a concrete TFT procedure supplies stricter target rules. */
BZ_ABILITY_PROC(CAbilitySimpleSpell) {
    channel_t const *cast;
    (void)ent;
    if (!call || !call->item || !call->item->ability) return false;
    switch (msg) {
    case A_COMMAND:
        if (!call->entity) return false;
        spell_cmd(call->entity);
        return true;
    case A_VALIDATE: return true;
    /* A toggle whose procedure keeps no other state is on while it holds its own status (Magic Defense, Poison
     * Arrows), which S_ToggleUnitAbilityStatus and the timed status of its rawcode add and take away. */
    case A_TOGGLE_ON: return (call->item->ability->flags & AB_TOGGLE) && G_UnitStatusLevel(ent, call->item->code);
    case A_ORDER: return (call->item->ability->flags & AB_TOGGLE) && S_SpellToggleOrder(ent, call, false);
    case A_MOVE_LEAVE:
        /* Shared fallback for many procedures: only movement reads the channel. */
        cast = G_GetChannel(ent);
        if (ent && cast && cast->code == call->item->code) S_SpellCancelChannel(ent);
        return true;
    default:
        return false;
    }
}

/* Modal spells share autocast selection while concrete children own acquisition and effects. */
BZ_ABILITY_PROC(CAbilityModalSpell) {
    uint32_t code = call && call->item ? call->item->code : 0;
    switch (msg) {
    case A_AUTOCAST_ON: return ent && ent->unit_state->autocast == code;
    case A_AUTOCAST_SET: return true;
    default: return CAbilitySimpleSpell(ent, msg, call);
    }
}

void S_SpellCodeString(uint32_t code, string_t out) {
    memcpy(out, &code, 4);
    out[4] = '\0';
}

uint32_t S_SpellCurrentCode(edict_t *clent, uint32_t fallback) {
    uint32_t code = clent && clent->client ? clent->client->menu.ability_code : 0;
    return code ? code : fallback;
}

ability_t const *S_SpellAbilityForCode(uint32_t code) {
    ability_t const *ability;

    if (!code) return NULL;

    /* A rawcode stored in a uint32_t is four bytes, not a C string. The old
     * spell path cast &code to cstring_t and handed it to strcmp(), so lookup
     * depended on the unrelated byte immediately after the uint32_t being zero.
     * Convert through GetClassName(), which supplies the required terminator,
     * and use the normal alias-aware command resolver so custom abilities
     * inherit their registered base handler as well. */
    ability = FindAbilityForCommand(GetClassName(code));
    return ability && (ability->flags & AB_SPELL) && ability->proc ? ability : NULL;
}

uint32_t S_SpellLevel(edict_t const *caster, uint32_t code) {
    if (!caster) {
        return 1;
    }
    FOR_LOOP(i, caster->unit_state ? MAX_HERO_ABILITIES : 0) {
        heroability_t const *ha = caster->unit_state->ranks + i;
        if (ha->level && (ha->code == code || S_EngineeringResolve(caster, ha->code) == code)) {
            return ha->level;
        }
    }
    return 1;
}

float S_SpellNumber(uint32_t code, abilityNumber_t field, uint32_t level) {
    abilityLevel_t const *row = G_AbilityLevel(code, level);
    switch (field) {
    case ABILITY_NUMBER_CAST: return row->cast;
    case ABILITY_NUMBER_DURATION: return row->dur;
    case ABILITY_NUMBER_HERO_DURATION: return row->heroDur;
    case ABILITY_NUMBER_COOLDOWN: return row->cool;
    case ABILITY_NUMBER_COST: return row->cost;
    case ABILITY_NUMBER_AREA: return row->area;
    case ABILITY_NUMBER_RANGE: return row->range;
    }
    return 0.0f;
}

cstring_t S_SpellString(uint32_t code, cstring_t field, uint32_t level) {
    char code_string[5];
    cstring_t value;

    if (!field || !*field) {
        return NULL;
    }

    S_SpellCodeString(code, code_string);
    value = FindConfigValue(code_string, field);
    if (!value || !strcmp(value, "-") || !strcmp(value, "_")) {
        return NULL;
    }
    if (!level) return value;
    PARSE_LIST(value, perlevel, parse_segment) {
        if (--level == 0) return perlevel;
    }
    return value;
}

/* Data slots use the shared ROC/TFT schema resolver; index is 1-based. */
float S_SpellData(uint32_t code, uint32_t level, uint32_t index) {
    char classname[5] = {0};
    memcpy(classname, &code, 4);
    return AB_Data(classname, level, index);
}

uint32_t S_SpellDataId(uint32_t code, uint32_t level, uint32_t index) {
    char classname[5] = {0};
    memcpy(classname, &code, 4);
    return AB_DataId(classname, level, index);
}

uint32_t S_SpellUnitId(uint32_t code, uint32_t level) {
    return G_AbilityLevel(code, level)->unitID;
}

float S_SpellRange(uint32_t code, uint32_t level) {
    return S_SpellNumber(code, ABILITY_NUMBER_RANGE, level);
}

float S_SpellDuration(uint32_t code, uint32_t level, bool hero) {
    return S_SpellNumber(code, hero ? ABILITY_NUMBER_HERO_DURATION : ABILITY_NUMBER_DURATION, level);
}

static void S_SpellInvalidateCooldownUI(edict_t *caster) {
    edict_t *player;
    gameClient_t *client;
    if (!caster) return;
    client = G_GetPlayerClientByNumber(caster->s.player);
    if (!client || client->ps.number != caster->s.player) return;
    G_InvalidateCommands(client); /* also marks shared-control viewers, so it runs for computer players too */
    /* Inventory command buttons carry their own radial cooldown payload. The
     * command-card dirty bit does not resend LAYER_INVENTORY, so refresh that
     * layer whenever an ability cooldown starts, changes, or ends. Only a player with a connection reads it, as
     * g_items.c's refreshes assume: computer players' casts used to author it for nobody, and the server logged each
     * message it could not deliver (wc3_combat.spell_cooldown_refreshes_inventory_only_for_connected_players). */
    if (!client->connected) return;
    player = G_GetPlayerEntityByNumber(caster->s.player);
    if (player && player->client == client) G_RefreshInventoryLayer(player);
}

/* Anchor cooldowns to the unit's underlying ability slot so Engineering Upgrade swaps
 * and reversions preserve active cooldowns across old/new rawcodes (measured in 1.29.2).
 * Fix (#3128): every ability has a cooldown of its own. They were kept by the base ability (AbilityData `code`), so two
 * spells a map made from one, two Channels or the two creep Slows, shut each other off. 1.29.2 cast Aslo 2.5 s after
 * ACsw, whose cooldown is 8 s, and two War Stomps at once (shared-orders.j, shared-orders-list.j). */
static uint32_t S_SpellCooldownCode(edict_t const *caster, uint32_t code) {
    uint32_t const owned = caster ? S_EngineeringOwnedBase(caster, code) : 0;
    return owned ? owned : code;
}

static abilityCooldown_t *S_SpellFindCooldown(edict_t *caster, uint32_t code) {
    uint32_t const cooldown_code = S_SpellCooldownCode(caster, code);

    if (!caster || !cooldown_code) return NULL;
    FOR_LOOP(i, caster->unit_state ? MAX_UNIT_COOLDOWNS : 0) {
        abilityCooldown_t *cooldown = caster->unit_state->cooldowns + i;
        if (cooldown->code == cooldown_code) return cooldown;
    }
    return NULL;
}

static abilityCooldown_t *S_SpellAllocCooldown(edict_t *caster, uint32_t code) {
    uint32_t const cooldown_code = S_SpellCooldownCode(caster, code);
    uint32_t const now = G_Time();
    abilityCooldown_t *available = NULL;

    if (!caster || !cooldown_code) return NULL;
    G_InitUnitState(caster);
    FOR_LOOP(i, caster->unit_state ? MAX_UNIT_COOLDOWNS : 0) {
        abilityCooldown_t *cooldown = caster->unit_state->cooldowns + i;
        if (cooldown->code == cooldown_code) return cooldown;
        if (!available && (!cooldown->code || (int32_t)(cooldown->end_time - now) <= 0)) available = cooldown;
    }
    if (available) {
        memset(available, 0, sizeof(*available));
        available->code = cooldown_code;
    }
    return available;
}

bool S_SpellCooldownReady(edict_t *caster, uint32_t code) {
    abilityCooldown_t const *cooldown = S_SpellFindCooldown(caster, code);
    if (cooldown && cooldown->start_time == cooldown->end_time)
        return (int32_t)(S_CastTime() - cooldown->end_time) > COOLDOWN_RESET_MS;
    return !cooldown || (int32_t)(cooldown->end_time - G_Time()) <= 0;
}

float S_SpellCooldownRemaining(edict_t *caster, uint32_t code) {
    abilityCooldown_t const *cooldown = S_SpellFindCooldown(caster, code);
    uint32_t const now = G_Time();
    if (!cooldown || (int32_t)(cooldown->end_time - now) <= 0) return 0.0f;
    return (float)(uint32_t)(cooldown->end_time - now) / 1000.0f;
}

float S_SpellCooldownLength(edict_t *caster, uint32_t code) {
    abilityCooldown_t const *cooldown = S_SpellFindCooldown(caster, code);
    if (!cooldown || cooldown->end_time == cooldown->start_time) return 0.0f;
    return (float)(uint32_t)(cooldown->end_time - cooldown->start_time) / 1000.0f;
}

bool S_SpellCooldownWindow(edict_t *caster, uint32_t code, abilityCooldownWindow_t *window) {
    abilityCooldown_t const *cooldown = S_SpellFindCooldown(caster, code);
    if (!cooldown || !window || (int32_t)(cooldown->end_time - G_Time()) <= 0) return false;
    window->start_time = cooldown->start_time;
    window->end_time = cooldown->end_time;
    return true;
}

/* Fraction of an ability's authored cooldown still remaining. The total comes
 * from the cooldown record captured at cast time, so learning another level
 * while a cooldown is active cannot make the command-card sweep jump. */
float S_SpellCooldownFraction(edict_t *caster, uint32_t code, uint32_t level) {
    float const remaining = S_SpellCooldownRemaining(caster, code);
    float const total = S_SpellCooldownLength(caster, code);
    (void)level;
    if (remaining <= 0.0f || total <= 0.0f) return 0.0f;
    return MIN(1.0f, remaining / total);
}

static void spell_clear_cooldown(edict_t *caster, uint32_t code) {
    abilityCooldown_t *cooldown = S_SpellFindCooldown(caster, code);
    if (cooldown) {
        memset(cooldown, 0, sizeof(*cooldown));
        S_SpellInvalidateCooldownUI(caster);
    }
}

void S_SpellStartCooldownDuration(edict_t *caster, uint32_t code, float duration) {
    abilityCooldown_t *cooldown;
    uint32_t duration_ms;

    if (!caster || !code) return;
    if (duration <= 0.0f) {
        spell_clear_cooldown(caster, code);
        return;
    }
    cooldown = S_SpellAllocCooldown(caster, code);
    if (!cooldown) return;
    duration_ms = (uint32_t)ceilf(duration * 1000.0f);
    cooldown->code = S_SpellCooldownCode(caster, code);
    cooldown->start_time = G_Time();
    cooldown->end_time = cooldown->start_time + MAX(duration_ms, 1u);
    S_SpellInvalidateCooldownUI(caster);
    S_SpellBookOnSpellCooldown(caster, code, duration);
}

/* Keeps an ability down until `end_ms` at least, a game time: one whose charges are spent (s_charges.c). */
void S_SpellCoolUntil(edict_t *caster, uint32_t code, uint32_t end_ms) {
    uint32_t const now = G_Time();
    abilityCooldown_t *cooldown = S_SpellAllocCooldown(caster, code);
    if (!cooldown || (int32_t)(end_ms - now) <= 0) return;
    if ((int32_t)(cooldown->end_time - now) <= 0) cooldown->start_time = now;
    else if ((int32_t)(cooldown->end_time - end_ms) >= 0) return;
    cooldown->end_time = end_ms;
    S_SpellInvalidateCooldownUI(caster);
}

/* Takes time off a cooldown that is running, as a talent's attacks do. The whole window moves, so the button's sweep
 * steps on instead of starting over. */
void S_SpellHastenCooldown(edict_t *caster, uint32_t code, uint32_t ms) {
    abilityCooldown_t *cooldown = S_SpellFindCooldown(caster, code);
    int32_t const left = cooldown ? (int32_t)(cooldown->end_time - G_Time()) : 0;
    if (left <= 0 || !ms) return;
    if ((uint32_t)left <= ms) {
        spell_clear_cooldown(caster, code);
        return;
    }
    cooldown->start_time -= ms, cooldown->end_time -= ms;
    S_SpellInvalidateCooldownUI(caster);
}

void S_SpellStartCooldown(edict_t *caster, uint32_t code, uint32_t level) {
    S_SpellStartCooldownDuration(caster, code, S_RatedCooldown(caster, S_SpellUnitCooldown(caster, code, level)));
}

/* As this unit has it, whoever asks: a button is drawn for no unit's turn. */
static float caster_number(edict_t const *caster, uint32_t code, abilityNumber_t field, uint32_t level) {
    edict_t const *const reader = G_ReadAbilitiesAs(caster);
    float const number = S_SpellNumber(code, field, level);
    G_ReadAbilitiesAs(reader);
    return number;
}

/* The cooldown this unit's rank starts: a script's BlzSetUnitAbilityCooldown, else the authored Cool. */
float S_SpellUnitCooldown(edict_t const *caster, uint32_t code, uint32_t level) {
    FOR_LOOP(i, caster && caster->unit_state ? MAX_UNIT_COOLDOWN_SETS : 0) {
        abilityCooldownSet_t const *set = caster->unit_state->cooldown_sets + i;
        if (set->code == code && set->level == level && (set->fields & ABILITY_SET_COOLDOWN)) return set->seconds;
    }
    return caster_number(caster, code, ABILITY_NUMBER_COOLDOWN, level);
}

static float spell_unit_cost(edict_t const *caster, uint32_t code, uint32_t level) {
    FOR_LOOP(i, caster && caster->unit_state ? MAX_UNIT_COOLDOWN_SETS : 0) {
        abilityCooldownSet_t const *set = caster->unit_state->cooldown_sets + i;
        if (set->code == code && set->level == level && (set->fields & ABILITY_SET_COST)) return (float)set->cost;
    }
    return caster_number(caster, code, ABILITY_NUMBER_COST, level);
}

/* The mana this unit's rank costs: a script's BlzSetUnitAbilityManaCost, else the authored Cost (#1509), less the
 * unit's Mana Efficiency. The button, the "not enough mana" check and the payment all ask here. */
float S_SpellUnitCost(edict_t const *caster, uint32_t code, uint32_t level) {
    return S_RatedManaCost(caster, spell_unit_cost(caster, code, level));
}

/* The set of one rank of one unit's ability, made when there is none; a unit past MAX_UNIT_COOLDOWN_SETS keeps the
 * data value, and says so. */
static abilityCooldownSet_t *spell_unit_set(edict_t *caster, uint32_t code, uint32_t level) {
    abilityCooldownSet_t *free_set = NULL;
    if (!caster || !code || !level) return NULL;
    G_InitUnitState(caster);
    FOR_LOOP(i, MAX_UNIT_COOLDOWN_SETS) {
        abilityCooldownSet_t *set = caster->unit_state->cooldown_sets + i;
        if (set->code == code && set->level == level) return set;
        if (!set->code && !free_set) free_set = set;
    }
    if (!free_set) {
        fprintf(stderr, "spell_unit_set: %.4s has %d set ranks, %.4s level %u keeps its data\n",
                (cstring_t)&caster->class_id, MAX_UNIT_COOLDOWN_SETS, (cstring_t)&code, level);
        return NULL;
    }
    *free_set = MAKE(abilityCooldownSet_t, .code = code, .level = level);
    return free_set;
}

/* Retunes one rank of one unit's ability: its cooldown, or its mana cost. */
bool S_SpellSetUnitCooldown(edict_t *caster, uint32_t code, uint32_t level, float seconds) {
    abilityCooldownSet_t *set = spell_unit_set(caster, code, level);
    return set && (set->seconds = seconds, set->fields |= ABILITY_SET_COOLDOWN, true);
}
bool S_SpellSetUnitCost(edict_t *caster, uint32_t code, uint32_t level, int32_t cost) {
    abilityCooldownSet_t *set = spell_unit_set(caster, code, level);
    if (!set) return false;
    set->cost = cost;
    set->fields |= ABILITY_SET_COST;
    G_InvalidateUnitCommands(caster);
    return true;
}

/* Every rank's set cooldown and cost leave with the ability (UnitRemoveAbility). Fix (#3346): so does the cooldown it is
 * in. A map that takes a spell away and gives it back to refresh it found it still cooling down; 1.29.2 casts it in the
 * same moment (cooldown-moment.j). */
void S_SpellForgetUnitCooldowns(edict_t *caster, uint32_t code) {
    FOR_LOOP(i, caster && caster->unit_state ? MAX_UNIT_COOLDOWN_SETS : 0)
        if (caster->unit_state->cooldown_sets[i].code == code) memset(caster->unit_state->cooldown_sets + i, 0,
            sizeof(abilityCooldownSet_t));
    S_SpellEndCooldown(caster, code);
}

void S_SpellEndCooldown(edict_t *caster, uint32_t code) {
    S_ChargesRefill(caster, code);
    spell_clear_cooldown(caster, code);
}

void S_SpellResetCooldowns(edict_t *caster) {
    if (!caster) return;
    if (!caster->unit_state) return;
    S_ChargesRefill(caster, 0);
    memset(caster->unit_state->cooldowns, 0, sizeof(caster->unit_state->cooldowns));
    S_SpellInvalidateCooldownUI(caster);
}

/* UnitResetCooldown. Fix (#3346): the spells were ready at once. 1.29.2 still refuses an order for one in the moment of
 * the reset, in the same call or from a timer of 0 s, though the time left reads 0, and takes it 0.01 s later.
 * BlzEndUnitAbilityCooldown and giving the spell anew free it at once (cooldown-moment.j). A cooldown without a length
 * is one a script ended in the moment it names. */
void S_SpellScriptResetCooldowns(edict_t *caster) {
    S_ChargesRefill(caster, 0);
    FOR_LOOP(i, caster && caster->unit_state ? MAX_UNIT_COOLDOWNS : 0) {
        abilityCooldown_t *cooldown = caster->unit_state->cooldowns + i;
        if (cooldown->code && (int32_t)(cooldown->end_time - G_Time()) > 0)
            cooldown->start_time = cooldown->end_time = S_CastTime();
    }
    S_SpellInvalidateCooldownUI(caster);
}

bool S_SpellSpendMana(edict_t *caster, uint32_t code, uint32_t level) {
    float cost;

    if (!caster) {
        return false;
    }
    cost = S_SpellUnitCost(caster, code, level);
    if (cost <= 0) {
        return true;
    }
    if (caster->mana.value < cost) {
        return false;
    }
    /* thereisnospoon: the player's spells cost no mana (1.29.2, issue #623). */
    if (!G_PlayerChatCheat(caster->s.player, CHAT_CHEAT_NO_MANA)) caster->mana.value -= cost;
    return true;
}

bool S_SpellCanPay(edict_t *caster, uint32_t code, uint32_t level) {
    float cost;

    if (!caster) {
        return false;
    }
    cost = S_SpellUnitCost(caster, code, level);
    return cost <= 0 || caster->mana.value >= cost;
}

/* Whether a spell with `range` reaches the unit it is aimed at. Fix (#3176): the range counted between the centres of the
 * two and counts between their edges in 1.29.2, which cast Storm Bolt (600) from 663 at a Footman and 680 at a Kodo Beast,
 * Sleep (800) from 858, and swallowed a Footman (100) from 174. At a point it counts from the caster's centre
 * (spell-reach.j). */
bool S_SpellTargetInRange(edict_t *caster, edict_t *target, float range) {
    if (!caster || !target) {
        return false;
    }
    return range <= 0 || Vector2_distance(&caster->s.origin2, &target->s.origin2) <=
        range + MAX(0.0f, caster->collision) + MAX(0.0f, target->collision);
}

/* 1.29.2's area spells take a unit whose collision circle reaches into the area, not only one whose centre is in it:
 * Footmen (collision 31) 5, 15 and 25 past the edge of Thunder Clap, Blizzard, Frost Nova and the rest were hit, 35
 * past spared (hx_geo probe, #1751). Fan of Knives is the exception and keeps measuring to the centre. None takes a unit
 * that ShowUnit hid (held-area.j, #3114); ours did. */
bool S_SpellInArea(edict_t const *target, vec2_t const *centre, float area) {
    return !G_UnitHasFlag(target, UNIT_FLAG_SCRIPT_HIDDEN) && Vector2_distance(&target->s.origin2, centre) <= area + MAX(0.0f, target->collision);
}

static bool spell_is_tree_interaction(ability_t const *spell) {
    return spell && (spell->proc == CAbilityGrabTree || spell->proc == CAbilityEatTree);
}

static float spell_tree_target_range(uint32_t code, uint32_t level, edict_t const *caster) {
    return MAX(S_SpellRange(code, level), 32.0f) +
        MAX(0.0f, caster ? caster->collision : 0.0f);
}

/* Trees block movement through their authored pathing texture, despite often
 * having zero collision radius. Measure interaction range to that footprint
 * so a Giant can cast from the nearest legal cell without entering the tree. */
static float spell_tree_distance_from_point(edict_t const *tree, vec2_t const *point,
                                           uint8_t blocked_flags) {
    float distance;
    if (!tree || !point) return FLT_MAX;
    if (tree->pathtex) {
        distance = CM_DistanceToPathingFootprintFlags(tree, point, blocked_flags);
        if (distance < FLT_MAX) return distance;
    }
    return MAX(0.0f, Vector2_distance(point, &tree->s.origin2) - MAX(0.0f, tree->collision));
}

static float spell_tree_distance(edict_t const *caster, edict_t const *tree) {
    return caster ? spell_tree_distance_from_point(tree, &caster->s.origin2,
                                                    M_UnitStaticPathingFlags(caster)) : FLT_MAX;
}

static float spell_approach_range(uint32_t code, uint32_t level, ability_t const *spell) {
    abilityCall_t call;
    if (!spell) return S_SpellRange(code, level);
    abilityitem_t item = MAKE(abilityitem_t, .code = code, .ability = spell);
    float const authored_range = S_SpellRange(code, level);
    call = MAKE(abilityCall_t, .item = &item, .spell_approach_range = authored_range);
    spell->proc(NULL, A_SPELL_APPROACH_RANGE, &call);
    return MAX(0.0f, call.spell_approach_range);
}

bool S_SpellIsAliveTarget(edict_t *target) {
    return G_UnitIsWorldActive(target) && (target->svflags & SVF_MONSTER) && !M_IsDead(target);
}

/* The same for an area spell, which passes over a unit that ShowUnit hid (S_SpellInArea). */
bool S_SpellAreaReaches(edict_t *target) {
    return S_SpellIsAliveTarget(target) && !G_UnitHasFlag(target, UNIT_FLAG_SCRIPT_HIDDEN);
}

bool S_SpellIsEnemy(edict_t *caster, edict_t *target) {
    uint32_t owner;

    if (!caster || !target || caster->s.player >= MAX_PLAYERS || target->s.player >= MAX_PLAYERS) {
        return false;
    }
    owner = target->s.player;
    if (caster->s.player == owner) {
        return false;
    }
    /* Fix (#2220): an empty slot's units were nobody's enemy here, so Possession and Storm Bolt at player 2's Footman
     * were refused. 1.29.2 takes both and IsUnitEnemy says enemy (tools/parity/probes/possession-order.j). So is
     * the target of a Smart, which walked to such a unit (#3041, unlisted-owner.j). */
    return !G_PlayerTreatsPlayerAsAlly(caster->s.player, owner);
}

bool S_SpellIsFriend(edict_t *caster, edict_t *target) {
    uint32_t owner;

    if (!caster || !target || caster->s.player >= MAX_PLAYERS || target->s.player >= MAX_PLAYERS) {
        return false;
    }
    owner = target->s.player;
    if (caster->s.player == owner) {
        return true;
    }
    /* Fix (#3041): an allied slot nobody plays is a friend too. A Move at its unit was refused and a Smart ended after
     * one walk, where 1.29.2 follows it (tools/parity/probes/unlisted-owner.j). */
    return G_PlayerTreatsPlayerAsAlly(caster->s.player, owner);
}

/* Parse a comma-separated WC3 target list (UI\UnitEditorData.txt [targetList]) into a bitmask of BZ_TARG_BIT(TARGTYPE).
 * Handles stock SLK singulars ("enemy", "ally"), World Editor w3a plurals ("enemies", "allies"), and 4-letter alts
 * ("enem", "alli", "grou", ...). Only an explicit "none" token sets BZ_TARG_BIT(TARG_NONE). */
uint32_t S_SpellTargetMask(cstring_t targets) {
    uint32_t mask = 0;
    cstring_t cursor = targets;

    while (cursor && *cursor) {
        char token[32];
        size_t len = 0;
        while (*cursor == ',' || isspace((unsigned char)*cursor)) cursor++;
        while (*cursor && *cursor != ',' && len + 1 < sizeof(token)) token[len++] = *cursor++;
        while (len && isspace((unsigned char)token[len - 1])) len--;
        token[len] = '\0';
        if (len) {
            TARGTYPE const type = G_GetTargetType(token);
            if (type != TARG_NONE) mask |= BZ_TARG_BIT(type);
            else if (!strcasecmp(token, "none")) mask |= BZ_TARG_BIT(TARG_NONE);
        }
        while (*cursor && *cursor != ',') cursor++;
    }
    return mask;
}

bool S_SpellTargetHasType(cstring_t targets, TARGTYPE type) { return (S_SpellTargetMask(targets) & BZ_TARG_BIT(type)) != 0; }

bool S_SpellTargetHasToken(cstring_t targets, cstring_t full, cstring_t short_name) {
    char token[32];
    cstring_t cursor = targets;

    while (cursor && *cursor) {
        size_t len = 0;
        while (*cursor == ',' || isspace((unsigned char)*cursor)) cursor++;
        while (*cursor && *cursor != ',' && len + 1 < sizeof(token)) token[len++] = *cursor++;
        while (len && isspace((unsigned char)token[len - 1])) len--;
        token[len] = '\0';
        if (!strcasecmp(token, full) || (short_name && !strcasecmp(token, short_name))) return true;
        while (*cursor && *cursor != ',') cursor++;
    }
    return false;
}

bool S_UnitInvulnerable(edict_t const *unit) {
    return G_UnitHasFlag(unit, UNIT_FLAG_INVULNERABLE) ||
           unit_hasstatusstate(unit, WC3_STATUS_STATE_INVULNERABLE) || S_MirrorImageHides(unit); /* #3342 */
}

static bool spell_list_allows(uint32_t code, uint32_t level, edict_t *caster, edict_t *target);

bool S_SpellAllowsTarget(uint32_t code, edict_t *caster, edict_t *target) {
    /* Sentinel is a tree-target spell. Ordinary unit-target masks are not
     * authoritative for destructables (which have no unit relationship). */
    if (G_AbilityCode(code) == MAKEFOURCC('A','e','s','n'))
        return target && target->targtype == TARG_TREE &&
               G_DestructableIsAttackable(target);
    /* Unit-target abilities authored with the dead token must pass the same
     * corpse target rules as their ability procedure during normal orders. */
    if (target && M_IsDead(target)) {
        abilityLevel_t const *row = G_AbilityLevel(code, S_SpellLevel(caster, code));
        return row && S_SpellTargetHasToken(row->targs, "dead", NULL) &&
               S_SpellAllowsCorpseTarget(code, caster, target) &&
               !S_UnitIsInvisibleToPlayer(target, caster->s.player);
    }
    if (S_ImpaleIsAirborne(target)) return false;
    if (!spell_list_allows(code, S_SpellLevel(caster, code), caster, target)) return false;
    return !(caster && caster->s.player < MAX_PLAYERS &&
             S_UnitIsInvisibleToPlayer(target, caster->s.player));
}

/* Spell Shield intercepts hostile unit-targeted spells at resolution. Launched
 * bolts defer the check until impact so shield state can change in flight. */
bool S_TryBlockSpellShield(edict_t *caster, uint32_t code, edict_t *target) {
    ability_t const *ability = S_SpellAbilityForCode(code);
    abilityLevel_t const *row;
    heroabilitystatus_t *status;

    if (!caster || !target || !ability || ability->proc == CAbilityDevour ||
        (S_SpellTargetTypeForCode(ability, code) != SPELL_TARGET_UNIT && S_SpellTargetTypeForCode(ability, code) != SPELL_TARGET_UNIT_OR_POINT) ||
        !S_SpellIsEnemy(caster, target) || !S_SpellIsAliveTarget(target)) return false;
    /* Physical nets and Finger of Death bypass Spell Shield. */
    if (ability->proc == CAbilityEnsnare || ability->proc == CAbilityWeb ||
        ability->proc == CAbilityFingerOfDeath) return false;
    row = G_AbilityLevel(code, S_SpellLevel(caster, code));
    /* Mixed masks (for example Death Coil and Siphon Mana) have hostile and
     * friendly branches. The target's actual relationship selects the branch. */
    if (!row || !row->targs || !S_SpellTargetHasType(row->targs, TARG_ENEMIES)) return false;
    status = unit_findstatus(target, MAKEFOURCC('B', 'N', 's', 's'));
    if (!status) return false;
    unit_removestatus(target, status, STATUS_REMOVE_SCRIPT);
    unit_refreshstatusflags(target);
    G_InvalidateUnitInfoPanel(target);
    return true;
}

bool S_SpellShieldImpactDeferred(uint32_t code) {
    ability_t const *ability = S_SpellAbilityForCode(code);
    return ability && (ability->proc == CAbilityThunderBolt || ability->proc == CAbilityFireBolt ||
                       ability->proc == CAbilityStormBoltCampaign || ability->proc == CAbilityDeathCoil ||
                       ability->proc == CAbilityAcidBomb || ability->proc == CAbilityTransmute);
}

/* Whether a target mask names a side other than `self`. */
static bool spell_targets_side_mask(uint32_t mask) {
    return (mask & (BZ_TARG_BIT(TARG_FRIEND) | BZ_TARG_BIT(TARG_PLAYERUNITS) | BZ_TARG_BIT(TARG_ALLIES) |
                    BZ_TARG_BIT(TARG_ENEMIES) | BZ_TARG_BIT(TARG_NEUTRAL))) != 0;
}

/* The authored targs mask without the unit-target visibility rule: area effects reach
 * units the caster cannot see. */
static bool spell_misc_flag(cstring_t key) {
    cstring_t val = FindConfigValue("Misc", key);
    return val && atof(val) != 0.0;
}

static float spell_misc_float(cstring_t key, float fallback) {
    cstring_t val = FindConfigValue("Misc", key);
    return val && *val ? (float)atof(val) : fallback;
}

/* The Options of `code` when it is a Channel (channelOption_t), else 0. */
static uint32_t spell_channel_options(uint32_t code, uint32_t level) {
    ability_t const *spell = S_SpellAbilityForCode(code);
    return spell && spell->proc == CAbilityChannel ? (uint32_t)S_SpellData(code, level, 3) : 0;
}

/* Does a cast of `ability` reach a spell-immune `target`? Non-magical abilities (Devour, Taunt, Cleaving Attack,
 * Ensnare and Web while EnsnareIsMagic and WebIsMagic are 0) and Level 6 Hero ultimates on anyone (1.29.2's
 * MiscGame.txt), and an ally's Heal, Holy Light, Rejuvenation and Healing Wave: 1.29.2 took and landed those on a
 * Spell Breaker and on an Avatar while refusing Inner Fire, Bloodlust, Abolish Magic and Purge there
 * (spell-immunity.md). The heals were refused before (issue #717). Stampede's beasts trampled a magic-immune Footman
 * in 1.29.2 and spared it here before #1826. */
static bool spell_pierces_immunity(uint32_t code, ability_t const *ability, edict_t *caster, edict_t *target) {
    static abilityProc_t const anyone[] = {
        CAbilityDevour, CAbilityTaunt, CAbilityCleavingAttack, CAbilityDoom, CAbilityDeathAndDecay,
        CAbilityEarthquake, CAbilityLocustSwarm, CAbilityMassTeleport, CAbilityWhirlwind, CAbilityDreadLordInferno,
        CAbilityInferno, CAbilityTornado, CAbilityTornadoSpin, CAbilityTornadoDamage, CAbilityStampede,
        CAbilitySelfDestruct, /* physical: 1.29.2's Kaboom! took 212 off a Spell Breaker (#2915) */
    };
    static abilityProc_t const heals[] = { CAbilityHeal, CAbilityHolyBolt, CAbilityRejuvination, CAbilityHealingWave,
                                           CAbilityTranquility /* a Faerie Dragon (tranquility-area.j, #3129) */ };
    if (!ability) return false;
    /* Unsummon's own Buns makes the building immune; a second Unsummon there is refused as such, not as immune (#2837). */
    if (ability->proc == CAbilityUnsummon && G_BuildingIsUnsummoning(target)) return true;
    /* The stock Hero versions of Charm and Transmute reach immune Footmen (#1822). */
    if (code == MAKEFOURCC('A', 'N', 'c', 'h') || code == MAKEFOURCC('A', 'N', 't', 'm')) return true;
    if ((ability->proc == CAbilityEnsnare && !spell_misc_flag("EnsnareIsMagic")) ||
        (ability->proc == CAbilityWeb && !spell_misc_flag("WebIsMagic"))) return true;
    FOR_LOOP(i, sizeof(anyone) / sizeof(*anyone)) if (ability->proc == anyone[i]) return true;
    FOR_LOOP(i, sizeof(heals) / sizeof(*heals)) if (ability->proc == heals[i]) return S_SpellIsFriend(caster, target);
    return false;
}

/* Whether `target`'s spell immunity turns away `code`: S_SpellAllowsAreaTarget's test, and its refusal's message. */
static bool spell_immunity_blocks(uint32_t code, edict_t *caster, edict_t *target) {
    ability_t const *ability = S_SpellAbilityForCode(code);
    /* Area target masks are also shared by non-spell mechanics such as Cleaving Attack; resolve their registered
     * parent class too. Devour is a physical swallowing ability, not a magic projectile. */
    if (!ability) ability = S_AbilityItem(code).ability;
    return !(spell_channel_options(code, S_SpellLevel(caster, code)) & CHANNEL_UNIVERSAL) &&
           !spell_pierces_immunity(code, ability, caster, target) && S_UnitSpellImmune(target);
}

/* Do `code`'s targs name buildings and no other kind of unit (Unsummon Building's and Sacrifice's `structure,player`)? */
static bool spell_targets_structures_only(uint32_t mask) {
    return (mask & BZ_TARG_BIT(TARG_STRUCTURE)) && !(mask & (BZ_TARG_BIT(TARG_GROUND) | BZ_TARG_BIT(TARG_AIR)));
}

/* The CommandStrings [Errors] key 1.29.2 shows when a click on `target` is refused by `code`'s targs (#1211, #1259,
 * spell-target-refusals.md): a unit for a building-only spell before self (#2837, refused as "self" or in silence
 * before), self before the mask, a building before its owner, a ward as no unit at all. A resistant
 * creep counts as a Hero for the hero tokens (S_SpellAllowsTarget): a nonhero spell names its Resistant Skin, a
 * hero-only one takes it (refuse5: a custom hero-only Storm Bolt, Charm on Misha). */
static cstring_t spell_refusal_key(uint32_t code, edict_t *caster, edict_t *target) {
    abilityLevel_t const *row = G_AbilityLevel(code, S_SpellLevel(caster, code));
    cstring_t const targs = row ? row->targs : NULL;
    uint32_t const mask = targs ? S_SpellTargetMask(targs) : 0;
    if (!target || !targs) return NULL;
    if (spell_targets_structures_only(mask) && !G_UnitIsStructure(target)) return "Targetstructure";
    if (target == caster && !(mask & BZ_TARG_BIT(TARG_SELF))) return "Notself";
    if (target->targtype == TARG_WARD && !(mask & BZ_TARG_BIT(TARG_WARD))) return "Targetunit";
    if (spell_immunity_blocks(code, caster, target)) return "Immunetomagic";
    if (S_UnitInvulnerable(target) && !(mask & BZ_TARG_BIT(TARG_INVULNERABLE))) return "Notinvulnerable";
    if (G_UnitIsStructure(target) && !(mask & BZ_TARG_BIT(TARG_STRUCTURE))) return "Nostructure";
    if (G_UnitTargetType(target) == TARG_AIR && !(mask & BZ_TARG_BIT(TARG_AIR)) && (mask & BZ_TARG_BIT(TARG_GROUND)))
        return "Targetground";
    if (G_UnitTargetType(target) != TARG_AIR && (mask & BZ_TARG_BIT(TARG_AIR)) && !(mask & BZ_TARG_BIT(TARG_GROUND)))
        return "Targetair";
    if (G_UnitIsHero(target) && (mask & BZ_TARG_BIT(TARG_NONHERO)) && !(mask & BZ_TARG_BIT(TARG_HERO)))
        return "Nohero";
    if (S_UnitIsResistant(target) && (mask & BZ_TARG_BIT(TARG_NONHERO)) && !(mask & BZ_TARG_BIT(TARG_HERO)))
        return "Resistantskin";
    if (!S_UnitIsResistant(target) && (mask & BZ_TARG_BIT(TARG_HERO)) && !(mask & BZ_TARG_BIT(TARG_NONHERO)))
        return "Targethero";
    if ((mask & BZ_TARG_BIT(TARG_ORGANIC)) && G_UnitIsMechanical(target)) return "Notmechanical";
    if (caster && target->s.player == caster->s.player && !(mask & (BZ_TARG_BIT(TARG_PLAYERUNITS) | BZ_TARG_BIT(TARG_FRIEND))))
        return "Notowned";
    if (S_SpellIsEnemy(caster, target)) return mask & BZ_TARG_BIT(TARG_ENEMIES) ? NULL : "Notenemy";
    /* A player the caster's is only passive to is refused as neutral, as Neutral Passive is (S_TargetSides). */
    uint32_t const sides = S_TargetSides(caster, target);
    if (!sides || (mask & sides)) return NULL;
    return sides & BZ_TARG_BIT(TARG_NEUTRAL) ? "Notneutral" : "Notfriendly";
}

/* Evaluate `code`'s authored targs at explicit `level` (for in-flight projectiles/waves whose caster rank may change
 * or be removed after cast, #2778). S_SpellTargetMask parses World Editor plurals ("enemies", "allies") and 4-char
 * alt tokens ("enem", "alli", "grou", ...) that substring checks for "enemy"/"ally" previously missed. */
static bool spell_list_allows(uint32_t code, uint32_t level, edict_t *caster, edict_t *target) {
    uint32_t const ability_level = level ? level : S_SpellLevel(caster, code);
    uint32_t const options = spell_channel_options(code, ability_level);
    cstring_t targets;
    uint32_t mask;
    bool structure;

    if (!G_UnitIsWorldActive(target) || target->targtype == TARG_ITEM || M_IsDead(target) || S_UnitIsCycloned(target)) {
        return false;
    }
    /* A Channel with Physical Spell cannot target an ethereal unit; one with Universal Spell targets a spell-immune
     * one (1.29.2, a banished and a spell-immune Footman). */
    if ((options & CHANNEL_PHYSICAL) && unit_hasstatusstate(target, WC3_STATUS_STATE_ETHEREAL)) return false;
    if (S_ImpaleIsAirborne(target) && !S_ImpaleAirborneVulnerable(target)) return false;
    if (spell_immunity_blocks(code, caster, target)) return false;
    targets = G_AbilityLevel(code, ability_level)->targs;
    if (!targets) return !S_UnitInvulnerable(target);
    mask = S_SpellTargetMask(targets);
    /* Retail 1.29.2 rejects every target when targs authors "none" (stampede-custom probe, #2778). */
    if (mask & BZ_TARG_BIT(TARG_NONE)) return false;
    /* Explicit permanent invulnerability and independently timed Bvul/BHds
     * must be identical to the authored target-mask evaluator. "invu" allows
     * an otherwise matching spell to target an invulnerable unit; it does not
     * require the target to be invulnerable. */
    if (S_UnitInvulnerable(target) && !(mask & BZ_TARG_BIT(TARG_INVULNERABLE)))
        return false;
    structure = G_UnitIsStructure(target);
    {
        bool const allows_hero = (mask & BZ_TARG_BIT(TARG_HERO)) != 0;
        bool const allows_nonhero = (mask & BZ_TARG_BIT(TARG_NONHERO)) != 0;
        if ((allows_hero || allows_nonhero) &&
            (S_UnitIsResistant(target) ? !allows_hero : !allows_nonhero)) return false;
    }
    if ((mask & BZ_TARG_BIT(TARG_NOTSELF)) && target == caster) return false;
    /* TARG_MECHANICAL / TARG_ORGANIC represent material categories in the
     * current unit model, not the opposite of ground movement. A ground-only
     * ability such as AIcf must not exclude a mechanical ground target merely
     * because its primary classification is mechanical. */
    if ((mask & (BZ_TARG_BIT(TARG_AIR) | BZ_TARG_BIT(TARG_GROUND) | BZ_TARG_BIT(TARG_STRUCTURE))) &&
        !((mask & BZ_TARG_BIT(TARG_AIR)) && G_UnitTargetType(target) == TARG_AIR) &&
        !((mask & BZ_TARG_BIT(TARG_GROUND)) && (G_UnitTargetType(target) == TARG_GROUND ||
                                                G_UnitTargetType(target) == TARG_MECHANICAL ||
                                                G_UnitTargetType(target) == TARG_ORGANIC)) &&
        !((mask & BZ_TARG_BIT(TARG_STRUCTURE)) && structure) &&
        !((mask & BZ_TARG_BIT(TARG_WARD)) && target->targtype == TARG_WARD)) {
        return false;
    }
    /* organic/mechanical are targtype tokens, not air/ground; TFT Cyclone authors organic. */
    if ((mask & BZ_TARG_BIT(TARG_ORGANIC)) && G_UnitIsMechanical(target)) return false;
    if ((mask & BZ_TARG_BIT(TARG_MECHANICAL)) && !G_UnitIsMechanical(target)) return false;
    /* `self` is a side of its own. It was read nowhere, so a list naming it and no other side (Frenzy's
     * `air,ground,self`) fell through to "no side named" and reached every unit instead of the caster alone. */
    if (mask & BZ_TARG_BIT(TARG_SELF)) {
        if (target == caster) return true;
        if (!spell_targets_side_mask(mask)) return false;
    }
    /* Fix (#1259, #2931): Neutral Passive and a player only passive to passed as friends; 1.29.2 refused Healing Wave
     * on them ("Unable to target neutral units.") and took Storm Bolt, which names `neutral`. */
    return S_ListAllowsSide(mask, caster, target);
}

/* An area also passes over a unit that ShowUnit hid (S_SpellInArea). */
bool S_SpellAllowsAreaTargetLevel(uint32_t code, uint32_t level, edict_t *caster, edict_t *target) {
    return S_SpellAreaReaches(target) && spell_list_allows(code, level, caster, target);
}

bool S_SpellAllowsAreaTarget(uint32_t code, edict_t *caster, edict_t *target) {
    return S_SpellAllowsAreaTargetLevel(code, S_SpellLevel(caster, code), caster, target);
}

static bool spell_allows_corpse_target(uint32_t code, edict_t *caster, edict_t *target, bool stored) {
    cstring_t targets;
    uint32_t ability_level, mask;
    bool structure;

    if (!caster || (stored ? !G_UnitIsRaisableStoredCorpse(target) :
                    !G_UnitIsRaisableCorpse(target))) return false;
    ability_level = S_SpellLevel(caster, code);
    targets = G_AbilityLevel(code, ability_level)->targs;
    if (!targets) return true;
    mask = S_SpellTargetMask(targets);
    if (mask & BZ_TARG_BIT(TARG_NONE)) return false;

    structure = G_UnitIsStructure(target);
    if ((mask & (BZ_TARG_BIT(TARG_AIR) | BZ_TARG_BIT(TARG_GROUND) | BZ_TARG_BIT(TARG_STRUCTURE))) &&
        !((mask & BZ_TARG_BIT(TARG_AIR)) && G_UnitTargetType(target) == TARG_AIR) &&
        !((mask & BZ_TARG_BIT(TARG_GROUND)) && G_UnitTargetType(target) == TARG_GROUND) &&
        !((mask & BZ_TARG_BIT(TARG_STRUCTURE)) && structure)) return false;
    if ((mask & BZ_TARG_BIT(TARG_ORGANIC)) && G_UnitIsMechanical(target)) return false;
    if ((mask & BZ_TARG_BIT(TARG_MECHANICAL)) && !G_UnitIsMechanical(target)) return false;

    return S_ListAllowsSide(mask, caster, target);
}

bool S_SpellAllowsCorpseTarget(uint32_t code, edict_t *caster, edict_t *target) {
    return spell_allows_corpse_target(code, caster, target, false);
}

bool S_SpellAllowsStoredCorpseTarget(uint32_t code, edict_t *caster, edict_t *target) {
    return spell_allows_corpse_target(code, caster, target, true);
}

/* Corpse-consuming spells may target ordinary world corpses or corpses stored
 * in a friendly Meat Wagon. Centralize the storage-aware target rule and the
 * corpse's effective world position; callers still own selection policy. */
bool S_SpellCorpseTargetPosition(uint32_t code, edict_t *caster, edict_t *corpse, vec2_t *position) {
    if (!caster || !corpse) return false;
    if (S_CorpseCargoIsStored(corpse)) {
        edict_t *holder = S_CargoTransportForUnit(corpse);
        if (!holder || !holder->inuse || holder->s.player != caster->s.player ||
            !S_SpellAllowsStoredCorpseTarget(code, caster, corpse)) return false;
    } else if (!S_SpellAllowsCorpseTarget(code, caster, corpse)) {
        return false;
    }
    return !position || S_CorpseCargoPosition(corpse, position);
}

/* Reservation prevents another corpse consumer from claiming the same edict.
 * The status records which ability owns the reservation so release can retire
 * only that owner's marker. */
void S_SpellReserveCorpse(edict_t *corpse, uint32_t code, uint32_t level) {
    if (!corpse || !code) return;
    corpse->aiflags |= AI_CORPSE_RESERVED;
    unit_addstatus(corpse, GetClassName(code), level);
}

void S_SpellReleaseCorpse(edict_t *corpse, uint32_t code) {
    if (!corpse) return;
    corpse->aiflags &= ~AI_CORPSE_RESERVED;
    if (!code) return;
    FOR_LOOP(i, corpse->unit_state ? MAX_UNIT_STATUSES : 0) {
        heroabilitystatus_t *status = corpse->unit_state->statuses + i;
        if (status->level && status->code == code) {
            unit_removestatus(corpse, status, STATUS_REMOVE_SCRIPT);
            G_InvalidateUnitInfoPanel(corpse);
            return;
        }
    }
}

void S_SpellHeal(edict_t *target, float amount) {
    if (!target || amount <= 0) {
        return;
    }
    /* Ethereal units take 66% more spell damage and receive 66% more spell
     * healing, matching the retail Banish interaction with Holy Light. */
    if (unit_hasstatusstate(target, WC3_STATUS_STATE_ETHEREAL)) amount *= 1.66f;
    G_AddHealth(target, amount);
}

/* A spell's healing with its caster's ratings, a critical heal among them; an item's takes none (AIap's DataC). */
void S_SpellHealFrom(edict_t const *caster, edict_t *target, float amount) {
    S_SpellHeal(target, S_RatedSpellHeal(caster, amount));
}

void S_SpellCursorSplat(edict_t *clent, float radius) {
    int32_t image = 0;

    if (!clent || !clent->client || G_ClientMenuUISuppressed(clent)) {
        return;
    }
    if (isfinite(radius) && radius > 0.0f) {
        edict_t const *caster = G_GetMainSelectedUnit(clent->client);
        cstring_t const race = caster && caster->data.UnitData ? caster->data.UnitData->race : NULL;
        image = GI_ImageIndex(&gi, Theme_UnitString(race, "PlacementCursor", DEFAULT_SPELL_AREA_CURSOR));
    } else {
        radius = 0.0f;
    }
    G_QuickCastArea(clent, radius);
    G_PlanArea(clent, image, radius);
    gi.Write(PF_BYTE, &(int32_t){ svc_cursor_splat });
    gi.Write(PF_SHORT, &image);
    gi.Write(PF_FLOAT, &radius);
    gi.unicast(clent);
}

bool S_SpellIsChanneling(edict_t *caster) {
    channel_t *cast = G_GetChannel(caster);
    return caster && cast && cast->code != 0;
}

/* Some temporary summons own a timed lifecycle but are not destroyable by
 * dispel-style summoned-unit damage. Resolve this by the concrete ability
 * procedure so AbilityData aliases inherit the same Animate Dead behavior. */
bool S_SummonIsDispelImmune(edict_t const *unit) {
    abilityitem_t item;
    if (!unit) return false;
    /* Resistant Skin protects exceptional summons from dispel damage, not
     * just direct single-target spell selection. */
    if (G_UnitAbilityLevel(unit, MAKEFOURCC('A','r','s','k')) ||
        G_UnitAbilityLevel(unit, MAKEFOURCC('A','C','r','k')) ||
        G_UnitAbilityLevel(unit, MAKEFOURCC('A','C','s','k'))) return true;
    if (!unit->summon_ability) return false;
    item = S_AbilityItem(unit->summon_ability);
    return item.ability && item.ability->proc == CAbilityAnimateDead;
}

/* The casts without a target whose events name nobody in 1.29.2, not their caster: Drop All Corpses (#3215,
 * corpse-orders.j), a Burrow's Battle Stations and Stand Down (#3272, cargo-spell-events.j) and the spells of
 * spell-target-self.j. Fix (#3282): those named their caster, so a trigger that acts on the spell's target hit him.
 * Berserk names nobody, Frenzy, which shares its procedure, its caster. */
static bool spell_names_nobody(ability_t const *spell, uint32_t code) {
    static abilityProc_t const nobody[] = {
        CAbilityCorpseDrop, CAbilityBattlestations, CAbilityStandDown,
        /* summons and images */
        CAbilityWaterElemental, CAbilitySummonPhoenix, CAbilitySpiritWolf, CAbilitySpiritBeast, CAbilitySummonMisha,
        CAbilitySummonGrizzly, CAbilitySummonQuillbeast, CAbilitySummonQuilbeastCampaign, CAbilitySummonWarEagle,
        CAbilitySpiritOfVengeance, CAbilityScout, CAbilityMirrorImage,
        /* what the caster turns into or puts on */
        CAbilityAvatar, CAbilityDivineShield, CAbilityWindWalk, CAbilityWhirlwind,
        CAbilityImmolation, CAbilityMetamorphosis, CAbilityRoboGoblin, CAbilityRavenForm, CAbilityStoneForm,
        CAbilityCryptFiendBurrow,
        /* the area around the caster */
        CAbilityRoar, CAbilityHowlOfTerror, CAbilityStarfall, CAbilityTranquility,
        /* items: Mechanical Critter and Moonstone (#3291) */
        CAbilityMechanicalCritter, CAbilityItemChangeTOD,
        /* those that pick a corpse themselves, at their end; until then they name it (spell_cast_event) */
        CAbilityRaiseDead, CAbilityCannibalize,
    };
    FOR_LOOP(i, sizeof(nobody) / sizeof(nobody[0])) if (spell->proc == nobody[i]) return true;
    return spell->proc == CAbilityFrenzy && G_AbilityCode(code) == MAKEFOURCC('A','b','s','k');
}

/* The response data of `caster`'s cast of `code` at `st`: the target unit or the point; NULL names none. A spell
 * with no target names its caster as the target unit on every event, its end's too, as 1.29.2 does for Thunder Clap
 * and a no-target Channel. Only a Channel did before; Thunder Clap named null (#1657). Some name nobody there
 * (spell_names_nobody), and Get Corpse mostly no point (S_CorpseLoadUnplaced; #3215, corpse-orders.j). */
static gameEventPointParams_t spell_event(edict_t *caster, uint32_t code, spellTarget_t const *st) {
    ability_t const *spell = S_SpellAbilityForCode(code);
    if (!spell) spell = S_AbilityItem(code).ability;
    bool const self = (!st || st->type == SPELL_TARGET_NONE) && spell && !spell_names_nobody(spell, code) &&
        S_SpellTargetTypeForCode(spell, code) == SPELL_TARGET_NONE;
    bool const placed = st && (st->type == SPELL_TARGET_POINT || st->type == SPELL_TARGET_UNIT) &&
        !(spell && spell->proc == CAbilityCorpseLoad && S_CorpseLoadUnplaced(caster, code));
    return MAKE(gameEventPointParams_t, .edict = caster, .value = (int32_t)code,
                .source = self ? caster : st && st->type == SPELL_TARGET_UNIT ? st->entity : NULL,
                .point = placed ? &st->point : NULL);
}

/* The same for CHANNEL, CAST and EFFECT. Fix (#3292): Raise Dead and Cannibalize name the corpse they pick there, with
 * no point, as in 1.29.2 (corpse-targets.j); they named their caster, on FINISH and ENDCAST too, which name nobody. */
static gameEventPointParams_t spell_cast_event(edict_t *caster, uint32_t code, spellTarget_t const *st) {
    gameEventPointParams_t event = spell_event(caster, code, st);
    abilityitem_t const item = S_AbilityItem(code);
    if (item.ability && item.ability->proc == CAbilityRaiseDead) event.source = S_RaiseDeadCorpse(caster, code);
    if (item.ability && item.ability->proc == CAbilityCannibalize) event.source = S_CannibalizeCorpse(caster, &item);
    return event;
}

edict_t *S_SpellSelfTarget(edict_t *caster, uint32_t code) { return spell_event(caster, code, NULL).source; }

/* One spell lifecycle event, its player form then its unit form, as 1.29.2 dispatches them (spell-cast-phases.md). */
void S_SpellPublish(gameEventPointParams_t params, EVENTTYPE type) {
    params.type = type;
    G_PublishEventWithPoint(&params);
    params.type = SPELL_UNIT_EVENT(type);
    G_PublishEventWithPoint(&params);
}

/* A cast begins, when its caster faces its target and its cast point starts: SPELL_CHANNEL, then SPELL_CAST. Fix
 * (#2990): that ends the caster's Wind Walk. 1.29.2's Mirror Image took BOwk 0.02 s after its order, 0.28 s before its
 * effect (wind-walk-fade.j); it ended with the effect here, so he stayed hidden through the cast point. */
static void spell_publish_begin(edict_t *caster, uint32_t code, spellTarget_t const *st) {
    abilityitem_t const item = S_AbilityItem(code);
    S_UnitStatusAbilityEvent(caster, A_SPELL_COMMIT, &MAKE(abilityCall_t, .item = &item));
    S_SpellPublish(spell_cast_event(caster, code, st), EVENT_PLAYER_UNIT_SPELL_CHANNEL);
    S_SpellPublish(spell_cast_event(caster, code, st), EVENT_PLAYER_UNIT_SPELL_CAST);
}

/* A begun cast ends: one that ran to its end fires SPELL_FINISH and SPELL_ENDCAST naming no target; one `cut` short
 * (a stop, a stun, a new order) fires ENDCAST alone, still naming its target, as 1.29.2 does. */
static void spell_publish_end(edict_t *caster, uint32_t code, spellTarget_t const *cut) {
    if (!cut) S_SpellPublish(spell_event(caster, code, NULL), EVENT_PLAYER_UNIT_SPELL_FINISH);
    S_SpellPublish(spell_event(caster, code, cut), EVENT_PLAYER_UNIT_SPELL_ENDCAST);
}

/* An EFFECT with no cast around it: a timed Hero morph's way back (#1830), which 1.29.2 announced with the morph's own
 * EFFECT and nothing else, paying no mana and starting no cooldown. */
void S_SpellPublishEffect(edict_t *caster, uint32_t code) {
    spellTarget_t const none = { .type = SPELL_TARGET_NONE };
    S_SpellPublish(spell_event(caster, code, &none), EVENT_PLAYER_UNIT_SPELL_EFFECT);
}

/* The target a channeling caster keeps (spell_begin_channel): its unit while that incarnation lives, or its point. */
static spellTarget_t spell_channel_target(channel_t const *cast) {
    if (cast->has_point) return MAKE(spellTarget_t, .type = SPELL_TARGET_POINT, .point = cast->point);
    if (cast->target && cast->target->inuse && cast->target->spawn_time == cast->target_spawn_time)
        return MAKE(spellTarget_t, .type = SPELL_TARGET_UNIT, .entity = cast->target, .point = cast->point);
    return MAKE(spellTarget_t, .type = SPELL_TARGET_NONE);
}

/* Detach before invoking the ability. A second interruption must never end the same cast twice. */
static uint32_t spell_channel_detach(edict_t *caster, spellTarget_t *cut) {
    channel_t *cast = G_GetChannel(caster);
    abilityitem_t item;
    if (!caster || !cast || !cast->code) return 0;
    item = S_AbilityItem(cast->code);
    *cut = spell_channel_target(cast);
    item.code = cast->code;
    cast->code = 0;
    if (item.ability) S_AbilityMessage(caster, A_CANCEL, &MAKE(abilityCall_t, .item = &item));
    return item.code;
}

/* FINISH and ENDCAST when it ran out, ENDCAST alone naming its target when cut. */
static void spell_channel_close(edict_t *caster, bool finished) {
    spellTarget_t cut;
    uint32_t const code = spell_channel_detach(caster, &cut);
    if (code) spell_publish_end(caster, code, finished ? NULL : &cut);
}

void S_SpellCancelChannel(edict_t *caster) { spell_channel_close(caster, false); }

/* The end of a channel its caster's own state ends (Mana Flare's buff, #3293): FINISH and ENDCAST, and FINISH alone
 * when an order has cut the channel and had its ENDCAST. */
void S_SpellPublishFinish(edict_t *caster, uint32_t code) {
    channel_t const *cast = G_GetChannel(caster);
    if (cast && cast->code == code) spell_channel_close(caster, true);
    else S_SpellPublish(spell_event(caster, code, NULL), EVENT_PLAYER_UNIT_SPELL_FINISH);
}

/* Delayed ability helpers that retain edict pointers use channel_t as a save-safe
 * identity carrier even when they are not gameplay channels.  Capture both
 * pointer generations in one place so slot reuse cannot retarget a live thinker. */
edict_t *S_SpellIdentityThinker(edict_t *owner, uint32_t code, edict_t *target) {
    edict_t *ent = G_Spawn();
    if (!ent) return NULL;
    ent->owner = owner; ent->class_id = code; ent->goalentity = target;
    channel_t *cast = G_AddChannel(ent);
    cast->owner_spawn_time = owner ? owner->spawn_time : 0;
    cast->target_spawn_time = target ? target->spawn_time : 0;
    return ent;
}

/* A cast serial and owner incarnation prevent a retired thinker from following a recast or reused edict. */
/* Channel (ANcl) authors its target type per alias in DataB:
 * 0 none, 1 unit, 2 point, 3 unit or point. Other bases are fixed. */
spellTargetType_t S_SpellTargetTypeForCode(ability_t const *spell, uint32_t code) {
    if (!spell) return SPELL_TARGET_NONE;
    if (spell->proc == CAbilityChannel && code) {
        switch ((int)S_SpellData(code, 1, 2)) {
        case 1: return SPELL_TARGET_UNIT;
        case 2: return SPELL_TARGET_POINT;
        case 3: return SPELL_TARGET_UNIT_OR_POINT;
        default: return SPELL_TARGET_NONE;
        }
    }
    /* AIrg rows encode target mode in DataD (0 + Rng > 0 = unit-target Healing Salve; 1 = self/area). */
    if (spell->proc == CAbilityItemRegeneration && code)
        return code == MAKEFOURCC('A','I','r','l') ||
            (S_SpellRange(code, 1) > 0.0f && S_SpellData(code, 1, 4) == 0.0f) ?
            SPELL_TARGET_UNIT : SPELL_TARGET_NONE;
    return spell->target_type;
}

edict_t *S_SpellChannelThinker(edict_t *caster, uint32_t code) {
    channel_t *cast = G_GetChannel(caster);
    edict_t *ent;
    assert(caster && cast);
    ent = S_SpellIdentityThinker(caster, code, NULL);
    if (!ent) return NULL;
    G_GetChannel(ent)->serial = cast->serial;
    return ent;
}

/* Unit-target channels all need the same target identity snapshot. The owning
 * ability still decides range checks, duration, tick policy and cleanup. */
edict_t *S_SpellChannelTargetThinker(edict_t *caster, uint32_t code, edict_t *target) {
    edict_t *ent = S_SpellChannelThinker(caster, code);
    if (!ent) return NULL;
    ent->goalentity = target;
    G_GetChannel(ent)->target_spawn_time = target ? target->spawn_time : 0;
    return ent;
}

/* Resolve the owner incarnation captured in shared channel storage. True channel
 * casts and save-safe ability helper thinkers both use this identity carrier;
 * liveness, timing and cancellation policy remain with the owning lifecycle. */
edict_t *S_SpellChannelOwner(edict_t const *ent) {
    edict_t *owner;
    channel_t const *cast = G_GetChannel(ent);
    if (!cast || !(owner = ent->owner) || !owner->inuse) return NULL;
    return owner->spawn_time == cast->owner_spawn_time ? owner : NULL;
}

/* Resolve the unit incarnation captured by a target-channel thinker. Liveness,
 * range, relation and completion policy remain with the owning ability. */
edict_t *S_SpellChannelTarget(edict_t const *ent) {
    edict_t *target;
    channel_t const *cast = G_GetChannel(ent);
    if (!cast || !(target = ent->goalentity) || !target->inuse) return NULL;
    return target->spawn_time == cast->target_spawn_time ? target : NULL;
}

/* Each effect rechecks the caster before ticking, independently of edict iteration order. */
bool S_SpellChannelActive(edict_t *ent) {
    edict_t *caster = S_SpellChannelOwner(ent);
    channel_t *cast = G_GetChannel(caster);
    if (!caster) return false;
    spell_run_frame(caster);
    return !M_IsDead(caster) && cast && cast->code == ent->class_id &&
        cast->serial == G_GetChannel(ent)->serial;
}

/* Ending an old thinker must never cancel a replacement order or a newer cast of the same spell. */
void S_SpellEndChannel(edict_t *ent) {
    edict_t *caster = S_SpellChannelOwner(ent);
    channel_t *cast = G_GetChannel(caster);
    /* The channel's ability ends it: it ran its course (spell_channel_close fires FINISH and ENDCAST). */
    bool const ran = caster && cast && cast->code == ent->class_id && cast->serial == G_GetChannel(ent)->serial;

    if (ran) spell_channel_close(caster, true);
    G_FreeEdict(ent);
    if (!ran) return;
    /* Fix (#1496): its FINISH and ENDCAST triggers run now, as at a backswing's end (spell_cast_end), once the
     * channel's thinker is gone. Its order is done: a caster still holding its channel stands, which ends the order
     * and starts the next; one a trigger ordered elsewhere left the channel's stand. */
    G_RunEventsNow();
    if (caster->inuse && !M_IsDead(caster) && caster->currentmove && caster->currentmove->think == ai_stand)
        unit_stand(caster);
}

/* ---- Unified Spell Pipeline ---- */

/* Per-frame channel enforcement: if the caster has moved from cast_origin,
 * cancel the channel.  Called from G_RunEntity. */
void spell_run_frame(edict_t *ent) {
    channel_t *cast = G_GetChannel(ent);
    if (!cast || !cast->code)
        return;

    /* Stun or death interrupts channel; a computer's or a creep's area channel ends with no enemy left in it. */
    if (unit_hasstatusstate(ent, WC3_STATUS_STATE_STUNNED) || S_UnitIsSilenced(ent) || M_IsDead(ent) ||
        S_AIChannelSpent(ent)) {
        S_SpellCancelChannel(ent);
        return;
    }

    /* Movement cancel: caster moved from the position where channel began. */
    unsummon_t const *approach = G_GetUnsummon(ent);
    if (!(approach && approach->approaching) &&
        (fabsf(ent->s.origin.x - cast->origin.x) > 0.5f ||
        fabsf(ent->s.origin.y - cast->origin.y) > 0.5f)) {
        S_SpellCancelChannel(ent);
        return;
    }
}

/* Common activation policy used by normal casting and read-only availability
 * queries. Ignoring cooldown never bypasses mana or gameplay disable states. */
static bool spell_activation_check(edict_t *clent, edict_t *caster, uint32_t code,
                                   uint32_t level, bool ignore_cooldown, edict_t *source_item) {
    if (!S_SpellIsAliveTarget(caster) || unit_hasstatusstate(caster, WC3_STATUS_STATE_STUNNED) || S_UnitPolymorphed(caster) ||
        S_UnitIsCycloned(caster)) return false;
    if (S_UnitIsSilenced(caster)) {
        if (clent) G_ShowCommandErrorText(clent, "Silenced.");
        return false;
    }
    /* Fix (#2139): ours blinked out of a net and took another form in it (input-held-clicks.j, input-held-cards.j). */
    if (S_BindBarsAbility(caster, code)) {
        if (clent) G_ShowCommandErrorKey(clent, "Notdisabled", NULL);
        return false;
    }
    uint32_t const cooldown_code = source_item ? G_ItemCooldownCode(source_item, code) : code;
    if (!ignore_cooldown && cooldown_code && !S_SpellCooldownReady(caster, cooldown_code)) {
        if (clent) G_ShowCommandErrorKey(clent, "Cooldown", NULL);
        return false;
    }
    if (!S_SpellCanPay(caster, code, level)) {
        if (clent) G_ShowCommandErrorKey(clent, "Nomana", NULL);
        return false;
    }
    return true;
}

bool S_SpellCanActivate(edict_t *caster, uint32_t code, uint32_t level, bool ignore_cooldown) {
    return spell_activation_check(NULL, caster, code, level, ignore_cooldown, NULL);
}

/* Tells the player why `caster` cannot cast `code` now: silence, cooldown or mana. Says nothing when it can. */
void S_SpellReportRefusal(edict_t *clent, edict_t *caster, uint32_t code) {
    (void)spell_activation_check(clent, caster, code, S_SpellLevel(caster, code), false, NULL);
}

/* Shared validation for unit-target spells, retaining the normal target/range path. */
static bool spell_validate(edict_t *clent, edict_t *caster, uint32_t code, uint32_t level,
                           edict_t *target, float range, edict_t *source_item) {
    if (!spell_activation_check(clent, caster, code, level, false, source_item)) return false;
    return !(range > 0 && target && !S_SpellTargetInRange(caster, target, range));
}

static bool spell_validate_point(spellPointValidateParams_t const *params) {
    if (!params || !params->caster || !params->point ||
        !spell_activation_check(params->clent, params->caster, params->code, params->level,
                                false, params->source_item)) return false;
    return !(params->range > 0 && Vector2_distance(&params->caster->s.origin2, params->point) > params->range);
}

static void spell_cancel_target_approaches(edict_t *caster, edict_t *except);

/* Start channel: lock caster in place, record the origin for movement-cancel and the target a cut channel's ENDCAST
 * names. */
static void spell_begin_channel(edict_t *caster, uint32_t code, spellTarget_t const *st) {
    channel_t *cast;
    /* Fix (#1361): the caster stands under its order, which stays current (unit_stand_channel); it took the stand
     * that ends an order (caster->stand), and GetUnitCurrentOrder read 0 all through the channel. It stands before its
     * channel is set, as leaving its cast move would cut that channel (A_MOVE_LEAVE). */
    unit_stand_channel(caster);
    cast = G_AddChannel(caster);
    cast->serial++;
    cast->code = code;
    cast->origin = caster->s.origin2;
    cast->target = st->type == SPELL_TARGET_UNIT ? st->entity : NULL;
    cast->target_spawn_time = cast->target ? cast->target->spawn_time : 0;
    cast->has_point = st->type == SPELL_TARGET_POINT;
    /* A unit target's place at the cast's begin too, which its cut ENDCAST names (#1485); has_point stays false. */
    cast->point = st->type != SPELL_TARGET_NONE ? st->point : MAKE(vec2_t, 0);
}

/* #1709: both effects end the cast without FINISH. Starting the cooldown at
 * commit exposed it to ENDCAST triggers, which read zero in 1.29.2. */
static bool spell_cools_after_end(ability_t const *spell) {
    return spell && (spell->proc == CAbilityAvatar || spell->proc == CAbilityMirrorImage);
}

/* Retire any cast thinker before running triggers that may order another spell. */
static void spell_end_before_cooldown(edict_t *caster, uint32_t code, uint32_t level) {
    uint32_t const serial = caster->serial;
    spellTarget_t const none = { .type = SPELL_TARGET_NONE };
    spell_publish_end(caster, code, &none);
    G_RunEventsNow();
    if (caster->inuse && caster->serial == serial && !G_IsDeferredFree(caster))
        S_SpellStartCooldown(caster, code, level);
}

/* Pre-execute common work at the cast point, once the mana is paid: start cooldown, then Mana Flare probes. The cast
 * replaced the caster's older pending casts when it was accepted (spell_cast_thinker, spell_cast_now), not here, so an
 * ability committing from inside its own effect (Couple Instant) cannot free the thinker running it. */
static void spell_commit(edict_t *caster, uint32_t code, uint32_t level, edict_t *source_item) {
    abilityitem_t committed = S_AbilityItem(code);
    abilityCall_t call = MAKE(abilityCall_t, .item = &committed);

    S_SpellCancelChannel(caster);
    S_HumanBreakInvisibility(caster);
    S_PermanentInvisibilityReveal(caster);
    S_UnitStatusAbilityEvent(caster, A_SPELL_COMMIT, &call);
    if (code != MAKEFOURCC('A', 's', 'h', 'm') && code != MAKEFOURCC('A', 'h', 'i', 'd'))
        S_ShadowMeldBreak(caster);
    if (source_item) G_StartItemCooldown(caster, source_item, code, level);
    else if (!spell_cools_after_end(committed.ability)) S_SpellStartCooldown(caster, code, level);
    S_ManaFlareOnCast(caster, code, level);
    if (!source_item) S_ItemProcsOnCast(caster);
}

/* Ability handlers that defer their irreversible effect until an approach
 * succeeds can commit resources at that point instead of when the command is
 * first accepted. */
void S_SpellCommitCast(edict_t *caster, uint32_t code, uint32_t level) {
    if (!caster || !code) return;
    S_SpellSpendMana(caster, code, level);
    spell_commit(caster, code, level, NULL);
}

/* The mana a cast's effect costs, paid after its EFFECT triggers ran and whatever they did: down to 0 at most, never
 * refused. 1.29.2: a trigger that left the caster 10 mana at EFFECT saw Divine Shield (25) and Holy Light (65) leave
 * it 0 and take effect; the caster it killed or stopped paid too. */
static void spell_pay(edict_t *caster, uint32_t code, uint32_t level) {
    if (G_PlayerChatCheat(caster->s.player, CHAT_CHEAT_NO_MANA)) return; /* thereisnospoon (issue #623) */
    caster->mana.value = MAX(0.0f, caster->mana.value - MAX(0.0f, S_SpellUnitCost(caster, code, level)));
}

/* Warcraft exposes spell response data only while dispatching the spell event.
 * Publish SPELL_EFFECT at the irreversible cast point: resources have been
 * committed, but the gameplay callback has not run yet. */
static void spell_publish_effect(edict_t *caster, uint32_t code, spellTarget_t target) {
    S_SpellPublish(spell_cast_event(caster, code, &target), EVENT_PLAYER_UNIT_SPELL_EFFECT);
    /* Keep a per-controller repeat-cast hint. This is transient input state;
     * the normal spell command still validates and executes the next cast. */
    if (caster && caster->inuse && caster->s.number && code) {
        FOR_LOOP(i, game.max_clients) {
            gameClient_t *client = &game.clients[i];
            if (!client->connected || !G_UnitCanControl(client, caster)) continue;
            client->last_spell_caster = caster->s.number;
            client->last_spell_caster_spawn_time = caster->spawn_time;
            client->last_spell_code = code;
        }
    }
}

/* ---- Per-target-type unified callbacks ---- */

static bool spell_item_source_valid(edict_t const *caster, edict_t const *item, uint32_t spawn_time) {
    item_t *rec = G_ItemState(item);
    if (!item) return true;
    return item->inuse && item->spawn_time == spawn_time && rec &&
        !rec->pending_use_removal && rec->carrier == caster;
}

static edict_t const *spell_approach_move_goal(edict_t const *thinker) {
    if (!thinker) return NULL;
    return thinker->goalentity == thinker ? thinker : thinker->goalentity;
}

/* What a cast thinker's caster faces and holds as its goal: the tree of a tree cast, the unit, or the thinker itself,
 * whose origin is the target point; NULL for a cast at nothing. */
static edict_t *spell_cast_goal(edict_t *thinker) { return thinker->build ? thinker->build : thinker->goalentity; }

/* The target a cast thinker's events name: its tree or unit, the point in its origin, or none. */
static spellTarget_t spell_cast_target(edict_t *thinker) {
    edict_t *goal = spell_cast_goal(thinker);
    if (!goal) return MAKE(spellTarget_t, .type = SPELL_TARGET_NONE);
    if (goal == thinker) return MAKE(spellTarget_t, .type = SPELL_TARGET_POINT, .point = thinker->s.origin2);
    return MAKE(spellTarget_t, .type = SPELL_TARGET_UNIT, .entity = goal,
                .point = goal == thinker->goalentity ? thinker->s.origin2 : goal->s.origin2);
}

/* A cast thinker retires before its cast ran out: a cast that had begun (its cast point or backswing) fires ENDCAST
 * alone, naming its target; one still approaching or turning fired nothing and fires nothing. */
static void spell_cast_drop(edict_t *thinker) {
    channel_t const *cast = G_GetChannel(thinker);
    edict_t *caster = S_SpellChannelOwner(thinker);
    spellTarget_t const cut = spell_cast_target(thinker);

    if (caster && cast && cast->phase >= CAST_POINT) spell_publish_end(caster, thinker->class_id, &cut);
    G_FreeEdict(thinker);
}

/* A committed new cast replaces deferred spell casts. Keep the approach that
 * reached range alive until its caller finishes, but retire any older ones. */
static void spell_cancel_target_approaches(edict_t *caster, edict_t *except) {
    bool stop_move = false;

    if (!caster || !caster->inuse) return;
    FILTER_EDICTS(thinker, thinker != except && thinker->inuse &&
                  thinker->owner == caster && thinker->think == S_SpellTargetApproachThink) {
        if (S_SpellChannelOwner(thinker) == caster && move_is_active_order_walk(caster) &&
            caster->goalentity == spell_approach_move_goal(thinker)) {
            caster->goalentity = NULL;
            stop_move = true;
        }
        spell_cast_drop(thinker);
    }
    if (stop_move) unit_stand(caster);
}

static bool spell_cast_holds(edict_t const *caster);

/* A thinker that carries a cast of `caster` between its CHANNEL event and the end of its backswing. A morph's hold
 * (CAST_HOLD) is none: orders wait for its end (#1474). */
static bool spell_cast_begun(edict_t *thinker, edict_t const *caster) {
    if (!thinker->inuse || thinker->owner != caster || thinker->think != S_SpellTargetApproachThink ||
        S_SpellChannelOwner(thinker) != caster) return false;
    castPhase_t const phase = G_GetChannel(thinker)->phase;
    return phase == CAST_POINT || phase == CAST_BACKSWING;
}

static edict_t *spell_begun_cast(edict_t const *caster) {
    if (spell_cast_holds(caster)) FILTER_EDICTS(t, spell_cast_begun(t, caster)) return t;
    return NULL;
}

uint32_t S_SpellCastsBegun(edict_t *caster) {
    uint32_t count = 0;
    if (spell_cast_holds(caster)) FILTER_EDICTS(t, spell_cast_begun(t, caster)) count++;
    return count;
}

/* An order, a removal and death need the old order through ENDCAST (#1803). Copy the response
 * data before the death move tears down the cast. Keep the usual queue without a VM. A begun cast (#3278) and a begun
 * repair, load or unload (#3201) end the same way. */
bool S_TakeChannelEnd(edict_t *caster, channelEnd_t *end) {
    spellTarget_t cut;
    gameEventPointParams_t params;
    edict_t *begun = NULL;
    if (!level.vm) return false;
    uint32_t const code = spell_channel_detach(caster, &cut);
    if (code) params = spell_event(caster, code, &cut);
    else if ((begun = spell_begun_cast(caster))) {
        cut = spell_cast_target(begun);
        params = spell_event(caster, begun->class_id, &cut);
    } else if (!S_TakeWorkCast(caster, &params, &cut.point)) return false;
    end->caster_serial = caster->serial;
    end->target_serial = params.source ? params.source->serial : 0;
    end->event = MAKE(gameEvent_t, .edict = caster, .edict_spawn_time = caster->spawn_time, .edict_spawn_tracked = true,
        .source = params.source, .source_spawn_time = params.source ? params.source->spawn_time : 0,
        .source_spawn_tracked = params.source != NULL, .value = params.value, .has_point = params.point != NULL);
    if (params.point) end->event.point = *params.point;
    if (!begun) return true;
    /* The ability hears of the cut as of a channel's (spell_channel_detach); a channel in its cast point has nothing to
     * end yet. */
    abilityitem_t const item = S_AbilityItem(begun->class_id);
    G_FreeEdict(begun);
    if (item.ability && !(item.ability->flags & AB_CHANNEL)) S_AbilityMessage(caster, A_CANCEL, &MAKE(abilityCall_t, .item = &item));
    return true;
}

/* The spell `caster` is in the middle of: its channel's or its begun cast's, 0 for none. */
static uint32_t spell_running_code(edict_t *caster) {
    channel_t const *own = G_GetChannel(caster);
    if (own && own->code) return own->code;
    edict_t const *begun = spell_begun_cast(caster);
    return begun ? begun->class_id : 0;
}

/* Fix (#3278): the order of the cast a unit has begun, given again. 1.29.2 raises and changes nothing, whatever target
 * it names (recast-orders.j). Ours cut the cast and began it anew, so a second order held the spell up. The native
 * answers true while the spell could be cast again, so not from its EFFECT to the end of its cooldown, and false for a
 * spell without a target and for a channel. An order the caster still walks or turns for is replaced like any other. */
bool S_SpellOrderedAgain(edict_t *caster, uint32_t order, bool *accepted) {
    uint32_t const code = caster && order && G_GetCurrentOrderId(caster) == order ? spell_running_code(caster) : 0;
    if (!code) return false;
    *accepted = !S_SpellIsChanneling(caster) && S_SpellCanActivate(caster, code, S_SpellLevel(caster, code), false) &&
        S_SpellTargetTypeForCode(S_SpellAbilityForCode(code), code) != SPELL_TARGET_NONE;
    return true;
}

/* The cast point ended: SPELL_EFFECT fires and its triggers run now, inside the cast, before the mana, the cooldown
 * and the effect, as 1.29.2 runs them (spell-cast-phases.md#trigger-events; the engine ran them a frame after the
 * effect, issue #643). True when the effect still happens: not when a trigger killed or removed the caster, or cut a
 * cast-point cast (spell_effect_cast) with another order, which ends that cast with ENDCAST alone. 1.29.2 left no
 * effect and no cooldown in both cases; an instant spell's survive a stop. The caller pays the mana either way. */
static bool spell_effect_due(edict_t *caster, uint32_t code, spellTarget_t *st) {
    edict_t *thinker = spell_effect_cast;
    bool alive, held;

    /* A unit target's EFFECT names where it stood at the cast's begin: the cast thinker's snapshot (spell_cast_think),
     * or, for a cast taking effect inside its order, where it stands now (#1485). A channel keeps it from here. */
    if (st->type == SPELL_TARGET_UNIT && st->entity)
        st->point = thinker && thinker->goalentity == st->entity ? thinker->s.origin2 : st->entity->s.origin2;
    spell_publish_effect(caster, code, *st);
    G_RunEventsNow();
    alive = caster->inuse && !M_IsDead(caster) && !G_IsDeferredFree(caster);
    held = alive && (!thinker || (thinker->inuse && spell_cast_holds(caster) && caster->goalentity == spell_cast_goal(thinker)));
    if (thinker && !held && thinker->inuse) spell_cast_drop(thinker);
    if (held) G_CastEffectSound(caster, code, st); /* the ability's Effectsound, which only some handlers played */
    return held;
}

/* A unit target the EFFECT triggers removed, or killed when the spell does not take the dead: the cast goes on, its
 * mana and cooldown spent, with nothing to land on. 1.29.2: Storm Bolt at a target removed at EFFECT cost its mana and
 * started its cooldown. */
static bool spell_target_gone(uint32_t code, edict_t *caster, edict_t *target) {
    return !target->inuse || G_IsDeferredFree(target) || (M_IsDead(target) && !S_SpellAllowsTarget(code, caster, target));
}

/* The hit for nothing a spell at a unit begins with (S_SpellCastTouch). Its triggers can take either unit away or order
 * the caster elsewhere, which cuts a channel: the spell then has no effect, and a channel over a lost target ends. */
static bool spell_touch(spellUnitTargetParams_t const *params) {
    edict_t *caster = params->caster;
    bool const touched = S_SpellCastTouch(params->spell, params->target, caster);
    if (!(params->spell->flags & AB_CHANNEL) || !caster->inuse || G_IsDeferredFree(caster)) return touched;
    if (touched || !S_SpellIsChanneling(caster)) return S_SpellIsChanneling(caster);
    S_SpellCancelChannel(caster);
    unit_stand(caster);
    return false;
}

/* Commit a validated unit-target spell at the point where its cast range is reached. A spell shield takes it before
 * its EFFECT, which then fires no event; the cast is still paid and committed. */
static spellTake_t spell_execute_unit_target(spellUnitTargetParams_t const *params) {
    spellTarget_t st = { .type = SPELL_TARGET_UNIT, .entity = params->target };
    abilityitem_t item = { .code = params->code, .ability = params->spell };
    abilityCall_t call = MAKE(abilityCall_t, .item = &item, .target = &st,
                              .source_item = params->source_item,
                              .source_item_spawn_time = params->source_item_spawn_time);
    bool const blocked = !S_SpellShieldImpactDeferred(params->code) &&
        S_TryBlockSpellShield(params->caster, params->code, params->target);
    bool const held = blocked || spell_effect_due(params->caster, params->code, &st);

    spell_pay(params->caster, params->code, params->level);
    if (!held) return SPELL_CUT;
    spell_commit(params->caster, params->code, params->level, params->source_item);
    bool const landed = !blocked && !spell_target_gone(params->code, params->caster, params->target);
    if (landed && (params->spell->flags & AB_CHANNEL))
        spell_begin_channel(params->caster, params->code, &st);
    bool const touched = landed && spell_touch(params);
    bool const executed = !touched || S_AbilityMessage(params->caster, A_EXECUTE, &call);
    if (touched) S_SpellCastAnswer(params->spell, params->target, params->caster);
    /* Mass Teleport / Town Portal consume their item charge on teleport completion, not channel start. */
    if (executed && params->source_item && params->spell->proc != CAbilityMassTeleport)
        G_CompleteItemUse(params->caster, params->source_item);
    /* Existing unit spells historically accepted the order once validation and
     * commit succeeded even if a handler returned false from A_EXECUTE. Item
     * casts additionally need a positive execution result before consuming. */
    return !params->source_item || executed ? SPELL_TOOK : SPELL_REFUSED;
}

/* Commit a validated point-target spell, optionally completing its carried
 * item only after the ability has successfully executed. */
static spellTake_t spell_execute_point_target(edict_t *clent, edict_t *caster, uint32_t code,
                                              uint32_t level, ability_t const *spell,
                                              vec2_t const *point, edict_t *entity_target,
                                              edict_t *source_item, uint32_t source_item_spawn_time) {
    spellTarget_t st = (entity_target && spell_is_tree_interaction(spell)) ?
                       MAKE(spellTarget_t, .type = SPELL_TARGET_UNIT, .entity = entity_target) :
                       MAKE(spellTarget_t, .type = SPELL_TARGET_POINT, .point = *point);
    abilityitem_t item = { .code = code, .ability = spell };
    abilityCall_t call = MAKE(abilityCall_t, .item = &item, .target = &st,
                              .source_item = source_item,
                              .source_item_spawn_time = source_item_spawn_time);
    bool const held = spell_effect_due(caster, code, &st);

    spell_pay(caster, code, level);
    if (!held) return SPELL_CUT;
    spell_commit(caster, code, level, source_item);
    if (spell->flags & AB_CHANNEL)
        spell_begin_channel(caster, code, &st);
    bool const executed = S_AbilityMessage(caster, A_EXECUTE, &call);
    if (executed && source_item) {
        if (spell->proc != CAbilityMassTeleport) G_CompleteItemUse(caster, source_item);
        if (clent && clent->client && clent->client->menu.ability_item == source_item &&
            clent->client->menu.ability_item_spawn_time == source_item_spawn_time) {
            clent->client->menu.ability_item = NULL;
            clent->client->menu.ability_item_spawn_time = 0;
        }
    }
    return !source_item || executed ? SPELL_TOOK : SPELL_REFUSED;
}

static void spell_hold_start(edict_t *thinker, edict_t *caster, uint32_t code);

/* Commit and run a validated no-target spell. */
static spellTake_t spell_execute_no_target(edict_t *caster, uint32_t code, uint32_t level, edict_t *source_item) {
    ability_t const *spell = S_SpellAbilityForCode(code);
    abilityitem_t item = { .code = code, .ability = spell };
    spellTarget_t st = { .type = SPELL_TARGET_NONE };
    bool const held = spell_effect_due(caster, code, &st);
    bool executed;

    spell_pay(caster, code, level);
    if (!held) return SPELL_CUT;
    spell_commit(caster, code, level, source_item);
    if (spell->flags & AB_CHANNEL) spell_begin_channel(caster, code, &st);
    if (spell_effect_cast) spell_hold_start(spell_effect_cast, caster, code);
    executed = spell_message(caster, A_EXECUTE, &item, &st);
    if (executed && source_item) G_CompleteItemUse(caster, source_item);
    return !source_item || executed ? SPELL_TOOK : SPELL_REFUSED;
}

/* A unit's own morph (Bear Form, Burrow, Submerge, Stone Form, Storm Crow Form) keeps the unit's type until the morph ends,
 * where its ability turns it (A_MORPH_END). Fix (#1670): 1.29.2's units changed type 1.5 s (Bear Form, Burrow), 1.1 s
 * (stoneform) and 1.7 s (unravenform) after the order (unit-morphs.j, GetUnitTypeId read every 0.1 s); the engine
 * changed it at the order. The hero morphs above took effect at the order (#1382) and are not these. */
static bool spell_caster_morph(ability_t const *spell, uint32_t code) {
    return spell && (spell->proc == CAbilitySpiritWalkerForm ||
        (spell->proc == CAbilityMetamorphosis && G_AbilityCode(code) == MAKEFOURCC('A','b','r','f')));
}

static bool spell_submerge(ability_t const *spell) {
    return spell->proc == CAbilitySubmergeMyrmidon || spell->proc == CAbilitySubmergeRoyalGuard ||
        spell->proc == CAbilitySubmergeSnapDragon;
}

/* Destroyer Form, a takeoff without a way back. Fix (#3323): it was left out of the morphs as unmeasured, so its order
 * ended inside the click. 1.29.2 turns the statue at the order and holds it for the Dur, 1.1 s: an order given meanwhile
 * waits (destroyer-form-orders.j). Its ability turns the unit at A_EXECUTE and answers no A_MORPH_END. */
static bool spell_destroyer_form(uint32_t code) { return G_AbilityCode(code) == MAKEFOURCC('A','a','v','e'); }

static bool spell_unit_morph(ability_t const *spell, uint32_t code) {
    return spell && (spell->proc == CAbilityStoneForm || spell->proc == CAbilityCryptFiendBurrow || spell_submerge(spell) ||
        spell->proc == CAbilityRavenForm || spell_caster_morph(spell, code) || spell_destroyer_form(code));
}

/* Whether both ways of `code` are casts of a unit's form: the way back costs its mana too, unlike a switch's off. */
bool S_SpellIsUnitForm(uint32_t code) { return spell_unit_morph(S_SpellAbilityForCode(code), code); }

/* A Hero's own morph (Metamorphosis, Chemical Rage, Robo-Goblin): it too takes hold at its morph's end (A_MORPH_END).
 * Fix (#1830): 1.29.2's form, buff and bonuses came Dur after the effect (hero-morphs.j: Metamorphosis 1.5 s, Chemical
 * Rage 0.35 s, Robo-Goblin 1.5 s); the engine took them at the effect. */
static bool spell_hero_morph(ability_t const *spell, uint32_t code) {
    return spell && !spell_unit_morph(spell, code) &&
        (spell->proc == CAbilityRoboGoblin || spell->proc == CAbilityMetamorphosis);
}

/* Whether `code` gives its caster another form, a unit's or a Hero's. */
bool S_SpellIsForm(uint32_t code) {
    ability_t const *spell = S_SpellAbilityForCode(code);
    return spell_unit_morph(spell, code) || spell_hero_morph(spell, code);
}

static bool spell_type_flies(uint32_t type) {
    cstring_t const move = G_UnitData(type)->moveTypeName;
    return move && !strcasecmp(move, "fly");
}

/* How long a unit morph takes, from the caster's present form to its other one: a landing (air to ground: stoneform,
 * unravenform) its Landing Delay Time (DataD) and Dur, 0.5 + 0.5 s and 1 + 0.6 s, which 1.29.2's 0.1 s reads saw at
 * 1.1 s and 1.7 s; a takeoff (unstoneform, ravenform) none, the type changed at the first read, though it holds its
 * order (spell_rise_ms); any other morph its Dur (Bear Form and Burrow 1.45 s, read at 1.5 s). */
static uint32_t spell_unit_morph_ms(edict_t const *caster, uint32_t code) {
    uint32_t const level = MAX(1u, S_SpellLevel(caster, code)), normal = S_SpellDataId(code, level, 1);
    uint32_t const other = caster->class_id == normal ? S_SpellUnitId(code, level) : normal;
    bool const from_air = spell_type_flies(caster->class_id), to_air = spell_type_flies(other);
    float const dur = MAX(0.0f, S_SpellNumber(code, ABILITY_NUMBER_DURATION, level));
    float const sec = to_air && !from_air ? 0.0f : dur + (from_air && !to_air ? MAX(0.0f, S_SpellData(code, level, 4)) : 0.0f);
    return (uint32_t)(sec * 1000.0f + 0.5f);
}

/* How long a unit about to take off keeps the order after its turn (CAST_RISE), its row's Dur; 0 for any other cast.
 * Fix (#3293): 1.29.2's `ravenform` and `unstoneform` turn the unit at the order and end 0.60 s and 0.50 s later, under
 * it; an order given meanwhile waits (spell-end-moments.j). Ours ended them inside the order, whose FINISH and ENDCAST
 * read 0, and carried out the next order at once. */
static uint32_t spell_rise_ms(edict_t const *caster, uint32_t code) {
    if (!spell_unit_morph(S_SpellAbilityForCode(code), code) || spell_unit_morph_ms(caster, code)) return 0;
    return (uint32_t)(MAX(0.0f, S_SpellNumber(code, ABILITY_NUMBER_DURATION, MAX(1u, S_SpellLevel(caster, code)))) * 1000.0f + 0.5f);
}

/* A morph's hold in ms, its row's Dur; 0 for any other spell. Fix (#1382, #1383): 1.29.2's Metamorphosis, Robo-Goblin,
 * Chemical Rage and Bear Form fired their effect at the order, their caster's castpt skipped, and kept the order to the
 * end of their Dur (1.5, 1.5, 0.35 and 1.45 s; build/retail/morph.j); a move ordered meanwhile waited. The engine waited
 * the castpt and ended the cast at the effect. A unit morph (spell_unit_morph) holds until its type changes instead; a
 * Hero morph changes at the hold's end. */
uint32_t S_SpellMorphMs(edict_t const *caster, uint32_t code) {
    ability_t const *spell = S_SpellAbilityForCode(code);
    if (spell_unit_morph(spell, code)) return spell_unit_morph_ms(caster, code);
    if (!spell_hero_morph(spell, code)) return 0;
    /* A Hero's form need not list the ability (level 0); every stock morph has one Dur at all its levels. */
    return (uint32_t)(MAX(0.0f, S_SpellNumber(code, ABILITY_NUMBER_DURATION, MAX(1u, S_SpellLevel(caster, code)))) * 1000.0f + 0.5f);
}

/* The caster's cast point or backswing in ms: its UnitWeapons castpt or castbsw (The Frozen Throne), else its
 * UnitData's (Reign of Chaos). Measured in 1.29.2 (spell-cast-phases.md): an item's use has neither; an instant
 * spell has no cast point, and a backswing only when its profile names a cast animation (Fan of Knives' spell,slam,
 * not Divine Shield); Blink's cast point is its own Dur1 (0.33 s), not the Warden's 0.5 s castpt (issue #620). */
static uint32_t spell_cast_ms(edict_t const *caster, uint32_t code, edict_t const *item, bool backswing) {
    ability_t const *spell = S_SpellAbilityForCode(code);
    UnitWeapons_t const *w = caster->data.UnitWeapons;
    UnitData_t const *d = caster->data.UnitData;
    float sec = w ? (backswing ? w->castBackSwing : w->castPoint) : 0.0f;
    char name[5] = { 0 };
    cstring_t anim;
    uint32_t hold;

    if (item) return 0;
    /* Fix (#1670): a unit morph has no cast point either way. 1.29.2's unstoneform took effect at the order; the engine
     * waited the Gargoyle's castpt 0.5 s. A takeoff's hold is counted before its turn, after which it would read as a
     * landing's and A_MORPH_END would turn the unit back to stone (CAST_RISE). */
    if ((hold = S_SpellMorphMs(caster, code)) || spell_unit_morph(spell, code))
        return backswing ? MAX(hold, spell_rise_ms(caster, code)) : 0;
    if (spell && (spell->flags & AB_INSTANT)) {
        S_SpellCodeString(code, name);
        anim = FindConfigValue(name, "Animnames");
        if (!backswing || !anim || !*anim) return 0;
    }
    if (spell && spell->proc == CAbilityBlink && !backswing)
        return (uint32_t)(MAX(0.0f, S_SpellNumber(code, ABILITY_NUMBER_DURATION, S_SpellLevel(caster, code))) * 1000.0f + 0.5f);
    /* Fix (#1377): Hex and Polymorph skip the caster's castpt and keep its castbsw. 1.29.2's Shadow Hunter and
     * Sorceress hit at the order and ended 1.07 s and 1.08 s later (build/retail/hexpoly.j); the engine waited.
     * Fix (#3079): so does Decouple. A Rider parted inside the order (couple-orders.j), ours its castpt 0.3 s later.
     * Fix (#3099): so do the Replenish spells (spell-order-targets.j, heal-steps.j). */
    static abilityProc_t const at_once[] = { CAbilityHex, CAbilityPolymorph, CAbilityDecouple, CAbilityReplenish,
                                             CAbilityReplenishLife, CAbilityReplenishMana };
    FOR_LOOP(i, sizeof(at_once) / sizeof(at_once[0]))
        if (spell && spell->proc == at_once[i] && !backswing) return 0;
    if (sec == 0.0f && d) sec = backswing ? d->castBackSwing : d->castPoint;
    return (uint32_t)(MAX(0.0f, sec) * 1000.0f + 0.5f);
}

/* Whether another spell of the same order is still in its cast point or backswing beside `thinker` (spell_cast_join):
 * the caster keeps its cast pose until the last of them ends. */
static bool spell_cast_joined(edict_t const *caster, edict_t const *thinker) {
    FILTER_EDICTS(t, t != thinker && t->inuse && t->owner == caster && t->think == S_SpellTargetApproachThink) {
        castPhase_t const phase = G_GetChannel(t)->phase;
        if (phase == CAST_POINT || phase == CAST_BACKSWING) return true;
    }
    return false;
}

static bool spell_cast_holds(edict_t const *caster) {
    return caster->currentmove == &spell_turn_move || caster->currentmove == &spell_cast_move;
}

static bool spell_phase_holds(channel_t const *cast) { return cast->phase == CAST_HOLD || cast->phase == CAST_RISE; }

/* A morph is about to take effect: its hold runs from here. Fix (#3293): it began after the effect, so a takeoff's turn,
 * or the stand of a model without a Morph clip, ended the order first (unit_install_stand_move).
 * #2193, #1890: a timer can give the order between frames, so a unit morph's Dur and Chemical Rage's count from the
 * EFFECT; 1.29.2's Burrow ended 1.45 s after its order (spell-end-moments.j), ours with the frame at 1.5 s. */
static void spell_hold_start(edict_t *thinker, edict_t *caster, uint32_t code) {
    uint32_t const hold = S_SpellMorphMs(caster, code), ms = hold ? hold : spell_rise_ms(caster, code);
    bool const timed = G_AbilityCode(code) == MAKEFOURCC('A','N','c','r') || spell_unit_morph(S_SpellAbilityForCode(code), code);
    channel_t *cast = G_GetChannel(thinker);
    if (ms) cast->phase = hold ? CAST_HOLD : CAST_RISE, cast->phase_end = (timed ? S_CastTime() : G_Time()) + ms;
}

/* Whether a morph holds `unit`'s order (CAST_HOLD, CAST_RISE), whatever move it is in. */
bool S_SpellIsHeld(edict_t const *unit) {
    FILTER_EDICTS(thinker, thinker->inuse && thinker->owner == unit && thinker->think == S_SpellTargetApproachThink)
        if (spell_phase_holds(G_GetChannel(thinker))) return true;
    return false;
}

bool S_SpellIsRising(edict_t const *unit) {
    FILTER_EDICTS(thinker, thinker->inuse && thinker->owner == unit && thinker->think == S_SpellTargetApproachThink)
        if (G_GetChannel(thinker)->phase == CAST_RISE) return true;
    return false;
}

/* The new form's autocast issues its on order during a takeoff's hold, the row's Altitude Adjustment Duration (DataC)
 * after the effect. Fix (#3323): 1.29.2's Destroyer issued `flamingattack` 1.0 s into its 1.1 s, under `avengerform`
 * (destroyer-form-orders.j); ours did inside the form's order. An unset DataC is the first step after the effect.
 * Fix (#3324): a hold that ends ahead of the DataC, Storm Crow Form's (0.6 s and 1 s), has the order at its end. Ours
 * issued none, which 1.29.2's crow does without the research for its Faerie Fire (crow-landing-autocast.j). */
static void spell_rise_think(edict_t const *thinker, edict_t *caster) {
    uint32_t const code = thinker->class_id, level = MAX(1u, S_SpellLevel(caster, code));
    float const rest = MAX(0.0f, S_SpellNumber(code, ABILITY_NUMBER_DURATION, level) - MAX(0.001f, S_SpellData(code, level, 3)));
    uint32_t const due = G_GetChannel(thinker)->phase_end - (uint32_t)(rest * 1000.0f + 0.5f);
    if (G_Time() - due >= FRAMETIME) return; /* not yet, or past */
    S_RiseAutocastOrder(caster);
    G_RunEventsNow(); /* its triggers read the form's order */
}

/* Whether `unit` is in a cast: turning to its target, in its cast point or in its backswing, held by a morph, or on
 * its way into a pair. */
bool S_SpellIsCasting(edict_t const *unit) {
    return spell_cast_holds(unit) || S_SpellIsHeld(unit) || S_CoupleActive(unit);
}

/* Whether the caster faces `at`, its cast's target, closely enough to start its cast point. A cast at nothing (NULL)
 * or at itself, an instant spell's, a structure's and a unit's without turn speed face anything (attack_faces_target).
 * Fix (#1563): an item's use turns too. 1.29.2's Paladin fired a Flare Gun at a point 90 degrees off 0.11 s after
 * UnitUseItemPoint (item-use-order.j); every item's cast faced anything here and fired inside the call. */
bool S_SpellCastFaces(edict_t const *caster, uint32_t code, vec2_t const *at) {
    ability_t const *spell = S_SpellAbilityForCode(code);
    vec2_t dir;

    if (!at || (spell && (spell->flags & AB_INSTANT)) || !unit_canface(caster) || caster->unitinfo.TurnSpeed <= 0.0f)
        return true;
    dir = Vector2_sub(at, &caster->s.origin2);
    return Vector2_len(&dir) <= 0.001f || cosf(atan2f(dir.y, dir.x) - caster->facing) >= cosf(SPELL_CAST_FACING);
}

static bool spell_cast_thinker_faces(edict_t *thinker, edict_t const *caster) {
    edict_t const *goal = spell_cast_goal(thinker);
    return S_SpellCastFaces(caster, thinker->class_id, goal && goal != caster ? &goal->s.origin2 : NULL);
}

/* The order an interrupting cast gives back is issued again, as the cast issued its own (#1610). 1.29.2's
 * attack-moving Priest and Sorceress issued `attack` at the attack-move's point as each autocast's order ended, 1.0 s
 * after the effect, and the next Heal's order 0.01-0.03 s later (ac2.j, autocast.md#the-order-of-an-autocast-cast);
 * an attack order on a unit is issued at that unit. TODO: a Patrol or Follow whose acquired attack a cast
 * interrupted was not measured; it issues nothing here and reads the cast's order until its next one. */
static void spell_resume_order(edict_t *caster, edict_t *goal) {
    uint32_t const attack = G_OrderId("attack");
    unitOrders_t const *orders = caster->orders;
    if (orders && orders->attackmove_waypoint)
        G_PublishIssuedPointOrder(caster, attack, &orders->attackmove_origin, caster->s.player, "attack");
    else if (orders && !orders->patrol_a && !orders->patrol_target && !orders->follow_target && goal &&
             (goal->svflags & SVF_MONSTER))
        G_PublishIssuedTargetOrder(caster, attack, goal, caster->s.player, "attack");
}

/* The end of a cast's backswing: the caster takes up the order its cast interrupted (S_SpellInterrupt) while that
 * order's target lives, or stands, which also starts its next queued order. Fix (#1247): a standing caster takes its
 * acquisition turn at once, as 1.29.2 acquired 2 to 10 ms after a cast's order ended (an enemy in reach, else none);
 * it used to wait for ai_stand's staggered scan. */
static void spell_cast_end(edict_t *thinker, edict_t *caster) {
    channel_t const *cast = G_GetChannel(thinker);
    umove_t *move = cast->resume;
    edict_t *goal = cast->resume_goal, *target = thinker->goalentity;
    uint32_t const spawn = cast->resume_goal_spawn_time, order = G_GetCurrentOrderId(caster), code = thinker->class_id;
    uint32_t const tspawn = cast->target_spawn_time;
    bool const issued = cast->issued;
    ability_t const *spell = S_SpellAbilityForCode(code);
    bool back;

    spell_publish_end(caster, thinker->class_id, NULL);
    G_FreeEdict(thinker);
    /* Fix (#1496): FINISH and ENDCAST run their triggers now, under the cast's order, as 1.29.2 ran them at the end
     * of the backswing; published in the entity pass, they waited for the next frame's event pass, 0.1 s late. A
     * trigger that gave the caster another order, killed or removed it, owns it from there. */
    G_RunEventsNow();
    if (!caster->inuse || M_IsDead(caster) || G_IsDeferredFree(caster) || G_GetCurrentOrderId(caster) != order) return;
    if (spell_cast_joined(caster, thinker)) return;
    /* Fix (#1247): an ordered Heal repeats. Its caster, still under Heal's own order as the cooldown is ready (the
     * backswing held to it, spell_cast_after), heals the target again while it is short of life, and ends the order
     * once it is full, dead or gone. 1.29.2's Priest healed every 1.51 s; the engine healed once. An autocast Heal,
     * which issued its own order (channel_t.issued, #1610), ends its order here and the next autocast picks again,
     * issuing `heal` anew, as 1.29.2's did 0.01-0.03 s later (ac1.j). */
    if (spell && spell->proc == CAbilityHeal && !issued && order && order == G_OrderId(S_AbilityOrder(caster, code)) && target &&
        target->inuse && target->spawn_time == tspawn && !M_IsDead(target) &&
        target->health.value < target->health.max_value && S_CastUnitTargetSpell(caster, code, target)) return;
    /* Fix (#1247): only a unit goal dies. An attack-move's goal is its waypoint, which has no life, so M_IsDead said
     * dead and the caster stood; 1.29.2's Priest went on with its attack-move after an autocast Heal. */
    back = move && (!goal || (goal->inuse && goal->spawn_time == spawn && !((goal->svflags & SVF_MONSTER) && M_IsDead(goal))));
    if (back) unit_setmove(caster, move), caster->goalentity = goal;
    if (back && issued) spell_resume_order(caster, goal);
    else if (unit_stand(caster), caster->currentmove && caster->currentmove->think == ai_stand) G_UnitAcquire(caster);
}

/* The caster's current order when it is one of the morph `code`'s, which the morph's end ends; 0 for another one.
 * Fix (#2023): the way back's too (unrobogoblin): 1.29.2's Tinker read no order a second after turning back, as after
 * the way out (hero-morphs.j). Fix (#3293): and those its registry row names. A Spirit Walker carries Acpf and takes
 * `uncorporealform`, Aetf's, which ours kept until it next stood. */
static uint32_t spell_hold_order(edict_t *caster, uint32_t code) {
    uint32_t const id = G_GetCurrentOrderId(caster);
    ability_t const *spell = S_SpellAbilityForCode(code);
    if (!id || id == G_OrderId(S_AbilityOrder(caster, code)) || id == G_OrderId(S_ToggleOrder(code, false))) return id;
    for (cstring_t const *name = spell ? spell->orders : NULL; name && *name; name++) if (G_OrderId(*name) == id) return id;
    return 0;
}

/* The end of a morph's hold (CAST_HOLD): FINISH and ENDCAST, and the order is over. A caster still in its cast pose
 * (Metamorphosis takes no Morph move) leaves it as after a backswing. 1.29.2's Chemical Rage and Destroyer Form
 * fired ENDCAST alone. */
static void spell_hold_end(edict_t *thinker, edict_t *caster) {
    uint32_t const code = thinker->class_id;
    spellTarget_t const none = { .type = SPELL_TARGET_NONE };
    bool const alive = caster && caster->inuse && !M_IsDead(caster);
    uint32_t const held = alive ? spell_hold_order(caster, code) : 0;
    uint32_t const waiting = alive ? G_UnitQueuedOrderCount(caster) : 0; /* orders given during the hold (#1474) */
    bool const rage = G_AbilityCode(code) == MAKEFOURCC('A','N','c','r');
    uint32_t const rank = alive && rage ? S_SpellLevel(caster, code) : 0, serial = alive ? caster->serial : 0;
    abilityitem_t const item = S_AbilityItem(code);

    /* A unit morph changes the unit's type now, at its end (spell_unit_morph, #1670); orders wait for the hold (#1474),
     * so only a death leaves the unit in the form it had. A takeoff turned at its effect. */
    if (alive && G_GetChannel(thinker)->phase == CAST_HOLD &&
        (spell_unit_morph(item.ability, code) || spell_hero_morph(item.ability, code)))
        spell_message(caster, A_MORPH_END, &item, &none);
    if (alive && spell_cast_holds(caster)) spell_cast_end(thinker, caster);
    else {
        if (caster && caster->inuse)
            spell_publish_end(caster, code, rage || spell_destroyer_form(code) ? &none : NULL);
        G_FreeEdict(thinker);
        /* FINISH and ENDCAST run their triggers now, under the morph's order, as spell_cast_end runs them (#1496):
         * they waited for the next frame and read the order given during the hold (#1474). */
        G_RunEventsNow();
    }
    if (rank && caster->serial == serial) S_ApplyChemicalRageBuff(caster, code, rank);
    if (held && caster->inuse && G_GetCurrentOrderId(caster) == held) G_EndCurrentOrder(caster);
    /* Fix (#1474): an order given during the hold waited for its end; 1.29.2 issued it on the frame of ENDCAST, and
     * its triggers run in that frame too. */
    if (waiting && caster->inuse && !M_IsDead(caster)) G_UnitIssueHeldOrder(caster, waiting), G_RunEventsNow();
}

/* After the effect: an ability that took the caster over (a channel stands it, a morph or Devour's walk moves it)
 * owns it from here, as retail ends a channel with no backswing; otherwise the caster holds its backswing. */
static void spell_cast_after(edict_t *thinker, edict_t *caster) {
    channel_t *cast = G_GetChannel(thinker);
    ability_t const *spell = S_SpellAbilityForCode(thinker->class_id);
    abilityCooldownWindow_t cool;

    /* Fix (#1496): what the effect published (Resurrection's and Animate Dead's SUMMON) runs its triggers now, in the
     * effect's frame, as 1.29.2 ran them; they waited for the next frame's event pass. */
    G_RunEventsNow();
    if (!thinker->inuse) return; /* a cast the effect started replaced this one */
    if (spell_phase_holds(cast)) return; /* a morph's hold runs since its effect (spell_hold_start) */
    if (spell && (spell->flags & AB_CHANNEL)) {
        G_FreeEdict(thinker); /* the channel's end fires FINISH and ENDCAST (spell_channel_close) */
        return;
    }
    /* Fix (#1376): an effect that ended its caster's order cut the cast, ENDCAST alone: 1.29.2's Mirror Image, which
     * hides the Blademaster, fired no FINISH (build/retail/mirror.j); the engine fired FINISH and ENDCAST. */
    if (caster->inuse && !M_IsDead(caster) && caster->currentmove != &spell_cast_move && !G_GetCurrentOrderId(caster)) {
        spell_cast_drop(thinker);
        return;
    }
    if (!caster->inuse || M_IsDead(caster) || caster->currentmove != &spell_cast_move) {
        /* Fix (#3065): an effect that kills its caster cuts the cast, ENDCAST alone: 1.29.2's Kaboom! fired no FINISH
         * (spell-order-rest.j). TODO: measure an effect that only moves a living caster on; it counts as run out. */
        spellTarget_t const st = spell_cast_target(thinker);
        if (caster->inuse) spell_publish_end(caster, thinker->class_id, M_IsDead(caster) ? &st : NULL);
        G_FreeEdict(thinker);
        return;
    }
    cast->phase = CAST_BACKSWING;
    cast->phase_end = S_CastTime() +
        spell_cast_ms(caster, thinker->class_id, cast->source_item, true);
    /* Fix (#1247): Heal holds its order to its cooldown's end, where it heals again or ends (spell_cast_end); 1.29.2's
     * Priest ended it at effect + 1.02 s, past its 0.67 s backswing, where every other cast's order ends. */
    if (spell && spell->proc == CAbilityHeal && S_SpellCooldownWindow(caster, thinker->class_id, &cool))
        cast->phase_end = MAX(cast->phase_end, cool.end_time);
    if (cast->phase_end <= G_Time()) spell_cast_end(thinker, caster);
}

/* One step of a cast past its approach (castPhase_t). The cast ends when the caster died, was stunned or took another
 * order, which replaced its move or goal; a paused caster's cast waits. `turn` turns the caster one step towards its
 * target (not at the order, where retail's first turn update is still to come); the cast point starts on the step
 * that brings it within SPELL_CAST_FACING. True when the cast point is over and the effect is due. */
static bool spell_cast_think(edict_t *thinker, edict_t *caster, bool turn) {
    channel_t *cast = G_GetChannel(thinker);
    spellTarget_t st;

    if (spell_phase_holds(cast)) {
        if (cast->phase == CAST_RISE && caster && !M_IsDead(caster)) spell_rise_think(thinker, caster);
        /* A trigger on the autocast's order may have removed the caster, and the hold with it. */
        if (thinker->inuse && (!caster || !caster->inuse || M_IsDead(caster) || G_Time() >= cast->phase_end))
            spell_hold_end(thinker, caster);
        return false;
    }
    if (!caster || M_IsDead(caster) || unit_hasstatusstate(caster, WC3_STATUS_STATE_STUNNED) ||
        !spell_cast_holds(caster) || caster->goalentity != spell_cast_goal(thinker)) {
        if (caster && !M_IsDead(caster) && spell_cast_holds(caster)) unit_stand(caster);
        spell_cast_drop(thinker);
        return false;
    }
    if (!G_UnitIsWorldActive(caster)) {
        cast->phase_end += FRAMETIME;
        return false;
    }
    if (cast->phase == CAST_TURN) {
        /* Fix (#1563): not in the frame the turn began (phase_end, spell_cast_start). A script's order runs before
         * G_RunEntities, so the thinker turned a whole frame in the order's frame and a Flare Gun 90 degrees off
         * fired at 0.00 s; 1.29.2's first turn update comes after the order, and it fired at 0.11 s. */
        if (turn && G_Time() > cast->phase_end && !spell_cast_thinker_faces(thinker, caster)) unit_facegoal(caster);
        if (!spell_cast_thinker_faces(thinker, caster)) return false;
        cast->phase = CAST_POINT;
        /* #2172: already-facing Healing Ward orders 25 ms apart landed together at the frame's cast point. */
        uint32_t const at = thinker->class_id == MAKEFOURCC('A','h','w','d') ? S_CastTime() : G_Time();
        cast->phase_end = at + spell_cast_ms(caster, thinker->class_id, cast->source_item, false);
        unit_setmove(caster, &spell_cast_move);
        caster->goalentity = spell_cast_goal(thinker);
        /* A unit target's events name where it stood now, as the cast begins, to its cut ENDCAST (#1485); a tree's
         * thinker keeps its approach point in its origin. */
        if (thinker->goalentity && thinker->goalentity != thinker && !thinker->build)
            thinker->s.origin2 = thinker->goalentity->s.origin2;
        st = spell_cast_target(thinker);
        spell_publish_begin(caster, thinker->class_id, &st);
    }
    if (G_Time() < cast->phase_end) return false;
    if (cast->phase == CAST_POINT) return true;
    spell_cast_end(thinker, caster);
    return false;
}

/* A cast that reached its target's range, or was ordered in range, begins: the caster turns to its target, and one
 * already facing it with no cast point (an instant spell's with a backswing) takes effect at once. */
static void spell_cast_start(edict_t *thinker, edict_t *caster) {
    G_GetChannel(thinker)->phase = CAST_TURN, G_GetChannel(thinker)->phase_end = G_Time(); /* the turn's first frame */
    unit_setmove(caster, &spell_turn_move);
    caster->goalentity = spell_cast_goal(thinker);
    if (spell_cast_think(thinker, caster, false)) S_SpellTargetApproachThink(thinker);
}

/* The thinker that carries an accepted cast to its effect (S_SpellTargetApproachThink): the caster, the spell, the
 * target and its incarnation, or the point in its own origin, and the item the cast comes from. It replaces the
 * caster's older pending casts and its channel, and remembers the order a cast interrupts (S_SpellInterrupt). */
static edict_t *spell_cast_thinker(spellCast_t const *c) {
    edict_t *caster = c->caster, *thinker = G_Spawn();
    channel_t *cast;

    if (!thinker) return NULL;
    cast = G_AddChannel(thinker);
    thinker->owner = caster;
    thinker->class_id = c->code;
    thinker->think = S_SpellTargetApproachThink;
    thinker->freetime = G_Time();
    thinker->goalentity = c->point ? thinker : c->target;
    if (c->point) thinker->s.origin2 = *c->point;
    cast->owner_spawn_time = caster->spawn_time;
    cast->target_spawn_time = c->target ? c->target->spawn_time : 0;
    cast->source_item = c->item;
    cast->source_item_spawn_time = c->item_spawn;
    cast->issued = spell_issuer == caster;
    /* Fix (#1247): 1.29.2 took up no acquired attack after the cast; its caster acquired afresh (spell_cast_end). An
     * ordered attack and an attack-move an autocast interrupted went on (cast-resume-auto.j); an ordered cast replaces
     * the order, after which retail's Paladins stood (cast-resume.j). */
    if (spell_interrupter == caster && spell_interrupt_ordered && !spell_cast_holds(caster)) {
        cast->resume = caster->currentmove;
        cast->resume_goal = caster->goalentity;
        cast->resume_goal_spawn_time = caster->goalentity ? caster->goalentity->spawn_time : 0;
    }
    if (c->joins) return thinker;
    /* A unit target pointer alone cannot distinguish two casts aimed at that same unit. */
    spell_cancel_target_approaches(caster, thinker);
    S_SpellCancelChannel(caster);
    return thinker;
}

/* What a cast is aimed at: its point, its unit or tree, or nothing. */
static spellTarget_t spell_cast_aim(spellCast_t const *c) {
    return c->point ? MAKE(spellTarget_t, .type = SPELL_TARGET_POINT, .point = *c->point) :
        c->target ? MAKE(spellTarget_t, .type = SPELL_TARGET_UNIT, .entity = c->target, .point = c->target->s.origin2) :
        MAKE(spellTarget_t, .type = SPELL_TARGET_NONE);
}

/* The issued event of an order the cast carries out, at the widget it names, at its point or at nothing. */
static void spell_publish_issued(spellCast_t const *c) {
    uint32_t const id = c->order ? G_OrderId(c->order) : c->order_id, player = c->caster->s.player;
    edict_t *const unit = c->unnamed ? NULL : c->aim ? c->aim : c->point ? NULL : c->target;
    if (unit) G_PublishIssuedTargetOrder(c->caster, id, unit, player, c->order);
    else if (c->point) G_PublishIssuedPointOrder(c->caster, id, c->point, player, c->order);
    else G_PublishIssuedImmediateOrder(c->caster, id, player, c->order);
}

/* A cast with nothing to wait for (an item's use, Divine Shield's kind, a caster facing its target with no cast point
 * or backswing) takes effect inside its order, which replaces the caster's order as any cast does (1.29.2 stopped a
 * walking Paladin), unless it interrupts one (S_SpellInterrupt) or begins a channel. True when it took. */
static bool spell_cast_now(spellCast_t const *c) {
    edict_t *caster = c->caster;
    ability_t const *spell = S_SpellAbilityForCode(c->code);
    uint32_t const level = S_SpellLevel(caster, c->code);
    spellTarget_t const st = spell_cast_aim(c);
    edict_t *const outer = spell_effect_cast;
    umove_t const *move;
    spellTake_t take;

    spell_cancel_target_approaches(caster, NULL);
    S_SpellCancelChannel(caster);
    move = caster->currentmove;
    spell_publish_begin(caster, c->code, &st);
    spell_effect_cast = NULL; /* an instant cast's effect survives a stop in its EFFECT triggers */
    if (c->point || (c->target && spell_is_tree_interaction(spell)))
        take = spell_execute_point_target(c->clent, caster, c->code, level, spell, c->point ? c->point : &c->target->s.origin2, c->target, c->item, c->item_spawn);
    else if (c->target)
        take = spell_execute_unit_target(&MAKE(spellUnitTargetParams_t, .caster = caster, .code = c->code, .level = level, .spell = spell, .target = c->target, .source_item = c->item, .source_item_spawn_time = c->item_spawn));
    else
        take = spell_execute_no_target(caster, c->code, level, c->item);
    spell_effect_cast = outer;
    bool const lone = caster->inuse && !M_IsDead(caster) && spell_interrupter != caster && !(spell->flags & AB_CHANNEL);
    bool const stands = lone && caster->currentmove == move;
    /* Fix (#3282): a cast given as an order ends under it. 1.29.2's Divine Shield reads `divineshield` at FINISH and
     * ENDCAST, inside the call (spell-target-self.j); ours stood the caster first, so they read 0. Fix (#3293): so do
     * a click's cast and Bladestorm, whose effect puts the Blademaster in a move of his own; his events ran after the
     * order had ended. */
    bool const under_order = lone && !c->item && (c->order || c->order_id || c->clent);
    uint32_t const order = G_GetCurrentOrderId(caster), serial = caster->serial;
    if (stands && !under_order) unit_stand(caster);
    /* An interrupting cast that issued its order gives the interrupted one back at once, issued again (#1610). */
    if (caster->inuse && !M_IsDead(caster) && caster->currentmove == move && spell_interrupter == caster &&
        spell_interrupt_ordered && spell_issuer == caster && !(spell->flags & AB_CHANNEL))
        spell_resume_order(caster, caster->goalentity);
    /* A channel's end fires its own (spell_channel_close), unless its EFFECT triggers cut it before it began; an item
     * whose use failed, or a cast its EFFECT triggers cut, was cut. A cut cast's order stands: 1.29.2's
     * IssueImmediateOrder returned true for a caster its EFFECT trigger killed. */
    if (caster->inuse && take == SPELL_TOOK && !c->item && spell_cools_after_end(spell))
        spell_end_before_cooldown(caster, c->code, level);
    else if (caster->inuse && (!(spell->flags & AB_CHANNEL) || take == SPELL_CUT))
        spell_publish_end(caster, c->code, take == SPELL_TOOK && !M_IsDead(caster) ? NULL : &st);
    if (under_order) {
        G_RunEventsNow(); /* a trigger that gave the caster another order, killed or removed it, owns it from there */
        bool const over = caster->inuse && caster->serial == serial && !M_IsDead(caster) && !G_IsDeferredFree(caster) &&
            G_GetCurrentOrderId(caster) == order;
        if (over && stands && caster->currentmove == move) unit_stand(caster);
        else if (over && spell->proc == CAbilityWhirlwind) G_EndCurrentOrder(caster);
    }
    return take != SPELL_REFUSED;
}

/* #1174, #2267. A spell a creep orders by itself at an enemy holds off every other creep's for a second, whatever the
 * spells, the camps and the distance, also once its caster is gone. Keep the timer on Neutral Hostile's own edict, under
 * Hurl Boulder's code. Sleep had one of its own. Script orders bypass it, and the caster's command-card cooldown still
 * starts at the effect. */
static bool spell_ai_order_ready(edict_t *caster, uint32_t code) {
    if (spell_issuer != caster || caster->s.player != PLAYER_NEUTRAL_AGGRESSIVE || !S_CreepSpellShares(code)) return true;
    abilityCooldown_t *timer = S_SpellAllocCooldown(G_GetPlayerEntityByNumber(caster->s.player), MAKEFOURCC('A','C','t','b'));
    /* A timer's 999 ms hit and its 1000 ms hit can land in the same server frame. */
    uint32_t const now = S_CastTime();
    uint32_t const wait = S_SpellAbilityForCode(code)->proc == CAbilitySleep ? NEUTRAL_SLEEP_INTERVAL : NEUTRAL_BOLT_INTERVAL;
    if (!timer) {
        fprintf(stderr, "No Neutral Hostile cooldown slot for %s\n", GetClassName(code));
        return false;
    }
    if (timer->end_time && (int32_t)(now - timer->start_time) < (int32_t)wait) return false;
    timer->start_time = now;
    timer->end_time = now + NEUTRAL_BOLT_INTERVAL;
    return true;
}

/* Every accepted cast within range starts here (an approach starts its own at range, spell_cast_start): one with
 * nothing to wait for takes effect at once, any other turns, waits out its cast point and holds its backswing on its
 * thinker (issue #587). */
static bool spell_cast_begin(spellCast_t const *c) {
    ability_t const *spell = S_SpellAbilityForCode(c->code);
    vec2_t const *at = c->point ? c->point : c->target && c->target != c->caster ? &c->target->s.origin2 : NULL;
    spellTarget_t const aim = spell_cast_aim(c);
    edict_t *thinker;

    if (S_SpellOrdersLocked(c->caster)) return false;
    /* Fix (#872): a computer's or a creep's own cast published its spell's events alone; 1.29.2 issued the order
     * first, `order windwalk` and the Wind Walk at one instant, so GetIssuedOrderId saw it. */
    if (!spell_ai_order_ready(c->caster, c->code)) return false;
    if (!G_CutChannelForOrder(c->caster)) return false; /* #3278: the cast this one replaces ends ahead of its order */
    /* Fix (#2184): a script's no-target order is issued here, once the cast is accepted and before its CHANNEL.
     * 1.29.2 fired the issued-order trigger first, then CHANNEL, CAST and EFFECT inside IssueImmediateOrder (Robo-Goblin,
     * Avatar, Wind Walk, Divine Shield, War Stomp: hero-morphs.j, instant-cast-order.j); the order natives published it
     * after the cast returned, behind the events an instant cast had already run (spell_effect_due). An order given
     * through the natives is the one issued, also for a computer's cast: a Gargoyle's `unstoneform`, not `stoneform`.
     * Fix (#3065): so are a target and a point order; 1.29.2 fired theirs ahead of CHANNEL too (spell-order-forms.j). */
    if (c->order || c->order_id) {
        spell_publish_issued(c);
        if (spell->proc == CAbilityAncestralSpirit && !c->target) {
            abilityitem_t item = { .code = c->code, .ability = spell };
            edict_t *corpse = S_AncestralSpiritTarget(c->caster, &item, false);
            uint32_t const id = c->order ? G_OrderId(c->order) : c->order_id;
            if (corpse) G_PublishIssuedTargetOrder(c->caster, id, corpse, c->caster->s.player, c->order);
        }
    } else if (spell_issuer == c->caster) {
        S_SpellPublishOrder(c->caster, c->code, S_AbilityOrder(c->caster, c->code), &aim);
    }
    if (spell->proc == CAbilityCoupleInstant) return S_CoupleCast(c->caster, c->code); /* an order of two units */
    if (S_SacrificeCalls(c->code)) return S_SacrificeCall(c->caster, c->target); /* the Pit casts nothing itself (#3075) */
    if (!spell_cast_ms(c->caster, c->code, c->item, false) && !spell_cast_ms(c->caster, c->code, c->item, true) &&
        S_SpellCastFaces(c->caster, c->code, at))
        return spell_cast_now(c);
    if (!(thinker = spell_cast_thinker(c))) return false;
    /* A tree is held in build, the thinker standing at its centre, as an approach's tree is (spell_cast_resolve). */
    if (c->target && spell_is_tree_interaction(spell))
        thinker->build = c->target, thinker->goalentity = thinker, thinker->s.origin2 = c->target->s.origin2;
    spell_cast_start(thinker, c->caster);
    return true;
}

/* The spell being aimed or wound up, excluding a completed cast's backswing. */
uint32_t S_SpellPendingCode(edict_t *unit) {
    if (!spell_cast_holds(unit)) return 0;
    FILTER_EDICTS(t, t->inuse && t->owner == unit && t->think == S_SpellTargetApproachThink) {
        channel_t const *cast = G_GetChannel(t);
        if (cast && (cast->phase == CAST_TURN || cast->phase == CAST_POINT)) return t->class_id;
    }
    return 0;
}

/* Is a spell of `unit` ordered and not cast yet, its walk into range included? */
bool S_SpellOnItsWay(edict_t *unit) {
    if (S_SpellPendingCode(unit)) return true;
    FILTER_EDICTS(t, t->inuse && t->owner == unit && t->think == S_SpellTargetApproachThink) {
        channel_t const *cast = G_GetChannel(t);
        if (cast && cast->phase == CAST_APPROACH) return true;
    }
    return false;
}

/* A Channel with Disable Other Abilities (DataE) locks its caster from its cast point to its end: 1.29.2 refused every
 * order meanwhile, other spells, items, move, attack and a recast, and took a stop that changed nothing
 * (spell-cast-phases.md#channel-options). The cast point is found on the thinker of the caster in its cast pose.
 * Fix (#3342): so is a Blademaster that Mirror Image hides; it took every order and carried it out once it landed. */
bool S_SpellOrdersLocked(edict_t *unit) {
    channel_t const *cast = G_GetChannel(unit);
    uint32_t code = cast ? cast->code : 0;
    ability_t const *spell;

    if (S_MirrorImageHides(unit)) return true;
    if (!code && unit->currentmove == &spell_cast_move) code = S_SpellPendingCode(unit);
    spell = code ? S_SpellAbilityForCode(code) : NULL;
    if (!spell) return false;
    /* Retail 1.29.2: Scroll of Town Portal locks caster orders (stop/move) while channeling (#2779). */
    if (G_AbilityCode(code) == MAKEFOURCC('A','I','t','p') && cast && cast->code == code) return true;
    return spell->proc == CAbilityChannel && S_SpellData(code, S_SpellLevel(unit, code), 5) != 0.0f;
}

/* A computer's or an autocast's cast in the middle of an attack or an attack-move interrupts it, and the caster
 * takes it up again after the backswing: every cast `unit` starts until S_SpellInterrupt(NULL) remembers its order. */
void S_SpellInterrupt(edict_t *unit) { spell_interrupter = unit, spell_interrupt_ordered = unit && G_GetCurrentOrderId(unit); }

/* A computer's or a creep's own cast issues its spell's order before it begins, as a player's click does
 * (spell_issue_order): every cast `unit` starts until S_SpellIssues(NULL) publishes it (#872). */
void S_SpellIssues(edict_t *unit) { spell_issuer = unit; }

/* The spells whose range is between the edges of the caster and its corpse, not their centres: 1.29.2's Meat Wagon got
 * one from 177 with a range of 100 and collisions of 48 and 31 (#3215, corpse-orders.j). */
static bool spell_walks_to_corpse(ability_t const *spell) {
    return spell->proc == CAbilityAncestralSpirit || spell->proc == CAbilityCorpseLoad;
}

/* The distance between the centres at which a spell that picks its target like a point (Kaboom!, a corpse's) is cast,
 * the same for accepting the order and for each step of the walk (#2249). A unit spell's is S_SpellTargetInRange. */
static float spell_unit_reach(ability_t const *spell, edict_t *caster, edict_t *target, float range) {
    if (spell->proc == CAbilitySelfDestruct) return S_SelfDestructReach(caster, target, range); /* NULL: a point */
    if (target && spell_walks_to_corpse(spell) && range > 0)
        return range + MAX(0.0f, caster->collision) + MAX(0.0f, target->collision);
    return range;
}

/* Is the caster near enough to cast at the unit? Unsummon and the Acolyte's Sacrifice count to the building's cells, and
 * the Pit's own calls the Acolyte from anywhere. `walking`: asked on the way, not as the order comes. An Acolyte that
 * stands over the Pit already begins on its first step, 0.05 s after the order in 1.29.2 (sacrifice-order.j). */
static bool spell_in_reach(spellCast_t const *c, float range, bool walking) {
    abilityProc_t const proc = S_SpellAbilityForCode(c->code)->proc;
    if (proc == CAbilityUnsummon && range > 0.0f)
        return S_UnsummonInRange(c->caster, c->target, c->code, S_SpellLevel(c->caster, c->code));
    if (proc == CAbilitySacrifice)
        return S_SacrificeCalls(c->code) || (walking && S_SacrificeInReach(c->caster, c->target));
    return S_SpellTargetInRange(c->caster, c->target, range);
}

/* The range a cast must reach: the approach's, Eat Tree's to the tree's edge. Force of Nature has no custom
 * approach-range override. */
static float spell_cast_range(edict_t *caster, uint32_t code) {
    uint32_t const level = S_SpellLevel(caster, code);
    ability_t const *spell = S_SpellAbilityForCode(code);
    if (spell->proc == CAbilityEatTree) return spell_tree_target_range(code, level, caster);
    return code == MAKEFOURCC('A','E','f','n') ? S_SpellRange(code, level) : spell_approach_range(code, level, spell);
}

/* A cast at nothing never approaches: at its cast point it only checks the caster can still pay and cast it. */
static void spell_cast_resolve_none(edict_t *thinker, edict_t *caster) {
    channel_t const *cast = G_GetChannel(thinker);
    ability_t const *spell = S_SpellAbilityForCode(thinker->class_id);
    abilityitem_t item = { .code = thinker->class_id, .ability = spell };
    spellTarget_t st = { .type = SPELL_TARGET_NONE };
    uint32_t const level = caster && spell ? S_SpellLevel(caster, item.code) : 0;

    if (!caster || !spell || !spell_item_source_valid(caster, cast->source_item, cast->source_item_spawn_time) ||
        !spell_validate(NULL, caster, item.code, level, NULL, 0.0f, cast->source_item) ||
        !spell_message(caster, A_VALIDATE, &item, &st)) {
        /* Fix (#3128): a cast whose mana went to another one by its cast point fires FINISH and ENDCAST there, as the
         * second of two War Stomps did in 1.29.2 (shared-orders-list.j); ours fired ENDCAST alone. */
        if (caster && spell && !cast->source_item && !S_SpellCanPay(caster, item.code, level))
            spell_publish_end(caster, item.code, NULL), G_FreeEdict(thinker);
        else spell_cast_drop(thinker);
        return;
    }
    bool const late = !cast->source_item && spell_cools_after_end(spell);
    if (spell_execute_no_target(caster, item.code, level, cast->source_item) == SPELL_TOOK && late) {
        /* Fix (#3293): ENDCAST reads the order, over right after it; the Blademaster's vanishing had ended it before. */
        uint32_t const order = G_GetCurrentOrderId(caster), serial = caster->serial;
        G_FreeEdict(thinker);
        spell_end_before_cooldown(caster, item.code, level);
        if (order && caster->inuse && caster->serial == serial && !G_IsDeferredFree(caster) &&
            G_GetCurrentOrderId(caster) == order && !spell_cast_holds(caster)) G_EndCurrentOrder(caster);
        return;
    }
    spell_cast_after(thinker, caster);
}

/* The unit-target end of spell_cast_resolve: the ability's target rules, the range during the approach, then mana
 * and cooldown, which can change while walking and during the cast point. The cast starts at range; at its cast
 * point its effect runs, on a target that walked off meanwhile too. */
static void spell_cast_resolve_unit(edict_t *thinker, edict_t *target, bool approach) {
    channel_t const *cast = G_GetChannel(thinker);
    edict_t *caster = S_SpellChannelOwner(thinker);
    uint32_t const code = thinker->class_id, level = S_SpellLevel(caster, code);
    ability_t const *spell = S_SpellAbilityForCode(code);
    float const range = spell_cast_range(caster, code);
    abilityitem_t item = { .code = code, .ability = spell };
    spellTarget_t st = { .type = SPELL_TARGET_UNIT, .entity = target };

    if (!S_SpellAllowsTarget(code, caster, target) || !spell_message(caster, A_VALIDATE, &item, &st)) {
        unit_stand(caster);
        spell_cast_drop(thinker);
        return;
    }
    if (approach && !spell_in_reach(&MAKE(spellCast_t, .caster = caster, .target = target, .code = code), range, true)) return;
    if (!spell_validate(NULL, caster, code, level, target,
            approach && spell->proc != CAbilityUnsummon ? range : 0.0f, cast->source_item)) {
        unit_stand(caster);
        spell_cast_drop(thinker);
        return;
    }
    if (approach) {
        spell_cast_start(thinker, caster);
        return;
    }
    spell_execute_unit_target(&MAKE(spellUnitTargetParams_t, .caster = caster, .code = code, .level = level, .spell = spell, .target = target, .source_item = cast->source_item, .source_item_spawn_time = cast->source_item_spawn_time));
    spell_cast_after(thinker, caster);
}

/* Ranged unit and point spells are accepted before the caster is in range.
 * Warsmash's CBehaviorTargetSpellBase owns that approach phase and only performs
 * the spell effect once canReach(target, castRange) becomes true. The selected
 * unit or point remains authoritative while this thinker watches the ordinary
 * Move order; replacing that order cancels the pending cast. Once in range the
 * same thinker runs the cast's phases (spell_cast_think), and at its cast point
 * validates the target once more and runs the effect: `approach` is false then. */
static void spell_cast_resolve(edict_t *thinker, bool approach) {
    channel_t *thinker_cast = G_GetChannel(thinker);
    edict_t *caster = S_SpellChannelOwner(thinker);
    edict_t *move_goal = thinker ? thinker->goalentity : NULL;
    uint32_t code = thinker ? thinker->class_id : 0;
    ability_t const *spell = S_SpellAbilityForCode(code);
    bool const tree_approach = spell_is_tree_interaction(spell) &&
        move_goal == thinker;
    edict_t *target = tree_approach ? thinker->build : move_goal;
    abilityitem_t item = { .code = code, .ability = spell };
    edict_t *source_item = thinker && thinker_cast ? thinker_cast->source_item : NULL;
    bool const point_target = spell && move_goal == thinker && !tree_approach &&
        (S_SpellTargetTypeForCode(spell, code) == SPELL_TARGET_POINT || S_SpellTargetTypeForCode(spell, code) == SPELL_TARGET_UNIT_OR_POINT);
    /* Ability-owned entity cursors retain the entity and incarnation while
     * approaching, rather than freezing a point at the original click. */
    bool const entity_point_target = spell && !tree_approach && move_goal != thinker &&
        S_SpellTargetTypeForCode(spell, code) == SPELL_TARGET_POINT;
    uint32_t level;
    float range;
    spellTarget_t st;

    if (!approach && !move_goal) {
        spell_cast_resolve_none(thinker, caster);
        return;
    }
    if (!caster || M_IsDead(caster) || !target || !spell ||
        !spell_item_source_valid(caster, source_item, thinker_cast->source_item_spawn_time) ||
        (!point_target && !entity_point_target && !tree_approach && spell->proc != CAbilityAncestralSpirit &&
         S_SpellTargetTypeForCode(spell, code) != SPELL_TARGET_UNIT &&
         S_SpellTargetTypeForCode(spell, code) != SPELL_TARGET_UNIT_OR_POINT)) {
        if (caster && caster->goalentity == move_goal) {
            caster->goalentity = NULL;
            unit_stand(caster);
        }
        spell_cast_drop(thinker);
        return;
    }
    if (tree_approach && (!thinker_cast || !target || !target->inuse ||
                               target->spawn_time != thinker_cast->target_spawn_time)) {
        spell_cast_drop(thinker);
        return;
    }
    if (!point_target && !tree_approach && S_SpellChannelTarget(thinker) != target) {
        if (caster->goalentity == target && move_is_active_order_walk(caster)) {
            caster->goalentity = NULL;
            unit_stand(caster);
        }
        spell_cast_drop(thinker);
        return;
    }
    /* A replacement order is authoritative. If the same spell-owned Move is
     * still active but its target died/disappeared, terminate that approach too. */
    /* A tree is an occupied destructable, so the Giant's Move can naturally
     * finish at its collision edge and switch to Stand before the next spell
     * approach tick. Keep the pending Grab Tree order alive in that case and
     * evaluate its collision-adjusted range below. A different goal still
     * means the player replaced the order. Past the approach, spell_cast_think
     * watched the order. */
    if (approach && (caster->goalentity != move_goal ||
                     (!move_is_active_order_walk(caster) && !tree_approach))) {
        spell_cast_drop(thinker);
        return;
    }
    level = S_SpellLevel(caster, code);
    range = spell_cast_range(caster, code);
    if (point_target || entity_point_target || tree_approach) {
        edict_t *clent = G_GetPlayerEntityByNumber(caster->s.player);
        vec2_t const *validate_point = tree_approach ? &target->s.origin2 : &move_goal->s.origin2;
        spellPointValidateParams_t val = MAKE(spellPointValidateParams_t,
                                              .clent = clent, .caster = caster, .code = code,
                                              .level = level, .point = validate_point,
                                              .range = 0.0f, .source_item = source_item);
        /* The ability owns entity eligibility, including destructables which
         * ordinary unit-target validation intentionally rejects. */
        st = (entity_point_target || tree_approach) ?
             MAKE(spellTarget_t, .type = SPELL_TARGET_UNIT, .entity = target) :
             MAKE(spellTarget_t, .type = SPELL_TARGET_POINT, .point = move_goal->s.origin2);
        if ((spell_is_tree_interaction(spell) && !G_UnitAbilityLevel(caster, code)) ||
            (!tree_approach && !spell_validate_point(&val)) ||
            (spell->proc == CAbilityEatTree && !S_SpellAllowsTarget(code, caster, target)) ||
            !spell_message(caster, A_VALIDATE, &item, &st)) {
            if (caster->goalentity == move_goal) caster->goalentity = NULL;
            unit_stand(caster);
            spell_cast_drop(thinker);
            return;
        }
        /* A large Giant need only reach a tree's edge rather than overlap
         * the destructable's centre to cast Grab Tree. */
        if (spell_is_tree_interaction(spell))
            range = spell_tree_target_range(code, level, caster);
        else range = spell_unit_reach(spell, caster, entity_point_target ? target : NULL, range);
        float const distance = spell_is_tree_interaction(spell) ?
            spell_tree_distance(caster, target) :
            Vector2_distance(&caster->s.origin2, &target->s.origin2);
        if (approach && range > 0.0f && distance > range)
            return;
        if (approach) {
            spell_cast_start(thinker, caster);
            return;
        }
        spell_execute_point_target(clent, caster, code, level, spell, validate_point,
                                   (tree_approach || entity_point_target) ? target : NULL,
                                   source_item, thinker_cast->source_item_spawn_time);
        spell_cast_after(thinker, caster);
        return;
    }
    spell_cast_resolve_unit(thinker, target, approach);
}

/* #1890. Mana paid in the entity pass is visible to the next frame's timers. If
 * the pool changes in that interval, pay it in the timer pass on either side
 * of the deadline instead. Derive both frames from the saved cast. */
void S_CollectMorphMana(edict_t *ent) {
    channel_t const *cast = G_GetChannel(ent);
    if (!cast || cast->phase != CAST_HOLD) return;
    int32_t const until = (int32_t)(cast->phase_end - G_Time());
    if (!until || until <= -(int32_t)FRAMETIME || until >= (int32_t)FRAMETIME ||
        !spell_caster_morph(S_SpellAbilityForCode(ent->class_id), ent->class_id)) return;
    edict_t *caster = S_SpellChannelOwner(ent);
    if (caster && G_UnitIsWorldActive(caster)) S_TrackMorphMana(caster, until > 0);
}

/* #2316: War Stomp lands at 1.470, before the 1.500 timer. A caster changing
 * its mana pool at a boundary turns after tied timers but before regeneration. */
bool S_CastFrameDeadline(edict_t *ent, uint64_t *remaining) {
    channel_t const *cast = G_GetChannel(ent);
    if (!cast) return false;
    bool const revert = ent->think == morph_end;
    bool const turning = !revert && spell_phase_holds(cast) &&
        spell_unit_morph(S_SpellAbilityForCode(ent->class_id), ent->class_id);
    if (revert || spell_phase_holds(cast)) {
        if (!turning && G_AbilityCode(ent->class_id) != MAKEFOURCC('A','N','c','r')) return false;
    } else if (cast->phase != CAST_POINT && cast->phase != CAST_BACKSWING) return false;
    uint32_t const due = revert ? (ent->freetime ? ent->freetime : ent->spawn_time) : cast->phase_end;
    uint32_t const left = G_Time() - due;
    if ((!left && !turning) || left >= FRAMETIME) return false;
    edict_t *caster = S_SpellChannelOwner(ent);
    if (!caster || !G_UnitIsWorldActive(caster) || G_IsDeferredFree(caster)) return false;
    *remaining = left * TIMER_TICKS_PER_MS;
    return true;
}

void S_SpellTargetApproachThink(edict_t *thinker) {
    channel_t *cast = G_GetChannel(thinker);
    edict_t *caster = S_SpellChannelOwner(thinker);

    if (!cast || cast->phase == CAST_APPROACH) {
        spell_cast_resolve(thinker, true);
        return;
    }
    if (!spell_cast_think(thinker, caster, true)) return;
    edict_t *const outer = spell_effect_cast;
    spell_effect_cast = thinker; /* its EFFECT triggers can cut it (spell_effect_due) */
    spell_cast_resolve(thinker, false);
    spell_effect_cast = outer;
    /* A cast whose effect could not happen any more freed its thinker: its caster leaves the cast pose. */
    if (!thinker->inuse && caster->inuse && !M_IsDead(caster) && spell_cast_holds(caster) && !spell_cast_joined(caster, thinker))
        unit_stand(caster);
}

/* Point casts walk to their own thinker. Only an item use gets the measured item walk timing. */
bool S_SpellIsItemApproach(edict_t *goal) {
    channel_t const *cast = goal->think == S_SpellTargetApproachThink ? G_GetChannel(goal) : NULL;
    return cast && cast->phase == CAST_APPROACH && cast->source_item;
}

/* Does the walk to `goal` go right up to the point of its cast, as Kaboom!'s does at the ground? Others cast from their
 * range. */
bool S_SpellWalksOntoPoint(edict_t *goal) {
    channel_t const *cast = goal->think == S_SpellTargetApproachThink ? G_GetChannel(goal) : NULL;
    ability_t const *spell = cast && cast->phase == CAST_APPROACH ? S_SpellAbilityForCode(goal->class_id) : NULL;
    return spell && spell->proc == CAbilitySelfDestruct;
}

/* Use the pending cast's rawcode so a custom Ancestral Spirit keeps its own range. */
float S_SpellCorpseReach(edict_t *caster) {
    if (!(caster->goalentity->svflags & SVF_DEADMONSTER)) return 0;
    FILTER_EDICTS(t, t->inuse && t->owner == caster && t->think == S_SpellTargetApproachThink) {
        ability_t const *spell = S_SpellAbilityForCode(t->class_id);
        if (spell && spell_walks_to_corpse(spell) && S_SpellChannelTarget(t) == caster->goalentity)
            return spell_unit_reach(spell, caster, caster->goalentity, spell_cast_range(caster, t->class_id));
    }
    return 0;
}

/* The walk of a pending `code` ended on its goal: check its range before the stand ends the order. A point cast with
 * nearly no range (Kaboom!) could step from out of range onto the point in one frame, and the cast was dropped. */
bool S_SpellApproachArrived(edict_t *caster, uint32_t code) {
    FILTER_EDICTS(t, t->inuse && t->owner == caster && t->class_id == code && t->think == S_SpellTargetApproachThink) {
        channel_t const *cast = G_GetChannel(t);
        if (!cast || cast->phase != CAST_APPROACH || caster->goalentity != spell_approach_move_goal(t)) continue;
        S_SpellTargetApproachThink(t);
        return !move_is_active_order_walk(caster);
    }
    return false;
}

#define SPELL_STRAIGHT_STOP 32.0f // world units, one pathing cell, short of the reach at which a straight walk ends

/* #2915: the route to a building's or a tree's blocked centre bent the Sapper round to a corner, 345 from a Town Hall
 * 1.29.2's met head on from 205. With a clear line to just before where Kaboom! goes off (a footprint can reach out a
 * cell past that), it walks that line, towards `end`. */
bool S_SpellStraightApproach(edict_t *caster, vec2_t *end) {
    edict_t *goal = caster->goalentity;
    if (!goal || !goal->pathtex) return false;
    FILTER_EDICTS(t, t->inuse && t->owner == caster && t->think == S_SpellTargetApproachThink) {
        ability_t const *spell = S_SpellAbilityForCode(t->class_id);
        if (!spell || spell->proc != CAbilitySelfDestruct || S_SpellChannelTarget(t) != goal) continue;
        vec2_t const from = Vector2_sub(&caster->s.origin2, &goal->s.origin2);
        float const reach = spell_unit_reach(spell, caster, goal, spell_cast_range(caster, t->class_id));
        float const stop = reach + SPELL_STRAIGHT_STOP;
        if (Vector2_len(&from) <= stop) return false;
        *end = Vector2_mad(&goal->s.origin2, stop / Vector2_len(&from), &from);
        return CM_LineIsPathableForRadiusFlags(&caster->s.origin2, end, caster->collision,
                                               M_UnitStaticPathingFlags(caster));
    }
    return false;
}

/* Start the ordinary walk order used to bring an out-of-range spell target into range. */
static bool spell_begin_target_approach(edict_t *caster, uint32_t code, edict_t *target,
                                        vec2_t const *point, edict_t *source_item,
                                        uint32_t source_item_spawn_time) {
    edict_t *thinker, *goal;
    vec2_t approach;

    if (!caster || (!target && !point) || (target && point) ||
        !S_UnitCanTranslate(caster) || S_GoldMineWorkerIsInside(caster) || S_SpellOrdersLocked(caster) ||
        !G_CutChannelForOrder(caster)) /* #3278 */
        return false;

    /* Replace the old pending cast before installing a new Move order. */
    thinker = spell_cast_thinker(&MAKE(spellCast_t, .caster = caster, .code = code, .target = target, .point = point,
                                       .item = source_item, .item_spawn = source_item_spawn_time));
    if (!thinker) return false;
    goal = thinker->goalentity;
    /* Tree pathing blocks movement to the target center. Route War Club to a
     * reachable cell within its authored cast range instead, while the cast
     * thinker retains the tree as its validated ability target. */
    ability_t const *spell = S_SpellAbilityForCode(code);
    if (target && spell_is_tree_interaction(spell)) {
        uint32_t const level = S_SpellLevel(caster, code);
        float const range = spell_tree_target_range(code, level, caster);
        bool found = CM_ClosestReachablePointForRadiusFlags(
            &caster->s.origin2, &target->s.origin2, caster->collision,
            M_UnitStaticPathingFlags(caster), &approach) &&
            spell_tree_distance_from_point(target, &approach,
                M_UnitStaticPathingFlags(caster)) <= range;
        /* If the path map cannot provide an interaction cell (for example
         * during a map transition), retain the ordinary entity Move order.
         * Rejecting the cast here leaves the command cursor consumed without
         * giving the player the expected walk response. */
        if (found) {
            goal = thinker;
            thinker->build = target;
            thinker->s.origin2 = approach;
        }
    }
    thinker->goalentity = goal;
    order_move(caster, goal);
    if (caster->goalentity != goal || !move_is_active_order_walk(caster)) {
        G_FreeEdict(thinker);
        return false;
    }
    return true;
}

/* Command-card casts bypass G_IssueUnit*Order, so report the accepted spell
 * order to innate owners such as Stop's guard position the same way. */
static void spell_order_accepted(edict_t *caster, ability_t const *spell) {
    S_UnitAbilityOrderAccepted(caster, spell->orders && *spell->orders ? *spell->orders : spell->classname);
}

/* A command-card click issues the spell's order, as the order natives do (m_unit.c), once the click is valid and
 * before the cast, so GetIssuedOrderId and the issued-order events see the cast before it starts. The click used to
 * cast by rawcode and publish none (issue #463). An item's click, and a script's use of an item, which takes the
 * same path, issue its inventory slot's order (useslot1..6) at the cast's target, as 1.29.2 did (#1552); the cast
 * ends that order as it ends its own. They published nothing. The cast it replaces ends first (#3278); false when that
 * cost the caster its life. */
static bool spell_issue_order(edict_t *caster, uint32_t code, spellTarget_t const *st, edict_t *source_item) {
    if (!G_CutChannelForOrder(caster)) return false;
    item_t const *rec = G_ItemState(source_item);
    if (!source_item) S_SpellPublishOrder(caster, code, S_AbilityOrder(caster, code), st);
    else if (rec && rec->inventory_slot >= 0) G_PublishItemSlotOrder(caster, rec->inventory_slot, st);
    return true;
}

/* #3278: a click on the spell the caster is casting changes nothing, as its order does (S_SpellOrderedAgain). */
static bool spell_clicked_again(edict_t *caster, uint32_t code, edict_t const *source_item) {
    return !source_item && spell_running_code(caster) == code;
}

/* The issued-order events of a command-card click on `code`, `order` at the target `st`: a cast's order, a toggle's
 * on or off order (S_ToggleOrder), an autocast's. */
void S_SpellPublishOrder(edict_t *caster, uint32_t code, cstring_t order, spellTarget_t const *st) {
    uint32_t const named_id = G_OrderId(order);
    uint32_t const id = named_id ? named_id : S_AbilityOrderId(caster, code);
    cstring_t const label = named_id ? order : NULL;
    if (!id) {
        /* Not every registered spell has an order the order table knows (fixtures without profile text included). */
        fprintf(stderr, "S_SpellPublishOrder: '%.4s' names no order (%s); its click issues none\n", (cstring_t)&code,
                order ? order : "no Order");
        return;
    }
    if (st->type == SPELL_TARGET_UNIT) G_PublishIssuedTargetOrder(caster, id, st->entity, caster->s.player, label);
    else if (st->type == SPELL_TARGET_POINT) G_PublishIssuedPointOrder(caster, id, &st->point, caster->s.player, label);
    else G_PublishIssuedImmediateOrder(caster, id, caster->s.player, label);
}

/* A toggle's A_ORDER: its on or off order (S_ToggleOrderState) turns it that way as its button does, by casting it
 * or, for `autocast` (the arrows, whose button is a one-shot cast), by selecting its autocast. A cast that does not take
 * (Immolation without its mana) is refused. These orders were refused before (issue #480). Fix (#3323): one that finds
 * the toggle that way already is refused too, without an event: 1.29.2 answered false for all 15 toggles asked
 * (toggle-orders-twice.j); ours took and issued it, but for Defend's "undefend" (#3199). */
bool S_SpellToggleOrder(edict_t *ent, abilityCall_t const *call, bool autocast) {
    int const on = S_ToggleOrderState(call->item->code, call->order);
    spellTarget_t const none = { .type = SPELL_TARGET_NONE };
    if (on < 0 || !!S_AbilityMessage(ent, A_TOGGLE_ON, call) == on) return false;
    if (autocast) return G_SetUnitAutocast(ent, call->item->code, on);
    spell_message(ent, A_EXECUTE, call->item, &none);
    G_InvalidateUnitCommands(ent);
    return !!S_AbilityMessage(ent, A_TOGGLE_ON, call) == on;
}

/* An arrow's A_ISSUED_TARGET_ORDER: its target order (S_ArrowTargetOrder), by string or id, or no order at all for
 * its button's click, attacks call->entity once with the arrow through `fire` and leaves its autocast as it is; any
 * other order is not the arrow's. IssueTargetOrder(u, "blackarrow", t) was refused before (issue #494). */
abilityOrderResult_t S_SpellArrowOrder(edict_t *ent, abilityCall_t const *call, arrowFire_t fire) {
    cstring_t const order = call->order ? S_ArrowTargetOrder(call->item->code) : NULL;
    if (call->order && (!order || G_OrderId(order) != G_OrderId(call->order))) return ABILITY_ORDER_UNHANDLED;
    return fire(ent, call->entity, call->item->code) ? ABILITY_ORDER_ACCEPTED : ABILITY_ORDER_REJECTED;
}

/* Called when user clicks a target entity for a UNIT-target spell. */
static bool spell_unit_target_selected(edict_t *clent, edict_t *target) {
    edict_t *caster = G_GetMainSelectedUnit(clent->client);
    uint32_t code = S_SpellCurrentCode(clent, 0);
    uint32_t level = S_SpellLevel(caster, code);
    ability_t const *spell = S_SpellAbilityForCode(code);
    float range = spell_approach_range(code, level, spell);
    abilityitem_t item = { .code = code, .ability = spell };
    edict_t *source_item = clent->client->menu.ability_item;
    uint32_t source_item_spawn_time = clent->client->menu.ability_item_spawn_time;
    spellTarget_t st = { .type = SPELL_TARGET_UNIT, .entity = target };

    if (!spell || !spell_item_source_valid(caster, source_item, source_item_spawn_time)) {
        return false;
    }
    if (spell->proc == CAbilityEatTree)
        range = spell_tree_target_range(code, level, caster);
    /* The arrows (Searing, Cold, Black, Poison, Incinerate, Orb of Annihilation) are attack modifiers, not
     * unit-target spell casts: their procedure answers the click as it answers its target order (S_SpellArrowOrder),
     * arming one projectile whose mana is spent at the weapon's damage point, so it bypasses cast-time mana and
     * cooldown. The click issues the arrow's target order once accepted; it issued none before (issue #494). */
    {
        abilityCall_t const click = MAKE(abilityCall_t, .item = &item, .entity = target);
        abilityOrderResult_t const arrow = (abilityOrderResult_t)S_AbilityMessage(caster, A_ISSUED_TARGET_ORDER, &click);
        cstring_t const order = arrow == ABILITY_ORDER_ACCEPTED && !source_item ? S_ArrowTargetOrder(code) : NULL;
        if (order) S_SpellPublishOrder(caster, code, order, &st);
        if (arrow == ABILITY_ORDER_ACCEPTED) spell_order_accepted(caster, spell);
        if (arrow != ABILITY_ORDER_UNHANDLED) return arrow == ABILITY_ORDER_ACCEPTED;
    }
    /* Range is intentionally excluded here. An otherwise valid out-of-range
     * target is an accepted order; the caster must walk into cast range. */
    if (!spell_validate(clent, caster, code, level, target, 0.0f, source_item)) {
        return false;
    }
    /* Fix (#1211): a refused click said nothing. 1.29.2 shows the reason and keeps the cursor; an ability's own
     * validation names its reason through the player it is given as the call's entity (Holy Light, Death Coil). */
    if (!S_SpellAllowsTarget(code, caster, target)) {
        G_ShowCommandErrorKey(clent, spell_refusal_key(code, caster, target), NULL);
        return false;
    }
    if (!S_AbilityMessage(caster, A_VALIDATE, &MAKE(abilityCall_t, .item = &item, .entity = clent, .target = &st))) {
        return false;
    }
    if (spell_clicked_again(caster, code, source_item)) return true;

    if (!spell_in_reach(&MAKE(spellCast_t, .caster = caster, .target = target, .code = code), range, false)) {
        if (!spell_begin_target_approach(caster, code, target, NULL, source_item, source_item_spawn_time)) {
            return false;
        }
        spell_issue_order(caster, code, &st, source_item);
        spell_order_accepted(caster, spell);
        return true;
    }

    if (!spell_issue_order(caster, code, &st, source_item) ||
        !spell_cast_begin(&MAKE(spellCast_t, .clent = clent, .caster = caster, .code = code, .target = target,
                                .item = source_item, .item_spawn = source_item_spawn_time))) return false;
    spell_order_accepted(caster, spell);
    return true;
}

/* Build Tiny uses the same game-authored cursor entity as ordinary worker
 * placement.  The generic client already renders its snapped model and
 * red/green pathing footprint.  Only the game chooses which building it is. */
static bool spell_is_tiny_structure(ability_t const *spell) {
    return spell && spell->proc == CAbilityTinyStructure;
}

static void spell_tiny_cursor_clear(edict_t *clent) {
    entityState_t empty = {0};
    if (!clent || !clent->client || G_ClientMenuUISuppressed(clent)) return;
    gi.Write(PF_BYTE, &(int32_t){svc_cursor});
    gi.Write(PF_ENTITY, &empty);
    gi.unicast(clent);
}

static bool spell_tiny_cursor_show(edict_t *clent, edict_t *caster, uint32_t code) {
    entityState_t cursor;
    gameClient_t *owner;
    uint32_t building;
    if (!clent || !clent->client || !caster) return false;
    building = S_TinyStructureUnitId(caster, code, MAX(1u, S_SpellLevel(caster, code)));
    owner = G_GetPlayerClientByNumber(caster->s.player);
    if (!building || !G_UnitIsBuilding(building) || !owner) return false;
    if (G_ClientMenuUISuppressed(clent)) return true;
    FillUnitData(&cursor, building, "stand");
    cursor.player = caster->s.player;
    G_SetEntityTeamColor(&cursor, owner->ps.color);
    cursor.pathing_preview = EntityPathingPreviewPack(
        caster->s.number,
        EntityPathingPreviewPrevented(cursor.pathing_preview),
        EntityPathingPreviewRequired(cursor.pathing_preview));
    gi.Write(PF_BYTE, &(int32_t){svc_cursor});
    gi.Write(PF_ENTITY, &cursor);
    gi.unicast(clent);
    return true;
}

/* Point execution may be reached through an ability-owned entity cursor.
 * Keep that target for Move and validation until the actual cast. */
static bool spell_point_or_entity_target_selected(edict_t *clent, vec2_t const *point, edict_t *target) {
    if (!clent || !clent->client || !point) {
        return false;
    }
    edict_t *caster = G_GetMainSelectedUnit(clent->client);
    uint32_t code = S_SpellCurrentCode(clent, 0);
    uint32_t level;
    ability_t const *spell;
    float range;
    abilityitem_t item;
    edict_t *source_item;
    uint32_t source_item_spawn_time;
    spellPointValidateParams_t val;
    if (!caster) {
        return false;
    }
    level = S_SpellLevel(caster, code);
    spell = S_SpellAbilityForCode(code);
    /* Force of Nature has no custom approach-range override. Avoid invoking
     * its ability callback with a NULL caster from this entity-click path. */
    range = code == MAKEFOURCC('A','E','f','n') ? S_SpellRange(code, level) :
            spell_approach_range(code, level, spell);
    item = MAKE(abilityitem_t, .code = code, .ability = spell);
    source_item = clent->client->menu.ability_item;
    source_item_spawn_time = clent->client->menu.ability_item_spawn_time;
    val = MAKE(spellPointValidateParams_t,
               .clent = clent, .caster = caster, .code = code, .level = level,
               .point = point, .range = 0.0f, .source_item = source_item);

    if (!spell || !spell_item_source_valid(caster, source_item, source_item_spawn_time)) {
        return false;
    }
    if (!spell_validate_point(&val)) {
        return false;
    }
    spellTarget_t st = target ? MAKE(spellTarget_t, .type = SPELL_TARGET_UNIT, .entity = target) :
                                MAKE(spellTarget_t, .type = SPELL_TARGET_POINT, .point = *point);
    if (!spell_message(caster, A_VALIDATE, &item, &st)) {
        return false;
    }

    range = spell_unit_reach(spell, caster, target, range);
    /* War Club uses the edge of the large caster and the tree footprint. */
    if (target && spell_is_tree_interaction(spell))
        range += MAX(0.0f, caster->collision) + MAX(0.0f, target->collision);
    bool const again = spell_clicked_again(caster, code, source_item);
    if (!again && range > 0.0f && Vector2_distance(&caster->s.origin2, point) > range) {
        if (!spell_begin_target_approach(caster, code, target, target ? NULL : point,
                                         source_item, source_item_spawn_time)) {
            return false;
        }
        spell_issue_order(caster, code, &st, source_item);
        spell_order_accepted(caster, spell);
        if (spell_is_tiny_structure(spell)) spell_tiny_cursor_clear(clent);
        else S_SpellCursorSplat(clent, 0.0f);
        G_SendPointConfirmation(clent, point, false);
        return true;
    }

    bool const tree = target && spell->proc == CAbilityGrabTree;
    if (!again && (!spell_issue_order(caster, code, &st, source_item) ||
                   !spell_cast_begin(&MAKE(spellCast_t, .clent = clent, .caster = caster, .code = code,
                                           .target = tree ? target : NULL, .point = tree ? NULL : point,
                                           .item = source_item, .item_spawn = source_item_spawn_time)))) return false;
    if (!again) spell_order_accepted(caster, spell);
    if (spell_is_tiny_structure(spell)) spell_tiny_cursor_clear(clent);
    else S_SpellCursorSplat(clent, 0.0f);
    G_SendPointConfirmation(clent, point, false);
    return true;
}

/* A ground click while a unit-only spell is armed: 1.29.2 refuses it with this line and keeps the cursor (#1211). A
 * building-only spell asks for a building, the Acolyte's Sacrifice for its pit (#2837); they asked for a unit. */
static bool spell_unit_point_refused(edict_t *clent, vec2_t const *point) {
    uint32_t const code = S_SpellCurrentCode(clent, 0);
    abilityLevel_t const *row = G_AbilityLevel(code, S_SpellLevel(G_GetMainSelectedUnit(clent->client), code));
    bool const building = row && row->targs && spell_targets_structures_only(S_SpellTargetMask(row->targs));
    ability_t const *spell = S_SpellAbilityForCode(code);
    (void)point;
    G_ShowCommandErrorKey(clent, !building ? "Targetunit" : spell && spell->proc == CAbilitySacrifice ? "Targetpit" : "Targetstructure", NULL);
    return false;
}

/* Called when user clicks a location for a POINT-target spell. */
static bool spell_point_target_selected(edict_t *clent, vec2_t const *point) {
    return spell_point_or_entity_target_selected(clent, point, NULL);
}

static bool spell_ability_entity_target_selected(edict_t *clent, edict_t *target) {
    if (!clent || !clent->client || !target || !target->inuse) return false;
    if (!S_SpellEntityTargetMode(clent)) {
        return false;
    }
    return spell_point_or_entity_target_selected(clent, &target->s.origin2, target);
}

/* Entity hits arrive as Select commands from the universal client. While a
 * spell's point cursor is active, treat those hits as point casts at the
 * entity's ground position (retail accepts clicks on pickups for Blink). */
bool S_SpellPointTargetMode(edict_t *clent) {
    return clent && clent->client && !clent->client->menu.on_entity_selected &&
           clent->client->menu.on_location_selected == spell_point_target_selected;
}

/* Whether the open target mode is one spell_cmd opened (a spell's or an item's), the only kind Quick Cast finishes
 * (g_quick_cast.c): Attack, Move, the harvest and build commands keep their click. */
bool S_SpellTargetModeOpen(edict_t const *clent) {
    menu_t const *menu = clent && clent->client ? &clent->client->menu : NULL;
    return menu && (menu->on_entity_selected == spell_unit_target_selected ||
                    menu->on_entity_selected == spell_ability_entity_target_selected ||
                    menu->on_location_selected == spell_point_target_selected);
}

/* Whether the open target mode places a building (a worker's, an Ancient's roots, Tiny Structure). 1.29.2's minimap
 * moves the view then; in every other target mode its left click is the target (minimap-clicks.md). */
bool S_TargetModePlacesBuilding(gameClient_t const *client) {
    if (client->menu.on_location_selected == build_menu_send_builder || S_AncientRootPlacing(client)) return true;
    return client->menu.on_location_selected == spell_point_target_selected &&
           spell_is_tiny_structure(S_SpellAbilityForCode(client->menu.ability_code));
}

/* Retail 1.29.2 checks UNIT_TYPE_TOWNHALL classification (UnitBalance.type / ROC UnitData.type plus UnitAddType /
 * UnitRemoveType) rather than UnitData.buffType, so custom utyp=townhall buildings work (#2779). */
bool S_UnitIsTownHall(edict_t const *unit) {
    if (!unit) return false;
    if (unit->script_unit_types & (1u << WC3_UNIT_TYPE_TOWNHALL)) return true;
    if (unit->script_unit_types_removed & (1u << WC3_UNIT_TYPE_TOWNHALL)) return false;
    UnitBalance_t const *b = unit->data.UnitBalance ? unit->data.UnitBalance : G_UnitBalance(unit->class_id);
    UnitData_t const *d = unit->data.UnitData ? unit->data.UnitData : G_UnitData(unit->class_id);
    return G_UnitRowsHaveClassification(b, d, "townhall");
}

bool S_SpellEntityTargetMode(edict_t *clent) {
    ability_t const *spell;
    abilityitem_t item;
    abilityCall_t call;
    if (!clent || !clent->client) return false;
    spell = S_SpellAbilityForCode(S_SpellCurrentCode(clent, 0));
    if (!spell) return false;
    item = MAKE(abilityitem_t, .code = S_SpellCurrentCode(clent, 0), .ability = spell);
    call = MAKE(abilityCall_t, .item = &item);
    spell->proc(G_GetMainSelectedUnit(clent->client), A_SPELL_TARGET_MODE, &call);
    return call.spell_entity_target_mode;
}

bool S_SpellEntityTarget(edict_t *clent, edict_t *target) {
    return clent && clent->client && target && target->inuse &&
           (clent->client->menu.on_entity_selected ?
             clent->client->menu.on_entity_selected(clent, target) :
             spell_ability_entity_target_selected(clent, target));
}

/* The open target mode, whosever it is, is over: the circle and the building it left under the cursor go, and no click
 * is its any more. Only a spell was told to take its circle back before, so Attack Ground's stayed when another unit was
 * selected, and a spell's or a Tiny item's stayed under an item picked up or aimed over it, for the player and its
 * allies. */
void S_AbilityTargetModeExit(edict_t *clent) {
    menu_t *menu = clent && clent->client ? &clent->client->menu : NULL;
    if (!menu || (!menu->on_entity_selected && !menu->on_location_selected)) return;
    S_SpellCursorSplat(clent, 0.0f);
    spell_tiny_cursor_clear(clent);
    menu->on_entity_selected = NULL, menu->on_location_selected = NULL;
    menu->supports_order_queue = menu->order_queue_chained = false;
}

bool S_SpellPointTargetEntity(edict_t *clent, edict_t *target) {
    if (!S_SpellPointTargetMode(clent) || !target || !target->inuse) return false;
    return spell_point_target_selected(clent, &target->s.origin2);
}

/* No-target (self-cast / instant) execute in-place. */
/* The command card's no-target cast by `caster`, from its inventory `source_item` if the click came from one. */
static void spell_no_target_cast(edict_t *clent, edict_t *caster, uint32_t code, edict_t *source_item) {
    uint32_t const level = S_SpellLevel(caster, code), source_item_spawn_time = clent->client->menu.ability_item_spawn_time;
    ability_t const *spell = S_SpellAbilityForCode(code);
    abilityitem_t item = { .code = code, .ability = spell };
    spellTarget_t st = { .type = SPELL_TARGET_NONE, .entity = NULL };

    if (!spell || !spell_item_source_valid(caster, source_item, source_item_spawn_time)) return;
    if (!spell_validate(clent, caster, code, level, NULL, 0.0f, source_item)) return;
    if (!spell_message(caster, A_VALIDATE, &item, &st)) return;
    if (spell_clicked_again(caster, code, source_item) || !spell_issue_order(caster, code, &st, source_item)) return;
    spell_cast_begin(&MAKE(spellCast_t, .clent = clent, .caster = caster, .code = code, .item = source_item,
                           .item_spawn = source_item_spawn_time));
}

/* A no-target command-card cast goes to the main selected unit, and a Channel without Unique Cast to every selected
 * unit of its type too: 1.29.2 cast a Visible Channel with each of three selected Footmen and a Unique Cast one with
 * one of them, a Taunt with one of three Mountain Giants and a Channel with one of three Paladins, as each hero is a
 * subgroup of its own (spell-cast-phases.md#channel-options). The main unit alone cast it before (issue #647). */
static void spell_no_target_execute(edict_t *clent) {
    edict_t *caster = G_GetMainSelectedUnit(clent->client), *source_item = clent->client->menu.ability_item;
    uint32_t const code = S_SpellCurrentCode(clent, 0);
    uint32_t const options = spell_channel_options(code, S_SpellLevel(caster, code));

    spell_no_target_cast(clent, caster, code, source_item);
    if (source_item || !options || (options & CHANNEL_UNIQUE_CAST) || G_UnitIsHero(caster)) return;
    FOR_CONTROLLABLE_SELECTED_UNITS(clent->client, ent)
        if (ent != caster && ent->class_id == caster->class_id && G_UnitAbilityLevel(ent, code))
            spell_no_target_cast(clent, ent, code, NULL);
}

bool S_CastNoTargetSpell(edict_t *caster, uint32_t code) { return S_CastOrderedNoTargetSpell(caster, code, NULL); }

/* Whether `order` asks a unit morph for the form the unit has. Fix (#3293): 1.29.2 refuses it and raises nothing:
 * `unburrow` on a standing Crypt Fiend, `unravenform`, `unstoneform`, `unsubmerge`, `unbearform` (spell-end-moments.j).
 * The cast turns a unit to the form it is not in, so ours burrowed on `unburrow`; Storm Crow Form's was taken as done.
 * A Spirit Walker's two forms name each other's orders through two abilities, which he has one at a time. */
static bool spell_form_kept(edict_t const *caster, uint32_t code, cstring_t order) {
    ability_t const *spell = S_SpellAbilityForCode(code);
    uint32_t const level = MAX(1u, S_SpellLevel(caster, code));
    if (!spell_unit_morph(spell, code) || spell->proc == CAbilitySpiritWalkerForm) return false;
    switch (S_ToggleOrderState(code, order)) {
    case 0: return caster->class_id == S_SpellDataId(code, level, 1);
    case 1: return caster->class_id == S_SpellUnitId(code, level);
    default: return false;
    }
}

/* A no-target cast that a script's `order` asked for (IssueImmediateOrder): the cast issues that order as it starts
 * (spell_cast_begin), so its triggers run ahead of the cast's. */
bool S_CastOrderedNoTargetSpell(edict_t *caster, uint32_t code, cstring_t order) {
    uint32_t level;
    ability_t const *spell;
    spellTarget_t target = { .type = SPELL_TARGET_NONE };

    if (!caster || !code || !G_UnitAbilityLevel(caster, code) || S_UnitPolymorphed(caster)) {
        if (WC3_MISHA_DEBUG_ENABLED() && code == MAKEFOURCC('A','r','s','g'))
            fprintf(stderr, "WC3_MISHA cast-rejected ability=Arsg reason=missing_caster_ability_or_polymorph caster=%u level=%u polymorphed=%u\n",
                    caster ? (unsigned)caster->s.number : 0u,
                    caster ? G_UnitAbilityLevel(caster, code) : 0u,
                    caster ? (unsigned)S_UnitPolymorphed(caster) : 0u);
        return false;
    }
    spell = S_SpellAbilityForCode(code);
    abilityitem_t item = { .code = code, .ability = spell };
    if (!spell || S_SpellTargetTypeForCode(spell, code) != SPELL_TARGET_NONE || !S_AbilityHasCommand(spell)) {
        if (WC3_MISHA_DEBUG_ENABLED() && code == MAKEFOURCC('A','r','s','g'))
            fprintf(stderr, "WC3_MISHA cast-rejected ability=Arsg reason=ability_shape spell=%p target_type=%u command=%u\n",
                    (void *)spell, spell ? (unsigned)S_SpellTargetTypeForCode(spell, code) : 0u,
                    (unsigned)(spell && S_AbilityHasCommand(spell)));
        return false;
    }
    /* Turning a Mana Flare off is no cast: it works on cooldown and without mana. */
    if (spell->proc == CAbilityManaFlare && (S_ManaFlareActive(caster) || (order && !S_ToggleOrderState(code, order))))
        return S_ManaFlareOff(caster, code, order);
    if (order && spell_form_kept(caster, code, order)) return false;
    level = S_SpellLevel(caster, code);
    if (!spell_validate(NULL, caster, code, level, NULL, 0, NULL)) {
        if (WC3_MISHA_DEBUG_ENABLED() && code == MAKEFOURCC('A','r','s','g'))
            fprintf(stderr, "WC3_MISHA cast-rejected ability=Arsg reason=spell_validate caster=%u alive=%u stunned=%u silenced=%u cooldown=%u mana_ok=%u mana=%.1f/%.1f cost=%.1f\n",
                    (unsigned)caster->s.number, (unsigned)S_SpellIsAliveTarget(caster),
                    (unsigned)unit_hasstatusstate(caster, WC3_STATUS_STATE_STUNNED), (unsigned)S_UnitIsSilenced(caster),
                    (unsigned)S_SpellCooldownReady(caster, code),
                    (unsigned)S_SpellCanPay(caster, code, level), caster->mana.value,
                    caster->mana.max_value, S_SpellUnitCost(caster, code, level));
        return false;
    }
    if (spell->proc == CAbilityRoboGoblin && order && !S_TinkerCanOrder(caster, code, order)) return false;
    if (!spell_message(caster, A_VALIDATE, &item, &target)) {
        if (WC3_MISHA_DEBUG_ENABLED() && code == MAKEFOURCC('A','r','s','g'))
            fprintf(stderr, "WC3_MISHA cast-rejected ability=Arsg reason=ability_validate caster=%u\n",
                    (unsigned)caster->s.number);
        return false;
    }

    if (WC3_MISHA_DEBUG_ENABLED() && code == MAKEFOURCC('A','r','s','g'))
        fprintf(stderr, "WC3_MISHA cast-accepted ability=Arsg caster=%u level=%u mana_before=%.1f cost=%.1f cooldown_ready=%u\n",
                (unsigned)caster->s.number, level, caster->mana.value,
                S_SpellUnitCost(caster, code, level), (unsigned)S_SpellCooldownReady(caster, code));

    return spell_cast_begin(&MAKE(spellCast_t, .caster = caster, .code = code, .order = order));
}

/* Whether `code` is a spell the unit casts at nothing, and whether it can cast it now. */
static bool spell_casts_at_nothing(uint32_t code) {
    ability_t const *spell = S_SpellAbilityForCode(code);
    return spell && S_AbilityHasCommand(spell) && S_SpellTargetTypeForCode(spell, code) == SPELL_TARGET_NONE;
}

static bool spell_ready_at_nothing(edict_t *caster, uint32_t code) {
    abilityitem_t const item = S_AbilityItem(code);
    spellTarget_t const none = { .type = SPELL_TARGET_NONE };
    return G_UnitAbilityLevel(caster, code) && !S_UnitPolymorphed(caster) &&
        spell_validate(NULL, caster, code, S_SpellLevel(caster, code), NULL, 0, NULL) &&
        spell_message(caster, A_VALIDATE, &item, &none);
}

/* A further spell of an order that has begun one: a thinker of its own pays, takes effect and ends it, while the caster
 * stays in the pose of the first. After an instant spell nothing is held and it is a cast like any other.
 * TODO: a channel or a morph takes the whole caster, so it does not join. 1.29.2 casts two Starfalls on one order
 * (same-order-pairs.j), which takes a caster with two channels. */
static void spell_cast_join(edict_t *caster, uint32_t code) {
    spellCast_t const cast = { .caster = caster, .code = code, .joins = true };
    edict_t *thinker;
    if (!spell_cast_holds(caster)) {
        spell_cast_begin(&MAKE(spellCast_t, .caster = caster, .code = code));
        return;
    }
    if ((S_SpellAbilityForCode(code)->flags & AB_CHANNEL) || S_SpellMorphMs(caster, code)) {
        fprintf(stderr, "Shared order: '%.4s' takes the whole caster and is not cast beside another spell\n", (cstring_t)&code);
        return;
    }
    if (!(thinker = spell_cast_thinker(&cast))) return;
    G_GetChannel(thinker)->phase = CAST_TURN, G_GetChannel(thinker)->phase_end = G_Time();
    if (spell_cast_think(thinker, caster, false)) S_SpellTargetApproachThink(thinker);
}

/* Is a cast of `code` over, FINISH and all, within its order? Avatar fires no FINISH and does not count. */
static bool spell_ends_in_order(edict_t *caster, uint32_t code) {
    ability_t const *spell = S_SpellAbilityForCode(code);
    return !(spell->flags & AB_CHANNEL) && !spell_cools_after_end(spell) &&
        !spell_cast_ms(caster, code, NULL, false) && !spell_cast_ms(caster, code, NULL, true);
}

/* An order without a target. Fix (#3128): it went to one spell. 1.29.2 casts every spell on the order that it can, the
 * one the unit got first before the others, each at the order, with its own cast point, mana, cooldown and events; the
 * order is issued once. One that cannot be cast then fires CHANNEL, FINISH and ENDCAST as long as another can be
 * (tools/parity/probes/shared-orders-list.j; measured for a cooldown).
 * Fix (#3344): both of two Wind Walks or Divine Shields were cast. A cast that is over within the order ends the order:
 * 1.29.2 casts the newest that is ready alone, and the next older on the next order (same-order-pairs.j). Two Avatars
 * are both cast. Not measured: such a spell that is older than a ready one with a cast point; ours casts both. */
bool S_CastOrderSpells(edict_t *caster, uint32_t code, cstring_t order) {
    spellTarget_t const none = { .type = SPELL_TARGET_NONE };
    bool ready[ORDER_SPELLS_MAX] = { false }, any = false, begun = false;
    uint32_t count = 0;
    orderSpells_t all;

    S_UnitSpellsForOrder(caster, order, code, &all);
    FOR_LOOP(i, all.count) if (spell_casts_at_nothing(all.codes[i])) all.codes[count++] = all.codes[i];
    if (count < 2) return S_CastOrderedNoTargetSpell(caster, code, order);
    if (S_SpellOrdersLocked(caster)) return false;
    FOR_LOOP(i, count) {
        ready[i] = spell_ready_at_nothing(caster, all.codes[i]);
        if (ready[i] && !any && spell_ends_in_order(caster, all.codes[i]))
            return S_CastOrderedNoTargetSpell(caster, all.codes[i], order);
        any |= ready[i];
    }
    if (!any || !G_CutChannelForOrder(caster)) return false; /* #3278 */
    G_PublishIssuedImmediateOrder(caster, G_OrderId(order), caster->s.player, order);
    for (uint32_t i = count; i-- > 0 && caster->inuse && !M_IsDead(caster);) {
        if (!ready[i]) {
            S_SpellPublish(spell_event(caster, all.codes[i], &none), EVENT_PLAYER_UNIT_SPELL_CHANNEL);
            spell_publish_end(caster, all.codes[i], NULL);
        } else if (begun) spell_cast_join(caster, all.codes[i]);
        else begun = spell_cast_begin(&MAKE(spellCast_t, .caster = caster, .code = all.codes[i]));
    }
    return true;
}

bool S_CastPointTargetSpell(edict_t *caster, uint32_t code, vec2_t const *point) {
    uint32_t level;
    float range;
    ability_t const *spell;
    spellTarget_t target;

    if (!caster || !point || !code || !G_UnitAbilityLevel(caster, code) || S_UnitPolymorphed(caster)) return false;
    spell = S_SpellAbilityForCode(code);
    abilityitem_t item = { .code = code, .ability = spell };
    if (!spell || (S_SpellTargetTypeForCode(spell, code) != SPELL_TARGET_POINT &&
                   S_SpellTargetTypeForCode(spell, code) != SPELL_TARGET_UNIT_OR_POINT) ||
        !S_AbilityHasCommand(spell) || (spell->flags & AB_TOGGLE)) return false;
    level = S_SpellLevel(caster, code);
    range = S_SpellRange(code, level);
    spellPointValidateParams_t val = MAKE(spellPointValidateParams_t,
                                          .caster = caster, .code = code, .level = level,
                                          .point = point, .range = range, .source_item = NULL);
    if (!spell_validate_point(&val)) return false;
    target = MAKE(spellTarget_t, .type = SPELL_TARGET_POINT, .point = *point);
    if (!spell_message(caster, A_VALIDATE, &item, &target)) return false;
    return spell_cast_begin(&MAKE(spellCast_t, .caster = caster, .code = code, .point = point));
}

/* Autocast and AI orders use the same target and resource contract as a player-selected unit spell. */
bool S_CastUnitTargetSpell(edict_t *caster, uint32_t code, edict_t *unit) {
    uint32_t level;
    ability_t const *spell;
    spellTarget_t target = { .type = SPELL_TARGET_UNIT, .entity = unit };

    if (!caster || !unit || !code) return false;
    if (!G_UnitAbilityLevel(caster, code)) return false;
    if (S_UnitPolymorphed(caster)) return false;
    spell = S_SpellAbilityForCode(code);
    abilityitem_t item = { .code = code, .ability = spell };
    if (!spell) return false;
    /* Aast has no player cursor. Its AI order names a corpse and checks its edge in A_VALIDATE. */
    bool const spirit = spell->proc == CAbilityAncestralSpirit;
    spellTargetType_t const target_type = S_SpellTargetTypeForCode(spell, code);
    if (!spirit && target_type != SPELL_TARGET_UNIT && target_type != SPELL_TARGET_UNIT_OR_POINT) return false;
    if (!S_AbilityHasCommand(spell)) return false;
    level = S_SpellLevel(caster, code);
    if (!spell_validate(NULL, caster, code, level, unit, spirit ? 0.0f : S_SpellRange(code, level), NULL)) return false;
    if (!S_SpellAllowsTarget(code, caster, unit)) return false;
    if (!spell_message(caster, A_VALIDATE, &item, &target)) return false;
    return spell_cast_begin(&MAKE(spellCast_t, .caster = caster, .code = code, .target = unit));
}

/* Resolve the applying entity incarnation carried by a timed status.  Status
 * procedures own expiry/damage policy; this helper only centralizes the
 * persistent source pointer plus source_spawn_time identity contract. */
edict_t *S_SpellStatusSource(heroabilitystatus_t const *slot) {
    edict_t *source;
    if (!slot || !(source = slot->source) || !source->inuse) return NULL;
    return source->spawn_time == slot->source_spawn_time ? source : NULL;
}

/* Does `target` carry the buff `code` puts on its target, at any of the ability's levels? That buff is the first
 * BuffID token of a level: later tokens name what lands on other units (Frost Armor's `BUfa,Bfro` slows the
 * attacker with Bfro, Parasite's `BNpa,BNpm` marks the minion). Autocast asks it so a buff is not cast again on a
 * unit that has it; a player's own cast may still refresh. A row without BuffID has nothing to ask. */
bool S_SpellTargetHasOwnBuff(edict_t const *target, uint32_t code) {
    abilityLevel_t const *row, *prev = NULL;
    /* G_AbilityLevel clamps past the last level, so a repeated row ends the walk. */
    for (uint32_t level = 1; (row = G_AbilityLevel(code, level)) != prev; level++, prev = row)
        if (row->buffID && strlen(row->buffID) >= 4 && G_UnitStatusLevel(target, FS_SLKKey(row->buffID)))
            return true;
    return false;
}

/* Where `target` comes in the pick's order, lower first: the angle off the caster's facing for AUTOCAST_FACING (0 to
 * 2, as 1 - cos), 0 for AUTOCAST_NEAREST, whose distance alone decides; the caster after all others with caster_last.
 * Fix (#1864): Heal takes the caster last. 1.29.2's Priest at 150/290 healed a Footman at 300/420 first and every
 * 1.53 s after; at distance 0 the caster always won and healed itself. */
static float autocast_rank(autocastPick_t const *pick, edict_t const *target) {
    vec2_t const dir = Vector2_sub(&target->s.origin2, &pick->caster->s.origin2);
    float const turn = pick->order == AUTOCAST_FACING && target != pick->caster ?
        1.0f - cosf(atan2f(dir.y, dir.x) - pick->caster->facing) : 0.0f;
    return (pick->caster_last && target == pick->caster ? 4.0f : 0.0f) + turn;
}

/* Shared acquisition for ordinary unit-target autocast abilities.
 * Ability-specific procedures still own relation and wounded-only policy; this
 * helper centralizes authored range, target masks, the pick's order (nearest, or
 * facing for Inner Fire, #1856) and the normal cast path. */
bool S_AutocastAcquire(autocastPick_t const *pick) {
    edict_t *caster = pick->caster, *best = NULL;
    uint32_t const code = pick->code;
    float best_distance = FLT_MAX, best_rank = FLT_MAX;
    float range;
    abilityitem_t item;
    cstring_t targs;
    bool self;

    if (!caster || !code) return false;
    item = S_AbilityItem(code);
    if (!item.ability) return false;
    range = S_SpellRange(code, S_SpellLevel(caster, code));
    if (range <= 0.0f) range = pick->fallback;
    /* Fix (#1697): Heal looks as far as the caster type's acquire and walks into its cast range. 1.29.2's Priest
     * (Heal range 250) healed a Footman 400 away once nearer friends were full; only the cast range was searched.
     * BZ_COMPAT_GUESS: centre to centre and the type's acquire, as Raise Dead's measured search is the acquire.
     * Fix (#1856): Inner Fire (range 500) too: the Priest put it on a Footman 541 away (autocast-friend-pick.j i8). */
    if ((item.ability->proc == CAbilityHeal || item.ability->proc == CAbilityInnerFire) && caster->data.UnitWeapons)
        range = MAX(range, caster->data.UnitWeapons->acquisitionRange);
    targs = G_AbilityLevel(code, S_SpellLevel(caster, code))->targs;
    /* A list naming `self` allows the caster to autocast on itself when the
     * ability is self-only (Frenzy), sensed (Frost Armor), or friendly (Heal,
     * Inner Fire), matching retail 1.29.2 Priest self-autocast. */
    {
        uint32_t const mask = targs ? S_SpellTargetMask(targs) : 0;
        self = (mask & BZ_TARG_BIT(TARG_SELF)) && (pick->sense || pick->friendly || !spell_targets_side_mask(mask));
    }
    FILTER_EDICTS(target, (target != caster || self) && S_SpellIsAliveTarget(target)) {
        float distance, rank;
        /* Fix (#2931): a friend is whom `friend` means. 1.29.2's Priest left a wounded Footman of a player its own was
         * only passive to, and Neutral Passive's, alone, though Heal names `neutral` and takes both when ordered. */
        if (pick->sense ? !pick->sense(caster, code, target) :
            pick->friendly ? !S_SharesSpells(caster, target) : !S_SpellIsEnemy(caster, target))
            continue;
        if (pick->wounded && target->health.value >= target->health.max_value) continue;
        /* The ability's validation accepts a unit whose buff would only be refreshed, which a player's cast may
         * do, so the nearest such unit used to be cast on again after every cooldown (a Sorceress slowing one
         * enemy ten times). BZ_COMPAT_GUESS: retail may refresh a buff about to expire; when is not known, so
         * autocast never refreshes. Heal is no such spell: its buff outlasts its cooldown, and 1.29.2's Priest healed
         * one Footman every 1.53 s (ac1.j, heal-buffs.j). */
        if (item.ability->proc != CAbilityHeal && S_SpellTargetHasOwnBuff(target, code)) continue;
        if (!S_SpellAllowsTarget(code, caster, target)) continue;
        /* Filter through the ability's ordinary validation before choosing
         * the nearest candidate. A nearer unit may already carry this buff or
         * otherwise fail application while a farther valid target is available. */
        spellTarget_t spell_target = MAKE(spellTarget_t, .type = SPELL_TARGET_UNIT, .entity = target);
        abilityCall_t call = MAKE(abilityCall_t, .item = &item, .target = &spell_target);
        if (!S_AbilityMessage(caster, A_VALIDATE, &call)) continue;
        distance = Vector2_distance(&target->s.origin2, &caster->s.origin2);
        rank = autocast_rank(pick, target);
        if ((range <= 0.0f || distance <= range) && (rank < best_rank || (rank == best_rank && distance < best_distance)))
            best = target, best_distance = distance, best_rank = rank;
    }
    if (best && !S_SpellTargetInRange(caster, best, S_SpellRange(code, S_SpellLevel(caster, code))))
        return S_IssueUnitTargetSpell(caster, code, best); /* walks into range first, as a player's order does */
    return best && S_CastUnitTargetSpell(caster, code, best);
}

bool S_AutocastAcquireUnit(edict_t *caster, uint32_t code, bool friendly, bool wounded, float fallback_range) {
    ability_t const *spell = S_AbilityItem(code).ability;
    bool const heal = spell && spell->proc == CAbilityHeal;
    return S_AutocastAcquire(&MAKE(autocastPick_t, .caster = caster, .code = code, .fallback = fallback_range, .friendly = friendly, .wounded = wounded, .caster_last = heal));
}

/* The unit `unit` is attacking now, chasing or swinging, by an order or an acquisition; NULL otherwise: an
 * attack-move's waypoint and a stale goal are no target. Was s_ai_cast.c's own; autocast asks it too. */
edict_t *S_UnitAttackTarget(edict_t const *unit) {
    edict_t *goal = unit->goalentity;
    if (!unit->unit_state || !unit->currentmove || unit->currentmove->proc != CAbilityAttack || !S_SpellIsAliveTarget(goal)) return NULL;
    return unit->unit_state->attack_target_spawn_time == goal->spawn_time ? goal : NULL;
}

/* Slow's, Curse's and Faerie Fire's reason to autocast: an enemy attacking a unit of the caster's own or an allied
 * player. Measured in 1.29.2 (autocast.md#who-a-debuff-goes-to): a Sorceress slowed a Footman attacking her, her
 * Peasant, her farm or an ally's Peasant, also while it walked there under an Attack order, and never one that walked
 * by, stood, held or attacked another player's or a neutral unit. Any enemy in range was slowed (issue #622). The 3 s
 * a caster made before its foes waits is its autocast scan (G_TryUnitIdleAutocast, #1247); one made beside a foe
 * already attacking slows it at once (autocast-birth-foe.j), which the 3 s wait of issue #737 refused.
 * Fix (#3358): a paused unit attacks nobody, whatever its order says. A Druid of the Talon left a paused Footman with
 * its attack order alone (crow-landing-autocast.j, foe-druid); ours put Faerie Fire on it. */
bool S_AutocastFoeSense(edict_t *caster, uint32_t code, edict_t *target) {
    edict_t *victim = G_UnitHasFlag(target, UNIT_FLAG_PAUSED) ? NULL : S_UnitAttackTarget(target);
    (void)code;
    return victim && S_SpellIsEnemy(caster, target) && S_SharesSpells(caster, victim);
}

/* Inner Fire's: a friend that is attacking, the caster too; a Priest passed over a Footman walking by. Fix (#1856):
 * 1.29.2's Priest attacking put it on itself, after the Footman fighting beside it (autocast-friend-pick.j i2, i4,
 * i5); the caster was never one, as the side filter this replaced. Inner Fire's pick puts it last (caster_last).
 * BZ_COMPAT_GUESS: a friend still walking to its target counts; not measured. */
bool S_AutocastFighterSense(edict_t *caster, uint32_t code, edict_t *target) {
    (void)code;
    return S_SharesSpells(caster, target) && S_UnitAttackTarget(target);
}

/* The same acquisition for an ability whose reason to cast is not one side: `sense` says, for autocast only, which
 * units it is for (a unit without the buff, a unit with something to dispel). The target list, range, mana,
 * cooldown and the ability's own validation are the player's cast's. A spell without a range looks as far as the
 * caster notices units. */
bool S_AutocastAcquireSensed(edict_t *caster, uint32_t code, autocastSense_t sense) {
    return S_AutocastAcquire(&MAKE(autocastPick_t, .caster = caster, .code = code, .fallback = caster ? G_AcquisitionRange(caster) : 0.0f, .sense = sense));
}

/* Common homing spell-missile launch contract.  The ability owns payload and
 * impact policy; this helper owns authored MissileArt, source presentation,
 * target identity, movement, and projectile presentation lifecycle. */
edict_t *S_SpawnUnitTargetSpellMissile(edict_t *caster, uint32_t code, edict_t *target, float speed, umove_t *move) {
    cstring_t art;
    edict_t *missile;

    if (!caster || !target || !code || !move) return NULL;
    missile = G_Spawn();
    if (!missile) return NULL;
    art = G_AbilityEffectArt(code, WC3_EFFECT_MISSILE, 0);
    missile->class_id = code;
    missile->s.origin = caster->s.origin;
    missile->facing = caster->facing;
    missile->s.model = art ? G_RegisterModel(art) : 0;
    missile->s.scale = G_UnitProjectileScale(caster);
    missile->s.player = caster->s.player;
    G_InheritUnitTeamColor(missile, caster);
    missile->goalentity = target;
    channel_t *cast = G_AddChannel(missile);
    cast->owner_spawn_time = caster->spawn_time;
    cast->target_spawn_time = target->spawn_time;
    missile->owner = caster;
    missile->velocity = MAX(0.0f, speed) / 1000.0f;
    missile->movetype = MOVETYPE_FLYMISSILE;
    missile->currentmove = move;
    G_StartProjectilePresentation(missile);
    return missile;
}

/* Commit an already-resolved spell relocation without choosing presentation.
 * Destination search/failure policy and source/destination art remain with the
 * owning ability; this helper owns the authoritative position/FOW/event step. */
void S_SpellCommitRelocation(edict_t *unit, vec2_t const *position) {
    vec2_t old_position;

    if (!unit || !position) return;
    old_position = unit->s.origin2;
    unit->s.origin2 = *position;
    unit->s.origin.x = position->x;
    unit->s.origin.y = position->y;
    if (unit->s.flags & EF_FOW_BLOCKER) G_FowMarkBlockersDirty();
    gi.LinkEntity(unit);
    G_UnitPositionChanged(unit, &old_position);
    G_GuardRelocated(unit);
}

/* Standard relocation presentation used by Mass Teleport/Way Gate: SpecialArt
 * at both ends layered over the presentation-neutral commit primitive. */
void S_SpellRelocateUnit(edict_t *unit, uint32_t code, vec2_t const *position) {
    vec2_t source;

    if (!unit || !position) return;
    source = unit->s.origin2;
    /* An explicit spell teleport ends the old caster-owned swarm; normal
     * movement and raw script repositioning are not treated as teleports. */
    if (Vector2_distance(&source, position) > 0.001f)
        S_LocustSwarmCancelForCaster(unit);
    G_SpawnAbilityEffectAtPoint(code, WC3_EFFECT_SPECIAL, 0, &source, true);
    S_SpellCommitRelocation(unit, position);
    G_SpawnAbilityEffectAtPoint(code, WC3_EFFECT_SPECIAL, 0, &unit->s.origin2, true);
}

/* Resolve the original caster incarnation carried by a homing spell missile.
 * This mirrors target-incarnation tracking so a recycled owner edict cannot be
 * attributed an older projectile impact. */
edict_t *S_SpellProjectileOwner(edict_t *missile) {
    edict_t *owner;
    channel_t const *cast = G_GetChannel(missile);
    if (!cast || !(owner = missile->owner) || !owner->inuse) return NULL;
    return owner->spawn_time == cast->owner_spawn_time ? owner : NULL;
}

/* Resolve the original unit incarnation carried by a homing spell missile.
 * Callers still decide whether caster death, relation changes, or other impact
 * conditions invalidate their ability-specific effect. */
edict_t *S_SpellProjectileTarget(edict_t *missile) {
    edict_t *target;
    channel_t const *cast = G_GetChannel(missile);
    if (!cast || !(target = missile->goalentity) || !target->inuse) return NULL;
    return target->spawn_time == cast->target_spawn_time ? target : NULL;
}

/* Shared eligibility for chained/bouncing unit spells. Selection order,
 * timing, visited-state storage, and damage/heal progression remain with the
 * owning ability. */
bool S_SpellBounceTargetAllowed(edict_t *caster, uint32_t code, edict_t const *from, edict_t *target,
                                float radius, bool friendly) {
    if (!caster || !from || !S_SpellAreaReaches(target)) return false; /* 1.29.2 jumps past a hidden unit (#3114) */
    if (friendly ? !S_SharesSpells(caster, target) : !S_SpellIsEnemy(caster, target)) return false;
    if (!S_SpellAllowsTarget(code, caster, target)) return false;
    return radius <= 0.0f || Vector2_distance(&target->s.origin2, &from->s.origin2) <= radius;
}

/* Synchronous bounce families keep a small local visited array. Asynchronous
 * save-safe chains may use persistent marker edicts instead. */
bool S_SpellTargetVisited(edict_t *const *visited, uint32_t count, edict_t const *target) {
    if (!visited || !target) return false;
    FOR_LOOP(i, count) if (visited[i] == target) return true;
    return false;
}

/* Common authored metadata used by status-family procedures.  Keep fallback
 * policy in the owning ability; this only validates the primary BuffID field. */
cstring_t S_SpellBuffId(uint32_t code, uint32_t level) {
    cstring_t buff = G_AbilityLevel(code, level)->buffID;
    return buff && strlen(buff) >= 4 ? buff : NULL;
}

/* Warcraft stores separate normal/hero durations.  Some status families use
 * hero classification while crowd-control families use the broader resistant
 * predicate; keep those two policies explicit instead of passing a mode flag. */
float S_SpellHeroDuration(uint32_t code, uint32_t level, edict_t const *target) {
    return S_SpellDuration(code, level, target && G_UnitIsHero(target));
}

float S_SpellResistantDuration(uint32_t code, uint32_t level, edict_t const *target) {
    return S_SpellDuration(code, level, target && S_UnitIsResistant(target));
}

/* AbilityData BuffID fields can contain an ordered comma-separated list. Return
 * the requested token without allocating: Warcraft rawcodes are four bytes, so
 * callers may pass the returned pointer directly to FS_SLKKey/status helpers. */
cstring_t S_SpellBuffToken(cstring_t list, uint32_t index) {
    uint32_t current = 0;
    if (!list) return NULL;
    for (;;) {
        if (strlen(list) < 4) return NULL;
        if (current == index) return list;
        list = strchr(list, ',');
        if (!list) return NULL;
        list++;
        current++;
    }
}

/* Translate supported authored buff data into owned numeric contributions.
 * Existing ability procedures still own application and removal; the shared
 * resolver owns aggregation.  Use per-buff families to avoid accidentally
 * merging unrelated Warcraft stacking rules. */
/* Update exactly the contributor owned by authored AbilityData, never a
 * caller's custom contribution. Stable descriptor indices are not assumed. */
static bool status_authored_modifier(heroabilitystatus_t *slot,
                                     wc3_status_modifier_type_t type, float value) {
    wc3_status_modifier_t modifier = {
        .type = type, .family = slot->code,
        .policy = value < 0.0f ? WC3_STATUS_MOD_STRONGEST_NEGATIVE :
                                 WC3_STATUS_MOD_STRONGEST_POSITIVE,
        .value = value, .owner = WC3_STATUS_MOD_OWNER_AUTHORED
    };
    uint32_t index;
    /* An authored refresh must update its existing descriptor in place. */
    FOR_LOOP(i, MIN(slot->modifier_count, WC3_STATUS_MAX_MODIFIERS)) {
        wc3_status_modifier_t const *current = slot->modifiers + i;
        if (current->owner == WC3_STATUS_MOD_OWNER_AUTHORED && current->type == (uint32_t)type)
            return unit_status_setmodifier(slot, i, &modifier);
    }
    index = slot->modifier_count;
    /* Never evict an external descriptor to make room for an authored one. */
    return index < WC3_STATUS_MAX_MODIFIERS && unit_status_setmodifier(slot, index, &modifier);
}


#ifdef BZ_TESTS
TEST(wc3_spell, authored_modifier_refresh_keeps_external_contributors) {
    heroabilitystatus_t slot = { .level = 1, .code = MAKEFOURCC('B','i','n','f') };
    wc3_status_modifier_t custom = {
        .type = WC3_STATUS_MOD_ARMOR_FLAT, .policy = WC3_STATUS_MOD_ADD, .value = 7.0f
    };
    T_ASSERT(status_authored_modifier(&slot, WC3_STATUS_MOD_ARMOR_FLAT, 2.0f));
    T_ASSERT(unit_status_setmodifier(&slot, 1, &custom));
    T_ASSERT(status_authored_modifier(&slot, WC3_STATUS_MOD_ARMOR_FLAT, 5.0f));
    T_EQ(slot.modifier_count, 2);
    T_EQ(slot.modifiers[0].owner, WC3_STATUS_MOD_OWNER_AUTHORED);
    T_FEQ(slot.modifiers[0].value, 5.0f, 0.001f);
    T_EQ(slot.modifiers[1].owner, 0);
    T_FEQ(slot.modifiers[1].value, 7.0f, 0.001f);
}

TEST(wc3_spell, authored_modifier_full_slot_does_not_evict_custom_contributors) {
    heroabilitystatus_t slot = { .level = 1, .code = MAKEFOURCC('B','i','n','f') };
    FOR_LOOP(i, WC3_STATUS_MAX_MODIFIERS) {
        wc3_status_modifier_t custom = {
            .type = WC3_STATUS_MOD_ARMOR_FLAT, .policy = WC3_STATUS_MOD_ADD,
            .value = (float)i + 1.0f
        };
        T_ASSERT(unit_status_setmodifier(&slot, i, &custom));
    }
    T_ASSERT(!status_authored_modifier(&slot, WC3_STATUS_MOD_ARMOR_FLAT, 8.0f));
    T_EQ(slot.modifier_count, WC3_STATUS_MAX_MODIFIERS);
    FOR_LOOP(i, WC3_STATUS_MAX_MODIFIERS) {
        T_EQ(slot.modifiers[i].owner, 0);
        T_FEQ(slot.modifiers[i].value, (float)i + 1.0f, 0.001f);
    }
}
#endif

static void status_apply_authored_modifiers(heroabilitystatus_t *slot, uint32_t ability) {
    uint32_t rank;
    if (!slot || !slot->level) return;
    rank = slot->rank ? slot->rank : slot->level;
    /* Only stock families whose modifiers are owned by this resolver may be rebuilt. */
    switch (slot->code) {
    case MAKEFOURCC('B','c','r','i'): case MAKEFOURCC('B','b','l','o'):
    case MAKEFOURCC('B','b','s','k'):
    case MAKEFOURCC('B','s','l','o'): case MAKEFOURCC('B','c','s','d'):
    case MAKEFOURCC('B','f','r','o'): case MAKEFOURCC('B','f','z','y'):
    case MAKEFOURCC('B','U','h','f'):
    case MAKEFOURCC('B','u','h','f'): case MAKEFOURCC('B','s','p','o'):
    case MAKEFOURCC('B','i','n','f'): case MAKEFOURCC('B','f','a','e'):
    case MAKEFOURCC('B','U','f','a'):
    case MAKEFOURCC('B','H','t','c'): case MAKEFOURCC('B','C','t','c'):
    case MAKEFOURCC('B','N','d','h'): case MAKEFOURCC('B','N','h','t'):
        break;
    default: return;
    }
    /* Unknown/custom statuses own their descriptors: never erase them. */
    switch (slot->code) {
    case MAKEFOURCC('B','c','r','i'):
        if (!ability) ability = MAKEFOURCC('A','c','r','i');
        status_authored_modifier(slot, WC3_STATUS_MOD_MOVE_SPEED_PERCENT, -S_SpellData(ability, rank, 1));
        status_authored_modifier(slot, WC3_STATUS_MOD_ATTACK_SPEED_PERCENT, -S_SpellData(ability, rank, 2));
        status_authored_modifier(slot, WC3_STATUS_MOD_ATTACK_DAMAGE_PERCENT, -S_SpellData(ability, rank, 3));
        break;
    case MAKEFOURCC('B','b','l','o'):
        if (!ability) ability = MAKEFOURCC('A','b','l','o');
        status_authored_modifier(slot, WC3_STATUS_MOD_ATTACK_SPEED_PERCENT, S_SpellData(ability, rank, 1));
        status_authored_modifier(slot, WC3_STATUS_MOD_MOVE_SPEED_PERCENT, S_SpellData(ability, rank, 2));
        break;
    case MAKEFOURCC('B','b','s','k'):
        if (!ability) ability = MAKEFOURCC('A','b','s','k');
        /* Retail Absk DataA is Movement Speed Increase (+20%), DataB attack rate, DataC damage taken. */
        status_authored_modifier(slot, WC3_STATUS_MOD_MOVE_SPEED_PERCENT, S_SpellData(ability, rank, 1));
        status_authored_modifier(slot, WC3_STATUS_MOD_ATTACK_SPEED_PERCENT, S_SpellData(ability, rank, 2));
        status_authored_modifier(slot, WC3_STATUS_MOD_DAMAGE_TAKEN_PERCENT, S_SpellData(ability, rank, 3));
        break;
    case MAKEFOURCC('B','s','l','o'):
        /* A shared stock BuffID does not replace the casting alias's data. */
        if (!ability) ability = MAKEFOURCC('A','s','l','o');
        status_authored_modifier(slot, WC3_STATUS_MOD_ATTACK_SPEED_PERCENT, -S_SpellData(ability, rank, 2));
        break;
    case MAKEFOURCC('B','f','z','y'):
        /* Afzy DataB is movement speed (0.25; the tooltip's "movement speed by <Afzy,DataB1,%>%"); it was taken off
         * the armor as a flat reduction. */
        if (!ability) ability = MAKEFOURCC('A','f','z','y');
        status_authored_modifier(slot, WC3_STATUS_MOD_ATTACK_SPEED_PERCENT, S_SpellData(ability, rank, 1));
        status_authored_modifier(slot, WC3_STATUS_MOD_MOVE_SPEED_PERCENT, S_SpellData(ability, rank, 2));
        break;
    case MAKEFOURCC('B','U','h','f'):
    case MAKEFOURCC('B','u','h','f'):
        if (!ability) ability = MAKEFOURCC('A','u','h','f');
        status_authored_modifier(slot, WC3_STATUS_MOD_ATTACK_SPEED_PERCENT, S_SpellData(ability, rank, 1));
        break;
    case MAKEFOURCC('B','s','p','o'):
        if (!ability) ability = MAKEFOURCC('A','s','p','o');
        status_authored_modifier(slot, WC3_STATUS_MOD_MOVE_SPEED_PERCENT, -S_SpellData(ability, rank, 2));
        status_authored_modifier(slot, WC3_STATUS_MOD_ATTACK_SPEED_PERCENT, -S_SpellData(ability, rank, 3));
        break;
    case MAKEFOURCC('B','c','s','d'):
        /* Sea Witch Frost Arrows carry rank through their shared stacking
         * debuff; retain the concrete ability alias for authored DataB/C. */
        if (!ability) ability = MAKEFOURCC('A','H','c','a');
        status_authored_modifier(slot, WC3_STATUS_MOD_MOVE_SPEED_PERCENT, -S_SpellData(ability, rank, 2));
        status_authored_modifier(slot, WC3_STATUS_MOD_ATTACK_SPEED_PERCENT, -S_SpellData(ability, rank, 3));
        break;
    case MAKEFOURCC('B','f','r','o'):
        /* Retail MiscGame.txt FrostMoveSpeedDecrease (0.5) and FrostAttackSpeedDecrease (0.25). */
        status_authored_modifier(slot, WC3_STATUS_MOD_MOVE_SPEED_PERCENT, -spell_misc_float("FrostMoveSpeedDecrease", 0.5f));
        status_authored_modifier(slot, WC3_STATUS_MOD_ATTACK_SPEED_PERCENT, -spell_misc_float("FrostAttackSpeedDecrease", 0.25f));
        break;
    case MAKEFOURCC('B','U','f','a'):
        /* Frost Armor stores its armor bonus in DataB; DataA is not armor. */
        if (!ability) ability = MAKEFOURCC('A','U','f','a');
        status_authored_modifier(slot, WC3_STATUS_MOD_ARMOR_FLAT,
                                 S_SpellData(ability, rank, 2));
        break;
    case MAKEFOURCC('B','i','n','f'):
        if (!ability) ability = MAKEFOURCC('A','i','n','f');
        status_authored_modifier(slot, WC3_STATUS_MOD_ARMOR_FLAT, S_SpellData(ability, rank, 2));
        status_authored_modifier(slot, WC3_STATUS_MOD_ATTACK_DAMAGE_PERCENT, S_SpellData(ability, rank, 1));
        break;
    case MAKEFOURCC('B','f','a','e'):
        if (!ability) ability = MAKEFOURCC('A','f','a','e');
        status_authored_modifier(slot, WC3_STATUS_MOD_ARMOR_FLAT, -S_SpellData(ability, rank, 1));
        break;
    case MAKEFOURCC('B','H','t','c'):
    case MAKEFOURCC('B','C','t','c'):
        /* Creep Slam (ACtc/ACt2 -> BCtc) uses the same DataC/DataD slow fields as Thunder Clap. */
        if (!ability) ability = slot->code == MAKEFOURCC('B','C','t','c')
            ? MAKEFOURCC('A','C','t','c') : MAKEFOURCC('A','H','t','c');
        status_authored_modifier(slot, WC3_STATUS_MOD_MOVE_SPEED_PERCENT, -S_SpellData(ability, rank, 3));
        status_authored_modifier(slot, WC3_STATUS_MOD_ATTACK_SPEED_PERCENT, -S_SpellData(ability, rank, 4));
        break;
    case MAKEFOURCC('B','N','d','h'):
        if (!ability) ability = MAKEFOURCC('A','N','d','h');
        status_authored_modifier(slot, WC3_STATUS_MOD_MOVE_SPEED_PERCENT,
                                -S_SpellData(ability, rank, 3)); /* DataC */
        break;
    case MAKEFOURCC('B','N','h','t'):
        if (!ability) ability = MAKEFOURCC('A','N','h','t');
        status_authored_modifier(slot, WC3_STATUS_MOD_ATTACK_DAMAGE_PERCENT, -S_SpellData(ability, rank, 1));
        break;
    default: return;
    }
}

/* Lowest common timed-status lifecycle: apply/replace the authored status and
 * return its authoritative slot.  Presentation and payload remain caller-owned. */
heroabilitystatus_t *S_SpellApplyTimedStatus(edict_t *target, cstring_t buff, uint32_t level, float duration) {
    if (!target || !buff || strlen(buff) < 4) return NULL;
    status_application_t app = { .buff = buff, .level = level, .duration = S_RatedDebuffTime(target, buff, duration) };
    heroabilitystatus_t *status = unit_applystatus(target, &app);
    if (status) status_apply_authored_modifiers(status, status->source_ability);
    if (status) S_AttackRateChanged(target);
    return status;
}

/* Freezing Breath uses a timed status as the saveable owner of a building's
 * disabled interval. Its gameplay lock is consumed by building production
 * and attack paths rather than by a generic stun state. */
bool S_UnitIsFreezingBreathFrozen(edict_t const *unit) {
    heroabilitystatus_t const *status = unit_findstatus((edict_t *)unit, MAKEFOURCC('B','f','r','z'));
    return status && (!status->timestamp || (int32_t)(status->timestamp - G_Time()) > 0);
}

/* BTLF is lifecycle ownership rather than an ordinary dispellable buff.
 * Callers still decide whether a zero duration means permanent lifecycle state
 * or whether no timed-life marker should be created at all. */
heroabilitystatus_t *S_SpellApplyTimedLife(edict_t *unit, uint32_t level, float duration) {
    return S_SpellApplyTimedStatus(unit, "BTLF", level, duration);
}

bool S_StatusIsTimedLife(heroabilitystatus_t const *status) {
    return status->code == MAKEFOURCC('B', 'T', 'L', 'F') || (status->buff_flags & WC3_STATUS_BUFF_TIMED_LIFE);
}

bool S_SpellRemoveTimedLife(edict_t *unit) {
    bool removed = false;
    if (!unit || !unit->unit_state || M_IsDead(unit)) return false;
    FOR_LOOP(i, MAX_UNIT_STATUSES) {
        heroabilitystatus_t *status = unit->unit_state->statuses + i;
        if (!status->level || !status->duration_ms || !S_StatusIsTimedLife(status)) continue;
        unit_removestatus(unit, status, STATUS_REMOVE_EXPIRE);
        removed = true;
    }
    return removed;
}

/* Apply a timed status with its originating ability identity so authored
 * modifiers use the correct row even when several abilities share a buff. */
heroabilitystatus_t *S_SpellApplyTimedStatusFromAbility(edict_t *target, uint32_t code, uint32_t level,
                                                        cstring_t buff, float duration) {
    status_application_t app = { .buff = buff, .level = level, .duration = duration,
                                 .source_ability = code, .rank = level };
    heroabilitystatus_t *status;
    if (!target || !buff || strlen(buff) < 4) return NULL;
    app.duration = S_RatedDebuffTime(target, buff, duration);
    status = unit_applystatus(target, &app);
    if (!status) return NULL;
    status_apply_authored_modifiers(status, code);
    S_AttackRateChanged(target);
    return status;
}

/* Ordinary target buffs add the standard authored TargetArt on top of the
 * shared timed-status lifecycle. */
heroabilitystatus_t *S_SpellApplyTimedTargetStatus(edict_t *target, uint32_t code, uint32_t level, cstring_t buff, float duration) {
    heroabilitystatus_t *status = S_SpellApplyTimedStatusFromAbility(target, code, level, buff, duration);
    uint32_t buff_code;
    edict_t *effect;
    if (!status) return NULL;
    effect = G_SpawnAbilityEffectTarget(code, WC3_EFFECT_TARGET, 0, target, NULL, true);
    /* Some spells author the persistent target model on the applied buff
     * instead of the ability (Sleep's AUsl/BUsl is one example). In that case
     * let the status own the effect so refresh, dispel, and expiry clean it up. */
    if (!effect && buff && strlen(buff) >= 4) {
        memcpy(&buff_code, buff, sizeof(buff_code));
        if (G_AbilityEffectArt(buff_code, WC3_EFFECT_TARGET, 0))
            unit_status_enabletargetart(target, status, NULL);
    }
    return status;
}

/* Warcraft's standard stun lifecycle is always Bstu at status level one.
 * Callers own hit validation and the exact authored/resistant duration. */
heroabilitystatus_t *S_SpellApplyStun(edict_t *target, float duration) {
    heroabilitystatus_t *status = S_SpellApplyTimedStatus(target, "Bstu", 1, duration);
    if (status) unit_status_enabletargetart(target, status, "overhead");
    return status;
}

/* Fixed-damage point/radius family used by simple area nukes. More selective
 * ground/cone/target-mask/status variants keep their own enumeration policy. */
void S_SpellDamageEnemiesInRadius(edict_t *caster, vec2_t const *center, float radius, uint32_t damage) {
    if (!caster || !center) return;
    FILTER_EDICTS(target, S_SpellAreaReaches(target) && S_SpellIsEnemy(caster, target) &&
                  Vector2_distance(&target->s.origin2, center) <= radius)
        S_SpellDamage(target, caster, damage);
}

/* Simple persistent on/off status family. Specialized toggles such as Defend
 * keep their own wrapper so animation and expiry policy remain ability-owned. */
void S_ToggleUnitAbilityStatus(edict_t *unit, uint32_t code, uint32_t level) {
    if (!unit || !code) return;
    FOR_LOOP(i, unit->unit_state ? MAX_UNIT_STATUSES : 0) {
        heroabilitystatus_t *status = unit->unit_state->statuses + i;
        if (status->level && status->code == code) {
            unit_removestatus(unit, status, STATUS_REMOVE_SCRIPT);
            return;
        }
    }
    unit_addstatus(unit, GetClassName(code), level);
}

/* An accepted order out of its spell's reach walks there first: its issued event comes as the walk starts. A creep's
 * own order holds off the others from then on, not from the cast (#2267); one that cannot walk holds off nobody. */
static bool spell_issue_approach(spellCast_t const *c) {
    if (!S_UnitCanTranslate(c->caster) || !spell_ai_order_ready(c->caster, c->code) ||
        !spell_begin_target_approach(c->caster, c->code, c->target, c->point, NULL, 0)) return false;
    if (c->order || c->order_id) spell_publish_issued(c);
    return true;
}

/* Fix (#2915): Kaboom!'s order at a unit or a tree of its list, as its click: it is a point spell whose cast keeps the
 * target it walks to, and the order was refused for not being a unit spell. */
static bool spell_issue_self_destruct(spellOrder_t const *o, abilityitem_t const *item) {
    edict_t *const caster = o->caster, *const target = o->unit;
    uint32_t const level = S_SpellLevel(caster, item->code);
    vec2_t const at = target->s.origin2;
    spellPointValidateParams_t const val = { .caster = caster, .code = item->code, .level = level, .point = &at };
    if (!S_SelfDestructLists(item->code, caster, target) || !spell_validate_point(&val) ||
        (!G_IsDestructable(target) && !S_SpellCasterSees(caster, target))) return false;
    float const reach = spell_unit_reach(item->ability, caster, target, spell_cast_range(caster, item->code));
    spellCast_t cast = { .caster = caster, .code = item->code, .order = o->order, .order_id = o->id };
    if (Vector2_distance(&caster->s.origin2, &at) > reach) {
        cast.target = target;
        return spell_issue_approach(&cast);
    }
    cast.point = &at, cast.aim = target;
    return spell_cast_begin(&cast);
}

/* A unit-target order: validate, walk into range or cast. */
static bool spell_issue_unit_target(spellOrder_t const *o) {
    edict_t *const caster = o->caster, *const unit = o->unit;
    uint32_t const code = o->code;
    spellCast_t const cast = { .caster = caster, .code = code, .target = unit, .order = o->order, .order_id = o->id, .unnamed = o->unnamed };
    uint32_t level;
    float range;
    ability_t const *spell;
    spellTarget_t target = { .type = SPELL_TARGET_UNIT, .entity = unit };

    if (!caster || !unit || !code || !G_UnitAbilityLevel(caster, code) || S_UnitPolymorphed(caster)) return false;
    spell = S_SpellAbilityForCode(code);
    abilityitem_t item = { .code = code, .ability = spell };
    if (!spell || !S_AbilityHasCommand(spell) || (spell->flags & AB_TOGGLE)) return false;
    if (spell->proc == CAbilitySelfDestruct) return spell_issue_self_destruct(o, &item);
    level = S_SpellLevel(caster, code);
    if (spell_is_tree_interaction(spell)) {
        spellPointValidateParams_t val = MAKE(spellPointValidateParams_t,
            .caster = caster, .code = code, .level = level, .point = &unit->s.origin2, .range = 0.0f);
        float const cast_range = spell_tree_target_range(code, level, caster);
        bool const valid = spell->proc == CAbilityEatTree ?
            spell_validate(NULL, caster, code, level, unit, 0.0f, NULL) : spell_validate_point(&val);
        if (!valid || !spell_message(caster, A_VALIDATE, &item, &target)) return false;
        if (Vector2_distance(&caster->s.origin2, &unit->s.origin2) > cast_range) return spell_issue_approach(&cast);
        return spell_cast_begin(&cast);
    }
    spellTargetType_t const type = S_SpellTargetTypeForCode(spell, code);
    if (!o->aimed && type != SPELL_TARGET_UNIT && type != SPELL_TARGET_UNIT_OR_POINT) return false;
    /* Mass Teleport on its caster is a point order there (mass-teleport-aims.j), Shockwave a target order. */
    if (unit == caster && spell->proc == CAbilityMassTeleport) return false;
    range = S_SpellRange(code, level);
    if (!spell_validate(NULL, caster, code, level, unit, 0.0f, NULL) ||
        !S_SpellAllowsTarget(code, caster, unit)) return false;
    /* Fix (#1446): an order at a unit its player cannot see was taken and walked to it. 1.29.2 refuses it, as it
     * refuses an arrow there (tools/parity/probes/spell-fogged-target.j). */
    if (!S_SpellCasterSees(caster, unit)) return false;
    if (!spell_message(caster, A_VALIDATE, &item, &target)) return false;
    return spell_in_reach(&cast, range, false) ? spell_cast_begin(&cast) : spell_issue_approach(&cast);
}

/* Does the caster's player see the unit, as a spell aimed at it or one picking its targets asks (#1446, #2213)?
 * Fix (#1743): the four neutral owners have no fog grid (G_FowTerrainViewers), so every enemy was in their fog and
 * a Neutral Hostile creep refused each script cast at one. 1.29.2 takes it, 3000 away too, past any creep's sight
 * (neutral-fogged-target.j), as IsUnitVisible shows them every unit (#1117). */
bool S_SpellCasterSees(edict_t const *caster, edict_t const *unit) {
    bool const neutral = caster->s.player >= PLAYER_NEUTRAL_AGGRESSIVE && caster->s.player <= PLAYER_NEUTRAL_PASSIVE;
    return !S_UnitIsHiddenFromPlayer(unit, caster->s.player) && (neutral || G_FowPlayerCanHoverEntity(caster->s.player, unit));
}

bool S_IssueUnitTargetSpell(edict_t *caster, uint32_t code, edict_t *unit) {
    return spell_issue_unit_target(&MAKE(spellOrder_t, .caster = caster, .code = code, .unit = unit));
}

/* The target order of a spell whose button takes no target, called by its procedure once it knows the order is that
 * one (Ancestral Spirit's "ancestralspirittarget" at a corpse, #1765), so the spell's own order stays refused at a
 * unit (S_IssueUnitTargetSpell). Validation, the walk into range and the cast are a unit-target spell's. */
bool S_IssueAimedSpell(edict_t *caster, uint32_t code, edict_t *unit) {
    return spell_issue_unit_target(&MAKE(spellOrder_t, .caster = caster, .code = code, .unit = unit, .aimed = true));
}

/* Fix (#3099): a script's Force of Nature at a place without a tree was refused. 1.29.2 takes the order and raises
 * CHANNEL, FINISH and ENDCAST under it, no CAST and no EFFECT, inside the call (point-order-unit.j round 22). It pays
 * nothing here, which was not logged there. TODO: out of range it still answers false; not measured. */
static bool spell_issue_empty(spellCast_t const *c, float range) {
    edict_t *const caster = c->caster;
    spellTarget_t const aim = spell_cast_aim(c);
    if (S_SpellAbilityForCode(c->code)->proc != CAbilityForceOfNature || (!c->order && !c->order_id) ||
        (range > 0.0f && Vector2_distance(&caster->s.origin2, c->point) > range) || !G_CutChannelForOrder(caster))
        return false;
    spell_publish_issued(c);
    uint32_t const order = G_GetCurrentOrderId(caster), serial = caster->serial;
    S_SpellPublish(spell_event(caster, c->code, &aim), EVENT_PLAYER_UNIT_SPELL_CHANNEL);
    spell_publish_end(caster, c->code, NULL);
    G_RunEventsNow(); /* a trigger that gave the caster another order, killed or removed it, owns it from there */
    if (caster->inuse && caster->serial == serial && !M_IsDead(caster) && !G_IsDeferredFree(caster) &&
        G_GetCurrentOrderId(caster) == order) unit_stand(caster);
    return true;
}

/* A point-target order: validate, walk into range or cast. */
static bool spell_issue_point_target(spellOrder_t const *o) {
    edict_t *const caster = o->caster;
    vec2_t const *const point = o->point;
    uint32_t const code = o->code;
    spellCast_t const cast = { .caster = caster, .code = code, .point = point, .order = o->order, .order_id = o->id };
    uint32_t level;
    float range;
    ability_t const *spell;
    abilityitem_t item;
    spellTarget_t target;
    spellPointValidateParams_t val;

    if (!caster || !point || !code || !G_UnitAbilityLevel(caster, code) || S_UnitPolymorphed(caster))
        return false;
    spell = S_SpellAbilityForCode(code);
    item = MAKE(abilityitem_t, .code = code, .ability = spell);
    if (!spell || (S_SpellTargetTypeForCode(spell, code) != SPELL_TARGET_POINT &&
                   S_SpellTargetTypeForCode(spell, code) != SPELL_TARGET_UNIT_OR_POINT) ||
        !S_AbilityHasCommand(spell) || (spell->flags & AB_TOGGLE)) return false;
    level = S_SpellLevel(caster, code);
    range = spell_unit_reach(spell, caster, NULL, S_SpellRange(code, level));
    val = MAKE(spellPointValidateParams_t, .caster = caster, .code = code,
               .level = level, .point = point, .range = 0.0f);
    if (!spell_validate_point(&val)) return false;
    target = MAKE(spellTarget_t, .type = SPELL_TARGET_POINT, .point = *point);
    if (!spell_message(caster, A_VALIDATE, &item, &target)) return spell_issue_empty(&cast, range);

    if (range > 0.0f && Vector2_distance(&caster->s.origin2, point) > range) return spell_issue_approach(&cast);
    return spell_cast_begin(&cast);
}

bool S_IssuePointTargetSpell(edict_t *caster, uint32_t code, vec2_t const *point) {
    return spell_issue_point_target(&MAKE(spellOrder_t, .caster = caster, .code = code, .point = point));
}

/* The order natives' cast. Fix (#3065): the order is issued as the cast begins or the caster starts to walk to it. The
 * natives published it once this returned, so GetIssuedOrderId and an order trigger came after CHANNEL and CAST, and
 * a cast with nothing to wait for left its order current for good. */
bool S_IssueSpellOrder(spellOrder_t const *o) { return o->point ? spell_issue_point_target(o) : spell_issue_unit_target(o); }

/* Dispatch an unnamed numeric order ID (e.g. AIda=852269, AIdi=852271) issued via
 * IssueImmediateOrderById / IssuePointOrderById / IssueTargetOrderById (#2836). */
static bool spell_issue_by_id(edict_t *self, uint32_t id, uint32_t code, vec2_t const *point, edict_t *target) {
    ability_t const *spell;
    spellTarget_t none = { .type = SPELL_TARGET_NONE };
    if (!code || !self || M_IsDead(self) || S_UnitPolymorphed(self)) return false;
    spell = S_SpellAbilityForCode(code);
    if (!spell || !S_AbilityHasCommand(spell) || (spell->flags & AB_NO_SCRIPT_ORDER)) return false;
    if (point || target) {
        if (!S_IssueSpellOrder(&MAKE(spellOrder_t, .caster = self, .code = code, .unit = target, .point = point, .id = id)))
            return false;
        G_ClearUnitOrderQueue(self);
        G_CreepGuardExplicitOrder(self);
        return true;
    }
    if (S_SpellTargetTypeForCode(spell, code) != SPELL_TARGET_NONE) return false;
    uint32_t const level = S_SpellLevel(self, code);
    abilityitem_t item = { .code = code, .ability = spell };
    if (!spell_validate(NULL, self, code, level, NULL, 0.0f, NULL)) return false;
    if (!spell_message(self, A_VALIDATE, &item, &none)) return false;
    G_ClearUnitOrderQueue(self);
    G_CreepGuardExplicitOrder(self);
    return spell_cast_begin(&MAKE(spellCast_t, .caster = self, .code = code, .order_id = id));
}

/* #3128: the unit's next spell of that id takes what the first refuses, as with a named order (S_IssueOrderSpells). */
bool S_IssueUnitSpellOrderById(edict_t *self, uint32_t id, vec2_t const *point, edict_t *target) {
    uint32_t const mark = level.events.write;
    orderSpells_t all;
    S_UnitSpellsForOrderId(self, id, &all);
    FOR_LOOP(i, all.count) {
        if (spell_issue_by_id(self, id, all.codes[i], point, target)) return true;
        if (level.events.write != mark) return false;
    }
    return false;
}

/* Channel's Targeting Image controls the circle independently of the legal clicks. Previously all
 * point casts showed it and unit casts never did, even with identical Options and Area (#647). */
static void spell_cursor_area(edict_t *clent, edict_t *caster, abilityitem_t const *item) {
    uint32_t const code = item->code, level = S_SpellLevel(caster, code);
    uint32_t const display = item->ability->target_type == SPELL_TARGET_POINT ? S_TinkerVariant(caster, code) : code;
    float area = S_SpellNumber(display, ABILITY_NUMBER_AREA, display == code ? level : 1);
    if (item->ability->proc == CAbilityChannel && !(spell_channel_options(code, level) & CHANNEL_TARGET_IMAGE))
        area = 0;
    /* Mass Teleport / Town Portal Area1 is the caster's departure pickup radius, not a cursor target circle. */
    if (item->ability->proc == CAbilityMassTeleport) area = 0;
    S_SpellCursorSplat(clent, area);
}

/* Resolve the point cursor before opening target mode so a missing Tiny Structure has no dead Cancel button. A mode still
 * open ends before that, as the Cancel button would take the new building away with whatever that one left. */
static void spell_arm_point_command(edict_t *clent, edict_t *caster, abilityitem_t *item) {
    ability_t const *spell = item->ability;
    uint32_t const code = item->code;
    S_AbilityTargetModeExit(clent);
    if (spell_is_tiny_structure(spell) && !spell_tiny_cursor_show(clent, caster, code)) {
        fprintf(stderr, "spell_cmd: Tiny Structure '%.4s' has no buildable UnitID\n", (cstring_t)&code);
        return;
    }
    UI_AddCancelButton(clent);
    clent->client->menu.ability_code = code;
    abilityCall_t target_mode = MAKE(abilityCall_t, .item = item);
    spell->proc(caster, A_SPELL_TARGET_MODE, &target_mode);
    if (target_mode.spell_entity_target_mode) {
        /* Fix (#2915): Kaboom! refused a click on the ground. 1.29.2's Sapper walks there and goes off. The other
         * entity cursors are for trees alone. */
        clent->client->menu.on_location_selected = spell->proc == CAbilitySelfDestruct ? spell_point_target_selected : NULL;
        clent->client->menu.on_entity_selected = spell_ability_entity_target_selected;
    } else {
        if (!spell_is_tiny_structure(spell)) spell_cursor_area(clent, caster, item);
        clent->client->menu.on_location_selected = spell_point_target_selected;
    }
}

/* ---- Hero Ability Auto Aim (cl_auto_aim) ---- */

#define AUTO_AIM_MIN_RANGE 700.0f  // world units; short-range abilities still search nearby units
#define AUTO_AIM_MAX_RANGE 1200.0f // world units; cap long/global abilities to nearby units
#define AUTO_AIM_HEAL_SHARE 0.5f // of the heal, or of the friend's own life: what must be missing before a foe is spared

typedef enum {
    AUTO_AIM_NONE,
    AUTO_AIM_ATTACK,
    AUTO_AIM_HEAL,
    AUTO_AIM_SHIELD,
    AUTO_AIM_HEAL_OR_ATTACK, /* Holy Light, Death Coil: a friend in need, else an enemy, else any hurt friend */
} autoAimKind_t;

static autoAimKind_t spell_auto_aim_kind(ability_t const *spell, uint32_t code, uint32_t level, spellTargetType_t aim) {
    static abilityProc_t const heal_or_attack[] = {
        CAbilityHolyBolt, CAbilityDeathCoil,
    };
    static abilityProc_t const heals[] = {
        CAbilityHealingWave, CAbilityHealingWaveCampaign, CAbilityHealingSpray, CAbilityHealingWard,
        CAbilityRejuvination, CAbilityHeal,
    };
    static abilityProc_t const shields[] = {
        CAbilityFrostArmor, CAbilityFrostArmorCampaign, CAbilityAntiMagicShell, CAbilityLightningShield,
        CAbilityInnerFire, CAbilitySpiritLink,
    };
    static abilityProc_t const attacks[] = {
        CAbilityThunderBolt, CAbilityFireBolt, CAbilityStormBoltCampaign, CAbilityChainLightning,
        CAbilityForkedLightning, CAbilityFrostNova, CAbilityEntanglingRoots, CAbilityShadowStrike,
        CAbilityManaBurn, CAbilitySleep, CAbilitySleepAlways, CAbilityCreepSleep, CAbilityHex,
        CAbilityHexCampaign, CAbilityFingerOfDeath, CAbilityDrain, CAbilityDrainNeutral, CAbilityBanish,
        CAbilityDoom, CAbilitySoulBurn, CAbilityAcidBomb, CAbilityCripple, CAbilityCurse, CAbilityCyclone,
        CAbilityCycloneCampaign, CAbilityPolymorph, CAbilityPurge, CAbilityCharm, CAbilityTransmute,
        CAbilitySlow, CAbilityFaerieFire, CAbilityParasiteCampaign,
        CAbilityFlamingArrows, CAbilityColdArrows, CAbilityBlackArrow, CAbilityIncinerate,
        CAbilityBlizzard, CAbilityFlameStrike, CAbilityFlameStrikeNeutral, CAbilityShockwave,
        CAbilityShockwaveCampaign, CAbilityShockwaveCairne, CAbilityCarrionSwarm, CAbilityBreathOfFire,
        CAbilityBreathOfFireCampaign, CAbilityBreathOfFrost, CAbilityImpale, CAbilityRainOfFire,
        CAbilityRainOfChaos, CAbilityDeathAndDecay, CAbilityEarthquake, CAbilityMonsoon, CAbilityVolcano,
        CAbilityClusterRockets, CAbilitySilence, CAbilityCloudOfFog, CAbilityInferno,
        CAbilityDreadLordInferno, CAbilityStampede, CAbilityTornado, CAbilityPocketFactory,
        CAbilitySerpentWard, CAbilityDrunkenHaze, CAbilityDrunkenHazeCampaign,
    };
    abilityProc_t const proc = spell ? spell->proc : NULL;
    if (!proc) return AUTO_AIM_NONE;
    FOR_LOOP(i, sizeof(heal_or_attack) / sizeof(*heal_or_attack))
        if (proc == heal_or_attack[i]) return AUTO_AIM_HEAL_OR_ATTACK;
    FOR_LOOP(i, sizeof(heals) / sizeof(*heals))
        if (proc == heals[i]) return AUTO_AIM_HEAL;
    FOR_LOOP(i, sizeof(shields) / sizeof(*shields))
        if (proc == shields[i]) return AUTO_AIM_SHIELD;
    FOR_LOOP(i, sizeof(attacks) / sizeof(*attacks))
        if (proc == attacks[i]) return AUTO_AIM_ATTACK;
    if (aim == SPELL_TARGET_UNIT) {
        cstring_t const targs = G_AbilityLevel(code, level)->targs;
        uint32_t const mask = targs ? S_SpellTargetMask(targs) : 0;
        if ((mask & BZ_TARG_BIT(TARG_ENEMIES)) &&
            !(mask & (BZ_TARG_BIT(TARG_FRIEND) | BZ_TARG_BIT(TARG_SELF) | BZ_TARG_BIT(TARG_PLAYERUNITS) |
                      BZ_TARG_BIT(TARG_ALLIES))))
            return AUTO_AIM_ATTACK;
    }
    return AUTO_AIM_NONE;
}

/* Would the spell only put on `target` what it carries already? The player may still refresh it by hand. A spell that
 * hurts as it lands (Storm Bolt, Shadow Strike) is never wasted, and one aimed at the ground is not one unit's. */
static bool spell_auto_aim_wasted(abilityitem_t const *item, autoAimKind_t kind, spellTargetType_t aim, edict_t const *target) {
    static abilityProc_t const lasting[] = {
        CAbilityHex, CAbilityHexCampaign, CAbilitySleep, CAbilitySleepAlways, CAbilityCreepSleep, CAbilityBanish,
        CAbilityDoom, CAbilitySoulBurn, CAbilityAcidBomb, CAbilityCripple, CAbilityCurse, CAbilityPolymorph, CAbilitySlow,
        CAbilityFaerieFire, CAbilityParasiteCampaign, CAbilityEntanglingRoots,
    };
    bool lasts = kind != AUTO_AIM_ATTACK;
    if (aim == SPELL_TARGET_POINT) return false;
    FOR_LOOP(i, sizeof(lasting) / sizeof(*lasting)) lasts = lasts || item->ability->proc == lasting[i];
    return lasts && S_SpellTargetHasOwnBuff(target, item->code);
}

static bool spell_auto_aim_candidate_ok(edict_t *clent, edict_t *caster, abilityitem_t const *item,
                                        spellTargetType_t aim, edict_t *target) {
    if (!S_SpellIsAliveTarget(target) || G_IsDeferredFree(target)) return false;
    if (!G_SnapshotCanSeeEntity(clent->client->ps.number, target)) return false;
    if (aim == SPELL_TARGET_POINT) {
        if (item->ability->proc == CAbilityHealingWard || item->ability->proc == CAbilitySerpentWard ||
            item->ability->proc == CAbilityPocketFactory)
            return !G_UnitIsStructure(target);
        return S_SpellAllowsAreaTarget(item->code, caster, target);
    }
    if (!S_SpellAllowsTarget(item->code, caster, target)) return false;
    spellTarget_t st = { .type = SPELL_TARGET_UNIT, .entity = target };
    abilityCall_t call = { .item = item, .entity = NULL, .target = &st };
    return S_AbilityMessage(caster, A_VALIDATE, &call) != 0;
}

static bool spell_auto_aim_stronger(edict_t const *caster, edict_t const *cand, edict_t const *best) {
    if (!best) return true;
    bool const cand_struct = G_UnitIsStructure(cand), best_struct = G_UnitIsStructure(best);
    if (cand_struct != best_struct) return !cand_struct;
    bool const cand_hero = G_UnitIsHero(cand), best_hero = G_UnitIsHero(best);
    if (cand_hero != best_hero) return cand_hero;
    int32_t const cand_lvl = cand_hero && cand->unit_state ? (int32_t)cand->unit_state->hero.level : G_UnitLevel(cand);
    int32_t const best_lvl = best_hero && best->unit_state ? (int32_t)best->unit_state->hero.level : G_UnitLevel(best);
    if (cand_lvl != best_lvl) return cand_lvl > best_lvl;
    if (fabsf(cand->health.max_value - best->health.max_value) > 0.5f)
        return cand->health.max_value > best->health.max_value;
    if (fabsf(cand->health.value - best->health.value) > 0.5f)
        return cand->health.value > best->health.value;
    return Vector2_distance(&caster->s.origin2, &cand->s.origin2) <
           Vector2_distance(&caster->s.origin2, &best->s.origin2);
}

static bool spell_auto_aim_more_damaged(edict_t const *caster, edict_t const *cand, edict_t const *best) {
    if (!best) return true;
    float const cand_miss = MAX(0.0f, cand->health.max_value - cand->health.value);
    float const best_miss = MAX(0.0f, best->health.max_value - best->health.value);
    if (fabsf(cand_miss - best_miss) > 0.5f) return cand_miss > best_miss;
    float const cand_pct = cand->health.max_value > 0.0f ? cand->health.value / cand->health.max_value : 1.0f;
    float const best_pct = best->health.max_value > 0.0f ? best->health.value / best->health.max_value : 1.0f;
    if (fabsf(cand_pct - best_pct) > 0.001f) return cand_pct < best_pct;
    return Vector2_distance(&caster->s.origin2, &cand->s.origin2) <
           Vector2_distance(&caster->s.origin2, &best->s.origin2);
}

static edict_t *spell_auto_aim_pick_enemy(edict_t *clent, edict_t *caster, abilityitem_t const *item,
                                          autoAimKind_t kind, spellTargetType_t aim, float search) {
    edict_t *best = NULL;
    FILTER_EDICTS(target, target != caster && S_SpellIsEnemy(caster, target)) {
        if (S_UnitIsInvisibleToPlayer(target, caster->s.player)) continue;
        if (Vector2_distance(&caster->s.origin2, &target->s.origin2) > search) continue;
        if (spell_auto_aim_wasted(item, kind, aim, target)) continue;
        if (!spell_auto_aim_candidate_ok(clent, caster, item, aim, target)) continue;
        if (spell_auto_aim_stronger(caster, target, best)) best = target;
    }
    return best;
}

static edict_t *spell_auto_aim_pick_ally(edict_t *clent, edict_t *caster, abilityitem_t const *item,
                                         autoAimKind_t kind, spellTargetType_t aim, float search) {
    edict_t *damaged = NULL, *fallback = NULL;
    float fallback_dist = FLT_MAX;
    bool fallback_combat = false;
    FILTER_EDICTS(target, target == caster || S_SharesSpells(caster, target)) {
        if (G_UnitIsStructure(target)) continue;
        float const dist = Vector2_distance(&caster->s.origin2, &target->s.origin2);
        if (dist > search) continue;
        if (spell_auto_aim_wasted(item, kind, aim, target)) continue;
        if (!spell_auto_aim_candidate_ok(clent, caster, item, aim, target)) continue;
        float const missing = target->health.max_value - target->health.value;
        if (missing > 0.5f) {
            if (spell_auto_aim_more_damaged(caster, target, damaged)) damaged = target;
        } else if (kind == AUTO_AIM_SHIELD) {
            bool const combat = S_UnitAttackTarget(target) != NULL;
            if (!fallback || (combat && !fallback_combat) || (combat == fallback_combat && dist < fallback_dist)) {
                fallback = target;
                fallback_dist = dist;
                fallback_combat = combat;
            }
        }
    }
    return damaged ? damaged : fallback;
}

/* Is the friend hurt enough for Holy Light or Death Coil to pass over an enemy? One missing a single point of life
 * took the spell from the undead beside it. */
static bool spell_auto_aim_in_need(uint32_t code, uint32_t level, edict_t const *ally) {
    float const missing = ally->health.max_value - ally->health.value;
    return missing >= AUTO_AIM_HEAL_SHARE * MIN(S_SpellData(code, level, 1), ally->health.max_value);
}

static bool spell_try_auto_aim(edict_t *clent, edict_t *caster, abilityitem_t const *item, spellTargetType_t aim) {
    if (!clent || !clent->client || !G_PlayerAutoAim(clent->client) || !G_UnitIsHero(caster) ||
        clent->client->menu.ability_item || aim == SPELL_TARGET_NONE)
        return false;
    uint32_t const code = item->code, level = S_SpellLevel(caster, code);
    if (!S_SpellCooldownReady(caster, code)) return false;
    autoAimKind_t const kind = spell_auto_aim_kind(item->ability, code, level, aim);
    if (kind == AUTO_AIM_NONE) return false;

    float const range = S_SpellRange(code, level);
    float const search = range > 0.0f ? MAX(AUTO_AIM_MIN_RANGE, MIN(range, AUTO_AIM_MAX_RANGE)) : 900.0f;
    edict_t *target = kind == AUTO_AIM_ATTACK ? NULL : spell_auto_aim_pick_ally(clent, caster, item, kind, aim, search);
    if (kind == AUTO_AIM_ATTACK ||
        (kind == AUTO_AIM_HEAL_OR_ATTACK && (!target || !spell_auto_aim_in_need(code, level, target)))) {
        edict_t *const enemy = spell_auto_aim_pick_enemy(clent, caster, item, kind, aim, search);
        if (enemy) target = enemy;
    }
    if (!target) return false;

    clent->client->menu.ability_code = code;
    bool accepted = false;
    if (aim == SPELL_TARGET_POINT)
        accepted = spell_point_target_selected(clent, &target->s.origin2);
    else if (aim == SPELL_TARGET_UNIT_OR_POINT)
        accepted = spell_unit_target_selected(clent, target) || spell_point_target_selected(clent, &target->s.origin2);
    else
        accepted = spell_unit_target_selected(clent, target);
    if (accepted) S_SpellBookAfterTargetCast(clent);
    return accepted;
}

/* Shared command entry point for all spell abilities.  Sets up the appropriate
 * target-selection UI based on ability_t.target_type, or executes
 * immediately for no-target spells. */
void spell_cmd(edict_t *clent) {
    edict_t *caster = G_GetMainSelectedUnit(clent->client);
    uint32_t code = S_SpellCurrentCode(clent, 0);
    ability_t const *spell = S_SpellAbilityForCode(code);
    abilityitem_t item = { .code = code, .ability = spell };
    abilityCall_t toggle_call = MAKE(abilityCall_t, .item = &item);

    if (!spell) {
        fprintf(stderr, "spell_cmd: no executable spell ability for code '%.4s'\n", (cstring_t)&code);
        return;
    }
    if (!caster) {
        return;
    }

    if (!G_UnitAbilityResearchAvailable(caster, code)) {
        G_ShowCommandErrorText(clent, "Requires training.");
        return;
    }
    if (!G_IsUnitAbilityAvailable(caster, code)) {
        G_ShowCommandErrorText(clent, "This ability is unavailable.");
        return;
    }

    if (spell->proc == CAbilityCoupleHippogryph || spell->proc == CAbilityCoupleArcher) {
        if (S_CastNearestCouplePartner(caster, code)) spell_order_accepted(caster, spell);
        return;
    }

    /* Fix (#3293): a running Mana Flare's button gives its off order, which ends it with its events. */
    if (spell->proc == CAbilityManaFlare && S_ManaFlareActive(caster)) {
        unit_issueimmediateorder(caster, S_ToggleOrder(code, false));
        G_RefreshCommandCardPreservingMode(clent);
        return;
    }

    /* The button of a lantern that burns puts it out, which is no cast: no target, mana or cooldown. */
    if (spell->proc == CAbilitySoulLantern && S_SoulLanternEnd(caster, code)) {
        G_RefreshCommandCardPreservingMode(clent);
        return;
    }

    /* Toggle abilities bypass the normal pipeline. */
    if ((spell->flags & AB_TOGGLE) && code != MAKEFOURCC('A','f','a','k') &&
        spell->proc != CAbilityFlamingArrows &&
        spell->proc != CAbilityColdArrows && spell->proc != CAbilityBlackArrow && spell->proc != CAbilityIncinerate) {
        spellTarget_t target = { .type = SPELL_TARGET_NONE };
        bool const on = !S_AbilityMessage(caster, A_TOGGLE_ON, &toggle_call);
        /* Lighting an instant toggle (Immolation, Mana Shield) is its on order's instant cast, with its events, cost
         * and cooldown (unit_issueimmediateorder, #1381); the click flipped it with no cast before. */
        if (on && (spell->flags & AB_INSTANT) && !clent->client->menu.ability_item) {
            unit_issueimmediateorder(caster, S_ToggleOrder(code, true));
            G_RefreshCommandCardPreservingMode(clent);
            return;
        }
        spell_message(caster, A_EXECUTE, &item, &target);
        /* The click issues the on or off order it carried out, as the order natives do; it issued none before (issue
         * #480). After the flip, since only the toggle knows whether it took (Immolation without its mana). An item's
         * click issues none, as spell_issue_order. */
        if (!clent->client->menu.ability_item && !!S_AbilityMessage(caster, A_TOGGLE_ON, &toggle_call) == on)
            S_SpellPublishOrder(caster, code, S_ToggleOrder(code, on), &target);
        G_RefreshCommandCardPreservingMode(clent);
        return;
    }


    spellTargetType_t const aim = S_SpellTargetTypeForCode(spell, code);
    if (aim != SPELL_TARGET_NONE && !clent->client->menu.ability_item) {
        uint32_t const rank = S_SpellLevel(caster, code);
        /* An unaffordable spell reports its refusal on button activation, before opening targeting. */
        if (!S_SpellCanPay(caster, code, rank)) {
            spell_activation_check(clent, caster, code, rank, false, NULL);
            return;
        }
    }
    if (spell_try_auto_aim(clent, caster, &item, aim)) return;
    switch (aim) {
    case SPELL_TARGET_NONE:
        spell_no_target_execute(clent);
        break;
    case SPELL_TARGET_UNIT:
        UI_AddCancelButton(clent);
        clent->client->menu.on_entity_selected = spell_unit_target_selected;
        clent->client->menu.on_location_selected = spell_unit_point_refused;
        if (spell->proc == CAbilityChannel) spell_cursor_area(clent, caster, &item);
        break;
    case SPELL_TARGET_POINT:
        spell_arm_point_command(clent, caster, &item);
        break;
    case SPELL_TARGET_UNIT_OR_POINT: {
        /* Clicking a unit targets it; clicking the ground targets the point
         * (Carrion Swarm, Shockwave, Channel with DataB 3). */
        UI_AddCancelButton(clent);
        clent->client->menu.ability_code = code;
        clent->client->menu.on_entity_selected = spell_unit_target_selected;
        clent->client->menu.on_location_selected = spell_point_target_selected;
        spell_cursor_area(clent, caster, &item);
        break;
    }
    }
}
