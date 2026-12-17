/* Run at the repository root:
 * cc -std=c11 -Wall -Wextra -Werror -I. drivers/mtd/nv.c tests/mtd/check.c -o /tmp/pios-mtd && /tmp/pios-mtd
 */
#include "drivers/mtd/nv_fat12.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static unsigned le16(const unsigned char *p)
{
    return p[0] | (p[1] << 8);
}

/* Only alter a synthetic buffer, never a mapped firmware record. */
static void corrupt_records(void)
{
    uint16_t image[800] = {0};
    struct nv_fat12 mock = {.flash = image};
    for (unsigned i = 0; i < 3; ++i) {
        unsigned rec = i * 520;
        uint16_t *header = image + rec/2;
        header[0] = header[2] = NVF_ITEM0;
        header[3] = 512;
        header[4] = i == 2;
        header[1] = (uint16_t)(0xc414u + rec + NVF_ITEM0 + 511u + 0x100u + header[4]);
        nvf_record(&mock, rec, 0);
        assert(mock.offsets[0] == (i == 2 ? NVF_AMBIGUOUS : 8));
    }
    mock.offsets[0] = 0;
    image[1] ^= 1;
    nvf_record(&mock, 0, 0);
    assert(mock.offsets[0] == NVF_AMBIGUOUS);
}

int main(void)
{
    corrupt_records();
    unsigned char data[512], fat[512], guard[512];
    memset(guard, 0xcc, sizeof guard);
    assert(nv_read(0, data) == -1);
    assert(nv_open() == 154);
    assert(nv_read(154, data) == -1 && nv_read(UINT32_MAX, data) == -1);
    assert(nv_read(0, NULL) == -1);
    assert(nv_read(0, data) == 0);
    assert(le16(data+11) == 512 && data[13] == 1 && le16(data+14) == 1);
    assert(data[16] == 1 && le16(data+17) == 512 && le16(data+19) == 154);
    assert(le16(data+22) == 1 && le16(data+510) == 0xaa55);
    assert(nv_read(1, fat) == 0);
    for (unsigned i = 2; i < 34; ++i)
        assert(nv_read(i, data) == 0);
    unsigned allocated = 0, readable = 0, holes = 0;
    for (unsigned i = 34; i < 154; ++i) {
        unsigned cluster = i - 32;
        unsigned link = le16(fat+cluster*3/2);
        link = cluster & 1 ? link >> 4 : link & 0xfff;
        if (link)
            ++allocated;
        memcpy(data, guard, sizeof guard);
        if (nv_read(i, data)) {
            ++holes;
            assert(memcmp(data, guard, sizeof guard) == 0);
        } else if (link) {
            ++readable;
        }
    }
    printf("FAT12 154 sectors, %u available, %u missing, %u/%u allocated clusters readable\n",
           154-holes, holes, readable, allocated);
    assert(holes == 101 && readable == 19 && allocated == 60);
    return 0;
}
