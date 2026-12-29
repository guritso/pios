#pragma once
/* End-exclusive byte offsets relative to NOR. Read by tools/nor_v2.py too. */
#define V2_BASE 0x001000u
#define V2_BANK 0x1c0000u
#define V2_STAGE 0x381000u
#define V2_NV 0x3a8000u
#define V2_TAG 0x32544956u
#if V2_BASE + 2*V2_BANK != V2_STAGE || V2_BASE != 4096 || V2_BANK % 4096
#error Invalid NOR layout
#endif
#ifndef __ASSEMBLER__
#include <stdint.h>
static inline int vita_v2_layout(const volatile uint32_t *m)
{
    return m && m[0]==0xe59ff01c && m[9]==V2_STAGE &&
           m[V2_STAGE/4+1]==V2_TAG && m[V2_STAGE/4+2]==V2_BASE &&
           m[V2_STAGE/4+3]==V2_BANK && m[V2_STAGE/4+4]==V2_NV;
}
#endif
