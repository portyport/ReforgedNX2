#ifndef WC3_COMMAND_CARD_REFRESH_H
#define WC3_COMMAND_CARD_REFRESH_H

#include "g_local.h"

/* Nested scope suppressing client-facing command-bar and cursor writes while scripted item use
 * borrows a player's command path (g_item_order.c, #2789). Runtime-only; owned by callers on stack. */
typedef struct clientMenuUISuppress_s {
    edict_t const *clent;
    struct clientMenuUISuppress_s *outer;
} clientMenuUISuppress_t;

bool UI_CommandUsesNight(uint32_t code);
void UI_TrackCommandAvailability(gameClient_t const *client, edict_t const *unit,
                                 gameCommandButton_t const *buttons, uint8_t count);
void G_UpdateClientCommandCards(void);
void G_RefreshCommandCardPreservingMode(edict_t *clent);
void G_PushClientMenuUISuppress(clientMenuUISuppress_t *scope, edict_t const *clent);
void G_PopClientMenuUISuppress(clientMenuUISuppress_t const *scope);
bool G_ClientMenuUISuppressed(edict_t const *clent);
cstring_t G_RequirementDisplayName(uint32_t requirement_id);
void G_ListRequirements(gameCommandButton_t *button, cstring_t lines);
void G_AddResearchRequirementTooltip(gameCommandButton_t *button, uint32_t research, int32_t required_level);

#endif
