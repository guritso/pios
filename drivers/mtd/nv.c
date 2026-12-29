#include "nv_fat12.h"

#ifdef __arm__
#include "syscode.h"
#ifdef PIOS_NOR_V2
extern int vita_profile_ready(void);
#endif
#else
#include <stdio.h>
#endif

static struct nv_fat12 volume;

__attribute__((noinline,used)) const volatile uint32_t *nv_map(void)
{
#ifdef __arm__
    /* Only use the aperture already mapped by the VITA boot SDK. */
#if CHIP == 1 && INIT_MMU && defined(FIRMWARE_SIZE)
    if (FIRMWARE_SIZE == FLASH_RO_BYTES && sys_data.chip_id == 0x65620001u &&
#ifdef PIOS_NOR_V2
        vita_profile_ready())
#else
        (uintptr_t)sys_data.keymap_addr == 0x100905fcu)
#endif
        return (const volatile uint32_t *)(uintptr_t)0x10000000u;
#endif
    return NULL;
#else
    static uint32_t image[FLASH_RO_BYTES / 4];
    FILE *f = fopen("backup/leitura1.bin", "rb");
    if (!f)
        return NULL;
    int ok = fread(image, 1, sizeof image, f) == sizeof image &&
             fgetc(f) == EOF && !ferror(f);
    fclose(f);
    return ok ? image : NULL;
#endif
}

#ifdef PIOS_NOR_V2
__attribute__((noinline,used))
#endif
unsigned nv_open(void)
{
    int status = nv_fat12_init(&volume);
    /* Each step consumes records or advances to the next block. */
    while (status == NVF_PENDING)
        status = nv_fat12_step(&volume);
    if (status != NVF_OK)
        return 0;
    /* BPB, FAT and all root sectors must be available without ambiguity. */
    for (unsigned i = 0; i < 34; ++i)
        if (!volume.offsets[i] || volume.offsets[i] == NVF_AMBIGUOUS) {
            volume.result = NVF_UNAVAILABLE;
            return 0;
        }
    return NVF_SECTORS;
}

int nv_read(unsigned lba, unsigned char *dst)
{
    return nv_fat12_read(&volume, lba, dst) == NVF_OK ? 0 : -1;
}
