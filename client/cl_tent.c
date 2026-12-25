#include "client.h"
#include "cl_clock.h"

#define MAX_MISSILES 64
#define CONFIRMATION_ROUNDS 2 // times the arrows of an order run to its point
#define MAX_FLOATING_TEXTS 128     /* entries; fits 100 WC3 tags plus transient labels without dropping script text */
#define MAX_ENTITY_INDICATORS 32     /* entries; repeated calls for one entity reuse its slot */
#define ENTITY_INDICATOR_LOOKUP_SIZE 64 /* power-of-two, at most half filled */
#define FLOATING_TEXT_CAPACITY 1024 /* bytes including terminator; as long as the longest text the game sends. Was 128,
                                     * which cut a 150-byte map description a script showed as a text tag */

typedef struct  {
    vec3_t origin;
    uint32_t timespamp;
    color32_t tint;
} moveConfirmation_t;

typedef enum {
    MISSILE_FREE,
    MISSILE_NORMAL,
} mistype_t;

typedef struct {
    mistype_t type;
    vec3_t origin;
    float angle;
    float speed;
    uint32_t model;
    uint32_t starttime;
    uint32_t killtime;
} missile_t;


typedef struct {
    bool active;
    uint32_t entity;
    color32_t color;
    uint32_t starttime;
} entityIndicator_t;

typedef struct {
    bool active;
    vec3_t origin;
    char text[FLOATING_TEXT_CAPACITY];
    color32_t color;
    uint32_t font;        /* configstring font index */
    float em;             /* a text tag's exact em in UI units, which its font's whole size only approximates */
    vec2_t offset;        /* canvas displacement accumulated before the latest velocity update */
    uint32_t updated;     /* remaining lifetime and velocity apply from this update */
    uint32_t starttime;
    uint32_t lifetime;    /* ms */
    uint32_t fade_start;  /* ms from spawn */
    float velocity_x;  /* UI units per second (ui_velocity) or share of the viewport height per second */
    float velocity_y;  /* the same; positive rises */
    uint32_t texttag_id, texttag_generation;
    uint32_t visible_clients;
    uint32_t attached_entity;
    float height_offset;
    bool is_texttag, permanent, ui_velocity;
} floatingText_t;

struct {
    missile_t missiles[MAX_MISSILES];
    entityIndicator_t indicators[MAX_ENTITY_INDICATORS];
    floatingText_t texts[MAX_FLOATING_TEXTS];
} tents = { 0 };

/* The indicator pool is small, but checking every slot for every visible
 * entity is costly. Rebuild a compact index once per client timestamp (or
 * after a received indicator event), preserving the first matching slot. */
static struct {
    uint32_t time;
    uint8_t slots[ENTITY_INDICATOR_LOOKUP_SIZE]; /* slot + 1, 0 = empty */
    uint8_t count;
    bool valid;
} indicator_lookup;

static uint32_t CL_IndicatorHash(uint32_t entity) {
    return (entity * 2654435761u) & (ENTITY_INDICATOR_LOOKUP_SIZE - 1);
}

static void CL_BuildIndicatorLookup(void) {
    if (indicator_lookup.valid && indicator_lookup.time == cl.time) return;

    memset(indicator_lookup.slots, 0, sizeof(indicator_lookup.slots));
    indicator_lookup.count = 0;
    FOR_LOOP(i, MAX_ENTITY_INDICATORS) {
        entityIndicator_t *indicator = &tents.indicators[i];
        uint32_t slot;
        if (!indicator->active) continue;
        if (CL_AgeAt(cl.time, indicator->starttime) >= ENTITY_INDICATOR_LIFETIME) {
            indicator->active = false;
            continue;
        }
        slot = CL_IndicatorHash(indicator->entity);
        while (indicator_lookup.slots[slot]) {
            entityIndicator_t const *indexed =
                &tents.indicators[indicator_lookup.slots[slot] - 1];
            /* The previous linear scan took the earliest matching slot. */
            if (indexed->entity == indicator->entity) break;
            slot = (slot + 1) & (ENTITY_INDICATOR_LOOKUP_SIZE - 1);
        }
        if (!indicator_lookup.slots[slot]) {
            indicator_lookup.slots[slot] = i + 1;
            indicator_lookup.count++;
        }
    }
    indicator_lookup.time = cl.time;
    indicator_lookup.valid = true;
}

moveConfirmation_t cl_confs[MAX_CONFIRMATION_OBJECTS] = { 0 };
uint32_t cl_confcounter = 0;

/* Transient labels are presentation-only. If a pathological burst fills the
 * bounded pool, replacing the oldest label avoids unbounded client memory. */
static floatingText_t *CL_AllocFloatingText(void) {
    floatingText_t *oldest = &tents.texts[0], *hidden = NULL;
    FOR_LOOP(i, MAX_FLOATING_TEXTS) {
        /* A hidden keyed label can return with the same generation. Prefer a slot without motion history. */
        if (!tents.texts[i].active) {
            if (!tents.texts[i].is_texttag) return &tents.texts[i];
            if (!hidden || tents.texts[i].updated < hidden->updated) hidden = &tents.texts[i];
        }
        if (tents.texts[i].starttime < oldest->starttime) oldest = &tents.texts[i];
    }
    return hidden ? hidden : oldest;
}

static floatingText_t *CL_FindTextTag(uint32_t id) {
    FOR_LOOP(i, MAX_FLOATING_TEXTS) {
        floatingText_t *text = &tents.texts[i];
        if (text->is_texttag && text->texttag_id == id) return text;
    }
    return NULL;
}

static entityIndicator_t *CL_AllocIndicator(uint32_t entity) {
    entityIndicator_t *oldest = &tents.indicators[0];

    FOR_LOOP(i, MAX_ENTITY_INDICATORS) {
        entityIndicator_t *indicator = &tents.indicators[i];
        if (indicator->active && indicator->entity == entity) return indicator;
        if (!indicator->active) return indicator;
        if (indicator->starttime < oldest->starttime) oldest = indicator;
    }
    return oldest;
}

missile_t *CL_AllocMissile(void) {
    FOR_LOOP(i, MAX_MISSILES) {
        if (tents.missiles[i].type == MISSILE_FREE) {
            return &tents.missiles[i];
        }
    }
    return tents.missiles;
}

void CL_AllocateConfirmationObject(vec3_t const *origin, color32_t tint) {
    uint32_t i = cl_confcounter++;
    cl_confs[i % MAX_CONFIRMATION_OBJECTS].origin = *origin;
    cl_confs[i % MAX_CONFIRMATION_OBJECTS].timespamp = cl.time;
    cl_confs[i % MAX_CONFIRMATION_OBJECTS].tint = tint;
}

void CL_ParseTEnt(sizeBuf_t *msg) {
    vec3_t pos;//, pos2, dir;
    tempEvent_t evt = MSG_ReadByte(msg);
    missile_t *missile;
    switch (evt) {
        case TE_MOVE_CONFIRMATION:
            MSG_ReadPos(msg, &pos);
            CL_AllocateConfirmationObject(&pos, (color32_t){ 0, 255, 0, 255 });
            break;
        case TE_ATTACK_CONFIRMATION:
            MSG_ReadPos(msg, &pos);
            CL_AllocateConfirmationObject(&pos, (color32_t){ 255, 0, 0, 255 });
            break;
        case TE_MISSILE:
            missile = CL_AllocMissile();
            MSG_ReadPos(msg, &missile->origin);
            missile->model = MSG_ReadShort(msg);
            missile->speed = MSG_ReadShort(msg);
            missile->killtime = MSG_ReadShort(msg) + cl.time;
            missile->angle = MSG_ReadAngle(msg);
            missile->starttime = cl.time;
            missile->type = MISSILE_NORMAL;
            break;
        case TE_ENTITY_INDICATOR:
            {
                entityIndicator_t *indicator;
                int32_t number = MSG_ReadLong(msg);
                uint32_t packed = (uint32_t)MSG_ReadLong(msg);

                if (number <= 0 || number >= MAX_CLIENT_ENTITIES) break;
                indicator = CL_AllocIndicator((uint32_t)number);
                indicator->entity = (uint32_t)number;
                indicator->color = MAKE(color32_t,
                    packed & 0xffu, (packed >> 8) & 0xffu,
                    (packed >> 16) & 0xffu, (packed >> 24) & 0xffu);
                indicator->starttime = cl.time;
                indicator->active = indicator->color.a != 0;
                indicator_lookup.valid = false;
            }
            break;
        case TE_FLOATING_TEXT:
            {
                /* Decoded into a local first: a text the viewer's option hides (CL_OptionText) takes no slot, so it
                 * never evicts a live text from the full pool. */
                floatingText_t tmp = { 0 }, *text = &tmp;
                char raw[sizeof(text->text)];
                cstring_t shown;
                uint32_t packed;
                int32_t font, lifetime, fade_start;

                MSG_ReadPos(msg, &text->origin);
                MSG_ReadStringN(msg, raw, sizeof(raw));
                shown = CL_OptionText(raw);
                snprintf(text->text, sizeof(text->text), "%s", shown ? shown : "");
                packed = (uint32_t)MSG_ReadLong(msg);
                text->color = MAKE(color32_t,
                    packed & 0xffu, (packed >> 8) & 0xffu,
                    (packed >> 16) & 0xffu, (packed >> 24) & 0xffu);
                font = MSG_ReadShort(msg);
                text->font = font > 0 && font < MAX_FONTSTYLES ? (uint32_t)font : 0;
                lifetime = MSG_ReadLong(msg);
                fade_start = MSG_ReadLong(msg);
                text->lifetime = lifetime > 0 ? (uint32_t)lifetime : 0;
                text->fade_start = fade_start > 0 ? (uint32_t)fade_start : 0;
                text->fade_start = MIN(text->fade_start, text->lifetime);
                text->velocity_x = MSG_ReadFloat(msg);
                text->velocity_y = MSG_ReadFloat(msg);
                text->starttime = cl.time;
                text->active = text->text[0] && text->lifetime > 0;
                if (text->active) *CL_AllocFloatingText() = tmp;
            }
            break;
        case TE_TEXT_TAG:
            {
                int32_t id = MSG_ReadShort(msg);
                uint32_t generation = (uint32_t)MSG_ReadLong(msg);
                int32_t operation = MSG_ReadByte(msg);
                floatingText_t *text;
                uint32_t starttime = cl.time;
                vec2_t offset = { 0 };
                uint32_t packed;
                int32_t font, lifetime, fade_start;

                if (id < 0) break;
                text = CL_FindTextTag((uint32_t)id);
                if (operation == 0) {
                    if (text && text->texttag_generation == generation) text->active = false;
                    break;
                }
                if (operation != 1) break;
                if (!text) text = CL_AllocFloatingText();
                else if (text->texttag_generation == generation) {
                    /* Integrate the previous velocity only up to this change. Applying the new speed to
                     * the whole age snapped a stopped label back to its anchor, then jumped on resume. */
                    float seconds = CL_AgeAt(cl.time, text->updated) / 1000.0f;
                    offset.x = text->offset.x + text->velocity_x * seconds;
                    offset.y = text->offset.y + text->velocity_y * seconds;
                    starttime = text->starttime;
                }
                memset(text, 0, sizeof(*text));
                text->offset = offset;
                text->updated = cl.time;
                text->texttag_id = (uint32_t)id;
                text->texttag_generation = generation;
                text->is_texttag = true;
                text->visible_clients = (uint32_t)MSG_ReadLong(msg);
                MSG_ReadPos(msg, &text->origin);
                text->attached_entity = (uint32_t)MSG_ReadLong(msg);
                text->height_offset = MSG_ReadFloat(msg);
                MSG_ReadStringN(msg, text->text, sizeof(text->text));
                packed = (uint32_t)MSG_ReadLong(msg);
                text->color = MAKE(color32_t,
                    packed & 0xffu, (packed >> 8) & 0xffu,
                    (packed >> 16) & 0xffu, (packed >> 24) & 0xffu);
                font = MSG_ReadShort(msg);
                text->font = font > 0 && font < MAX_FONTSTYLES ? (uint32_t)font : 0;
                text->em = MSG_ReadFloat(msg);
                lifetime = MSG_ReadLong(msg);
                fade_start = MSG_ReadLong(msg);
                text->lifetime = lifetime > 0 ? (uint32_t)lifetime : 0;
                text->fade_start = fade_start > 0 ? (uint32_t)fade_start : 0;
                text->fade_start = MIN(text->fade_start, text->lifetime);
                text->velocity_x = MSG_ReadFloat(msg);
                text->velocity_y = MSG_ReadFloat(msg);
                text->permanent = MSG_ReadByte(msg) != 0;
                text->ui_velocity = true;
                text->starttime = starttime;
                text->active = text->text[0] && text->font != 0;
            }
            break;
        case TE_TERRAIN_DEFORM:
            {
                terrainDeform_t deformation = { 0 };
                int32_t duration_ms, count, update_ms;
                deformation.id = (uint32_t)MSG_ReadLong(msg);
                deformation.type = (terrainDeformType_t)MSG_ReadByte(msg);
                FOR_LOOP(i, TERRAIN_DEFORM_FLOATS) deformation.data[i] = MSG_ReadFloat(msg);
                duration_ms = MSG_ReadLong(msg);
                count = MSG_ReadLong(msg);
                update_ms = MSG_ReadLong(msg);
                deformation.duration_ms = (uint32_t)MAX(0, duration_ms);
                deformation.count = (uint32_t)MAX(0, count);
                deformation.update_ms = (uint32_t)MAX(0, update_ms);
                deformation.flags = (uint32_t)MSG_ReadByte(msg);
                /* The renderer owns the descriptor: it rejects and logs an id or type it cannot draw, so the
                 * courier must not pre-filter on a type list it has no business knowing. */
                re.StartTerrainDeformation(&deformation);
            }
            break;
        case TE_TERRAIN_DEFORM_STOP:
            {
                uint32_t const id = (uint32_t)MSG_ReadLong(msg);
                uint32_t const fade_ms = (uint32_t)MSG_ReadLong(msg);
                re.StopTerrainDeformation(id, fade_ms);
            }
            break;
        case TE_TERRAIN_DEFORM_STOP_ALL:
            re.StopAllTerrainDeformations();
            break;
        default:
            Com_Error(ERR_DROP, "CL_ParseTEnt: bad type %d", evt);
            break;
    }
}

/* Build the transient point marker payload; preserve server-authored support Z and let the
 * WC3 renderer conform to exact walkable bridge deck geometry while keeping the +8 offset. */
static renderEntity_t CL_BuildConfirmationEntity(moveConfirmation_t const *mc, model_t *model) {
    renderEntity_t ent;
    memset(&ent, 0, sizeof(ent));
    float const terrain_z = CM_GetHeightAtPoint(mc->origin.x, mc->origin.y);
    ent.origin = mc->origin;
    ent.ground_offset = 8.0f;
    ent.origin.z = MAX(terrain_z, mc->origin.z) + ent.ground_offset;
    ent.scale = 1;
    ent.model = model;
    ent.tint = mc->tint;
    ent.flags |= RF_GROUND_CONFORM | RF_NO_FOGOFWAR | RF_NO_SHADOW | RF_NO_LIGHTING;
    return ent;
}

/* The arrows run to the point CONFIRMATION_ROUNDS times and are gone. Past the end of its animation a model stands in the
 * pose it was made in: kept for a second, the arrows of 567 ms jumped back out and stood there for the rest. */
static bool CL_ConfirmationPlace(uint32_t age, uint32_t length, float *place) {
    if (!length || age >= length * CONFIRMATION_ROUNDS) return false;
    *place = (float)(age % length) / (float)length;
    return true;
}

static void CL_AddConfirmationObject(moveConfirmation_t const *mc) {
    renderEntity_t ent;
    uint32_t length;
    float place;
    char anim[32];
    if (!cl.moveConfirmation) return; /* An empty server media slot disables the marker. */
    if (!re.GetModelAnimationDuration(cl.moveConfirmation, "#0", &length)) return;
    if (!CL_ConfirmationPlace(CL_AgeAt(cl.time, mc->timespamp), length, &place)) return;
    ent = CL_BuildConfirmationEntity(mc, cl.moveConfirmation);
    snprintf(anim, sizeof(anim), "#0@%.4f", place);
    if (re.SetEntityAnimFrame(cl.moveConfirmation, anim, &ent)) V_AddEntity(&ent);
}

void CL_AddMissile(missile_t const *missile) {
    vec3_t dir = { cos(missile->angle), sin(missile->angle), 0 };
    uint32_t const age = CL_AgeAt(cl.time, missile->starttime);
    float distance = age * missile->speed / 1000;
    renderEntity_t ent;
    memset(&ent, 0, sizeof(ent));
    float k = (float)age / (float)(missile->killtime - missile->starttime);
    ent.origin = Vector3_mad(&missile->origin, distance, &dir);
    ent.origin.z += sqrt(1.0 - fabs(k - 0.5) * 2.0) * 200;
    ent.scale = 1;
    ent.frame = 0;//cl.time % 1000;
    ent.oldframe = 0;//cl.time % 1000;
    ent.angle = missile->angle;
    ent.model = CL_Model(missile->model);
    V_AddEntity(&ent);
}

void CL_AddConfirmations(void) {
    FOR_LOOP(i, MAX_CONFIRMATION_OBJECTS) {
        if (cl_confs[i].tint.a) CL_AddConfirmationObject(cl_confs+i);
    }
}

void CL_AddMissiles(void) {
    FOR_LOOP(i, MAX_MISSILES) {
        missile_t *missile = tents.missiles+i;
        if (missile->type == MISSILE_FREE)
            continue;
        if (missile->killtime < cl.time) {
            missile->type = MISSILE_FREE;
            continue;;
        }
        CL_AddMissile(tents.missiles+i);
    }
}


/* The canvas height of one em of a registered font: the size its configstring names, 0 if it names none. */
static float CL_FontEm(int32_t font) {
    cstring_t split = strchr(cl.configstrings[CS_FONTS + font], ',');
    return split ? atoi(split + 1) / UI_FONT_COORD_SCALE : 0.0f;
}

/* Where a floating text sits on the canvas, its projected position at `screen`. It stands on it: its block's
 * bottom-left corner there, or further right in a window wider than 4:3 (UI_TEXTTAG_INDENT), words wrapped at
 * UI_TEXTTAG_WRAP, lines one em apart, so more lines grow upwards
 * (1.29.2, issue #781, docs/games/warcraft-3/multiboard-and-texttag.md#text-tag-layout). Its glyphs step from the
 * game's reference size (DRAW_REFERENCE_STEPS, #1403). A script's tag and the game's own "+10" are laid out alike;
 * the "+10" hung from its position before #2139. */
static drawText_t CL_FloatingTextLayout(floatingText_t const *text, vec2_t screen) {
    float const left = screen.x + UI_TEXTTAG_INDENT * (SCR_UICanvasWidth() - UI_BASE_WIDTH);
    rect_t const rect = MAKE(rect_t, left, screen.y - UI_BASE_HEIGHT, UI_TEXTTAG_WRAP, UI_BASE_HEIGHT);
    return MAKE(drawText_t, .font = CL_Font(text->font), .text = text->text, .rect = rect,
                .textWidth = UI_TEXTTAG_WRAP, .flags = DRAW_WORD_WRAP | DRAW_REFERENCE_STEPS,
                .lineAdvance = CL_FontEm(text->font), .stepEm = text->em,
                .halign = FONT_JUSTIFYLEFT, .valign = FONT_JUSTIFYBOTTOM);
}

/* Draw generic world labels after the 3D frame so they remain presentation
 * overlays while still projecting from a stable world-space spawn point. */
void CL_DrawTEnts(void) {
    size2_t const window = re.GetWindowSize();
    float const pixel_x = window.width ? SCR_UICanvasWidth() / (float)window.width : 0.0f;
    float const pixel_y = window.height ? UI_BASE_HEIGHT / (float)window.height : 0.0f;

    FOR_LOOP(i, MAX_FLOATING_TEXTS) {
        floatingText_t *text = &tents.texts[i];
        vec2_t screen;
        uint32_t age;
        float seconds, alpha = 1.0f;
        color32_t color, shadow;
        drawText_t draw;

        if (!text->active) continue;
        age = CL_AgeAt(cl.time, text->is_texttag ? text->updated : text->starttime);
        if (!text->permanent && text->lifetime && age >= text->lifetime) {
            text->active = false;
            continue;
        }
        if (text->is_texttag && (cl.playerstate.number >= 32 ||
            !(text->visible_clients & (1u << cl.playerstate.number)))) continue;
        if (text->is_texttag && text->attached_entity < MAX_CLIENT_ENTITIES &&
            cl.ents[text->attached_entity].current.model) {
            text->origin = cl.ents[text->attached_entity].current.origin;
            text->origin.z += text->height_offset;
        }
        if (!CL_Font(text->font) || !SCR_ProjectWorldPoint(&text->origin, &screen))
            continue;

        if (age >= text->fade_start && text->lifetime > text->fade_start) {
            alpha = (float)(text->lifetime - age) /
                    (float)(text->lifetime - text->fade_start);
        }
        seconds = (float)age / 1000.0f;
        if (text->ui_velocity) {
            screen.x += text->offset.x + text->velocity_x * seconds;
            screen.y -= text->offset.y + text->velocity_y * seconds;
        } else {
            /* A share of the viewport's height per second, the unit the game sends since protocol v51; it was window
             * pixels, which made the rise depend on the resolution. */
            screen.x += text->velocity_x * seconds * UI_BASE_HEIGHT;
            screen.y -= text->velocity_y * seconds * UI_BASE_HEIGHT;
        }
        color = text->color;
        color.a = (uint8_t)(color.a * MAX(0.0f, MIN(1.0f, alpha)));
        shadow = MAKE(color32_t, 0, 0, 0, color.a);

        /* Warsmash's built-in gain labels are left-origin text with a small
         * dark drop shadow; the game, not this generic client path, supplies
         * resource-specific colour/font/timing. */
        draw = CL_FloatingTextLayout(text, screen);
        draw.rect.x += 3.0f * pixel_x, draw.rect.y += 1.0f * pixel_y, draw.color = shadow;
        re.DrawText(&draw);
        draw = CL_FloatingTextLayout(text, screen);
        draw.color = color;
        re.DrawText(&draw);
    }
}

#ifdef BZ_TESTS
#include "shared/test.h"
#include "cl_texttag_motion_test.inc"

TEST(client_tent, confirmation_carries_walkable_ground_conform_contract) {
    model_t model = { 0 };
    moveConfirmation_t const confirmation = {
        .origin = { 128.0f, 256.0f, 0.0f },
        .timespamp = 100,
        .tint = { 0, 255, 0, 255 },
    };
    uint32_t const old_time = cl.time;
    renderEntity_t ent;

    cl.time = 250;
    ent = CL_BuildConfirmationEntity(&confirmation, &model);

    T_ASSERT(ent.flags & RF_GROUND_CONFORM);
    T_ASSERT(ent.model == &model);
    T_FEQ(ent.ground_offset, 8.0f, 0.001f);
    T_FEQ(ent.origin.x, confirmation.origin.x, 0.001f);
    T_FEQ(ent.origin.y, confirmation.origin.y, 0.001f);

    moveConfirmation_t const elevated = {
        .origin = { 128.0f, 256.0f, 180.0f },
        .timespamp = 100,
        .tint = { 255, 0, 0, 255 },
    };
    ent = CL_BuildConfirmationEntity(&elevated, &model);
    T_FEQ(ent.origin.z, 188.0f, 0.001f);

    cl.time = old_time;
}

TEST(client_tent, the_arrows_of_an_order_run_twice_and_are_gone) {
    float first, second;
    T_ASSERT(CL_ConfirmationPlace(300, 567, &first) && CL_ConfirmationPlace(867, 567, &second));
    T_FEQ(first, 300.0f / 567.0f, 0.001f); T_FEQ(second, first, 0.001f);
    T_ASSERT(CL_ConfirmationPlace(566, 567, &first) && CL_ConfirmationPlace(1133, 567, &second));
    T_ASSERT(first < 1.0f && second < 1.0f); /* never at the end, where the model has no pose */
    T_ASSERT(!CL_ConfirmationPlace(1134, 567, &first));
    T_ASSERT(!CL_ConfirmationPlace(0, 0, &first));
}

static terrainDeform_t test_deform;
static uint32_t test_deform_starts, test_deform_stop_id, test_deform_stop_fade, test_deform_stop_alls;
static void test_start_deform(terrainDeform_t const *deformation) { test_deform = *deformation; test_deform_starts++; }
static void test_stop_deform(uint32_t id, uint32_t fade_ms) { test_deform_stop_id = id; test_deform_stop_fade = fade_ms; }
static void test_stop_all_deforms(void) { test_deform_stop_alls++; }

TEST(client_tent, texttag_updates_keep_identity_and_ignore_stale_removal) {
    uint8_t buf[256];
    sizeBuf_t sb = { .data = buf, .maxsize = sizeof(buf) };
    floatingText_t saved_texts[MAX_FLOATING_TEXTS];
    vec3_t const pos = { 12.0f, 34.0f, 56.0f };
    uint32_t const old_time = cl.time;

    memcpy(saved_texts, tents.texts, sizeof(saved_texts));
    memset(tents.texts, 0, sizeof(tents.texts));
    cl.time = 400;
    MSG_WriteByte(&sb, TE_TEXT_TAG);
    MSG_WriteShort(&sb, 4);
    MSG_WriteLong(&sb, 19);
    MSG_WriteByte(&sb, 1);
    MSG_WriteLong(&sb, 3);
    MSG_WritePos(&sb, &pos);
    MSG_WriteLong(&sb, -1);
    MSG_WriteFloat(&sb, 40.0f);
    MSG_WriteString(&sb, "150!");
    MSG_WriteLong(&sb, (int32_t)0xff0000ffu);
    MSG_WriteShort(&sb, 2);
    MSG_WriteFloat(&sb, 0.0276f);
    MSG_WriteLong(&sb, 2000);
    MSG_WriteLong(&sb, 1000);
    MSG_WriteFloat(&sb, 0.0f);
    MSG_WriteFloat(&sb, 0.03f);
    MSG_WriteByte(&sb, 0);
    CL_ParseTEnt(&sb);
    T_EQ(sb.readcount, sb.cursize);
    T_ASSERT(tents.texts[0].active);
    T_ASSERT(tents.texts[0].is_texttag);
    T_EQ(tents.texts[0].texttag_id, 4u);
    T_EQ(tents.texts[0].texttag_generation, 19u);
    T_STREQ(tents.texts[0].text, "150!");
    T_EQ(tents.texts[0].visible_clients, 3u);
    T_EQ(tents.texts[0].attached_entity, UINT32_MAX);
    T_FEQ(tents.texts[0].height_offset, 40.0f, 0.001f);
    T_FEQ(tents.texts[0].em, 0.0276f, 0.00001f); /* size 20's exact em, which font size 28 rounds (#1403) */
    T_EQ(tents.texts[0].lifetime, 2000u);
    T_EQ(tents.texts[0].fade_start, 1000u);
    T_FEQ(tents.texts[0].velocity_y, 0.03f, 0.0001f);
    T_EQ(tents.texts[0].starttime, 400u);

    sb.cursize = sb.readcount = 0;
    cl.time = 750;
    MSG_WriteByte(&sb, TE_TEXT_TAG);
    MSG_WriteShort(&sb, 4);
    MSG_WriteLong(&sb, 19);
    MSG_WriteByte(&sb, 1);
    MSG_WriteLong(&sb, 1);
    MSG_WritePos(&sb, &pos);
    MSG_WriteLong(&sb, -1);
    MSG_WriteFloat(&sb, 40.0f);
    MSG_WriteString(&sb, "updated");
    MSG_WriteLong(&sb, (int32_t)0xff0000ffu);
    MSG_WriteShort(&sb, 2);
    MSG_WriteFloat(&sb, 0.0276f);
    MSG_WriteLong(&sb, 2000);
    MSG_WriteLong(&sb, 1000);
    MSG_WriteFloat(&sb, 0.0f);
    MSG_WriteFloat(&sb, 0.03f);
    MSG_WriteByte(&sb, 0);
    CL_ParseTEnt(&sb);
    T_EQ(tents.texts[0].starttime, 400u);
    T_STREQ(tents.texts[0].text, "updated");

    sb.cursize = sb.readcount = 0;
    MSG_WriteByte(&sb, TE_TEXT_TAG);
    MSG_WriteShort(&sb, 4);
    MSG_WriteLong(&sb, 18);
    MSG_WriteByte(&sb, 0);
    CL_ParseTEnt(&sb);
    T_ASSERT(tents.texts[0].active);
    sb.cursize = sb.readcount = 0;
    MSG_WriteByte(&sb, TE_TEXT_TAG);
    MSG_WriteShort(&sb, 4);
    MSG_WriteLong(&sb, 19);
    MSG_WriteByte(&sb, 0);
    CL_ParseTEnt(&sb);
    T_ASSERT(!tents.texts[0].active);

    memcpy(tents.texts, saved_texts, sizeof(saved_texts));
    cl.time = old_time;
}

static size2_t test_text_window;
static size2_t test_text_window_size(void) { return test_text_window; }
static void test_text_scene(rect_t const *scene) { (void)scene; }

/* The layout of a text whose position is at (0.3, 0.2) of the canvas of a window. The caller restores `re`. */
static drawText_t test_text_layout(floatingText_t const *text, uint32_t width, uint32_t height) {
    test_text_window = MAKE(size2_t, .width = width, .height = height);
    re.GetWindowSize = test_text_window_size, re.SetUIScene = test_text_scene;
    CL_CanvasInit();
    return CL_FloatingTextLayout(text, MAKE(vec2_t, 0.3f, 0.2f));
}

/* A script's text tag and the game's own "+10" stand on their position, word-wrapped as 1.29.2's (issue #781). Until
 * #2139 the game's own hung from it on one line. */
TEST(client_tent, a_floating_text_stands_on_its_position_wrapped) {
    refExport_t const old_re = re;
    PATHSTR saved;
    strlcpy(saved, cl.configstrings[CS_FONTS + 1], sizeof(saved));
    strlcpy(cl.configstrings[CS_FONTS + 1], "Fonts\\FRIZQT__.TTF,21", sizeof(saved));
    FOR_LOOP(tag, 2) {
        floatingText_t const text = { .is_texttag = tag, .font = 1, .text = "Pick The Hero Of Your Choice!" };
        drawText_t const draw = test_text_layout(&text, 1024, 768);
        T_FEQ(draw.lineAdvance, 0.021f, 0.0001f); /* lines one em apart, as 1.29.2's */
        T_FEQ(draw.rect.y + draw.rect.h, 0.2f, 0.0001f);
        T_EQ(draw.halign, FONT_JUSTIFYLEFT);
        T_EQ(draw.valign, FONT_JUSTIFYBOTTOM);
        T_FEQ(draw.textWidth, UI_TEXTTAG_WRAP, 0.0001f);
        T_ASSERT(draw.flags & DRAW_WORD_WRAP);
    }
    strlcpy(cl.configstrings[CS_FONTS + 1], saved, sizeof(saved));
    re = old_re, CL_CanvasInit();
}

/* A text's left edge is on its position in a 4:3 window. In a wider one 1.29.2 draws it further right, by a tenth of
 * what the canvas is wider than 4:3's: 32 px in a 1280x720 window (#2139). Ours was 0.027 to the right in both. */
TEST(client_tent, a_floating_text_starts_further_right_in_a_wide_window) {
    refExport_t const old_re = re;
    FOR_LOOP(tag, 2) {
        floatingText_t const text = { .is_texttag = tag, .font = 1, .text = "+77" };
        T_FEQ(test_text_layout(&text, 1024, 768).rect.x, 0.3f, 0.0001f);
        T_FEQ(test_text_layout(&text, 1440, 900).rect.x, 0.3f + 0.016f, 0.0001f);
        T_FEQ(test_text_layout(&text, 1280, 720).rect.x, 0.3f + 0.02667f, 0.0001f);
    }
    re = old_re, CL_CanvasInit();
}

/* A text takes its glyph steps from the game's reference size, as 1.29.2 scales a tag's from the 0.05 tag's (#1403):
 * a script's tag to the exact em the game sent, the game's own "+10" to its font's (0). */
TEST(client_tent, a_floating_text_steps_from_the_reference_size) {
    floatingText_t text = { .is_texttag = true, .font = 1, .text = "H17H", .em = 0.0276f };
    T_ASSERT(CL_FloatingTextLayout(&text, (vec2_t){ 0.3f, 0.2f }).flags & DRAW_REFERENCE_STEPS);
    T_FEQ(CL_FloatingTextLayout(&text, (vec2_t){ 0.3f, 0.2f }).stepEm, 0.0276f, 0.00001f);
    text = MAKE(floatingText_t, .font = 1, .text = "+77");
    T_ASSERT(CL_FloatingTextLayout(&text, (vec2_t){ 0.3f, 0.2f }).flags & DRAW_REFERENCE_STEPS);
    T_FEQ(CL_FloatingTextLayout(&text, (vec2_t){ 0.3f, 0.2f }).stepEm, 0.0f, 0.00001f);
}

/* A text tag keeps the whole text the game sent: Troll And Elves' 150-byte map description lost all past 127 bytes,
 * where 1.29.2 drew texts of up to 4000 bytes whole (probe texttag-length.j). */
TEST(client_tent, a_texttag_keeps_a_long_text) {
    static uint8_t buf[2048];
    static char text[1016];
    sizeBuf_t sb = { .data = buf, .maxsize = sizeof(buf) };
    static floatingText_t saved_texts[MAX_FLOATING_TEXTS];
    memset(text, 'x', sizeof(text) - 3), strlcpy(text + sizeof(text) - 3, "OK", 3);
    memcpy(saved_texts, tents.texts, sizeof(saved_texts));
    memset(tents.texts, 0, sizeof(tents.texts));
    MSG_WriteByte(&sb, TE_TEXT_TAG);
    MSG_WriteShort(&sb, 1);
    MSG_WriteLong(&sb, 1);
    MSG_WriteByte(&sb, 1);
    MSG_WriteLong(&sb, 1);
    MSG_WritePos(&sb, &(vec3_t){ 0 });
    MSG_WriteLong(&sb, -1);
    MSG_WriteFloat(&sb, 0.0f);
    MSG_WriteString(&sb, text);
    MSG_WriteLong(&sb, -1);
    MSG_WriteShort(&sb, 1);
    MSG_WriteFloat(&sb, 0.0138f);
    MSG_WriteLong(&sb, 0);
    MSG_WriteLong(&sb, 0);
    MSG_WriteFloat(&sb, 0.0f);
    MSG_WriteFloat(&sb, 0.0f);
    MSG_WriteByte(&sb, 1);
    CL_ParseTEnt(&sb);
    T_EQ(sb.readcount, sb.cursize);
    T_STREQ(tents.texts[0].text, text);
    memcpy(tents.texts, saved_texts, sizeof(saved_texts));
}

/* The client is a pure courier for terrain-deformation events: it decodes the game's field order and hands
 * the descriptor to the renderer. The byte layout here mirrors G_SendTerrainDeformation in the WC3 game. */
TEST(client_tent, terrain_deform_temp_events_reach_the_renderer_intact) {
    uint8_t buf[256];
    sizeBuf_t sb = { .data = buf, .maxsize = sizeof(buf) };
    refExport_t api = re;

    re.StartTerrainDeformation = test_start_deform;
    re.StopTerrainDeformation = test_stop_deform;
    re.StopAllTerrainDeformations = test_stop_all_deforms;
    test_deform_starts = test_deform_stop_alls = 0;

    MSG_WriteByte(&sb, TE_TERRAIN_DEFORM);
    MSG_WriteLong(&sb, 41);
    MSG_WriteByte(&sb, TERRAIN_DEFORM_RIPPLE);
    FOR_LOOP(i, TERRAIN_DEFORM_FLOATS) MSG_WriteFloat(&sb, 10.0f + i);
    MSG_WriteLong(&sb, 1800);
    MSG_WriteLong(&sb, 3);
    MSG_WriteLong(&sb, 200);
    MSG_WriteByte(&sb, TERRAIN_DEFORM_LIMIT_NEGATIVE);
    MSG_WriteByte(&sb, TE_TERRAIN_DEFORM_STOP);
    MSG_WriteLong(&sb, 41);
    MSG_WriteLong(&sb, 300);
    MSG_WriteByte(&sb, TE_TERRAIN_DEFORM_STOP_ALL);
    FOR_LOOP(i, 3) CL_ParseTEnt(&sb);

    T_EQ(test_deform_starts, 1);
    T_EQ(test_deform.id, 41);
    T_EQ(test_deform.type, TERRAIN_DEFORM_RIPPLE);
    FOR_LOOP(i, TERRAIN_DEFORM_FLOATS) T_FEQ(test_deform.data[i], 10.0f + i, 0.001f);
    T_EQ(test_deform.duration_ms, 1800);
    T_EQ(test_deform.count, 3);
    T_EQ(test_deform.update_ms, 200);
    T_EQ(test_deform.flags, TERRAIN_DEFORM_LIMIT_NEGATIVE);
    T_EQ(test_deform_stop_id, 41);
    T_EQ(test_deform_stop_fade, 300);
    T_EQ(test_deform_stop_alls, 1);
    T_EQ(sb.readcount, sb.cursize);
    re = api;
}

static void CL_TestReceiveIndicator(uint32_t entity, uint32_t packed) {
    uint8_t bytes[16];
    sizeBuf_t msg = { .data = bytes, .maxsize = sizeof(bytes) };
    MSG_WriteByte(&msg, TE_ENTITY_INDICATOR);
    MSG_WriteLong(&msg, (int32_t)entity);
    MSG_WriteLong(&msg, (int32_t)packed);
    CL_ParseTEnt(&msg);
    T_EQ(msg.readcount, msg.cursize);
}

TEST(client_tent, indicator_lookup_preserves_flash_events_and_hash_collisions) {
    entityIndicator_t saved[MAX_ENTITY_INDICATORS];
    uint32_t const saved_time = cl.time;
    renderEntity_t ent = { 0 };

    memcpy(saved, tents.indicators, sizeof(saved));
    memset(tents.indicators, 0, sizeof(tents.indicators));
    indicator_lookup.valid = false;
    cl.time = 1000;
    /* The identifiers collide in the power-of-two lookup. */
    CL_TestReceiveIndicator(65, 0xff030201u);
    CL_TestReceiveIndicator(129, 0xff060504u);
    CL_TestReceiveIndicator(193, 0xff090807u);
    ent.number = 129;
    CL_ApplyIndicator(&ent);
    T_EQ(ent.indicator.r, 4);
    T_EQ(ent.indicator.g, 5);
    T_EQ(ent.indicator.b, 6);
    T_EQ(ent.indicator.a, 255);
    ent = (renderEntity_t){ .number = 65 };
    CL_ApplyIndicator(&ent);
    T_EQ(ent.indicator.r, 1);
    ent = (renderEntity_t){ .number = 193 };
    CL_ApplyIndicator(&ent);
    T_EQ(ent.indicator.r, 7);
    ent = (renderEntity_t){ .number = 999 };
    CL_ApplyIndicator(&ent);
    T_EQ(ent.indicator.a, 0);

    /* 1.29.2 phases: on 0-300 ms, off 300-600, on 600-900, off 900-1100. */
    cl.time = 1299;
    ent = (renderEntity_t){ .number = 129 };
    CL_ApplyIndicator(&ent);
    T_EQ(ent.indicator.a, 255);
    cl.time = 1300;
    ent = (renderEntity_t){ .number = 129 };
    CL_ApplyIndicator(&ent);
    T_EQ(ent.indicator.a, 0);
    cl.time = 1600;
    ent = (renderEntity_t){ .number = 129 };
    CL_ApplyIndicator(&ent);
    T_EQ(ent.indicator.r, 4);
    /* Same-timestamp updates must invalidate the index and restart the flash. */
    CL_TestReceiveIndicator(129, 0xff0c0b0au);
    ent = (renderEntity_t){ .number = 129 };
    CL_ApplyIndicator(&ent);
    T_EQ(ent.indicator.r, 10);
    CL_TestReceiveIndicator(129, 0u); /* alpha-zero cancels the effect */
    ent = (renderEntity_t){ .number = 129 };
    CL_ApplyIndicator(&ent);
    T_EQ(ent.indicator.a, 0);
    ent = (renderEntity_t){ .number = 65 };
    CL_ApplyIndicator(&ent);
    T_EQ(ent.indicator.r, 1);
    cl.time = 2099; /* second flash is over, the slot lives to 1100 ms */
    ent = (renderEntity_t){ .number = 65 };
    CL_ApplyIndicator(&ent);
    T_EQ(ent.indicator.a, 0);
    T_ASSERT(tents.indicators[0].active);
    cl.time = 2100;
    ent = (renderEntity_t){ .number = 65 };
    CL_ApplyIndicator(&ent);
    T_EQ(ent.indicator.a, 0);
    T_ASSERT(!tents.indicators[0].active);
    T_EQ(indicator_lookup.count, 0);

    memcpy(tents.indicators, saved, sizeof(saved));
    indicator_lookup.valid = false;
    cl.time = saved_time;
}

TEST(client_tent, indicator_lookup_preserves_first_slot_and_oldest_replacement) {
    entityIndicator_t saved[MAX_ENTITY_INDICATORS];
    uint32_t const saved_time = cl.time;
    renderEntity_t ent = { 0 };

    memcpy(saved, tents.indicators, sizeof(saved));
    memset(tents.indicators, 0, sizeof(tents.indicators));
    indicator_lookup.valid = false;
    cl.time = 2000;
    FOR_LOOP(i, MAX_ENTITY_INDICATORS) {
        tents.indicators[i] = (entityIndicator_t){
            .active = true, .entity = i + 1,
            .color = { (uint8_t)(i + 1), 0, 0, 255 },
            .starttime = 1900 + i,
        };
    }
    /* A duplicate can exist if an earlier inactive slot was reused while
     * another slot still held that entity; the original scan chose first. */
    tents.indicators[7].entity = 1;
    ent.number = 1;
    CL_ApplyIndicator(&ent);
    T_EQ(ent.indicator.r, 1);
    T_EQ(indicator_lookup.count, MAX_ENTITY_INDICATORS - 1);

    /* A full pool replaces the oldest slot and invalidates this timestamp. */
    CL_TestReceiveIndicator(1000, 0xff00bb00u);
    ent = (renderEntity_t){ .number = 1 };
    CL_ApplyIndicator(&ent);
    T_EQ(ent.indicator.r, 8); /* duplicate still present at slot 7 */
    ent = (renderEntity_t){ .number = 1000 };
    CL_ApplyIndicator(&ent);
    T_EQ(ent.indicator.g, 187);
    CL_TestReceiveIndicator(1000, 0xff112233u);
    ent = (renderEntity_t){ .number = 1000 };
    CL_ApplyIndicator(&ent);
    T_EQ(ent.indicator.r, 51);
    T_EQ(ent.indicator.g, 34);
    T_EQ(ent.indicator.b, 17);

    memcpy(tents.indicators, saved, sizeof(saved));
    indicator_lookup.valid = false;
    cl.time = saved_time;
}

TEST(client_tent, indicator_lookup_expires_across_time_wrap_and_clears_on_reset) {
    uint8_t saved_tents[sizeof(tents)];
    moveConfirmation_t saved_confs[MAX_CONFIRMATION_OBJECTS];
    uint32_t const saved_time = cl.time;
    renderEntity_t ent = { .number = 42 };

    memcpy(saved_tents, &tents, sizeof(tents));
    memcpy(saved_confs, cl_confs, sizeof(cl_confs));
    memset(tents.indicators, 0, sizeof(tents.indicators));
    indicator_lookup.valid = false;
    tents.indicators[0] = (entityIndicator_t){
        .active = true, .entity = 42, .color = { 8, 7, 6, 255 },
        .starttime = UINT32_MAX - 100u,
    };
    cl.time = 100;
    CL_ApplyIndicator(&ent);
    T_EQ(ent.indicator.r, 8);
    cl.time = 1000; /* 1,101 ms after start, modulo uint32_t: just past the 1.1 s lifetime */
    ent.indicator = (color32_t){ 0 };
    CL_ApplyIndicator(&ent);
    T_EQ(ent.indicator.a, 0);
    T_EQ(indicator_lookup.count, 0);
    CL_TestReceiveIndicator(42, 0xff070605u);
    ent.indicator = (color32_t){ 0 };
    CL_ApplyIndicator(&ent);
    T_EQ(ent.indicator.r, 5);
    CL_ClearTEnts();
    ent.indicator = (color32_t){ 0 };
    CL_ApplyIndicator(&ent);
    T_EQ(ent.indicator.a, 0);
    T_EQ(indicator_lookup.count, 0);

    memcpy(&tents, saved_tents, sizeof(tents));
    memcpy(cl_confs, saved_confs, sizeof(cl_confs));
    indicator_lookup.valid = false;
    cl.time = saved_time;
}
#include "cl_tent_clock_test.inc"
#endif

bool CL_HasActiveIndicators(void) {
    CL_BuildIndicatorLookup();
    return indicator_lookup.count > 0;
}

void CL_ApplyIndicator(renderEntity_t *ent) {
    uint32_t slot;
    entityIndicator_t const *indicator;

    if (!ent || !ent->number) return;
    CL_BuildIndicatorLookup();
    if (!indicator_lookup.count) return;
    slot = CL_IndicatorHash(ent->number);
    while (indicator_lookup.slots[slot]) {
        indicator = &tents.indicators[indicator_lookup.slots[slot] - 1];
        if (indicator->entity == ent->number) {
            uint32_t const age = CL_AgeAt(cl.time, indicator->starttime);
            if (age % ENTITY_INDICATOR_PERIOD < ENTITY_INDICATOR_ON_TIME)
                ent->indicator = indicator->color;
            return;
        }
        slot = (slot + 1) & (ENTITY_INDICATOR_LOOKUP_SIZE - 1);
    }
}

void CL_ClearTEnts(void) {
    memset(&tents, 0, sizeof(tents));
    memset(cl_confs, 0, sizeof(cl_confs));
    indicator_lookup.valid = false;
}

void CL_AddTEnts(void) {
    CL_AddConfirmations();
    CL_AddMissiles();
}
