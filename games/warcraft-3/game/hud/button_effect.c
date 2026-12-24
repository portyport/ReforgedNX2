/*
 * button_effect.c - CreateCommandButtonEffect's highlight on a command button, and TriggerRegisterCommandEvent, which
 * runs a trigger when a player clicks one. The Reforged missions use the pair to teach a button: it glows until the
 * player has pressed it. Both name the button by an ability and an order, as the script knows it.
 */
#include "hud/button_effect.h"
#include "hud/command_card_refresh.h"

extern player_t *currentplayer;

static struct { cstring_t order, button; } const be_orders[] = {
    { "move", STR_CmdMove }, { "attack", STR_CmdAttack }, { "attackground", STR_CmdAttackGround },
    { "stop", STR_CmdStop }, { "holdposition", STR_CmdHoldPos }, { "patrol", STR_CmdPatrol },
    { "setrally", STR_CmdRally }, { "rally", STR_CmdRally }, { "cancel", STR_CmdCancel },
    { "selectskill", STR_CmdSelectSkill },
};

bool G_ButtonOfCode(uint32_t code, bool learn, buttonName_t out) {
    snprintf(out, sizeof(buttonName_t), "%s%.4s", learn ? "learn:" : "", code ? (cstring_t)&code : "");
    if (!code) out[0] = '\0';
    return code != 0;
}

bool G_ButtonOfOrder(uint32_t ability, cstring_t order, buttonName_t out) {
    uint32_t const unit = order && *order ? G_UnitIdByName(order) : 0;
    out[0] = '\0';
    if (unit) return G_ButtonOfCode(unit, false, out);
    if (ability) return G_ButtonOfCode(ability, false, out);
    FOR_LOOP(i, sizeof(be_orders) / sizeof(*be_orders))
        if (order && !strcasecmp(order, be_orders[i].order)) return strlcpy(out, be_orders[i].button, sizeof(buttonName_t)) > 0;
    fprintf(stderr, "WC3: no command button for the order '%s'\n", order ? order : "");
    return false;
}

/* A card button's name. Its command is a rawcode, with ":off" for what is switched on, or a Cmd word; a hero's skill
 * to learn has the same rawcode as the skill's own button and is told by research. */
static bool be_name(cstring_t command, bool research, buttonName_t out) {
    size_t const len = command ? strlen(command) : 0;
    uint32_t code = 0;
    out[0] = '\0';
    if (len != 4 && !(len == 8 && !strcmp(command + 4, ":off"))) {
        strlcpy(out, command ? command : "", sizeof(buttonName_t));
        return out[0] != '\0';
    }
    memcpy(&code, command, sizeof(code));
    return G_ButtonOfCode(code, research && G_AbilityData(code)->id == code, out);
}

static void be_redraw(void) {
    FOR_LOOP(i, game.max_clients) {
        edict_t *clent = G_GetPlayerEntityByNumber(i);
        if (clent && clent->client && clent->client->connected) G_RefreshCommandCardPreservingMode(clent);
    }
}

buttonEffect_t *G_AddButtonEffect(cstring_t button) {
    if (!button || !*button || (currentplayer && !PLAYER_CLIENT(currentplayer)->connected)) return NULL;
    FOR_LOOP(i, MAX_BUTTON_EFFECTS) {
        buttonEffect_t *effect = &level.button_effects[i];
        if (effect->button[0]) continue;
        strlcpy(effect->button, button, sizeof(effect->button));
        effect->viewer = currentplayer ? currentplayer->number + 1 : 0;
        be_redraw();
        return effect;
    }
    fprintf(stderr, "WC3: all %u command button effects are in use\n", (unsigned)MAX_BUTTON_EFFECTS);
    return NULL;
}

void G_RemoveButtonEffect(buttonEffect_t *effect) {
    if (!effect || !effect->button[0]) return;
    effect->button[0] = '\0';
    be_redraw();
}

bool G_ButtonHasEffect(gameClient_t const *viewer, gameCommandButton_t const *button) {
    buttonName_t name;
    if (!be_name(button->command, button->research, name)) return false;
    FOR_LOOP(i, MAX_BUTTON_EFFECTS) {
        buttonEffect_t const *effect = &level.button_effects[i];
        if (!strcmp(effect->button, name) && (!effect->viewer || (viewer && effect->viewer == viewer->ps.number + 1))) return true;
    }
    return false;
}

void G_ButtonClicked(edict_t *unit, cstring_t command, bool research) {
    buttonName_t name;
    if (!be_name(command, research, name)) return;
    FOR_EACH_EVENT(event)
        if (event->type == EVENT_COMMAND_BUTTON_CLICK && event->variable && !strcmp(event->variable, name))
            G_PublishEventResponse(unit, EVENT_COMMAND_BUTTON_CLICK, event);
}
