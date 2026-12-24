/*
 * cl_replay_observer.inc - Advanced Observer Mode in replays (docs/nx/options.md#advanced-observer-mode), drawn by
 * cl_replay_bar.c. Counted from the entities of the view shown, so "Their fog" counts what that player saw. Gold,
 * lumber and food are from the file (REPLAY_REC_RESOURCES), up to a second old, whoever is watched.
 */
#define OBSERVER_HEROES 4 // heroes listed a player; three from an altar and one from a tavern is a usual most

typedef struct {
    uint32_t units, buildings, heroes, team;
    struct { uint16_t name; uint8_t level, health, mana; } hero[OBSERVER_HEROES];
} observerCount_t;

static void CL_ObserverCount(uint32_t player, observerCount_t *out) {
    memset(out, 0, sizeof(*out));
    FOR_LOOP(i, cl.num_active) {
        entityState_t const *ent = &cl.ents[cl.active_entities[i]].current;
        if (ent->player != player || !(ent->flags & (EF_UNIT | EF_BUILDING)) || !ent->stats[ENT_HEALTH]) continue;
        uint32_t const color = (ent->effect_flags & EFX_TEAM_COLOR_MASK) >> EFX_TEAM_COLOR_SHIFT;
        out->team = color ? color - 1 : ent->player;
        if (ent->flags & EF_BUILDING) { out->buildings++; continue; }
        out->units++;
        if (!(ent->hover_value & ENT_HOVER_HERO) || out->heroes == OBSERVER_HEROES) continue;
        out->hero[out->heroes].name = ent->name;
        out->hero[out->heroes].level = (uint8_t)(ent->hover_value & ENT_HOVER_NUMBER_MASK);
        out->hero[out->heroes].health = ent->stats[ENT_HEALTH];
        out->hero[out->heroes++].mana = ent->stats[ENT_MANA];
    }
}

/* A line of the panel, on its own backing, its player's colour before it. */
static float CL_ObserverLine(float y, float glyph, float scale, cstring_t text, color32_t const *color) {
    CL_ReplayFill(&(rect_t){ 0, y - glyph * 0.25f, (strlen(text) + 3) * glyph, glyph * 1.5f }, (color32_t){ 0, 0, 0, 170 });
    if (color) CL_ReplayFill(&(rect_t){ glyph * 0.5f, y, glyph, glyph }, *color);
    CL_ReplayText(glyph * 2, y, text, scale);
    return y + glyph * 1.5f;
}

static void CL_ObserverDraw(barLayout_t const *lay) {
    replayHeader_t const *hdr = &cl_replay.rp.header;
    float y = lay->rect.y + lay->rect.h + lay->glyph * 0.5f;
    if (!Cvar_Integer("cl_observer_advanced", 0)) return;
    FOR_LOOP(i, hdr->num_perspectives) {
        replayPerspective_t const *view = &hdr->perspectives[i];
        observerCount_t count;
        replayResources_t owns;
        char line[128], name[sizeof(UINAME)];
        CL_ObserverCount(view->player, &count);
        if (*view->name) snprintf(name, sizeof(name), "%s", view->name);
        else snprintf(name, sizeof(name), "Player %u", (unsigned)view->player + 1);
        int const used = snprintf(line, sizeof(line), "%.20s  units %u  buildings %u", name,
                                  (unsigned)count.units, (unsigned)count.buildings);
        if (Replay_Resources(&cl_replay.rp, cl_replay.cursor, i, &owns))
            snprintf(line + used, sizeof(line) - used, "  gold %u  lumber %u  food %u/%u", (unsigned)owns.gold,
                     (unsigned)owns.lumber, (unsigned)owns.food_used, (unsigned)owns.food_cap);
        color32_t const color = re.TeamColor ? re.TeamColor(count.team) : COLOR32_WHITE;
        y = CL_ObserverLine(y, lay->glyph, lay->scale, line, count.units + count.buildings ? &color : NULL);
        FOR_LOOP(h, count.heroes) {
            cstring_t const hero = CL_EntityName(count.hero[h].name);
            snprintf(line, sizeof(line), "  %.32s  level %u  life %u%%  mana %u%%", hero ? hero : "Hero",
                     count.hero[h].level, count.hero[h].health * 100u / 255u, count.hero[h].mana * 100u / 255u);
            y = CL_ObserverLine(y, lay->glyph, lay->scale, line, NULL);
        }
    }
}

#ifdef BZ_TESTS
#include "shared/test.h"
TEST(client_replay_observer, a_player_is_counted_from_the_entities_shown) {
    static centity_t saved[5];
    uint32_t const num = cl.num_active;
    uint32_t const active = cl.active_entities[0], others[4] = { cl.active_entities[1], cl.active_entities[2],
                                                               cl.active_entities[3], cl.active_entities[4] };
    observerCount_t count;
    memcpy(saved, cl.ents, sizeof(saved));
    memset(cl.ents, 0, sizeof(saved));
    FOR_LOOP(i, 5) cl.active_entities[i] = i, cl.ents[i].current.player = 2, cl.ents[i].current.stats[ENT_HEALTH] = 255;
    cl.num_active = 5;
    cl.ents[0].current.flags = EF_UNIT;
    cl.ents[1].current.flags = EF_UNIT;
    cl.ents[1].current.hover_value = ENT_HOVER_LABELED_VALUE | ENT_HOVER_HERO | 3;
    cl.ents[2].current.flags = EF_BUILDING;
    cl.ents[3].current.flags = EF_UNIT, cl.ents[3].current.stats[ENT_HEALTH] = 0; /* dead */
    cl.ents[4].current.flags = EF_UNIT, cl.ents[4].current.player = 1;            /* another's */
    CL_ObserverCount(2, &count);
    T_EQ(count.units, 2);
    T_EQ(count.buildings, 1);
    T_EQ(count.heroes, 1);
    T_EQ(count.hero[0].level, 3);
    memcpy(cl.ents, saved, sizeof(saved));
    cl.num_active = num, cl.active_entities[0] = active;
    FOR_LOOP(i, 4) cl.active_entities[i + 1] = others[i];
}
#endif
