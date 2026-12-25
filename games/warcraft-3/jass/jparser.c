#include "jparser.h"
#include "jass.h"
#include <ctype.h>
#include <setjmp.h>
#include <stdlib.h>

#define ALLOC(type) jass_alloc(sizeof(type))
#define FREE(val) SAFE_DELETE(val, jass_free)
#define wordExtractor_t(NAME, ...) static token_t *NAME(wordExtractor_t *p, ##__VA_ARGS__)

/* A parse error: World Editor's code for it (jassCheckCode_t) and its line go to jass_parse_error, the detail to the
 * log. */
#define PARSER_THROW(CODE, LINE, ...) do { \
    jass_parse_error = (jassParseError_t){ CODE, LINE }; \
    fprintf(stderr, __VA_ARGS__); \
    fprintf(stderr, "\n"); \
    fflush(stderr); \
    parser_throw(); \
    longjmp(exception_env, 1); \
} while (0)

jassParseError_t jass_parse_error;
static jmp_buf exception_env;
/* The parse under way, for the line of each token it allocates, and the last position whose line was counted. */
static wordExtractor_t const *parser_current;
static cstring_t line_start, line_at;
static uint32_t line_no;
typedef token_t * (*grammarFunc_t)(wordExtractor_t *);

typedef struct {
    cstring_t name;
    grammarFunc_t func;
} parseClass_t;

extern parseClass_t function_keywords[];

/* The words of JASS's grammar, the base types among them. A base type still names a type, but none of these may be
 * the name a parameter, local, global or function declares: Warcraft III 1.29.2 does not compile such a script (pjass
 * agrees), and a map whose script does not compile has no player slots in the lobby. */
static cstring_t const jass_reserved[] = {
    "and", "array", "boolean", "call", "code", "constant", "debug", "else", "elseif", "endfunction", "endglobals",
    "endif", "endloop", "exitwhen", "extends", "false", "function", "globals", "handle", "if", "integer", "local",
    "loop", "native", "not", "nothing", "null", "or", "real", "return", "returns", "set", "string", "takes", "then",
    "true", "type",
};

bool is_integer(cstring_t tok);
bool is_float(cstring_t tok);
bool is_identifier(cstring_t str);
bool is_string(cstring_t tok);
bool is_fourcc(cstring_t tok);

static bool token_in(cstring_t tok, cstring_t const *grammar, uint32_t count) {
    FOR_LOOP(i, count)
        if (!strcmp(tok, grammar[i])) return true;
    return false;
}

/* Whether the character at c ends a line: \n, and \r unless \n follows (\r\n is one line end). */
static bool line_end(cstring_t c) { return *c == '\n' || (*c == '\r' && c[1] != '\n'); }

/* The line of position at in the script, from 1. It counts on from the last position asked about, forward or back,
 * so a parse, which asks in order and steps back only over spaces, walks its script once. */
static uint32_t parser_line_at(wordExtractor_t const *p, cstring_t at) {
    if (p->start != line_start || !line_at) line_start = line_at = p->start, line_no = 1;
    for (; line_at < at && *line_at; line_at++) line_no += line_end(line_at);
    while (line_at > at) line_no -= line_end(--line_at);
    return line_no;
}

static uint32_t parser_line(wordExtractor_t *p) { return parser_line_at(p, p->buffer); }

/* The line of the next token: where a token the parser allocates before reading it stands. */
static uint32_t parser_next_line(wordExtractor_t const *p) {
    cstring_t at = p->buffer;
    while (isspace((unsigned char)*at)) at++;
    return parser_line_at(p, at);
}

/* The binary operators by how tightly 1.29.2 binds them, from the loosest. A chain of one level groups from the left.
 * Measured with tools/parity/probes/jass-grammar.py: `or` binds tighter than `and`, and <, >, <= and >= bind tighter
 * than == and !=. */
static struct { cstring_t token; uint8_t level; } const binary_operators[] = {
    { "and", 1 }, { "or", 2 },
    { "==", 3 }, { "!=", 3 },
    { "<", 4 }, { ">", 4 }, { "<=", 4 }, { ">=", 4 },
    { "+", 5 }, { "-", 5 },
    { "*", 6 }, { "/", 6 }, { "%", 6 },
};

/* A token's level in binary_operators, 0 for one that is no operator. */
static uint8_t operator_level(cstring_t tok) {
    FOR_LOOP(i, sizeof(binary_operators) / sizeof(*binary_operators))
        if (!strcmp(tok, binary_operators[i].token)) return binary_operators[i].level;
    return 0;
}

cstring_t jass_getoperator(cstring_t str) {
    static struct { cstring_t token, name; } const grammar[] = {
        { "+", "__add" }, { "-", "__sub" }, { "*", "__mul" }, { "/", "__div" }, { "%", "__mod" },
        { "!=", "__ne" }, { "==", "__eq" }, { ">=", "__ge" }, { "<=", "__le" },
        { ">", "__gt" }, { "<", "__lt" }, { "and", "__and" }, { "or", "__or" },
        { "&&", "__and" }, { "||", "__or" }, { "<<", "__lsh" }, { ">>", "__rsh" },
        { "|", "__bor" }, { "&", "__band" }, { "^", "__xor" },
    };
    FOR_LOOP(i, sizeof(grammar) / sizeof(*grammar))
        if (!strcmp(str, grammar[i].token)) return grammar[i].name;
    return str;
}

void parser_throw(void) {
}

string_t read_identifier(wordExtractor_t *p) {
    if (is_identifier(peek_token(p))) {
        return strdup(parse_token(p));
    } else {
        return NULL;
    }
}

/* The name a declaration takes, or World Editor's error code (Expected a variable or function name) at its line when
 * it is a reserved word. This parse used to accept `string code`, so KGS TD saved and played here and not in retail. */
static string_t read_name(wordExtractor_t *p, uint32_t code) {
    cstring_t const tok = peek_token(p);
    uint32_t const line = parser_next_line(p);
    if (token_in(tok, jass_reserved, sizeof(jass_reserved) / sizeof(*jass_reserved)))
        PARSER_THROW(code, line, "'%s' is a keyword, not a name, at line %u", tok, line);
    return read_identifier(p);
}

static grammarFunc_t eat_keyword(wordExtractor_t *p, parseClass_t *keywords) {
    for (parseClass_t *cl = keywords; cl->name; cl++) {
        if (eat_token(p, cl->name)) {
            return cl->func;
        }
    }
    return NULL;
}

static bool parse_body(wordExtractor_t *p, token_t *function) {
    token_t *token = NULL;
    grammarFunc_t func = eat_keyword(p, function_keywords);
    if (func && (token = func(p))) {
        PUSH_BACK(token_t, token, function->body);
    } else {
        uint32_t const line = parser_next_line(p);
        PARSER_THROW(JASS_ERR_EXP_STATEMENT, line, "error parsing function at line %u near '%s'", line, peek_token(p));
    }
    return true;
}

static token_t *alloc_token(TOKENTYPE type) {
    token_t *token = ALLOC(token_t);
    token->type = type;
    token->line = parser_current ? parser_next_line(parser_current) : 0;
    return token;
}

/* Parsed programs own every AST edge and string; runtime declarations borrow those strings until VM close. */
void JASS_FreeTokens(token_t *tokens) {
    while (tokens) {
        token_t *next = tokens->next;
        JASS_FreeTokens(tokens->init);
        JASS_FreeTokens(tokens->body);
        JASS_FreeTokens(tokens->args);
        JASS_FreeTokens(tokens->condition);
        JASS_FreeTokens(tokens->elseblock);
        JASS_FreeTokens(tokens->index);
        free(tokens->primary);
        free(tokens->secondary);
        jass_free(tokens);
        tokens = next;
    }
}

//PARSER(parse_identifier) {
//    token_t *token = alloc_token(TT_IDENTIFIER);
//    token->primary = read_identifier(p);
//    return token;
//}

wordExtractor_t(keyword_type) {
    token_t *token = alloc_token(TT_TYPEDEF);
    token->primary = read_identifier(p);
    if (eat_token(p, "extends")) {
        token->secondary = read_identifier(p);
    } else {
        uint32_t const line = parser_next_line(p);
        PARSER_THROW(JASS_ERR_EXP_EXTENDS, line, "EXTENDS expected at line %u", line);
    }
    return token;
}

wordExtractor_t(parse_args) {
    if (eat_token(p, "nothing")) {
        return NULL;
    }
    token_t *args = NULL;
    while (!args || eat_token(p, ",")) {
        token_t *arg = alloc_token(TT_VARDECL);
        arg->primary = read_identifier(p);
        arg->secondary = read_name(p, JASS_ERR_EXP_VAR_NAME);
        PUSH_BACK(token_t, arg, args);
    }
    return args;
}

wordExtractor_t(parse_function_decl) {
    token_t *token = alloc_token(TT_FUNCTION);
    token->primary = read_name(p, JASS_ERR_EXP_FUNC_NAME);
    if (eat_token(p, "takes")) {
        token->args = parse_args(p);
    }
    if (eat_token(p, "returns")) {
        token->secondary = read_identifier(p);
    }
    return token;
}

wordExtractor_t(keyword_function);

wordExtractor_t(keyword_native) {
    token_t *token = parse_function_decl(p);
    token->flags |= TF_NATIVE;
    return token;
}

wordExtractor_t(keyword_constant) {
    if (eat_token(p, "native")) {
        token_t *token = keyword_native(p);
        token->flags |= TF_CONSTANT;
        return token;
    }
    if (eat_token(p, "function")) {
        token_t *token = keyword_function(p);
        token->flags |= TF_CONSTANT;
        return token;
    }
    uint32_t const line = parser_next_line(p);
    PARSER_THROW(JASS_ERR_EXP_FUNCTION, line, "expected native or function after constant at line %u", line);
}

static void jass_remove_quotes(string_t str, char quote) {
    size_t len = strlen(str);
    if (len >= 2 && str[0] == quote && str[len - 1] == quote) {
        memmove(str, str + 1, len - 2);
        str[len - 2] = '\0';
    }
}

/* The escapes of a string literal and the one character each stands for: all that 1.29.2 has (string-escapes.j). */
static struct { char name, value; } const string_escapes[] = {
    { 'n', '\n' }, { 'r', '\r' }, { 't', '\t' }, { 'b', '\b' }, { 'f', '\f' }, { '"', '"' }, { '\\', '\\' },
};

/* Turns a literal into the text it stands for, once, where the script is read; false at an escape the language does not
 * have. The value kept a backslash and an n, which StringLength and StringHash counted and only messages drew as a line
 * break, while two backslashes that a script had joined became one with every read (#3364). */
static bool jass_read_literal(string_t str) {
    string_t out = str;
    jass_remove_quotes(str, '"');
    for (cstring_t in = str; *in; in++, out++) {
        uint32_t i = 0;
        if (*in != '\\') {
            *out = *in;
            continue;
        }
        for (in++; i < sizeof(string_escapes) / sizeof(*string_escapes) && string_escapes[i].name != *in;) i++;
        if (i == sizeof(string_escapes) / sizeof(*string_escapes)) return false;
        *out = string_escapes[i].value;
    }
    *out = '\0';
    return true;
}

token_t *alloc_ident_token(wordExtractor_t *p, TOKENTYPE tt) {
    token_t *t = alloc_token(tt);
    t->primary = strdup(parse_token(p));
    return t;
}

token_t *parse_operator_token(wordExtractor_t *p) {
    UINAME op = { 0 };
    strlcpy(op, parse_token(p), sizeof(op));
    cstring_t operatorid = jass_getoperator(op);
    token_t *t = alloc_token(TT_CALL);
    t->primary = strdup(operatorid);
    return t;
}

wordExtractor_t(parse_logical_expression);

/* Parse each [index] suffix into a nested TT_ARRAYACCESS chain. */
static void parse_array_indices(wordExtractor_t *p, token_t *token) {
    token_t * *next = &token->body;
    while (eat_token(p, "[")) {
        token_t *access = token;
        if (token->index) {
            access = alloc_token(TT_ARRAYACCESS);
            *next = access; next = &access->body;
        }
        access->index = parse_logical_expression(p);
    }
}

wordExtractor_t(read_single_identifier) {
    cstring_t tok = peek_token(p);
    token_t *left = NULL;
    if (eat_token(p, "function")) {
        left = alloc_ident_token(p, TT_IDENTIFIER);
        left->flags |= TF_FUNCTION;
    } else if (eat_token(p, "-")) {
        left = alloc_token(TT_CALL);
        left->primary = strdup("__unm");
        left->args = read_single_identifier(p);
    } else if (eat_token(p, "+")) {
        left = read_single_identifier(p); /* 1.29.2 compiles a plus sign before a value, which changes nothing */
    } else if (eat_token(p, "not")) {
        left = alloc_token(TT_CALL);
        left->primary = strdup("__not");
        left->args = read_single_identifier(p);
    } else if (eat_token(p, "(")) {
        left = parse_logical_expression(p);
    } else if (is_integer(tok)) {
        left = alloc_ident_token(p, TT_INTEGER);
    } else if (is_float(tok)) {
        left = alloc_ident_token(p, TT_REAL);
    } else if (is_string(tok)) {
        left = alloc_ident_token(p, TT_STRING);
        if (!jass_read_literal(left->primary)) {
            uint32_t const line = parser_line(p);
            PARSER_THROW(JASS_ERR_SYNTAX, line, "a string has a backslash before no letter it goes with at line %u", line);
        }
    } else if (is_fourcc(tok)) {
        left = alloc_ident_token(p, TT_FOURCC);
        jass_remove_quotes(left->primary, '\'');
    } else if (!strcmp(tok, "true") || !strcmp(tok, "false")) {
        left = alloc_ident_token(p, TT_BOOLEAN);
    } else if (is_identifier(tok)) {
        left = alloc_ident_token(p, TT_IDENTIFIER);
        if (eat_token(p, "(")) {
            left->type = TT_CALL;
            if (!eat_token(p, ")")) {
                left->args = parse_logical_expression(p);
            }
        }
        if (!strcmp(peek_token(p), "[")) { left->type = TT_ARRAYACCESS; parse_array_indices(p, left); }
    } else {
        return NULL;
    }
    return left;
}

/* One value and the operators of at least this level that follow it. The right operand takes the tighter ones first, so
 * equal ones group from the left. Commas stay with parse_logical_expression, which owns the surrounding argument list. */
static token_t *parse_binary_expression(wordExtractor_t *p, uint8_t least) {
    token_t *left = read_single_identifier(p);
    for (uint8_t level; (level = operator_level(peek_token(p))) >= least;) {
        token_t *oper = parse_operator_token(p);
        token_t *right = parse_binary_expression(p, level + 1);
        if (level < 3) oper->type = TT_LOGIC; /* and, or: the right operand runs only if the left leaves it open */
        PUSH_BACK(token_t, left, oper->args);
        PUSH_BACK(token_t, right, oper->args);
        left = oper;
    }
    return left;
}

/* An expression with the rest of its argument list and the `)` or `]` that closes it. */
wordExtractor_t(parse_logical_expression) {
    token_t *left = parse_binary_expression(p, 1);
    if (eat_token(p, ","))
        left->next = parse_logical_expression(p);
    else if (!eat_token(p, ")"))
        eat_token(p, "]");
    return left;
}

wordExtractor_t(keyword_globals) {
    token_t *globals = NULL, **end = &globals;
    while (!eat_token(p, "endglobals")) {
        token_t *token = alloc_token(TT_GLOBAL);
        if (eat_token(p, "constant")) {
            token->flags |= TF_CONSTANT;
        }
        token->primary = read_identifier(p);
        if (eat_token(p, "array")) {
            token->flags |= TF_ARRAY;
        }
        token->secondary = read_name(p, JASS_ERR_EXP_VAR_NAME);
        /* A line that is no declaration, or the script's end before endglobals, which this loop never left. */
        if (!token->primary || !token->secondary)
            PARSER_THROW(JASS_ERR_EXP_VAR_NAME, token->line, "variable expected at line %u", token->line);
        if (eat_token(p, "=")) {
            token->init = parse_logical_expression(p);
        }
        *end = token, end = &token->next;
    }
    return globals;
}

wordExtractor_t(statement_set) {
    token_t *token = alloc_token(TT_SET);
    token->secondary = read_identifier(p);
    if (eat_token(p, "[")) {
        token->index = parse_logical_expression(p);
    }
    if (eat_token(p, "=")) {
        token->init = parse_logical_expression(p);
    }
    return token;
}

wordExtractor_t(statement_call) {
    return parse_logical_expression(p);
}

wordExtractor_t(statement_local) {
    token_t *token = alloc_token(TT_VARDECL);
    token->primary = read_identifier(p);
    if (eat_token(p, "array")) {
        token->flags |= TF_ARRAY;
    }
    token->secondary = read_name(p, JASS_ERR_EXP_VAR_NAME);
    if (eat_token(p, "=")) {
        token->init = parse_logical_expression(p);
    }
    return token;
}

/* A block that reaches the end of its function or of the script without its end word: World Editor's Expected
 * 'endif' or 'endloop' (code), at the line that ends it. */
static void parse_block_end(wordExtractor_t *p, cstring_t end, uint32_t code) {
    cstring_t const tok = peek_token(p);
    uint32_t const line = parser_next_line(p);
    if (!*tok || !strcmp(tok, "endfunction")) PARSER_THROW(code, line, "%s expected at line %u", end, line);
}

/* World Editor's Expected 'then' after an if or elseif condition, at the condition's line. */
static void parse_then(wordExtractor_t *p) {
    uint32_t const line = parser_line(p);
    if (!eat_token(p, "then"))
        PARSER_THROW(JASS_ERR_EXP_THEN, line, "THEN expected at line %u near '%s'", line, peek_token(p));
}

wordExtractor_t(statement_if) {
    token_t *token = alloc_token(TT_IF);
    token_t *target = token;
    token->condition = parse_logical_expression(p);
    parse_then(p);
    while (parse_block_end(p, "endif", JASS_ERR_EXP_ENDIF), !eat_token(p, "endif")) {
        if (eat_token(p, "elseif")) {
            token_t *next = alloc_token(TT_ELSE);
            next->condition = parse_logical_expression(p);
            parse_then(p);
            target->elseblock = next;
            target = next;
        } else if (eat_token(p, "else")) {
            token_t *next = alloc_token(TT_ELSE);
            target->elseblock = next;
            target = next;
        } else if (!parse_body(p, target)) {
            FREE(token);
            PARSER_THROW(JASS_ERR_EXP_STATEMENT, parser_next_line(p), "broken if statement");
        }
    }
    return token;
}

wordExtractor_t(statement_exitwhen) {
    token_t *token = alloc_token(TT_EXITWHEN);
    token->condition = parse_logical_expression(p);
    return token;
}

wordExtractor_t(statement_loop) {
    token_t *loop = alloc_token(TT_LOOP);
    loop->line = parser_line(p); /* the loop's own line, not its first statement's */
    while (parse_block_end(p, "endloop", JASS_ERR_EXP_ENDLOOP), !eat_token(p, "endloop")) {
        if (eat_token(p, "exitwhen")) {
            token_t *exitwhen = statement_exitwhen(p);
            PUSH_BACK(token_t, exitwhen, loop->body);
        } else if (!parse_body(p, loop)) {
            FREE(loop);
            return NULL;
        }
    }
    return loop;
}

/* A JASS statement ends at its line break, so a bare `return` has no value. Reading on into the next line took
 * the unreachable code Reforged map builds leave under a stub `return` (`if ... then`) as the return value. */
wordExtractor_t(statement_return) {
    token_t *ret = alloc_token(TT_RETURN);
    cstring_t c = p->buffer;
    ret->line = parser_line(p); /* a bare return's line, not the next statement's */
    while (*c == ' ' || *c == '\t') c++;
    ret->body = (*c && *c != '\n' && *c != '\r') ? parse_logical_expression(p) : NULL;
    return ret;
}

/* Retail JASS parses debug-prefixed statements but excludes them from release execution. */
wordExtractor_t(statement_debug) {
    grammarFunc_t func = eat_keyword(p, function_keywords);
    token_t *token = func ? func(p) : NULL;
    uint32_t const line = parser_next_line(p);
    if (!token)
        PARSER_THROW(JASS_ERR_EXP_STATEMENT, line, "invalid debug statement at line %u near '%s'", line, peek_token(p));
    token->flags |= TF_DEBUG;
    return token;
}

parseClass_t function_keywords[] = {
    { "set", statement_set },
    { "call", statement_call },
    { "local", statement_local },
    { "if", statement_if },
    { "loop", statement_loop },
    { "return", statement_return },
    { "exitwhen", statement_exitwhen },
    { "debug", statement_debug },
    { NULL },
};

wordExtractor_t(keyword_function) {
    token_t *function = parse_function_decl(p);
    while (!eat_token(p, "endfunction")) {
        if (!parse_body(p, function)) {
            FREE(function);
            return NULL;
        }
    }
    return function;
}

static parseClass_t global_keywords[] = {
    { "globals", keyword_globals },
    { "function", keyword_function },
    { "type", keyword_type },
    { "native", keyword_native },
    { "constant", keyword_constant },
    { NULL },
};

token_t *JASS_ParseTokens(wordExtractor_t *p) {
    token_t *volatile tokens = NULL; /* a script's error comes back to the setjmp */
    parser_current = p, line_at = NULL, jass_parse_error = (jassParseError_t){ 0 };
    if (setjmp(exception_env) == 0) {
        token_t *token = NULL, *last = NULL; /* walking all of common.j's thousands for each took most of the parse */
        while (*peek_token(p)) {
            grammarFunc_t func = eat_keyword(p, global_keywords);
            uint32_t const line = parser_next_line(p);
            if (!func) PARSER_THROW(JASS_ERR_SYNTAX, line, "unknown keyword at line %u near '%s'", line, peek_token(p));
            /* An empty globals/endglobals block yields no declarations.
             * It is valid (retail AI scripts use it) and contributes no tokens. */
            token = func(p);
            if (!token) continue;
            if (last) last->next = token;
            else tokens = token;
            for (last = token; last->next;) last = last->next; /* a globals block gives a list */
        }
        parser_current = NULL;
        return tokens;
    } else {
        parser_current = NULL;
        JASS_FreeTokens(tokens);
        p->error = true;
        fprintf(stderr, "Parser Error\n");
        return NULL;
    }
}

