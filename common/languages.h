#ifndef BZ_LANGUAGES_H
#define BZ_LANGUAGES_H

/* The languages a storage can have installed, as its layers name them. The Language settings store a place in this
 * list, counted from 1; 0 is the install's own. */
static struct { char const *code, *name; } const bz_languages[] = {
    { "enus", "English" },           { "engb", "English (UK)" },
    { "dede", "German" },            { "eses", "Spanish" },
    { "esmx", "Spanish (Mexico)" },  { "frfr", "French" },
    { "itit", "Italian" },           { "kokr", "Korean" },
    { "plpl", "Polish" },            { "ptbr", "Portuguese" },
    { "ruru", "Russian" },           { "zhcn", "Chinese (Simplified)" },
    { "zhtw", "Chinese (Trad.)" },   { "cscz", "Czech" },
    { "jajp", "Japanese" },
};
#define BZ_LANGUAGE_COUNT (sizeof(bz_languages) / sizeof(*bz_languages))

#endif
