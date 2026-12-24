#include "world/g_destructable.h"

uint32_t CreateDestructable(jass_t *j) {
    int32_t objectid = jass_checkinteger(j, 1);
    float x = jass_checknumber(j, 2);
    float y = jass_checknumber(j, 3);
    float face = jass_checknumber(j, 4);
    float scale = jass_checknumber(j, 5);
    int32_t variation = jass_checkinteger(j, 6);
    edict_t *d = G_CreateDestructable(objectid, x, y, CM_GetHeightAtPoint(x, y),
                                     DEG2RAD(face), scale, variation);
    return jass_pushlighthandle(j, d, "destructable");
}
uint32_t CreateDestructableZ(jass_t *j) {
    int32_t objectid = jass_checkinteger(j, 1);
    float x = jass_checknumber(j, 2);
    float y = jass_checknumber(j, 3);
    float z = jass_checknumber(j, 4);
    float face = jass_checknumber(j, 5);
    float scale = jass_checknumber(j, 6);
    int32_t variation = jass_checkinteger(j, 7);
    edict_t *d = G_CreateDestructable(objectid, x, y, z, DEG2RAD(face), scale, variation);
    return jass_pushlighthandle(j, d, "destructable");
}
uint32_t CreateDeadDestructable(jass_t *j) {
    int32_t objectid = jass_checkinteger(j, 1);
    float x = jass_checknumber(j, 2);
    float y = jass_checknumber(j, 3);
    float face = jass_checknumber(j, 4);
    float scale = jass_checknumber(j, 5);
    int32_t variation = jass_checkinteger(j, 6);
    edict_t *d = G_CreateDeadDestructable(objectid, x, y, CM_GetHeightAtPoint(x, y),
                                         DEG2RAD(face), scale, variation);
    return jass_pushlighthandle(j, d, "destructable");
}
uint32_t CreateDeadDestructableZ(jass_t *j) {
    int32_t objectid = jass_checkinteger(j, 1);
    float x = jass_checknumber(j, 2);
    float y = jass_checknumber(j, 3);
    float z = jass_checknumber(j, 4);
    float face = jass_checknumber(j, 5);
    float scale = jass_checknumber(j, 6);
    int32_t variation = jass_checkinteger(j, 7);
    edict_t *d = G_CreateDeadDestructable(objectid, x, y, z,
                                         DEG2RAD(face), scale, variation);
    return jass_pushlighthandle(j, d, "destructable");
}
/* 1.29.2 tells of the destructable's death before it goes, a fallen one's again, and its triggers read the life it has
 * and can remove it themselves (tree-removed-in-removal.j). It went without a word here. */
uint32_t RemoveDestructable(jass_t *j) {
    edict_t *d = jass_checkhandle(j, 1, "destructable");
    if (!G_IsDestructable(d)) return 0;
    uint32_t const serial = d->serial;
    G_PublishEvent(d, EVENT_WIDGET_DEATH);
    G_RunEventsNow();
    if (!d->inuse || d->serial != serial) return 0;
    jass_endhandlenumber(j, 1);
    G_RemoveDestructable(d);
    return 0;
}
uint32_t SetDestructableVertexColor(jass_t *j) {
    edict_t *d = jass_checkhandle(j, 1, "destructable");
    int32_t red = jass_checkinteger(j, 2), green = jass_checkinteger(j, 3);
    int32_t blue = jass_checkinteger(j, 4), alpha = jass_checkinteger(j, 5);
    if (d) {
        d->vertex_color = MAKE(color32_t, BZ_CLAMP_U8(red), BZ_CLAMP_U8(green),
                               BZ_CLAMP_U8(blue), BZ_CLAMP_U8(alpha));
        G_SetUnitFlag(d, UNIT_FLAG_VERTEX_COLOR_SET, true);
        G_SetUnitFlag(d, UNIT_FLAG_VERTEX_COLOR_OVERRIDE_SET, true);
    }
    return 0;
}
/* Its death triggers have run when it returns, as KillUnit's have. They waited for the frame's pass. */
uint32_t KillDestructable(jass_t *j) {
    edict_t *d = jass_checkhandle(j, 1, "destructable");
    G_KillDestructable(d, NULL);
    G_RunEventsNow();
    return 0;
}
/* Ghidra: SetDestructableInvulnerable=FUN_003f83a0 sets an invuln flag bit on
 * the destructable (vtable+0xac); IsDestructableInvulnerable=FUN_003f83d0 reads
 * it (bit 3 of flags @+0x20).  Our edict uses `UNIT_FLAG_INVULNERABLE`, honored
 * by the damage path, so reuse it. */
uint32_t SetDestructableInvulnerable(jass_t *j) {
    edict_t *d = jass_checkhandle(j, 1, "destructable");
    bool flag = jass_checkboolean(j, 2);
    if (d) {
        G_SetUnitFlag(d, UNIT_FLAG_INVULNERABLE, flag);
    }
    return 0;
}
uint32_t IsDestructableInvulnerable(jass_t *j) {
    edict_t *d = jass_checkhandle(j, 1, "destructable");
    return jass_pushboolean(j, d && G_UnitHasFlag(d, UNIT_FLAG_INVULNERABLE));
}
uint32_t EnumDestructablesInRect(jass_t *j) {
    /* Visit non-boundary destructables inside the rect, exposing each as the enum
     * destructable (GetEnumDestructable) while the action runs.  Mirrors
     * GroupEnumUnitsInRect + ForGroup; like GroupEnumUnitsInRect we ignore the
     * boolexpr filter (arg 2) for now. */
    extern edict_t *currentdestructable;
    /* Actions may invoke this native recursively; preserve the outer enum
     * widget so GetEnumDestructable/GetFilterDestructable keep their context. */
    edict_t *previousdestructable = currentdestructable;
    box2_t *r = jass_checkhandle(j, 1, "rect");
    jassFunc_t const *actionFunc = jass_checkcode(j, 3);
    if (!r) {
        return 0;
    }
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *ent = &globals.edicts[i];
        if (G_IsDestructable(ent) && Box2_containsPoint(r, &ent->s.origin2)) {
            if (G_IsBoundaryDestructable(ent)) continue;
            currentdestructable = ent;
            if (actionFunc) {
                jass_pushfunction(j, actionFunc);
                jass_call(j, 0);
            }
        }
    }
    currentdestructable = previousdestructable;
    return 0;
}
uint32_t GetDestructableTypeId(jass_t *j) {
    edict_t *d = jass_checkhandle(j, 1, "destructable");
    return jass_pushinteger(j, d ? (int32_t)d->class_id : 0);
}
/* Unimplemented, it stopped the calling trigger; 1.29.2 gave "Summer Tree Wall" for a Plunder Isle tree (#1222). */
uint32_t GetDestructableName(jass_t *j) {
    edict_t *d = jass_checkhandle(j, 1, "destructable");
    char buf[MAX_PATHLEN];
    cstring_t name = d ? G_DestructableName(d, buf, sizeof(buf)) : NULL;
    return jass_pushstring(j, name ? name : "");
}
uint32_t GetDestructableX(jass_t *j) {
    edict_t *d = jass_checkhandle(j, 1, "destructable");
    return jass_pushnumber(j, d ? d->s.origin.x : 0);
}
uint32_t GetDestructableY(jass_t *j) {
    edict_t *d = jass_checkhandle(j, 1, "destructable");
    return jass_pushnumber(j, d ? d->s.origin.y : 0);
}
uint32_t SetDestructableLife(jass_t *j) {
    edict_t *d = jass_checkhandle(j, 1, "destructable");
    float life = jass_checknumber(j, 2);
    G_SetDestructableLife(d, life);
    G_RunEventsNow();
    return 0;
}
uint32_t GetDestructableLife(jass_t *j) {
    edict_t *d = jass_checkhandle(j, 1, "destructable");
    return jass_pushnumber(j, d ? (float)d->health.value : 0);
}
uint32_t SetDestructableMaxLife(jass_t *j) {
    edict_t *d = jass_checkhandle(j, 1, "destructable");
    float max = jass_checknumber(j, 2);
    if (G_IsDestructable(d)) G_SetDestructableMaxLife(d, max);
    return 0;
}
uint32_t GetDestructableMaxLife(jass_t *j) {
    edict_t *d = jass_checkhandle(j, 1, "destructable");
    return jass_pushnumber(j, d ? (float)d->health.max_value : 0);
}
uint32_t SetDestructableOccluderHeight(jass_t *j) {
    edict_t *d = jass_checkhandle(j, 1, "destructable");
    float const height = jass_checknumber(j, 2);
    if (G_IsDestructable(d)) {
        G_GetDestructable(d)->occluder_height = height;
        if (height > 0.0f || d->targtype == TARG_TREE)
            d->s.flags |= EF_FOW_BLOCKER;
        else
            d->s.flags &= ~EF_FOW_BLOCKER;
        G_FowMarkBlockersDirty();
        gi.LinkEntity(d);
    }
    return 0;
}
uint32_t GetDestructableOccluderHeight(jass_t *j) {
    edict_t *d = jass_checkhandle(j, 1, "destructable");
    return jass_pushnumber(j, G_IsDestructable(d) ? G_GetDestructable(d)->occluder_height : 0.0f);
}
#define DESTRUCTABLE_RESTORE_MIN 0.5f // life points; a dead tree got it for -5, 0.3 and 0.41 (tree-restore.j)
/* 1.29.2 reads a life of 0 as all of it. Ours left the destructable dead for 0 and less. */
uint32_t DestructableRestoreLife(jass_t *j) {
    edict_t *d = jass_checkhandle(j, 1, "destructable");
    float life = jass_checknumber(j, 2);
    bool birth = jass_checkboolean(j, 3);
    if (d) G_RestoreDestructable(d, life == 0.0f ? d->health.max_value : MAX(life, DESTRUCTABLE_RESTORE_MIN), birth);
    return 0;
}
uint32_t QueueDestructableAnimation(jass_t *j) {
    edict_t *d = jass_checkhandle(j, 1, "destructable");
    cstring_t const animation = jass_checkstring(j, 2);
    if (G_IsDestructable(d) && animation)
        d->queued_animation = G_InternAnimationName(animation);
    return 0;
}
uint32_t SetDestructableAnimation(jass_t *j) {
    edict_t *d = jass_checkhandle(j, 1, "destructable");
    cstring_t animation = jass_checkstring(j, 2);
    if (G_IsDestructable(d) && animation) {
        d->queued_animation = "";
        G_SetUnitAnimation(d, animation);
        G_SetUnitFlag(d, UNIT_FLAG_ANIMATION_OVERRIDE, d->animation != NULL);
        if (d->animation) d->s.frame = d->animation->interval[0];
    }
    return 0;
}
/* Destructables share the saved animation clock with units; the native only
 * changes its rate, preserving the current MDX sequence and gameplay state. */
uint32_t SetDestructableAnimationSpeed(jass_t *j) {
    edict_t *d = jass_checkhandle(j, 1, "destructable");
    float speed = jass_checknumber(j, 2);
    if (G_IsDestructable(d)) d->animation_speed = MAX(0.0f, speed);
    return 0;
}
/* Ghidra: ShowDestructable=FUN_003f8790 — show (flag!=0) calls the entity's
 * show method (vtable+0x84), hide calls hide (vtable+0x88).  Our equivalent of
 * that visibility toggle is the RF_HIDDEN renderfx bit, exactly as ShowUnit. */
uint32_t ShowDestructable(jass_t *j) {
    edict_t *d = jass_checkhandle(j, 1, "destructable");
    bool show = jass_checkboolean(j, 2);
    if (d) {
        bool const was_hidden = !!(d->s.renderfx & RF_HIDDEN);
        if (show) {
            d->s.renderfx &= ~RF_HIDDEN;
        } else {
            d->s.renderfx |= RF_HIDDEN;
        }
        if ((d->s.flags & EF_FOW_BLOCKER) && was_hidden != !!(d->s.renderfx & RF_HIDDEN)) G_FowMarkBlockersDirty();
    }
    return 0;
}
