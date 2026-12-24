/*
 * r_socket.c - where art that hangs on a unit is drawn: at the attachment point of the unit's model that the art's name
 * means (#3135, #3134).
 *
 * 1.29.2 knows 27 words in the names of points and in what is asked for (common/attach_words.h). A point must have the
 * first word asked for. Of those that do, the one with the earlier words wins, then the one with fewer words that nobody
 * asked for, then the first in the file: "Hand" is a Footman's right hand, and "Chest" a Knight's rider, not the horse
 * his "Chest Mount Ref" names before it. Art without such a point shows nowhere on a unit. On a building it hangs on the
 * first point of the file, whichever that is. One of several arts of a buff takes only the point with exactly its words.
 * (tools/parity/probes/input-effect-points.j, input-effect-words.j, input-effect-first.j; Warcraft III.exe 0x9630f0)
 * This compared the name with the beginning of a point's, and art without a point stood at the unit's own place.
 */
#include "r_socket.h"
#include "renderer/r_game.h"
#include "games/warcraft-3/common/attach_words.h"

#define SOCKET_WORDS_READ (1u << 31) // bit of mdxAttachment_t.words; the point's name has been read
#define SOCKET_ASKED_MAX 8 // words of an asked name; the data's have two at most, a unit type adds one

/* Scene slot of each entity number, so an attached effect finds its parent unit without scanning the scene:
 * a scan per attachment per pass was O(attachments x entities). Built once per scene array and render time;
 * the first slot with a number wins, as the scan's did. A hit is re-checked against the live array, and a
 * stale index (other array, other time, moved entity) is rebuilt once before reporting a miss. */
static struct {
    renderEntity_t const *scene;
    uint32_t count, time;
    uint16_t epoch;
    uint16_t number_epoch[MAX_GAME_ENTITIES];
    uint16_t number_slot[MAX_GAME_ENTITIES];
} wc3_scene_numbers;

renderEntity_t const *R_W3SceneEntityByNumber(uint32_t number) {
    renderEntity_t const *scene = tr.viewDef.entities;
    uint32_t const count = MIN(tr.viewDef.num_entities, (uint32_t)MAX_GAME_ENTITIES);
    if (!scene || number >= MAX_GAME_ENTITIES) return NULL;
    FOR_LOOP(pass, 2) {
        bool const current = wc3_scene_numbers.scene == scene && wc3_scene_numbers.count == count &&
                             wc3_scene_numbers.time == tr.viewDef.time;
        if (current && wc3_scene_numbers.number_epoch[number] == wc3_scene_numbers.epoch) {
            renderEntity_t const *hit = scene + wc3_scene_numbers.number_slot[number];
            if (hit->number == number) return hit;
        } else if (current) {
            return NULL;
        }
        if (pass) break;
        if (++wc3_scene_numbers.epoch == 0) {
            memset(wc3_scene_numbers.number_epoch, 0, sizeof(wc3_scene_numbers.number_epoch));
            wc3_scene_numbers.epoch = 1;
        }
        wc3_scene_numbers.scene = scene;
        wc3_scene_numbers.count = count;
        wc3_scene_numbers.time = tr.viewDef.time;
        FOR_LOOP(i, count) {
            uint32_t const n = scene[i].number;
            if (n >= MAX_GAME_ENTITIES || wc3_scene_numbers.number_epoch[n] == wc3_scene_numbers.epoch) continue;
            wc3_scene_numbers.number_epoch[n] = wc3_scene_numbers.epoch;
            wc3_scene_numbers.number_slot[n] = (uint16_t)i;
        }
    }
    return NULL;
}

/* Takes the next word off a name: its bit, 0 for an unknown one ("Ref", "-"). False at the end. */
static bool socket_next_word(cstring_t *name, uint32_t *bit) {
    while (**name == ' ') (*name)++;
    if (!**name) return false;
    int const word = WC3_AttachWord(*name, true);
    *bit = word < 0 ? 0 : 1u << word;
    while (**name && **name != ' ') (*name)++;
    return true;
}

/* A point's words as bits. Read once and kept, as every pass asks for each art. */
static uint32_t socket_own_words(mdxAttachment_t *point) {
    cstring_t name = point->node.name;
    uint32_t bit;
    if (!point->words) {
        point->words = SOCKET_WORDS_READ;
        while (socket_next_word(&name, &bit)) point->words |= bit;
    }
    return point->words & ~SOCKET_WORDS_READ;
}

mdxAttachment_t const *MDLX_FindSocket(mdxModel_t const *model, cstring_t name) {
    uint32_t asked[SOCKET_ASKED_MAX] = { 0 }, count = 0, all = 0, best_rank = 0, best_spare = 0;
    bool const exact = *name == WC3_ATTACH_EXACT;
    mdxAttachment_t const *best = NULL;
    if (exact) name++;
    while (count < SOCKET_ASKED_MAX && socket_next_word(&name, asked + count)) all |= asked[count++];
    FOR_EACH_LIST(mdxAttachment_t, point, model->attachments) {
        uint32_t const own = socket_own_words(point);
        uint32_t rank = 0, spare = 0;
        if (!(own & asked[0]) || (exact && own != all)) continue;
        FOR_LOOP(i, count) rank = rank * 2 + ((own & asked[i]) != 0);
        for (uint32_t rest = own & ~all; rest; rest &= rest - 1) spare++;
        if (best && (rank < best_rank || (rank == best_rank && spare >= best_spare))) continue;
        best = point, best_rank = rank, best_spare = spare;
    }
    return best;
}

/* The entity in the scene that the art hangs on, NULL for other entities and while the parent is not seen. */
static renderEntity_t const *socket_parent(renderEntity_t const *art) {
    if (!art || !art->attachment_entity || !art->attachment_name || !*art->attachment_name) return NULL;
    renderEntity_t const *parent = R_W3SceneEntityByNumber(art->attachment_entity);
    return parent && parent->model && parent->model->modeltype == ID_MDLX && parent->model->mdx ? parent : NULL;
}

static mdxAttachment_t const *socket_of(renderEntity_t const *art, renderEntity_t const *parent) {
    mdxModel_t const *mdx = parent->model->mdx;
    mdxAttachment_t const *found = MDLX_FindSocket(mdx, art->attachment_name);
    bool const any = (parent->flags & RF_BUILDING) && *art->attachment_name != WC3_ATTACH_EXACT;
    return found || !any ? found : mdx->attachments;
}

/* Whether the parent has the point at the frame it shows: a corpse's hands go with its flesh. Not measured for art; the
 * model's own children hide with their point (MDLX_CollectAttachmentPositionsWithPose). */
static bool socket_shown(renderEntity_t const *parent, mdxAttachment_t const *point) {
    float shown = 1.0f;
    mdxAnimationTimeScope_t scope;
    if (!point->Visibility) return true;
    MDLX_PushEntityAnimationTime(parent, &scope);
    MDLX_GetModelKeytrackValue(parent->model->mdx, point->Visibility, parent->frame, &shown);
    MDLX_PopEntityAnimationTime(&scope);
    return shown >= EPSILON;
}

void R_HideUnplacedArt(viewDef_t *viewdef) {
    FOR_LOOP(i, viewdef->num_entities) {
        renderEntity_t *art = viewdef->entities + i;
        renderEntity_t const *parent = socket_parent(art);
        mdxAttachment_t const *point = parent ? socket_of(art, parent) : NULL;
        if (parent && (!point || !socket_shown(parent, point))) art->flags |= RF_HIDDEN;
    }
}

bool R_W3ResolveAttachmentMatrix(renderEntity_t const *entity, mat4_t *matrix) {
    renderEntity_t const *parent = socket_parent(entity);
    mdxAttachment_t const *point = parent ? socket_of(entity, parent) : NULL;
    mdxAttachmentPosition_t place;
    mat4_t parent_matrix;
    if (!point) return false;
    R_GetEntityMatrix(parent, &parent_matrix);
    /* Only this point's node chain gets evaluated, in the parent's own pose: what hangs on a tower's head turns with it
     * (r_mdx_aim.c). */
    mdxAnimationTimeScope_t scope;
    MDLX_PushEntityAnimationTime(parent, &scope);
    uint32_t const count = MDLX_CollectAttachmentPositionsWithPose(parent->model->mdx, &parent_matrix,
        parent->frame, parent->oldframe, point->node.name, &place, 1, 0);
    MDLX_PopEntityAnimationTime(&scope);
    if (!count) return false;
    /* Fix (#3109): the art took the parent's heading alone and stood upright in a raised hand. 1.29.2 turns and
     * scales it with the socket's bone. The entity's own scale already is the parent's (G_PoseAttachedEffect), so
     * the parent's leaves the socket's axes first. */
    float const scale = parent->scale > 0.0f ? entity->scale / parent->scale : 1.0f;
    *matrix = place.transform;
    FOR_LOOP(i, 3) *(vec3_t *)matrix->m[i] = Vector3_scale((vec3_t *)matrix->m[i], scale);
    *(vec3_t *)matrix->m[3] = place.origin;
    return true;
}
