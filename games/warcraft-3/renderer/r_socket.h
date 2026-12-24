#ifndef WC3_R_SOCKET_H
#define WC3_R_SOCKET_H

#include "mdx/r_mdx.h"

/* The entity with this number in the scene being drawn, NULL for none. */
renderEntity_t const *R_W3SceneEntityByNumber(uint32_t number);

/* The attachment point of the model that an asked name means (common/attach_words.h), NULL for none. */
mdxAttachment_t const *MDLX_FindSocket(mdxModel_t const *model, cstring_t name);

/* Where art that hangs on another entity's attachment point is drawn. False for other entities, and for art whose
 * parent is not in the scene: those stand at their own origin. */
bool R_W3ResolveAttachmentMatrix(renderEntity_t const *entity, mat4_t *matrix);

#endif
