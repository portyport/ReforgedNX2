/* Patch 1.24 hashtable natives. Not a gamecache substitute.
 * level.hashtables[] has the handles (core/g_hashtable.c) and the script machine what is saved in them (jass/jtable.c),
 * as an entry holds its object like a variable. docs/games/warcraft-3/hashtables.md has the measured rules. */

/* Bob Jenkins lookup2 (SStrHash2): uppercase + '/'→'\\' then mix; empty → 0. */
static uint32_t hashtable_sstrhash2(cstring_t text) {
    uint32_t a, b, c, len, i;
    uint8_t buff[1024];
    cstring_t p;

    if (!text || !*text) return 0;
    len = 0;
    for (p = text; *p && len < sizeof(buff); p++) {
        uint8_t ch = (uint8_t)*p;
        if (ch >= 'a' && ch <= 'z') buff[len++] = ch - 0x20;
        else if (ch == '/') buff[len++] = '\\';
        else buff[len++] = ch;
    }
    a = b = 0x9e3779b9u;
    c = 0;
    i = 0;
#define HT_MIX(a, b, c) do { \
    a -= b; a -= c; a ^= (c >> 13); \
    b -= c; b -= a; b ^= (a << 8); \
    c -= a; c -= b; c ^= (b >> 13); \
    a -= b; a -= c; a ^= (c >> 12); \
    b -= c; b -= a; b ^= (a << 16); \
    c -= a; c -= b; c ^= (b >> 5); \
    a -= b; a -= c; a ^= (c >> 3); \
    b -= c; b -= a; b ^= (a << 10); \
    c -= a; c -= b; c ^= (b >> 15); \
} while (0)
    while (i + 12 <= len) {
        a += buff[i] + ((uint32_t)buff[i + 1] << 8) + ((uint32_t)buff[i + 2] << 16) + ((uint32_t)buff[i + 3] << 24);
        b += buff[i + 4] + ((uint32_t)buff[i + 5] << 8) + ((uint32_t)buff[i + 6] << 16) + ((uint32_t)buff[i + 7] << 24);
        c += buff[i + 8] + ((uint32_t)buff[i + 9] << 8) + ((uint32_t)buff[i + 10] << 16) + ((uint32_t)buff[i + 11] << 24);
        HT_MIX(a, b, c);
        i += 12;
    }
    c += len;
    switch (len - i) {
    case 11: c += (uint32_t)buff[i + 10] << 24; /* fallthrough */
    case 10: c += (uint32_t)buff[i + 9] << 16; /* fallthrough */
    case 9: c += (uint32_t)buff[i + 8] << 8; /* fallthrough */
    case 8: b += (uint32_t)buff[i + 7] << 24; /* fallthrough */
    case 7: b += (uint32_t)buff[i + 6] << 16; /* fallthrough */
    case 6: b += (uint32_t)buff[i + 5] << 8; /* fallthrough */
    case 5: b += buff[i + 4]; /* fallthrough */
    case 4: a += (uint32_t)buff[i + 3] << 24; /* fallthrough */
    case 3: a += (uint32_t)buff[i + 2] << 16; /* fallthrough */
    case 2: a += (uint32_t)buff[i + 1] << 8; /* fallthrough */
    case 1: a += buff[i];
    }
    HT_MIX(a, b, c);
#undef HT_MIX
    return c;
}

uint32_t InitHashtable(jass_t *j) { return jass_pushlighthandle(j, G_AllocHashtable(), "hashtable"); }

uint32_t GetHandleId(jass_t *j) {
    cstring_t type = jass_handletypename(j, 1);
    if (type && !strcmp(type, "texttag"))
        return jass_pushinteger(j, G_JassTextTagId(jass_checkidentity(j, 1, "handle")));
    if (type && (!strcmp(type, "image") || !strcmp(type, "ubersplat") || !strcmp(type, "terraindeformation"))) {
        uint32_t const *pool = jass_checkidentity(j, 1, "handle");
        return jass_pushinteger(j, pool ? (int32_t)*pool : 0);
    }
    return jass_pushinteger(j, jass_gethandleid(j, 1));
}

uint32_t StringHash(jass_t *j) {
    return jass_pushinteger(j, (int32_t)hashtable_sstrhash2(jass_checkstring(j, 1)));
}

/* The entry that the first three arguments name. False for null and for a table that FlushParentHashtable ended. */
static bool hashtable_key(jass_t *j, JASSTYPEID type, jassKey_t *key) {
    *key = (jassKey_t){ .parent = jass_checkinteger(j, 2), .child = jass_checkinteger(j, 3), .type = type };
    return G_HashtableIndex(jass_checkhandle(j, 1, "hashtable"), &key->table);
}

static bool hashtable_save(jass_t *j, JASSTYPEID type) {
    jassKey_t key;
    bool const live = hashtable_key(j, type, &key);
    if (live) jass_tablesave(j, key, 4);
    return live;
}

/* 1.29.2 takes neither null nor an object that is gone. The entry keeps what it had (hashtable-ended.j "save"). */
static uint32_t hashtable_save_handle(jass_t *j, cstring_t type) {
    jass_checkhandle(j, 4, type); /* warns about another type */
    return jass_pushboolean(j, jass_handlelives(j, 4) && hashtable_save(j, jasstype_handle));
}

/* False without an entry. `handle` is the type a handle is asked for as. */
static bool hashtable_load(jass_t *j, JASSTYPEID type, cstring_t handle) {
    jassKey_t key;
    return hashtable_key(j, type, &key) && jass_tableload(j, key, handle);
}

static uint32_t hashtable_have(jass_t *j, JASSTYPEID type) {
    jassKey_t key;
    return hashtable_key(j, type, &key) ? jass_tablehas(j, key) : jass_pushboolean(j, false);
}

static uint32_t hashtable_remove(jass_t *j, JASSTYPEID type) {
    jassKey_t key;
    if (hashtable_key(j, type, &key)) jass_tableremove(j, key);
    return 0;
}

uint32_t SaveInteger(jass_t *j) {
    jass_checkinteger(j, 4);
    hashtable_save(j, jasstype_integer);
    return 0;
}
uint32_t SaveReal(jass_t *j) {
    jass_checknumber(j, 4);
    hashtable_save(j, jasstype_real);
    return 0;
}
uint32_t SaveBoolean(jass_t *j) {
    jass_checkboolean(j, 4);
    hashtable_save(j, jasstype_boolean);
    return 0;
}
uint32_t SaveStr(jass_t *j) {
    jass_checknullablestring(j, 4);
    return jass_pushboolean(j, hashtable_save(j, jasstype_string));
}

uint32_t LoadInteger(jass_t *j) { return hashtable_load(j, jasstype_integer, NULL) ? 1 : jass_pushinteger(j, 0); }
uint32_t LoadReal(jass_t *j) { return hashtable_load(j, jasstype_real, NULL) ? 1 : jass_pushnumber(j, 0.0f); }
uint32_t LoadBoolean(jass_t *j) { return hashtable_load(j, jasstype_boolean, NULL) ? 1 : jass_pushboolean(j, false); }
uint32_t LoadStr(jass_t *j) { return hashtable_load(j, jasstype_string, NULL) ? 1 : jass_pushnullhandle(j, "string"); }

uint32_t HaveSavedInteger(jass_t *j) { return hashtable_have(j, jasstype_integer); }
uint32_t HaveSavedReal(jass_t *j) { return hashtable_have(j, jasstype_real); }
uint32_t HaveSavedBoolean(jass_t *j) { return hashtable_have(j, jasstype_boolean); }
uint32_t HaveSavedString(jass_t *j) { return hashtable_have(j, jasstype_string); }
uint32_t HaveSavedHandle(jass_t *j) { return hashtable_have(j, jasstype_handle); }

uint32_t RemoveSavedInteger(jass_t *j) { return hashtable_remove(j, jasstype_integer); }
uint32_t RemoveSavedReal(jass_t *j) { return hashtable_remove(j, jasstype_real); }
uint32_t RemoveSavedBoolean(jass_t *j) { return hashtable_remove(j, jasstype_boolean); }
uint32_t RemoveSavedString(jass_t *j) { return hashtable_remove(j, jasstype_string); }
uint32_t RemoveSavedHandle(jass_t *j) { return hashtable_remove(j, jasstype_handle); }

/* The whole table ends with this, not only its entries: what is saved in it afterwards is lost, as in 1.29.2. */
uint32_t FlushParentHashtable(jass_t *j) {
    hashtable_t *table = jass_checkhandle(j, 1, "hashtable");
    uint32_t index;
    if (!G_HashtableIndex(table, &index)) return 0;
    jass_tableflush(j, index);
    G_EndJassNumber(table->script_id);
    table->inuse = false;
    return 0;
}

uint32_t FlushChildHashtable(jass_t *j) {
    int32_t const parent = jass_checkinteger(j, 2);
    uint32_t index;
    if (G_HashtableIndex(jass_checkhandle(j, 1, "hashtable"), &index)) jass_tableflushparent(j, index, parent);
    return 0;
}

#define HT_SAVE_HANDLE(Name, Type) \
uint32_t Save##Name##Handle(jass_t *j) { return hashtable_save_handle(j, Type); }
#define HT_HANDLE(Name, Type) \
HT_SAVE_HANDLE(Name, Type) \
uint32_t Load##Name##Handle(jass_t *j) { \
    return hashtable_load(j, jasstype_handle, Type) ? 1 : jass_pushnullhandle(j, Type); \
}

HT_HANDLE(Player, "player")
HT_HANDLE(Widget, "widget")
HT_HANDLE(Destructable, "destructable")
HT_HANDLE(Item, "item")
HT_HANDLE(Unit, "unit")
HT_HANDLE(Ability, "ability")
HT_HANDLE(Timer, "timer")
HT_HANDLE(Trigger, "trigger")
HT_HANDLE(TriggerCondition, "triggercondition")
HT_HANDLE(TriggerAction, "triggeraction")
HT_HANDLE(TriggerEvent, "event")
HT_HANDLE(Force, "force")
HT_HANDLE(Group, "group")
HT_HANDLE(Location, "location")
HT_HANDLE(Rect, "rect")
HT_HANDLE(BooleanExpr, "boolexpr")
HT_HANDLE(Sound, "sound")
HT_HANDLE(Effect, "effect")
HT_HANDLE(UnitPool, "unitpool")
HT_HANDLE(ItemPool, "itempool")
HT_HANDLE(Quest, "quest")
HT_HANDLE(QuestItem, "questitem")
HT_HANDLE(DefeatCondition, "defeatcondition")
HT_HANDLE(TimerDialog, "timerdialog")
HT_HANDLE(Leaderboard, "leaderboard")
HT_HANDLE(Multiboard, "multiboard")
HT_HANDLE(MultiboardItem, "multiboarditem")
HT_HANDLE(Trackable, "trackable")
HT_HANDLE(Dialog, "dialog")
HT_HANDLE(Button, "button")
HT_HANDLE(TextTag, "texttag")
HT_HANDLE(Lightning, "lightning")
HT_HANDLE(Image, "image")
HT_HANDLE(Ubersplat, "ubersplat")
HT_HANDLE(Region, "region")
HT_HANDLE(FogState, "fogstate")
HT_HANDLE(FogModifier, "fogmodifier")
HT_HANDLE(Hashtable, "hashtable")
HT_HANDLE(Frame, "framehandle")
HT_SAVE_HANDLE(Agent, "agent")

#undef HT_SAVE_HANDLE
#undef HT_HANDLE
