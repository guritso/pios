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
static inline unsigned release_major(unsigned id)
{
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
