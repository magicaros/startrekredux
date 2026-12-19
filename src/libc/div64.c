#include <stdint.h>

static uint64_t udivmod64(uint64_t num, uint64_t den, uint64_t *rem_out) {
    uint64_t quot = 0;
    uint64_t rem = 0;

    if (den == 0) {
        if (rem_out) {
            *rem_out = 0;
        }
        return 0;
    }

    for (int i = 63; i >= 0; i--) {
        rem = (rem << 1) | ((num >> i) & 1ULL);
        if (rem >= den) {
            rem -= den;
            quot |= (1ULL << i);
        }
    }

    if (rem_out) {
        *rem_out = rem;
    }
    return quot;
}

uint64_t __udivmoddi4(uint64_t a, uint64_t b, uint64_t *rem) {
    return udivmod64(a, b, rem);
}

int64_t __divmoddi4(int64_t a, int64_t b, int64_t *rem) {
    int neg_q = 0;
    int neg_r = 0;
    uint64_t ua = (a < 0) ? (neg_q = !neg_q, neg_r = 1, (uint64_t)(-(a + 1)) + 1ULL) : (uint64_t)a;
    uint64_t ub = (b < 0) ? (neg_q = !neg_q, (uint64_t)(-(b + 1)) + 1ULL) : (uint64_t)b;
    uint64_t urem = 0;
    uint64_t uq = udivmod64(ua, ub, &urem);
    if (rem) {
        *rem = neg_r ? -(int64_t)urem : (int64_t)urem;
    }
    return neg_q ? -(int64_t)uq : (int64_t)uq;
}

uint64_t __udivdi3(uint64_t a, uint64_t b) {
    return udivmod64(a, b, (uint64_t *)0);
}

uint64_t __umoddi3(uint64_t a, uint64_t b) {
    uint64_t rem = 0;
    udivmod64(a, b, &rem);
    return rem;
}

int64_t __divdi3(int64_t a, int64_t b) {
    int neg = 0;
    uint64_t ua = (a < 0) ? (neg = !neg, (uint64_t)(-(a + 1)) + 1ULL) : (uint64_t)a;
    uint64_t ub = (b < 0) ? (neg = !neg, (uint64_t)(-(b + 1)) + 1ULL) : (uint64_t)b;
    uint64_t q = udivmod64(ua, ub, (uint64_t *)0);
    return neg ? -(int64_t)q : (int64_t)q;
}

int64_t __moddi3(int64_t a, int64_t b) {
    int neg = 0;
    uint64_t ua = (a < 0) ? (neg = 1, (uint64_t)(-(a + 1)) + 1ULL) : (uint64_t)a;
    uint64_t ub = (b < 0) ? ((uint64_t)(-(b + 1)) + 1ULL) : (uint64_t)b;
    uint64_t rem = 0;
    udivmod64(ua, ub, &rem);
    return neg ? -(int64_t)rem : (int64_t)rem;
}
