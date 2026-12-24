/* units/hero_death.c - Units\CommandStrings.txt's Herodeath line that 1.29.2 prints when a Hero's death time ends
 * (docs/games/warcraft-3/hero-death-message.md, probe tools/parity/probes/hero-death-message.j). */
#include "g_local.h"
#include "audio/race_warning.h"
#include "units/hero_death.h"

/* Herodeath's two %s and one %d, filled without making a map's line (war3mapSkin.txt [Errors]) a C format string:
 * %% is a percent sign, and a line with any other conversion is refused rather than printed half filled. */
static bool hero_death_fill(char *out, size_t size, cstring_t format, cstring_t const words[2], int32_t level) {
    uint32_t used = 0, pos = 0;
    bool number = false;
    for (; *format && pos + 1 < size; format++) {
        int written = 0;
        if (*format != '%') {
            out[pos++] = *format;
            continue;
        }
        format++;
        if (*format == '%')
            out[pos++] = '%';
        else if (*format == 's' && used < 2) {
            /* The stock notice matches two spaces after the name. A scripted colour reset contributes
             * no space itself (#2170). Leave a map's own formatting and unspaced languages alone. */
            bool gap = !used && format[1] == ' ' && !G_MapSkinText("Errors", "Herodeath");
            written = snprintf(out + pos, size - pos, "%s%s", words[used++], gap ? " " : "");
        } else if (*format == 'd' && !number)
            number = true, written = snprintf(out + pos, size - pos, "%d", level);
        else
            return false;
        pos = MIN(pos + (uint32_t)MAX(written, 0), (uint32_t)size - 1);
    }
    out[pos] = '\0';
    return true;
}

/* 1.29.2 printed the line when the Hero's death time ended (UnitData's death, the Death clip), not at the blow: to
 * its owner and to each player with ALLIANCE_HELP_RESPONSE set both ways between them (one way printed nothing), so
 * to allies and not to enemies. ALLIANCE_PASSIVE does not count: asking for it printed the Heroes of Neutral Passive,
 * which is at peace with everyone, while 1.29.2 stayed silent (#2916). A map that gives a neutral owner the flag
 * gets its lines. Each reader gets its own race's words (Human and Night Elf "has fallen.", Orc "has been
 * slain.", Undead "has been killed.") and the owner's name in the colour that reader sees it in; the line stays in
 * the Message Log. UnitUI's hideHeroDeathMsg (TFT) keeps a Hero type silent. */
void G_HeroDeathMessage(edict_t const *hero) {
    gameClient_t *owner = G_GetPlayerClientByNumber(hero->s.player);
    UnitUI_t const *ui = hero->data.UnitUI;
    if (!owner || owner->ps.number != hero->s.player || !hero->unit_state || (ui && ui->hideHeroDeathMsg)) return;
    G_PlayHeroDeathWarning(hero->s.player);
    FOR_LOOP(i, game.max_clients) {
        gameClient_t *reader = game.clients + i;
        cstring_t format;
        char name[G_COLOR_NAME_LEN], line[MAX_GAMECACHE_STRING];
        cstring_t const words[2] = { name, G_UnitDisplayName(hero) };
        if (reader->ps.number >= MAX_PLAYERS)
            continue;
        if (reader != owner && !(G_GetPlayerAlliance(&owner->ps, &reader->ps, ALLIANCE_HELP_RESPONSE) &&
            G_GetPlayerAlliance(&reader->ps, &owner->ps, ALLIANCE_HELP_RESPONSE)))
            continue;
        G_PlayerColorNameAs(owner, reader, G_HeroDisplayName(hero), name);
        format = G_ResolveCommandErrorText(reader, "Herodeath");
        if (!format || !hero_death_fill(line, sizeof(line), format, words, (int32_t)hero->unit_state->hero.level)) {
            fprintf(stderr, "WC3 hero death: no usable Herodeath (\"%s\"); player %u is told nothing\n", format ? format : "", (unsigned)reader->ps.number);
            continue;
        }
        UI_ShowText(G_GetPlayerEntityByNumber(reader->ps.number), NULL, line, UI_MessageDuration(line));
    }
}
