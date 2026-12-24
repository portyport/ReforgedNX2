/*
 * s_mdct.c - the inverse MDCT of Vorbis blocks as a DCT-IV, done with a complex FFT of a quarter of the block. The
 * identities are textbook ones: with h = size/2 coefficients, twist them by the angle pi(k + 1/8)/h into h/2 complex
 * numbers, transform, twist again, and the result's real and imaginary parts are the even samples from the front and
 * the odd ones from the back. The FFT is Stockham's, which needs no reordering: radix 4, and one step of 2 at the end
 * when the length asks for it. Real and imaginary parts lie apart, so the compiler can work on several at once.
 */
#include "s_vorbis_local.h"
#include <math.h>
#include <stdlib.h>

/* The vectors one FFT step reads and writes: the real parts, then the imaginary ones. */
typedef struct { float *re, *im; } mdctPair_t;

bool Mdct_Make(mdct_t *m, uint32_t size) {
    uint32_t const count = size / 4;
    double const pi = 3.14159265358979323846;
    float *turn;

    *m = (mdct_t){ .size = size };
    m->twist = malloc(2 * count * sizeof(float));
    m->turns = malloc(2 * count * sizeof(float)); /* six a butterfly: 6 * (n/4 + n/16 + ...) < 2n */
    m->slope = malloc(size / 2 * sizeof(float));
    if (!m->twist || !m->turns || !m->slope) return false;
    FOR_LOOP(i, count) {
        double const angle = pi * (8 * i + 1) / (4.0 * size);
        m->twist[i] = (float)cos(angle), m->twist[count + i] = (float)sin(angle);
    }
    turn = m->turns;
    for (uint32_t n = count; n >= 4; n /= 4) FOR_LOOP(p, n / 4) for (uint32_t k = 1; k < 4; k++) {
        double const angle = 2 * pi * p * k / n;
        *turn++ = (float)cos(angle), *turn++ = (float)-sin(angle);
    }
    FOR_LOOP(i, size / 2) {
        double const s = sin(pi * (i + 0.5) / size);
        m->slope[i] = (float)sin(pi / 2 * s * s);
    }
    return true;
}

void Mdct_Free(mdct_t *m) { free(m->twist), free(m->turns), free(m->slope), *m = (mdct_t){ 0 }; }

/* One butterfly of four at a time over `stride` neighbours, which share their factors. */
static void Mdct_Radix4(mdctPair_t x, mdctPair_t y, uint32_t quarter, uint32_t stride, float const *restrict turn) {
    FOR_LOOP(p, quarter) {
        float const *restrict re = x.re + stride * p, *restrict im = x.im + stride * p;
        float *restrict to_re = y.re + 4 * stride * p, *restrict to_im = y.im + 4 * stride * p;
        uint32_t const far = stride * quarter;
        float const c1 = turn[0], s1 = turn[1], c2 = turn[2], s2 = turn[3], c3 = turn[4], s3 = turn[5];
        turn += 6;
        FOR_LOOP(q, stride) {
            float const ar = re[q], ai = im[q], br = re[q + far], bi = im[q + far];
            float const cr = re[q + 2 * far], ci = im[q + 2 * far], dr = re[q + 3 * far], di = im[q + 3 * far];
            float const pr = ar + cr, pi = ai + ci, mr = ar - cr, mi = ai - ci;
            float const qr = br + dr, qi = bi + di, nr = br - dr, ni = bi - di;
            float const ur = mr + ni, ui = mi - nr, vr = pr - qr, vi = pi - qi, wr = mr - ni, wi = mi + nr;
            to_re[q] = pr + qr, to_im[q] = pi + qi;
            to_re[q + stride] = ur * c1 - ui * s1, to_im[q + stride] = ur * s1 + ui * c1;
            to_re[q + 2 * stride] = vr * c2 - vi * s2, to_im[q + 2 * stride] = vr * s2 + vi * c2;
            to_re[q + 3 * stride] = wr * c3 - wi * s3, to_im[q + 3 * stride] = wr * s3 + wi * c3;
        }
    }
}

static void Mdct_Radix2(mdctPair_t x, mdctPair_t y, uint32_t stride) {
    float const *restrict re = x.re, *restrict im = x.im;
    float *restrict to_re = y.re, *restrict to_im = y.im;
    FOR_LOOP(q, stride) {
        to_re[q] = re[q] + re[q + stride], to_im[q] = im[q] + im[q + stride];
        to_re[q + stride] = re[q] - re[q + stride], to_im[q + stride] = im[q] - im[q + stride];
    }
}

void Mdct_Run(mdct_t const *m, float *x, float *temp) {
    uint32_t const count = m->size / 4, half = m->size / 2;
    float const *c = m->twist, *s = m->twist + count, *turn = m->turns;
    mdctPair_t from = { temp, temp + count }, to = { x, x + count };
    uint32_t stride = 1;

    FOR_LOOP(i, count) {
        float const re = x[2 * i], im = x[half - 1 - 2 * i];
        from.re[i] = re * c[i] + im * s[i], from.im[i] = im * c[i] - re * s[i];
    }
    for (uint32_t n = count; n > 1; ) {
        mdctPair_t const swap = from;
        if (n >= 4) Mdct_Radix4(from, to, n / 4, stride, turn), turn += n / 4 * 6, n /= 4, stride *= 4;
        else Mdct_Radix2(from, to, stride), n = 1;
        from = to, to = swap;
    }
    if (from.re == x) memcpy(temp, x, half * sizeof(float)), from = (mdctPair_t){ temp, temp + count };
    FOR_LOOP(i, count) {
        float const re = from.re[i], im = from.im[i];
        x[2 * i] = re * c[i] + im * s[i], x[half - 1 - 2 * i] = re * s[i] - im * c[i];
    }
}
