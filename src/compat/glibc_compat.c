/*
 * Provide __isoc23_strtol family to satisfy references from libprotobuf.a
 * (compiled on glibc 2.38+). These are simple wrappers around the regular
 * strtol functions, which have been available since glibc 2.2.5.
 *
 * By providing these as regular (non-versioned) definitions, the linker
 * resolves references to them instead of requiring GLIBC_2.38 from libc.so.
 */
#include <stdlib.h>
#include <errno.h>

/* strtol is NOT redirected to __isoc23_strtol in this compilation unit
   because we include stdlib.h without _GNU_SOURCE or the C2X redirect.
   But since CMake compiles C files with the same flags as C++, we need
   to suppress the redirect explicitly. */
#undef __isoc23_strtol
#undef __isoc23_strtoul  
#undef __isoc23_strtoll
#undef __isoc23_strtoull
#undef strtol
#undef strtoul
#undef strtoll
#undef strtoull

/* Use __asm__ to call the PLT entry directly, avoiding the redirect.
   On glibc 2.38+, strtol@plt resolves to __isoc23_strtol at runtime,
   but on older glibc, it resolves to the regular strtol. Either way,
   our wrapper provides a non-versioned symbol that satisfies the linker. */

long __isoc23_strtol(const char *nptr, char **endptr, int base) {
    return strtol(nptr, endptr, base);
}

unsigned long __isoc23_strtoul(const char *nptr, char **endptr, int base) {
    return strtoul(nptr, endptr, base);
}

long long __isoc23_strtoll(const char *nptr, char **endptr, int base) {
    return strtoll(nptr, endptr, base);
}

unsigned long long __isoc23_strtoull(const char *nptr, char **endptr, int base) {
    return strtoull(nptr, endptr, base);
}
