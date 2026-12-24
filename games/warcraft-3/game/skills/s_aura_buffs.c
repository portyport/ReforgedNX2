#include "s_skills.h"

#define AB_ID_SPIKED_CARAPACE MAKEFOURCC('A', 'U', 't', 's')

/* Each aura's buff on a recipient, as the shared aura cadence leaves it (s_aura_art.c). 1.29.2's UnitCountBuffsEx counts
 * Slow Aura's as a negative aura and every other as a positive one; its info panel draws no icon for Aura of Blight's
 * Babr, though the buff has a Buffart, and orders Basl, Bakb, BOac (aura-recipient-rules.j, input-aura-each-art.j). */
static struct {
    uint32_t (*of)(edict_t *);
    bool negative, no_icon;
} const aura_buff_of[] = {
    { S_BrillianceAuraBuff },
    { S_DevotionAuraBuff },
    { S_UnholyAuraBuff },
    { S_EnduranceAuraBuff },
    { S_VampiricAuraBuff },
    { S_ThornsAuraBuff },
    { S_TrueshotAuraBuff },
    { S_SlowAuraBuff, .negative = true },
    { S_WarDrumsAuraBuff },
    { S_CommandAuraBuff },
    { S_BlightAuraBuff, .no_icon = true },
};
enum { AURA_BUFF_COUNT = sizeof(aura_buff_of) / sizeof(*aura_buff_of) };

/* Count each family once, even when both an item and a Hero grant Endurance (#2044). */
int32_t S_CountAuraBuffs(edict_t *unit, bool positive) {
    int32_t count = 0;
    FOR_LOOP(i, AURA_BUFF_COUNT) if (aura_buff_of[i].negative != positive && aura_buff_of[i].of(unit)) count++;
    return count;
}

/* The buffs the info panel draws as virtual icons, at most `max` of them. */
uint32_t S_AuraBuffIcons(edict_t *unit, uint32_t *buffs, uint32_t max) {
    uint32_t count = 0;
    FOR_LOOP(i, AURA_BUFF_COUNT) {
        uint32_t const buff = aura_buff_of[i].no_icon ? 0 : aura_buff_of[i].of(unit);
        if (buff && count < max) buffs[count++] = buff;
    }
    return count;
}

/* Whether `unit` carries `buff` from a passive aura. Auras act from a cache and put no status on the unit, so
 * GetUnitAbilityLevel(u, 'BHad') read 0 where 1.29.2 reads 1 for every unit inside the aura, the Hero included
 * (#1840). Spiked Carapace's BUts is on the Crypt Lord who has it. */
bool S_UnitHasAuraBuff(edict_t *unit, uint32_t buff) {
    abilityAliasRef_t spiked;
    cstring_t id;

    if (!unit || !unit->inuse || !buff) return false;
    if (buff == MAKEFOURCC('B','o','a','r') && S_RegenGridHasBuff(unit, buff)) return true;
    FOR_LOOP(i, AURA_BUFF_COUNT) if (aura_buff_of[i].of(unit) == buff) return true;
    spiked = S_ResolveAbilityAlias(unit, AB_ID_SPIKED_CARAPACE);
    id = spiked.level ? G_AbilityLevel(spiked.alias, spiked.level)->buffID : NULL;
    return id && strlen(id) >= 4 && MAKEFOURCC(id[0], id[1], id[2], id[3]) == buff;
}
