#ifndef WC3_CAMPAIGN_FILES_H
#define WC3_CAMPAIGN_FILES_H

/* 3.0.1 replaces CampaignStrings with a file per set of campaign maps, which lists both editions' campaigns. */

#include "../menu_local.h"
#include "common/edition.h"

/* The file of the maps to list (wc3_campaign_maps, else r_graphics'); NULL on an install without them. */
cstring_t CampaignFiles_Name(void);
/* Replaces a GlobalStrings key, which 3.0's files give as header and name, with its text. */
void CampaignFiles_Localize(string_t text, size_t size);
/* Whether a mission's path is a map this program can start: a movie, a model or an encrypted .w3xd is not. */
bool CampaignFiles_Playable(cstring_t path);
/* The campaign screen's Classic/Reforged maps pop-up, in the look of the Difficulty pop-up `look` above `below`. */
void CampaignFiles_CreateMapsMenu(frameDef_t *parent, frameDef_t const *look, frameDef_t *below);

#endif
