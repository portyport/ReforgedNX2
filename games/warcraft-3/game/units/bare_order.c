/* bare_order.c - a script's orders without the target they need, and the order ids without a name.
 *
 * 1.29.2 takes "move", "attack", "harvest" or "repair" without a target from every unit that has the order: the issued
 * event fires and the unit stands, with no current order. An id the unit has no use for is refused without an event.
 * The engine refused them all and the unit went on with what it did, so a map's IssueImmediateOrder(u, "move") did not
 * stop u (#3096). Measured for every id on 23 unit types with tools/parity/probes/order-table.j and order-bare.j;
 * docs/games/warcraft-3/bare-orders.md has the table. */
#include "g_local.h"
#include "skills/s_cargo_query.h"
#include "skills/s_skills.h"
#include "units/bare_order.h"
#include "units/point_order.h"
#include "units/script_order.h"

#define ORDER_ID_UNLOAD 852047 // order id; "unload" of 1.29.2's order table, at a unit in the hold or not
#define ORDER_ID_CORPSES_ON 852051 // order id; no name. Switches the Meat Wagon's Get Corpse autocast on (#3132)
#define ORDER_ID_CORPSES_OFF 852052 // order id; no name. Switches it off
#define ORDER_ID_CORPSE_NEAREST 852053 // order id; "loadcorpseinstant", Get Corpse's button: the nearest corpse (#3215)
#define ORDER_ID_STAND_AT 852460 // order id; no name. Every unit that moves takes it at a unit and stands (#3132)

/* Who has an order. A unit needs one row of an id to take it. */
typedef enum {
    BARE_ANY,      /* every unit and building */
    BARE_MOVER,    /* what can move, an uprooted Ancient too */
    BARE_FLYER,
    BARE_ARMED,    /* a weapon it may use now, a tower's too; an empty Orc Burrow or a rooted Tree of Life has none */
    BARE_HERO,
    BARE_BUILDER,  /* a worker with structures to build */
    BARE_PRODUCER, /* trains, researches, upgrades or revives: a Lumber Mill, no Farm, Orc Burrow or shop */
    BARE_RALLY,    /* a building with a rally point: no Lumber Mill */
    BARE_ANCIENT,  /* what can root */
    BARE_SKILL,    /* `code`, or an ability made from it */
} bareOwner_t;

typedef struct {
    uint32_t id;
    bareOwner_t owner;
    uint32_t code;
} bareOrder_t;

#define SKILL(a, b, c, d) BARE_SKILL, MAKEFOURCC(a, b, c, d)

/* The orders without a target 1.29.2 takes, beyond those the unit's abilities answer themselves. */
static bareOrder_t const bare_orders[] = {
    { 851971, BARE_ANCIENT }, /* smart */
    { 851973, BARE_ANY }, /* what a stunned or paused unit reads */
    { 851975, BARE_BUILDER },
    { 851975, BARE_HERO },
    { 851978, BARE_PRODUCER },
    { 851980, BARE_RALLY }, /* setrally */
    { 851983, BARE_ARMED }, /* attack */
    { 851984, BARE_ARMED }, /* attackground */
    { 851985, BARE_ARMED }, /* attackonce */
    { 851986, BARE_MOVER }, /* move */
    { 851987, BARE_ARMED },
    { 851987, BARE_ANCIENT },
    { 851990, BARE_MOVER }, /* patrol */
    { 851991, BARE_MOVER }, /* what a point patrol reads */
    { 851994, BARE_BUILDER }, /* build */
    { 851995, BARE_BUILDER }, /* humanbuild */
    { 851996, BARE_BUILDER }, /* orcbuild */
    { 851997, BARE_BUILDER }, /* nightelfbuild */
    { 851998, BARE_BUILDER }, /* undeadbuild */
    { 852000, BARE_HERO },
    { 852018, SKILL('A','h','a','r') }, /* harvest */
    { 852018, SKILL('A','h','r','l') },
    { 852018, SKILL('A','w','h','a') },
    { 852018, SKILL('A','a','h','a') },
    { 852019, SKILL('A','h','a','r') },
    { 852019, SKILL('A','h','r','l') },
    { 852019, SKILL('A','w','h','a') },
    { 852021, SKILL('A','h','a','r') }, /* autoharvestgold with no mine to go to */
    { 852021, SKILL('A','w','h','a') },
    { 852021, SKILL('A','a','h','a') },
    { 852022, SKILL('A','h','a','r') }, /* autoharvestlumber with no tree to go to */
    { 852022, SKILL('A','h','r','l') },
    { 852022, SKILL('A','w','h','a') },
    { 852024, SKILL('A','r','e','p') }, /* repair */
    { 852046, SKILL('A','l','o','a') }, /* load */
    { 852048, SKILL('A','d','r','o') }, /* unloadall */
    { 852147, SKILL('A','e','n','t') }, /* entangle */
    { 852148, SKILL('A','e','n','t') }, /* entangleinstant */
    { 852161, SKILL('A','r','e','n') }, /* renew */
    { 852202, SKILL('A','r','s','t') }, /* restoration */
    { 852290, BARE_FLYER },
    { 852467, BARE_BUILDER }, /* nagabuild */
    { 852607, SKILL('A','c','o','i') },
};

/* The cargo abilities that take "unload" at a unit: an Orc Burrow's, a transport's, a Meat Wagon's and an Entangled Gold
 * Mine's. At one their hold does not carry it is an event, and nothing is unloaded. */
static uint32_t const unload_codes[] = {
    MAKEFOURCC('A','b','u','n'), MAKEFOURCC('A','d','r','o'), MAKEFOURCC('A','m','e','d'), MAKEFOURCC('A','e','n','c'),
};

bool G_UnitProduces(edict_t const *self) {
    UnitProfile_t const *row = self->data.UnitProfile;
    return row && ((row->trains && *row->trains) || (row->researches && *row->researches) ||
                   (row->upgrade && *row->upgrade) || G_UnitCanReviveHeroes(self));
}

static bool bare_order_owned(edict_t *self, bareOrder_t const *row) {
    switch (row->owner) {
    case BARE_ANY: return true;
    case BARE_MOVER: return !(self->aiflags & AI_IMMOBILE);
    case BARE_FLYER: return (self->aiflags & AI_FLYING) != 0;
    case BARE_ARMED: return S_UnitWeaponsOn(self) && S_CargoAttacksEnabled(self) &&
        (!S_AncientHasRootAbility(self) || S_AncientCanShowRootedAttackCommand(self));
    case BARE_HERO: return G_UnitIsHero(self);
    case BARE_BUILDER: return self->data.UnitProfile && self->data.UnitProfile->builds && *self->data.UnitProfile->builds;
    case BARE_PRODUCER: return G_UnitProduces(self);
    case BARE_RALLY: return G_UnitHasRally(self);
    case BARE_ANCIENT: return S_AncientHasRootAbility(self);
    case BARE_SKILL: return S_ResolveAbilityAlias(self, row->code).alias != 0;
    }
    return false;
}

/* What keeps every order of this file off a unit, as it keeps "stop" off it; a paused one refused "move" in 1.29.2. */
static bool unit_shut(edict_t *self) {
    return M_IsDead(self) || G_UnitHasFlag(self, UNIT_FLAG_SCRIPT_PAUSED) || !S_AncientCanReceiveOrder(self) ||
        S_ManaFlareActive(self) || S_SpellOrdersLocked(self) || S_GoldMineWorkerIsInside(self);
}

void G_EndUnitOrder(edict_t *self) {
    if (!self || unit_shut(self) || !G_UnitHasActiveOrder(self) || G_BuildingUpgradeActive(self) ||
        !G_CutChannelForOrder(self)) return;
    order_stop_queued(self);
    G_ClearActiveUnitOrder(self);
    G_EndCurrentOrder(self);
    G_UnitStartNextQueuedOrder(self);
}

/* The order is over as it begins: its event reads it, then the unit stands with no current order. An upgrading
 * building takes one too and upgrades on (851973, order-bare.j). `hold`, G_OrderHoldsAcquire before the event: a unit
 * that had an order attacks nobody by itself from then on, as after an instant cast (#1521). Fix (#3286): the event ran
 * after the end and read none. What its trigger did with the unit stands. */
bool G_StandFromOrder(edict_t *self, bool hold) {
    uint32_t const id = G_GetCurrentOrderId(self);
    G_RunEventsNow();
    if (!self->inuse || G_IsDeferredFree(self) || M_IsDead(self) || G_GetCurrentOrderId(self) != id) return true;
    if (!G_BuildingUpgradeActive(self)) order_stop(self);
    if (hold) G_InitUnitOrders(self), self->orders->acquire_held = true;
    G_ClearActiveUnitOrder(self);
    G_EndCurrentOrder(self);
    return true;
}

/* The Meat Wagon's Get Corpse is switched by two ids without a name: 1.29.2's new wagon refused 852052, took 852051
 * once and then 852052 (order-bare.j). The other autocasts' orders have names (S_ToggleOrder). */
static bool unit_corpse_switch(edict_t *self, uint32_t id) {
    uint32_t const code = S_ResolveAbilityAlias(self, MAKEFOURCC('A','m','e','l')).alias;
    bool const hold = G_OrderHoldsAcquire(self);
    if (!code || !S_AutocastOrder(self, code, id == ORDER_ID_CORPSES_ON)) return false;
    G_PublishIssuedImmediateOrder(self, id, self->s.player, NULL);
    return G_StandFromOrder(self, hold);
}

/* The order a right click on an autocast's button issues. Fix (#3215): Get Corpse's has no name, and ours issued its
 * cast's "loadcorpse"; 1.29.2 issues 852051 or 852052 (input-corpse-buttons.j). */
void G_PublishAutocastOrder(edict_t *self, uint32_t code, bool on) {
    spellTarget_t const none = { .type = SPELL_TARGET_NONE };
    if (S_AbilityItem(code).ability->proc != CAbilityCorpseLoad)
        S_SpellPublishOrder(self, code, S_ToggleOrder(code, on), &none);
    else G_PublishIssuedImmediateOrder(self, on ? ORDER_ID_CORPSES_ON : ORDER_ID_CORPSES_OFF, self->s.player, NULL);
}

bool G_TakeBareOrder(edict_t *self, uint32_t id) {
    if (!self || unit_shut(self)) return false;
    if (id == ORDER_ID_CORPSES_ON || id == ORDER_ID_CORPSES_OFF) return unit_corpse_switch(self, id);
    if (id == ORDER_ID_CORPSE_NEAREST) return S_CorpseLoadNearest(self);
    FOR_LOOP(i, sizeof(bare_orders) / sizeof(bare_orders[0])) {
        if (bare_orders[i].id != id || !bare_order_owned(self, bare_orders + i)) continue;
        bool const hold = G_OrderHoldsAcquire(self);
        if (!G_CutChannelForOrder(self)) return false;
        G_ClearUnitOrderQueue(self);
        G_PublishIssuedImmediateOrder(self, id, self->s.player, G_OrderId2String(id));
        return G_StandFromOrder(self, hold);
    }
    return false;
}

static bool bare_spell_ready(edict_t *self, uint32_t code) {
    /* A rooted Ancient has no Eat Tree: 1.29.2's Tree of Life refused "eattree" (order-table.j), ours took it. */
    if (G_AbilityCode(code) == MAKEFOURCC('A','e','a','t') && S_AncientIsRooted(self)) return false;
    /* 1.29.2 refuses "loadcorpse" without a target; "loadcorpseinstant" then finds its own (G_TakeBareOrder). */
    if (S_AbilityItem(code).ability->proc == CAbilityCorpseLoad) return false;
    return G_UnitAbilityResearchAvailable(self, code) && S_SpellCanActivate(self, code, S_SpellLevel(self, code), false);
}

/* A unit- or point-target spell ordered with no target ("slow", "heal", "dispel"). 1.29.2 casts nothing, but takes
 * the order when the spell could be cast now (researched, off cooldown, paid for): its issued event fires (#3065) and
 * the unit stops, no order current. A unit already on that order keeps it, as a Priest healing by autocast given
 * "heal" did (raise-dead.md#script-orders). The engine refused every such order before issue #711. */
bool G_TakeBareSpellOrder(edict_t *self, uint32_t code, cstring_t order) {
    orderSpells_t all;
    bool ready = false;
    S_UnitSpellsForOrder(self, order, code, &all); /* any of them will do (#3128) */
    FOR_LOOP(i, all.count) ready |= bare_spell_ready(self, all.codes[i]);
    if (!ready) return false;
    if (G_GetCurrentOrderId(self) == G_OrderId(order)) return true;
    bool const hold = G_OrderHoldsAcquire(self);
    if (!G_CutChannelForOrder(self)) return false; /* #3278: another spell's cast */
    G_ClearUnitOrderQueue(self);
    G_PublishIssuedImmediateOrder(self, G_OrderId(order), self->s.player, order);
    return G_StandFromOrder(self, hold);
}

static bool unit_takes_unload(edict_t *self) {
    FOR_LOOP(i, sizeof(unload_codes) / sizeof(unload_codes[0]))
        if (S_ResolveAbilityAlias(self, unload_codes[i]).alias) return true;
    return false;
}

/* The orders at a unit that have no name in 1.29.2's table, and "AImove" (#3132). Each keeps its own id as the current
 * order. 851970 attacks an enemy and follows any other unit, 851988 follows every unit as a move at it does (order-bare.j:
 * both stopped 360 off a Footman), and 852460 and an "unload" only stop the unit. They were refused. What cannot move
 * refuses the first three.
 * "unload" at a unit aboard, or at a Meat Wagon's corpse, lets that one out as well, a step after the order is over
 * (S_CargoLetOut); a second one before it is out is refused. Fix (#3286): that was a move of the holder's under the
 * order. A Burrow refused it, the next order cancelled it, and of several units only the last one named got out. */
bareOrderResult_t G_NamelessTargetOrder(edict_t *self, uint32_t id, edict_t *target) {
    bool const unload = id == ORDER_ID_UNLOAD && self && unit_takes_unload(self);
    bool const aboard = unload && target && S_CargoTransportForUnit(target) == self;
    bool const stands = unload || id == ORDER_ID_STAND_AT;
    if (!stands && id != ORDER_ID_AI_ATTACK && id != ORDER_ID_AI_MOVE) return BARE_ORDER_OTHER;
    if (!self || !target || target == self || !target->inuse || !(target->svflags & SVF_MONSTER) || (M_IsDead(target) && !aboard) || unit_shut(self) ||
        (!unload && (self->aiflags & AI_IMMOBILE)) || (aboard && S_CargoIsLeaving(self, target)) || !G_CutChannelForOrder(self)) return BARE_ORDER_REFUSED;
    bool const hold = G_OrderHoldsAcquire(self);
    G_ClearUnitOrderQueue(self);
    if (stands) {
        G_PublishIssuedTargetOrder(self, id, target, self->s.player, G_OrderId2String(id));
        G_StandFromOrder(self, hold);
        if (aboard) S_CargoLetOut(self, target);
        return BARE_ORDER_TAKEN;
    }
    bool const attack = id == ORDER_ID_AI_ATTACK && S_SpellIsEnemy(self, target) && S_OrderAttack(self, target);
    if (!attack) order_follow(self, target);
    if (!attack && self->orders->follow_target != target) return BARE_ORDER_REFUSED;
    G_CreepGuardExplicitOrder(self);
    G_PublishIssuedTargetOrder(self, id, target, self->s.player, NULL);
    if (attack) S_AttackSwingNow(self);
    return BARE_ORDER_TAKEN;
}

/* 1.29.2 raises the point event for three ids it answers false to. With 851991 the unit's order stays as it was
 * (#1553); with 851970 it attack-moves there and with 851988 it walks there, under that id. A building has none. */
bool G_NamelessPointOrder(edict_t *self, uint32_t id, vec2_t const *point) {
    cstring_t const order = id == ORDER_ID_AI_ATTACK ? "attack" : id == ORDER_ID_AI_MOVE ? "move" : NULL;
    if (!order && id != ORDER_ID_PATROLLING) return false;
    if (self->aiflags & AI_IMMOBILE) return true;
    if (order) unit_issue_point_order(self, order, &MAKE(pointOrderParams_t, .point = point, .issuer_player = self->s.player, .movement_event_id = id));
    else G_PublishPointOrderEvents(self, id, point);
    return true;
}
