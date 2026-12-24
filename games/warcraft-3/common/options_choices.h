/* The Options pop-ups whose list or shown value depends on the graphics, the edition or the install: Theme and the two
 * Language rows. common/options_controls.h includes this below its types, which the functions here take. */
#include <stdlib.h>
#include <string.h>

#include "common/options_controls.h" /* first: it includes this file once its types are known */

#ifndef OPTIONS_CHOICES_H
#define OPTIONS_CHOICES_H

#include "common/languages.h"
#include "common/options_look.h"

static optionsMenuItem_t const opt_theme[] = { /* cl_menu_theme: wc3Theme_t; Classic graphics list the last four */
    { "OPTIONS_THEME_ROC", WC3_THEME_ROC },
    { "OPTIONS_THEME_TFT", WC3_THEME_TFT },
    { "OPTIONS_THEME_ROC_SD", WC3_THEME_ROC_SD },
    { "OPTIONS_THEME_TFT_SD", WC3_THEME_TFT_SD },
    { "OPTIONS_THEME_FK", WC3_THEME_FK },
    { "Warcraft III: Reforged", WC3_THEME_BOTH },
};
static optionsMenuItem_t const opt_language[] = { /* common/languages.h, by place from 1; the installed are listed */
    { "English", 1 },
    { "English (UK)", 2 },
    { "German", 3 },
    { "Spanish", 4 },
    { "Spanish (Mexico)", 5 },
    { "French", 6 },
    { "Italian", 7 },
    { "Korean", 8 },
    { "Polish", 9 },
    { "Portuguese", 10 },
    { "Russian", 11 },
    { "Chinese (Simplified)", 12 },
    { "Chinese (Trad.)", 13 },
    { "Czech", 14 },
    { "Japanese", 15 },
};

#define OPTIONS_LANGUAGES 8 // the most languages listed; an in-game pop-up's action carries no more values

/* A cvar, read as either screen reads one (mi.Cvar_String, gi.CvarString). */
typedef cstring_t (*optionsRead_t)(cstring_t name, cstring_t fallback);

static inline int Options_Int(optionsRead_t read, cstring_t name) {
    cstring_t const text = read ? read(name, "0") : NULL;
    return text ? atoi(text) : 0;
}

/* The cvar listing what is installed for a language control; NULL for every other. */
static inline cstring_t Options_Installed(optionsControl_t const *control) {
    if (control->items != opt_language) return NULL;
    return strstr(control->cvar, "speech") ? "fs_speech_languages" : "fs_text_languages";
}

/* A pop-up's value as shown, where a stored one stands for another. */
static inline int32_t Options_Value(optionsControl_t const *control, int32_t stored, optionsRead_t read) {
    if (control->items == opt_theme)
        return Options_Theme(stored, Options_Int(read, "fs_graphics"), Options_Int(read, "fs_expansion"),
                             Options_Int(read, "fs_single_storage"));
    if (control->items != opt_language || stored) return stored;
    cstring_t const installed = read(Options_Installed(control), "");
    FOR_LOOP(i, BZ_LANGUAGE_COUNT) /* 0: the install's own, the first listed */
        if (installed && !strncmp(installed, bz_languages[i].code, 4)) return (int32_t)i + 1;
    return 1;
}

/* The items a pop-up lists, where those depend on the graphics or the install; `some` holds a list made for it. */
static inline optionsMenuItem_t const *Options_Items(optionsControl_t const *control, optionsRead_t read,
                                                     optionsMenuItem_t some[OPTIONS_LANGUAGES], uint32_t *count) {
    *count = control->count;
    if (control->items == opt_theme && !Options_Int(read, "fs_graphics")) {
        *count -= 2;
        return control->items + 2;
    }
    if (control->items != opt_language) return control->items;
    cstring_t const installed = read(Options_Installed(control), "");
    *count = 0;
    FOR_LOOP(i, BZ_LANGUAGE_COUNT)
        if (installed && strstr(installed, bz_languages[i].code) && *count < OPTIONS_LANGUAGES)
            some[(*count)++] = control->items[i];
    if (!*count) some[(*count)++] = control->items[0]; /* data with no language layers is English */
    return some;
}

#endif
