/*
 * g_minimap_markers.c — what every player knows of the map from the start.
 *
 * Retail 1.29.2 draws every gold mine, every neutral building and every creep camp on the minimap from the first
 * frame, before any of the map is explored, on a map with the dark mask (war3map.w3i flag 0x0010, every melee map). The units themselves stay behind the fog of war, so each of these is a
 * marker edict of its own: the skin's minimap model (war3skins.txt MinimapResource, MinimapNeutral, MinimapCreepCamp,
 * MinimapCreepCampTough), hidden from the world (RF_HIDDEN, EF_NOT_SELECTABLE) and published to the snapshot as a
 * minimap contact only. The markers are derived from the units every frame and never saved, except a camp's disc
 * remembered after its creeps went, which is the players' knowledge (G_MinimapCampMemory).
 *
 * A camp is a group of Neutral Hostile creeps; its colour and size come from the sum of its creeps' levels against
 * UI\MiscData.txt [Minimap]. docs/games/warcraft-3/minimap-markers.md, "Strategic markers", has the rules and what
 * of them is derived rather than recovered from retail.
 */
#include "g_minimap_markers.h"
#include "world/effect_sight.h"
#include "world/minimap_icons.h"

#define WC3_MINIMAP_CAMP_CREEPS_MAX 2048 // creeps; Neutral Hostile units grouped into camps per frame
#define WC3_PATHING_CELL_SIZE 32.0f // world units per pathing cell (a quarter of a 128-unit tile)

typedef enum { MM_CAMP_WEAK, MM_CAMP_MIDDLE, MM_CAMP_TOUGH, MM_CAMP_TIERS } mmCampTier_t;

typedef struct {
    edict_t *ent;             /* the marker edict */
    edict_t const *source;    /* the mine or neutral building, or the camp's lowest-numbered creep; NULL once gone */
    uint32_t source_spawn;    /* the source's spawn_time: a recycled slot is another source */
    wc3MinimapContact_t contact;
    color32_t tint;           /* a camp's difficulty colour; unused for mines and neutral buildings */
    /* A camp whose creeps went: bit p while player p has not seen its spot since (mm_remember). The save keeps
     * these markers alone (G_MinimapCampMemory, #1197); the others come back from the units. */
    uint32_t remember;
    uint32_t known;           /* level.edict_serial when a rebuild last kept it: a creep past it came later */
    bool kept;                /* matched by this frame's rebuild */
} mmMarker_t;

typedef struct {
    edict_t const *source;
    wc3MinimapContact_t contact;
    vec2_t origin;
    uint32_t model;
    float scale;
    color32_t tint;
    uint32_t oldest;          /* a camp's earliest creep's serial; 0 for mines and neutral buildings */
} mmWanted_t;

typedef struct {
    bool loaded, valid;
    int32_t middle, tough;    /* MinimapMiddleCampThreshold, MinimapToughCampThreshold: total creep level */
    float middle_scale;       /* MinimapMiddleCampScale */
    float link;               /* CreepCampPathingCellDistance in world units */
    color32_t color[MM_CAMP_TIERS];
    uint32_t small_model, tough_model, gold_model, neutral_model;
} mmData_t;

static mmMarker_t mm_markers[WC3_MINIMAP_MARKERS_MAX];
static uint32_t mm_marker_count;
static uint32_t mm_known_serial; /* level.edict_serial at the last rebuild: a creep past it has no marker yet */
static uint16_t mm_slot[MAX_GAME_ENTITIES]; /* mm_markers index + 1, by edict number; 0 = no marker */
static bool mm_camps_hidden[MAX_PLAYERS];   /* the creep-camp display is on unless a player turned it off */
static mmData_t mm_data;
static mmWanted_t mm_wanted[WC3_MINIMAP_MARKERS_MAX];

/* Forget the markers (their edicts went with the map or the load) and the data read for them. The players' camp
 * display stays as they set it. */
void G_MinimapMarkersReset(void) {
    memset(mm_markers, 0, sizeof(mm_markers));
    memset(mm_slot, 0, sizeof(mm_slot));
    memset(&mm_data, 0, sizeof(mm_data));
    mm_marker_count = mm_known_serial = 0;
}

static mmMarker_t const *mm_marker(edict_t const *ent) {
    uint32_t number;
    mmMarker_t const *marker;
    /* The camp-only tint pass walks every slot. Check the dense index before fetching a cold edict. */
    if (!ent || ent < g_edicts) return NULL;
    number = (uint32_t)(ent - g_edicts);
    if (number >= MAX_GAME_ENTITIES || !mm_slot[number] || mm_slot[number] > mm_marker_count) return NULL;
    marker = &mm_markers[mm_slot[number] - 1];
    return marker->ent == ent && ent->inuse ? marker : NULL;
}

wc3MinimapContact_t G_MinimapMarkerContact(edict_t const *ent) {
    mmMarker_t const *marker = mm_marker(ent);
    return marker ? marker->contact : WC3_MINIMAP_CONTACT_NONE;
}

bool G_MinimapMarkerTint(edict_t const *ent, color32_t *out) {
    mmMarker_t const *marker = mm_marker(ent);
    if (out && G_IsMinimapIcon(ent)) return *out = ent->vertex_color, true;
    if (!marker || marker->contact != WC3_MINIMAP_CONTACT_CREEP_CAMP || !out) return false;
    *out = marker->tint;
    return true;
}

/* The snapshot's visibility: a camp marker for every player who has the camp display on and does not see the camp's
 * first creep, a mine or neutral building marker for every player who does not know the building itself (whose own
 * contact is sent once it is explored). A building drawn dimmed on never-explored ground under the dark mask is not
 * known: its marker stays the contact. 1.29.2 dropped a camp's disc while its first creep was in sight and brought it
 * back under fog (#848); we sent it whatever the player saw, also with fog off. A camp whose creeps went is sent to
 * the players who have not seen its spot since (mm_remember). */
bool G_SnapshotCanSeeEntity(uint32_t player, edict_t const *ent) {
    mmMarker_t const *marker = mm_marker(ent);
    if (ent && (ent->s.flags & EF_SOUND_EVERYWHERE)) return true; /* the map's ambience (G_SetAmbientLoop) */
    if (ent && (ent->unit_flags & UNIT_FLAG_SPECIAL_EFFECT)) return G_EffectInSnapshot(player, ent);
    if (G_IsMinimapIcon(ent)) return G_MinimapIconSeen(player, ent);
    /* An entity rally's flag stands on its target, and its RF_NO_FOGOFWAR showed its owner a rallied enemy walking
     * through fog and invisibility (#2200, docs/architecture/fog-leaks.md): it is sent while the target is. */
    if (ent && (ent->unit_flags & UNIT_FLAG_RALLY_INDICATOR) && ent->goalentity && ent->movetype == MOVETYPE_LINK)
        return G_FowPlayerCanSeeEntity(player, ent) && G_SnapshotCanSeeEntity(player, ent->goalentity);
    if (!marker) return G_FowPlayerCanSeeEntity(player, ent) || G_FowPlayerSeesMasked(player, ent);
    if (player >= MAX_PLAYERS) return false;
    if (marker->contact == WC3_MINIMAP_CONTACT_CREEP_CAMP && mm_camps_hidden[player]) return false;
    if (!marker->source) return marker->remember & (1u << player);
    return !G_FowPlayerCanSeeEntity(player, marker->source);
}

/* The Creep Display button rides the console layer and shows this state, so a change drops the affected consoles'
 * cache (gold -1) and the next resource-bar pass re-sends the button with its new art. */
void G_SetCreepCampMarkersShown(int32_t player, bool shown) {
    FOR_LOOP(i, MAX_PLAYERS) if (player < 0 || (uint32_t)player == i) mm_camps_hidden[i] = !shown;
    FOR_LOOP(i, game.max_clients) if (player < 0 || game.clients[i].ps.number == (uint32_t)player)
        game.clients[i].resourcebar.gold = -1;
}

bool G_CreepCampMarkersShown(uint32_t player) {
    return player < MAX_PLAYERS && !mm_camps_hidden[player];
}

/* The ground's picture on a player's minimap; without it the units stand on black. The Terrain button follows as above. */
static bool mm_ground_hidden[MAX_PLAYERS];
void G_SetMinimapTerrainShown(int32_t player, bool shown) {
    FOR_LOOP(i, MAX_PLAYERS) if (player < 0 || (uint32_t)player == i) mm_ground_hidden[i] = !shown;
    FOR_LOOP(i, game.max_clients) if (player < 0 || game.clients[i].ps.number == (uint32_t)player)
        game.clients[i].resourcebar.gold = -1;
}

bool G_MinimapTerrainShown(uint32_t player) {
    return player >= MAX_PLAYERS || !mm_ground_hidden[player];
}

/* UI\MiscData.txt stores colours as A,R,G,B. */
static bool mm_color(cstring_t key, color32_t *out) {
    cstring_t const value = Stb_IniCacheFind(&game.config.misc, "Minimap", key);
    unsigned a, r, g, b;
    if (!value || sscanf(value, "%u,%u,%u,%u", &a, &r, &g, &b) != 4 || a > 255 || r > 255 || g > 255 || b > 255) {
        fprintf(stderr, "WC3 minimap: missing or invalid Minimap.%s; no creep camp markers\n", key);
        return false;
    }
    *out = MAKE(color32_t, r, g, b, a);
    return true;
}

static bool mm_number(cstring_t section, cstring_t key, float *out) {
    cstring_t const value = Stb_IniCacheFind(&game.config.misc, section, key);
    char *end = NULL;
    double parsed = value ? strtod(value, &end) : 0.0;
    if (!value || end == value || !isfinite(parsed) || parsed <= 0.0) {
        fprintf(stderr, "WC3 minimap: missing or invalid %s.%s; no creep camp markers\n", section, key);
        return false;
    }
    *out = (float)parsed;
    return true;
}

static uint32_t mm_model(cstring_t key) {
    cstring_t const path = Stb_IniCacheFind(&game.config.theme, "Default", key);
    uint32_t const index = path && *path ? (uint32_t)MAX(0, G_RegisterModel(path)) : 0;
    if (!index) fprintf(stderr, "WC3 minimap: missing skin model %s; no such markers\n", key);
    return index;
}

/* Read once per map: the data cannot change while it plays. Missing data is reported once and leaves that kind of
 * marker out, rather than drawing it from numbers the data does not have. */
static mmData_t const *mm_load(void) {
    float middle = 0.0f, tough = 0.0f, cells = 0.0f;
    if (mm_data.loaded) return &mm_data;
    mm_data.loaded = true;
    mm_data.gold_model = mm_model("MinimapResource");
    mm_data.neutral_model = mm_model("MinimapNeutral");
    mm_data.small_model = mm_model("MinimapCreepCamp");
    mm_data.tough_model = mm_model("MinimapCreepCampTough");
    mm_data.valid = mm_data.small_model && mm_data.tough_model &&
        mm_number("Minimap", "MinimapMiddleCampThreshold", &middle) &&
        mm_number("Minimap", "MinimapToughCampThreshold", &tough) &&
        mm_number("Minimap", "MinimapMiddleCampScale", &mm_data.middle_scale) &&
        mm_number("Misc", "CreepCampPathingCellDistance", &cells) &&
        mm_color("MinimapWeakCampColor", &mm_data.color[MM_CAMP_WEAK]) &&
        mm_color("MinimapMiddleCampColor", &mm_data.color[MM_CAMP_MIDDLE]) &&
        mm_color("MinimapToughCampColor", &mm_data.color[MM_CAMP_TOUGH]);
    mm_data.middle = (int32_t)middle;
    mm_data.tough = (int32_t)tough;
    mm_data.link = cells * WC3_PATHING_CELL_SIZE;
    return &mm_data;
}

static bool mm_alive_unit(edict_t const *ent) {
    return ent->inuse && (ent->svflags & SVF_MONSTER) && !(ent->svflags & SVF_DEADMONSTER) && ent->health.value > 0.0f;
}

/* A neutral gold mine or neutral building, classified by the same rule as its own contact. A mine under an Entangle
 * or Haunt overlay is hidden, but the map still has a mine there. */
static uint32_t mm_want_buildings(mmData_t const *data, uint32_t count) {
    FOR_LOOP(i, globals.num_edicts) {
        edict_t const *ent = g_edicts + i;
        entityState_t state;
        wc3MinimapContact_t contact;
        uint32_t model;
        if (count >= WC3_MINIMAP_MARKERS_MAX) break;
        if (!mm_alive_unit(ent) || ent->s.player < PLAYER_NEUTRAL_AGGRESSIVE || ent->s.player >= MAX_PLAYERS) continue;
        state = ent->s;
        state.renderfx &= ~RF_HIDDEN;
        contact = G_WC3_MinimapMarkerForEntity(ent, &state);
        model = contact == WC3_MINIMAP_CONTACT_GOLD_MINE ? data->gold_model
              : contact == WC3_MINIMAP_CONTACT_NEUTRAL_BUILDING ? data->neutral_model : 0;
        if (!model) continue;
        mm_wanted[count++] = (mmWanted_t){ ent, contact, ent->s.origin2, model, 1.0f, COLOR32_WHITE };
    }
    return count;
}

/* A creep stays a member of its camp while it chases: it belongs where it guards. */
static vec2_t mm_creep_home(edict_t const *creep) {
    if (creep->orders && creep->orders->creep_guard_enabled) return creep->orders->creep_guard_origin;
    return creep->s.origin2;
}

static int32_t mm_creep_level(edict_t const *creep) {
    if (G_UnitIsHero(creep) && creep->unit_state) return (int32_t)creep->unit_state->hero.level;
    return G_UnitLevel(creep);
}

static uint32_t mm_find(uint32_t *parent, uint32_t i) {
    while (parent[i] != i) i = parent[i] = parent[parent[i]];
    return i;
}

/* Until main() returns every creep is one the map starts with. */
static bool mm_map_init(void) { return G_RunningMapMain() || !level.scriptsStarted; }

static mmCampTier_t mm_tier(mmData_t const *data, int32_t level) {
    return level >= data->tough ? MM_CAMP_TOUGH : level >= data->middle ? MM_CAMP_MIDDLE : MM_CAMP_WEAK;
}

/* BZ_COMPAT_GUESS: Units\MiscData.txt names CreepCampPathingCellDistance (26 in 1.29.2) and no other camp rule.
 * Creeps whose homes lie within that many pathing cells of each other, straight-line and chained, are one camp. With
 * `stamp` (once, as main() ends) each creep keeps its camp's tier from the summed levels against the thresholds (a sum
 * of 10 is a middle camp); every other pass ranks a camp by the highest tier its living creeps kept, weak if none did:
 * 1.29.2 ranked camps made after main(), even by a 0 s timer, weak whatever their levels, a later creep added no
 * level, and a camp kept its rank when creeps died out of sight (#1096, measured 2026-12-14). Whether a death in
 * sight lowers it is not measured. */
static uint32_t mm_want_camps(mmData_t const *data, uint32_t count, bool stamp) {
    static edict_t *creeps[WC3_MINIMAP_CAMP_CREEPS_MAX];
    static uint32_t parent[WC3_MINIMAP_CAMP_CREEPS_MAX];
    static int32_t levels[WC3_MINIMAP_CAMP_CREEPS_MAX], members[WC3_MINIMAP_CAMP_CREEPS_MAX];
    static uint32_t oldest[WC3_MINIMAP_CAMP_CREEPS_MAX];
    static vec2_t sums[WC3_MINIMAP_CAMP_CREEPS_MAX];
    uint32_t n = 0;
    float const link_sq = data->link * data->link;
    /* A camp made and removed inside main() (DotA's) is remembered with its summed rank. */
    bool const by_level = stamp || mm_map_init();

    if (!data->valid) return count;
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *ent = g_edicts + i;
        /* A removed creep waits for its free hidden (G_DeferFreeEdict), but is gone for the camps, except until
         * main() returns: 1.29.2 ranked creeps made and removed in turn inside main() as one camp (camp-tier-spot.j). */
        if (!mm_alive_unit(ent) || ent->s.player != PLAYER_NEUTRAL_AGGRESSIVE ||
            (ent->runtime.flags & UNIT_BALANCE_BUILDING) || (G_IsDeferredFree(ent) && !by_level)) continue;
        if (n == WC3_MINIMAP_CAMP_CREEPS_MAX) {
            fprintf(stderr, "WC3 minimap: more than %u creeps; the rest join no camp\n", WC3_MINIMAP_CAMP_CREEPS_MAX);
            break;
        }
        creeps[n] = ent;
        parent[n] = n;
        n++;
    }
    FOR_LOOP(i, n) {
        vec2_t const a = mm_creep_home(creeps[i]);
        for (uint32_t k = i + 1; k < n; k++) {
            vec2_t const b = mm_creep_home(creeps[k]);
            float const dx = a.x - b.x, dy = a.y - b.y;
            if (dx * dx + dy * dy <= link_sq) parent[mm_find(parent, k)] = mm_find(parent, i);
        }
    }
    memset(levels, 0, sizeof(levels[0]) * n);
    memset(members, 0, sizeof(members[0]) * n);
    memset(sums, 0, sizeof(sums[0]) * n);
    memset(oldest, 0xff, sizeof(oldest[0]) * n);
    FOR_LOOP(i, n) {
        uint32_t const root = mm_find(parent, i);
        vec2_t const home = mm_creep_home(creeps[i]);
        levels[root] = by_level ? levels[root] + mm_creep_level(creeps[i]) : MAX(levels[root], creeps[i]->camp_tier);
        oldest[root] = MIN(oldest[root], creeps[i]->serial);
        members[root]++;
        sums[root].x += home.x;
        sums[root].y += home.y;
    }
    /* Each camp is named by its first creep in edict order, which the root is not always. */
    FOR_LOOP(i, n) {
        uint32_t const root = mm_find(parent, i);
        mmCampTier_t tier;
        if (stamp) {
            creeps[i]->camp_tier = (uint8_t)(1 + mm_tier(data, levels[root]));
            continue;
        }
        if (!members[root] || count >= WC3_MINIMAP_MARKERS_MAX) continue;
        tier = by_level ? mm_tier(data, levels[root]) : levels[root] ? (mmCampTier_t)(levels[root] - 1) : MM_CAMP_WEAK;
        mm_wanted[count++] = (mmWanted_t){
            .source = creeps[i],
            .contact = WC3_MINIMAP_CONTACT_CREEP_CAMP,
            .origin = { sums[root].x / (float)members[root], sums[root].y / (float)members[root] },
            .model = tier == MM_CAMP_TOUGH ? data->tough_model : data->small_model,
            .scale = tier == MM_CAMP_MIDDLE ? data->middle_scale : 1.0f,
            .tint = data->color[tier],
            .oldest = oldest[root],
        };
        members[root] = 0;
    }
    return count;
}

/* A marker edict stands at its spot with its look, hidden from the world and never selected. */
static void mm_place(edict_t *ent, vec2_t spot, uint32_t model, float scale, uint32_t player) {
    ent->s.origin = MAKE(vec3_t, spot.x, spot.y, 0.0f);
    ent->s.model = (uint16_t)model;
    ent->s.scale = scale;
    ent->s.player = player;
    ent->s.renderfx |= RF_HIDDEN;
    ent->s.flags |= EF_NOT_SELECTABLE;
}

static void mm_apply(mmMarker_t *marker, mmWanted_t const *wanted) {
    marker->source = wanted->source;
    marker->source_spawn = wanted->source->spawn_time;
    marker->contact = wanted->contact;
    marker->tint = wanted->tint;
    marker->known = level.edict_serial;
    marker->kept = true;
    mm_place(marker->ent, wanted->origin, wanted->model, wanted->scale, wanted->source->s.player);
}

static mmMarker_t *mm_match(mmWanted_t const *wanted) {
    FOR_LOOP(i, mm_marker_count) {
        mmMarker_t *marker = &mm_markers[i];
        if (marker->ent && !marker->kept && marker->source == wanted->source &&
            marker->source_spawn == wanted->source->spawn_time && marker->contact == wanted->contact)
            return marker;
    }
    return NULL;
}

/* 1.29.2 kept a camp's disc after its creeps went, removed or killed, for each player who had not seen them go, until
 * that player saw the spot, which then stayed empty under fog (#1096, tools/parity/probes/camp-memory.j). DotA 6.83c
 * marks its camps that way before their first creeps come. A camp still standing there with a creep the marker knew
 * (one that lost only its first creep) takes over the disc; creeps that came later do not: 1.29.2 drew their weak disc
 * over the remembered one (#1096, 2026-12-14, three Doom Guards made and removed in main(), three more at 1 s). A
 * marker that lost its source keeps its edict, model and tint for the players still remembering it. */
static bool mm_remember(mmMarker_t *marker, uint32_t wanted) {
    vec2_t const spot = marker->ent->s.origin2;
    uint32_t seen = 0;
    if (marker->contact != WC3_MINIMAP_CONTACT_CREEP_CAMP || !G_FowDarkMask()) return false;
    FOR_LOOP(i, wanted) {
        float const dx = mm_wanted[i].origin.x - spot.x, dy = mm_wanted[i].origin.y - spot.y;
        bool const same = mm_wanted[i].oldest <= marker->known || mm_map_init(); /* holds a creep the marker knew */
        if (mm_wanted[i].contact == WC3_MINIMAP_CONTACT_CREEP_CAMP && same && dx * dx + dy * dy <= mm_data.link * mm_data.link)
            return false;
    }
    /* Nothing is seen before the map's first fog update: 1.29.2 answers masked to fog queries inside main(), and the
     * visible planes hold only what fog modifiers wrote at creation, which it shows as fogged a frame later. DotA's
     * main() reveals the whole map that way after removing its camp creeps, and 1.29.2 kept their discs. */
    if (level.fow.updates) FOR_LOOP(p, MAX_PLAYERS) if (G_FowPointIsVisible(p, &spot)) seen |= 1u << p;
    marker->remember = (marker->source ? (1u << MAX_PLAYERS) - 1 : marker->remember) & ~seen;
    marker->source = NULL;
    return marker->remember;
}

/* The creeps standing when main() ends rank their camps for good (mm_want_camps). G_StartScripts calls this as main()
 * returns, before the first timer: a 0 s timer's creeps are already later ones. */
void G_StampInitialCreepCamps(void) {
    mm_want_camps(mm_load(), 0, true);
    /* Every creep standing now is a camp creep, which never walks at a structure (creep_structure_walk, #1181): rank
     * the ones mm_want_camps left out (no minimap camp data, past its creep cap) weak, as their camp would be. */
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *ent = g_edicts + i;
        if (mm_alive_unit(ent) && ent->s.player == PLAYER_NEUTRAL_AGGRESSIVE &&
            !(ent->runtime.flags & UNIT_BALANCE_BUILDING) && !ent->camp_tier)
            ent->camp_tier = 1;
    }
}

/* A creep made since the last rebuild has no marker yet, and 1.29.2 still drew the disc of one made and removed at once
 * (DotA 6.83c's main() does so at each camp): rebuild while it is here, so the next rebuild remembers its camp. */
void G_MinimapMarkersUnitRemoved(edict_t const *ent) {
    if (ent->inuse && (ent->svflags & SVF_MONSTER) && ent->serial > mm_known_serial &&
        ent->s.player == PLAYER_NEUTRAL_AGGRESSIVE && G_FowDarkMask())
        G_RunMinimapMarkers();
}

/* Rebuild the wanted markers from the units, keep the marker edicts that still match, remember gone camps, free the
 * rest. A marker keeps its edict while its source lives, so the client sees it stay rather than leave and come back. */
void G_RunMinimapMarkers(void) {
    mmData_t const *data = mm_load();
    uint32_t wanted = 0, kept = 0;

    mm_known_serial = level.edict_serial;
    FOR_LOOP(i, mm_marker_count) {
        mmMarker_t *marker = &mm_markers[i];
        marker->kept = false;
        if (marker->ent && !marker->ent->inuse) marker->ent = NULL; /* freed by someone else */
    }
    /* Only a map with the dark mask has them: on a black-masked map 1.29.2 drew no mine, neutral building or camp icon
     * over never-explored ground (issue #513 probe), and a map's markers go when it has none. */
    if (G_FowDarkMask()) wanted = mm_want_camps(data, mm_want_buildings(data, wanted), false);
    FOR_LOOP(i, wanted) {
        mmMarker_t *marker = mm_match(&mm_wanted[i]);
        if (!marker) {
            if (mm_marker_count >= WC3_MINIMAP_MARKERS_MAX) continue;
            marker = &mm_markers[mm_marker_count++];
            memset(marker, 0, sizeof(*marker));
            if (!(marker->ent = G_Spawn())) continue;
        }
        mm_apply(marker, &mm_wanted[i]);
    }
    memset(mm_slot, 0, sizeof(mm_slot));
    FOR_LOOP(i, mm_marker_count) {
        mmMarker_t marker = mm_markers[i];
        if (!marker.ent) continue;
        if (!marker.kept && !mm_remember(&marker, wanted)) {
            G_FreeEdict(marker.ent);
            continue;
        }
        mm_markers[kept] = marker;
        mm_slot[marker.ent - g_edicts] = (uint16_t)(kept + 1);
        kept++;
    }
    mm_marker_count = kept;
}

/* The camp discs players remember after the creeps went, for the save (#1197): the markers the units cannot rebuild.
 * WriteGame brings the markers up to its units first, so a camp cleared in the frame being saved is among them. */
uint32_t G_MinimapCampMemory(campMemory_t *out) {
    uint32_t count = 0;
    FOR_LOOP(i, mm_marker_count) {
        mmMarker_t const *marker = &mm_markers[i];
        if (!marker->ent || marker->source || !marker->remember) continue;
        out[count++] = (campMemory_t){ marker->ent->s.origin2, marker->ent->s.scale, marker->tint, marker->remember,
                                       marker->ent->s.model == mm_data.tough_model, marker->ent->s.player };
    }
    return count;
}

/* After a load's reset, the remembered discs come back as markers with no source: the next rebuild keeps each for the
 * players who have not seen its spot, as it would have without the save (mm_remember). */
void G_RestoreMinimapCampMemory(campMemory_t const *in, uint32_t count) {
    mmData_t const *data = mm_load();
    if (count && !data->valid) {
        fprintf(stderr, "WC3 minimap: %u remembered creep camps dropped: no camp marker data\n", count);
        return;
    }
    FOR_LOOP(i, count) {
        mmMarker_t *marker;
        edict_t *ent = mm_marker_count < WC3_MINIMAP_MARKERS_MAX ? G_Spawn() : NULL;
        if (!ent) {
            fprintf(stderr, "WC3 minimap: %u remembered creep camps dropped: no marker slot\n", count - i);
            return;
        }
        marker = &mm_markers[mm_marker_count++];
        *marker = (mmMarker_t){ .ent = ent, .contact = WC3_MINIMAP_CONTACT_CREEP_CAMP, .tint = in[i].tint,
                                .remember = in[i].remember };
        mm_place(ent, in[i].spot, in[i].tough ? data->tough_model : data->small_model, in[i].scale, in[i].player);
        mm_slot[ent - g_edicts] = (uint16_t)mm_marker_count;
    }
}
