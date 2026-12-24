#ifndef WC3_COMMAND_CARD_H
#define WC3_COMMAND_CARD_H

/* The 4 by 3 command card's cells and how buttons that share one are laid out, for the game's cards (hud_unit.c)
 * and the Options' Hotkeys page, which shows a unit's card from the data (hotkeys.c,
 * docs/games/warcraft-3/command-card-layout.md). */

#include "common/shared.h"

#define COMMAND_CARD_COLUMNS 4 // cells; the command card's width, Buttonpos x 0-3
#define COMMAND_CARD_ROWS 3    // cells; its height, Buttonpos y 0-2
#define COMMAND_CARD_CELLS (COMMAND_CARD_COLUMNS * COMMAND_CARD_ROWS) // cells; buttons one card shows at once

/* Buttons that share a cell, or name none, laid out as 1.29.2 does on every card (measured 2026-12-13, #723): in
 * card order the first keeps its cell, each later one takes the first free cell after its own, row by row to the
 * card's end, then the nearest free cell before it; one with no free cell is not shown (twelve Paladin copies on one
 * Altar cell show eleven). Buttons that name no cell (from[i] -1) are placed after the rest, from 0,0, so they never
 * take an authored cell. taken marks cells already used (the build menu's Cancel); to[i] is the cell, -1 for none. */
static inline void CommandCard_Place(int8_t const *from, int8_t *to, uint32_t count, uint32_t taken) {
    FOR_LOOP(pass, 2) FOR_LOOP(i, count) {
        bool const named = from[i] >= 0 && from[i] < COMMAND_CARD_CELLS;
        int32_t const first = named ? from[i] : 0;
        int32_t cell = first;
        if (named == (pass == 1)) continue;
        while (cell < COMMAND_CARD_CELLS && taken & (1u << cell)) cell++;
        if (cell == COMMAND_CARD_CELLS) cell = first - 1;
        while (cell >= 0 && cell < first && taken & (1u << cell)) cell--;
        to[i] = (int8_t)cell;
        if (cell >= 0) taken |= 1u << cell;
    }
}

#endif
