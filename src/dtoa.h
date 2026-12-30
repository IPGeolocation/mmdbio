/* Shortest round-trip decimal conversion for IEEE-754 float and double
 * (Schubfach algorithm, matching Go's strconv.FormatFloat prec=-1). */
#ifndef DTOA_H
#define DTOA_H

#include <stdint.h>

/* Converts a finite, strictly positive value f (bits = 32 or 64) to its
 * shortest decimal significand *sig (with no trailing zeros) and base-10
 * exponent *exp10 such that (*sig) * 10^(*exp10) rounds back to f. */
void dtoa_shortest(double f, int bits, uint64_t *sig, int32_t *exp10);

#endif
