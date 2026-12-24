#ifndef OPTIONS_LOOK_H
#define OPTIONS_LOOK_H

/* The Theme setting (cl_menu_theme), for the Options pages and the menu that shows it. */
typedef enum {
    WC3_THEME_AUTO,   /* follows the graphics setting */
    WC3_THEME_ROC,
    WC3_THEME_TFT,
    WC3_THEME_ROC_SD,
    WC3_THEME_TFT_SD,
    WC3_THEME_FK,
    WC3_THEME_BOTH,   /* neither edition's name: the default where one storage holds both */
} wc3Theme_t;

/* The theme shown for a stored value: under Classic graphics the Classic ones alone, since no video plays there. */
static inline int Options_Theme(int stored, int graphics, int expansion, int both) {
    if (stored <= WC3_THEME_AUTO || stored > WC3_THEME_BOTH) stored = both ? WC3_THEME_BOTH : expansion ? WC3_THEME_TFT : WC3_THEME_ROC;
    if (!graphics && stored <= WC3_THEME_TFT) stored += WC3_THEME_ROC_SD - WC3_THEME_ROC;
    return stored;
}

#endif
