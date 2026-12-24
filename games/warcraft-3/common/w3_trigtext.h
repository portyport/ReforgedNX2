#ifndef W3_TRIGTEXT_H
#define W3_TRIGTEXT_H

#include "games/warcraft-3/common/w3_triggers.h"
#include "games/warcraft-3/common/w3_jassgen.h"

/* A map's GUI triggers in World Editor's words (w3_trigtext.c, docs/editor/trigger-text.md): one function as the
 * Trigger Editor shows its row, and every category, variable and trigger as text for readable diffs. Used by the
 * Trigger Editor (ed_trigger.c) and maptool -trigtext. */

/* What the words come from. words is UI\TriggerStrings.txt, data UI\TriggerData.txt; text resolves a WESTRING_ key of
 * WorldEditStrings.txt (NULL back: the key shows as it is), each answer used before the next call, so one buffer
 * serves; value, when set, puts a parameter's value in words (a
 * TRIGSTR_ string, a generated global's object) and returns false to show it as it is. ctx is the caller's. */
typedef struct {
    stbIniCache_t const *words, *data;
    w3TrigText_f text;
    bool (*value)(void *ctx, cstring_t value, char *out, size_t size);
    void *ctx;
} w3TrigWords_t;

/* A borrowed span of a TriggerStrings row. A slot consumes one parameter in declaration order. */
typedef struct {
    cstring_t text;
    size_t len;
    bool slot;
} w3TrigPart_t;

cstring_t W3_TrigPattern(stbIniCache_t const *words, wtgFunc_t const *f);
bool W3_TrigPart(cstring_t *pattern, w3TrigPart_t *part);
void W3_TrigParamText(w3TrigWords_t const *w, wtgParam_t const *p, char *out, size_t size);

/* A function as UI\TriggerStrings.txt lays it out, cut at size. */
void W3_TrigFuncText(w3TrigWords_t const *w, wtgFunc_t const *f, char *out, size_t size);
/* Every category, variable and trigger, one row a line in the Trigger Editor's order and indents, appended to out:
 * maptool -trigtext. */
void W3_TrigDump(w3TrigWords_t const *w, w3Triggers_t const *t, w3Text_t *out);

#endif
