/*
 * unit_model.c - the model a unit type shows in the game, from its UnitUI.slk row (docs/games/warcraft-3/unit-model-versions.md).
 */
#include "units/unit_model.h"
#include "games/warcraft-3/common/w3_models.h"

/* Every caller but the spawn and the build site took the row's file as it is, and those two left out its versions, so
 * The Frozen Throne's Priest, Sorceress, Lich and 16 more types showed Reign of Chaos's models (#2991). */
int G_UnitModel(UnitUI_t const *ui) {
    PATHSTR path;
    uint32_t const edition = atoi(gi.CvarString("fs_expansion", "0")) != 0;
    W3_UnitModel(&MAKE(w3UnitModel_t, ui->id, ui->modelFile, ui->fileVerFlags, edition), Game_FileExists, path, sizeof(path));
    return G_RegisterModel(path);
}
