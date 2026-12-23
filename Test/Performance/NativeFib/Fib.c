#include <stdint.h>

#ifndef KRT_FIB_NAME
#define KRT_FIB_NAME fib_c
#endif

/* Separate translation unit, runtime input, no memoization or constant folding. */
__attribute__((noinline)) int32_t KRT_FIB_NAME(int32_t n) {
    if (n <= 1) {
        return n;
    }
    return KRT_FIB_NAME(n - 1) + KRT_FIB_NAME(n - 2);
}
