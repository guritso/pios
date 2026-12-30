#pragma once
#include "board.h"

/* Bounded polling, usable from IRAM before the stage is copied. */
#define ADI_FIFO 0x82000004u
#define WAIT_POLLS 100000u

static int wait_mask(uint32_t reg,uint32_t mask,uint32_t wanted)
{
    for (unsigned i=0; i<WAIT_POLLS; i++)
        if ((REG32(reg)&mask)==wanted) return 0;
    return -1;
}
static int adi_read16(uint32_t reg,uint32_t *out)
{
    if(wait_mask(ADI_FIFO,1u<<21,1u<<21))return -1;
    uint32_t offset=reg&0xfff;
    REG32(0x82000008u)=offset;
    for(unsigned i=0;i<WAIT_POLLS;i++){
        uint32_t r=REG32(0x8200000cu);
        if(!(r>>31)){
            if((r>>16)!=offset)continue; /* previous reply still latched */
            *out=r&0xffff;return 0;
        }
    }
    return -1;
}
static int adi_write16(uint32_t reg,uint32_t value)
{
    if(wait_mask(ADI_FIFO,1u<<22,0))return -1;
    REG32(reg)=value&0xffff;
    return wait_mask(ADI_FIFO,1u<<21,1u<<21);
}
