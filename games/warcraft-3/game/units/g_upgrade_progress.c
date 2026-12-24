#include "g_local.h"
#include "units/building_upgrade.h"
#include "units/upgrade_progress.h"
#include "world/unit_tint.h"

/* Retail 1.29.2 keeps the source building's model during an in-place upgrade and scrubs its Birth sequence
 * resolved against the target unit's animProps (e.g. Town Hall -> Keep plays "Birth Upgrade First",
 * Tree of Life -> Ages plays "stand birth alternate work upgrade first second"). Previously this queried
 * G_GetUnitAnimation(building, "birth") using the source unit's props and skipped re-lookup when the current
 * clip already began with "birth", replaying ground-up Birth or an older tier's upgrade clip (#2784). */
void G_UpdateBuildingUpgradeAnimation(edict_t *building) {
    research_t *study = G_GetResearch(building);
    UnitProfile_t const *target;
    cstring_t props;
    animation_t const *anim;
    float fraction;
    uint32_t first, last, span, frame;

    if (!G_BuildingUpgradeActive(building) || study->duration <= 0.0f) return;
    target = G_UnitProfile(study->upgrade);
    props = target && target->animProps && target->animProps[0] ? target->animProps : NULL;
    anim = G_GetAnimationForProperties(building->s.model, "birth", props);
    if (!anim || anim->interval[1] <= anim->interval[0]) return;
    building->animation = anim;

    fraction = MAX(0.0f, MIN(1.0f, study->progress / study->duration));
    first = anim->interval[0];
    last = anim->interval[1];
    span = last - first;
    frame = first + (uint32_t)((float)span * fraction);
    if (frame >= last) frame = last - 1;
    building->s.frame = frame;
}

/* Fix (#2989): a script's colour stayed on the building. 1.29.2's Town Hall shows its type's own from the moment the
 * upgrade to a Keep is ordered (tint-morph.j). */
void G_BeginBuildingUpgradeLook(edict_t *building) {
    G_DropUnitVertexColor(building);
    building->aiflags |= AI_HOLD_FRAME;
    G_UpdateBuildingUpgradeAnimation(building);
}

bool G_SetBuildingUpgradeProgress(edict_t *building, uint32_t percent) {
    if (!G_BuildingUpgradeActive(building) || M_IsDead(building) ||
        (building->svflags & SVF_DEADMONSTER) || G_BuildingIsUnsummoning(building)) return false;

    if (percent >= 100 && !G_UnitHasFlag(building, UNIT_FLAG_PAUSED)) return G_CompleteBuildingUpgrade(building);

    research_t *study = G_GetResearch(building);
    study->progress = study->duration * (MIN(percent, 100u) / 100.0f);
    study->started = G_Time();
    G_UpdateBuildingUpgradeAnimation(building);
    G_InvalidateUnitInfoPanel(building);
    return false;
}

bool G_ProductionHasNoScriptOrder(edict_t const *unit) {
    if (G_BuildingUpgradeActive(unit)) return true;
    edict_t const *head = unit ? unit->build : NULL;
    return head && head->inuse && (G_UnitIsResearching(head) ||
        (G_UnitHasFlag(head, UNIT_FLAG_TRAINING) && !G_HeroIsReviving(head)));
}
