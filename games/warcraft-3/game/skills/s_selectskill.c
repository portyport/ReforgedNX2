#include "s_skills.h"

/* Both research clicks and submenu commands used to replace the card after every rank. Learning
 * dirties the card, so let its existing refresh draw the next ranks until the last point is spent. */
void S_SelectHeroSkill(edict_t *clent, uint32_t code) {
    gameClient_t *client = clent->client;
    edict_t *hero = G_GetMainSelectedUnit(client);
    G_HeroLearnSkill(hero, code);
    if (client->menu.cmdbutton == S_SelectHeroSkill && G_UnitIsHero(hero) && hero->unit_state->hero.skillpoints)
        return;
    Get_Commands_f(clent);
}

/* Collect learnable Hero skill buttons and spread colliding Researchbuttonpos cells as 1.29.2 does
 * (CommandCard_Place, reserving Cancel's cell first). Previously ui_selectskill wrote buttons directly,
 * so colliding skills covered each other and hid custom hero trees such as Footman Frenzy's H00F (#2774). */
static uint8_t SelectSkillButtons(edict_t *ent, gameCommandButton_t *buttons, uint8_t max_buttons) {
    gameCommandButton_t cancel;
    uint32_t taken = 0;
    uint8_t count = 0;
    cstring_t abils = ent && G_UnitIsHero(ent) && ent->data.UnitAbilities ? ent->data.UnitAbilities->heroAbilList : NULL;

    if (!abils || !buttons || !max_buttons) return 0;
    PARSE_LIST(abils, abil, parse_segment) {
        char abil_name[5] = { 0 };
        uint32_t abilcode = 0, next_level = 0, required_level = 0;
        heroSkillState_t state;
        gameCommandButton_t *button;

        if (strlen(abil) != 4 || count >= max_buttons) continue;
        memcpy(&abilcode, abil, sizeof(abilcode));
        abilcode = S_EngineeringResolve(ent, abilcode);
        memcpy(abil_name, &abilcode, sizeof(abilcode));
        state = G_HeroSkillState(ent, abilcode, &next_level, &required_level);
        /* Player-wide availability suppresses learning as well as later use. */
        if (state == HERO_SKILL_ABSENT || state == HERO_SKILL_DISABLED || state == HERO_SKILL_MAXED) continue;
        button = &buttons[count];
        if (!G_BuildCommandButton(ent, abil_name, true, next_level, button)) continue;
        button->number = next_level;
        /* Measured in 1.29.2: omitted Researchbuttonpos defaults to 0,0 before collision resolution. */
        if (button->x == 255 || button->y == 255) button->x = button->y = 0;
        if (state != HERO_SKILL_AVAILABLE) button->disabled = 1;
        if (state == HERO_SKILL_LEVEL_LOCKED) {
            char line[64];
            snprintf(line, sizeof(line), "|cffffcc00Requires: Level %u|r", (unsigned)required_level);
            UI_AppendTooltipRequirement(button, line, false);
        }
        count++;
    }
    if (G_BuildCommandButton(ent, STR_CmdCancel, false, 0, &cancel)) taken = G_CommandButtonCellBit(&cancel);
    return G_ResolveCommandButtonCollisions(buttons, count, taken);
}

void ui_selectskill(gameClient_t *client) {
    edict_t *ent = G_GetMainSelectedUnit(client);
    gameCommandButton_t buttons[COMMAND_CARD_CELLS];
    uint8_t count;

    if (!ent || !G_UnitIsHero(ent) || !ent->data.UnitAbilities || !ent->data.UnitAbilities->heroAbilList) return;
    count = SelectSkillButtons(ent, buttons, COMMAND_CARD_CELLS);
    UI_SetGamepadBuildMenu(true);
    FOR_LOOP(i, count) UI_WriteCommandButtonFrame(&buttons[i]);
    UI_SetGamepadBuildMenu(false);
    UI_AddCommandButton(STR_CmdCancel);
    UI_WriteTooltipFrame();
}

BZ_COMMAND_PROC(AbilitySelectSkill) {
    if (!clent || !clent->client) return;
    clent->client->menu.cmdbutton = S_SelectHeroSkill;
    clent->client->menu.refresh = AbilitySelectSkill_Command;
    if (clent->client->connected) UI_WRITE_LAYER(clent, ui_selectskill, LAYER_COMMANDBAR);
}
