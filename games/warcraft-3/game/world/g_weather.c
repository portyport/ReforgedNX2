#include "g_local.h"
#include "g_minimap_markers.h"
#include "games/warcraft-3/common/weather.h"
#include "player/ally_plans.h"
#include "world/effect_sight.h"
#include "world/unit_tint.h"
#include "common/replay.h"

static bool G_WeatherValid(gweather_t const *effect) {
    return effect && effect >= level.weather_effects &&
           effect < level.weather_effects + MAX_WEATHER_EFFECTS && effect->inuse;
}

gweather_t *G_WeatherAdd(box2_t const *bounds, uint32_t effect_id, bool enabled) {
    gweather_t *effect = NULL;

    if (!bounds || !effect_id) return NULL;
    FOR_LOOP(i, MAX_WEATHER_EFFECTS) {
        if (!level.weather_effects[i].inuse) {
            effect = level.weather_effects + i;
            break;
        }
    }
    if (!effect) return NULL;
    memset(effect, 0, sizeof(*effect));
    effect->inuse = true;
    effect->enabled = enabled;
    effect->effect_id = effect_id;
    effect->bounds = *bounds;
    if (++level.next_weather_id == 0) level.next_weather_id = 1;
    effect->handle_id = level.next_weather_id;
    return effect;
}

void G_WeatherEnable(gweather_t *effect, bool enabled) {
    if (!G_WeatherValid(effect)) return;
    enabled = !!enabled;
    if (effect->enabled == enabled) return;
    effect->enabled = enabled;
}

void G_WeatherRemove(gweather_t *effect) {
    if (!G_WeatherValid(effect)) return;
    memset(effect, 0, sizeof(*effect));
}

/* Most snapshots have no recent Smart target. Check the player's eight slots once before the edict walk. */
static bool G_HasTargetTints(edict_t const *ent) {
    uint32_t const player = ent && ent->client ? ent->client->ps.number : MAX_PLAYERS;
    if (player >= MAX_PLAYERS) return false;
    FOR_LOOP(i, WC3_TARGET_TINTS) {
        targetTint_t const *t = &level.target_tints[player][i];
        if (t->entity && G_Time() - t->start < ENTITY_INDICATOR_LIFETIME) return true;
    }
    return false;
}

/* Keep the whole set in edict order. If unit tints overflow, the camp-only pass skips unit colour and
 * detection queries. DotA 6.83c otherwise lost every camp's difficulty colour (#1096). Both sets are
 * all-or-nothing, so return capacity + 1 on overflow instead of evaluating thousands of discarded colours. */
static uint32_t G_StageTints(edict_t *ent, uint8_t *data, uint32_t capacity, bool camps_only) {
    uint32_t count = 0;
    bool const targets = !camps_only && G_HasTargetTints(ent);
    FOR_LOOP(i, globals.num_edicts) {
        edict_t const *unit = &g_edicts[i];
        color32_t color;
        if (G_MinimapMarkerTint(unit, &color)) {
            if (ent && ent->client && !G_SnapshotCanSeeEntity(ent->client->ps.number, unit)) continue;
        } else {
            if (camps_only) continue;
            if (!(targets && G_TargetTintColor(ent, unit, &color)) && !G_UnitTint(ent, unit, &color)) continue;
        }
        if (count == capacity) return count + 1;
        uint16_t number = (uint16_t)unit->s.number;
        memcpy(data, &number, sizeof(number));
        data += sizeof(number);
        memcpy(data, &color, sizeof(color));
        data += sizeof(color);
        count++;
    }
    return count;
}

/* Serialize authoritative weather and vertex-colour state, plus this recipient's Smart destructable tints and its allies'
 * plans, so dropped frames converge without widening entityState_t. */
uint32_t G_WriteClientDatagram(edict_t *ent, uint8_t *data, uint32_t size) {
    uint32_t weather_count = 0, lightning_count = 0, tint_count = 0, terrain_mask_size = 0;
    uint32_t const tint_wire_size = sizeof(uint16_t) + sizeof(color32_t);
    uint32_t const lightning_header_size = sizeof(uint16_t);
    uint32_t base, lightning_need, mask_min, tint_need, tint_offset, tint_capacity;
    uint8_t *out = data;
    uint16_t wire_count;
    bool emit_lightning, emit_tints, emit_terrain_mask;
    uint32_t now = G_Time();
    uint32_t const viewer = ent && ent->client ? ent->client->ps.number : BZ_REPLAY_OBSERVER;
    bool beam_sent[MAX_LIGHTNING_EFFECTS] = { 0 };

    if (!data || size < sizeof(wire_count)) return 0;
    FOR_LOOP(i, MAX_WEATHER_EFFECTS) if (level.weather_effects[i].inuse) weather_count++;
    FOR_LOOP(i, MAX_LIGHTNING_EFFECTS) {
        gLightning_t *effect = level.lightning_effects + i;
        if (!effect->inuse) continue;
        G_LightningUpdateAttached(effect);
        if (effect->state.end_time && now >= effect->state.end_time) {
            G_LightningRemove(effect);
            continue;
        }
        if ((beam_sent[i] = G_LightningInDatagram(viewer, effect))) lightning_count++;
    }
    base = sizeof(wire_count) + weather_count * sizeof(wc3WeatherEffect_t);
    lightning_need = lightning_header_size + lightning_count * sizeof(lightningEffect_t);
    mask_min = 0;
    /* The mask's header and one packed row, a byte that tells how and a bit for each cell (G_BlightPackRows). Without
     * that byte a row of blight in patches found no room when the rest took all but this. */
    if (G_BlightDatagramPending(ent) && level.blight.width)
        mask_min = sizeof(terrainMaskChunk_t) + 1 + (level.blight.width + 7) / 8;
    /* Wire order is weather, lightning, tints, peers, terrain mask. The lightning
     * and terrain decisions do not depend on the tint count. */
    emit_lightning = lightning_count && base + lightning_need <= size;
    emit_terrain_mask = mask_min && base + (emit_lightning ? lightning_need : 0) + mask_min <= size;

    /* Stage tint entries at their final wire offset in the caller's buffer.
     * Reserving the terrain minimum preserves the old all-or-nothing fit rule
     * without allocating a 16K-entity scratch array or running FoW twice.
     * Camps and ordinary tints each travel as a complete set. */
    tint_offset = base + (emit_lightning ? lightning_need : 0);
    tint_capacity = 0;
    if (tint_offset <= size &&
        sizeof(uint16_t) + (emit_terrain_mask ? mask_min : 0) <= size - tint_offset) {
        tint_capacity = (size - tint_offset - sizeof(uint16_t) -
                         (emit_terrain_mask ? mask_min : 0)) / tint_wire_size;
    }
    uint8_t *entries = tint_capacity ? data + tint_offset + sizeof(uint16_t) : NULL;
    tint_count = G_StageTints(ent, entries, tint_capacity, false);
    tint_need = sizeof(uint16_t) + tint_count * tint_wire_size;
    emit_tints = tint_offset <= size &&
        tint_need + (emit_terrain_mask ? mask_min : 0) <= size - tint_offset;
    if (!emit_tints && tint_count) {
        tint_count = tint_capacity ? G_StageTints(ent, entries, tint_capacity, true) : 0;
        emit_tints = tint_count && tint_count <= tint_capacity;
        fprintf(stderr, "G_WriteClientDatagram: tint snapshot needs at least %u bytes, buffer has %u; %s\n",
            (unsigned)(tint_offset + tint_need), (unsigned)size, emit_tints ? "sending only camp tints" : "omitting tints");
        /* The plans follow what is sent. Counted for every tint still, they began past the end and were left out. */
        tint_need = sizeof(uint16_t) + tint_count * tint_wire_size;
    }
    /* What allies show is staged behind the tints in the same way, and the terrain mask takes the room it leaves. */
    uint32_t const plans_offset = tint_offset + (emit_tints ? tint_need : 0), taken = plans_offset + (emit_terrain_mask ? mask_min : 0);
    uint32_t const plans_need = taken < size ? G_WriteAllyPlans(ent, data + plans_offset, size - taken) : 0;
    wire_count = (uint16_t)weather_count |
        (emit_lightning ? BZ_GAME_DATAGRAM_LIGHTNING : 0) |
        (plans_need ? BZ_GAME_DATAGRAM_PEERS : 0) |
        (emit_tints ? BZ_GAME_DATAGRAM_ENTITY_TINTS : 0) |
        (emit_terrain_mask ? BZ_GAME_DATAGRAM_TERRAIN_MASK : 0);
    memcpy(out, &wire_count, sizeof(wire_count));
    out += sizeof(wire_count);
    FOR_LOOP(i, MAX_WEATHER_EFFECTS) {
        gweather_t const *effect = level.weather_effects + i;
        wc3WeatherEffect_t state;
        if (!effect->inuse) continue;
        state = (wc3WeatherEffect_t){ .handle = effect->handle_id, .effect_id = effect->effect_id,
            .bounds = effect->bounds, .enabled = effect->enabled };
        if ((uint32_t)(out - data) + sizeof(state) > size) return 0;
        memcpy(out, &state, sizeof(state));
        out += sizeof(state);
    }
    if (emit_lightning) {
        uint16_t wire_lightning_count = (uint16_t)lightning_count;
        memcpy(out, &wire_lightning_count, sizeof(wire_lightning_count));
        out += sizeof(wire_lightning_count);
        FOR_LOOP(i, MAX_LIGHTNING_EFFECTS) {
            lightningEffect_t state;
            if (!beam_sent[i]) continue;
            state = G_LightningPresented(level.lightning_effects + i);
            memcpy(out, &state, sizeof(state));
            out += sizeof(state);
        }
    }
    if (emit_tints) {
        uint16_t wire_tint_count = (uint16_t)tint_count;
        memcpy(out, &wire_tint_count, sizeof(wire_tint_count));
        out += sizeof(wire_tint_count) + tint_count * tint_wire_size;
    }
    out += plans_need;
    if (emit_terrain_mask) {
        terrain_mask_size = G_BlightWriteDatagram(ent, out, size - (uint32_t)(out - data));
        if (!terrain_mask_size) {
            emit_terrain_mask = false;
            wire_count &= ~BZ_GAME_DATAGRAM_TERRAIN_MASK;
            memcpy(data, &wire_count, sizeof(wire_count));
        } else {
            out += terrain_mask_size;
        }
    }
    return (uint32_t)(out - data);
}
