/* g_skin.c -- The look an object may take from another one. World Editor (1.32 on) stores a skin with every placement, and
 * scripts name one: the type gives the rules, the skin's rows the model, its pictures and its voice. */
#include "../g_local.h"
#include "../../common/effect_rotation.h"

UnitUI_t const *G_UnitLook(edict_t const *ent) {
    UnitUI_t const *look = ent->skin ? G_UnitUI(ent->skin) : NULL;
    return look && look->modelFile ? look : G_UnitUI(ent->class_id);
}

DestructableData_t const *G_DestructableLook(edict_t const *ent) {
    DestructableData_t const *look = ent->skin ? G_DestructableData(ent->skin) : NULL;
    return look && look->file ? look : ent->data.DestructableData;
}

Doodads_t const *G_DoodadLook(edict_t const *ent) {
    Doodads_t const *look = ent->skin ? G_Doodad(ent->skin) : NULL;
    return look && look->id && look->file ? look : ent->data.Doodads;
}

ItemData_t const *G_ItemLook(edict_t const *ent) {
    ItemData_t const *look = ent->skin ? G_ItemData(ent->skin) : NULL;
    return look && look->file ? look : ent->data.ItemData;
}

/* Before the object spawns: its spawn function asks for the look. */
void G_PlaceSkin(edict_t *ent, uint32_t skin) { ent->skin = skin == ent->class_id ? 0 : skin; }

/* On an object that stands in the world. TODO: a unit that takes another form gives its skin up and does not get it back. */
void G_SetSkin(edict_t *ent, uint32_t skin) {
    if (!ent || !ent->inuse || (ent->skin ? ent->skin : ent->class_id) == skin) return;
    G_PlaceSkin(ent, skin);
    if (G_IsDestructable(ent)) {
        G_SetDestructableModel(ent);
    } else if (ent->s.flags & EF_UNIT) {
        UnitUI_t const *const old = ent->data.UnitUI, *const ui = ent->data.UnitUI = G_UnitLook(ent);
        if (ent->s.scale == old->modelScale) ent->s.scale = ui->modelScale; /* no script has set it */
        ent->s.model = G_UnitModel(ui);
        ent->s.radius = ui->selectionScale * SEL_SCALE / 2;
        M_SetShadow(ent, G_UnitIsBuilding(ent->class_id));
        G_RegisterUnitSounds(ent);
        if (ent->animation_request && *ent->animation_request) G_SetUnitAnimation(ent, ent->animation_request);
        G_InvalidateUnitInfoPanel(ent);
        G_InvalidateUnitPortrait(ent);
    } else if (G_IsItem(ent) && ent->data.ItemData->file) {
        ent->s.model = G_RegisterModel(G_ItemLook(ent)->file);
    } else return;
    gi.LinkEntity(ent);
}

/* A placement that leans (war3map.doo version 12): turned about x and y before its heading, as 3.0 turns an effect, and
 * drawn by the same means (effect_rotation.h), which only what nobody can select has. */
void G_LeanScenery(edict_t *ent, float roll, float pitch) {
    if ((roll == 0 && pitch == 0) || !(ent->svflags & SVF_STATIC_SCENERY) || G_IsDestructable(ent)) return;
    vec3_t const turn = W3_EffectTurns3((vec3_t){ ent->facing, pitch, roll });
    ent->s.hover_value = W3_EffectTilt(turn.x, turn.y);
    ent->facing = turn.z;
    ent->s.flags |= EF_NOT_SELECTABLE;
}
