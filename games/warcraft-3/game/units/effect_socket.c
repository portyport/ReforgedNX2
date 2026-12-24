/*
 * effect_socket.c - the point of a unit's model that an effect hangs on, as the data or a script names it, and the unit
 * that wears the effect (#3133, #3134, #3135).
 *
 * 1.29.2 reads a name word by word and knows 27 words by their first four letters (common/attach_words.h), in lower case
 * only. The data parts its words with commas and takes an unknown one for "origin". A script's words are parted by
 * blanks alone: its "hand,left" is the one word "hand", while "hand left" and "left hand" both ask for the left one. The
 * unit's type adds its Attachmentlinkprops, "alternate" for Metamorphosis and other second forms. The game's renderer
 * finds the point (renderer/r_socket.c), as this module reads no attachment points of models.
 * (tools/parity/probes/input-effect-points.j, input-effect-words.j; Warcraft III.exe 0x489320, 0x4ac720)
 */
#include "g_local.h"
#include "units/effect_draw.h"
#include "games/warcraft-3/common/attach_words.h"

#define SOCKET_NAME 64 // bytes; the words of an asked name for the renderer, which takes at most eight

/* Adds the words of name, parted by any of ends, to out in the spelling of the models' own points. */
static void socket_add(char out[SOCKET_NAME], cstring_t name, cstring_t ends, cstring_t unknown) {
    size_t used = strlen(out);
    for (name += strspn(name, ends); *name; name += strcspn(name, ends), name += strspn(name, ends)) {
        int const word = WC3_AttachWord(name, false);
        cstring_t const text = word < 0 ? unknown : wc3_attach_words[word];
        if (used + strlen(text) + 2 > SOCKET_NAME) return;
        if (used) out[used++] = ' ';
        out[used] = (char)toupper((unsigned char)*text);
        strlcpy(out + used + 1, text + 1, SOCKET_NAME - used - 1);
        used += strlen(text);
    }
}

/* Fix (#3134): "origin" named no point, so art there stood at the unit's own place. Flyers and many buildings have their
 * Origin Ref elsewhere: a Zeppelin's is 73 below, a Lumber Mill's 45 above. */
void G_HangEffect(edict_t *effect, cstring_t name, effectSocket_t kind) {
    char words[SOCKET_NAME] = "", exact[SOCKET_NAME + 1];
    edict_t const *unit = effect->goalentity;
    UnitProfile_t const *profile = unit->data.UnitProfile;
    if (!name || !(unit->svflags & SVF_MONSTER)) return;
    socket_add(words, name, kind == SOCKET_SCRIPT ? " " : ", ", kind == SOCKET_SCRIPT ? WC3_ATTACH_UNKNOWN : "origin");
    if (!*words) return;
    if (profile && profile->attachmentLinkProps) socket_add(words, profile->attachmentLinkProps, ", ", WC3_ATTACH_UNKNOWN);
    snprintf(exact, sizeof(exact), "%c%s", WC3_ATTACH_EXACT, words);
    effect->s.flags |= EF_NAMED_ATTACHMENT;
    effect->s.hover_value = unit->s.number + 1;
    effect->s.name = G_NameConfigstring(kind == SOCKET_DATA_ONE ? exact : words);
    /* Art over the head sat at the unit's radius x 2.5, too high on short models and inside tall ones (issue #605). It
     * keeps that height for a viewer who has the art but not the unit in the scene. */
    if (strncmp(words, "Overhead", 8) || effect->wait != 0.0f) return;
    effect->wait = unit->s.radius * 2.5f;
    effect->s.origin.z += effect->wait;
}

/* goalentity is the unit of living art, which auras, buffs and sleep look for. While its Death plays after DestroyEffect
 * or the end of a buff no search may take it for living art, and the snapshot fields of its point tell the unit. */
edict_t *G_EffectWearer(edict_t const *effect) {
    uint32_t const number = effect->s.hover_value - 1;
    if (effect->goalentity || !(effect->s.flags & EF_NAMED_ATTACHMENT) || number >= (uint32_t)globals.num_edicts)
        return effect->goalentity;
    edict_t *unit = g_edicts + number;
    return unit->inuse && unit->spawn_time == effect->damage ? unit : NULL;
}
