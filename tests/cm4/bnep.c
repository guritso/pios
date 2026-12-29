/* One BNEP data header per idle callback. No HCI, heap, timers or wait loop. */
#include "page.h"

static void copy6(volatile uint8_t *to, const volatile uint8_t *from)
{
    for (unsigned i = 0; i < 6; i++)
        to[i] = from[i];
}

static int differs(const volatile uint8_t *a, const volatile uint8_t *b)
{
    for (unsigned i = 0; i < 6; i++)
        if (a[i] != b[i])
            return 1;
    return 0;
}

unsigned translate(unsigned op, unsigned n, unsigned *start, unsigned *size)
{
    volatile uint8_t *in = shared->data + HEADROOM;
    uint8_t dst[6], src[6];
    unsigned type, header;

    if (!n || n > MTU + BNEP_MAX)
        return INVALID;
    if (op == RX) {
        type = in[0];
        /* Control, extensions and unknown encodings belong to BTstack. */
        if (type == 1 || type > 4)
            return HOST;
        header = type == 0 ? 15 : type == 2 ? 3 : 9;
        if (n < header || n - header > MTU)
            return INVALID;
        if (in[header - 2] == 0xff && in[header - 1] == 0xff)
            return HOST;
        copy6(dst, type == 0 || type == 4 ? in + 1 : shared->local);
        copy6(src, type == 0 ? in + 7 : type == 3 ? in + 1 : shared->peer);
        *start = HEADROOM + header - ETH;
        *size = n - header + ETH;
        copy6(shared->data + *start, dst);
        copy6(shared->data + *start + 6, src);
    } else if (op == TX) {
        if (n < ETH || n > ETH + MTU)
            return INVALID;
        /* The host must already have applied channel filters and MTU. */
        if (in[12] == 0xff && in[13] == 0xff)
            return HOST;
        copy6(dst, in);
        copy6(src, in + 6);
        int d = differs(dst, shared->peer);
        int s = differs(src, shared->local);
        type = d ? (s ? 0 : 4) : (s ? 3 : 2);
        header = 3 + 6 * (s + d);
        *start = HEADROOM + ETH - header;
        *size = n - ETH + header;
        volatile uint8_t *out = shared->data + *start;
        *out++ = type;
        if (d) {
            copy6(out, dst);
            out += 6;
        }
        if (s)
            copy6(out, src);
    } else {
        return INVALID;
    }
    /* EtherType and payload already occupy the correct positions. */
    return FRAME;
}

#ifdef HOST_REFERENCE
/* Same translator on ARM9, with an already staged packet and link state. */
unsigned direct(unsigned op, unsigned n, unsigned *view)
{
    unsigned status = translate(op, n, view, view + 1);
    if (status == FRAME)
        view[0] += (uint32_t)shared->data;
    return status;
}
#else
void service(void)
{
    uint32_t seq = shared->request;
    if (seq == shared->reply)
        return;
    __asm__ volatile("dmb sy" ::: "memory");
    unsigned start = 0, size = 0;
    unsigned op = shared->op, n = shared->size;
    unsigned status;
#ifdef STACK_TEST
    if (op >= START)
        status = network(op, n, &start, &size);
    else
#endif
        status = translate(op, n, &start, &size);
    shared->start = start;
    shared->length = size;
    shared->status = status;
    __asm__ volatile("dmb sy" ::: "memory");
    shared->reply = seq;
}
#endif
