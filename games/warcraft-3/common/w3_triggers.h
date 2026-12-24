#ifndef W3_TRIGGERS_H
#define W3_TRIGGERS_H

#include "common/stb_slk.h"
#include "games/warcraft-3/common/w3_mapdoc.h"

/* war3map.wtg and war3map.wct, the map's GUI triggers (w3_triggers.c, docs/editor/triggers.md): the categories, the
 * variables, and each trigger with its events, conditions and actions as trees of functions and parameters, its
 * custom text and the map's custom script code. One struct holds both files; W3_ReadTriggers and W3_WriteTriggers
 * are one walk over it, so every map of the install comes back byte for byte (maptool -roundtrip -data). A function's
 * parameter count is not in the file: UI\TriggerData.txt gives it. Used by the editor's Trigger Editor
 * (ed_trigger.c), New Map (w3_newmap.c), which writes the default triggers, and the script generator
 * (w3_jassgen_trig.c), which writes the Triggers section from them. */

#define WTG_MAGIC MAKEFOURCC('W', 'T', 'G', '!') // war3map.wtg's first four bytes
#define WTG_ROC 4       // war3map.wtg version of Reign of Chaos maps (war3map.wct: 0)
#define WTG_TFT 7       // of The Frozen Throne maps (war3map.wct: 1)
#define WTG_ROC_SUB 1   // the number after the categories: 1 in version 4 files, 2 in version 7
#define WTG_TFT_SUB 2
#define WTG_INIT_EVENT "MapInitializationEvent" /* UI\TriggerData.txt's event that registers nothing: World Editor
                                                 * runs its trigger from RunInitializationTriggers instead */

/* What a function is: war3map.wtg's number, and the section of UI\TriggerData.txt that lists it. A trigger holds the
 * first three; WTG_CALL is a function used as a parameter's value. */
typedef enum { WTG_EVENT, WTG_CONDITION, WTG_ACTION, WTG_CALL, WTG_KINDS } wtgKind_t;

/* What a parameter's value is: a preset of [TriggerParams], a variable's name, a function (its call follows), or
 * the text itself (a number, a string, an object id); World Editor writes -1 for a value not set yet. */
typedef enum { WTG_PRESET, WTG_VARIABLE, WTG_FUNCTION, WTG_STRING, WTG_UNSET = -1 } wtgParamType_t;

typedef struct {
    uint32_t id;
    char *name;
    uint32_t comment; /* version 7: the category is a comment */
} wtgCategory_t;

/* A variable of the Variables dialog. one is the word World Editor writes as 1 after the type. */
typedef struct {
    char *name, *type;
    uint32_t one, array;
    uint32_t size;      /* version 7: an array's size */
    uint32_t init;      /* it has an initial value */
    char *value;
} wtgVar_t;

struct wtgFunc_s;

/* One parameter of a function. call is its function when hascall is set (type WTG_FUNCTION, and a few presets World
 * Editor wrote one for); index a variable's array index when array is set. word is what the file holds after the
 * call: version 4 writes it after a function's value, version 7 after any call; always 0 in the install's maps. */
typedef struct wtgParam_s {
    int32_t type;
    char *value;
    uint32_t hascall, word, array;
    struct wtgFunc_s *call;
    struct wtgParam_s *index;
} wtgParam_t;

/* A function: an event, condition or action of a trigger, one nested in another (version 7: the actions of a loop,
 * the branches of an if; group says which list of its parent it is in), or a parameter's call (kind as the file has
 * it, enabled its "parameters follow" word). */
typedef struct wtgFunc_s {
    uint32_t kind, group;
    char *name;
    uint32_t enabled;
    ARRAY(wtgParam_t, params);
    ARRAY(struct wtgFunc_s, subs);
} wtgFunc_t;

typedef struct {
    char *name, *desc;
    uint32_t comment;                /* version 7 */
    uint32_t enabled, custom, off;   /* custom: its text is the script; off: initially off */
    uint32_t runinit;                /* run on map initialization: custom text triggers only */
    uint32_t category;
    ARRAY(wtgFunc_t, funcs);
    ARRAY(uint8_t, text);            /* war3map.wct: the trigger's custom text with its closing NUL, or nothing */
} wtgTrigger_t;

/* Both files of a map. version is war3map.wtg's, wct war3map.wct's (0, or 1 with a comment and custom script code).
 * note is the comment over the map's custom script code, code that code with its closing NUL. */
typedef struct {
    uint32_t magic, version, sub, wct;
    ARRAY(wtgCategory_t, categories);
    ARRAY(wtgVar_t, vars);
    ARRAY(wtgTrigger_t, triggers);
    char *note;
    ARRAY(uint8_t, code);
} w3Triggers_t;

/* A file's bytes: read from, or written for the caller to free. */
typedef struct { ARRAY(uint8_t, bytes); } w3Bytes_t;

/* A World Editor string by its key (WESTRING_...), for the default triggers' names; ctx is the caller's. */
typedef cstring_t (*w3TrigText_f)(void *ctx, cstring_t key);

/* The files' bytes as triggers. data is UI\TriggerData.txt, for each function's parameter count. False with the
 * reason in err when a file is cut off, names a function the data lacks or holds bytes past its end; out is then
 * empty. */
bool W3_ReadTriggers(w3Bytes_t wtg, w3Bytes_t wct, stbIniCache_t const *data, w3Triggers_t *out, char *err, size_t errsz);
/* The triggers as the two files' bytes, which the caller frees. False when out of memory. */
bool W3_WriteTriggers(w3Triggers_t const *t, w3Bytes_t *wtg, w3Bytes_t *wct);
/* The triggers World Editor puts into a new map: [DefaultTriggerCategories] and [DefaultTriggers] of data, their
 * names through text. note is the custom script code's comment. False, logged, when data lacks them. */
bool W3_DefaultTriggers(stbIniCache_t const *data, w3TrigText_f text, void *ctx, bool tft, w3Triggers_t *out);
void W3_FreeTriggers(w3Triggers_t *t);
/* A map's war3map.wtg and war3map.wct as triggers, from the bytes the document holds now. False with the reason in
 * err when the map lacks one of them or they do not read. */
bool W3Map_ReadTriggers(w3MapDoc_t *doc, stbIniCache_t const *data, w3Triggers_t *out, char *err, size_t errsz);
/* The triggers written into the document's two files, which are added when the map has none. */
bool W3Map_WriteTriggers(w3MapDoc_t *doc, w3Triggers_t const *t, char *err, size_t errsz);
/* Field n of a comma-separated line of UI\TriggerData.txt into out; false when the line (NULL: none) has no such
 * field or an empty one. */
bool W3_DataField(cstring_t line, uint32_t n, char *out, size_t size);
/* The two files' bytes as they are (an edit's Undo and Redo); the document takes them, also when it fails. */
bool W3Map_PutTriggers(w3MapDoc_t *doc, w3Bytes_t wtg, w3Bytes_t wct, char *err, size_t errsz);
void W3_FreeTrigger(wtgTrigger_t *g);
/* Release one editable subtree, leaving the slot empty. */
void W3_FreeTrigFunc(wtgFunc_t *f);
void W3_FreeTrigParam(wtgParam_t *p);
/* Whether a trigger runs at map initialization: a custom text trigger says so itself (runinit), another holds
 * UI\TriggerData.txt's MapInitializationEvent, enabled. */
bool W3_TriggerRunsAtInit(wtgTrigger_t const *t);
/* The name an action is called by in the script: its _ScriptName in data when it has one, else its own. */
cstring_t W3_TriggerScriptName(stbIniCache_t const *data, cstring_t action);
/* The section of UI\TriggerData.txt that lists the functions of a kind ("TriggerEvents" ...). */
cstring_t W3_TriggerSection(wtgKind_t kind);
/* How many parameters data gives a function of a kind; -1 when it does not list the function. */
int32_t W3_TriggerArgc(stbIniCache_t const *data, uint32_t kind, cstring_t name);

#endif
