/*
 * g_monster.c — Unit and monster shared behavior.
 *
 * This file owns the per-unit animation driver (M_MoveFrame) and unit initialization
 * (SP_SpawnUnit) which reads unit stats from the data tables and sets up
 * combat parameters, models, and collision radii.
 *
 * The think function registered on every unit entity is monster_think(),
 * which advances the current animation frame and calls the active umove_t *think callback each game tick.
 */
#include "g_local.h"
#include "hud/card_order.h"
#include "script/handle_ids.h"
#include "skills/s_move_ability.h"
#include "units/ability_off.h"
#include "units/acquisition.h"
#include "units/corpse_decay.h"
#include "units/death_timing.h"
#include "units/moving_building.h"
#include "units/script_clip.h"
#include "units/unit_form.h"
#include "world/unit_tint.h"
#include "units/unit_model.h"

#define ORDER_ID_GUARD_MADE 851974 // order id; nameless in 1.29.2's order table, issued after "stop" by a new creep (#982) or computer's unit (#1008)

cstring_t attack_type[] = {
    "none",
    "normal",
    "pierce",
    "siege",
    "spells",
    "chaos",
    "magic",
    "hero",
    NULL
};

/* WC3 defType enum order (matches the damage-table columns). */
cstring_t defense_type[] = {
    "small",
    "medium",
    "large",
    "fort",
    "normal",
    "hero",
    "divine",
    "none",
    NULL
};

cstring_t weapon_type[] = {
    "none",
    "normal",
    "instant",
    "artillery",
    "aline",
    "missile",
    "msplash",
    "mbounce",
    "mline",
    NULL
};

uint32_t FindEnumValue(cstring_t value, cstring_t values[]) {
    if (!value)
        return 0;
    for (cstring_t *s = values; *s; s++) {
        if (!strcmp(*s, value)) {
            return (uint32_t)(s - values);
        }
    }
    return 0;
}

/* Retail's lookups of a word it does not know, "" among them (tools/parity/probes/empty-weapon-fields.j, #2939): the
 * attack type reads as spells, the armor type as normal and the weapon type as none. Ours read the first as no weapon
 * and the second as small. A row without the cell (NULL; retail's sheets always have it) keeps the table's first. */
static attackType_t unit_attack_type(UnitWeapon_t const *w) {
    attackType_t const type = FindEnumValue(w->attackType, attack_type);
    return w->damageDice <= 0 ? ATK_NONE : type != ATK_NONE || !w->attackType ? type : ATK_SPELLS;
}

uint32_t G_UnitDefenseType(UnitBalance_t const *b) {
    uint32_t const type = FindEnumValue(b->defenseType, defense_type);
    return type || !b->defenseType || !strcmp(b->defenseType, *defense_type) ? type : FindEnumValue("normal", defense_type);
}

/* The turn speed a unit is made with. 1.29.2's setter keeps at least 0.001 radians an update, so a type with turnRate
 * 0 hardly turns (0x8009d0, empty-unit-fields.j, #2939). It turned half a radian a tick here. A row without the cell,
 * which no retail sheet has, turns at once (0). */
static float unit_turn_rate(UnitData_t const *d) { return d->turnRate < 0.0f ? 0.0f : MAX(d->turnRate, UNIT_TURN_MIN); }

static float get_unit_collision(pathTex_t const *pathtex) {
    int size = 0;
    for (int x = 0; x < pathtex->width; x++) {
        if (pathtex->map[(pathtex->width + 1) * x].b)
            size++;
    }
    /* size footprint cells wide -> radius = size * (32/2) = size*16.  The old
     * extra *1.3 inflated every building's collision circle 30% with no WC3
     * basis (buildings already block via their baked footprint). */
    return size * 16;
}

bool player_pay(player_t *ps, uint32_t project) {
    UnitBalance_t const *b;
    if (!ps) return false;
    /* A hero token pays for a hero in place of its gold and lumber; the token was never spent before. */
    if (G_HeroTokenPays(ps, project)) return ps->stats[PLAYERSTATE_RESOURCE_HERO_TOKENS]--, true;
    b = G_UnitBalance(project);
    if (b->goldCost > ps->stats[PLAYERSTATE_RESOURCE_GOLD]) return false;
    if (b->lumberCost > ps->stats[PLAYERSTATE_RESOURCE_LUMBER]) return false;
    ps->stats[PLAYERSTATE_RESOURCE_GOLD] -= b->goldCost;
    ps->stats[PLAYERSTATE_RESOURCE_LUMBER] -= b->lumberCost;
    return true;
}

bool M_IsDead(edict_t const *ent) {
    return ent->health.value <= 0 || (ent->svflags & SVF_DEADMONSTER) != 0;
}

/* Advance the unit's animation frame by its scaled simulation timestep.
 * If the new frame would exceed the animation's end interval, the current
 * umove_t endfunc is called and walk variants are rerolled when the move remains active. */
void M_MoveFrame(edict_t *self) {
    /* Construction keeps AI_HOLD_FRAME so the birth sequence never advances
     * independently of authoritative construction progress. Human progress is
     * Repair-driven; Orc/Undead/Night Elf progress is advanced by
     * G_RunConstructionFrame(). */
    if ((self->aiflags & AI_HOLD_FRAME) && !G_UnitHasFlag(self, UNIT_FLAG_SCRIPT_CLIP)) {
        if (G_GetConstruction(self)) G_UpdateConstructionAnimation(self);
        return;
    }
    /* JASS owns destructable sequences; do not restart them via the unit move clock. */
    if (G_IsDestructable(self) && G_UnitHasFlag(self, UNIT_FLAG_ANIMATION_OVERRIDE))
        return;
    umove_t const *move = self->currentmove;
    animation_t const *anim = self->animation;
    float frame_step = MAX(0.0f, FRAMETIME * self->animation_speed);
    if (!anim) {
        unit_setmove(self, self->currentmove);
        anim = self->animation;
        if (!anim) {
            return;
        }
    }
    /* The faster a unit walks, the faster its legs go; a walk clip a script plays keeps its own rate. */
    if (!G_UnitHasFlag(self, UNIT_FLAG_ANIMATION_OVERRIDE | UNIT_FLAG_SCRIPT_CLIP) && G_AnimationHasPrimary(anim, "walk"))
        frame_step *= G_UnitWalkClipRate(self);
    if (move->animation_duration) {
        float const duration = move->animation_duration(self);
        uint32_t const frames = anim->interval[1] > anim->interval[0]
                           ? anim->interval[1] - anim->interval[0] : 0;
        if (duration > 0.0f && frames > 0) {
            float const elapsed = MAX(0.0f, MIN(duration, duration - self->wait));
            float const progress = MIN(1.0f, elapsed / duration);
            uint32_t const offset = frames > 1
                               ? (uint32_t)floorf(progress * (float)(frames - 1)) : 0;
            self->s.frame = anim->interval[0] + MIN(offset, frames - 1);
            return;
        }
    }
    uint32_t next_frame = self->s.frame + (uint32_t)frame_step;
    if (G_AnimationHasPrimary(anim, "birth")) {
        uint32_t anim_len = anim->interval[1] - anim->interval[0];
        uint32_t build_time = G_UnitBalance(self->class_id)->buildTime * 1000;
        if (build_time > 0) {
            next_frame = self->s.frame + (uint32_t)(frame_step * anim_len / build_time);
        }
    }
    if (self->s.frame < anim->interval[0] ||
        self->s.frame >= anim->interval[1])
    {
        self->s.frame = anim->interval[0] ;
    } else if (next_frame >= anim->interval[1]) {
        if (G_StandingClipEnds(self)) return;
        SAFE_CALL(move->endfunc, self);
        if (!self->inuse) return;
        if ((self->svflags & SVF_DEADMONSTER) && self->currentmove == move && !G_UnitIsHeroCorpse(self)) {
            /* Dead units must never wrap their last/Death clip back to frame 0 (#2798). A laid Hero stands (#3074). */
            self->s.frame = anim->interval[1] > anim->interval[0] ? anim->interval[1] - 1 : anim->interval[0];
            self->aiflags |= AI_HOLD_FRAME;
            return;
        }
        if (!(self->aiflags & AI_HOLD_FRAME)) {
            if (self->currentmove == move && self->animation == anim &&
                !G_UnitHasFlag(self, UNIT_FLAG_ANIMATION_OVERRIDE) && G_AnimationHasPrimary(anim, "walk"))
                G_SetUnitAnimation(self, self->animation_request);
            /* End callbacks may install a different move/animation. Restart
             * whichever animation is active after the callback; resetting to
             * the completed clip's first frame leaves the replacement model
             * sampling an unrelated sequence for one simulation tick. */
            animation_t const *active_anim = self->animation ? self->animation : anim;
            self->s.frame = active_anim->interval[0];
        }
    } else {
        self->s.frame = next_frame;
    }
}

/* Per-unit think function registered on every monster/unit entity.
 * Called each game frame by G_RunEntity; drives the animation clock and
 * invokes the active umove_t think callback (e.g. ai_walk, ai_melee). */
void monster_think(edict_t *self) {
    bool const destructable = G_IsDestructable(self);
    bool const static_destructable = destructable && (self->svflags & SVF_STATIC_SCENERY);
    if (!static_destructable) {
        S_RunAbilityUpdates(self);
        /* A blocked return can leave no active Move. Still run the guard policy
         * so its retry timer can recover when movement becomes available. */
        G_CreepGuardTick(self);
        G_RunHeldOrder(self); /* a stunned or paused unit's script order, once it is free (#3218) */
    }
    if (!self->currentmove)
        return;
    if (!(self->svflags & SVF_DEADMONSTER) && (G_UnitHasFlag(self, UNIT_FLAG_PAUSED) || unit_hasstatusstate(self, WC3_STATUS_STATE_STUNNED))) {
        if ((G_UnitHasFlag(self, UNIT_FLAG_PAUSED) && G_UnitHasFlag(self, UNIT_FLAG_ANIMATION_OVERRIDE)) || G_StoppedUnitStands(self))
            M_MoveFrame(self);
        if (self->inuse && G_UnitHasAuthoredDeath(self)) self->currentmove->think(self);
        return;
    }
    M_MoveFrame(self);
    /* The active move's endfunc can retire the entity or clear currentmove.
     * Recheck after advancing the animation before dispatching the move think
     * callback; otherwise a completed one-shot move leaves a null dereference. */
    if (!self->inuse || !self->currentmove)
        return;
    if (G_UnitHasAuthoredDeath(self)) {
        self->currentmove->think(self);
        if (!self->inuse || !self->currentmove || G_UnitHasAuthoredDeath(self)) return;
        /* StructureDecayTime starts at the death deadline. Spending a tick here removed a Necropolis
         * after 32.9 s instead of 33 s (#1747). Ordinary corpses keep their existing handoff. */
        if (G_UnitIsStructure(self)) return;
    }
    if (self->currentmove->think)
        self->currentmove->think(self);
}

void monster_start(edict_t *self) {
    animation_t const *anim = self->animation;
    if (anim) {
        uint32_t len = MAX(1, anim->interval[1] - anim->interval[0] - 1);
        self->s.frame = (anim->interval[0] + (G_Rand() % len));
    }
}

//unitRace_t M_GetRace(cstring_t string) {
//    if (!strcmp(string, STR_HUMAN)) return RACE_HUMAN;
//    if (!strcmp(string, STR_ORC)) return RACE_ORC;
//    if (!strcmp(string, STR_UNDEAD)) return RACE_UNDEAD;
//    if (!strcmp(string, STR_NIGHTELF)) return RACE_NIGHTELF;
//    if (!strcmp(string, STR_DEMON)) return RACE_DEMON;
//    if (!strcmp(string, STR_CREEPS)) return RACE_CREEPS;
//    if (!strcmp(string, STR_CRITTERS)) return RACE_CRITTERS;
//    if (!strcmp(string, STR_OTHER)) return RACE_OTHER;
//    if (!strcmp(string, STR_COMMONER)) return RACE_COMMONER;
//    return RACE_UNKNOWN;
//}


struct jpeg_imageinfo {
    int width;
    int height;
    int channels;
    uint32_t size;
    int num_components;
    uint8_t *data;
};

/* "none" and "_" (Doodads.slk, UnitData.slk) name no texture; a .blp name missing from the archives is read from its
 * .tga (W3_PathTextureTga). Before, "none" was looked up and logged at every spawn, and a building authored with
 * "PathTextures\4x4SimpleSolid.blp" had no footprint. A file that is really missing is reported once, not per spawn. */
static pathTex_t *read_path_tex(cstring_t filename) {
    static PATHSTR last_missing;
    PATHSTR tga;
    uint32_t filesize = 0;
    handle_t buffer;
    pathTex_t *pathTex = NULL;

    if (!(filename = W3_AssetPath(filename))) return NULL;
    buffer = Game_ReadFile(filename, &filesize);
    if (!buffer && W3_PathTextureTga(filename, tga, sizeof(tga))) buffer = Game_ReadFile(tga, &filesize);
    if (buffer) {
        pathTex = LoadTGA(buffer, filesize);
        if (!pathTex) fprintf(stderr, "M_LoadPathTex: invalid TGA: %s\n", filename);
        gi.MemFree(buffer);
    } else if (strcasecmp(last_missing, filename)) {
        fprintf(stderr, "M_LoadPathTex: not found: %s\n", filename);
        snprintf(last_missing, sizeof(last_missing), "%s", filename);
    }
    return pathTex;
}

/* A map has a few dozen footprints and thousands of trees and buildings that stand on them. Each read and kept a copy of
 * its own, and none was given back when the map ended. One copy a file now, for the map that runs; nobody frees or
 * changes what M_LoadPathTex gives. A unit test runs without a map and gets a copy of its own, which it may do both to. */
#define PATH_TEX_SLOTS 512 // footprint files; the stock maps use under 60, and a map past this reads the rest each time
static struct {
    bool on;
    uint32_t count;
    struct { char name[128]; pathTex_t *tex; } slots[PATH_TEX_SLOTS];
} path_textures;

/* The start of a map (on) and the end of the game: no entity of the map before is left. */
void M_SharePathTextures(bool on) {
    FOR_LOOP(i, path_textures.count) if (path_textures.slots[i].tex) gi.MemFree(path_textures.slots[i].tex);
    memset(&path_textures, 0, sizeof(path_textures));
    path_textures.on = on;
}

pathTex_t *M_LoadPathTex(cstring_t filename) {
    if (!filename || !*filename) return NULL;
    if (!path_textures.on || strlen(filename) >= sizeof(path_textures.slots[0].name)) return read_path_tex(filename);
    FOR_LOOP(i, path_textures.count)
        if (!strcasecmp(path_textures.slots[i].name, filename)) return path_textures.slots[i].tex;
    pathTex_t *const tex = read_path_tex(filename);
    if (path_textures.count < PATH_TEX_SLOTS) {
        snprintf(path_textures.slots[path_textures.count].name, sizeof(path_textures.slots[0].name), "%s", filename);
        path_textures.slots[path_textures.count++].tex = tex; /* a missing one too: it is not looked for again */
    }
    return tex;
}

uint32_t M_LoadUberSplat(cstring_t uber_splat) {
    if (IS_FOURCC(uber_splat)) {
        UberSplatData_t const *row = G_UberSplat(*(uint32_t const *)uber_splat);
        PATHSTR filename;
        if (!row->id) return 0;
        snprintf(filename, sizeof(PATHSTR), "%s\\%s.blp", row->Dir, row->file);
        return GI_ImageIndex(&gi, filename) | ((uint32_t)row->Scale << 16);
    } else {
        return 0;
    }
}

/* Probe only VFS presence; image/sound registration still owns actual loading. */
static bool G_FileExists(cstring_t filename) {
    return filename && *filename && Game_FileExists(filename);
}

/* Some rows name the .tga a shadow's .blp was made from (DestructableData's DTes), which left an Egg Sack without one. */
uint32_t G_LoadShadowTexture(cstring_t shadow, bool allowDDSFallback) {
    PATHSTR filename;

    if (!W3_AssetPath(shadow)) return 0;
    cstring_t const ext = strrchr(shadow, '.');
    int const len = ext && (!strcasecmp(ext, ".tga") || !strcasecmp(ext, ".blp")) ? (int)(ext - shadow) : (int)strlen(shadow);

    snprintf(filename, sizeof(filename), "ReplaceableTextures\\Shadows\\%.*s.blp", len, shadow);
    if (G_FileExists(filename)) {
        return GI_ImageIndex(&gi, filename);
    }

    if (allowDDSFallback) {
        snprintf(filename, sizeof(filename), "ReplaceableTextures\\Shadows\\%.*s.dds", len, shadow);
        if (G_FileExists(filename)) {
            return GI_ImageIndex(&gi, filename);
        }
    }

    return 0;
}

/* A unit's or a building's shadow (UnitUI), or none: 1.29.2 draws no shadow for "_", an empty field, a name that is no
 * file and a width or height of 0, and none under a building that names only a unit shadow, as the Forgotten One does
 * (#3049). Ours took the standard Shadow at a guessed size for all of them, so a burrowed Crypt Fiend gave itself away. */
void M_SetShadow(edict_t *self, bool building) {
    UnitUI_t const *ui = self->data.UnitUI;
    cstring_t const name = building ? ui->buildingShadowTexture : ui->unitShadowTexture;
    bool const sized = building || (ui->shadowWidth > 0 && ui->shadowHeight > 0);
    self->s.shadow = sized ? G_LoadShadowTexture(name, !building) : 0;
    self->s.shadow_rect = !self->s.shadow || building ? 0
        : ShadowPackRect(ui->shadowCenterX, ui->shadowCenterY, ui->shadowWidth, ui->shadowHeight);
    if (sized && !self->s.shadow && W3_AssetPath(name))
        fprintf(stderr, "unit %.4s: no shadow texture \"%s\", drawn without one\n", (char const *)&self->class_id, name);
}

int g_treeFallSounds[3]; uint8_t g_numTreeFallSounds;

/* Cache authored UnitAck/UnitCombat variants through the shared sound-row
 * resolver so volume metadata follows the resulting configstring index. */
static void G_RegisterCombatVariants(uint16_t out[], uint8_t *count, uint8_t max, cstring_t key) {
    uint32_t variants = G_UnitCombatSoundVariantCount(key);
    for (uint32_t i = 0; i < variants && *count < max; i++) {
        int sound = G_UnitCombatSoundVariantIndex(key, i);
        if (sound) out[(*count)++] = (uint16_t)sound;
    }
}

static void G_RegisterSoundVariants(uint16_t out[], uint8_t *count, cstring_t label, cstring_t suffix) {
    uint32_t variants = G_UnitAckSoundVariantCount(label, suffix);
    for (uint32_t i = 0; i < variants && *count < MAX_UNIT_SELECT_SOUNDS; i++) {
        int sound = G_UnitAckSoundVariantIndex(label, suffix, i);
        if (sound) out[(*count)++] = (uint16_t)sound;
    }
}

/* Cache every native selection response so repeated clicks can choose among
 * the authored UnitAckSounds variants instead of repeating the first file. */
void G_RegisterSelectSounds(edict_t *self, cstring_t label) {
    G_InitSounds(self);
    G_RegisterSoundVariants(self->sound->select, &self->sound->num_select, label, "What");
}

/* Whether a model's own animation plays the files of this name: AnimSounds lists them, and the client starts them. */
static bool G_AnimationPlays(cstring_t stem) {
    FOR_LOOP(i, g_AnimSoundsCount)
        for (cstring_t files = g_AnimSounds[i].FileNames, at; files && (at = strcasestr(files, stem)); files = at + 1)
            if (at == files || at[-1] == '/' || at[-1] == '\\' || at[-1] == ',') return true;
    return false;
}

/* Populate the unit's cached sound indices from UnitAckSounds.slk using the
 * "unitSound" label (e.g. "Footman").  Falls back gracefully if entries are
 * missing — sounds simply won't fire for that unit. */
void G_RegisterUnitSounds(edict_t *self) {
    cstring_t label = self->data.UnitUI->soundLabel;
    cstring_t move = self->data.UnitProfile ? self->data.UnitProfile->movementSoundLabel : NULL;
    /* The walking loop (AmbienceSounds' HumanKnightMovement, ...) is independent of the unit's voice label. */
    if (W3_AssetPath(move)) G_InitSounds(self), self->sound->movement = (uint16_t)G_SoundLabelIndex(move);
    else if (self->sound) self->sound->movement = 0;
    if (!label || !label[0]) return;
    G_RegisterSelectSounds(self, label);
    /* Ordinary order and ready variants are cached per unit. YesAttack and
     * Pissed are selected from UnitAckSounds at the interaction that owns
     * them; they are not weapon-swing sounds. */
    G_RegisterSoundVariants(self->sound->yes, &self->sound->num_yes, label, "Yes");
    G_RegisterSoundVariants(self->sound->ready, &self->sound->num_ready, label, "Ready");
    /* Death sounds may be catalogued or shipped beside the unit model. */
    self->sound->death = G_UnitAckSoundVariantIndex(label, "Death", 0);
    if (!self->sound->death) {
        cstring_t model = self->data.UnitUI->modelFile;
        if (model && model[0]) {
            char path[512];
            cstring_t slash = strrchr(model, '\\');
            snprintf(path, sizeof(path), "%sDeath", slash ? slash + 1 : model);
            for (int numbered = G_AnimationPlays(path) ? -1 : 1; numbered >= 0; numbered--) {
                snprintf(path, sizeof(path), "%.*s%sDeath%s.wav",
                         slash ? (int)(slash - model + 1) : 0, model,
                         slash ? slash + 1 : model, numbered ? "1" : "");
                if (G_FileExists(path)) { self->sound->death = GI_SoundIndex(&gi, path); break; }
            }
        }
    }
    /* Chop-wood impact sound from UnitCombatSounds: {weapType1}Wood (e.g. MetalLightChopWood). */
    cstring_t ws = self->data.UnitWeapons->attack1.weaponSound;
    if (ws && ws[0] && ws[0] != '_') {
        char key[128];
        snprintf(key, sizeof(key), "%sWood", ws);
        G_RegisterCombatVariants(self->sound->chop, &self->sound->num_chop, 3, key);
    }
}

/* Register world-level sounds that are not per-unit: tree felling, etc.
 * Called once from G_InitGame after the archive is mounted. */
void G_RegisterGlobalSounds(void) {
    static cstring_t falls[] = {
        "Sound\\Destructibles\\TreeFall1.wav",
        "Sound\\Destructibles\\TreeFall2.wav",
        "Sound\\Destructibles\\TreeFall3.wav",
    };
    g_numTreeFallSounds = 0;
    FOR_LOOP(i, sizeof(falls) / sizeof(*falls)) {
        int idx = GI_SoundIndex(&gi, falls[i]);
        if (idx) g_treeFallSounds[g_numTreeFallSounds++] = idx;
    }
}

/* Apply static ability traits after ordinary collision and vulnerability state. */
void G_ApplyUnitAbilityTraits(edict_t *ent) {
    if (!G_ActorHasSkill(ent, "Aloc")) return;
    ent->s.flags |= EF_NOT_SELECTABLE;
    G_SetUnitFlag(ent, UNIT_FLAG_INVULNERABLE, true);
    ent->collision = 0.0f;
    G_SetUnitFlag(ent, UNIT_FLAG_NO_PATHING, true);
}

/* A missile weapon's launch point in model space (M_GetEntityMatrix: +X ahead, +Y to the left). UnitWeapons' launchX
 * and launchY are the unit's own right and ahead (#1538, #2763): 1.29.2's Firelord (launchY 100) and Archer (62) shot a
 * Footman 450 away in 350/1200 and 388/900 s, and a tower facing 270 deg (south) with launchX +200 launched 200 units
 * west (its right), hitting west in 0.505 s and east in 1.505 s at speed 400. */
vec3_t G_UnitLaunchOrigin(uint32_t id) { return MAKE(vec3_t, G_UnitAttack1LaunchY(id), -G_UnitAttack1LaunchX(id), G_UnitAttack1LaunchZ(id)); }

/* Initialize the model, movement, vitals and sight for the current form. */
static void unit_spawn_base(edict_t *self, uint32_t previous_type) {
    G_InitUnitOrders(self);
    G_InitUnitState(self);
    UnitBalance_t const *b = self->data.UnitBalance;
    UnitData_t const *d = self->data.UnitData;
    UnitUI_t const *ui = self->data.UnitUI;
    cstring_t uber_splat = ui->groundTexture;
    self->s.flags |= EF_UNIT;
    self->runtime.flags = G_UnitIsBuilding(self->class_id) ? UNIT_BALANCE_BUILDING : 0;
    if (G_UnitIsBuilding(self->class_id)) self->s.flags |= EF_BUILDING;
    if (S_UnitTypeIsGoldMine(self->class_id)) self->s.flags |= EF_RESOURCE_SOURCE;
    if (S_UnitTypeReturnsGold(self->class_id)) self->s.flags |= EF_RESOURCE_RETURN;
    if (!d->moveTypeName || strcasecmp(d->moveTypeName, "float")) self->s.flags |= EF_GROUND_CONFORM;
    self->s.model = G_UnitModel(ui);
    G_ResetUnitAnimationProperties(self);
    self->s.splat = M_LoadUberSplat(uber_splat);
    M_SetShadow(self, self->runtime.flags & UNIT_BALANCE_BUILDING);
    self->s.scale = ui->modelScale;
    self->s.radius = ui->selectionScale * SEL_SCALE / 2;
    /* Unit-vs-unit separation uses the authentic collisionSize ('ucol') from
     * the unit data, matching WC3. Buildings have no meaningful collisionSize
     * and instead block via their pathing footprint (set from pathtex below). */
    {
        float const ucol = G_UnitCollision(self->class_id);
        /* Real WC3 units always have ucol>0; if missing, fall back to 0 (block
         * via footprint, set below for buildings) — NOT s.radius, which is a
         * selection-circle scale, not a world-unit collision radius. */
        self->collision = ucol > 0.0f ? ucol : 0.0f;
    }
//    printf("%.4s\n", &self->class_id);
    self->targtype = G_GetTargetType(d->targetType);
    S_UnitAbilityEvent(self, A_UNIT_INIT);
    if (ui->occluderHeight > 0) {
        self->s.flags |= EF_FOW_BLOCKER;
        G_FowMarkBlockersDirty();
    }
    if (b->sightRadius > 0 || b->nightSightRadius > 0) {
        self->s.flags |= EF_FOW_REVEALER;
    }
    self->mana.max_value = b->maxMana;
    self->mana.value = MIN(self->mana.max_value, b->initialMana);
    /* The owner's handicap (lobby slot or SetPlayerHandicap) scales the type's hit points, rounded to whole ones. */
    self->health.value = self->health.max_value = G_HandicapLife(self, b->maxHealth);
    G_InitStockSlots(self);
    G_SetUnitFlag(self, UNIT_FLAG_INVULNERABLE, G_ActorHasSkill(self, "Avul"));
    G_ApplyUnitAbilityTraits(self);
    self->unitinfo.MoveSpeed = b->speed;
    self->unitinfo.PropWindow = DEG2RAD(d->propWin);
    /* Retail creation hands turnRate unscaled to the turn speed SetUnitTurnSpeed writes (Warcraft III.exe 0xb89d93);
     * it was never set, and the turning code read the row instead, so the native changed nothing. */
    self->unitinfo.TurnSpeed = unit_turn_rate(d);
    /* Warcraft object data owns model altitude.  Keep the mutable current
     * height separate from terrain support so SetUnitFlyHeight can change it
     * without losing the unit type's authored moveHeight/default. */
    self->unitinfo.FlyHeight = G_UnitFlyHeight(d);
    self->runtime.sight_radius.day = b->sightRadius;
    self->runtime.sight_radius.night = b->nightSightRadius;
    self->runtime.acquisition_range = G_DefaultAcquisitionRange(self);
    if (self->runtime.acquisition_range <= 0.0f)
        self->runtime.acquisition_range = self->runtime.sight_radius.day * 0.5f;
    self->think = monster_think;
    /* Blighted gold mines earn gold on an interval instead of via workers. */
    if (G_ActorHasSkill(self, "Abgm")) {
        self->think = blight_mine_think;
    }
    self->svflags |= SVF_MONSTER;
    uint32_t const camp = self->creep_camp, slot = self->camp_slot; /* a creep that changes its form stays in its camp */
    G_CreepGuardInit(self);
    if (previous_type) self->creep_camp = camp, self->camp_slot = slot;
    /* Fix (#2939): a map's type with speed and an empty movement type walks, straight through terrain, buildings and
     * units, as 1.29.2's did (tools/parity/probes/no-movement-type.j). It was locked like a building. */
    S_MoveFreeWalker(self, previous_type);
    G_ActorRestoreSkill(self, BZ_AMOV); /* a morph's: 1.29.2's Bear Form moved again (remove-move-morph.j, #2939) */
    /* Fix (#2900): a type without base speed (wards, the Forgotten One's tentacle, maps' dummies) has no Move ability
     * in 1.29.2: it refuses moves and keeps its facing, whatever its turnRate (tools/parity/probes/no-move-units.j).
     * Ours took the order and turned the whole ward to its target.
     * Fix (#3245): a building type with a speed has Move (moving-building.j). Every building was locked to its place. */
    if (G_BuildingTypeStays(self)) self->aiflags |= AI_IMMOBILE;
    /* Cache the air/ground collision layer once. 1.29.2 matches movetp/umvt
     * case-insensitively ("Fly", "FLY"); exact strcmp left custom flyers
     * without AI_FLYING and marked them immobile (issue #2759). */
    {
        cstring_t const movetp = d->moveTypeName;
        if (movetp && !strcasecmp(movetp, "fly"))
            self->aiflags |= AI_FLYING;
    }
    /* Neutral creeps sleep until a hero enters acquisition range; non-neutral
     * units (including camp defenders made hostile by script) start awake. */
    if (self->s.player < MAX_PLAYERS &&
        level.mapinfo->players[self->s.player].playerType == kPlayerTypeNeutral)
        self->aiflags |= AI_SLEEPING;
}

static void unit_spawn_combat(edict_t *self) {
    UnitBalance_t const *b = self->data.UnitBalance;
    UnitWeapons_t const *w = self->data.UnitWeapons;
    self->unit_state->defense_type = G_UnitDefenseType(b);
    self->unit_state->armor_value = b->armor;
    /* Heroes carry their base primary attributes.  realHP/realM/realdef already
     * bake in the level-1 attribute bonus, so we just record the base values;
     * when the attributes later change (tomes, SetHeroStr/Agi/Int, level-up)
     * G_RecomputeHeroStats applies the per-point deltas (+25 HP / +15 mana /
     * +0.3 armor).  Non-heroes have no attributes (all zero) and are skipped. */
    {
        int32_t const baseStr = b->strength;
        int32_t const baseAgi = b->agility;
        int32_t const baseInt = b->intelligence;
        if (G_UnitIsHero(self)) {
            self->unit_state->hero.str   = (uint32_t)MAX(0, baseStr);
            self->unit_state->hero.agi   = (uint32_t)MAX(0, baseAgi);
            self->unit_state->hero.intel = (uint32_t)MAX(0, baseInt);
            /* war3mapUnits.doo stores Hero level but not unspent skill
             * points. Seed the level-derived point budget before the map
             * script applies its authored SelectHeroSkill calls. */
            G_HeroInitializeProgression(self);
        }
    }
    self->unit_state->attack1.type = unit_attack_type(&w->attack1);
    self->unit_state->attack1.weapon = FindEnumValue(w->attack1.weaponType, weapon_type);
    self->unit_state->attack1.damageBase = w->attack1.damageBase;
    self->unit_state->attack1.numberOfDice = w->attack1.damageDice;
    self->unit_state->attack1.sidesPerDie = w->attack1.damageSides;
    self->unit_state->attack1.cooldown = w->attack1.cooldown;
    self->unit_state->attack1.damagePoint = w->attack1.damagePoint;
    self->unit_state->attack1.backswingPoint = w->attack1.backswingPoint;
    self->unit_state->attack1.range = w->attack1.range;
    self->unit_state->attack1.rangeBuffer = w->attack1.rangeBuffer;
    self->unit_state->attack1.targetsAllowed = (uint32_t)w->attack1.targetsAllowed;
    self->unit_state->attack1.areaFull = w->attack1.areaFull;
    self->unit_state->attack1.areaMedium = w->attack1.areaMedium;
    self->unit_state->attack1.areaSmall = w->attack1.areaSmall;
    self->unit_state->attack1.factorMedium = w->attack1.factorMedium;
    self->unit_state->attack1.factorSmall = w->attack1.factorSmall;
    self->unit_state->attack1.maxTargets = w->attack1.maxTargets;
    self->unit_state->attack1.damageLoss = w->attack1.damageLossFactor;

    /* Keep Attack 2 runtime state parallel with Attack 1 so target selection
     * can activate the authored secondary weapon profile. */
    self->unit_state->attack2.type = unit_attack_type(&w->attack2);
    self->unit_state->attack2.weapon = FindEnumValue(w->attack2.weaponType, weapon_type);
    self->unit_state->attack2.damageBase = w->attack2.damageBase;
    self->unit_state->attack2.numberOfDice = w->attack2.damageDice;
    self->unit_state->attack2.sidesPerDie = w->attack2.damageSides;
    self->unit_state->attack2.cooldown = w->attack2.cooldown;
    self->unit_state->attack2.damagePoint = w->attack2.damagePoint;
    self->unit_state->attack2.backswingPoint = w->attack2.backswingPoint;
    self->unit_state->attack2.range = w->attack2.range;
    self->unit_state->attack2.rangeBuffer = w->attack2.rangeBuffer;
    self->unit_state->attack2.targetsAllowed = (uint32_t)w->attack2.targetsAllowed;
    self->unit_state->attack2.areaFull = w->attack2.areaFull;
    self->unit_state->attack2.areaMedium = w->attack2.areaMedium;
    self->unit_state->attack2.areaSmall = w->attack2.areaSmall;
    self->unit_state->attack2.factorMedium = w->attack2.factorMedium;
    self->unit_state->attack2.factorSmall = w->attack2.factorSmall;
    self->unit_state->attack2.maxTargets = w->attack2.maxTargets;
    self->unit_state->attack2.damageLoss = w->attack2.damageLossFactor;
    /* Heroes: fold the primary-attribute attack-damage bonus into runtime
     * attacks now that base attributes and both weapon slots are loaded. */
    G_RecomputeHeroStats(self);
    /* Reset spawn mana against the recomputed Hero cap so custom w3u umpm/uint overrides do not scale initialMana by parent realM. */
    if (G_UnitIsHero(self)) self->mana.value = MIN(self->mana.max_value, b->initialMana);
    /* Completed player upgrades are persistent techtree state, not producer
     * buffs. New units inherit the owner's current levels at spawn. */
    G_ApplyPlayerUpgradesToUnit(self);
    S_CargoInitUnit(self);

    if (self->unit_state->attack1.weapon == WPN_MISSILE || self->unit_state->attack1.weapon == WPN_ARTILLERY ||
        self->unit_state->attack1.weapon == WPN_MSPLASH || self->unit_state->attack1.weapon == WPN_MBOUNCE ||
        self->unit_state->attack1.weapon == WPN_ALINE || self->unit_state->attack1.weapon == WPN_MLINE) {
        self->unit_state->attack1.origin = G_UnitLaunchOrigin(self->class_id);
        self->unit_state->attack1.projectile.model = G_RegisterModel(G_UnitProfile(self->class_id)->attack[0].art);
        self->unit_state->attack1.projectile.arc = G_UnitProfile(self->class_id)->attack[0].arc;
        self->unit_state->attack1.projectile.speed = G_UnitProfile(self->class_id)->attack[0].speed;
    }
    if (self->unit_state->attack2.weapon == WPN_MISSILE || self->unit_state->attack2.weapon == WPN_ARTILLERY ||
        self->unit_state->attack2.weapon == WPN_MSPLASH || self->unit_state->attack2.weapon == WPN_MBOUNCE ||
        self->unit_state->attack2.weapon == WPN_ALINE || self->unit_state->attack2.weapon == WPN_MLINE) {
        self->unit_state->attack2.origin = G_UnitLaunchOrigin(self->class_id);
        self->unit_state->attack2.projectile.model = G_RegisterModel(G_UnitProfile(self->class_id)->attack[1].art);
        self->unit_state->attack2.projectile.arc = G_UnitProfile(self->class_id)->attack[1].arc;
        self->unit_state->attack2.projectile.speed = G_UnitProfile(self->class_id)->attack[1].speed;
    }
}

void G_SpawnUnitForm(edict_t *self, uint32_t previous_type) {
    unit_spawn_base(self, previous_type);
    unit_spawn_combat(self);
    G_RegisterCardCommands(self);
    /* Only buildings own a footprint pathing texture; a building-derived unit
     * with ubdg=0 keeps its base pathTex in UnitData but moves by collision. */
    if (previous_type) G_DropFootprint(self);
    if ((self->runtime.flags & UNIT_BALANCE_BUILDING) &&
        (self->pathtex = M_LoadPathTex(self->data.UnitData->pathingTexture)))
        self->collision = get_unit_collision(self->pathtex);
    /* The client building-placement preview needs the gameplay collision radius,
     * not the selection-circle radius in s.radius, to paint live-unit blockers. */
    self->s.collision = self->collision;
    /* Resolve WC3's authored team-color precedence in the game module and
     * publish it through the generic entity effect bits consumed by MDX. */
    G_InitializeUnitTeamColor(self);
    /* 1.29.2's ethereal Spirit Walker turns corporeal in its type's colour, as under any state that draws it. */
    if (previous_type == MAKEFOURCC('o','s','p','m')) G_DropUnitVertexColor(self);
    else G_InitializeUnitVertexColor(self);
    /* Establish the authored altitude immediately; MOVETYPE_STEP will refresh
     * the same support-surface calculation each simulation frame. */
    M_CheckGround(self);
    G_RegisterUnitSounds(self);

    /* `auto` / `udaa` is Warcraft's Default Active Ability rawcode.  Feed it
     * through the ordinary toggle path so ability policy, scheduler state,
     * and command-card presentation all start from the same state. */
    G_ApplyFormAutocast(self, previous_type);
    /* Fix (#982): a creep that guards its camp is made issuing "stop" and then the nameless order 851974, after its
     * autocast's on order, and carries neither out. 1.29.2's Neutral Hostile Ogre and Shadow Priest did inside
     * CreateUnit and had no current order after; a player's Footman and a Neutral Passive Sheep issued nothing. */
    if (!previous_type && self->orders && self->orders->creep_guard_enabled) G_PublishGuardOrders(self);
    /* Fix (#1247): those orders restarted the idle autocast scan a frame after creation, so every scan came 100 ms
     * late. 1.29.2's creep Geomancers and Shadowdancers ordered Slow and Curse 3.02 s after CreateUnit, and Priests
     * beside a wounded Footman ordered Heal 0.02 s after it (autocast.md#the-idle-scan): the scan stays on creation. */
    if (self->unit_state) self->unit_state->autocast_scan = 0;
}

void SP_SpawnUnit(edict_t *self) {
    if (!self->script_id) self->script_id = G_AllocJassObjectId(NULL);
    G_SpawnUnitForm(self, 0);
    G_RescueUnitMade(self);
}

/* "stop" and then the nameless order 851974, each ended at once: what 1.29.2's units issue as they take a guard
 * position, a creep as it is made (#982) and a computer player's unit or building as it comes into play (#1008). */
void G_PublishGuardOrders(edict_t *self) {
    FOR_LOOP(i, 2) {
        uint32_t const order_id = i ? ORDER_ID_GUARD_MADE : G_OrderId("stop");
        G_PublishIssuedImmediateOrder(self, order_id, self->s.player, i ? "" : "stop");
        G_EndCurrentOrder(self);
    }
}

/* Walkable destructables are sparse, so keep a level list instead of scanning every map edict per unit tick. */
void G_RegisterGroundSurface(edict_t *ent) {
    destructable_t *dstr = G_GetDestructable(ent);
    if (!G_IsDestructable(ent) || !ent->data.DestructableData->walkable) return;
    G_UnregisterGroundSurface(ent);
    ent->ground_next = level.ground_surfaces;
    level.ground_surfaces = ent;
    if (!dstr->dead && dstr->placement_solid)
        ent->s.flags |= EF_GROUND_SURFACE;
}

void G_UnregisterGroundSurface(edict_t *ent) {
    edict_t * *link = &level.ground_surfaces;
    while (*link && *link != ent) link = &(*link)->ground_next;
    if (*link) *link = ent->ground_next;
    if (ent) {
        ent->ground_next = NULL;
        ent->s.flags &= ~EF_GROUND_SURFACE;
    }
}

void G_ClearGroundSurfaces(void) { level.ground_surfaces = NULL; }

bool M_CheckAttack(edict_t *self) {
    return false;
}

uint8_t compress_stat(edictStat_s const *stat) {
    if (stat->max_value <= 0) {
        return 0;
    } else {
        /* An overcharged Siphon Mana unit still has a full, not wrapped,
         * 8-bit HUD bar. Keep the actual value/max separately for unit info. */
        return (uint8_t)(255.0f * MIN(1.0f, MAX(0.0f, stat->value / stat->max_value)));
    }
}
