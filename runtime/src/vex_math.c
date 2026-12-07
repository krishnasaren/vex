
/* VEX Runtime — Math */

#include "../include/vex_rt.h"

#include <math.h>
#include <stdint.h>
#include <limits.h>

double vex_math_sqrt(double x)       { return sqrt(x); }
double vex_math_pow(double b, double e) { return pow(b, e); }
double vex_math_log(double x)        { return log(x); }
double vex_math_log2(double x)       { return log2(x); }
double vex_math_log10(double x)      { return log10(x); }
double vex_math_sin(double x)        { return sin(x); }
double vex_math_cos(double x)        { return cos(x); }
double vex_math_tan(double x)        { return tan(x); }
double vex_math_floor(double x)      { return floor(x); }
double vex_math_ceil(double x)       { return ceil(x); }
double vex_math_round(double x)      { return round(x); }
double vex_math_abs_f64(double x)    { return fabs(x); }

int64_t vex_math_abs_i64(int64_t x)
{
    if (x == INT64_MIN)
        vex_panic("integer absolute value overflow",
                  sizeof("integer absolute value overflow") - 1,
                  __FILE__, __LINE__);

    return x < 0 ? -x : x;
}

uint64_t vex_math_min_u64(uint64_t a, uint64_t b)
{
    return a < b ? a : b;
}

uint64_t vex_math_max_u64(uint64_t a, uint64_t b)
{
    return a > b ? a : b;
}

int64_t vex_math_min_i64(int64_t a, int64_t b)
{
    return a < b ? a : b;
}

int64_t vex_math_max_i64(int64_t a, int64_t b)
{
    return a > b ? a : b;
}

double vex_math_min_f64(double a, double b)
{
    return fmin(a, b);
}

double vex_math_max_f64(double a, double b)
{
    return fmax(a, b);
}

/*
 * xorshift64* generator.
 * Atomic compare/exchange makes concurrent calls data-race-free.
 * This is a non-cryptographic PRNG, not suitable for secrets.
 */
static uint64_t vex_random_state = UINT64_C(0x853c49e6748fea9b);

uint64_t vex_random_u64(void)
{
    uint64_t old_state;
    uint64_t new_state;

    do {
        old_state = __atomic_load_n(
            &vex_random_state, __ATOMIC_RELAXED
        );

        new_state = old_state;
        new_state ^= new_state >> 12;
        new_state ^= new_state << 25;
        new_state ^= new_state >> 27;

        if (new_state == 0)
            new_state = UINT64_C(0x853c49e6748fea9b);

    } while (!__atomic_compare_exchange_n(
        &vex_random_state,
        &old_state,
        new_state,
        false,
        __ATOMIC_RELAXED,
        __ATOMIC_RELAXED
    ));

    return new_state * UINT64_C(0x2545f4914f6cdd1d);
}

double vex_random_f64(void)
{
    return (double)(vex_random_u64() >> 11) /
           9007199254740992.0;
}
