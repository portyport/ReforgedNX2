/* What the label over a unit under the cursor says, for each viewer (#3011). Measured in 1.29.2 with
 * tools/parity/probes/input-hover-label.j, the same for a free cursor and one that aims:
 *   - your own unit has no label;
 *   - another player's unit or building has its owner's name in the relation's colour, and never its type;
 *   - a Hero adds its proper name and level, a mine its name and gold, for its own player too;
 *   - Neutral Hostile shows every unit's name, with its level unless that is 0, and no gold on a mine;
 *   - the other neutrals name their Heroes and mines, Neutral Passive also the buildings with UnitUI.slk's nbmmIcon
 *     (shops, fountains, taverns), and nothing else: no critter, villager or town house.
 * Ours named every unit by its type in white. The server writes the whole text into the snapshot's name slot, so the
 * client needs neither the owner's name nor the relation's colour. */
#include "hud/hover_label.h"
#include "player/player_name.h"
#include "core/g_strings.h"
#include "games/warcraft-3/common/selection_circle.h"

_Static_assert(SELECT_RELATION_NEUTRAL == (int)WC3_RING_NEUTRAL && SELECT_RELATION_ENEMY == (int)WC3_RING_ENEMY,
               "the ring palette is indexed by selectionRelation_t");

#define HOVER_COLOR_SIZE 11 // bytes; "|cffrrggbb" and its NUL

/* One owner's name as the viewers of one relation read it. Every unit of every snapshot asks for it, so it is rebuilt
 * only when the player's name changed. Derived from jass.name; not saved. */
typedef struct {
    char owner[sizeof(((gameClient_t *)0)->jass.name)];
    char text[MAX_PATHLEN];
} hoverOwner_t;

static hoverOwner_t hover_owners[MAX_PLAYERS][WC3_RING_RELATIONS];

void UI_ResetHoverLabels(void) { memset(hover_owners, 0, sizeof(hover_owners)); }

/* The player's name in the relation's colour. A colour inside the name ends in the relation's colour again: 1.29.2 draws
 * the rest of "|cff00ffffCy|ran" in it, where the text code's |r would leave it white. */
static cstring_t hover_owner_text(uint32_t player, selectionRelation_t relation, cstring_t name) {
    hoverOwner_t *entry = &hover_owners[player][relation];
    char color[HOVER_COLOR_SIZE];
    size_t len;

    if (!strcmp(entry->owner, name)) return entry->text;
    color32_t const ring = WC3_RingColor(&game.config.misc, (wc3RingRelation_t)relation);
    snprintf(color, sizeof(color), "|cff%02x%02x%02x", ring.r, ring.g, ring.b);
    strlcpy(entry->owner, name, sizeof(entry->owner));
    strlcpy(entry->text, color, sizeof(entry->text));
    for (cstring_t from = name; *from; from++) {
        len = strlen(entry->text);
        if (from[0] == '|' && (from[1] == 'r' || from[1] == 'R')) strlcat(entry->text, color, sizeof(entry->text)), from++;
        else if (len + 1 < sizeof(entry->text)) entry->text[len] = *from, entry->text[len + 1] = '\0';
    }
    strlcat(entry->text, "|r", sizeof(entry->text));
    return entry->text;
}

/* Hover values are presentation for one recipient. Zero means absent on the wire, so present resource values are offset
 * by one. A Gold Mine and a Haunted or Entangled one each show their own gold, "Gold: 0" when they have none. */
static uint32_t hover_gold(edict_t const *ent) {
    mineOverlay_t const *ovl = G_GetMineOverlay(ent);
    /* The cheap tests first: a covered mine already proves an overlay. */
    if (!(ent->s.flags & EF_RESOURCE_SOURCE) && !(ovl && ovl->parent) &&
        !(G_UnitIsStructure(ent) && S_GoldMineIsOverlay(ent))) return 0;
    return ent->resources == UINT_MAX ? UINT_MAX : ent->resources + 1;
}

/* Fills the snapshot's name slot and the number the client adds as a "Level" or "Gold:" line. */
void UI_PublishHoverLabel(uint32_t viewer, edict_t const *ent, entityState_t *state) {
    uint32_t const player = ent->s.player;
    bool const hero = G_UnitIsHero(ent) && ent->unit_state, creep = player == PLAYER_NEUTRAL_AGGRESSIVE;
    bool const shop = player == PLAYER_NEUTRAL_PASSIVE && ent->data.UnitUI && ent->data.UnitUI->neutralBuildingMinimapIcon;
    int32_t const level = hero ? MAX(1, (int32_t)ent->unit_state->hero.level) : creep ? G_UnitLevel(ent) : 0;
    uint32_t const gold = hero || creep ? 0 : hover_gold(ent);
    cstring_t owner = player < PLAYER_NEUTRAL_AGGRESSIVE && player != viewer
        ? G_PlayerOwnName(G_GetPlayerClientByNumber(player)) : NULL;
    cstring_t name = hero ? G_HeroDisplayName(ent) : creep || shop || gold ? G_UnitDisplayName(ent) : NULL;
    char text[MAX_PATHLEN * 2]; /* more than the pool takes; G_NameConfigstring cuts between characters */

    state->hover_value = level > 0 ? ENT_HOVER_LABELED_VALUE | (hero ? ENT_HOVER_HERO : 0) | (uint32_t)level : gold;
    if (owner) {
        owner = hover_owner_text(player, G_SelectionRelation(viewer, ent), owner);
        if (name) snprintf(text, sizeof(text), "%s\n%s", owner, name), name = text;
        else name = owner;
    }
    state->name = G_NameConfigstring(name);
}
