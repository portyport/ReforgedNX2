/*
 * card_lit.c — the green frame of a command card: 1.29.2 lays it round the button of what the unit does now. And the
 * dark buttons of a spell that is still on and of what a net or roots keep the unit from.
 *
 * Ours laid the frame round every ability that was switched on, every form's way back and every autocast, and round Move
 * or Stop for a unit that walked up to its spell or channelled it (#3310). Measured with
 * tools/parity/probes/input-lit-buttons.j; docs/games/warcraft-3/command-card-layout.md, "The lit button".
 */

#include "hud/card_lit.h"
#include "../skills/s_skills.h"
#include "../units/ability_off.h"

/* Has the unit Move on its card? If not, 1.29.2 never lights its Stop either, though a tower's or a Burrow's cancels an
 * attack (#3307): ours lit it on all of them but the Arcane Tower (#2424). */
bool G_CardUnitMoves(edict_t const *ent) {
    return ent->data.UnitBalance->speed > 0 && !(ent->aiflags & AI_IMMOBILE);
}

/* Sets the button's engaged, and its active where the client must not light it. What runs by a move of its own, as Move,
 * Attack, Patrol and Repair do, the client lights by itself: that button's active is the running move's ability. */
void G_LightCommandButton(edict_t *ent, uint32_t code, ability_t const *ability, gameCommandButton_t *button) {
    uint32_t const spell = S_UnitOrderedSpell(ent);
    bool const holds = ent->orders && ent->orders->holding_position, hides = S_ShadowMeldHideOrdered(ent);
    button->active = (uint8_t)GetAbilityIndex(ability ? ability->proc : NULL);
    button->engaged = 0;
    if (!ability || button->research) return;
    /* Hold Position and Hide outlast their orders, Hold after combat has returned the unit to idle as well. */
    if (ability->proc == CAbilityHoldPosition)
        button->engaged = holds;
    else if (ability->proc == CAbilityShadowMeld || ability->proc == CAbilityShadowMeldAkama)
        button->engaged = hides;
    /* Stop stands for the idle unit, which a channel's caster is not, though it stands. A Blademaster in his
     * Bladestorm is one (#3343). */
    else if (ability->proc == CAbilityStop)
        button->engaged = G_CardUnitMoves(ent) && !holds && !hides && !spell && ent->currentmove &&
                          (ent->currentmove->think == ai_stand || S_UnitWhirlsIdly(ent));
    /* Fix (#3314): a gold trip runs by the moves of the mine's ability, which no button names, so Gather stayed plain. */
    else if (ability->proc == CAbilityHarvest)
        button->engaged = G_GetCurrentOrderId(ent) == G_OrderId("harvest");
    else button->engaged = spell && spell == code;
    /* The way to a spell's target is the spell's, though it runs by the move of Move. */
    if (spell && ability->proc == CAbilityMove) button->active = UINT8_MAX;
}

/* Fix (#3343): Bladestorm's button is off the card while the Blademaster whirls (input-own-buff.j, stage 11: 5 s into
 * it, the cooldown reset at 2 s). Ours kept it, bright. Returns how many buttons are left. */
uint8_t G_HideRunningSpells(edict_t *ent, gameCommandButton_t *buttons, uint8_t count) {
    uint8_t left = 0;
    if (!S_UnitWhirls(ent)) return count;
    FOR_LOOP(i, count) {
        cstring_t const command = buttons[i].command;
        abilityitem_t const item = strlen(command) == 4 ? S_AbilityItem(FS_SLKKey(command)) : MAKE(abilityitem_t, 0);
        if (!buttons[i].research && item.ability && item.ability->proc == CAbilityWhirlwind) continue;
        buttons[left++] = buttons[i];
    }
    memset(buttons + left, 0, sizeof(*buttons) * (count - left));
    return left;
}

/* Fix (#3315): 1.29.2 darkens Wind Walk, Divine Shield, Avatar and Chemical Rage while they are on, when it takes no
 * other cast of them (input-own-buff.j). Ours left them bright, and a click did nothing. */
void G_DarkenRunningSpells(edict_t *ent, gameCommandButton_t *buttons, uint8_t count) {
    FOR_LOOP(i, count) {
        if (buttons[i].research || buttons[i].indicator || strlen(buttons[i].command) != 4) continue;
        abilityitem_t const item = S_AbilityItem(FS_SLKKey(buttons[i].command));
        abilityCall_t const call = { .item = &item };
        if (item.ability && S_AbilityMessage(ent, A_SPELL_RUNNING, &call)) buttons[i].disabled = 1;
        if (G_UnitAbilityIsOff(ent, FS_SLKKey(buttons[i].command))) buttons[i].disabled = 1;
    }
}

/* Fix (#2139): under a net and Entangling Roots 1.29.2 darkens Build and what S_BindBarsAbility names, and under roots
 * Attack too (input-held-cards.j). Blink stays bright, and its click is refused with a message. Ours left all bright. */
void G_DarkenHeldWork(edict_t *ent, gameCommandButton_t *buttons, uint8_t count) {
    if (!S_BindBarsWork(ent)) return;
    FOR_LOOP(i, count) {
        cstring_t const command = buttons[i].command;
        abilityitem_t const item = strlen(command) == 4 ? S_AbilityItem(FS_SLKKey(command)) : MAKE(abilityitem_t, 0);
        if (buttons[i].research || buttons[i].indicator) continue;
        if (!strcmp(command, STR_CmdBuild) || (S_UnitIsEntanglingRooted(ent) && !strcmp(command, STR_CmdAttack)) ||
            (item.ability && item.ability->proc != CAbilityBlink && S_BindBarsAbility(ent, item.code)))
            buttons[i].disabled = 1;
    }
}
