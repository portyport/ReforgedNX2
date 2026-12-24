#include "../g_local.h"
#include "units/effect_draw.h"

#define RESOURCE_TEXT_VELOCITY_Y 0.03f   // share of the viewport height per second; stock Gold/LumberTextVelocity
#define RESOURCE_TEXT_FONT_SCALE 600.0f  // font units (thousandths of the UI) per *TextHeight, a share of the viewport's
                                         // height, 0.6 UI units: 0.024 is 14 px at 768 lines (input-gain-text.j, #2139),
                                         // as G_TextTagPresentation has it; Warsmash's 500 drew it 5/6 as large
#define WISP_LUMBER_TEXT_LIFT 100.0f     // world units; 1.29.2 drew a Wisp's "+5" this high over it, and its harvest is
                                         // the one that hands the text a height (input-gain-place.j's s13, #2139)

static uint8_t resource_text_byte(int value) {
    return (uint8_t)MAX(0, MIN(255, value));
}

/* Warcraft Misc *TextColor fields are authored as alpha, red, green, blue. */
static color32_t resource_text_color(cstring_t field, color32_t fallback) {
    cstring_t value = Stb_IniCacheFind(&game.config.misc, "Misc", field);
    int a, r, g, b;

    if (!value || sscanf(value, "%d,%d,%d,%d", &a, &r, &g, &b) != 4)
        return fallback;
    return MAKE(color32_t,
        resource_text_byte(r), resource_text_byte(g),
        resource_text_byte(b), resource_text_byte(a));
}

static float resource_text_float(cstring_t field, float fallback) {
    cstring_t value = Stb_IniCacheFind(&game.config.misc, "Misc", field);
    return value && *value ? (float)atof(value) : fallback;
}

static uint32_t resource_text_color_bits(color32_t color) {
    return (uint32_t)color.r | ((uint32_t)color.g << 8) |
           ((uint32_t)color.b << 16) | ((uint32_t)color.a << 24);
}

static bool resource_text_style(uint32_t resource_state, bool bounty, miscText_t *style) {
    if (!style) return false;
    switch (resource_state) {
        case PLAYERSTATE_RESOURCE_GOLD:
            *style = MAKE(miscText_t,
                .name = bounty ? "Bounty" : "Gold",
                .fallback_color = MAKE(color32_t, 255, 220, 0, 255),
                .fallback_lifetime = 2.0f,
                .fallback_fade_start = 1.0f,
                .fallback_height = 0.024f,
                .fallback_velocity = { 0.0f, RESOURCE_TEXT_VELOCITY_Y });
            return true;
        case PLAYERSTATE_RESOURCE_LUMBER:
            *style = MAKE(miscText_t,
                /* 1.29.2 has no default for the LumberBountyText* keys and no stock file sets them: a kill's lumber
                 * shows no text unless the map's constants author one (#2903). It drew over the gold text. */
                .name = bounty ? "LumberBounty" : "Lumber",
                .fallback_color = MAKE(color32_t, 0, 200, 80, 255),
                .fallback_lifetime = bounty ? 0.0f : 2.0f,
                .fallback_fade_start = 1.0f,
                .fallback_height = 0.024f,
                .fallback_velocity = { 0.0f, RESOURCE_TEXT_VELOCITY_Y });
            return true;
        default:
            return false;
    }
}

/* The one writer of a Misc-styled floating text (g_local.h's miscText_t): color, lifetime, fade, height and rise from
 * the "<name>Text*" keys, the fallbacks only where the data omits a key. The caller has already decided who may see
 * it; each viewer gets a message of its own and the coordinates are never multicast. */
void G_MiscFloatingText(miscText_t const *tag, edict_t *const *viewers, uint32_t viewer_count) {
    char field[64];
    color32_t color;
    float lifetime, fade_start, height;
    vec2_t vel;
    cstring_t vel_text;
    uint32_t color_bits, lifetime_ms, fade_start_ms, font_size;
    int32_t font;

    if (!tag || !tag->text || !viewer_count) return; /* Leave no unsent payload in gi.Write. */
    if (!gi.Write || !gi.unicast || !gi.RegisterMedia) return;

    snprintf(field, sizeof(field), "%sTextColor", tag->name);
    color = resource_text_color(field, tag->fallback_color);
    snprintf(field, sizeof(field), "%sTextLifetime", tag->name);
    lifetime = resource_text_float(field, tag->fallback_lifetime);
    snprintf(field, sizeof(field), "%sTextFadeStart", tag->name);
    fade_start = resource_text_float(field, tag->fallback_fade_start);
    snprintf(field, sizeof(field), "%sTextHeight", tag->name);
    height = resource_text_float(field, tag->fallback_height);
    /* "x,y,?" with x and y the share of the viewport's height crossed per second, measured in 1.29.2: 0.04 rose 35
     * and 0.03 rose 26 pixels a second in a 900-pixel viewport. Every text rose at 60 window pixels, Warsmash's
     * built-in, whatever its key said (issue #591). The third value (100 in every stock key) is not measured. */
    snprintf(field, sizeof(field), "%sTextVelocity", tag->name);
    vel_text = Stb_IniCacheFind(&game.config.misc, "Misc", field);
    vel = tag->fallback_velocity;
    if (vel_text && sscanf(vel_text, "%f,%f", &vel.x, &vel.y) != 2) vel = tag->fallback_velocity;

    if (lifetime <= 0.0f || height <= 0.0f) return;
    fade_start = MAX(0.0f, MIN(fade_start, lifetime));
    lifetime_ms = (uint32_t)(lifetime * 1000.0f + 0.5f);
    fade_start_ms = (uint32_t)(fade_start * 1000.0f + 0.5f);
    font_size = (uint32_t)MAX(1.0f, height * RESOURCE_TEXT_FONT_SCALE + 0.5f);
    font = GI_FontIndex(&gi, Theme_String("MasterFont", "Fonts\\FRIZQT__.TTF"), font_size);
    if (font <= 0 || font >= MAX_FONTSTYLES) return;

    color_bits = resource_text_color_bits(color);

    /* gi.unicast() drains the shared temporary-message buffer; re-encode the
     * same event for each eligible viewer, never multicast its coordinates. */
    FOR_LOOP(i, viewer_count) {
        gi.Write(PF_BYTE, &(int32_t){ svc_temp_entity });
        gi.Write(PF_BYTE, &(int32_t){ TE_FLOATING_TEXT });
        gi.Write(PF_POSITION, &tag->origin);
        gi.Write(PF_STRING, tag->text);
        gi.Write(PF_LONG, &(int32_t){ (int32_t)color_bits });
        gi.Write(PF_SHORT, &font);
        gi.Write(PF_LONG, &(int32_t){ (int32_t)lifetime_ms });
        gi.Write(PF_LONG, &(int32_t){ (int32_t)fade_start_ms });
        gi.Write(PF_FLOAT, &vel.x);
        gi.Write(PF_FLOAT, &vel.y);
        gi.unicast(viewers[i]);
    }
}

static void resource_gain_text(edict_t *source, uint32_t resource_state, int32_t amount,
                               bool bounty, uint32_t recipient) {
    miscText_t style;
    char text[32];
    edict_t *viewers[MAX_CLIENTS];
    uint32_t viewer_count = 0;

    if (!source || amount <= 0 || !resource_text_style(resource_state, bounty, &style)) return;
    if (recipient >= MAX_PLAYERS) return;

    /* Resolve every connected audience member before serializing anything.
     * Basic control/vision alone never exposes income coordinates; the owner's
     * advanced grant to the viewer decides, as for the Team Resources HUD.
     * Bounty remains recipient-only, even with advanced shared control.
     * A disconnected/computer owner may still have an authorised ally. */
    FOR_LOOP(i, MIN((uint32_t)game.max_clients, (uint32_t)MAX_CLIENTS)) {
        gameClient_t *client = &game.clients[i];
        uint32_t const number = client->ps.number;
        edict_t *ent;

        if (!client->connected || number >= MAX_PLAYERS) continue;
        if (number != recipient &&
            (bounty || !G_CanViewTeamResources(number, recipient))) continue;
        ent = G_GetPlayerEntityByNumber(number);
        if (!ent || ent->client != client) continue;
        viewers[viewer_count++] = ent;
    }
    snprintf(text, sizeof(text), "+%d", (int)amount);
    style.text = text;
    /* Every text was on the source's position, ten above it (Warsmash's lift, which 1.29.2 has not, #2139). */
    style.origin = G_UnitDrawPlace(source);
    if (!bounty && resource_state == PLAYERSTATE_RESOURCE_LUMBER && S_WispHarvestCanLumber(source))
        style.origin.z += WISP_LUMBER_TEXT_LIFT;
    G_MiscFloatingText(&style, viewers, viewer_count);
}

void G_ResourceGainEvent(edict_t *source, uint32_t recipient, uint32_t resource_state, int32_t amount) {
    resource_gain_text(source, resource_state, amount, false, recipient);
}

void G_BountyGainEvent(edict_t *victim, uint32_t recipient, uint32_t resource_state, int32_t amount) {
    resource_gain_text(victim, resource_state, amount, true, recipient);
}
