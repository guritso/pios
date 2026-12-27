#pragma once
/* SC6531E SFC_IEN, manual section 5.6.5. AHB reads share the instruction
 * buffer with software requests. Restore the entire read transaction
 * before switching back to memory-mapped flash, including on timeout. */
#define SFC_IEN REG32(0x20a00204)
struct sfc_saved {
    unsigned mask,mode,cmd[12],types[3];
};

static inline void sfc_poll_begin(struct sfc_saved *saved)
{
    sfc_base_t *s=SFC_BASE;
    saved->mask=SFC_IEN;
    saved->mode=s->cmd_set;
    for(unsigned i=0;i<12;i++) saved->cmd[i]=s->cmd[i];
    for(unsigned i=0;i<3;i++) saved->types[i]=s->type_info[i];
    SFC_IEN=saved->mask|1u;
    s->tbuf_clr=1;
    s->cmd_set=saved->mode & ~31u;
}

static inline void sfc_poll_end(const struct sfc_saved *saved)
{
    sfc_base_t *s=SFC_BASE;
    s->tbuf_clr=1;
    for(unsigned i=0;i<12;i++) s->cmd[i]=saved->cmd[i];
    for(unsigned i=0;i<3;i++) s->type_info[i]=saved->types[i];
    s->cmd_set=saved->mode;
    s->int_clr=1;
    SFC_IEN=saved->mask;
}
