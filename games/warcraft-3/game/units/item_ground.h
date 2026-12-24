#ifndef WC3_ITEM_GROUND_H
#define WC3_ITEM_GROUND_H
#include "../g_local.h"

/* Where an item comes to lie that is put at a point, and an item moved there (item_ground.c). */
vec2_t G_ItemGround(vec2_t const *at);
void G_LayItem(edict_t *item, vec2_t const *at);

#endif
