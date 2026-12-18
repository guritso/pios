/* A separate PiOS userspace executable, distributed by the local demo catalog. */
#include <stdint.h>
#include "pios/proc.h"

#ifndef HELLO_TEXT
#define HELLO_TEXT "Hello from /bin/hello!\n"
#endif
static const char text[] = HELLO_TEXT;
static int call(unsigned op, unsigned a, unsigned b, unsigned c)
{
    register unsigned r0 __asm__("r0") = a;
    register unsigned r1 __asm__("r1") = b;
    register unsigned r2 __asm__("r2") = c;
    register unsigned r7 __asm__("r7") = op;
    __asm__ volatile("svc #0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory");
    return (int)r0;
}
__attribute__((noreturn)) void _start(void)
{
    int n = call(SYS_WRITE, 1, (unsigned)(uintptr_t)text, sizeof text - 1);
    call(SYS_EXIT, n == sizeof text - 1 ? 0 : 1, 0, 0);
    for (;;) {
    }
}
