/*
 * g_doodad.c — Scripted animation control for map doodads.
 *
 * Doodads are static scenery entities rather than destructables: JASS cannot
 * hold a doodad handle, so Warcraft exposes area-based SetDoodadAnimation*
 * natives instead.  A scripted animation temporarily gives the matching
 * scenery entity a simulation animation clock; it does not change pathing or
 * convert the doodad into a destructable.
 */
#include "g_local.h"
#include <float.h>

static umove_t doodad_scripted_move = { .animation = "stand", .think = NULL, .endfunc = G_DoodadAnimationEnd };

/* Identify static scenery that has an authored doodad row for scripted animation. */
bool G_IsDoodad(edict_t const *ent) {
    return ent && ent->inuse && ent->class_id && (ent->svflags & SVF_STATIC_SCENERY) &&
        ent->data.Doodads && ent->data.Doodads->id == ent->class_id;
}

/* Hold a non-looping doodad animation on its authored final frame, except a stand, which replays. */
void G_DoodadAnimationEnd(edict_t *ent) {
    animation_t const *anim;

    if (!ent || !(anim = ent->animation)) return;
    /* 1.29.2 replays a doodad's stand when it ends, also one whose MDX marks it non-looping: Undead07's YZef Energy
     * Field stays up, and Tree Tag's YOlb Lightning Bolt keeps flashing although each 300 ms Stand fades every layer
     * to alpha 0 on its last frame. This used to hold any non-looping sequence, so the bolt flashed once and was
     * gone, and only YZef was let through by its rawcode. Returning here lets M_MoveFrame wrap to the start. */
    if (G_AnimationHasPrimary(anim, "stand")) return;
    if (!(anim->flags & 1)) return;

    /* Non-looping doodad animations persist on their authored last frame.
     * Prologue01's LOo2 banner uses this to leave the flag gone after its
     * Death sequence has emitted the smoke puff. */
    if (anim->interval[1] > anim->interval[0])
        ent->s.frame = anim->interval[1] - 1;
    ent->aiflags |= AI_HOLD_FRAME;
    ent->s.flags &= ~EF_FRAME_CLOCK; /* held, not looping: the renderer must not run it on */
}

/* Apply a named scripted animation without changing the doodad footprint. */
bool G_DoodadSetAnimation(edict_t *ent, cstring_t anim_name, bool random_animation) {
    animation_t const *anim;

    if (!G_IsDoodad(ent) || !anim_name || !*anim_name) return false;

    /* Retail exposes these two special animation names for doodads.  They are
     * presentation-only and deliberately do not affect the doodad footprint. */
    if (!strcasecmp(anim_name, "hide")) {
        ent->s.renderfx |= RF_HIDDEN;
        return true;
    }
    if (!strcasecmp(anim_name, "show")) {
        ent->s.renderfx &= ~RF_HIDDEN;
        return true;
    }

    anim = G_GetAnimationVariant(ent->s.model, anim_name, NULL, random_animation);
    if (!anim) return false;

    /* Persist the resolved sequence name so an animRandom choice survives save/load. */
    ent->animation_request = G_InternAnimationName(anim->name);
    ent->animation = anim;
    ent->currentmove = &doodad_scripted_move;
    ent->aiflags &= ~AI_HOLD_FRAME;
    /* The renderer advances a running doodad's frame between snapshots (issue #1317): 10 Hz samples of Tree Tag's
     * 300 ms bolt Stand drew its transparent first frame for a whole tick of every three. */
    ent->s.flags |= EF_FRAME_CLOCK;
    ent->s.frame = anim->interval[0];
    ent->think = monster_think;
    return true;
}

static bool G_DoodadChange(edict_t *ent, doodadAnimationRadiusParams_t const *to) {
    if (!to->color) return G_DoodadSetAnimation(ent, to->anim_name, to->random_animation);
    G_SetUnitColorOverride(ent, *to->color);
    return true;
}

/* Apply a scripted animation or colour to matching scenery in a circular area. */
uint32_t G_SetDoodadAnimationRadius(doodadAnimationRadiusParams_t const *params) {
    edict_t *nearest = NULL;
    float nearest_distance_sq = FLT_MAX;
    uint32_t changed = 0;

    if (!params || params->radius < 0.0f || !params->doodad_id || (!params->color && (!params->anim_name || !*params->anim_name)))
        return 0;

    FOR_LOOP(i, globals.num_edicts) {
        edict_t *ent = g_edicts + i;
        float dx, dy, distance_sq;

        if (!G_IsDoodad(ent) || ent->class_id != params->doodad_id) continue;
        dx = ent->s.origin.x - params->x;
        dy = ent->s.origin.y - params->y;
        distance_sq = dx * dx + dy * dy;
        if (distance_sq > params->radius * params->radius) continue;

        if (params->nearest_only) {
            if (!nearest || distance_sq < nearest_distance_sq) {
                nearest = ent;
                nearest_distance_sq = distance_sq;
            }
            continue;
        }
        if (G_DoodadChange(ent, params)) changed++;
    }

    if (nearest && G_DoodadChange(nearest, params)) changed++;
    return changed;
}

uint32_t G_SetDoodadAnimationRect(box2_t const *rect, uint32_t doodad_id,
                               cstring_t anim_name, bool random_animation) {
    uint32_t changed = 0;

    if (!rect || !doodad_id || !anim_name || !*anim_name) return 0;

    FOR_LOOP(i, globals.num_edicts) {
        edict_t *ent = g_edicts + i;

        if (!G_IsDoodad(ent) || ent->class_id != doodad_id ||
            !Box2_containsPoint(rect, &ent->s.origin2))
            continue;
        if (G_DoodadSetAnimation(ent, anim_name, random_animation)) changed++;
    }
    return changed;
}

uint32_t G_SetDoodadColorRect(box2_t const *rect, uint32_t doodad_id, uint32_t color) {
    uint32_t changed = 0;
    if (!rect || !doodad_id) return 0;
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *ent = g_edicts + i;
        if (!G_IsDoodad(ent) || ent->class_id != doodad_id || !Box2_containsPoint(rect, &ent->s.origin2)) continue;
        G_SetUnitColorOverride(ent, color);
        changed++;
    }
    return changed;
}

/* The doodads by number. Entities are made in the order of the map's file, so one walk through both finds each doodad's
 * placement, which keeps what the entity has no room for. */
static struct {
    doodadEntry_t *entries;
    uint32_t count;
    bool known;
} doodad_list;

void G_ForgetDoodads(void) {
    if (doodad_list.entries) gi.MemFree(doodad_list.entries);
    memset(&doodad_list, 0, sizeof(doodad_list));
}

static doodad_t const *G_DoodadPlacement(edict_t const *ent, doodad_t const *from) {
    FOR_EACH_LIST(doodad_t const, at, from)
        if (at->doodID == ent->class_id && (at->specialDoodad || (fabsf(at->position.x - ent->s.origin.x) < 1.0f &&
                                                                 fabsf(at->position.y - ent->s.origin.y) < 1.0f)))
            return at;
    return NULL;
}

uint32_t G_NumDoodads(void) {
    if (doodad_list.known) return doodad_list.count;
    doodad_t const *from = CM_GetDoodads();
    uint32_t count = 0;
    G_ForgetDoodads();
    doodad_list.known = true;
    FOR_LOOP(i, globals.num_edicts) if (G_IsDoodad(g_edicts + i)) count++;
    if (!count || !(doodad_list.entries = gi.MemAlloc(count * sizeof(*doodad_list.entries)))) return 0;
    FOR_LOOP(i, globals.num_edicts) {
        if (!G_IsDoodad(g_edicts + i)) continue;
        doodad_t const *const placement = G_DoodadPlacement(g_edicts + i, from);
        if (placement) from = placement->next;
        doodad_list.entries[doodad_list.count++] = (doodadEntry_t){ .ent = g_edicts + i, .placement = placement };
    }
    return doodad_list.count;
}

doodadEntry_t G_DoodadByIndex(int32_t index) {
    if (index < 0 || (uint32_t)index >= G_NumDoodads() || !G_IsDoodad(doodad_list.entries[index].ent)) return (doodadEntry_t){ 0 };
    return doodad_list.entries[index];
}
