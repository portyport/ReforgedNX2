/* cl_hud_options.inc — what the player's Options add to the HUD the game authors: Cooldown in seconds and Hotkey letters
 * on command buttons, the unit life bars' team colour and hero level, and the actions-per-minute counter. Included by
 * cl_scrn.c, whose fonts and layout frames these use. */

/* ---- Actions per minute ---- */

#define APM_SECONDS 60 // seconds; the window the count runs over, so the number is a rate without any scaling

static struct { uint32_t second, count; } apm_buckets[APM_SECONDS];

/* One key or mouse button pressed in a game. */
void CL_ApmAction(uint32_t time) {
    uint32_t const second = time / 1000;
    if (apm_buckets[second % APM_SECONDS].second != second) apm_buckets[second % APM_SECONDS].count = 0;
    apm_buckets[second % APM_SECONDS].second = second;
    apm_buckets[second % APM_SECONDS].count++;
}

static uint32_t SCR_Apm(uint32_t time) {
    uint32_t const second = time / 1000;
    uint32_t total = 0;
    FOR_LOOP(i, APM_SECONDS)
        if (second - apm_buckets[i].second < APM_SECONDS) total += apm_buckets[i].count;
    return total;
}

/* A short text on a dark plate, so it reads over any picture behind it. */
static void SCR_DrawPlateText(rect_t box, cstring_t words, color32_t ink) {
    font_t const *font = SCR_LocalNotificationFont();
    if (!font) return;
    re.DrawFill(&box, MAKE(color32_t, 0, 0, 0, 190));
    drawText_t const text = { .font = font, .text = words, .rect = box, .textWidth = box.w, .color = ink,
        .halign = FONT_JUSTIFYCENTER, .valign = FONT_JUSTIFYMIDDLE };
    re.DrawText(&text);
}

/* Under the resource bar's right end, where nothing else stands. */
static void SCR_DrawApm(void) {
    char words[16];
    if (!Cvar_Integer("cl_show_apm", 0) || cls.state != ca_active ||
        cl.playerstate.client_ui_state == CLIENT_UI_LOADING) return;
    rect_t const scene = CL_Canvas()->scene;
    snprintf(words, sizeof(words), "APM %u", (unsigned)SCR_Apm(SDL_GetTicks()));
    SCR_DrawPlateText(MAKE(rect_t, scene.x + scene.w - 0.072f, scene.y + 0.032f * SCR_HudScale(), 0.064f, 0.018f), words, COLOR32_WHITE);
}

/* ---- Command buttons ---- */

/* Whole seconds left of a button's cooldown, rounded up; 0 when none runs. */
static uint32_t SCR_CooldownSeconds(uiFrame_t const *frame, uint32_t now) {
    uiCommandButton_t const *state = frame->buffer.data;
    if (!(frame->flagsvalue & UIFLAG_RADIAL_SHADE) || frame->buffer.size != sizeof(uiCommandButton_t) || !state) return 0;
    if (state->radialEndTime <= state->radialStartTime || (int32_t)(state->radialEndTime - now) <= 0) return 0;
    return (state->radialEndTime - now + 999) / 1000;
}

/* The number in the middle, the letter in the upper right corner. Both keep clear of the gamepad's badge (lower left),
 * of stock counts (lower right) and of the D-pad's focus frame, which covers the button's rim. */
static void SCR_CommandButtonOptions(uiFrame_t const *frame, rect_t const *screen) {
    char words[12];
    uint32_t const seconds = Cvar_Integer("cl_cooldown_numbers", 0) ? SCR_CooldownSeconds(frame, cl.time) : 0;
    if (seconds) {
        snprintf(words, sizeof(words), "%u", (unsigned)seconds);
        SCR_DrawPlateText(MAKE(rect_t, screen->x + screen->w * 0.25f, screen->y + screen->h * 0.35f,
                               screen->w * 0.5f, screen->h * 0.24f), words, COLOR32_WHITE);
    }
    if (!Cvar_Integer("cl_hotkey_letters", 0) || layout_current_window || frame->hotkey <= ' ' || frame->hotkey > '~') return;
    words[0] = (char)toupper(frame->hotkey), words[1] = '\0';
    SCR_DrawPlateText(MAKE(rect_t, screen->x + screen->w * 0.63f, screen->y + screen->h * 0.07f, screen->w * 0.29f,
                           screen->h * 0.28f), words, MAKE(color32_t, 255, 204, 0, 255));
}

/* ---- Life bars ---- */

/* The colour an entity is drawn in: its own, or the one its effect flags carry (cl_view.c). */
static color32_t SCR_EntityTeamColor(entityState_t const *ent) {
    uint32_t const encoded = (ent->effect_flags & EFX_TEAM_COLOR_MASK) >> EFX_TEAM_COLOR_SHIFT;
    return re.TeamColor(encoded ? encoded - 1 : ent->player);
}

/* Team Color Life Bars: the health bar over a unit takes its player's colour instead of the health gradient. */
static bool SCR_LifeBarTeamColor(uiFrame_t const *frame, color32_t *out) {
    entityState_t const *ent;
    if (frame->stat != UI_STAT_CONTEXT_HEALTH || !SCR_LayoutEntityContextActive() ||
        !Cvar_Integer("cl_team_color_bars", 0) || !(ent = SCR_LayoutContextEntity())) return false;
    *out = SCR_EntityTeamColor(ent);
    return true;
}

/* A hero's level and bars in one gold frame, as 3.0.1 draws them with Show Hero Level on. Sizes and colours are measured
 * on a retail picture; one unit is a pixel of a screen 1080 high. */
#define HERO_UNIT (0.6f / 1080.0f)
#define HERO_LINE (2 * HERO_UNIT)   // every gold line and every black one
#define HERO_HEALTH (7 * HERO_UNIT) // of the health bar
#define HERO_MANA (4 * HERO_UNIT)
#define HERO_LEVEL (29 * HERO_UNIT) // width of the level's box
#define HERO_FONT 13                // FDF size of the level

void SCR_LayoutDrawStatusbar(uiFrame_t const *frame, rect_t const *screen);

static void SCR_HeroFill(float x0, float y0, float x1, float y1, color32_t color) {
    re.DrawFill(&MAKE(rect_t, x0, y0, x1 - x0, y1 - y0), color);
}

/* The font whose size comes nearest to HERO_FONT: the game registers those that its frames use. */
static font_t const *SCR_HeroFont(void) {
    font_t const *best = NULL;
    int miss = 0;
    FOR_LOOP(i, MAX_FONTSTYLES) {
        cstring_t const spec = cl.configstrings[CS_FONTS + i], size = spec ? strchr(spec, ',') : NULL;
        if (!size || !CL_Font(i)) continue;
        int const off = abs(atoi(size + 1) - HERO_FONT);
        if (!best || off < miss) best = CL_Font(i), miss = off;
    }
    return best;
}

static uiFrame_t const *SCR_ContextBar(uint32_t stat) {
    FOR_LOOP(i, SCR_NumFrames()) {
        uiFrame_t const *frame = SCR_Frame(i);
        if (frame && frame->flags.type == FT_SIMPLESTATUSBAR && frame->stat == stat) return frame;
    }
    return NULL;
}

/* Once the plain bars are drawn, and so placed: over them, with the same lower edge, or `under_label` the same upper one. */
static void SCR_DrawHeroLevel(entityState_t const *ent, bool under_label) {
    float health = 0, pooled = 0;
    char words[12];
    if (!(ent->hover_value & ENT_HOVER_HERO) || !Cvar_Integer("cl_hero_level", 0)) return;
    uiFrame_t const *const bar = SCR_ContextBar(UI_STAT_CONTEXT_HEALTH), *const pool = SCR_ContextBar(UI_STAT_CONTEXT_MANA);
    if (!bar || !SCR_LayoutContextValue(UI_STAT_CONTEXT_HEALTH, &health) || health <= 0) return;
    bool const has_mana = (ent->flags & (EF_HOVER_MANA | EF_OVERLAY_MANA)) != 0; /* the label's bars leave some out */
    float const mana = ent->stats[ENT_MANA] / 255.0f;
    rect_t const plain = *SCR_LayoutRect(bar);
    rect_t const low = pool && SCR_LayoutContextValue(UI_STAT_CONTEXT_MANA, &pooled) ? *SCR_LayoutRect(pool) : plain;
    float const tall = 4 * HERO_LINE + HERO_HEALTH + (has_mana ? 3 * HERO_LINE + HERO_MANA : 0);
    float const x0 = plain.x, x1 = plain.x + plain.w, box = x0 - 2 * HERO_LINE;
    float const bottom = under_label ? plain.y - HERO_LINE + tall : low.y + low.h + HERO_LINE;
    float const mana_y = bottom - 2 * HERO_LINE - HERO_MANA;
    float const health_y = (has_mana ? mana_y - HERO_LINE : bottom) - 2 * HERO_LINE - HERO_HEALTH;
    float const top = health_y - 2 * HERO_LINE, left = box - HERO_LEVEL - HERO_LINE, right = x1 + 2 * HERO_LINE;
    color32_t const gold = { 184, 137, 52, 255 };

    SCR_HeroFill(left, top, right, bottom, gold);
    SCR_HeroFill(left, top, right, top + HERO_LINE, MAKE(color32_t, 230, 205, 110, 255)); /* light from above */
    SCR_HeroFill(left, bottom - HERO_LINE, right, bottom, MAKE(color32_t, 134, 88, 37, 255));
    rect_t const plate = { left + HERO_LINE, top + HERO_LINE, HERO_LEVEL, bottom - top - 2 * HERO_LINE };
    re.DrawFill(&plate, MAKE(color32_t, 43, 41, 40, 255));
    SCR_HeroFill(x0 - HERO_LINE, health_y - HERO_LINE, x1 + HERO_LINE, health_y + HERO_HEALTH + HERO_LINE, COLOR32_BLACK);
    SCR_LayoutDrawStatusbar(bar, &MAKE(rect_t, x0, health_y, plain.w, HERO_HEALTH));
    if (has_mana) {
        float const full = x0 + plain.w * mana, edge = HERO_MANA / 4;
        SCR_HeroFill(x0 - HERO_LINE, mana_y - HERO_LINE, x1 + HERO_LINE, mana_y + HERO_MANA + HERO_LINE, COLOR32_BLACK);
        SCR_HeroFill(x0, mana_y, full, mana_y + HERO_MANA, MAKE(color32_t, 11, 102, 144, 255));
        SCR_HeroFill(x0, mana_y + edge, full, mana_y + HERO_MANA - edge, MAKE(color32_t, 24, 130, 183, 255));
    }
    font_t const *const font = SCR_HeroFont();
    if (!font) return;
    snprintf(words, sizeof(words), "%u", (unsigned)(ent->hover_value & ENT_HOVER_NUMBER_MASK));
    re.DrawText(&MAKE(drawText_t, .font = font, .text = words, .textWidth = plate.w, .color = COLOR32_WHITE,
                      .rect = { plate.x, plate.y - HERO_LINE, plate.w, plate.h }, /* digits stand low in their line */
                      .halign = FONT_JUSTIFYCENTER, .valign = FONT_JUSTIFYMIDDLE));
}

#ifdef BZ_TESTS
#include "test.h"
TEST(client_hud_options, actions_count_over_the_last_minute) {
    memset(apm_buckets, 0, sizeof(apm_buckets));
    CL_ApmAction(1000), CL_ApmAction(1500), CL_ApmAction(30000);
    T_EQ(SCR_Apm(30000), 3u);
    T_EQ(SCR_Apm(60500), 3u);
    T_EQ(SCR_Apm(61000), 1u); /* the first second has left the window */
    T_EQ(SCR_Apm(200000), 0u);
    memset(apm_buckets, 0, sizeof(apm_buckets));
}

TEST(client_hud_options, a_cooldown_counts_whole_seconds_up) {
    uiCommandButton_t state = { .radialStartTime = 1000, .radialEndTime = 11000 };
    uiFrame_t frame = { .flagsvalue = UIFLAG_RADIAL_SHADE };
    frame.buffer.data = &state, frame.buffer.size = sizeof(state);
    T_EQ(SCR_CooldownSeconds(&frame, 1000), 10u);
    T_EQ(SCR_CooldownSeconds(&frame, 10001), 1u);
    T_EQ(SCR_CooldownSeconds(&frame, 11000), 0u);
    frame.flagsvalue = 0;
    T_EQ(SCR_CooldownSeconds(&frame, 2000), 0u);
}
#endif
