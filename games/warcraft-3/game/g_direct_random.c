/* Direct launches share one locked stream between race choices, start locations and JASS (#1176).
 * The other simulation draws use G_Rand, seeded from the same seed (#2168). See lobby-options.md for the derivation
 * and controls. */
#include "g_local.h"

/* Equivalent feedback words solved from differences between wide GetRandomInt results with seed zero.
 * Three free bits were set to zero. No executable or game data is needed to reproduce these coefficients. */
static uint32_t const feedback[] = {
    0xff4172e8u, 0x6ea1cc9bu, 0x795880b3u, 0xbc33dd90u, 0x0c2cc613u, 0x99f1db8eu, 0xf9dafdb8u,
    0x20c7ece7u, 0x05856d08u, 0x3b0a1c10u, 0xac0fb5eeu, 0x43df21a5u, 0x59c4cde5u, 0xdc1a27c0u,
    0x67f3ca83u, 0xa76fa918u, 0x171604bfu, 0x6463bdebu, 0x3289e142u, 0x5651b2a0u, 0x1dad7db6u,
    0x8abe82deu, 0xbacba82fu, 0xa2f2cf75u, 0x6bc85fe9u, 0x68bb347eu, 0xe3939c1eu, 0x0bc9b43eu,
    0x5d35d4c2u, 0xd836c337u, 0x77924b9au, 0x9770fe2eu, 0x005bb9e0u, 0x49482238u, 0x710d6150u,
    0xd02a4fedu, 0x8139ef84u, 0x8747c1abu, 0x8b03af2bu, 0x45fa8898u, 0x62d11b55u, 0x264cfcf8u,
    0x953d76d5u, 0xf47a11e4u, 0x31782846u, 0xea601444u, 0x9d154a01u, 0xd96ca43fu, 0x6a9f3a1fu,
    0x0e747c4eu, 0x247f5212u, 0x9ee2a6d7u, 0xfb73965eu, 0x095c9406u, 0xf78df6d2u, 0x0753197bu,
    0x3065543cu, 0xf54da3c5u, 0x252d69e6u, 0x5a86ce91u, 0x4002b7f0u,
};

static uint32_t const periods[] = { 61, 59, 53, 47 };
static uint32_t const steps[] = { 7, 6, 3, 1 };

void G_DirectSeed(uint32_t seed) {
    level.setup.random_value = seed;
    FOR_LOOP(i, 4) level.setup.random_phase[i] = seed % periods[i];
}

uint32_t G_DirectDraw(void) {
    uint32_t word[4];
    FOR_LOOP(i, 4) {
        uint32_t *phase = &level.setup.random_phase[i];
        *phase = (*phase + periods[i] - steps[i]) % periods[i];
        word[i] = feedback[*phase];
    }
    level.setup.random_value += word[0] ^ ((word[1] << 3) | (word[1] >> 29)) ^
                                ((word[2] << 2) | (word[2] >> 30)) ^ ((word[3] << 1) | (word[3] >> 31));
    return level.setup.random_value;
}

/* The high half of the product selects the inclusive interval, even across the full signed range. Reversed bounds
 * count up from `low` too and wrap past the integer range, as 1.29.2 does (#1198: GetRandomInt(2147483647,0) can give
 * -776178540). */
int32_t G_DirectInteger(int32_t low, int32_t high) {
    return (int32_t)((uint32_t)low + (uint32_t)((G_RandomWidth(low, high) * G_DirectDraw()) >> 32));
}
