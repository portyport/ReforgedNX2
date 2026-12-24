/*
 * hud_shortcuts.c -- Persistent Warcraft III Hero and idle-worker controls.
 */
#include "hud_local.h"
#include "hud_window_state.h"
#include "hud_unit_art.h"
#include "../g_tournament.h"
#include "../player/shortcuts.h"

/* One shortcut button, a Hero's or the idle-worker one (UI_WriteUnitShortcutLayer): `unit` is a damaged Hero to
 * pulse, `art` the icon it shows, `dead` a button that takes no click. */
typedef struct {
    uint32_t parent;
    float x, y, size;
    edict_t const *unit;
    cstring_t art;
    cstring_t command;
    cstring_t tooltip;
    bool damage_alert;
    bool dead;
    bool hero_shortcut;
    bool gamepad_hud_shortcut;
    bool queueable;
} shortcutButton_t;

static uint32_t UI_WriteShortcutRoot(void) {
    uiFrame_t frame;
    uint32_t number = ui_next_frame_number;

    memset(&frame, 0, sizeof(frame));
    frame.flags.type = FT_SIMPLEFRAME;
    frame.flagsvalue |= UIFLAG_EXTEND_WIDESCREEN_X;
    UI_SetFrameRect(&frame, 0.0f, 0.0f, UI_BASE_WIDTH, UI_BASE_HEIGHT);
    UI_WriteProxyFrame(&frame, NULL, 0);
    return number;
}

static void UI_SetShortcutRect(uiFrame_t *frame, uint32_t parent,
                               float x, float y, float w, float h) {
    frame->parent = parent;
    UI_SetFrameRect(frame, x, y, w, h);
    frame->points.x[FPP_MIN].relativeTo = UI_PARENT;
    frame->points.y[FPP_MIN].relativeTo = UI_PARENT;
}

/* Retail frames a button's count in the skin's CommandButtonNumberOverlay, a 32-texel box flush
 * in the button's bottom-right corner (its gold edge 3 texels in), with the digit centred inside. The count used to
 * be bare text right-aligned on the icon. The box is an overlay texture and the digit an overlay caption, so the
 * client paints icon, box, digit: as a plain texture the box went in the background pass under the icon and only the
 * digit showed (#652, docs/games/warcraft-3/unit-shortcuts.md#count-box). */
static void UI_WriteShortcutNumber(shortcutButton_t const *button, uint32_t number) {
    float const size = button->hero_shortcut ? 0.0160f : 0.0135f;
    float const x = button->x + button->size - size;
    float const y = button->y + button->size - size;
    uiFrame_t box = { .flags.type = FT_TEXTURE, .flags.alphaMode = BLEND_MODE_BLEND, .color = COLOR32_WHITE };
    uiFrame_t frame = { .flags.type = FT_TEXT, .color = COLOR32_WHITE };
    uiLabel_t label = { .textalignx = FONT_JUSTIFYCENTER, .textaligny = FONT_JUSTIFYMIDDLE };
    char text[16];

    if (!number) return;
    box.flagsvalue |= UIFLAG_TEXTURE_OVERLAY, frame.flagsvalue |= UIFLAG_TEXT_OVERLAY; /* flagsvalue shares flags' bits */
    /* A proxy frame registers a file path: resolve the skin key for this recipient first. */
    box.tex.index = GI_ImageIndex(&gi, UI_ThemeImagePath("CommandButtonNumberOverlay"));
    box.tex.coord[1] = box.tex.coord[3] = 0xff;
    UI_SetShortcutRect(&box, button->parent, x, y, size, size);
    UI_WriteProxyFrame(&box, NULL, 0);
    snprintf(text, sizeof(text), "%u", (unsigned)number);
    frame.text = text;
    label.font = GI_FontIndex(&gi, "Fonts\\FRIZQT__.TTF", button->hero_shortcut ? 8 : HUD_FONT_SIZE);
    UI_SetShortcutRect(&frame, button->parent, x, y, size, size);
    UI_WriteProxyFrame(&frame, &label, sizeof(label));
}

static uint32_t UI_WriteUnitShortcutButton(shortcutButton_t const *button) {
    edict_t const *unit = button->unit;
    uiFrame_t frame;

    if (!unit || !button->art || !*button->art) return 0;
    memset(&frame, 0, sizeof(frame));
    frame.flags.type = FT_COMMANDBUTTON;
    frame.color = COLOR32_WHITE;
    /* An open window greys the icon in 1.29.2 and leaves the Hero's number and bars (#2957). A dead Hero's place keeps
     * the grey icon alone, which takes no click (#3046); it was the coloured one at half brightness. */
    if (button->dead || UI_HudBlocked(ui_current_client)) UI_SetDisabledIcon(&frame, button->art);
    else frame.tex.index = GI_ImageIndex(&gi, button->art), frame.onclick = button->command;
    frame.tooltip = button->tooltip;
    if (button->hero_shortcut) frame.flagsvalue |= UIFLAG_GAMEPAD_STATUS_ICON;
    if (button->gamepad_hud_shortcut) frame.flagsvalue |= UIFLAG_GAMEPAD_HUD_SHORTCUT;
    if (button->queueable) frame.flagsvalue |= UIFLAG_ORDER_QUEUEABLE;
    if (button->damage_alert && unit->unit_state->shortcut_alert_until > G_Time()) {
        frame.flagsvalue |= UIFLAG_ALERT_RED_PULSE;
        frame.value = (float)unit->unit_state->shortcut_alert_until;
    }
    UI_SetShortcutRect(&frame, button->parent, button->x, button->y, button->size, button->size);
    UI_WriteProxyFrame(&frame, NULL, 0);
    return frame.number;
}

/* The point model plays behind the portrait, so particles outside its edges stay visible without
 * washing out the icon or the badge. Retail plays it on unselected Heroes with available points too. */
static void UI_WriteHeroPointGlow(gameClient_t *client, uint32_t portrait) {
    uiFrame_t frame = { .flags.type = FT_SPRITE, .color = COLOR32_WHITE, .text = "Cast" };
    cstring_t model = Theme_PlayerString(client, "HeroBarPointModel", "UI\\Buttons\\HeroLevel\\HeroLevel.mdl");
    frame.tex.index = GI_ModelIndex(&gi, model);
    if (!frame.tex.index) return;
    UI_SetFramePoint(&frame.points.x[FPP_MIN], FPP_MIN, UI_PARENT, 0.0f, false);
    UI_SetFramePoint(&frame.points.y[FPP_MIN], FPP_MAX, UI_PARENT, 0.0f, true);
    UI_WriteProxyFrameToParent(&frame, NULL, 0, portrait);
}

/* Measured on a 3.0.1 picture 1080 high, in FDF units: a button of 68 pixels, 9 from the left edge, and two bars as wide
 * as it, 2 and 11 pixels below. The client draws a command button's icon at 0.925 of its frame. */
#define HERO_ICON 0.0376f
#define HERO_ICON_X 0.0050f
#define HERO_ICON_Y 0.0262f // of the first Hero's
#define HERO_ICON_STRIDE 0.0500f
#define HERO_ICON_FRAME (HERO_ICON / 0.925f)
#define HERO_HEALTH_Y 0.0390f // from the icon's top
#define HERO_HEALTH_HEIGHT 0.0036f
#define HERO_MANA_Y 0.0436f
#define HERO_MANA_HEIGHT 0.0031f
#define HERO_MANA_COLOR MAKE(color32_t, 0, 123, 186, 255)

/* Bars bind to the client's HUD-only vital cache, independent of world snapshots. */
static void UI_WriteHeroShortcutBar(uint32_t parent, float x, float y, edict_t const *hero, uint32_t vital) {
    uiFrame_t frame = {0};

    /* Match the hover bars: a black backing gives the colored fill a clear
     * border and keeps the empty portion legible over the world. */
    frame.flags.type = FT_TEXTURE;
    frame.tex.index = GI_ImageIndex(&gi, "Textures\\Black32.blp");
    frame.color = COLOR32_BLACK;
    float const height = vital == ENT_HEALTH ? HERO_HEALTH_HEIGHT : HERO_MANA_HEIGHT;
    UI_SetShortcutRect(&frame, parent, x - 0.0008f, y - 0.0010f, HERO_ICON + 0.0016f, height + 0.0020f);
    UI_WriteProxyFrame(&frame, NULL, 0);

    memset(&frame, 0, sizeof(frame));
    frame.flags.type = FT_SIMPLESTATUSBAR;
    frame.flagsvalue |= UIFLAG_ENTITY_STATUSBAR;
    if (vital == ENT_HEALTH) frame.flagsvalue |= UIFLAG_HEALTH_GRADIENT;
    frame.stat = vital;
    frame.value = (float)hero->s.number;
    frame.tex.index = GI_ImageIndex(&gi, vital == ENT_HEALTH ? "SimpleHpBarConsoleSmall" : "SimpleManaBarConsole");
    frame.color = vital == ENT_HEALTH ? MAKE(color32_t, 0, 255, 0, 255) : HERO_MANA_COLOR;
    UI_SetShortcutRect(&frame, parent, x, y, HERO_ICON, height);
    UI_WriteProxyFrame(&frame, NULL, 0);
}

void UI_WriteUnitShortcutLayer(edict_t *clent) {
    gameClient_t *client;
    edict_t *first_idle = NULL;
    edict_t *heroes[WC3_HERO_BUTTONS];
    uint32_t living = 0;
    uint32_t idle_count = 0;
    uint32_t shortcut_root;
    char command[64];
    char tooltip[512]; /* a map's IDLE_PEON and IDLE_PEON_DESC with their colour codes */

    if (!clent || !(client = clent->client)) return;
    if (client->ps.stats[PLAYERSTATE_OBSERVER]) {
        G_ClearUnitShortcutVitals(client);
        UI_WriteTournament(clent);
        return;
    }

    UI_SetCurrentClient(client);
    UI_WriteStart(LAYER_UNIT_SHORTCUTS);
    shortcut_root = UI_WriteShortcutRoot();

    /* Entity passes only in a dirty rebuild: the Hero buttons' places, and the idle workers with the first one. */
    G_HeroShortcutRoster(client, heroes);
    FILTER_EDICTS(unit, G_UnitShowsIdleWorkerShortcut(client, unit)) {
        idle_count++;
        if (!first_idle) first_idle = unit;
    }

    /* Replace the whole cached roster on an invalidation, not on each tick.
     * The game sends small vital deltas from these entries independently of
     * world-visibility snapshots; shared control never grants extra vision. */
    G_ClearUnitShortcutVitals(client);
    FOR_LOOP(place, WC3_HERO_BUTTONS) if (heroes[place] && !M_IsDead(heroes[place])) living++;
    /* Keep the buttons and their existing interactions available if only the
     * optional HUD cache allocation fails. The bars stay unbound until the
     * next dirty rebuild can create a cache. */
    if (living) client->shortcuts.vitals = gi.MemAlloc(living * sizeof(*client->shortcuts.vitals));
    FOR_LOOP(place, WC3_HERO_BUTTONS) {
        edict_t *unit = heroes[place];
        if (!unit) continue;
        uint32_t const number = (uint32_t)(unit - globals.edicts);
        float const icon_y = HERO_ICON_Y + place * HERO_ICON_STRIDE, rim = (HERO_ICON_FRAME - HERO_ICON) * 0.5f;
        float const x = HERO_ICON_X - rim, y = icon_y - rim;
        uint32_t const points = unit->unit_state->hero.skillpoints;
        bool const owned = unit->s.player == client->ps.number, dead = M_IsDead(unit);
        /* The icon names the Hero as the info panel and world hover do, so a script-given proper name shows here too. */
        cstring_t name = G_HeroDisplayName(unit);
        shortcutButton_t const button = {
            .parent = shortcut_root, .x = x, .y = y, .size = HERO_ICON_FRAME, .unit = unit, .command = command,
            .tooltip = tooltip, .art = G_UnitArtPath(unit, unit->class_id), .dead = dead,
            .damage_alert = owned && !dead, .hero_shortcut = true, .gamepad_hud_shortcut = true,
        };

        snprintf(command, sizeof(command), "herobutton %u", (unsigned)number);
        snprintf(tooltip, sizeof(tooltip), "Select %s", name && *name ? name : "Hero");
        uint32_t const portrait = UI_WriteUnitShortcutButton(&button);
        if (dead) continue; /* 1.29.2 shows neither his number nor his bars (input-hero-buttons.j s7) */
        if (client->shortcuts.vitals)
            client->shortcuts.vitals[client->shortcuts.vital_count++] =
                (unitShortcutVital_t){ .entity = number, .spawn_time = unit->spawn_time };
        if (points && portrait) UI_WriteHeroPointGlow(client, portrait);
        UI_WriteShortcutNumber(&button, points);
        /* Two passive bars always exist; a zero-max-mana Hero hides its mana
         * bar at render time, so a later acquired mana pool needs no rebuild. */
        if (!G_PlayerHeroBars(client)) continue; /* Options, Hero Status Bar */
        UI_WriteHeroShortcutBar(shortcut_root, HERO_ICON_X, icon_y + HERO_HEALTH_Y, unit, ENT_HEALTH);
        UI_WriteHeroShortcutBar(shortcut_root, HERO_ICON_X, icon_y + HERO_MANA_Y, unit, ENT_MANA);
    }

    if (first_idle) {
        uint32_t number = (uint32_t)(first_idle - globals.edicts);
        /* 1.29.2 shows the viewer's race skin IdlePeon (war3skins.txt: Human BTNPeasant, Night Elf BTNWisp), or a
         * map's war3mapSkin.txt one, whatever the idle unit is: Footman Wars X's Wisp builder shows a Human player the
         * Peasant. The idle unit's own icon showed before. */
        shortcutButton_t const button = {
            .parent = shortcut_root, .x = WC3_HUD_IDLE_WORKER_X, .y = WC3_HUD_IDLE_WORKER_Y,
            .size = WC3_HUD_IDLE_WORKER_SIZE, .unit = first_idle, .art = UI_ThemeImagePath("IdlePeon"),
            .command = command, .tooltip = tooltip, .gamepad_hud_shortcut = true, .queueable = true,
        };
        snprintf(command, sizeof(command), "idleworker %u", (unsigned)number);
        /* GlobalStrings.fdf's "tip\nubertip", which a map's war3mapSkin.txt may rename; this was a fixed English
         * "Select Idle Worker". */
        snprintf(tooltip, sizeof(tooltip), "%s\n%s", UI_GetString("IDLE_PEON"), UI_GetString("IDLE_PEON_DESC"));
        UI_WriteUnitShortcutButton(&button);
        UI_WriteShortcutNumber(&button, idle_count);
    }

    UI_WriteEnd(clent);
    UI_SetCurrentClient(NULL);
}
