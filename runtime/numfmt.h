// The number formatter, in one place, because two sides need it: the runtime
// when it prints a value and the compiler when it folds a number into a string.
// They were separate copies before, and a fix to one of them left "1e-07" in
// constant-folded strings while the runtime printed "1e-7".
//
// ECMAScript picks the notation from the decimal exponent, not from the C
// library's %g rule: decimal while -6 < n <= 21 and an exponent outside that,
// written without zero padding. So %g's own answer is wrong for this language
// in three visible ways - it pads a two-digit exponent ("1e-07" where the
// language writes "1e-7"), it switches to exponent form below 1e-4 ("1e-05"
// where the language writes "0.00001"), and it shows an exponent as soon as
// the significant digits run out. Hence the digits are found with %g's
// round-trip search and then written out here.

#ifndef TANDEM_NUMFMT_H
#define TANDEM_NUMFMT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The shortest decimal that parses back to `d`, split into the two things
// Number::toString needs: k significant digits in `digits`, and n such that the
// value is 0.digits x 10^n. Returns false if no precision in [15, 17]
// round-trips, which cannot happen for a finite double.
static inline bool tandem_numfmt_shortest(double d, char *digits, int *k_out, int *n_out) {
    char buf[40];
    bool round_trips = false;
    for (int prec = 15; prec <= 17; prec++) {
        snprintf(buf, sizeof buf, "%.*g", prec, d);
        if (strtod(buf, NULL) == d) {
            round_trips = true;
            break;
        }
    }
    if (!round_trips) return false;
    int k = 0, intdigits = 0, exp10 = 0;
    bool seen_point = false;
    for (const char *p = buf; *p; p++) {
        if (*p >= '0' && *p <= '9') {
            digits[k++] = *p;
            if (!seen_point) intdigits++;
        } else if (*p == '.') {
            seen_point = true;
        } else if (*p == 'e' || *p == 'E') {
            exp10 = atoi(p + 1);
            break;
        }
    }
    int zeros = 0;
    while (zeros < k - 1 && digits[zeros] == '0') zeros++;
    if (zeros) memmove(digits, digits + zeros, (size_t)(k - zeros));
    k -= zeros;
    digits[k] = 0;
    *k_out = k;
    *n_out = intdigits + exp10 - zeros;
    return true;
}

// Writes `d` in the notation ECMAScript's Number::toString prescribes and
// returns the length written. The caller has already dealt with NaN, the
// infinities, zero and the integral values below 1e21, which have their own
// exact forms.
static inline size_t tandem_numfmt(double d, char *buf, size_t cap) {
    char digits[24];
    int k = 0, n = 0;
    if (!tandem_numfmt_shortest(d, digits, &k, &n)) {
        snprintf(buf, cap, "%.17g", d);
        return strlen(buf);
    }
    char out[48];
    size_t at = 0;
    if (d < 0) out[at++] = '-';
    if (k <= n && n <= 21) {
        for (int i = 0; i < k; i++) out[at++] = digits[i];
        for (int i = k; i < n; i++) out[at++] = '0';
    } else if (0 < n && n <= 21) {
        for (int i = 0; i < n; i++) out[at++] = digits[i];
        out[at++] = '.';
        for (int i = n; i < k; i++) out[at++] = digits[i];
    } else if (-6 < n && n <= 0) {
        out[at++] = '0';
        out[at++] = '.';
        for (int i = 0; i < -n; i++) out[at++] = '0';
        for (int i = 0; i < k; i++) out[at++] = digits[i];
    } else {
        out[at++] = digits[0];
        if (k > 1) {
            out[at++] = '.';
            for (int i = 1; i < k; i++) out[at++] = digits[i];
        }
        out[at++] = 'e';
        int e = n - 1;
        if (e < 0) {
            out[at++] = '-';
            e = -e;
        } else {
            out[at++] = '+';
        }
        char eb[8];
        int en = 0;
        do {
            eb[en++] = (char)('0' + e % 10);
            e /= 10;
        } while (e);
        while (en) out[at++] = eb[--en];
    }
    out[at] = 0;
    if (at + 1 > cap) {
        snprintf(buf, cap, "%.17g", d);
        return strlen(buf);
    }
    memcpy(buf, out, at + 1);
    return at;
}

#endif
