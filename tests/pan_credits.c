#include <assert.h>
#include "credits.h"
int main(void)
{
    uint8_t event[] = {4, 0x13, 9, 2, 1, 0, 3, 0, 2, 1, 1, 0};
    assert(acl_drained(event, sizeof event, 258, 1));
    assert(acl_drained(event, sizeof event, 1, 3));
    assert(!acl_drained(event, sizeof event, 1, 4));
    assert(!acl_drained(event, sizeof event, 1, 2));
    assert(!acl_drained(event, sizeof event, 2, 1));
    assert(!acl_drained(event, sizeof event, 0xffff, 1));
    assert(!acl_drained(event, sizeof event, 258, 0));
    for (unsigned n = 0; n < sizeof event; n++)
        assert(!acl_drained(event, n, 1, 3));
    event[3]++;
    assert(!acl_drained(event, sizeof event, 1, 3));
    event[3]--;
    event[1] = 0x0e;
    assert(!acl_drained(event, sizeof event, 1, 3));
}
