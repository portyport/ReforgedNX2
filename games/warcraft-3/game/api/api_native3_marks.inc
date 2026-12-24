/* What a Reforged mission points with: icons on the minimap, a glow on a command button and the event of its click. */

static uint32_t JassMinimapIcon(jass_t *j, minimapIcon_t *icon, int32_t arg) {
    uint32_t const *fog = jass_checkhandle(j, arg + 4, "fogstate");
    int32_t rgb[3];
    FOR_LOOP(i, 3) rgb[i] = MAX(0, MIN(255, jass_checkinteger(j, arg + (int32_t)i)));
    icon->color = MAKE(color32_t, (uint8_t)rgb[0], (uint8_t)rgb[1], (uint8_t)rgb[2], 255);
    icon->model = jass_checkstring(j, arg + 3);
    icon->fog = fog ? *fog : WC3_FOG_STATE_MASKED;
    edict_t *art = G_SpawnMinimapIcon(icon);
    scriptEffect_t *handle = art ? G_NewEffectHandle(art) : NULL;
    return handle ? jass_pushlighthandle(j, handle, "minimapicon") : jass_pushnullhandle(j, "minimapicon");
}
uint32_t CreateMinimapIconOnUnit(jass_t *j) {
    minimapIcon_t icon = { .unit = jass_checkhandle(j, 1, "unit") };
    return icon.unit ? JassMinimapIcon(j, &icon, 2) : jass_pushnullhandle(j, "minimapicon");
}
uint32_t CreateMinimapIconAtLoc(jass_t *j) {
    vec2_t const *where = jass_checkhandle(j, 1, "location");
    minimapIcon_t icon = { .spot = where ? *where : MAKE(vec2_t, 0, 0) };
    return where ? JassMinimapIcon(j, &icon, 2) : jass_pushnullhandle(j, "minimapicon");
}
uint32_t CreateMinimapIcon(jass_t *j) {
    minimapIcon_t icon = { .spot = { jass_checknumber(j, 1), jass_checknumber(j, 2) } };
    return JassMinimapIcon(j, &icon, 3);
}
static scriptEffect_t *JassMinimapIconHandle(jass_t *j) {
    handle_t value = jass_checkhandle(j, 1, "minimapicon");
    return G_EffectHandleIndex(value, NULL) ? value : NULL;
}
uint32_t DestroyMinimapIcon(jass_t *j) {
    G_DestroyScriptEffect(JassMinimapIconHandle(j));
    return 0;
}
uint32_t SetMinimapIconVisible(jass_t *j) {
    edict_t *icon = G_EffectArt(JassMinimapIconHandle(j));
    if (icon) G_SetUnitFlag(icon, UNIT_FLAG_SCRIPT_HIDDEN, !jass_checkboolean(j, 2));
    return 0;
}
uint32_t SetMinimapIconOrphanDestroy(jass_t *j) {
    edict_t *icon = G_EffectArt(JassMinimapIconHandle(j));
    if (icon) G_SetUnitFlag(icon, UNIT_FLAG_MINIMAP_ORPHAN, jass_checkboolean(j, 2));
    return 0;
}

static uint32_t JassPushButtonEffect(jass_t *j, cstring_t button) {
    buttonEffect_t *effect = G_AddButtonEffect(button);
    return effect ? jass_pushlighthandle(j, effect, "commandbuttoneffect") : jass_pushnullhandle(j, "commandbuttoneffect");
}
uint32_t CreateCommandButtonEffect(jass_t *j) {
    buttonName_t name;
    G_ButtonOfOrder((uint32_t)jass_checkinteger(j, 1), jass_checkstring(j, 2), name);
    return JassPushButtonEffect(j, name);
}
uint32_t CreateUpgradeCommandButtonEffect(jass_t *j) {
    buttonName_t name;
    G_ButtonOfCode((uint32_t)jass_checkinteger(j, 1), false, name);
    return JassPushButtonEffect(j, name);
}
uint32_t CreateLearnCommandButtonEffect(jass_t *j) {
    buttonName_t name;
    G_ButtonOfCode((uint32_t)jass_checkinteger(j, 1), true, name);
    return JassPushButtonEffect(j, name);
}
uint32_t DestroyCommandButtonEffect(jass_t *j) {
    G_RemoveButtonEffect(jass_checkhandle(j, 1, "commandbuttoneffect"));
    return 0;
}

static uint32_t JassButtonEvent(jass_t *j, trigger_t *trigger, cstring_t button) {
    event_t *event = trigger && *button ? G_MakeEvent(EVENT_COMMAND_BUTTON_CLICK) : NULL;
    if (!event) return jass_pushnullhandle(j, "event");
    string_t name = gi.MemAlloc(strlen(button) + 1);
    strcpy(name, button);
    event->trigger = trigger;
    event->variable = name;
    return push_event(j, event);
}
uint32_t TriggerRegisterCommandEvent(jass_t *j) {
    trigger_t *trigger = jass_checkhandle(j, 1, "trigger");
    buttonName_t name;
    G_ButtonOfOrder((uint32_t)jass_checkinteger(j, 2), jass_checkstring(j, 3), name);
    return JassButtonEvent(j, trigger, name);
}
uint32_t TriggerRegisterUpgradeCommandEvent(jass_t *j) {
    trigger_t *trigger = jass_checkhandle(j, 1, "trigger");
    buttonName_t name;
    G_ButtonOfCode((uint32_t)jass_checkinteger(j, 2), false, name);
    return JassButtonEvent(j, trigger, name);
}
