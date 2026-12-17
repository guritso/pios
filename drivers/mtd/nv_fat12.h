#pragma once
#include <stdint.h>
#include <string.h>
#include "nv.h"
#include "flash_ro.h"

/* Stock Vita only: its original NV-backed FAT12, not contiguous NOR.
 * Evidence: reverse-vita/armazenamento/flash-sd-funcoes.md and
 * reverse-vita/firmware/nv-itens.md. No arbitrary NV item API. */
enum { NVF_SECTORS=154, NVF_ITEM0=0x0b54, NVF_START=0x3b0000u,
       NVF_BLOCK=0x8000, NVF_BLOCKS=10, NVF_BUDGET=16 };
enum { NVF_OK=0, NVF_PENDING=1, NVF_UNAVAILABLE=-1, NVF_MISSING=-2,
       NVF_CONFLICT=-3, NVF_RANGE=-4 };
struct nv_fat12 {
    const volatile uint16_t *flash;
    uint32_t offsets[NVF_SECTORS];
    uint16_t position;
    uint8_t block;
    int result;
};
#define NVF_AMBIGUOUS UINT32_MAX

static inline uint16_t nvf_le16(const struct nv_fat12 *s,uint32_t n)
{
    return s->flash[n/2];
}

static inline int nv_fat12_init(struct nv_fat12 *s)
{
    memset(s,0,sizeof *s);
    const volatile uint32_t *map=nv_map();
    if (!flash_ro_has_layout(map)) return s->result=NVF_UNAVAILABLE;
    s->flash=(const volatile uint16_t *)map;
    return s->result=NVF_PENDING;
}

static inline int nvf_bpb(const struct nv_fat12 *s)
{
    uint32_t p=s->offsets[0], fat=s->offsets[1];
    if (!p || p==NVF_AMBIGUOUS || !fat || fat==NVF_AMBIGUOUS)
        return 0;
    /* Exactly the known geometry; label and serial are allowed to vary. */
    return nvf_le16(s,p)==0x3cebu && (nvf_le16(s,p+2)&255u)==0x90u &&
           (nvf_le16(s,p+10)>>8)==0 && nvf_le16(s,p+510)==0xaa55u && nvf_le16(s,p+12)==0x0102u &&
           nvf_le16(s,p+14)==1u && nvf_le16(s,p+16)==1u &&
           nvf_le16(s,p+18)==0x9a02u && nvf_le16(s,p+20)==0xf800u &&
           nvf_le16(s,p+22)==1u && nvf_le16(s,fat)==0xfff8u &&
           (nvf_le16(s,fat+2)&255u)==0xffu;
}

static inline void nvf_record(struct nv_fat12 *s, uint32_t rec, unsigned index)
{
    const uint32_t p=rec+8;
    uint32_t sum=0xc414u+(rec&0xffffu)+NVF_ITEM0+index+511u+0x100u;
    uint32_t old=s->offsets[index];
    int same=old && old!=NVF_AMBIGUOUS;
    if (old==NVF_AMBIGUOUS) return;
    for (unsigned i=0;i<512;i+=2) {
        unsigned value=nvf_le16(s,p+i);
        sum+=value;
        if (same && value!=nvf_le16(s,old+i)) same=0;
    }
    /* Contradictory active records cannot be ordered from physical address
     * nor sequence alone: blocks are recycled, and a 0xffff sequence is
     * present in otherwise parseable media. Only consensus is safe here. */
    if ((uint16_t)sum!=nvf_le16(s,rec+2) || (old && !same))
        s->offsets[index]=NVF_AMBIGUOUS;
    else if (!old)
        s->offsets[index]=p;
}

static inline int nv_fat12_step(struct nv_fat12 *s)
{
    if (s->result!=NVF_PENDING) return s->result;
    for (unsigned i=0;i<NVF_BUDGET && s->block<NVF_BLOCKS;++i) {
        const uint32_t base=NVF_START+(uint32_t)s->block*NVF_BLOCK;
        const unsigned pos=s->position;
        const unsigned end=NVF_BLOCK-4;
        if ((!pos && nvf_le16(s,base+NVF_BLOCK-2)!=0x55aau) || pos>end-8 ||
            nvf_le16(s,base+pos)==0xffffu) {
            ++s->block;
            s->position=0;
            continue;
        }
        const uint32_t rec=base+pos;
        const unsigned active=nvf_le16(s,rec), duplicate=nvf_le16(s,rec+4);
        const unsigned len=nvf_le16(s,rec+6);
        if (!len || len>end-pos-8 || ((len+1u)&~1u)>end-pos-8 ||
            (active && active!=duplicate))
            return s->result=NVF_UNAVAILABLE;
        if (active>=NVF_ITEM0 && active<NVF_ITEM0+NVF_SECTORS) {
            if (len==512u) nvf_record(s,rec,active-NVF_ITEM0);
            else s->offsets[active-NVF_ITEM0]=NVF_AMBIGUOUS;
        }
        s->position=pos+8+((len+1u)&~1u);
    }
    if (s->block<NVF_BLOCKS) return NVF_PENDING;
    return s->result=nvf_bpb(s) ? NVF_OK : NVF_UNAVAILABLE;
}

static inline int nv_fat12_read(void *ctx,uint32_t sector,uint8_t out[512])
{
    const struct nv_fat12 *s=ctx;
    if (!s || s->result!=NVF_OK || !s->flash) return NVF_UNAVAILABLE;
    if (sector>=NVF_SECTORS || !flash_ro_output_ok(out,512)) return NVF_RANGE;
    const uint32_t p=s->offsets[sector];
    if (!p) return NVF_MISSING;
    if (p==NVF_AMBIGUOUS) return NVF_CONFLICT;
    for (unsigned i=0;i<512;i+=2) {
        unsigned q=nvf_le16(s,p+i);
        out[i]=(uint8_t)q;
        out[i+1]=(uint8_t)(q>>8);
    }
    return NVF_OK;
}
