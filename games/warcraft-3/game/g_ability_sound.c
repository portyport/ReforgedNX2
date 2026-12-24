#include "g_local.h"

/* The Effectsound ("Effect Sound") a cast ability's row names, played by the shared cast path where the cast takes
 * effect (issue #603; docs/games/warcraft-3/ability-effect-sounds.md). Only twelve skill files
 * played it before, so 1.29.2's one-shots such as BanishCaster, InnerFireCast and ImpaleCast were silent elsewhere. A
 * handler that still plays the same one-shot in the same frame plays nothing more: cast_sound remembers what this
 * file played until that call takes it. A buff's Effectsoundlooped sounds from its lasting art
 * (G_SpawnStatusEffectTarget). */

/* The one-shot the cast path played last: its ability, frame and game time. Only a call in the same frame can be
 * the handler of that cast, so a stale entry never mutes a later play. */
static struct {
    uint32_t code, frame, time;
} cast_sound;

/* A cast reached its effect, or an item ability was used without a cast (a powerup's pickup, an instant item, #756):
 * play its ability's one-shot at a unit target, a point target or else the caster. Where 1.29.2 places a cast's is
 * not measured; the handlers that played it before used the same places. A pickup's plays at the picker. */
void G_CastEffectSound(edict_t *caster, uint32_t code, spellTarget_t const *st) {
    vec2_t const *at = st->type == SPELL_TARGET_UNIT && st->entity ? &st->entity->s.origin2 :
                       st->type == SPELL_TARGET_POINT ? &st->point : &caster->s.origin2;
    cast_sound.code = 0; /* a second cast of the same ability in this frame plays its own */
    if (!G_AbilityEffectSoundIndex(code, false)) return;
    G_PlayAbilityEffectSound(code, at);
    cast_sound.code = code, cast_sound.frame = level.framenum, cast_sound.time = G_Time();
}

/* Whether the cast path has just played this ability's one-shot for the handler now asking to play it: true once. */
bool G_CastEffectSoundPlayed(uint32_t code) {
    if (!code || cast_sound.code != code || cast_sound.frame != level.framenum || cast_sound.time != G_Time())
        return false;
    cast_sound.code = 0;
    return true;
}
