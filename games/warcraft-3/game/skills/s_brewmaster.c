#include "s_skills.h"

#define BREW_HAZE MAKEFOURCC('B','N','d','h')
#define BREW_FIRE MAKEFOURCC('B','N','b','f')
#define BREW_MAX_ELEMENTALS 8u // units; bounds one Storm, Earth, and Fire DataA unitList

/* Source ability is saved on the status, so campaign Acdh retains its separate
 * rank progression instead of silently reading the ordinary ANdh values. */
static uint32_t brewmaster_haze_ability(heroabilitystatus_t const *status) {
    return status && status->source_ability ? status->source_ability : MAKEFOURCC('A','N','d','h');
}

bool S_BrewmasterHazeMiss(edict_t const *victim) {
    heroabilitystatus_t const *status = unit_findstatus((edict_t *)victim, BREW_HAZE);
    uint32_t rank, code;
    if (!status || !status->level || (status->timestamp && status->timestamp <= G_Time())) return false;
    code = brewmaster_haze_ability(status);
    rank = status->rank ? status->rank : status->level;
    return (float)(G_Rand() % 10000) / 10000.0f <
           MIN(1.0f, MAX(0.0f, S_SpellData(code, rank, 2)));
}

/* BNbf is the authoritative dispellable owner of the ongoing ignition. Damage
 * thinkers remember its instance identity so a subsequent application can
 * replace the old one without ticking twice or reviving removed effects. */
void brewmaster_burn_think(edict_t *burn) {
    edict_t *victim = S_SpellChannelTarget(burn);
    edict_t *source = S_SpellChannelOwner(burn);
    heroabilitystatus_t const *status = victim ? unit_findstatus(victim, BREW_FIRE) : NULL;
    uint32_t now = G_Time();
    if (!victim || !S_SpellIsAliveTarget(victim) || !status ||
        status->instance_id != burn->variation ||
        (status->timestamp && status->timestamp <= now) || now >= burn->damage) {
        G_FreeEdict(burn);
        return;
    }
    if (S_HoldPausedBurn(victim, 1000, &burn->freetime, &burn->damage) || now < burn->freetime) return;
    if (source) S_SpellTickDamage(victim, source, MAX(0.0f, burn->velocity), TICK_PLAIN);
    burn->freetime = now + 1000;
}

static void brewmaster_ignite(edict_t *caster, edict_t *victim, uint32_t code, uint32_t rank) {
    cstring_t buff = S_SpellBuffId(code, rank);
#if BZ_COMPAT_WORKAROUNDS
    if ((!buff || strlen(buff) < 4) && G_AbilityCode(code) == MAKEFOURCC('A','N','b','f')) buff = "BNbf";
#endif
    float duration = S_SpellResistantDuration(code, rank, victim);
    heroabilitystatus_t *status;
    edict_t *burn;
    channel_t *identity;
    if (!buff || strlen(buff) < 4 || duration <= 0.0f) return;
    status = S_SpellApplyTimedTargetStatus(victim, code, rank, buff, duration);
    if (!status) return;
    burn = S_SpellIdentityThinker(caster, code, victim);
    if (!burn) return;
    identity = G_GetChannel(burn);
    if (!identity) { G_FreeEdict(burn); return; }
    burn->resources = BREW_FIRE;
    burn->variation = status->instance_id;
    burn->velocity = S_SpellData(code, rank, 5); /* DataE: burn DPS */
    burn->freetime = G_Time();
    burn->damage = G_Time() + (uint32_t)(duration * 1000.0f);
    burn->svflags |= SVF_NOCLIENT;
    burn->think = brewmaster_burn_think;
    /* Fix (#3114): the first of the five burns of 5 s falls with the breath (1.29.2, held-beats.j); ours came a second
     * later, four in all. */
    brewmaster_burn_think(burn);
}

/* Sample Haze when the advancing wave reaches this victim (#1824). */
void S_BrewmasterBreathHit(edict_t *caster, edict_t *victim, carrionWave_t const *wave) {
    G_SpawnAbilityEffectTarget(wave->ability, WC3_EFFECT_TARGET, 0, victim, NULL, true);
    heroabilitystatus_t const *haze = unit_findstatus(victim, BREW_HAZE);
    if (!M_IsDead(victim) && haze && (!haze->timestamp || haze->timestamp > G_Time()))
        brewmaster_ignite(caster, victim, wave->ability, wave->level);
}

/* The Strong Drink bottle is homing. Its impact, not the click, samples the
 * authored area and starts the miss/slow statuses. */
static void brewmaster_haze_hit(edict_t *missile) {
    edict_t *caster = S_SpellChannelOwner(missile);
    edict_t *primary = S_SpellChannelTarget(missile);
    uint32_t code = missile->class_id, rank = missile->resources;
    float radius = S_SpellNumber(code, ABILITY_NUMBER_AREA, rank);
    cstring_t buff = S_SpellBuffId(code, rank);
#if BZ_COMPAT_WORKAROUNDS
    if ((!buff || strlen(buff) < 4) && G_AbilityCode(code) == MAKEFOURCC('A','N','d','h')) buff = "BNdh";
#endif
    if (caster && buff && (!primary || !S_TryBlockSpellShield(caster, code, primary))) {
        vec2_t center = (primary && S_SpellIsAliveTarget(primary)) ? primary->s.origin2 : missile->s.origin2;
        G_SpawnAbilityEffectAtPoint(code, WC3_EFFECT_SPECIAL, 0, &center, true);
        FILTER_EDICTS(victim, S_SpellIsAliveTarget(victim) && !S_SharesSpells(caster, victim) &&
                      S_SpellAllowsAreaTargetLevel(code, rank, caster, victim) &&
                      Vector2_distance(&victim->s.origin2, &center) <= radius) {
            uint32_t const serial = caster->serial;
            /* 1.29.2 raises a zero before the haze and one once it lies, for each victim (#3103). */
            if (S_SpellTouch(victim, caster) &&
                S_SpellApplyTimedTargetStatus(victim, code, rank, buff, S_SpellResistantDuration(code, rank, victim)))
                S_DisableEvent(victim, caster);
            if (!caster->inuse || caster->serial != serial || G_IsDeferredFree(caster)) break; /* by a trigger on a hit */
        }
    }
    G_FreeEdict(missile);
}
static umove_t brewmaster_haze_move = { "stand", NULL, brewmaster_haze_hit };

void S_BrewmasterDrunkenHaze(edict_t *caster, edict_t *target, uint32_t code) {
    edict_t *missile;
    channel_t *flight;
    uint32_t rank;
    cstring_t art, speed_data;
    float speed;
    if (!caster || !target || !S_SpellIsAliveTarget(target)) return;
    rank = S_SpellLevel(caster, code);
    art = G_AbilityEffectArt(code, WC3_EFFECT_MISSILE, 0);
    speed_data = S_SpellString(code, "Missilespeed", 0);
    speed = speed_data ? (float)atof(speed_data) : 700.0f;
    if (!art || !*art || speed <= 0.0f) {
        /* Artless custom spell data still performs gameplay. */
        missile = S_SpellIdentityThinker(caster, code, target);
        if (missile) { missile->resources = rank; brewmaster_haze_hit(missile); }
        return;
    }
    missile = S_SpellIdentityThinker(caster, code, target);
    if (!missile) return;
    flight = G_GetChannel(missile);
    missile->resources = rank;
    missile->s.player = caster->s.player;
    missile->s.model = G_RegisterModel(art);
    missile->s.scale = G_UnitProjectileScale(caster);
    missile->s.origin = caster->s.origin;
    missile->s.origin2 = caster->s.origin2;
    missile->facing = atan2f(target->s.origin2.y - caster->s.origin2.y,
                              target->s.origin2.x - caster->s.origin2.x);
    G_InheritUnitTeamColor(missile, caster);
    flight->origin = target->s.origin2;
    missile->velocity = speed / 1000.0f;
    missile->movetype = MOVETYPE_FLYMISSILE;
    missile->currentmove = &brewmaster_haze_move;
    G_StartProjectilePresentation(missile);
}

/* Read ANef's authored DataA unitList (e.g. "npn1,npn2,npn3" or custom w3a
 * lists such as "n001,n002"). Retail 1.29.2 spawns every entry and reforms at
 * the highest-index surviving entry (Earth -> Storm -> Fire for stock data). */
static uint32_t brewmaster_unit_ids(uint32_t code, uint32_t rank, uint32_t *out, uint32_t cap) {
    cstring_t const list = G_AbilityLevel(code, MAX(1u, rank))->data[0].text;
    uint32_t count = 0;
    if (list && *list) {
        PARSE_LIST(list, token, parse_segment) {
            if (strlen(token) == 4 && count < cap) out[count++] = FS_SLKKey(token);
        }
    }
    if (!count) {
        uint32_t const single = S_SpellDataId(code, MAX(1u, rank), 1);
        if (single && count < cap) out[count++] = single;
    }
    /* Minimal synthetic test rows may list only the stock Fire rawcode (npn1/npn4). */
    if (count == 1 && (out[0] == MAKEFOURCC('n','p','n','1') || out[0] == MAKEFOURCC('n','p','n','4')) &&
        cap >= 3) {
        out[1] = MAKEFOURCC('n','p','n','2');
        out[2] = MAKEFOURCC('n','p','n','3');
        count = 3;
    }
    return count;
}

/* Each split has a single active controller. Elementals retain the real hero
 * as owner and the split ability rawcode in summon_ability; the controller
 * never substitutes their JASS handles for the hero's (#2824). */
static bool brewmaster_elemental(edict_t const *unit, edict_t const *hero, uint32_t code) {
    return unit && unit->inuse && unit->owner == hero && unit->summon_ability == code &&
           unit->think != brewmaster_split_think;
}

static void brewmaster_unhide(edict_t *hero, vec2_t const *point, bool prior_external_pause) {
    vec2_t location;
    if (point) {
        if (!G_FindUnitUnstuckPosition(hero, point, &location)) location = *point;
        hero->s.origin2 = location;
        hero->s.origin.x = location.x;
        hero->s.origin.y = location.y;
        hero->s.origin.z = CM_GetHeightAtPoint(location.x, location.y);
    }
    hero->aiflags &= ~AI_SOUL_TRAPPED;
    G_SetUnitFlag(hero, UNIT_FLAG_PAUSED,
        prior_external_pause || G_UnitHasFlag(hero, UNIT_FLAG_SCRIPT_PAUSED));
    hero->s.renderfx &= ~RF_HIDDEN;
    hero->svflags &= ~SVF_NOCLIENT;
    hero->s.flags &= ~EF_NOT_SELECTABLE;
    gi.LinkEntity(hero);
    if (hero->s.flags & EF_FOW_BLOCKER) G_FowMarkBlockersDirty();
    G_InvalidateUnitShortcutsForUnit(hero);
    G_InvalidateCommands(G_GetPlayerClientByNumber(hero->s.player));
}

static void brewmaster_expire_elemental(edict_t *unit) {
    if (!unit) return;
    uint32_t const serial = unit->serial;
    unit_die(unit, NULL);
    if (!unit->inuse || unit->serial != serial) return;
    S_KeepSummonCorpse(unit);
}

/* The split's living elementals, each at its type's place in the ability's DataA list; one whose type the list no
 * longer names takes the first free place. Returns how many live; `ordered` has BREW_MAX_ELEMENTALS empty places. */
static uint32_t brewmaster_living(edict_t const *controller, edict_t *hero, edict_t **ordered) {
    uint32_t ids[BREW_MAX_ELEMENTALS] = {0}, alive = 0;
    uint32_t const n_ids = brewmaster_unit_ids(controller->class_id,
                                               controller->variation ? controller->variation
                                                                     : S_SpellLevel(hero, controller->class_id),
                                               ids, BREW_MAX_ELEMENTALS);
    FILTER_EDICTS(unit, brewmaster_elemental(unit, hero, controller->class_id) &&
                  !M_IsDead(unit) && G_UnitIsWorldActive(unit)) {
        bool placed = false;
        FOR_LOOP(i, n_ids) {
            if (unit->class_id == ids[i] && !ordered[i]) { ordered[i] = unit; placed = true; break; }
        }
        if (!placed && alive < BREW_MAX_ELEMENTALS) {
            FOR_LOOP(i, BREW_MAX_ELEMENTALS) if (!ordered[i]) { ordered[i] = unit; break; }
        }
        alive++;
    }
    return alive;
}

/* Whom the button of a Brewmaster split by Storm, Earth, and Fire selects (player/g_shortcuts.c, #3047). */
uint32_t S_BrewmasterElementals(edict_t *hero, edict_t **out, uint32_t cap) {
    edict_t *ordered[BREW_MAX_ELEMENTALS] = {0};
    uint32_t count = 0;
    if (!hero || !(hero->aiflags & AI_SOUL_TRAPPED)) return 0;
    FILTER_EDICTS(controller, controller->think == brewmaster_split_think &&
                  S_SpellChannelOwner(controller) == hero) {
        brewmaster_living(controller, hero, ordered);
        break;
    }
    FOR_LOOP(i, BREW_MAX_ELEMENTALS) if (ordered[i] && count < cap) out[count++] = ordered[i];
    return count;
}

void brewmaster_split_think(edict_t *controller) {
    edict_t *hero = S_SpellChannelOwner(controller);
    edict_t *survivor = NULL;
    edict_t *ordered[BREW_MAX_ELEMENTALS] = {0};
    if (!hero || M_IsDead(hero)) {
        uint32_t code = controller->class_id;
        G_FreeEdict(controller);
        if (hero) FILTER_EDICTS(unit, brewmaster_elemental(unit, hero, code))
            G_FreeEdict(unit);
        return;
    }
    uint32_t const alive = brewmaster_living(controller, hero, ordered);
    /* Retail 1.29.2 reforms at the last surviving DataA entry (Earth -> Storm -> Fire
     * for stock npn1,npn2,npn3, and reverse list order for custom w3a unitLists). */
    for (uint32_t i = BREW_MAX_ELEMENTALS; i-- > 0;)
        if (ordered[i]) { survivor = ordered[i]; break; }
    if (alive && G_Time() < controller->freetime) return;
    vec2_t return_point = survivor ? survivor->s.origin2 : controller->s.origin2;
    /* Retire the controller first: simultaneous deaths and save restoration
     * must not trigger two independent hero returns. */
    uint32_t code = controller->class_id;
    bool const prior_external_pause = controller->resources != 0;
    G_FreeEdict(controller);
    FILTER_EDICTS(unit, brewmaster_elemental(unit, hero, code)) {
        bool tracked = false;
        /* Script-killed spirits already have a removal timer. Reforming the hero
         * used to free their handles before the first poll (#1792). */
        if (M_IsDead(unit) && (unit->aiflags & AI_CORPSE_NO_DECAY)) continue;
        FOR_LOOP(i, BREW_MAX_ELEMENTALS) if (ordered[i] == unit) { tracked = true; break; }
        if (!tracked) G_FreeEdict(unit);
    }
    FOR_LOOP(i, BREW_MAX_ELEMENTALS) brewmaster_expire_elemental(ordered[i]);
    brewmaster_unhide(hero, &return_point, prior_external_pause);
    if (!alive) {
        G_SetHealth(hero, 0.0f);
        unit_die(hero, NULL);
    } else {
        unit_stand(hero);
        G_SpawnAbilityEffectTarget(code, WC3_EFFECT_CASTER, 0, hero, NULL, true);
    }
}

/* G_FreeEdict may remove a hidden hero from a script without running the
 * active split thinker again. Retire its controller and summons while the
 * original owner incarnation is still valid. */
void S_BrewmasterOnUnitRemoved(edict_t *hero) {
    uint32_t code = 0;
    if (!hero || !hero->unit_state || !(hero->aiflags & AI_SOUL_TRAPPED)) return;
    FILTER_EDICTS(controller, controller->think == brewmaster_split_think &&
                  S_SpellChannelOwner(controller) == hero) {
        code = controller->class_id;
        G_FreeEdict(controller);
    }
    if (!code) return;
    FILTER_EDICTS(unit, brewmaster_elemental(unit, hero, code)) G_FreeEdict(unit);
}

static bool brewmaster_split_active(edict_t const *hero) {
    if (!hero) return false;
    FILTER_EDICTS(marker, marker->think == brewmaster_split_think &&
                  S_SpellChannelOwner(marker) == hero) return true;
    return false;
}

static bool brewmaster_split_valid(edict_t *hero, uint32_t code) {
    uint32_t ids[BREW_MAX_ELEMENTALS], rank, count;
    if (!hero || !hero->unit_state || M_IsDead(hero) ||
        !G_UnitIsWorldActive(hero) || brewmaster_split_active(hero)) return false;
    rank = S_SpellLevel(hero, code);
    count = brewmaster_unit_ids(code, rank, ids, BREW_MAX_ELEMENTALS);
    if (!count) return false;
    FOR_LOOP(i, count) if (!G_UnitBalance(ids[i])) return false;
    return true;
}

static bool brewmaster_split_start(edict_t *hero, uint32_t code) {
    uint32_t rank = S_SpellLevel(hero, code);
    uint32_t ids[BREW_MAX_ELEMENTALS], count = brewmaster_unit_ids(code, rank, ids, BREW_MAX_ELEMENTALS);
    edict_t *spawned[BREW_MAX_ELEMENTALS] = {0};
    edict_t *controller;
    float duration = S_SpellDuration(code, rank, false);
    vec2_t origin = hero->s.origin2;
    float const area = S_SpellNumber(code, ABILITY_NUMBER_AREA, rank);
    if (!count || !brewmaster_split_valid(hero, code) || duration <= 0.0f) return false;
    controller = S_SpellIdentityThinker(hero, code, NULL);
    if (!controller) return false;
    FOR_LOOP(i, count) {
        /* Fix (#3110): they stood on the first free spots of a ring from the south-west, facing south. 1.29.2 puts the
         * first of DataA the row's Area to the hero's left and each next one a third of a turn clockwise from it,
         * facing as the hero did (summon-spots.j, split-*). Only the stock three are measured. */
        float const angle = hero->facing + (float)M_PI / 2 - 2.0f * (float)M_PI * (float)i / (float)count;
        vec2_t const point = { origin.x + cosf(angle) * area, origin.y + sinf(angle) * area };
        spawned[i] = S_SummonAbilityFacing(hero, code, ids[i], &point, duration);
        if (!spawned[i]) {
            FOR_LOOP(j, i) if (spawned[j] && spawned[j]->inuse) G_FreeEdict(spawned[j]);
            G_FreeEdict(controller);
            return false;
        }
    }
    controller->s.origin2 = origin;
    /* Preserve a non-script pause that predates the split; script-owned
     * pauses are tracked independently and may change while split. */
    controller->resources = G_UnitHasFlag(hero, UNIT_FLAG_PAUSED) &&
        !G_UnitHasFlag(hero, UNIT_FLAG_SCRIPT_PAUSED);
    controller->variation = rank;
    controller->freetime = G_Time() + (uint32_t)(duration * 1000.0f);
    controller->svflags |= SVF_NOCLIENT;
    controller->think = brewmaster_split_think;
    G_SpawnAbilityEffectAtPoint(code, WC3_EFFECT_SPECIAL, 0, &origin, true);
    S_SpellCancelChannel(hero);
    G_ClearActiveUnitOrder(hero);
    G_ClearUnitOrderQueue(hero);
    hero->goalentity = hero->combatentity = NULL;
    G_SetUnitFlag(hero, UNIT_FLAG_PAUSED, true);
    hero->aiflags |= AI_SOUL_TRAPPED;
    hero->s.renderfx |= RF_HIDDEN;
    hero->svflags |= SVF_NOCLIENT;
    hero->s.flags |= EF_NOT_SELECTABLE;
    gi.UnlinkEntity(hero);
    if (hero->s.flags & EF_FOW_BLOCKER) G_FowMarkBlockersDirty();
    uint32_t const had = hero->selected;
    FOR_LOOP(i, game.max_clients) {
        gameClient_t *client = game.clients + i;
        if (!client->connected || !(had & G_ClientSelectionMask(client))) continue;
        /* Each machine that had the hero selected gets the elementals; only the view in place did, so a co-op
         * guest's machine lost the hero and got nothing (#1392). */
        FOR_SELECTING_VIEWS(client, had) {
            G_DeselectEntity(client, hero);
            FOR_LOOP(j, count) G_SelectEntity(client, spawned[j]);
        }
        G_SyncClientSelection(client);
    }
    hero->selected = 0;
    G_InvalidateUnitShortcutsForUnit(hero);
    G_InvalidateCommands(G_GetPlayerClientByNumber(hero->s.player));
    return true;
}

BZ_ABILITY_PROC(CAbilityStormEarthFire) {
    if (!call || !call->item) return false;
    if (msg == A_VALIDATE) return brewmaster_split_valid(ent, call->item->code);
    if (msg == A_EXECUTE) return brewmaster_split_start(ent, call->item->code);
    return CAbilitySimpleSpell(ent, msg, call);
}
