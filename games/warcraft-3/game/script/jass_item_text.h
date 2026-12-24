#ifndef G_JASS_ITEM_TEXT_H
#define G_JASS_ITEM_TEXT_H

#include <stdint.h>

typedef enum {
    ITEM_TEXT_NAME,
    ITEM_TEXT_DESCRIPTION,
    ITEM_TEXT_TOOLTIP,
    ITEM_TEXT_EXTENDED,
    ITEM_TEXT_ICON,
    ITEM_TEXT_COUNT,
} itemTextField_t;

char const *G_ItemTextOverride(uint32_t type, itemTextField_t field);
char const *G_ItemScriptText(uint32_t type, itemTextField_t field);
void G_SetItemTextOverride(uint32_t type, itemTextField_t field, char const *text);
void G_ClearItemTextOverrides(void);

#endif
