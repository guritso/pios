/* Minimal freestanding C runtime for the offline stack build. */
#include <stddef.h>
void *memcpy(void *d, const void *s, size_t n)
{
    unsigned char *p = d;
    const unsigned char *q = s;
    while (n--)
        *p++ = *q++;
    return d;
}
void *memset(void *d, int value, size_t n)
{
    unsigned char *p = d;
    while (n--)
        *p++ = value;
    return d;
}
int memcmp(const void *a, const void *b, size_t n)
{
    const unsigned char *p = a, *q = b;
    while (n--) {
        if (*p != *q)
            return *p - *q;
        p++;
        q++;
    }
    return 0;
}
void __aeabi_memcpy(void *d, const void *s, size_t n) { memcpy(d, s, n); }
void __aeabi_memcpy4(void *d, const void *s, size_t n) { memcpy(d, s, n); }
void __aeabi_memclr4(void *d, size_t n) { memset(d, 0, n); }
void abort(void) { __builtin_trap(); }
size_t strlen(const char *s)
{
    const char *end = s;
    while (*end)
        end++;
    return end - s;
}
