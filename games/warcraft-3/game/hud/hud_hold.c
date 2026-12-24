/* The panel of a selected holder with units aboard: a Burrow, transport, Meat Wagon or Entangled Gold Mine. Its seats,
 * their icons and life bars, and the line under the name stand as measured in 1.29.2 (#3298,
 * docs/games/warcraft-3/hold-panel.md). Only the ship had that panel; every other holder drew one row of icons a third
 * smaller, without life, that ran behind the inventory from the seventh seat on. */
#include "hud_hold.h"
#include "hud_unit_art.h"
#include "../skills/s_cargo_query.h"

/* What the panel last told each view of a hold. Passengers are in no snapshot, so this is what notices that one healed or
 * was hurt. A mine's gold is in the panel's own key (single_panel_key). By selection bit; runtime only. */
typedef struct {
    bool shown;
    uint8_t life[MAX_CARGO];
} holdSent_t;
static holdSent_t hold_sent[sizeof(uint32_t) * CHAR_BIT];

/* Up to three seats stand in one row, and five. Any other number has two rows of half as many: an odd seventh or ninth
 * seat has no socket, and who sits there is not shown (measured with holds of 1 to 10 seats). */
static uint32_t hold_columns(uint32_t seats) { return seats < 4 || seats == 5 ? seats : seats / 2; }
static uint32_t hold_rows(uint32_t seats) { return seats < 4 || seats == 5 ? 1 : 2; }

/* Who is aboard is for those who may give the holder orders, its owner or a player with shared control. An ally and an
 * enemy see the ordinary panel. */
bool HUD_HoldShown(edict_t *holder, gameClient_t *viewer) {
    cargo_t const *hold = G_GetCargo(holder);
    return hold && hold->count > 0 && S_CargoCapacity(holder) > 0 && G_UnitCanControl(viewer, holder);
}

/* The gold on the line under an Entangled Gold Mine's name, which stands there over a single row only. */
static uint32_t hold_gold(edict_t *holder) {
    return hold_rows(S_CargoCapacity(holder)) == 1 ? holder->resources : 0;
}

bool HUD_HoldChanged(gameClient_t *viewer, edict_t *holder) {
    holdSent_t *sent = hold_sent + __builtin_ctz(G_ClientViewBit(viewer)), now;
    memset(&now, 0, sizeof(now)); /* memcmp reads the padding too */
    if (HUD_HoldShown(holder, viewer)) {
        cargo_t const *hold = G_GetCargo(holder);
        now.shown = true;
        FOR_LOOP(i, hold->count) now.life[i] = compress_stat(&hold->units[i]->health);
    }
    bool const changed = memcmp(sent, &now, sizeof(now)) != 0;
    *sent = now;
    return changed;
}

/* Lay a frame of this size over a seat, its middle `down` from the seat's. 1.29.2's seats lie 49 pixels apart at
 * 1024x768 and 58 between the rows, all round (516.5,704). */
typedef struct { uint32_t seats, seat; } holdPlace_t;
static void hold_set_rect(uiFrame_t *frame, holdPlace_t at, float down, float w, float h) {
    uint32_t const columns = hold_columns(at.seats), rows = hold_rows(at.seats);
    float const x = 0.4035f + ((float)(at.seat % columns) - (float)(columns - 1) * 0.5f) * 0.0383f;
    float const y = 0.5500f + ((float)(at.seat / columns) - (float)(rows - 1) * 0.5f) * 0.0453f;
    UI_SetFrameRect(frame, x - w * 0.5f, y + down - h * 0.5f, w, h);
}

static bool hold_write_sockets(uint32_t seats) {
    cstring_t const art = Theme_String("CargoBackdrop", NULL);
    uint32_t const image = art && *art ? GI_ImageIndex(&gi, art) : 0;
    if (!image) {
        fprintf(stderr, "UI_WC3: missing CargoBackdrop texture \"%s\" for the hold panel\n", art ? art : "");
        return false;
    }
    FOR_LOOP(seat, hold_columns(seats) * hold_rows(seats)) {
        uiFrame_t socket = { .flags = { .type = FT_TEXTURE }, .tex = { .index = image }, .color = COLOR32_WHITE };
        /* 42x52 pixels of it show, as the texture has a clear rim. */
        hold_set_rect(&socket, (holdPlace_t){ seats, seat }, 0.0f, 0.0355f, 0.0433f);
        UI_WriteProxyFrame(&socket, NULL, 0);
    }
    return true;
}

/* The lower strip of the socket is the passenger's life. A corpse has none. */
static void hold_write_life(edict_t *unit, holdPlace_t at) {
    uiFrame_t bar = { .flags = { .type = FT_SIMPLESTATUSBAR }, .color = COLOR32_WHITE };
    hold_set_rect(&bar, at, 0.0137f, 0.0273f, 0.0025f);
    bar.flagsvalue |= UIFLAG_HEALTH_GRADIENT;
    bar.tex.index = GI_ImageIndex(&gi, "SimpleHpBarConsoleSmall");
    bar.value = BYTE2FLOAT(compress_stat(&unit->health));
    UI_WriteProxyFrame(&bar, NULL, 0);
}

/* The passenger `index` of the hold, from `seat` on. It sits in the first of its seats, whose icon lets it out. The
 * others show the dark icon alone, with the same tooltip, and take no click. */
static void hold_write_passenger(edict_t *holder, uint32_t index, uint32_t seat) {
    edict_t *unit = S_CargoUnitAt(holder, index);
    uint32_t const seats = S_CargoCapacity(holder), sockets = hold_columns(seats) * hold_rows(seats);
    cstring_t const art = unit ? G_UnitArtPath(unit, unit->class_id) : NULL;
    UnitProfile_t const *profile = unit ? unit->data.UnitProfile : NULL;
    char command[32], tip[2048] = "";

    if (!unit) return;
    if (!art || !*art) {
        fprintf(stderr, "UI_WC3: missing cargo art for unit %s\n", GetClassName(unit->class_id));
        return;
    }
    snprintf(command, sizeof(command), "cargounload %u", (unsigned)index);
    UI_FormatTooltip(NULL, G_UnitDisplayName(unit), profile ? G_ScriptTooltipString(profile->uberTip, 0) : NULL, 0.0f,
                     tip, sizeof(tip));
    FOR_LOOP(i, S_CargoSeats(unit)) {
        uiFrame_t icon = { .flags = { .type = FT_COMMANDBUTTON }, .color = COLOR32_WHITE, .tooltip = tip };
        holdPlace_t const at = { seats, seat + i };
        if (seat + i >= sockets) return;
        hold_set_rect(&icon, at, -0.0031f, 0.0304f, 0.0304f); /* drawn 36 pixels wide, 0.925 of the button's frame */
        if (i) UI_SetDisabledIcon(&icon, art);
        else icon.tex.index = GI_ImageIndex(&gi, art), icon.onclick = command;
        if (!icon.tex.index) {
            fprintf(stderr, "UI_WC3: failed to load cargo art \"%s\" for unit %s\n", art, GetClassName(unit->class_id));
            return;
        }
        UI_WriteProxyFrame(&icon, NULL, 0);
        if (!i && !S_CorpseCargoIsStored(unit)) hold_write_life(unit, at);
    }
}

/* The stock layout has a panel of its own for a hold: the name, and a line under it where one row of seats leaves room.
 * The seats themselves are native, as no layout file places them. */
void HUD_WriteHold(edict_t *holder, cstring_t name) {
    uint32_t const seats = S_CargoCapacity(holder), gold = hold_gold(holder);
    frameDef_t *line = hud.simple.SimpleHoldDescriptionValue;
    uint32_t seat = 0;
    char label[128] = "";

    if (hold_rows(seats) == 1) HUD_UnitClassLine(holder, label, sizeof(label));
    UI_SetText(hud.simple.SimpleHoldNameValue, "%s", name ? name : "");
    if (gold) UI_SetText(line, "%s%u", UI_GetString("COLON_GOLD"), (unsigned)gold);
    else UI_SetText(line, "%s", label);
    UI_SetHidden(line, !gold && !*label);
    UI_WriteFrame(&hud.bottom);
    UI_WriteFrameWithChildren(hud.simple.SimpleInfoPanelCargoDetail, &hud.bottom);
    if (!hold_write_sockets(seats)) return;
    FOR_LOOP(i, G_GetCargo(holder)->count) {
        hold_write_passenger(holder, i, seat);
        seat += S_CargoSeats(S_CargoUnitAt(holder, i));
    }
}
