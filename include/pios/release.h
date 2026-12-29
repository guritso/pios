#pragma once

/* The installed loader orders signed uint32_t releases. Preserve existing
 * major-only IDs. Tagged IDs sort after them and compare lexicographically. */
#define RELEASE_TAG 0x80000000u
static inline unsigned release_id(unsigned major,unsigned minor,unsigned patch)
{
    if(!major || major>32767 || minor>255 || patch>255) return 0;
    if(major<=12 && !minor && !patch) return major;
    if(major<12) return 0;
    return RELEASE_TAG | (major<<16) | (minor<<8) | patch;
}
/* Layout 2 public epoch. The loader compares raw unsigned IDs, including
 * the confirmed 12.5.0 migration bank (0x800c0500). */
#define RELEASE_EPOCH 0xc0000000u
static inline unsigned public_release_id(unsigned major,unsigned minor,unsigned patch)
{
    if(!major || major>16383 || minor>255 || patch>255) return 0;
    return RELEASE_EPOCH | (major<<16) | (minor<<8) | patch;
}
static inline unsigned release_major(unsigned id)
{
    if(id>=RELEASE_EPOCH) return (id>>16)&16383;
    return id&RELEASE_TAG ? (id>>16)&32767 : id;
}
static inline unsigned release_minor(unsigned id)
{
    return id&RELEASE_TAG ? (id>>8)&255 : 0;
}
static inline unsigned release_patch(unsigned id)
{
    return id&RELEASE_TAG ? id&255 : 0;
}
