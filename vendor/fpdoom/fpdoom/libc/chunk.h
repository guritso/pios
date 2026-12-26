#pragma once
/* Shared by the allocator and the checked PiOS heap walker. */
struct _mchunk {
    struct _mchunk *prev;
    uintptr_t owner;
    intptr_t size;
};
