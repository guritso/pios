/* SC6531E SFC_IEN, manual section 5.6.5. Enable only CS0 while polling
 * completion, before the kernel enables interrupts. */
#define SFC_IEN REG32(0x20a00204)
static inline unsigned sfc_poll_begin(void)
{
    unsigned previous = SFC_IEN;
    SFC_IEN = previous | 1u;
    return previous;
}

static inline void sfc_poll_end(unsigned previous)
{
    SFC_BASE->int_clr = 1;
    SFC_IEN = previous;
}
