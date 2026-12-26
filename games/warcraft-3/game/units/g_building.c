#include "g_local.h"
#include "skills/s_skills.h"
#include "skills/s_form_autocast.h"
#include "script/construction_events.h"
#include "units/ability_requires.h"
#include "units/building_upgrade.h"
#include "hud/command_card_refresh.h"
#include "units/construction_cancel.h"
#include "units/construction_finish.h"
#include "units/production_tick.h"
#include "units/site_clear.h"
#include "units/upgrade_effect.h"
#include "units/upgrade_progress.h"
#include "core/g_event_order.h"

/* Which live units a placement check (G_EvaluateBuildPlacementPolicy) lets stand on the footprint: the builder's own it
 * can shove off (a build order, rooting), or all its own but structures (the computer's site search). */
typedef enum {
    PLACE_UNITS_DISPLACEABLE,
    PLACE_UNITS_OWN,
} placeUnits_t;

#define WC3_BUILD_START_LIFE 0.10f
#define WC3_UPGRADE_REFUND_RATE 0.75 // fraction; MiscGame.txt 1.29.2's UpgradeRefundRate; used when the data has no key
#define WC3_REFUND_EPSILON 0.0001 // resources; lifts 0.29 * 100 = 28.999... back to 29 before a refund is rounded down
#define WC3_BUILD_DISPLACE_MARGIN_CELLS 4.0f /* retail clears the four-cell construction approach lane */
#define WC3_PLAYER_HERO_LIMIT 3 // heroes; standard melee limit shared by Altar and Tavern recruitment
#define WC3_HALL_TIERS 9 // tiers; Warcraft III.exe 1.29.2 reads XPFactor from TWN1..TWN9; bounds the hero bonus walk
#define WC3_REQUIREMENT_TYPES 256 // unit types; a requirement and all it upgrades into; Footmen Frenzy's switcher is 20

static void G_TeleportBuildingOccupants(edict_t *building, edict_t *excluded_unit);

#define WC3_UNDEAD_BUILD_WORK_MS 1000 // ms from the site's start to the Acolyte's order reading 0 (1.29.2, joins2.j; it was Warsmash's 2267, #3273)
#define ID_SPIKED_BARRICADES_UPGRADE MAKEFOURCC('R', 'o', 's', 'p')
#define ID_SPIKED_BARRICADES_ABILITY MAKEFOURCC('A', 's', 'p', 'i')
#define WC3_DEFENSE_TYPES 8 // count; small, medium, large, fort, normal, hero, divine, none; bounds a researched type

uint8_t G_PlacementFlags(cstring_t list) {
    uint8_t flags = 0;
    cstring_t p = list;

    if (!list) return 0;
    while (*p) {
        char token[64];
        uint32_t n = 0;

        while (*p == ',' || *p == ' ' || *p == '\t') p++;
        while (*p && *p != ',' && n + 1 < sizeof(token)) {
            token[n++] = (char)tolower((unsigned char)*p++);
        }
        token[n] = '\0';
        while (*p && *p != ',') p++;
        if (*p == ',') p++;
        while (n && (token[n - 1] == ' ' || token[n - 1] == '\t')) token[--n] = '\0';

        if (!token[0] || !strcmp(token, "_")) continue;
        if (!strcmp(token, "unwalkable")) {
            flags |= WC3_PATH_UNWALKABLE;
        } else if (!strcmp(token, "unbuildable")) {
            flags |= WC3_PATH_UNBUILDABLE;
        } else if (!strcmp(token, "blighted")) {
            flags |= WC3_PATH_BLIGHTED;
        } else if (!strcmp(token, "unflyable")) {
            flags |= CM_PATHING_UNFLYABLE;
        } else if (!strcmp(token, "blockvision")) {
            flags |= WC3_PATH_BLOCKVISION;
        } else if (!strcmp(token, "unfloat")) {
            flags |= WC3_PATH_UNFLOAT;
        } else if (!strcmp(token, "unamph")) {
            flags |= WC3_PATH_UNAMPH;
        } else {
            /* TODO: decode the remaining Warcraft placement predicates from the
             * authoritative unit data instead of silently treating them as no-op. */
            fprintf(stderr, "G_PlacementFlags: unsupported placement type '%s'\n", token);
        }
    }
    return flags;
}

bool G_PlacementPathingPrevented(uint8_t pathing, uint8_t prevented, bool shallow_water) {
    uint8_t simple = prevented & (uint8_t)~(WC3_PATH_UNAMPH | WC3_PATH_NAGA_SHALLOW);

    /* Some shallow-water WPM cells carry UNBUILDABLE without the same
     * UNWALKABLE signature. Only an actual water surface can exempt Naga
     * placement from that authored/default bit. */
    if ((prevented & WC3_PATH_NAGA_SHALLOW) && shallow_water) {
        simple &= (uint8_t)~WC3_PATH_UNBUILDABLE;
    }
    if (pathing & simple) return true;
    return (prevented & WC3_PATH_UNAMPH) &&
           (pathing & CM_PATHING_UNWALKABLE) &&
           (pathing & CM_PATHING_UNSWIMMABLE);
}

bool G_PlacementPathingRequired(uint8_t pathing, uint8_t required) {
    uint8_t const simple = required & (uint8_t)~WC3_PATH_UNAMPH;
    if ((pathing & simple) != simple) return false;
    if (!(required & WC3_PATH_UNAMPH)) return true;
    return (pathing & CM_PATHING_UNWALKABLE) &&
           (pathing & CM_PATHING_UNSWIMMABLE);
}

uint32_t G_CsvToken(cstring_t list, uint32_t index, string_t out, uint32_t out_size) {
    uint32_t current = 0;
    cstring_t p = list;

    if (!out || !out_size) return 0;
    out[0] = '\0';
    if (!list) return 0;
    while (*p) {
        cstring_t start;
        uint32_t len;
        while (*p == ',' || *p == ' ' || *p == '\t') p++;
        start = p;
        while (*p && *p != ',') p++;
        len = (uint32_t)(p - start);
        while (len && (start[len - 1] == ' ' || start[len - 1] == '\t')) len--;
        if (current++ == index) {
            len = MIN(len, out_size - 1);
            memcpy(out, start, len);
            out[len] = '\0';
            return len;
        }
        if (*p == ',') p++;
    }
    return 0;
}

bool G_BuildAllEnabled(void) {
    return atoi(gi.CvarString("wc3_build_all", "0")) != 0;
}

static int32_t G_FindTechSlot(gameClient_t *client, uint32_t techid, bool create) {
    int32_t free_slot = -1;

    if (!client || !techid) return -1;
    FOR_LOOP(i, MAX_PLAYER_TECH_STATE) {
        if (client->tech[i].id == techid) return (int32_t)i;
        if (!client->tech[i].id && free_slot < 0) free_slot = (int32_t)i;
    }
    if (!create) return -1;
    if (free_slot < 0) {
        fprintf(stderr, "G_FindTechSlot: player %u tech state capacity %u exhausted for 0x%08x\n",
                (unsigned)client->ps.number, (unsigned)MAX_PLAYER_TECH_STATE, (unsigned)techid);
        return -1;
    }
    client->tech[free_slot].id = techid;
    client->tech[free_slot].max_allowed = -1;
    return free_slot;
}

bool G_UnitUsesUpgrade(edict_t const *unit, uint32_t upgrade_id) {
    char token[64];
    cstring_t upgrades;

    if (!unit || !unit->data.UnitBalance || !upgrade_id) return false;
    upgrades = unit->data.UnitBalance->upgrades;
    for (uint32_t i = 0; G_CsvToken(upgrades, i, token, sizeof(token)); i++) {
        if (strlen(token) == 4 && !memcmp(token, &upgrade_id, 4)) return true;
    }
    return false;
}

/* Moon Glaive is a weapon-profile upgrade, not a new attack ability: Huntresses
 * already bounce to one additional target before researching Remg. Only units
 * which opt in through Upgrades Used gain the extra bounce. Resolve ownership
 * at hit time for JASS technology changes, captures and save/load. */
int32_t G_MoonGlaiveResearchLevel(edict_t const *unit) {
    gameClient_t *owner;
    uint32_t const upgrade = MAKEFOURCC('R', 'e', 'm', 'g');
    if (!unit || !unit->inuse || !G_UnitUsesUpgrade(unit, upgrade)) return 0;
    owner = G_GetPlayerClientByNumber(unit->s.player);
    if (!owner || owner->ps.number != unit->s.player) return 0;
    return G_GetPlayerTechResearchedLevel(owner, upgrade);
}

/* Aline weapons on units listing Repb acquire piercing follow-through and
 * tree attacks when their owner researches Impaling Bolt / Vorpal Blades.
 * Look up current technology instead of caching it: campaign JASS, Charm and
 * save restoration can all change the owner/research while a unit is alive. */
int32_t G_ImpalingBoltResearchLevel(edict_t const *unit) {
    gameClient_t *owner;
    uint32_t const upgrade = MAKEFOURCC('R','e','p','b');
    if (!unit || !unit->inuse || !unit->unit_state || !G_UnitUsesUpgrade(unit, upgrade)) return 0;
    owner = G_GetPlayerClientByNumber(unit->s.player);
    return owner && owner->ps.number == unit->s.player ?
        G_GetPlayerTechResearchedLevel(owner, upgrade) : 0;
}

/* -1 means this is not a research-controlled barricade holder. In
 * particular, a custom unit with a directly granted Aspi and no Rosp entry
 * retains the standalone passive's authored damage values. Never cache the
 * owner's technology: JASS, owner transfer and save restoration can change it. */
int32_t G_SpikedBarricadesResearchLevel(edict_t const *unit) {
    gameClient_t *owner;

    if (!unit || !unit->inuse || !G_UnitIsStructure(unit) ||
        !G_UnitUsesUpgrade(unit, ID_SPIKED_BARRICADES_UPGRADE)) return -1;
    owner = G_GetPlayerClientByNumber(unit->s.player);
    if (!owner || owner->ps.number != unit->s.player) return 0;
    return G_GetPlayerTechResearchedLevel(owner, ID_SPIKED_BARRICADES_UPGRADE);
}

/* An explicit opt-in for the post-1.31 balance rules. Classic remains the
 * default even if a later patch's MPQ is loaded. Run with
 * +set wc3_spiked_barricades_modern 1 to select two-level modern rules. */
bool G_SpikedBarricadesModernEnabled(void) {
    return gi.CvarString && atoi(gi.CvarString("wc3_spiked_barricades_modern", "0")) != 0;
}

uint32_t G_GetUnitUpgradeForClass(edict_t const *unit, cstring_t wanted_class) {
    char token[64];
    cstring_t upgrades;

    if (!unit || !unit->data.UnitBalance || !wanted_class || !*wanted_class) return 0;
    upgrades = unit->data.UnitBalance->upgrades;
    for (uint32_t i = 0; G_CsvToken(upgrades, i, token, sizeof(token)); i++) {
        uint32_t upgrade_id;
        UpgradeData_t const *upgrade;

        if (strlen(token) != 4) continue;
        memcpy(&upgrade_id, token, sizeof(upgrade_id));
        upgrade = G_UpgradeData(upgrade_id);
        if (upgrade && upgrade->id == upgrade_id && upgrade->upgradeClass &&
            !strcasecmp(upgrade->upgradeClass, wanted_class)) {
            return upgrade_id;
        }
    }
    return 0;
}

static float G_UpgradeEffectValue(UpgradeData_t const *upgrade, uint32_t effect, int32_t level_value) {
    if (!upgrade || effect >= 4 || level_value <= 0) return 0.0f;
    return upgrade->effectBase[effect] + upgrade->effectMod[effect] * (float)(level_value - 1);
}

/* The owner's researched value of one effect over the unit's Upgrades Used: Base plus Mod per further level, from any
 * of the four slots. A nonzero code takes only the slots naming that rawcode (raud's ability); found is set when a
 * researched slot holds the effect at all, for effects with no number (rauv). */
static float G_UnitUpgradeEffectSum(edict_t const *unit, uint32_t effect, uint32_t code, bool *found) {
    gameClient_t *owner;
    char token[64];
    float bonus = 0.0f;

    if (!unit || !unit->data.UnitBalance || !effect || !(owner = G_GetPlayerClientByNumber(unit->s.player))) return 0.0f;
    for (uint32_t u = 0; G_CsvToken(unit->data.UnitBalance->upgrades, u, token, sizeof(token)); u++) {
        uint32_t upgrade_id;
        UpgradeData_t const *upgrade;
        int32_t level;
        if (strlen(token) != 4) continue;
        memcpy(&upgrade_id, token, sizeof(upgrade_id)); upgrade = G_UpgradeData(upgrade_id);
        level = G_GetPlayerTechResearchedLevel(owner, upgrade_id);
        if (!upgrade || upgrade->id != upgrade_id || level <= 0) continue;
        FOR_LOOP(i, 4) if (upgrade->effect[i] == effect && (!code || upgrade->effectCode[i] == code)) {
            bonus += G_UpgradeEffectValue(upgrade, i, level);
            if (found) *found = true;
        }
    }
    return bonus;
}

float G_UnitUpgradeEffectBonus(edict_t const *unit, uint32_t effect) {
    return G_UnitUpgradeEffectSum(unit, effect, 0, NULL);
}

float G_UnitUpgradeAbilityBonus(edict_t const *unit, uint32_t effect, uint32_t ability) {
    return ability ? G_UnitUpgradeEffectSum(unit, effect, ability, NULL) : 0.0f;
}

bool G_UnitHasUpgradeEffect(edict_t const *unit, uint32_t effect) {
    bool found = false;
    G_UnitUpgradeEffectSum(unit, effect, 0, &found);
    return found;
}

/* Command abilities such as Footman Defend are authored on the unit before
 * their research completes. UpgradeData rlev and the stock compatibility
 * table share this gate for command visibility and direct execution. */
static bool G_UnitAbilityResearchState(edict_t const *unit, uint32_t ability_id,
                                      bool *visible, uint32_t *research_id,
                                      int32_t *required_level) {
    gameClient_t *owner;
    bool researchable;

    if (visible) *visible = true;
    if (research_id) *research_id = 0;
    if (required_level) *required_level = 0;
    /* Skeletal Mastery is an rlev rank-up for Raise Dead, not an unlock. Keep the
     * level-one command usable from the start in TFT; Rusm raises it to level two. */
    if (unit && ability_id == MAKEFOURCC('A','r','a','i') &&
        gi.CvarString && atoi(gi.CvarString("fs_expansion", "0")) != 0 &&
        G_ActorHasSkill(unit, "Arai")) return true;
    /* Storm Crow's Faerie Fire alias (Afa2) is gated by TFT Mark of the Talon (Reec)
     * on units using Reec or stock edtm; other synthetic/custom rows follow checkDep. */
    if (unit && ability_id == MAKEFOURCC('A','f','a','2') &&
        (unit->class_id == MAKEFOURCC('e','d','t','m') || G_UnitUsesUpgrade(unit, MAKEFOURCC('R','e','e','c')))) {
        bool const expansion = gi.CvarString && atoi(gi.CvarString("fs_expansion", "0")) != 0;
        gameClient_t *crow_owner;
        int32_t maximum;
        if (!expansion) {
            if (visible) *visible = false;
            return false;
        }
        if (research_id) *research_id = MAKEFOURCC('R','e','e','c');
        if (required_level) *required_level = 1;
        crow_owner = G_GetPlayerClientByNumber(unit->s.player);
        if (!crow_owner || crow_owner->ps.number != unit->s.player) return false;
        maximum = G_GetPlayerTechMaxAllowed(crow_owner, MAKEFOURCC('R','e','e','c'));
        researchable = maximum < 0 || maximum >= 1;
        if (visible) *visible = researchable;
        return researchable && G_GetPlayerTechResearchedLevel(
            crow_owner, MAKEFOURCC('R','e','e','c')) >= 1;
    }
    /* Mark of the Claw is a TFT-only permission for Bear Form to retain
     * Roar. The transformed edcm row does not list Reeb in UnitBalance, and
     * gating Aroa globally would incorrectly remove the Druid's normal-form
     * starting spell. */
    if (unit && unit->class_id == MAKEFOURCC('e','d','c','m') &&
        ability_id == MAKEFOURCC('A','r','o','a')) {
        bool const expansion = gi.CvarString && atoi(gi.CvarString("fs_expansion", "0")) != 0;
        gameClient_t *bear_owner;
        int32_t maximum;
        if (!expansion) {
            if (visible) *visible = false;
            return false;
        }
        if (research_id) *research_id = MAKEFOURCC('R','e','e','b');
        if (required_level) *required_level = 1;
        bear_owner = G_GetPlayerClientByNumber(unit->s.player);
        if (!bear_owner || bear_owner->ps.number != unit->s.player) return false;
        maximum = G_GetPlayerTechMaxAllowed(bear_owner, MAKEFOURCC('R','e','e','b'));
        researchable = maximum < 0 || maximum >= 1;
        if (visible) *visible = researchable;
        return researchable && G_GetPlayerTechResearchedLevel(
            bear_owner, MAKEFOURCC('R','e','e','b')) >= 1;
    }
    /* Crypt Fiend Burrow (Abur) is a TFT-only command unlocked by Rubu on Fiends
     * and custom w3u copies listing Rubu. */
    if (unit && ability_id == MAKEFOURCC('A','b','u','r') &&
        (unit->class_id == MAKEFOURCC('u','c','r','y') || unit->class_id == MAKEFOURCC('u','c','r','m') ||
         G_UnitUsesUpgrade(unit, MAKEFOURCC('R','u','b','u')))) {
        bool const expansion = gi.CvarString && atoi(gi.CvarString("fs_expansion", "0")) != 0;
        gameClient_t *fiend_owner;
        int32_t maximum;
        if (!expansion) {
            if (visible) *visible = false;
            return false;
        }
        if (research_id) *research_id = MAKEFOURCC('R','u','b','u');
        if (required_level) *required_level = 1;
        fiend_owner = G_GetPlayerClientByNumber(unit->s.player);
        if (!fiend_owner || fiend_owner->ps.number != unit->s.player) return false;
        maximum = G_GetPlayerTechMaxAllowed(fiend_owner, MAKEFOURCC('R','u','b','u'));
        researchable = maximum < 0 || maximum >= 1;
        if (visible) *visible = researchable;
        return researchable && G_GetPlayerTechResearchedLevel(
            fiend_owner, MAKEFOURCC('R','u','b','u')) >= 1;
    }
    /* Spirit Walker training (Rowt) owns Adcn/Adch/Aast admission on Spirit Walkers
     * and custom w3u copies listing Rowt. */
    if (unit && (unit->class_id == MAKEFOURCC('o','s','p','m') ||
                 unit->class_id == MAKEFOURCC('o','s','p','w') ||
                 G_UnitUsesUpgrade(unit, MAKEFOURCC('R','o','w','t'))) &&
        (ability_id == MAKEFOURCC('A','d','c','n') ||
         ability_id == MAKEFOURCC('A','d','c','h') ||
         ability_id == MAKEFOURCC('A','a','s','t'))) {
        uint32_t const upgrade = MAKEFOURCC('R','o','w','t');
        int32_t const rank = ability_id == MAKEFOURCC('A','a','s','t') ? 2 : 1;
        int32_t maximum;
        if (research_id) *research_id = upgrade;
        if (required_level) *required_level = rank;
        owner = G_GetPlayerClientByNumber(unit->s.player);
        if (!owner || owner->ps.number != unit->s.player) return false;
        maximum = G_GetPlayerTechMaxAllowed(owner, upgrade);
        researchable = maximum < 0 || maximum >= rank;
        if (visible) *visible = researchable;
        return researchable && G_GetPlayerTechResearchedLevel(owner, upgrade) >= rank;
    }
    /* Exhume Corpses is a Meat Wagon passive unlocked by Ruex. The stock
     * Wagon upgrade list does not include Ruex, so resolve this research
     * directly instead of letting the passive run as soon as Aexh is present. */
    if (ability_id == MAKEFOURCC('A','e','x','h')) {
        int32_t maximum;
        if (!unit) {
            if (visible) *visible = false;
            return false;
        }
        if (research_id) *research_id = MAKEFOURCC('R','u','e','x');
        if (required_level) *required_level = 1;
        owner = G_GetPlayerClientByNumber(unit->s.player);
        if (!owner || owner->ps.number != unit->s.player) return false;
        maximum = G_GetPlayerTechMaxAllowed(owner, MAKEFOURCC('R','u','e','x'));
        researchable = maximum < 0 || maximum >= 1;
        if (visible) *visible = researchable;
        return researchable && G_GetPlayerTechResearchedLevel(
            owner, MAKEFOURCC('R','u','e','x')) >= 1;
    }
    /* Burning Oil (Abof) is gated in TFT through Robf on Demolishers and custom w3u
     * copies listing Robf; other rows follow authored checkDep / Requires. */
    if (unit && ability_id == MAKEFOURCC('A','b','o','f') &&
        G_UnitUsesUpgrade(unit, MAKEFOURCC('R','o','b','f'))) {
        static uint32_t const research = MAKEFOURCC('R','o','b','f');
        bool const expansion = gi.CvarString && atoi(gi.CvarString("fs_expansion", "0")) != 0;
        gameClient_t *owner;
        int32_t maximum;
        if (!expansion) {
            if (visible) *visible = false;
            return false;
        }
        if (research_id) *research_id = research;
        if (required_level) *required_level = 1;
        owner = G_GetPlayerClientByNumber(unit->s.player);
        if (!owner || owner->ps.number != unit->s.player) return false;
        maximum = G_GetPlayerTechMaxAllowed(owner, research);
        researchable = maximum < 0 || maximum >= 1;
        if (visible) *visible = researchable;
        return researchable && G_GetPlayerTechResearchedLevel(owner, research) >= 1;
    }
    /* Hardened/Resistant Skin stock aliases (Assk/Arsk) honor Rehs/Rers when
     * the unit lists that upgrade, even in fixtures without profile Requires. */
    if (unit && (ability_id == MAKEFOURCC('A', 's', 's', 'k') ||
                 ability_id == MAKEFOURCC('A', 'r', 's', 'k')) &&
        G_UnitUsesUpgrade(unit, ability_id == MAKEFOURCC('A', 's', 's', 'k') ?
            MAKEFOURCC('R', 'e', 'h', 's') : MAKEFOURCC('R', 'e', 'r', 's'))) {
        uint32_t const upgrade_id = ability_id == MAKEFOURCC('A', 's', 's', 'k') ?
            MAKEFOURCC('R', 'e', 'h', 's') : MAKEFOURCC('R', 'e', 'r', 's');
        int32_t const required = 1;
        owner = G_GetPlayerClientByNumber(unit->s.player);
        if (research_id) *research_id = upgrade_id;
        if (required_level) *required_level = required;
        if (!owner || owner->ps.number != unit->s.player) return false;
        bool const eligible = G_UnitUsesUpgrade(unit, upgrade_id);
        if (visible) *visible = eligible;
        return eligible && G_GetPlayerTechResearchedLevel(owner, upgrade_id) >= required;
    }
    return G_UnitAuthoredAbilityResearch(unit, ability_id, visible, research_id, required_level);
}

bool G_UnitAbilityResearchAvailable(edict_t const *unit, uint32_t ability_id) {
    return G_UnitAbilityResearchState(unit, ability_id, NULL, NULL, NULL);
}

bool G_UnitAbilityResearchVisible(edict_t const *unit, uint32_t ability_id) {
    bool visible;
    G_UnitAbilityResearchState(unit, ability_id, &visible, NULL, NULL);
    return visible;
}

bool G_UnitAbilityResearchRequirement(edict_t const *unit, uint32_t ability_id,
                                      uint32_t *research_id, int32_t *required_level) {
    G_UnitAbilityResearchState(unit, ability_id, NULL, research_id, required_level);
    return research_id && *research_id != 0;
}

/* renw ("Enable Weapons") was not read at all: Flying Machine Bombs (Rhgb) and Corrosive Breath (Recb) completed and
 * the unit kept its type's weapsOn. The value is a weapsOn mask with a Base and no Mod (attackBits, 0..3) that
 * replaces the type's own while researched; S_UnitAttackSlotEnabled reads it. A map's w3q may hold any number, so
 * only the two attack bits are kept. */
static void G_SetResearchedWeapons(edict_t *unit, float base, int32_t level) {
    unit->unit_state->weaps_on = level > 0 ? WC3_WEAPS_ON_SET | ((uint32_t)(int32_t)base & 3u) : 0;
}

/* rart ("Armor Type") was not read at all: Reinforced Defenses (Rorb) completed and Burrows and Watch Towers stayed
 * Heavy, so Siege dealt 1.00 instead of 1.50 and Piercing 1.00 instead of 0.35. The value has a Base and no Mod
 * (defenseTypeInt) and is added to the unit's defense index: Rorb stores 1, its three users are all `large` (2) and
 * its tooltip says Fortified (3). The World Editor's own list reads that 1 as "Medium", which no stock row agrees
 * with. Returns whether the type changed.
 * TODO: only large + 1 is confirmed by retail data; what 1.29.2 does with a sum past either end of the order has not
 * been measured, so it is held to the order here and said. */
static bool G_StepDefenseType(edict_t *unit, int32_t steps) {
    int32_t const def = (int32_t)unit->unit_state->defense_type + steps;
    if (def < 0 || def >= WC3_DEFENSE_TYPES)
        fprintf(stderr, "rart: %.4s defense type %d held to the order\n", (char const *)&unit->class_id, def);
    unit->unit_state->defense_type = (uint32_t)MAX(0, MIN(WC3_DEFENSE_TYPES - 1, def));
    return steps != 0;
}

static void G_ApplyUpgradeLevelDelta(edict_t *unit, UpgradeData_t const *upgrade,
                                     int32_t old_level, int32_t new_level) {
    bool changed = false;

    if (!unit || !upgrade || old_level == new_level || !G_UnitUsesUpgrade(unit, upgrade->id)) return;

    FOR_LOOP(i, 4) {
        uint32_t const effect = upgrade->effect[i];
        if (!effect) continue;
        if (effect == ID_UPGRADE_EFFECT_ATTACK_DAMAGE) {
            int32_t const old_value = (int32_t)G_UpgradeEffectValue(upgrade, i, old_level);
            int32_t const new_value = (int32_t)G_UpgradeEffectValue(upgrade, i, new_level);
            int32_t const delta = new_value - old_value;

            if (delta && (unit->unit_state->attack1.numberOfDice || unit->unit_state->attack2.numberOfDice)) {
                G_ApplyPermanentAttackDamageBonus(unit, (float)delta);
                changed = true;
            }
        } else if (effect == ID_UPGRADE_EFFECT_ATTACK_DICE) {
            int32_t const old_value = (int32_t)G_UpgradeEffectValue(upgrade, i, old_level);
            int32_t const new_value = (int32_t)G_UpgradeEffectValue(upgrade, i, new_level);
            int32_t const delta = new_value - old_value;

            if (delta && unit->unit_state->attack1.numberOfDice) {
                unit->unit_state->attack1.numberOfDice = MAX(0, (int32_t)unit->unit_state->attack1.numberOfDice + delta);
                changed = true;
            }
            if (delta && unit->unit_state->attack2.numberOfDice) {
                unit->unit_state->attack2.numberOfDice = MAX(0, (int32_t)unit->unit_state->attack2.numberOfDice + delta);
                changed = true;
            }
        } else if (effect == ID_UPGRADE_EFFECT_ATTACK_RANGE) {
            float const delta = G_UpgradeEffectValue(upgrade, i, new_level) -
                                G_UpgradeEffectValue(upgrade, i, old_level);
            if (delta != 0.0f && unit->unit_state->attack1.numberOfDice) {
                unit->unit_state->attack1.range = MAX(0.0f, unit->unit_state->attack1.range + delta);
                changed = true;
            }
            if (delta != 0.0f && unit->unit_state->attack2.numberOfDice) {
                unit->unit_state->attack2.range = MAX(0.0f, unit->unit_state->attack2.range + delta);
                changed = true;
            }
        } else if (effect == ID_UPGRADE_EFFECT_ARMOR) {
            float const delta = unit->data.UnitBalance->armorPerUpgrade * (float)(new_level - old_level);
            if (delta != 0.0f) {
                G_ApplyPermanentArmorBonus(unit, delta);
                changed = true;
            }
        } else if (effect == ID_UPGRADE_EFFECT_MOVE_SPEED || effect == ID_UPGRADE_EFFECT_MOVE_PERCENT) {
            float old_value = G_UpgradeEffectValue(upgrade, i, old_level);
            float new_value = G_UpgradeEffectValue(upgrade, i, new_level);
            /* rmov is a rounded fraction of authored BASE speed, not a
             * percentage of the current speed (which can contain other tech). */
            if (effect == ID_UPGRADE_EFFECT_MOVE_PERCENT) {
                float const base_speed = unit->data.UnitBalance->speed;
                old_value = roundf(base_speed * old_value);
                new_value = roundf(base_speed * new_value);
            } else {
                /* rmvx's authored base/mod fields are integer world units. */
                old_value = (float)(int32_t)old_value;
                new_value = (float)(int32_t)new_value;
            }
            if (new_value != old_value) {
                unit->unitinfo.MoveSpeed += new_value - old_value;
                changed = true;
            }
        } else if (effect == ID_UPGRADE_EFFECT_HIT_POINTS || effect == ID_UPGRADE_EFFECT_HIT_POINT_PERCENT) {
            /* rhpo (Imbued Masonry, Glyph of Fortification) is a share of the type's own hit points, as rmov is of
             * its speed; it was ignored before, so X Hero Siege's castle kept 10000 of its 19000. Either takes the
             * owner's handicap when it applies, rounded: 1.29.2 gives an Arcane Vault 49 of 48.5 at 100%, 24 at 50%,
             * and a Knight 75 of Animal War Training's 150 at 50%; whole hit points used to be added at any handicap.
             * TODO: a level taken back after SetPlayerHandicap removes its share at the new handicap; retail is not
             * measured there. */
            float const scale = effect == ID_UPGRADE_EFFECT_HIT_POINT_PERCENT ? unit->data.UnitBalance->maxHealth : 1.0f;
            float const delta = G_HandicapLife(unit, scale * (G_UpgradeEffectValue(upgrade, i, new_level) - G_UpgradeEffectValue(upgrade, i, old_level)));
            if (delta != 0.0f) {
                G_ApplyPermanentMaxHealthBonus(unit, delta);
                changed = true;
            }
        } else if (effect == ID_UPGRADE_EFFECT_HEALTH_REGEN) {
            unit->unit_state->health_regen_bonus += G_UpgradeEffectValue(upgrade, i, new_level) -
                                                   G_UpgradeEffectValue(upgrade, i, old_level);
            changed = true;
        } else if (effect == ID_UPGRADE_EFFECT_SPELL_LEVEL) {
            uint32_t const ability_id = upgrade->effectCode[i];
            /* Warsmash's rlev contract sets the affected ability to
             * researched-level + 1; removing the tech returns it to level 1.
             * The base/mod numeric columns are not part of this effect. */
            /* Aspi's first active rank is Rosp level 1, not level 2.
             * The zero-tech holder stays dormant through the research gate. */
            int32_t const rank = upgrade->id == ID_SPIKED_BARRICADES_UPGRADE &&
                                 ability_id == ID_SPIKED_BARRICADES_ABILITY
                                 ? MAX(1, new_level) : (new_level > 0 ? new_level + 1 : 1);
            if (ability_id && G_UnitAbilityLevel(unit, ability_id) &&
                G_UnitSetAbilityLevel(unit, ability_id, rank)) {
                changed = true;
            }
        } else if (effect == ID_UPGRADE_EFFECT_MAX_MANA) {
            float const delta = G_UpgradeEffectValue(upgrade, i, new_level) -
                                G_UpgradeEffectValue(upgrade, i, old_level);
            if (delta != 0.0f) {
                if (G_UnitIsHero(unit)) G_RecomputeHeroStats(unit);
                else {
                    bool const excess = unit->mana.value > unit->mana.max_value;
                    unit->mana.max_value = MAX(0.0f, unit->mana.max_value + delta);
                    /* Research that changes the cap retains a prior Siphon overcharge. */
                    float const cap = unit->mana.max_value * (excess ? WC3_MANA_OVERCHARGE_LIMIT : 1.0f);
                    unit->mana.value = MAX(0.0f, MIN(cap, unit->mana.value + delta));
                }
                changed = true;
            }
        } else if (effect == ID_UPGRADE_EFFECT_MANA_REGEN) {
            unit->unit_state->mana_regen_bonus += G_UpgradeEffectValue(upgrade, i, new_level) -
                                      G_UpgradeEffectValue(upgrade, i, old_level);
            changed = true;
        } else if (effect == ID_UPGRADE_EFFECT_ENABLE_WEAPONS) {
            G_SetResearchedWeapons(unit, upgrade->effectBase[i], new_level);
            changed = true;
        } else if (effect == ID_UPGRADE_EFFECT_ARMOR_TYPE)
            changed |= G_StepDefenseType(unit, (int32_t)upgrade->effectBase[i] * ((new_level > 0) - (old_level > 0)));
    }
    if (changed) G_InvalidateUnitInfoPanel(unit);
}

static void G_ApplyTechLevelToOwnedUnits(gameClient_t *client, uint32_t techid,
                                         int32_t old_level, int32_t new_level) {
    static uint32_t const magic_sentry_upgrade = MAKEFOURCC('R', 'h', 's', 'e');
    static uint32_t const magic_sentry_ability = MAKEFOURCC('A', 'd', 't', 's');
    UpgradeData_t const *upgrade;
    uint32_t player;

    if (!client || !techid || old_level == new_level) return;
    /* Backpack availability is a player-tech property, not a UnitBalance
     * stat delta. Update selected inventory panels even if the upgrade has no
     * UpgradeData effect or was granted directly by campaign JASS. */
    G_RefreshInventoryAfterTechChange(client, techid);
    upgrade = G_UpgradeData(techid);
    if (!upgrade || upgrade->id != techid) return;
    player = client->ps.number;
    /* Stock rtmA upgrade rows pair a positive source-unit count with a
     * negative destination-unit count. On completion, replace existing
     * eligible source units in place using that authored pair. */
    if (old_level <= 0 && new_level > 0) {
        uint32_t source_id = 0, target_id = 0;
        FOR_LOOP(i, 4) {
            float const value = G_UpgradeEffectValue(upgrade, i, new_level);
            if (upgrade->effect[i] != ID_UPGRADE_EFFECT_UNIT_TRANSFORM || !upgrade->effectCode[i]) continue;
            if (value > 0.0f) source_id = upgrade->effectCode[i];
            else if (value < 0.0f) target_id = upgrade->effectCode[i];
        }
        if (source_id && target_id) {
            FILTER_EDICTS(unit, unit->inuse && !(unit->svflags & SVF_OWNER_ONLY) && unit->s.player == player &&
                          unit->class_id == source_id && G_UnitUsesUpgrade(unit, techid)) {
                G_TransformUnitType(unit, target_id);
            }
        }
    }
    FILTER_EDICTS(unit, unit->inuse && !(unit->svflags & SVF_OWNER_ONLY) &&
                  unit->s.player == player && unit->data.UnitBalance) {
        G_ApplyUpgradeLevelDelta(unit, upgrade, old_level, new_level);
        if (techid == magic_sentry_upgrade && G_UnitAbilityLevel(unit, magic_sentry_ability))
            S_UpdateMagicSentryPresentation(unit);
    }
    S_ResearchAutocasts(player, techid, old_level, new_level);
}

/* Captures must replace the old owner's research with the new owner's
 * researched level. Reuse the ordinary deltas for all authored effects. */
void G_RebasePlayerUpgradesOnUnit(edict_t *unit, gameClient_t *old_owner,
                                  gameClient_t *new_owner) {
    char token[64];
    cstring_t upgrades;

    if (!unit || !unit->data.UnitBalance) return;
    upgrades = unit->data.UnitBalance->upgrades;
    for (uint32_t i = 0; G_CsvToken(upgrades, i, token, sizeof(token)); i++) {
        uint32_t id;
        UpgradeData_t const *upgrade;
        int32_t old_level, new_level;

        if (strlen(token) != 4) continue;
        memcpy(&id, token, sizeof(id));
        upgrade = G_UpgradeData(id);
        if (!upgrade || upgrade->id != id) continue;
        old_level = old_owner ? G_GetPlayerTechResearchedLevel(old_owner, id) : 0;
        new_level = new_owner ? G_GetPlayerTechResearchedLevel(new_owner, id) : 0;
        G_ApplyUpgradeLevelDelta(unit, upgrade, old_level, new_level);
    }
}

void G_ApplyPlayerUpgradesToUnit(edict_t *unit) {
    gameClient_t *client;
    char token[64];
    cstring_t upgrades;

    float max, share;

    if (!unit || !unit->data.UnitBalance) return;
    client = G_GetPlayerClientByNumber(unit->s.player);
    if (!client || client->ps.number != unit->s.player) return;
    max = unit->mana.max_value, share = max > 0.0f ? unit->mana.value / max : 0.0f;
    upgrades = unit->data.UnitBalance->upgrades;
    for (uint32_t i = 0; G_CsvToken(upgrades, i, token, sizeof(token)); i++) {
        uint32_t upgrade_id;
        UpgradeData_t const *upgrade;
        int32_t level_value;

        if (strlen(token) != 4) continue;
        memcpy(&upgrade_id, token, sizeof(upgrade_id));
        upgrade = G_UpgradeData(upgrade_id);
        level_value = G_GetPlayerTechResearchedLevel(client, upgrade_id);
        if (upgrade && upgrade->id == upgrade_id && level_value > 0) {
            G_ApplyUpgradeLevelDelta(unit, upgrade, 0, level_value);
        }
    }
    /* Fix (#1757): a new unit starts with its mana0 share of the trained pool; 1.29.2 gave a Witch Doctor made after
     * Adept Training 75 x 400 / 200. The rmnx delta was added to the start (75 + 200). */
    if (max > 0.0f && unit->mana.max_value != max) unit->mana.value = share * unit->mana.max_value;
}

void G_SetPlayerTechMaxAllowed(gameClient_t *client, uint32_t techid, int32_t maximum) {
    int32_t slot;
    /* The default (-1/unlimited) needs no entry; allocating one per default
     * write exhausts the table before genuine restrictions (NightElfX02 uses
     * 137 distinct techs) can fit. */
    if (maximum < 0 && G_FindTechSlot(client, techid, false) < 0) return;
    slot = G_FindTechSlot(client, techid, true);
    if (slot < 0) return;
    client->tech[slot].max_allowed = maximum < 0 ? -1 : maximum;
    G_InvalidateCommands(client);
}

int32_t G_GetPlayerTechMaxAllowed(gameClient_t *client, uint32_t techid) {
    int32_t slot = G_FindTechSlot(client, techid, false);
    return slot < 0 ? -1 : client->tech[slot].max_allowed;
}

void G_SetPlayerTechResearched(gameClient_t *client, uint32_t techid, int32_t level_value) {
    int32_t slot;
    int32_t old_level;
    int32_t new_level;

    /* Researched 0 is the default; do not burn a slot recording it. */
    if (MAX(0, level_value) == 0 && G_FindTechSlot(client, techid, false) < 0) return;
    slot = G_FindTechSlot(client, techid, true);
    if (slot < 0) return;
    old_level = MAX(0, client->tech[slot].researched);
    new_level = MAX(0, level_value);
    client->tech[slot].researched = new_level;
    G_ApplyTechLevelToOwnedUnits(client, techid, old_level, new_level);
    G_InvalidateCommands(client);
}

void G_AddPlayerTechResearched(gameClient_t *client, uint32_t techid, int32_t levels) {
    int32_t slot;
    int32_t old_level;
    int32_t new_level;

    if (!levels) return;
    slot = G_FindTechSlot(client, techid, false);
    old_level = slot < 0 ? 0 : MAX(0, client->tech[slot].researched);
    new_level = MAX(0, old_level + levels);
    if (new_level == 0) {
        /* Returning to the default of 0; clear the slot without allocating. */
        if (slot >= 0) {
            client->tech[slot].researched = 0;
            G_ApplyTechLevelToOwnedUnits(client, techid, old_level, 0);
            G_InvalidateCommands(client);
        }
        return;
    }
    slot = G_FindTechSlot(client, techid, true);
    if (slot < 0) return;
    old_level = MAX(0, client->tech[slot].researched);
    new_level = MAX(0, old_level + levels);
    client->tech[slot].researched = new_level;
    G_ApplyTechLevelToOwnedUnits(client, techid, old_level, new_level);
    G_InvalidateCommands(client);
}

int32_t G_GetPlayerTechResearchedLevel(gameClient_t *client, uint32_t techid) {
    int32_t slot = G_FindTechSlot(client, techid, false);
    return slot < 0 ? 0 : MAX(0, client->tech[slot].researched);
}

int32_t G_GetPlayerTechInProgress(gameClient_t *client, uint32_t techid) {
    int32_t slot = G_FindTechSlot(client, techid, false);
    return slot < 0 ? 0 : MAX(0, client->tech[slot].in_progress);
}

void G_AddPlayerTechInProgress(gameClient_t *client, uint32_t techid, int32_t levels) {
    int32_t slot = G_FindTechSlot(client, techid, false);
    int32_t in_progress = slot < 0 ? 0 : MAX(0, client->tech[slot].in_progress);
    int32_t new_level = MAX(0, in_progress + levels);
    if (new_level == 0) {
        /* Returning to the default of 0; clear the existing slot without allocating. */
        if (slot >= 0) { client->tech[slot].in_progress = 0; G_InvalidateCommands(client); }
        return;
    }
    slot = G_FindTechSlot(client, techid, true);
    if (slot < 0) return;
    client->tech[slot].in_progress = new_level;
    G_InvalidateCommands(client);
}

int32_t G_UpgradeGoldCost(uint32_t upgrade_id, int32_t level_value) {
    UpgradeData_t const *upgrade = G_UpgradeData(upgrade_id);
    if (!upgrade || upgrade->id != upgrade_id || level_value <= 0) return 0;
    return MAX(0, upgrade->goldBase + upgrade->goldMod * (level_value - 1));
}

int32_t G_UpgradeLumberCost(uint32_t upgrade_id, int32_t level_value) {
    UpgradeData_t const *upgrade = G_UpgradeData(upgrade_id);
    if (!upgrade || upgrade->id != upgrade_id || level_value <= 0) return 0;
    if (upgrade_id == ID_SPIKED_BARRICADES_UPGRADE && G_SpikedBarricadesModernEnabled()) {
        /* Modern level 2 costs 100 lumber, versus classic's 175. */
        return level_value == 1 ? 75 : 100;
    }
    return MAX(0, upgrade->lumberBase + upgrade->lumberMod * (level_value - 1));
}

float G_UpgradeResearchTime(uint32_t upgrade_id, int32_t level_value) {
    UpgradeData_t const *upgrade = G_UpgradeData(upgrade_id);
    if (!upgrade || upgrade->id != upgrade_id || level_value <= 0) return 0.0f;
    return (float)MAX(0, upgrade->timeBase + upgrade->timeMod * (level_value - 1));
}

/* Map morphed hero unit forms back to their base hero type so 1-per-type caps still hold while morphed. */
static uint32_t G_HeroCanonicalType(uint32_t class_id) {
    switch (class_id) {
    case MAKEFOURCC('E','d','m','m'): return MAKEFOURCC('E','d','e','m');
    case MAKEFOURCC('N','r','o','b'): return MAKEFOURCC('N','t','i','n');
    case MAKEFOURCC('N','a','l','m'):
    case MAKEFOURCC('N','a','l','2'):
    case MAKEFOURCC('N','a','l','3'): return MAKEFOURCC('N','a','l','c');
    default: return class_id;
    }
}

int32_t G_GetPlayerTechCountValue(gameClient_t *client, uint32_t techid) {
    int32_t count = G_GetPlayerTechResearchedLevel(client, techid);
    uint32_t player;

    if (!client || !techid) return 0;
    player = client->ps.number;
    /* A dead Hero still consumes its techtree/hero-limit slot. Revival restores
     * the same object and must not make a second unlock available. Illusions
     * never count toward techtree/hero-type limits; morphed hero forms count as
     * their base hero type. */
    FILTER_EDICTS(ent, ent->inuse && !(ent->svflags & SVF_OWNER_ONLY) && !(ent->aiflags & AI_ILLUSION) &&
                         (ent->class_id == techid || G_HeroCanonicalType(ent->class_id) == techid) &&
                         ent->s.player == player &&
                         (!(ent->svflags & SVF_DEADMONSTER) || G_UnitIsHero(ent))) {
        count++;
    }
    return count;
}

static bool G_ProducerContains(cstring_t list, uint32_t type_id) {
    char token[64];

    if (!list || !type_id) return false;
    for (uint32_t i = 0; G_CsvToken(list, i, token, sizeof(token)); i++) {
        if (strlen(token) == 4 && !memcmp(token, &type_id, 4)) return true;
    }
    return false;
}

bool G_WorkerCanBuild(edict_t *worker, uint32_t building_id) {
    return worker && worker->data.UnitProfile && !G_ActorSkillRemoved(worker, MAKEFOURCC('A', 'N', 'b', 'u')) &&
        G_ProducerContains(worker->data.UnitProfile->builds, building_id);
}

bool G_ProducerCanTrain(edict_t *producer, uint32_t unit_id) {
    return producer && (!S_AncientHasRootAbility(producer) || S_AncientIsRooted(producer)) && producer->data.UnitProfile &&
        G_ProducerContains(producer->data.UnitProfile->trains, unit_id);
}

bool G_ProducerCanResearch(edict_t *producer, uint32_t upgrade_id) {
    return producer && (!S_AncientHasRootAbility(producer) || S_AncientIsRooted(producer)) && producer->data.UnitProfile &&
        G_ProducerContains(producer->data.UnitProfile->researches, upgrade_id);
}

/* "Upgrades To" takes any unit type, building or not, on any unit: 1.29.2 shows Legion TD's Race Picker, a unit,
 * its Upgrade= list of builder units and turns it into the one clicked. A unit type is what has a model in UnitUI;
 * an upgrade (research) id has none. Only building targets were accepted before, leaving its command card empty. */
static bool G_IsUpgradeTargetType(uint32_t unit_id) { return unit_id && G_UnitUI(unit_id)->modelFile; }

bool G_ProducerCanUpgrade(edict_t *producer, uint32_t unit_id) {
    return producer && producer->data.UnitProfile &&
        (!S_AncientHasRootAbility(producer) || S_AncientIsRooted(producer)) &&
        G_IsUpgradeTargetType(unit_id) &&
        G_ProducerContains(producer->data.UnitProfile->upgrade, unit_id);
}

/* The research record's upgrade holds a unit type during an in-place upgrade and an upgrade id during research. */
bool G_BuildingUpgradeActive(edict_t const *building) {
    research_t *study = G_GetResearch(building);
    return building && building->inuse && study && !G_UnitHasFlag(building, UNIT_FLAG_TRAINING) &&
        G_IsUpgradeTargetType(study->upgrade);
}

bool G_BuildingIsUnsummoning(edict_t const *building) {
    return building && building->inuse &&
        G_UnitStatusLevel(building, MAKEFOURCC('B', 'u', 'n', 's')) != 0;
}

static bool G_RelativeBuildingUpgradeCosts(void) {
    cstring_t value = Stb_IniCacheFind(&game.config.misc, "Misc", "RelativeUpgradeCost");
    /* Warsmash treats zero as the relative-cost mode. Missing Misc data follows
     * the same default so stock total unit costs do not get charged twice. */
    return !value || !*value || atoi(value) == 0;
}

void G_GetBuildingUpgradeCosts(buildingUpgradeCostParams_t const *params) {
    UnitBalance_t const *from = params && params->building ? params->building->data.UnitBalance : NULL;
    UnitBalance_t const *to = params ? G_UnitBalance(params->unit_id) : NULL;
    int32_t relative_gold = to ? MAX(0, to->goldCost) : 0;
    int32_t relative_lumber = to ? MAX(0, to->lumberCost) : 0;
    int32_t food_delta = to ? MAX(0, to->foodUsed) : 0;

    if (from) {
        if (G_RelativeBuildingUpgradeCosts()) {
            relative_gold -= MAX(0, from->goldCost);
            relative_lumber -= MAX(0, from->lumberCost);
        }
        food_delta -= MAX(0, from->foodUsed);
    }
    if (params && params->gold) *params->gold = MAX(0, relative_gold);
    if (params && params->lumber) *params->lumber = MAX(0, relative_lumber);
    if (params && params->food) *params->food = MAX(0, food_delta);
}

static int32_t G_RequirementAmount(cstring_t amounts, uint32_t index) {
    char amount[32];
    int32_t value = 1;

    if (!amounts || !G_CsvToken(amounts, index, amount, sizeof(amount))) return 1;
    if (sscanf(amount, "%d", &value) != 1) {
        fprintf(stderr, "G_RequirementAmount: invalid Requiresamount token '%s' at index %u\n",
                amount, (unsigned)index);
        return 1;
    }
    return MAX(1, value);
}

/* Count the owner's completed real heroes for tiered WC3 requirements. Dead
 * heroes still occupy a hero tier; queued training entities and illusions do not. */
static uint32_t G_PlayerHeroCount(gameClient_t *client) {
    uint32_t count = 0;

    if (!client) return 0;
    FILTER_EDICTS(ent, ent->inuse && !(ent->svflags & SVF_OWNER_ONLY) && ent->data.UnitBalance &&
                         ent->s.player == client->ps.number &&
                         !G_UnitHasFlag(ent, UNIT_FLAG_TRAINING) && G_UnitIsHero(ent) && !(ent->aiflags & AI_ILLUSION)) count++;
    return count;
}

bool G_UnitTypeIsHero(uint32_t type_id) { return G_UnitBalanceIsHero(type_id, G_UnitBalance(type_id)); }

/* Retail's "free hero" token (Blizzard.j gives each melee player bj_MELEE_STARTING_HERO_TOKENS = 1): while a player
 * holds one, a hero trained at an altar or hired at a Tavern is paid for with it instead of gold and lumber. The
 * availability check, the payment, the cancel refund and the tooltip all ask here, so they cannot disagree. Food is
 * still used, and reviving a hero is never paid with a token. */
bool G_HeroTokenPays(player_t const *player, uint32_t type_id) {
    return player && player->stats[PLAYERSTATE_RESOURCE_HERO_TOKENS] && G_UnitTypeIsHero(type_id);
}

static bool G_TypeListed(uint32_t const *types, uint32_t count, uint32_t id) {
    FOR_LOOP(i, count) if (types[i] == id) return true;
    return false;
}

/* Warcraft prerequisite checks treat an in-place upgraded structure as also satisfying requirements on its
 * predecessor: a Keep satisfies a Town Hall requirement, a Castle both. The types that satisfy techid are techid and
 * every type it upgrades into through UnitProfile.Upgrade (uupt), transitively, each expanded once. The search used to
 * run once per unit the player owned and stop only at types already on its current path, so it followed every path
 * through a cycle: Footmen Frenzy's Barracks, Towers, Keep and Castle all upgrade into one another, some 2.6 million
 * paths per unit, and buying a Hero there froze the game while the Tavern checked the next Hero's Keep requirement. */
static uint32_t G_RequirementTypes(uint32_t techid, uint32_t *types) {
    static bool warned;
    char token[64];
    uint32_t count = 1;

    types[0] = techid;
    for (uint32_t i = 0; i < count; i++) {
        UnitProfile_t const *profile = G_UnitProfile(types[i]);
        for (uint32_t k = 0; profile && G_CsvToken(profile->upgrade, k, token, sizeof(token)); k++) {
            uint32_t id;
            if (strlen(token) != 4) continue;
            memcpy(&id, token, sizeof(id));
            if (G_TypeListed(types, count, id)) continue;
            if (count == WC3_REQUIREMENT_TYPES) {
                if (!warned) fprintf(stderr, "G_RequirementTypes: %.4s upgrades into over %u types; %s on do not satisfy it\n", (cstring_t)&techid, WC3_REQUIREMENT_TYPES, token);
                warned = true;
                return count;
            }
            types[count++] = id;
        }
    }
    return count;
}

static bool G_PlayerRequirementSatisfied(gameClient_t *client, uint32_t requirement_id) {
    cstring_t alternatives;
    char token[64];

    if (G_PlayerRequirementCount(client, requirement_id) > 0) return true;
    alternatives = FindConfigValue(GetClassName(requirement_id), "DependencyOr");
    for (uint32_t i = 0; G_CsvToken(alternatives, i, token, sizeof(token)); i++) {
        uint32_t alternative_id;
        if (strlen(token) != 4) continue;
        memcpy(&alternative_id, token, sizeof(alternative_id));
        if (G_PlayerRequirementCount(client, alternative_id) > 0) return true;
    }
    return false;
}

/* An alias keeps its own name: 1.29.2 tells a Human player "Keep or Stronghold or Tree of Ages or Halls of the Dead"
 * (TWN2) at the Arcane Vault and "An Altar" (TALT) at the Tavern (#2941). It was narrowed to the player's race. */
cstring_t G_RequirementDisplayName(uint32_t requirement_id) {
    UnitProfile_t const *profile = G_UnitProfile(requirement_id);
    cstring_t name = profile ? G_LevelString(profile->name) : NULL;
    if (!name || !*name) name = FindConfigValue(GetClassName(requirement_id), "Name");
    return name && *name ? name : GetClassName(requirement_id);
}

int32_t G_PlayerRequirementCount(gameClient_t *client, uint32_t techid) {
    uint32_t types[WC3_REQUIREMENT_TYPES], ntypes, player;
    int32_t count;

    if (!client || !techid) return 0;
    count = G_GetPlayerTechResearchedLevel(client, techid);
    player = client->ps.number;
    ntypes = G_RequirementTypes(techid, types); /* once, not once per unit the player owns */
    FILTER_EDICTS(ent, ent->inuse && !(ent->svflags & SVF_OWNER_ONLY) && ent->s.player == player &&
                         !(ent->svflags & SVF_DEADMONSTER) && !G_GetConstruction(ent) && !G_UnitHasFlag(ent, UNIT_FLAG_TRAINING) &&
                         G_TypeListed(types, ntypes, ent->class_id)) {
        count++;
    }
    return count;
}

static cstring_t G_UpgradeLevelField(uint32_t upgrade_id, cstring_t base, int32_t level_value) {
    static char fields[4][32];
    static uint32_t cursor;
    string_t field = fields[cursor++ & 3];
    int32_t suffix = MAX(0, level_value - 1);

    if (!upgrade_id || !base || !*base || level_value <= 0) return NULL;
    if (suffix == 0) snprintf(field, sizeof(fields[0]), "%s", base);
    else snprintf(field, sizeof(fields[0]), "%s%d", base, suffix);
    return FindConfigValue(GetClassName(upgrade_id), field);
}

static int32_t G_UpgradeRequirementAmount(uint32_t upgrade_id, int32_t level_value, uint32_t index) {
    cstring_t amounts = G_UpgradeLevelField(upgrade_id, "Requiresamount", level_value);
    return G_RequirementAmount(amounts, index);
}

/* Note one requirement the player lacks: as an order's error only the first ("Requires Castle", "Requires Altar of
 * Kings x2"), as a command tooltip's list each on a line of its own, in the Requires field's order, as 1.29.2 lists a
 * Knight's " - Lumber Mill", " - Castle", " - Blacksmith" (issue #779). True when the walk goes on to the next one. */
static bool G_NoteRequirement(requirementNote_t const *note, uint32_t rawcode, int32_t required) {
    cstring_t const name = G_RequirementDisplayName(rawcode);
    size_t const len = note && note->list ? strlen(note->out) : 0;
    char count[16] = "";

    if (!note || !note->size) return false;
    if (required > 1) snprintf(count, sizeof(count), " x%d", required);
    if (note->list) return snprintf(note->out + len, note->size - len, "|n - %s%s", name, count), true;
    snprintf(note->out, note->size, "Requires %s%s", name, count);
    return false;
}

static bool G_UpgradeRequirementsSatisfied(gameClient_t *client, uint32_t upgrade_id, int32_t level_value,
                                           requirementNote_t const *note) {
    cstring_t requirements = G_UpgradeLevelField(upgrade_id, "Requires", level_value);
    char requirement[64];
    bool met = true;

    if (!requirements || !*requirements || !strcmp(requirements, "_")) return true;
    for (uint32_t i = 0; G_CsvToken(requirements, i, requirement, sizeof(requirement)); i++) {
        uint32_t rawcode;
        int32_t required;

        if (strlen(requirement) != 4) continue;
        memcpy(&rawcode, requirement, sizeof(rawcode));
        required = G_UpgradeRequirementAmount(upgrade_id, level_value, i);
        if (G_PlayerRequirementCount(client, rawcode) >= required) continue;
        met = false;
        if (!G_NoteRequirement(note, rawcode, required)) return false;
    }
    return met;
}

static bool G_RequirementsListSatisfied(gameClient_t *client, uint32_t type_id, cstring_t requirements,
                                        cstring_t amounts, requirementNote_t const *note) {
    char requirement[64];
    bool met = true;

    for (uint32_t i = 0; G_CsvToken(requirements, i, requirement, sizeof(requirement)); i++) {
        uint32_t rawcode;
        int32_t required;
        if (strlen(requirement) != 4) {
            fprintf(stderr, "G_RequirementsSatisfied: unsupported requirement token '%s' for 0x%08x\n",
                    requirement, (unsigned)type_id);
            continue;
        }
        memcpy(&rawcode, requirement, sizeof(rawcode));
        required = G_RequirementAmount(amounts, i);
        if (G_PlayerRequirementCount(client, rawcode) < required) {
            /* A DependencyOr alias such as TALT/TWN2 has no concrete unit row;
             * one matching race building satisfies its ordinary single-count requirement. */
            if (required == 1 && G_PlayerRequirementSatisfied(client, rawcode)) continue;
            met = false;
            if (!G_NoteRequirement(note, rawcode, required)) return false;
        }
    }
    return met;
}

/* Count the owner's heroes currently queued/training so Altar queues cannot bypass tier or hero caps. */
static uint32_t G_PlayerTrainingHeroCount(gameClient_t *client) {
    uint32_t count = 0;
    if (!client) return 0;
    FILTER_EDICTS(ent, ent->inuse && !(ent->svflags & SVF_OWNER_ONLY) && ent->data.UnitBalance &&
                         ent->s.player == client->ps.number &&
                         G_UnitHasFlag(ent, UNIT_FLAG_TRAINING) && G_UnitIsHero(ent) &&
                         !(ent->aiflags & AI_ILLUSION)) count++;
    return count;
}

static bool G_RequirementsSatisfied(gameClient_t *client, uint32_t type_id, requirementNote_t const *note) {
    UnitProfile_t const *profile = G_UnitProfile(type_id);
    uint32_t hero_count, tier_count, tier, hero_limit;
    int32_t max_allowed;

    /* synergy lifts the type's own requirements (1.29.2: a Knight and a Castle without theirs, issue #623); the hero
     * limit and the hero tiers below were not measured under it and still hold. */
    if (!G_PlayerChatCheat(client->ps.number, CHAT_CHEAT_TECH) &&
        !G_RequirementsListSatisfied(client, type_id, profile->requires, profile->requiresAmount, note)) return false;
    if (!G_UnitTypeIsHero(type_id)) return true;
    hero_count = G_PlayerHeroCount(client) + G_PlayerTrainingHeroCount(client);
    max_allowed = G_GetPlayerTechMaxAllowed(client, MAKEFOURCC('H','E','R','O'));
    hero_limit = max_allowed >= 0 ? (uint32_t)max_allowed : WC3_PLAYER_HERO_LIMIT;
    if (hero_count >= hero_limit) {
        /* The Hero limit is no requirement: a tooltip's list leaves it out, and the button keeps its disable reason. */
        if (note && note->size && !note->list)
            snprintf(note->out, note->size, "Maximum of %u Heroes reached.", hero_limit);
        return false;
    }
    if (!profile->requiresCount) return true;
    tier_count = MIN(sizeof(profile->requiresLevel) / sizeof(profile->requiresLevel[0]),
                     (uint32_t)MAX(1, atoi(profile->requiresCount)) - 1);
    tier = MIN(tier_count, hero_count + MIN(tier_count, client->jass.removed_hero_tiers));
    if (!tier) return true;
    if (!profile->requiresLevel[tier - 1] || !*profile->requiresLevel[tier - 1]) return true;
    return G_RequirementsListSatisfied(client, type_id, profile->requiresLevel[tier - 1], NULL, note);
}

/* The extra share of experience a kill gives one of `client`'s heroes of type `hero_id` while the player has few
 * heroes: ItemFunc.txt's [TWN1]..[TWN9] XPFactor lists, 0.15,0 for a tier 2 hall and 0.30,0 for a tier 3 hall in
 * 1.29.2. As Warcraft III.exe 1.29.2 does it (0xb3e0c0): walk the hero type's own requirement tiers (Requires,
 * Requires1, ...) for as long as the player meets them, a tier past the last one the type uses repeating that last
 * one, and let each tier that has a list replace the bonus with the entry for the player's hero count, the last
 * entry serving every larger count. So a type with no requirement tiers gets the highest tier's bonus. */
float G_HeroTierXPBonus(gameClient_t *client, uint32_t hero_id) {
    UnitProfile_t const *profile = G_UnitProfile(hero_id);
    uint32_t const heroes = G_PlayerHeroCount(client);
    uint32_t last = 0;
    float bonus = 0.0f;
    char section[] = "TWN1", entry[32];

    if (!profile || !heroes) return 0.0f;
    if (profile->requiresCount)
        last = MIN(sizeof(profile->requiresLevel) / sizeof(profile->requiresLevel[0]), (uint32_t)MAX(1, atoi(profile->requiresCount)) - 1);
    FOR_LOOP(tier, WC3_HALL_TIERS) {
        uint32_t const from = MIN(tier, last);
        cstring_t const needs = from ? profile->requiresLevel[from - 1] : profile->requires;
        cstring_t list;

        if (!G_RequirementsListSatisfied(client, hero_id, needs, from ? NULL : profile->requiresAmount, NULL)) break;
        section[3] = (char)('1' + tier);
        list = FindConfigValue(section, "XPFactor");
        for (uint32_t i = 0; i < heroes && G_CsvToken(list, i, entry, sizeof(entry)); i++) {
            if (sscanf(entry, "%f", &bonus) != 1)
                fprintf(stderr, "G_HeroTierXPBonus: invalid %s XPFactor entry '%s'\n", section, entry);
        }
    }
    return bonus;
}

bool G_HeroRecruitmentAllowed(gameClient_t *client, uint32_t hero_id, string_t reason, uint32_t reason_size) {
    if (reason && reason_size) reason[0] = '\0';
    if (!client || !G_UnitTypeIsHero(hero_id)) return false;
    if (!G_BuildAllEnabled()) {
        int32_t const maximum = G_GetPlayerTechMaxAllowed(client, hero_id);
        if (maximum >= 0 &&
            G_GetPlayerTechCountValue(client, hero_id) + G_GetPlayerTechInProgress(client, hero_id) >= maximum) {
            if (reason && reason_size) snprintf(reason, reason_size, "Hero type limit reached.");
            return false;
        }
    }
    return G_RequirementsSatisfied(client, hero_id, &(requirementNote_t){ reason, reason_size });
}

/* Every requirement of a unit or building type, or of a research at `level`, that the player lacks, as the command
 * tooltip's lines (`note` lists); false when none is missing, so a button disabled for another reason keeps it. */
bool G_UnmetRequirements(gameClient_t *client, uint32_t type_id, int32_t level, requirementNote_t const *note) {
    UpgradeData_t const *upgrade = G_UpgradeData(type_id);

    note->out[0] = '\0';
    if (!client || G_BuildAllEnabled()) return false;
    if (upgrade && upgrade->id == type_id) G_UpgradeRequirementsSatisfied(client, type_id, level, note);
    else G_RequirementsSatisfied(client, type_id, note);
    return note->out[0] != '\0';
}

static bool G_ProductionResourcesAvailable(gameClient_t *client, uint32_t type_id, string_t reason, uint32_t reason_size) {
    UnitBalance_t const *b = G_UnitBalance(type_id);
    bool token;

    if (!client) return false;
    /* A hero token stands in for the hero's gold and lumber; they were required even with a token in hand. */
    token = G_HeroTokenPays(&client->ps, type_id);
    if (!token && b->goldCost > (int32_t)client->ps.stats[PLAYERSTATE_RESOURCE_GOLD]) {
        if (reason && reason_size) snprintf(reason, reason_size, "Nogold");
        return false;
    }
    if (!token && b->lumberCost > (int32_t)client->ps.stats[PLAYERSTATE_RESOURCE_LUMBER]) {
        if (reason && reason_size) snprintf(reason, reason_size, "Nolumber");
        return false;
    }
    if (!G_PlayerHasFoodFor(client, MAX(0, b->foodUsed))) {
        if (reason && reason_size) snprintf(reason, reason_size, "%s", G_FoodCommandErrorKey(client, MAX(0, b->foodUsed)));
        return false;
    }
    return true;
}

buildCommandState_t G_GetBuildCommandState(gameClient_t *client, edict_t *worker, uint32_t building_id,
                                           string_t reason, uint32_t reason_size) {
    int32_t maximum;

    if (reason && reason_size) reason[0] = '\0';
    /* Retail 1.29.2 lets a worker build any unit type listed in its Builds (ubui),
     * including building-derived custom units with ubdg=0 (#2796). */
    if (!client || !G_WorkerCanBuild(worker, building_id)) return BUILD_COMMAND_ABSENT;
    if (G_BuildAllEnabled()) return BUILD_COMMAND_AVAILABLE;

    maximum = G_GetPlayerTechMaxAllowed(client, building_id);
    if (maximum >= 0 && G_GetPlayerTechCountValue(client, building_id) >= maximum) {
        return BUILD_COMMAND_HIDDEN;
    }
    if (!G_RequirementsSatisfied(client, building_id, &(requirementNote_t){ reason, reason_size })) {
        return BUILD_COMMAND_DISABLED;
    }
    if (!G_ProductionResourcesAvailable(client, building_id, reason, reason_size)) {
        return BUILD_COMMAND_UNAFFORDABLE;
    }
    return BUILD_COMMAND_AVAILABLE;
}

buildCommandState_t G_GetTrainCommandState(gameClient_t *client, edict_t *producer, uint32_t unit_id,
                                           string_t reason, uint32_t reason_size) {
    int32_t maximum;

    if (reason && reason_size) reason[0] = '\0';
    if (!client || !G_ProducerCanTrain(producer, unit_id)) return BUILD_COMMAND_ABSENT;
    if (G_ProducerOccupied(producer)) return BUILD_COMMAND_DISABLED;
    if (!G_BuildAllEnabled()) {
        maximum = G_GetPlayerTechMaxAllowed(client, unit_id);
        if (maximum >= 0 && G_GetPlayerTechCountValue(client, unit_id) >= maximum) {
            return BUILD_COMMAND_HIDDEN;
        }
        if (!G_RequirementsSatisfied(client, unit_id, &(requirementNote_t){ reason, reason_size })) {
            return BUILD_COMMAND_DISABLED;
        }
    }
    if (!G_ProductionResourcesAvailable(client, unit_id, reason, reason_size)) {
        return BUILD_COMMAND_UNAFFORDABLE;
    }
    return BUILD_COMMAND_AVAILABLE;
}

buildCommandState_t G_GetResearchCommandState(gameClient_t *client, edict_t *producer, uint32_t upgrade_id,
                                              int32_t *next_level, string_t reason, uint32_t reason_size) {
    UpgradeData_t const *upgrade;
    int32_t current;
    int32_t maximum;
    int32_t player_max;
    int32_t level_value;

    if (reason && reason_size) reason[0] = '\0';
    if (next_level) *next_level = 0;
    if (!client || !G_ProducerCanResearch(producer, upgrade_id)) return BUILD_COMMAND_ABSENT;
    if (G_ProducerOccupied(producer)) return BUILD_COMMAND_DISABLED;
    upgrade = G_UpgradeData(upgrade_id);
    if (!upgrade || upgrade->id != upgrade_id || upgrade->maxLevel <= 0) return BUILD_COMMAND_ABSENT;

    current = G_GetPlayerTechResearchedLevel(client, upgrade_id);
    level_value = current + 1;
    maximum = upgrade->maxLevel;
    if (upgrade_id == ID_SPIKED_BARRICADES_UPGRADE && G_SpikedBarricadesModernEnabled())
        maximum = MIN(maximum, 2);
    player_max = G_GetPlayerTechMaxAllowed(client, upgrade_id);
    if (player_max >= 0) maximum = MIN(maximum, player_max);
    if (current >= maximum || G_GetPlayerTechInProgress(client, upgrade_id) > 0) {
        return BUILD_COMMAND_HIDDEN;
    }
    if (next_level) *next_level = level_value;

    if (!G_BuildAllEnabled() &&
        !G_UpgradeRequirementsSatisfied(client, upgrade_id, level_value, &(requirementNote_t){ reason, reason_size })) {
        return BUILD_COMMAND_DISABLED;
    }
    if (G_UpgradeGoldCost(upgrade_id, level_value) > (int32_t)client->ps.stats[PLAYERSTATE_RESOURCE_GOLD]) {
        if (reason && reason_size) snprintf(reason, reason_size, "Nogold");
        return BUILD_COMMAND_UNAFFORDABLE;
    }
    if (G_UpgradeLumberCost(upgrade_id, level_value) > (int32_t)client->ps.stats[PLAYERSTATE_RESOURCE_LUMBER]) {
        if (reason && reason_size) snprintf(reason, reason_size, "Nolumber");
        return BUILD_COMMAND_UNAFFORDABLE;
    }
    return BUILD_COMMAND_AVAILABLE;
}

buildCommandState_t G_GetBuildingUpgradeCommandState(buildingUpgradeCommandParams_t const *params) {
    int32_t maximum;
    int32_t gold, lumber, food;
    UnitBalance_t const *target;
    gameClient_t *client = params ? params->client : NULL;
    edict_t *producer = params ? params->producer : NULL;
    uint32_t unit_id = params ? params->unit_id : 0;
    string_t reason = params ? params->reason : NULL;
    uint32_t reason_size = params ? params->reason_size : 0;

    if (reason && reason_size) reason[0] = '\0';
    if (!client || !G_ProducerCanUpgrade(producer, unit_id)) return BUILD_COMMAND_ABSENT;
    if (G_BuildingIsUnsummoning(producer)) return BUILD_COMMAND_DISABLED;
    target = G_UnitBalance(unit_id);
    if (!target || target->id != unit_id || !G_UnitUI(unit_id) || !G_UnitUI(unit_id)->modelFile)
        return BUILD_COMMAND_ABSENT;
    if (G_BuildingUpgradeActive(producer) || G_GetConstruction(producer) || G_UnitHasFlag(producer, UNIT_FLAG_TRAINING) || producer->build) {
        return BUILD_COMMAND_DISABLED;
    }

    if (!G_BuildAllEnabled()) {
        maximum = G_GetPlayerTechMaxAllowed(client, unit_id);
        if (maximum >= 0 &&
            G_GetPlayerTechCountValue(client, unit_id) + G_GetPlayerTechInProgress(client, unit_id) >= maximum) {
            return BUILD_COMMAND_HIDDEN;
        }
        if (!G_RequirementsSatisfied(client, unit_id, &(requirementNote_t){ reason, reason_size })) {
            return BUILD_COMMAND_DISABLED;
        }
    }

    G_GetBuildingUpgradeCosts(&(buildingUpgradeCostParams_t){
        .building = producer, .unit_id = unit_id, .gold = &gold, .lumber = &lumber, .food = &food });
    if (gold > (int32_t)client->ps.stats[PLAYERSTATE_RESOURCE_GOLD]) {
        if (reason && reason_size) snprintf(reason, reason_size, "Nogold");
        return BUILD_COMMAND_UNAFFORDABLE;
    }
    if (lumber > (int32_t)client->ps.stats[PLAYERSTATE_RESOURCE_LUMBER]) {
        if (reason && reason_size) snprintf(reason, reason_size, "Nolumber");
        return BUILD_COMMAND_UNAFFORDABLE;
    }
    if (!G_PlayerHasFoodFor(client, food)) {
        if (reason && reason_size) snprintf(reason, reason_size, "%s", G_FoodCommandErrorKey(client, food));
        return BUILD_COMMAND_UNAFFORDABLE;
    }
    return BUILD_COMMAND_AVAILABLE;
}

bool G_ChargeBuilding(gameClient_t *client, uint32_t building_id) {
    UnitBalance_t const *b;

    if (!client) return false;
    if (G_BuildAllEnabled()) return true;
    if (!G_ProductionResourcesAvailable(client, building_id, NULL, 0)) return false;
    b = G_UnitBalance(building_id);
    client->ps.stats[PLAYERSTATE_RESOURCE_GOLD] -= MAX(0, b->goldCost);
    client->ps.stats[PLAYERSTATE_RESOURCE_LUMBER] -= MAX(0, b->lumberCost);
    return true;
}

void G_RefundBuilding(gameClient_t *client, uint32_t building_id) {
    UnitBalance_t const *b;
    if (!client || G_BuildAllEnabled()) return;
    b = G_UnitBalance(building_id);
    G_AddResource(&client->ps, PLAYERSTATE_RESOURCE_GOLD, MAX(0, b->goldCost));
    G_AddResource(&client->ps, PLAYERSTATE_RESOURCE_LUMBER, MAX(0, b->lumberCost));
}

void G_RefreshBuildingUpgradeUI(uint32_t player) {
    gameClient_t *client = G_GetPlayerClientByNumber(player);
    edict_t *clent;
    if (!client || client->ps.number != player) return;
    G_InvalidateCommands(client);
    clent = G_GetPlayerEntityByNumber(player);
    if (!clent || !client->connected) return;
    G_RefreshResourceBar(clent);
    /* Fix (#2768): an unrelated building upgrade refresh used to call Get_Commands_f unconditionally,
     * cancelling active build placement or target mode; defer via commands_dirty while a mode is open. */
    G_RefreshCommandCardPreservingMode(clent);
    Get_Portrait_f(clent);
}

void G_ShowBuildCommandError(edict_t *clent, buildCommandState_t state, cstring_t reason) {
    if (!clent || !reason || !reason[0]) return;
    if (state == BUILD_COMMAND_UNAFFORDABLE)
        G_ShowCommandErrorKey(clent, reason, NULL);
    else
        G_ShowCommandErrorText(clent, reason);
}

bool G_TryStartBuildingUpgrade(buildingUpgradeStartParams_t const *params) {
    edict_t *building = params ? params->building : NULL;
    uint32_t unit_id = params ? params->unit_id : 0;
    if (!building || !unit_id) return false;
    gameClient_t *client = G_GetPlayerClientByNumber(building->s.player);
    if (!client || client->ps.number != building->s.player) return false;
    edict_t *clent = G_GetPlayerEntityByNumber(building->s.player);
    char reason[128];
    buildCommandState_t state = G_GetBuildingUpgradeCommandState(&(buildingUpgradeCommandParams_t){
        .client = client, .producer = building, .unit_id = unit_id, .reason = reason, .reason_size = sizeof(reason) });
    if (params->state) *params->state = state;
    if (params->reason && params->reason_size) strlcpy(params->reason, reason, params->reason_size);
    if (state != BUILD_COMMAND_AVAILABLE) {
        if (!params->quiet && clent && client->connected && reason[0]) G_ShowBuildCommandError(clent, state, reason);
        return false;
    }

    UnitBalance_t const *target = G_UnitBalance(unit_id);
    int32_t gold, lumber, food;
    G_GetBuildingUpgradeCosts(&(buildingUpgradeCostParams_t){
        .building = building, .unit_id = unit_id, .gold = &gold, .lumber = &lumber, .food = &food });
    client->ps.stats[PLAYERSTATE_RESOURCE_GOLD] -= gold;
    client->ps.stats[PLAYERSTATE_RESOURCE_LUMBER] -= lumber;

    /* Upgrade construction is owned by the existing edict. Reuse the otherwise
     * producer-local research scalars for target/cost/timing state; queued
     * UpgradeData research continues to live on hidden training edicts. */
    G_ClearUnitOrderQueue(building);
    if (building->stand) building->stand(building);
    G_FreeResearch(building);
    research_t *study = G_AddResearch(building);
    *study = (research_t){ .component = study->component, .upgrade = unit_id, .gold = gold, .lumber = lumber,
                           .duration = (float)MAX(0, target->buildTime), .started = G_Time() };
    G_SetUnitFoodUsed(building, MAX(0, target->foodUsed));
    G_AddPlayerTechInProgress(client, unit_id, 1);
    G_BeginBuildingUpgradeLook(building);
    G_PublishEvent(building, EVENT_PLAYER_UNIT_UPGRADE_START);
    G_PublishEvent(building, EVENT_UNIT_UPGRADE_START);
    if (!params->quiet) G_RefreshBuildingUpgradeUI(building->s.player);
    return true;
}

bool G_StartBuildingUpgrade(edict_t *b, uint32_t id) { return G_TryStartBuildingUpgrade(&(buildingUpgradeStartParams_t){ .building = b, .unit_id = id }); }

/* A number from the [Misc] table (MiscGame.txt, then a map's war3mapMisc.txt over it). */
double G_MiscRate(cstring_t key, double stock) {
    cstring_t value = Stb_IniCacheFind(&game.config.misc, "Misc", key);
    /* BZ_HARDCODED_DATA_FALLBACK: the stock value, only when the active data set leaves the key out. */
    return value && *value ? atof(value) : stock;
}

/* What a cancel gives back of one charged resource: the Misc refund rate named by key of it (MiscGame.txt's
 * "// refund rates" block; a map's war3mapMisc.txt overrides each key), rounded down per resource. Construction,
 * training, research, revival and structure upgrades all refund through here so they round alike. */
int32_t G_CancelRefund(cstring_t key, double stock, int32_t paid) {
    double rate = G_MiscRate(key, stock);
    return paid > 0 && rate > 0.0 ? (int32_t)((double)paid * rate + WC3_REFUND_EPSILON) : 0;
}

static int32_t G_UpgradeCancelRefund(int32_t paid) { return G_CancelRefund("UpgradeRefundRate", WC3_UPGRADE_REFUND_RATE, paid); }

void G_StopBuildingUpgradeQuiet(edict_t *building, bool refund) {
    research_t *study = G_GetResearch(building);
    if (!G_BuildingUpgradeActive(building)) return;
    uint32_t unit_id = study->upgrade;
    gameClient_t *client = G_GetPlayerClientByNumber(building->s.player);
    if (client && client->ps.number == building->s.player) {
        if (refund) {
            /* The whole charge came back before, so starting an upgrade banked resources for free; retail keeps
             * a quarter (Units\MiscGame.txt: "UpgradeRefundRate=0.75 // for a cancelled structure upgrade"). */
            G_AddResource(&client->ps, PLAYERSTATE_RESOURCE_GOLD, G_UpgradeCancelRefund(study->gold));
            G_AddResource(&client->ps, PLAYERSTATE_RESOURCE_LUMBER, G_UpgradeCancelRefund(study->lumber));
        }
        G_AddPlayerTechInProgress(client, unit_id, -1);
    }
    G_SetUnitFoodUsed(building, building->data.UnitBalance ? MAX(0, building->data.UnitBalance->foodUsed) : 0);
    G_FreeResearch(building);
    if (!G_GetConstruction(building) && !(building->svflags & SVF_DEADMONSTER) && !M_IsDead(building)) {
        building->aiflags &= ~AI_HOLD_FRAME;
        if (building->stand) building->stand(building);
    }
}

void G_StopBuildingUpgrade(edict_t *building, bool refund) {
    if (!G_BuildingUpgradeActive(building)) return;
    G_StopBuildingUpgradeQuiet(building, refund);
    G_RefreshBuildingUpgradeUI(building->s.player);
}

bool G_CancelBuildingUpgrade(edict_t *building) {
    if (!G_BuildingUpgradeActive(building)) return false;
    G_PublishEvent(building, EVENT_PLAYER_UNIT_UPGRADE_CANCEL);
    G_PublishEvent(building, EVENT_UNIT_UPGRADE_CANCEL);
    G_StopBuildingUpgrade(building, true);
    return true;
}

bool G_CompleteBuildingUpgrade(edict_t *building) {
    research_t *study = G_GetResearch(building);
    gameClient_t *client;
    uint32_t unit_id;
    int32_t charged_gold, charged_lumber;

    if (!G_BuildingUpgradeActive(building)) return false;
    unit_id = study->upgrade;
    charged_gold = MAX(0, study->gold);
    charged_lumber = MAX(0, study->lumber);
    client = G_GetPlayerClientByNumber(building->s.player);
    if (client && client->ps.number == building->s.player)
        G_AddPlayerTechInProgress(client, unit_id, -1);

    /* Clear the transient state before type rebinding so the new unit profile
     * owns the command card immediately and the transform's food refresh uses
     * only the completed target type. */
    G_FreeResearch(building);
    building->aiflags &= ~AI_HOLD_FRAME;
    if (!G_TransformUnitType(building, unit_id)) {
        /* Command acceptance validates the target, so this is defensive. Do
         * not strand resources/food if map data becomes invalid mid-upgrade. */
        if (client && client->ps.number == building->s.player) {
            G_AddResource(&client->ps, PLAYERSTATE_RESOURCE_GOLD, charged_gold);
            G_AddResource(&client->ps, PLAYERSTATE_RESOURCE_LUMBER, charged_lumber);
        }
        G_SetUnitFoodUsed(building, building->data.UnitBalance ? MAX(0, building->data.UnitBalance->foodUsed) : 0);
        if (building->stand) building->stand(building);
        G_RefreshBuildingUpgradeUI(building->s.player);
        return false;
    }
    /* An upgrade can replace a small pathing footprint with a larger one
     * (Town Hall tiers and Tree of Ages). Clear any mobile units the new
     * footprint now overlaps, using the same sequential exit placement as
     * construction start so nearby units cannot choose the same exit. */
    if (G_UnitIsStructure(building)) G_TeleportBuildingOccupants(building, NULL); /* a unit has no footprint */
    building->aiflags &= ~AI_HOLD_FRAME;
    if (building->stand) building->stand(building);
    G_PublishEvent(building, EVENT_PLAYER_UNIT_UPGRADE_FINISH);
    G_PublishEvent(building, EVENT_UNIT_UPGRADE_FINISH);
    G_QueueOwnerUISound(building, "UpgradeComplete");
    G_RefreshBuildingUpgradeUI(building->s.player);
    return true;
}

void G_RunBuildingUpgradeFrame(edict_t *building) {
    research_t *study = G_GetResearch(building);
    float step;
    if (!G_BuildingUpgradeActive(building)) return;
    if (G_BuildingIsUnsummoning(building)) return;
    if (M_IsDead(building) || (building->svflags & SVF_DEADMONSTER)) {
        G_StopBuildingUpgrade(building, false);
        return;
    }
    if (G_UnitHasFlag(building, UNIT_FLAG_PAUSED)) return;
    if (study->duration <= 0.0f || G_PlayerInstantBuild(building->s.player)) {
        G_CompleteBuildingUpgrade(building);
        return;
    }
    step = (float)FRAMETIME / 1000.0f * G_PlayerWorkRate(building->s.player); /* warpten: 16 times */
    if (study->started != G_Time()) study->progress += step; /* begun this frame: first step next tick (#1720) */
    G_UpdateBuildingUpgradeAnimation(building);
    if (G_ProductionDue(study->progress, study->duration, step)) G_CompleteBuildingUpgrade(building);
}

void G_GetBuildPlacementPathingFlags(uint32_t building_id, uint8_t *prevented, uint8_t *required) {
    UnitBalance_t const *balance = G_UnitBalance(building_id);
    UnitUI_t const *ui = G_UnitUI(building_id);
    UnitData_t const *data = G_UnitData(building_id);
    cstring_t prevent = balance->preventPlace ? balance->preventPlace : ui->preventPlace;
    cstring_t require = balance->requirePlace ? balance->requirePlace : ui->requirePlace;
    uint8_t prevented_flags = WC3_PATH_UNBUILDABLE | WC3_PATH_UNWALKABLE | G_PlacementFlags(prevent);

    /* Naga structures can occupy shallow water: those cells are unwalkable
     * but remain amphibious. Reject only cells blocked to both walkers and
     * swimmers, while retaining the ordinary unbuildable restriction. */
    if (WC3_RaceFromString(data->race) == RACE_NAGA && G_UnitIsBuilding(building_id)) {
        prevented_flags &= (uint8_t)~WC3_PATH_UNWALKABLE;
        prevented_flags |= WC3_PATH_UNAMPH;
        prevented_flags |= WC3_PATH_NAGA_SHALLOW;
    }

    if (prevented) {
        *prevented = prevented_flags;
    }
    if (required) {
        *required = G_PlacementFlags(require);
    }
}

void G_SnapBuildingPoint(uint32_t building_id, vec2_t *point) {
    pathTex_t *pathtex;
    UnitData_t const *data;

    if (!point) return;
    data = G_UnitData(building_id);
    pathtex = M_LoadPathTex(data->pathingTexture);
    /* 1.29.2 snaps a build order as CreateUnit snaps a structure, toward zero (an ordered Farm at -2696,-5672 stood at
     * -2688,-5632, #1645); this floored, which put every order at a negative coordinate one grid step lower. */
    WC3_SnapBuildPoint(point, pathtex ? pathtex->width : 0, pathtex ? pathtex->height : 0);
}

bool G_FindBuildOnTarget(uint32_t building_id, vec2_t const *point, edict_t * *out) {
    UnitData_t const *data = G_UnitData(building_id);
    if (out) *out = NULL;
    if (!data->isBuildOn) return true;
    FILTER_EDICTS(ent, ent->inuse && !G_IsDeferredFree(ent) && !G_UnitHasFlag(ent, UNIT_FLAG_SCRIPT_HIDDEN) &&
                  G_UnitIsStructure(ent) && ent->data.UnitData->canBuildOn) {
        /* Build-on targets may be off the placement lattice; accept the whole
         * snap cell so clicking a mine does not fail after the ghost moves. */
        if (fabsf(ent->s.origin2.x - point->x) <= WC3_BUILD_GRID &&
            fabsf(ent->s.origin2.y - point->y) <= WC3_BUILD_GRID) {
            if (out) *out = ent;
#ifdef WC3_DEBUG_MINING
            fprintf(stderr, "WC3_MINING build-target building=%.4s parent=%ld id=%.4s parent=(%.1f,%.1f) point=(%.1f,%.1f)\n",
                    (cstring_t)&building_id, (long)(ent - globals.edicts), (cstring_t)&ent->class_id,
                    ent->s.origin2.x, ent->s.origin2.y, point->x, point->y);
#endif
            return true;
        }
    }
#ifdef WC3_DEBUG_MINING
    fprintf(stderr, "WC3_MINING build-target-missing building=%.4s point=(%.1f,%.1f)\n",
            (cstring_t)&building_id, point ? point->x : 0.0f, point ? point->y : 0.0f);
#endif
    return false;
}

/* Fix (#1512): a paused unit on the map is not shoved; 1.29.2 refused a Farm order over a paused Footman of the
 * builder's own (IssueBuildOrderById false) and took it over one that walks. Cargo and a worker inside its site are
 * paused and hidden, and keep out of this. */
bool G_BuildUnitCanDisplace(edict_t *builder, edict_t *ent) {
    return builder && ent && ent->s.player == builder->s.player && !G_BuildingStays(ent) &&
           ent->movetype != MOVETYPE_NONE && ent->collision > 0.0f &&
           !(G_UnitHasFlag(ent, UNIT_FLAG_PAUSED) && !(ent->s.renderfx & RF_HIDDEN));
}

static bool G_LivesInBox(edict_t const *ent) {
    return ent->inuse && (ent->svflags & SVF_MONSTER) && !(ent->svflags & SVF_DEADMONSTER);
}

static int G_ByNumber(void const *a, void const *b) {
    edict_t *const *left = a, *const *right = b;
    return (*left > *right) - (*left < *right);
}

uint32_t G_UnitsInBox(box2_t const *box, edict_t **units, uint32_t max) {
    uint32_t const count = gi.BoxEdicts(box, units, max, G_LivesInBox);
    qsort(units, count, sizeof(*units), G_ByNumber);
    return count;
}

static bool G_LiveUnitBlocksBuild(edict_t *builder, edict_t *build_on, box2_t const *footprint, placeUnits_t units) {
    edict_t *around[MAX_UNITS_IN_BOX];
    uint32_t const count = G_UnitsInBox(footprint, around, MAX_UNITS_IN_BOX);
    FOR_LOOP(i, count) {
        edict_t *const ent = around[i];
        float x, y;
        /* Construction can later displace friendly mobile units; mode changes can require a strict clear footprint. */
        /* Units removed via RemoveUnit (deferred free) or hidden via ShowUnit(false) release placement space
         * immediately on the same tick in 1.29.2 so sell/deconstruct triggers can rebuild (#2787). */
        if (ent == builder || ent == build_on || ent->collision <= 0.0f ||
            G_IsDeferredFree(ent) || G_UnitHasFlag(ent, UNIT_FLAG_SCRIPT_HIDDEN)) continue;
        /* Aeth's Does Not Block Buildings and air-layer flyers never block ground placement
         * in 1.29.2 (enemy and paused flyers over a site still allow construction, issue #2759). */
        if ((ent->runtime.flags & UNIT_BALANCE_NO_BUILD_BLOCK) || (ent->aiflags & AI_FLYING)) continue;
        x = MAX(footprint->min.x, MIN(footprint->max.x, ent->s.origin2.x));
        y = MAX(footprint->min.y, MIN(footprint->max.y, ent->s.origin2.y));
        vec2_t nearest = { x, y };
        if (Vector2_distance(&nearest, &ent->s.origin2) < ent->collision &&
            !(units == PLACE_UNITS_OWN ? ent->s.player == builder->s.player && !G_BuildingStays(ent) :
              G_BuildUnitCanDisplace(builder, ent))) return true;
    }
    return false;
}

static bool G_BuildTooCloseToGoldMine(uint32_t building_id, vec2_t const *point) {
    if (!point || !S_UnitTypeReturnsGold(building_id)) return false;

    FILTER_EDICTS(mine, mine->inuse && !M_IsDead(mine) && !G_IsDeferredFree(mine) &&
                  !G_UnitHasFlag(mine, UNIT_FLAG_SCRIPT_HIDDEN) && S_GoldMineIsMine(mine)) {
        if (Vector2_distance(point, &mine->s.origin2) < WC3_GOLD_MINE_MIN_DISTANCE)
            return true;
    }
    return false;
}

/* Move friendly mobile units clear of a newly baked footprint while retaining their active orders. */
bool G_DisplaceBuildOccupants(edict_t *builder, edict_t *building) {
    edict_t *units[MAX_UNITS_IN_BOX]; /* the ones that move, collected in place among all that are near */
    vec2_t positions[MAX_UNITS_IN_BOX];
    uint32_t count = 0;

    if (!builder || !building) return false;
    if (!building->pathtex) return true;
    float const reach = (MAX(building->pathtex->width, building->pathtex->height) * 0.5f + WC3_BUILD_DISPLACE_MARGIN_CELLS) *
        CM_PathCellWorldSize();
    vec2_t const at = building->s.origin2;
    uint32_t const found = G_UnitsInBox(&(box2_t){ { at.x - reach, at.y - reach }, { at.x + reach, at.y + reach } },
                                        units, MAX_UNITS_IN_BOX);
    FOR_LOOP(n, found) {
        edict_t *const ent = units[n];
        if (G_IsDeferredFree(ent) || G_UnitHasFlag(ent, UNIT_FLAG_SCRIPT_HIDDEN) ||
            !G_BuildUnitCanDisplace(builder, ent) || ent == builder || !M_UnitsShareCollisionDomain(building, ent) ||
            CM_DistanceToPathingFootprint(building, &ent->s.origin2) >=
                ent->collision + WC3_BUILD_DISPLACE_MARGIN_CELLS * CM_PathCellWorldSize()) continue;
#ifdef WC3_DEBUG_BUILD
        fprintf(stderr, "WC3_BUILD displace-candidate builder=%ld building=%ld id=%.4s unit=%ld unitid=%.4s origin=(%.1f,%.1f) move=%s project=%.4s build=%ld goal=%ld\n",
                (long)(builder - g_edicts), (long)(building - g_edicts), (cstring_t)&building->class_id,
                (long)(ent - g_edicts), (cstring_t)&ent->class_id, ent->s.origin2.x, ent->s.origin2.y,
                ent->currentmove && ent->currentmove->animation ? ent->currentmove->animation : "<none>",
                ent->orders && ent->orders->build_project ? (cstring_t)&ent->orders->build_project : "----",
                ent->build ? (long)(ent->build - g_edicts) : -1L,
                ent->goalentity ? (long)(ent->goalentity - g_edicts) : -1L);
#endif
        float angle;
        if (!SP_FindUnitExitPosition(building, ent, &positions[count], &angle)) {
#ifdef WC3_DEBUG_BUILD
            fprintf(stderr, "WC3_BUILD displace-failed builder=%ld building=%ld unit=%ld reason=no-exit\n",
                    (long)(builder - g_edicts), (long)(building - g_edicts), (long)(ent - g_edicts));
#endif
            return false;
        }
        (void)angle;
        units[count++] = ent;
    }
    FOR_LOOP(i, count) {
        FOR_LOOP(j, i) {
            if (Vector2_distance(&positions[i], &positions[j]) < units[i]->collision + units[j]->collision) {
                return false;
            }
        }
    }
    FOR_LOOP(i, count) {
#ifdef WC3_DEBUG_BUILD
        fprintf(stderr, "WC3_BUILD displace-apply building=%ld unit=%ld old=(%.1f,%.1f) new=(%.1f,%.1f) move=%s project=%.4s goal=%ld\n",
                (long)(building - g_edicts), (long)(units[i] - g_edicts),
                units[i]->s.origin2.x, units[i]->s.origin2.y, positions[i].x, positions[i].y,
                units[i]->currentmove && units[i]->currentmove->animation ? units[i]->currentmove->animation : "<none>",
                units[i]->orders && units[i]->orders->build_project ? (cstring_t)&units[i]->orders->build_project : "----",
                units[i]->goalentity ? (long)(units[i]->goalentity - g_edicts) : -1L);
#endif
        move_start_displacement(units[i], &positions[i]);
    }
    return true;
}

/* Construction sites are walk-through until completion, so units can enter
 * after the placement-time exit walk.  Once the footprint becomes solid,
 * move any remaining occupants directly to a legal exit while retaining
 * their current orders. */
static void G_TeleportBuildingOccupants(edict_t *building, edict_t *excluded_unit) {
    if (!building || !globals.num_edicts) return;
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *ent = g_edicts + i;
        if (ent == building || ent == excluded_unit || !ent->inuse ||
            !(ent->svflags & SVF_MONSTER) || (ent->svflags & SVF_DEADMONSTER) || M_IsDead(ent) ||
            G_IsDeferredFree(ent) || G_UnitHasFlag(ent, UNIT_FLAG_SCRIPT_HIDDEN) ||
            /* Ground footprints do not overlap the independent air collision layer. No building moves (#3245). */
            G_BlocksByFootprint(ent) || !M_UnitsShareCollisionDomain(building, ent) ||
            ent->movetype == MOVETYPE_NONE || ent->collision <= 0.0f ||
            CM_DistanceToPathingFootprint(building, &ent->s.origin2) >= ent->collision)
            continue;
        float angle;
        vec2_t position;
        if (!SP_FindUnitExitPosition(building, ent, &position, &angle)) {
            fprintf(stderr, "WC3: unable to find exit for unit %ld inside construction %ld\n",
                    (long)(ent - g_edicts), (long)(building - g_edicts));
            continue;
        }
        /* Move each occupant before selecting the next exit. The exit search
         * sees this unit as a dynamic blocker, so a crowd cannot reserve the
         * same legal point and strand all but the first unit inside. */
        vec2_t old_position = ent->s.origin2;
        move_cancel_displacement(ent);
        move_reset_progress(ent);
        ent->s.origin2 = position;
        ent->s.origin.x = position.x;
        ent->s.origin.y = position.y;
        M_CheckGround(ent);
        gi.LinkEntity(ent);
        G_UnitPositionChanged(ent, &old_position);
    }
}

static buildPlacementResult_t G_EvaluateBuildPlacementPolicy(edict_t *builder, uint32_t building_id,
                                                              vec2_t const *requested, vec2_t *snapped,
                                                              placeUnits_t units) {
    UnitData_t const *data = G_UnitData(building_id);
    uint8_t prevented = 0;
    uint8_t required = 0;
    pathTex_t *pathtex = NULL;
    edict_t *build_on = NULL;
    uint32_t width = 1, height = 1;
    box2_t footprint;
    vec2_t point;

    if (!requested || (!G_UnitIsBuilding(building_id) && !G_WorkerCanBuild(builder, building_id))) {
#ifdef WC3_DEBUG_MINING
        fprintf(stderr, "WC3_MINING placement result=%d reason=invalid-building building=%.4s\n",
                PLACE_INVALID_BUILDING, (cstring_t)&building_id);
#endif
        return PLACE_INVALID_BUILDING;
    }
    G_GetBuildPlacementPathingFlags(building_id, &prevented, &required);
    point = *requested;
    G_SnapBuildingPoint(building_id, &point);

    if (!G_FindBuildOnTarget(building_id, &point, &build_on)) {
#ifdef WC3_DEBUG_MINING
        fprintf(stderr, "WC3_MINING placement result=%d reason=parent-missing building=%.4s requested=(%.1f,%.1f) snapped=(%.1f,%.1f)\n",
                PLACE_REQUIRED_PARENT_MISSING, (cstring_t)&building_id, requested->x, requested->y, point.x, point.y);
#endif
        return PLACE_REQUIRED_PARENT_MISSING;
    }
    /* Build-on structures inherit the parent's authored center; the grid is
     * only for cursor placement and must not offset the mine overlay. */
    if (build_on) point = build_on->s.origin2;
    if (snapped) *snapped = point;
    if (G_BuildTooCloseToGoldMine(building_id, &point)) return PLACE_TOO_CLOSE_TO_GOLD_MINE;
    pathtex = M_LoadPathTex(data->pathingTexture);
    if (data->pathingTexture && strlen(data->pathingTexture) > 1 && !pathtex) {
 #ifdef WC3_DEBUG_MINING
        fprintf(stderr, "WC3_MINING placement result=%d reason=pathing-texture building=%.4s point=(%.1f,%.1f)\n",
                PLACE_INVALID_BUILDING, (cstring_t)&building_id, point.x, point.y);
 #endif
        return PLACE_INVALID_BUILDING;
    }
    /* 1.29.2 asks nothing of the place for a type whose row names no footprint, "_" (no-footprint-build.j, #3252): its
     * builder begins if it gets there. Ours wanted one free cell, as it still does for a type without a row. */
    if (!pathtex && data->pathingTexture) return PLACE_OK;
    if (pathtex) {
        width = MAX(1, pathtex->width);
        height = MAX(1, pathtex->height);
    }
    vec2_t const half = { width * WC3_BUILD_CELL * 0.5f, height * WC3_BUILD_CELL * 0.5f };
    footprint = MAKE(box2_t, .min = Vector2_sub(&point, &half), .max = Vector2_add(&point, &half));
    if (!build_on) {
        FOR_LOOP(x, width) {
            FOR_LOOP(y, height) {
                vec2_t sample;
                uint8_t flags;
                if (pathtex && !WC3_PathTexelUsed(pathtex->map[x + y * pathtex->width])) continue;
                sample.x = point.x + ((float)x + 0.5f - (float)width * 0.5f) * WC3_BUILD_CELL;
                sample.y = point.y + ((float)y + 0.5f - (float)height * 0.5f) * WC3_BUILD_CELL;
                if (!CM_GetPathingFlagsAt(&sample, &flags)) {
 #ifdef WC3_DEBUG_MINING
                    fprintf(stderr, "WC3_MINING placement result=%d reason=out-of-bounds building=%.4s sample=(%.1f,%.1f)\n",
                            PLACE_OUT_OF_BOUNDS, (cstring_t)&building_id, sample.x, sample.y);
 #endif
                    return PLACE_OUT_OF_BOUNDS;
                }
                if (G_IsPointBlighted(&sample)) flags |= WC3_PATH_BLIGHTED;
                else flags &= ~WC3_PATH_BLIGHTED;
                bool shallow_water = false;
                if ((prevented & WC3_PATH_NAGA_SHALLOW) &&
                    (flags & WC3_PATH_UNBUILDABLE) &&
                    !(flags & (CM_PATHING_UNSWIMMABLE | CM_PATHING_UNFLYABLE))) {
                    shallow_water = CM_GetWaterHeightAtPoint(sample.x, sample.y) >
                                    CM_GetHeightAtPoint(sample.x, sample.y);
                }
                if (G_PlacementPathingPrevented(flags, prevented, shallow_water)) {
 #ifdef WC3_DEBUG_MINING
                    fprintf(stderr, "WC3_MINING placement result=%d reason=terrain-blocked building=%.4s sample=(%.1f,%.1f) flags=0x%x prevented=0x%x\n",
                            PLACE_TERRAIN_BLOCKED, (cstring_t)&building_id, sample.x, sample.y, flags, prevented);
 #endif
                    return PLACE_TERRAIN_BLOCKED;
                }
                if (!G_PlacementPathingRequired(flags, required)) {
                    buildPlacementResult_t const result =
                        (required & WC3_PATH_BLIGHTED) && !(flags & WC3_PATH_BLIGHTED)
                            ? PLACE_REQUIRES_BLIGHT
                            : PLACE_REQUIRED_PATHING_MISSING;
 #ifdef WC3_DEBUG_MINING
                    fprintf(stderr, "WC3_MINING placement result=%d reason=required-pathing building=%.4s sample=(%.1f,%.1f) flags=0x%x required=0x%x\n",
                            result, (cstring_t)&building_id, sample.x, sample.y, flags, required);
 #endif
                    return result;
                }
            }
        }
    }
    if (G_LiveUnitBlocksBuild(builder, build_on, &footprint, units)) {
#ifdef WC3_DEBUG_MINING
        fprintf(stderr, "WC3_MINING placement result=%d reason=unit-blocked building=%.4s point=(%.1f,%.1f) parent=%ld\n",
                PLACE_UNIT_BLOCKED, (cstring_t)&building_id, point.x, point.y,
                build_on ? (long)(build_on - globals.edicts) : -1L);
#endif
        return PLACE_UNIT_BLOCKED;
    }
#ifdef WC3_DEBUG_MINING
    fprintf(stderr, "WC3_MINING placement result=%d reason=ok building=%.4s point=(%.1f,%.1f) parent=%ld\n",
            PLACE_OK, (cstring_t)&building_id, point.x, point.y,
            build_on ? (long)(build_on - globals.edicts) : -1L);
#endif
    return PLACE_OK;
}

buildPlacementResult_t G_EvaluateBuildPlacement(edict_t *builder, uint32_t building_id,
                                                vec2_t const *requested, vec2_t *snapped) {
    return G_EvaluateBuildPlacementPolicy(builder, building_id, requested, snapped, PLACE_UNITS_DISPLACEABLE);
}

/* The computer's site search (G_BotBuildNearTown): 1.29.2's passed a site another player's unit stood on but not one
 * its own did, even one that could not be shoved off, whose order was then refused (#1480, #1512). */
buildPlacementResult_t G_EvaluateBotSitePlacement(edict_t *builder, uint32_t building_id, vec2_t const *requested) {
    return G_EvaluateBuildPlacementPolicy(builder, building_id, requested, NULL, PLACE_UNITS_OWN);
}

/* Fix (#3210): 1.29.2's Ancient roots over a Footman of its own, which walks off, whoever gives the order
 * (input-root-order.j); any unit on the place refused it. */
buildPlacementResult_t G_EvaluateRootPlacement(edict_t *unit, vec2_t const *requested, vec2_t *snapped) {
    return unit ? G_EvaluateBuildPlacementPolicy(unit, unit->class_id, requested, snapped, PLACE_UNITS_DISPLACEABLE) :
        PLACE_INVALID_BUILDING;
}

float G_BuildApproachDistance(uint32_t building_id) {
    pathTex_t *pathtex = M_LoadPathTex(G_UnitData(building_id)->pathingTexture);
    float result;
    if (!pathtex) return MAX(WC3_BUILD_CELL, G_UnitCollision(building_id));
    result = MAX(pathtex->width, pathtex->height) * WC3_BUILD_CELL * 0.5f;
    return result;
}

void G_UpdateConstructionAnimation(edict_t *building) {
    construction_t *site = G_GetConstruction(building);
    animation_t const *anim;
    float duration, fraction;
    uint32_t first, last, span, frame;

    if (!building || !site || !building->data.UnitBalance || G_UnitHasFlag(building, UNIT_FLAG_SCRIPT_CLIP)) return;
    if (building->data.UnitBalance->buildTime <= 0 && site->duration_ms <= 0) return;

    /* Construction owns the birth sequence. Re-resolve it instead of relying
     * on whatever animation happened to be left on the entity by a previous
     * state transition. */
    anim = building->animation;
    if (!G_AnimationHasPrimary(anim, "birth"))
        anim = G_GetUnitAnimation(building, "birth");
    if (!anim || anim->interval[1] <= anim->interval[0]) return;
    building->animation = anim;

    duration = site->duration_ms > 0 ? site->duration_ms :
               (float)building->data.UnitBalance->buildTime * 1000.0f;
    fraction = MAX(0.0f, MIN(1.0f, site->progress / duration));
    first = anim->interval[0];
    last = anim->interval[1];
    span = last - first;
    frame = first + (uint32_t)((float)span * fraction);
    if (frame >= last) frame = last - 1;
#ifdef WC3_DEBUG_BUILD
    if (building->s.frame != frame) {
        fprintf(stderr, "WC3_BUILD animation building=%ld id=%.4s type=%d paused=%u progress=%.1f/%.1f health=%.1f/%.1f frame=%u->%u range=%u-%u\n",
                (long)(building - g_edicts), (cstring_t)&building->class_id,
                site->type, site->paused,
                site->progress, duration, building->health.value,
                building->health.max_value, building->s.frame, frame, first, last);
    }
#endif
    building->s.frame = frame;
}

static bool G_StartConstruction(edict_t *builder, edict_t *building, constructionType_t type, bool paused,
                                bool worker_inside) {
    edictStat_s *hp;

    if (!building || (!G_UnitIsStructure(building) &&
                      !((building->svflags & SVF_MONSTER) && builder && G_WorkerCanBuild(builder, building->class_id))))
        return false;
    G_AddConstruction(building);
    hp = &building->health;
    G_GetConstruction(building)->paused = paused;
    G_GetConstruction(building)->type = type;
    G_GetConstruction(building)->primary_builder = NULL;
    G_GetConstruction(building)->worker = NULL;
    G_GetConstruction(building)->worker_spawn_time = 0;
    G_GetConstruction(building)->worker_inside = false;
    G_GetConstruction(building)->consumes_worker = false;
    G_GetConstruction(building)->restore_invulnerable = false;
    G_GetConstruction(building)->restore_paused = false;
    G_GetConstruction(building)->restore_hidden = false;
    G_GetConstruction(building)->worker_release_time = 0;
    G_GetConstruction(building)->progress = 0.0f;
    G_GetConstruction(building)->duration_ms = 0.0f;
    G_GetConstruction(building)->paid = false;
    G_GetConstruction(building)->payer = 0;
    G_GetConstruction(building)->gold = 0;
    G_GetConstruction(building)->lumber = 0;
    building->aiflags |= AI_HOLD_FRAME;
    /* Human Birth emission starts only when a Peasant begins actually working.
     * Orc/Undead/Night Elf buildings still use their autonomous clocks. */
    if (type == CONSTRUCTION_HUMAN) {
        building->s.flags |= EF_MDX_EMISSION_PAUSED | EF_MDX_ANIMATION_PAUSED;
    } else {
        building->s.flags &= ~(EF_MDX_EMISSION_PAUSED | EF_MDX_ANIMATION_PAUSED);
    }
    G_SetHealth(building, MAX(1.0f, hp->max_value * WC3_BUILD_START_LIFE));
    /* Clear any pre-existing damage fire even when the compressed health byte already matched start life (#2802). */
    S_RefreshAbilityLevel(building, FindAbilityByClassname("Afih"));
    G_SetConstructionLoopSound(building, true);

    /* Only the translucent Construction Site Indicator is walk-through. The
     * real construction footprint becomes a route obstacle before the worker
     * begins Repair/build work. Hidden workers and the Human primary builder
     * are excluded from the exit relocation: they may legally work from inside
     * their own footprint, and teleporting them to an exit ring produced a
     * visible horizontal jump at construction start. */
    CM_AddStaticObstacle(building);
    G_TeleportBuildingOccupants(building,
        (worker_inside || type == CONSTRUCTION_HUMAN) ? builder : NULL);

    G_UpdateConstructionAnimation(building);
    return true;
}

static void G_AssignConstructionWorker(edict_t *building, edict_t *worker, bool inside) {
    construction_t *site = G_GetConstruction(building);
    if (!building || !worker) return;
    assert(site);
    site->worker = worker;
    site->worker_spawn_time = worker->spawn_time;
    site->worker_inside = inside;
    site->restore_invulnerable = G_UnitHasFlag(worker, UNIT_FLAG_INVULNERABLE);
    site->restore_paused = G_UnitHasFlag(worker, UNIT_FLAG_PAUSED);
    site->restore_hidden = worker->s.renderfx & RF_HIDDEN;
    worker->build = building;
    worker->goalentity = building;
    if (!inside) return;

    worker->s.renderfx |= RF_HIDDEN;
    G_SetUnitFlag(worker, UNIT_FLAG_PAUSED, true);
    G_SetUnitFlag(worker, UNIT_FLAG_INVULNERABLE, true);
    G_InvalidateUnitShortcutsForUnit(worker);
}

bool G_StartHumanConstruction(edict_t *builder, edict_t *building) {
    if (!builder || !G_StartConstruction(builder, building, CONSTRUCTION_HUMAN, true, false)) return false;
    /* A builder without Repair places the foundation but never works on it. */
    G_GetConstruction(building)->primary_builder = G_UnitHasHumanRepair(builder) ? builder : NULL;
    return true;
}

bool G_StartOrcConstruction(edict_t *builder, edict_t *building) {
    if (!builder || !G_StartConstruction(builder, building, CONSTRUCTION_ORC, false, true)) return false;
    G_AssignConstructionWorker(building, builder, true);
    return true;
}

bool G_StartUndeadConstruction(edict_t *builder, edict_t *building) {
    if (!builder || !G_StartConstruction(builder, building, CONSTRUCTION_UNDEAD, false, false)) return false;
    G_AssignConstructionWorker(building, builder, false);
    G_GetConstruction(building)->worker_release_time = G_Time() + WC3_UNDEAD_BUILD_WORK_MS;
    return true;
}

bool G_StartNagaConstruction(edict_t *builder, edict_t *building) {
    if (!builder || !G_StartConstruction(builder, building, CONSTRUCTION_NAGA, false, true)) return false;
    G_AssignConstructionWorker(building, builder, true);
    return true;
}

bool G_StartNightElfConstruction(edict_t *builder, edict_t *building) {
    if (!builder || !G_StartConstruction(builder, building, CONSTRUCTION_NIGHTELF, false, true)) return false;
    G_AssignConstructionWorker(building, builder, true);
    if (G_UnitRowsHaveClassification(building->data.UnitBalance, building->data.UnitData, "ancient")) {
        G_GetConstruction(building)->consumes_worker = true;
        /* Warsmash removes the Wisp's food contribution as soon as it becomes
         * part of an Ancient. Cancellation restores the worker and its food. */
        G_SetUnitFoodUsed(builder, 0);
    }
    return true;
}

/* Entangle Gold Mine creates a Night Elf building without consuming/owning a
 * Wisp. It still uses the same authoritative autonomous construction clock. */
bool G_StartNightElfOverlayConstruction(edict_t *builder, edict_t *building) {
    return G_StartConstruction(builder, building, CONSTRUCTION_NIGHTELF, false, false);
}

/* Tiny Structures do not attach or consume a builder.  Their timer and
 * construction state belong to the spawned building itself. */
bool G_StartTinyConstruction(edict_t *builder, edict_t *building, float duration_seconds) {
    if (!G_StartConstruction(builder, building, CONSTRUCTION_TINY, false, false)) return false;
    G_GetConstruction(building)->duration_ms = MAX(0.0f, duration_seconds) * 1000.0f;
    building->build = building;
    /* G_StartConstruction initially uses normal UnitBalance buildTime.
     * Refresh the first presentation frame after applying this ability's
     * authored duration, before construction is published to clients. */
    G_UpdateConstructionAnimation(building);
    return true;
}

static edict_t *G_ConstructionWorker(edict_t *building) {
    construction_t *site = G_GetConstruction(building);
    edict_t *worker;

    if (!building || !(worker = site->worker)) return NULL;
    if (!worker->inuse || worker->spawn_time != site->worker_spawn_time) {
        site->worker = NULL;
        site->worker_spawn_time = 0;
        site->worker_inside = false;
        site->worker_release_time = 0;
        return NULL;
    }
    return worker;
}

/* Restore the worker's pre-build flags and put an inside worker on a legal exit if its producer survives. */
static void G_RestoreConstructionWorker(edict_t *worker, edict_t *building, construction_t const *site, bool use_exit) {
    G_SetUnitFlag(worker, UNIT_FLAG_PAUSED, site->restore_paused);
    G_SetUnitFlag(worker, UNIT_FLAG_INVULNERABLE, site->restore_invulnerable);
    if (site->restore_hidden) worker->s.renderfx |= RF_HIDDEN;
    else worker->s.renderfx &= ~RF_HIDDEN;
    G_InvalidateUnitShortcutsForUnit(worker);
    if (site->consumes_worker && worker->data.UnitBalance)
        G_SetUnitFoodUsed(worker, worker->data.UnitBalance->foodUsed);

    if (site->worker_inside && use_exit) {
        vec2_t origin;
        float angle;
        if (SP_FindUnitExitPosition(building, worker, &origin, &angle)) {
            worker->s.origin2 = origin;
            worker->s.angle = worker->facing = angle - M_PI;
        }
    }
    gi.LinkEntity(worker);
    worker->build = NULL;
    if (worker->goalentity == building) worker->goalentity = NULL;
}

static void G_ReleaseConstructionWorker(edict_t *building, bool completed) {
    construction_t *site = G_GetConstruction(building);
    if (!site) return;
    edict_t *worker = G_ConstructionWorker(building);
    construction_t const released = *site;
    site->worker = NULL;
    site->worker_spawn_time = 0;
    site->worker_inside = false;
    site->worker_release_time = 0;
    if (!worker) return;
    if (completed && released.consumes_worker) {
        /* The Wisp was already removed from Food Used at construction start. */
        G_FreeEdict(worker);
        return;
    }
    bool const still_working = released.worker_inside || worker->goalentity == building;
    G_RestoreConstructionWorker(worker, building, &released, true);
    if (!still_working) return;
    /* Fix (#2768): execute any Shift-queued order (such as a second Burrow) before Orc auto-harvest. */
    if (G_UnitQueuedOrderCount(worker) && G_UnitStartNextQueuedOrder(worker)) return;
    /* Fix (#1705): 1.29.2 sent a Peon out of its finished Burrow to the nearest mine with the current order harvest,
     * 1162 away; it stood idle here. Peasants stay idle after a Farm (econ-build-return.j); one that cannot mine or
     * finds no mine stands as before. A Wisp out of its Moon Well and a Mur'gul Slave out of its Coral Bed stand idle
     * in 1.29.2 too, order 0 (econ-build-return-inside.j, #1960). */
    if (completed && released.type == CONSTRUCTION_ORC && harvest_auto_start_gold(worker)) {
        /* Fix (#2123): 1.29.2 fired the nameless immediate order 851974 for the Peon first (econ-build-order.j). */
        G_PublishIssuedImmediateOrder(worker, ORDER_ID_NAMELESS, worker->s.player, "");
        G_PublishIssuedTargetOrder(worker, G_OrderId("harvest"), worker->goalentity, worker->s.player, "harvest");
        return;
    }
    if (worker->stand) worker->stand(worker);
}

/* The completed structure has already given food and score, but workers stay in their build states
 * until both finish scopes have run. The old construction record is stack-owned across callbacks. */
static void G_FinishScriptConstruction(constructionFinish_t *finish, construction_t const *site) {
    edict_t *worker = finish->worker;
    uint32_t const before = G_GetCurrentOrderId(worker);
    G_PushConstructionFinish(finish);
    G_RunConstructionFinishEvents(finish->building);
    G_PopConstructionFinish(finish);
    if (!G_ConstructionUnitCurrent(worker, finish->worker_serial)) return;
    bool const producer_live = G_ConstructionUnitCurrent(finish->building, finish->building_serial);
    G_RestoreConstructionWorker(worker, finish->building, site, producer_live);
    if (G_GetCurrentOrderId(worker) == before || finish->move_held)
        G_ResumeConstructionWorker(finish, producer_live && !finish->move_held && site->type == CONSTRUCTION_ORC);
}

/* The Peasant's work move owns Human construction, not the building's timer.
 * Publish whether any worker is *actually working* so render particles cannot
 * continue on a held Birth frame after the final Peasant moves away. */
static void G_UpdateHumanConstructionEmitterState(edict_t *building) {
    construction_t *site = G_GetConstruction(building);
    bool working = false;
    bool const was_paused = (building->s.flags & EF_MDX_EMISSION_PAUSED) != 0;
#ifdef WC3_DEBUG_BUILD
    static uint32_t last_status_log[MAX_ENTITIES];
    edict_t const *working_worker = NULL;
#endif

    if (site->type != CONSTRUCTION_HUMAN) return;
    if (!G_UnitHasFlag(building, UNIT_FLAG_PAUSED) && !S_UnitIsFreezingBreathFrozen(building)) {
        FOR_LOOP(i, globals.num_edicts) {
            edict_t const *worker = &g_edicts[i];
            if (S_RepairWorkerAdvancingHumanConstruction(worker, building)) {
                working = true;
#ifdef WC3_DEBUG_BUILD
                working_worker = worker;
#endif
                break;
            }
        }
    }
    if (working) building->s.flags &= ~(EF_MDX_EMISSION_PAUSED | EF_MDX_ANIMATION_PAUSED);
    else building->s.flags |= EF_MDX_EMISSION_PAUSED | EF_MDX_ANIMATION_PAUSED;
#ifdef WC3_DEBUG_BUILD
    if (was_paused != !working) {
        fprintf(stderr, "WC3_BUILD emitter building=%ld id=%.4s paused=%u->%u worker=%ld progress=%.1f health=%.1f/%.1f frame=%u build=%ld\n",
                (long)(building - g_edicts), (cstring_t)&building->class_id,
                was_paused, !working,
                working_worker ? (long)(working_worker - g_edicts) : -1L,
                site->progress, building->health.value,
                building->health.max_value, building->s.frame,
                building->build ? (long)(building->build - g_edicts) : -1L);
    }
    if (!working) {
        uint32_t const number = (uint32_t)(building - g_edicts);
        uint32_t const now = (uint32_t)G_Time();
        if (number < MAX_ENTITIES &&
            (!last_status_log[number] || now < last_status_log[number] ||
             now - last_status_log[number] >= 1000)) {
            animation_t const *anim = building->animation;
            last_status_log[number] = now;
            fprintf(stderr, "WC3_BUILD paused-status building=%u id=%.4s time=%u progress=%.1f duration=%.1f health=%.1f/%.1f frame=%u anim=%s range=%u-%u flags=0x%08x worker=%ld build=%ld\n",
                    number, (cstring_t)&building->class_id, now,
                    site->progress, site->duration_ms,
                    building->health.value, building->health.max_value, building->s.frame,
                    anim && anim->name[0] ? anim->name : "<none>",
                    anim ? anim->interval[0] : 0, anim ? anim->interval[1] : 0,
                    building->s.flags,
                    site->worker ? (long)(site->worker - g_edicts) : -1L,
                    building->build ? (long)(building->build - g_edicts) : -1L);
        }
    }
#endif
    if (was_paused != !working) G_InvalidateUnitInfoPanel(building);
}

/* A construction's length in ms: a Tiny Structure's own duration, else the type's buildTime. */
static float construction_duration(edict_t const *building, construction_t const *site) {
    return MAX(1.0f, site->duration_ms > 0 ? site->duration_ms : (float)building->data.UnitBalance->buildTime * 1000.0f);
}

/* UnitSetConstructionProgress: retail 1.29.2 sets progress and life = min(max, start + frac * max) (#2785). */
void G_SetConstructionProgress(edict_t *building, float fraction) {
    construction_t *site = G_GetConstruction(building);
    if (!site || !building->data.UnitBalance) return;
    float const clamped = MAX(0.0f, MIN(1.0f, fraction)), max_hp = building->health.max_value;
    site->progress = clamped * construction_duration(building, site);
    if (max_hp > 0.0f) G_SetHealth(building, MIN(max_hp, MAX(1.0f, max_hp * WC3_BUILD_START_LIFE) + clamped * max_hp));
    G_UpdateConstructionAnimation(building);
    G_InvalidateUnitInfoPanel(building);
    if (fraction >= 1.0f) G_CompleteConstruction(building);
}

void G_RunConstructionFrame(edict_t *building) {
    construction_t *site = G_GetConstruction(building);
    float duration, hp_gain;
    edictStat_s *hp;

    if (!building || !site) return;
    G_UpdateHumanConstructionEmitterState(building);
    if (G_UnitHasFlag(building, UNIT_FLAG_PAUSED) || S_UnitIsFreezingBreathFrozen(building) ||
        !building->data.UnitBalance) return;

    duration = construction_duration(building, site);
    hp = &building->health;
    /* Check the cheat before the Human paused-strategy gate: construction
     * state, not a worker behavior, owns instant completion. */
    if (G_PlayerInstantBuild(building->s.player)) {
        site->progress = duration;
        G_SetHealth(building, hp->max_value);
        G_UpdateConstructionAnimation(building);
        G_CompleteConstruction(building);
        return;
    }

    if (site->paused) return;
    if (site->type != CONSTRUCTION_ORC &&
        site->type != CONSTRUCTION_UNDEAD &&
        site->type != CONSTRUCTION_NIGHTELF &&
        site->type != CONSTRUCTION_NAGA &&
        site->type != CONSTRUCTION_TINY) return;

    if (site->type == CONSTRUCTION_UNDEAD &&
        site->worker_release_time &&
        G_Time() >= site->worker_release_time) {
        G_ReleaseConstructionWorker(building, false);
    }

    site->progress += (float)FRAMETIME * G_PlayerWorkRate(building->s.player); /* warpten: 16 times */
    hp_gain = (hp->max_value - MAX(1.0f, hp->max_value * WC3_BUILD_START_LIFE)) *
              ((float)FRAMETIME * G_PlayerWorkRate(building->s.player) / duration);
    hp->value = MIN(hp->max_value, hp->value + MAX(0.0f, hp_gain));
    G_UpdateConstructionAnimation(building);
    if (site->progress >= duration) G_CompleteConstruction(building);
}

/* Construction teardown releases Human Repair participants and any race-owned
 * worker before the target enters death/completion cleanup; otherwise workers
 * retain pointers to an entity whose construction state no longer exists. */
void G_StopConstruction(edict_t *building) {
    construction_t *site = G_GetConstruction(building);
    if (!building || !site) return;
#ifdef WC3_DEBUG_BUILD
    fprintf(stderr, "WC3_BUILD construction-stop building=%ld id=%.4s type=%d health=%.1f/%.1f progress=%.1f primary=%ld build=%ld\n",
            (long)(building - g_edicts), (cstring_t)&building->class_id, site->type,
            building->health.value, building->health.max_value, site->progress,
            site->primary_builder ? (long)(site->primary_builder - g_edicts) : -1L,
            building->build ? (long)(building->build - g_edicts) : -1L);
#endif

    FILTER_EDICTS(worker, worker->inuse && worker != building && worker->build == building) {
        buildwork_t const *work = G_GetBuildwork(worker);
        if (!work || !work->ability) continue;
        if (S_WorkCastActive(worker)) continue; /* its next think finds the site gone and raises FINISH (#3201) */
        S_CancelRepair(worker);
        if (worker->stand) worker->stand(worker);
    }

    G_ReleaseConstructionWorker(building, false);

    /* The construction info panel historically used a self-linked build queue.
     * Clear it before unit_die() walks production/revival ownership. */
    if (building->build == building) building->build = NULL;
    G_SetConstructionLoopSound(building, false);
    G_FreeConstruction(building);
    building->aiflags &= ~AI_HOLD_FRAME;
    building->s.flags &= ~(EF_MDX_EMISSION_PAUSED | EF_MDX_ANIMATION_PAUSED);
}

/* The hit points a building under construction loses to damage count against its cancel refund, healed or not; a
 * script setting its life lower (SetWidgetLife) takes nothing (1.29.2, construct-refund.j). */
void G_ConstructionDamaged(edict_t *building, float damage) {
    construction_t *site = G_GetConstruction(building);
    if (site && damage > 0.0f) site->damage += damage;
}

void G_CompleteConstruction(edict_t *building) {
    construction_t *building_site = G_GetConstruction(building);
    gameClient_t *client;
    edict_t *hidden_construction_worker = NULL;
    construction_t released = {0};
    bool legacy;

    if (!building) return;
    constructionFinish_t finish = { .building = building, .building_serial = building->serial };
    bool const scripted = level.vm != NULL;
    /* Human construction has explicit construction state.  The still-legacy
     * Orc/Night Elf/Undead build path marks an in-progress structure by
     * self-linking building->build.  Both lifecycles must converge here so
     * completion grants supply and publishes CONSTRUCT_FINISH exactly once. */
    legacy = building->build == building;
    if (!building_site && !legacy) return;
    if (WC3_TUTORIAL_DEBUG_ENABLED()) {
        fprintf(stderr,
                "WC3_QUEST_BUILD complete-enter building=%ld id=%.4s player=%u legacy=%d active=%d primary_builder=%ld build_link=%ld health=%.1f/%.1f\n",
                (long)(building - globals.edicts), (cstring_t)&building->class_id,
                (unsigned)building->s.player, legacy, (building_site != NULL),
                building_site && building_site->primary_builder
                    ? (long)(building_site->primary_builder - globals.edicts) : -1L,
                building->build ? (long)(building->build - globals.edicts) : -1L,
                building->health.value, building->health.max_value);
    }
    client = G_GetPlayerClientByNumber(building->s.player);
    if (client && client->ps.number != building->s.player) client = NULL;
    if (building_site) {
        edict_t *worker = G_ConstructionWorker(building);
        if (building_site->worker_inside) hidden_construction_worker = worker;
        /* Burrow and Moon Well workers are still inside when 1.29.2 calls the finish triggers.
         * Keep the existing release path for summoners, consumed Wisps and other structures. */
        if (scripted && hidden_construction_worker && !building_site->consumes_worker &&
            (building_site->type == CONSTRUCTION_ORC || building_site->type == CONSTRUCTION_NIGHTELF)) {
            released = *building_site;
            finish.worker = worker;
            finish.worker_serial = worker->serial;
            finish.hold_move = released.type == CONSTRUCTION_ORC;
        } else G_ReleaseConstructionWorker(building, true);
    }
    bool const damaged = building_site && building_site->damage > 0.0f;
    G_SetConstructionLoopSound(building, false);
    G_FreeConstruction(building);
    building->aiflags &= ~AI_HOLD_FRAME;
    building->s.flags &= ~(EF_MDX_EMISSION_PAUSED | EF_MDX_ANIMATION_PAUSED);
    if (building->build == building) building->build = NULL;
    /* Retail 1.29.2 preserves construction damage on completion instead of healing to full (#2785, probe-construct2.txt).
     * Refresh building fire when damaged completion skips G_SetHealth so structures below 75% ignite once done (#2802). */
    if (!damaged) G_SetHealth(building, building->health.max_value);
    else S_RefreshAbilityLevel(building, FindAbilityByClassname("Afih"));
	/* A Birth construction site is walk-through in retail.  Its authored
	 * footprint becomes a static route obstacle only when the building is
	 * complete. */
    CM_AddStaticObstacle(building);
	if (building->stand) building->stand(building);
    G_TeleportBuildingOccupants(building, hidden_construction_worker);
#ifdef WC3_DEBUG_AI
    fprintf(stderr, "WC3_DEBUG_AI construction complete building=%ld id=%.4s player=%u\n",
        (long)(building - g_edicts), (cstring_t)&building->class_id, building->s.player);
#endif
    G_BOT_TRACE(building->s.player, NULL, "building_completed",
               "building=%ld type=%.4s point=(%.1f,%.1f)",
               (long)(building - g_edicts), (cstring_t)&building->class_id,
               building->s.origin2.x, building->s.origin2.y);
    G_SetUnitFoodMade(building, building->data.UnitBalance->foodMade);
    G_QueueOwnerUISound(building, "JobDoneSound");
    G_SendOwnerMinimapAlert(building);
    G_PlayerScoreStructureBuilt(building);
    if (scripted) {
        G_FinishScriptConstruction(&finish, &released);
        if (!G_ConstructionUnitCurrent(building, finish.building_serial)) return;
    } else {
        G_PublishEvent(building, EVENT_PLAYER_UNIT_CONSTRUCT_FINISH);
        G_PublishEvent(building, EVENT_UNIT_CONSTRUCT_FINISH);
    }
    G_BotUnitReady(building); /* a computer's Farm and Altar issued stop and 851974 here in 1.29.2 (#1008) */
    if (WC3_TUTORIAL_DEBUG_ENABLED()) {
        food_t const *ledger = G_GetFood(building); /* Buildings without food supply own no ledger. */
        fprintf(stderr,
                "WC3_QUEST_BUILD complete-publish building=%ld id=%.4s player=%u event=%u build_link=%ld food_made=%d\n",
                (long)(building - globals.edicts), (cstring_t)&building->class_id,
                (unsigned)building->s.player, (unsigned)EVENT_PLAYER_UNIT_CONSTRUCT_FINISH,
                building->build ? (long)(building->build - globals.edicts) : -1L,
                ledger ? ledger->made : 0);
    }
    if (client) {
        edict_t *clent = G_GetPlayerEntityByNumber(client->ps.number);
        G_InvalidateCommands(client);
        G_RefreshResourceBar(clent);
        Get_Portrait_f(clent);
    }
}
