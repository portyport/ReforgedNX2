#include "g_save.h"
#include "ai/bot_save.h"
#include "core/g_timer.h"
#include "hud/chat_lines.h"
#include "skills/s_skills.h"
#include "core/script_fields.h"
#include "world/g_ground.h"
#include "skills/s_channel_pulse.h"
#include "skills/s_forsaken.h"
#include "jass/jass.h"
#include "script/frame_events.h"
#include "script/script_keys.h"
#include "script/script_mouse.h"
#include "script/handle_ids.h"
#include "script/effect_handle.h"
#include "world/minimap_icons.h"
#include "script/jass_item_text.h"
#include "script/lua_map.h"
#include "script/trigger_parts.h"
#include "session/save_strings.h"
#include "units/hero_names.h"
#include "units/script_clip.h"
#include "units/unit_model.h"
#include "g_minimap_markers.h"
#include "g_tournament.h"
#include "script/jass_ability_presentation.h"
#include <stdint.h>
#ifdef _WIN32
#include <io.h>
/* windows.h minus winuser.h: this file needs only the kernel32 file APIs, while
 * winuser.h declares a real SetRect that conflicts with the engine's own, and
 * defines GetClassName as a macro that would rename it for every later file in
 * this unity translation unit. windef.h supplies the base types winbase.h needs
 * and still brings minwindef.h's legacy empty macros. */
#include <windef.h>
#include <winbase.h>
#undef far
#undef near
#else
#include <unistd.h>
#endif
#include "session/save_pack.h"
#ifdef BZ_TESTS
#include "shared/test.h"
#include "script/region_walk.h"
void reset_entities(void);
void setup_test_world(void);
bool run_test_jass(cstring_t src);
slkTestData_t *parse_slk_string(char const *slk_text);
void free_slk_rows(slkTestData_t *rows);
static char save_test_model_paths[4][MAX_PATHLEN];
#endif

/* A growing ring saved as its pending count and entries: `slot` maps an ordinal to its entry, `reserve` makes room
 * for a loaded count. array_size on the FR field bounds the count read back. */
typedef struct {
    field_t const *fields;
    uint32_t read_ofs, write_ofs;
    handle_t (*slot)(uint32_t ordinal);
    bool (*reserve)(uint32_t count);
} fieldRing_t;

#define F_METADATA(kind, ...) F_METADATA_INNER(kind, __VA_ARGS__)
#define F_METADATA_INNER(kind, ...) F_METADATA_##kind(__VA_ARGS__)
#define F_METADATA_F_STRUCT(count, schema) count, (uintptr_t)(schema)
#define F_METADATA_F_IGNORE(count, flags) count, flags
#define F_METADATA_F_INT(...) 0, 0
#define F_METADATA_F_FLOAT(...) 0, 0
#define F_METADATA_F_LSTRING(...) 0, 0
#define F_METADATA_F_GSTRING(...) 0, 0
#define F_METADATA_F_ANIMSTRING(...) 0, 0
#define F_METADATA_F_VECTOR(...) 0, 0
#define F_METADATA_F_REGION(...) 0, 0
#define F_METADATA_F_REGION_REGISTRY(count, schema) count, (uintptr_t)(schema)
#define F_METADATA_F_MULTIBOARD_CELLS(count, schema) count, (uintptr_t)(schema)
#define F_METADATA_F_ANGLEHACK(...) 0, 0
#define F_METADATA_F_EDICT(count, flags) count, flags
#define F_METADATA_F_ITEM(count, flags) count, flags
#define F_METADATA_F_TRIGGER(count, flags) count, flags
#define F_METADATA_F_TIMER(count, flags) count, flags
#define F_METADATA_F_EVENT(count, flags) count, flags
#define F_METADATA_F_FUNCTION(...) 0, 0
#define F_METADATA_F_FUNCTION_LIST(...) 0, 0
#define F_METADATA_F_CFUNCTION(...) 0, 0
#define F_METADATA_F_MMOVE(...) 0, 0
#define F(TYPE, x, kind, ...) { #x, offsetof(struct TYPE, x), kind, sizeof(((struct TYPE *)NULL)->x), F_METADATA(kind, ##__VA_ARGS__), UINT32_MAX }
#define TF(TYPE, x, kind, ...) { #x, offsetof(TYPE, x), kind, sizeof(((TYPE *)NULL)->x), F_METADATA(kind, ##__VA_ARGS__), UINT32_MAX }
#define FC(TYPE, x, kind, count, schema, count_field) { #x, offsetof(struct TYPE, x), kind, sizeof(((struct TYPE *)NULL)->x), count, (uintptr_t)(schema), offsetof(struct TYPE, count_field) }
#define FR(TYPE, x, count, ring) { #x, offsetof(struct TYPE, x), F_STRUCT_RING, sizeof(((struct TYPE *)NULL)->x), count, (uintptr_t)(ring), UINT32_MAX }
#define TFC(TYPE, x, kind, count, count_field) { #x, offsetof(TYPE, x), kind, sizeof(((TYPE *)NULL)->x), count, 0, offsetof(TYPE, count_field) }

/* Browser saves deliberately have their own format: raw edict layouts are
 * pointer-width dependent and are not portable between native and wasm32. */
#ifdef __EMSCRIPTEN__
static uint32_t const save_magic = MAKEFOURCC('W', '3', 'W', 'B');
#else
static uint32_t const save_magic = MAKEFOURCC('W', '3', 'S', 'V');
#endif
static uint32_t const save_commit = MAKEFOURCC('W', '3', 'O', 'K');
/* Version 68 adds construction_t duration_ms and Tiny construction type to version 67 dialog generations. */
/* Version 69 adds persistent Awan scheduling and internal-order ownership. */
/* Version 70 persists multiboard suppression state. */
/* Version 71 persists local Team Resources collapse state. */
/* Version 72 persists the source/recipient role of Hero aura effects. */
/* Version 73 persists mutable destructable occluder levels and queued animation names. */
/* Version 74 replaces the byte-wise FNV footer checksum with the word-wise SaveChecksum. */
/* Version 75 records the per-unit UnitIgnoreAlarm flag in serialized edicts. */
/* Version 76 persists texttag presentation readiness and slot generations. */
/* Version 77 persists Wisp tree egress ownership and its local exit target. */
/* Version 78 changes cinematic portrait state from a model byte to a presence flag plus 16-bit stat. */
/* Version 79 adds explicit status source ability identity and payload separation. */
/* Version 80 adds categorical state contributions to WC3 status records. */
/* Version 81 adds status-owned numeric modifier descriptors. */
/* Version 82 adds explicit status dispel and transfer classification. */
/* Version 83 adds status instance identities and explicit stacking policy. */
/* Version 84 persists modifier descriptor ownership (authored vs custom). */
/* Version 85 persists per-player fog-of-war exploration. */
/* Version 86 persists neutral hostile creep guard state. */
/* Version 87 persists creep guard return recovery state. */
/* Version 88 stores a single creep guard lifecycle phase. */
/* Version 89 retains entity identity for ability-owned point-spell approaches. */
/* Version 90 persists authoritative Warcraft player-score counters in GAMECLIENT. */
/* Version 91 tracks per-player hero usage/experience and explicit score row settings. */
/* Version 92 adds per-unit cost-weighted score totals to GAMECLIENT. */
/* Version 93 adds per-hero scripted XP score attribution to EDICT. */
/* Version 94 serializes current and default game difficulty independently. */
/* Version 95 removes the historical Heroes Used counter: the retail page
 * snapshots current hero entities and is not part of the saved client state. */
/* Version 96 persists per-item death-drop overrides. */
/* Version 97 persists the SetWaterBaseColor RGBA state. */
/* Version 98 persists legacy campaign-menu race and scripted explosion state. */
/* Version 99 persists timed full-map visibility deadlines. */
/* Version 100 retains VM-owned item pools rather than dropping them as unknown host handles. */
/* Version 101 removes derived attack cooldown fields; only the simulation deadline is persisted. */
/* Version 102 separates optional movement, route and wander records from retained orders. */
/* Version 103 moves Soul Trap relationships into an optional owned pool. */
/* Version 104 replaces independent unit booleans with flags and removes the derived stun mirror. */
/* Version 105 extracts unit feature records from the base edict. */
/* Version 106 guards Wander private destination ownership across entity-slot reuse. */
/* Version 107 replaces Way Gate and Avatar edict pointers with typed component attachments. */
/* Version 108 moves Polymorph, Raven Form, Ensnare and artillery profiles onto the component list. */
/* Version 109 moves Sleep, Rally, Sacrifice, Unsummon and Blight Growth onto the component list. */
/* Version 110 moves Shadow Meld, Militia, Hero revival and worker build/repair state onto the component list. */
/* Version 111 moves AncientRoot, GoldMine, MineOverlay, AcolyteMine, Cargo, SoulTrap onto the component list. */
/* Version 112 moves Research, Food, Stock onto the component list. */
/* Version 113 moves Channel onto the component list. */
/* Version 114 moves Destructable, Construction onto the component list. */
/* Version 115 moves Item onto the component list. */
/* Version 116 writes component pools in component-ID order, generated from G_COMPONENTS. */
/* Version 117 persists target-owned per-player Pillage damage and resource remainders. */
/* Version 118 persists basic-attack missile owner incarnation identities. */
/* Version 119 snapshots line-projectile spill geometry in artillery components. */
/* Version 120 introduced trained Hero names; version 121 writes nested pool strings. */
/* Version 121 persists F_ANIMSTRING values in component pools. */
/* Version 122 rosters Possession impact callbacks and fixes Immolation substep semantics. */
/* Version 123 persists Phoenix Fire cooldowns and Phoenix Egg hatch deadlines. */
/* Version 124 registers the Tornado channel thinker and its saved timers. */
/* Version 125 registers the Devour thinker and swallowed-unit lifecycle bits. */
/* Version 126 persists the Mountain Giant War Club weapon alias and swing count. */
/* Version 128 persists Mana Flare's cooldown deadline in status next_tick. */
/* Version 129 persists per-caster Phoenix and Egg recast ownership identity. */
/* Version 130 persists Impale wave simulation state and callback identity. */
/* Version 131 persists the Locust Swarm controller and member state. */
/* Version 132 persists independent Impale victim lifts. */
/* Version 133 persists Impale airborne vulnerability and interruptibility. */
/* Version 134 persists Locust target attack deadlines and return damage credit. */
/* Version 135 persists Locust expiry recall phase, deadline and caster cancellation. */
#ifdef __EMSCRIPTEN__
/* Browser version 3 adds runtime-only Hero HUD vital sweep state. */
/* Browser version 12: harvest target identity and one-shot Return intent (native 152). */
/* Browser version 13 uses waypoint generations for active Move (native 153). */
/* Browser version 14: JASS rawcode integers are big-endian (native 154). */
/* Browser version 15 persists allied and enemy start priorities (native 155). */
/* Browser version 16: per-unit bounty, level, attribute gains and BlzPauseUnitEx count (native 156). */
/* Browser version 17: playerScript_t.left, a LAN slot given up (native 157). */
/* Browser version 18: permanent Hero attribute gains (tomes) in doodadHero_t (native 158). */
/* Browser version 19: level.exposed, the CripplePlayer melee reveal (native 159). */
/* Browser version 20: level.alliances, the SetPlayerAlliance matrix (native 160). */
/* Browser version 21: region area lists (native 161). */
/* Browser version 22: a growing leaderboard registry (native 162). */
/* Browser version 23: multiboard cells as a count and that many cells per board (native 163). */
/* Browser version 24: playerScript_t.ai_difficulty, the lobby slot's AI level (native 164). */
/* Browser version 25: item_t.phoenix_fire_next_ms, a Phoenix Fire clock per item ability (native 165). */
/* Browser version 26: edict_t.script_unit_types_removed, UnitRemoveType's classification words (native 166). */
/* Browser version 27: event_t.limit_seen, the player-state event baseline (native 167). */
/* Browser version 28: SetTerrainPathable's edited cells (native 168). */
/* Browser version 29: the JASS return-bug handle table (native 169). */
/* Browser version 30: unitState_t.name, a unit's BlzSetUnitName text (native 170). */
/* Browser version 31: unitState_t.passive, held item bonuses as modifiers (native 171). */
/* Browser version 32: the sight-range passive and Item Reincarnation thinkers (native 172). */
/* Browser version 33: UnitDamagePoint's delayed hit, a damagePoint_t component and its thinker (native 173). */
/* Browser version 34: 28 player numbers, 1.29's 24 players and neutrals at 24-27 (native 174). */
/* Browser version 35: unitState_t.cooldown_sets and food_t.nofood, two natives' per-unit state (native 175). */
/* Browser version 36: playerState_t.stats is 32-bit, gold and lumber up to 9999999 (native 176). */
/* Browser version 37: gameClient_t.message is a stack of game messages (native 177). */
/* Browser version 38: unitState_t.weaps_on, a researched renw attack mask (native 178). */
/* Browser version 39: artillery_t.damage_loss, a line projectile's loss per unit pierced (native 179). */
/* Browser version 40: gameClient_t and its resource-bar cache lose the window class (native 180). */
/* Browser version 41: unitInfo_t.TurnSpeed is the unit's live turn speed (native 181). */
/* Browser version 42: gsound_t.ambient and unitSounds_t.movement, the ambience and movement loops (native 182). */
/* Browser version 43: edict_t.serial and level.edict_serial, each edict lifetime's serial (native 183). */
/* Browser version 44: unitOrders_t.attackmove_origin and attackmove_generation keep attack-move across waypoint recycling (native 184). */
/* Browser version 45: clientCamera_t.rotate, SetCameraRotateMode's turn (native 185). */
/* Browser version 46: clientCamera_t.rotate gains the point and start target, and holds after the turn (native 186). */
/* Browser version 47: the boards' laid_out_clients and level.boards_below_timer_clients (native 187). */
/* Browser version 48: channel_t's cast phase, phase end and resume move, the spell cast point and backswing (native 188). */
/* Browser version 49: shockwave_wave_think, Shockwave's travelling wave on a carrionWave_t (native 189). */
/* Browser version 50: channel_t's target, point and has_point, what a cut channel's SPELL_ENDCAST names (native 190). */
/* Browser version 51: Aeth's two runtime.flags bits, Ghost (Visible) collision and placement (native 191). */
/* Browser version 52: a Monster Lure buff's next_tick is its next pull, never parked (native 192). */
/* Browser version 53: gameClient_t.chat, the target Enter chats to (native 193). */
/* Browser version 54: the boards' and timer dialogs' serial and level.board_serial (native 194). */
/* Browser version 55: construction_t.damage, what a site's cancel refund loses (native 195). */
/* Browser version 56: gameClient_t.cheat_see_all, the iseedeadpeople chat cheat (native 196). */
/* Browser version 57: gameClient_t.chat_cheats, the chat cheat codes' bits, in place of cheat_see_all (native 197). */
/* Browser version 59: chat_cheats' itvexesme, strengthandhonor and iocainepowder bits, AI_CORPSE_FAST_DECAY (199). */
/* Browser version 60: the header's lobby rows and options, a multiplayer save's load lobby (native 200). */
/* Browser version 61: movement_t.yield_until, a walker standing aside while another steps round it (native 201). */
/* Browser version 62: movement_t.leg_started, when a group's leg began, for its wait for a straggler (native 202). */
/* Browser version 63: edict_t.hurt_time, the last damage a unit took, whom the AI heals (native 203). */
/* Browser version 64: event_t.since, the queue ordinal a trigger registration starts at (native 204). */
/* Browser version 65: gtimer_s duration and remaining in 64-bit tenths of a millisecond (native 205). */
/* Browser version 66: queued orders and their JASS contexts carry the accepted order ID and point (native 206). */
/* Browser version 67: a classic map's saved JASS player ids are 1.29's, the neutrals 24-27 (native 207). */
/* Browser version 68: unitState_t.unpaused, the time PauseUnit last let a unit go (native 208). */
/* Browser version 69: a map saved before 1.29's editor has its neutrals' JASS ids at 12-15 again (native 209). */
/* Browser version 70: keep the campaign session across a load (native 210). */
/* Browser version 71: playerScript_t.no_creep_sleep, separate from the cursor (native 211). */
/* Browser version 72: a multiboard cell's value holds 1024 bytes, a texttag's text keeps 96 (native 212). */
/* Browser version 73: Blight cells hold each tile's read, the cell on a tile's south-west corner that corner (213). */
/* Browser version 74: players who remember each building (native 214). */
/* Browser version 75: gameClient_t.chat_cheats includes whoisjohngalt (native 215). */
/* Browser version 76: map flags and direct launch random stream (native 216). */
/* Browser version 77: the creep camp discs players remember after the creeps went (native 217). */
/* Browser version 78: edict_t.camp_tier, the creep camp rank a creep kept from map start (native 218). */
/* Browser version 79: movement_t.path_request, a walker's unserved path request, cleared on load (native 219). */
/* Browser version 80: a running doodad's entityState_t.flags carry EF_FRAME_CLOCK (native 220). */
/* Browser version 81: unitState_t.arrow_cast and arrow_launched, an arrow cast its attack carries (native 221). */
/* Browser version 82: gmultiboard_s.title_color, MultiboardSetTitleTextColor's colour (native 222). */
/* Browser version 83: unitState_t.arrow_order, the order an arrow's FINISH ends (native 223). */
/* Browser version 84: mirror_image_think, a Mirror Image missile in flight (native 224). */
/* Browser version 85: channel_t.point also holds a unit target's place at the cast's begin (native 225). */
/* Browser version 86: abilityCooldownSet_t.cost and fields, a rank's set mana cost (native 226). */
/* Browser version 87: edict_t.facing and turnvel, the gameplay facing and the drawn facing's turn speed (native 227). */
/* Browser version 88: a Cluster Rockets thinker is its caster's channel and carries its code (native 228). */
/* Browser version 89: an Impale wave is its caster's channel and holds it after its sweep (native 229). */
/* Browser version 90: unitOrders_t.react_end, an Attack order's ReactionDelay wait, and its wait move (native 230). */
/* Browser version 93: each unit's issued and current order, m_unit.c's issued-order arrays (native 233). */
/* Browser version 94: unitState_t.autocast_scan, the idle autocast's next 3 s scan (native 234). */
/* Browser version 96: edict_t.facegoal, facestep and facefrom, a SetUnitFacingTimed turn (native 236). */
/* Browser version 97: unitOrders_t.acquire_held, the hold an instant cast or a toggle leaves (native 237). */
/* Browser version 98: unitOrders_t.follow_far, a follow begun beyond FollowRange + 64 (native 238). */
/* Browser version 99: unitState_t.attack_hit_time, the last swing's damage point (native 239). */
/* Browser version 100: the regenGrid_t component, a unit's regeneration aura instances (native 240). */
/* Browser version 101: unitOrders_t.follow_gap replaces follow_far, the edge gap a follow stops on (native 241). */
/* Browser version 102: channel_t.issued, a cast that published its own order (native 242). */
/* Browser version 103: unitOrders_t.follow_goal and follow_since, a follow's last look (native 243). */
/* Browser version 104: unitOrders_t.attack_ordered, an attack that is an Attack order on its target (native 244). */
/* Browser version 105: goldMine_t.pace and paced_at, a harvesting worker's gold-trip pace (native 245). */
/* Browser version 106: gameEvent_t.amount and the JASS context's eventAmount, fractional damage (native 246). */
/* Browser version 107: gleaderboard_s loses its board label and value colours, kept per row (native 247). */
/* Browser version 108: unitOrders_t.build_paid, a build order's cost taken at the order (native 248). */
/* Browser version 109: research_t.started, the frame a research or upgrade began (native 249). */
/* Browser version 110: a texttag's text holds 1024 bytes (native 250). */
/* Browser version 111: a morph_end thinker's freetime, a Hero morph's turn back (native 251). */
/* Browser version 112: locustMember_t.roam replaces next_acquire_ms, a locust's roam point (native 252). */
/* Browser version 113: a Bam2 status's data word holds Anti-magic Shell's pool as a float (native 253). */
/* Browser version 114: goldMine_t.entered, when a worker went into the mine (native 254). */
/* Browser version 115: Volcano rock thinkers and their two callbacks (native 255). */
/* Browser version 116: UNIT_FLAG_SPECIAL_EFFECT marks G_SpawnModelEffect's art (native 256). */
/* Browser version 117: clientCamera_t.target_mode may hold CAMERA_TARGET_SELECTION (native 257). */
/* Browser version 118: Sleep's grace status is BUsp, not BUst (native 258). */
/* Browser version 119: unitOrder_t.order holds 24 bytes (native 259). */
/* Browser version 120: inventory_t holds MAX_INVENTORY 12 slots and a script's size (native 260). */
/* Browser version 121: impaleLift_t.source, source_spawn_time and damage, Impale's damage on landing (native 261). */
/* Browser version 122: a game cache's stored unit holds every inventory slot and the size (native 262). */
/* Browser version 123 persists Shadowmeld's night counter and more precise running day/night time (native 263). */
/* Browser version 124 persists the scripted time-of-day scale (native 264). */
/* Browser version 125: hashtable string records distinguish null from empty (native 265). */
/* Browser version 126 persists removed heroes for altar training requirements (native 266). */
/* Browser version 127 persists immediate limit event registration order (native 267). */
/* Browser version 128 persists whole-flush retirement of hashtables and game caches (native 268). */
/* Browser version 129: independently refreshed Strength and Intelligence regeneration during PauseUnit (native 269). */
/* Browser version 130 persists the scripted music and UI group attenuations per player (native 270). */
/* Browser version 131 persists the origin of a pending item pickup (native 271). */
/* Browser version 132 persists timed Devotion/Janggo providers, recipient effects and script-hide ownership (native 272). */
/* Browser version 133 stores timer start order and negative timeouts (native 273). */
/* Browser version 134 distinguishes unassigned locals in the JSVM snapshot (native 274). */
/* Browser version 135 preserves expired JASS group positions as null members (native 275). */
/* Browser version 136 retains the Dreadlord's pending Infernal and both lifetime serials (native 276). */
/* Browser version 137 stores when each worker reached a full Gold Mine (native 277). */
/* Browser version 138 stores JASS object ids and JSVM 17 retired identities (native 278). */
/* Browser version 139 persists a unit's authored Death move and deadline (native 279). */
/* Browser version 140 retains the creation label for each catalog sound handle (native 280). */
/* Browser version 141 persists each client's scripted ambient group attenuation (native 281). */
/* Browser version 142 retains the newest-first pickup order of each inventory (native 282). */
/* Browser version 143 stores ten passenger references per hold (native 283). */
/* Browser version 144 saves Hero name cycles (native 284). */
/* Browser version 145 restores player AI programs and policy (native 285). */
/* Browser version 146 stores launch-adjusted weapon damage (native 286). */
/* Browser version 147 saves suspended text tags and trigger counters and retirement (native 287). */
/* Browser version 148 saves script effect handles independently of art (native 288). */
/* Browser version 149 adds per-listener effect group gains (native 289). */
/* Browser version 150 saves detector contacts (native 290). */
/* Browser version 151 retains individual channel damage deadlines (native 291). */
/* Browser version 152 identifies non-homing splash shots in flight (native 292). */
/* Browser version 153 stores unified consecutive script_id across all agent handles and JSVM 18 (native 293). */
/* Browser version 154 stores the handle number each player got on first use and JSVM 19 (native 294). */
/* Browser version 155 saves the ids groups sort units by (native 295). */
/* Browser version 156 grows the raw entity record by entityState_t.look_at (native 296). */
/* Browser version 157 saves what TownThreatened answers for (native 297). */
/* Browser version 158 saves the trip of each tree in a computer town's woodcutting list (native 298). */
/* Browser version 159 saves a Meat Wagon's plague cloud as a Plague Ward (native 299). */
/* Browser version 160 saves each Hero's place among the buttons and the places kept for own Heroes (native 300). */
/* Browser version 161 saves a corpse a script suspended and a laid Hero's corpse (native 301). */
/* Browser version 162 saves how a lightning bolt fades and which end of it is a launch point (native 302). */
/* Browser version 163 saves where the last look for units in range saw each unit (native 303). */
/* Browser version 164 saves the order in which areas were added to regions (native 304). */
/* Browser version 165 keeps a cooldown under the ability's own code, not its base's (native 305). */
/* Browser version 166 saves that a unit shows a script's clip, and the clips queued behind it (native 306). */
/* Browser version 167 saves whom a unit may be rescued by and when it looks next (native 307). */
/* Browser version 168 keeps 21 ability levels per unit, not a Hero's five alone (native 308). */
/* Browser version 169 saves what a walking building left on the ground (native 309). */
/* Browser version 170 saves which camp a creep belongs to (native 310). */
/* Browser version 171 saves a Healing Wave or Mana Burn bolt that has not landed (native 311). */
/* Browser version 172 saves the order a stunned or paused unit holds for later (native 312). */
/* Browser version 173 saves a begun repair, load or unload and what its last events name (native 313). */
/* Browser version 174 saves the corpses a Meat Wagon still has to let out (native 314). */
/* Browser version 175 saves the attack rate a running cooldown was set for (native 315). */
/* Browser version 176 saves a takeoff's hold, a burning Mana Flare's cast and a `stop` queued by its id (native 316). */
/* Browser version 177 saves a unit on its way out of a hold (native 317). */
/* Browser version 178 saves an Orc Burrow that lost its attack (native 318). */
/* Browser version 179 saves which ability and which buff a Divine Shield is of (native 319). */
/* Browser version 180 saves where a computer's attack captain is and what it goes for (native 320). */
/* Browser version 181 saves the time to a repair's next payment (native 321). */
/* Browser version 182 saves the autocast a unit's other form has on (native 322). */
/* Browser version 183 has queued buildings that are not paid (native 323). */
/* Browser version 184 saves what holds each handle number and which numbers are free (native 324). */
/* Browser version 185 has what a hashtable holds in the script machine's snapshot (native 325). */
/* Browser version 186 saves the fight of a computer's attack captain (native 326). */
/* Browser version 187 saves each player's tenths of gold and lumber (native 327). */
/* Browser version 188 has registrations of the type EVENT_WIDGET_DEATH (native 328). */
/* Browser version 189 has item cooldowns under keys of their own and spell missiles with a rank (native 329). */
/* Browser version 190 saves a computer's search for its nearest enemy and its mega target (native 330). */
/* Browser version 191 marks a repair whose target was no building site as it began (native 331). */
/* Browser version 192 saves the pair of a couple order; a Mirror Image missile names its hidden image (native 332). */
/* Browser version 193 saves each creep's place in its camp (native 333). */
/* Browser version 194 counts a lit Immolation's steps from its lighting and knows the fires a script put out (native 334). */
/* Browser version 195 has a Haunted or Entangled Mine's gold in its own count, not the covered mine's (native 335). */
/* Browser version 196 names each effect's model and point and keeps dying art on its unit (native 336). */
/* Browser version 197 keeps the clocks and the running help of every aura family, not of two (native 337). */
/* Browser version 198 saves SetPlayerHandicapDamage and a voice line's speaker and text keys (native 338). */
/* Browser version 199 adds the header's edition (native 339). */
/* Browser version 200 saves a script's minimap icons and command button effects (native 340). */
/* Browser version 201 has a camera's local angles (native 341). */
/* Browser version 202 has a camera's type, absolute height and depth of field (native 342). */
/* Browser version 203 saves the settings of the Reforged graphics' water (native 343). */
/* Browser version 205 saves what a hero wears, its bag and its talents (native 345). */
/* Browser version 206 saves the object fields a script changed and the Forsaken Kingdom's spells (native 347). */
/* Browser version 207 saves the ground a script painted (native 348). */
/* Browser version 208 saves the state of a Lua map script and what And, Or and Not made (native 349).
 * Browser version 209 leaves the zeros out of larger records (native 350).
 * Browser version 210 saves the face of a voice line (native 351). */
static uint32_t const save_version = 210;
#else
/* Version 137 appends Stampede channel, beast and blast callbacks to the save roster. */
/* Version 138 registers the Lava Spawn split controller callback. */
/* Version 141 adds independent PauseUnit ownership during transformations. */
/* Version 142 expands gameClient_t with runtime-only Hero HUD vital cache fields. */
/* Version 143 adds runtime-only Hero HUD vital sweep state. */
/* Version 144 adds Hero item attribute bonuses, script reposition and enter-world
 * flags, larger event tables, and new Misc hero constants. */
/* Version 145 registers the Channel follow-through thinker. */
/* Version 146 adds transient retained local route fields and a map-revision guard. */
/* Version 147 preserves follow target incarnation and corrected navigation state. */
/* Version 148 stores runtime-only stationary-blocker retry/route scratch. */
/* Version 149 retains per-map group Move identity and queued member slots. */
/* Version 150 adds transient group speed sampling state. */
/* Version 151 retains bounded Patrol continuation and chase suppression. */
/* Version 152 persists harvest target incarnation and one-shot Return intent. */
/* Version 153 uses the ring serial for active Move waypoint identity. */
/* Version 154 stores JASS rawcode integers big-endian, as scripts see them. */
/* Version 155 persists both start-location priority tables. */
/* Version 156 adds per-unit bounty, level and attribute gains to edict_t.runtime and the BlzPauseUnitEx count. */
/* Version 157 adds playerScript_t.left: a LAN player whose slot was given up is LEFT to GetPlayerSlotState. */
/* Version 158 adds doodadHero_t.perm_str/agi/intel: tome gains a level-up must keep. */
/* Version 159 adds level.exposed: which players a crippled melee player is revealed to (CripplePlayer). */
/* Version 160 adds level.alliances: SetPlayerAlliance changes made after the map's start were lost on load. */
/* Version 161 stores each region's areas as a count and list: regions lost their 16-rectangle limit and gained
 * cleared areas and cells. */
/* Version 162 stores the leaderboards as a count and that many boards: the registry lost its 32-board limit. */
/* Version 163 stores each multiboard's cells as a count (rows*cols) and that many cells: boards lost their 24 x 12
 * limit. */
/* Version 164 adds playerScript_t.ai_difficulty (lobby AI level) and makes playerScript_t.handicap a multiplier. */
/* Version 165 adds item_t.phoenix_fire_next_ms: each Phoenix Fire an item lists fires on its own clock. */
/* Version 166 adds edict_t.script_unit_types_removed: the classification words UnitRemoveType took from a unit. */
/* Version 167 adds event_t.limit_seen: TriggerRegisterPlayerStateEvent fires when the state enters its limit, so the
 * state the last frame saw must survive a load. */
/* Version 168 stores the pathing cells a script edited with SetTerrainPathable, after the blight state: a load reads
 * war3map.wpm again, and the walls Castle Fight builds that way were gone. */
/* Version 169 saves the JASS VM's return-bug table (snapshot version 13): pre-1.24 maps read handles back by id. */
/* Version 170 adds unitState_t.name: a unit's BlzSetUnitName text, written as text like the Hero's proper name. */
/* Version 171 adds unitState_t.passive: held item bonuses (attack speed, movement, life steal, mana regeneration)
 * as modifiers. */
/* Version 172 adds the sight-range passive modifier (AIsi) and Item Reincarnation thinkers whose class is an AIrc
 * alias, which restore that alias's life and mana. */
/* Version 173 adds the damagePoint_t component (id 35) and damage_point_think: a UnitDamagePoint with a delay waits
 * on a thinker edict. */
/* Version 174 widens every per-player table to MAX_PLAYERS 28: 1.29's 24 players, then the neutrals at 24-27 (they
 * were 12-15), and one game client per player number. */
/* Version 175 adds unitState_t.cooldown_sets (BlzSetUnitAbilityCooldown) and food_t.nofood (SetUnitUseFood). */
/* Version 176 widens playerState_t.stats to 32 bits, so the game client's raw record grows: gold and lumber reach the
 * retail cap of 9999999 (RESOURCE_MAX). */
/* Version 177 turns gameClient_t.message into a stack of WC3_MESSAGE_LINES game messages, each with its own end. */
/* Version 178 adds unitState_t.weaps_on, the attack mask a researched renw upgrade gives a unit (Flying Machine
 * Bombs, Corrosive Breath, Impaling Bolt). */
/* Version 179 adds artillery_t.damage_loss, the share of its damage a line projectile (Storm Hammers, Impaling Bolt)
 * loses per unit pierced, and gives a flying mline missile its artillery component. */
/* Version 180 drops gameClient_t.canvas and resourceBarCache_t.canvas, the window class the ui_canvas command
 * reported; the console no longer depends on it, so the serialized client is shorter. */
/* Version 181 gives unitInfo_t.TurnSpeed a meaning: the turn speed the unit turns at, set from UnitData turnRate at
 * spawn and by SetUnitTurnSpeed. Older saves hold 0 there, which would turn every unit at the rowless fallback. */
/* Version 182 adds gsound_t.ambient (a CreateMIDISound handle drives the map's ambient loop entity) to the JASS
 * snapshot's sound handles and unitSounds_t.movement (the MovementSoundLabel loop) to the unit sound pool. */
/* Version 183 adds edict_t.serial, the slot's lifetime serial a JASS handle records, and level.edict_serial, the counter
 * it is drawn from: a removed unit's handle stopped naming the unit that took its slot. */
/* Version 184 adds unitOrders_t.attackmove_origin and attackmove_generation so an attack-move order refreshes its
 * waypoint after the 1024-slot ring wraps instead of following whichever order reused the slot. */
/* Version 185 adds clientCamera_t.rotate, the camera turn SetCameraRotateMode starts, raw in the saved gameClient_t. */
/* Version 186 adds clientCamera_t.rotate.center and start (the target orbits the point, as 1.29.2 turns it) and keeps
 * the turn active after it ends, its sweep in authored degrees. */
/* Version 187 adds gmultiboard_s and gleaderboard_s laid_out_clients and level.boards_below_timer_clients: a board
 * first displayed under a timer dialog waits for the dialog to hide, as 1.29.2 lays it out (#485). */
/* Version 188 adds channel_t.phase, phase_end, resume, resume_goal and resume_goal_spawn_time: a spell's turn, cast point
 * and backswing are phases of its cast thinker, and an interrupting cast puts the caster's move back after it (#587). */
/* Version 189 registers shockwave_wave_think: Shockwave's wave travels on a carrionWave_t and hits as it passes, and
 * its presentation-only missile move is gone (#589). */
/* Version 190 adds channel_t.target, point and has_point: a channeling caster keeps its target, which SPELL_ENDCAST
 * names when the channel is cut (#595). */
/* Version 191 gives unitbalance_t.flags UNIT_BALANCE_GHOST_VISIBLE and UNIT_BALANCE_NO_BUILD_BLOCK: a Ghost (Visible)
 * holder lets units through and buildings over it (#596). */
/* Version 192: a Monster Lure ward's BImo next_tick is the time of its next pull, which repeats every DataC; it was
 * parked at the buff's end after the one pull (#598). */
/* Version 193 adds gameClient_t.chat, raw in the saved client: the target a player's Enter chats to, allies, everyone,
 * the observers or one player (#571). */
/* Version 194 adds gmultiboard_s and gtimerdialog_s serial and level.board_serial: 1.29.2 draws the later created of
 * a multiboard and a timer dialog on top. */
/* Version 195 adds construction_t.damage: the hit points a building under construction lost to damage, which its
 * cancel refund loses (#602). */
/* Version 196 adds gameClient_t.cheat_see_all: iseedeadpeople keeps every unit seen through a script's fog (#623). */
/* Version 197 replaces gameClient_t.cheat_see_all with chat_cheats, the bits of the chat cheat codes that stay on:
 * iseedeadpeople, whosyourdaddy, thereisnospoon and thedudeabides (#623). */
/* Version 199 adds the itvexesme, strengthandhonor and iocainepowder bits to gameClient_t.chat_cheats and the
 * edict's AI_CORPSE_FAST_DECAY (#623). */
/* Version 200 adds the header's lobby rows and options: the players a multiplayer save's load lobby shows (#554). */
/* Version 201 adds movement_t.yield_until: the time a walker stands until while another of its owner's walkers steps
 * round it (#718). */
/* Version 202 adds movement_t.leg_started: the time the current leg began; a group waits for a member far behind only
 * once its leg has walked 3.5 s (#718). */
/* Version 203 adds edict_t.hurt_time: the level.time of a unit's last damage, the friend the AI heals first (#804). */
/* Version 204 adds event_t.since: the event queue's ordinal when a trigger event was registered; an event queued
 * before it never reaches it (#937). */
/* Version 205 counts gtimer_s duration and remaining in 64-bit tenths of a millisecond, 1.29.2's period floor (#879). */
/* Version 206 requires the accepted ID and point in pending order events and their JASS contexts (#981). */
/* Version 207: a classic map's script numbers players as 1.29 does, so the player ids its saved JASS values hold
 * (GetPlayerId results, Player(n) arguments) mean other players than before: the neutrals are 24-27 (#899). */
/* Version 208 adds unitState_t.unpaused: the time PauseUnit last let a unit go, which its idle beat counts from. */
/* Version 209: only a map saved by 1.29's editor (w3i editor 6060+) numbers players so; one saved before has its
 * neutrals at 12-15 again, as 1.29.2 numbers them, so its saved JASS player ids change meaning back. */
/* Version 210 keeps the campaign session with the current and default difficulty (#1014). */
/* Version 211 stores player state 25 in playerScript_t and reads 16 from the lumber score (#1022). */
/* Version 212 grows gmultiboardcell_s.value to 1024 bytes (MAX_MULTIBOARD_VALUE). gtexttag_s.text keeps its 96. */
/* Version 213 stores Blight cells as each tile's read, the cell on a tile's south-west corner that corner, where each
 * cell held its nearest corner's Blight (#1029). */
/* Version 214: visibility_t.seen preserves building knowledge separately from the explored terrain. */
/* Version 215 adds the whoisjohngalt toggle to gameClient_t.chat_cheats (#623). */
/* Version 216 keeps map flags and the next direct launch draw across a load (#1176). */
/* Version 217 stores the creep camp discs players remember after the creeps went, after the FOW (#1197). */
/* Version 218 adds edict_t.camp_tier: the creep camp rank a creep kept from the end of main() (#1096). */
/* Version 219 adds movement_t.path_request, a walker's unserved path request; it is cleared on load, so a request
 * pending at the save is served at once (#1228). */
/* Version 220: a running doodad's s.flags carry EF_FRAME_CLOCK in the raw edict record (#1317). */
/* Version 221 adds unitState_t.arrow_cast and arrow_launched: the arrow cast an attack carries until its cooldown
 * ends, so a save between the swing and the cooldown still fires the arrow's SPELL_FINISH (#1380). */
/* Version 222 adds gmultiboard_s.title_color, the colour MultiboardSetTitleTextColor gave the board's title (#1408). */
/* Version 223 adds unitState_t.arrow_order: the order an arrow's swing was taken under, which its FINISH ends
 * while it still holds (#1457). */
/* Version 224 rosters mirror_image_think, a Mirror Image missile that lands its image or the hidden Blademaster
 * DataD and its flight after the effect (#1376). */
/* Version 225: channel_t.point also holds a unit target's place when the cast began, which its cut SPELL_ENDCAST
 * names (#1485); before, it was 0 unless has_point was set. */
/* Version 226 adds abilityCooldownSet_t.cost and .fields: one rank's set mana cost beside its set cooldown, which
 * BlzSetUnitAbilityManaCost writes (#1509). */
/* Version 227 adds edict_t.facing and turnvel: the gameplay facing that turns at turnRate, and the speed at which the
 * drawn s.angle follows it by the UnitData orientInterp curve (#1493). Both are kept by the raw edict record. */
/* Version 228: a tinker_rockets_think thinker is its caster's channel (its channel_t.serial), its class_id the cast's
 * code (ANcs) instead of the Engineering variant, and its freetime the channel's end after the last wave (#1386). */
/* Version 229: an impale_wave_think wave is its caster's channel (a channel_t with the cast's serial), and one whose
 * previous_distance reached its distance holds that channel until DataB + 0.09 s after it began (#1387). */
/* Version 230 adds unitOrders_t.react_end, the moment an Attack order on a unit acts after its ReactionDelay
 * draw, and the attack_move_react move it waits in (#1511). */
/* Version 233 writes m_unit.c's issued-order arrays after the remembered creep camps: each unit's last issued order,
 * its point or target and whether it has ended, so GetUnitCurrentOrder reads the same after a load (#1567). */
/* Version 234 adds unitState_t.autocast_scan, the time of an idle unit's next autocast scan: every 3 s from its
 * creation, moved by each order (#1247). */
/* Version 236 adds edict_t.facegoal, facestep and facefrom, the SetUnitFacingTimed turn of a unit's facing (#1568). */
/* Version 237 adds unitOrders_t.acquire_held: an instant cast or a toggle ended the unit's order, and it acquires
 * nothing itself until its next ordinary order (#1521). Kept by the raw unitOrders_t record. */
/* Version 238 adds unitOrders_t.follow_far: the follow began beyond FollowRange + 64 of its unit and stops on that
 * line (#1571). */
/* Version 239 adds unitState_t.attack_hit_time, the last swing's damage point, before which an attack order drops the
 * swing's cooldown (#1589). */
/* Version 240 adds the regenGrid_t component (id 36): the 4 s instances non-hero Aoar/Aarm sources gave a unit on
 * their check grid, and the sources whose last check found it in reach (#1579). */
/* Version 241 replaces unitOrders_t.follow_far with follow_gap: the gap between the collision edges a follow of a
 * unit stops on, FollowRange or half the gap it began at (#1595). */
/* Version 242 adds channel_t.issued: a cast thinker whose cast published its own order (an autocast, a computer's
 * cast) ends that order at its cooldown instead of repeating as an ordered Heal (#1610). Kept by the raw component
 * record. */
/* Version 243 adds unitOrders_t.follow_goal and follow_since: where the followed unit stood at the follow's last look,
 * and when the follow began, which sets its looks every 0.5 s (#1571). */
/* Version 244 adds unitOrders_t.attack_ordered: whether the attack is an Attack order on its target, which keeps it,
 * or a chase the unit began itself, which may take an enemy clearly nearer (crowd-melee.md). */
/* Version 245 adds goldMine_t.pace and paced_at: a harvesting worker's factor on its speed for its gold walks and the
 * trip it is timing (harvest-timing.md, #1674). Kept by the raw component record. */
/* Version 246 adds gameEvent_t.amount and the JASS context's eventAmount (snapshot v15): a queued damaged event keeps
 * the fraction of the damage it landed for GetEventDamage (#1663). */
/* Version 247 drops gleaderboard_s's label and value colours: LeaderboardSetLabelColor and LeaderboardSetValueColor
 * colour the rows the board has, as 1.29.2 does, so only each row's colour is kept. */
/* Version 248 adds unitOrders_t.build_paid: the pending build order took its cost when it was given, as 1.29.2
 * does, and gives it back if the worker never starts the site (#1704). Kept by the raw orders record. */
/* Version 249 adds research_t.started: the frame a research was queued or an in-place upgrade began, which gains
 * its first step on the tick after, so it ends exactly its time later as in 1.29.2 (#1720). Kept by the raw
 * component record. */
/* Version 250 grows gtexttag_s.text to 1024 bytes (MAX_TEXTTAG_TEXT), as long as a multiboard cell's value. */
/* Version 251 gives a morph_end thinker's freetime a meaning: the time of a timed Hero morph's turn back, after the
 * way back's EFFECT, or 0 before it (#1830). Kept by the raw edict record. */
/* Version 252 replaces locustMember_t.next_acquire_ms with roam: a locust picks its target at a roam point within Area
 * of the caster, as 1.29.2 does, instead of scanning on a timer (#1810). Kept by the raw component record. */
/* Version 253 reads a Bam2 status's data word as heroabilitystatus_t.pool, Anti-magic Shell's absorb pool as a
 * float, as 1.29.2 keeps it (#1829). Same bytes, new meaning. */
/* Version 254 adds goldMine_t.entered: the level time a worker went into the mine, which it leaves Agld's mining
 * duration later, in place of an ent->wait countdown that lost a frame by edict order (#1900). Kept by the raw
 * component record. */
/* Version 255 appends volcano_rock_launch and volcano_rock_land_wait: each Volcano rock is a thinker that leaves and
 * lands on its own clock, and the wave thinker no longer keeps DataD/DataE/DataF in damage, velocity and health
 * (#1833). */
/* Version 256 gives edict_t.unit_flags UNIT_FLAG_SPECIAL_EFFECT, set on G_SpawnModelEffect's art, which snapshots no
 * longer treat as Player 0's (#2138). Kept by the raw edict record. */
/* Version 257 lets clientCamera_t.target_mode hold CAMERA_TARGET_SELECTION, the player's own follow that ends with the
 * selection of a unit it does not control (#2201). Kept by the raw client record. */
/* Version 258 renames Sleep's grace status from BUst to BUsp, its BuffID's second buff, which alone is invulnerable
 * now (#2156); a saved BUst would load with no state. Kept by the raw status record. */
/* Version 259 grows unitOrder_t.order to UNIT_ORDER_NAME_SIZE 24, room for the 21-byte "ancestralspirittarget" (#1765).
 * Kept by the raw component record. */
/* Version 260 grows inventory_t to MAX_INVENTORY 12 slots and adds its size, OwwSetUnitInventorySize's slots on a
 * custom map (#2141). The slots keep their edict fixups; size rides in the raw pool record. */
/* Version 261 adds impaleLift_t.source, source_spawn_time and damage: Impale's damage waits in the victim's lift and
 * lands with it, as in 1.29.2 (#1811). */
/* Version 262 grows gameCacheUnit_t to MAX_INVENTORY slots and adds inv_size (#2214): a gamecache handle's bytes ride
 * in the JASS snapshot as a VM-owned payload. */
/* Version 263 persists Shadowmeld's Shm2 counter and completed fade in its raw pool record (#2039).
 * It also stores double-precision elapsed clock time and the natural-advance flag (#2347). */
/* Version 264 persists SetTimeOfDayScale's signed multiplier in level.timeofday (#2346). */
/* Version 265 gives hashtable strings a presence byte so saved nulls and empty strings remain distinct (#1910). */
/* Version 266 persists playerScript_t.removed_hero_tiers in each raw client record (#1928). */
/* Version 267 persists event_t.limit_order so immediate limit events keep their order after slot reuse and load. */
/* Version 268 persists whole-flush retirement in the hashtable schema and raw VM game cache payload (#1919). */
/* Version 269 gives unit_flags two bits for independently refreshed Hero regeneration during PauseUnit (#1692). */
/* Version 270 persists scripted music and UI group attenuations in each raw client record (#1983). */
/* Version 271 persists unitOrders_t.item_pickup_scripted for pending item pickups (#2029). */
/* Version 272 persists timed Devotion/Janggo activation and contact state, recipient expiry and ShowUnit ownership. */
/* Version 273 stores timer start order and negative timeouts (#1947). */
/* Version 274 records unassigned locals in JSVM snapshot version 16 (#1921). */
/* Version 275 preserves expired JASS group positions as null members (#1968). */
/* Version 276 retains the Dreadlord's pending Infernal and both lifetime serials (#1898). */
/* Version 277 stores when each worker reached a full Gold Mine (#2042). */
/* Version 278 stores JASS object ids and JSVM 17 retired identities (#1917). */
/* Version 279 stores unitState_t.death_deadline for the authored Death move (#1747). */
/* Version 280 retains the creation label for each catalog sound handle (#1962). */
/* Version 281 persists scripted ambient group attenuation in each raw client record (#1983). */
/* Version 282 retains the newest-first pickup order in each raw inventory record (#1652). */
/* Version 283 expands cargo_t.units from eight to ten saved edict references (#2433). */
/* Version 284 saves the entries drawn from each Hero type's name list. */
/* Version 285 restores private player AI programs and policy (#2541). */
/* Version 286 includes rounded weapon bonuses in the saved projectile damage (#2265). */
/* Version 287 saves suspended text tags and trigger counters and retirement. */
/* Version 288 saves script effect creation points and retired coordinates separately from visual edicts. */
/* Version 289 adds per-listener effect group gains. */
/* Version 290 retains contacts sampled by passive detectors. */
/* Version 291 registers the per-recipient channel damage callback. */
/* Version 292 preserves non-homing Missile Splash on the saved projectile. */
/* Version 293 stores unified consecutive script_id across all agent handles and JSVM 18 (#1917). */
/* Version 294 stores the handle number each player got on first use and JSVM 19 (#2897). */
/* Version 295 saves the ids groups sort units by (#2035). */
/* Version 296 grows the raw entity record by entityState_t.look_at (#2900). */
/* Version 297 saves what TownThreatened answers for (#2908). */
/* Version 298 saves the trip of each tree in a computer town's woodcutting list (#2725). */
/* Version 299 saves a Meat Wagon's plague cloud as a Plague Ward (#3024). */
/* Version 300 saves each Hero's place among the buttons and the places kept for own Heroes (#3046). */
/* Version 301 saves a corpse a script suspended and a laid Hero's corpse (#3074). */
/* Version 302 saves how a lightning bolt fades and which end of it is a launch point (#3165). */
/* Version 303 saves where the last look for units in range saw each unit (#3072). */
/* Version 304 saves the order in which areas were added to regions (#3071). */
/* Version 305 keeps a cooldown under the ability's own code, not its base's (#3128). */
/* Version 306 saves that a unit shows a script's clip, and the clips queued behind it (#3206). */
/* Version 307 saves whom a unit may be rescued by and when it looks next (#3175). */
/* Version 308 keeps 21 ability levels per unit, not a Hero's five alone (#3238). */
/* Version 309 saves what a walking building left on the ground (#3245). */
/* Version 310 adds edict_t.creep_camp: the camp a creep belongs to, whoever of it is left (#2267). */
/* Version 311 registers healing_wave_think and mana_burn_think: a bolt that has not landed (#3185). */
/* Version 312 adds the heldOrder_t pool: the order a stunned or paused unit holds for later (#3218). */
/* Version 313 adds the workCast_t pool and buildwork_t.self_given: a begun repair, load or unload (#3201). */
/* Version 314 registers corpse_drop_think in place of corpse_cargo_approach_think, whose walk is a cast's now (#3215). */
/* Version 315 adds unitState_t.attack_rate: the attack rate a running cooldown was set for (#3280). */
/* Version 316 saves a takeoff's hold (CAST_RISE), a burning Mana Flare's cast and a `stop` queued by its id (#3293). */
/* Version 317 registers cargo_leave_think: a unit on its way out of a hold (#3286). */
/* Version 318 adds cargo_t.muted: an Orc Burrow that lost its attack (#3311). */
/* Version 319 has a Divine Shield's ability and buff in its thinker's class_id and damage (#3315). */
/* Version 320 saves botCaptain_t's at, pace, target, full, called, fresh and engaged: a captain on its way (#2139). */
/* Version 321 has buildwork_t's gold_wait and lumber_wait, seconds to a repair's next payment, for what it owed (#3322). */
/* Version 322 adds unitState_t.form_type and form_autocast: the autocast a unit's other form has on (#3324). */
/* Version 323 has queued buildings without an indicator, which are not paid, and a queued Hold's id (#3328). */
/* Version 324 appends G_JassNumberSnapshot and keeps the handle number of every hashtable entry (#2897). */
/* Version 325 has what a hashtable holds in the script machine's snapshot, and from when it gives null for an object. */
/* Version 326 has botCaptain_t's foe, foe_born, foe_at, blow, turned and apart, for engaged: a captain's fight (#2139). */
/* Version 327 adds playerScript_t.tenths: what upkeep left of a player's gains beyond whole gold and lumber (#2139). */
/* Version 328 has TriggerRegisterDeathEvent's registrations as EVENT_WIDGET_DEATH; an older one hears no tree any more. */
/* Version 329 has item cooldowns under keys of their own (#3345) and spell missiles that carry their rank (#3182). */
/* Version 330 has bot_t.enemies, for enemy_base_target, _ready_time and _search_active: a computer's search (#2139). */
/* Version 331 has workCast_t.finished: a repair whose target was no building site as it began (#3274). */
/* Version 332 adds couple_t (#3079); a Mirror Image missile names its hidden image, a Graveyard's corpses their owner. */
/* Version 333 adds edict_t.camp_slot: a creep's place in its camp, whose first living creep leads it (#2139). */
/* Version 334 adds level.fires_out and counts a lit Immolation's steps from its lighting; marks name their wave (#3216). */
/* Version 335 has a Haunted or Entangled Mine's gold in its own count and adds mineOverlay_t.spent (#3338). */
/* Version 336 names each effect's model and point; a dying effect is still linked, to the unit of its point (#3133). */
/* Version 337 has a clock and a running help for each of ten aura families in timedAuraProvider_t and _Recipient_t (#3123). */
/* Version 338 adds playerScript_t.handicap_damage and gsound_t.speakerKey and dialogueKey. */
/* Version 339 adds saveHeader_t.edition: a single storage plays both, and a skirmish's map does not say which. */
/* Version 340 adds level.alt_minimap_icon and button_effects, EVENT_COMMAND_BUTTON_CLICK and the minimap icons' edicts. */
/* Version 341 adds camerasetup_t.local and player_t.viewlocal, a camera's local pitch, yaw and roll. */
/* Version 342 adds camerasetup_t.type, z_absolute and the depth of field, 3.0's camera fields, clientCamera_t.own, a
 * clock for each of them, and scriptEffect_t.turn. */
/* Version 343 adds level.hd_water, the settings of the Reforged graphics' water. */
/* Version 345 grows inventory_t by what a hero wears, its bag and its talents, and the passive modifiers to 60. */
/* Version 346 gives a buff a fifth modifier and adds the timers of the Forsaken Kingdom's hero spells. */
/* Version 347 adds the object fields a script changed, and whose ability a JASS `ability` is. */
/* Version 348 adds the ground a script painted. */
/* Version 349 adds the state of a Lua map script, whose functions go by numbers, and saves what And, Or and Not made.
 * Version 350 leaves the zeros out of larger records (save_pack.h).
 * Version 351 adds gsound_t.faceSet and faceLine. */
static uint32_t const save_version = 351;

#endif

#define SAVE_STREAM_BUFFER (1u << 20) // bytes; save files are several MB of field writes, so a large stdio buffer avoids per-4 KB syscalls
#define MAX_SAVE_GROUP_HANDLES 65536u // corrupt-save bound only; runtime group registry itself grows dynamically
#define MAX_SAVE_LEADERBOARDS 65536u // boards; corrupt-save bound only (26 KB each); the runtime registry grows
#define MAX_SAVE_TERRAIN_PATHS (1u << 22) // cells; corrupt-save bound only; a 480x480-tile map has 1920x1920 cells
#define UMOVE_RELOC_RANGE (64 << 20) // bytes; every umove_t is static data in libgame, so a valid offset from the anchor stays well inside one module image

/* F_MMOVE anchor: umove_t are file-scope statics, so a move survives a save as its address less this one's, as numbers:
 * GCC 15's sanitizer takes a pointer walked on from the anchor for a part of it, and reading the move for a read past
 * its end (#3117). Kept in initialized data beside the authored moves, not beyond large pool BSS. */
static umove_t umove_reloc = { .animation = "save anchor" };

#ifdef __EMSCRIPTEN__
_Static_assert(sizeof(umove_t *) == 4, "browser F_MMOVE stores a 32-bit offset in the pointer slot");
_Static_assert(sizeof(void (*)(edict_t *)) == 4, "browser F_CFUNCTION stores a 32-bit roster index");
#else
_Static_assert(sizeof(umove_t *) == 8, "F_MMOVE packs a relocation offset and a validation hash into the pointer field");
_Static_assert(sizeof(void (*)(edict_t *)) == 8, "F_CFUNCTION packs a roster index and a name hash into the pointer field");
#endif

typedef struct {
    cstring_t name;
    void *func;
} saveCFunction_t;

#define SAVE_CFUNCTION(fn) { .name = #fn, .func = (void *)(fn) }

/* The 1-based index is part of this save format. Bump the version when
 * changing roster indexes or names; incompatible saves are rejected.
 * idle/move/run/attack have no production assignments; they still use F_CFUNCTION so a later
 * assignment must be rostered here or WriteGame fails instead of writing an ASLR address. */
static saveCFunction_t const save_cfunctions[] = {
    SAVE_CFUNCTION(monster_think),
    SAVE_CFUNCTION(blight_mine_think),
    SAVE_CFUNCTION(G_FreeEdict),
    SAVE_CFUNCTION(G_EffectThink),
    SAVE_CFUNCTION(G_EffectValidateTarget),
    SAVE_CFUNCTION(blizzard_think),
    SAVE_CFUNCTION(flame_strike_tick),
    SAVE_CFUNCTION(siphon_mana_think),
    SAVE_CFUNCTION(unit_stand),
    SAVE_CFUNCTION(unit_birth),
    SAVE_CFUNCTION(unit_die),
    SAVE_CFUNCTION(tree_stand),
    SAVE_CFUNCTION(tree_birth),
    SAVE_CFUNCTION(tree_pain),
    SAVE_CFUNCTION(tree_die),
    SAVE_CFUNCTION(human_ability_think),
    SAVE_CFUNCTION(rain_of_fire_think),
    SAVE_CFUNCTION(starfall_think),
    SAVE_CFUNCTION(death_and_decay_think),
    SAVE_CFUNCTION(S_ChannelPulseThink),
    SAVE_CFUNCTION(tranquility_think),
    SAVE_CFUNCTION(earthquake_think),
    SAVE_CFUNCTION(whirlwind_think),
    SAVE_CFUNCTION(rain_of_chaos_think),
    SAVE_CFUNCTION(inferno_think),
    SAVE_CFUNCTION(volcano_think),
    SAVE_CFUNCTION(pocket_factory_think),
    SAVE_CFUNCTION(exhume_think),
    SAVE_CFUNCTION(stasis_trap_think),
    SAVE_CFUNCTION(dark_portal_think),
    SAVE_CFUNCTION(healing_spray_think),
    SAVE_CFUNCTION(cannibalize_think),
    SAVE_CFUNCTION(possession_two_think),
    SAVE_CFUNCTION(lsh_think),
    SAVE_CFUNCTION(far_sight_think),
    SAVE_CFUNCTION(chain_lightning_think),
    SAVE_CFUNCTION(mass_teleport_think),
    SAVE_CFUNCTION(divine_shield_think),
    SAVE_CFUNCTION(unsummon_think),
    /* New callbacks must only be appended: these indices are serialized. */
    SAVE_CFUNCTION(graveyard_think),
    SAVE_CFUNCTION(corpse_drop_think),
    SAVE_CFUNCTION(cannibalize_approach_think),
    SAVE_CFUNCTION(incinerate_explode_think),
    SAVE_CFUNCTION(monsoon_think),
    SAVE_CFUNCTION(S_SpellTargetApproachThink),
    SAVE_CFUNCTION(land_mine_think),
    SAVE_CFUNCTION(death_damage_aoe_think),
    SAVE_CFUNCTION(reincarnation_think),
    SAVE_CFUNCTION(acid_bomb_think),
    SAVE_CFUNCTION(morph_end),
    SAVE_CFUNCTION(sentinel_owl_think),
    SAVE_CFUNCTION(possession_projectile_death_think),
    SAVE_CFUNCTION(tornado_think),
    SAVE_CFUNCTION(carrion_wave_think),
    SAVE_CFUNCTION(shockwave_wave_think),
    SAVE_CFUNCTION(devour_think),
    SAVE_CFUNCTION(impale_wave_think),
    SAVE_CFUNCTION(locust_swarm_think),
    SAVE_CFUNCTION(locust_member_think),
    SAVE_CFUNCTION(rain_of_fire_burn_think),
    SAVE_CFUNCTION(stampede_channel_think),
    SAVE_CFUNCTION(stampede_beast_prethink),
    SAVE_CFUNCTION(stampede_blast_think),
    SAVE_CFUNCTION(tinker_rockets_think),
    SAVE_CFUNCTION(lava_spawn_split_think),
    SAVE_CFUNCTION(brewmaster_burn_think),
    SAVE_CFUNCTION(brewmaster_split_think),
    SAVE_CFUNCTION(S_ChannelThink),
    SAVE_CFUNCTION(damage_point_think),
    SAVE_CFUNCTION(voodoo_think),
    SAVE_CFUNCTION(mirror_image_think),
    SAVE_CFUNCTION(volcano_rock_launch),
    SAVE_CFUNCTION(volcano_rock_land_wait),
    SAVE_CFUNCTION(left_footprint_think),
    SAVE_CFUNCTION(healing_wave_think),
    SAVE_CFUNCTION(mana_burn_think),
    SAVE_CFUNCTION(cargo_leave_think),
    SAVE_CFUNCTION(charge_think),
    SAVE_CFUNCTION(cleave_think),
    SAVE_CFUNCTION(ram_think),
    SAVE_CFUNCTION(lantern_think),
};

static int SaveCFunctionIndex(void *func) {
    if (!func) return 0;
    FOR_LOOP(i, sizeof(save_cfunctions) / sizeof(save_cfunctions[0]))
        if (save_cfunctions[i].func == func) return (int)i + 1;
    return -1;
}

typedef struct {
    uint32_t magic, version, edict_size, num_edicts, max_clients;
    uint32_t script_identity, quests, groups, triggers, timers, events;
    PATHSTR map_path;
    /* The players as a lobby's rows (G_MultiplayerSaveRows) and the lobby's options, read without loading the game
     * by a multiplayer save's load lobby; lobby_size rejects a save written with another lobbySlot_t. */
    uint32_t lobby_size, lobby_options, lobby_count;
    lobbySlot_t lobby[MAX_PLAYERS];
    /* 0 Reign of Chaos, 1 The Frozen Throne: a single storage holds both, and the map alone does not say which. */
    uint32_t edition;
} saveHeader_t;

typedef struct { uint32_t checksum, commit; } saveFooter_t;

typedef enum {
    JASS_HANDLE_ENTITY,
    JASS_HANDLE_EFFECT,
    JASS_HANDLE_PLAYER,
    JASS_HANDLE_QUEST,
    JASS_HANDLE_QUESTITEM,
    JASS_HANDLE_EVENT,
    JASS_HANDLE_TRIGGER,
    JASS_HANDLE_GROUP,
    JASS_HANDLE_TIMER,
    JASS_HANDLE_TIMERDIALOG,
    JASS_HANDLE_DIALOG,
    JASS_HANDLE_BUTTON,
    JASS_HANDLE_LEADERBOARD,
    JASS_HANDLE_MULTIBOARD,
    JASS_HANDLE_MULTIBOARDITEM,
    JASS_HANDLE_TEXTTAG,
    JASS_HANDLE_HASHTABLE,
    JASS_HANDLE_WEATHER,
    JASS_HANDLE_LIGHTNING,
    JASS_HANDLE_REGION,
    JASS_HANDLE_BUTTON_EFFECT,
    JASS_HANDLE_TRIGGER_PART,
} jassHandleDomain_t;

static struct { cstring_t type; jassHandleDomain_t domain; } const jass_handle_domains[] = {
    { "unit", JASS_HANDLE_ENTITY },
    { "widget", JASS_HANDLE_ENTITY },
    { "destructable", JASS_HANDLE_ENTITY },
    { "item", JASS_HANDLE_ENTITY },
    { "effect", JASS_HANDLE_EFFECT },
    { "minimapicon", JASS_HANDLE_EFFECT },
    { "commandbuttoneffect", JASS_HANDLE_BUTTON_EFFECT },
    { "player", JASS_HANDLE_PLAYER },
    { "quest", JASS_HANDLE_QUEST },
    { "questitem", JASS_HANDLE_QUESTITEM },
    { "event", JASS_HANDLE_EVENT },
    { "trigger", JASS_HANDLE_TRIGGER },
    { "triggeraction", JASS_HANDLE_TRIGGER_PART },
    { "triggercondition", JASS_HANDLE_TRIGGER_PART },
    { "group", JASS_HANDLE_GROUP },
    { "timer", JASS_HANDLE_TIMER },
    { "timerdialog", JASS_HANDLE_TIMERDIALOG },
    { "dialog", JASS_HANDLE_DIALOG },
    { "button", JASS_HANDLE_BUTTON },
    { "leaderboard", JASS_HANDLE_LEADERBOARD },
    { "multiboard", JASS_HANDLE_MULTIBOARD },
    { "multiboarditem", JASS_HANDLE_MULTIBOARDITEM },
    { "texttag", JASS_HANDLE_TEXTTAG },
    { "hashtable", JASS_HANDLE_HASHTABLE },
    { "weathereffect", JASS_HANDLE_WEATHER },
    { "lightning", JASS_HANDLE_LIGHTNING },
    { "region", JASS_HANDLE_REGION },
};

static field_t const jass_dialog_fields[] = {
    TF(jassDialog_t, inuse, F_INT),
    TF(jassDialog_t, id, F_INT),
    TF(jassDialog_t, script_id, F_INT),
    TF(jassDialog_t, visible_players, F_INT),
    TF(jassDialog_t, message, F_INT),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const jass_dialog_button_fields[] = {
    TF(jassDialogButton_t, inuse, F_INT),
    TF(jassDialogButton_t, id, F_INT),
    TF(jassDialogButton_t, script_id, F_INT),
    TF(jassDialogButton_t, dialog_id, F_INT),
    TF(jassDialogButton_t, hotkey, F_INT),
    TF(jassDialogButton_t, quit, F_INT),
    TF(jassDialogButton_t, score_screen, F_INT),
    TF(jassDialogButton_t, text, F_INT),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const timer_dialog_fields[] = {
    F(gtimerdialog_s, timer, F_TIMER, 0, FIELD_NONE),
    F(gtimerdialog_s, inuse, F_INT),
    F(gtimerdialog_s, serial, F_INT),
    F(gtimerdialog_s, script_id, F_INT),
    F(gtimerdialog_s, title_set, F_INT),
    F(gtimerdialog_s, title_color_set, F_INT),
    F(gtimerdialog_s, time_color_set, F_INT),
    F(gtimerdialog_s, visible_clients, F_INT),
    F(gtimerdialog_s, title_color, F_INT),
    F(gtimerdialog_s, time_color, F_INT),
    F(gtimerdialog_s, title, F_INT),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const weather_fields[] = {
    TF(gweather_t, inuse, F_INT),
    TF(gweather_t, enabled, F_INT),
    TF(gweather_t, handle_id, F_INT),
    TF(gweather_t, effect_id, F_INT),
    TF(gweather_t, bounds, F_VECTOR),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const lightning_state_fields[] = {
    TF(lightningEffect_t, handle, F_INT),
    TF(lightningEffect_t, effect_id, F_INT),
    TF(lightningEffect_t, source, F_VECTOR),
    TF(lightningEffect_t, target, F_VECTOR),
    TF(lightningEffect_t, color, F_INT),
    TF(lightningEffect_t, start_time, F_INT),
    TF(lightningEffect_t, end_time, F_INT),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const lightning_fields[] = {
    TF(gLightning_t, inuse, F_INT),
    TF(gLightning_t, state, F_STRUCT, 1, lightning_state_fields),
    TF(gLightning_t, source_entity, F_EDICT, 0, FIELD_NONE),
    TF(gLightning_t, source_spawn_time, F_INT),
    TF(gLightning_t, target_entity, F_EDICT, 0, FIELD_NONE),
    TF(gLightning_t, target_spawn_time, F_INT),
    TF(gLightning_t, script_color, F_FLOAT),
    TF(gLightning_t, fade_ms, F_INT),
    TF(gLightning_t, launch, F_INT),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const save_event_fields[] = {
    F(gevent_s, type, F_INT),
    F(gevent_s, subject, F_EDICT, 0, FIELD_NONE),
    F(gevent_s, subject_spawn_time, F_INT),
    F(gevent_s, subject_spawn_tracked, F_INT),
    F(gevent_s, trigger, F_TRIGGER, 0, FIELD_NONE),
    F(gevent_s, timer, F_TIMER, 0, FIELD_NONE),
    F(gevent_s, filter, F_FUNCTION),
    F(gevent_s, region, F_REGION),
    F(gevent_s, dialog_id, F_INT),
    F(gevent_s, button_id, F_INT),
    F(gevent_s, range, F_FLOAT),
    F(gevent_s, state, F_INT),
    F(gevent_s, limitop, F_INT),
    F(gevent_s, limitval, F_FLOAT),
    F(gevent_s, limit_seen, F_FLOAT),
    F(gevent_s, variable, F_LSTRING),
    F(gevent_s, since, F_INT),
    F(gevent_s, limit_order, F_INT),
    F(gevent_s, inuse, F_INT),
    F(gevent_s, handle_generation, F_INT),
    F(gevent_s, script_id, F_INT),
    F(gevent_s, generation_exhausted, F_INT),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const box2_fields[] = {
    TF(box2_t, min, F_VECTOR), TF(box2_t, max, F_VECTOR),
    { NULL, 0, 0, 0, 0, 0 }
};

/* A region's areas follow its fields as a count and the list (F_REGION_REGISTRY). */
static field_t const region_area_fields[] = {
    TF(regionArea_t, box, F_STRUCT, 1, box2_fields), TF(regionArea_t, order, F_INT),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const region_fields[] = {
    F(gregion_s, inuse, F_INT),
    F(gregion_s, generation, F_INT), F(gregion_s, script_id, F_INT), F(gregion_s, exhausted, F_INT),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const save_game_event_fields[] = {
    F(gameevent_s, type, F_INT),
    F(gameevent_s, edict, F_EDICT, 0, FIELD_NONE),
    F(gameevent_s, edict_spawn_time, F_INT),
    F(gameevent_s, edict_spawn_tracked, F_INT),
    F(gameevent_s, source, F_EDICT, 0, FIELD_NONE),
    F(gameevent_s, source_spawn_time, F_INT),
    F(gameevent_s, source_spawn_tracked, F_INT),
    F(gameevent_s, sold_unit, F_EDICT, 0, FIELD_NONE),
    F(gameevent_s, sold_unit_spawn_time, F_INT),
    F(gameevent_s, value, F_INT),
    F(gameevent_s, amount, F_FLOAT),
    F(gameevent_s, point, F_VECTOR),
    F(gameevent_s, has_point, F_INT),
    F(gameevent_s, is_attack, F_INT),
    F(gameevent_s, responseTo, F_EVENT, 0, FIELD_NONE),
    F(gameevent_s, dialog_id, F_INT),
    F(gameevent_s, button_id, F_INT),
    F(gameevent_s, player, F_INT),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const trigger_fields[] = {
    F(gtrigger_s, disabled, F_INT),
    /* Direct calls can run disabled triggers. Retired slots must stay distinct until their reuse deadline. */
    F(gtrigger_s, destroyed, F_INT),
    F(gtrigger_s, destroyed_at, F_INT),
    F(gtrigger_s, eval_count, F_INT),
    F(gtrigger_s, exec_count, F_INT),
    F(gtrigger_s, script_id, F_INT),
    F(gtrigger_s, lifetime_serial, F_INT),
    F(gtrigger_s, actions, F_FUNCTION_LIST),
    F(gtrigger_s, conditions, F_FUNCTION_LIST),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const script_effect_fields[] = {
    TF(scriptEffect_t, entity, F_INT),
    TF(scriptEffect_t, serial, F_INT),
    TF(scriptEffect_t, script_id, F_INT),
    TF(scriptEffect_t, creation, F_VECTOR),
    TF(scriptEffect_t, last, F_VECTOR),
    TF(scriptEffect_t, turn, F_VECTOR),
    TF(scriptEffect_t, destroyed_at, F_INT),
    TF(scriptEffect_t, timer_order, F_INT),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const timer_fields[] = {
    F(gtimer_s, duration, F_INT),
    F(gtimer_s, remaining, F_INT),
    F(gtimer_s, start_order, F_INT),
    F(gtimer_s, negative_timeout, F_FLOAT),
    F(gtimer_s, generation, F_INT),
    F(gtimer_s, script_id, F_INT),
    F(gtimer_s, lifetime_serial, F_INT),
    F(gtimer_s, periodic, F_INT),
    F(gtimer_s, paused, F_INT),
    F(gtimer_s, running, F_INT),
    F(gtimer_s, handler, F_FUNCTION),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const leaderboard_item_fields[] = {
    F(gleaderboarditem_s, label, F_INT),
    F(gleaderboarditem_s, value, F_INT),
    F(gleaderboarditem_s, player, F_INT),
    F(gleaderboarditem_s, show_label, F_INT),
    F(gleaderboarditem_s, show_value, F_INT),
    F(gleaderboarditem_s, show_icon, F_INT),
    F(gleaderboarditem_s, label_color_set, F_INT),
    F(gleaderboarditem_s, value_color_set, F_INT),
    F(gleaderboarditem_s, label_color, F_INT),
    F(gleaderboarditem_s, value_color, F_INT),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const leaderboard_fields[] = {
    F(gleaderboard_s, inuse, F_INT),
    F(gleaderboard_s, script_id, F_INT),
    F(gleaderboard_s, displayed_clients, F_INT),
    F(gleaderboard_s, laid_out_clients, F_INT),
    F(gleaderboard_s, show_label, F_INT),
    F(gleaderboard_s, show_names, F_INT),
    F(gleaderboard_s, show_values, F_INT),
    F(gleaderboard_s, show_icons, F_INT),
    F(gleaderboard_s, size_by_item_count, F_INT),
    F(gleaderboard_s, item_count, F_INT),
    F(gleaderboard_s, label, F_INT),
    FC(gleaderboard_s, items, F_STRUCT, MAX_LEADERBOARD_ITEMS, leaderboard_item_fields, item_count),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const multiboard_cell_fields[] = {
    F(gmultiboardcell_s, value, F_INT),
    F(gmultiboardcell_s, icon, F_INT),
    F(gmultiboardcell_s, width, F_FLOAT),
    F(gmultiboardcell_s, show_value, F_INT),
    F(gmultiboardcell_s, show_icon, F_INT),
    F(gmultiboardcell_s, value_color_set, F_INT),
    F(gmultiboardcell_s, value_color, F_INT),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const multiboard_fields[] = {
    F(gmultiboard_s, inuse, F_INT),
    F(gmultiboard_s, serial, F_INT),
    F(gmultiboard_s, script_id, F_INT),
    F(gmultiboard_s, displayed_clients, F_INT),
    F(gmultiboard_s, laid_out_clients, F_INT),
    F(gmultiboard_s, minimized_clients, F_INT),
    F(gmultiboard_s, rows, F_INT),
    F(gmultiboard_s, cols, F_INT),
    F(gmultiboard_s, title, F_INT),
    F(gmultiboard_s, title_color, F_INT),
    FC(gmultiboard_s, cells, F_MULTIBOARD_CELLS, MAX_MULTIBOARD_CELLS, multiboard_cell_fields, cells_count),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const multiboard_item_fields[] = {
    F(gmultiboarditem_s, inuse, F_INT),
    F(gmultiboarditem_s, refs, F_INT),
    F(gmultiboarditem_s, script_id, F_INT),
    F(gmultiboarditem_s, board, F_INT),
    F(gmultiboarditem_s, row, F_INT),
    F(gmultiboarditem_s, col, F_INT),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const texttag_fields[] = {
    F(gtexttag_s, inuse, F_INT),
    F(gtexttag_s, has_text, F_INT),
    F(gtexttag_s, has_position, F_INT),
    F(gtexttag_s, visible_clients, F_INT),
    F(gtexttag_s, generation, F_INT),
    F(gtexttag_s, permanent, F_INT),
    F(gtexttag_s, suspended, F_INT),
    F(gtexttag_s, height, F_FLOAT),
    F(gtexttag_s, height_offset, F_FLOAT),
    F(gtexttag_s, x, F_FLOAT),
    F(gtexttag_s, y, F_FLOAT),
    F(gtexttag_s, xvel, F_FLOAT),
    F(gtexttag_s, yvel, F_FLOAT),
    F(gtexttag_s, age, F_FLOAT),
    F(gtexttag_s, lifespan, F_FLOAT),
    F(gtexttag_s, fadepoint, F_FLOAT),
    F(gtexttag_s, color, F_INT),
    F(gtexttag_s, unit, F_EDICT, 0, FIELD_NONE),
    F(gtexttag_s, text, F_INT),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const hashtable_fields[] = {
    F(ghashtable_s, inuse, F_INT),
    F(ghashtable_s, serial, F_INT),
    F(ghashtable_s, script_id, F_INT),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const questitem_fields[] = {
    F(gquestitem_s, description, F_LSTRING),
    F(gquestitem_s, script_id, F_INT),
    F(gquestitem_s, completed, F_INT),
    F(gquestitem_s, inuse, F_INT),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const quest_fields[] = {
    F(gquest_s, title, F_LSTRING),
    F(gquest_s, description, F_LSTRING),
    F(gquest_s, iconPath, F_LSTRING),
    F(gquest_s, script_id, F_INT),
    F(gquest_s, discovered, F_INT),
    F(gquest_s, required, F_INT),
    F(gquest_s, completed, F_INT),
    F(gquest_s, failed, F_INT),
    F(gquest_s, enabled, F_INT),
    F(gquest_s, inuse, F_INT),
    FC(gquest_s, items, F_STRUCT, MAX_QUESTITEMS, questitem_fields, num_items),
    { NULL, 0, 0, 0, 0, 0 }
};

static handle_t SaveEventSlot(uint32_t ordinal) { return G_QueuedEvent(ordinal); }

static fieldRing_t const game_event_ring = {
    save_game_event_fields,
    FOFS(level_locals, events.read) - (handle_t)NULL,
    FOFS(level_locals, events.write) - (handle_t)NULL,
    SaveEventSlot,
    G_ReserveEventQueue,
};

static field_t const start_slot_fields[] = {
    TF(startLocationSlot_t, location, F_INT),
    TF(startLocationSlot_t, priority, F_INT),
    { 0 }
};
static field_t const start_priority_fields[] = {
    FC(startLocationPriorities_s, slots, F_STRUCT, MAX_START_PRIO, start_slot_fields, count),
    { 0 }
};

static field_t const level_fields[] = {
    F(level_locals, setup.start_prio, F_STRUCT, MAX_PLAYERS, start_priority_fields),
    F(level_locals, setup.enemy_start_prio, F_STRUCT, MAX_PLAYERS, start_priority_fields),
    F(level_locals, setup.difficulty, F_INT),
    F(level_locals, setup.default_difficulty, F_INT),
    F(level_locals, setup.campaign_session, F_INT),
    F(level_locals, setup.map_flags, F_INT),
    F(level_locals, setup.direct_random, F_INT),
    F(level_locals, setup.random_value, F_INT),
    F(level_locals, setup.random_phase, F_INT),
    F(level_locals, alliances, F_INT),
    F(level_locals, framenum, F_INT),
    F(level_locals, time, F_INT),
    F(level_locals, fires_out, F_INT),
    F(level_locals, next_group_move_id, F_INT),
    F(level_locals, edict_serial, F_INT),
    F(level_locals, group_ids.last, F_INT),
    F(level_locals, group_ids.num_free, F_INT),
    FC(level_locals, group_ids.free, F_INT, GROUP_IDS_FREE_MAX, NULL, group_ids.num_free),
    F(level_locals, stock.item_slots, F_INT),
    F(level_locals, stock.unit_slots, F_INT),
    F(level_locals, timeofday.elapsed, F_FLOAT),
    F(level_locals, timeofday.pending, F_FLOAT),
    F(level_locals, timeofday.scale, F_FLOAT),
    F(level_locals, timeofday.pending_valid, F_INT),
    F(level_locals, timeofday.suspended, F_INT),
    F(level_locals, timeofday.advanced, F_INT),
    F(level_locals, timeofday.false_time.hour, F_INT),
    F(level_locals, timeofday.false_time.minute, F_INT),
    F(level_locals, timeofday.false_time.ticks_remaining, F_INT),
    F(level_locals, timeofday.false_time.active, F_INT),
    F(level_locals, timeofday.false_time.initialized, F_INT),
    F(level_locals, environment_fog.active.style, F_INT),
    F(level_locals, environment_fog.active.start, F_FLOAT),
    F(level_locals, environment_fog.active.end, F_FLOAT),
    F(level_locals, environment_fog.active.density, F_FLOAT),
    F(level_locals, environment_fog.active.color, F_VECTOR),
    F(level_locals, environment_fog.active.height.x, F_FLOAT),
    F(level_locals, environment_fog.active.height.y, F_FLOAT),
    F(level_locals, environment_fog.active.height.z, F_FLOAT),
    F(level_locals, environment_fog.active.height.w, F_FLOAT),
    F(level_locals, environment_fog.active.thin, F_FLOAT),
    F(level_locals, environment_fog.active.over_sky, F_INT),
    F(level_locals, environment_fog.defaults.style, F_INT),
    F(level_locals, environment_fog.defaults.start, F_FLOAT),
    F(level_locals, environment_fog.defaults.end, F_FLOAT),
    F(level_locals, environment_fog.defaults.density, F_FLOAT),
    F(level_locals, environment_fog.defaults.color, F_VECTOR),
    F(level_locals, environment_fog.defaults.height.x, F_FLOAT),
    F(level_locals, environment_fog.defaults.height.y, F_FLOAT),
    F(level_locals, environment_fog.defaults.height.z, F_FLOAT),
    F(level_locals, environment_fog.defaults.height.w, F_FLOAT),
    F(level_locals, environment_fog.defaults.thin, F_FLOAT),
    F(level_locals, environment_fog.defaults.over_sky, F_INT),
    F(level_locals, environment_fog.defaults_valid, F_INT),
    F(level_locals, water_base_color, F_INT),
    F(level_locals, hd_water, F_INT),
    F(level_locals, alt_minimap_icon, F_INT),
    F(level_locals, button_effects, F_INT),
    F(level_locals, camera_bounds, F_VECTOR),
    F(level_locals, started, F_INT),
    F(level_locals, scriptsConfigured, F_INT),
    F(level_locals, scriptsStarted, F_INT),
    F(level_locals, campaign_menu_race, F_INT),
    F(level_locals, pending_consumed_item_cleanup, F_INT),
    F(level_locals, waypoints.base, F_INT),
    F(level_locals, waypoints.cursor, F_INT),
    F(level_locals, waypoints.count, F_INT),
    F(level_locals, next_weather_id, F_INT),
    F(level_locals, weather_effects, F_STRUCT, MAX_WEATHER_EFFECTS, weather_fields),
    F(level_locals, next_lightning_id, F_INT),
    F(level_locals, next_image_id, F_INT),
    F(level_locals, next_ubersplat_id, F_INT),
    F(level_locals, lightning_effects, F_STRUCT, MAX_LIGHTNING_EFFECTS, lightning_fields),
    F(level_locals, quests, F_STRUCT, MAX_QUESTS, quest_fields),
    FC(level_locals, triggers, F_STRUCT, MAX_TRIGGERS, trigger_fields, num_triggers),
    F(level_locals, last_timer_start_order, F_INT),
    F(level_locals, last_jass_object_id, F_INT),
    F(level_locals, player_script_ids, F_INT),
    F(level_locals, num_effects, F_INT),
    FC(level_locals, effects, F_STRUCT, MAX_ENTITIES, script_effect_fields, num_effects),
    FC(level_locals, timers, F_STRUCT, MAX_TIMERS, timer_fields, num_timers),
    F(level_locals, timer_dialogs, F_STRUCT, MAX_TIMERDIALOGS, timer_dialog_fields),
    F(level_locals, dialog_count, F_INT),
    F(level_locals, dialog_button_count, F_INT),
    F(level_locals, dialogs, F_STRUCT, MAX_JASS_DIALOGS, jass_dialog_fields),
    F(level_locals, dialog_buttons, F_STRUCT, MAX_JASS_DIALOG_BUTTONS, jass_dialog_button_fields),
    FC(level_locals, leaderboards, F_LEADERBOARD_REGISTRY, MAX_SAVE_LEADERBOARDS, leaderboard_fields,
       leaderboards_count),
    F(level_locals, player_leaderboards, F_INT),
    F(level_locals, exposed, F_INT),
    F(level_locals, multiboards, F_STRUCT, MAX_MULTIBOARDS, multiboard_fields),
    F(level_locals, multiboard_suppressed_clients, F_INT),
    F(level_locals, team_resources_collapsed_clients, F_INT),
    F(level_locals, boards_below_timer_clients, F_INT),
    F(level_locals, board_serial, F_INT),
    F(level_locals, multiboard_items, F_STRUCT, MAX_MULTIBOARD_ITEMS, multiboard_item_fields),
    F(level_locals, texttags, F_STRUCT, MAX_TEXTTAGS, texttag_fields),
    F(level_locals, hashtables, F_STRUCT, MAX_HASHTABLES, hashtable_fields),
    FC(level_locals, regions, F_REGION_REGISTRY, MAX_REGIONS, region_fields, num_regions),
    F(level_locals, events.handlers, F_STRUCT, MAX_EVENTS, save_event_fields),
    FR(level_locals, events.queue, EVENT_QUEUE_LOAD_MAX, &game_event_ring),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const entity_state_fields[] = {
    TF(entityState_t, origin, F_VECTOR),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const unit_attack_fields[] = {
    TF(unitAttack_t, backswingPoint, F_FLOAT),
    TF(unitAttack_t, rangeBuffer, F_FLOAT),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const unit_info_fields[] = {
    TF(unitInfo_t, PropWindow, F_FLOAT),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const artillery_fields[] = {
    TF(artillery_t, attack_type, F_INT), TF(artillery_t, area_targets, F_INT),
    TF(artillery_t, targets_allowed, F_INT),
    TF(artillery_t, area_full, F_FLOAT), TF(artillery_t, area_medium, F_FLOAT),
    TF(artillery_t, area_small, F_FLOAT), TF(artillery_t, factor_medium, F_FLOAT),
    TF(artillery_t, factor_small, F_FLOAT),
    TF(artillery_t, spill_distance, F_FLOAT), TF(artillery_t, spill_radius, F_FLOAT),
    TF(artillery_t, damage_loss, F_FLOAT),
    TF(artillery_t, line_origin, F_VECTOR),
    TF(artillery_t, tree_attack_allowed, F_INT), TF(artillery_t, fixed_splash, F_INT),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const link_fields[] = {
    F(link_s, prev, F_IGNORE, 0, FIELD_RUNTIME),
    F(link_s, next, F_IGNORE, 0, FIELD_RUNTIME),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const construction_fields[] = {
    TF(construction_t, primary_builder, F_EDICT, 0, FIELD_NONE),
    TF(construction_t, worker, F_EDICT, 0, FIELD_NONE),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const rally_fields[] = {
    TF(rally_t, entity, F_EDICT, 0, FIELD_NONE),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const revival_fields[] = {
    TF(revival_t, producer, F_EDICT, 0, FIELD_NONE),
    TF(revival_t, queue_next, F_EDICT, 0, FIELD_NONE),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const sacrifice_fields[] = {
    TF(sacrifice_t, worker, F_EDICT, 0, FIELD_NONE),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const unsummon_fields[] = {
    TF(unsummon_t, target, F_EDICT, 0, FIELD_NONE),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const militia_fields[] = {
    TF(militia_t, partner, F_IGNORE, 0, FIELD_RUNTIME),
    TF(militia_t, partner_spawn_time, F_IGNORE, 0, FIELD_RUNTIME),
    TF(militia_t, returning, F_IGNORE, 0, FIELD_RUNTIME),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const goldmine_fields[] = {
    TF(goldMine_t, occupants, F_INT),
    TF(goldMine_t, mine, F_EDICT, 0, FIELD_NONE),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const mineoverlay_fields[] = {
    TF(mineOverlay_t, parent, F_EDICT, 0, FIELD_NONE),
    TF(mineOverlay_t, caster, F_EDICT, 0, FIELD_NONE),
    TF(mineOverlay_t, entangle_tree, F_EDICT, 0, FIELD_NONE),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const acolyte_mine_fields[] = {
    TF(acolyteMine_t, mine, F_EDICT, 0, FIELD_NONE),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const item_fields[] = {
    TF(item_t, carrier, F_EDICT, 0, FIELD_NONE),
    TF(item_t, pending_use_carrier, F_EDICT, 0, FIELD_NONE),
    TF(item_t, soul_target, F_EDICT, 0, FIELD_NONE),
    TF(item_t, pending_use_carrier_spawn_time, F_INT),
    TF(item_t, pending_use_slot, F_INT),
    TF(item_t, soul_target_spawn_time, F_INT),
    /* drop_id, user_data, item ownership, and death-drop overrides are
     * plain values retained by the raw edict record. */
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const destructable_fields[] = {
    TF(destructable_t, blighted, F_INT),
    TF(destructable_t, occluder_height, F_FLOAT),
    TF(destructable_t, alive_pathtex, F_IGNORE, 0, FIELD_RUNTIME),
    TF(destructable_t, death_pathtex, F_IGNORE, 0, FIELD_RUNTIME),
    TF(destructable_t, drop_sets, F_IGNORE, 0, FIELD_RUNTIME),
    TF(destructable_t, drop_sets_count, F_IGNORE, 0, FIELD_RUNTIME),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const cargo_fields[] = {
    TF(cargo_t, units, F_EDICT, MAX_CARGO, FIELD_NONE),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const abilities_fields[] = {
    TFC(edictAbilities_s, added, F_INT, MAX_ABILITIES, added_count),
    TFC(edictAbilities_s, removed, F_INT, MAX_ABILITIES, removed_count),
    TFC(edictAbilities_s, permanent, F_INT, MAX_ABILITIES, permanent_count),
    TFC(edictAbilities_s, off, F_INT, MAX_ABILITIES, off_count),
    TFC(edictAbilities_s, hidden, F_INT, MAX_ABILITIES, hidden_count),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const avatar_fields[] = {
    TF(avatar_t, level, F_INT),
    TF(avatar_t, armor, F_FLOAT),
    TF(avatar_t, health, F_FLOAT),
    TF(avatar_t, original_scale, F_FLOAT),
    TF(avatar_t, damage, F_INT),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const polymorph_fields[] = {
    TF(polymorph_t, ability, F_INT),
    TF(polymorph_t, buff, F_INT),
    TF(polymorph_t, form_type, F_INT),
    TF(polymorph_t, original_model, F_INT),
    TF(polymorph_t, original_scale, F_FLOAT),
    TF(polymorph_t, original_move_speed, F_FLOAT),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const raven_fields[] = {
    TF(raven_t, fly_height, F_FLOAT),
    TF(raven_t, rise_start, F_FLOAT),
    TF(raven_t, rise_duration, F_FLOAT),
    TF(raven_t, rise_state, F_INT),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const ensnare_fields[] = {
    TF(ensnare_t, adjust, F_FLOAT),
    TF(ensnare_t, height, F_FLOAT),
    TF(ensnare_t, start, F_INT),
    TF(ensnare_t, phase, F_INT),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const ancient_root_fields[] = {
    TF(ancientRoot_t, destination, F_VECTOR),
    TF(ancientRoot_t, approach_goal, F_EDICT, 0, FIELD_NONE),
    TF(ancientRoot_t, approach_goal_spawn_time, F_INT),
    TF(ancientRoot_t, mode, F_INT),
    TF(ancientRoot_t, ability, F_INT),
    TF(ancientRoot_t, unit_type, F_INT),
    TF(ancientRoot_t, rooted_defense_type, F_INT),
    TF(ancientRoot_t, transition_end_time, F_INT),
    TF(ancientRoot_t, mobile_collision, F_FLOAT),
    TF(ancientRoot_t, rooted_collision, F_FLOAT),
    TF(ancientRoot_t, has_mobile_collision, F_INT),
    TF(ancientRoot_t, has_rooted_collision, F_INT),
    TF(ancientRoot_t, rooted_turning, F_INT),
    TF(ancientRoot_t, approaching, F_INT),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const movement_fields[] = {
    TF(movement_t, group_last_effective_speed, F_IGNORE, 0, FIELD_RUNTIME),
    TF(movement_t, group_speed_checked_at, F_IGNORE, 0, FIELD_RUNTIME),
    TF(movement_t, group_speed_checked, F_IGNORE, 0, FIELD_RUNTIME),
    TF(movement_t, dynamic_retry_time, F_IGNORE, 0, FIELD_RUNTIME),
    TF(movement_t, dynamic_retry_valid, F_IGNORE, 0, FIELD_RUNTIME),
    TF(movement_t, route_resume_direction, F_IGNORE, 0, FIELD_RUNTIME),
    TF(movement_t, route_resume_goal_origin, F_IGNORE, 0, FIELD_RUNTIME),
    TF(movement_t, route_resume_goal, F_IGNORE, 0, FIELD_RUNTIME),
    TF(movement_t, route_resume_goal_spawn, F_IGNORE, 0, FIELD_RUNTIME),
    TF(movement_t, route_resume_time, F_IGNORE, 0, FIELD_RUNTIME),
    TF(movement_t, route_resume_revision, F_IGNORE, 0, FIELD_RUNTIME),
    TF(movement_t, route_resume_radius, F_IGNORE, 0, FIELD_RUNTIME),
    TF(movement_t, route_resume_flags, F_IGNORE, 0, FIELD_RUNTIME),
    TF(movement_t, route_resume_valid, F_IGNORE, 0, FIELD_RUNTIME),
    TF(movement_t, route_resume_active, F_IGNORE, 0, FIELD_RUNTIME),
    TF(movement_t, path_wait_active, F_IGNORE, 0, FIELD_RUNTIME),
    TF(movement_t, path_wait_start, F_IGNORE, 0, FIELD_RUNTIME),
    TF(movement_t, path_wait_goal_number, F_IGNORE, 0, FIELD_RUNTIME),
    TF(movement_t, path_wait_goal_spawn, F_IGNORE, 0, FIELD_RUNTIME),
    TF(movement_t, path_wait_origin, F_IGNORE, 0, FIELD_RUNTIME),
    /* These fields identify a route on a particular live path map, not a
     * persistent gameplay target. Recompute them after loading. */
    TF(movement_t, flow_fallback_target, F_IGNORE, 0, FIELD_RUNTIME),
    TF(movement_t, flow_fallback_approach, F_IGNORE, 0, FIELD_RUNTIME),
    TF(movement_t, flow_fallback_radius, F_IGNORE, 0, FIELD_RUNTIME),
    TF(movement_t, flow_fallback_time, F_IGNORE, 0, FIELD_RUNTIME),
    TF(movement_t, flow_fallback_goal, F_IGNORE, 0, FIELD_RUNTIME),
    TF(movement_t, flow_fallback_goal_spawn, F_IGNORE, 0, FIELD_RUNTIME),
    TF(movement_t, flow_fallback_revision, F_IGNORE, 0, FIELD_RUNTIME),
    TF(movement_t, flow_fallback_state, F_IGNORE, 0, FIELD_RUNTIME),
    TF(movement_t, nav_state, F_IGNORE, 0, FIELD_RUNTIME),
    TF(movement_t, path, F_IGNORE, 0, FIELD_RUNTIME),
    TF(movement_t, local_route, F_IGNORE, 0, FIELD_RUNTIME),
    TF(movement_t, path_request, F_IGNORE, 0, FIELD_RUNTIME),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const order_fields[] = {
    TF(unitOrders_t, build_project, F_INT),
    TF(unitOrders_t, build_preview, F_EDICT, 0, FIELD_NONE),
    TF(unitOrders_t, item_drop, F_EDICT, 0, FIELD_NONE),

    TF(unitOrders_t, waygate_target, F_EDICT, 0, FIELD_NONE),
    TF(unitOrders_t, waygate_goal, F_EDICT, 0, FIELD_NONE),
    TF(unitOrders_t, attackmove_waypoint, F_EDICT, 0, FIELD_NONE),
    TF(unitOrders_t, attackmove_origin, F_VECTOR),
    TF(unitOrders_t, attackmove_generation, F_INT),
    TF(unitOrders_t, patrol_a, F_EDICT, 0, FIELD_NONE),
    TF(unitOrders_t, patrol_b, F_EDICT, 0, FIELD_NONE),
    TF(unitOrders_t, patrol_target, F_EDICT, 0, FIELD_NONE),
    TF(unitOrders_t, patrol_resume_a, F_VECTOR),
    TF(unitOrders_t, patrol_resume_b, F_VECTOR),
    TF(unitOrders_t, patrol_resume_to_b, F_INT),
    TF(unitOrders_t, patrol_resume_pending, F_INT),
    TF(unitOrders_t, patrol_resume_owner_spawn, F_INT),
    TF(unitOrders_t, follow_target, F_EDICT, 0, FIELD_NONE),
    TF(unitOrders_t, follow_target_spawn_time, F_INT),
    TF(unitOrders_t, follow_gap, F_FLOAT),
    TF(unitOrders_t, follow_goal, F_VECTOR),
    TF(unitOrders_t, follow_since, F_INT),
    TF(unitOrders_t, failed_chase_target, F_EDICT, 0, FIELD_NONE),
    TF(unitOrders_t, failed_chase_target_spawn, F_INT),
    TF(unitOrders_t, failed_chase_retry_at, F_INT),
    TF(unitOrders_t, chase_unreachable_since, F_IGNORE, 0, FIELD_RUNTIME),

    TF(unitOrders_t, wisp_egress_tree, F_EDICT, 0, FIELD_NONE),
    TF(unitOrders_t, wisp_egress_tree_spawn_time, F_INT),
    TF(unitOrders_t, wisp_egress_target, F_VECTOR),
    TF(unitOrders_t, wisp_egress_active, F_INT),
    TF(unitOrders_t, wisp_egress_target_valid, F_INT),
    TF(unitOrders_t, holding_position, F_INT),
    TF(unitOrders_t, guard_position, F_VECTOR),
    TF(unitOrders_t, guard_state, F_INT),
    TF(unitOrders_t, creep_guard_origin, F_VECTOR),
    TF(unitOrders_t, creep_guard_last_hit_ms, F_INT),
    TF(unitOrders_t, creep_guard_outside_ms, F_INT),
    TF(unitOrders_t, creep_guard_return_retries, F_INT),
    TF(unitOrders_t, creep_guard_retry_at_ms, F_INT),
    TF(unitOrders_t, creep_guard_enabled, F_INT),
    TF(unitOrders_t, creep_guard_phase, F_INT),
    TF(unitOrders_t, explicit_allied_attack, F_INT),
    TF(unitOrders_t, cargo_unload_pending, F_INT),
    TF(unitOrders_t, cargo_unload_ability, F_INT),
    TF(unitOrders_t, cargo_unload_goal, F_EDICT, 0, FIELD_NONE),
    TF(unitOrders_t, cargo_unload_goal_spawn_time, F_INT),
    TF(unitOrders_t, resource_goal, F_EDICT, 0, FIELD_NONE),
    TF(unitOrders_t, resource_goal_spawn_time, F_INT),
    TF(unitOrders_t, resource_return_explicit, F_INT),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const route_fields[] = {
    TF(routeCache_t, shared_goal, F_EDICT, 0, FIELD_NONE),
    TF(routeCache_t, serial, F_INT),
    TF(routeCache_t, field, F_IGNORE, 0, FIELD_RUNTIME),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const wander_fields[] = {
    TF(wander_t, next_time, F_INT),
    TF(wander_t, random_state, F_INT),
    TF(wander_t, goal_generation, F_INT),
    TF(wander_t, waypoint_spawn_time, F_INT),
    TF(wander_t, goal, F_EDICT, 0, FIELD_NONE),
    TF(wander_t, waypoint, F_EDICT, 0, FIELD_NONE),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const edict_data_fields[] = {
    TF(edictData_s, UnitProfile, F_IGNORE, 0, FIELD_RUNTIME),
    TF(edictData_s, UnitBalance, F_IGNORE, 0, FIELD_RUNTIME),
    TF(edictData_s, UnitData, F_IGNORE, 0, FIELD_RUNTIME),
    TF(edictData_s, UnitUI, F_IGNORE, 0, FIELD_RUNTIME),
    TF(edictData_s, UnitWeapons, F_IGNORE, 0, FIELD_RUNTIME),
    TF(edictData_s, UnitAbilities, F_IGNORE, 0, FIELD_RUNTIME),
    TF(edictData_s, Doodads, F_IGNORE, 0, FIELD_RUNTIME),
    TF(edictData_s, ItemData, F_IGNORE, 0, FIELD_RUNTIME),
    TF(edictData_s, DestructableData, F_IGNORE, 0, FIELD_RUNTIME),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const client_menu_fields[] = {
    TF(clientMenu_s, build_project, F_IGNORE, 0, FIELD_RUNTIME),
    TF(clientMenu_s, on_entity_selected, F_IGNORE, 0, FIELD_RUNTIME),
    TF(clientMenu_s, on_location_selected, F_IGNORE, 0, FIELD_RUNTIME),
    TF(clientMenu_s, cmdbutton, F_IGNORE, 0, FIELD_RUNTIME),
    TF(clientMenu_s, refresh, F_IGNORE, 0, FIELD_RUNTIME),
    TF(clientMenu_s, supports_order_queue, F_IGNORE, 0, FIELD_RUNTIME),
    TF(clientMenu_s, order_queued, F_IGNORE, 0, FIELD_RUNTIME),
    TF(clientMenu_s, ground_click, F_IGNORE, 0, FIELD_RUNTIME),
    TF(clientMenu_s, order_queue_chained, F_IGNORE, 0, FIELD_RUNTIME),
    TF(clientMenu_s, ability_item, F_IGNORE, 0, FIELD_RUNTIME),
    TF(clientMenu_s, ability_item_spawn_time, F_IGNORE, 0, FIELD_RUNTIME),
    TF(clientMenu_s, dragged_item, F_IGNORE, 0, FIELD_RUNTIME),
    TF(clientMenu_s, dragged_item_spawn_time, F_IGNORE, 0, FIELD_RUNTIME),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const client_camera_fields[] = {
    TF(clientCamera_s, target_controller, F_IGNORE, 0, FIELD_RUNTIME),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const soultrap_fields[] = {
    TF(soulTrap_t, head, F_EDICT, 0, FIELD_NONE),
    TF(soulTrap_t, carrier, F_EDICT, 0, FIELD_NONE),
    TF(soulTrap_t, next, F_EDICT, 0, FIELD_NONE),
    TF(soulTrap_t, item, F_EDICT, 0, FIELD_NONE),
    TF(soulTrap_t, head_spawn_time, F_INT),
    TF(soulTrap_t, carrier_spawn_time, F_INT),
    TF(soulTrap_t, next_spawn_time, F_INT),
    TF(soulTrap_t, item_spawn_time, F_INT),
    TF(soulTrap_t, viewer, F_INT),
    TF(soulTrap_t, trapped_ability_added, F_INT),
    TF(soulTrap_t, possession_added, F_INT),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const sleep_fields[] = {
    TF(sleep_t, can_sleep, F_INT),
    TF(sleep_t, sleeping, F_INT),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const channel_fields[] = {
    TF(channel_t, source_item, F_EDICT, 0, FIELD_NONE),
    TF(channel_t, source_item_spawn_time, F_INT),
    TF(channel_t, code, F_INT),
    TF(channel_t, serial, F_INT),
    TF(channel_t, owner_spawn_time, F_INT),
    TF(channel_t, target_spawn_time, F_INT),
    TF(channel_t, origin, F_VECTOR),
    TF(channel_t, target, F_EDICT, 0, FIELD_NONE),
    TF(channel_t, point, F_VECTOR),
    TF(channel_t, has_point, F_INT),
    TF(channel_t, phase, F_INT),
    TF(channel_t, phase_end, F_INT),
    TF(channel_t, resume, F_MMOVE),
    TF(channel_t, resume_goal, F_EDICT, 0, FIELD_NONE),
    TF(channel_t, resume_goal_spawn_time, F_INT),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const carrion_wave_fields[] = {
    TF(carrionWave_t, caster_spawn_time, F_INT),
    TF(carrionWave_t, identity, F_INT),
    TF(carrionWave_t, ability, F_INT),
    TF(carrionWave_t, level, F_INT),
    TF(carrionWave_t, direction, F_VECTOR),
    TF(carrionWave_t, previous_position, F_VECTOR),
    TF(carrionWave_t, travel_distance, F_FLOAT),
    TF(carrionWave_t, travelled, F_FLOAT),
    TF(carrionWave_t, speed, F_FLOAT),
    TF(carrionWave_t, initial_width, F_FLOAT),
    TF(carrionWave_t, final_width, F_FLOAT),
    TF(carrionWave_t, damage_per_target, F_FLOAT),
    TF(carrionWave_t, remaining_damage, F_FLOAT),
    TF(carrionWave_t, capped, F_INT),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const impale_lift_fields[] = {
    TF(impaleLift_t, start_ms, F_INT),
    TF(impaleLift_t, end_ms, F_INT),
    TF(impaleLift_t, peak_height, F_FLOAT),
    TF(impaleLift_t, start_offset, F_FLOAT),
    TF(impaleLift_t, vulnerable, F_INT),
    TF(impaleLift_t, source, F_EDICT, 0, FIELD_NONE),
    TF(impaleLift_t, source_spawn_time, F_INT),
    TF(impaleLift_t, damage, F_FLOAT),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const impale_wave_fields[] = {
    TF(impaleWave_t, origin, F_VECTOR),
    TF(impaleWave_t, direction, F_VECTOR),
    TF(impaleWave_t, distance, F_FLOAT),
    TF(impaleWave_t, duration, F_FLOAT),
    TF(impaleWave_t, half_width, F_FLOAT),
    TF(impaleWave_t, damage, F_FLOAT),
    TF(impaleWave_t, previous_distance, F_FLOAT),
    TF(impaleWave_t, start_ms, F_INT),
    TF(impaleWave_t, caster_spawn_time, F_INT),
    TF(impaleWave_t, ability, F_INT),
    TF(impaleWave_t, level, F_INT),
    TF(impaleWave_t, uninterruptible, F_INT),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const locust_swarm_fields[] = {
    TF(locustSwarm_t, caster_spawn_time, F_INT),
    TF(locustSwarm_t, ability, F_INT),
    TF(locustSwarm_t, level, F_INT),
    TF(locustSwarm_t, start_ms, F_INT),
    TF(locustSwarm_t, end_ms, F_INT),
    TF(locustSwarm_t, next_release_ms, F_INT),
    TF(locustSwarm_t, release_interval_ms, F_INT),
    TF(locustSwarm_t, total, F_INT),
    TF(locustSwarm_t, released, F_INT),
    TF(locustSwarm_t, unit_id, F_INT),
    TF(locustSwarm_t, recall_deadline_ms, F_INT),
    TF(locustSwarm_t, area, F_FLOAT),
    TF(locustSwarm_t, target_cap, F_FLOAT),
    TF(locustSwarm_t, heal_factor, F_FLOAT),
    TF(locustSwarm_t, return_threshold, F_FLOAT),
    TF(locustSwarm_t, active, F_INT),
    TF(locustSwarm_t, recalling, F_INT),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const locust_member_fields[] = {
    TF(locustMember_t, controller, F_EDICT, 0, FIELD_NONE),
    TF(locustMember_t, controller_spawn_time, F_INT),
    TF(locustMember_t, target, F_EDICT, 0, FIELD_NONE),
    TF(locustMember_t, target_spawn_time, F_INT),
    TF(locustMember_t, state, F_INT),
    TF(locustMember_t, next_attack_ms, F_INT),
    TF(locustMember_t, release_index, F_INT),
    TF(locustMember_t, damage_credit, F_FLOAT),
    { NULL, 0, 0, 0, 0, 0 }
};

/* Status sources survive saves by entity index; all scalar payload/timing fields remain in the raw record. */
static field_t const status_fields[] = {
    TF(heroabilitystatus_t, instance_id, F_INT),
    TF(heroabilitystatus_t, stack_policy, F_INT),
    TF(heroabilitystatus_t, source, F_EDICT, 0, FIELD_NONE),
    { NULL, 0, 0, 0, 0, 0 }
};

/* Held bonuses are plain values: the alias that added each and its resolver descriptor. */
static field_t const passive_modifier_fields[] = {
    TF(unitPassiveModifier_t, code, F_INT),
    TF(unitPassiveModifier_t, mod.type, F_INT),
    TF(unitPassiveModifier_t, mod.family, F_INT),
    TF(unitPassiveModifier_t, mod.policy, F_INT),
    TF(unitPassiveModifier_t, mod.value, F_FLOAT),
    TF(unitPassiveModifier_t, mod.owner, F_INT),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const shop_stock_item_fields[] = {
    F(shopStockItem_s, id, F_INT),
    F(shopStockItem_s, current, F_INT),
    F(shopStockItem_s, maximum, F_INT),
    F(shopStockItem_s, delay_start, F_INT),
    F(shopStockItem_s, delay_end, F_INT),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const stock_fields[] = {
    F(stock_s, item_slots, F_INT),
    F(stock_s, unit_slots, F_INT),
    F(stock_s, items_initialized, F_INT),
    FC(stock_s, items, F_STRUCT, MAX_SHOP_STOCK, shop_stock_item_fields, item_count),
    F(stock_s, units_initialized, F_INT),
    FC(stock_s, units, F_STRUCT, MAX_SHOP_STOCK, shop_stock_item_fields, unit_count),
    { NULL, 0, 0, 0, 0, 0 }
};

/* Every persistent and process-owned edict field crossing the save boundary is represented here. */
static field_t const unit_state_fields[] = {
    TF(unitState_t, attack1, F_STRUCT, 1, unit_attack_fields),
    TF(unitState_t, attack2, F_STRUCT, 1, unit_attack_fields),
    TF(unitState_t, defense_type, F_INT),
    TF(unitState_t, armor_value, F_FLOAT),
    TF(unitState_t, permanent_armor_bonus, F_FLOAT),
    TF(unitState_t, temporary_armor_bonus, F_FLOAT),
    TF(unitState_t, permanent_health_bonus, F_FLOAT),
    TF(unitState_t, temporary_health_bonus, F_FLOAT),
    TF(unitState_t, temporary_mana_bonus, F_FLOAT),
    TF(unitState_t, health_regen_bonus, F_FLOAT),
    TF(unitState_t, pause_count, F_INT),
    TF(unitState_t, unpaused, F_INT),
    TF(unitState_t, autocast_scan, F_INT),
    TF(unitState_t, mana_regen_bonus, F_FLOAT),
    TF(unitState_t, proper_name, F_ANIMSTRING),
    TF(unitState_t, name, F_ANIMSTRING),

    TF(unitState_t, attack_cooldown_end_time, F_INT),
    TF(unitState_t, attack_backswing_end_time, F_INT),
    TF(unitState_t, attack_rate, F_FLOAT),
    TF(unitState_t, attack_target_spawn_time, F_INT),
    TF(unitState_t, death_deadline, F_INT),
    TF(unitState_t, war_club_ability, F_INT),
    TF(unitState_t, war_club_attacks_remaining, F_INT),
    TF(unitState_t, war_club_previous_image, F_INT),
    TF(unitState_t, weaps_on, F_INT),
    TF(unitState_t, arrow_cast, F_INT),
    TF(unitState_t, arrow_launched, F_INT),
    TF(unitState_t, arrow_order, F_INT),

    TF(unitState_t, score_level_xp, F_INT),
    TF(unitState_t, shortcut_alert_until, F_IGNORE, 0, FIELD_RUNTIME),
    TF(unitState_t, hero_order, F_INT),
    TF(unitState_t, walk_clip_speed, F_FLOAT),
    TF(unitState_t, statuses, F_STRUCT, MAX_UNIT_STATUSES, status_fields),
    /* Derived from the authoritative status records after loading. */
    TF(unitState_t, timed_status_update_mask, F_IGNORE, 0, FIELD_RUNTIME),
    TF(unitState_t, status_occupied_mask, F_IGNORE, 0, FIELD_RUNTIME),
    TF(unitState_t, overrides, F_STRUCT, 1, abilities_fields),
    TF(unitState_t, next_status_id, F_INT),
    TF(unitState_t, autocast, F_INT),
    TF(unitState_t, form_type, F_INT),
    TF(unitState_t, form_autocast, F_INT),
    TF(unitState_t, passive_count, F_INT),
    TF(unitState_t, passive, F_STRUCT, MAX_UNIT_PASSIVE_MODIFIERS, passive_modifier_fields),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const vision_fields[] = {
    TF(visibility_t, forced, F_INT),
    TF(visibility_t, shared, F_INT),
    TF(visibility_t, seen, F_INT),
    TF(visibility_t, reveal_until, F_INT),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const harvest_fields[] = {
    TF(harvest_t, gold, F_INT),
    TF(harvest_t, lumber, F_INT),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const inventory_fields[] = {
    TF(inventory_t, slots, F_EDICT, ITEM_PLACES, FIELD_NONE),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const missile_fields[] = {
    TF(attackMissile_t, attack_type, F_INT),
    TF(attackMissile_t, owner_spawn_time, F_INT),
    TF(attackMissile_t, arrow_ability, F_INT),
    TF(attackMissile_t, arrow_level, F_INT),
    TF(attackMissile_t, reflected, F_INT),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const sound_fields[] = {
    { NULL, 0, 0, 0, 0, 0 }
};

field_t edict_fields[] = {
    F(edict_s, summon_ability, F_INT),
    F(edict_s, phoenix_fire_next_ms, F_INT),
    F(edict_s, phoenix_hatch_ms, F_INT),
    F(edict_s, phoenix_owner_spawn_time, F_INT),
    F(edict_s, components, F_IGNORE, 0, FIELD_RUNTIME),
    F(edict_s, unit_state, F_IGNORE, 0, FIELD_RUNTIME),
    F(edict_s, sound, F_IGNORE, 0, FIELD_RUNTIME),
    F(edict_s, missile, F_IGNORE, 0, FIELD_RUNTIME),
    F(edict_s, inventory, F_IGNORE, 0, FIELD_RUNTIME),
    F(edict_s, harvest, F_IGNORE, 0, FIELD_RUNTIME),
    F(edict_s, vision, F_IGNORE, 0, FIELD_RUNTIME),
    F(edict_s, movement, F_IGNORE, 0, FIELD_RUNTIME),
    F(edict_s, route, F_IGNORE, 0, FIELD_RUNTIME),
    F(edict_s, wander, F_IGNORE, 0, FIELD_RUNTIME),

    F(edict_s, class_id, F_INT),
    F(edict_s, variation, F_INT),
    F(edict_s, skin, F_INT),
    F(edict_s, spawn_time, F_INT),
    F(edict_s, aura_effect_role, F_INT),
    F(edict_s, aiflags, F_INT),
    F(edict_s, unit_flags, F_INT),
    F(edict_s, damage, F_INT),
    F(edict_s, collision, F_FLOAT),
    F(edict_s, unitinfo, F_STRUCT, 1, unit_info_fields),
    F(edict_s, s, F_STRUCT, 1, entity_state_fields),
    F(edict_s, ground_next, F_EDICT, 0, FIELD_NONE),
    F(edict_s, orders, F_IGNORE, 0, FIELD_RUNTIME),
    F(edict_s, goalentity, F_EDICT, 0, FIELD_NONE),
    F(edict_s, combatentity, F_EDICT, 0, FIELD_NONE),
    F(edict_s, owner, F_EDICT, 0, FIELD_NONE),
    F(edict_s, build, F_EDICT, 0, FIELD_NONE),
    F(edict_s, client, F_IGNORE, 0, FIELD_RUNTIME),
    F(edict_s, pathtex, F_IGNORE, 0, FIELD_RUNTIME),
    F(edict_s, area, F_STRUCT, 1, link_fields),
    F(edict_s, animation_speed, F_FLOAT),
    F(edict_s, animation, F_IGNORE, 0, FIELD_RUNTIME),
    F(edict_s, animation_request, F_ANIMSTRING),
    F(edict_s, queued_animation, F_ANIMSTRING),
    F(edict_s, animation_props, F_ANIMSTRING),
    F(edict_s, currentmove, F_MMOVE),
    F(edict_s, stand, F_CFUNCTION),
    F(edict_s, birth, F_CFUNCTION),
    F(edict_s, prethink, F_CFUNCTION),
    F(edict_s, think, F_CFUNCTION),
    F(edict_s, die, F_CFUNCTION),
    F(edict_s, pain, F_CFUNCTION),
    F(edict_s, data, F_STRUCT, 1, edict_data_fields),
    { NULL, 0, 0, 0, 0, 0 }
};

static field_t const client_fields[] = {
    F(client_s, ps.name, F_IGNORE, 0, FIELD_RUNTIME),
    F(client_s, ps.texts, F_IGNORE, 0, FIELD_RUNTIME),
    F(client_s, mapplayer, F_IGNORE, 0, FIELD_RUNTIME),
    F(client_s, selection_dirty, F_IGNORE, 0, FIELD_RUNTIME),
    F(client_s, cursor_signal, F_IGNORE, 0, FIELD_RUNTIME),
    F(client_s, cursor_missing_reported, F_IGNORE, 0, FIELD_RUNTIME),
    F(client_s, shop_patron_refresh_ms, F_IGNORE, 0, FIELD_RUNTIME),
    /* Modal ownership is live client-window/session state. Persisting it from
     * an Esc-menu save can reload a client as paused without a live window. */
    F(client_s, modal_flags, F_IGNORE, 0, FIELD_RUNTIME),
    F(client_s, quest_dialog_open, F_IGNORE, 0, FIELD_RUNTIME),
    F(client_s, quest_until, F_IGNORE, 0, FIELD_RUNTIME),
    F(client_s, jass.disabled_abilities, F_IGNORE, 0, FIELD_RUNTIME),
    F(client_s, jass.disabled_ability_capacity, F_IGNORE, 0, FIELD_RUNTIME),
    F(client_s, menu, F_STRUCT, 1, client_menu_fields),
    F(client_s, camera, F_STRUCT, 1, client_camera_fields),
    F(client_s, rally_indicator, F_IGNORE, 0, FIELD_RUNTIME),
    F(client_s, shortcuts.vitals, F_IGNORE, 0, FIELD_RUNTIME),
    F(client_s, shortcuts.vital_count, F_IGNORE, 0, FIELD_RUNTIME),
    F(client_s, shortcuts.vital_sweep_cursor, F_IGNORE, 0, FIELD_RUNTIME),
    F(client_s, shortcuts.vital_sweep_frame, F_IGNORE, 0, FIELD_RUNTIME),
    { NULL, 0, 0, 0, 0, 0 }
};

static void ClearRuntimeFields(void *object, field_t const *fields, uint32_t flags) {
    for (field_t const *field = fields; field->name; field++) {
        uint32_t count = field->array_size ? field->array_size : 1;
        size_t size = field->array_size ? field->size / field->array_size : field->size;
        switch (field->type) {
        case F_STRUCT:
            FOR_LOOP(i, count) ClearRuntimeFields((uint8_t *)object + field->ofs + i * size, (field_t const *)field->flags, flags);
            break;
        case F_IGNORE:
            if (field->flags == flags) memset((uint8_t *)object + field->ofs, 0, field->size);
            break;
        default: break;
        }
    }
}

static bool SaveBytes(FILE *f, void const *data, size_t size) { return fwrite(data, 1, size, f) == size; }
static bool LoadBytes(FILE *f, void *data, size_t size) { return fread(data, 1, size, f) == size; }
static bool DisabledAbilityBytes(uint32_t count, size_t *size) {
    if (!size || (count && sizeof(uint32_t) > SIZE_MAX / (size_t)count)) return false;
    *size = (size_t)count * sizeof(uint32_t);
    return true;
}
static bool WriteJassBytes(void *context, void *data, uint32_t size) { return SaveBytes(context, data, size); }
static bool ReadJassBytes(void *context, void *data, uint32_t size) { return LoadBytes(context, data, size); }
static bool WriteMappedFields(FILE *f, field_t const *fields, uint8_t *base);
static bool ReadMappedFields(FILE *f, field_t const *fields, uint8_t *base);
static uint32_t ActiveEventCount(void);

static uint32_t SaveHash(uint32_t hash, void const *data, size_t size) {
    uint8_t const *bytes = data;
    while (size--) hash = (hash ^ *bytes++) * 16777619u;
    return hash;
}

/* Footer checksum: four independent 64-bit FNV-style lanes over native words. Saves are raw native
 * structs already, so native byte order costs no portability; the lanes keep multiplies pipelined. */
typedef struct { uint64_t lane[4]; } saveChecksum_t;

static void SaveChecksumInit(saveChecksum_t *sum) {
    FOR_LOOP(i, 4) sum->lane[i] = 0xcbf29ce484222325ull + i;
}

/* Callers feed whole buffers; only the final call may end on a partial 32-byte block. */
static void SaveChecksumUpdate(saveChecksum_t *sum, void const *data, size_t size) {
    uint8_t const *bytes = data;
    uint64_t word[4];
    for (; size >= sizeof(word); size -= sizeof(word), bytes += sizeof(word)) {
        memcpy(word, bytes, sizeof(word));
        FOR_LOOP(i, 4) sum->lane[i] = (sum->lane[i] ^ word[i]) * 0x100000001b3ull;
    }
    while (size--) sum->lane[0] = (sum->lane[0] ^ *bytes++) * 0x100000001b3ull;
}

static uint32_t SaveChecksumFinal(saveChecksum_t const *sum) {
    uint64_t hash = sum->lane[0];
    for (int i = 1; i < 4; i++) hash = (hash ^ sum->lane[i]) * 0x100000001b3ull;
    return (uint32_t)(hash ^ (hash >> 32));
}

/* A committed checksum rejects truncation and corruption before ReadGame mutates live state. */
static bool WriteFooter(FILE *f) {
    static uint8_t bytes[1u << 16]; // multiple of the 32-byte checksum block
    long payload;
    saveChecksum_t checksum;
    saveFooter_t footer;
    SaveChecksumInit(&checksum);
    if (fflush(f) || (payload = ftell(f)) < 0 || fseek(f, 0, SEEK_SET)) return false;
    while (payload > 0) {
        size_t size = MIN((size_t)payload, sizeof(bytes));
        if (fread(bytes, 1, size, f) != size) return false;
        SaveChecksumUpdate(&checksum, bytes, size); payload -= (long)size;
    }
    footer = (saveFooter_t){ SaveChecksumFinal(&checksum), save_commit };
    return fseek(f, 0, SEEK_END) == 0 && SaveBytes(f, &footer, sizeof(footer));
}

static bool ReadFooter(FILE *f) {
    static uint8_t bytes[1u << 16]; // multiple of the 32-byte checksum block
    long payload;
    saveChecksum_t checksum;
    saveFooter_t footer;
    SaveChecksumInit(&checksum);
    if (fseek(f, 0, SEEK_END) || (payload = ftell(f)) < (long)sizeof(footer)) return false;
    payload -= sizeof(footer);
    if (fseek(f, payload, SEEK_SET) || !LoadBytes(f, &footer, sizeof(footer)) || footer.commit != save_commit ||
        fseek(f, 0, SEEK_SET)) return false;
    for (long remaining = payload; remaining > 0;) {
        size_t size = MIN((size_t)remaining, sizeof(bytes));
        if (fread(bytes, 1, size, f) != size) return false;
        SaveChecksumUpdate(&checksum, bytes, size); remaining -= (long)size;
    }
    return SaveChecksumFinal(&checksum) == footer.checksum && fseek(f, 0, SEEK_SET) == 0;
}

/* The header of a whole save of this version, which names its map. */
static bool ReadSaveHeader(cstring_t filename, saveHeader_t *header) {
    FILE *f = fopen(filename, "rb");
    uint32_t magic, version;
    bool const ok = f && ReadFooter(f) && LoadBytes(f, &magic, sizeof(magic)) &&
                    LoadBytes(f, &version, sizeof(version)) && magic == save_magic && version == save_version &&
                    !fseek(f, 0, SEEK_SET) && LoadBytes(f, header, sizeof(*header)) &&
                    header->edict_size == sizeof(edict_t) && header->lobby_size == sizeof(lobbySlot_t) &&
                    header->lobby_count <= MAX_PLAYERS && header->map_path[0];
    if (!ok) fprintf(stderr, "WC3 LoadGame: invalid or incompatible save map header %s\n", filename);
    if (f) fclose(f);
    return ok;
}

/* Save files carry the canonical map path so the server can rebuild the map before restoring state. */
bool G_GetSaveMap(cstring_t filename, string_t map, uint32_t map_size) {
    saveHeader_t header;
    if (!map || !map_size || !ReadSaveHeader(filename, &header)) return false;
    strlcpy(map, header.map_path, map_size);
    return true;
}

int G_GetSaveEdition(cstring_t filename) {
    saveHeader_t header;
    return ReadSaveHeader(filename, &header) ? header.edition != 0 : -1;
}

/* A save's lobby: its map, options and saved players, for the load lobby of a multiplayer save. */
bool G_GetSaveLobby(cstring_t filename, saveLobby_t *out) {
    saveHeader_t header;
    if (!out || !ReadSaveHeader(filename, &header)) return false;
    memset(out, 0, sizeof(*out));
    strlcpy(out->map, header.map_path, sizeof(out->map));
    out->options = header.lobby_options, out->count = header.lobby_count;
    memcpy(out->slots, header.lobby, sizeof(header.lobby[0]) * header.lobby_count);
    return true;
}

void G_ClearSaveRegistries(void) {
    FOR_LOOP(i, level.num_triggers) {
        DELETE_LIST(gTriggerAction_t, level.triggers[i].actions, gi.MemFree);
        DELETE_LIST(gTriggerCondition_t, level.triggers[i].conditions, gi.MemFree);
    }
}

static bool RestoreRegistrySlots(uint32_t groups, uint32_t timers, uint32_t triggers, uint32_t events) {
    if (groups < level.num_groups || timers < level.num_timers || triggers < level.num_triggers ||
        groups > MAX_SAVE_GROUP_HANDLES || timers > MAX_TIMERS ||
        triggers > MAX_TRIGGERS || events > MAX_EVENTS)
        return false;
    if (!G_EnsureJassGroupSlots(groups)) return false;
    while (level.num_timers < timers) if (!G_AllocJassTimer()) return false;
    while (level.num_triggers < triggers) if (!G_AllocJassTrigger()) return false;
    /* Event slots are a fixed serialized table. Preserve holes and retired
     * registrations from the save instead of padding the live map registry. */
    return true;
}

/* VM state follows native domains so load-side handle relocation sees restored objects. */
static bool WriteJass(FILE *f) {
    uint8_t present = level.vm != NULL;
    jassSnapshot_t snapshot = { f, WriteJassBytes };
    return SaveBytes(f, &present, sizeof(present)) && (!present || jass_writesnapshot(level.vm, &snapshot));
}

static bool ReadJass(FILE *f) {
    uint8_t present;
    jassSnapshot_t snapshot = { f, ReadJassBytes };
    if (!LoadBytes(f, &present, sizeof(present)) || present > 1 || present != (level.vm != NULL)) {
        fprintf(stderr, "WC3 LoadGame: JASS VM lifecycle does not match save\n");
        return false;
    }
    return !present || jass_readsnapshot(level.vm, &snapshot);
}

static uint32_t ActiveQuestCount(void) {
    uint32_t count = 0;
    FOR_EACH_QUEST(quest) count++;
    return count;
}

static uint32_t ActiveEventCount(void) {
    uint32_t count = 0;
    FOR_EACH_EVENT(event) count++;
    return count;
}

static bool EventId(event_t *value, uint32_t *id) {
    if (!value) { *id = UINT32_MAX; return true; }
    if (value >= level.events.handlers && value < level.events.handlers + MAX_EVENTS) {
        *id = (uint32_t)(value - level.events.handlers); return value->inuse;
    }
    return false;
}

static event_t *EventById(uint32_t id) {
    return id < MAX_EVENTS && level.events.handlers[id].inuse ? &level.events.handlers[id] : NULL;
}

static bool TriggerIndex(trigger_t *value, uint32_t *id) {
    if (!value) { *id = UINT32_MAX; return true; }
    if (value < level.triggers || value >= level.triggers + level.num_triggers) return false;
    *id = (uint32_t)(value - level.triggers); return true;
}

static bool TimerIndex(gtimer_t *value, uint32_t *id) {
    if (!value) { *id = UINT32_MAX; return true; }
    if (value < level.timers || value >= level.timers + level.num_timers) return false;
    *id = (uint32_t)(value - level.timers); return true;
}

static uint32_t TriggerCodeCount(gTriggerAction_t const *list) {
    uint32_t n = 0;
    for (; list; list = list->next) n++;
    return n;
}

/* What a trigger, timer or event calls, by its name in saves (jass_savedname). */
static bool WriteFunction(FILE *f, jassFunc_t const *func) {
    string_t const name = func ? jass_savedname(level.vm, func) : NULL;
    bool const ok = (name || !func) && WriteString(f, name);
    if (name) jass_free(name);
    return ok;
}

static bool ReadFunction(FILE *f, jassFunc_t const **func) {
    string_t name = NULL;
    if (!ReadString(f, &name)) return false;
    *func = name ? jass_savedfunction(level.vm, name) : NULL;
    bool const ok = !name || *func;
    free(name);
    return ok;
}

static bool WriteTriggerCodeList(FILE *f, gTriggerAction_t const *list) {
    uint32_t n = TriggerCodeCount(list);
    if (!SaveBytes(f, &n, sizeof(n))) return false;
    for (; list; list = list->next)
        if (!WriteFunction(f, list->func) || !SaveBytes(f, &list->script_id, sizeof(list->script_id))) return false;
    return true;
}

static bool ReadTriggerCodeList(FILE *f, gTriggerAction_t **list) {
    uint32_t n;
    gTriggerAction_t **tail;
    if (!LoadBytes(f, &n, sizeof(n))) return false;
    DELETE_LIST(gTriggerAction_t, *list, gi.MemFree);
    *list = NULL;
    tail = list;
    FOR_LOOP(i, n) {
        gTriggerAction_t *item = gi.MemAlloc(sizeof(*item));
        /* The number is checked with all others, once the last one given is read too (G_SavedObjectIdsValid). */
        if (!item || !ReadFunction(f, &item->func) || !LoadBytes(f, &item->script_id, sizeof(item->script_id))) {
            if (item) gi.MemFree(item);
            return false;
        }
        *tail = item;
        tail = &item->next;
    }
    return true;
}

static bool JassHandleDomain(cstring_t type, jassHandleDomain_t *domain) {
    FOR_LOOP(i, sizeof(jass_handle_domains) / sizeof(*jass_handle_domains)) {
        if (!strcmp(type, jass_handle_domains[i].type)) { *domain = jass_handle_domains[i].domain; return true; }
    }
    return false;
}

static handle_t JassListHandle(jassHandleDomain_t domain, uint32_t id) {
    uint32_t index = 0;
    if (domain == JASS_HANDLE_QUEST) {
        if (id < MAX_QUESTS && level.quests[id].inuse) return &level.quests[id];
    } else if (domain == JASS_HANDLE_QUESTITEM) {
        FOR_EACH_QUEST(quest)
            FOR_EACH_QUESTITEM(quest, item) if (index++ == id) return item;
    } else if (domain == JASS_HANDLE_EVENT) {
        return EventById(id);
    } else if (domain == JASS_HANDLE_WEATHER) {
        if (id < MAX_WEATHER_EFFECTS && level.weather_effects[id].inuse) return &level.weather_effects[id];
    } else if (domain == JASS_HANDLE_LIGHTNING) {
        if (id < MAX_LIGHTNING_EFFECTS && level.lightning_effects[id].inuse) return &level.lightning_effects[id];
    } else if (domain == JASS_HANDLE_TRIGGER && id < level.num_triggers) return &level.triggers[id];
    else if (domain == JASS_HANDLE_TIMER && id < level.num_timers) return &level.timers[id];
    else if (domain == JASS_HANDLE_TIMERDIALOG && id < MAX_TIMERDIALOGS && level.timer_dialogs[id].inuse)
        return &level.timer_dialogs[id];
    else if (domain == JASS_HANDLE_LEADERBOARD && G_LeaderboardByIndex(id)) return G_LeaderboardByIndex(id);
    else if (domain == JASS_HANDLE_MULTIBOARD && id < MAX_MULTIBOARDS && level.multiboards[id].inuse)
        return &level.multiboards[id];
    else if (domain == JASS_HANDLE_MULTIBOARDITEM && id < MAX_MULTIBOARD_ITEMS && level.multiboard_items[id].inuse)
        return &level.multiboard_items[id];
    else if (domain == JASS_HANDLE_TEXTTAG && id < MAX_TEXTTAGS && level.texttags[id].inuse)
        return &level.texttags[id];
    else if (domain == JASS_HANDLE_HASHTABLE && id < MAX_HASHTABLES && level.hashtables[id].inuse)
        return &level.hashtables[id];
    return NULL;
}

/* A pointer to an object that is gone, in a slot G_TrimFreeSlots gave back: nobody, as the slot is not in the save. */
static bool SaveTrimmedSlot(edict_t const *value) {
    uintptr_t const at = (uintptr_t)value - (uintptr_t)g_edicts;
    return at >= sizeof(*g_edicts) * globals.num_edicts && at < sizeof(*g_edicts) * globals.max_edicts && !(at % sizeof(*g_edicts));
}

/* Native pointers cross the save boundary only through stable domain-specific indexes. */
static bool SaveEntityHandle(cstring_t type, edict_t *ent, uint32_t *id) {
    uintptr_t ptr = (uintptr_t)ent, base = (uintptr_t)g_edicts;
    if (ptr < base || ptr >= base + sizeof(*g_edicts) * globals.num_edicts || (ptr - base) % sizeof(*g_edicts)) {
        fprintf(stderr, "WC3 SaveGame: %s handle %p outside edict table [%p, %p)\n", type, (void *)ent,
            (void *)g_edicts, (void *)(g_edicts + globals.num_edicts));
        return false;
    }
    if (!ent->inuse || G_IsDeferredFree(ent)) {
        fprintf(stderr, "WC3 SaveGame: %s handle %p is unused edict %ld\n", type, (void *)ent, (long)(ent - g_edicts));
        return false;
    }
    *id = (uint32_t)(ent - g_edicts); return true;
}

bool G_SaveJassHandle(cstring_t type, handle_t value, uint32_t *id) {
    jassHandleDomain_t domain;
    uint32_t index = 0;
    if (!JassHandleDomain(type, &domain) || !value) return false;
    if (domain == JASS_HANDLE_EFFECT) return G_EffectHandleIndex(value, id);
    if (domain == JASS_HANDLE_BUTTON_EFFECT) return (*id = (uint32_t)((buttonEffect_t *)value - level.button_effects)) < MAX_BUTTON_EFFECTS;
    if (domain == JASS_HANDLE_TRIGGER_PART) return G_TriggerPartId(type, value, id);
    if (domain == JASS_HANDLE_ENTITY) return SaveEntityHandle(type, value, id);
    if (domain == JASS_HANDLE_PLAYER) {
        FOR_LOOP(i, game.max_clients) if (value == &game.clients[i].ps) { *id = i; return true; }
        return false;
    }
    if (domain == JASS_HANDLE_GROUP) {
        if (!G_JassGroupValid(value)) return false;
        return G_JassGroupIndex(value, id);
    }
    if (domain == JASS_HANDLE_TIMER) {
        return TimerIndex(value, id);
    }
    if (domain == JASS_HANDLE_DIALOG) {
        jassDialog_t *dialog = G_JassDialog(value);
        if (!dialog) return false;
        *id = dialog->id; return true;
    }
    if (domain == JASS_HANDLE_BUTTON) {
        jassDialogButton_t *button = G_JassDialogButton(value);
        if (!button) return false;
        *id = button->id; return true;
    }
    if (domain == JASS_HANDLE_TIMERDIALOG) {
        timerdialog_t *dialog = value;
        if (dialog < level.timer_dialogs || dialog >= level.timer_dialogs + MAX_TIMERDIALOGS || !dialog->inuse)
            return false;
        *id = (uint32_t)(dialog - level.timer_dialogs);
        return true;
    }
    if (domain == JASS_HANDLE_LEADERBOARD) {
        int32_t index = G_LeaderboardIndex(value);
        if (index < 0) return false;
        *id = (uint32_t)index;
        return true;
    }
    if (domain == JASS_HANDLE_MULTIBOARD) {
        multiboard_t *board = value;
        uintptr_t ptr = (uintptr_t)board, base = (uintptr_t)level.multiboards;
        size_t span = sizeof(level.multiboards);
        if (!board || ptr < base || ptr >= base + span ||
            (ptr - base) % sizeof(*board) != 0 || !board->inuse) return false;
        *id = (uint32_t)((ptr - base) / sizeof(*board));
        return true;
    }
    if (domain == JASS_HANDLE_MULTIBOARDITEM) {
        multiboardItem_t *item = value;
        uintptr_t ptr = (uintptr_t)item, base = (uintptr_t)level.multiboard_items;
        size_t span = sizeof(level.multiboard_items);
        if (!item || ptr < base || ptr >= base + span ||
            (ptr - base) % sizeof(*item) != 0 || !item->inuse) return false;
        *id = (uint32_t)((ptr - base) / sizeof(*item));
        return true;
    }
    if (domain == JASS_HANDLE_TEXTTAG) {
        texttag_t *tag = value;
        uintptr_t ptr = (uintptr_t)tag, base = (uintptr_t)level.texttags;
        size_t span = sizeof(level.texttags);
        if (!tag || ptr < base || ptr >= base + span ||
            (ptr - base) % sizeof(*tag) != 0 || !tag->inuse) return false;
        *id = (uint32_t)((ptr - base) / sizeof(*tag));
        return true;
    }
    if (domain == JASS_HANDLE_HASHTABLE) {
        if (!G_HashtableIndex(value, id)) return false;
        return true;
    }
    if (domain == JASS_HANDLE_WEATHER) {
        gweather_t *effect = value;
        if (effect < level.weather_effects || effect >= level.weather_effects + MAX_WEATHER_EFFECTS || !effect->inuse)
            return false;
        *id = (uint32_t)(effect - level.weather_effects);
        return true;
    }
    if (domain == JASS_HANDLE_LIGHTNING) {
        gLightning_t *effect = value;
        uintptr_t pointer = (uintptr_t)effect, base = (uintptr_t)level.lightning_effects;
        if (!effect || pointer < base || pointer >= base + sizeof(level.lightning_effects) ||
            (pointer - base) % sizeof(*effect) || !effect->inuse) return false;
        *id = (uint32_t)((pointer - base) / sizeof(*effect));
        return true;
    }
    if (domain == JASS_HANDLE_REGION) {
        region_t *region = G_RegionFromHandle(value);
        if (!region) return false;
        *id = (uint32_t)(region - level.regions);
        return true;
    }
    if (domain == JASS_HANDLE_QUEST) {
        if ((quest_t *)value >= level.quests && (quest_t *)value < level.quests + MAX_QUESTS && ((quest_t *)value)->inuse) {
            *id = (uint32_t)((quest_t *)value - level.quests); return true;
        }
        return false;
    }
    if (domain == JASS_HANDLE_QUESTITEM) {
        FOR_EACH_QUEST(quest)
            FOR_EACH_QUESTITEM(quest, item) { if (item == value) { *id = index; return true; } index++; }
        return false;
    }
    if (domain == JASS_HANDLE_EVENT) {
        event_t *event = G_EventFromHandle(value);
        return event && EventId(event, id);
    }
    return TriggerIndex(value, id);
}

handle_t G_LoadJassHandle(cstring_t type, uint32_t id) {
    jassHandleDomain_t domain;
    if (!JassHandleDomain(type, &domain)) return NULL;
    if (domain == JASS_HANDLE_EFFECT) return id < level.num_effects ? &level.effects[id] : NULL;
    if (domain == JASS_HANDLE_BUTTON_EFFECT) return id < MAX_BUTTON_EFFECTS ? &level.button_effects[id] : NULL;
    if (domain == JASS_HANDLE_TRIGGER_PART) return G_TriggerPartById(type, id);
    if (domain == JASS_HANDLE_ENTITY) return id < globals.num_edicts && g_edicts[id].inuse ? g_edicts + id : NULL;
    if (domain == JASS_HANDLE_PLAYER) return id < (uint32_t)game.max_clients ? &game.clients[id].ps : NULL;
    if (domain == JASS_HANDLE_GROUP) {
        ggroup_t *group = G_JassGroupByIndex(id);
        return group && group->inuse ? group : NULL;
    }
    if (domain == JASS_HANDLE_TIMER) return id < level.num_timers ? &level.timers[id] : NULL;
    if (domain == JASS_HANDLE_DIALOG) return G_JassDialogById(id);
    if (domain == JASS_HANDLE_BUTTON) return G_JassDialogButtonById(id);
    if (domain == JASS_HANDLE_TIMERDIALOG)
        return id < MAX_TIMERDIALOGS && level.timer_dialogs[id].inuse ? &level.timer_dialogs[id] : NULL;
    if (domain == JASS_HANDLE_LEADERBOARD) return G_LeaderboardByIndex(id);
    if (domain == JASS_HANDLE_MULTIBOARD)
        return id < MAX_MULTIBOARDS && level.multiboards[id].inuse ? &level.multiboards[id] : NULL;
    if (domain == JASS_HANDLE_MULTIBOARDITEM)
        return id < MAX_MULTIBOARD_ITEMS && level.multiboard_items[id].inuse ? &level.multiboard_items[id] : NULL;
    if (domain == JASS_HANDLE_TEXTTAG)
        return id < MAX_TEXTTAGS && level.texttags[id].inuse ? &level.texttags[id] : NULL;
    if (domain == JASS_HANDLE_HASHTABLE)
        return id < MAX_HASHTABLES && level.hashtables[id].inuse ? &level.hashtables[id] : NULL;
    if (domain == JASS_HANDLE_LIGHTNING)
        return id < MAX_LIGHTNING_EFFECTS && level.lightning_effects[id].inuse ? &level.lightning_effects[id] : NULL;
    if (domain == JASS_HANDLE_REGION)
        return G_RegionHandle(id);
    if (domain == JASS_HANDLE_EVENT) {
        event_t *event = EventById(id);
        return G_EventHandle(event);
    }
    return JassListHandle(domain, id);
}

static bool WriteField1(field_t const *field, uint8_t *base) {
    uint32_t count = field->count_ofs != UINT32_MAX ? *(uint32_t *)(base + field->count_ofs) :
        field->array_size ? field->array_size : 1;
    size_t size = field->array_size ? field->size / field->array_size : field->size;
    int index;

    if (field->count_ofs != UINT32_MAX && count > field->array_size) {
        fprintf(stderr, "WC3 SaveGame: field %s count %u exceeds %u\n", field->name, count, field->array_size); return false;
    }
    if (field->type == F_STRUCT) {
        FOR_LOOP(i, count) {
            for (field_t const *child = (field_t const *)field->flags; child->name; child++)
                if (!WriteField1(child, base + field->ofs + i * size)) return false;
        }
        return true;
    }
    if (!size || field->type == F_IGNORE) return true;
    FOR_LOOP(i, count) {
        void *p = base + field->ofs + i * size;
        switch (field->type) {
        case F_ANIMSTRING:
            *(cstring_t *)p = NULL; /* text follows the raw edict, never a process address */
            break;
        case F_EDICT: {
            edict_t *value = *(edict_t * *)p;
            if (SaveTrimmedSlot(value)) value = NULL;
            uintptr_t ptr = (uintptr_t)value, base = (uintptr_t)g_edicts;
            if (value && (ptr < base || ptr >= base + sizeof(*g_edicts) * globals.num_edicts ||
                (ptr - base) % sizeof(*g_edicts))) {
                fprintf(stderr, "WC3 SaveGame: field %s[%u] points outside g_edicts (%p)\n",
                    field->name, i, (void *)value);
                return false;
            }
            index = value ? (int)(value - g_edicts) : -1; *(int *)p = index; break;
        }
        case F_MMOVE: {
            umove_t const *move = *(umove_t *const *)p;
            memset(p, 0, size);
            if (!move) break;
#ifdef __EMSCRIPTEN__
            intptr_t offset = (intptr_t)(uintptr_t)move - (intptr_t)(uintptr_t)&umove_reloc;
            if (offset < -UMOVE_RELOC_RANGE || offset > UMOVE_RELOC_RANGE) {
                fprintf(stderr, "WC3 SaveGame: field %s[%u] move is outside the module relocation range\n", field->name, i);
                return false;
            }
            *(int32_t *)p = (int32_t)offset;
#else
            *(int *)p = (int)((intptr_t)(uintptr_t)move - (intptr_t)(uintptr_t)&umove_reloc);
            *(uint32_t *)((uint8_t *)p + 4) = SaveHash(0, move->animation, strlen(move->animation) + 1);
#endif
            break;
        }
        case F_CFUNCTION: {
            void *func = *(void **)p;
            int index = SaveCFunctionIndex(func);
            memset(p, 0, size);
            if (!func) break;
            if (index < 1) {
                fprintf(stderr, "WC3 SaveGame: field %s[%u] C callback %p is not in the save roster\n",
                    field->name, i, func);
                return false;
            }
            *(int *)p = index;
#ifndef __EMSCRIPTEN__
            *(uint32_t *)((uint8_t *)p + 4) = SaveHash(0, save_cfunctions[index - 1].name, strlen(save_cfunctions[index - 1].name) + 1);
#endif
            break;
        }
        default: break;
        }
    }
    return true;
}

/* Edict strings follow the fixed-size record on disk. Traverse nested field
 * schemas too, because WriteField1 clears every F_ANIMSTRING pointer in the
 * raw record before the corresponding text is written. */
static bool WriteFieldStrings(FILE *f, field_t const *field, uint8_t *base) {
    uint32_t count = field->count_ofs != UINT32_MAX ? *(uint32_t *)(base + field->count_ofs) :
        field->array_size ? field->array_size : 1;
    size_t size = field->array_size ? field->size / field->array_size : field->size;
    if (field->type == F_STRUCT) {
        FOR_LOOP(i, count) {
            for (field_t const *child = (field_t const *)field->flags; child->name; child++)
                if (!WriteFieldStrings(f, child, base + field->ofs + i * size)) return false;
        }
        return true;
    }
    if (field->type != F_ANIMSTRING) return true;
    FOR_LOOP(i, count)
        if (!WriteString(f, *(cstring_t *)(base + field->ofs + i * size))) return false;
    return true;
}

static bool ReadFieldStrings(FILE *f, field_t const *field, uint8_t *base) {
    uint32_t count = field->count_ofs != UINT32_MAX ? *(uint32_t *)(base + field->count_ofs) :
        field->array_size ? field->array_size : 1;
    size_t size = field->array_size ? field->size / field->array_size : field->size;
    if (field->type == F_STRUCT) {
        FOR_LOOP(i, count) {
            for (field_t const *child = (field_t const *)field->flags; child->name; child++)
                if (!ReadFieldStrings(f, child, base + field->ofs + i * size)) return false;
        }
        return true;
    }
    if (field->type != F_ANIMSTRING) return true;
    FOR_LOOP(i, count) {
        char *text = NULL;
        if (!ReadString(f, &text)) return false;
        *(cstring_t *)(base + field->ofs + i * size) = G_InternAnimationName(text);
        free(text);
    }
    return true;
}

/* Restore entity and client pointers after the raw edict block is read. */
static bool ReadField(FILE *f, field_t const *field, uint8_t *base) {
#ifndef __EMSCRIPTEN__
    (void)f; /* The native relocation hash is packed in the 64-bit pointer slot. */
#endif
    uint32_t count = field->count_ofs != UINT32_MAX ? *(uint32_t *)(base + field->count_ofs) :
        field->array_size ? field->array_size : 1;
    size_t size = field->array_size ? field->size / field->array_size : field->size;

    if (field->count_ofs != UINT32_MAX && count > field->array_size) {
        fprintf(stderr, "WC3 LoadGame: field %s count %u exceeds %u\n", field->name, count, field->array_size); return false;
    }
    if (field->type == F_STRUCT) {
        FOR_LOOP(i, count) {
            for (field_t const *child = (field_t const *)field->flags; child->name; child++)
                if (!ReadField(f, child, base + field->ofs + i * size)) return false;
        }
        return true;
    }
    if (!size || (field->type != F_EDICT && field->type != F_MMOVE && field->type != F_CFUNCTION)) return true;
    FOR_LOOP(i, count) {
        void *p = base + field->ofs + i * size;
        int index;
        memcpy(&index, p, sizeof(index));
        switch (field->type) {
        case F_EDICT:
            if (index < -1 || index >= globals.num_edicts) {
                fprintf(stderr, "WC3 LoadGame: field %s[%u] has invalid edict index %d\n", field->name, i, index);
                return false;
            }
            *(edict_t * *)p = index < 0 ? NULL : g_edicts + index;
            break;
        case F_MMOVE: {
#ifdef __EMSCRIPTEN__
            uint32_t hash;
            if (!LoadBytes(f, &hash, sizeof(hash))) return false;
#else
            uint32_t hash = *(uint32_t *)((uint8_t *)p + 4);
#endif
            umove_t *move = (umove_t *)((uintptr_t)&umove_reloc + (uintptr_t)(intptr_t)index);
            if (!index && !hash) { *(umove_t **)p = NULL; break; }
            /* Reject a save written by a different build before dereferencing the move. */
            if (index < -UMOVE_RELOC_RANGE || index > UMOVE_RELOC_RANGE || (uintptr_t)move % _Alignof(umove_t) ||
                !move->animation || SaveHash(0, move->animation, strlen(move->animation) + 1) != hash) {
                fprintf(stderr, "WC3 LoadGame: field %s[%u] move offset %d does not resolve in this build\n",
                    field->name, i, index);
                return false;
            }
            *(umove_t **)p = move;
            break;
        }
        case F_CFUNCTION: {
#ifdef __EMSCRIPTEN__
            uint32_t hash;
            if (!LoadBytes(f, &hash, sizeof(hash))) return false;
#else
            uint32_t hash = *(uint32_t *)((uint8_t *)p + 4);
#endif
            int nfunctions = (int)(sizeof(save_cfunctions) / sizeof(save_cfunctions[0]));
            if (!index && !hash) { *(void **)p = NULL; break; }
            if (index < 1 || index > nfunctions ||
                SaveHash(0, save_cfunctions[index - 1].name, strlen(save_cfunctions[index - 1].name) + 1) != hash) {
                fprintf(stderr, "WC3 LoadGame: field %s[%u] C callback index %d does not resolve in this build\n",
                    field->name, i, index);
                return false;
            }
            *(void **)p = save_cfunctions[index - 1].func;
            break;
        }
        default: break;
        }
    }
    return true;
}

/* Convert one schema pointer to its stable save-domain index without mutating the live object. */
static bool WriteMappedIndex(field_t const *field, void *ptr, int *index) {
    switch (field->type) {
    case F_EDICT:
    case F_ITEM: {
        edict_t *value = *(edict_t * *)ptr;
        if (SaveTrimmedSlot(value)) value = NULL;
        uintptr_t addr = (uintptr_t)value, base = (uintptr_t)g_edicts;
        if (value && (addr < base || addr >= base + sizeof(*g_edicts) * globals.num_edicts ||
            (addr - base) % sizeof(*g_edicts))) return false;
        *index = value ? (int)(value - g_edicts) : -1; return true;
    }
    case F_TRIGGER: {
        uint32_t id;
        if (!TriggerIndex(*(trigger_t * *)ptr, &id)) return false;
        *index = id == UINT32_MAX ? -1 : (int)id; return true;
    }
    case F_TIMER: {
        uint32_t id;
        if (!TimerIndex(*(gtimer_t * *)ptr, &id)) return false;
        *index = id == UINT32_MAX ? -1 : (int)id; return true;
    }
    case F_EVENT: {
        uint32_t id;
        if (!EventId(*(event_t * *)ptr, &id)) return false;
        *index = id == UINT32_MAX ? -1 : (int)id; return true;
    }
    default: return false;
    }
}

/* Resolve one schema index directly into the pointer domain declared by its field type. */
static bool ReadMappedIndex(field_t const *field, void *ptr, int index) {
    if (index < -1) return false;
    switch (field->type) {
    case F_EDICT:
    case F_ITEM:
        if (index >= (int)globals.max_edicts) return false;
        *(edict_t * *)ptr = index < 0 ? NULL : g_edicts + index; return true;
    case F_TRIGGER:
        if (index >= (int)level.num_triggers) return false;
        *(trigger_t * *)ptr = index < 0 ? NULL : &level.triggers[index]; return true;
    case F_TIMER:
        if (index >= (int)level.num_timers) return false;
        *(gtimer_t * *)ptr = index < 0 ? NULL : &level.timers[index]; return true;
    case F_EVENT: {
        event_t *event;
        if (index < 0) { *(event_t * *)ptr = NULL; return true; }
        event = EventById((uint32_t)index);
        if (!event) return false;
        *(event_t * *)ptr = event; return true;
    }
    default: return false;
    }
}

/* Serialize mapped records, converting pointer-domain fields to stable indexes from their field types. */
static bool WriteMappedFields(FILE *f, field_t const *fields, uint8_t *base) {
    for (; fields->name; fields++) {
        uint32_t count = fields->count_ofs != UINT32_MAX ? *(uint32_t *)(base + fields->count_ofs) :
            fields->array_size ? fields->array_size : 1;
        size_t size = fields->array_size ? fields->size / fields->array_size : fields->size;
        if (fields->count_ofs != UINT32_MAX && count > fields->array_size) return false;
        if (fields->count_ofs != UINT32_MAX && !SaveBytes(f, &count, sizeof(count))) return false;
        switch (fields->type) {
        case F_REGION_REGISTRY: {
            region_t const *regions = (region_t const *)(base + fields->ofs);
            FOR_LOOP(i, count) {
                uint32_t areas = ARRAY_COUNT(regions[i].areas);
                if (!WriteMappedFields(f, (field_t const *)fields->flags, (uint8_t *)(regions + i)) ||
                    !SaveBytes(f, &areas, sizeof(areas))) return false;
                FOR_LOOP(k, areas) if (!WriteMappedFields(f, region_area_fields, (uint8_t *)(regions[i].areas + k))) return false;
            }
            break;
        }
        case F_MULTIBOARD_CELLS:
            FOR_LOOP(i, count) if (!WriteMappedFields(f, (field_t const *)fields->flags,
                (uint8_t *)(*(struct gmultiboardcell_s **)(base + fields->ofs) + i))) return false;
            break;
        case F_LEADERBOARD_REGISTRY:
            FOR_LOOP(i, count) if (!WriteMappedFields(f, (field_t const *)fields->flags,
                (uint8_t *)(*(leaderboard_t ***)(base + fields->ofs))[i])) return false;
            break;
        case F_STRUCT:
            FOR_LOOP(i, count) if (!WriteMappedFields(f, (field_t const *)fields->flags, base + fields->ofs + i * size)) return false;
            break;
        case F_STRUCT_RING: {
            fieldRing_t const *ring = (fieldRing_t const *)fields->flags;
            uint32_t read = *(uint32_t *)(base + ring->read_ofs), write = *(uint32_t *)(base + ring->write_ofs);
            count = write - read;
            /* Registrations keep their absolute since ordinal, even when the queue is empty. */
            if (count > fields->array_size || !SaveBytes(f, &read, sizeof(read)) ||
                !SaveBytes(f, &count, sizeof(count))) return false;
            FOR_LOOP(i, count) if (!WriteMappedFields(f, ring->fields, ring->slot(read + i))) return false;
            break;
        }
        case F_FUNCTION_LIST:
            if (!WriteTriggerCodeList(f, *(gTriggerAction_t **)(base + fields->ofs))) return false;
            break;
        case F_FUNCTION:
            if (!WriteFunction(f, *(jassFunc_t const * *)(base + fields->ofs))) return false;
            break;
        case F_REGION: {
            region_t *region = *(region_t * *)(base + fields->ofs);
            uint32_t id = UINT32_MAX;
            if (region && !G_SaveJassHandle("region", region, &id)) {
                fprintf(stderr, "WC3 SaveGame: cannot resolve region field %s\n", fields->name); return false;
            }
            if (!SaveBytes(f, &id, sizeof(id))) return false;
            break;
        }
        case F_LSTRING:
        case F_GSTRING:
        case F_ANIMSTRING:
            if (!WriteString(f, *(cstring_t *)(base + fields->ofs))) return false;
            break;
        case F_EDICT:
        case F_ITEM:
        case F_TRIGGER:
        case F_TIMER:
        case F_EVENT:
            FOR_LOOP(i, count) {
                int index;
                if (!WriteMappedIndex(fields, base + fields->ofs + i * size, &index)) {
                    fprintf(stderr, "WC3 SaveGame: cannot resolve mapped field %s[%u]\n", fields->name, i); return false;
                }
                if (!SaveBytes(f, &index, sizeof(index))) return false;
            }
            break;
        default:
            if (!SaveField(f, base + fields->ofs, fields->size)) return false;
            break;
        }
    }
    return true;
}

/* Restore mapped records, resolving pointer-domain fields from stable indexes declared by their field types. */
static bool ReadMappedFields(FILE *f, field_t const *fields, uint8_t *base) {
    for (; fields->name; fields++) {
        uint32_t count = fields->array_size ? fields->array_size : 1;
        size_t size = fields->array_size ? fields->size / fields->array_size : fields->size;
        if (fields->count_ofs != UINT32_MAX) {
            if (!LoadBytes(f, &count, sizeof(count)) || count > fields->array_size) return false;
            /* The leaderboard registry frees its live boards by their live count, then counts the saved ones itself. */
            if (fields->type != F_LEADERBOARD_REGISTRY) *(uint32_t *)(base + fields->count_ofs) = count;
        }
        switch (fields->type) {
        case F_REGION_REGISTRY: {
            region_t *regions = (region_t *)(base + fields->ofs);
            field_t const *schema = (field_t const *)fields->flags;
            FOR_LOOP(i, fields->array_size) G_FreeRegionAreas(regions + i);
            memset(regions, 0, fields->size);
            FOR_LOOP(i, count) {
                uint32_t areas;
                if (!ReadMappedFields(f, schema, (uint8_t *)(regions + i)) || !LoadBytes(f, &areas, sizeof(areas)) ||
                    areas > MAX_REGION_AREAS || regions[i].generation > REGION_HANDLE_GENERATION_MAX ||
                    regions[i].inuse > 1 || regions[i].exhausted > 1)
                    return false;
                FOR_LOOP(k, areas) {
                    regionArea_t area = { 0 };
                    if (!ReadMappedFields(f, region_area_fields, (uint8_t *)&area)) return false;
                    G_RegionRestoreArea(regions + i, &area);
                }
            }
            break;
        }
        case F_MULTIBOARD_CELLS: {
            /* rows and cols precede the cells. The cells the map's own main() made are released and the board is
             * sized from the saved dimensions; an unused slot owns none. */
            multiboard_t *board = (multiboard_t *)base;
            uint32_t const rows = board->rows, cols = board->cols;
            if (*(uint8_t const *)&board->inuse > 1 || count != rows * cols ||
                (!board->inuse && (rows || cols))) return false;
            if (board->cells) gi.MemFree(board->cells);
            board->cells = NULL;
            board->rows = board->cols = ARRAY_COUNT(board->cells) = 0;
            if (!G_ResizeMultiboard(board, rows, cols)) return false;
            FOR_LOOP(i, count) if (!ReadMappedFields(f, (field_t const *)fields->flags,
                (uint8_t *)(board->cells + i))) return false;
            break;
        }
        case F_LEADERBOARD_REGISTRY:
            /* The boards SV_Map's run of main() made are replaced by the saved ones; ids follow the saved order. */
            G_ClearLeaderboardRegistry();
            if (!G_EnsureLeaderboards(count)) return false;
            FOR_LOOP(i, count) if (!ReadMappedFields(f, (field_t const *)fields->flags,
                (uint8_t *)level.leaderboards[i])) return false;
            break;
        case F_STRUCT:
            FOR_LOOP(i, count) if (!ReadMappedFields(f, (field_t const *)fields->flags, base + fields->ofs + i * size)) return false;
            break;
        case F_STRUCT_RING: {
            fieldRing_t const *ring = (fieldRing_t const *)fields->flags;
            uint32_t read;
            if (!LoadBytes(f, &read, sizeof(read)) || !LoadBytes(f, &count, sizeof(count)) ||
                count > fields->array_size || count > UINT32_MAX - read) return false;
            *(uint32_t *)(base + ring->read_ofs) = *(uint32_t *)(base + ring->write_ofs) = read;
            if (!ring->reserve(count)) return false;
            *(uint32_t *)(base + ring->write_ofs) = read + count;
            FOR_LOOP(i, count) if (!ReadMappedFields(f, ring->fields, ring->slot(read + i))) return false;
            break;
        }
        case F_FUNCTION_LIST:
            if (!ReadTriggerCodeList(f, (gTriggerAction_t **)(base + fields->ofs))) return false;
            break;
        case F_FUNCTION:
            if (!ReadFunction(f, (jassFunc_t const * *)(base + fields->ofs))) return false;
            break;
        case F_REGION: {
            uint32_t id;
            if (!LoadBytes(f, &id, sizeof(id))) return false;
            *(region_t * *)(base + fields->ofs) = id == UINT32_MAX ? NULL : G_LoadJassHandle("region", id);
            if (id != UINT32_MAX && !*(region_t * *)(base + fields->ofs)) return false;
            break;
        }
        case F_ANIMSTRING: {
            char *text = NULL;
            if (!ReadString(f, &text)) return false;
            *(cstring_t *)(base + fields->ofs) = G_InternAnimationName(text);
            free(text);
            break;
        }
        case F_LSTRING:
        case F_GSTRING:
            if (!ReadString(f, (string_t *)(base + fields->ofs))) return false;
            break;
        case F_EDICT:
        case F_ITEM:
        case F_TRIGGER:
        case F_TIMER:
        case F_EVENT:
            FOR_LOOP(i, count) {
                int index;
                if (!LoadBytes(f, &index, sizeof(index))) return false;
                if (!ReadMappedIndex(fields, base + fields->ofs + i * size, index)) {
                    fprintf(stderr, "WC3 LoadGame: invalid mapped field %s[%u] index=%d\n", fields->name, i, index); return false;
                }
            }
            break;
        default:
            if (!LoadField(f, base + fields->ofs, fields->size)) return false;
            break;
        }
    }
    return true;
}

static bool WriteGroups(FILE *f) {
    field_t member_field = { .type = F_EDICT };
    FOR_LOOP(i, level.num_groups) {
        ggroup_t *group = G_JassGroupByIndex(i);
        bool inuse;
        uint32_t count;
        if (!group) {
            fprintf(stderr, "WC3 SaveGame: failed at group %u\n", (unsigned)i);
            return false;
        }
        inuse = group->inuse;
        count = group->num_units;
        uint32_t const script_id = inuse ? group->script_id : 0;
        if (count > group->unit_capacity || (count && !group->units) ||
            !SaveBytes(f, &inuse, sizeof(inuse)) || !SaveBytes(f, &script_id, sizeof(script_id)) ||
            !SaveBytes(f, &count, sizeof(count))) {
            fprintf(stderr, "WC3 SaveGame: failed at group %u membership header\n", (unsigned)i);
            return false;
        }
        FOR_LOOP(j, count) {
            int index;
            edict_t *member = group->units[j];
            if (G_IsDeferredFree(member)) member = NULL; /* save at the removal's post-frame state */
            if (!WriteMappedIndex(&member_field, &member, &index) ||
                !SaveBytes(f, &index, sizeof(index))) {
                fprintf(stderr, "WC3 SaveGame: failed at group %u member %u\n", (unsigned)i, (unsigned)j);
                return false;
            }
        }
    }
    return true;
}

static bool ReadGroups(FILE *f, uint32_t count) {
    field_t member_field = { .type = F_EDICT };
    long const start = ftell(f);
    if (start < 0 || fseek(f, 0, SEEK_END)) return false;
    long const file_end = ftell(f);
    if (file_end < start || file_end - start < (long)sizeof(saveFooter_t) || fseek(f, start, SEEK_SET)) return false;
    long const payload_end = file_end - (long)sizeof(saveFooter_t);
    if (!G_EnsureJassGroupSlots(count)) return false;
    level.first_free_group = count;
    FOR_LOOP(i, count) {
        ggroup_t *group = G_JassGroupByIndex(i);
        bool inuse;
        uint32_t member_count, script_id;
        if (!group || !LoadBytes(f, &inuse, sizeof(inuse)) || !LoadBytes(f, &script_id, sizeof(script_id)) ||
            !LoadBytes(f, &member_count, sizeof(member_count))) {
            fprintf(stderr, "WC3 LoadGame: failed at group %u\n", (unsigned)i);
            return false;
        }
        /* Reused edicts can leave more expired positions than the number of edicts. Bound allocation by the
         * remaining payload, with division before comparison so the claimed count cannot overflow. */
        long const member_start = ftell(f);
        if ((!inuse && member_count) || member_start < 0 || member_start > payload_end ||
            (uint64_t)member_count > (uint64_t)(payload_end - member_start) / sizeof(int)) {
            fprintf(stderr, "WC3 LoadGame: invalid group %u member count %u\n", (unsigned)i, (unsigned)member_count);
            return false;
        }
        if (group->units) gi.MemFree(group->units);
        group->units = NULL;
        group->num_units = 0;
        group->unit_capacity = 0;
        group->inuse = inuse;
        if (script_id && (!inuse || !G_JassObjectIdValid(script_id))) return false;
        group->script_id = script_id;
        if (!G_EnsureJassGroupMembers(group, member_count)) return false;
        FOR_LOOP(j, member_count) {
            int index;
            if (!LoadBytes(f, &index, sizeof(index)) ||
                !ReadMappedIndex(&member_field, &group->units[j], index)) {
                fprintf(stderr, "WC3 LoadGame: invalid group %u member %u\n", (unsigned)i, (unsigned)j);
                return false;
            }
            group->num_units++;
        }
        group->handle_id = i;
        if (!group->inuse) {
            if (i < level.first_free_group) level.first_free_group = i;
        }
    }
    return true;
}

#ifdef __EMSCRIPTEN__
/* The native format packs these hashes in the high half of 64-bit pointer
 * slots. wasm32 cannot do that: append the hashes after each raw edict, in
 * edict_fields order, then consume them while resolving the 32-bit slots. */
static bool WriteWebRelocationHashes(FILE *f, edict_t const *ent) {
    for (field_t const *field = edict_fields; field->name; field++) {
        uint32_t hash = 0;
        if (field->type == F_MMOVE) {
            umove_t const *move = *(umove_t *const *)((uint8_t const *)ent + field->ofs);
            if (move) hash = SaveHash(0, move->animation, strlen(move->animation) + 1);
        } else if (field->type == F_CFUNCTION) {
            void *func = *(void *const *)((uint8_t const *)ent + field->ofs);
            int index = SaveCFunctionIndex(func);
            if (index < 0) return false;
            if (index) hash = SaveHash(0, save_cfunctions[index - 1].name,
                                       strlen(save_cfunctions[index - 1].name) + 1);
        } else continue;
        if (!SaveBytes(f, &hash, sizeof(hash))) return false;
    }
    return true;
}
#endif

static bool WriteEdict(FILE *f, edict_t const *ent) {
    edict_t temp = *ent;
    field_t const *field;

    ClearRuntimeFields(&temp, edict_fields, FIELD_RUNTIME);
    for (field = edict_fields; field->name; field++)
        if (!WriteField1(field, (uint8_t *)&temp)) return false;
    if (!SavePacked(f, &temp, sizeof(temp))) return false;
#ifdef __EMSCRIPTEN__
    if (!WriteWebRelocationHashes(f, ent)) return false;
#endif
    for (field = edict_fields; field->name; field++)
        if (!WriteFieldStrings(f, field, (uint8_t *)ent)) return false;
    return true;
}

static bool WriteClient(FILE *f, gameClient_t const *client) {
    gameClient_t *temp = malloc(sizeof(*temp));
    int target = client->camera.target_controller ? (int)(client->camera.target_controller - g_edicts) : -1;
    uint32_t const disabled_count = client->jass.disabled_ability_count;
    size_t disabled_bytes;
    bool ok = false;

    if (!temp) {
        fprintf(stderr, "WC3 SaveGame: unable to allocate client serialization buffer\n");
        return false;
    }
    *temp = *client;
    if (client->ps.stats[PLAYERSTATE_OBSERVER] && client->ps.client_ui_state == CLIENT_UI_GAME)
        temp->ps.uiflags &= ~TV_HIDE_HUD;

    /* Client pointers and callbacks are process-owned; text storage remains inline in GAMECLIENT. */
    ClearRuntimeFields(temp, client_fields, FIELD_RUNTIME);
    if (target < -1 || target >= (int)globals.max_edicts) goto done;
    if (!DisabledAbilityBytes(disabled_count, &disabled_bytes) ||
        (disabled_count && !client->jass.disabled_abilities)) {
        fprintf(stderr, "WC3 SaveGame: invalid disabled ability count %u\n", (unsigned)disabled_count);
        goto done;
    }
    if (!SavePacked(f, temp, sizeof(*temp)) || !SaveBytes(f, &target, sizeof(target)) ||
        !SaveBytes(f, &disabled_count, sizeof(disabled_count))) goto done;
    if (!disabled_count) { ok = true; goto done; }
    if (!SaveBytes(f, client->jass.disabled_abilities, disabled_bytes)) goto done;
    ok = true;
done:
    free(temp);
    return ok;
}

static bool ReadClient(FILE *f, gameClient_t *client, int *target) {
    gameClient_t *temp = malloc(sizeof(*temp));
    uint32_t *disabled_abilities = NULL;
    uint32_t disabled_count = 0;
    size_t disabled_bytes;
    bool ok = false;

    if (!temp) {
        fprintf(stderr, "WC3 LoadGame: unable to allocate client deserialization buffer\n");
        return false;
    }
    if (!LoadPacked(f, temp, sizeof(*temp)) || !LoadBytes(f, target, sizeof(*target)) ||
        !LoadBytes(f, &disabled_count, sizeof(disabled_count))) goto done;
    if (*target < -1 || *target >= (int)globals.max_edicts) goto done;
    if (!DisabledAbilityBytes(disabled_count, &disabled_bytes)) {
        fprintf(stderr, "WC3 LoadGame: invalid disabled ability count %u\n", (unsigned)disabled_count);
        goto done;
    }
    if (disabled_count) {
        disabled_abilities = malloc(disabled_bytes);
        if (!disabled_abilities || !LoadBytes(f, disabled_abilities, disabled_bytes)) {
            fprintf(stderr, "WC3 LoadGame: failed to read disabled ability list\n");
            goto done;
        }
    }

    G_ClearPlayerAbilityAvailability(client);
    G_ClearUnitShortcutVitals(client);
    *client = *temp;
    client->shortcuts.dirty = true; /* Rebuild runtime roster after load; no serialized pointer survives. */
    client->jass.disabled_abilities = disabled_abilities;
    client->jass.disabled_ability_count = disabled_count;
    client->jass.disabled_ability_capacity = disabled_count;
    client->ps.name = client->jass.name;
    FOR_LOOP(i, PLAYERTEXT_COUNT) client->ps.texts[i] = client->playerTextCursor[i] ?
        client->playerTextStorage[i][client->playerTextCursor[i] & PLAYER_TEXT_MASK] : NULL;
    client->mapplayer = level.mapinfo && client->ps.number < MAX_PLAYERS ? level.mapinfo->players + client->ps.number : NULL;
    client->menu.on_entity_selected = NULL; client->menu.on_location_selected = NULL;
    client->menu.cmdbutton = NULL; client->menu.refresh = NULL;
    client->menu.supports_order_queue = false;
    client->menu.order_queued = false;
    client->menu.order_queue_chained = false;
    client->menu.dragged_item = NULL; client->menu.dragged_item_spawn_time = 0;
    client->cursor_signal = false;
    client->ps.stats[UI_PLAYERSTAT_CURSOR_FLAGS] = 0;
    client->cursor_missing_reported = false;
    client->ps.stats[UI_PLAYERSTAT_CURSOR_INTERACTION] = 0;
    client->ps.stats[UI_PLAYERSTAT_CURSOR_IMAGE] = 0;
    client->camera.target_controller = NULL;
    client->rally_indicator = NULL;
    disabled_abilities = NULL; /* Ownership transferred to client. */
    ok = true;
done:
    free(disabled_abilities);
    free(temp);
    return ok;
}

static bool WriteBlight(FILE *f) {
    uint32_t const size = G_GetBlightStateSize();
    uint8_t *data = NULL;
    bool ok;

    if (!SaveBytes(f, &size, sizeof(size))) return false;
    if (!size) return true;
    data = gi.MemAlloc(size);
    if (!data) return false;
    ok = G_GetBlightState(data, size) && SaveBytes(f, data, size);
    gi.MemFree(data);
    return ok;
}

static bool ReadBlight(FILE *f) {
    uint32_t size, expected;
    uint8_t *data = NULL;
    bool ok;

    if (!LoadBytes(f, &size, sizeof(size))) return false;
    expected = G_GetBlightStateSize();
    if (size != expected) return false;
    if (!size) return true;
    data = gi.MemAlloc(size);
    if (!data) return false;
    ok = LoadBytes(f, data, size) && G_SetBlightState(data, size);
    gi.MemFree(data);
    return ok;
}

/* SetTerrainPathable's edited cells, as a count and that many records; G_SetTerrainPathEdits lays them over the
 * war3map.wpm the load just read, and LoadGame's CM_BakeStaticObstacles takes them in. */
static bool WriteTerrainPaths(FILE *f) {
    uint32_t const count = ARRAY_COUNT(level.terrain_paths);
    return SaveBytes(f, &count, sizeof(count)) &&
        (!count || SaveBytes(f, level.terrain_paths, count * sizeof(*level.terrain_paths)));
}

static bool ReadTerrainPaths(FILE *f) {
    terrainPathEdit_t *edits = NULL;
    uint32_t count;
    bool ok;
    if (!LoadBytes(f, &count, sizeof(count)) || count > MAX_SAVE_TERRAIN_PATHS) return false;
    if (count && !(edits = gi.MemAlloc(count * sizeof(*edits)))) return false;
    ok = (!count || LoadBytes(f, edits, count * sizeof(*edits))) && G_SetTerrainPathEdits(edits, count);
    if (edits) gi.MemFree(edits);
    return ok;
}

/* FOW exploration is map state. Current visibility is deliberately recomputed from
 * living revealers after load, while the explored plane survives the snapshot. */
static bool WriteFow(FILE *f) {
    uint32_t const width = level.fow.width;
    uint32_t const height = level.fow.height;
    if (!SaveBytes(f, &width, sizeof(width)) || !SaveBytes(f, &height, sizeof(height))) return false;
    if (!width || !height) return width == 0 && height == 0;
    if (width > UINT32_MAX / height) return false;
    FOR_LOOP(player, MAX_PLAYERS) {
        uint8_t const *explored = level.fow.players[player].explored;
        if (!explored || !SavePacked(f, explored, width * height)) return false;
    }
    return SaveBytes(f, level.fow.omniscience_until, sizeof(level.fow.omniscience_until));
}

/* A camp disc a player remembers after its creeps went is that player's knowledge: the units cannot rebuild it, so
 * it rides the save beside the explored ground (G_MinimapCampMemory, #1197). The other markers do not. */
static bool WriteCampMemory(FILE *f) {
    static campMemory_t camps[WC3_MINIMAP_MARKERS_MAX];
    uint32_t const count = G_MinimapCampMemory(camps);
    return SaveBytes(f, &count, sizeof(count)) && SaveBytes(f, camps, sizeof(camps[0]) * count);
}

static bool ReadCampMemory(FILE *f, campMemory_t *camps, uint32_t *count) {
    if (!LoadBytes(f, count, sizeof(*count))) return false;
    if (*count > WC3_MINIMAP_MARKERS_MAX) {
        fprintf(stderr, "WC3 LoadGame: %u remembered creep camps exceed %u\n", *count, WC3_MINIMAP_MARKERS_MAX);
        return false;
    }
    return LoadBytes(f, camps, sizeof(camps[0]) * *count);
}

static bool ReadFow(FILE *f) {
    uint32_t width, height;
    if (!LoadBytes(f, &width, sizeof(width)) || !LoadBytes(f, &height, sizeof(height))) return false;
    if (width != level.fow.width || height != level.fow.height ||
        ((width == 0) != (height == 0)) || (width && width > UINT32_MAX / height)) {
        fprintf(stderr, "WC3 LoadGame: FOW dimensions incompatible saved=%ux%u map=%ux%u\n",
                width, height, level.fow.width, level.fow.height);
        return false;
    }
    if (!width) return true;
    FOR_LOOP(player, MAX_PLAYERS) {
        fowPlayerGrid_t *grid = &level.fow.players[player];
        uint32_t const cells = width * height;
        if (!grid->explored || !grid->visible || !grid->prev_visible ||
            !grid->visible_rows || !grid->prev_visible_rows ||
            !grid->dirty_visible_rows || !grid->dirty_explored_rows ||
            !LoadPacked(f, grid->explored, cells)) return false;
        memset(grid->visible, 0, cells);
        memset(grid->prev_visible, 0, cells);
        memset(grid->visible_rows, 0, height);
        memset(grid->prev_visible_rows, 0, height);
        memset(grid->dirty_visible_rows, 1, height);
        memset(grid->dirty_explored_rows, 1, height);
#ifdef WC3_FOW_PACKED_MASK
        if (!grid->packed_explored || !grid->packed_visible) return false;
        memset(grid->packed_explored, 0, grid->packed_stride * height * sizeof(*grid->packed_explored));
        memset(grid->packed_visible, 0, grid->packed_stride * height * sizeof(*grid->packed_visible));
        FOR_LOOP(y, height) FOR_LOOP(x, width) {
            if (grid->explored[y * width + x])
                grid->packed_explored[y * grid->packed_stride + (x >> 4)] |= (uint16_t)(1u << (x & 15));
        }
#endif
    }
    return LoadBytes(f, level.fow.omniscience_until, sizeof(level.fow.omniscience_until));
}

static bool ReadEdict(FILE *f, edict_t *ent) {
    field_t const *field;

    if (!LoadPacked(f, ent, sizeof(*ent))) return false;
    ClearRuntimeFields(ent, edict_fields, FIELD_RUNTIME);
    for (field = edict_fields; field->name; field++)
        if (!ReadField(f, field, (uint8_t *)ent)) return false;
    for (field = edict_fields; field->name; field++)
        if (!ReadFieldStrings(f, field, (uint8_t *)ent)) return false;
    /* Table rows are process-owned; C callbacks already came back through F_CFUNCTION. */
    if (ent->class_id) {
        G_BindEntityData(ent);
        /* animation is a process-owned model pointer and is deliberately not serialized.
         * Re-resolve it from the persisted logical request plus per-unit animation tags. */
        if (ent->animation_request && *ent->animation_request)
            ent->animation = G_SavedUnitClip(ent);
    }
    return true;
}


static field_t const scalar_pool_fields[] = { { NULL, 0, 0, 0, 0, 0 } };
#define POOL_ALLOC(Name) static void *SaveAlloc##Name(void) { return G_Alloc##Name(); }
POOL_ALLOC(UnitState)
POOL_ALLOC(Sounds)
POOL_ALLOC(Missile)
POOL_ALLOC(Inventory)
POOL_ALLOC(Harvest)
POOL_ALLOC(Visibility)
POOL_ALLOC(Orders)
POOL_ALLOC(Movement)
POOL_ALLOC(Route)
POOL_ALLOC(Wander)

/* Direct pools keep their historical order; component pools follow in ID order, one per table row. */
savePool_t const save_pools[] = {
    { "orders", offsetof(edict_t, orders), sizeof(unitOrders_t), order_fields, SaveAllocOrders, MAX_ENTITIES },
    { "movement", offsetof(edict_t, movement), sizeof(movement_t), movement_fields, SaveAllocMovement, MAX_ENTITIES },
    { "route", offsetof(edict_t, route), sizeof(routeCache_t), route_fields, SaveAllocRoute, MAX_ENTITIES },
    { "wander", offsetof(edict_t, wander), sizeof(wander_t), wander_fields, SaveAllocWander, MAX_ENTITIES },
    { "unit_state", offsetof(edict_t, unit_state), sizeof(unitState_t), unit_state_fields, SaveAllocUnitState, MAX_ENTITIES },
    { "sound", offsetof(edict_t, sound), sizeof(unitSounds_t), sound_fields, SaveAllocSounds, MAX_ENTITIES },
    { "missile", offsetof(edict_t, missile), sizeof(attackMissile_t), missile_fields, SaveAllocMissile, MAX_ENTITIES },
    { "inventory", offsetof(edict_t, inventory), sizeof(inventory_t), inventory_fields, SaveAllocInventory, MAX_ENTITIES },
    { "harvest", offsetof(edict_t, harvest), sizeof(harvest_t), harvest_fields, SaveAllocHarvest, MAX_ENTITIES },
    { "vision", offsetof(edict_t, vision), sizeof(visibility_t), vision_fields, SaveAllocVisibility, MAX_ENTITIES },
#define SAVE_COMPONENT_POOL(id, ID, member, Name, type, cap, fields) \
    { #member, 0, sizeof(type), fields, NULL, cap, COMPONENT_##ID },
    G_COMPONENTS(SAVE_COMPONENT_POOL)
#undef SAVE_COMPONENT_POOL
};
uint32_t const save_pool_count = sizeof(save_pools) / sizeof(save_pools[0]);

/* Component rows allocate detached storage through the registry; direct rows use their typed pool. */
void *SavePoolAlloc(savePool_t const *pool) {
    return pool->component ? G_AllocDetachedComponent(pool->component) : pool->alloc();
}

void *SavePoolSlot(edict_t const *ent, savePool_t const *pool) {
    if (pool->component) return G_GetComponent(ent, pool->component);
    void *slot;
    memcpy(&slot, (uint8_t const *)ent + pool->offset, sizeof(slot));
    return slot;
}

/* Both restore and fixtures attach through the same owner contract. */
void AttachPoolSlot(edict_t *ent, savePool_t const *pool, void *slot) {
    if (pool->component) G_AttachComponent(ent, slot, pool->component);
    else memcpy((uint8_t *)ent + pool->offset, &slot, sizeof(slot));
}

bool WritePool(FILE *f, savePool_t const *pool) {
    uint32_t count = 0;
    void *temp = malloc(pool->size);
    if (!temp) return false;
    FOR_LOOP(i, globals.num_edicts)
        if (g_edicts[i].inuse && SavePoolSlot(g_edicts + i, pool)) count++;
    bool ok = SaveBytes(f, &count, sizeof(count));
    FOR_LOOP(i, globals.num_edicts) {
        void *slot = SavePoolSlot(g_edicts + i, pool);
        uint32_t index = i;
        if (!ok || !g_edicts[i].inuse || !slot) continue;
        memcpy(temp, slot, pool->size);
        /* The owner list link is process state for every component pool; the
         * payload tables only describe fixups and type-specific exclusions. */
        if (pool->component) ((component_t *)temp)->next = NULL;
        ClearRuntimeFields(temp, pool->fields, FIELD_RUNTIME);
        for (field_t const *field = pool->fields; ok && field->name; field++)
            ok = WriteField1(field, temp);
        ok = ok && SaveBytes(f, &index, sizeof(index)) && SavePacked(f, temp, pool->size);
        for (field_t const *field = pool->fields; ok && field->name; field++)
            ok = WriteFieldStrings(f, field, slot);
    }
    free(temp);
    return ok;
}

bool ReadPool(FILE *f, savePool_t const *pool) {
    uint32_t count;
    if (!LoadBytes(f, &count, sizeof(count)) || count >= pool->capacity || count > globals.num_edicts) return false;
    FOR_LOOP(n, count) {
        uint32_t index;
        if (!LoadBytes(f, &index, sizeof(index)) || index >= globals.num_edicts ||
            !g_edicts[index].inuse || SavePoolSlot(g_edicts + index, pool)) return false;
        void *slot = SavePoolAlloc(pool);
        if (!LoadPacked(f, slot, pool->size)) return false;
        if (pool->component) ((component_t *)slot)->next = NULL;
        ClearRuntimeFields(slot, pool->fields, FIELD_RUNTIME);
        for (field_t const *field = pool->fields; field->name; field++)
            if (!ReadField(f, field, slot)) return false;
        for (field_t const *field = pool->fields; field->name; field++)
            if (!ReadFieldStrings(f, field, slot)) return false;
        if (pool->component && ((component_t *)slot)->id != pool->component) return false;
        AttachPoolSlot(g_edicts + index, pool, slot);
    }
    return true;
}

static bool WritePools(FILE *f) {
    FOR_LOOP(i, sizeof(save_pools) / sizeof(save_pools[0])) {
        if (!WritePool(f, save_pools + i)) {
            fprintf(stderr, "WC3 SaveGame: failed at %s pool\n", save_pools[i].name);
            return false;
        }
    }
    return true;
}

static bool ReadPools(FILE *f) {
    G_PoolsReset();
    FOR_LOOP(i, sizeof(save_pools) / sizeof(save_pools[0])) {
        if (!ReadPool(f, save_pools + i)) {
            fprintf(stderr, "WC3 LoadGame: failed at %s pool\n", save_pools[i].name);
            /* Raw records may contain undecoded references; detach without gameplay callbacks. */
            G_PoolsReset();
            return false;
        }
    }
    return true;
}

/* Full-game saves are replace-on-commit. A failed serialization must never
 * truncate the previous good save. The temporary file is created in the same
 * directory so rename is atomic on supported POSIX filesystems. */
static FILE *G_OpenSaveTemporary(cstring_t filename, PATHSTR temporary) {
    FILE *f = NULL;
    if (!filename || !*filename) return NULL;
#ifdef _WIN32
    PATHSTR directory;
    cstring_t last_slash = strrchr(filename, '/');
    cstring_t last_backslash = strrchr(filename, '\\');
    cstring_t separator = !last_slash ? last_backslash :
                          !last_backslash ? last_slash :
                          last_slash > last_backslash ? last_slash : last_backslash;
    size_t length = separator ? (size_t)(separator - filename) : 0;
    if (length >= sizeof(directory)) return NULL;
    if (length) { memcpy(directory, filename, length); directory[length] = '\0'; }
    else strlcpy(directory, ".", sizeof(directory));
    if (!GetTempFileNameA(directory, "w3s", 0, temporary)) return NULL;
    f = fopen(temporary, "w+b");
    if (!f) DeleteFileA(temporary);
#else
    if (snprintf(temporary, MAX_PATHLEN, "%s.tmpXXXXXX", filename) >= MAX_PATHLEN) return NULL;
    int fd = mkstemp(temporary);
    if (fd < 0) return NULL;
    f = fdopen(fd, "w+b");
    if (!f) { close(fd); remove(temporary); }
#endif
    return f;
}

bool WriteGame(cstring_t filename) {
    /* The markers as the next frame would make them from the units saved here, so a camp cleared in this frame is
     * remembered in the save; it may spawn or free marker edicts, so it runs before the header counts them. */
    G_RunMinimapMarkers();
    PATHSTR temporary = { 0 };
    FILE *f = NULL;
    saveHeader_t header = {
        .magic = save_magic, .version = save_version, .edict_size = sizeof(edict_t), .num_edicts = globals.num_edicts,
        .max_clients = game.max_clients, .script_identity = level.vm ? jass_programidentity(level.vm) : 0,
        .quests = ActiveQuestCount(), .groups = level.num_groups, .triggers = level.num_triggers, .timers = level.num_timers,
        .events = ActiveEventCount()
    };
    strlcpy(header.map_path, level.map_path, sizeof(header.map_path));
    header.lobby_size = sizeof(lobbySlot_t), header.lobby_count = G_MultiplayerSaveRows(header.lobby);
    header.lobby_options = level.mapinfo ? level.mapinfo->lobbyOptions : 0;
    header.edition = atoi(gi.CvarString("fs_expansion", "0")) != 0;

    if (level.num_groups > MAX_SAVE_GROUP_HANDLES) {
        fprintf(stderr, "WC3 SaveGame: group handle count %u exceeds save safety bound %u\n",
                (unsigned)level.num_groups, (unsigned)MAX_SAVE_GROUP_HANDLES);
        return false;
    }
    bool ok = false;
    f = G_OpenSaveTemporary(filename, temporary);
    if (!f) { fprintf(stderr, "WC3 SaveGame: cannot open %s\n", filename); return false; }
    setvbuf(f, NULL, _IOFBF, SAVE_STREAM_BUFFER);
    if (!SaveBytes(f, &header, sizeof(header))) { fprintf(stderr, "WC3 SaveGame: failed at header\n"); goto done; }
    if (!WriteMappedFields(f, level_fields, (uint8_t *)&level)) {
        fprintf(stderr, "WC3 SaveGame: failed at level fields\n"); goto done;
    }
    if (!WriteBlight(f)) { fprintf(stderr, "WC3 SaveGame: failed at blight state\n"); goto done; }
    if (!WriteTerrainPaths(f)) { fprintf(stderr, "WC3 SaveGame: failed at terrain pathing edits\n"); goto done; }
    if (!WriteFow(f)) { fprintf(stderr, "WC3 SaveGame: failed at FOW exploration state\n"); goto done; }
    if (!WriteCampMemory(f)) { fprintf(stderr, "WC3 SaveGame: failed at remembered creep camps\n"); goto done; }
    if (!G_WriteIssuedOrders(f, globals.num_edicts)) { fprintf(stderr, "WC3 SaveGame: failed at issued orders\n"); goto done; }
    if (!WriteGroups(f)) goto done;
    FOR_LOOP(i, game.max_clients) {
        if (!WriteClient(f, game.clients + i)) { fprintf(stderr, "WC3 SaveGame: failed at client %d\n", i); goto done; }
    }
    FOR_LOOP(i, globals.num_edicts) {
        /* Minimap markers are derived from the units each frame: the save stores the slot as free and the first
         * frame after the load builds them again. Remembered camp discs went into WriteCampMemory instead. */
        bool used = g_edicts[i].inuse && G_MinimapMarkerContact(g_edicts + i) == WC3_MINIMAP_CONTACT_NONE;
        if (!SaveBytes(f, &used, sizeof(used))) { fprintf(stderr, "WC3 SaveGame: failed at edict %d inuse\n", i); goto done; }
        if (used && !SaveBytes(f, &i, sizeof(i))) { fprintf(stderr, "WC3 SaveGame: failed at edict %d index\n", i); goto done; }
        if (used && !WriteEdict(f, g_edicts + i)) {
            fprintf(stderr, "WC3 SaveGame: failed at edict %d class=%08x\n", i, g_edicts[i].class_id); goto done;
        }
    }
    if (!WritePools(f)) { fprintf(stderr, "WC3 SaveGame: failed at lifecycle pools\n"); goto done; }
    if (!G_WriteEffectMedia(f)) { fprintf(stderr, "WC3 SaveGame: failed at effect models\n"); goto done; }
    if (!G_SaveScriptFields(f)) { fprintf(stderr, "WC3 SaveGame: failed at script fields\n"); goto done; }
    if (!G_SaveGround(f)) { fprintf(stderr, "WC3 SaveGame: failed at painted ground\n"); goto done; }
    /* After edicts: the unit and item handles in variables and hashtables call G_LoadJassHandle, which
     * requires restored inuse bits. SV_Map runs main() first, so a pre-edict
     * resolve would see baseline slots and drop script-created units. */
    if (!WriteJass(f)) { fprintf(stderr, "WC3 SaveGame: failed at jass\n"); G_ShowLuaSaveError(); goto done; }
    if (!G_WriteHeroNames(f)) { fprintf(stderr, "WC3 SaveGame: failed at Hero names\n"); goto done; }
    if (!G_BotSnapshot(&(jassSnapshot_t){ f, WriteJassBytes }, false)) goto done;
    if (!G_JassNumberSnapshot(&(jassSnapshot_t){ f, WriteJassBytes }, false)) {
        fprintf(stderr, "WC3 SaveGame: failed at handle numbers\n"); goto done;
    }
    if (!WriteFooter(f)) { fprintf(stderr, "WC3 SaveGame: failed at footer/checksum\n"); goto done; }
    ok = true;
done:
    if (ok && fflush(f)) ok = false;
#ifdef _WIN32
    if (ok && _commit(_fileno(f)) != 0) ok = false;
#else
    if (ok && fsync(fileno(f)) != 0) ok = false;
#endif
    if (fclose(f)) ok = false;
    if (ok) {
#ifdef _WIN32
        ok = MoveFileExA(temporary, filename, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
        ok = rename(temporary, filename) == 0;
#endif
    }
    if (!ok) remove(temporary);
    return ok;
}

/* Model indices belong to the freshly rebuilt map configstring table. Re-register every
 * persisted index from the entity's stable object-data model paths. Runs after the pools
 * are back so a live polymorph keeps its morph form and restores its own model on expiry. */
static void RebindEntityModels(edict_t *ent) {
    if (!(ent->s.flags & EF_UNIT)) {
        if (ent->data.ItemData->file) ent->s.model = G_RegisterModel(G_ItemLook(ent)->file);
        return;
    }
    if (ent->data.UnitUI->modelFile) {
        polymorph_t *morph = G_GetPolymorph(ent);
        ent->s.model = G_UnitModel(ent->data.UnitUI);
        if (morph) morph->original_model = ent->s.model, ent->s.model = G_UnitModel(G_UnitUI(morph->form_type));
    }
    if (!ent->unit_state) return;
    if (ent->unit_state->attack1.weapon == WPN_MISSILE || ent->unit_state->attack1.weapon == WPN_ARTILLERY ||
        ent->unit_state->attack1.weapon == WPN_MSPLASH || ent->unit_state->attack1.weapon == WPN_MBOUNCE ||
        ent->unit_state->attack1.weapon == WPN_ALINE || ent->unit_state->attack1.weapon == WPN_MLINE)
        ent->unit_state->attack1.projectile.model = G_RegisterModel(ent->data.UnitProfile->attack[0].art);
    if (ent->unit_state->attack2.weapon == WPN_MISSILE || ent->unit_state->attack2.weapon == WPN_ARTILLERY ||
        ent->unit_state->attack2.weapon == WPN_MSPLASH || ent->unit_state->attack2.weapon == WPN_MBOUNCE ||
        ent->unit_state->attack2.weapon == WPN_ALINE || ent->unit_state->attack2.weapon == WPN_MLINE)
        ent->unit_state->attack2.projectile.model = G_RegisterModel(ent->data.UnitProfile->attack[1].art);
}

bool ReadGame(cstring_t filename) {
    FILE *f = fopen(filename, "rb");
    if (f) setvbuf(f, NULL, _IOFBF, SAVE_STREAM_BUFFER);
    saveHeader_t header = { 0 };
    /* One past the generation of each non-region slot main() left live, else 0; static: 64 KB, one load at a time. */
    static uint32_t main_generation[MAX_EVENTS];
    static campMemory_t camps[WC3_MINIMAP_MARKERS_MAX]; /* static: 14 KB, one load at a time */
    uint32_t index, camp_count = 0;
    int targets[MAX_CLIENTS];

    if (!f) { fprintf(stderr, "WC3 LoadGame: cannot open %s\n", filename); return false; }
    if (!ReadFooter(f)) { fprintf(stderr, "WC3 LoadGame: invalid footer/checksum\n"); fclose(f); return false; }
    if (!LoadBytes(f, &header.magic, sizeof(header.magic)) || !LoadBytes(f, &header.version, sizeof(header.version)) ||
        fseek(f, 0, SEEK_SET)) {
        fprintf(stderr, "WC3 LoadGame: invalid header\n"); fclose(f); return false;
    }
    if (header.version != save_version) {
        fprintf(stderr, "WC3 LoadGame: incompatible save version %u (expected %u)\n", header.version, save_version);
        fclose(f); return false;
    }
    if (!LoadBytes(f, &header, sizeof(header))) {
        fprintf(stderr, "WC3 LoadGame: invalid header\n"); fclose(f); return false;
    }
    {
        uint32_t script = level.vm ? jass_programidentity(level.vm) : 0;
        cstring_t field = NULL;
        if (header.magic != save_magic) field = "magic";
        else if (header.edict_size != sizeof(edict_t)) field = "edict_size";
        else if (header.num_edicts > globals.max_edicts) field = "num_edicts";
        else if (header.max_clients != game.max_clients) field = "max_clients";
        else if (header.script_identity != script) field = "script_identity";
        /* Quests are stored in the fixed-capacity level.quests array below;
         * the active count can differ before the saved level state is restored. */
        else if (header.groups < level.num_groups) field = "groups";
        else if (header.triggers < level.num_triggers) field = "triggers";
        else if (header.timers < level.num_timers) field = "timers";
        else if (header.events > MAX_EVENTS) field = "events";
        else if (!header.map_path[0] || strcasecmp(header.map_path, level.map_path)) field = "map_path";
        else if (!RestoreRegistrySlots(header.groups, header.timers, header.triggers, header.events)) field = "registry_slots";
        if (field) {
            fprintf(stderr, "WC3 LoadGame: header mismatch field=%s version=%u edict_size=%u/%zu edicts=%u/%u\n",
                    field, header.version, header.edict_size, sizeof(edict_t), header.num_edicts, globals.max_edicts);
            fprintf(stderr, "WC3 LoadGame: clients=%u/%u script=%u/%u quests=%u/%u groups=%u/%u triggers=%u/%u\n",
                    header.max_clients, game.max_clients, header.script_identity, script,
                        header.quests, ActiveQuestCount(), header.groups, level.num_groups, header.triggers, level.num_triggers);
            fprintf(stderr, "WC3 LoadGame: timers=%u/%u events=%u/%u map='%s'/'%s'\n",
                        header.timers, level.num_timers, header.events, ActiveEventCount(), header.map_path, level.map_path);
            fclose(f); return false;
        }
    }
    FOR_LOOP(i, MAX_EVENTS) {
        event_t const *event = &level.events.handlers[i];
        main_generation[i] = event->inuse && event->type != EVENT_GAME_ENTER_REGION &&
            event->type != EVENT_GAME_LEAVE_REGION ? event->handle_generation + 1 : 0;
    }
    G_ClearJassNumbers(); /* main()'s counts; nothing read below counts until the saved ones are back at the end */
    if (level.vm && !jass_beginload(level.vm)) { fclose(f); return false; }
    if (!ReadMappedFields(f, level_fields, (uint8_t *)&level)) {
        fprintf(stderr, "WC3 LoadGame: failed at level state\n"); fclose(f); return false;
    }
    FOR_LOOP(i, level.num_effects) {
        scriptEffect_t const *slot = &level.effects[i];
        if (slot->serial && (slot->entity >= EFFECT_UNSEEN || slot->entity < header.num_edicts)) continue;
        fprintf(stderr, "WC3 LoadGame: invalid effect handle at slot %u\n", (unsigned)i);
        fclose(f);
        return false;
    }
    if (!G_SavedObjectIdsValid()) { fclose(f); return false; }
    G_RebuildEventRegistryCache();
    /* A slot main() filled is live in the save, or the game retired it since (G_RetireEvent moves the generation on):
     * main()'s unit, trigger or timer went in play. Only region events were let through before, so any save past a
     * unit main() had registered on was refused (#816). Free at main()'s generation, the save is not this main()'s. */
    FOR_LOOP(i, MAX_EVENTS) {
        event_t const *saved = &level.events.handlers[i];
        if (!main_generation[i] || saved->inuse || saved->generation_exhausted || saved->handle_generation + 1 != main_generation[i]) continue;
        fprintf(stderr, "WC3 LoadGame: saved event registry dropped live slot %u without retiring it\n", (unsigned)i);
        fclose(f); return false;
    }
    if (ActiveEventCount() != header.events) {
        fprintf(stderr, "WC3 LoadGame: event count mismatch saved=%u restored=%u\n",
                (unsigned)header.events, (unsigned)ActiveEventCount());
        fclose(f); return false;
    }
    /* DestroyLeaderboard clears the players it was set for, so an assignment always names a live board. */
    FOR_LOOP(i, MAX_PLAYERS) if (level.player_leaderboards[i] != -1 &&
        (level.player_leaderboards[i] < 0 || !G_LeaderboardByIndex((uint32_t)level.player_leaderboards[i]))) {
        fprintf(stderr, "WC3 LoadGame: player %u has no leaderboard %d\n", (unsigned)i, level.player_leaderboards[i]);
        fclose(f); return false;
    }
    if (level.dialog_count > MAX_JASS_DIALOGS || level.dialog_button_count > MAX_JASS_DIALOG_BUTTONS) {
        fprintf(stderr, "WC3 LoadGame: dialog slot counts %u/%u exceed capacity\n", level.dialog_count, level.dialog_button_count);
        fclose(f); return false;
    }
    if (level.waypoints.count > MAX_WAYPOINTS ||
        (level.waypoints.count && (level.waypoints.cursor >= level.waypoints.count ||
        header.num_edicts < level.waypoints.count ||
        level.waypoints.base > header.num_edicts - level.waypoints.count)) ||
        (!level.waypoints.count && (level.waypoints.base || level.waypoints.cursor))) {
        fprintf(stderr, "WC3 LoadGame: failed at level state\n"); fclose(f); return false;
    }
    FOR_LOOP(i, MAX_EVENTS) if (level.events.handlers[i].handle_generation > EVENT_HANDLE_GENERATION_MAX ||
        level.events.handlers[i].generation_exhausted > 1) {
        fprintf(stderr, "WC3 LoadGame: invalid event handle generation at slot %u\n", (unsigned)i);
        fclose(f); return false;
    }
    if (!ReadBlight(f)) { fprintf(stderr, "WC3 LoadGame: failed at blight state\n"); fclose(f); return false; }
    if (!ReadTerrainPaths(f)) {
        fprintf(stderr, "WC3 LoadGame: failed at terrain pathing edits\n"); fclose(f); return false;
    }
    if (!ReadFow(f)) {
        fprintf(stderr, "WC3 LoadGame: failed at FOW exploration state\n"); fclose(f); return false;
    }
    if (!ReadCampMemory(f, camps, &camp_count)) {
        fprintf(stderr, "WC3 LoadGame: failed at remembered creep camps\n"); fclose(f); return false;
    }
    if (!G_ReadIssuedOrders(f)) { fprintf(stderr, "WC3 LoadGame: failed at issued orders\n"); fclose(f); return false; }
    G_ResetJassGroupDebug();
    if (!ReadGroups(f, header.groups)) { fclose(f); return false; }
    /* Restore the Q2-style server tick before the next frame; all persisted deadlines use it. */
    gi.SetGameTime(level.time);
    FOR_LOOP(i, game.max_clients) if (!ReadClient(f, game.clients + i, targets + i)) {
        fprintf(stderr, "WC3 LoadGame: failed at client %d\n", i); fclose(f); return false;
    }
    /* The baseline map already linked these same edict addresses. Clear its
     * spatial tree before raw records overwrite their area links, then rebuild
     * one authoritative set below; retaining both creates cyclic area lists. */
    gi.ClearWorld();
    G_PoolsReset();
    memset(g_edicts, 0, sizeof(edict_t) * globals.max_edicts);
    globals.num_edicts = header.num_edicts;
    G_ForgetFreeSlots();
    FOR_LOOP(i, header.num_edicts) {
        bool used;
        if (!LoadBytes(f, &used, sizeof(used))) {
            fprintf(stderr, "WC3 LoadGame: failed at edict %d inuse\n", i); goto failed_entities;
        }
        if (!used) continue;
        if (!LoadBytes(f, &index, sizeof(index)) || index >= globals.max_edicts || !ReadEdict(f, g_edicts + index)) {
            fprintf(stderr, "WC3 LoadGame: failed at edict %d data\n", i); goto failed_entities;
        }
        if (g_edicts[index].script_id && !G_JassObjectIdValid(g_edicts[index].script_id)) {
            fprintf(stderr, "WC3 LoadGame: invalid edict %u JASS identity %u\n", index, g_edicts[index].script_id);
            goto failed_entities;
        }
    }
    if (!ReadPools(f)) { fprintf(stderr, "WC3 LoadGame: failed at lifecycle pools\n"); goto failed_entities; }
    if (!G_ReadEffectMedia(f)) { fprintf(stderr, "WC3 LoadGame: failed at effect models\n"); goto failed_entities; }
    if (!G_LoadScriptFields(f)) { fprintf(stderr, "WC3 LoadGame: failed at script fields\n"); goto failed_entities; }
    if (!G_LoadGround(f)) { fprintf(stderr, "WC3 LoadGame: failed at painted ground\n"); goto failed_entities; }
    /* Unit and item handles resolve here, after edict inuse is restored.
     * Sound-handle presentation state is part of the VM-owned handle payload;
     * the snapshot version rejects older layouts before reconstruction. */
    if (!ReadJass(f)) { fprintf(stderr, "WC3 LoadGame: failed at jass\n"); goto failed_entities; }
    if (!G_ReadHeroNames(f)) { fprintf(stderr, "WC3 LoadGame: failed at Hero names\n"); goto failed_entities; }
    if (!G_BotSnapshot(&(jassSnapshot_t){ f, ReadJassBytes }, true)) goto failed_entities;
    if (!G_JassNumberSnapshot(&(jassSnapshot_t){ f, ReadJassBytes }, true)) {
        fprintf(stderr, "WC3 LoadGame: failed at handle numbers\n"); goto failed_entities;
    }
    {
        saveFooter_t footer;
        /* ReadFooter already verified the checksum. The current payload must
         * end exactly here; no optional or unknown trailing records. */
        if (!LoadBytes(f, &footer, sizeof(footer)) || footer.commit != save_commit ||
            fgetc(f) != EOF || ferror(f)) {
            fprintf(stderr, "WC3 LoadGame: payload does not match the current save layout\n");
            goto failed_entities;
        }
    }
    G_ResetSelectionSoundState();
    G_ResetClientViews(); /* a loaded game's machines get their views as the server names them */
    UI_ResetChatLines();
    g_chat_text[0] = g_chat_match[0] = '\0';
    G_CommandErrorReset();
    G_TournamentReset();
    FOR_LOOP(i, game.max_clients) g_edicts[i].client = game.clients + i;
    FOR_LOOP(i, game.max_clients) game.clients[i].camera.target_controller = targets[i] < 0 ? NULL : g_edicts + targets[i];
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *ent = g_edicts + i;
        if (ent->inuse && G_UnitHasFlag(ent, UNIT_FLAG_RALLY_INDICATOR) && ent->owner && ent->owner->client)
            ent->owner->client->rally_indicator = ent;
    }
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *ent = g_edicts + i;
        if (!ent->inuse) continue;
        if (ent->class_id) RebindEntityModels(ent);
        if (G_GetDestructable(ent)) G_RestoreDestructableData(ent);
        if (gi.LinkEntity) gi.LinkEntity(ent);
    }
    /* SV_Map baked obstacles from the map's initial placements. Restored
     * destructables and structures can have different footprints (notably
     * a gate opened before saving). Rebuild once after every saved entity has
     * been rebound, rather than retaining the pre-load blocking cells. */
    G_RestoreFootprints();
    CM_BakeStaticObstacles();
    /* The restored edicts replaced whatever markers the reloaded map had made; the next frame makes them anew from the
     * units, beside the remembered camps the save kept (#1197). */
    G_MinimapMarkersReset();
    G_MinimapIconsReset();
    G_RestoreMinimapCampMemory(camps, camp_count);
    fclose(f);
    /* Cinefilters are transient client presentation, not part of the save
     * contract. Map reload can leave its baseline black filter displayed;
     * terminate that stale filter before the restored gameplay snapshot is
     * published, otherwise the client remains behind an opaque fade. */
    level.cinefilter.displayed = false;
    /* Configstrings were rebuilt while reloading the map. Re-publish the
     * restored authoritative scene fog before client-side presentation resumes. */
    G_EnvironmentFogPublish();
    G_WaterBaseColorPublish();
    G_PublishMinimapBounds();
    G_GameSpeedPublish();
    /* Client-side decoders are presentation state, not part of the save file.
     * Re-emit the restored semantic music state for clients that remained
     * connected across the load. */
    FOR_LOOP(i, game.max_clients) if (game.clients[i].connected) {
        G_MusicSyncClient(game.clients + i);
        UI_UpdateCursorPresentation(game.clients + i);
    }
    /* Choice dialogs are re-sent by ClientBegin on the post-load reconnect (Q2 layouts start from the client's first
     * frame); sending here too published the window twice. */
    /* svc_layout layers are client presentation state and are not serialized.
     * Force the restored timer-dialog model to republish on the next frame. */
    G_ClearTimerDialogRealTime();
    G_ClearItemTextOverrides();
    FOR_LOOP(i, MIN((uint32_t)game.max_clients, (uint32_t)MAX_CLIENTS)) {
        level.timer_dialog_dirty_clients |= 1u << i;
        level.leaderboard_dirty_clients |= 1u << i;
    }
    G_DisableStartingResourceCheatForLoadedGame();
    G_ClearAbilityPresentationOverrides();
    G_DropLoadedFrames();
    FOR_LOOP(i, MAX_PLAYERS) G_ResetScriptKeys(i), G_ResetScriptMouse(i);
    G_ForgetDoodads();
    /* A post-load signon can refresh client preferences for future resets,
     * but must keep the actual camera and any interpolation restored above. */
    FOR_LOOP(i, MAX_PLAYERS) level.camera_preferences[i].initialized = true;
    fprintf(stderr, "WC3 LoadGame: restored %s edicts=%u\n", filename, header.num_edicts);
    return true;
failed_entities:
    /* A rejected restore owns no usable gameplay records, even after a late VM/footer error. */
    G_BotShutdown();
    G_PoolsReset();
    fclose(f);
    return false;
}

#ifdef BZ_TESTS
edict_t *alloc_test_unit(uint32_t class_id, float x, float y);
void G_TestPushDestructableRow(uint32_t id); /* tests/t_game_error.c */
void G_TestPopDestructableRow(void);

TEST(wc3_save, post_load_signon_preserves_saved_camera) {
    cstring_t const filename = Test_TempPath("wc3-camera-roundtrip.bin");
    reset_entities();
    setup_test_world();
    gameClient_t *client = &game.clients[0];
    bool const scripts_started = level.scriptsStarted;
    client->ps.number = 0;
    client->ps.distance = 1150.0f;
    client->camera.old_state.target_distance = 1000.0f;
    client->camera.state.target_distance = 1250.0f;
    level.camera_preferences[0] = (clientCameraPreference_t){0};
    T_ASSERT(WriteGame(filename));
    T_ASSERT(ReadGame(filename));

    inputCmd_t const cmd = { .action = BZ_INPUT_CAMERA_PREFERENCE,
        .camera_preference = { 2050.0f, 3100.0f } };
    level.scriptsStarted = true;
    globals.ClientInput(&g_edicts[0], &cmd);
    globals.ClientBegin(&g_edicts[0]);
    T_FEQ(client->ps.distance, 1150.0f, 0.001f);
    T_FEQ(client->camera.old_state.target_distance, 1000.0f, 0.001f);
    T_FEQ(client->camera.state.target_distance, 1250.0f, 0.001f);
    T_FEQ(level.camera_preferences[0].default_distance, 2050.0f, 0.001f);
    level.camera_preferences[0] = (clientCameraPreference_t){0};
    level.scriptsStarted = scripts_started;
}

/* Exercise both relocation domains through the full save/load path. In the
 * browser the identity hashes follow the 32-bit raw edict on disk. */
static umove_t save_relocation_test_move = { .animation = "stand" };

TEST(wc3_save, move_and_c_callback_relocations_round_trip) {
    cstring_t const filename = Test_TempPath("wc3-relocation-roundtrip.bin");
    edict_t *unit;
    int index;

    reset_entities();
    setup_test_world();
    unit = alloc_test_unit(MAKEFOURCC('h','f','o','o'), 0, 0);
    index = (int)(unit - g_edicts);
    unit->currentmove = &save_relocation_test_move;
    unit->think = G_FreeEdict;
    T_ASSERT(WriteGame(filename));

    unit->currentmove = NULL;
    unit->think = NULL;
    T_ASSERT(ReadGame(filename));
    unit = g_edicts + index;
    T_ASSERT(unit->currentmove == &save_relocation_test_move);
    T_ASSERT(unit->think == G_FreeEdict);
    remove(filename);
}

TEST(wc3_save, timed_status_index_rebuilds_from_saved_unit_state) {
    cstring_t filename = Test_TempPath("wc3-timed-status-index-save.bin");
    edict_t *unit;
    uint32_t index;

    reset_entities();
    setup_test_world();
    unit = alloc_test_unit(MAKEFOURCC('h','f','o','o'), 64, 64);
    index = (uint32_t)(unit - g_edicts);
    level.time = 1000;
    T_ASSERT(unit_addtimedstatus(unit, "Bstu", 1, 10.0f));
    T_ASSERT(unit_addstatus(unit, "Beng", 1));
    unit_updatestatuses(unit);
    T_ASSERT(unit->unit_state->timed_status_update_mask != 0);
    T_ASSERT(unit->unit_state->status_occupied_mask != 0);
    T_ASSERT(WriteGame(filename));
    T_ASSERT(ReadGame(filename));
    unit = g_edicts + index;
    T_EQ(unit->unit_state->timed_status_update_mask, 0u);
    T_EQ(unit->unit_state->status_occupied_mask, 0u);
    T_NOT_NULL(unit_findstatus(unit, MAKEFOURCC('B','s','t','u')));
    T_EQ(G_UnitStatusLevel(unit, MAKEFOURCC('B','e','n','g')), 1u);
    level.time = 11001;
    unit_updatestatuses(unit);
    T_NULL(unit_findstatus(unit, MAKEFOURCC('B','s','t','u')));
    T_EQ(G_UnitStatusLevel(unit, MAKEFOURCC('B','e','n','g')), 1u);
    remove(filename);
}

TEST(wc3_save, jass_group_members_grow_and_round_trip_past_256) {
    enum { MEMBER_COUNT = 300 };
    cstring_t filename = Test_TempPath("wc3-large-group-save.bin");
    ggroup_t *group;
    uint32_t member_index = 0;

    reset_entities();
    setup_test_world();
    group = G_AllocJassGroup();
    T_NOT_NULL(group);
    if (!group) return;
    FOR_LOOP(i, MEMBER_COUNT) {
        edict_t *unit = alloc_test_unit(MAKEFOURCC('h','f','o','o'), (float)i, 0.0f);
        T_ASSERT(group_add_entity(group, unit));
        if (i == MEMBER_COUNT - 1) member_index = (uint32_t)(unit - g_edicts);
    }
    T_EQ(group->num_units, MEMBER_COUNT);
    T_ASSERT(group->unit_capacity >= MEMBER_COUNT);
    T_ASSERT(WriteGame(filename));
    T_ASSERT(ReadGame(filename));
    group = G_JassGroupByIndex(0);
    T_NOT_NULL(group);
    if (group) {
        T_ASSERT(group->inuse);
        T_EQ(group->num_units, MEMBER_COUNT);
        T_ASSERT(group->unit_capacity >= MEMBER_COUNT);
        T_ASSERT(group->units[MEMBER_COUNT - 1] == g_edicts + member_index);
    }
    remove(filename);
}

#include "tests/t_group_member_codec.inc"

/* The mission may be temporarily reduced while the campaign/default remains
 * Hard. A restored save must not consult the current frontend preference or
 * collapse these two independently script-writable JASS values. */
TEST(wc3_save, current_and_default_difficulty_round_trip_independently) {
    cstring_t filename = Test_TempPath("wc3-difficulty-pair-save.bin");

    reset_entities();
    setup_test_world();
    level.setup.difficulty = 1; /* Normal after a reduced-difficulty restart */
    level.setup.default_difficulty = 2; /* Original Hard campaign selection */
    level.setup.campaign_session = true;
    T_ASSERT(WriteGame(filename));

    level.setup.campaign_session = false;
    level.setup.difficulty = 0;
    level.setup.default_difficulty = 0;
    T_ASSERT(ReadGame(filename));
    T_ASSERT(level.setup.campaign_session);
    T_EQ(level.setup.difficulty, 1u);
    T_EQ(level.setup.default_difficulty, 2u);

    /* Neither getter is inferred from the other, including the Insane handle. */
    level.setup.campaign_session = false;
    level.setup.difficulty = 3;
    level.setup.default_difficulty = 0;
    T_ASSERT(WriteGame(filename));
    level.setup.campaign_session = true;
    level.setup.difficulty = 1;
    level.setup.default_difficulty = 1;
    T_ASSERT(ReadGame(filename));
    T_ASSERT(!level.setup.campaign_session);
    T_EQ(level.setup.difficulty, 3u);
    T_EQ(level.setup.default_difficulty, 0u);
    remove(filename);
}

TEST(wc3_save, allied_and_enemy_start_priorities_round_trip) {
    cstring_t filename = Test_TempPath("start-priorities.bin");
    reset_entities();
    setup_test_world();
    level.setup.start_prio[2].count = 1;
    level.setup.start_prio[2].slots[0].location = 4;
    level.setup.enemy_start_prio[2].count = 2;
    level.setup.enemy_start_prio[2].slots[1].location = 8;
    level.setup.enemy_start_prio[2].slots[1].priority = 1;
    T_ASSERT(WriteGame(filename));
    memset(&level.setup, 0, sizeof(level.setup));
    T_ASSERT(ReadGame(filename));
    T_EQ(level.setup.start_prio[2].count, 1);
    T_EQ(level.setup.start_prio[2].slots[0].location, 4);
    T_EQ(level.setup.enemy_start_prio[2].count, 2);
    T_EQ(level.setup.enemy_start_prio[2].slots[1].location, 8);
    T_EQ(level.setup.enemy_start_prio[2].slots[1].priority, 1);
}

/* A LAN player whose slot was given up stays LEFT to GetPlayerSlotState after a load; one merely away is not. */
TEST(wc3_save, lan_player_left_state_round_trips) {
    cstring_t filename = Test_TempPath("lan-left.bin");
    reset_entities();
    setup_test_world();
    game.clients[1].jass.left = true;
    game.clients[2].jass.left = false;
    T_ASSERT(WriteGame(filename));
    game.clients[1].jass.left = false;
    game.clients[2].jass.left = true;
    T_ASSERT(ReadGame(filename));
    T_ASSERT(game.clients[1].jass.left);
    T_ASSERT(!game.clients[2].jass.left);
}

/* Alliances a map script changes with SetPlayerAlliance are game state: a load restores them, not the map's defaults
 * (SV_Map has just rerun them). The fixture common.j declares only ALLIANCE_PASSIVE: 5 is shared vision, 7 advanced
 * shared control. Team Resources, fog sight and targeting read the matrix live; the shortcut bar and the multiboard
 * are re-authored after every load. */
TEST(wc3_save, scripted_alliances_round_trip) {
    cstring_t filename = Test_TempPath("alliances.bin");
    reset_entities();
    setup_test_world();
    T_ASSERT(run_test_jass(
        "function main takes nothing returns nothing\n"
        "  call SetPlayerAlliance(Player(0), Player(1), ConvertAllianceType(5), true)\n"
        "  call SetPlayerAlliance(Player(2), Player(0), ALLIANCE_PASSIVE, true)\n"
        "  call SetPlayerAlliance(Player(0), Player(2), ConvertAllianceType(7), true)\n"
        "  call SetPlayerAlliance(Player(0), Player(PLAYER_NEUTRAL_PASSIVE), ALLIANCE_PASSIVE, false)\n"
        "endfunction\n"));
    T_ASSERT(G_CanViewTeamResources(2, 0));
    T_ASSERT(WriteGame(filename));
    G_InitPlayerAlliances(NULL);
    T_ASSERT(!G_CanViewTeamResources(2, 0));
    T_ASSERT(ReadGame(filename));
    T_EQ(level.alliances[0][1], 1u << ALLIANCE_SHARED_VISION);
    T_EQ(level.alliances[1][0], 0);
    T_ASSERT(G_PlayerTreatsPlayerAsAlly(2, 0));
    T_ASSERT(!G_PlayerTreatsPlayerAsAlly(0, 2));
    T_ASSERT(G_CanViewTeamResources(2, 0));
    T_ASSERT(!G_PlayerTreatsPlayerAsAlly(0, PLAYER_NEUTRAL_PASSIVE));
    T_ASSERT(G_PlayerTreatsPlayerAsAlly(PLAYER_NEUTRAL_PASSIVE, 0));
    T_ASSERT(game.clients[0].shortcuts.dirty);
    T_ASSERT(level.leaderboard_dirty_clients & 1u);
    remove(filename);
}

/* A region's areas, more than the 16 rectangles regions once held, and a cleared area survive a load. */
TEST(wc3_save, region_areas_round_trip) {
    cstring_t filename = Test_TempPath("region-areas.bin");
    region_t *region;
    reset_entities();
    setup_test_world();
    T_ASSERT(run_test_jass(
        "function main takes nothing returns nothing\n"
        "  local region r = CreateRegion()\n"
        "  local integer i = 0\n"
        "  loop\n"
        "    exitwhen i == 40\n"
        "    call RegionAddRect(r, Rect(i * 100.0, 0.0, i * 100.0 + 50.0, 50.0))\n"
        "    set i = i + 1\n"
        "  endloop\n"
        "  call RegionClearRect(r, Rect(0.0, 0.0, 20.0, 20.0))\n"
        "endfunction\n"));
    T_ASSERT((region = &level.regions[0])->inuse);
    T_EQ(ARRAY_COUNT(region->areas), 41);
    T_ASSERT(WriteGame(filename));
    G_ClearRegionRegistry();
    T_ASSERT(ReadGame(filename));
    region = &level.regions[0];
    T_ASSERT(region->inuse);
    T_EQ(ARRAY_COUNT(region->areas), 41);
    T_ASSERT(G_RegionContains(region, &MAKE(vec2_t, 3925.0f, 25.0f)));
    T_ASSERT(G_RegionContains(region, &MAKE(vec2_t, 33.0f, 30.0f)));
    T_ASSERT(!G_RegionContains(region, &MAKE(vec2_t, 30.0f, 30.0f)));
    T_ASSERT(!G_RegionContains(region, &MAKE(vec2_t, 10.0f, 10.0f)));
    remove(filename);
}

/* Pre-1.24 maps store handles as return-bug ids (in game cache, in integer arrays) and read them back after a load.
 * The VM's id table is saved: a fresh VM of the same script gets the group and the location back by their ids. */
TEST(wc3_save, return_bug_handle_ids_round_trip) {
    static char const script[] =
        "globals\n"
        "  group g = null\n"
        "  location l = null\n"
        "  integer gid = 0\n"
        "  integer lid = 0\n"
        "endglobals\n"
        "function H2I takes handle h returns integer\n"
        "  return h\n"
        "  return 0\n"
        "endfunction\n"
        "function I2G takes integer i returns group\n"
        "  return i\n"
        "  return null\n"
        "endfunction\n"
        "function I2L takes integer i returns location\n"
        "  return i\n"
        "  return null\n"
        "endfunction\n"
        "function Store takes nothing returns nothing\n"
        "  set g = CreateGroup()\n"
        "  set l = Location(12.0, 34.0)\n"
        "  set gid = H2I(g)\n"
        "  set lid = H2I(l)\n"
        "endfunction\n"
        "function Check takes nothing returns nothing\n"
        "  call BJassAssert(gid != 0 and I2G(gid) == g, \"the group comes back by its id\")\n"
        "  call BJassAssert(GetLocationY(I2L(lid)) == 34.0, \"the location comes back by its id\")\n"
        "  call BJassAssert(I2G(gid + 1000) == null, \"an unknown id is null\")\n"
        "endfunction\n"
        "function main takes nothing returns nothing\n"
        "endfunction\n";
    cstring_t filename = Test_TempPath("return-bug-ids.bin");
    reset_entities();
    setup_test_world();
    T_ASSERT(run_test_jass(script));
    jass_callbyname(level.vm, "Store", true);
    jass_runevents(level.vm);
    T_ASSERT(!jass_rterror_pending(level.vm));
    T_ASSERT(WriteGame(filename));
    T_ASSERT(run_test_jass(script)); /* a fresh VM of the same script: its table is empty */
    T_ASSERT(ReadGame(filename));
    jass_callbyname(level.vm, "Check", true);
    jass_runevents(level.vm);
    T_STREQ(jass_rterror_pending(level.vm) ? jass_rterror_message(level.vm) : "", "");
    remove(filename);
}

/* More leaderboards than the 32 the registry once held survive a load with their handles. A destroyed board's slot
 * stays free for the next CreateLeaderboard, and the board the reloaded map made before the restore is replaced. */
TEST(wc3_save, leaderboard_registry_round_trips_any_number_of_boards) {
    cstring_t filename = Test_TempPath("leaderboards.bin");
    player_t *saved = currentplayer;
    reset_entities();
    setup_test_world();
    currentplayer = NULL;
    T_ASSERT(run_test_jass(
        "globals\n"
        "  leaderboard array boards\n"
        "endglobals\n"
        "function main takes nothing returns nothing\n"
        "  local integer i = 0\n"
        "  loop\n"
        "    exitwhen i == 40\n"
        "    set boards[i] = CreateLeaderboard()\n"
        "    call LeaderboardSetLabel(boards[i], \"Board \" + I2S(i))\n"
        "    set i = i + 1\n"
        "  endloop\n"
        "  call DestroyLeaderboard(boards[3])\n"
        "  call PlayerSetLeaderboard(Player(0), boards[37])\n"
        "  call LeaderboardDisplay(boards[37], true)\n"
        "endfunction\n"
        "function verify takes nothing returns nothing\n"
        "  call BJassAssert(PlayerGetLeaderboard(Player(0)) == boards[37], \"assignment\")\n"
        "  call BJassAssert(IsLeaderboardDisplayed(boards[37]), \"display\")\n"
        "  call BJassAssert(LeaderboardGetLabelText(boards[39]) == \"Board 39\", \"the 40th board\")\n"
        "  set boards[40] = CreateLeaderboard()\n"
        "endfunction\n"));
    T_ASSERT(WriteGame(filename));
    G_ClearLeaderboardRegistry();
    T_NOT_NULL(G_AllocLeaderboard());
    T_ASSERT(ReadGame(filename));
    T_EQ(ARRAY_COUNT(level.leaderboards), 40);
    T_ASSERT(!level.leaderboards[3]->inuse);
    T_STREQ(G_PlayerLeaderboard(0)->label, "Board 37");
    jass_callbyname(level.vm, "verify", false);
    T_ASSERT(!jass_rterror_pending(level.vm));
    T_EQ(ARRAY_COUNT(level.leaderboards), 40);
    T_ASSERT(level.leaderboards[3]->inuse);
    currentplayer = saved;
    remove(filename);
}

/* A player set to a board that is not in the saved registry is a corrupt save, not a player without a board. */
TEST(wc3_save, leaderboard_assignment_to_a_missing_board_is_rejected) {
    cstring_t filename = Test_TempPath("leaderboard-missing.bin");
    reset_entities();
    setup_test_world();
    T_NOT_NULL(G_AllocLeaderboard());
    level.player_leaderboards[1] = 1;
    T_ASSERT(WriteGame(filename));
    T_ASSERT(!ReadGame(filename));
    remove(filename);
}

/* A crippled melee player revealed by CripplePlayer stays revealed to the same enemies after a load. */
TEST(wc3_save, cripple_exposure_round_trips) {
    cstring_t filename = Test_TempPath("cripple-exposed.bin");
    reset_entities();
    setup_test_world();
    level.exposed[0] = (1u << 1) | (1u << 3);
    level.exposed[2] = 1u << 0;
    T_ASSERT(WriteGame(filename));
    memset(level.exposed, 0, sizeof(level.exposed));
    level.exposed[1] = 1u << 2;
    T_ASSERT(ReadGame(filename));
    T_EQ(level.exposed[0], (1u << 1) | (1u << 3));
    T_EQ(level.exposed[1], 0);
    T_EQ(level.exposed[2], 1u << 0);
}

TEST(wc3_save, spell_approach_callback_uses_current_roster_identity) {
    int const index = SaveCFunctionIndex((void *)S_SpellTargetApproachThink);

    T_ASSERT(index > 0);
    if (index > 0 && index <= (int)(sizeof(save_cfunctions) / sizeof(save_cfunctions[0])))
        T_STREQ(save_cfunctions[index - 1].name, "S_SpellTargetApproachThink");
}

TEST(wc3_save, player_score_state_round_trips) {
    cstring_t const filename = Test_TempPath("wc3-player-score-save.bin");
    gameClient_t *client;

    reset_entities();
    setup_test_world();
    client = &game.clients[0];
    client->score.values[WC3_PLAYER_SCORE_UNITS_TRAINED] = 7;
    client->score.values[WC3_PLAYER_SCORE_GOLD_MINED_TOTAL] = 1234;
    client->score.values[WC3_PLAYER_SCORE_FOOD_MAXUSED] = 73;
    client->score.experience_gained = 500;
    client->score.unit_value_produced = 2325;
    client->jass.on_score_screen_set = true;
    client->jass.on_score_screen = false;
    T_ASSERT(WriteGame(filename));

    memset(&client->score, 0, sizeof(client->score));
    client->jass.on_score_screen_set = false;
    T_ASSERT(ReadGame(filename));
    client = &game.clients[0];
    T_EQ(client->score.values[WC3_PLAYER_SCORE_UNITS_TRAINED], 7);
    T_EQ(client->score.values[WC3_PLAYER_SCORE_GOLD_MINED_TOTAL], 1234);
    T_EQ(client->score.values[WC3_PLAYER_SCORE_FOOD_MAXUSED], 73);
    T_EQ(client->score.experience_gained, 500);
    T_EQ(client->score.unit_value_produced, 2325);
    T_ASSERT(client->jass.on_score_screen_set);
    T_ASSERT(!client->jass.on_score_screen);
    remove(filename);
}

/* The lobby slot's handicap and AI level are chosen once, at the start; a loaded game must keep both. */
TEST(wc3_save, lobby_handicap_and_ai_difficulty_round_trip) {
    cstring_t const filename = Test_TempPath("wc3-lobby-slot-save.bin");

    reset_entities();
    setup_test_world();
    game.clients[1].jass.handicap = 0.7f;
    game.clients[1].jass.ai_difficulty = WC3_AI_DIFFICULTY_INSANE;
    T_ASSERT(WriteGame(filename));
    game.clients[1].jass.handicap = 1.0f;
    game.clients[1].jass.ai_difficulty = WC3_AI_DIFFICULTY_NORMAL;
    T_ASSERT(ReadGame(filename));
    T_EQ(game.clients[1].jass.handicap, 0.7f);
    T_EQ(game.clients[1].jass.ai_difficulty, WC3_AI_DIFFICULTY_INSANE);
    remove(filename);
}

/* Castle Fight's SetTerrainPathable walls stay after a load. The load reads war3map.wpm again (here a fresh test
 * pathmap whose authored wall the script had opened), lays the saved edits over it and bakes them into movement. */
TEST(wc3_save, terrain_pathing_edits_round_trip) {
    cstring_t const filename = Test_TempPath("wc3-terrain-paths-save.bin");
    vec2_t const wall = { 48, 48 }, gap = { -48, 48 };
    uint8_t flags = 0;

    reset_entities();
    setup_test_world();
    CM_SetTerrainPathingFlags(&gap, WC3_PATH_UNWALKABLE, true);
    T_ASSERT(run_test_jass(
        "function main takes nothing returns nothing\n"
        "  call SetTerrainPathable(48, 48, PATHING_TYPE_WALKABILITY, false)\n"
        "  call SetTerrainPathable(40, 60, PATHING_TYPE_FLYABILITY, false)\n"
        "  call SetTerrainPathable(-48, 48, PATHING_TYPE_WALKABILITY, true)\n"
        "endfunction\n"));
    T_EQ(ARRAY_COUNT(level.terrain_paths), 2);
    T_ASSERT(WriteGame(filename));
    G_ClearTerrainPathEdits();
    setup_test_world();
    CM_SetTerrainPathingFlags(&gap, WC3_PATH_UNWALKABLE, true);
    T_ASSERT(ReadGame(filename));
    T_EQ(ARRAY_COUNT(level.terrain_paths), 2);
    T_ASSERT(CM_GetTerrainPathingFlagsAt(&wall, &flags));
    T_EQ(flags, WC3_PATH_UNWALKABLE | WC3_PATH_UNFLYABLE);
    T_ASSERT(CM_GetTerrainPathingFlagsAt(&gap, &flags));
    T_EQ(flags, 0);
    T_ASSERT(!CM_PointIsPathableForRadiusFlags(&wall, 0.0f, CM_PATHING_UNWALKABLE));
    T_ASSERT(CM_PointIsPathableForRadiusFlags(&gap, 0.0f, CM_PATHING_UNWALKABLE));
    remove(filename);
    G_ClearTerrainPathEdits();
    setup_test_world();
}

/* A player-state event fires when the state enters its limit, so the state the last frame saw is game state: gold
 * spent to 0 just before a save must still fire "gold becomes <= 0" on the first frame after the load. */
TEST(wc3_save, player_state_event_baseline_round_trips) {
    cstring_t const filename = Test_TempPath("wc3-player-state-event-save.bin");
    event_t *registration = NULL;
    uint32_t write;

    reset_entities();
    setup_test_world();
    T_ASSERT(run_test_jass(
        "function main takes nothing returns nothing\n"
        "  call SetPlayerState(Player(1), PLAYER_STATE_RESOURCE_GOLD, 100)\n"
        "  call TriggerRegisterPlayerStateEvent(CreateTrigger(), Player(1), PLAYER_STATE_RESOURCE_GOLD, LESS_THAN_OR_EQUAL, 0.0)\n"
        "endfunction\n"));
    G_AddResource(G_GetPlayerByNumber(1), PLAYERSTATE_RESOURCE_GOLD, -100);
    FOR_EACH_EVENT(evt) if (evt->type == EVENT_PLAYER_STATE_LIMIT) registration = evt;
    T_NOT_NULL(registration);
    T_EQ(registration->limit_seen, 100.0f);
    T_ASSERT(WriteGame(filename));
    registration->limit_seen = 0.0f;
    T_ASSERT(ReadGame(filename));
    T_EQ(registration->limit_seen, 100.0f);
    write = level.events.write;
    G_CheckPlayerStateEvents();
    T_EQ(level.events.write, write + 1);
    T_EQ(registration->limit_seen, 0.0f);
    remove(filename);
}

TEST(wc3_save, disabled_player_abilities_grow_and_round_trip) {
    static char const digits[] = "0123456789";
    cstring_t const filename = Test_TempPath("wc3-disabled-abilities-save.bin");
    enum { ABILITY_COUNT = 96 };
    gameClient_t *client;
    uint32_t abilities[ABILITY_COUNT];

    reset_entities();
    setup_test_world();
    client = &game.clients[0];
    for (uint32_t i = 0; i < ABILITY_COUNT; i++) {
        abilities[i] = MAKEFOURCC('A', '0', digits[i / 10], digits[i % 10]);
        G_SetPlayerAbilityAvailable(client, abilities[i], false);
    }
    T_EQ(client->jass.disabled_ability_count, (uint32_t)ABILITY_COUNT);
    T_ASSERT(WriteGame(filename));

    G_SetPlayerAbilityAvailable(client, abilities[32], true);
    G_SetPlayerAbilityAvailable(client, MAKEFOURCC('A', '0', '9', '9'), false);
    T_ASSERT(ReadGame(filename));
    client = &game.clients[0];
    T_EQ(client->jass.disabled_ability_count, (uint32_t)ABILITY_COUNT);
    FOR_LOOP(i, ABILITY_COUNT) T_ASSERT(!G_IsPlayerAbilityAvailable(client, abilities[i]));
    T_ASSERT(G_IsPlayerAbilityAvailable(client, MAKEFOURCC('A', '0', '9', '9')));

    G_SetPlayerAbilityAvailable(client, abilities[32], true);
    T_ASSERT(G_IsPlayerAbilityAvailable(client, abilities[32]));
    T_ASSERT(!G_IsPlayerAbilityAvailable(client, abilities[95]));
    remove(filename);
}

TEST(wc3_save, active_quest_count_may_differ_before_restore) {
    cstring_t const filename = Test_TempPath("wc3-save-quest-count.bin");

    reset_entities();
    setup_test_world();
    strlcpy(level.map_path, "Maps\\Campaign\\QuestCount.w3m", sizeof(level.map_path));
    level.quests[0] = (quest_t){ .title = strdup("Saved quest"), .inuse = true, .enabled = true };
    T_ASSERT(WriteGame(filename));

    level.quests[0].inuse = false;
    level.quests[1] = (quest_t){ .title = strdup("Map startup quest"), .inuse = true, .enabled = true };
    level.quests[2] = (quest_t){ .title = strdup("Another startup quest"), .inuse = true, .enabled = true };
    T_ASSERT(ReadGame(filename));
    T_ASSERT(level.quests[0].inuse);
    T_STREQ(level.quests[0].title, "Saved quest");
    T_ASSERT(!level.quests[1].inuse);
    T_ASSERT(!level.quests[2].inuse);
    remove(filename);
}

/* Deterministic stand-in for game_test_media.ModelIndex: each distinct path gets 91 + its first-seen slot,
 * so a test can prove which authored path a restored index was registered from. */
static int save_test_model_index(cstring_t filename, bool insert) {
    if (!filename) return 0;
    FOR_LOOP(i, 4) {
        if (!save_test_model_paths[i][0]) { if (!insert) return 0; strlcpy(save_test_model_paths[i], filename, MAX_PATHLEN); }
        if (!strcmp(save_test_model_paths[i], filename)) return 91 + (int)i;
    }
    return 0;
}

static int save_test_model_index_fn(cstring_t filename) { return save_test_model_index(filename, true); }

static bool save_test_read_with_model_stub(cstring_t filename) {
    int (*old_model_index)(cstring_t) = game_test_media.ModelIndex;
    bool loaded;
    memset(save_test_model_paths, 0, sizeof(save_test_model_paths));
    game_test_media.ModelIndex = save_test_model_index_fn;
    loaded = ReadGame(filename);
    game_test_media.ModelIndex = old_model_index;
    return loaded;
}

TEST(wc3_save, ordinary_unit_model_is_reregistered_after_load) {
    cstring_t const filename = Test_TempPath("wc3-save-unit-model.bin");
    PATHSTR model_filename;
    edict_t *unit;

    reset_entities();
    setup_test_world();
    unit = alloc_test_unit(MAKEFOURCC('h', 'f', 'o', 'o'), 0.0f, 0.0f);
    T_ASSERT(unit->data.UnitUI && unit->data.UnitUI->modelFile);
    if (!unit->data.UnitUI || !unit->data.UnitUI->modelFile) return;
    unit->s.flags |= EF_UNIT;
    unit->s.model = 4;
    T_ASSERT(WriteGame(filename));
    T_ASSERT(save_test_read_with_model_stub(filename));
    W3_ModelFile(unit->data.UnitUI->modelFile, model_filename, sizeof(model_filename));
    T_ASSERT(save_test_model_index(model_filename, false) > 0);
    T_EQ(unit->s.model, save_test_model_index(model_filename, false));
    remove(filename);
}

TEST(wc3_save, item_model_is_reregistered_after_load) {
    cstring_t const filename = Test_TempPath("wc3-save-item-model.bin");
    edict_t *item;

    reset_entities();
    setup_test_world();
    item = alloc_test_unit(MAKEFOURCC('r', 'a', 't', 'f'), 32.0f, 64.0f);
    SP_SpawnItem(item);
    T_ASSERT(item->data.ItemData->file && item->s.model);
    item->s.model = 4;
    T_ASSERT(WriteGame(filename));
    T_ASSERT(save_test_read_with_model_stub(filename));
    T_ASSERT(save_test_model_index(item->data.ItemData->file, false) > 0);
    T_EQ(item->s.model, save_test_model_index(item->data.ItemData->file, false));
    remove(filename);
}

TEST(wc3_save, polymorphed_unit_rebinds_form_and_original_models_after_load) {
    static char const ui_slk[] =
        "C;Y1;X1;K\"unitUIID\"\nC;Y1;X2;K\"file\"\n"
        "C;Y2;X1;K\"hfoo\"\nC;Y2;X2;K\"TestUI\\\\Models\\\\footman.mdx\"\n"
        "C;Y3;X1;K\"opeo\"\nC;Y3;X2;K\"TestUI\\\\Models\\\\sheep.mdx\"\nE\n";
    cstring_t const filename = Test_TempPath("wc3-save-polymorph-model.bin");
    slkTestData_t *rows = parse_slk_string(ui_slk), *old;
    PATHSTR original, form;
    edict_t *unit;

    reset_entities();
    setup_test_world();
    old = G_SetSLKRows("UnitUI", rows);
    unit = alloc_test_unit(MAKEFOURCC('h', 'f', 'o', 'o'), 0.0f, 0.0f);
    unit->s.flags |= EF_UNIT;
    polymorph_t *morph = G_AddPolymorph(unit);
    morph->form_type = MAKEFOURCC('o', 'p', 'e', 'o');
    morph->original_model = 4;
    unit->s.model = 5;
    T_ASSERT(WriteGame(filename));
    T_ASSERT(save_test_read_with_model_stub(filename));
    W3_ModelFile(G_UnitUI(unit->class_id)->modelFile, original, sizeof(original));
    W3_ModelFile(G_UnitUI(MAKEFOURCC('o', 'p', 'e', 'o'))->modelFile, form, sizeof(form));
    T_ASSERT(original[0] && form[0] && strcmp(original, form));
    T_ASSERT(save_test_model_index(original, false) > 0 && save_test_model_index(form, false) > 0);
    morph = G_GetPolymorph(unit);
    T_NOT_NULL(morph);
    if (morph) T_EQ(morph->original_model, save_test_model_index(original, false));
    T_EQ(unit->s.model, save_test_model_index(form, false));
    G_SetSLKRows("UnitUI", old); free_slk_rows(rows);
    remove(filename);
}

TEST(wc3_save, missile_attack_projectile_models_are_reregistered_after_load) {
    static char const profile_slk[] =
        "C;Y1;X1;K\"id\"\nC;Y1;X2;K\"Missileart\"\n"
        "C;Y2;X1;K\"hfoo\"\nC;Y2;X2;K\"TestUI\\\\Missiles\\\\arrow.mdx\"\nE\n";
    cstring_t const filename = Test_TempPath("wc3-save-projectile-model.bin");
    slkTestData_t *rows = parse_slk_string(profile_slk), *old = G_SetProfileRows(rows);
    edict_t *unit;

    reset_entities();
    setup_test_world();
    unit = alloc_test_unit(MAKEFOURCC('h', 'f', 'o', 'o'), 0.0f, 0.0f);
    unit->s.flags |= EF_UNIT;
    unit->unit_state->attack1.weapon = WPN_MISSILE; unit->unit_state->attack1.projectile.model = 6;
    unit->unit_state->attack2.weapon = WPN_ARTILLERY; unit->unit_state->attack2.projectile.model = 7;
    T_ASSERT(WriteGame(filename));
    T_ASSERT(save_test_read_with_model_stub(filename));
    T_ASSERT(save_test_model_index(unit->data.UnitProfile->attack[0].art, false) > 0);
    T_ASSERT(save_test_model_index(unit->data.UnitProfile->attack[1].art, false) > 0);
    T_EQ(unit->unit_state->attack1.projectile.model, save_test_model_index(unit->data.UnitProfile->attack[0].art, false));
    T_EQ(unit->unit_state->attack2.projectile.model, save_test_model_index(unit->data.UnitProfile->attack[1].art, false));
    G_SetProfileRows(old); free_slk_rows(rows);
    remove(filename);
}

TEST(wc3_save, moon_glaive_mbounce_missile_art_survives_save_load) {
    static char const profile_slk[] =
        "C;Y1;X1;K\"id\"\nC;Y1;X2;K\"Missileart\"\n"
        "C;Y2;X1;K\"hfoo\"\nC;Y2;X2;K\"TestUI\\\\Missiles\\\\glaive.mdx\"\nE\n";
    cstring_t const filename = Test_TempPath("wc3-save-mbounce-art.bin");
    slkTestData_t *rows = parse_slk_string(profile_slk), *old = G_SetProfileRows(rows);
    edict_t *unit;

    reset_entities();
    setup_test_world();
    unit = alloc_test_unit(MAKEFOURCC('h', 'f', 'o', 'o'), 0.0f, 0.0f);
    unit->s.flags |= EF_UNIT;
    unit->unit_state->attack1.weapon = WPN_MBOUNCE;
    unit->unit_state->attack1.projectile.model = 99;
    T_ASSERT(WriteGame(filename));
    T_ASSERT(save_test_read_with_model_stub(filename));
    T_ASSERT(save_test_model_index(unit->data.UnitProfile->attack[0].art, false) > 0);
    T_EQ(unit->unit_state->attack1.projectile.model,
         save_test_model_index(unit->data.UnitProfile->attack[0].art, false));
    G_SetProfileRows(old); free_slk_rows(rows);
    remove(filename);
}

TEST(wc3_save, impaling_bolt_aline_missile_art_survives_save_load) {
    static char const profile_slk[] =
        "C;Y1;X1;K\"id\"\nC;Y1;X2;K\"Missileart\"\n"
        "C;Y2;X1;K\"hfoo\"\nC;Y2;X2;K\"TestUI\\\\Missiles\\\\glaive.mdx\"\nE\n";
    cstring_t const filename = Test_TempPath("wc3-save-aline-art.bin");
    slkTestData_t *rows = parse_slk_string(profile_slk), *old = G_SetProfileRows(rows);
    edict_t *unit;

    reset_entities();
    setup_test_world();
    unit = alloc_test_unit(MAKEFOURCC('h', 'f', 'o', 'o'), 0.0f, 0.0f);
    unit->s.flags |= EF_UNIT;
    unit->unit_state->attack1.weapon = WPN_ALINE;
    unit->unit_state->attack1.projectile.model = 99;
    T_ASSERT(WriteGame(filename));
    T_ASSERT(save_test_read_with_model_stub(filename));
    T_ASSERT(save_test_model_index(unit->data.UnitProfile->attack[0].art, false) > 0);
    T_EQ(unit->unit_state->attack1.projectile.model,
         save_test_model_index(unit->data.UnitProfile->attack[0].art, false));
    G_SetProfileRows(old); free_slk_rows(rows);
    remove(filename);
}

TEST(wc3_save, fog_exploration_round_trips_and_visibility_restarts_clear) {
    cstring_t const filename = Test_TempPath("wc3-save-fow.bin");
    uint32_t const index = 0;

    reset_entities();
    setup_test_world();
    G_FowInit();
    T_ASSERT(level.fow.width && level.fow.height);
    if (!level.fow.width || !level.fow.height) return;
    level.fow.players[0].explored[index] = 1;
    level.fow.players[0].visible[index] = 1;
    G_FowRevealEntireMapTimed(0, 1.25f);
    T_ASSERT(level.fow.omniscience_until[0] > G_Time());
    T_ASSERT(WriteGame(filename));

    level.fow.players[0].explored[index] = 0;
    level.fow.players[0].visible[index] = 1;
    level.fow.omniscience_until[0] = 0;
    T_ASSERT(ReadGame(filename));
    T_ASSERT(level.fow.players[0].explored[index]);
    T_ASSERT(!level.fow.players[0].visible[index]);
    T_ASSERT(level.fow.players[0].dirty_visible_rows[0]);
    T_ASSERT(level.fow.players[0].dirty_explored_rows[0]);
    T_ASSERT(level.fow.omniscience_until[0] > G_Time());
#ifdef WC3_FOW_PACKED_MASK
    T_ASSERT(level.fow.players[0].packed_explored[0] & 1u);
    T_ASSERT(!(level.fow.players[0].packed_visible[0] & 1u));
#endif
    remove(filename);
    G_FowShutdown();
}

static bool write_save_fixture_header(cstring_t source_path, cstring_t output_path, uint32_t version, uint32_t edict_size) {
    uint8_t buffer[4096];
    saveHeader_t header;
    long payload;
    FILE *source = fopen(source_path, "rb"), *output = NULL;
    if (!source || fseek(source, 0, SEEK_END) || (payload = ftell(source)) < (long)sizeof(saveFooter_t) ||
        fseek(source, 0, SEEK_SET) || !LoadBytes(source, &header, sizeof(header))) goto fail;
    payload -= sizeof(saveFooter_t);
    header.version = version;
    header.edict_size = edict_size;
    output = fopen(output_path, "w+b");
    if (!output || !SaveBytes(output, &header, sizeof(header))) goto fail;
    for (long remaining = payload - (long)sizeof(header); remaining > 0;) {
        size_t size = MIN((size_t)remaining, sizeof(buffer));
        if (!LoadBytes(source, buffer, size) || !SaveBytes(output, buffer, size)) goto fail;
        remaining -= (long)size;
    }
    if (!WriteFooter(output)) goto fail;
    fclose(source); fclose(output);
    return true;
fail:
    if (source) fclose(source);
    if (output) fclose(output);
    remove(output_path);
    return false;
}

TEST(wc3_save, rejects_previous_combat_cargo_format_before_restoring_world) {
    cstring_t filename = Test_TempPath("save-current-format.bin");
    cstring_t old_filename = Test_TempPath("save-previous-combat-cargo-format.bin");
    saveHeader_t header;
    char map[sizeof(((saveHeader_t *)0)->map_path)];
    setup_test_world();
    reset_entities();
    edict_t *unit = alloc_test_unit(MAKEFOURCC('h','f','o','o'), 0, 0);
    T_ASSERT(WriteGame(filename));
    FILE *f = fopen(filename, "rb");
    T_NOT_NULL(f);
    if (!f) return;
    T_ASSERT(LoadBytes(f, &header, sizeof(header)));
    fclose(f);
    T_ASSERT(write_save_fixture_header(filename, old_filename, 56, header.edict_size));
    unit->user_data = 777;
    T_ASSERT(!G_GetSaveMap(old_filename, map, sizeof(map)));
    T_ASSERT(!ReadGame(old_filename));
    T_EQ(unit->user_data, 777);
    remove(filename); remove(old_filename);
}

TEST(wc3_save, rejects_version_77_after_cinematic_portrait_format_change) {
    cstring_t filename = Test_TempPath("save-portrait-format-current.bin");
    cstring_t previous_filename = Test_TempPath("save-portrait-format-v77.bin");
    saveHeader_t header;
    char map[sizeof(((saveHeader_t *)0)->map_path)];

    setup_test_world();
    reset_entities();
    T_ASSERT(WriteGame(filename));
    FILE *f = fopen(filename, "rb");
    T_NOT_NULL(f);
    if (!f) return;
    T_ASSERT(LoadBytes(f, &header, sizeof(header)));
    fclose(f);
    T_EQ(header.version, save_version);
    T_ASSERT(write_save_fixture_header(filename, previous_filename, 77, header.edict_size));
    T_ASSERT(!G_GetSaveMap(previous_filename, map, sizeof(map)));
    T_ASSERT(!ReadGame(previous_filename));
    remove(filename); remove(previous_filename);
}

TEST(wc3_save, rejects_layout_mismatch_before_selecting_map) {
    cstring_t filename = Test_TempPath("save-current-layout.bin");
    cstring_t bad_filename = Test_TempPath("save-layout-mismatch.bin");
    char map[sizeof(((saveHeader_t *)0)->map_path)];
    setup_test_world();
    reset_entities();
    T_ASSERT(WriteGame(filename));
    T_ASSERT(write_save_fixture_header(filename, bad_filename, save_version, sizeof(edict_t) - 1));
    T_ASSERT(!G_GetSaveMap(bad_filename, map, sizeof(map)));
    T_ASSERT(!ReadGame(bad_filename));
    remove(filename); remove(bad_filename);
}

/* PF-06: save the active order and committed position, not a stale
 * local route or a pre-load path-map generation. Rebuild navigation after
 * loading without resetting the point order to its original starting spot. */
TEST(wc3_save, mid_route_move_rebuilds_transient_path_after_load) {
    cstring_t filename = Test_TempPath("wc3-mid-route-save.bin");
    setup_test_world();
    reset_entities();
    edict_t *unit = alloc_test_unit(MAKEFOURCC('h','p','e','a'), 64, 64);
    uint32_t const number = unit->s.number;
    vec2_t const dest = {384.0f, 64.0f};
    unit->stand = unit_stand;
    unit_stand(unit);
    T_ASSERT(unit_issueorder(unit, "move", &dest));
    T_NOT_NULL(unit->movement);
    T_NOT_NULL(unit->goalentity);
    vec2_t const committed = {112.0f, 64.0f};
    unit->s.origin2 = committed;
    unit->s.origin.x = committed.x;
    unit->s.origin.y = committed.y;
    gi.LinkEntity(unit);
    uint32_t const target_generation = unit->movement->active_move_goal_generation;
    unit->movement->local_route.valid = true;
    unit->movement->local_route.count = 1;
    unit->movement->local_route.points[0] = (vec2_t){224, 128};
    unit->movement->local_route.map_revision = UINT32_MAX;
    unit->movement->path.valid = true;
    unit->movement->path.waypoint = (vec2_t){224, 128};
    unit->movement->route_resume_valid = true;
    unit->movement->route_resume_active = true;
    unit->movement->heading = 3.14159265f;

    T_ASSERT(WriteGame(filename));
    T_ASSERT(ReadGame(filename));
    unit = g_edicts + number;
    T_NOT_NULL(unit->movement);
    T_NOT_NULL(unit->goalentity);
    T_FEQ(unit->s.origin2.x, committed.x, 0.01f);
    T_FEQ(unit->s.origin2.y, committed.y, 0.01f);
    T_EQ(unit->movement->active_move_goal_generation, target_generation);
    T_EQ(unit->goalentity->route->serial, target_generation);
    T_FEQ(unit->goalentity->s.origin2.x, dest.x, 0.01f);
    T_ASSERT(!unit->movement->local_route.valid);
    T_ASSERT(!unit->movement->path.valid);
    T_ASSERT(!unit->movement->route_resume_valid);
    T_ASSERT(!unit->movement->route_resume_active);
    T_EQ(unit->movement->flow_generation, 0u);
    T_NOT_NULL(unit->currentmove);
    T_NOT_NULL(unit->currentmove->think);

    /* The first resumed update must never move farther than the live step
     * budget, regardless of whether routing has a result yet. */
    float const max_step = unit_movedistance(unit);
    unit->currentmove->think(unit);
    T_ASSERT(Vector2_distance(&unit->s.origin2, &committed) <= max_step + 0.01f);
    remove(filename);
}

TEST(wc3_save, group_move_queued_leg_survives_roundtrip) {
    cstring_t filename = Test_TempPath("wc3-group-move-save.bin");
    setup_test_world();
    reset_entities();
    edict_t *unit = alloc_test_unit(MAKEFOURCC('h','p','e','a'), 64, 64);
    uint32_t const number = unit->s.number;
    G_BeginMovement(unit);
    G_InitUnitOrders(unit);
    level.next_group_move_id = 919;
    unit->movement->group_move_id = 918;
    unit->movement->group_goal = (vec2_t){ 400, 200 };
    unit->movement->group_speed = 190;
    unit->movement->group_speed_checked = true;
    unit->movement->group_speed_checked_at = 500;
    unit->orders->queue.count = 1;
    unitOrder_t *queued = &unit->orders->queue.entries[0];
    strcpy(queued->order, "move");
    queued->target_type = UNIT_ORDER_TARGET_POINT;
    queued->point = (vec2_t){ 500, 205 };
    queued->group_goal = (vec2_t){ 500, 200 };
    queued->group_move_id = 919;
    queued->group_speed = 175;
    T_ASSERT(WriteGame(filename));
    T_ASSERT(ReadGame(filename));
    unit = g_edicts + number;
    T_EQ(level.next_group_move_id, 919u);
    T_NOT_NULL(unit->movement);
    T_EQ(unit->movement->group_move_id, 918u);
    T_FEQ(unit->movement->group_goal.x, 400.0f, 0.01f);
    T_ASSERT(!unit->movement->group_speed_checked);
    T_EQ(unit->movement->group_speed_checked_at, 0u);
    T_FEQ(unit->movement->group_last_effective_speed, 0.0f, 0.01f);
    T_NOT_NULL(unit->orders);
    T_EQ(unit->orders->queue.count, 1u);
    queued = &unit->orders->queue.entries[unit->orders->queue.head];
    T_EQ(queued->group_move_id, 919u);
    T_FEQ(queued->point.y, 205.0f, 0.01f);
    T_FEQ(queued->group_goal.y, 200.0f, 0.01f);
    remove(filename);
}

TEST(wc3_save, patrol_continuation_and_follow_identity_roundtrip) {
    cstring_t filename = Test_TempPath("wc3-patrol-continuation-save.bin");
    setup_test_world();
    reset_entities();
    edict_t *unit = alloc_test_unit(MAKEFOURCC('h','f','o','o'), 32, 32);
    edict_t *ally = alloc_test_unit(MAKEFOURCC('h','f','o','o'), 64, 32);
    uint32_t const slot = unit->s.number, target_slot = ally->s.number;
    G_InitUnitOrders(unit);
    unit->orders->patrol_resume_pending = true;
    unit->orders->patrol_resume_owner_spawn = unit->spawn_time;
    unit->orders->patrol_resume_a = (vec2_t){ 32, 32 };
    unit->orders->patrol_resume_b = (vec2_t){ 800, 40 };
    unit->orders->patrol_resume_to_b = false;
    unit->orders->follow_target = ally;
    unit->orders->follow_target_spawn_time = ally->spawn_time;
    unit->orders->queue.count = 1;
    strcpy(unit->orders->queue.entries[0].order, "move");
    unit->orders->queue.entries[0].target_type = UNIT_ORDER_TARGET_POINT;
    unit->orders->queue.entries[0].point = (vec2_t){ 450, 45 };
    T_ASSERT(WriteGame(filename));
    T_ASSERT(ReadGame(filename));
    unit = g_edicts + slot;
    ally = g_edicts + target_slot;
    T_NOT_NULL(unit->orders);
    T_ASSERT(unit->orders->patrol_resume_pending);
    T_FEQ(unit->orders->patrol_resume_b.x, 800.0f, 0.01f);
    T_ASSERT(!unit->orders->patrol_resume_to_b);
    T_EQ(unit->orders->patrol_resume_owner_spawn, unit->spawn_time);
    T_ASSERT(unit->orders->follow_target == ally);
    T_EQ(unit->orders->follow_target_spawn_time, ally->spawn_time);
    T_EQ(unit->orders->queue.count, 1u);
    remove(filename);
}

TEST(wc3_save, rejects_prior_save_versions) {
    PATHSTR filename;
    /* The version fixtures wrap Test_TempPath's ring; retain the source path independently. */
    strlcpy(filename, Test_TempPath("wc3-save-prior-format.bin"), sizeof(filename));
    reset_entities();
    setup_test_world();
    T_ASSERT(WriteGame(filename));
    for (uint32_t version = 39; version < save_version; version++) {
        PATHSTR name;
        cstring_t old_path;
        snprintf(name, sizeof(name), "wc3-save-version-%u.bin", version);
        old_path = Test_TempPath(name);
        T_ASSERT(write_save_fixture_header(filename, old_path, version, sizeof(edict_t)));
        T_NE(save_version, version);
        T_ASSERT(!ReadGame(old_path));
        remove(old_path);
    }
    remove(filename);
}

TEST(wc3_save, cargo_unload_rejects_unallocated_goal_index) {
    setup_test_world();
    reset_entities();
    edict_t *unit = alloc_test_unit(MAKEFOURCC('h','f','o','o'), 0, 0);
    int const index = globals.num_edicts;
    FILE *f = tmpfile();
    T_NOT_NULL(f);
    if (!f) return;
    unitOrders_t saved;
    T_ASSERT(WritePool(f, &save_pools[0]));
    T_ASSERT(fseek(f, sizeof(uint32_t) * 2, SEEK_SET) == 0 && LoadPacked(f, &saved, sizeof(saved)));
    T_ASSERT(getc(f) == EOF); /* no strings follow */
    memcpy((uint8_t *)&saved + offsetof(unitOrders_t, cargo_unload_goal), &index, sizeof(index));
    T_ASSERT(fseek(f, sizeof(uint32_t) * 2, SEEK_SET) == 0 && SavePacked(f, &saved, sizeof(saved)));
    rewind(f);
    G_FreeOrders(unit);
    T_ASSERT(!ReadPool(f, &save_pools[0]));
    fclose(f);
}

TEST(wc3_save, cargo_unload_rejects_foreign_goal_pointer) {
    cstring_t filename = Test_TempPath("save-foreign-cargo-goal.bin");
    setup_test_world();
    reset_entities();
    edict_t *unit = alloc_test_unit(MAKEFOURCC('h','f','o','o'), 0, 0);
    unit->orders->cargo_unload_goal = (edict_t *)(uintptr_t)1;
    T_ASSERT(!WriteGame(filename));
    unit->orders->cargo_unload_goal = NULL;
    remove(filename);
}

TEST(wc3_save, failed_overwrite_preserves_previous_committed_save) {
    cstring_t filename = Test_TempPath("save-preserves-prior-commit.bin");
    FILE *f;
    edict_t *unit;
    reset_entities();
    setup_test_world();
    T_ASSERT(WriteGame(filename));
    f = fopen(filename, "rb");
    T_NOT_NULL(f);
    if (f) { T_ASSERT(ReadFooter(f)); fclose(f); }
    unit = alloc_test_unit(MAKEFOURCC('h','f','o','o'), 0, 0);
    unit->orders->cargo_unload_goal = (edict_t *)(uintptr_t)1;
    T_ASSERT(!WriteGame(filename));
    unit->orders->cargo_unload_goal = NULL;
    f = fopen(filename, "rb");
    T_NOT_NULL(f);
    if (f) { T_ASSERT(ReadFooter(f)); fclose(f); }
    T_ASSERT(ReadGame(filename));
    remove(filename);
}

TEST(wc3_save, elevator_occluder_and_pending_animation_round_trip) {
    static cstring_t const slk =
        "ID;PWXL;N;E\n"
        "C;Y1;X1;K\"ID\"\n"
        "C;Y1;X2;K\"file\"\n"
        "C;Y2;X1;K\"DTrx\"\n"
        "C;Y2;X2;K\"Doodads/Cinematic/ElevatorPuzzle/ElevatorPuzzle.mdx\"\n"
        "E\n";
    cstring_t const filename = Test_TempPath("save-elevator-state.bin");
    slkTestData_t *rows = parse_slk_string(slk);
    slkTestData_t *saved;
    edict_t *deck;
    int index;

    reset_entities();
    setup_test_world();
    saved = G_SetSLKRows("DestructableData", rows);
    deck = G_Spawn();
    index = (int)(deck - g_edicts);
    deck->class_id = MAKEFOURCC('D', 'T', 'r', 'x');
    deck->s.class_id = deck->class_id;
    G_BindEntityData(deck);
    G_AddDestructable(deck);
    G_GetDestructable(deck)->occluder_height = 256.0f;
    deck->queued_animation = G_InternAnimationName("stand third");
    T_ASSERT(WriteGame(filename));
    G_GetDestructable(deck)->occluder_height = 0.0f;
    deck->queued_animation = "";
    T_ASSERT(ReadGame(filename));
    deck = &g_edicts[index];
    T_NOT_NULL(G_GetDestructable(deck));
    if (G_GetDestructable(deck)) T_FEQ(G_GetDestructable(deck)->occluder_height, 256.0f, 0.001f);
    T_STREQ(deck->queued_animation, "stand third");
    remove(filename);
    G_SetSLKRows("DestructableData", saved);
    free_slk_rows(rows);
}

/* Held item bonuses are unit state, not statuses: a load must keep each entry and what the resolver makes of it. */
TEST(wc3_save, held_item_passive_modifiers_round_trip) {
    cstring_t filename = Test_TempPath("save-passive-modifiers.bin");
    unitPassiveModifier_t const gloves = { .code = MAKEFOURCC('A','I','s','x'), .mod = { .type =
        WC3_STATUS_MOD_ATTACK_SPEED_PERCENT, .family = MAKEFOURCC('A','I','a','s'), .policy = WC3_STATUS_MOD_ADD,
        .value = 0.15f, .owner = WC3_STATUS_MOD_OWNER_AUTHORED } };
    unitPassiveModifier_t const boots = { .code = MAKEFOURCC('A','0','b','t'), .mod = { .type =
        WC3_STATUS_MOD_MOVE_SPEED_FLAT, .family = MAKEFOURCC('A','I','m','s'), .policy =
        WC3_STATUS_MOD_STRONGEST_POSITIVE, .value = 110.0f, .owner = WC3_STATUS_MOD_OWNER_AUTHORED } };
    setup_test_world();
    reset_entities();
    edict_t *unit = alloc_test_unit(MAKEFOURCC('H','p','a','l'), 0, 0);
    int const index = unit - g_edicts;
    T_ASSERT(unit_addpassivemodifier(unit, &gloves));
    T_ASSERT(unit_addpassivemodifier(unit, &boots));
    T_ASSERT(WriteGame(filename));
    T_ASSERT(unit_removepassivemodifier(unit, &gloves));
    T_ASSERT(unit_removepassivemodifier(unit, &boots));
    T_ASSERT(ReadGame(filename));
    unit = g_edicts + index;
    T_EQ(unit->unit_state->passive_count, 2u);
    T_FEQ(unit_status_modifier_total(unit, WC3_STATUS_MOD_ATTACK_SPEED_PERCENT), 0.15f, 0.001f);
    T_FEQ(unit_status_modifier_total(unit, WC3_STATUS_MOD_MOVE_SPEED_FLAT), 110.0f, 0.001f);
    /* The loaded entries are the ones a later drop takes back. */
    T_ASSERT(unit_removepassivemodifier(unit, &boots));
    T_FEQ(unit_status_modifier_total(unit, WC3_STATUS_MOD_MOVE_SPEED_FLAT), 0.0f, 0.001f);
}

/* A script's per-unit cooldown and its "no supply usage" switch are unit state a load must keep. */
TEST(wc3_save, unit_cooldown_sets_and_food_switch_round_trip) {
    cstring_t filename = Test_TempPath("save-cooldown-sets.bin");
    uint32_t const clap = MAKEFOURCC('A','H','t','c');
    setup_test_world();
    reset_entities();
    edict_t *unit = alloc_test_unit(MAKEFOURCC('h','f','o','o'), 0, 0);
    int const index = unit - g_edicts;
    T_ASSERT(S_SpellSetUnitCooldown(unit, clap, 2, 9.25f));
    G_SetUnitUseFood(unit, false);
    T_ASSERT(WriteGame(filename));
    S_SpellForgetUnitCooldowns(unit, clap);
    G_SetUnitUseFood(unit, true);
    T_ASSERT(ReadGame(filename));
    unit = g_edicts + index;
    T_FEQ(S_SpellUnitCooldown(unit, clap, 2), 9.25f, 0.001f);
    T_ASSERT(G_GetFood(unit) && G_GetFood(unit)->nofood);
}

TEST(wc3_save, current_combat_cargo_state_round_trips_without_migration) {
    cstring_t filename = Test_TempPath("save-current-combat-cargo.bin");
    setup_test_world();
    reset_entities();
    edict_t *unit = alloc_test_unit(MAKEFOURCC('h','f','o','o'), 0, 0);
    edict_t *goal = alloc_test_unit(MAKEFOURCC('h','f','o','o'), 64, 64);
    int const index = unit - g_edicts, goal_index = goal - g_edicts;
    unit->unit_state->attack_cooldown_end_time = 12000;
    unit->unit_state->attack_backswing_end_time = 9000;
    unit->unit_state->attack_target_spawn_time = goal->spawn_time;
    unit->unit_state->war_club_ability = MAKEFOURCC('A','g','r','a');
    unit->unit_state->war_club_attacks_remaining = 7;
    unit->orders->cargo_unload_pending = true;
    unit->orders->cargo_unload_ability = MAKEFOURCC('A','t','d','p');
    unit->orders->cargo_unload_goal = goal;
    unit->orders->cargo_unload_goal_spawn_time = goal->spawn_time;
    unit->orders->wisp_egress_tree = goal;
    unit->orders->wisp_egress_tree_spawn_time = goal->spawn_time;
    unit->orders->wisp_egress_target = (vec2_t){ -32.0f, 48.0f };
    unit->orders->wisp_egress_active = true;
    unit->orders->wisp_egress_target_valid = true;
    unit->unitinfo.PropWindow = 0.0f;
    T_ASSERT(WriteGame(filename));
    unit->unit_state->attack_cooldown_end_time = G_Time();
    unit->orders->cargo_unload_pending = false;
    unit->orders->cargo_unload_goal = NULL;
    unit->orders->wisp_egress_tree = NULL;
    unit->orders->wisp_egress_active = false;
    unit->orders->wisp_egress_target_valid = false;
    unit->unitinfo.PropWindow = 1.0f;
    T_ASSERT(ReadGame(filename));
    unit = g_edicts + index;
    goal = g_edicts + goal_index;
    T_ASSERT((int32_t)(unit->unit_state->attack_cooldown_end_time - G_Time()) > 0);
    T_EQ(unit->unit_state->attack_cooldown_end_time, 12000);
    T_EQ(unit->unit_state->attack_backswing_end_time, 9000);
    T_EQ(unit->unit_state->attack_target_spawn_time, goal->spawn_time);
    T_EQ(unit->unit_state->war_club_ability, MAKEFOURCC('A','g','r','a'));
    T_EQ(unit->unit_state->war_club_attacks_remaining, 7u);
    T_FEQ(unit->unitinfo.PropWindow, 0.0f, 0.001f);
    T_ASSERT(unit->orders->cargo_unload_pending);
    T_EQ(unit->orders->cargo_unload_ability, MAKEFOURCC('A','t','d','p'));
    T_EQ(unit->orders->cargo_unload_goal, goal);
    T_EQ(unit->orders->cargo_unload_goal_spawn_time, goal->spawn_time);
    T_ASSERT(unit->orders->wisp_egress_active);
    T_ASSERT(unit->orders->wisp_egress_target_valid);
    T_EQ(unit->orders->wisp_egress_tree, goal);
    T_EQ(unit->orders->wisp_egress_tree_spawn_time, goal->spawn_time);
    T_FEQ(unit->orders->wisp_egress_target.x, -32.0f, 0.001f);
    T_FEQ(unit->orders->wisp_egress_target.y, 48.0f, 0.001f);
    remove(filename);
}

/* Mana Flare keeps its per-channel retaliation deadline in the Bmfl status. */
TEST(wc3_save, mana_flare_status_deadline_round_trips) {
    cstring_t filename = Test_TempPath("save-mana-flare-deadline.bin");
    edict_t *unit;
    heroabilitystatus_t *status;
    int index;

    setup_test_world();
    reset_entities();
    level.time = 1000;
    unit = alloc_test_unit(MAKEFOURCC('e','f','d','r'), 0, 0);
    index = unit - g_edicts;
    T_ASSERT(unit_addtimedstatus(unit, "Bmfl", 1, 30.0f));
    status = unit_findstatus(unit, MAKEFOURCC('B','m','f','l'));
    T_NOT_NULL(status);
    if (!status) return;
    status->source_ability = MAKEFOURCC('A','m','f','l');
    status->next_tick = 1750;
    status->data = 0;
    T_ASSERT(WriteGame(filename));
    status->next_tick = 0;
    status->source_ability = 0;
    T_ASSERT(ReadGame(filename));
    unit = g_edicts + index;
    status = unit_findstatus(unit, MAKEFOURCC('B','m','f','l'));
    T_NOT_NULL(status);
    if (status) {
        T_EQ(status->source_ability, MAKEFOURCC('A','m','f','l'));
        T_EQ(status->next_tick, 1750);
        T_EQ(status->data, 0);
    }
    remove(filename);
}

TEST(wc3_save, rejects_unexpected_trailing_payload) {
    cstring_t filename = Test_TempPath("save-extra-payload.bin");
    uint32_t const payload[] = { MAKEFOURCC('W','3','E','X'), 1, 0 };
    setup_test_world();
    reset_entities();
    T_ASSERT(WriteGame(filename));
    FILE *f = fopen(filename, "r+b");
    T_NOT_NULL(f);
    if (!f) return;
    T_ASSERT(fseek(f, -(long)sizeof(saveFooter_t), SEEK_END) == 0);
    T_ASSERT(SaveBytes(f, payload, sizeof(payload)));
    T_ASSERT(WriteFooter(f));
    rewind(f);
    T_ASSERT(ReadFooter(f)); /* The failure is a layout mismatch, not a bad checksum. */
    fclose(f);
    T_ASSERT(!ReadGame(filename));
    remove(filename);
}

TEST(wc3_save, current_format_uses_current_entity_layout) {
    cstring_t filename = Test_TempPath("wc3-save-current-envelope.bin");
    saveHeader_t header = { 0 };
    FILE *f;

    reset_entities();
    setup_test_world();
    T_ASSERT(WriteGame(filename));
    f = fopen(filename, "rb");
    T_NOT_NULL(f);
    if (f) {
        T_ASSERT(LoadBytes(f, &header, sizeof(header)));
        fclose(f);
    }
    T_EQ(header.version, save_version);
    T_EQ(header.edict_size, sizeof(edict_t));
    remove(filename);
}

TEST(wc3_save, rejects_mismatched_entity_layout) {
    cstring_t filename = Test_TempPath("wc3-save-waygate-current.bin");
    cstring_t old_path = Test_TempPath("wc3-save-old-edict-size.bin");

    reset_entities();
    setup_test_world();
    T_ASSERT(WriteGame(filename));
    T_ASSERT(write_save_fixture_header(filename, old_path, save_version, sizeof(edict_t) - 1));
    T_ASSERT(!ReadGame(old_path));
    remove(old_path);
    remove(filename);
}

#endif

#ifdef BZ_TESTS
/* Saved payloads retain exact type identity but never process-owned list links. */
TEST(wc3_save, component_links_are_transient_and_wrong_type_is_rejected) {
    reset_entities();
    edict_t *unit = G_Spawn();
    G_AddAvatar(unit);
    waygate_t *gate = G_AddWaygate(unit);
    gate->destination = (vec2_t){128, 256};
    T_NOT_NULL(gate->component.next);
    savePool_t const *pool = NULL;
    FOR_LOOP(i, sizeof(save_pools) / sizeof(save_pools[0]))
        if (save_pools[i].component == COMPONENT_WAYGATE) pool = save_pools + i;
    T_NOT_NULL(pool);
    FILE *f = tmpfile();
    T_NOT_NULL(f);
    if (!f || !pool) { if (f) fclose(f); return; }
    T_ASSERT(WritePool(f, pool));
    rewind(f);
    uint32_t count, index;
    waygate_t saved;
    T_ASSERT(LoadBytes(f, &count, sizeof(count)));
    T_ASSERT(LoadBytes(f, &index, sizeof(index)));
    T_ASSERT(LoadPacked(f, &saved, sizeof(saved)));
    T_EQ(count, 1); T_EQ(index, unit - g_edicts);
    T_EQ(saved.component.id, COMPONENT_WAYGATE);
    T_NULL(saved.component.next);
    T_NOT_NULL(gate->component.next); /* Saving must leave the live owner list intact. */
    saved.component.id = COMPONENT_AVATAR;
    rewind(f);
    T_ASSERT(SaveBytes(f, &count, sizeof(count)));
    T_ASSERT(SaveBytes(f, &index, sizeof(index)));
    T_ASSERT(SavePacked(f, &saved, sizeof(saved)));
    rewind(f);
    G_PoolsReset();
    T_ASSERT(!ReadPool(f, pool));
    T_NULL(unit->components);
    G_PoolsReset(); /* Failed raw reads are reclaimed without gameplay callbacks. */
    fclose(f);
}

/* A truncated final pool also detaches records decoded earlier in the stream. */
TEST(wc3_save, failed_pool_restore_detaches_all_partial_records) {
    size_t const count = sizeof(save_pools) / sizeof(save_pools[0]);
    reset_entities();
    edict_t *unit = alloc_test_unit(MAKEFOURCC('h','p','e','a'), 0, 0);
    FILE *f = tmpfile();
    T_NOT_NULL(f);
    if (!f) return;
    FOR_LOOP(i, count) {
        savePool_t const *pool = save_pools + i;
        if (!SavePoolSlot(unit, pool)) {
            void *slot = SavePoolAlloc(pool);
            AttachPoolSlot(unit, pool, slot);
        }
        if (i + 1 == count) {
            uint32_t count = 1, index = (uint32_t)(unit - g_edicts);
            T_ASSERT(SaveBytes(f, &count, sizeof(count)));
            T_ASSERT(SaveBytes(f, &index, sizeof(index)));
            T_ASSERT(SaveBytes(f, &(uint8_t){0xA5}, 1)); /* truncated raw record */
        } else {
            T_ASSERT(WritePool(f, pool));
        }
    }
    rewind(f);
    T_ASSERT(!ReadPools(f));
    FOR_LOOP(i, count)
        T_NULL(SavePoolSlot(unit, save_pools + i));
    fclose(f);
    G_PoolsReset();
}

/* A valid checksum does not permit trailing payload after the VM snapshot. */
TEST(wc3_save, late_restore_failure_releases_loaded_pools) {
    cstring_t original = Test_TempPath("wc3-owned-valid.bin");
    cstring_t invalid = Test_TempPath("wc3-owned-trailing.bin");
    reset_entities();
    setup_test_world();
    edict_t *unit = alloc_test_unit(MAKEFOURCC('h','p','e','a'), 0, 0);
    G_InitInventory(unit);
    G_InitVisibility(unit);
    T_ASSERT(WriteGame(original));
    FILE *input = fopen(original, "rb");
    FILE *output = fopen(invalid, "w+b");
    T_NOT_NULL(input); T_NOT_NULL(output);
    if (!input || !output) {
        if (input) fclose(input);
        if (output) fclose(output);
        remove(original); remove(invalid);
        return;
    }
    T_EQ(fseek(input, 0, SEEK_END), 0);
    long payload = ftell(input) - (long)sizeof(saveFooter_t);
    rewind(input);
    uint8_t bytes[65536];
    T_ASSERT(payload > 0);
    while (payload > 0) {
        size_t count = MIN((size_t)payload, sizeof(bytes));
        T_ASSERT(LoadBytes(input, bytes, count));
        T_ASSERT(SaveBytes(output, bytes, count));
        payload -= (long)count;
    }
    fputc(0xA5, output);
    T_ASSERT(WriteFooter(output));
    fclose(input); fclose(output);
    T_ASSERT(!ReadGame(invalid));
    FOR_LOOP(i, sizeof(save_pools) / sizeof(save_pools[0]))
        T_NULL(SavePoolSlot(unit, save_pools + i));
    remove(original); remove(invalid);
}

TEST(wc3_save, all_sparse_pools_restore_records_and_entity_references) {
    cstring_t const filename = Test_TempPath("wc3-pools.bin");
    reset_entities();
    G_TestPushDestructableRow(MAKEFOURCC('h','p','e','a')); /* its destructable record needs data to load */
    edict_t *unit = alloc_test_unit(MAKEFOURCC('h','p','e','a'), 0, 0);
    edict_t *target = alloc_test_unit(MAKEFOURCC('h','f','o','o'), 64, 0);
    FOR_LOOP(i, sizeof(save_pools) / sizeof(save_pools[0])) {
        if (SavePoolSlot(unit, save_pools + i)) continue;
        void *slot = SavePoolAlloc(save_pools + i);
        AttachPoolSlot(unit, save_pools + i, slot);
    }

    unit->unit_state->next_status_id = 57;
    unit->unit_state->statuses[0].source = target;
    unit->unit_state->statuses[0].source_spawn_time = target->spawn_time;
    unit->unit_state->hero.xp = 123;
    unit->unit_state->hero.bonus_agi = 5;
    unit->reposition_pending = true;
    unit->arrival = ARRIVAL_ENTER;
    unit->look = MAKE(rangeLook_t, .origin = { 40, 50 }, .found = true);
    unit->vision->forced[3] = 2;
    unit->vision->shared = 1u << 4;
    unit->vision->seen = 1u << 5;
    unit->vision->reveal_until = 7000;
    unit->harvest->lumber = 19;
    unit->inventory->slots[2] = target;
    unit->missile->attack_type = ATK_PIERCE;
    unit->missile->arrow_ability = MAKEFOURCC('A','N','b','a');
    unit->missile->arrow_level = 3;
    unit->missile->reflected = true;
    unit->sound->owner_pending = 17;
    G_GetConstruction(unit)->progress = 13.5f;
    G_GetConstruction(unit)->worker = target;
    G_GetResearch(unit)->upgrade = MAKEFOURCC('R','h','m','e');
    G_GetResearch(unit)->progress = 9.25f;
    G_GetFood(unit)->used = 3;
    G_GetFood(unit)->made = 10;
    G_GetBuildwork(unit)->ability = MAKEFOURCC('A','r','e','p');
    G_GetBuildwork(unit)->gold_wait = 2.5f;
    G_GetShadowMeld(unit)->fade_start = 1750;
    G_GetShadowMeld(unit)->hide_order_active = true;
    G_GetMilitia(unit)->normal_type = MAKEFOURCC('h','p','e','a');
    G_GetRevival(unit)->awaiting = true;
    G_GetRevival(unit)->producer = target;
    G_GetBlightGrowth(unit)->ability = MAKEFOURCC('A','b','l','i');
    G_GetBlightGrowth(unit)->radius = 192.0f;
    G_GetSleep(unit)->sleeping = true;
    G_GetRally(unit)->entity = target;
    G_GetSacrifice(unit)->worker = target;
    G_GetUnsummon(unit)->target = target;
    G_GetWaygate(unit)->destination = (vec2_t){128, 256};
    G_GetWaygate(unit)->active = true;
    G_GetAvatar(unit)->health = 275;
    G_GetPolymorph(unit)->form_type = MAKEFOURCC('o','p','e','o');
    G_GetRaven(unit)->rise_state = RAVEN_RISE_ACTIVE;
    G_GetEnsnare(unit)->phase = ENSNARE_HEIGHT_RISE;
    G_GetArtillery(unit)->area_full = 40.0f;
    G_GetArtillery(unit)->spill_distance = 320.0f;
    G_GetArtillery(unit)->spill_radius = 60.0f;
    G_GetArtillery(unit)->line_origin = (vec2_t){12.0f, 34.0f};
    G_GetArtillery(unit)->tree_attack_allowed = true;
    G_GetCargo(unit)->count = 1;
    G_GetCargo(unit)->units[0] = target;
    G_GetAncientRoot(unit)->mode = ANCIENT_ROOTING;
    G_GetAncientRoot(unit)->approach_goal = target;
    G_GetItem(unit)->charges = 4;
    G_GetItem(unit)->drop_id = MAKEFOURCC('h','f','o','o');
    G_GetItem(unit)->carrier = target;
    G_GetItem(unit)->pending_use_slot = 5;
    FILE *raw = tmpfile();
    T_NOT_NULL(raw);
    if (raw) {
        edict_t saved;
        T_ASSERT(WriteEdict(raw, unit));
        rewind(raw);
        T_ASSERT(LoadPacked(raw, &saved, sizeof(saved)));
        FOR_LOOP(i, sizeof(save_pools) / sizeof(save_pools[0])) {
            T_NULL(SavePoolSlot(&saved, save_pools + i));
            T_NOT_NULL(SavePoolSlot(unit, save_pools + i));
        }
        fclose(raw);
    }
    T_ASSERT(WriteGame(filename));
    G_PoolsReleaseEdict(unit);
    T_ASSERT(ReadGame(filename));
    FOR_LOOP(i, sizeof(save_pools) / sizeof(save_pools[0])) {
        T_NOT_NULL(SavePoolSlot(unit, save_pools + i));
        if (!strcmp(save_pools[i].name, "orders")) T_NOT_NULL(target->orders);
        else if (!strcmp(save_pools[i].name, "unit_state")) T_NOT_NULL(target->unit_state);
        else T_NULL(SavePoolSlot(target, save_pools + i));
    }
    T_EQ(unit->unit_state->next_status_id, 57);
    T_ASSERT(unit->unit_state->statuses[0].source == target);
    T_EQ(unit->unit_state->hero.xp, 123);
    T_EQ(unit->unit_state->hero.bonus_agi, 5);
    T_ASSERT(unit->reposition_pending);
    T_EQ(unit->arrival, ARRIVAL_ENTER);
    T_ASSERT(unit->look.found && unit->look.origin.x == 40 && unit->look.origin.y == 50);
    T_EQ(unit->vision->forced[3], 2);
    T_EQ(unit->vision->shared, 1u << 4);
    T_EQ(unit->vision->seen, 1u << 5);
    T_EQ(unit->vision->reveal_until, 7000);
    T_EQ(unit->harvest->lumber, 19);
    T_ASSERT(G_InventoryItem(unit, 2) == target);
    T_EQ(unit->missile->attack_type, ATK_PIERCE);
    T_EQ(unit->missile->arrow_ability, MAKEFOURCC('A','N','b','a'));
    T_EQ(unit->missile->arrow_level, 3u);
    T_ASSERT(unit->missile->reflected);
    T_EQ(unit->sound->owner_pending, 17);
    T_ASSERT(G_GetConstruction(unit));
    T_FEQ(G_GetConstruction(unit)->progress, 13.5f, 0.001f);
    T_ASSERT(G_GetConstruction(unit)->worker == target);
    T_EQ(G_GetResearch(unit)->upgrade, MAKEFOURCC('R','h','m','e'));
    T_FEQ(G_GetResearch(unit)->progress, 9.25f, 0.001f);
    T_EQ(G_GetFood(unit)->used, 3); T_EQ(G_GetFood(unit)->made, 10);
    T_EQ(G_GetBuildwork(unit)->ability, MAKEFOURCC('A','r','e','p'));
    T_FEQ(G_GetBuildwork(unit)->gold_wait, 2.5f, 0.001f);
    T_EQ(G_GetShadowMeld(unit)->fade_start, 1750);
    T_ASSERT(G_GetShadowMeld(unit)->hide_order_active);
    T_EQ(G_GetMilitia(unit)->normal_type, MAKEFOURCC('h','p','e','a'));
    T_ASSERT(G_HeroAwaitsRevival(unit) && !G_HeroIsReviving(unit));
    T_ASSERT(G_GetRevival(unit)->producer == target);
    T_EQ(G_GetBlightGrowth(unit)->ability, MAKEFOURCC('A','b','l','i'));
    T_FEQ(G_GetBlightGrowth(unit)->radius, 192.0f, 0.001f);
    T_ASSERT(G_GetSleep(unit)->sleeping);
    T_ASSERT(G_GetRally(unit)->entity == target);
    T_ASSERT(G_GetSacrifice(unit)->worker == target);
    T_ASSERT(G_GetUnsummon(unit)->target == target);
    T_ASSERT(G_GetWaygate(unit)->active);
    T_FEQ(G_GetAvatar(unit)->health, 275, 0.001f);
    T_EQ(G_GetAvatar(unit)->component.id, COMPONENT_AVATAR);
    T_EQ(G_GetWaygate(unit)->component.id, COMPONENT_WAYGATE);
    T_EQ(G_GetPolymorph(unit)->form_type, MAKEFOURCC('o','p','e','o'));
    T_EQ(G_GetRaven(unit)->rise_state, RAVEN_RISE_ACTIVE);
    T_EQ(G_GetEnsnare(unit)->phase, ENSNARE_HEIGHT_RISE);
    T_FEQ(G_GetArtillery(unit)->area_full, 40.0f, 0.001f);
    T_FEQ(G_GetArtillery(unit)->spill_distance, 320.0f, 0.001f);
    T_FEQ(G_GetArtillery(unit)->spill_radius, 60.0f, 0.001f);
    T_FEQ(G_GetArtillery(unit)->line_origin.x, 12.0f, 0.001f);
    T_FEQ(G_GetArtillery(unit)->line_origin.y, 34.0f, 0.001f);
    T_ASSERT(G_GetArtillery(unit)->tree_attack_allowed);
    T_FEQ(G_GetWaygate(unit)->destination.x, 128, 0.001f);
    T_FEQ(G_GetWaygate(unit)->destination.y, 256, 0.001f);
    T_EQ(G_GetCargo(unit)->count, 1);
    T_ASSERT(G_GetCargo(unit)->units[0] == target);
    T_EQ(G_GetAncientRoot(unit)->mode, ANCIENT_ROOTING);
    T_ASSERT(G_GetAncientRoot(unit)->approach_goal == target);
    T_EQ(G_GetItem(unit)->component.id, COMPONENT_ITEM);
    T_EQ(G_GetItem(unit)->charges, 4);
    T_EQ(G_GetItem(unit)->drop_id, MAKEFOURCC('h','f','o','o'));
    T_ASSERT(G_GetItem(unit)->carrier == target);
    T_EQ(G_GetItem(unit)->pending_use_slot, 5);
    remove(filename);
    G_TestPopDestructableRow();
}
#endif
