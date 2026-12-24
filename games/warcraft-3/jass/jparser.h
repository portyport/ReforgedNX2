#ifndef jparser_h
#define jparser_h

#include "jass_api.h"
#include "jlex.h"

#define JASS_DELIMITERS ",;()[]+-/*%=<>!" // single-character JASS tokens; jlex pairs ==, <=, >=, !=

KNOWN_AS(token, token_t);

typedef enum {
    TT_UNKNOWN,
    TT_VALUE,
    TT_FUNCTION,
    TT_TYPEDEF,
    TT_VARDECL,
    TT_GLOBAL,
    TT_IDENTIFIER,
    TT_ARRAYACCESS,
    TT_CALL,
    TT_INTEGER,
    TT_REAL,
    TT_STRING,
    TT_FOURCC,
    TT_BOOLEAN,
    TT_IF,
    TT_SET,
    TT_LOOP,
    TT_ELSE,
    TT_EXITWHEN,
    TT_RETURN,
    TT_LOGIC, /* `and`/`or`: primary "__and" or "__or", two args; the evaluator short-circuits them */
} TOKENTYPE;

enum {
    TF_NATIVE = 1,
    TF_CONSTANT = 2,
    TF_ARRAY = 4,
    TF_FUNCTION = 8,
    TF_DEBUG = 16,
};

struct token {
    uint32_t line; /* the script line the token stands on, from 1 (jass_check reports errors there) */
    string_t primary;
    string_t secondary;
    TOKENTYPE type;
    uint32_t flags;
    token_t *init;
    token_t *body;
    token_t *next;
    token_t *args;
    token_t *condition;
    token_t *elseblock;
    token_t *index;
};

/* The last parse that failed: a jassCheckCode_t naming World Editor's error, and the line it stands on. */
typedef struct { uint32_t code, line; } jassParseError_t;
extern jassParseError_t jass_parse_error;

token_t *JASS_ParseTokens(wordExtractor_t *p);
void JASS_FreeTokens(token_t *tokens);
bool jass_checknames(jass_t *vm, token_t const *program, jassCheckError_t *error);
bool jass_hasglobal(jass_t *vm, cstring_t name);
bool jass_hasnative(jass_t *vm, cstring_t name);

#endif
