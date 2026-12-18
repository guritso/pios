#include <stddef.h>
#include "env.h"

struct environment process_env;
char *environ[PROC_ENVC + 1];

/* No libgcc in the user ELF; armv5te has no hardware divide. */
unsigned __aeabi_uidiv(unsigned n, unsigned d)
{
    if (!d)
        return 0;
    unsigned q = 0, r = 0;
    for (int i = 31; i >= 0; --i) {
        r = (r << 1) | ((n >> i) & 1u);
        if (r >= d) {
            r -= d;
            q |= 1u << i;
        }
    }
    return q;
}

void __aeabi_memclr4(void *ptr, size_t n)
{
    unsigned char *p = ptr;
    while (n--) *p++ = 0;
}
