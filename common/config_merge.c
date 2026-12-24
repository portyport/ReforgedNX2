/*
 * config_merge.c - config.cfg written by two programs at a time. The launcher stays open beside the game it starts
 * (docs/first-run-setup.md) and each writes the whole file from its own values, so the one that closed last took the
 * other's changes back: "Start the game directly", turned off during a game, was on again once the game quit, and a
 * launcher setting changed after a game undid that game's Options. Cvar_WriteConfig merges line by line instead.
 */
#include "common.h"
#include "config_merge.h"

/* One line, without its newline. key is the length of its first two words (seta NAME, bind KEY), 0 for a comment, an
 * empty line or a line of fewer words: those are the writer's own. name is where they start: an "unbind KEY" goes by
 * its "bind KEY", the two being the one setting of that key. */
typedef struct {
    cstring_t text, name;
    size_t len, key;
} configLine_t;

static bool config_next(cstring_t *at, configLine_t *out) {
    cstring_t const p = *at;
    if (!*p) return false;
    cstring_t const from = strncmp(p, "unbind ", 7) ? p : p + 2;
    size_t const len = strcspn(p, "\r\n"), word = strcspn(from, " \r\n");
    size_t const name = from[word] == ' ' ? strcspn(from + word + 1, " \r\n") : 0;
    *out = (configLine_t){ p, from, len, name && strncmp(p, "//", 2) ? word + 1 + name : 0 };
    *at = p + len + strspn(p + len, "\r");
    if (**at == '\n') (*at)++;
    return true;
}

static bool config_find(cstring_t text, configLine_t const *key, configLine_t *out) {
    while (config_next(&text, out))
        if (out->key == key->key && !strncasecmp(out->name, key->name, key->key)) return true;
    return false;
}

static bool config_same(configLine_t const *a, configLine_t const *b) {
    return a->len == b->len && !memcmp(a->text, b->text, a->len);
}

string_t Config_Merge(cstring_t mine, cstring_t base, cstring_t now) {
    string_t const out = MemAlloc((long)(strlen(mine) + strlen(now) + 3)); /* two missing last newlines and the end */
    string_t to = out;
    configLine_t line, was, is;
    cstring_t at = mine;
    while (config_next(&at, &line)) {
        configLine_t const *put = &line;
        if (line.key && config_find(base, &line, &was) && config_same(&line, &was)) {
            if (config_find(now, &line, &is)) put = &is;
            else if (!strncmp(line.name, "bind ", 5)) continue; /* the default there; a missing cvar is one unknown there */
        }
        memcpy(to, put->text, put->len), to += put->len, *to++ = '\n';
    }
    for (at = now; config_next(&at, &line);) { /* what only the other program wrote; what this one dropped stays out */
        if (!line.key || config_find(base, &line, &was) || config_find(mine, &line, &is)) continue;
        memcpy(to, line.text, line.len), to += line.len, *to++ = '\n';
    }
    *to = '\0';
    return out;
}
