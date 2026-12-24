#ifndef g_ground_h
#define g_ground_h

#include "../g_local.h"

/* SetTerrainType's brush. */
typedef struct {
    uint32_t type;    /* a ground of Terrain.slk */
    int variation;    /* a texture cell; negative draws one, as World Editor's brush does */
    int size;         /* 1 is the nearest corner alone, each one more a corner further out */
    bool square;      /* else round */
} groundBrush_t;

void G_PaintGround(vec2_t const *point, groundBrush_t const *brush);
void G_ClearGround(void);             /* another map: its file has its own ground */
void G_SendGround(void);              /* what was painted, to every connected player */
void G_ResendGround(edict_t *ent);    /* the player's client starts over */
void G_WriteGround(edict_t *ent);     /* all of it now, for a replay's STATE record */
bool G_SaveGround(FILE *f);
bool G_LoadGround(FILE *f);

#endif
